import * as THREE from 'three';
import { CadControls } from './cadcontrols.js';
import { initFeatures } from './features.js';
import { initSketchbook } from './sketchbook.js';
import { STLLoader } from 'three/addons/loaders/STLLoader.js';
import { OBJLoader } from 'three/addons/loaders/OBJLoader.js';
import { GLTFLoader } from 'three/addons/loaders/GLTFLoader.js';
import { ThreeMFLoader } from 'three/addons/loaders/3MFLoader.js';
import { Line2 } from 'three/addons/lines/Line2.js';
import { LineMaterial } from 'three/addons/lines/LineMaterial.js';
import { LineGeometry } from 'three/addons/lines/LineGeometry.js';
import { CSS2DRenderer, CSS2DObject } from 'three/addons/renderers/CSS2DRenderer.js';
import { computeBoundsTree, disposeBoundsTree, acceleratedRaycast } from 'three-mesh-bvh';

THREE.BufferGeometry.prototype.computeBoundsTree = computeBoundsTree;
THREE.BufferGeometry.prototype.disposeBoundsTree = disposeBoundsTree;
THREE.Mesh.prototype.raycast = acceleratedRaycast;

const $ = (s) => document.querySelector(s);
const INTENTS = [
  { id: 'remove', label: 'Remove', color: '#e5484d' },
  { id: 'add', label: 'Add', color: '#30a46c' },
  { id: 'change', label: 'Change', color: '#3e7bfa' },
  { id: 'note', label: 'Note', color: '#f5a524' },
];
const intentOf = (id) => INTENTS.find(i => i.id === id) || INTENTS[3];
const TYPE_LABEL = { pin: 'Pin', stroke: 'Stroke', arrow: 'Arrow', measure: 'Measure', sketch: 'Sketch' };
const HINTS = {
  orbit: 'Middle-drag rotate · Ctrl+middle pan · scroll zoom · Ctrl+1–7 views · click a mark to select',
  pen: 'Draw on the surface · middle-drag to rotate',
  pin: 'Click the surface to pin a note',
  arrow: 'Drag from the surface to show a direction (click for a normal arrow)',
  measure: 'Click the first point',
  erase: 'Click a mark to delete it',
};

// ───────────────────────── State ─────────────────────────
const state = {
  tool: 'orbit',
  intent: 'change',
  model: null,          // model meta from the hub
  size: 100,            // model diagonal (mm)
  annos: [],            // {id, type, intent, note, body, points[], normals[], obj, label}
  selected: null,
  pendingMeasure: null, // {point, normal, body, marker}
  sessions: [],
  target: null,
  nextId: 1,
};

// ───────────────────────── Three setup ─────────────────────────
const stage = $('#stage');
const canvas = $('#canvas');
const renderer = new THREE.WebGLRenderer({ canvas, antialias: true, alpha: true, preserveDrawingBuffer: true });
renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
renderer.setClearColor(0x000000, 0);

const labelRenderer = new CSS2DRenderer();
labelRenderer.domElement.style.position = 'absolute';
labelRenderer.domElement.style.inset = '0';
labelRenderer.domElement.style.pointerEvents = 'none';
$('#labels').appendChild(labelRenderer.domElement);

const scene = new THREE.Scene();
const camera = new THREE.PerspectiveCamera(35, 1, 0.1, 100000);
camera.position.set(200, 150, 200);
scene.add(camera);
scene.add(new THREE.HemisphereLight(0xffffff, 0x8d8d8d, 1.7));
const key = new THREE.DirectionalLight(0xffffff, 1.8);
key.position.set(0.6, 1, 0.8);
camera.add(key); // light follows the view, like a CAD viewer

const controls = new CadControls(camera, canvas, { pick: (x, y) => pickWorldAt(x, y) });
const prefs = loadPrefs();
controls.scheme = prefs.scheme; controls.reverseWheel = prefs.reverseWheel;
function loadPrefs() {
  try { return { scheme: 'solidworks', reverseWheel: false, ...JSON.parse((localStorage.getItem('cadmarkup.prefs') ?? localStorage.getItem('cadsketch.prefs')) || '{}') }; }
  catch { return { scheme: 'solidworks', reverseWheel: false }; }
}
function savePrefs() { try { localStorage.setItem('cadmarkup.prefs', JSON.stringify(prefs)); } catch { /* private mode */ } }
// rotation-centre marker (SolidWorks shows one while you rotate)
const pivotMarker = new THREE.Mesh(new THREE.SphereGeometry(1, 16, 12), new THREE.MeshBasicMaterial({ color: 0xd9774b, depthTest: false, transparent: true, opacity: 0.85 }));
pivotMarker.renderOrder = 999; pivotMarker.visible = false; scene.add(pivotMarker);
controls.addEventListener('pivot', (e) => {
  pivotMarker.visible = !!e.point;
  if (e.point) { pivotMarker.position.copy(e.point); pivotMarker.scale.setScalar(state.size * 0.006); }
});

const modelRoot = new THREE.Group();   // model space (mm, file's own axes)
const partsGroup = new THREE.Group();
const annoGroup = new THREE.Group();
modelRoot.add(partsGroup, annoGroup);
scene.add(modelRoot);
let grid = null;

const raycaster = new THREE.Raycaster();
raycaster.firstHitOnly = true;
const lineMaterials = new Set();

function resize() {
  const r = stage.getBoundingClientRect();
  renderer.setSize(r.width, r.height, false);
  labelRenderer.setSize(r.width, r.height);
  camera.aspect = r.width / Math.max(1, r.height);
  camera.updateProjectionMatrix();
  for (const m of lineMaterials) m.resolution.set(r.width, r.height);
}
new ResizeObserver(resize).observe(stage);

// ───────────────────────── Loading ─────────────────────────
const loaders = { stl: new STLLoader(), obj: new OBJLoader(), glb: new GLTFLoader(), gltf: new GLTFLoader(), '3mf': new ThreeMFLoader() };
const TINTS = [0xc9ccd1, 0xbfc6cf, 0xd0cbc3, 0xc3cdc6, 0xcfc6cc, 0xc6c9d3];

function partMaterial(i) {
  return new THREE.MeshStandardMaterial({
    color: TINTS[i % TINTS.length], roughness: 0.55, metalness: 0.08,
    side: THREE.DoubleSide, polygonOffset: true, polygonOffsetFactor: 1, polygonOffsetUnits: 1,
  });
}

async function loadParts(parts) {
  const objects = [];
  for (const [i, part] of parts.entries()) {
    const fmt = part.format || part.name.split('.').pop().toLowerCase();
    const loader = loaders[fmt];
    if (!loader) throw new Error(`Unsupported format: ${fmt}`);
    let buffer = part.buffer;
    if (!buffer) {   // served by the hub, which wants the token (loader.loadAsync can't send it)
      const r = await hubFetch(part.url);
      if (!r.ok) throw new Error(`Could not load ${part.name} (HTTP ${r.status})`);
      buffer = await r.arrayBuffer();
    }
    const result = fmt === 'obj' ? loader.parse(new TextDecoder().decode(buffer)) : fmt === 'glb' || fmt === 'gltf' ? await loader.parseAsync(buffer, '') : loader.parse(buffer);
    let obj;
    if (result.isBufferGeometry) obj = new THREE.Mesh(result, partMaterial(i));
    else obj = result.scene || result;
    obj.traverse(o => {
      if (!o.isMesh) return;
      o.material = partMaterial(i);
      o.userData.body = part.name;
      o.geometry.computeBoundsTree();
      const edges = new THREE.LineSegments(new THREE.EdgesGeometry(o.geometry, 28), new THREE.LineBasicMaterial({ color: 0x222222, transparent: true, opacity: 0.4 }));
      edges.userData.isEdges = true;
      edges.raycast = () => {};
      o.add(edges);
    });
    obj.userData.partName = part.name;
    objects.push(obj);
  }
  return objects;
}

