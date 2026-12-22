#!/usr/bin/env node
// CAD Markup MCP bridge.
//
// The CAD Markup desktop app serves its CAD tools on 127.0.0.1 and writes where to find
// them (port + token) to ~/.cad-markup/desktop.json. This small stdio MCP server forwards
// the cad_* tools there, so any Claude Code session (or other MCP client) that has it
// configured can work on the model open in the app and chat with the user in its sidebar.
// Sessions the app starts itself don't need this: they talk to the app directly.
//
// Logs go to stderr only (stdout is the MCP channel).

import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import crypto from 'node:crypto';
import { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import { StdioServerTransport } from '@modelcontextprotocol/sdk/server/stdio.js';
import { z } from 'zod';

// Settings are CAD_MARKUP_*; the old CAD_SKETCH_* names (before the rename) still work.
const env = (k) => process.env[`CAD_MARKUP_${k}`] ?? process.env[`CAD_SKETCH_${k}`];
const log = (...a) => console.error('[cad-markup]', ...a); // never stdout (MCP uses it)
const DESKTOP_FILE = env('DESKTOP_FILE') || path.join(os.homedir(), '.cad-markup', 'desktop.json');

// ─────────────────────────── Identity ───────────────────────────
// The app shows which session is calling. In the Claude desktop app, use its own session id
// (stable across MCP restarts); elsewhere, parent process + folder.
// Name, first match wins: the Claude desktop app's own session title (Windows, read-only,
// optional), CAD_MARKUP_SESSION_NAME, the folder the client was started in.
const HOST_ID = process.env.CLAUDE_CODE_HOST_SESSION_ID || '';
const session = {
  id: HOST_ID || crypto.createHash('sha1').update(`${process.ppid}|${process.cwd()}`).digest('hex').slice(0, 16),
  fallbackName: env('SESSION_NAME') || defaultName(process.cwd()),
  name: '',
};
function defaultName(cwd) {
  const b = path.basename(cwd);
  return /^scratch-\d{4}/.test(b) ? 'Claude session' : b;
}

// The Claude desktop app keeps each session's metadata (including its sidebar title) in
// <LOCALAPPDATA>/Claude-Data/*/claude-code-sessions/<account>/<org>/<sessionId>.json.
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
  const label = value => typeof value === 'string' && value.trim() ? value.trim().slice(0, 96) : undefined;
  session.provider = label(env('PROVIDER')) || (HOST_ID || process.env.CLAUDECODE ? 'Claude' : undefined);
  session.model = label(env('MODEL')) || label(process.env.ANTHROPIC_MODEL);
  session.effort = label(env('EFFORT')) || label(process.env.CLAUDE_CODE_EFFORT_LEVEL);
  try {
    metaFile = metaFile || findMetaFile();
    const meta = metaFile ? JSON.parse(fs.readFileSync(metaFile, 'utf8')) : {};
    const title = meta.title;
    session.model = label(meta.model) || session.model;
    session.effort = label(meta.effortLevel) || label(meta.effort) || session.effort;
    session.name = (typeof title === 'string' && title.trim()) ? title.trim() : session.fallbackName;
  } catch { session.name = session.fallbackName; }
}
refreshName();

// ─────────────────────────── Forwarding ───────────────────────────

