#!/usr/bin/env node
// CAD Markup — MCP bridge + local hub.
//
// Every Claude Code session that has this MCP server configured spawns one copy
// of this process (stdio). The first copy also becomes the "hub": a tiny HTTP
// server on 127.0.0.1 that serves the 3D markup app and routes submissions to
// the session the user picks in the app. Later copies find the hub and just
// register their session with it. If the hub process exits, the next tool call
// from any session takes over the port.

import http from 'node:http';
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import crypto from 'node:crypto';
import { spawn, spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import { StdioServerTransport } from '@modelcontextprotocol/sdk/server/stdio.js';
import { z } from 'zod';
import { AppChat, findClaude, cleanEnv, toolSummary } from './chat.mjs';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
// Settings are CAD_MARKUP_*; the old CAD_SKETCH_* names (before the rename) still work.
const env = (k) => process.env[`CAD_MARKUP_${k}`] ?? process.env[`CAD_SKETCH_${k}`];
const PORT = Number(env('PORT') || 4317);
const HOST = '127.0.0.1';
const BASE = `http://${HOST}:${PORT}`;
// Run from a clone: data/ next to this file. Run via npx (inside node_modules): ~/.cad-markup
// (or ~/.cad-sketch if that exists from before the rename and ~/.cad-markup doesn't).
function npxDataDir() {
  const dir = path.join(os.homedir(), '.cad-markup'), old = path.join(os.homedir(), '.cad-sketch');
  return !fs.existsSync(dir) && fs.existsSync(old) ? old : dir;
}
const DATA = env('DATA') || (__dirname.split(path.sep).includes('node_modules') ? npxDataDir() : path.join(__dirname, 'data'));
const PUBLIC = path.join(__dirname, 'public');
const TOKEN_FILE = path.join(DATA, `hub-${PORT}.token`);
const ALLOWED_ORIGINS = new Set([`http://127.0.0.1:${PORT}`, `http://localhost:${PORT}`]);
const MODEL_EXTS = ['.stl', '.obj', '.glb', '.gltf', '.3mf'];
const APP_ID = 'cad-markup';
const APP_IDS = [APP_ID, 'cad-sketch']; // a hub from before the rename is still ours
const log = (...a) => console.error('[cad-markup]', ...a); // never stdout (MCP uses it)

// ───────────────────────────── Hub ─────────────────────────────

const hub = {
  sessions: new Map(),   // id -> {id, name, cwd, lastSeen, waiting}
  queues: new Map(),     // sessionId -> [submission]
  waiters: new Map(),    // sessionId -> [{res, timer}]
  sse: new Set(),
  model: null,           // {id, title, up, units, parts:[{name,url,format}], sessionId, ts}
  messages: [],          // [{id, from:'claude'|'you'|'tool'|'permission'|'note', sessionId, text, ts, ...}]
  chats: new Map(),      // id -> AppChat (Claude Code sessions started from the app)
  latest: new Map(),     // sessionId -> last submission
};

const MIME = {
  '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8',
  '.json': 'application/json', '.png': 'image/png', '.jpg': 'image/jpeg',
  '.svg': 'image/svg+xml', '.stl': 'model/stl', '.obj': 'text/plain',
  '.glb': 'model/gltf-binary', '.gltf': 'model/gltf+json', '.3mf': 'model/3mf',
};

function sendJson(res, code, obj) {
  res.writeHead(code, { 'content-type': 'application/json', 'cache-control': 'no-store' });
  res.end(JSON.stringify(obj));
}

async function readBody(req, limit = 80 * 1024 * 1024) {
  const chunks = []; let n = 0;
  for await (const c of req) { n += c.length; if (n > limit) throw new Error('body too large'); chunks.push(c); }
  const s = Buffer.concat(chunks).toString('utf8');
  return s ? JSON.parse(s) : {};
}

// Two kinds of sessions: "bridge" = an agent session the user started elsewhere (Claude
// Code, Codex...) that connected through this MCP server; "app" = a Claude Code session
// started from the app and run by the hub (chat.mjs).
function liveSessions() {
  const now = Date.now();
  for (const [id, s] of hub.sessions) if (now - s.lastSeen > 45_000) hub.sessions.delete(id);
  const bridges = [...hub.sessions.values()].filter(s => !hub.chats.has(s.id)).map(s => ({
    id: s.id, name: s.name, cwd: s.cwd, kind: 'bridge',
    waiting: (hub.waiters.get(s.id) || []).length > 0,
    queued: (hub.queues.get(s.id) || []).length,
  }));
  return [...bridges, ...[...hub.chats.values()].map(chatInfo)];
}

function chatInfo(c) {
  return { id: c.id, name: c.name, cwd: c.cwd, kind: 'app', busy: c.busy, running: c.running, autoEdits: c.autoEdits, resume: resumeCommand(c) };
}

// How to open the same conversation in a terminal.
function resumeCommand(c) {
  const q = process.platform === 'win32' ? `"${c.cwd}"` : `'${c.cwd.replaceAll("'", "'\\''")}'`;
  return `cd ${q} ${process.platform === 'win32' ? ';' : '&&'} claude --resume ${c.id}`;
}

function publicState() {
  return { sessions: liveSessions(), model: hub.model, messages: hub.messages.slice(-200) };
}

// ── Conversation log (all sessions), saved so it survives a hub takeover ──
const KEEP_MESSAGES = 500;
let saveTimer = null;
function saveSoon() { clearTimeout(saveTimer); saveTimer = setTimeout(saveHubData, 400); }
async function saveHubData() {
  try {
    await fsp.mkdir(DATA, { recursive: true });
    const chats = [...hub.chats.values()].map(c => ({ id: c.id, name: c.name, cwd: c.cwd, autoEdits: c.autoEdits, started: c.started, created: c.created }));
    await fsp.writeFile(path.join(DATA, 'chats.json'), JSON.stringify(chats, null, 2));
    await fsp.writeFile(path.join(DATA, 'messages.json'), JSON.stringify(hub.messages.slice(-KEEP_MESSAGES)));
  } catch (e) { log('could not save the conversation:', e.message); }
}
async function loadHubData() {
  try { for (const rec of JSON.parse(await fsp.readFile(path.join(DATA, 'chats.json'), 'utf8'))) hub.chats.set(rec.id, makeChat(rec)); } catch { /* none yet */ }
  try {
    hub.messages = JSON.parse(await fsp.readFile(path.join(DATA, 'messages.json'), 'utf8'));
    for (const m of hub.messages) { if (m.state === 'pending') m.state = 'expired'; delete m.streaming; }
  } catch { /* none yet */ }
}
function sessionName(id) { return hub.chats.get(id)?.name || hub.sessions.get(id)?.name; }
function post(m) {
  const msg = { id: crypto.randomUUID(), ts: Date.now(), sessionName: sessionName(m.sessionId), ...m };
  hub.messages.push(msg);
  if (hub.messages.length > 2 * KEEP_MESSAGES) hub.messages.splice(0, hub.messages.length - KEEP_MESSAGES);
  broadcast('message', msg); saveSoon();
  return msg;
}
function patch(msg, change) { Object.assign(msg, change); broadcast('message-update', { id: msg.id, ...change }); saveSoon(); }

// ── Sessions started from the app ──
const CHAT_PROMPT = 'You are running inside the CAD Markup app: the user talks to you in its sidebar, next to the 3D model, and your text replies are shown there (markdown is fine). Their messages may include markup drawn on the model (pins, strokes, arrows, sketches) with coordinates in mm. In this session you do not need wait_for_markup or reply_in_app: just answer. After you change the model, export it again and call show_model so the user sees the result. Act first instead of asking, say which assumptions you made, and keep replies short.';
const LOGIN_HINT = "Sessions started from CAD Markup use Claude Code's own login. Open a terminal, run `claude`, type /login once, then send your message again.";
let claudeExe;
function claudeCommand() { if (claudeExe === undefined) claudeExe = findClaude(env('CLAUDE')); return claudeExe; }

// Give the session this MCP server unless the user's Claude Code config already has it.
function needsOwnMcp(cwd) {
  const found = [];
  try {
    const cfg = JSON.parse(fs.readFileSync(path.join(process.env.CLAUDE_CONFIG_DIR || os.homedir(), '.claude.json'), 'utf8'));
    found.push(cfg.mcpServers);
    for (const [dir, p] of Object.entries(cfg.projects || {})) if (path.resolve(dir) === path.resolve(cwd)) found.push(p.mcpServers);
  } catch { /* no config */ }
  try { found.push(JSON.parse(fs.readFileSync(path.join(cwd, '.mcp.json'), 'utf8')).mcpServers); } catch { /* none */ }
  return !/cad-markup|cad-sketch|CADSketch/i.test(JSON.stringify(found));
}

function permissionDetail(input) {
  const s = (v, n) => String(v ?? '').slice(0, n);
  if (input.command) return s(input.command, 2000);
  if (input.file_path && ('old_string' in input || 'new_string' in input)) return `${input.file_path}\n- ${s(input.old_string, 600)}\n+ ${s(input.new_string, 600)}`;
  if (input.file_path && 'content' in input) return `${input.file_path}\n${s(input.content, 800)}`;
  return JSON.stringify(input, null, 1).slice(0, 1500);
}

function makeChat(rec) {
  const chat = new AppChat({
    ...rec,
    claude: claudeCommand(),
    env: cleanEnv(process.env, { CAD_MARKUP_PORT: String(PORT), CAD_MARKUP_DATA: DATA, CAD_MARKUP_CHAT_ID: rec.id, CAD_MARKUP_SESSION_NAME: rec.name, CAD_MARKUP_NO_BROWSER: '1' }),
    systemPrompt: CHAT_PROMPT,
    mcpConfig: needsOwnMcp(rec.cwd) ? { mcpServers: { 'cad-markup': { command: process.execPath, args: [path.join(__dirname, 'server.mjs')] } } } : undefined,
  });
  let live = null;  // the reply currently streaming in
  const endLive = () => { if (live) { patch(live, { streaming: false }); live = null; } };
  const expire = () => { for (const m of hub.messages) if (m.sessionId === chat.id && m.state === 'pending') patch(m, { state: 'expired' }); };
  chat.on('delta', (t) => {
    if (!live) live = post({ from: 'claude', sessionId: chat.id, text: '', streaming: true });
    live.text += t;
    broadcast('delta', { id: live.id, text: t });
  });
  chat.on('text', (t) => {
    if (live) { patch(live, { text: t, streaming: false }); live = null; }
    else post({ from: 'claude', sessionId: chat.id, text: t });
    if (/Failed to authenticate|not logged in|run \/login|Invalid API key/i.test(t)) post({ from: 'note', sessionId: chat.id, text: LOGIN_HINT });
  });
  chat.on('tool', ({ id, name, input }) => { endLive(); post({ from: 'tool', sessionId: chat.id, toolUseId: id, tool: name, text: toolSummary(name, input) }); });
  chat.on('tool-error', ({ id, text }) => {
    const m = hub.messages.findLast(x => x.toolUseId === id);
    if (m) patch(m, { error: String(text).slice(0, 300) });
  });
  chat.on('permission', ({ requestId, tool, input }) => {
    endLive();
    post({ from: 'permission', sessionId: chat.id, requestId, tool, text: toolSummary(tool, input), detail: permissionDetail(input), state: 'pending' });
  });
  chat.on('busy', (b) => { if (!b) { endLive(); expire(); } broadcast('state'); });
  chat.on('started', saveSoon);
  chat.on('error', (msg) => post({ from: 'note', sessionId: chat.id, text: msg }));
  chat.on('exit', () => { endLive(); expire(); broadcast('state'); });
  return chat;
}

// Markup -> message content for an app session. A plain chat message stays plain text
// (no screenshots: they cost tokens and add nothing when nothing was drawn).
async function chatContent(s) {
  if (!s.annotations.length && !(s.sheets || []).length && !s.section) return [{ type: 'text', text: s.message || '(empty message)' }];
  return (await submissionContent(s)).map(c => c.type === 'image'
    ? { type: 'image', source: { type: 'base64', media_type: c.mimeType, data: c.data } }
    : { type: 'text', text: c.text });
}

function broadcast(type, data = {}) {
  const msg = `event: ${type}\ndata: ${JSON.stringify(data)}\n\n`;
  for (const res of hub.sse) res.write(msg);
}

function upsertSession({ id, name, cwd }) {
  const prev = hub.sessions.get(id);
  hub.sessions.set(id, { id, name: name || prev?.name || 'Claude session', cwd: cwd || prev?.cwd || '', lastSeen: Date.now() });
  if (!prev || prev.name !== name) broadcast('state');
}

function deliver(sessionId, submission) {
  hub.latest.set(sessionId, submission);
  const waiters = hub.waiters.get(sessionId) || [];
  if (waiters.length) {
    const w = waiters.shift();
    clearTimeout(w.timer);
    sendJson(w.res, 200, { submission });
    submission.deliveredAt = Date.now();
  } else {
    const q = hub.queues.get(sessionId) || [];
    q.push(submission);
    hub.queues.set(sessionId, q);
  }
  broadcast('state');
}

// Keep local copies small: models are re-exported from CAD on demand, so only the newest few are kept.
const KEEP_MODELS = Number(env('KEEP_MODELS') || 3);
const KEEP_SUBMISSIONS = Number(env('KEEP_SUBMISSIONS') || 30);
async function pruneDir(dir, keep) {
  try {
    const names = (await fsp.readdir(dir, { withFileTypes: true })).filter(d => d.isDirectory()).map(d => d.name).sort();  // ISO timestamps sort by age
    for (const n of names.slice(0, Math.max(0, names.length - keep))) {
      if (hub.model && hub.model.id === n) continue;
      await fsp.rm(path.join(dir, n), { recursive: true, force: true });
    }
  } catch { /* nothing to prune */ }
}

// Dependencies may sit in this package's node_modules (clone) or be hoisted next to it (npx).
function pkgDir(name) {
  for (let d = __dirname; ; d = path.dirname(d)) {
    const c = path.join(d, 'node_modules', name);
    if (fs.existsSync(path.join(c, 'package.json'))) return c;
    if (path.dirname(d) === d) return path.join(__dirname, 'node_modules', name);
  }
}
const VENDOR = { three: pkgDir('three'), bvh: pkgDir('three-mesh-bvh') };

// ── Access control ──
// The hub listens on 127.0.0.1, but any web page open in the user's browser can still
// send requests to it. So every API call must carry a random token that changes with
// each hub start: bridges read it from a file only this user can read, the app gets it
// embedded in index.html (which other origins cannot read), and requests a browser
// marks as coming from another origin are refused outright.
let hubToken = null;

function writeTokenFile(token) {
  fs.mkdirSync(DATA, { recursive: true, mode: 0o700 });
  const tmp = `${TOKEN_FILE}.${process.pid}.tmp`;
  fs.writeFileSync(tmp, token, { mode: 0o600 });
  if (process.platform === 'win32') {
    // POSIX modes mean little on Windows: drop inherited ACLs, grant only this user.
    try { spawnSync('icacls', [tmp, '/inheritance:r', '/grant:r', `${os.userInfo().username}:F`], { stdio: 'ignore', windowsHide: true }); } catch { /* best effort */ }
  }
  fs.renameSync(tmp, TOKEN_FILE);
}

function readToken() {
  if (hubToken) return hubToken;
  try { return fs.readFileSync(TOKEN_FILE, 'utf8').trim(); } catch { return ''; }
}

function tokenOk(given) {
  if (!hubToken || typeof given !== 'string' || given.length !== hubToken.length) return false;
  return crypto.timingSafeEqual(Buffer.from(given), Buffer.from(hubToken));
}

function safeJoin(root, rel) {
  const p = path.normalize(path.join(root, rel));
  return p.startsWith(root) ? p : null;
}

async function serveFile(res, file) {
  try {
    const st = await fsp.stat(file);
    if (!st.isFile()) throw new Error('not file');
    res.writeHead(200, { 'content-type': MIME[path.extname(file).toLowerCase()] || 'application/octet-stream', 'content-length': st.size, 'cache-control': 'no-store' });
    fs.createReadStream(file).pipe(res);
  } catch { res.writeHead(404); res.end('not found'); }
}

function forbid(res, why) {
  res.writeHead(403, { 'content-type': 'application/json', 'cache-control': 'no-store' });
  res.end(JSON.stringify({ error: `forbidden: ${why}` }));
}

async function serveIndex(res) {
  const html = (await fsp.readFile(path.join(PUBLIC, 'index.html'), 'utf8')).replace('{{HUB_TOKEN}}', hubToken);
  res.writeHead(200, { 'content-type': MIME['.html'], 'cache-control': 'no-store', 'referrer-policy': 'no-referrer' });
  res.end(html);
}

async function handle(req, res) {
  const url = new URL(req.url, BASE);
  const p = url.pathname;

  // Host check blocks DNS rebinding; Origin check blocks other sites' pages (browsers
  // send Origin on cross-origin POSTs and fetches); the token is required for
  // everything that reads or changes state.
  const host = (req.headers.host || '').split(':')[0];
  if (!['127.0.0.1', 'localhost'].includes(host)) return forbid(res, 'bad host');
  const origin = req.headers.origin;
  if (origin !== undefined && !ALLOWED_ORIGINS.has(origin)) return forbid(res, 'foreign origin');
  if (p.startsWith('/api/') || p === '/events' || p.startsWith('/models/')) {
    if (!tokenOk(req.headers['x-cad-markup-token'] || req.headers['x-cad-sketch-token'] || url.searchParams.get('token'))) return forbid(res, 'missing or wrong token');
  }

  try {
    // ── bridge API ──
    if (p === '/api/ping') return sendJson(res, 200, { app: APP_ID, pid: process.pid });

    if (p === '/api/sessions/heartbeat' && req.method === 'POST') {
      upsertSession(await readBody(req));
      return sendJson(res, 200, { ok: true });
    }

    if (p === '/api/show' && req.method === 'POST') {
      const b = await readBody(req);
      const id = new Date().toISOString().replace(/[:.]/g, '-') + '-' + crypto.randomBytes(2).toString('hex');
      const dir = path.join(DATA, 'models', id);
      await fsp.mkdir(dir, { recursive: true });
      const parts = [];
      for (const [i, part] of (b.parts || []).entries()) {
        const src = path.resolve(String(part.path || ''));
        const ext = path.extname(src).toLowerCase();
        if (!MODEL_EXTS.includes(ext)) throw new Error(`unsupported format (use ${MODEL_EXTS.join(' ')}): ${src}`);
        const st = await fsp.lstat(src);
        if (st.isSymbolicLink()) throw new Error(`refusing a symbolic link: ${src}`);
        if (!st.isFile()) throw new Error(`not a regular file: ${src}`);
        const fname = `${i}${ext}`;
        await fsp.copyFile(src, path.join(dir, fname));
        parts.push({ name: part.name || path.basename(src, ext), url: `/models/${id}/${fname}`, format: ext.slice(1) });
      }
      if (!parts.length) throw new Error('no parts given');
      hub.model = { id, title: b.title || parts[0].name, up: b.up || 'z', units: 'mm', parts, sessionId: b.sessionId, ts: Date.now() };
      await fsp.writeFile(path.join(dir, 'model.json'), JSON.stringify(hub.model, null, 2));
      await pruneDir(path.join(DATA, 'models'), KEEP_MODELS);
      broadcast('model', hub.model);
      return sendJson(res, 200, { model: hub.model, viewers: hub.sse.size });
    }

    if (p === '/api/wait') {
      const sid = url.searchParams.get('session');
      const timeout = Math.min(Number(url.searchParams.get('timeout') || 600), 3600) * 1000;
      const q = hub.queues.get(sid) || [];
      if (q.length) { const s = q.shift(); s.deliveredAt = Date.now(); broadcast('state'); return sendJson(res, 200, { submission: s }); }
      const list = hub.waiters.get(sid) || [];
      const w = { res, timer: setTimeout(() => {
        const l = hub.waiters.get(sid) || []; const i = l.indexOf(w); if (i >= 0) l.splice(i, 1);
        sendJson(res, 200, { timeout: true }); broadcast('state');
      }, timeout) };
      list.push(w); hub.waiters.set(sid, list);
      req.on('close', () => { const l = hub.waiters.get(sid) || []; const i = l.indexOf(w); if (i >= 0) { l.splice(i, 1); clearTimeout(w.timer); broadcast('state'); } });
      broadcast('state');
      return;
    }

    if (p === '/api/latest') {
      const sid = url.searchParams.get('session');
      const q = hub.queues.get(sid) || [];
      if (q.length) { const s = q.shift(); s.deliveredAt = Date.now(); broadcast('state'); return sendJson(res, 200, { submission: s, fresh: true }); }
      return sendJson(res, 200, { submission: hub.latest.get(sid) || null, fresh: false });
    }

    if (p === '/api/reply' && req.method === 'POST') {
      const b = await readBody(req);
      post({ from: 'claude', sessionId: b.sessionId, text: String(b.text || '') });
      return sendJson(res, 200, { ok: true, viewers: hub.sse.size });
    }

    // ── app API ──
    if (p === '/api/state') return sendJson(res, 200, publicState());

    if (p === '/events') {
      res.writeHead(200, { 'content-type': 'text/event-stream', 'cache-control': 'no-store', connection: 'keep-alive' });
      res.write(`event: hello\ndata: {}\n\n`);
      hub.sse.add(res);
      const ka = setInterval(() => res.write(': ka\n\n'), 20_000);
      req.on('close', () => { clearInterval(ka); hub.sse.delete(res); });
      return;
    }

    if (p === '/api/submit' && req.method === 'POST') {
      const b = await readBody(req);
      const sid = b.target;
      const chat = hub.chats.get(sid);
      if (!chat && !hub.sessions.has(sid)) return sendJson(res, 409, { error: 'That Claude session is no longer connected.' });
      const id = new Date().toISOString().replace(/[:.]/g, '-');
      const dir = path.join(DATA, 'submissions', id);
      await fsp.mkdir(dir, { recursive: true });
      const images = [];
      for (const img of b.images || []) {
        const m = /^data:(image\/(png|jpeg));base64,(.*)$/s.exec(img.dataUrl || '');
        if (!m) continue;
        const file = path.join(dir, `${img.name.replace(/[^\w-]/g, '_')}.${m[2] === 'jpeg' ? 'jpg' : 'png'}`);
        await fsp.writeFile(file, Buffer.from(m[3], 'base64'));
        images.push({ name: img.name, path: file, mimeType: m[1], caption: img.caption || '' });
      }
      const submission = {
        id, dir, ts: Date.now(), sessionId: sid,
        message: String(b.message || ''), model: b.model || null, camera: b.camera || null,
        annotations: b.annotations || [], planes: b.planes || [], section: b.section || null,
        sheets: Array.isArray(b.sheets) ? b.sheets : [], images,
      };
      await fsp.writeFile(path.join(dir, 'markup.json'), JSON.stringify({ ...submission, images: images.map(i => ({ ...i })) }, null, 2));
      await pruneDir(path.join(DATA, 'submissions'), KEEP_SUBMISSIONS);
      post({ from: 'you', sessionId: sid, text: submission.message, count: submission.annotations.length + submission.sheets.reduce((n, sh) => n + (sh.entities?.length || 0), 0) });
      if (chat) {
        hub.latest.set(sid, submission);
        try { chat.send(await chatContent(submission)); }
        catch (e) { post({ from: 'note', sessionId: sid, text: e.message }); return sendJson(res, 200, { ok: true, id, delivered: false, error: e.message }); }
        broadcast('state');
        return sendJson(res, 200, { ok: true, id, delivered: true });
      }
      const waiting = (hub.waiters.get(sid) || []).length > 0;
      deliver(sid, submission);
      if (!waiting) post({ from: 'note', sessionId: sid, text: `Queued. ${sessionName(sid) || 'This session'} isn't listening right now; it gets this the next time it checks CAD Markup (in that session, say "check CAD Markup").` });
      return sendJson(res, 200, { ok: true, id, delivered: waiting });
    }

    // ── sessions started from the app ──
    if (p === '/api/chats' && req.method === 'POST') {
      const b = await readBody(req);
      const cwd = path.resolve(String(b.cwd || '').trim() || os.homedir());
      let st;
      try { st = await fsp.stat(cwd); } catch { return sendJson(res, 400, { error: `folder not found: ${cwd}` }); }
      if (!st.isDirectory()) return sendJson(res, 400, { error: `not a folder: ${cwd}` });
      if (!claudeCommand()) return sendJson(res, 400, { error: 'Claude Code was not found on this computer. Install it (npm install -g @anthropic-ai/claude-code) or set CAD_MARKUP_CLAUDE to its path.' });
      const rec = { id: crypto.randomUUID(), name: String(b.name || '').trim().slice(0, 80) || 'CAD chat', cwd, autoEdits: b.autoEdits !== false, started: false, created: Date.now() };
      const chat = makeChat(rec);
      hub.chats.set(rec.id, chat);
      saveSoon(); broadcast('state');
      return sendJson(res, 200, { chat: chatInfo(chat) });
    }

    if (p === '/api/chats/action' && req.method === 'POST') {
      const b = await readBody(req);
      const chat = hub.chats.get(b.id);
      if (!chat) return sendJson(res, 404, { error: 'no such session' });
      if (b.action === 'stop') chat.interrupt();
      else if (b.action === 'close') chat.close();
      else if (b.action === 'remove') { chat.close(); hub.chats.delete(chat.id); saveSoon(); }
      else return sendJson(res, 400, { error: 'action must be stop, close or remove' });
      broadcast('state');
      return sendJson(res, 200, { ok: true, resume: resumeCommand(chat) });
    }

    if (p === '/api/permission' && req.method === 'POST') {
      const b = await readBody(req);
      const ok = !!hub.chats.get(b.sessionId)?.answer(b.requestId, !!b.allow);
      const m = hub.messages.findLast(x => x.requestId === b.requestId);
      if (m) patch(m, { state: ok ? (b.allow ? 'allowed' : 'denied') : 'expired' });
      return sendJson(res, ok ? 200 : 409, ok ? { ok } : { error: 'That request is no longer waiting (the turn ended or the session stopped).' });
    }

    if (p.startsWith('/models/')) {
      const f = safeJoin(path.join(DATA, 'models'), p.slice('/models/'.length));
      return f ? serveFile(res, f) : (res.writeHead(400), res.end());
    }
    if (p.startsWith('/vendor/three/')) {
      const f = safeJoin(VENDOR.three, p.slice('/vendor/three/'.length));
      return f ? serveFile(res, f) : (res.writeHead(400), res.end());
    }
    if (p.startsWith('/vendor/bvh/')) {
      const f = safeJoin(VENDOR.bvh, p.slice('/vendor/bvh/'.length));
      return f ? serveFile(res, f) : (res.writeHead(400), res.end());
    }
    if (p === '/' || p === '/index.html') return serveIndex(res);
    const f = safeJoin(PUBLIC, p.slice(1));
    return f ? serveFile(res, f) : (res.writeHead(400), res.end());
  } catch (err) {
    log('error', p, err.message);
    if (!res.headersSent) sendJson(res, 500, { error: err.message });
  }
}

let hubServer = null;
function startHub() {
  return new Promise((resolve, reject) => {
    const srv = http.createServer(handle);
    srv.requestTimeout = 0; srv.headersTimeout = 0; // long-polls
    srv.once('error', reject);
    srv.listen(PORT, HOST, async () => {
      // Only now that the port is ours: a failed takeover must not overwrite the live hub's token.
      hubToken = crypto.randomBytes(32).toString('hex');
      try { writeTokenFile(hubToken); } catch (e) { log('could not write token file:', e.message); }
      hubServer = srv; await restoreModel(); await loadHubData(); log(`hub listening on ${BASE}`); resolve();
    });
  });
}

// A new hub picks up the last model shown, so an open app doesn't go blank on takeover.
async function restoreModel() {
  try {
    const dir = path.join(DATA, 'models');
    const ids = (await fsp.readdir(dir)).sort().reverse();
    for (const id of ids) {
      try { hub.model = JSON.parse(await fsp.readFile(path.join(dir, id, 'model.json'), 'utf8')); return; } catch { /* incomplete */ }
    }
  } catch { /* no models yet */ }
}

// ─────────────────────────── Bridge ───────────────────────────

// Both header names, so a hub from before the rename accepts us too.
function authHeaders(extra = {}) { const t = readToken(); return { ...extra, 'x-cad-markup-token': t, 'x-cad-sketch-token': t }; }

// true: our hub answers. 'locked': a hub answers but rejects our token (it was just
// restarted and hasn't written the file yet, or it uses another data folder).
async function ping() {
  for (let i = 0; i < 5; i++) {
    try {
      const r = await fetch(`${BASE}/api/ping`, { headers: authHeaders(), signal: AbortSignal.timeout(1500) });
      if (r.ok) return APP_IDS.includes((await r.json()).app);
      if (r.status !== 403) return false;
    } catch { return false; }
    await new Promise(res => setTimeout(res, 200));
  }
  return 'locked';
}

async function ensureHub() {
  if (hubServer) return;
  const up = await ping();
  if (up === true) return;
  if (up === 'locked') throw new Error(lockedMsg());
  try { await startHub(); }
  catch (e) {
    if (e.code === 'EADDRINUSE') { const again = await ping(); if (again === true) return; if (again === 'locked') throw new Error(lockedMsg()); }
    if (e.code === 'EADDRINUSE') throw new Error(`Port ${PORT} is used by another program, so CAD Markup can't start its app there. Set CAD_MARKUP_PORT to a free port (for example 4318) in this MCP server's environment; every session must use the same port.`);
    throw new Error(`Could not start the CAD Markup hub on port ${PORT}: ${e.message}`);
  }
}

function lockedMsg() {
  return `A CAD Markup hub is running on port ${PORT} but rejected this session's token (${TOKEN_FILE}). All sessions must use the same CAD_MARKUP_DATA folder; restart this session's MCP server if the hub was just replaced.`;
}

// Identity: in the Claude desktop app, use the app's own session id (stable across
// MCP restarts and unique even when several sessions share a folder). Elsewhere
// (Claude Code in a terminal, Codex, any MCP client), fall back to parent process +
// folder, which is stable across MCP restarts.
//
// Name shown in the app's session menu, first match wins:
//   1. the Claude desktop app's own session title (Windows only, read-only, optional);
//   2. the session_name the agent passed to show_model;
//   3. the CAD_MARKUP_SESSION_NAME environment variable of the MCP server;
//   4. the folder the client was started in.
const HOST_ID = process.env.CLAUDE_CODE_HOST_SESSION_ID || '';
// A session the app started (chat.mjs) passes its own id, so its tools act as that chat.
const CHAT_ID = env('CHAT_ID') || '';
const session = {
  id: CHAT_ID || HOST_ID || crypto.createHash('sha1').update(`${process.ppid}|${process.cwd()}`).digest('hex').slice(0, 16),
  cwd: process.cwd(),
  fallbackName: env('SESSION_NAME') || defaultName(process.cwd()),
  name: '',
};
function defaultName(cwd) {
  const b = path.basename(cwd);
  return /^scratch-\d{4}/.test(b) ? 'Claude session' : b;
}

// The desktop app keeps each session's metadata (including the sidebar title) in
// <LOCALAPPDATA>/Claude-Data/*/claude-code-sessions/<account>/<org>/<sessionId>.json.
// Read the title from there so the session menu matches the app exactly and
// follows renames. Purely optional: without CLAUDE_CODE_HOST_SESSION_ID and
// LOCALAPPDATA (any other client or OS) this is skipped, and any failure falls back.
let metaFile = null;
function findMetaFile() {
  if (!HOST_ID || !process.env.LOCALAPPDATA) return null;
  const base = path.join(process.env.LOCALAPPDATA, 'Claude-Data');
  const acct = process.env.CLAUDE_CODE_ACCOUNT_UUID, org = process.env.CLAUDE_CODE_ORGANIZATION_UUID;
  try {
    for (const d of fs.readdirSync(base)) {
      const root = path.join(base, d, 'claude-code-sessions');
      const tries = acct && org ? [path.join(root, acct, org, `${HOST_ID}.json`)] : [];
      if (!acct || !org) {
        try { for (const a of fs.readdirSync(root)) for (const o of fs.readdirSync(path.join(root, a))) tries.push(path.join(root, a, o, `${HOST_ID}.json`)); } catch { /* none */ }
      }
      const hit = tries.find(f => fs.existsSync(f));
      if (hit) return hit;
    }
  } catch { /* no app data */ }
  return null;
}
function refreshName() {
  try {
    metaFile = metaFile || findMetaFile();
    const title = metaFile && JSON.parse(fs.readFileSync(metaFile, 'utf8')).title;
    session.name = (typeof title === 'string' && title.trim()) ? title.trim() : (session.override || session.fallbackName);
  } catch { session.name = session.override || session.fallbackName; }
}
refreshName();

async function api(pathname, { method = 'GET', body, timeoutMs = 15_000 } = {}) {
  await ensureHub();
  await heartbeat();
  const go = () => fetch(`${BASE}${pathname}`, {
    method, headers: authHeaders(body ? { 'content-type': 'application/json' } : {}),
    body: body ? JSON.stringify(body) : undefined, signal: AbortSignal.timeout(timeoutMs),
  });
  let r = await go();
  if (r.status === 403) { await new Promise(res => setTimeout(res, 300)); r = await go(); } // token file just rotated
  const j = await r.json();
  if (!r.ok) throw new Error(j.error || `HTTP ${r.status}`);
  return j;
}

async function heartbeat(retry = true) {
  refreshName();
  try {
    await fetch(`${BASE}/api/sessions/heartbeat`, {
      method: 'POST', headers: authHeaders({ 'content-type': 'application/json' }),
      body: JSON.stringify({ id: session.id, name: session.name, cwd: session.cwd }),
      signal: AbortSignal.timeout(3000),
    });
  } catch {
    // Hub went away (its owner session closed): take over so the app stays connected.
    if (retry) { try { await ensureHub(); await heartbeat(false); } catch (e) { log(e.message); } }
  }
}

// Start a detached program; resolves false (never throws) if it can't be started.
function launch(cmd, args) {
  return new Promise(resolve => {
    try {
      const child = spawn(cmd, args, { detached: true, stdio: 'ignore', windowsHide: false });
      child.once('error', () => resolve(false));
      child.once('spawn', () => { child.unref(); resolve(true); });
    } catch { resolve(false); }
  });
}

// Open the app in its own window: Edge app-mode window on Windows, the default
// browser on macOS (open) and Linux (xdg-open). Resolves false if nothing could be
// opened (e.g. a headless Linux box); the caller then tells the user the URL.
async function openViewerWindow() {
  const url = BASE + '/';
  if (env('NO_BROWSER')) return false;
  if (process.platform === 'win32') {
    const edge = ['C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', 'C:/Program Files/Microsoft/Edge/Application/msedge.exe'].find(f => fs.existsSync(f));
    if (edge && await launch(edge, [`--app=${url}`, '--window-size=1400,900'])) return true;
    return launch('cmd', ['/c', 'start', '', url]);
  }
  if (process.platform === 'darwin') return launch('open', [url]);
  if (!process.env.DISPLAY && !process.env.WAYLAND_DISPLAY) return false;
  for (const cmd of ['xdg-open', 'gio', 'sensible-browser']) {
    if (await launch(cmd, cmd === 'gio' ? ['open', url] : [url])) return true;
  }
  return false;
}

function planeDef(d = {}) {
  if (d.type === 'offset') return `offset ${d.distance} mm from ${d.ref}`;
  if (d.type === 'face') return `on a face of ${d.body || 'the model'} at (${(d.point || []).join(', ')}), face normal (${(d.faceNormal || []).join(', ')})${d.distance ? `, offset ${d.distance} mm` : ''}`;
  return 'base plane through the model origin';
}

const SHEET_LABEL = { free: 'freehand', line: 'line', rect: 'rectangle', circle: 'circle', arrow: 'arrow', dim: 'dimension', text: 'text' };

// Turn a submission into MCP content: readable summary, JSON, then images.
async function submissionContent(s, includeImages = true) {
  const f = (v) => v.map(n => +n.toFixed(2)).join(', ');
  const lines = [];
  lines.push(`# Markup from the user (${new Date(s.ts).toLocaleString()})`);
  if (s.model) lines.push(`Model: ${s.model.title} — coordinates are model space, ${s.model.units || 'mm'}, ${String(s.model.up || 'z').toUpperCase()}-up (same as the exported file).`);
  lines.push('', `**Message:** ${s.message || '(none)'}`, '');
  const sheets = s.sheets || [];
  if (!s.annotations.length && !sheets.length) lines.push('No annotations drawn.');
  for (const a of s.annotations) {
    const head = `#${a.n} ${a.type.toUpperCase()} [${a.intent}]${a.body ? ` on body "${a.body}"` : ''}`;
    const note = a.note ? ` — "${a.note}"` : '';
    if (a.type === 'pin') lines.push(`${head} at (${f(a.point)}), surface normal (${f(a.normal)})${note}`);
    else if (a.type === 'measure') lines.push(`${head} from (${f(a.points[0])}) to (${f(a.points[1])}) = ${a.length.toFixed(2)} mm${note}`);
    else if (a.type === 'arrow') lines.push(`${head} from (${f(a.points[0])}) to (${f(a.points[1])}), length ${a.length.toFixed(2)} mm, direction (${f(a.direction)})${note}`);
    else if (a.type === 'stroke') lines.push(`${head} freehand, ${a.points.length} pts, centroid (${f(a.centroid)}), bbox min (${f(a.bbox.min)}) max (${f(a.bbox.max)}), avg normal (${f(a.normal)})${note}`);
    else if (a.type === 'sketch') {
      const p = a.plane;
      lines.push(`${head.replace(/ on body "[^"]*"/, '')} on plane "${p.name}" (origin (${f(p.origin)}), normal (${f(p.normal)}), u (${f(p.u)}), v (${f(p.v)}); ${planeDef(p.definition)})${note}`);
      for (const e of a.entities) {
        if (e.type === 'line') lines.push(`    line (${f(e.a)}) → (${f(e.b)}) uv, ${e.length.toFixed(2)} mm; 3D (${f(e.a3)}) → (${f(e.b3)})`);
        else if (e.type === 'rect') lines.push(`    rectangle ${e.width.toFixed(2)} × ${e.height.toFixed(2)} mm, corners (${f(e.corner1)}) / (${f(e.corner2)}) uv, centre (${f(e.center)}) uv; 3D corners ${e.corners3.map(c => `(${f(c)})`).join(' ')}`);
        else if (e.type === 'circle') lines.push(`    circle Ø${e.diameter.toFixed(2)} mm at (${f(e.center)}) uv; 3D centre (${f(e.center3)})`);
        else lines.push(`    freehand curve, ${e.points.length} pts (uv), from (${f(e.points[0])}) to (${f(e.points.at(-1))})`);
      }
    }
    else lines.push(`${head}${note}`);
  }
  for (const sh of sheets) {
    lines.push('', `Sketchbook sheet ${sh.n} "${sh.name}": a blank 2D sheet, not on the model. mm, x right, y up, (0, 0) = the sheet origin. Entity numbers are per sheet (badges in image "sheet-${sh.n}").`);
    for (const e of sh.entities || []) {
      const head = `  S${sh.n}#${e.n} ${(SHEET_LABEL[e.type] || String(e.type)).toUpperCase()} [${e.intent}]`;
      if (e.type === 'line' || e.type === 'arrow' || e.type === 'dim') lines.push(`${head} from (${f(e.from)}) to (${f(e.to)}), ${e.length.toFixed(2)} mm`);
      else if (e.type === 'rect') lines.push(`${head} ${e.width.toFixed(2)} × ${e.height.toFixed(2)} mm, corners (${f(e.corner1)}) / (${f(e.corner2)}), centre (${f(e.center)})`);
      else if (e.type === 'circle') lines.push(`${head} Ø${e.diameter.toFixed(2)} mm at (${f(e.center)})`);
      else if (e.type === 'text') lines.push(`${head} "${e.text}" at (${f(e.at)})`);
      else if (e.type === 'free') lines.push(`${head} ${e.points.length} pts, ${e.length.toFixed(1)} mm long, from (${f(e.points[0])}) to (${f(e.points.at(-1))}), bbox min (${f(e.bbox.min)}) max (${f(e.bbox.max)})`);
      else lines.push(head);
    }
  }
  if (s.planes?.length) {
    lines.push('', 'Reference planes the user created (sketch uv → 3D: origin + u·U + v·V):');
    for (const p of s.planes) lines.push(`  "${p.name}": origin (${f(p.origin)}), normal (${f(p.normal)}), ${planeDef(p.definition)}`);
  }
  if (s.section) lines.push('', `Section view was ON: cut on "${s.section.plane}" at offset ${s.section.offset} mm (point (${f(s.section.point)}), plane normal (${f(s.section.planeNormal)})), material kept ${s.section.keptSide}. The screenshots show the cut.`);
  lines.push('', 'Colour meanings: red = remove/cut, green = add material, blue = change/move, amber = note/question.');
  lines.push(`Images: ${s.images.map(i => i.name).join(', ') || 'none'} (numbered badges match the # above). Files: ${s.dir}`);
  lines.push('', 'Full data (stroke points decimated):', '```json', JSON.stringify({ message: s.message, camera: s.camera, annotations: s.annotations, planes: s.planes, section: s.section, sheets }), '```');
  const content = [{ type: 'text', text: lines.join('\n') }];
  if (includeImages) {
    for (const img of s.images) {
      try {
        content.push({ type: 'text', text: `Image "${img.name}": ${img.caption}` });
        content.push({ type: 'image', data: (await fsp.readFile(img.path)).toString('base64'), mimeType: img.mimeType });
      } catch { /* missing file */ }
    }
  }
  return content;
}

const INSTRUCTIONS = `
CAD Markup lets the user draw on a 3D model and send the markup (pins with notes, freehand strokes, arrows, measurements, plus screenshots) back to this session. It also has a Sketchbook: blank 2D sheets in mm where the user can sketch a new part or idea without a model; those arrive as "sheets" (2D entities in mm plus an image per sheet). Treat a sheet as design intent: build it as a proper parametric feature or part with named dimensions, not by tracing the lines literally. Coordinates come back in the model's own space in mm (the space of the files you showed), so they map straight onto the CAD design.

Typical loop:
1. Export the user's design to STL/OBJ/GLB/3MF in mm, one file per body or component (Fusion: template below; other CAD tools: see the end). If the user already has mesh files, show those.
2. show_model with those files. The app opens (or refreshes) and the user can draw.
3. wait_for_markup to receive what they send. Tell the user first that you are waiting and they should press Send when ready. If it times out, ask them; call get_markup later when they say they sent something.
4. Act on the markup in the CAD tool or the code that builds the model (Fusion: map points to faces e.g. with component.findBRepUsingPoint, coordinates in cm there: divide mm by 10). reply_in_app to post a short status into the app, then re-export and show_model again so they can check.

CAD Markup desktop app: when the user works in the desktop app (a parametric CAD program), the cad_* tools work on the model open there. When the user says "listen to the CAD app": call cad_listen, answer each message with cad_reply, edit with cad_edit (read the playbook first with cad_read what="playbook"), and call cad_listen again. The rest of this text is about the web markup app.

The app's sidebar is a chat: the user may also just type to you there, with or without markup. They are looking at the app, not at this conversation, so answer what arrives from the app with reply_in_app (markdown is fine; a short progress line while you work helps), then call wait_for_markup again so you keep listening. Keep that loop going until the user says they are done or asks you to stop listening.

Fusion export template (Python, run via the Fusion script tool; set OUT to a new empty folder).
One STL per top-level component plus one per loose root body: fast even for big assemblies
(per-body export of a 300-body PCB takes minutes and times the script tool out). Use per-body
only for small designs where the user cares about individual bodies.
import adsk.core, adsk.fusion, os, json
def run(_):
    OUT = r"<folder>"
    os.makedirs(OUT, exist_ok=True)
    d = adsk.fusion.Design.cast(adsk.core.Application.get().activeProduct)
    em = d.exportManager; root = d.rootComponent; parts = []
    def export(geom, label):
        fn = os.path.join(OUT, f"{len(parts):03d}.stl")
        o = em.createSTLExportOptions(geom, fn)
        o.unitType = adsk.fusion.DistanceUnits.MillimeterDistanceUnits
        o.meshRefinement = adsk.fusion.MeshRefinementSettings.MeshRefinementLow
        o.isOneFilePerBody = False
        em.execute(o); parts.append({"path": fn, "name": label})
    for b in root.bRepBodies:
        if b.isVisible: export(b, b.name)
    for occ in root.occurrences:
        if occ.isVisible and occ.bRepBodies.count + occ.childOccurrences.count: export(occ, occ.name)
    with open(os.path.join(OUT, "parts.json"), "w") as f: json.dump(parts, f)
    print(json.dumps(parts))
If the script tool times out, Fusion keeps running it: wait, then read OUT/parts.json.
Fusion designs are usually Z-up; pass up="y" if the design uses Y-up.

Other CAD tools (export in mm, keep the model's own origin so coordinates match):
- CadQuery: cq.exporters.export(shape, "part.stl"). build123d: export_stl(part, "part.stl").
- FreeCAD (Python console or FreeCAD MCP): import Mesh; Mesh.export([obj], "part.stl"), one call per object.
- OpenSCAD: openscad -o part.stl part.scad.
- KiCad boards: kicad-cli pcb export glb board.kicad_pcb (or step, then convert).
- Anything else: the user can export STL/OBJ/GLB/3MF by hand, or drop files onto the app themselves.
`.trim();

const LISTEN_NOTE = 'The user is in the CAD Markup window: answer there with reply_in_app, then call wait_for_markup again to keep the conversation going.';

const mcp = new McpServer({ name: 'cad-markup', version: '0.1.0' }, { instructions: INSTRUCTIONS });

mcp.registerTool('show_model', {
  title: 'Show a 3D model in CAD Markup',
  description: 'Load STL/OBJ/GLB/3MF files (one per body/part, mm) into the CAD Markup app so the user can draw on them. Opens the app if no viewer is connected. This session becomes the default recipient of the markup.',
  inputSchema: {
    parts: z.array(z.object({ path: z.string().describe('Absolute path to the mesh file'), name: z.string().optional().describe('Body/part name shown in the app and returned with annotations') })).min(1),
    title: z.string().optional(),
    up: z.enum(['z', 'y']).optional().describe('Up axis of the file. Fusion default is z.'),
    session_name: z.string().optional().describe('Label for this session in the app\'s "Send to" menu, so the user can tell sessions apart (e.g. the task you are working on). Pass it from Claude Code in a terminal, Codex or any other client; inside the Claude desktop app (Windows) the app\'s own session title wins so the names always match. Default: CAD_MARKUP_SESSION_NAME, else the folder name.'),
    open: z.boolean().optional().describe('Open a viewer window if none is connected (default true). Set false when you will open it in the Claude app\'s browser pane instead.'),
  },
}, async ({ parts, title, up, session_name, open = true }) => {
  if (session_name) { session.override = session_name; refreshName(); }
  const r = await api('/api/show', { method: 'POST', body: { parts, title, up, sessionId: session.id } });
  const opened = open && r.viewers === 0 ? await openViewerWindow() : false;
  const viewerNote = r.viewers ? `${r.viewers} viewer(s) already open; they refreshed.`
    : opened ? 'Opened a viewer window.'
    : open ? `Could not open a browser here: ask the user to open ${BASE}/ themselves.` : 'No viewer open yet.';
  return { content: [{ type: 'text', text: `Loaded "${r.model.title}" (${r.model.parts.length} part(s)) into CAD Markup at ${BASE}/ . ${viewerNote} This session appears in the app as "${session.name}". Next: tell the user to mark it up and press Send, then call wait_for_markup.` }] };
});

mcp.registerTool('wait_for_markup', {
  title: 'Wait for the user\'s markup',
  description: 'Block until the user presses Send in CAD Markup with this session selected, then return their message, annotations (model coordinates in mm), sketchbook sheets (2D, mm) and screenshots. Returns immediately if something is already queued.',
  inputSchema: { timeout_seconds: z.number().int().min(10).max(3600).optional().describe('Default 600.') },
}, async ({ timeout_seconds = 600 }, extra) => {
  if (CHAT_ID) return { content: [{ type: 'text', text: 'This session runs inside the CAD Markup sidebar: the user\'s messages and markup arrive as your normal user messages, so there is nothing to wait for. Just answer.' }] };
  // Poll in short chunks so a hub takeover mid-wait is survived, and report
  // progress so the client's request timer doesn't expire while we wait.
  const deadline = Date.now() + timeout_seconds * 1000;
  const token = extra?._meta?.progressToken;
  let tick = 0;
  while (Date.now() < deadline) {
    if (extra?.signal?.aborted) break;
    const chunk = Math.max(1, Math.min(25, Math.round((deadline - Date.now()) / 1000)));
    let r;
    try { r = await api(`/api/wait?session=${session.id}&timeout=${chunk}`, { timeoutMs: (chunk + 15) * 1000 }); }
    catch (e) { log('wait retry:', e.message); await new Promise(res => setTimeout(res, 1000)); continue; }
    if (r.submission) return { content: [...await submissionContent(r.submission), { type: 'text', text: LISTEN_NOTE }] };
    if (token !== undefined) {
      tick++;
      await extra.sendNotification({ method: 'notifications/progress', params: { progressToken: token, progress: tick, message: 'Waiting for the user to press Send in CAD Markup' } }).catch(() => {});
    }
  }
  return { content: [{ type: 'text', text: `No markup arrived within ${timeout_seconds}s. Ask the user whether they are still drawing; call wait_for_markup again or get_markup once they have pressed Send.` }] };
});

mcp.registerTool('get_markup', {
  title: 'Get the latest markup',
  description: 'Return the next queued markup the user sent to this session, or the most recent one if nothing new is queued. Does not wait.',
  inputSchema: { include_images: z.boolean().optional() },
}, async ({ include_images = true }) => {
  const r = await api(`/api/latest?session=${session.id}`);
  if (!r.submission) return { content: [{ type: 'text', text: 'Nothing has been sent to this session from CAD Markup yet.' }] };
  const c = await submissionContent(r.submission, include_images);
  if (!r.fresh) c.unshift({ type: 'text', text: '(No new markup; this is the most recent one you already received.)' });
  else if (!CHAT_ID) c.push({ type: 'text', text: LISTEN_NOTE });
  return { content: c };
});

mcp.registerTool('reply_in_app', {
  title: 'Post a message in CAD Markup',
  description: 'Say something to the user in the CAD Markup app\'s chat sidebar, where they are looking (markdown is fine). Use it to answer their messages from the app and for short progress updates (e.g. "Got it: adding a 2 mm fillet to #1 and #3, re-exporting").',
  inputSchema: { text: z.string().min(1) },
}, async ({ text }) => {
  const r = await api('/api/reply', { method: 'POST', body: { sessionId: session.id, text } });
  return { content: [{ type: 'text', text: r.viewers ? 'Posted.' : 'Posted (no viewer open right now; it will show when the app opens).' }] };
});

mcp.registerTool('open_viewer', {
  title: 'Open CAD Markup',
  description: `Open the CAD Markup app in its own window. Its URL is ${BASE}/ — inside the Claude desktop app you can open that URL in the built-in browser pane instead.`,
  inputSchema: {},
}, async () => {
  await api('/api/ping');
  const ok = await openViewerWindow();
  return { content: [{ type: 'text', text: ok ? `Opened ${BASE}/` : `Could not open a browser from here. Ask the user to open ${BASE}/ in their browser.` }] };
});

// ─────────────────── CAD Markup desktop app (app/) ───────────────────
// The desktop app is a relay: while it runs it serves the engine as tools on localhost and
// writes where to find it to ~/.cad-markup/desktop.json. These cad_* tools forward there, so
// any session with this MCP server can work on the model open in the app and chat with the
// user in its sidebar, with no extra setup.
const DESKTOP_FILE = env('DESKTOP_FILE') || path.join(os.homedir(), '.cad-markup', 'desktop.json');

async function desktop(tool, args, timeoutMs = 60_000) {
  let info;
  try { info = JSON.parse(await fsp.readFile(DESKTOP_FILE, 'utf8')); } catch { info = null; }
  const down = { text: 'The CAD Markup desktop app is not running. Ask the user to open it (Start menu: CAD Markup), then try again.', isError: true };
  if (!info?.port || !info?.token) return down;
  refreshName();
  try {
    const r = await fetch(`http://127.0.0.1:${info.port}/api/tool`, {
      method: 'POST', signal: AbortSignal.timeout(timeoutMs),
      headers: { 'content-type': 'application/json', authorization: `Bearer ${info.token}` },
      body: JSON.stringify({ session: session.id, name: session.name, tool, args }),
    });
    if (!r.ok) return { text: `The desktop app refused the call (HTTP ${r.status}).`, isError: true };
    return await r.json();
  } catch (e) {
    return e.name === 'TimeoutError' ? { text: 'The desktop app did not answer in time.', isError: true } : down;
  }
}
const toMcp = (r) => ({
  content: [{ type: 'text', text: r.text || '' }, ...(r.image ? [{ type: 'image', data: r.image, mimeType: 'image/png' }] : [])],
  isError: !!r.isError,
});
const cadTool = (name, title, description, inputSchema) =>
  mcp.registerTool(name, { title, description, inputSchema }, async (args) => toMcp(await desktop(name, args)));

mcp.registerTool('cad_listen', {
  title: 'Listen to the CAD Markup desktop app',
  description: 'Wait for the user\'s next message from the CAD Markup desktop app\'s chat sidebar (with their selection and the model\'s state). Answer with cad_reply, then call cad_listen again to keep the conversation going.',
  inputSchema: { timeout_seconds: z.number().int().min(5).max(3600).optional().describe('Default 600.') },
}, async ({ timeout_seconds = 600 }, extra) => {
  // Short polls, so a long wait survives and the client sees progress.
  const deadline = Date.now() + timeout_seconds * 1000;
  const token = extra?._meta?.progressToken;
  let tick = 0;
  for (;;) {
    const chunk = Math.max(5, Math.min(25, Math.round((deadline - Date.now()) / 1000)));
    const r = await desktop('cad_listen', { timeout_seconds: chunk }, (chunk + 20) * 1000);
    if (r.isError || !/^No message yet/.test(r.text || '') || Date.now() >= deadline || extra?.signal?.aborted) return toMcp(r);
    if (token !== undefined) await extra.sendNotification({ method: 'notifications/progress', params: { progressToken: token, progress: ++tick, message: 'Listening to the CAD Markup app' } }).catch(() => {});
  }
});
cadTool('cad_reply', 'Reply in the desktop app', 'Say something to the user in the CAD Markup desktop app\'s chat sidebar (markdown). Use it for your answer and short progress notes.',
  { text: z.string().min(1) });
cadTool('cad_read', 'Read the CAD model', 'Read the model open in the desktop app. what=summary (default: features in order with status/errors, parameters, volume, selection), document (full .cad.json), feature (one feature + status; give id), playbook (modeling rules and the feature format: read it before your first edit).',
  { what: z.enum(['summary', 'document', 'feature', 'playbook']).optional(), id: z.string().optional() });
cadTool('cad_edit', 'Edit the CAD model', 'Change the model with document operations (all or nothing, on the app\'s undo stack, rebuilt right away; returns errors to fix). Ops: {op:"set",id,path,value} (path like "r" or "entities.0.width"; value null removes), {op:"insert",feature:{...},after}, {op:"delete",id}, {op:"move",id,after}, {op:"param",name,value}, {op:"rollback",id}.',
  { ops: z.array(z.record(z.string(), z.any())).min(1), summary: z.string().optional().describe('Short label for the undo history') });
cadTool('cad_select', 'Test a selector', 'List the faces or edges a selector matches on the current model and highlight them in the app.',
  { selector: z.any().describe('selector object or array of them'), kind: z.enum(['faces', 'edges']) });
cadTool('cad_view', 'See the 3D view', 'An image of the 3D view (what the user sees, or a standard view).',
  { view: z.enum(['iso', 'front', 'back', 'left', 'right', 'top', 'bottom']).optional(), width: z.number().int().optional(), height: z.number().int().optional() });
cadTool('cad_export_step', 'Export STEP', 'Export the current solid to a STEP file (mm).', { path: z.string() });

if (process.argv.includes('--hub-only')) {
  ensureHub().catch(e => { log(e.message); process.exit(1); });
} else {
  // Keep this session listed in the app while this process lives.
  setInterval(heartbeat, 15_000).unref();
  ensureHub().then(heartbeat).catch(e => log(e.message));
  await mcp.connect(new StdioServerTransport());
  // The agent closed its end (session ended, or the client was killed): exit instead of
  // lingering and holding the port. If we were the hub, the next session's call takes over.
  const bye = () => { log('agent disconnected, exiting'); process.exit(0); };
  process.stdin.once('end', bye);
  process.stdin.once('close', bye);
}