async function showModel(model, { keepMarkup = false } = {}) {
  try {
    toast(`Loading ${model.title}…`);
    const objects = await loadParts(model.parts);
    partsGroup.traverse(o => { if (o.isMesh) o.geometry.disposeBoundsTree?.(); o.geometry?.dispose?.(); });
    partsGroup.clear();
    if (!keepMarkup) clearMarkup();
    objects.forEach(o => partsGroup.add(o));
    modelRoot.rotation.set(model.up === 'y' ? 0 : -Math.PI / 2, 0, 0);
    modelRoot.updateMatrixWorld(true);
    const localBox = new THREE.Box3().setFromObject(partsGroup);
    // setFromObject is in world space; size is rotation-invariant enough for sizing
    state.size = localBox.getSize(new THREE.Vector3()).length() || 100;
    state.model = model;
    $('#modelTitle').textContent = model.title;
    renderSessions(state.sessions, model.sessionId);
    $('#empty').hidden = true;
    buildGrid();
    buildPartsPanel(objects);
    features?.onModelLoaded();
    setView('iso', false);
    toast(`Loaded ${model.title}`);
    updateHint();
  } catch (err) {
    console.error(err);
    toast(`Could not load model: ${err.message}`);
  }
}

function buildGrid() {
  if (grid) scene.remove(grid);
  const box = new THREE.Box3().setFromObject(partsGroup);
  const size = box.getSize(new THREE.Vector3());
  const span = Math.max(size.x, size.z) * 3;
  const step = niceStep(span / 30);
  const divisions = Math.round(span / step);
  grid = new THREE.GridHelper(divisions * step, divisions, 0x9a9a95, 0xb5b5b0);
  grid.material.transparent = true; grid.material.opacity = 0.35; grid.material.depthWrite = false;
  const c = box.getCenter(new THREE.Vector3());
  grid.position.set(c.x, box.min.y - state.size * 0.002, c.z);
  grid.raycast = () => {};
  scene.add(grid);
}
function niceStep(x) { const p = 10 ** Math.floor(Math.log10(x)); return [1, 2, 5, 10].map(m => m * p).find(v => v >= x); }

function buildPartsPanel(objects) {
  const list = $('#partsList'); list.innerHTML = '';
  $('#partsPanel').hidden = objects.length < 2;
  $('#partsPanel').classList.toggle('collapsed', objects.length > 8);   // long lists start folded
  $('#partsCount').textContent = objects.length;
  objects.forEach(o => {
    const li = document.createElement('li');
    const cb = document.createElement('input'); cb.type = 'checkbox'; cb.checked = true;
    cb.onchange = () => { o.visible = cb.checked; };
    const span = document.createElement('span'); span.textContent = o.userData.partName; span.title = o.userData.partName;
    li.append(cb, span); list.append(li);
  });
}
$('#partsToggle').onclick = () => $('#partsPanel').classList.toggle('collapsed');

// ───────────────────────── Camera ─────────────────────────
const tmpV = new THREE.Vector3();
function viewDirLocal(name) {
  const zUp = state.model?.up !== 'y';
  const d = {   // SolidWorks standard views (Ctrl+1..7)
    iso: zUp ? [1, -1, 0.85] : [1, 0.85, 1],
    top: zUp ? [0, 0, 1] : [0, 1, 0],
    bottom: zUp ? [0, 0, -1] : [0, -1, 0],
    front: zUp ? [0, -1, 0] : [0, 0, 1],
    back: zUp ? [0, 1, 0] : [0, 0, -1],
    right: [1, 0, 0],
    left: [-1, 0, 0],
  }[name] || [1, -1, 0.85];
  return new THREE.Vector3(...d).normalize();
}
function localDirToWorld(v) { return v.clone().applyQuaternion(modelRoot.quaternion); }

/** Model "up" and a fallback up for views that look straight along it, in world space. */
function upFor(dirWorld) {
  const zUp = state.model?.up !== 'y';
  const modelUp = localDirToWorld(new THREE.Vector3(...(zUp ? [0, 0, 1] : [0, 1, 0])));
  if (Math.abs(dirWorld.dot(modelUp)) < 0.98) return modelUp;
  return localDirToWorld(new THREE.Vector3(...(zUp ? [0, 1, 0] : [0, 0, -1]))).multiplyScalar(Math.sign(dirWorld.dot(modelUp)) || 1);
}

function frame(box, dirWorld, animate = true, upWorld = null) {
  const center = box.getCenter(new THREE.Vector3());
  const radius = box.getBoundingSphere(new THREE.Sphere()).radius || 50;
  const fov = THREE.MathUtils.degToRad(camera.fov);
  const fit = Math.min(fov, 2 * Math.atan(Math.tan(fov / 2) * camera.aspect));
  const dist = radius / Math.sin(fit / 2) * 1.08;
  const pos = center.clone().addScaledVector(dirWorld, dist);
  const up = upWorld || upFor(dirWorld);
  const quat = new THREE.Quaternion().setFromRotationMatrix(new THREE.Matrix4().lookAt(pos, center, up));
  if (!animate) { camera.position.copy(pos); controls.target.copy(center); camera.quaternion.copy(quat); camera.up.copy(up); controls._clip(); return; }
  tween(pos, center, quat, up);
}
let tweenRaf = 0;
function tween(p1, t1, q1, up1, ms = 420) {
  cancelAnimationFrame(tweenRaf);
  const p0 = camera.position.clone(), t0 = controls.target.clone(), q0 = camera.quaternion.clone();
  const start = performance.now();
  const step = (now) => {
    const k = Math.min(1, (now - start) / ms), e = 1 - Math.pow(1 - k, 3);
    camera.position.lerpVectors(p0, p1, e); controls.target.lerpVectors(t0, t1, e);
    camera.quaternion.slerpQuaternions(q0, q1, e);
    controls._clip();
    if (k < 1) tweenRaf = requestAnimationFrame(step); else camera.up.copy(up1);
  };
  tweenRaf = requestAnimationFrame(step);
}
function setView(name, animate = true) {
  if (!state.model) return;
  const box = new THREE.Box3().setFromObject(partsGroup);
  if (name === 'fit') return frame(box, camera.position.clone().sub(controls.target).normalize(), animate, camera.up.clone());
  frame(box, localDirToWorld(viewDirLocal(name)), animate);
}
document.querySelectorAll('[data-view]').forEach(b => b.onclick = () => setView(b.dataset.view));

$('#xray').onclick = (e) => {
  const on = e.currentTarget.classList.toggle('on');
  partsGroup.traverse(o => { if (o.isMesh) { o.material.transparent = on; o.material.opacity = on ? 0.32 : 1; o.material.depthWrite = !on; o.material.needsUpdate = true; } });
};
$('#edges').onclick = (e) => {
  const on = e.currentTarget.classList.toggle('on');
  partsGroup.traverse(o => { if (o.userData.isEdges) o.visible = on; });
};

