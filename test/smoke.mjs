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
// Sessions started from the app run this instead of Claude Code (no login, no credits).
const FAKE_CLAUDE = path.join(ROOT, 'test', 'fake-claude.mjs');
const FAKE_CLAUDE_LOG = path.join(DATA, 'fake-claude.log');
const fakeRuns = () => fs.readFileSync(FAKE_CLAUDE_LOG, 'utf8').trim().split('\n').map(l => JSON.parse(l));
async function until(fn, what, ms = 10_000) {
  for (const t0 = Date.now(); ;) {
    const v = await fn();
    if (v) return v;
    if (Date.now() - t0 > ms) throw new Error(`timed out waiting for ${what}`);
    await new Promise(r => setTimeout(r, 100));
  }
}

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
  const env = { ...process.env, [P + 'PORT']: String(PORT), [P + 'DATA']: DATA, [P + 'NO_BROWSER']: '1', [P + 'SESSION_NAME']: name,
    [P + 'CLAUDE']: FAKE_CLAUDE, FAKE_CLAUDE_LOG, [P + 'DESKTOP_FILE']: path.join(DATA, 'desktop.json') };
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
    for (const [p, method] of [['/api/state'], ['/api/submit', 'POST'], ['/api/show', 'POST'], ['/events'], ['/api/ping'], ['/api/wait?session=x&timeout=1'],
      ['/api/chats', 'POST'], ['/api/chats/action', 'POST'], ['/api/permission', 'POST']]) {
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
    assert.match(got, /reply_in_app, then call wait_for_markup again/, 'the agent is told to keep the chat going');
  });

  await step('a message to a session that is not listening is queued, with a note in the thread', async () => {
    const r = await req('/api/submit', { token: token(), origin: ORIGIN, method: 'POST', body: { target: sidA, message: 'are you there?' } });
    assert.equal((await r.json()).delivered, false);
    const st = await (await req('/api/state', { token: token() })).json();
    const last = st.messages.at(-1);
    assert.equal(last.from, 'note'); assert.match(last.text, /Queued\. Session A isn't listening/);
    assert.match(text(await A.client.callTool({ name: 'get_markup', arguments: {} })), /are you there\?/);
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
  let chatId;
  const state = async () => (await req('/api/state', { token: token() })).json();
  const chatMsgs = async () => (await state()).messages.filter(m => m.sessionId === chatId);
  const say = (message) => req('/api/submit', { token: token(), origin: ORIGIN, method: 'POST', body: { target: chatId, message } });

  await step('the app starts a Claude Code session; its reply streams into the sidebar', async () => {
    const bad = await req('/api/chats', { token: token(), origin: ORIGIN, method: 'POST', body: { name: 'x', cwd: path.join(DATA, 'no-such-folder') } });
    assert.equal(bad.status, 400);
    const r = await req('/api/chats', { token: token(), origin: ORIGIN, method: 'POST', body: { name: 'App chat', cwd: DATA } });
    assert.equal(r.status, 200);
    chatId = (await r.json()).chat.id;
    const s = (await state()).sessions.find(x => x.id === chatId);
    assert.equal(s.kind, 'app'); assert.equal(s.running, false);
    assert.match(s.resume, new RegExp(`claude --resume ${chatId}`));
    assert.equal((await (await say('hello there')).json()).delivered, true);
    await until(async () => (await chatMsgs()).some(m => m.from === 'claude' && m.text === 'Echo: hello there' && !m.streaming), 'the reply');
    const run = fakeRuns().at(-1);
    assert.equal(run.args[run.args.indexOf('--session-id') + 1], chatId);
    for (const a of ['-p', '--include-partial-messages', '--append-system-prompt']) assert.ok(run.args.includes(a), a);
    assert.deepEqual(run.args.slice(run.args.indexOf('--permission-prompt-tool'), run.args.indexOf('--permission-prompt-tool') + 2), ['--permission-prompt-tool', 'stdio']);
    assert.ok(run.args.includes('acceptEdits'), 'file edits auto-accepted by default');
    assert.equal(run.chatId, chatId, 'its CAD Markup tools act as this chat');
    assert.equal(path.resolve(run.cwd), path.resolve(DATA));
  });

  await step('a permission prompt is answered in the app', async () => {
    await say('run something, tool please');
    const ask = await until(async () => (await chatMsgs()).find(m => m.from === 'permission' && m.state === 'pending'), 'the permission card');
    assert.equal(ask.tool, 'Bash'); assert.equal(ask.detail, 'echo hi');
    const r = await req('/api/permission', { token: token(), origin: ORIGIN, method: 'POST', body: { sessionId: chatId, requestId: ask.requestId, allow: true } });
    assert.equal(r.status, 200);
    await until(async () => (await chatMsgs()).some(m => m.from === 'claude' && m.text === 'allowed'), 'the answer after allowing');
    const msgs = await chatMsgs();
    assert.equal(msgs.find(m => m.id === ask.id).state, 'allowed');
    assert.ok(msgs.some(m => m.from === 'tool' && m.text === 'Bash: echo hi'), 'tool step shown');
    const again = await req('/api/permission', { token: token(), origin: ORIGIN, method: 'POST', body: { sessionId: chatId, requestId: ask.requestId, allow: true } });
    assert.equal(again.status, 409, 'answered requests cannot be answered twice');
  });

  await step('a closed app session resumes the same conversation on the next message', async () => {
    const r = await req('/api/chats/action', { token: token(), origin: ORIGIN, method: 'POST', body: { id: chatId, action: 'close' } });
    assert.match((await r.json()).resume, /claude --resume/);
    await until(async () => (await state()).sessions.find(x => x.id === chatId)?.running === false, 'the process to stop');
    await say('again');
    await until(async () => (await chatMsgs()).some(m => m.text === 'Echo: again'), 'the resumed reply');
    const run = fakeRuns().at(-1);
    assert.equal(run.args[run.args.indexOf('--resume') + 1], chatId);
    assert.ok(!run.args.includes('--session-id'));
  });

  await step('app sessions and the conversation are saved for the next hub', async () => {
    await new Promise(r => setTimeout(r, 600));
    const chats = JSON.parse(fs.readFileSync(path.join(DATA, 'chats.json'), 'utf8'));
    assert.equal(chats.find(c => c.id === chatId)?.started, true);
    const saved = JSON.parse(fs.readFileSync(path.join(DATA, 'messages.json'), 'utf8'));
    assert.ok(saved.some(m => m.text === 'Echo: again'));
    await req('/api/chats/action', { token: token(), origin: ORIGIN, method: 'POST', body: { id: chatId, action: 'remove' } });
    assert.ok(!(await state()).sessions.some(x => x.id === chatId), 'removed from the list');
  });

  await step('cad_* tools forward to the desktop app (and say so when it is not running)', async () => {
    const off = text(await B.client.callTool({ name: 'cad_read', arguments: {} }));
    assert.match(off, /desktop app is not running/);
    // A stand-in for the desktop app's relay: checks the token and echoes the call.
    const http = await import('node:http');
    const calls = [];
    const srv = http.createServer(async (req, res) => {
      let body = '';
      for await (const c of req) body += c;
      if (req.headers.authorization !== 'Bearer t0k') { res.writeHead(403); return res.end(); }
      const b = JSON.parse(body);
      calls.push(b);
      res.writeHead(200, { 'content-type': 'application/json' });
      res.end(JSON.stringify(b.tool === 'cad_view' ? { text: 'view', image: 'iVBORw0KGgo=' } : { text: `did ${b.tool} ${JSON.stringify(b.args)}` }));
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    fs.writeFileSync(path.join(DATA, 'desktop.json'), JSON.stringify({ port: srv.address().port, token: 't0k' }));
    try {
      const r = text(await B.client.callTool({ name: 'cad_edit', arguments: { ops: [{ op: 'param', name: 'w', value: 50 }], summary: 'wider' } }));
      assert.match(r, /did cad_edit .*"op":"param"/);
      assert.equal(calls[0].name, 'Session B', 'the app sees which session is calling');
      const v = await B.client.callTool({ name: 'cad_view', arguments: { view: 'iso' } });
      assert.equal(v.content[1].type, 'image');
    } finally {
      srv.close();
      fs.rmSync(path.join(DATA, 'desktop.json'));
    }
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
