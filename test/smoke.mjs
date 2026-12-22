// Smoke test for the MCP bridge (server.mjs): spawns it over stdio like Claude Code does and
// plays the desktop app's part with a stand-in relay on a random port. Uses a temp folder for
// the connection file, so it never touches the real app's ~/.cad-markup/desktop.json.
//   node test/smoke.mjs        (npm test)
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import http from 'node:http';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { StdioClientTransport } from '@modelcontextprotocol/sdk/client/stdio.js';

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const DATA = fs.mkdtempSync(path.join(os.tmpdir(), 'cad-markup-smoke-'));
const DESKTOP_FILE = path.join(DATA, 'desktop.json');

const results = [];
async function step(name, fn) {
  try { await fn(); results.push('ok'); console.log('ok   ', name); }
  catch (e) { results.push('FAIL'); console.log('FAIL ', name, '\n     ', e.message); process.exitCode = 1; }
}
const text = (r) => r.content.filter(c => c.type === 'text').map(c => c.text).join('\n');

// legacy: configure it with the CAD_SKETCH_* names from before the rename, which must still work.
function bridge(name, { legacy = false } = {}) {
  const P = legacy ? 'CAD_SKETCH_' : 'CAD_MARKUP_';
  const env = { ...process.env, [P + 'SESSION_NAME']: name, [P + 'PROVIDER']: 'Claude', [P + 'MODEL']: 'opus', [P + 'EFFORT']: 'high', [P + 'DESKTOP_FILE']: DESKTOP_FILE };
  for (const k of Object.keys(env)) if (/^CAD_(MARKUP|SKETCH)_/.test(k) && !k.startsWith(P)) delete env[k];
  delete env.CLAUDE_CODE_HOST_SESSION_ID;   // behave like a plain client
  const transport = new StdioClientTransport({ command: process.execPath, args: [path.join(ROOT, 'server.mjs')], env, stderr: 'pipe', cwd: DATA });
  return { client: new Client({ name: `smoke-${name}`, version: '0' }), transport };
}

// A stand-in for the desktop app's relay: checks the token and echoes the call.
const calls = [];
let listenQueue = [];
const relay = http.createServer(async (req, res) => {
  let body = '';
  for await (const c of req) body += c;
  if (req.method !== 'POST' || req.url !== '/api/tool' || req.headers.authorization !== 'Bearer t0k') { res.writeHead(403); return res.end(); }
  const b = JSON.parse(body);
  calls.push(b);
  let out = { text: `did ${b.tool} ${JSON.stringify(b.args)}` };
  if (b.tool === 'cad_view') out = { text: 'view', image: 'iVBORw0KGgo=' };
  if (b.tool === 'cad_listen') out = { text: listenQueue.shift() || 'No message yet.' };
  if (b.tool === 'cad_select') out = { text: 'bad selector', isError: true };
  res.writeHead(200, { 'content-type': 'application/json' });
  res.end(JSON.stringify(out));
});
await new Promise(r => relay.listen(0, '127.0.0.1', r));

const A = bridge('Session A'), L = bridge('Legacy', { legacy: true });
try {
  await A.client.connect(A.transport);
  await L.client.connect(L.transport);

  await step('lists only the cad_* tools (the web app tools are gone)', async () => {
    const names = (await A.client.listTools()).tools.map(t => t.name).sort();
    assert.deepEqual(names, ['cad_edit', 'cad_export_step', 'cad_flex', 'cad_listen', 'cad_open', 'cad_open_bambu', 'cad_publish', 'cad_read', 'cad_reply', 'cad_save', 'cad_select', 'cad_stage', 'cad_status', 'cad_validate', 'cad_view']);
    assert.match(A.client.getInstructions() || '', /listen to the CAD app/);
  });

  await step('says so when the desktop app is not running', async () => {
    const r = await A.client.callTool({ name: 'cad_read', arguments: {} });
    assert.equal(r.isError, true);
    assert.match(text(r), /desktop app is not running/);
  });

  fs.writeFileSync(DESKTOP_FILE, JSON.stringify({ port: relay.address().port, token: 't0k' }));

  await step('forwards cad_edit with the token and the session name', async () => {
    const r = text(await A.client.callTool({ name: 'cad_edit', arguments: { ops: [{ op: 'param', name: 'w', value: 50 }], summary: 'wider' } }));
    assert.match(r, /did cad_edit .*"op":"param"/);
    const c = calls.at(-1);
    assert.equal(c.name, 'Session A', 'the app sees which session is calling');
    assert.match(c.session, /^[0-9a-f]{16}$/);
    assert.deepEqual([c.provider, c.model, c.effort], ['Claude', 'opus', 'high']);
  });

  await step('Bambu handoff passes only a part ID or the current selection', async () => {
    for (const args of [{part:'stop'},{}]) {
      const result = await A.client.callTool({name:'cad_open_bambu',arguments:args});
      assert.ok(!result.isError);
      assert.deepEqual(calls.at(-1).args,args);
    }
  });

  await step('cad_view returns the image, errors stay errors', async () => {
    const v = await A.client.callTool({ name: 'cad_view', arguments: { view: 'iso' } });
    assert.equal(v.content[1].type, 'image');
    const s = await A.client.callTool({ name: 'cad_select', arguments: { selector: { type: 'planar' }, kind: 'faces' } });
    assert.equal(s.isError, true);
  });

  await step('cad_listen keeps polling until a message arrives', async () => {
    listenQueue = ['No message yet.', 'User: make it wider'];
    const r = text(await A.client.callTool({ name: 'cad_listen', arguments: { timeout_seconds: 60 } }));
    assert.equal(r, 'User: make it wider');
    assert.ok(calls.filter(c => c.tool === 'cad_listen').length >= 2);
  });

  await step('the old CAD_SKETCH_* settings still work', async () => {
    text(await L.client.callTool({ name: 'cad_reply', arguments: { text: 'hi' } }));
    assert.equal(calls.at(-1).name, 'Legacy');
  });

  await step('a refused token is reported, not hidden', async () => {
    fs.writeFileSync(DESKTOP_FILE, JSON.stringify({ port: relay.address().port, token: 'wrong' }));
    const r = await A.client.callTool({ name: 'cad_read', arguments: {} });
    assert.equal(r.isError, true);
    assert.match(text(r), /refused the call \(HTTP 403\)/);
  });

  await step('exits when its agent closes stdin (no stray process)', async () => {
    const child = spawn(process.execPath, [path.join(ROOT, 'server.mjs')], { env: { ...process.env, CAD_MARKUP_DESKTOP_FILE: DESKTOP_FILE }, stdio: ['pipe', 'ignore', 'ignore'] });
    await new Promise(r => setTimeout(r, 800));
    assert.equal(child.exitCode, null, 'still running while the agent is connected');
    const exited = new Promise(r => child.once('exit', r));
    child.stdin.end();
    const code = await Promise.race([exited, new Promise(r => setTimeout(() => r('timeout'), 5000))]);
    if (code === 'timeout') child.kill();
    assert.equal(code, 0);
  });
} finally {
  await A.client.close().catch(() => {});
  await L.client.close().catch(() => {});
  relay.close();
  await new Promise(r => setTimeout(r, 300));
  fs.rmSync(DATA, { recursive: true, force: true });
  const n = (k) => results.filter(r => r === k).length;
  console.log(`\n${n('ok')} passed, ${n('FAIL')} failed`);
}