// ───────────────────────── Picking ─────────────────────────
const ndc = new THREE.Vector2();
function setRay(ev) {
  const r = canvas.getBoundingClientRect();
  ndc.set(((ev.clientX - r.left) / r.width) * 2 - 1, -((ev.clientY - r.top) / r.height) * 2 + 1);
  raycaster.setFromCamera(ndc, camera);
}
function visibleMeshes() {
  const out = [];
  partsGroup.traverseVisible(o => { if (o.isMesh) out.push(o); });
  return out;
}
const invRoot = new THREE.Matrix4();
let features = null;   // planes / section view / sketching (features.js), set up below
let book = null;       // the 2D sketchbook (sketchbook.js), set up below
/** First model hit along the current ray that isn't cut away by the section view. */
function firstVisibleHit() {
  const clip = features?.clipPlane();
  raycaster.firstHitOnly = !clip;
  const hits = raycaster.intersectObjects(visibleMeshes(), false);
  raycaster.firstHitOnly = true;
  return clip ? hits.find(h => clip.distanceToPoint(h.point) >= -1e-4) : hits[0];
}
/** World point under a screen position (camera rotate/zoom centre). */
function pickWorldAt(clientX, clientY) {
  if (!state.model) return null;
  setRay({ clientX, clientY });
  const hit = firstVisibleHit();
  return hit ? hit.point.clone() : (features?.pickPlaneWorld(raycaster.ray) || null);
}
function pickSurface(ev) {
  setRay(ev);
  const hit = firstVisibleHit();
  if (!hit) return null;
  const nWorld = hit.face.normal.clone().transformDirection(hit.object.matrixWorld);
  if (nWorld.dot(raycaster.ray.direction) > 0) nWorld.negate();
  invRoot.copy(modelRoot.matrixWorld).invert();
  return {
    point: hit.point.clone().applyMatrix4(invRoot),
    normal: nWorld.clone().transformDirection(invRoot).normalize(),
    body: hit.object.userData.body,
    world: hit.point.clone(),
  };
}
function pickAnno(ev) {
  setRay(ev);
  raycaster.params.Line = { threshold: state.size * 0.004 };
  const hits = raycaster.intersectObjects(annoGroup.children, true);
  for (const h of hits) {
    let o = h.object; while (o && !o.userData.annoId) o = o.parent;
    if (o) return state.annos.find(a => a.id === o.userData.annoId);
  }
  return null;
}

// ───────────────────────── Markup objects ─────────────────────────
function lineMat(color, width = 4, dashed = false) {
  const m = new LineMaterial({ color, linewidth: width, worldUnits: false, dashed, dashSize: state.size * 0.01, gapSize: state.size * 0.006 });
  const r = stage.getBoundingClientRect(); m.resolution.set(r.width, r.height);
  lineMaterials.add(m);
  return m;
}
function makeLine(points, color, width, dashed) {
  const g = new LineGeometry();
  g.setPositions(points.flatMap(p => [p.x, p.y, p.z]));
  const l = new Line2(g, lineMat(color, width, dashed));
  l.computeLineDistances();
  return l;
}
function dot(point, color, r) {
  const m = new THREE.Mesh(new THREE.SphereGeometry(r, 20, 14), new THREE.MeshBasicMaterial({ color }));
  m.position.copy(point);
  return m;
}
function arrowObj(a, b, color) {
  const g = new THREE.Group();
  const dir = b.clone().sub(a); const len = dir.length(); dir.normalize();
  const head = Math.min(len * 0.35, state.size * 0.03), rad = state.size * 0.0035;
  const mat = new THREE.MeshBasicMaterial({ color });
  const shaft = new THREE.Mesh(new THREE.CylinderGeometry(rad, rad, Math.max(len - head, 0.0001), 12), mat);
  shaft.position.copy(a).addScaledVector(dir, (len - head) / 2);
  shaft.quaternion.setFromUnitVectors(new THREE.Vector3(0, 1, 0), dir);
  const cone = new THREE.Mesh(new THREE.ConeGeometry(rad * 3, head, 18), mat);
  cone.position.copy(a).addScaledVector(dir, len - head / 2);
  cone.quaternion.copy(shaft.quaternion);
  g.add(shaft, cone, dot(a, color, rad * 1.6));
  return g;
}
const off = (p, n, k = 1) => p.clone().addScaledVector(n, state.size * 0.0015 * k);

function buildAnnoObject(a) {
  const color = intentOf(a.intent).color;
  let obj;
  if (a.type === 'stroke') obj = makeLine(a.points.map((p, i) => off(p, a.normals[i])), color, 4);
  else if (a.type === 'pin') {
    obj = new THREE.Group();
    const tip = off(a.points[0], a.normals[0], 6);
    obj.add(makeLine([a.points[0], tip], color, 2), dot(tip, color, state.size * 0.006));
  } else if (a.type === 'sketch') obj = features.buildSketchObject(a, color);
  else if (a.type === 'arrow') obj = arrowObj(off(a.points[0], a.normals[0]), a.points[1], color);
  else if (a.type === 'measure') {
    obj = new THREE.Group();
    const p = [off(a.points[0], a.normals[0]), off(a.points[1], a.normals[1])];
    obj.add(makeLine(p, color, 2.5, true), dot(p[0], color, state.size * 0.003), dot(p[1], color, state.size * 0.003));
  }
  obj.userData.annoId = a.id;
  return obj;
}
function anchorOf(a) {
  if (a.type === 'pin') return off(a.points[0], a.normals[0], 6);
  if (a.type === 'arrow') return a.points[1].clone();
  if (a.type === 'measure') return a.points[0].clone().add(a.points[1]).multiplyScalar(0.5);
  if (a.type === 'sketch') return a.points[0].clone();
  return off(a.points[0], a.normals[0], 2);
}
function labelText(a, n) { return a.type === 'measure' ? `${n} · ${a.points[0].distanceTo(a.points[1]).toFixed(2)} mm` : String(n); }

function attach(a) {
  if (a.obj) { annoGroup.remove(a.obj); disposeObj(a.obj); }
  a.obj = buildAnnoObject(a);
  annoGroup.add(a.obj);
  if (!a.label) {
    const el = document.createElement('div');
    el.className = 'badge'; el.style.pointerEvents = 'auto'; el.style.cursor = 'pointer';
    el.onpointerdown = (e) => { e.stopPropagation(); select(a.id, true); };
    a.label = new CSS2DObject(el);
  }
  a.label.position.copy(anchorOf(a));
  annoGroup.add(a.label);
}
function disposeObj(o) {
  o.traverse(c => { c.geometry?.dispose(); if (c.material) { lineMaterials.delete(c.material); c.material.dispose(); } });
}
function addAnno(a) {
  a.id = state.nextId++;
  a.note = a.note || '';
  state.annos.push(a);
  attach(a);
  renderList();
  select(a.id);
  return a;
}
function removeAnno(a) {
  annoGroup.remove(a.obj); disposeObj(a.obj);
  annoGroup.remove(a.label); a.label.element.remove();
  state.annos = state.annos.filter(x => x !== a);
  if (state.selected === a.id) state.selected = null;
  renderList();
}
function clearMarkup() {
  [...state.annos].forEach(removeAnno);
  cancelPendingMeasure();
}

// ───────────────────────── Side list ─────────────────────────
const ICON_FOCUS = '<svg viewBox="0 0 24 24"><circle cx="12" cy="12" r="3"/><path d="M3 9V3h6M21 9V3h-6M3 15v6h6M21 15v6h-6"/></svg>';
const ICON_DEL = '<svg viewBox="0 0 24 24"><path d="M5 7h14M10 7V4h4v3M7 7l1 13h8l1-13"/></svg>';
const ICON_EDIT = '<svg viewBox="0 0 24 24"><path d="M4 20h4L19 9l-4-4L4 16v4Z"/></svg>';

