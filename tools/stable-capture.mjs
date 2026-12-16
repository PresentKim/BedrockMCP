import { execFile } from 'node:child_process';
import { mkdtemp, open, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { promisify } from 'node:util';

const runFile = promisify(execFile);
const maxPngBytes = 16 * 1024 * 1024;
const pngSignature = Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]);

export const stableCaptureTool = {
  name: 'capture_stable_window',
  description: 'Capture one PNG of the unique foreground Windows Store Minecraft stable 1.26.71.1 window. Requires a running game.',
  inputSchema: { type: 'object', properties: {}, additionalProperties: false },
};

const error = (text) => ({ isError: true, content: [{ type: 'text', text }] });

export function stableCapture({ enabled, helper, run = runFile }) {
  let busy = false;
  return async (args) => {
    if (!enabled) return error('Stable window capture is disabled.');
    if (args !== undefined && (!args || typeof args !== 'object' || Array.isArray(args) || Object.keys(args).length)) {
      return error('Stable window capture takes no arguments.');
    }
    if (busy) return error('A stable window capture is already in progress.');
    busy = true;
    let directory;
    try {
      directory = await mkdtemp(join(tmpdir(), 'bedrock-wgc-'));
      const output = join(directory, 'capture.png');
      await run(helper, ['--stable', output, '4000'], {
        windowsHide: true, timeout: 8000, maxBuffer: 16384,
      });
      const file = await open(output, 'r');
      let data;
      try {
        const stat = await file.stat();
        if (!stat.isFile() || stat.size < 45 || stat.size > maxPngBytes) return error('Stable window capture returned an invalid PNG.');
        data = await file.readFile();
      } finally {
        await file.close();
      }
      if (data.length > maxPngBytes || !data.subarray(0, 8).equals(pngSignature)
          || data.toString('ascii', 12, 16) !== 'IHDR' || data.toString('ascii', data.length - 8, data.length - 4) !== 'IEND') {
        return error('Stable window capture returned an invalid PNG.');
      }
      return { content: [{ type: 'image', mimeType: 'image/png', data: data.toString('base64') }] };
    } catch (err) {
      if (err?.killed && err.signal === 'SIGTERM') return error('Stable window capture timed out.');
      if (err?.code === 'ENOENT' && err.path === helper) return error('Stable window capture helper is unavailable.');
      return error('Stable window capture failed. A unique, visible, foreground Store stable 1.26.71.1 window is required.');
    } finally {
      if (directory) await rm(directory, { recursive: true, force: true }).catch(() => {});
      busy = false;
    }
  };
}


