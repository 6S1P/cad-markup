// The viewer's markup tools and reference meshes (see viewer.h).
#include <cmath>

#include <QKeyEvent>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>

#include <AIS_Point.hxx>
#include <AIS_Shape.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <Geom_CartesianPoint.hxx>
#include <Graphic3d_AspectMarker3d.hxx>
#include <Image_PixMap.hxx>
#include <Prs3d_PointAspect.hxx>
#include <RWStl.hxx>
#include <SelectMgr_SortCriterion.hxx>
#include <StdSelect_BRepOwner.hxx>
#include <StdSelect_ViewerSelector3d.hxx>
#include <TopoDS_Face.hxx>

#include "theme.h"
#include "viewer.h"

namespace {

TopoDS_Shape loadMesh(const QString& file) {
  Handle(Poly_Triangulation) tri = RWStl::ReadFile(file.toUtf8().constData());
  if (tri.IsNull() || tri->NbTriangles() == 0) return {};
  TopoDS_Face face;
  BRep_Builder().MakeFace(face, tri);
  return face;
}

Quantity_Color occColor(const QColor& c) { return Quantity_Color(c.redF(), c.greenF(), c.blueF(), Quantity_TOC_sRGB); }

// A screen-aligned image (badge, label) at a 3D point.
Handle(AIS_Point) imageMarker(const gp_Pnt& p, const QImage& srcIn) {
  // Markers are drawn as square sprites: center a wide label on a square, clear canvas.
  QImage src = srcIn.convertToFormat(QImage::Format_RGBA8888);
  const int side = std::max(src.width(), src.height());
  QImage img(side, side, QImage::Format_RGBA8888);
  img.fill(Qt::transparent);
  {
    QPainter painter(&img);
    painter.drawImage((side - src.width()) / 2, (side - src.height()) / 2, src);
  }
  Handle(Image_PixMap) pix = new Image_PixMap();
  pix->InitTrash(Image_Format_RGBA, size_t(img.width()), size_t(img.height()));
  pix->SetTopDown(true);
  // Marker textures are read bottom-up whatever the top-down flag says, so rows go in flipped.
  for (int y = 0; y < img.height(); ++y) memcpy(pix->ChangeRow(size_t(y)), img.constScanLine(img.height() - 1 - y), size_t(img.width()) * 4);
  Handle(AIS_Point) a = new AIS_Point(new Geom_CartesianPoint(p));
  a->Attributes()->SetPointAspect(new Prs3d_PointAspect(new Graphic3d_AspectMarker3d(pix)));
  return a;
}

QImage pill(const QString& text, const QColor& color, qreal dpr) {
  QFont f("Segoe UI", -1, QFont::DemiBold);
  f.setPixelSize(14);
  QFontMetrics fm(f);
  int w = fm.horizontalAdvance(text) + 20, h = 26;
  QImage img(int(w * dpr), int(h * dpr), QImage::Format_RGBA8888);
  img.setDevicePixelRatio(dpr);
  img.fill(Qt::transparent);
  QPainter p(&img);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(QPen(Qt::white, 1.5));
  p.setBrush(color);
  p.drawRoundedRect(QRectF(0.75, 0.75, w - 1.5, h - 1.5), 12, 12);
  p.setFont(f);
  p.setPen(Qt::white);
  p.drawText(QRectF(0, 0, w, h), Qt::AlignCenter, text);
  return img;
}

QImage dot(const QColor& color, qreal dpr, int px = 11) {
  QImage img(int(px * dpr), int(px * dpr), QImage::Format_RGBA8888);
  img.setDevicePixelRatio(dpr);
  img.fill(Qt::transparent);
  QPainter p(&img);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(QPen(Qt::white, 1.5));
  p.setBrush(color);
  p.drawEllipse(QRectF(1, 1, px - 2, px - 2));
  return img;
}

gp_Pnt toPnt(const P3& p) { return gp_Pnt(p[0], p[1], p[2]); }
P3 p3(const gp_Pnt& p) { return {p.X(), p.Y(), p.Z()}; }

}  // namespace

