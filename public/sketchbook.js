// Sketchbook: blank 2D sheets in real mm, for ideas that don't start on a model (a new part,
// a profile, a layout). Each sheet has its own origin (the crosshair), x right and y up.
// Whatever is on the sheets goes to the agent with the next Send: entities in mm plus an image.
// Sheets are kept in this browser (localStorage) so a reload doesn't lose a drawing.

const STORE = 'cadmarkup.sketchbook';
const MODE_STORE = 'cadmarkup.mode';
const ICON = {
  pan: '<path d="M12 3v18M3 12h18M12 3 9 6m3-3 3 3M12 21l-3-3m3 3 3-3M3 12l3-3m-3 3 3 3M21 12l-3-3m3 3-3 3" fill="none" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"/>',
  pen: '<path d="M4 20c3-1 4-4 6-6l7-7a2 2 0 0 0-3-3l-7 7c-2 2-5 3-6 6l3 3Z"/>',
  line: '<path d="M5 19 19 5" fill="none" stroke-width="2" stroke-linecap="round"/><circle cx="5" cy="19" r="2"/><circle cx="19" cy="5" r="2"/>',
  rect: '<rect x="4" y="6" width="16" height="12" stroke-width="2"/>',
  circle: '<circle cx="12" cy="12" r="8" fill="none" stroke-width="2"/><circle cx="12" cy="12" r="1.5"/>',
  arrow: '<path d="M5 19 17 7m0 0H9m8 0v8" fill="none" stroke-width="2.2" stroke-linecap="round"/>',
  dim: '<path d="M4 7v10M20 7v10M5 12h14M5 12l3-2.5M5 12l3 2.5M19 12l-3-2.5m3 2.5-3 2.5" fill="none" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"/>',
  text: '<path d="M5 7V4h14v3M12 4v16M9 20h6" fill="none" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"/>',
  erase: '<path d="m16 3 5 5-10 10H6l-3-3L16 3Zm-6 15h11" fill="none" stroke-width="1.8" stroke-linejoin="round"/>',
};
const TOOLS = [
  ['pan', 'v', 'Pan the sheet (V) · or middle/right-drag, or hold Space'],
  ['pen', 'p', 'Freehand (P)'],
  ['line', 'l', 'Line (L) · Shift snaps the angle to 15°'],
  ['rect', 'r', 'Rectangle (R) · Shift for a square'],
  ['circle', 'c', 'Circle (C) · drag from the centre'],
  ['arrow', 'a', 'Arrow (A)'],
  ['dim', 'd', 'Dimension (D) · shows the length in mm'],
  ['text', 't', 'Text (T) · click, type, Enter'],
  ['erase', 'e', 'Erase (E) · click or drag over marks'],
];
const HINTS = {
  pan: 'Drag to pan · wheel zooms · F fits the drawing',
  pen: 'Draw freehand · middle/right-drag pans · wheel zooms',
  line: 'Drag a line · Shift snaps the angle · snaps to the grid',
  rect: 'Drag a rectangle · Shift for a square',
  circle: 'Drag from the centre outwards',
  arrow: 'Drag to show a direction or movement',
  dim: 'Drag between two points to label a length',
  text: 'Click where the text goes, type, then Enter',
  erase: 'Click or drag over marks to delete them',
};
const LABEL = { free: 'FREEHAND', line: 'LINE', rect: 'RECTANGLE', circle: 'CIRCLE', arrow: 'ARROW', dim: 'DIMENSION', text: 'TEXT' };

const fmt = (n) => String(+n.toFixed(2));
const r2 = (p) => p.map(n => Math.round(n * 100) / 100);
const dist = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1]);
function niceStep(x) { const p = 10 ** Math.floor(Math.log10(x)); return [1, 2, 5, 10].map(m => +(m * p).toPrecision(6)).find(v => v >= x); }
const minorStep = (scale) => niceStep(10 / scale);   // grid squares at least 10 px
function majorOf(minor) { const lead = Math.round(minor / 10 ** Math.floor(Math.log10(minor))); return +(minor * (lead === 1 ? 10 : lead === 2 ? 5 : 2)).toPrecision(6); }
function segDist(p, a, b) {
  const dx = b[0] - a[0], dy = b[1] - a[1], L = dx * dx + dy * dy;
  const t = L ? Math.max(0, Math.min(1, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / L)) : 0;
  return Math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dy);
}
const newPage = (n) => ({ name: `Sheet ${n}`, entities: [], view: { cx: 0, cy: 0, scale: 4 } });

