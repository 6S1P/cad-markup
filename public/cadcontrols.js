// CAD-style camera controller (SolidWorks mouse by default).
//
// SolidWorks scheme
//   middle drag ............ rotate (free tumble) about the point under the cursor
//   Ctrl + middle drag ..... pan
//   Shift + middle drag .... zoom
//   Alt + middle drag ...... roll about the view axis
//   right drag ............. pan
//   wheel .................. zoom about the cursor (rolling toward you zooms in, like SolidWorks;
//                            `reverseWheel` flips it)
//   left button ............ left alone for selecting / drawing
// Trackpad scheme: same, plus left drag = rotate, Shift + left drag = pan.
import * as THREE from 'three';

const _v = new THREE.Vector3(), _q = new THREE.Quaternion(), _q2 = new THREE.Quaternion();

export class CadControls extends THREE.EventDispatcher {
  constructor(camera, dom, { pick } = {}) {
    super();
    this.camera = camera;
    this.dom = dom;
    this.target = new THREE.Vector3();   // look-at point, also the fallback rotation centre
    this.enabled = true;
    this.scheme = 'solidworks';          // or 'trackpad'
    this.reverseWheel = false;
    this.rotateSpeed = 0.0065;           // rad per px
    this.pick = pick || (() => null);    // (clientX, clientY) => world point | null
    this._drag = null;
    this._onDown = this._onDown.bind(this);
    this._onMove = this._onMove.bind(this);
    this._onUp = this._onUp.bind(this);
    this._onWheel = this._onWheel.bind(this);
    dom.addEventListener('pointerdown', this._onDown);
    dom.addEventListener('wheel', this._onWheel, { passive: false });
    dom.addEventListener('contextmenu', (e) => e.preventDefault());
    dom.addEventListener('auxclick', (e) => { if (e.button === 1) e.preventDefault(); });
  }

  /** Point the camera at `target` (optionally with a new up vector). */
  look(up) {
    if (up) this.camera.up.copy(up);
    this.camera.lookAt(this.target);
    this._clip();
  }

  update() { /* no damping: every change is applied immediately */ }

  get distance() { return this.camera.position.distanceTo(this.target); }

  _clip() {
    const d = Math.max(this.distance, 1e-3);
    this.camera.near = Math.max(d / 800, 0.005);
    this.camera.far = d * 400 + 1000;
    this.camera.updateProjectionMatrix();
  }

  _action(e) {
    const sw = this.scheme === 'solidworks';
    if (e.button === 1) return e.ctrlKey || e.metaKey ? 'pan' : e.shiftKey ? 'zoom' : e.altKey ? 'roll' : 'rotate';
    if (e.button === 2) return 'pan';
    if (e.button === 0 && !sw) return e.shiftKey ? 'pan' : 'rotate';
    return null;
  }

  _onDown(e) {
    if (!this.enabled && e.button === 0) return;
    const action = this._action(e);
    if (!action) return;
    e.preventDefault();
    const pivot = action === 'rotate' ? (this.pick(e.clientX, e.clientY) || this.target.clone()) : null;
    // pan speed: world units per pixel at the depth of whatever is under the cursor
    let depthPt = null;
    if (action === 'pan') depthPt = this.pick(e.clientX, e.clientY);
    this._drag = { action, x: e.clientX, y: e.clientY, pivot, depthPt, id: e.pointerId };
    try { this.dom.setPointerCapture(e.pointerId); } catch { /* ignore */ }
    window.addEventListener('pointermove', this._onMove);
    window.addEventListener('pointerup', this._onUp);
    if (pivot) this.dispatchEvent({ type: 'pivot', point: pivot });
    this.dispatchEvent({ type: 'start' });
  }

  _onMove(e) {
    const d = this._drag; if (!d) return;
    const dx = e.clientX - d.x, dy = e.clientY - d.y;
    d.x = e.clientX; d.y = e.clientY;
    if (d.action === 'rotate') this.rotate(dx, dy, d.pivot);
    else if (d.action === 'pan') this.pan(dx, dy, d.depthPt);
    else if (d.action === 'zoom') this.dolly(Math.exp(dy * 0.006));
    else if (d.action === 'roll') this.roll(dx * 0.006);
    this.dispatchEvent({ type: 'change' });
  }

