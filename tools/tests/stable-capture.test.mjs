import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn, execFile } from 'node:child_process';
import { once } from 'node:events';
import { mkdir, mkdtemp, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import { stableCapture } from '../stable-capture.mjs';

const toolsDir = join(dirname(fileURLToPath(import.meta.url)), '..');

// Synthetic one-pixel PNG for the mock transport test.
const helper = join(toolsDir, 'wgc', 'build', 'Release', 'bedrock-wgc.exe');

test('disabled and malformed requests never invoke the helper', async () => {
  const run = () => assert.fail('helper called');
  assert.match((await stableCapture({ enabled: false, run })()).content[0].text, /disabled/);
  for (const args of [{ path: 'x' }, { edition: 'preview' }, null, []]) {
    assert.match((await stableCapture({ enabled: true, run })(args)).content[0].text, /no arguments/);
  }
});

test('success returns PNG bytes only and uses fixed command and deadlines', async () => {
  const png = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jUioAAAAASUVORK5CYII=', 'base64');
  const capture = stableCapture({ enabled: true, helper, run: async (file, args, options) => {
    assert.equal(file, helper);
    assert.equal(args[0], '--stable');
    assert.equal(args[2], '4000');
    assert.equal(options.timeout, 8000);
    await writeFile(args[1], png);
  } });
  assert.deepEqual(await capture({}), { content: [{ type: 'image', mimeType: 'image/png', data: png.toString('base64') }] });
});

test('timeout, non-timeout failure, missing helper and invalid output are distinct and redact details', async () => {
  const cases = [
    [Object.assign(new Error('private path'), { killed: true, signal: 'SIGTERM' }), /timed out/],
    [new Error('private path'), /failed/],
    [Object.assign(new Error('private path'), { code: 'ENOENT', path: helper }), /helper is unavailable/],
  ];
  for (const [failure, message] of cases) {
    const result = await stableCapture({ enabled: true, helper, run: async () => { throw failure; } })();
    assert.equal(result.isError, true);
    assert.match(result.content[0].text, message);
    assert.doesNotMatch(result.content[0].text, /private path/);
  }
  const result = await stableCapture({ enabled: true, helper, run: async (_file, args) => {
    await writeFile(args[1], 'invalid image');
  } })();
  assert.match(result.content[0].text, /invalid PNG/);
});

test('approved non-game harness invokes the real helper self-test', { skip: process.env.BEDROCK_TEST_WGC !== '1' }, async () => {
  const run = promisify(execFile);
  const result = await stableCapture({ enabled: true, helper, run: (file, args, options) =>
    run(file, ['--self-test', ...args.slice(1)], options) })();
  assert.equal(result.content[0].mimeType, 'image/png');
});

for (const enabled of [false, true]) {
  // The relay only turns capture on under Windows, so the opt-in run needs win32.
  test('HTTP MCP entry point, opt-in = ' + enabled, { skip: enabled && process.platform !== 'win32' }, async () => {
    const socket = createServer().listen(0, '127.0.0.1');
    await once(socket, 'listening');
    const port = socket.address().port;
    socket.close();
    await once(socket, 'close');
    const temp = await mkdtemp(join(tmpdir(), 'relay-test-'));
    await mkdir(join(temp, 'BedrockMCP'));
    await writeFile(join(temp, 'BedrockMCP', 'tools.json'), JSON.stringify([{ name: 'ui_screen' }]));
    const child = spawn(process.execPath, [join(toolsDir, 'relay.mjs')], {
      env: { ...process.env, LOCALAPPDATA: temp, BEDROCK_RELAY_PORT: String(port),
        BEDROCK_RELAY_STABLE_CAPTURE: enabled ? '1' : '0', BEDROCK_MCP_INJECTOR: join(temp, 'absent.exe') },
      windowsHide: true,
    });
    child.stderr.on('data', (data) => process.stderr.write(data));
    const rpc = async (method, params, headers = {}) => {
      const response = await fetch('http://127.0.0.1:' + port + '/mcp', {
        method: 'POST', headers: { 'content-type': 'application/json', ...headers },
        body: JSON.stringify({ jsonrpc: '2.0', id: 1, method, params }),
        signal: AbortSignal.timeout(2000),
      });
      return (await response.json()).result;
    };
    try {
      let ready = false;
      for (let i = 0; i < 50; i++) {
        try { await rpc('ping'); ready = true; break; } catch { await new Promise((r) => setTimeout(r, 30)); }
      }
      assert.equal(ready, true, 'isolated relay started');
      const listed = (await rpc('tools/list')).tools;
      assert.deepEqual(listed.map((tool) => tool.name), enabled
        ? ['game_status', 'capture_stable_window', 'ui_screen'] : ['game_status', 'ui_screen']);
      assert.ok(listed.at(-1).inputSchema.properties.edition);
      const params = { name: 'capture_stable_window', arguments: {} };
      const result = await rpc('tools/call', params);
      assert.match(result.content[0].text, enabled ? /helper is unavailable/ : /disabled/);
      if (enabled) {
        assert.match((await rpc('tools/call', params, { origin: 'https://example.invalid' })).content[0].text, /local MCP client/);
        assert.match((await rpc('tools/call', { ...params, arguments: { path: 'x' } })).content[0].text, /no arguments/);
      }
    } finally {
      const exited = once(child, 'exit');
      child.kill();
      await exited;
      await rm(temp, { force: true, recursive: true });
    }
  });
}
