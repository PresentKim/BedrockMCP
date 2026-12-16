import { stableCapture, stableCaptureTool } from './stable-capture.mjs';
import { spawn, execFile } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import { appendFileSync, existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const captureEnabled = process.platform === 'win32' && process.env.BEDROCK_RELAY_STABLE_CAPTURE === '1';
const captureWindow = stableCapture({ enabled: captureEnabled, helper: join(here, 'bedrock-wgc.exe') });
const PORT = Number(process.env.BEDROCK_RELAY_PORT ?? 18081);
// BEDROCK_MCP_INJECTOR, else the injector next to this script (a release folder), else the build output.
const INJECTOR = resolve(
  process.env.BEDROCK_MCP_INJECTOR ??
    [join(here, 'bedrock_mcp_injector.exe'), join(here, '..', 'build', 'relwithdebinfo', 'bedrock_mcp_injector.exe')].find(existsSync) ??
    join(here, '..', 'build', 'relwithdebinfo', 'bedrock_mcp_injector.exe'),
);
const EDITIONS = {
  release: { name: 'Minecraft', uri: 'minecraft:', upstream: process.env.BEDROCK_MCP_URL ?? 'http://127.0.0.1:18080/mcp' },
  preview: { name: 'Minecraft Preview', uri: 'minecraft-preview:', upstream: process.env.BEDROCK_PREVIEW_MCP_URL ?? 'http://127.0.0.1:18082/mcp' },
};
// Optional bearer token MCP clients must send to the relay (Authorization: Bearer <token>).
const RELAY_TOKEN = process.env.BEDROCK_RELAY_TOKEN ?? '';
// The payload's auth_token, forwarded upstream: BEDROCK_MCP_TOKEN, else config.json next to the injector.
const UPSTREAM_TOKEN = process.env.BEDROCK_MCP_TOKEN ?? readPayloadToken();
const DEFAULT_EDITION = EDITIONS[process.env.BEDROCK_EDITION] ? process.env.BEDROCK_EDITION : 'release';
// BEDROCK_RELAY_AUTOLAUNCH=0: never start the game on a tool call; only game_status with launch true does.
const AUTOLAUNCH = process.env.BEDROCK_RELAY_AUTOLAUNCH !== '0';
const STARTUP_GRACE_MS = 8000;
const LAUNCH_TIMEOUT_MS = 120000;
const CALL_WAIT_MS = 20000;
const POLL_MS = 2000;
const IDLE_POLL_MS = 5000;

const dataDir = join(process.env.LOCALAPPDATA ?? here, 'BedrockMCP');
mkdirSync(dataDir, { recursive: true });
const logFile = join(dataDir, 'relay.log');
const toolsFile = join(dataDir, 'tools.json');

function readPayloadToken() {
  try {
    const config = JSON.parse(readFileSync(join(dirname(INJECTOR), 'config.json'), 'utf8'));
    return typeof config.auth_token === 'string' ? config.auth_token : '';
  } catch {
    return '';
  }
}

const log = (message) => appendFileSync(logFile, `${new Date().toISOString()} ${message}\n`);

const EDITION_PROPERTY = {
  type: 'string',
  enum: Object.keys(EDITIONS),
  description: `Which game to drive: "release" (Minecraft) or "preview" (Minecraft Preview). Default "${DEFAULT_EDITION}".`,
};

const STATUS_TOOL = {
  name: 'game_status',
  description: 'Report whether Minecraft is running and whether the bedrock-mcp payload is injected and answering, and once it answers, the payload health (version, game build, which parts are ready). It launches Minecraft only when "launch" is true.',
  inputSchema: {
    type: 'object',
    properties: {
      edition: EDITION_PROPERTY,
      launch: { type: 'boolean', description: 'Start the game if it is not running (default false).' },
    },
  },
};

const INSTRUCTIONS = [
  'This server is a relay that keeps Minecraft (Windows, GDK) reachable.',
  'When a tool returns an error that says Minecraft is starting or the payload is being injected, wait the suggested number of seconds and call the same tool again.',
  AUTOLAUNCH
    ? 'The relay launches Minecraft by itself when a tool is called while it is not running, and injects the payload automatically.'
    : 'The relay does not launch Minecraft by itself; call game_status with launch true to start it. It injects the payload automatically.',
  `Forwarded game tools and game_status take an optional "edition": "release" for Minecraft, "preview" for Minecraft Preview (default "${DEFAULT_EDITION}"). Both can run at once.`,
  ...(captureEnabled ? ['Stable window capture takes no arguments and uses only the existing foreground stable game window.'] : []),
].join(' ');

const newState = () => ({
  phase: 'stopped',
  pid: 0,
  firstSeen: 0,
  injectedPid: 0,
  attempts: 0,
  lastError: '',
  launchedAt: 0,
  upstreamSession: '',
  upstreamOk: false,
});

const states = Object.fromEntries(Object.keys(EDITIONS).map((edition) => [edition, newState()]));

function loadCachedTools() {
  try {
    return JSON.parse(readFileSync(toolsFile, 'utf8'));
  } catch {
    return [];
  }
}

let cachedTools = loadCachedTools();

function withEdition(tool) {
  const schema = tool.inputSchema ?? { type: 'object' };
  return { ...tool, inputSchema: { ...schema, properties: { ...(schema.properties ?? {}), edition: EDITION_PROPERTY } } };
}

function runInjector(args) {
  return new Promise((done) => {
    if (!existsSync(INJECTOR)) return done({ code: -1, output: `injector not found at ${INJECTOR}` });
    execFile(INJECTOR, args, { windowsHide: true, timeout: 60000 }, (err, stdout, stderr) => {
      done({ code: err ? (err.code ?? 1) : 0, output: `${stdout}${stderr}`.trim() });
    });
  });
}

// Both editions' pids from one injector run ("release <pid>" and "preview <pid>"). An older
// injector without --find-all prints usage or fails; fall back to one --find per edition.
async function findGamePids() {
  const result = await runInjector(['--find-all']);
  const pids = Object.fromEntries(Object.keys(EDITIONS).map((edition) => [edition, 0]));
  const lines = result.code === 0 ? result.output.split(/\r?\n/) : [];
  if (lines.some((line) => /^(release|preview) \d+$/.test(line.trim()))) {
    for (const line of lines) {
      const [edition, pid] = line.trim().split(' ');
      if (edition in pids) pids[edition] = Number(pid) || 0;
    }
    return pids;
  }
  for (const edition of Object.keys(EDITIONS)) {
    const one = await runInjector(['--find', '--edition', edition]);
    pids[edition] = one.code === 0 ? Number(one.output) || 0 : 0;
  }
  return pids;
}

function launchGame(edition) {
  const state = states[edition];
  if (state.launchedAt && Date.now() - state.launchedAt < LAUNCH_TIMEOUT_MS) return;
  state.launchedAt = Date.now();
  log(`launching ${EDITIONS[edition].name}`);
  spawn('cmd.exe', ['/c', 'start', '', EDITIONS[edition].uri], { detached: true, stdio: 'ignore', windowsHide: true }).unref();
}

async function readRpc(response) {
  const text = await response.text();
  if ((response.headers.get('content-type') ?? '').includes('text/event-stream')) {
    const data = text.split('\n').filter((line) => line.startsWith('data:')).map((line) => line.slice(5).trim());
    return JSON.parse(data[data.length - 1]);
  }
  return JSON.parse(text);
}

async function upstreamPost(edition, body, timeoutMs) {
  const state = states[edition];
  const headers = { 'Content-Type': 'application/json', Accept: 'application/json, text/event-stream' };
  if (state.upstreamSession) headers['Mcp-Session-Id'] = state.upstreamSession;
  if (UPSTREAM_TOKEN) headers.Authorization = `Bearer ${UPSTREAM_TOKEN}`;
  return fetch(EDITIONS[edition].upstream, { method: 'POST', headers, body: JSON.stringify(body), signal: AbortSignal.timeout(timeoutMs) });
}

async function upstreamInitialize(edition) {
  const state = states[edition];
  if (state.upstreamSession) {
    // End the old session so the payload does not keep one per reconnect.
    const headers = { 'Mcp-Session-Id': state.upstreamSession };
    if (UPSTREAM_TOKEN) headers.Authorization = `Bearer ${UPSTREAM_TOKEN}`;
    await fetch(EDITIONS[edition].upstream, { method: 'DELETE', headers, signal: AbortSignal.timeout(2000) }).catch(() => {});
  }
  state.upstreamSession = '';
  const response = await upstreamPost(edition, {
    jsonrpc: '2.0', id: 'relay-init', method: 'initialize',
    params: { protocolVersion: '2025-03-26', capabilities: {}, clientInfo: { name: 'bedrock-relay', version: '1' } },
  }, 5000);
  if (!response.ok) throw new Error(`initialize HTTP ${response.status}`);
  await readRpc(response);
  state.upstreamSession = response.headers.get('mcp-session-id') ?? '';
  await upstreamPost(edition, { jsonrpc: '2.0', method: 'notifications/initialized' }, 5000).catch(() => {});
}

async function upstreamRequest(edition, method, params, timeoutMs = 60000) {
  const body = { jsonrpc: '2.0', id: randomUUID(), method, params };
  let response = await upstreamPost(edition, body, timeoutMs);
  if (response.status === 400 || response.status === 404) {
    await upstreamInitialize(edition);
    response = await upstreamPost(edition, body, timeoutMs);
  }
  if (!response.ok) throw new Error(`${method} HTTP ${response.status}`);
  return readRpc(response);
}

async function refreshTools(edition) {
  const reply = await upstreamRequest(edition, 'tools/list', {}, 10000);
  const tools = reply.result?.tools;
  if (!Array.isArray(tools) || tools.length === 0) return;
  const names = (list) => list.map((t) => t.name).sort().join(',');
  // The relay answers plain JSON (no stream), so it cannot push tools/list_changed; a client sees
  // a new payload's tools on its next tools/list.
  if (cachedTools.length && names(cachedTools) !== names(tools)) log(`tool list changed (${tools.length} tools); clients see it on their next tools/list`);
  cachedTools = tools;
  writeFileSync(toolsFile, JSON.stringify(tools, null, 2));
}

async function tick(edition, pid) {
  const state = states[edition];
  const name = EDITIONS[edition].name;
  if (!pid) {
    if (state.pid) log(`${name} exited (pid ${state.pid})`);
    Object.assign(state, { pid: 0, firstSeen: 0, injectedPid: 0, attempts: 0, upstreamOk: false, upstreamSession: '' });
    state.phase = state.launchedAt && Date.now() - state.launchedAt < LAUNCH_TIMEOUT_MS ? 'launching' : 'stopped';
    return;
  }
  if (pid !== state.pid) {
    log(`${name} found (pid ${pid})`);
    Object.assign(state, { pid, firstSeen: Date.now(), injectedPid: 0, attempts: 0, lastError: '', upstreamOk: false, upstreamSession: '' });
  }
  state.launchedAt = 0;
  if (state.injectedPid !== pid) {
    if (Date.now() - state.firstSeen < STARTUP_GRACE_MS) {
      state.phase = 'starting';
      return;
    }
    state.phase = 'injecting';
    state.attempts += 1;
    const result = await runInjector(['--edition', edition]);
    log(`inject attempt ${state.attempts} for ${name} pid ${pid}: exit ${result.code}: ${result.output.replace(/\s+/g, ' ')}`);
    if (result.code !== 0) {
      state.lastError = result.output.split('\n').pop() || `exit ${result.code}`;
      return;
    }
    state.injectedPid = pid;
  }
  if (!state.upstreamOk) {
    state.phase = 'connecting';
    try {
      await upstreamInitialize(edition);
      await refreshTools(edition);
      state.upstreamOk = true;
      state.phase = 'ready';
      log(`${name} payload MCP server is answering`);
    } catch (err) {
      state.lastError = String(err.message ?? err);
    }
  }
}

async function loop() {
  for (;;) {
    let pids = {};
    try {
      pids = await findGamePids();
    } catch (err) {
      log(`finding the game failed: ${err.stack ?? err}`);
    }
    for (const edition of Object.keys(EDITIONS)) {
      try {
        await tick(edition, pids[edition] ?? 0);
      } catch (err) {
        log(`tick failed for ${edition}: ${err.stack ?? err}`);
      }
    }
    // Poll quickly while something is starting; slower once every edition is ready or stopped.
    const settled = Object.values(states).every((state) => state.phase === 'ready' || state.phase === 'stopped');
    await new Promise((r) => setTimeout(r, settled ? IDLE_POLL_MS : POLL_MS));
  }
}

function describeState(edition) {
  const state = states[edition];
  const name = EDITIONS[edition].name;
  const since = (t) => Math.round((Date.now() - t) / 1000);
  switch (state.phase) {
    case 'ready':
      return { ready: true, text: `${name} is running (pid ${state.pid}) and the bedrock-mcp payload is answering.` };
    case 'stopped':
      return AUTOLAUNCH || state.launchedAt
        ? { ready: false, retry: 30, text: `${name} is not running. The relay is launching it now.` }
        : { ready: false, retry: 0, text: `${name} is not running, and the relay does not start it on its own (BEDROCK_RELAY_AUTOLAUNCH=0). Ask the user, then call game_status with launch true.` };
    case 'launching':
      return { ready: false, retry: 15, text: `${name} is launching (${since(state.launchedAt)}s since launch). It usually reaches the title screen within a minute.` };
    case 'starting':
      return { ready: false, retry: 5, text: `${name} is starting (pid ${state.pid}, ${since(state.firstSeen)}s). The payload is injected a few seconds after the process appears.` };
    case 'injecting':
      return { ready: false, retry: 5, text: `Injecting the bedrock-mcp payload into ${name} (pid ${state.pid}, attempt ${state.attempts}${state.lastError ? `, last error: ${state.lastError}` : ''}).` };
    default:
      return { ready: false, retry: 3, text: `The payload is injected into ${name} (pid ${state.pid}) and its MCP server is starting${state.lastError ? ` (last error: ${state.lastError})` : ''}.` };
  }
}

async function waitForReady(edition) {
  const deadline = Date.now() + CALL_WAIT_MS;
  while (states[edition].phase !== 'ready' && Date.now() < deadline) {
    if (states[edition].phase === 'stopped') {
      if (!AUTOLAUNCH) break;
      launchGame(edition);
    }
    await new Promise((r) => setTimeout(r, 500));
  }
  return describeState(edition);
}

const textResult = (text, isError = false) => ({ content: [{ type: 'text', text }], isError });

async function callTool(params) {
  if (params?.name === stableCaptureTool.name) return captureWindow(params.arguments);
  const { edition = DEFAULT_EDITION, ...args } = params?.arguments ?? {};
  if (!EDITIONS[edition]) return textResult(`Unknown edition "${edition}". Use one of: ${Object.keys(EDITIONS).join(', ')}.`, true);
  if (params?.name === STATUS_TOOL.name) {
    if (states[edition].phase === 'stopped' && args.launch === true) launchGame(edition);
    const status = describeState(edition);
    if (!status.ready) return textResult(status.retry ? `${status.text} Call game_status again in about ${status.retry} seconds.` : status.text);
    try {
      const health = await upstreamRequest(edition, 'tools/call', { name: 'health', arguments: {} }, 10000);
      const text = health.result?.content?.find((c) => c.type === 'text')?.text;
      return textResult(text ? `${status.text}\n${text}` : status.text);
    } catch {
      return textResult(status.text);
    }
  }
  const status = await waitForReady(edition);
  if (!status.ready) return textResult(status.retry ? `${status.text} Call ${params?.name} again in about ${status.retry} seconds.` : status.text, true);
  try {
    const reply = await upstreamRequest(edition, 'tools/call', { ...params, arguments: args });
    if (reply.error) return textResult(`bedrock-mcp error: ${reply.error.message ?? JSON.stringify(reply.error)}`, true);
    return reply.result;
  } catch (err) {
    states[edition].upstreamOk = false;
    states[edition].phase = 'connecting';
    log(`forward ${params?.name} to ${edition} failed: ${err.message ?? err}`);
    return textResult(`The bedrock-mcp payload did not answer (${err.message ?? err}). ${EDITIONS[edition].name} may have closed or restarted; the relay is reconnecting. Call ${params?.name} again in about 5 seconds.`, true);
  }
}

async function handle(message) {
  const { id, method, params } = message;
  if (id === undefined) return null;
  const reply = (result) => ({ jsonrpc: '2.0', id, result });
  switch (method) {
    case 'initialize':
      return reply({
        protocolVersion: params?.protocolVersion ?? '2025-03-26',
        capabilities: { tools: {} },
        serverInfo: { name: 'bedrock-relay', version: '1.0.0' },
        instructions: INSTRUCTIONS,
      });
    case 'ping':
      return reply({});
    case 'tools/list':
      return reply({ tools: [STATUS_TOOL, ...(captureEnabled ? [stableCaptureTool] : []), ...cachedTools.filter((tool) => tool.name !== stableCaptureTool.name).map(withEdition)] });
    case 'tools/call':
      return reply(await callTool(params));
    default:
      return { jsonrpc: '2.0', id, error: { code: -32601, message: `Method not found: ${method}` } };
  }
}

const LOOPBACK_HOST = /^(127\.0\.0\.1|localhost|\[::1\])(:\d+)?$/i;
const MAX_BODY = 10 * 1024 * 1024;

// Reasons to refuse a request before it reaches a tool. A web page can send a cross-site POST
// to 127.0.0.1 without a preflight (text/plain), and DNS rebinding can make its Host any name;
// MCP clients send a loopback Host, no Origin (or a loopback one) and application/json.
function refusal(req) {
  if (!LOOPBACK_HOST.test(req.headers.host ?? '')) return [421, 'Host must be 127.0.0.1 or localhost'];
  const origin = req.headers.origin;
  if (origin && origin !== 'null') {
    let host = '';
    try {
      host = new URL(origin).host;
    } catch {}
    if (!LOOPBACK_HOST.test(host)) return [403, 'cross-site requests are not allowed'];
  } else if (origin === 'null') return [403, 'cross-site requests are not allowed'];
  if (req.method === 'POST' && !(req.headers['content-type'] ?? '').toLowerCase().startsWith('application/json'))
    return [415, 'Content-Type must be application/json'];
  if (RELAY_TOKEN && req.headers.authorization !== `Bearer ${RELAY_TOKEN}`) return [401, 'Unauthorized'];
  return null;
}

const server = createServer(async (req, res) => {
  if (!req.url?.startsWith('/mcp')) {
    res.writeHead(404).end();
    return;
  }
  const refused = refusal(req);
  if (refused) {
    log(`refused ${req.method} from origin ${req.headers.origin ?? '-'} host ${req.headers.host ?? '-'}: ${refused[1]}`);
    res.writeHead(refused[0], { 'Content-Type': 'application/json' }).end(JSON.stringify({ error: refused[1] }));
    return;
  }
  if (req.method === 'DELETE') {
    res.writeHead(200).end();
    return;
  }
  if (req.method !== 'POST') {
    res.writeHead(405, { Allow: 'POST, DELETE' }).end();
    return;
  }
  const chunks = [];
  let size = 0;
  for await (const chunk of req) {
    size += chunk.length;
    if (size > MAX_BODY) {
      res.writeHead(413).end();
      req.destroy();
      return;
    }
    chunks.push(chunk);
  }
  let body;
  try {
    body = JSON.parse(Buffer.concat(chunks).toString('utf8'));
  } catch {
    res.writeHead(400, { 'Content-Type': 'application/json' }).end(JSON.stringify({ jsonrpc: '2.0', id: null, error: { code: -32700, message: 'Parse error' } }));
    return;
  }
  const messages = Array.isArray(body) ? body : [body];
  const replies = (await Promise.all(messages.map((message) => {
    const captureCall = message?.method === 'tools/call' && message.params?.name === stableCaptureTool.name;
    if (captureCall && captureEnabled && (req.socket.remoteAddress !== '127.0.0.1'
        || req.headers.origin !== undefined || req.headers.host !== `127.0.0.1:${server.address().port}`)) {
      return { jsonrpc: '2.0', id: message.id ?? null, result: textResult('Stable window capture requires a local MCP client.', true) };
    }
    return handle(message);
  }))).filter(Boolean);
  const headers = { 'Content-Type': 'application/json' };
  if (messages.some((m) => m.method === 'initialize')) headers['Mcp-Session-Id'] = randomUUID();
  if (replies.length === 0) {
    res.writeHead(202, headers).end();
    return;
  }
  res.writeHead(200, headers).end(JSON.stringify(Array.isArray(body) ? replies : replies[0]));
});

server.on('error', (err) => {
  log(`listen failed: ${err.message}`);
  process.exit(err.code === 'EADDRINUSE' ? 0 : 1);
});

server.listen(PORT, '127.0.0.1', () => {
  log(`relay listening on 127.0.0.1:${PORT}, upstreams ${Object.entries(EDITIONS).map(([k, v]) => `${k} ${v.upstream}`).join(', ')}, default ${DEFAULT_EDITION}, injector ${INJECTOR}`);
  loop();
});