// ── Reference meshes ─────────────────────────────────────────────────────────────

QStringList Viewer::showMeshes(const QList<MeshRef>& meshes) {
  QStringList failed;
  pendingMeshes_ = meshes;
  if (ctx_.IsNull()) return failed;  // shown once the view exists
  QStringList keep;
  for (const MeshRef& m : meshes) keep << m.id;
  for (const QString& id : meshes_.keys()) {
    if (!keep.contains(id)) { ctx_->Remove(meshes_[id], false); meshes_.remove(id); }
  }
  bool added = false;
  for (const MeshRef& m : meshes) {
    if (meshes_.contains(m.id)) continue;
    if (!meshCache_.contains(m.file)) meshCache_[m.file] = loadMesh(m.file);
    const TopoDS_Shape& s = meshCache_[m.file];
    if (s.IsNull()) { failed << m.file; continue; }
    Handle(AIS_Shape) a = new AIS_Shape(s);
    a->Attributes()->SetAutoTriangulation(false);  // it is already a mesh
    a->SetDisplayMode(AIS_Shaded);
    a->SetColor(Quantity_Color(0.70, 0.74, 0.80, Quantity_TOC_sRGB));
    a->SetMaterial(Graphic3d_NameOfMaterial_Satin);
    ctx_->Display(a, AIS_Shaded, AIS_Shape::SelectionMode(TopAbs_FACE), false);
    ctx_->Activate(a, AIS_Shape::SelectionMode(TopAbs_FACE));
    meshes_[m.id] = a;
    added = true;
  }
  if (added && (!result_ || !result_->body)) view_->FitAll(0.08, false);
  redraw();
  return failed;
}

bool Viewer::hasGeometry() const { return hasBodyPresentation() || !meshes_.isEmpty(); }

double Viewer::modelSize() const {
  Bnd_Box box;
  if (result_ && result_->body) {
    const auto& b = result_->bbox;
    box.Update(b[0].x, b[0].y, b[0].z, b[1].x, b[1].y, b[1].z);
  }
  for (auto it = meshes_.begin(); it != meshes_.end(); ++it) BRepBndLib::Add(it.value()->Shape(), box, true);
  if (box.IsVoid()) return 100;
  return std::max(1.0, std::sqrt(box.SquareExtent()));
}

// ── Markup ───────────────────────────────────────────────────────────────────────

void Viewer::setMarkup(Markup* markup) {
  markup_ = markup;
  connect(markup_, &Markup::changed, this, &Viewer::drawMarks);
  connect(markup_, &Markup::intentChanged, this, [this]() {
    if (drafting_) { draft_.intent = markup_->intent(); drawMarks(); }
  });
  connect(markup_, &Markup::moved, this, &Viewer::drawMarks);
  connect(markup_, &Markup::focusRequested, this, &Viewer::zoomToMark);
}

QString Viewer::hint() const {
  if (!hoverComponent_.isEmpty()) return hoverComponent_;  // the imported component under the mouse
  if (!recalled_.isEmpty()) return "Showing the marks of a sent message · Esc hides them";
  if (tool_ == "pin") return "Click the model to pin a note";
  if (tool_ == "pen") return "Draw on the model · middle-drag to rotate";
  if (tool_ == "arrow") return "Drag from the surface to show a direction · click for an arrow at the surface";
  if (tool_ == "measure") return drafting_ ? "Click the second point · Esc to cancel" : "Click the first point";
  if (tool_ == "erase") return "Click a mark to delete it";
  if (pickMode_ == "edge") return "Click an edge to add or remove it · middle rotate · right pan · wheel zoom";
  if (pickMode_ == "face") return "Click a face to add or remove it · middle rotate · right pan · wheel zoom";
  return "Click select (Ctrl adds) · double-click edits · Alt+double-click selects part · middle rotate · right pan · wheel zoom";
}