function renderList() {
  const list = $('#markList'); list.innerHTML = '';
  $('#markCount').textContent = state.annos.length;
  $('#markEmpty').hidden = state.annos.length > 0;
  $('#markupBox').classList.toggle('empty-marks', !state.annos.length);
  const sent = state.annos.length && state.sentAnnoSig === JSON.stringify(serialize());
  $('#markNote').textContent = !state.annos.length ? '' : sent ? 'sent' : 'goes with your next message';
  state.annos.forEach((a, i) => {
    const n = i + 1, it = intentOf(a.intent);
    a.label.element.textContent = labelText(a, n);
    a.label.element.style.setProperty('--c', it.color);
    a.label.element.classList.toggle('sel', state.selected === a.id);
    const li = document.createElement('li');
    li.className = 'mark' + (state.selected === a.id ? ' sel' : '');
    li.style.setProperty('--c', it.color);
    li.dataset.id = a.id;
    const meta = [it.label, a.type === 'sketch' ? `on ${a.plane.name} · ${features.describeEntities(a.entities)}` : a.body,
      a.type === 'arrow' ? `${a.points[0].distanceTo(a.points[1]).toFixed(1)} mm` : a.type === 'measure' ? `${a.points[0].distanceTo(a.points[1]).toFixed(2)} mm` : null].filter(Boolean).join(' · ');
    const editBtn = a.type === 'sketch' ? `<button class="icon-btn" data-act="edit" title="Edit sketch">${ICON_EDIT}</button>` : '';
    li.innerHTML = `<div class="mark-top"><span class="badge" style="--c:${it.color}">${n}</span><span class="mark-type">${TYPE_LABEL[a.type]}</span><span class="mark-meta" title="${escapeHtml(meta)}">${escapeHtml(meta)}</span><span class="mark-actions">${editBtn}<button class="icon-btn" data-act="focus" title="Zoom to">${ICON_FOCUS}</button><button class="icon-btn" data-act="del" title="Delete">${ICON_DEL}</button></span></div><textarea rows="1" placeholder="${a.type === 'pin' ? 'What should change here?' : 'Add a note (optional)'}"></textarea>`;
    li.querySelector('[data-act=edit]')?.addEventListener('click', (e) => { e.stopPropagation(); features.editSketch(a); });
    const ta = li.querySelector('textarea');
    ta.value = a.note;
    ta.oninput = () => { a.note = ta.value; autosize(ta); };
    ta.onfocus = () => select(a.id);
    li.querySelector('[data-act=focus]').onclick = (e) => { e.stopPropagation(); select(a.id, true); };
    li.querySelector('[data-act=del]').onclick = (e) => { e.stopPropagation(); removeAnno(a); };
    li.onclick = (e) => { if (e.target.tagName !== 'TEXTAREA') select(a.id, true); };
    list.append(li);
    requestAnimationFrame(() => autosize(ta));
  });
}
function autosize(ta) { ta.style.height = 'auto'; ta.style.height = ta.scrollHeight + 'px'; }
function escapeHtml(s) { return String(s).replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c])); }

function select(id, focusCamera = false) {
  state.selected = id;
  document.querySelectorAll('.mark').forEach(li => li.classList.toggle('sel', Number(li.dataset.id) === id));
  state.annos.forEach(a => a.label.element.classList.toggle('sel', a.id === id));
  const a = state.annos.find(x => x.id === id);
  if (!a) return;
  document.querySelector(`.mark[data-id="${id}"]`)?.scrollIntoView({ block: 'nearest', behavior: 'smooth' });
  if (focusCamera) {
    const box = new THREE.Box3().setFromObject(a.obj);
    box.expandByScalar(state.size * 0.08);
    const dir = camera.position.clone().sub(controls.target).normalize();
    frame(box, dir);
  }
}
$('#clearAll').onclick = () => { if (state.annos.length && confirm('Remove all markup?')) clearMarkup(); };

// ───────────────────────── Tools ─────────────────────────
function setTool(t) {
  state.tool = t;
  document.querySelectorAll('.tool').forEach(b => b.classList.toggle('active', b.dataset.tool === t));
  stage.className = 'stage tool-' + t;
  if (t !== 'measure') cancelPendingMeasure();
  updateHint();
}
function updateHint() {
  let h = state.model ? HINTS[state.tool] : '';
  if (state.tool === 'measure' && state.pendingMeasure) h = 'Click the second point · Esc to cancel';
  $('#hint').textContent = h;
}
document.querySelectorAll('.tool').forEach(b => b.onclick = () => setTool(b.dataset.tool));

const sw = $('#swatches');
INTENTS.forEach((it, i) => {
  const b = document.createElement('button');
  b.className = 'swatch' + (it.id === state.intent ? ' active' : '');
  b.style.setProperty('--c', it.color);
  b.title = `${it.label} (${i + 1}) — in select mode, recolours the selected mark`;
  b.onclick = () => setIntent(it.id, true);
  sw.append(b);
});
function setIntent(id, applyToSelected) {
  state.intent = id;
  [...sw.children].forEach((b, i) => b.classList.toggle('active', INTENTS[i].id === id));
  // Recolour the selected mark only in select mode; while drawing, a colour is for the next mark.
  const a = applyToSelected && state.tool === 'orbit' && state.annos.find(x => x.id === state.selected);
  if (a) { a.intent = id; attach(a); renderList(); }
  book?.syncIntent();
}

function cancelPendingMeasure() {
  const p = state.pendingMeasure;
  if (p) { annoGroup.remove(p.marker); disposeObj(p.marker); state.pendingMeasure = null; }
  updateHint();
}

let drawing = null; // {type, anno-ish}
let downAt = null;
let focusNoteOnUp = null;

stage.addEventListener('pointerdown', (ev) => {
  if (book?.active) return;   // the sketchbook handles its own pointer
  if (ev.target.closest('.toolbar, .parts, .badge, .panel, .confirm-corner')) return;
  downAt = { x: ev.clientX, y: ev.clientY };
  if (features?.onPointerDown(ev)) { consume(ev); return; }   // sketch mode / picking a face for a plane
  if (ev.button !== 0 || !state.model || state.tool === 'orbit') return;

  if (state.tool === 'erase') {
    const a = pickAnno(ev);
    if (a) { removeAnno(a); consume(ev); }
    return;
  }
  const hit = pickSurface(ev);
  if (!hit) return; // empty space: let the view orbit
  consume(ev);
  const intent = state.intent;

  if (state.tool === 'pin') {
    const a = addAnno({ type: 'pin', intent, body: hit.body, points: [hit.point], normals: [hit.normal] });
    focusNoteOnUp = a.id; // focus after the click finishes, or the browser moves focus back
  } else if (state.tool === 'measure') {
    if (!state.pendingMeasure) {
      const marker = dot(off(hit.point, hit.normal), intentOf(intent).color, state.size * 0.003);
      annoGroup.add(marker);
      state.pendingMeasure = { ...hit, marker };
      updateHint();
    } else {
      const p = state.pendingMeasure;
      cancelPendingMeasure();
      addAnno({ type: 'measure', intent, body: p.body === hit.body ? hit.body : [p.body, hit.body].filter(Boolean).join(' → '), points: [p.point, hit.point], normals: [p.normal, hit.normal] });
    }
  } else if (state.tool === 'pen') {
    drawing = { type: 'stroke', intent, body: hit.body, points: [hit.point], normals: [hit.normal], live: null };
  } else if (state.tool === 'arrow') {
    drawing = { type: 'arrow', intent, body: hit.body, start: hit, end: null, live: null,
      plane: new THREE.Plane().setFromNormalAndCoplanarPoint(camera.getWorldDirection(new THREE.Vector3()).negate(), hit.world) };
  }
}, true);

function consume(ev) {
  ev.stopPropagation(); ev.preventDefault();
  controls.enabled = false;
  try { canvas.setPointerCapture(ev.pointerId); } catch { /* pen/touch edge cases */ }
}

window.addEventListener('pointermove', (ev) => {
  features?.onPointerMove(ev);
  if (!drawing) return;
  const color = intentOf(drawing.intent).color;
  if (drawing.type === 'stroke') {
    const hit = pickSurface(ev);
    if (!hit) return;
    const last = drawing.points[drawing.points.length - 1];
    if (last.distanceTo(hit.point) < state.size * 0.002) return;
    drawing.points.push(hit.point); drawing.normals.push(hit.normal);
    if (drawing.live) { annoGroup.remove(drawing.live); disposeObj(drawing.live); }
    drawing.live = makeLine(drawing.points.map((p, i) => off(p, drawing.normals[i])), color, 4);
    annoGroup.add(drawing.live);
  } else if (drawing.type === 'arrow') {
    setRay(ev);
    const w = new THREE.Vector3();
    if (!raycaster.ray.intersectPlane(drawing.plane, w)) return;
    drawing.end = w.applyMatrix4(invRoot.copy(modelRoot.matrixWorld).invert());
    if (drawing.live) { annoGroup.remove(drawing.live); disposeObj(drawing.live); }
    if (drawing.end.distanceTo(drawing.start.point) > state.size * 0.01) {
      drawing.live = arrowObj(off(drawing.start.point, drawing.start.normal), drawing.end, color);
      annoGroup.add(drawing.live);
    } else drawing.live = null;
  }
});

