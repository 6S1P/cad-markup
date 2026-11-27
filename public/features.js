// Reference planes, section view and sketching on planes (SolidWorks-style).
//
// Planes live in model space (mm, same frame as the exported file). Each plane has an origin, a unit
// normal and an in-plane basis (u, v) with v = normal × u, so sketch coordinates (u, v) map to 3D as
// origin + u·U + v·V. Sketches are stored in plane coordinates and sent to Claude in both 2D and 3D.

export function initFeatures(ctx) {
  const { THREE, camera, controls, stage, modelRoot, partsGroup, state } = ctx;
  const $ = (s) => document.querySelector(s);
  const V3 = THREE.Vector3;
  const ACCENT = '#d9774b', PLANE_C = '#5b7fc7';
  const r2 = (uv) => uv.map(x => Math.round(x * 1000) / 1000);

  const planesGroup = new THREE.Group();
  const sketchGroup = new THREE.Group();
  modelRoot.add(planesGroup, sketchGroup);

  let planes = [];
  let nextPlaneId = 1;
  let selectedPlaneId = null;
  let modelBoxLocal = new THREE.Box3(new V3(-50, -50, -50), new V3(50, 50, 50));
  const section = { on: false, planeId: null, offset: 0, flip: false, world: new THREE.Plane() };
  const clipArr = [section.world];
  let capMat = null;
  let pm = null;          // open property manager: { kind: 'plane' | 'section', ... }
  let sketch = null;      // active sketch
  let pickMode = null;    // 'face' (plane reference) | 'sketch-target'
  let down = null;        // last pointerdown position (click vs drag)

  // ───────────────────────── geometry helpers ─────────────────────────
  const invRoot = () => new THREE.Matrix4().copy(modelRoot.matrixWorld).invert();
  const toLocalPt = (p, uv, lift = 0) => p.origin.clone().addScaledVector(p.u, uv[0]).addScaledVector(p.v, uv[1]).addScaledVector(p.normal, lift);
  const toUV = (p, l) => { const d = l.clone().sub(p.origin); return [d.dot(p.u), d.dot(p.v)]; };
  const worldPlaneOf = (p) => new THREE.Plane().setFromNormalAndCoplanarPoint(p.normal, p.origin).applyMatrix4(modelRoot.matrixWorld);
  const dist2 = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1]);
  function basisU(n) {
    const ref = Math.abs(n.x) < 0.9 ? new V3(1, 0, 0) : new V3(0, 1, 0);
    return ref.sub(n.clone().multiplyScalar(ref.dot(n))).normalize();
  }
  function mkPlane(o) {
    const p = { id: nextPlaneId++, visible: !o.builtin, ...o };
    p.normal = p.normal.clone().normalize();
    p.u = p.u.clone().normalize();
    p.v = p.normal.clone().cross(p.u).normalize();
    return p;
  }
  function builtinPlanes() {
    const zUp = state.model?.up !== 'y';
    const defs = zUp
      ? [['Front Plane', [0, -1, 0], [1, 0, 0]], ['Top Plane', [0, 0, 1], [1, 0, 0]], ['Right Plane', [1, 0, 0], [0, 1, 0]]]
      : [['Front Plane', [0, 0, 1], [1, 0, 0]], ['Top Plane', [0, 1, 0], [1, 0, 0]], ['Right Plane', [1, 0, 0], [0, 0, -1]]];
    return defs.map(([name, n, u]) => mkPlane({ name, builtin: true, origin: new V3(), normal: new V3(...n), u: new V3(...u), def: { type: 'base' } }));
  }
  const planeById = (id) => planes.find(p => p.id === id);
  function corners() {
    const b = modelBoxLocal, out = [];
    for (const x of [b.min.x, b.max.x]) for (const y of [b.min.y, b.max.y]) for (const z of [b.min.z, b.max.z]) out.push(new V3(x, y, z));
    return out;
  }
  function extentsUV(p) {
    let u0 = Infinity, u1 = -Infinity, v0 = Infinity, v1 = -Infinity;
    for (const c of corners()) { const [a, b] = toUV(p, c); u0 = Math.min(u0, a); u1 = Math.max(u1, a); v0 = Math.min(v0, b); v1 = Math.max(v1, b); }
    const pad = state.size * 0.08;
    return [u0 - pad, u1 + pad, v0 - pad, v1 + pad];
  }
  function rangeAlong(p) {
    let a = Infinity, b = -Infinity;
    for (const c of corners()) { const d = c.clone().sub(p.origin).dot(p.normal); a = Math.min(a, d); b = Math.max(b, d); }
    return [a, b];
  }
  function disposeTree(o) {
    o.traverse(c => {
      if (c.isCSS2DObject) c.element.remove();
      c.geometry?.dispose?.();
      if (c.material && !c.userData.sharedMat) c.material.dispose?.();
    });
  }
  function clearGroup(g) { for (const c of [...g.children]) { g.remove(c); disposeTree(c); } }
  function hint(text) { $('#hint').textContent = text; }

  // ───────────────────────── plane visuals + tree ─────────────────────────
  function planeObj(p, { preview = false, selected = false } = {}) {
    const [u0, u1, v0, v1] = extentsUV(p);
    const g = new THREE.Group();
    const color = selected || preview ? ACCENT : PLANE_C;
    const c = [[u0, v0], [u1, v0], [u1, v1], [u0, v1]].map(uv => toLocalPt(p, uv));
    const geo = new THREE.BufferGeometry().setFromPoints([c[0], c[1], c[2], c[0], c[2], c[3]]);
    const fill = new THREE.Mesh(geo, new THREE.MeshBasicMaterial({ color, transparent: true, opacity: selected || preview ? 0.14 : 0.07, side: THREE.DoubleSide, depthWrite: false }));
    fill.userData.planeId = p.id; fill.renderOrder = 2;
    g.add(fill, ctx.makeLine([...c, c[0]], color, selected || preview ? 2 : 1.2, preview));
    const el = document.createElement('div');
    el.className = 'plane-label' + (selected || preview ? ' sel' : '');
    el.textContent = p.name;
    const lab = new ctx.CSS2DObject(el); lab.position.copy(c[3]); g.add(lab);
    return g;
  }
  function isShown(p) {
    return p.visible || p.id === selectedPlaneId || pickMode === 'sketch-target' || (sketch && sketch.planeId === p.id);
  }
  function refreshPlanes() {
    clearGroup(planesGroup);
    if (!state.model) return;
    for (const p of planes) if (isShown(p)) planesGroup.add(planeObj(p, { selected: p.id === selectedPlaneId }));
    if (pm?.kind === 'plane') { const prev = planeFromPM(); if (prev) planesGroup.add(planeObj({ ...prev, id: -1, name: pm.name || 'New plane' }, { preview: true })); }
    if (pm?.kind === 'section' && section.on) {
      const p = planeById(section.planeId);
      if (p) planesGroup.add(planeObj({ ...p, id: -2, name: `Section · ${section.offset.toFixed(2)} mm`, origin: p.origin.clone().addScaledVector(p.normal, section.offset) }, { preview: true }));
    }
    renderTree();
  }
  const ICON = {
    sketch: '<svg viewBox="0 0 24 24"><path d="M3 17 8 9h13l-5 8H3Z"/><path d="m9 15 3-4 3 2"/></svg>',
    normal: '<svg viewBox="0 0 24 24"><path d="M4 18h16M12 18V5m-4 4 4-4 4 4"/></svg>',
    del: '<svg viewBox="0 0 24 24"><path d="M5 7h14M10 7V4h4v3M7 7l1 13h8l1-13"/></svg>',
  };
  function renderTree() {
    const panel = $('#planesPanel');
    panel.hidden = !state.model;
    $('#planesCount').textContent = planes.length;
    const ul = $('#planesList'); ul.innerHTML = '';
    for (const p of planes) {
      const li = document.createElement('li');
      li.className = 'plane-row' + (p.id === selectedPlaneId ? ' sel' : '');
      li.innerHTML = `<input type="checkbox" title="Show" ${p.visible ? 'checked' : ''}><span class="pname" title="${ctx.escapeHtml(describePlane(p))}">${ctx.escapeHtml(p.name)}</span>
        <span class="row-actions"><button class="icon-btn" data-a="sketch" title="Sketch on this plane">${ICON.sketch}</button><button class="icon-btn" data-a="normal" title="Normal to (Ctrl+8)">${ICON.normal}</button>${p.builtin ? '' : `<button class="icon-btn" data-a="del" title="Delete plane">${ICON.del}</button>`}</span>`;
      li.querySelector('input').onchange = (e) => { p.visible = e.target.checked; refreshPlanes(); };
      li.querySelector('.pname').onclick = () => selectPlane(p.id === selectedPlaneId ? null : p.id);
      li.querySelector('[data-a=sketch]').onclick = () => enterSketch(p);
      li.querySelector('[data-a=normal]').onclick = () => normalTo(p);
      li.querySelector('[data-a=del]')?.addEventListener('click', () => deletePlane(p));
      ul.append(li);
    }
  }
  $('#planesToggle').onclick = () => $('#planesPanel').classList.toggle('collapsed');
  function describePlane(p) {
    const d = p.def || {};
    if (d.type === 'offset') return `${d.distance} mm from ${d.ref}`;
    if (d.type === 'face') return `on a face of ${d.body || 'the model'}${d.distance ? `, offset ${d.distance} mm` : ''}`;
    return 'Base plane through the origin';
  }
  function selectPlane(id) { selectedPlaneId = id; refreshPlanes(); }
  function deletePlane(p) {
    planes = planes.filter(x => x !== p);
    if (selectedPlaneId === p.id) selectedPlaneId = null;
    if (section.planeId === p.id) { section.on = false; section.planeId = null; applySection(); }
    refreshPlanes();
  }
  function normalTo(p) {
    const box = new THREE.Box3();
    const [u0, u1, v0, v1] = extentsUV(p);
    const pad = state.size * 0.06;   // the extents carry padding; frame the model area, not the padding
    for (const uv of [[u0 + pad, v0 + pad], [u1 - pad, v1 - pad], [u0 + pad, v1 - pad], [u1 - pad, v0 + pad]]) box.expandByPoint(toLocalPt(p, uv).applyMatrix4(modelRoot.matrixWorld));
    const n = p.normal.clone().transformDirection(modelRoot.matrixWorld);
    const v = p.v.clone().transformDirection(modelRoot.matrixWorld);
    ctx.frame(box, n, true, v);
  }

  // ───────────────────────── property manager (plane / section) ─────────────────────────
  function showChrome() {
    $('#confirmCorner').hidden = !(pm || sketch);
    $('#pm').hidden = !pm;
    document.querySelectorAll('[data-feature]').forEach(b => b.classList.toggle('active',
      (b.dataset.feature === 'plane' && pm?.kind === 'plane') || (b.dataset.feature === 'sketch' && (!!sketch || pickMode === 'sketch-target'))));
  }
  function planeOptions(selId) {
    return planes.map(p => `<option value="${p.id}" ${p.id === selId ? 'selected' : ''}>${ctx.escapeHtml(p.name)}</option>`).join('');
  }
  function openPlanePM() {
    if (!state.model) return ctx.toast('Load a model first.');
    exitSketch(true); closePM(false);
    const ref = selectedPlaneId || planes.find(p => p.name === 'Top Plane')?.id;
    pm = { kind: 'plane', ref: { type: 'plane', id: ref }, dist: 10, flip: false, name: `Plane${planes.filter(p => !p.builtin).length + 1}` };
    const el = $('#pm');
    el.innerHTML = `<div class="pm-head">Plane</div>
      <label class="pm-field">First reference
        <select id="pmRef">${planeOptions(ref)}<option value="face">Face on the model (click it)…</option></select></label>
      <div class="pm-info muted small" id="pmFaceInfo" hidden>Click a face on the model.</div>
      <label class="pm-field">Offset distance
        <span class="pm-row"><input type="number" id="pmDist" value="10" step="0.5"> mm</span></label>
      <label class="check"><input type="checkbox" id="pmFlip"> Flip offset</label>
      <label class="pm-field">Name <input type="text" id="pmName" value="${pm.name}"></label>`;
    $('#pmRef').onchange = (e) => {
      if (e.target.value === 'face') { pm.ref = { type: 'face', hit: null }; pickMode = 'face'; $('#pmFaceInfo').hidden = false; hint('Click a face on the model to place the plane on it'); }
      else { pm.ref = { type: 'plane', id: Number(e.target.value) }; pickMode = null; $('#pmFaceInfo').hidden = true; ctx.updateHint(); }
      refreshPlanes();
    };
    $('#pmDist').oninput = (e) => { pm.dist = Number(e.target.value) || 0; refreshPlanes(); };
    $('#pmFlip').onchange = (e) => { pm.flip = e.target.checked; refreshPlanes(); };
    $('#pmName').oninput = (e) => { pm.name = e.target.value; refreshPlanes(); };
    for (const id of ['pmDist', 'pmName']) $('#' + id).addEventListener('keydown', (e) => { if (e.key === 'Enter') pmOk(); if (e.key === 'Escape') pmCancel(); });
    showChrome(); refreshPlanes();
  }
  function planeFromPM() {
    if (pm?.kind !== 'plane') return null;
    const d = (pm.flip ? -1 : 1) * pm.dist;
    if (pm.ref.type === 'plane') {
      const r = planeById(pm.ref.id); if (!r) return null;
      return { origin: r.origin.clone().addScaledVector(r.normal, d), normal: r.normal.clone(), u: r.u.clone(), v: r.v.clone(), def: { type: 'offset', ref: r.name, distance: d } };
    }
    const h = pm.ref.hit; if (!h) return null;
    const n = h.normal.clone().normalize(), u = basisU(n);
    return { origin: h.point.clone().addScaledVector(n, d), normal: n, u, v: n.clone().cross(u), def: { type: 'face', body: h.body || null, point: ctx.r3(h.point), faceNormal: ctx.r3(n), distance: d } };
  }
  function openSectionPM() {
    if (!state.model) return ctx.toast('Load a model first.');
    exitSketch(true); closePM(false);
    const backup = { on: section.on, planeId: section.planeId, offset: section.offset, flip: section.flip };
    if (!section.planeId || !planeById(section.planeId)) {
      section.planeId = selectedPlaneId || planes.find(p => p.name === 'Front Plane')?.id;
      const [a, b] = rangeAlong(planeById(section.planeId));
      section.offset = Math.round((a + b) / 2 * 10) / 10;
    }
    section.on = true;
    pm = { kind: 'section', backup };
    const p = planeById(section.planeId);
    const [a, b] = rangeAlong(p);
    const el = $('#pm');
    el.innerHTML = `<div class="pm-head">Section View</div>
      <label class="pm-field">Section plane <select id="pmSecPlane">${planeOptions(section.planeId)}</select></label>
      <label class="pm-field">Offset
        <input type="range" id="pmSecRange" min="${a.toFixed(2)}" max="${b.toFixed(2)}" step="0.05" value="${section.offset}">
        <span class="pm-row"><input type="number" id="pmSecNum" step="0.1" value="${section.offset}"> mm</span></label>
      <label class="check"><input type="checkbox" id="pmSecFlip" ${section.flip ? 'checked' : ''}> Flip side</label>
      <div class="muted small">The cut faces are filled orange. Picking and drawing ignore the part that is cut away.</div>`;
    const setOffset = (v) => { section.offset = v; $('#pmSecRange').value = v; $('#pmSecNum').value = v; applySection(); refreshPlanes(); };
    $('#pmSecRange').oninput = (e) => setOffset(Number(e.target.value));
    $('#pmSecNum').oninput = (e) => setOffset(Number(e.target.value) || 0);
    $('#pmSecFlip').onchange = (e) => { section.flip = e.target.checked; applySection(); };
    $('#pmSecPlane').onchange = (e) => {
      section.planeId = Number(e.target.value);
      const [lo, hi] = rangeAlong(planeById(section.planeId));
      $('#pmSecRange').min = lo.toFixed(2); $('#pmSecRange').max = hi.toFixed(2);
      setOffset(Math.round((lo + hi) / 2 * 10) / 10);
    };
    applySection(); showChrome(); refreshPlanes();
  }
  function closePM(refresh = true) {
    if (!pm) return;
    pm = null; pickMode = pickMode === 'face' ? null : pickMode;
    $('#pm').innerHTML = '';
    showChrome(); ctx.updateHint();
    if (refresh) refreshPlanes();
  }
  function pmOk() {
    if (pm?.kind === 'plane') {
      const p = planeFromPM();
      if (!p) return ctx.toast('Pick a reference first.');
      const np = mkPlane({ ...p, name: (pm.name || '').trim() || `Plane${planes.length + 1}`, builtin: false });
      planes.push(np); selectedPlaneId = np.id;
    }
    closePM();
  }
  function pmCancel() {
    if (pm?.kind === 'section') Object.assign(section, pm.backup), applySection();
    closePM();
  }
  $('#ccOk').onclick = () => (sketch ? exitSketch(true) : pmOk());
  $('#ccCancel').onclick = () => (sketch ? exitSketch(false) : pmCancel());

  // ───────────────────────── section view ─────────────────────────
  function ensureCaps() {
    if (!capMat) capMat = new THREE.MeshBasicMaterial({ color: 0xe0874f, side: THREE.BackSide, clippingPlanes: clipArr });
    const meshes = [];
    partsGroup.traverse(o => { if (o.isMesh && !o.userData.isCap && !o.userData.hasCap) meshes.push(o); });
    for (const o of meshes) {
      const cap = new THREE.Mesh(o.geometry, capMat);
      cap.userData.isCap = true; cap.userData.sharedMat = true; cap.raycast = () => {};
      o.add(cap); o.userData.hasCap = true;
    }
  }
  function applySection() {
    const p = planeById(section.planeId);
    const active = section.on && !!p;
    if (active) {
      const keep = p.normal.clone().multiplyScalar(section.flip ? 1 : -1);   // default keeps the side behind the plane
      const pt = p.origin.clone().addScaledVector(p.normal, section.offset);
      section.world.copy(new THREE.Plane().setFromNormalAndCoplanarPoint(keep, pt).applyMatrix4(modelRoot.matrixWorld));
      ensureCaps();
    }
    const arr = active ? clipArr : [];
    partsGroup.traverse(o => {
      if (o.userData.isCap) { o.visible = active; return; }
      if (o.material) {
        if ((o.material.clippingPlanes || []).length !== arr.length) o.material.needsUpdate = true;
        o.material.clippingPlanes = arr;
      }
    });
    $('#sectionBtn').classList.toggle('on', active);
  }
  $('#sectionBtn').onclick = () => {
    if (pm?.kind === 'section') return pmOk();
    if (section.on) { section.on = false; applySection(); refreshPlanes(); return; }
    openSectionPM();
  };

  // ───────────────────────── sketch mode ─────────────────────────
  function snapshot(p) {
    return { name: p.name, origin: p.origin.clone(), normal: p.normal.clone(), u: p.u.clone(), v: p.v.clone(), def: p.def ? { ...p.def } : { type: 'base' } };
  }
  const gridStep = () => Math.pow(10, Math.floor(Math.log10(Math.max(state.size, 1) / 100)));
  const lift = () => state.size * 0.0006;

  function startSketchFlow() {
    if (!state.model) return ctx.toast('Load a model first.');
    if (sketch) return;
    const p = planeById(selectedPlaneId);
    if (p) return enterSketch(p);
    closePM(false);
    pickMode = 'sketch-target';
    hint('Click a plane or a flat face to sketch on · Esc to cancel');
    showChrome(); refreshPlanes();
  }
  function enterSketch(p, anno = null) {
    if (!state.model) return;
    closePM(false); pickMode = null;
    if (sketch) exitSketch(true);
    ctx.setTool('orbit');
    const plane = anno ? anno.plane : snapshot(p);
    sketch = { planeId: p ? p.id : null, plane, entities: anno ? JSON.parse(JSON.stringify(anno.entities)) : [], tool: 'line', op: null, anno, step: gridStep(), snapPt: null };
    if (anno) { anno.obj.visible = false; anno.label.visible = false; }
    if (p) selectedPlaneId = p.id;
    stage.classList.add('sketching');
    $('#sketchbar').hidden = false;
    $('#skTitle').textContent = `Sketch on ${plane.name}`;
    $('#skStep').textContent = `${sketch.step} mm`;
    buildGrid(); redrawSketch(); setSkTool('line');
    showChrome(); refreshPlanes();
    normalTo(plane);
  }
  function editSketch(a) { enterSketch(planes.find(p => p.name === a.plane.name && p.origin.distanceTo(a.plane.origin) < 1e-6) || null, a); }

  function exitSketch(ok) {
    if (!sketch) return;
    const s = sketch; sketch = null;
    clearGroup(sketchGroup);
    stage.classList.remove('sketching');
    $('#sketchbar').hidden = true;
    if (ok && s.entities.length) {
      const data = { plane: s.plane, entities: s.entities, points: [centroidOf(s.plane, s.entities)], normals: [s.plane.normal.clone()] };
      if (s.anno) { Object.assign(s.anno, data); ctx.attach(s.anno); s.anno.label.visible = true; ctx.renderList(); }
      else ctx.addAnno({ type: 'sketch', intent: state.intent, body: null, ...data });
    } else if (s.anno) {
      if (ok) ctx.removeAnno(s.anno);           // all entities deleted
      else { s.anno.obj.visible = true; s.anno.label.visible = true; }
    }
    showChrome(); refreshPlanes(); ctx.updateHint();
  }

  function setSkTool(t) {
    if (!sketch) return;
    sketch.tool = t; sketch.op = null; clearPreview();
    document.querySelectorAll('.sk-tool[data-sk]').forEach(b => b.classList.toggle('active', b.dataset.sk === t));
    const h = { line: 'Line: click points to chain · click-drag for one line · double-click, right-click or Esc to end',
      rect: 'Rectangle: click two corners (or drag)', circle: 'Circle: click the centre, then a point on the circle (or drag)',
      free: 'Freehand: drag to draw' }[t];
    hint(`${h} · middle-drag rotates · ✓ (Enter) finishes the sketch`);
  }
  document.querySelectorAll('.sk-tool[data-sk]').forEach(b => b.onclick = () => setSkTool(b.dataset.sk));
  $('#skUndo').onclick = () => undoEntity();
  function undoEntity() { if (!sketch) return; if (sketch.op) { sketch.op = null; clearPreview(); return; } sketch.entities.pop(); redrawSketch(); }

  function buildGrid() {
    const p = sketch.plane;
    let s = sketch.step;
    const [u0, u1, v0, v1] = extentsUV(p);
    while ((u1 - u0) / s > 240 || (v1 - v0) / s > 240) s *= 5;
    const minor = [], major = [];
    const a0 = Math.floor(u0 / s) * s, b0 = Math.floor(v0 / s) * s;
    for (let u = a0, i = Math.round(a0 / s); u <= u1; u += s, i++) (i % 10 === 0 ? major : minor).push(toLocalPt(p, [u, v0]), toLocalPt(p, [u, v1]));
    for (let v = b0, i = Math.round(b0 / s); v <= v1; v += s, i++) (i % 10 === 0 ? major : minor).push(toLocalPt(p, [u0, v]), toLocalPt(p, [u1, v]));
    const mk = (pts, op) => {
      const l = new THREE.LineSegments(new THREE.BufferGeometry().setFromPoints(pts), new THREE.LineBasicMaterial({ color: 0x7c8794, transparent: true, opacity: op, depthWrite: false }));
      l.raycast = () => {}; l.userData.grid = true; return l;
    };
    const g = new THREE.Group(); g.userData.grid = true;
    g.add(mk(minor, 0.16), mk(major, 0.38));
    // sketch origin (SolidWorks draws it as red arrows)
    const o = toLocalPt(p, [0, 0]), k = state.size * 0.05;
    g.add(ctx.makeLine([o, toLocalPt(p, [k, 0])], '#d33', 2), ctx.makeLine([o, toLocalPt(p, [0, k])], '#d33', 2));
    sketchGroup.add(g);
  }
  function entityPts(p, e, lf = lift()) {
    if (e.type === 'line') return [toLocalPt(p, e.a, lf), toLocalPt(p, e.b, lf)];
    if (e.type === 'rect') return [[e.a[0], e.a[1]], [e.b[0], e.a[1]], [e.b[0], e.b[1]], [e.a[0], e.b[1]], [e.a[0], e.a[1]]].map(uv => toLocalPt(p, uv, lf));
    if (e.type === 'circle') { const out = []; for (let i = 0; i <= 72; i++) { const t = i / 72 * Math.PI * 2; out.push(toLocalPt(p, [e.c[0] + e.r * Math.cos(t), e.c[1] + e.r * Math.sin(t)], lf)); } return out; }
    return e.pts.map(uv => toLocalPt(p, uv, lf));
  }
  function keyPoints(e) {
    if (e.type === 'line') return [e.a, e.b];
    if (e.type === 'rect') return [e.a, e.b, [e.a[0], e.b[1]], [e.b[0], e.a[1]]];
    if (e.type === 'circle') return [e.c];
    return [e.pts[0], e.pts[e.pts.length - 1]];
  }
  function centroidOf(p, ents) {
    const pts = ents.flatMap(e => e.type === 'circle' ? [e.c] : e.type === 'rect' ? [[(e.a[0] + e.b[0]) / 2, (e.a[1] + e.b[1]) / 2]] : keyPoints(e));
    const c = pts.reduce((s, q) => [s[0] + q[0], s[1] + q[1]], [0, 0]).map(x => x / Math.max(pts.length, 1));
    return toLocalPt(p, c, lift() * 3);
  }
  function redrawSketch() {
    for (const c of [...sketchGroup.children]) if (!c.userData.grid) { sketchGroup.remove(c); disposeTree(c); }
    const color = '#1f6feb';   // SolidWorks-ish blue while editing
    for (const e of sketch.entities) sketchGroup.add(ctx.makeLine(entityPts(sketch.plane, e), color, 2.5));
  }
  function clearPreview() {
    for (const c of [...sketchGroup.children]) if (c.userData.preview) { sketchGroup.remove(c); disposeTree(c); }
  }
  function dimLabel(text, uv) {
    const el = document.createElement('div'); el.className = 'dim'; el.textContent = text;
    const o = new ctx.CSS2DObject(el); o.position.copy(toLocalPt(sketch.plane, uv, lift() * 2)); o.userData.preview = true;
    return o;
  }

  /** Ray → plane coordinates (u, v), snapped to sketch points, H/V and the grid. */
  function eventUV(ev) {
    ctx.setRay(ev);
    const hit = new V3();
    if (!ctx.raycaster.ray.intersectPlane(worldPlaneOf(sketch.plane), hit)) return null;
    return toUV(sketch.plane, hit.applyMatrix4(invRoot()));
  }
  function toScreen(local) {
    const w = local.clone().applyMatrix4(modelRoot.matrixWorld).project(camera);
    const r = ctx.canvas.getBoundingClientRect();
    return [r.left + (w.x + 1) / 2 * r.width, r.top + (1 - w.y) / 2 * r.height];
  }
  function snapAt(ev) {
    const uv = eventUV(ev); if (!uv) return null;
    const cands = [[0, 0], ...sketch.entities.flatMap(keyPoints)];
    if (sketch.op?.kind === 'line') cands.push(sketch.op.start);
    let best = null, bd = 9;
    for (const c of cands) {
      const s = toScreen(toLocalPt(sketch.plane, c));
      const d = Math.hypot(s[0] - ev.clientX, s[1] - ev.clientY);
      if (d < bd) { bd = d; best = c; }
    }
    if (best) return { uv: [...best], how: 'point' };
    let out = uv, how = null;
    if ($('#skSnap').checked && !ev.altKey) { const s = sketch.step; out = [Math.round(uv[0] / s) * s, Math.round(uv[1] / s) * s]; how = 'grid'; }
    // horizontal / vertical inference while drawing a line (SolidWorks)
    const st = sketch.op?.kind === 'line' ? sketch.op.start : null;
    if (st) {
      const dx = out[0] - st[0], dy = out[1] - st[1], tol = Math.tan(THREE.MathUtils.degToRad(4));
      if (Math.abs(dy) <= Math.abs(dx) * tol) { out = [out[0], st[1]]; how = 'H'; }
      else if (Math.abs(dx) <= Math.abs(dy) * tol) { out = [st[0], out[1]]; how = 'V'; }
    }
    return { uv: out, how };
  }
  function showSnap(s) {
    for (const c of [...sketchGroup.children]) if (c.userData.snap) { sketchGroup.remove(c); disposeTree(c); }
    if (!s || s.how !== 'point') return;
    const m = ctx.dot(toLocalPt(sketch.plane, s.uv, lift() * 2), ACCENT, state.size * 0.004);
    m.userData.snap = true; sketchGroup.add(m);
  }
  function preview(s) {
    clearPreview();
    const op = sketch.op, p = sketch.plane, color = '#1f6feb';
    const add = (o) => { o.userData.preview = true; sketchGroup.add(o); };
    if (!op || !s) return;
    if (op.kind === 'line') {
      add(ctx.makeLine(entityPts(p, { type: 'line', a: op.start, b: s.uv }), color, 2, true));
      const L = dist2(op.start, s.uv), ang = Math.atan2(s.uv[1] - op.start[1], s.uv[0] - op.start[0]) * 180 / Math.PI;
      add(dimLabel(`${L.toFixed(2)} mm${s.how === 'H' ? ' · horizontal' : s.how === 'V' ? ' · vertical' : ` · ${ang.toFixed(1)}°`}`, s.uv));
    } else if (op.kind === 'rect') {
      add(ctx.makeLine(entityPts(p, { type: 'rect', a: op.a, b: s.uv }), color, 2, true));
      add(dimLabel(`${Math.abs(s.uv[0] - op.a[0]).toFixed(2)} × ${Math.abs(s.uv[1] - op.a[1]).toFixed(2)} mm`, s.uv));
    } else if (op.kind === 'circle') {
      const r = dist2(op.c, s.uv);
      add(ctx.makeLine(entityPts(p, { type: 'circle', c: op.c, r }), color, 2, true));
      add(dimLabel(`Ø ${(2 * r).toFixed(2)} mm`, s.uv));
    } else if (op.kind === 'free' && op.pts.length > 1) {
      add(ctx.makeLine(entityPts(p, { type: 'poly', pts: op.pts }), color, 2));
    }
  }
  function commit(e) { sketch.entities.push(e); redrawSketch(); }

  function sketchDown(ev) {
    const s = snapAt(ev); if (!s) return;
    const uv = s.uv, op = sketch.op, at = [ev.clientX, ev.clientY];
    switch (sketch.tool) {
      case 'line':
        if (!op) sketch.op = { kind: 'line', start: uv, at, fresh: true };
        else if (dist2(uv, op.start) < 1e-9) sketch.op = null;            // clicked the last point again: end the chain
        else { commit({ type: 'line', a: op.start, b: uv }); sketch.op = { kind: 'line', start: uv, at, fresh: false }; }
        break;
      case 'rect':
        if (!op) sketch.op = { kind: 'rect', a: uv, at };
        else { if (dist2(op.a, uv) > 1e-9) commit({ type: 'rect', a: op.a, b: uv }); sketch.op = null; }
        break;
      case 'circle':
        if (!op) sketch.op = { kind: 'circle', c: uv, at };
        else { const r = dist2(op.c, uv); if (r > 1e-9) commit({ type: 'circle', c: op.c, r }); sketch.op = null; }
        break;
      case 'free':
        sketch.op = { kind: 'free', pts: [eventUV(ev) || uv], last: at };
        break;
    }
    preview(s);
  }
  function sketchMove(ev) {
    const s = snapAt(ev); showSnap(s);
    const op = sketch.op;
    if (op?.kind === 'free' && (ev.buttons & 1)) {
      if (Math.hypot(ev.clientX - op.last[0], ev.clientY - op.last[1]) >= 3) { const uv = eventUV(ev); if (uv) { op.pts.push(uv); op.last = [ev.clientX, ev.clientY]; } }
    }
    preview(s);
  }
  function sketchUp(ev) {
    const op = sketch.op; if (!op) return;
    const dragged = op.at && Math.hypot(ev.clientX - op.at[0], ev.clientY - op.at[1]) > 6;
    const s = snapAt(ev);
    if (op.kind === 'free') {
      if (op.pts.length >= 2) commit({ type: 'poly', pts: op.pts });
      sketch.op = null;
    } else if (dragged && s) {
      if (op.kind === 'line' && op.fresh) { if (dist2(op.start, s.uv) > 1e-9) commit({ type: 'line', a: op.start, b: s.uv }); sketch.op = null; }
      else if (op.kind === 'rect') { if (dist2(op.a, s.uv) > 1e-9) commit({ type: 'rect', a: op.a, b: s.uv }); sketch.op = null; }
      else if (op.kind === 'circle') { const r = dist2(op.c, s.uv); if (r > 1e-9) commit({ type: 'circle', c: op.c, r }); sketch.op = null; }
    }
    preview(s);
  }

  // ───────────────────────── pointer / keyboard entry points (called by app.js) ─────────────────────────
  function pickPlaneHit(ev) {
    ctx.setRay(ev);
    const fills = [];
    planesGroup.traverse(o => { if (o.isMesh && o.userData.planeId > 0) fills.push(o); });
    const h = ctx.raycaster.intersectObjects(fills, false)[0];
    if (!h) return null;
    const model = ctx.pickSurface(ev);
    if (model && model.world.distanceTo(camera.position) < h.distance - state.size * 0.002) return null;
    return planeById(h.object.userData.planeId);
  }
  function onPointerDown(ev) {
    down = { x: ev.clientX, y: ev.clientY };
    if (ev.button !== 0 || !state.model) return false;
    if (sketch) { sketchDown(ev); return true; }
    if (pickMode === 'face') {
      const h = ctx.pickSurface(ev);
      if (h) { pm.ref = { type: 'face', hit: h }; $('#pmFaceInfo').textContent = `Face on ${h.body || 'model'} at (${ctx.r3(h.point).join(', ')})`; refreshPlanes(); }
      return true;
    }
    if (pickMode === 'sketch-target') {
      const p = pickPlaneHit(ev);
      if (p) { pickMode = null; enterSketch(p); return true; }
      const h = ctx.pickSurface(ev);
      if (h) {
        const n = h.normal.clone().normalize(), u = basisU(n);
        const np = mkPlane({ name: `Plane on ${h.body || 'face'} ${planes.length - 2}`, builtin: false, origin: h.point.clone(), normal: n, u,
          def: { type: 'face', body: h.body || null, point: ctx.r3(h.point), faceNormal: ctx.r3(n), distance: 0 } });
        planes.push(np); pickMode = null; enterSketch(np);
      }
      return true;
    }
    return false;
  }
  function onPointerMove(ev) { if (sketch && ev.target === ctx.canvas) sketchMove(ev); }
  function onPointerUp(ev) {
    const moved = down ? Math.hypot(ev.clientX - down.x, ev.clientY - down.y) : 99;
    if (sketch) {
      if (ev.button === 0) { sketchUp(ev); return true; }
      if (ev.button === 2 && moved < 4) { sketch.op = null; clearPreview(); return true; }   // right-click ends the chain
      return false;
    }
    if (pickMode) return ev.button === 0;
    // plain click on a plane selects it (like clicking a plane in the SolidWorks graphics area)
    if (ev.button === 0 && moved < 4 && state.tool === 'orbit' && ev.target === ctx.canvas) {
      const p = pickPlaneHit(ev);
      if (p) selectPlane(p.id);
    }
    return false;
  }
  function onDblClick() { if (sketch?.tool === 'line') { sketch.op = null; clearPreview(); } }
  function onKeyDown(ev) {
    const k = ev.key.toLowerCase();
    if (sketch) {
      if (k === 'escape') { if (sketch.op) { sketch.op = null; clearPreview(); } return true; }
      if (k === 'enter') { exitSketch(true); return true; }
      if ((ev.ctrlKey || ev.metaKey) && k === 'z') { undoEntity(); return true; }
      if (!ev.ctrlKey && !ev.metaKey && !ev.altKey) {
        const t = { l: 'line', r: 'rect', c: 'circle', p: 'free' }[k];
        if (t) { setSkTool(t); return true; }
      }
      return false;
    }
    if (pickMode && k === 'escape') { pickMode = null; if (pm?.kind === 'plane') $('#pmRef').value = String(planes[0].id); ctx.updateHint(); showChrome(); refreshPlanes(); return true; }
    if (pm && k === 'enter') { pmOk(); return true; }
    if (pm && k === 'escape') { pmCancel(); return true; }
    return false;
  }
  function shortcut(k) { if (k === 's') startSketchFlow(); }

  document.querySelector('[data-feature=plane]').onclick = () => (pm?.kind === 'plane' ? pmCancel() : openPlanePM());
  document.querySelector('[data-feature=sketch]').onclick = () => (sketch ? exitSketch(true) : startSketchFlow());

  // ───────────────────────── settings popover ─────────────────────────
  const pop = $('#settingsPop');
  $('#settingsBtn').onclick = (e) => { e.stopPropagation(); pop.hidden = !pop.hidden; };
  document.addEventListener('pointerdown', (e) => { if (!pop.hidden && !e.target.closest('.settings-wrap')) pop.hidden = true; });
  document.querySelectorAll('input[name=scheme]').forEach(r => {
    r.checked = r.value === ctx.prefs.scheme;
    r.onchange = () => { ctx.prefs.scheme = r.value; controls.scheme = r.value; ctx.savePrefs(); ctx.updateHint(); };
  });
  $('#reverseWheel').checked = !!ctx.prefs.reverseWheel;
  $('#reverseWheel').onchange = (e) => { ctx.prefs.reverseWheel = e.target.checked; controls.reverseWheel = e.target.checked; ctx.savePrefs(); };

  // ───────────────────────── serialisation for Claude ─────────────────────────
  function planeJSON(p) {
    return { name: p.name, origin: ctx.r3(p.origin), normal: ctx.r3(p.normal), u: ctx.r3(p.u), v: ctx.r3(p.v), definition: p.def || { type: 'base' } };
  }
  function describeEntities(ents) {
    const n = { line: 0, rect: 0, circle: 0, poly: 0 };
    ents.forEach(e => n[e.type]++);
    const words = { line: ['line', 'lines'], rect: ['rectangle', 'rectangles'], circle: ['circle', 'circles'], poly: ['freehand curve', 'freehand curves'] };
    return Object.entries(n).filter(([, c]) => c).map(([t, c]) => `${c} ${words[t][c > 1 ? 1 : 0]}`).join(', ') || 'empty';
  }
  function serializeSketch(a, base) {
    const p = a.plane, R = ctx.r3;
    const ents = a.entities.map(e => {
      if (e.type === 'line') return { type: 'line', a: r2(e.a), b: r2(e.b), a3: R(toLocalPt(p, e.a)), b3: R(toLocalPt(p, e.b)), length: +dist2(e.a, e.b).toFixed(3) };
      if (e.type === 'rect') {
        const cs = [[e.a[0], e.a[1]], [e.b[0], e.a[1]], [e.b[0], e.b[1]], [e.a[0], e.b[1]]];
        return { type: 'rect', corner1: r2(e.a), corner2: r2(e.b), width: +Math.abs(e.b[0] - e.a[0]).toFixed(3), height: +Math.abs(e.b[1] - e.a[1]).toFixed(3),
          center: r2([(e.a[0] + e.b[0]) / 2, (e.a[1] + e.b[1]) / 2]), corners3: cs.map(uv => R(toLocalPt(p, uv))) };
      }
      if (e.type === 'circle') return { type: 'circle', center: r2(e.c), center3: R(toLocalPt(p, e.c)), radius: +e.r.toFixed(3), diameter: +(2 * e.r).toFixed(3) };
      const pts = ctx.decimate(e.pts, 60);
      return { type: 'freehand', points: pts.map(r2), points3: pts.map(uv => R(toLocalPt(p, uv))) };
    });
    return { ...base, plane: planeJSON(p), entities: ents, centroid: R(a.points[0]) };
  }
  function serializePlanes() { return planes.filter(p => !p.builtin).map(planeJSON); }
  function serializeSection() {
    const p = planeById(section.planeId);
    if (!section.on || !p) return null;
    return { plane: p.name, offset: +section.offset.toFixed(3), point: ctx.r3(p.origin.clone().addScaledVector(p.normal, section.offset)),
      planeNormal: ctx.r3(p.normal), keptSide: section.flip ? 'along +normal' : 'along -normal' };
  }

  // ───────────────────────── lifecycle ─────────────────────────
  function onModelLoaded() {
    if (sketch) { sketch = null; clearGroup(sketchGroup); stage.classList.remove('sketching'); $('#sketchbar').hidden = true; }
    pm = null; pickMode = null; $('#pm').innerHTML = '';
    nextPlaneId = 1; planes = builtinPlanes(); selectedPlaneId = null;
    section.on = false; section.planeId = null; section.offset = 0; section.flip = false;
    capMat = null;
    const wb = new THREE.Box3().setFromObject(partsGroup), inv = invRoot();
    modelBoxLocal = new THREE.Box3();
    for (const x of [wb.min.x, wb.max.x]) for (const y of [wb.min.y, wb.max.y]) for (const z of [wb.min.z, wb.max.z]) modelBoxLocal.expandByPoint(new V3(x, y, z).applyMatrix4(inv));
    applySection(); showChrome(); refreshPlanes();
  }

  return {
    clipPlane: () => (section.on && planeById(section.planeId) ? section.world : null),
    pickPlaneWorld: (ray) => {
      if (!sketch) return null;
      const hit = new V3();
      return ray.intersectPlane(worldPlaneOf(sketch.plane), hit) ? hit : null;
    },
    onPointerDown, onPointerMove, onPointerUp, onDblClick, onKeyDown, shortcut,
    normalToSelected: () => { const p = sketch ? sketch.plane : planeById(selectedPlaneId); if (p) normalTo(p); else ctx.toast('Select a plane first (Planes list or click one).'); },
    buildSketchObject: (a, color) => {
      const g = new THREE.Group();
      for (const e of a.entities) g.add(ctx.makeLine(entityPts(a.plane, e), color, 3));
      return g;
    },
    editSketch, finishSketch: () => exitSketch(true), describeEntities, serializeSketch, serializePlanes, serializeSection, onModelLoaded,
    get sketching() { return !!sketch; },
  };
}