void Viewer::setTool(const QString& tool) {
  cancelDraft();
  tool_ = tool;
  SetAllowHighlight(tool == "select");
  if (!ctx_.IsNull()) ctx_->ClearDetected(false);
  setCursor(tool == "select" ? Qt::ArrowCursor : tool == "erase" ? Qt::PointingHandCursor : Qt::CrossCursor);
  emit hintChanged(hint());
  redraw();
}

void Viewer::cancelDraft() {
  bool was = drafting_;
  drafting_ = false;
  draft_ = Mark();
  if (was) { drawMarks(); emit hintChanged(hint()); }
}

bool Viewer::cancelDrafting() {
  if (!drafting_) return false;
  cancelDraft();
  return true;
}

P3 Viewer::anchorOf(const Mark& m) const {
  if (m.type == "measure" && m.points.size() == 2)
    return {(m.points[0][0] + m.points[1][0]) / 2, (m.points[0][1] + m.points[1][1]) / 2, (m.points[0][2] + m.points[1][2]) / 2};
  return m.points.value(0);
}

void Viewer::zoomToMark(int uid) {
  const Mark* m = nullptr;
  if (markup_)
    for (const Mark& x : markup_->marks()) if (x.uid == uid) m = &x;
  for (const Mark& x : recalled_) if (x.uid == uid) m = &x;
  if (!m || m->points.isEmpty() || view_.IsNull()) return;
  Bnd_Box box;
  for (const P3& p : m->points) box.Add(toPnt(p));
  // At least a third of the model around it, so a pin shows its surroundings.
  double r = modelSize() * 0.3;
  gp_Pnt c = toPnt(anchorOf(*m));
  box.Add(c.Translated(gp_Vec(-r, -r, -r)));
  box.Add(c.Translated(gp_Vec(r, r, r)));
  view_->FitAll(box, 0.05, false);
  pulseMark(uid);
}

void Viewer::showRecalled(const QVector<Mark>& marks, int focus) {
  cancelDraft();
  recalled_ = marks;
  emit hintChanged(hint());
  if (focus >= 0 && focus < marks.size()) zoomToMark(marks[focus].uid);
  else drawMarks();
}

void Viewer::hideRecalled() {
  if (recalled_.isEmpty()) return;
  recalled_.clear();
  emit hintChanged(hint());
  drawMarks();
}

void Viewer::dragMark(const QPointF& p, bool done) {
  int i = markup_ ? markup_->indexOf(dragUid_) : -1;
  if (i < 0) return;
  Mark m = markup_->marks()[i];
  Hit h;
  bool hit = surfaceAt(p, h);
  if (m.type == "measure" && dragPoint_ >= 0 && dragPoint_ < 2) {  // one end: it stays on the surface
    if (!hit) return;
    m.points[dragPoint_] = p3(h.point);
  } else {
    P3 a = anchorOf(m);
    gp_Pnt target = hit ? h.point : onViewPlane(p, toPnt(a));
    gp_Vec d(toPnt(a), target);
    for (P3& q : m.points) q = p3(toPnt(q).Translated(d));
    if (hit) {
      m.owner = h.owner;
      m.face = h.face;
      if (m.type == "pin") m.normal = {h.normal.X(), h.normal.Y(), h.normal.Z()};
    }
  }
  markup_->move(dragUid_, m, done);
}

void Viewer::pulseMark(int uid) {
  pulseUid_ = uid;
  drawMarks();
  pulseTimer_.start(900);
}

void Viewer::redraw() {
  if (view_.IsNull()) return;
  view_->Invalidate();
  update();
}

