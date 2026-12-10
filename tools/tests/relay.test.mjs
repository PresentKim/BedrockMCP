// Starts the relay on a free port with no game running (and auto-launch off) and checks what it
// accepts. Run with: node --test tools/tests/
import { spawn } from 'node:child_process';
import { mkdtempSync } from 'node:fs';
import { request } from 'node:http';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { after, before, test } from 'node:test';
import assert from 'node:assert/strict';

const relayPath = join(dirname(fileURLToPath(import.meta.url)), '..', 'relay.mjs');
let relay;
let url;

const freePort = () =>
  new Promise((done) => {
    const server = createServer().listen(0, '127.0.0.1', () => {
      const { port } = server.address();
      server.close(() => done(port));
    });
  });

before(async () => {
  const port = await freePort();
  url = `http://127.0.0.1:${port}/mcp`;
  relay = spawn(process.execPath, [relayPath], {
    env: {
      ...process.env,
      BEDROCK_RELAY_PORT: String(port),
      BEDROCK_RELAY_AUTOLAUNCH: '0',
      BEDROCK_MCP_INJECTOR: join(tmpdir(), 'no-such-injector.exe'),
      LOCALAPPDATA: mkdtempSync(join(tmpdir(), 'relay-test-')),
    },
    stdio: 'ignore',
  });
  for (let i = 0; i < 50; i++) {
    try {
      await fetch(url, { method: 'POST' });
      return;
    } catch {
      await new Promise((r) => setTimeout(r, 100));
    }
  }
  throw new Error('the relay did not start');
});

after(() => relay?.kill());

const post = (body, headers = {}) =>
  fetch(url, { method: 'POST', headers: { 'Content-Type': 'application/json', ...headers }, body: JSON.stringify(body) });
const list = { jsonrpc: '2.0', id: 1, method: 'tools/list' };

test('answers a JSON request from a local client', async () => {
  const response = await post(list);
  assert.equal(response.status, 200);
  const reply = await response.json();
  assert.ok(reply.result.tools.some((t) => t.name === 'game_status'));
});

test('refuses what a web page could send', async () => {
  const plain = await fetch(url, { method: 'POST', headers: { 'Content-Type': 'text/plain' }, body: JSON.stringify(list) });
  assert.equal(plain.status, 415);
  assert.equal((await post(list, { Origin: 'https://evil.example' })).status, 403);
  assert.equal((await post(list, { Origin: 'null' })).status, 403);
  // fetch cannot set Host, so send this one with node:http (as DNS rebinding would arrive).
  const rebound = await new Promise((done, fail) => {
    const req = request(url, { method: 'POST', headers: { Host: 'evil.example', 'Content-Type': 'application/json' } }, (res) => {
      res.resume();
      done(res.statusCode);
    });
    req.on('error', fail);
    req.end(JSON.stringify(list));
  });
  assert.equal(rebound, 421);
  assert.equal((await post(list, { Origin: 'http://localhost:3000' })).status, 200);
});

test('does not launch the game when auto-launch is off', async () => {
  const reply = await (await post({ jsonrpc: '2.0', id: 2, method: 'tools/call', params: { name: 'state', arguments: {} } })).json();
  assert.equal(reply.result.isError, true);
  assert.match(reply.result.content[0].text, /does not start it on its own/);
  const status = await (await post({ jsonrpc: '2.0', id: 3, method: 'tools/call', params: { name: 'game_status', arguments: {} } })).json();
  assert.match(status.result.content[0].text, /not running/);
});
