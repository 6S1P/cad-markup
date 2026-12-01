// Claude Code sessions started from the CAD Markup app.
//
// The hub runs Claude Code headless (`claude -p` with stream-json in and out) and relays
// the conversation to the app's sidebar: text streams in as it is written, tool steps
// show up as they run, and permission prompts come to the app to answer (the same
// stdin/stdout control messages the Claude Agent SDK uses). These are ordinary Claude
// Code sessions, saved to disk under their id, so `claude --resume <id>` in a terminal
// opens the same conversation.
import { spawn, spawnSync } from 'node:child_process';
import { EventEmitter } from 'node:events';
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';

// The Claude Code executable. On Windows the npm install puts a claude.cmd shim on PATH,
// which Node will not spawn without a shell, so we look for the real claude.exe behind it.
// CAD_MARKUP_CLAUDE overrides (a .js/.mjs file is run with Node: the tests use that).
export function findClaude(override) {
  if (override) return /\.(m?js)$/i.test(override) ? { cmd: process.execPath, pre: [override] } : { cmd: override, pre: [] };
  if (process.platform !== 'win32') return { cmd: 'claude', pre: [] };
  const where = spawnSync('where', ['claude'], { encoding: 'utf8', windowsHide: true });
  const hits = (where.stdout || '').split(/\r?\n/).map(s => s.trim()).filter(Boolean);
  const exe = hits.find(h => /\.exe$/i.test(h));
  if (exe) return { cmd: exe, pre: [] };
  for (const shim of hits.filter(h => /\.cmd$/i.test(h))) {
    try {
      const m = /"%dp0%\\([^"]+\.exe)"/i.exec(fs.readFileSync(shim, 'utf8'));
      const target = m && path.join(path.dirname(shim), m[1]);
      if (target && fs.existsSync(target)) return { cmd: target, pre: [] };
    } catch { /* try the next one */ }
  }
  return null;
}

// When the hub itself runs inside a Claude Code session (it is that session's MCP
// server), the environment carries that session's private wiring (host auth, socket,
// ids). A separate session must not inherit it, or it would try to use the host's login.
export function cleanEnv(base, extra = {}) {
  const env = { ...base };
  const hosted = 'CLAUDECODE' in env || 'CLAUDE_CODE_SDK_HAS_HOST_AUTH_REFRESH' in env;
  for (const k of Object.keys(env)) {
    if (/^(CLAUDECODE$|CLAUDE_CODE_|CLAUDE_AGENT_SDK_|CLAUDE_PID$|CLAUDE_EFFORT$|CLAUDE_PREVIEW_)/.test(k)) delete env[k];
  }
  if (hosted) delete env.ANTHROPIC_BASE_URL;  // points at the host's proxy
  return { ...env, ...extra };
}

// A one-line description of a tool call, for the sidebar.
export function toolSummary(name, input = {}) {
  const short = (s, n = 90) => { s = String(s ?? '').replace(/\s+/g, ' ').trim(); return s.length > n ? s.slice(0, n - 1) + '…' : s; };
  const mcp = /^mcp__([^_]+(?:_[^_]+)*)__(.+)$/.exec(name);
  if (mcp) return `${mcp[2].replace(/_/g, ' ')}${input.title ? `: ${short(input.title)}` : ''}`;
  if (input.command) return `${name}: ${short(input.command)}`;
  if (input.file_path) return `${name} ${short(input.file_path)}`;
  if (input.pattern) return `${name} ${short(input.pattern)}`;
  if (input.url) return `${name} ${short(input.url)}`;
  if (input.description) return `${name}: ${short(input.description)}`;
  const first = Object.values(input).find(v => typeof v === 'string');
  return first ? `${name}: ${short(first)}` : name;
}

export class AppChat extends EventEmitter {
  // opts: {id, name, cwd, autoEdits, started, claude: {cmd, pre}, env, systemPrompt, mcpConfig}
  constructor(opts) {
    super();
    Object.assign(this, { autoEdits: true, started: false }, opts);
    this.proc = null;
    this.busy = false;
    this.pending = new Map();  // requestId -> tool input, for permission answers
    this.buf = '';
    this.stderr = '';
  }

  get running() { return !!this.proc; }

  args() {
    const a = ['-p', '--input-format', 'stream-json', '--output-format', 'stream-json', '--verbose',
      '--include-partial-messages', '--permission-prompt-tool', 'stdio', '--name', this.name];
    a.push(...(this.started ? ['--resume', this.id] : ['--session-id', this.id]));
    if (this.autoEdits) a.push('--permission-mode', 'acceptEdits');
    if (this.systemPrompt) a.push('--append-system-prompt', this.systemPrompt);
    if (this.mcpConfig) a.push('--mcp-config', JSON.stringify(this.mcpConfig));
    return a;
  }