bool Viewer::surfaceAt(const QPointF& p, Hit& hit) {
  if (ctx_.IsNull()) return false;
  Graphic3d_Vec2i px = pos(p);
  const Handle(StdSelect_ViewerSelector3d)& sel = ctx_->MainSelector();
  sel->Pick(px.x(), px.y(), view_);
  for (int i = 1; i <= sel->NbPicked(); ++i) {
    Handle(StdSelect_BRepOwner) bo = Handle(StdSelect_BRepOwner)::DownCast(sel->Picked(i));
    if (bo.IsNull() || !bo->HasShape()) continue;
    const SelectMgr_SortCriterion& c = sel->PickedData(i);
    hit.point = c.Point;
    double vx, vy, vz;
    view_->Proj(vx, vy, vz);  // toward the eye
    gp_Vec n(c.Normal.x(), c.Normal.y(), c.Normal.z());
    if (n.Magnitude() < 1e-9) n = gp_Vec(vx, vy, vz);
    if (n.Dot(gp_Vec(vx, vy, vz)) < 0) n.Reverse();  // face the viewer
    hit.normal = gp_Dir(n);
    hit.owner.clear();
    hit.face = -1;
    if (isBodyPresentation(bo->Selectable())) {
      const TopoDS_Shape& s = bo->Shape();
      int f = s.ShapeType() == TopAbs_FACE ? faceMap_.FindIndex(s) - 1 : -1;
      if (f < 0 && s.ShapeType() == TopAbs_EDGE) {
        int e = edgeMap_.FindIndex(s);
        if (e > 0 && !edgeMap_(e).IsEmpty()) f = faceMap_.FindIndex(edgeMap_(e).First()) - 1;
      }
      hit.face = f;
      if (result_ && f >= 0 && size_t(f) < result_->faceOwner.size()) hit.owner = QString::fromStdString(result_->faceOwner[f]);
    } else {
      for (auto it = meshes_.begin(); it != meshes_.end(); ++it) if (it.value() == bo->Selectable()) hit.owner = it.key();
    }
    return true;
  }
  return false;
}

gp_Pnt Viewer::onViewPlane(const QPointF& p, const gp_Pnt& through) const {
  Graphic3d_Vec2i px = pos(p);
  double x, y, z, vx, vy, vz, nx, ny, nz;
  view_->ConvertWithProj(px.x(), px.y(), x, y, z, vx, vy, vz);
  view_->Proj(nx, ny, nz);
  gp_Vec n(nx, ny, nz), v(vx, vy, vz);
  double d = v.Dot(n);
  if (std::abs(d) < 1e-12) return through;
  double t = gp_Vec(gp_Pnt(x, y, z), through).Dot(n) / d;
  return gp_Pnt(x, y, z).Translated(v * t);
}

QPointF Viewer::toScreen(const P3& p) const {
  int x = 0, y = 0;
  view_->Convert(p[0], p[1], p[2], x, y);
  const double r = devicePixelRatioF();
  return QPointF(x / r, y / r);
}

QPointF Viewer::sketchPoint(const QPointF& p, const cad::Frame& frame) const {
  Graphic3d_Vec2i px = pos(p);
  double x, y, z, vx, vy, vz;
  view_->ConvertWithProj(px.x(), px.y(), x, y, z, vx, vy, vz);
  const gp_Pnt origin(frame.origin.x, frame.origin.y, frame.origin.z);
  const gp_Vec n(frame.normal.x, frame.normal.y, frame.normal.z), v(vx, vy, vz);
  const double d = v.Dot(n);
  if (std::abs(d) < 1e-12) return {};
  const double t = gp_Vec(gp_Pnt(x, y, z), origin).Dot(n) / d;
  const gp_Pnt world = gp_Pnt(x, y, z).Translated(v * t);
  const gp_Vec delta(origin, world);
  return {delta.Dot(gp_Vec(frame.xdir.x, frame.xdir.y, frame.xdir.z)),
          delta.Dot(gp_Vec(frame.ydir.x, frame.ydir.y, frame.ydir.z))};
}