canvas.addEventListener('dblclick', (ev) => features?.onDblClick(ev));
window.addEventListener('pointerup', (ev) => {
  const moved = downAt ? Math.hypot(ev.clientX - downAt.x, ev.clientY - downAt.y) : 99;
  if (features?.onPointerUp(ev)) { controls.enabled = true; downAt = null; return; }
  if (drawing) {
    const d = drawing; drawing = null;
    if (d.live) { annoGroup.remove(d.live); disposeObj(d.live); }
    if (d.type === 'stroke' && d.points.length >= 2) addAnno({ type: 'stroke', intent: d.intent, body: d.body, points: d.points, normals: d.normals });
    else if (d.type === 'stroke') addAnno({ type: 'pin', intent: d.intent, body: d.body, points: d.points, normals: d.normals });
    else if (d.type === 'arrow') {
      let end = d.end;
      if (!end || end.distanceTo(d.start.point) < state.size * 0.01) end = d.start.point.clone().addScaledVector(d.start.normal, state.size * 0.08);
      addAnno({ type: 'arrow', intent: d.intent, body: d.body, points: [d.start.point, end], normals: [d.start.normal, d.start.normal] });
    }
  } else if (state.tool === 'orbit' && ev.button === 0 && moved < 4 && ev.target === canvas) {
    const a = pickAnno(ev);
    select(a ? a.id : null);
  }
  controls.enabled = true;
  downAt = null;
  if (focusNoteOnUp) {
    const id = focusNoteOnUp; focusNoteOnUp = null;
    document.querySelector(`.mark[data-id="${id}"] textarea`)?.focus();
  }
});

// ───────────────────────── Keyboard ─────────────────────────
window.addEventListener('keydown', (ev) => {
  const typing = /^(TEXTAREA|INPUT|SELECT)$/.test(document.activeElement?.tagName);
  if (ev.key === 'Enter' && (ev.ctrlKey || ev.metaKey)) { ev.preventDefault(); send(); return; }
  if (typing) { if (ev.key === 'Escape') document.activeElement.blur(); return; }
  if (book?.active) {
    if (book.onKeyDown(ev)) ev.preventDefault();
    else if (/^[1-4]$/.test(ev.key) && !ev.ctrlKey && !ev.metaKey && !ev.altKey) setIntent(INTENTS[Number(ev.key) - 1].id, false);
    return;
  }
  if (features?.onKeyDown(ev)) { ev.preventDefault(); return; }
  const k = ev.key.toLowerCase();
  if ((ev.ctrlKey || ev.metaKey) && k === 'z') { ev.preventDefault(); const a = state.annos.at(-1); if (a) removeAnno(a); return; }
  // SolidWorks view shortcuts: Ctrl+1 front, 2 back, 3 left, 4 right, 5 top, 6 bottom, 7 isometric, 8 normal to
  const views = { 1: 'front', 2: 'back', 3: 'left', 4: 'right', 5: 'top', 6: 'bottom', 7: 'iso' };
  if ((ev.ctrlKey || ev.metaKey) && views[k]) { ev.preventDefault(); setView(views[k]); return; }
  if ((ev.ctrlKey || ev.metaKey) && k === '8') { ev.preventDefault(); features?.normalToSelected(); return; }
  // SolidWorks: arrow keys rotate the view 15 degrees (Shift = 90), Alt+left/right rolls
  if (ev.key.startsWith('Arrow') && state.model) {
    ev.preventDefault();
    const deg = ev.shiftKey ? 90 : 15, px = THREE.MathUtils.degToRad(deg) / controls.rotateSpeed;
    if (ev.altKey && (k === 'arrowleft' || k === 'arrowright')) controls.roll(THREE.MathUtils.degToRad(k === 'arrowleft' ? deg : -deg));
    else controls.rotate(k === 'arrowleft' ? -px : k === 'arrowright' ? px : 0, k === 'arrowup' ? -px : k === 'arrowdown' ? px : 0, controls.target);
    return;
  }
  if (ev.ctrlKey || ev.metaKey || ev.altKey) return;
  const map = { v: 'orbit', p: 'pen', n: 'pin', a: 'arrow', m: 'measure', e: 'erase' };
  if (map[k]) setTool(map[k]);
  else if ('1234'.includes(k) && k) setIntent(INTENTS[Number(k) - 1].id, true);
  else if (k === 'f') setView('fit');
  else if (k === 'x') $('#xray').click();
  else if (k === 'escape') { cancelPendingMeasure(); select(null); }
  else if (k === 'l' || k === 'r' || k === 'c' || k === 's') features?.shortcut(k);
  else if ((k === 'delete' || k === 'backspace') && state.selected) { const a = state.annos.find(x => x.id === state.selected); if (a) removeAnno(a); }
});

// ───────────────────────── Render loop ─────────────────────────
let lastOcclusion = 0;
function loop(now) {
  requestAnimationFrame(loop);
  controls.update();
  renderer.render(scene, camera);
  labelRenderer.render(scene, camera);
  if (now - lastOcclusion > 120) { lastOcclusion = now; updateOcclusion(); }
}
requestAnimationFrame(loop);

const occRay = new THREE.Raycaster(); occRay.firstHitOnly = true;
function updateOcclusion() {
  if (!state.annos.length) return;
  const meshes = visibleMeshes();
  for (const a of state.annos) {
    const p = a.label.getWorldPosition(new THREE.Vector3());
    const dir = p.clone().sub(camera.position); const dist = dir.length(); dir.normalize();
    occRay.set(camera.position, dir); occRay.far = dist - state.size * 0.004;
    const hidden = occRay.intersectObjects(meshes, false).length > 0;
    a.label.element.style.opacity = hidden ? '0.35' : '1';
  }
}

// ───────────────────────── Capture & send ─────────────────────────
const r3 = (v) => [v.x, v.y, v.z].map(n => Math.round(n * 1000) / 1000);
function decimate(arr, max) { if (arr.length <= max) return arr; const out = []; for (let i = 0; i < max; i++) out.push(arr[Math.round(i * (arr.length - 1) / (max - 1))]); return out; }

function serialize() {
  return state.annos.map((a, i) => {
    const it = intentOf(a.intent);
    const base = { n: i + 1, type: a.type, intent: it.label.toLowerCase(), color: it.color, note: a.note.trim(), body: a.body || null };
    if (a.type === 'pin') return { ...base, point: r3(a.points[0]), normal: r3(a.normals[0]) };
    if (a.type === 'sketch') return features.serializeSketch(a, base);
    if (a.type === 'measure') return { ...base, points: a.points.map(r3), length: a.points[0].distanceTo(a.points[1]) };
    if (a.type === 'arrow') {
      const d = a.points[1].clone().sub(a.points[0]);
      return { ...base, points: a.points.map(r3), length: d.length(), direction: r3(d.normalize()), startNormal: r3(a.normals[0]) };
    }
    const box = new THREE.Box3().setFromPoints(a.points);
    const c = a.points.reduce((s, p) => s.add(p), new THREE.Vector3()).divideScalar(a.points.length);
    const n = a.normals.reduce((s, p) => s.add(p), new THREE.Vector3()).normalize();
    return { ...base, points: decimate(a.points, 80).map(r3), centroid: r3(c), bbox: { min: r3(box.min), max: r3(box.max) }, normal: r3(n), length: a.points.reduce((s, p, j) => j ? s + p.distanceTo(a.points[j - 1]) : 0, 0) };
  });
}

