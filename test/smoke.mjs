// End-to-end smoke test: spawns server.mjs over stdio like Claude Code / Codex do,
// loads a model, plays the app's part over HTTP, and checks the hub's access rules.
// Uses its own port and data folder, so it doesn't touch a hub you have running.
//   node test/smoke.mjs        (npm test)
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { StdioClientTransport } from '@modelcontextprotocol/sdk/client/stdio.js';

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const PORT = Number(process.env.SMOKE_PORT || 4399);
const BASE = `http://127.0.0.1:${PORT}`;
const ORIGIN = BASE;
const DATA = fs.mkdtempSync(path.join(os.tmpdir(), 'cad-markup-smoke-'));
const TOKEN_FILE = path.join(DATA, `hub-${PORT}.token`);

const results = [];
const SKIP = Symbol('skip');
async function step(name, fn) {
  try {
    const r = await fn();
    if (r === SKIP) { results.push(['skip', name]); console.log('skip ', name); return; }
    results.push(['ok  ', name]); console.log('ok   ', name);
  }
  catch (e) { results.push(['FAIL', name]); console.log('FAIL ', name, '\n     ', e.message); process.exitCode = 1; }
}

// A tetrahedron, 10 mm.
const stl = path.join(DATA, 'tetra.stl');
const V = [[0, 0, 0], [10, 0, 0], [0, 10, 0], [0, 0, 10]];
const F = [[0, 2, 1], [0, 1, 3], [0, 3, 2], [1, 2, 3]];
fs.writeFileSync(stl, `solid t\n${F.map(f => `facet normal 0 0 0\nouter loop\n${f.map(i => `vertex ${V[i].join(' ')}`).join('\n')}\nendloop\nendfacet`).join('\n')}\nendsolid t\n`);

// Session ids outside the Claude desktop app come from parent pid + folder, so give each its own folder.
// legacy: configure it with the CAD_SKETCH_* names from before the rename, which must still work.
function bridge(name, cwd, { legacy = false } = {}) {
  const P = legacy ? 'CAD_SKETCH_' : 'CAD_MARKUP_';
  const env = { ...process.env, [P + 'PORT']: String(PORT), [P + 'DATA']: DATA, [P + 'NO_BROWSER']: '1', [P + 'SESSION_NAME']: name };
  for (const k of Object.keys(env)) if (/^CAD_(MARKUP|SKETCH)_/.test(k) && !k.startsWith(P)) delete env[k];
  delete env.CLAUDE_CODE_HOST_SESSION_ID;   // behave like a plain client
  const transport = new StdioClientTransport({ command: process.execPath, args: [path.join(ROOT, 'server.mjs')], env, stderr: 'pipe', cwd });
  const client = new Client({ name: `smoke-${name}`, version: '0' });
  return { client, transport };
}
const text = (r) => r.content.filter(c => c.type === 'text').map(c => c.text).join('\n');
const token = () => fs.readFileSync(TOKEN_FILE, 'utf8').trim();
const req = (p, { token: t, origin, method = 'GET', body } = {}) => fetch(BASE + p, {
  method, body: body && JSON.stringify(body),
  headers: { ...(t ? { 'x-cad-markup-token': t } : {}), ...(origin ? { origin } : {}), ...(body ? { 'content-type': 'application/json' } : {}) },
});

// Two sessions, like two Claude Code windows.
const A = bridge('Session A', os.tmpdir());
const B = bridge('Session B', DATA, { legacy: true });