int Viewer::markAt(const QPointF& p, int* point) const {
  if (!markup_ || view_.IsNull()) return 0;
  int best = 0, bestPoint = -1;
  double bestD = 13;
  for (const Mark& m : markup_->marks()) {
    QVector<P3> pts = m.points;
    if (m.type == "measure" && pts.size() == 2) pts.push_back(anchorOf(m));
    for (int k = 0; k < pts.size(); ++k) {
      QPointF s = toScreen(pts[k]);
      double d = std::hypot(s.x() - p.x(), s.y() - p.y());
      if (d < bestD) { bestD = d; best = m.uid; bestPoint = m.type == "measure" && k < 2 ? k : -1; }
    }
  }
  if (point) *point = bestPoint;
  return best;
}

void Viewer::markupPress(QMouseEvent* e) {
  if (!markup_) return;
  pressPos_ = e->position();
  lastScreen_ = e->position();
  if (tool_ == "erase") {
    if (int uid = markAt(e->position())) markup_->remove(uid);
    return;
  }
  Hit h;
  bool hit = surfaceAt(e->position(), h);
  auto start = [&](const QString& type) {
    draft_ = Mark();
    draft_.type = type;
    draft_.intent = markup_->intent();
    draft_.normal = {h.normal.X(), h.normal.Y(), h.normal.Z()};
    draft_.owner = h.owner;
    draft_.face = h.face;
  };
  if (tool_ == "pin") {
    if (!hit) return;
    start("pin");
    draft_.points = {p3(h.point)};
    Mark m = draft_;
    draft_ = Mark();
    markup_->add(m);
    return;
  }
  if (tool_ == "pen") {
    double cx, cy, cz;
    view_->At(cx, cy, cz);
    start("stroke");
    draft_.points = {p3(hit ? h.point : onViewPlane(e->position(), gp_Pnt(cx, cy, cz)))};
    drafting_ = true;
  } else if (tool_ == "arrow") {
    if (!hit) return;
    start("arrow");
    draft_.points = {p3(h.point), p3(h.point)};
    drafting_ = true;
  } else if (tool_ == "measure") {
    if (!hit) return;
    if (!drafting_) {
      start("measure");
      draft_.points = {p3(h.point), p3(h.point)};
      drafting_ = true;
      emit hintChanged(hint());
    } else {
      draft_.points[1] = p3(h.point);
      Mark m = draft_;
      drafting_ = false;
      draft_ = Mark();
      emit hintChanged(hint());
      if (m.length() > 1e-6) markup_->add(m);
      else drawMarks();
      return;
    }
  }
  drawMarks();
}

void Viewer::markupMove(QMouseEvent* e) {
  if (!drafting_) return;
  const bool left = e->buttons() & Qt::LeftButton;
  if (tool_ == "pen" && left) {
    if (QLineF(lastScreen_, e->position()).length() < 3) return;
    lastScreen_ = e->position();
    Hit h;
    gp_Pnt p = surfaceAt(e->position(), h) ? h.point : onViewPlane(e->position(), toPnt(draft_.points.back()));
    draft_.points.push_back(p3(p));
    drawMarks();
  } else if (tool_ == "arrow" && left) {
    draft_.points[1] = p3(onViewPlane(e->position(), toPnt(draft_.points[0])));
    drawMarks();
  } else if (tool_ == "measure") {
    Hit h;
    if (surfaceAt(e->position(), h)) { draft_.points[1] = p3(h.point); drawMarks(); }
  }
}

void Viewer::markupRelease(QMouseEvent* e) {
  if (!drafting_ || !markup_) return;
  if (tool_ == "pen") {
    Mark m = draft_;
    drafting_ = false;
    draft_ = Mark();
    if (m.points.size() >= 2) markup_->add(m);
    else drawMarks();
  } else if (tool_ == "arrow") {
    Mark m = draft_;
    drafting_ = false;
    draft_ = Mark();
    if (QLineF(pressPos_, e->position()).length() < 6) {  // a click: an arrow pointing at the surface
      gp_Pnt at = toPnt(m.points[0]);
      gp_Vec n(m.normal[0], m.normal[1], m.normal[2]);
      m.points = {p3(at.Translated(n * modelSize() * 0.12)), p3(at)};
    }
    markup_->add(m);
  }
}