function composite() {
  const src = renderer.domElement;
  const s = Math.min(1, 1400 / src.width);
  const c = document.createElement('canvas');
  c.width = Math.round(src.width * s); c.height = Math.round(src.height * s);
  const ctx = c.getContext('2d');
  ctx.fillStyle = getComputedStyle(stage).backgroundColor || '#eceae6';
  ctx.fillRect(0, 0, c.width, c.height);
  ctx.drawImage(src, 0, 0, c.width, c.height);
  const R = Math.max(11, c.width / 90);
  state.annos.forEach((a, i) => {
    const p = a.label.getWorldPosition(new THREE.Vector3()).project(camera);
    if (p.z > 1) return;
    const x = (p.x + 1) / 2 * c.width, y = (1 - p.y) / 2 * c.height - R * 1.2;
    const text = labelText(a, i + 1);
    ctx.font = `700 ${Math.round(R * 1.05)}px system-ui, sans-serif`;
    const w = Math.max(R * 2, ctx.measureText(text).width + R);
    ctx.fillStyle = '#fff'; roundRect(ctx, x - w / 2 - 2, y - R - 2, w + 4, R * 2 + 4, R + 2); ctx.fill();
    ctx.fillStyle = intentOf(a.intent).color; roundRect(ctx, x - w / 2, y - R, w, R * 2, R); ctx.fill();
    ctx.fillStyle = '#fff'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.fillText(text, x, y + 1);
  });
  return c.toDataURL('image/jpeg', 0.86);
}
function roundRect(ctx, x, y, w, h, r) { ctx.beginPath(); ctx.roundRect(x, y, w, h, r); }

function captureViews() {
  const saved = { p: camera.position.clone(), t: controls.target.clone(), q: camera.quaternion.clone(), up: camera.up.clone(), near: camera.near, far: camera.far };
  cancelAnimationFrame(tweenRaf);
  const shots = [];
  const shoot = (name, caption) => { renderer.render(scene, camera); shots.push({ name, caption, dataUrl: composite() }); };
  shoot('view-current', 'Exactly what the user was looking at when they pressed Send.');
  const modelBox = new THREE.Box3().setFromObject(partsGroup);
  if (state.annos.length) {
    const box = new THREE.Box3(); state.annos.forEach(a => box.expandByObject(a.obj));
    if (box.getSize(tmpV).length() < modelBox.getSize(new THREE.Vector3()).length() * 0.6) {
      box.expandByScalar(state.size * 0.05);
      frame(box, saved.p.clone().sub(saved.t).normalize(), false, saved.up);
      shoot('view-closeup', 'Zoomed in on the marked area from the same direction.');
    }
    // Overview from the side the marks face.
    const n = new THREE.Vector3();
    state.annos.forEach(a => a.normals.forEach(v => n.add(localDirToWorld(v))));
    if (n.lengthSq() < 1e-6) n.copy(localDirToWorld(viewDirLocal('iso')));
    n.normalize().add(new THREE.Vector3(0, 0.45, 0)).add(saved.p.clone().sub(saved.t).normalize().multiplyScalar(0.3)).normalize();
    frame(modelBox, n, false);
    shoot('view-overview', 'Whole model, seen from the side the marks are on.');
  }
  camera.position.copy(saved.p); controls.target.copy(saved.t); camera.quaternion.copy(saved.q); camera.up.copy(saved.up);
  camera.near = saved.near; camera.far = saved.far;
  camera.updateProjectionMatrix(); renderer.render(scene, camera);
  return shots;
}

async function send() {
  const message = $('#message').value.trim();
  const target = state.target;
  if (!target) { openNewSession(); return toast('Start a Claude session with “+ New”, or connect one from Claude Code / Codex.'); }
  features?.finishSketch();   // a sketch still open counts as part of the markup
  // In a chat, marks stay on the model after sending; they go along again only when they
  // changed, so each new message doesn't repeat the same markup and screenshots.
  const annotations = serialize(), sheets = book?.serialize() || [];
  const sig = JSON.stringify([annotations, sheets]);
  const fresh = !!(annotations.length || sheets.length) && sig !== state.sentSig;
  if (!message && !fresh) return toast(annotations.length || sheets.length ? 'That markup was already sent. Draw something new or type a message.' : 'Draw something or write a message first.');
  const btn = $('#sendBtn'); btn.disabled = true;
  try {
    const invR = invRoot.copy(modelRoot.matrixWorld).invert();
    const payload = {
      target, message,
      model: state.model && { id: state.model.id, title: state.model.title, up: state.model.up || 'z', units: 'mm', parts: state.model.parts.map(p => p.name) },
      camera: { position: r3(camera.position.clone().applyMatrix4(invR)), target: r3(controls.target.clone().applyMatrix4(invR)) },
      annotations: fresh ? annotations : [],
      planes: features?.serializePlanes() || [],
      section: fresh ? features?.serializeSection() || null : null,
      sheets: fresh ? sheets : [],
      // model screenshots with new marks (unless the send is only about sketchbook sheets)
      images: fresh ? [...(state.model && (state.annos.length || !book?.hasContent()) ? captureViews() : []), ...(book?.captureImages() || [])] : [],
    };
    const r = await hubFetch('/api/submit', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(payload) });
    const j = await r.json();
    if (r.status === 409) { await refreshState(); throw new Error('that session disconnected. Pick a session at the top of the sidebar and send again.'); }
    if (!r.ok) throw new Error(j.error || r.statusText);
    $('#message').value = ''; autosize($('#message'));
    if (fresh) { state.sentSig = sig; state.sentAnnoSig = JSON.stringify(annotations); renderList(); }
    if (j.error) toast(j.error, 6000);  // the thread shows the rest (queued / working)
  } catch (err) { toast(`Send failed: ${err.message}`); }
  finally { btn.disabled = false; }
}
$('#composer').onsubmit = (e) => { e.preventDefault(); send(); };
// Chat convention: Enter sends, Shift+Enter makes a new line (Ctrl+Enter sends from anywhere).
$('#message').addEventListener('keydown', (e) => {
  if (e.key === 'Enter' && !e.shiftKey && !e.ctrlKey && !e.metaKey && !e.isComposing) { e.preventDefault(); send(); }
});
$('#message').addEventListener('input', (e) => autosize(e.target));

// ───────────────────────── Hub connection ─────────────────────────
// The hub embeds a random token in index.html (other sites can't read it) and wants
// it on every API call. A new hub (after a takeover) has a new token: fetch it again
// from the page instead of reloading, so unsent markup survives.
let hubToken = document.querySelector('meta[name="cad-markup-token"]')?.content || '';
async function refreshToken() {
  try {
    const html = await (await fetch('/', { cache: 'no-store' })).text();
    const m = /name="cad-markup-token" content="([0-9a-f]+)"/.exec(html);
    if (m) hubToken = m[1];
  } catch { /* hub down: retried later */ }
}
async function hubFetch(url, opts = {}, retry = true) {
  const r = await fetch(url, { ...opts, headers: { ...(opts.headers || {}), 'x-cad-markup-token': hubToken } });
  if (r.status === 403 && retry) { await refreshToken(); return hubFetch(url, opts, false); }
  return r;
}

// ───────────────────────── Chat ─────────────────────────
// The sidebar is a chat with one session at a time: a "bridge" session (Claude Code,
// Codex... that connected through the MCP server) or an "app" session the hub runs.
state.messages = [];
const current = () => state.sessions.find(s => s.id === state.target);

function sessionStatus(s) {
  if (!s) return 'Start a Claude session with “+ New”, or ask Claude Code / Codex to show your model here.';
  if (s.kind === 'app') return s.busy ? 'Working…' : s.running ? 'Ready' : 'Starts when you send a message';
  if (s.waiting) return 'Listening';
  if (s.queued) return `${s.queued} message${s.queued > 1 ? 's' : ''} waiting until this session checks CAD Markup`;
  return 'Connected, not listening right now: messages wait until it checks CAD Markup';
}

