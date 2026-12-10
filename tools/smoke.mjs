// Read-only smoke test of a running game through the MCP tools: the in-game checks that
// docs/porting.md lists after a port, as one command. It never launches the game, enters a
// world, clicks or types.
//
// usage: node tools/smoke.mjs [--url http://127.0.0.1:18081/mcp] [--edition release|preview] [--token TOKEN]
//
// Exit status 1 when a tool fails; parts that health reports as not ready are listed but only
// fail the run with --strict.

const args = process.argv.slice(2);
const option = (name, fallback) => {
  const i = args.indexOf(`--${name}`);
  return i >= 0 && i + 1 < args.length ? args[i + 1] : fallback;
};
const URL_ = option('url', 'http://127.0.0.1:18081/mcp');
const EDITION = option('edition', '');
const TOKEN = option('token', process.env.BEDROCK_MCP_TOKEN ?? '');
const STRICT = args.includes('--strict');

let session = '';
let nextId = 1;

async function rpc(method, params) {
  const headers = { 'Content-Type': 'application/json', Accept: 'application/json, text/event-stream' };
  if (session) headers['Mcp-Session-Id'] = session;
  if (TOKEN) headers.Authorization = `Bearer ${TOKEN}`;
  const response = await fetch(URL_, {
    method: 'POST',
    headers,
    body: JSON.stringify({ jsonrpc: '2.0', id: nextId++, method, params }),
    signal: AbortSignal.timeout(60000),
  });
  if (!response.ok) throw new Error(`${method}: HTTP ${response.status} ${await response.text()}`);
  session = response.headers.get('mcp-session-id') ?? session;
  let text = await response.text();
  if ((response.headers.get('content-type') ?? '').includes('text/event-stream'))
    text = text.split('\n').filter((l) => l.startsWith('data:')).map((l) => l.slice(5).trim()).pop();
  const reply = JSON.parse(text);
  if (reply.error) throw new Error(`${method}: ${reply.error.message}`);
  return reply.result;
}

const call = (name, extra = {}) => rpc('tools/call', { name, arguments: EDITION ? { ...extra, edition: EDITION } : extra });
const firstText = (result) => result?.content?.find((c) => c.type === 'text')?.text ?? '';

const CHECKS = [
  ['ping', {}],
  ['health', {}],
  ['state', {}],
  ['screenshot', { width: 320, height: 180, format: 'jpeg' }],
  ['ui_screen', {}],
  ['screen_stack', {}],
  ['options_get', { filter: 'gfx_viewdistance', limit: 3 }],
  ['packet_capture', { action: 'status' }],
  ['chat_log', { last: 3 }],
];

async function main() {
  await rpc('initialize', { protocolVersion: '2025-03-26', capabilities: {}, clientInfo: { name: 'bedrock-smoke', version: '1' } });
  const tools = (await rpc('tools/list', {})).tools.map((t) => t.name);
  if (tools.includes('game_status')) {
    const status = firstText(await call('game_status'));
    console.log(`game_status: ${status.split('\n')[0]}`);
    if (!status.includes('payload is answering')) {
      console.log('The game is not ready; start it (or call game_status with launch true) and run this again.');
      return 1;
    }
  }
  let failed = 0;
  for (const [name, input] of CHECKS) {
    if (!tools.includes(name)) {
      console.log(`SKIP ${name}: not in tools/list`);
      continue;
    }
    const started = Date.now();
    let result;
    try {
      result = await call(name, input);
    } catch (err) {
      result = { isError: true, content: [{ type: 'text', text: String(err.message ?? err) }] };
    }
    const ms = Date.now() - started;
    const images = (result.content ?? []).filter((c) => c.type === 'image').length;
    const text = firstText(result).split('\n')[0].slice(0, 140);
    console.log(`${result.isError ? 'FAIL' : 'ok  '} ${name.padEnd(15)} ${String(ms).padStart(5)} ms ${images ? `[${images} image] ` : ''}${text}`);
    if (result.isError) failed += 1;
    if (name === 'health' && !result.isError) {
      const parts = result.structuredContent?.parts ?? {};
      for (const [part, state] of Object.entries(parts)) {
        if (!state.ready) {
          console.log(`     not ready: ${part}: ${state.detail}`);
          if (STRICT) failed += 1;
        }
      }
    }
  }
  console.log(failed ? `${failed} check(s) failed` : 'all checks passed');
  return failed ? 1 : 0;
}

main().then((code) => process.exit(code), (err) => {
  console.error(err.message ?? err);
  process.exit(1);
});