void Viewer::drawMarks() {
  if (ctx_.IsNull()) return;
  for (const auto& o : markObjs_) ctx_->Remove(o, false);
  markObjs_.clear();
  if (markup_) {
    const auto& marks = markup_->marks();
    for (int i = 0; i < marks.size(); ++i) drawMark(marks[i], i + 1, false, false);
    if (drafting_ && !draft_.points.isEmpty()) drawMark(draft_, int(marks.size()) + 1, true, false);
  }
  for (int i = 0; i < recalled_.size(); ++i) drawMark(recalled_[i], i + 1, false, true);
  redraw();
}

void Viewer::drawMark(const Mark& m, int number, bool draft, bool recalled) {
  // Marks of a sent message, shown again: paler, so they don't look like the ones being drawn.
  const QColor qc = recalled ? theme::markColor(m.intent).lighter(135) : theme::markColor(m.intent);
  const Quantity_Color col = occColor(qc);
  const qreal dpr = devicePixelRatioF();
  auto show = [this](const Handle(AIS_InteractiveObject)& o) {
    o->SetZLayer(Graphic3d_ZLayerId_Topmost);
    ctx_->Display(o, 0, -1, false);  // display mode 0, not selectable
    markObjs_.push_back(o);
  };
  auto polyline = [&](const QVector<gp_Pnt>& pts, double width) {
    BRepBuilderAPI_MakePolygon poly;
    int n = 0;
    gp_Pnt last;
    for (const gp_Pnt& p : pts) {
      if (n && p.Distance(last) < 1e-6) continue;
      poly.Add(p);
      last = p;
      ++n;
    }
    if (n < 2) return;
    poly.Build();
    if (!poly.IsDone()) return;
    Handle(AIS_Shape) a = new AIS_Shape(poly.Wire());
    a->SetColor(col);
    a->SetWidth(width);
    show(a);
  };
  QVector<gp_Pnt> pts;
  for (const P3& p : m.points) pts << toPnt(p);
  if (pts.isEmpty()) return;
  const int badgePx = m.uid && m.uid == pulseUid_ ? 40 : recalled ? 24 : 28;
  QImage badge = theme::badge(number, qc, badgePx).toImage();

  if (m.type == "stroke") {
    polyline(pts, 3.5);
    show(imageMarker(pts.front(), badge));
  } else if (m.type == "arrow" && pts.size() == 2) {
    gp_Vec dir(pts[0], pts[1]);
    double len = dir.Magnitude();
    if (len > 1e-6) {
      dir.Normalize();
      double vx, vy, vz;
      view_->Proj(vx, vy, vz);
      gp_Vec side = dir.Crossed(gp_Vec(vx, vy, vz));
      if (side.Magnitude() < 1e-6) side = dir.Crossed(gp_Vec(m.normal[0], m.normal[1], m.normal[2]));
      if (side.Magnitude() < 1e-6) side = dir.Crossed(gp_Vec(0, 0, 1));
      if (side.Magnitude() > 1e-9) side.Normalize();
      double h = std::min(len * 0.35, modelSize() * 0.035);
      gp_Pnt tip = pts[1];
      polyline(pts, 3.5);
      polyline({tip.Translated(-dir * h + side * h * 0.55), tip, tip.Translated(-dir * h - side * h * 0.55)}, 3.5);
    }
    show(imageMarker(pts.front(), badge));
  } else if (m.type == "measure" && pts.size() == 2) {
    polyline(pts, 2.5);
    show(imageMarker(pts[0], dot(qc, dpr)));
    show(imageMarker(pts[1], dot(qc, dpr)));
    gp_Pnt mid((pts[0].XYZ() + pts[1].XYZ()) / 2);
    QString len = QString::number(m.length(), 'f', m.length() < 10 ? 2 : 1) + " mm";
    show(imageMarker(mid, pill(draft ? len : QString("%1   %2").arg(number).arg(len), qc, dpr)));
  } else {  // pin
    show(imageMarker(pts.front(), badge));
  }
}