export function initSketchbook({ state, INTENTS, intentOf, setIntent, toast, prefs, decimate }) {
  const $ = (s) => document.querySelector(s);
  const app = $('#app'), root = $('#book'), cv = $('#bookCanvas'), g = cv.getContext('2d');
  const book = load();
  let tool = 'pen', active = false, draft = null, pan = null, erasing = false, spaceDown = false, cursor = null, textBox = null;
  let redo = [];
  let W = 0, H = 0, dpr = 1;
  const page = () => book.pages[book.current];

  function load() {
    try {
      const b = JSON.parse(localStorage.getItem(STORE) || 'null');
      if (b && Array.isArray(b.pages) && b.pages.length && b.pages.every(p => Array.isArray(p.entities) && p.view)) {
        b.current = Math.min(Math.max(0, b.current | 0), b.pages.length - 1);
        return b;
      }
    } catch { /* corrupt or blocked storage: start fresh */ }
    return { pages: [newPage(1)], current: 0 };
  }
  let saveTimer = 0;
  function save() {
    clearTimeout(saveTimer);
    saveTimer = setTimeout(() => { try { localStorage.setItem(STORE, JSON.stringify(book)); } catch { /* full or private mode */ } }, 250);
  }

  // ── transforms: sheet mm (y up) <-> pixels ──
  function xform(view, w, h) {
    const k = view.scale;
    return {
      k,
      S: ([x, y]) => [w / 2 + (x - view.cx) * k, h / 2 - (y - view.cy) * k],
      M: (sx, sy) => [view.cx + (sx - w / 2) / k, view.cy - (sy - h / 2) / k],
    };
  }
  const xf = () => xform(page().view, W, H);
  function mmAt(ev) { const r = cv.getBoundingClientRect(); return xf().M(ev.clientX - r.left, ev.clientY - r.top); }
  function snap(p) {
    if (!$('#bookSnap').checked) return p;
    const s = minorStep(page().view.scale);
    return p.map(v => +(Math.round(v / s) * s).toFixed(6));
  }

  // ── drawing ──
  function colors(light) {
    if (light) return { paper: '#ffffff', ink: '#1d1d1b', muted: '#7a7974' };
    const cs = getComputedStyle(document.documentElement);
    return { paper: cs.getPropertyValue('--panel').trim() || '#fff', ink: cs.getPropertyValue('--text').trim() || '#1d1d1b', muted: cs.getPropertyValue('--muted').trim() || '#7a7974' };
  }

  function drawGrid(c, t, w, h, col) {
    const minor = minorStep(t.k), major = majorOf(minor);
    const [x0, y1] = t.M(0, 0), [x1, y0] = t.M(w, h);
    const lines = (step, alpha, width, skip) => {
      c.beginPath();
      for (let i = Math.ceil(x0 / step); i * step <= x1; i++) {
        const x = i * step; if (skip && skip(x)) continue;
        const sx = Math.round(t.S([x, 0])[0]) + 0.5; c.moveTo(sx, 0); c.lineTo(sx, h);
      }
      for (let i = Math.ceil(y0 / step); i * step <= y1; i++) {
        const y = i * step; if (skip && skip(y)) continue;
        const sy = Math.round(t.S([0, y])[1]) + 0.5; c.moveTo(0, sy); c.lineTo(w, sy);
      }
      c.globalAlpha = alpha; c.lineWidth = width; c.strokeStyle = col.ink; c.stroke(); c.globalAlpha = 1;
    };
    const onMajor = (v) => Math.abs(v / major - Math.round(v / major)) < 1e-6;
    lines(minor, 0.06, 1, onMajor);
    lines(major, 0.13, 1, (v) => Math.abs(v) < 1e-9);
    // origin crosshair
    const [ox, oy] = t.S([0, 0]);
    c.beginPath(); c.moveTo(Math.round(ox) + 0.5, 0); c.lineTo(Math.round(ox) + 0.5, h); c.moveTo(0, Math.round(oy) + 0.5); c.lineTo(w, Math.round(oy) + 0.5);
    c.globalAlpha = 0.28; c.strokeStyle = col.ink; c.stroke(); c.globalAlpha = 1;
    return { minor, major };
  }

  function pill(c, text, x, y, bg, fg = '#fff') {
    c.font = '600 11px system-ui, sans-serif';
    const w = c.measureText(text).width + 10;
    c.fillStyle = bg; c.beginPath(); c.roundRect(x - w / 2, y - 9, w, 18, 5); c.fill();
    c.fillStyle = fg; c.textAlign = 'center'; c.textBaseline = 'middle'; c.fillText(text, x, y + 0.5);
  }

  function arrowHead(c, a, b, size) {
    const ang = Math.atan2(b[1] - a[1], b[0] - a[0]);
    c.beginPath();
    c.moveTo(b[0], b[1]);
    c.lineTo(b[0] - size * Math.cos(ang - 0.45), b[1] - size * Math.sin(ang - 0.45));
    c.lineTo(b[0] - size * Math.cos(ang + 0.45), b[1] - size * Math.sin(ang + 0.45));
    c.closePath(); c.fill();
  }

  function drawEntity(c, t, e, col) {
    const color = intentOf(e.intent).color;
    c.strokeStyle = color; c.fillStyle = color; c.lineWidth = 2.2; c.lineCap = 'round'; c.lineJoin = 'round';
    if (e.type === 'free') {
      c.beginPath(); e.pts.forEach((p, i) => { const [x, y] = t.S(p); i ? c.lineTo(x, y) : c.moveTo(x, y); }); c.stroke();
    } else if (e.type === 'line') {
      const a = t.S(e.a), b = t.S(e.b);
      c.beginPath(); c.moveTo(...a); c.lineTo(...b); c.stroke();
      for (const p of [a, b]) { c.beginPath(); c.arc(p[0], p[1], 2.6, 0, Math.PI * 2); c.fill(); }
    } else if (e.type === 'rect') {
      const a = t.S(e.a), b = t.S(e.b);
      c.beginPath(); c.rect(Math.min(a[0], b[0]), Math.min(a[1], b[1]), Math.abs(b[0] - a[0]), Math.abs(b[1] - a[1])); c.stroke();
    } else if (e.type === 'circle') {
      const p = t.S(e.c);
      c.beginPath(); c.arc(p[0], p[1], e.r * t.k, 0, Math.PI * 2); c.stroke();
      c.beginPath(); c.moveTo(p[0] - 4, p[1]); c.lineTo(p[0] + 4, p[1]); c.moveTo(p[0], p[1] - 4); c.lineTo(p[0], p[1] + 4); c.lineWidth = 1.2; c.stroke();
    } else if (e.type === 'arrow') {
      const a = t.S(e.a), b = t.S(e.b);
      c.beginPath(); c.moveTo(...a); c.lineTo(...b); c.stroke();
      arrowHead(c, a, b, 13);
    } else if (e.type === 'dim') {
      const a = t.S(e.a), b = t.S(e.b), L = Math.hypot(b[0] - a[0], b[1] - a[1]) || 1;
      const nx = -(b[1] - a[1]) / L * 6, ny = (b[0] - a[0]) / L * 6;
      c.lineWidth = 1.4;
      c.beginPath(); c.moveTo(...a); c.lineTo(...b);
      c.moveTo(a[0] - nx, a[1] - ny); c.lineTo(a[0] + nx, a[1] + ny); c.moveTo(b[0] - nx, b[1] - ny); c.lineTo(b[0] + nx, b[1] + ny); c.stroke();
      arrowHead(c, b, a, 8); arrowHead(c, a, b, 8);
      pill(c, `${fmt(dist(e.a, e.b))} mm`, (a[0] + b[0]) / 2, (a[1] + b[1]) / 2, color);
    } else if (e.type === 'text') {
      const p = t.S(e.p);
      c.font = `500 ${Math.max(1, e.size * t.k)}px system-ui, sans-serif`;
      c.textAlign = 'left'; c.textBaseline = 'alphabetic'; c.fillText(e.text, p[0], p[1]);
    }
  }

  function liveLabel(e) {
    if (e.type === 'line' || e.type === 'arrow' || e.type === 'dim') return `${fmt(dist(e.a, e.b))} mm`;
    if (e.type === 'rect') return `${fmt(Math.abs(e.b[0] - e.a[0]))} × ${fmt(Math.abs(e.b[1] - e.a[1]))} mm`;
    if (e.type === 'circle') return `Ø${fmt(2 * dist(e.a, e.b))} mm`;
    return '';
  }

  function draw() {
    if (!active) return;
    const col = colors(false), t = xf();
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.fillStyle = col.paper; g.fillRect(0, 0, W, H);
    const grid = drawGrid(g, t, W, H, col);
    for (const e of page().entities) drawEntity(g, t, e, col);
    if (draft) {
      const e = draft.type === 'circle' ? { ...draft, c: draft.a, r: dist(draft.a, draft.b) } : draft;
      drawEntity(g, t, e, col);
      const lbl = liveLabel(draft);
      if (lbl && draft.type !== 'dim') { const [x, y] = t.S(draft.b); pill(g, lbl, x + 14, y - 16, '#1f6feb'); }
    }
    $('#bookStatus').textContent = `${cursor ? `x ${fmt(cursor[0])}  y ${fmt(cursor[1])} mm · ` : ''}grid ${fmt(grid.minor)} mm (bold every ${fmt(grid.major)})`;
  }

  function resize() {
    const r = root.getBoundingClientRect();
    if (!r.width || !r.height) return;
    dpr = Math.min(devicePixelRatio || 1, 2); W = r.width; H = r.height;
    cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr);
    draw();
  }
  new ResizeObserver(resize).observe(root);

  // ── geometry helpers ──
  function bbox(entities) {
    const pts = [];
    for (const e of entities) {
      if (e.type === 'free') pts.push(...e.pts);
      else if (e.type === 'circle') pts.push([e.c[0] - e.r, e.c[1] - e.r], [e.c[0] + e.r, e.c[1] + e.r]);
      else if (e.type === 'text') pts.push(e.p, [e.p[0] + e.text.length * e.size * 0.6, e.p[1] + e.size]);
      else pts.push(e.a, e.b);
    }
    if (!pts.length) return null;
    const xs = pts.map(p => p[0]), ys = pts.map(p => p[1]);
    return { min: [Math.min(...xs), Math.min(...ys)], max: [Math.max(...xs), Math.max(...ys)] };
  }
  function fitView(entities, w, h, margin = 0.12) {
    const b = bbox(entities);
    if (!b) return { cx: 0, cy: 0, scale: 4 };
    const sw = Math.max(b.max[0] - b.min[0], 1), sh = Math.max(b.max[1] - b.min[1], 1);
    const scale = Math.min(w * (1 - 2 * margin) / sw, h * (1 - 2 * margin) / sh, 60);
    return { cx: (b.min[0] + b.max[0]) / 2, cy: (b.min[1] + b.max[1]) / 2, scale };
  }
  function hitDist(e, p, t) {   // in screen px
    const P = t.S(p), S = t.S;
    if (e.type === 'free') { let d = Infinity; for (let i = 1; i < e.pts.length; i++) d = Math.min(d, segDist(P, S(e.pts[i - 1]), S(e.pts[i]))); return e.pts.length === 1 ? Math.hypot(...[0, 1].map(j => P[j] - S(e.pts[0])[j])) : d; }
    if (e.type === 'rect') { const [a, b] = [S(e.a), S(e.b)], c = [[a[0], a[1]], [b[0], a[1]], [b[0], b[1]], [a[0], b[1]]]; return Math.min(...c.map((q, i) => segDist(P, q, c[(i + 1) % 4]))); }
    if (e.type === 'circle') return Math.abs(Math.hypot(P[0] - S(e.c)[0], P[1] - S(e.c)[1]) - e.r * t.k);
    if (e.type === 'text') {
      g.font = `500 ${e.size * t.k}px system-ui, sans-serif`;
      const [x, y] = S(e.p), w = g.measureText(e.text).width, h = e.size * t.k;
      return P[0] >= x - 4 && P[0] <= x + w + 4 && P[1] >= y - h - 4 && P[1] <= y + 4 ? 0 : Infinity;
    }
    return segDist(P, S(e.a), S(e.b));
  }
  function eraseAt(ev) {
    const p = mmAt(ev), t = xf(), ents = page().entities;
    for (let i = ents.length - 1; i >= 0; i--) {
      if (hitDist(ents[i], p, t) <= 7) { ents.splice(i, 1); redo = []; save(); draw(); return; }
    }
  }
  function constrain(a, b, shift, type) {
    if (!shift) return b;
    const dx = b[0] - a[0], dy = b[1] - a[1];
    if (type === 'rect') { const s = Math.max(Math.abs(dx), Math.abs(dy)); return [a[0] + Math.sign(dx || 1) * s, a[1] + Math.sign(dy || 1) * s]; }
    if (type === 'circle') return b;
    const L = Math.hypot(dx, dy), ang = Math.round(Math.atan2(dy, dx) / (Math.PI / 12)) * (Math.PI / 12);
    return [a[0] + L * Math.cos(ang), a[1] + L * Math.sin(ang)];
  }
  function commit(e) { page().entities.push(e); redo = []; save(); draw(); }

  // ── pointer ──
  cv.addEventListener('contextmenu', (ev) => ev.preventDefault());
  cv.addEventListener('pointerdown', (ev) => {
    if (textBox) return;   // the open text box commits on blur first
    try { cv.setPointerCapture(ev.pointerId); } catch { /* ignore */ }
    const v = page().view;
    if (ev.button === 1 || ev.button === 2 || (ev.button === 0 && (tool === 'pan' || spaceDown))) {
      ev.preventDefault();
      pan = { x: ev.clientX, y: ev.clientY, cx: v.cx, cy: v.cy }; root.classList.add('panning'); return;
    }
    if (ev.button !== 0) return;
    const m = mmAt(ev);
    if (tool === 'erase') { erasing = true; eraseAt(ev); return; }
    if (tool === 'text') { ev.preventDefault(); openText(snap(m)); return; }
    if (tool === 'pen') draft = { type: 'free', intent: state.intent, pts: [m] };
    else { const s = snap(m); draft = { type: tool, intent: state.intent, a: s, b: s }; }
    draw();
  });
  cv.addEventListener('pointermove', (ev) => {
    cursor = mmAt(ev);
    const v = page().view;
    if (pan) { v.cx = pan.cx - (ev.clientX - pan.x) / v.scale; v.cy = pan.cy + (ev.clientY - pan.y) / v.scale; draw(); return; }
    if (erasing) { eraseAt(ev); return; }
    if (draft?.type === 'free') {
      const last = draft.pts.at(-1);
      if (dist(last, cursor) * v.scale >= 1.5) draft.pts.push(cursor);
    } else if (draft) draft.b = constrain(draft.a, snap(cursor), ev.shiftKey, draft.type);
    draw();
  });
  cv.addEventListener('pointerleave', () => { cursor = null; draw(); });
  const end = () => {
    if (pan) { pan = null; root.classList.remove('panning'); save(); }
    erasing = false;
    if (!draft) return;
    const d = draft; draft = null;
    const k = page().view.scale;
    if (d.type === 'free') { if (d.pts.length >= 2) commit({ type: 'free', intent: d.intent, pts: d.pts.map(r2) }); else draw(); return; }
    if (dist(d.a, d.b) * k < 3) { draw(); return; }
    if (d.type === 'circle') commit({ type: 'circle', intent: d.intent, c: r2(d.a), r: +dist(d.a, d.b).toFixed(3) });
    else commit({ type: d.type, intent: d.intent, a: r2(d.a), b: r2(d.b) });
  };
  cv.addEventListener('pointerup', end);
  cv.addEventListener('pointercancel', end);

  cv.addEventListener('wheel', (ev) => {
    ev.preventDefault();
    const v = page().view;
    if (prefs.scheme === 'trackpad' && !ev.ctrlKey) {   // two-finger scroll pans, pinch zooms
      v.cx += ev.deltaX / v.scale; v.cy -= ev.deltaY / v.scale;
    } else {
      let inward = ev.deltaY > 0;   // same direction as the 3D view (SolidWorks)
      if (prefs.reverseWheel) inward = !inward;
      if (ev.ctrlKey) inward = ev.deltaY < 0;   // pinch: fingers apart = zoom in
      const steps = Math.min(Math.abs(ev.deltaY) / (ev.ctrlKey ? 10 : 100), 3) || 1;
      const f = Math.pow(inward ? 1 / 0.85 : 0.85, steps);
      const r = cv.getBoundingClientRect(), sx = ev.clientX - r.left, sy = ev.clientY - r.top;
      const m = xf().M(sx, sy);
      v.scale = Math.min(400, Math.max(0.02, v.scale * f));
      v.cx = m[0] - (sx - W / 2) / v.scale; v.cy = m[1] + (sy - H / 2) / v.scale;
    }
    cursor = mmAt(ev);
    draw(); save();
  }, { passive: false });

  // ── text ──
  function openText(p) {
    const v = page().view, [x, y] = xf().S(p), size = 16 / v.scale;
    const input = document.createElement('input');
    input.className = 'book-text'; input.placeholder = 'Type, then Enter';
    input.style.left = `${x}px`; input.style.top = `${y - 16}px`;
    input.style.color = intentOf(state.intent).color;
    root.append(input); textBox = input;
    const intent = state.intent;
    let done = false;
    const finish = (keep) => {
      if (done) return; done = true;
      const text = input.value.trim();
      input.remove(); textBox = null;
      if (keep && text) commit({ type: 'text', intent, p: r2(p), text, size: +size.toFixed(3) });
    };
    input.onkeydown = (e) => {
      if (e.key === 'Enter' && !e.ctrlKey && !e.metaKey) { e.preventDefault(); finish(true); }
      else if (e.key === 'Escape') { e.preventDefault(); e.stopPropagation(); finish(false); }
    };
    input.onblur = () => finish(true);
    input.focus();   // pointerdown was preventDefault-ed, so focus stays here
    setTimeout(() => { if (textBox === input && document.activeElement !== input) input.focus(); }, 0);
  }

  // ── toolbar, pages bar ──
  const toolsEl = $('#bookTools');
  toolsEl.innerHTML = TOOLS.map(([id, key, title]) => `<button class="tool" data-btool="${id}" title="${title}"><svg viewBox="0 0 24 24">${ICON[id]}</svg><kbd>${key.toUpperCase()}</kbd></button>`).join('')
    + '<div class="divider"></div><div class="swatches"></div>';
  toolsEl.querySelectorAll('[data-btool]').forEach(b => b.onclick = () => setTool(b.dataset.btool));
  const swEl = toolsEl.querySelector('.swatches');
  INTENTS.forEach((it, i) => {
    const b = document.createElement('button');
    b.className = 'swatch'; b.style.setProperty('--c', it.color);
    b.title = `${it.label} (${i + 1})`;
    b.onclick = () => setIntent(it.id, false);
    swEl.append(b);
  });
  function syncIntent() { [...swEl.children].forEach((b, i) => b.classList.toggle('active', INTENTS[i].id === state.intent)); }
  function setTool(t) {
    tool = t;
    toolsEl.querySelectorAll('[data-btool]').forEach(b => b.classList.toggle('active', b.dataset.btool === t));
    root.dataset.tool = t;
    $('#bookHint').textContent = HINTS[t];
  }

  function renderPages() {
    const tabs = $('#bookTabs'); tabs.innerHTML = '';
    book.pages.forEach((p, i) => {
      const b = document.createElement('button');
      b.className = 'page-tab' + (i === book.current ? ' on' : '');
      b.textContent = p.name; b.title = 'Double-click to rename';
      b.onclick = () => { if (i !== book.current) { book.current = i; redo = []; draft = null; save(); renderPages(); draw(); } };
      b.ondblclick = () => rename(b, p);
      tabs.append(b);
    });
    $('#bookDelPage').hidden = book.pages.length < 2;
  }
  function rename(btn, p) {
    const input = document.createElement('input');
    input.className = 'page-rename'; input.value = p.name;
    btn.replaceWith(input); input.focus(); input.select();
    let done = false;
    const finish = (keep) => { if (done) return; done = true; if (keep && input.value.trim()) { p.name = input.value.trim().slice(0, 60); save(); } renderPages(); };
    input.onkeydown = (e) => { if (e.key === 'Enter') finish(true); else if (e.key === 'Escape') { e.stopPropagation(); finish(false); } };
    input.onblur = () => finish(true);
  }
  $('#bookAddPage').onclick = () => {
    let n = book.pages.length + 1;
    while (book.pages.some(p => p.name === `Sheet ${n}`)) n++;
    book.pages.push(newPage(n)); book.current = book.pages.length - 1; redo = [];
    save(); renderPages(); draw();
  };
  $('#bookDelPage').onclick = () => {
    const p = page();
    if (book.pages.length < 2) return;
    if (p.entities.length && !confirm(`Delete "${p.name}" and its drawing?`)) return;
    book.pages.splice(book.current, 1); book.current = Math.max(0, book.current - 1); redo = [];
    save(); renderPages(); draw();
  };
  $('#bookClear').onclick = () => {
    const p = page();
    if (p.entities.length && confirm(`Clear everything on "${p.name}"?`)) { p.entities = []; redo = []; save(); draw(); }
  };
  $('#bookFit').onclick = () => fit();
  $('#bookSnap').onchange = () => draw();
  function fit() { page().view = fitView(page().entities, W, H); save(); draw(); }

  // ── mode switch ──
  function setMode(m) {
    active = m === 'book';
    app.classList.toggle('book-mode', active);
    root.hidden = !active;
    document.querySelectorAll('[data-mode]').forEach(b => b.classList.toggle('on', b.dataset.mode === m));
    try { localStorage.setItem(MODE_STORE, m); } catch { /* ignore */ }
    if (active) { syncIntent(); renderPages(); requestAnimationFrame(resize); }
  }
  document.querySelectorAll('[data-mode]').forEach(b => b.onclick = () => setMode(b.dataset.mode));

  // ── keyboard (called by app.js while the sketchbook is showing; not while typing) ──
  window.addEventListener('keyup', (ev) => { if (ev.key === ' ') { spaceDown = false; root.classList.remove('space'); } });
  function onKeyDown(ev) {
    const k = ev.key.toLowerCase(), mod = ev.ctrlKey || ev.metaKey;
    if (ev.key === ' ') { spaceDown = true; root.classList.add('space'); return true; }
    if (mod && k === 'z' && !ev.shiftKey) { const e = page().entities.pop(); if (e) { redo.push(e); save(); draw(); } return true; }
    if (mod && (k === 'y' || (k === 'z' && ev.shiftKey))) { const e = redo.pop(); if (e) { page().entities.push(e); save(); draw(); } return true; }
    if (mod || ev.altKey) return false;
    if (k === 'escape') { draft = null; draw(); return true; }
    if (k === 'f') { fit(); return true; }
    const t = TOOLS.find(x => x[1] === k);
    if (t) { setTool(t[0]); return true; }
    return false;
  }

  // ── what Send carries ──
  const nonEmpty = () => book.pages.map((p, i) => ({ p, i })).filter(x => x.p.entities.length);
  function serialize() {
    return nonEmpty().map(({ p, i }) => ({
      n: i + 1, name: p.name, units: 'mm',
      axes: 'x right, y up; (0, 0) is the sheet origin (crosshair)',
      entities: p.entities.map((e, j) => {
        const it = intentOf(e.intent);
        const base = { n: j + 1, type: e.type, intent: it.label.toLowerCase(), color: it.color };
        if (e.type === 'free') {
          const b = bbox([e]);
          return { ...base, points: decimate(e.pts, 120).map(r2), length: e.pts.reduce((s, q, m) => m ? s + dist(q, e.pts[m - 1]) : 0, 0), bbox: { min: r2(b.min), max: r2(b.max) } };
        }
        if (e.type === 'circle') return { ...base, center: r2(e.c), diameter: 2 * e.r };
        if (e.type === 'text') return { ...base, at: r2(e.p), text: e.text, height: e.size };
        if (e.type === 'rect') return { ...base, corner1: r2(e.a), corner2: r2(e.b), width: Math.abs(e.b[0] - e.a[0]), height: Math.abs(e.b[1] - e.a[1]), center: r2([(e.a[0] + e.b[0]) / 2, (e.a[1] + e.b[1]) / 2]) };
        return { ...base, from: r2(e.a), to: r2(e.b), length: dist(e.a, e.b) };
      }),
    }));
  }
  function anchor(e) {
    if (e.type === 'free') return e.pts[0];
    if (e.type === 'circle') return [e.c[0] + e.r * 0.71, e.c[1] + e.r * 0.71];
    if (e.type === 'text') return [e.p[0], e.p[1] + e.size];   // above the text, not on it
    if (e.type === 'rect') return [Math.max(e.a[0], e.b[0]), Math.max(e.a[1], e.b[1])];
    return e.a;
  }
  function captureImages() {
    return nonEmpty().map(({ p, i }) => {
      const b = bbox(p.entities);
      const aspect = Math.max(0.4, Math.min(2.5, (b.max[0] - b.min[0] + 1) / (b.max[1] - b.min[1] + 1)));
      const w = aspect >= 1 ? 1400 : Math.round(1000 * aspect), h = aspect >= 1 ? Math.round(1400 / aspect) : 1000;
      const c = document.createElement('canvas'); c.width = w; c.height = h;
      const x = c.getContext('2d'), view = fitView(p.entities, w, h, 0.1), t = xform(view, w, h), col = colors(true);
      x.fillStyle = col.paper; x.fillRect(0, 0, w, h);
      const grid = drawGrid(x, t, w, h, col);
      p.entities.forEach(e => drawEntity(x, t, e, col));
      p.entities.forEach((e, j) => { const [ax, ay] = t.S(anchor(e)); pill(x, String(j + 1), ax + 10, ay - 12, intentOf(e.intent).color); });
      x.font = '12px system-ui, sans-serif'; x.fillStyle = col.muted; x.textAlign = 'left'; x.textBaseline = 'bottom';
      x.fillText(`${p.name} · grid ${fmt(grid.minor)} mm, bold lines every ${fmt(grid.major)} mm`, 10, h - 8);
      return { name: `sheet-${i + 1}`, caption: `Sketchbook sheet ${i + 1} "${p.name}" (2D, mm). Grid squares are ${fmt(grid.minor)} mm, bold lines every ${fmt(grid.major)} mm. Numbered badges match the sheet's entity numbers.`, dataUrl: c.toDataURL('image/png') };
    });
  }

  setTool('pen');
  let startMode = 'model';
  try { startMode = localStorage.getItem(MODE_STORE) === 'book' ? 'book' : 'model'; } catch { /* ignore */ }
  setMode(startMode);

  return {
    get active() { return active; },
    setMode, onKeyDown, syncIntent, serialize, captureImages,
    hasContent: () => nonEmpty().length > 0,
    entityCount: () => book.pages.reduce((s, p) => s + p.entities.length, 0),
    book,
  };
}