function renderSessions(sessions, preferred) {
  state.sessions = sessions;
  const sel = $('#sessionSelect');
  const saved = (localStorage.getItem('cadmarkup.target') ?? localStorage.getItem('cadsketch.target'));
  const ids = sessions.map(s => s.id);
  let t = [state.target, preferred, saved].find(id => id && ids.includes(id)) || ids[0] || null;
  if (preferred && ids.includes(preferred) && preferred !== state.target && state._lastPreferred !== preferred) { t = preferred; state._lastPreferred = preferred; }
  const changed = t !== state.target;
  state.target = t;
  // The session that opened the current model goes first, starred.
  const owner = state.model?.sessionId;
  const ordered = [...sessions].sort((a, b) => (b.id === owner) - (a.id === owner));
  const label = (s) => `${s.id === owner ? '★ ' : ''}${escapeHtml(s.name)}${s.kind === 'app' ? ' (app)' : ''}${s.waiting ? ' · listening' : ''}${s.busy ? ' · working' : ''}`;
  sel.innerHTML = sessions.length ? ordered.map(s => `<option value="${s.id}" ${s.id === t ? 'selected' : ''}>${label(s)}</option>`).join('') : '<option value="">No Claude session yet</option>';
  const ownerS = sessions.find(s => s.id === owner);
  const from = $('#modelFrom');
  from.textContent = !state.model || state.model.id?.startsWith?.('local-') ? '' : ownerS ? `from ★ ${ownerS.name}` : 'from a session that has closed';
  from.title = from.textContent;
  sel.disabled = !sessions.length;
  const cur = current();
  const live = cur && (cur.kind === 'bridge' || cur.running);
  $('#statusDot').className = 'dot' + (cur?.busy || cur?.waiting ? ' listening' : live ? ' online' : '');
  $('#chatStatus').textContent = sessionStatus(cur);
  $('#chatStatus').title = cur?.cwd ? `Folder: ${cur.cwd}` : '';
  $('#sessionMenuBtn').hidden = cur?.kind !== 'app';
  $('#stopBtn').hidden = !(cur?.kind === 'app' && cur.busy);
  $('#resumeCmd').textContent = cur?.resume || '';
  if (changed) renderThread(); else updateWorking();
}
$('#sessionSelect').onchange = (e) => {
  state.target = e.target.value; localStorage.setItem('cadmarkup.target', state.target);
  renderSessions(state.sessions); renderThread();
};

const visible = (m) => !state.target || !m.sessionId || m.sessionId === state.target;

