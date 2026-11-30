// Try the app without an AI client: acts as one MCP session over stdio, loads a
// generated sample part, waits for you to press Send, and prints what an agent
// would receive.
//   node test/demo.mjs            (npm run demo)
// Env: CAD_MARKUP_PORT / CAD_MARKUP_DATA as for the server (defaults: 4317, data/).
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { StdioClientTransport } from '@modelcontextprotocol/sdk/client/stdio.js';

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const out = fs.mkdtempSync(path.join(os.tmpdir(), 'cad-markup-demo-'));

// ── a small bracket, as separate bodies (mm, Z up) ──
function stl(name, tris) {
  const n = (a, b, c) => { const u = b.map((v, i) => v - a[i]), w = c.map((v, i) => v - a[i]); const x = [u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]]; const l = Math.hypot(...x) || 1; return x.map(v => v / l); };
  const body = tris.map(([a, b, c]) => `facet normal ${n(a, b, c).join(' ')}\nouter loop\nvertex ${a.join(' ')}\nvertex ${b.join(' ')}\nvertex ${c.join(' ')}\nendloop\nendfacet`).join('\n');
  const file = path.join(out, `${name}.stl`);
  fs.writeFileSync(file, `solid ${name}\n${body}\nendsolid ${name}\n`);
  return { path: file, name };
}
function box([x0, y0, z0], [x1, y1, z1]) {
  const p = (i) => [i & 1 ? x1 : x0, i & 2 ? y1 : y0, i & 4 ? z1 : z0];
  const q = (a, b, c, d) => [[p(a), p(b), p(c)], [p(a), p(c), p(d)]];
  return [...q(0, 2, 3, 1), ...q(4, 5, 7, 6), ...q(0, 1, 5, 4), ...q(2, 6, 7, 3), ...q(0, 4, 6, 2), ...q(1, 3, 7, 5)];
}
function tube(cx, cy, z0, z1, r, ri = 0, seg = 64) {
  const t = [], P = (rr, a, z) => [cx + rr * Math.cos(a), cy + rr * Math.sin(a), z];
  for (let i = 0; i < seg; i++) {
    const a = (i / seg) * 2 * Math.PI, b = ((i + 1) / seg) * 2 * Math.PI;
    t.push([P(r, a, z0), P(r, b, z0), P(r, b, z1)], [P(r, a, z0), P(r, b, z1), P(r, a, z1)]);
    if (ri) {
      t.push([P(ri, a, z0), P(ri, b, z1), P(ri, b, z0)], [P(ri, a, z0), P(ri, a, z1), P(ri, b, z1)]);
      for (const [z, s] of [[z0, -1], [z1, 1]]) {
        const q = [P(r, a, z), P(r, b, z), P(ri, b, z), P(ri, a, z)];
        t.push(s > 0 ? [q[0], q[1], q[2]] : [q[0], q[2], q[1]], s > 0 ? [q[0], q[2], q[3]] : [q[0], q[3], q[2]]);
      }
    } else for (const [z, s] of [[z0, -1], [z1, 1]]) t.push(s > 0 ? [[cx, cy, z], P(r, a, z), P(r, b, z)] : [[cx, cy, z], P(r, b, z), P(r, a, z)]);
  }
  return t;
}
const parts = [
  stl('Base plate', box([0, 0, 0], [80, 50, 5])),
  stl('Upright', box([0, 0, 5], [8, 50, 45])),
  stl('Boss', tube(50, 25, 5, 25, 10, 4)),
  stl('Gusset', box([8, 22, 5], [30, 28, 20])),
];

const env = { ...process.env };
delete env.CLAUDE_CODE_HOST_SESSION_ID;   // run as its own session even when started from a Claude desktop session
const transport = new StdioClientTransport({ command: process.execPath, args: [path.join(ROOT, 'server.mjs')], env, stderr: 'inherit' });
const client = new Client({ name: 'cad-markup-demo', version: '0' });
await client.connect(transport);
const text = (r) => r.content.filter(c => c.type === 'text').map(c => c.text).join('\n');
const shown = await client.callTool({ name: 'show_model', arguments: { parts, title: 'Demo bracket', session_name: 'Demo session', open: !process.env.CAD_MARKUP_NO_BROWSER } });
console.log(text(shown));
if (shown.isError) { await client.close(); fs.rmSync(out, { recursive: true, force: true }); process.exit(1); }
console.log('\nMark it up and press Send. Waiting...\n');
const r = await client.callTool({ name: 'wait_for_markup', arguments: { timeout_seconds: 900 } }, undefined, { timeout: 1_000_000, resetTimeoutOnProgress: true });
console.log(text(r));
console.log(`\n(${r.content.filter(c => c.type === 'image').length} image(s) attached)`);
await client.close();
fs.rmSync(out, { recursive: true, force: true });