async function desktop(tool, args, timeoutMs = 60_000) {
  if ((tool === 'cad_edit' || tool === 'cad_stage') && process.env.CODEX_THREAD_ID)
    args = { ...args, threadId: process.env.CODEX_THREAD_ID };
  let info;
  try { info = JSON.parse(await fsp.readFile(DESKTOP_FILE, 'utf8')); } catch { info = null; }
  const down = { text: 'The CAD Markup desktop app is not running. Ask the user to open it (Start menu: CAD Markup), then try again.', isError: true };
  if (!info?.port || !info?.token) return down;
  refreshName();
  try {
    const r = await fetch(`http://127.0.0.1:${info.port}/api/tool`, {
      method: 'POST', signal: AbortSignal.timeout(timeoutMs),
      headers: { 'content-type': 'application/json', authorization: `Bearer ${info.token}` },
      body: JSON.stringify({ session: session.id, name: session.name, provider: session.provider, model: session.model, effort: session.effort, tool, args }),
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

const INSTRUCTIONS = `
CAD Markup is a desktop CAD app (Windows) where the user marks up a 3D model (numbered pins, strokes, arrows, measurements) and Claude builds the part through a parametric feature tree. The cad_* tools work on the model open in the app.

When the user says "listen to the CAD app": call cad_listen, answer each message with cad_reply (the user is looking at the app, not this conversation), edit with cad_edit (read the playbook first with cad_read what="playbook"), and call cad_listen again. Keep that loop going until the user says they are done.

Marks arrive with a number, an intent (change / add / remove / note), the user's note, coordinates in mm in the model's own space, and the numbered feature under them, plus a screenshot with the numbers on it. Sketchbook sheets (2D entities in mm plus an image) are design intent for a new part: build them as proper parametric features with named dimensions, not by tracing the lines.
`.trim();

const mcp = new McpServer({ name: 'cad-markup', version: '0.2.0' }, { instructions: INSTRUCTIONS });
// timeoutMs: how long the app may take. Opening or editing in a KiCad board waits for KiCad's
// export and a large rebuild, which can take minutes the first time.
const cadTool = (name, title, description, inputSchema, timeoutMs) =>
  mcp.registerTool(name, { title, description, inputSchema }, async (args) => toMcp(await desktop(name, args, timeoutMs)));

mcp.registerTool('cad_listen', {
  title: 'Listen to the CAD Markup desktop app',
  description: 'Wait for the user\'s next message from the CAD Markup desktop app\'s chat sidebar (with their marks, selection and the model\'s state). Answer with cad_reply, then call cad_listen again to keep the conversation going.',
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
cadTool('cad_status', 'Current model', 'Compact file, version, unsaved state and revision progress.', {});
cadTool('cad_stage', 'Prepare revision', 'Prepare a related .cad.json in the background using file and version from cad_status. Switch automatically after validation unless publish=false.',
  { path:z.string(), base:z.string(), version:z.number().int(), publish:z.boolean().optional(), threadId:z.string().uuid().optional() });
cadTool('cad_validate', 'Wait for checks', 'Wait once for a staged revision.', {job:z.string()}, 15*60_000);
cadTool('cad_publish', 'Switch revisions', 'Adopt the prepared model if current and clean.', {job:z.string()});
cadTool('cad_read', 'Read the CAD model', 'Read the model open in the desktop app. what=summary (default: features in order with status/errors, parameters, volume, selection), document (full .cad.json), feature (one feature + status; give id), playbook (modeling rules and the feature format: read it before your first edit), saved (models the user saved by name; open one with cad_open).',
  { what: z.enum(['summary', 'document', 'feature', 'playbook', 'saved']).optional(), id: z.string().optional() });
cadTool('cad_save', 'Save the model by name', 'Save the model open in the app under a name when the user asks (saving again under the same name updates it). Any later chat finds it with cad_read what=saved and opens it with cad_open.',
  { name: z.string().min(1), note: z.string().optional().describe('what it is and where it came from (repo, script, version)') });
cadTool('cad_open', 'Open a saved model', 'Open a saved model by name (a unique part of the name is enough), or a .cad.json / .step / .stl / .kicad_pcb by path (STEP/STL are imported into the open model; a KiCad board becomes a new part named after it, in KiCad colors with tracks, pads and silkscreen). Refuses if the open model has unsaved changes, unless discard=true.',
  { name: z.string().optional(), path: z.string().optional(), discard: z.boolean().optional() }, 15 * 60_000);
cadTool('cad_edit', 'Edit the CAD model', 'Change the model with document operations (all or nothing, on the app\'s undo stack, rebuilt right away; returns errors to fix). Ops: {op:"set",id,path,value} (path like "r" or "entities.0.width"; value null removes), {op:"insert",feature:{...},after}, {op:"delete",id}, {op:"move",id,after}, {op:"param",name,part?,value}, {op:"meta",key:"design",value}, {op:"rollback",id}. The file of an import feature may be a KiCad board (.kicad_pcb): KiCad exports it to STEP first.',
  { ops: z.array(z.record(z.string(), z.any())).min(1), summary: z.string().optional().describe('Short label for the undo history'), threadId:z.string().uuid().optional() }, 15 * 60_000);
cadTool('cad_select', 'Test a selector', 'List the faces or edges a selector matches on the current model (with their bounding box in mm) and highlight them in the app. {component: "J1"} picks an imported component (a KiCad footprint) by reference.',
  { selector: z.any().describe('selector object or array of them'), kind: z.enum(['faces', 'edges']) });
cadTool('cad_flex', 'Flex test', 'Push parameters to their ends, rebuild each case, and report what breaks (failing features, parts that start to overlap). Check meaningful changes. ranges: {name: [low, high]} (part.name for local drivers). Defaults honor design ranges, integer counts and fixed exclusions.',
  { ranges: z.record(z.string(), z.array(z.number()).length(2)).optional() }, 15 * 60_000);
cadTool('cad_view', 'See the 3D view', 'An image of the 3D view (what the user sees, or a standard view).',
  { view: z.enum(['iso', 'front', 'back', 'left', 'right', 'top', 'bottom']).optional(), width: z.number().int().optional(), height: z.number().int().optional() });
cadTool('cad_export_step', 'Export STEP', 'Export the current solid to a STEP file (mm).', { path: z.string() });
cadTool('cad_open_bambu', 'Open in Bambu Studio', 'On request open a single part for manual slicing. Use its exact assembly part ID, or omit part for the selection or standalone model. Never slices or prints.', { part: z.string().trim().min(1).optional() });

await mcp.connect(new StdioServerTransport());
// The agent closed its end (session ended, or the client was killed): exit instead of lingering.
const bye = () => { log('agent disconnected, exiting'); process.exit(0); };
process.stdin.once('end', bye);
process.stdin.once('close', bye);