  start() {
    if (this.proc) return;
    if (!this.claude) throw new Error('Claude Code was not found. Install it (npm install -g @anthropic-ai/claude-code) or set CAD_MARKUP_CLAUDE to its path.');
    if (!fs.existsSync(this.cwd)) throw new Error(`the session folder no longer exists: ${this.cwd}`);
    const p = spawn(this.claude.cmd, [...this.claude.pre, ...this.args()], {
      cwd: this.cwd, env: this.env, stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true,
    });
    this.proc = p;
    this.stderr = '';
    p.stdout.setEncoding('utf8');
    p.stdout.on('data', d => this.onData(d));
    p.stderr.setEncoding('utf8');
    p.stderr.on('data', d => { this.stderr = (this.stderr + d).slice(-4000); });
    p.stdin.on('error', () => { /* process gone; exit handler reports it */ });
    p.once('error', e => { this.emit('error', `could not start Claude Code: ${e.message}`); });
    p.once('exit', (code) => {
      if (this.proc !== p) return;
      this.proc = null;
      this.pending.clear();
      const wasBusy = this.busy;
      this.setBusy(false);
      if (wasBusy && !this.stopping) this.emit('error', `Claude Code stopped (exit ${code})${this.stderr.trim() ? `: ${this.stderr.trim().split(/\r?\n/).slice(-3).join(' ')}` : ''}`);
      this.stopping = false;
      this.emit('exit', code);
    });
  }

  write(obj) { this.proc?.stdin.write(JSON.stringify(obj) + '\n'); }

  // content: Anthropic message content blocks ([{type:'text', text}, {type:'image', source}...]).
  send(content) {
    this.lastContent = content;  // sent again after a sign-in, if this one fails for lack of one
    this.start();
    this.setBusy(true);
    this.write({ type: 'user', message: { role: 'user', content } });
  }

  // Stop the current turn; the session stays open for the next message.
  interrupt() {
    if (!this.proc || !this.busy) return false;
    this.write({ type: 'control_request', request_id: crypto.randomUUID(), request: { subtype: 'interrupt' } });
    return true;
  }

  // End the process (e.g. to continue the session in a terminal). The next send resumes it.
  close() {
    if (!this.proc) return;
    this.stopping = true;
    try { this.proc.stdin.end(); } catch { /* gone */ }
    const p = this.proc;
    setTimeout(() => { if (p.exitCode === null) p.kill(); }, 3000).unref();
  }

  answer(requestId, allow, message) {
    if (!this.pending.has(requestId)) return false;
    const input = this.pending.get(requestId);
    this.pending.delete(requestId);
    const response = allow ? { behavior: 'allow', updatedInput: input }
      : { behavior: 'deny', message: message || 'The user declined this in the CAD Markup app.' };
    this.write({ type: 'control_response', response: { subtype: 'success', request_id: requestId, response } });
    return true;
  }

  setBusy(b) { if (this.busy !== b) { this.busy = b; this.emit('busy', b); } }

  onData(chunk) {
    this.buf += chunk;
    let i;
    while ((i = this.buf.indexOf('\n')) >= 0) {
      const line = this.buf.slice(0, i).trim();
      this.buf = this.buf.slice(i + 1);
      if (!line) continue;
      let ev;
      try { ev = JSON.parse(line); } catch { continue; }
      try { this.onEvent(ev); } catch (e) { this.emit('error', `could not read Claude Code output: ${e.message}`); }
    }
  }

  onEvent(ev) {
    switch (ev.type) {
      case 'system':
        if (ev.subtype === 'init') { this.started = true; this.emit('started'); }
        return;
      case 'stream_event': {
        const e = ev.event || {};
        if (e.type === 'content_block_delta' && e.delta?.type === 'text_delta') this.emit('delta', e.delta.text);
        return;
      }
      case 'assistant':
        for (const b of ev.message?.content || []) {
          if (b.type === 'text' && b.text) this.emit('text', b.text);
          else if (b.type === 'tool_use') this.emit('tool', { id: b.id, name: b.name, input: b.input || {} });
        }
        return;
      case 'user':
        for (const b of (Array.isArray(ev.message?.content) ? ev.message.content : [])) {
          if (b.type === 'tool_result' && b.is_error) {
            const text = typeof b.content === 'string' ? b.content : (b.content || []).map(c => c.text || '').join(' ');
            this.emit('tool-error', { id: b.tool_use_id, text });
          }
        }
        return;
      case 'control_request': {
        const r = ev.request || {};
        if (r.subtype === 'can_use_tool') {
          this.pending.set(ev.request_id, r.input || {});
          this.emit('permission', { requestId: ev.request_id, tool: r.tool_name, input: r.input || {} });
        } else {
          this.write({ type: 'control_response', response: { subtype: 'error', request_id: ev.request_id, error: `CAD Markup does not handle "${r.subtype}"` } });
        }
        return;
      }
      case 'result':
        this.pending.clear();
        if (ev.is_error && ev.subtype !== 'success') this.emit('error', `the turn ended with an error (${ev.subtype})`);
        this.setBusy(false);
        this.emit('done', ev);
        return;
      default:
    }
  }
}