let sidA;
try {
  await A.client.connect(A.transport);

  await step('show_model loads a model via MCP (bridge starts the hub)', async () => {
    const r = await A.client.callTool({ name: 'show_model', arguments: { parts: [{ path: stl, name: 'Tetra' }], title: 'Smoke', open: false } });
    assert.match(text(r), /Loaded "Smoke" \(1 part/);
  });

  await step('token file exists, 64 hex chars' + (process.platform === 'win32' ? '' : ', mode 600'), async () => {
    assert.match(token(), /^[0-9a-f]{64}$/);
    if (process.platform !== 'win32') assert.equal(fs.statSync(TOKEN_FILE).mode & 0o777, 0o600);
    else {
      const { execFileSync } = await import('node:child_process');
      const acl = execFileSync('icacls', [TOKEN_FILE], { encoding: 'utf8' });
      const grants = acl.split(/\r?\n/).slice(0, -2).filter(l => l.includes(':(')).length;
      assert.equal(grants, 1, `only the user should have access:\n${acl}`);
    }
  });

  await step('index.html embeds the token for the app', async () => {
    const html = await (await req('/')).text();
    assert.ok(html.includes(`content="${token()}"`));
  });

  await step('requests without a token get 403 (/api/state, /api/submit, /api/show, /events, /models)', async () => {
    for (const [p, method] of [['/api/state'], ['/api/submit', 'POST'], ['/api/show', 'POST'], ['/events'], ['/api/ping'], ['/api/wait?session=x&timeout=1']]) {
      const r = await req(p, { method, origin: ORIGIN, body: method ? {} : undefined });
      assert.equal(r.status, 403, p);
    }
    const st = await (await req('/api/state', { token: token() })).json();
    const r = await req(st.model.parts[0].url);
    assert.equal(r.status, 403, 'model file');
  });

  await step('wrong token gets 403', async () => {
    assert.equal((await req('/api/state', { token: 'f'.repeat(64) })).status, 403);
  });

  await step('a foreign Origin gets 403 even with the right token', async () => {
    for (const origin of ['https://evil.example', 'null', 'http://127.0.0.1:1234', 'http://localhost.evil.example:' + PORT]) {
      const r = await req('/api/submit', { token: token(), origin, method: 'POST', body: { target: 'x' } });
      assert.equal(r.status, 403, origin);
    }
  });

  await step('a foreign Host header gets 403 (DNS rebinding)', async () => {
    const http = await import('node:http');
    const status = await new Promise((res, rej) => http.get({ host: '127.0.0.1', port: PORT, path: '/api/state', headers: { host: 'evil.example', 'x-cad-markup-token': token() } }, r => { r.resume(); res(r.statusCode); }).on('error', rej));
    assert.equal(status, 403);
  });

  await step('the token header from before the rename is still accepted', async () => {
    const r = await fetch(BASE + '/api/state', { headers: { 'x-cad-sketch-token': token() } });
    assert.equal(r.status, 200);
  });

  await step('/api/show refuses non-model files', async () => {
    const txt = path.join(DATA, 'secret.txt'); fs.writeFileSync(txt, 'secret');
    const r = await req('/api/show', { token: token(), method: 'POST', body: { parts: [{ path: txt }] } });
    assert.equal(r.status, 500); assert.match((await r.json()).error, /unsupported format/);
  });

  await step('/api/show refuses symbolic links', async () => {
    const link = path.join(DATA, 'link.stl');
    try { fs.symlinkSync(path.join(DATA, 'secret.txt'), link, 'file'); }
    catch (e) { if (e.code === 'EPERM') { console.log('      (this account may not create symlinks; on Windows turn on Developer Mode)'); return SKIP; } throw e; }
    const r = await req('/api/show', { token: token(), method: 'POST', body: { parts: [{ path: link }] } });
    assert.equal(r.status, 500); assert.match((await r.json()).error, /symbolic link/);
  });

  await step('the app (token + own Origin) submits, wait_for_markup receives it', async () => {
    const st = await (await req('/api/state', { token: token(), origin: ORIGIN })).json();
    sidA = st.sessions.find(s => s.name === 'Session A')?.id;
    assert.ok(sidA, 'session A registered');
    const waiting = A.client.callTool({ name: 'wait_for_markup', arguments: { timeout_seconds: 30 } }, undefined, { timeout: 60_000 });
    await new Promise(r => setTimeout(r, 1500));
    const r = await req('/api/submit', { token: token(), origin: ORIGIN, method: 'POST', body: {
      target: sidA, message: 'Fillet the top edge', model: { title: 'Smoke', units: 'mm', up: 'z' },
      annotations: [{ n: 1, type: 'pin', intent: 'change', body: 'Tetra', point: [2, 2, 2], normal: [0.577, 0.577, 0.577], note: '1 mm fillet' }],
    } });
    assert.equal(r.status, 200);
    assert.equal((await r.json()).delivered, true);
    const got = text(await waiting);
    assert.match(got, /Fillet the top edge/); assert.match(got, /#1 PIN \[change\] on body "Tetra" at \(2, 2, 2\)/);
  });

  await step('second session registers with the same hub', async () => {
    await B.client.connect(B.transport);
    await B.client.callTool({ name: 'get_markup', arguments: {} });
    const st = await (await req('/api/state', { token: token() })).json();
    assert.deepEqual(st.sessions.map(s => s.name).sort(), ['Session A', 'Session B']);
  });

  await step('hub owner exits: the other session takes over with a new token', async () => {
    const before = token();
    await A.client.close();
    await new Promise(r => setTimeout(r, 500));
    const r = await B.client.callTool({ name: 'reply_in_app', arguments: { text: 'still here' } });
    assert.match(text(r), /Posted/);
    assert.notEqual(token(), before);
    assert.equal((await req('/api/state', { token: before })).status, 403, 'old token is dead');
    const st = await (await req('/api/state', { token: token() })).json();
    assert.equal(st.model.title, 'Smoke', 'model restored after takeover');
  });
  await step('sketchbook sheets reach the agent as 2D entities in mm', async () => {
    const st = await (await req('/api/state', { token: token() })).json();
    const sidB = st.sessions.find(x => x.name === 'Session B')?.id;
    assert.ok(sidB, 'session B registered');
    const r = await req('/api/submit', { token: token(), origin: ORIGIN, method: 'POST', body: {
      target: sidB, message: 'New clip idea', annotations: [],
      sheets: [{ n: 1, name: 'Clip', units: 'mm', entities: [
        { n: 1, type: 'rect', intent: 'add', corner1: [0, 0], corner2: [20, 10], width: 20, height: 10, center: [10, 5] },
        { n: 2, type: 'circle', intent: 'remove', center: [10, 5], diameter: 4 },
        { n: 3, type: 'text', intent: 'note', at: [0, 12], text: 'snap fit here', height: 3 },
      ] }],
    } });
    assert.equal(r.status, 200);
    const got = text(await B.client.callTool({ name: 'get_markup', arguments: {} }));
    assert.match(got, /Sketchbook sheet 1 "Clip"/);
    assert.ok(got.includes('S1#1 RECTANGLE [add] 20.00 × 10.00 mm'), 'rectangle');
    assert.ok(got.includes('S1#2 CIRCLE [remove] Ø4.00 mm at (10, 5)'), 'circle');
    assert.ok(got.includes('S1#3 TEXT [note] "snap fit here"'), 'text');
    assert.doesNotMatch(got, /No annotations drawn/);
  });
  await step('the hub owner exits when its agent closes stdin (no stray process holding the port)', async () => {
    const { spawn } = await import('node:child_process');
    const port = PORT + 1, data = fs.mkdtempSync(path.join(os.tmpdir(), 'cad-markup-smoke-'));
    const env = { ...process.env, CAD_MARKUP_PORT: String(port), CAD_MARKUP_DATA: data, CAD_MARKUP_NO_BROWSER: '1' };
    const child = spawn(process.execPath, [path.join(ROOT, 'server.mjs')], { env, stdio: ['pipe', 'ignore', 'ignore'] });
    let up = false;
    for (let i = 0; i < 40 && !up; i++) { await new Promise(r => setTimeout(r, 150)); up = await fetch(`http://127.0.0.1:${port}/`).then(r => r.ok, () => false); }
    assert.ok(up, 'it started the hub');
    assert.equal(child.exitCode, null, 'still running while the agent is connected');
    const exited = new Promise(r => child.once('exit', r));
    child.stdin.end();
    const code = await Promise.race([exited, new Promise(r => setTimeout(() => r('timeout'), 5000))]);
    if (code === 'timeout') child.kill();
    fs.rmSync(data, { recursive: true, force: true });
    assert.equal(code, 0);
  });
} finally {
  await A.client.close().catch(() => {});
  await B.client.close().catch(() => {});
  await new Promise(r => setTimeout(r, 300));
  fs.rmSync(DATA, { recursive: true, force: true });
  const n = (k) => results.filter(r => r[0] === k).length;
  console.log(`\n${n('ok  ')} passed, ${n('FAIL')} failed, ${n('skip')} skipped`);
}