// Just enough markdown for chat replies: code blocks, `code`, **bold**, headings, bullets.
function md(text) {
  return String(text || '').split(/```[\w-]*\n?([\s\S]*?)```/g).map((p, i) => i % 2
    ? `<pre><code>${escapeHtml(p)}</code></pre>`
    : escapeHtml(p).replace(/`([^`\n]+)`/g, '<code>$1</code>').replace(/\*\*([^*\n]+)\*\*/g, '<b>$1</b>')
      .replace(/^#{1,6} +(.+)$/gm, '<b>$1</b>').replace(/^[ \t]*[-*] +/gm, '• ')).join('');
}

function msgEl(m) {
  const d = document.createElement('div');
  d.className = `msg ${m.from}${m.streaming ? ' streaming' : ''}${m.error ? ' error' : ''}`;
  d.dataset.id = m.id || '';
  if (m.from === 'tool') { d.textContent = m.text; d.title = m.error ? `Failed: ${m.error}` : m.text; return d; }
  if (m.from === 'note' && m.action === 'login' && !m.done) return loginCard(d, m);
  if (m.from === 'note') { d.textContent = m.text; return d; }
  if (m.from === 'permission') {
    d.innerHTML = `<div><b>Claude wants to:</b> ${escapeHtml(m.text)}</div>${m.detail ? `<pre><code>${escapeHtml(m.detail)}</code></pre>` : ''}<div class="acts"></div>`;
    const acts = d.querySelector('.acts');
    if (m.state !== 'pending') {
      acts.innerHTML = `<span class="state">${{ allowed: 'Allowed', denied: 'Denied', expired: 'No longer waiting' }[m.state] || ''}</span>`;
      return d;
    }
    acts.innerHTML = '<button class="ghost" data-a="deny">Deny</button><button class="primary" data-a="allow">Allow</button>';
    acts.onclick = async (e) => {
      const a = e.target.closest('button')?.dataset.a;
      if (!a) return;
      acts.querySelectorAll('button').forEach(b => { b.disabled = true; });
      const r = await hubFetch('/api/permission', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ sessionId: m.sessionId, requestId: m.requestId, allow: a === 'allow' }) });
      if (!r.ok) toast((await r.json()).error || 'Could not answer');
    };
    return d;
  }
  const who = m.from === 'claude' ? (m.sessionName || 'Claude') : `You${m.count ? ` · ${m.count} mark${m.count > 1 ? 's' : ''}` : ''}`;
  d.innerHTML = `<span class="who">${escapeHtml(who)}</span><div class="body"></div>`;
  const body = d.querySelector('.body');
  if (m.from === 'claude') body.innerHTML = md(m.text);
  else body.textContent = m.text || '(markup only)';
  return d;
}

// Sign in to Claude without a terminal: the hub runs `claude auth login`, which opens the
// browser. Usually that finishes by itself; if the browser shows a code, it is pasted here.
function loginCard(d, m) {
  const L = state.login || {};
  d.classList.add('login');
  d.innerHTML = `<div>${escapeHtml(m.text)}</div>${L.error ? `<div class="err">${escapeHtml(L.error)}</div>` : ''}<div class="acts"></div>`;
  const acts = d.querySelector('.acts');
  const call = async (body) => {
    const r = await hubFetch('/api/login', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(body) });
    const j = await r.json();
    if (!r.ok) toast(j.error || 'Sign-in failed');
    else setLogin(j);
  };
  if (!L.running) {
    acts.innerHTML = `<button class="primary">${L.error ? 'Try again' : 'Sign in to Claude'}</button>`;
    acts.querySelector('button').onclick = (e) => { e.target.disabled = true; call({ action: 'start' }); };
    return d;
  }
  acts.innerHTML = `<div class="small">Finish signing in in your browser.${L.url ? ` <a href="${escapeHtml(L.url)}" target="_blank" rel="noopener noreferrer">Browser didn't open?</a>` : ''}</div>
    <form class="code"><input placeholder="Code from the page, if it shows one" autocomplete="off"><button class="primary">Submit</button></form>
    <button class="ghost" data-a="cancel">Cancel</button>`;
  acts.querySelector('form').onsubmit = (e) => {
    e.preventDefault();
    const code = e.target.querySelector('input').value.trim();
    if (code) { e.target.querySelector('button').disabled = true; call({ action: 'code', code }); }
  };
  acts.querySelector('[data-a=cancel]').onclick = () => call({ action: 'cancel' });
  return d;
}
function setLogin(l) {
  state.login = l;
  for (const m of state.messages) if (m.action === 'login' && !m.done) $('#thread').querySelector(`[data-id="${CSS.escape(m.id)}"]`)?.replaceWith(msgEl(m));
}

function renderThread() {
  const th = $('#thread'); th.innerHTML = '';
  const msgs = state.messages.filter(visible).slice(-150);
  if (!msgs.length) th.innerHTML = `<div class="thread-empty">${state.target ? 'Ask for a change, or draw on the model and press Send. Claude answers here.' : 'Talk to Claude here: start a session with “+ New”.'}</div>`;
  msgs.forEach(m => th.append(msgEl(m)));
  updateWorking();
  th.scrollTop = th.scrollHeight;
}
const nearBottom = (th) => th.scrollHeight - th.scrollTop - th.clientHeight < 60;
function addMessage(m) {
  state.messages.push(m);
  if (state.messages.length > 700) state.messages.splice(0, 200);
  if (!visible(m)) {
    if (m.from === 'claude' || m.from === 'permission') toast(`${m.sessionName || 'Another session'} has a new message`);
    return;
  }
  const th = $('#thread');
  th.querySelector('.thread-empty')?.remove();
  const stick = nearBottom(th);
  th.append(msgEl(m));
  updateWorking();
  if (stick || m.from === 'you') th.scrollTop = th.scrollHeight;
}
function updateMessage(u) {
  const m = state.messages.find(x => x.id === u.id);
  if (!m) return;
  Object.assign(m, u);
  $('#thread').querySelector(`[data-id="${CSS.escape(u.id)}"]`)?.replaceWith(msgEl(m));
  updateWorking();
}
function appendDelta({ id, text }) {
  const m = state.messages.find(x => x.id === id);
  if (!m) return;
  m.text += text;
  const th = $('#thread'), el = th.querySelector(`[data-id="${CSS.escape(id)}"] .body`);
  if (!el) return;
  const stick = nearBottom(th);
  el.innerHTML = md(m.text);
  if (stick) th.scrollTop = th.scrollHeight;
}
// "Claude is working" at the end of the thread while an app session runs and isn't streaming text.
function updateWorking() {
  const th = $('#thread');
  let w = th.querySelector('.working');
  const cur = current();
  const show = cur?.kind === 'app' && cur.busy && !state.messages.some(m => visible(m) && m.streaming);
  if (!show) { w?.remove(); return; }
  if (!w) { w = document.createElement('div'); w.className = 'working'; w.innerHTML = '<i></i><i></i><i></i> Claude is working'; }
  th.append(w);  // keep it last
}

// New session started from the app (the hub runs Claude Code for it).
function openNewSession() {
  $('#newSession').hidden = false;
  const owner = state.sessions.find(s => s.id === state.model?.sessionId);
  if (!$('#nsCwd').value) $('#nsCwd').value = localStorage.getItem('cadmarkup.lastCwd') || owner?.cwd || current()?.cwd || '';
  $('#nsName').focus();
}
$('#newSessionBtn').onclick = (e) => { e.stopPropagation(); if ($('#newSession').hidden) openNewSession(); else $('#newSession').hidden = true; };
$('#newSession').onsubmit = async (e) => {
  e.preventDefault();
  const body = { name: $('#nsName').value.trim() || state.model?.title || 'CAD chat', cwd: $('#nsCwd').value.trim(), autoEdits: $('#nsEdits').checked };
  const r = await hubFetch('/api/chats', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(body) });
  const j = await r.json();
  if (!r.ok) return toast(j.error || 'Could not start the session', 6000);
  localStorage.setItem('cadmarkup.lastCwd', j.chat.cwd);
  $('#newSession').hidden = true; $('#nsName').value = '';
  state.target = j.chat.id; localStorage.setItem('cadmarkup.target', state.target);
  await refreshState();
  renderThread();
  $('#message').focus();
};
$('#sessionMenuBtn').onclick = (e) => { e.stopPropagation(); $('#sessionMenu').hidden = !$('#sessionMenu').hidden; };
document.addEventListener('pointerdown', (e) => {
  if (e.target.closest('.chat-head .settings-wrap')) return;
  $('#sessionMenu').hidden = true; $('#newSession').hidden = true;
});
async function chatAction(action) {
  const cur = current();
  if (cur?.kind !== 'app') return null;
  const r = await hubFetch('/api/chats/action', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ id: cur.id, action }) });
  if (!r.ok) { toast((await r.json()).error || 'Failed'); return null; }
  return r.json();
}
$('#stopBtn').onclick = () => chatAction('stop');
$('#copyResume').onclick = async () => {
  try { await navigator.clipboard.writeText($('#resumeCmd').textContent); toast('Copied: paste it in a terminal'); }
  catch { toast('Select the command and copy it'); }
};
$('#closeSession').onclick = async () => { if (await chatAction('close')) toast('Stopped. Your next message here starts it again.'); $('#sessionMenu').hidden = true; };
$('#removeSession').onclick = async () => {
  if (!confirm('Remove this session from the list? The conversation stays in Claude Code (claude --resume).')) return;
  if (await chatAction('remove')) { state.target = null; $('#sessionMenu').hidden = true; await refreshState(); renderThread(); }
};

let lastModelId = null;
async function refreshState(first = false) {
  try {
    const s = await (await hubFetch('/api/state')).json();
    if (first) { state.messages = s.messages || []; state.login = s.login; }
    renderSessions(s.sessions, s.model?.sessionId);
    if (first) renderThread();
    if (s.model && s.model.id !== lastModelId) { lastModelId = s.model.id; showModel(s.model); }
  } catch { renderSessions([], null); }
}

function connect() {
  const es = new EventSource('/events?token=' + encodeURIComponent(hubToken));
  es.addEventListener('hello', () => refreshState(true));
  es.addEventListener('state', () => refreshState());
  es.addEventListener('model', (e) => { const m = JSON.parse(e.data); lastModelId = m.id; state._lastPreferred = null; showModel(m); refreshState(); });
  es.addEventListener('message', (e) => addMessage(JSON.parse(e.data)));
  es.addEventListener('message-update', (e) => updateMessage(JSON.parse(e.data)));
  es.addEventListener('delta', (e) => appendDelta(JSON.parse(e.data)));
  es.addEventListener('login', (e) => setLogin(JSON.parse(e.data)));
  es.onerror = () => {
    renderSessions([], null);
    // A 403 (new hub, new token) closes the stream for good: get the token again and reconnect.
    if (es.readyState === EventSource.CLOSED) setTimeout(async () => { await refreshToken(); connect(); }, 1500);
  };
}
connect();
setInterval(() => refreshState(), 20000);

// ───────────────────────── Drag & drop ─────────────────────────
const drop = $('#drop');
stage.addEventListener('dragover', (e) => { e.preventDefault(); drop.classList.add('show'); });
stage.addEventListener('dragleave', (e) => { if (e.target === drop) drop.classList.remove('show'); });
stage.addEventListener('drop', async (e) => {
  e.preventDefault(); drop.classList.remove('show');
  const files = [...e.dataTransfer.files].filter(f => /\.(stl|obj|glb|gltf|3mf)$/i.test(f.name));
  if (!files.length) return toast('Drop STL, OBJ, GLB or 3MF files');
  const parts = await Promise.all(files.map(async f => ({ name: f.name.replace(/\.[^.]+$/, ''), format: f.name.split('.').pop().toLowerCase(), buffer: await f.arrayBuffer() })));
  book?.setMode('model');
  lastModelId = 'local-' + Date.now();
  showModel({ id: lastModelId, title: files.length === 1 ? files[0].name : `${files.length} files`, up: 'z', units: 'mm', parts });
});

// ───────────────────────── Toast ─────────────────────────
let toastTimer;
function toast(text, ms = 2600) {
  const t = $('#toast'); t.textContent = text; t.classList.add('show');
  clearTimeout(toastTimer); toastTimer = setTimeout(() => t.classList.remove('show'), ms);
}

features = initFeatures({
  THREE, scene, camera, controls, renderer, canvas, stage, modelRoot, partsGroup, annoGroup, state, prefs, savePrefs,
  makeLine, dot, intentOf, addAnno, attach, renderList, removeAnno, toast, frame, setView, localDirToWorld,
  visibleMeshes, pickSurface, setRay, raycaster, escapeHtml, setTool, updateHint, r3, decimate,
  CSS2DObject,
});
book = initSketchbook({ state, INTENTS, intentOf, setIntent, toast, prefs, decimate });
renderer.localClippingEnabled = true;
setTool('orbit');
renderList();
window.__cadmarkup = { state, setView, send, camera, controls, scene, get features() { return features; }, get book() { return book; } }; // for debugging