  _onUp() {
    if (!this._drag) return;
    this._drag = null;
    window.removeEventListener('pointermove', this._onMove);
    window.removeEventListener('pointerup', this._onUp);
    this.dispatchEvent({ type: 'pivot', point: null });
    this.dispatchEvent({ type: 'end' });
  }

  _onWheel(e) {
    e.preventDefault();
    let inward = e.deltaY > 0;                 // SolidWorks default: roll toward you = zoom in
    if (this.reverseWheel) inward = !inward;
    const steps = Math.min(Math.abs(e.deltaY) / 100, 3) || 1;
    this.zoomAt(e.clientX, e.clientY, Math.pow(inward ? 0.85 : 1 / 0.85, steps));
    this.dispatchEvent({ type: 'change' });
  }

  _axes() {
    const right = new THREE.Vector3(1, 0, 0).applyQuaternion(this.camera.quaternion);
    const up = new THREE.Vector3(0, 1, 0).applyQuaternion(this.camera.quaternion);
    const fwd = new THREE.Vector3(0, 0, -1).applyQuaternion(this.camera.quaternion);
    return { right, up, fwd };
  }

  /** Free rotation about `pivot` (screen axes), like SolidWorks. */
  rotate(dx, dy, pivot = this.target) {
    const { right, up } = this._axes();
    _q.setFromAxisAngle(up, -dx * this.rotateSpeed);
    _q2.setFromAxisAngle(right, -dy * this.rotateSpeed);
    _q.multiply(_q2);
    for (const p of [this.camera.position, this.target]) p.sub(pivot).applyQuaternion(_q).add(pivot);
    this.camera.quaternion.premultiply(_q);
    this.camera.up.copy(new THREE.Vector3(0, 1, 0).applyQuaternion(this.camera.quaternion));
  }

  roll(a) {
    const { fwd } = this._axes();
    _q.setFromAxisAngle(fwd, a);
    this.camera.quaternion.premultiply(_q);
    this.camera.up.copy(new THREE.Vector3(0, 1, 0).applyQuaternion(this.camera.quaternion));
  }

  pan(dx, dy, depthPt) {
    const { right, up, fwd } = this._axes();
    const depth = depthPt ? Math.max(_v.copy(depthPt).sub(this.camera.position).dot(fwd), 1e-3) : this.distance;
    const h = this.dom.clientHeight || 1;
    const k = 2 * depth * Math.tan(THREE.MathUtils.degToRad(this.camera.fov) / 2) / h;
    const move = right.multiplyScalar(-dx * k).add(up.multiplyScalar(dy * k));
    this.camera.position.add(move); this.target.add(move);
  }

  /** Move toward / away from the target by factor f (< 1 = closer). */
  dolly(f) {
    _v.copy(this.camera.position).sub(this.target).multiplyScalar(f);
    this.camera.position.copy(this.target).add(_v);
    this._clip();
  }

  /** Zoom toward the point under the cursor (f < 1 = in). */
  zoomAt(cx, cy, f) {
    const r = this.dom.getBoundingClientRect();
    const ndc = new THREE.Vector2(((cx - r.left) / r.width) * 2 - 1, -((cy - r.top) / r.height) * 2 + 1);
    const ray = new THREE.Raycaster(); ray.setFromCamera(ndc, this.camera);
    const hit = this.pick(cx, cy);
    const { fwd } = this._axes();
    // the point we zoom about: what's under the cursor, else the cursor ray at the target's depth
    const depth = Math.max(_v.copy(this.target).sub(this.camera.position).dot(fwd), 1e-3);
    const anchor = hit ? hit.clone() : ray.ray.at(depth / Math.max(ray.ray.direction.dot(fwd), 1e-3), new THREE.Vector3());
    // scale camera and target about the anchor: the anchor stays under the cursor, the view direction is kept
    for (const p of [this.camera.position, this.target]) p.sub(anchor).multiplyScalar(f).add(anchor);
    this._clip();
  }
}
