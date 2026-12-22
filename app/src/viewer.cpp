#include "viewer.h"

#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QLineF>
#include <map>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>
#include <QWheelEvent>

#include <AIS_Shape.hxx>
#include <AIS_ListOfInteractive.hxx>
#include <AIS_ViewCube.hxx>
#include <StdSelect_ViewerSelector3d.hxx>
#include <QDateTime>
#include <AIS_Triangulation.hxx>
#include <BRepBndLib.hxx>
#include <BRepLib_ToolTriangulatedShape.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Tool.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <TopExp_Explorer.hxx>
#include <Bnd_Box.hxx>
#include <Poly_Triangulation.hxx>
#include <TColStd_HArray1OfInteger.hxx>
#include <Aspect_DisplayConnection.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepLProp_SLProps.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <QKeyEvent>
#include <OpenGl_GraphicDriver.hxx>
#include <Prs3d_LineAspect.hxx>
#include <Prs3d_ShadingAspect.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <Graphic3d_AspectFillArea3d.hxx>
#include <Graphic3d_Texture2D.hxx>
#include <algorithm>
#include <StdSelect_BRepOwner.hxx>
#include <SelectMgr_Filter.hxx>
#include <AIS_ColoredDrawer.hxx>
#include <TopExp.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS.hxx>
#include <V3d_Viewer.hxx>
#include <WNT_Window.hxx>
#include <Image_PixMap.hxx>
#include <gp_Pln.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <gp_Ax3.hxx>
#include <AIS_TextLabel.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <TCollection_ExtendedString.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>

#include "occt_access.h"
#include "sketcheditor.h"

namespace {

// Parts with at least this many faces, made only of imports, are drawn as one mesh.
constexpr int kLightweightFaces = 2000;
const Quantity_Color kBody(0.72, 0.73, 0.76, Quantity_TOC_sRGB);
const Quantity_Color kHighlight(0.85, 0.47, 0.29, Quantity_TOC_sRGB);  // the app's accent
const Quantity_Color kAdded(0.30, 0.69, 0.45, Quantity_TOC_sRGB);
const Quantity_Color kModified(0.25, 0.52, 0.95, Quantity_TOC_sRGB);
const Quantity_Color kRemoved(0.88, 0.25, 0.22, Quantity_TOC_sRGB);
const Quantity_Color kPreview(0.98, 0.82, 0.25, Quantity_TOC_sRGB);  // the feature being edited

// Faces of hidden parts can't be hovered, clicked or picked (they are only not drawn, so
// without this they would still catch the mouse). An edge counts as hidden when all its
// faces are.
class HiddenFaceFilter : public SelectMgr_Filter {
public:
  HiddenFaceFilter(const QSet<int>* hidden, const TopTools_IndexedMapOfShape* faces,
                   const TopTools_IndexedDataMapOfShapeListOfShape* edges)
      : hidden_(hidden), faces_(faces), edges_(edges) {}
  Standard_Boolean IsOk(const Handle(SelectMgr_EntityOwner)& owner) const override {
    if (hidden_->isEmpty()) return true;
    Handle(StdSelect_BRepOwner) bo = Handle(StdSelect_BRepOwner)::DownCast(owner);
    if (bo.IsNull() || !bo->HasShape()) return true;
    const TopoDS_Shape& s = bo->Shape();
    if (s.ShapeType() == TopAbs_FACE) return !hidden_->contains(faces_->FindIndex(s) - 1);
    if (s.ShapeType() == TopAbs_EDGE) {
      int ei = edges_->FindIndex(s);
      if (ei <= 0) return true;
      for (const TopoDS_Shape& f : edges_->FindFromIndex(ei))
        if (!hidden_->contains(faces_->FindIndex(f) - 1)) return true;
      return false;
    }
    return true;
  }
  DEFINE_STANDARD_RTTI_INLINE(HiddenFaceFilter, SelectMgr_Filter)

private:
  const QSet<int>* hidden_;
  const TopTools_IndexedMapOfShape* faces_;
  const TopTools_IndexedDataMapOfShapeListOfShape* edges_;
};
}  // namespace

Viewer::Viewer(QWidget* parent) : QWidget(parent) {
  setAttribute(Qt::WA_PaintOnScreen);
  setAttribute(Qt::WA_NoSystemBackground);
  setAttribute(Qt::WA_NativeWindow);
  setMouseTracking(true);
  setFocusPolicy(Qt::StrongFocus);
  setMinimumSize(200, 200);

  // Mouse (SolidWorks): middle = rotate (about the picked point), Ctrl+middle / right = pan,
  // Shift+middle = zoom, double middle = fit, wheel = zoom at the cursor, left click = pick.
  myMouseGestureMap.Clear();
  myMouseGestureMap.Bind(Aspect_VKeyMouse_MiddleButton, AIS_MouseGesture_RotateOrbit);
  myMouseGestureMap.Bind(Aspect_VKeyMouse_MiddleButton | Aspect_VKeyFlags_CTRL, AIS_MouseGesture_Pan);
  myMouseGestureMap.Bind(Aspect_VKeyMouse_MiddleButton | Aspect_VKeyFlags_SHIFT, AIS_MouseGesture_Zoom);
  myMouseGestureMap.Bind(Aspect_VKeyMouse_RightButton, AIS_MouseGesture_Pan);
  SetRotationMode(AIS_RotationMode_PickLast);

  pulseTimer_.setSingleShot(true);
  connect(&pulseTimer_, &QTimer::timeout, this, [this]() { pulseUid_ = 0; drawMarks(); });
  tipTimer_.setSingleShot(true);
  connect(&tipTimer_, &QTimer::timeout, this, [this]() {
    if (tool_ != "select" || drafting_ || !result_ || !underMouse()) return;
    const int f = faceAt(tipAt_);
    if (f < 0 || size_t(f) >= result_->faceOwner.size()) return;
    emit featureTipRequested(QString::fromStdString(result_->faceOwner[size_t(f)]), mapToGlobal(tipAt_.toPoint()) + QPoint(14, 18), false);
  });
  flashTimer_.setSingleShot(true);
  connect(&flashTimer_, &QTimer::timeout, this, [this]() {
    if (!ghost_.IsNull()) { ctx_->Remove(ghost_, false); ghost_.Nullify(); }
    restyle();
  });
}

Viewer::~Viewer() = default;

void Viewer::init() {
  if (!view_.IsNull()) return;
  Handle(Aspect_DisplayConnection) disp = new Aspect_DisplayConnection();
  Handle(OpenGl_GraphicDriver) driver = new OpenGl_GraphicDriver(disp, false);
  viewer_ = new V3d_Viewer(driver);
  viewer_->SetDefaultLights();
  viewer_->SetLightOn();
  ctx_ = new AIS_InteractiveContext(viewer_);
  ctx_->HighlightStyle(Prs3d_TypeOfHighlight_LocalSelected)->SetColor(kHighlight);
  ctx_->HighlightStyle(Prs3d_TypeOfHighlight_LocalDynamic)->SetColor(Quantity_Color(0.95, 0.75, 0.45, Quantity_TOC_sRGB));
  ctx_->AddFilter(new HiddenFaceFilter(&hiddenFaces_, &faceMap_, &edgeMap_));
  view_ = viewer_->CreateView();
  Handle(WNT_Window) wnd = new WNT_Window((Aspect_Handle)winId());
  view_->SetWindow(wnd);
  if (!wnd->IsMapped()) wnd->Map();
  view_->SetImmediateUpdate(false);
  view_->ChangeRenderingParams().IsAntialiasingEnabled = true;
  view_->ChangeRenderingParams().NbMsaaSamples = 4;
  view_->SetProj(V3d_XposYnegZpos);
  {  // View cube (SolidWorks View Selector), top right: click a face, edge or corner to look from there.
    Handle(AIS_ViewCube) cube = new AIS_ViewCube();
    cube->SetSize(52);
    cube->SetBoxColor(Quantity_Color(0.86, 0.86, 0.84, Quantity_TOC_sRGB));
    cube->SetTransparency(0.25);
    cube->SetFontHeight(11);
    cube->SetAxesLabels("", "", "");
    cube->SetDrawAxes(false);
    cube->SetTransformPersistence(new Graphic3d_TransformPers(Graphic3d_TMF_TriedronPers, Aspect_TOTP_LEFT_LOWER, Graphic3d_Vec2i(80, 80)));
    ctx_->Display(cube, false);
    viewCube_ = cube;
  }
  setDark(dark_);
  if (result_) showResult(result_);
  if (!pendingMeshes_.isEmpty()) showMeshes(pendingMeshes_);
  drawMarks();
}

void Viewer::setDark(bool dark) {
  dark_ = dark;
  if (view_.IsNull()) return;
  if (dark) view_->SetBgGradientColors(Quantity_Color(0.20, 0.20, 0.21, Quantity_TOC_sRGB), Quantity_Color(0.11, 0.11, 0.12, Quantity_TOC_sRGB), Aspect_GradientFillMethod_Vertical);
  else view_->SetBgGradientColors(Quantity_Color(0.96, 0.96, 0.95, Quantity_TOC_sRGB), Quantity_Color(0.84, 0.84, 0.82, Quantity_TOC_sRGB), Aspect_GradientFillMethod_Vertical);
  view_->Invalidate();
  update();
}

void Viewer::showEvent(QShowEvent*) {
  init();
  view_->MustBeResized();  // shown after being hidden: the window may have a new size
  view_->Invalidate();
  update();
}

void Viewer::paintEvent(QPaintEvent*) {
  init();
  // The view learns its window's size only when told (MustBeResized). Qt can give the
  // native window its real size after the resize event it sends us, e.g. when the view
  // first appears from behind the welcome screen; the view then kept drawing at the
  // placeholder size into a corner, the rest black. So: resize whenever the window's
  // size differs from the size the view last drew at.
  int w = 0, h = 0;
  view_->Window()->Size(w, h);
  if (w != drawnW_ || h != drawnH_) {
    drawnW_ = w;
    drawnH_ = h;
    view_->MustBeResized();
    view_->Invalidate();
  }
  view_->InvalidateImmediate();
  FlushViewEvents(ctx_, view_, true);
}

void Viewer::resizeEvent(QResizeEvent*) {
  if (!view_.IsNull()) { view_->MustBeResized(); view_->Invalidate(); update(); }
}

void Viewer::handleViewRedraw(const Handle(AIS_InteractiveContext)& ctx, const Handle(V3d_View)& view) {
  AIS_ViewController::handleViewRedraw(ctx, view);
  emit viewChanged();
  if (myToAskNextFrame) update();  // animations (smooth rotation, etc.)
}

Graphic3d_Vec2i Viewer::pos(const QPointF& p) const {
  const double r = devicePixelRatioF();
  return Graphic3d_Vec2i(int(p.x() * r), int(p.y() * r));
}

Aspect_VKeyFlags Viewer::flags(Qt::KeyboardModifiers m) const {
  Aspect_VKeyFlags f = Aspect_VKeyFlags_NONE;
  if (m & Qt::ShiftModifier) f |= Aspect_VKeyFlags_SHIFT;
  if (m & Qt::ControlModifier) f |= Aspect_VKeyFlags_CTRL;
  if (m & Qt::AltModifier) f |= Aspect_VKeyFlags_ALT;
  return f;
}

Aspect_VKeyMouse Viewer::buttons(Qt::MouseButtons b) const {
  Aspect_VKeyMouse m = Aspect_VKeyMouse_NONE;
  if (b & Qt::LeftButton) m |= Aspect_VKeyMouse_LeftButton;
  if (b & Qt::MiddleButton) m |= Aspect_VKeyMouse_MiddleButton;
  if (b & Qt::RightButton) m |= Aspect_VKeyMouse_RightButton;
  return m;
}

void Viewer::mousePressEvent(QMouseEvent* e) {
  setFocus();
  if (e->button() == Qt::LeftButton && triadAxisAt(e->position()) >= 0) {
    triadAxis_ = triadAxisAt(e->position());
    triadRotate_ = e->modifiers() & Qt::ControlModifier;
    triadFrom_ = e->position();
    setCursor(Qt::SizeAllCursor);
    return;
  }
  if (e->button() == Qt::LeftButton && nearDepthHandle(e->position())) {
    handleDrag_ = true;
    setCursor(Qt::SizeAllCursor);
    return;
  }
  // On a mark's badge (any tool but erase): drag to move the mark, click to go to its note.
  if (e->button() == Qt::LeftButton && markup_ && pickMode_.isEmpty() && tool_ != "erase" && !drafting_) {
    int point = -1;
    if (int uid = markAt(e->position(), &point)) {
      dragUid_ = uid;
      dragPoint_ = point;
      dragged_ = false;
      dragFrom_ = e->position();
      return;
    }
  }
  if (e->button() == Qt::LeftButton && tool_ != "select") { markupPress(e); return; }
  // Like SolidWorks: the left button only selects (on release, if the mouse hardly moved);
  // it never turns the view. Middle = rotate, right = pan, wheel = zoom.
  if (e->button() == Qt::LeftButton) {
    leftFrom_ = e->position();
    leftDown_ = true;
    dragPart_.clear();
    partDragging_ = false;
    // On a part of an assembly: a drag moves it (as its mates allow); a click still selects.
    if ((plateView_ || dynamicView_) && pickMode_.isEmpty() && !pointMode_ && !sketchMode_ && grabPlate(e->position())) return;
    Hit h;
    if (partShapes_.size() > 1 && pickMode_.isEmpty() && !pointMode_ && !sketchMode_ && surfaceAt(e->position(), h)) {
      dragPart_ = partOfFace(h.face);
      dragGrab_ = h.point;
    }
    return;
  }
  if (e->button() == Qt::RightButton && (e->modifiers() & Qt::ShiftModifier) && !sketchMode_) {  // a mouse gesture
    gesture_ = true;
    gestureFrom_ = e->position();
    emit hintChanged("Gesture: let go up for Top, down Bottom, left Left, right Right, up-left Front, up-right Isometric");
    return;
  }
  if (e->button() == Qt::RightButton) { rightFrom_ = e->position(); rightDown_ = true; }  // a click (no drag) opens the part menu
  if (e->button() == Qt::MiddleButton || e->button() == Qt::RightButton) rememberView();  // rotate / pan start a view step
  if (PressMouseButton(pos(e->position()), buttons(e->button()), flags(e->modifiers()), false)) update();
}

// Selects what is under the cursor: an edge when it is close to one, else the face. Ctrl or
// Shift adds / removes; a click on empty space clears the selection.
void Viewer::clickSelect(const QPointF& at, Qt::KeyboardModifiers mods) {
  if (ctx_.IsNull() || view_.IsNull()) return;
  if (clickViewCube(at)) return;
  // A blue plane: where the model is not in front of it (or, choosing where to sketch, the nearer).
  if (pickMode_.isEmpty() && !pointMode_ && !(mods & (Qt::ControlModifier | Qt::ShiftModifier))) {
    const QString plane = basePlaneAt(at, planePicking_);
    if (!plane.isEmpty()) {
      selectedBasePlane_ = plane;
      ctx_->ClearSelected(false);
      picks_.clear();
      emit picked(picks_);
      styleBasePlanes();
      emit basePlanePicked(plane);
      return;
    }
  }
  clearSelectedBasePlane();
  Graphic3d_Vec2i p = pos(at);
  ctx_->MoveTo(p.x(), p.y(), view_, false);
  const bool add = !pickMode_.isEmpty() || (mods & (Qt::ControlModifier | Qt::ShiftModifier));
  if (ctx_->HasDetected()) ctx_->SelectDetected(add ? AIS_SelectionScheme_XOR : AIS_SelectionScheme_Replace);
  else if (!add) ctx_->ClearSelected(false);
  ctx_->UpdateCurrentViewer();
  OnSelectionChanged(ctx_, view_);
  update();
}

void Viewer::mouseDoubleClickEvent(QMouseEvent* e) {
  if (e->button() == Qt::LeftButton && triadAxisAt(e->position()) >= 0) {  // type an exact move / turn
    triadAxis_ = -1;
    clearPartMotion(false);
    drawTriad();
    emit triadTypeRequested(triadPart_, triadAxisAt(e->position()), e->modifiers() & Qt::ControlModifier);
    return;
  }
  if (e->button() == Qt::LeftButton && nearDepthHandle(e->position())) {
    handleDrag_ = false;
    emit depthEditRequested();
    return;
  }
  if (e->button() == Qt::MiddleButton) {
    fit();
    return;
  }
  if (e->button() == Qt::LeftButton && tool_ == "select" && !pickMode_.isEmpty()) {
    leftDown_ = false;
    return;
  }
  if (e->button() != Qt::LeftButton || tool_ != "select" || ctx_.IsNull()) { QWidget::mouseDoubleClickEvent(e); return; }
  leftDown_ = false;
  Graphic3d_Vec2i p = pos(e->position());
  ctx_->MoveTo(p.x(), p.y(), view_, false);
  if (!ctx_->HasDetected() || !ctx_->HasDetectedShape()) return;
  const TopoDS_Shape& s = ctx_->DetectedShape();
  int f = -1;
  if (s.ShapeType() == TopAbs_FACE) f = faceMap_.FindIndex(s) - 1;
  else if (s.ShapeType() == TopAbs_EDGE) {
    int ei = edgeMap_.FindIndex(s);
    if (ei > 0 && !edgeMap_(ei).IsEmpty()) f = faceMap_.FindIndex(edgeMap_(ei).First()) - 1;
  }
  if (result_ && f >= 0 && size_t(f) < result_->faceOwner.size()) {
    tipTimer_.stop();
    const QString owner = QString::fromStdString(result_->faceOwner[f]);
    emit bodyRequested(owner, e->modifiers() & Qt::AltModifier);
    if (!(e->modifiers() & Qt::AltModifier)) emit featureTipRequested(owner, e->globalPosition().toPoint() + QPoint(14, 18), true);
  }
}

void Viewer::selectBody(const QString& partId, const QStringList& featureIds) {
  highlightFeatures(featureIds);
  picks_ = {Pick{"body", -1, partId}};
  emit picked(picks_);
}

void Viewer::mouseReleaseEvent(QMouseEvent* e) {
  if (e->button() == Qt::LeftButton && triadAxis_ >= 0) {
    const int axis = triadAxis_;
    unsetCursor();
    dragTriad(axis, triadFrom_, e->position(), triadRotate_, true);
    return;
  }
  if (e->button() == Qt::LeftButton && handleDrag_) {
    handleDrag_ = false;
    unsetCursor();
    emit hintChanged(hint());
    emit depthDragged(handleDepth_, true);
    return;
  }
  if (e->button() == Qt::LeftButton && dragUid_) {
    int uid = dragUid_;
    if (dragged_) dragMark(e->position(), true);
    else { emit markClicked(uid); pulseMark(uid); }
    dragUid_ = 0;
    unsetCursor();
    setCursor(tool_ == "select" ? Qt::ArrowCursor : Qt::CrossCursor);
    return;
  }
  if (e->button() == Qt::LeftButton && tool_ != "select") { markupRelease(e); return; }
  if (e->button() == Qt::LeftButton && partDragging_) {
    emitPartDrag(e->position(), true);
    partDragging_ = false;
    dragPart_.clear();
    leftDown_ = false;
    unsetCursor();
    return;
  }
  if (e->button() == Qt::LeftButton) {
    dragPart_.clear();
    if (leftDown_ && pointMode_ && QLineF(leftFrom_, e->position()).length() < 5) {
      P3 at;
      if (pointAtScreen(e->position(), at)) emit pointPicked(at);
      leftDown_ = false;
      return;
    }
    if (leftDown_ && QLineF(leftFrom_, e->position()).length() < 5) clickSelect(e->position(), e->modifiers());
    leftDown_ = false;
    return;
  }
  if (e->button() == Qt::RightButton && gesture_) {
    gesture_ = false;
    const QString v = gestureTo(e->position().x() - gestureFrom_.x(), e->position().y() - gestureFrom_.y());
    emit hintChanged(v.isEmpty() ? hint() : "Gesture: " + v + " view");
    return;
  }
  if (ReleaseMouseButton(pos(e->position()), buttons(e->button()), flags(e->modifiers()), false)) update();
  if (e->button() == Qt::RightButton && rightDown_) {
    rightDown_ = false;
    if (pointMode_ && QLineF(rightFrom_, e->position()).length() < 5) { emit pointTypeRequested(); return; }
    if (!sketchMode_ && QLineF(rightFrom_, e->position()).length() < 5) emit partMenuRequested(partAt(e->position()), e->globalPosition().toPoint());
  }
}

void Viewer::mouseMoveEvent(QMouseEvent* e) {
  if (gesture_) return;  // a gesture: the view stays until it is let go
  if (triadAxis_ >= 0 && (e->buttons() & Qt::LeftButton)) {
    dragTriad(triadAxis_, triadFrom_, e->position(), triadRotate_, false);
    return;
  }
  if (handleDrag_ && (e->buttons() & Qt::LeftButton)) {
    const double depth = std::round(depthAtScreen(e->position()) * 100) / 100;
    handleDepth_ = depth;  // the arrow follows the mouse; the model rebuilds on release
    drawDepthHandle();
    emit hintChanged(QString("%1 %2 mm: release to apply").arg(handleLabel_).arg(depth));
    return;
  }
  if (!(e->buttons() & Qt::LeftButton) && handleOn_) setCursor(nearDepthHandle(e->position()) ? Qt::SizeAllCursor : Qt::ArrowCursor);
  if (dragUid_ && (e->buttons() & Qt::LeftButton)) {
    if (!dragged_ && QLineF(dragFrom_, e->position()).length() < 4) return;
    if (!dragged_) setCursor(Qt::ClosedHandCursor);
    dragged_ = true;
    dragMark(e->position(), false);
    return;
  }
  // Over a badge: show that it can be moved.
  if (!(e->buttons() & Qt::LeftButton) && markup_ && tool_ != "erase") {
    bool over = markAt(e->position()) != 0;
    if (over != overBadge_) {
      overBadge_ = over;
      setCursor(over ? Qt::OpenHandCursor : tool_ == "select" ? Qt::ArrowCursor : Qt::CrossCursor);
    }
  }
  if (leftDown_ && !dragPart_.isEmpty() && (e->buttons() & Qt::LeftButton) && tool_ == "select") {
    if (!partDragging_ && QLineF(leftFrom_, e->position()).length() < 5) return;
    if (!partDragging_) setCursor(Qt::ClosedHandCursor);
    partDragging_ = true;
    emitPartDrag(e->position(), false);
    return;
  }
  if (tool_ != "select") {
    markupMove(e);
    if (e->buttons() & Qt::LeftButton) return;  // drawing: not a view gesture
  }
  // The left button is ours (selection), so OCCT never treats it as a view gesture.
  if (UpdateMousePosition(pos(e->position()), buttons(e->buttons() & ~Qt::LeftButton), flags(e->modifiers()), false)) update();
  if (e->buttons() != Qt::NoButton) { tipTimer_.stop(); return; }
  if (tool_ == "select" && pickMode_.isEmpty() && !pointMode_ && !basePlaneObjs_.isEmpty()) {  // a plane under the mouse lights up
    const QString plane = basePlaneAt(e->position(), planePicking_);
    if (plane != hoverBasePlane_) {
      hoverBasePlane_ = plane;
      styleBasePlanes();
    }
  }
  if (tool_ == "select" && !hasComponents_ && pickMode_.isEmpty()) {  // hover tooltip after a short rest
    if (QLineF(tipAt_, e->position()).length() > 3) QToolTip::hideText();
    tipAt_ = e->position();
    tipTimer_.start(700);
  }
  int f = (!partMap_.isEmpty() || hasComponents_) ? faceAt(e->position()) : -1;
  // Hovering a part of an assembly lights up its row in the tree.
  if (!partMap_.isEmpty()) {
    QString part = f >= 0 ? partMap_.value(QString::fromStdString(result_->faceOwner[size_t(f)])) : QString();
    if (part != hoverPart_) { hoverPart_ = part; emit hoverPartChanged(part); }
  }
  // Hovering an imported component (a PCB footprint, say) shows its name.
  if (hasComponents_) {
    QString comp = componentOf(f);
    if (comp != hoverComponent_) {
      hoverComponent_ = comp;
      if (comp.isEmpty()) QToolTip::hideText();
      emit hintChanged(hint());
    }
    if (!comp.isEmpty()) QToolTip::showText(e->globalPosition().toPoint() + QPoint(14, 18), comp, this);
  }
}

QString Viewer::componentOf(int f) const {
  if (!result_ || f < 0 || size_t(f) >= result_->faceLook.size() || !result_->faceLook[size_t(f)]) return {};
  return QString::fromStdString(result_->faceLook[size_t(f)]->component);
}

QString Viewer::componentAt(const QPointF& p) { return componentOf(faceAt(p)); }

void Viewer::leaveEvent(QEvent* e) {
  if (!hoverPart_.isEmpty()) { hoverPart_.clear(); emit hoverPartChanged({}); }
  if (!hoverComponent_.isEmpty()) { hoverComponent_.clear(); QToolTip::hideText(); emit hintChanged(hint()); }
  QWidget::leaveEvent(e);
}

void Viewer::keyPressEvent(QKeyEvent* e) {
  if (e->key() == Qt::Key_Escape) {
    if (drafting_) cancelDraft();
    else if (!recalled_.isEmpty()) hideRecalled();
    else if (tool_ != "select") setTool("select");
    else if (!picks().isEmpty() || (!selectedBasePlane_.isEmpty() && !planePicking_)) clearPicks();
    else emit escapedIdle();
    return;
  }
  QWidget::keyPressEvent(e);
}

QString Viewer::gestureTo(double dx, double dy) {
  if (std::hypot(dx, dy) < 30) return {};
  // Eight sectors of 45°, screen y down.
  const double a = std::atan2(-dy, dx) * 180 / M_PI;  // 0 right, 90 up
  QString v;
  if (a > 67.5 && a <= 112.5) v = "top";
  else if (a > 112.5 && a <= 157.5) v = "front";
  else if (a > 22.5 && a <= 67.5) v = "iso";
  else if (a > -22.5 && a <= 22.5) v = "right";
  else if (a > 157.5 || a <= -157.5) v = "left";
  else if (a > -112.5 && a <= -67.5) v = "bottom";
  else if (a > -157.5 && a <= -112.5) v = "back";
  else v = "normal";
  setView(v);
  return v;
}

void Viewer::rememberView() {
  if (view_.IsNull()) return;
  Handle(Graphic3d_Camera) cam = new Graphic3d_Camera(view_->Camera());
  if (!viewBack_.empty()) {
    const Handle(Graphic3d_Camera)& last = viewBack_.back();
    if (last->Eye().Distance(cam->Eye()) < 1e-6 && last->Center().Distance(cam->Center()) < 1e-6 &&
        std::abs(last->Scale() - cam->Scale()) < 1e-9)
      return;
  }
  viewBack_.push_back(cam);
  if (viewBack_.size() > 20) viewBack_.erase(viewBack_.begin());
  viewForward_.clear();
}

std::array<double, 3> Viewer::viewDirection() const {
  if (view_.IsNull()) return {0, 0, 0};
  const gp_Dir d = view_->Camera()->Direction();
  return {d.X(), d.Y(), d.Z()};
}

bool Viewer::previousView() {
  if (view_.IsNull() || viewBack_.empty()) return false;
  viewForward_.push_back(new Graphic3d_Camera(view_->Camera()));
  view_->Camera()->Copy(viewBack_.back());
  viewBack_.pop_back();
  view_->Invalidate();
  update();
  return true;
}

bool Viewer::nextView() {
  if (view_.IsNull() || viewForward_.empty()) return false;
  viewBack_.push_back(new Graphic3d_Camera(view_->Camera()));
  view_->Camera()->Copy(viewForward_.back());
  viewForward_.pop_back();
  view_->Invalidate();
  update();
  return true;
}

bool Viewer::clickViewCube(const QPointF& at) {
  if (viewCube_.IsNull()) return false;
  Graphic3d_Vec2i p = pos(at);
  ctx_->MoveTo(p.x(), p.y(), view_, false);
  if (!ctx_->HasDetected()) return false;
  Handle(AIS_ViewCubeOwner) owner = Handle(AIS_ViewCubeOwner)::DownCast(ctx_->DetectedOwner());
  if (owner.IsNull()) return false;
  rememberView();
  view_->SetProj(owner->MainOrientation());
  fit();
  return true;
}

QList<Handle(SelectMgr_EntityOwner)> Viewer::ownersUnder(const QPointF& at) {
  QList<Handle(SelectMgr_EntityOwner)> out;
  if (ctx_.IsNull() || view_.IsNull()) return out;
  Graphic3d_Vec2i p = pos(at);
  // Everything along the ray, front to back, straight from the selector.
  const Handle(StdSelect_ViewerSelector3d)& sel = ctx_->MainSelector();
  sel->Pick(p.x(), p.y(), view_);
  for (int i = 1; i <= sel->NbPicked(); ++i) {
    Handle(SelectMgr_EntityOwner) o = sel->Picked(i);
    Handle(StdSelect_BRepOwner) bo = Handle(StdSelect_BRepOwner)::DownCast(o);
    if (bo.IsNull() || !bo->HasShape() || !isBodyPresentation(bo->Selectable())) continue;
    if (!out.contains(o)) out << o;
  }
  return out;
}

Pick Viewer::pickOf(const Handle(SelectMgr_EntityOwner)& owner) const {
  Pick pk;
  Handle(StdSelect_BRepOwner) bo = Handle(StdSelect_BRepOwner)::DownCast(owner);
  if (bo.IsNull() || !bo->HasShape()) return pk;
  const TopoDS_Shape& s = bo->Shape();
  int f = -1;
  if (s.ShapeType() == TopAbs_FACE) {
    pk.kind = "face";
    pk.index = f = faceMap_.FindIndex(s) - 1;
  } else if (s.ShapeType() == TopAbs_EDGE) {
    pk.kind = "edge";
    const int ei = edgeMap_.FindIndex(s);
    pk.index = ei - 1;
    if (ei > 0 && !edgeMap_(ei).IsEmpty()) f = faceMap_.FindIndex(edgeMap_(ei).First()) - 1;
  }
  if (result_ && f >= 0 && size_t(f) < result_->faceOwner.size()) pk.feature = QString::fromStdString(result_->faceOwner[size_t(f)]);
  return pk;
}

QList<Pick> Viewer::picksUnder(const QPointF& at) {
  QList<Pick> out;
  for (const auto& o : ownersUnder(at)) out << pickOf(o);
  return out;
}

void Viewer::selectOther(const QPointF& at, int index, bool add) {
  const auto owners = ownersUnder(at);
  if (index < 0 || index >= owners.size()) return;
  if (!add) ctx_->ClearSelected(false);
  ctx_->AddOrRemoveSelected(owners[index], false);
  ctx_->MoveTo(-100, -100, view_, false);  // drop the ray hover
  ctx_->UpdateCurrentViewer();
  OnSelectionChanged(ctx_, view_);
  update();
}

void Viewer::wheelEvent(QWheelEvent* e) {
  // A zoom after a pause is a new view step (Previous View goes back to before it).
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  if (now - lastWheelMs_ > 800) rememberView();
  lastWheelMs_ = now;
  // A wheel notch zooms ~6x as far as OCCT's default: big models needed a lot of scrolling.
  const double steps = e->angleDelta().y() / 120.0 * 6.0;
  if (UpdateZoom(Aspect_ScrollDelta(pos(e->position()), steps))) update();
}

bool Viewer::hasBodyPresentation() const { return !shape_.IsNull() || !partShapes_.isEmpty(); }

bool Viewer::isBodyPresentation(const Handle(SelectMgr_SelectableObject)& object) const {
  if (!shape_.IsNull() && object == shape_) return true;
  for (auto it = partShapes_.cbegin(); it != partShapes_.cend(); ++it)
    if (object == it.value()) return true;
  return false;
}

// A part that only imports (a KiCad board, a bought part) with many faces is shown as one mesh.
bool Viewer::lightweight(const QString& part, int faceCount) const {
  if (!result_ || faceCount < kLightweightFaces || qEnvironmentVariableIsSet("CAD_MARKUP_NO_LIGHTWEIGHT")) return false;
  bool any = false;
  for (const auto& f : result_->features) {
    if (QString::fromStdString(f.part) != part || f.status == "skipped") continue;
    if (f.type != "import" || f.status != "ok") return false;
    any = true;
  }
  return any;
}

Handle(AIS_InteractiveObject) Viewer::buildLightMesh(const QVector<int>& faces) const {
  BRep_Builder builder;
  TopoDS_Compound compound;
  builder.MakeCompound(compound);
  for (int index : faces) builder.Add(compound, faceMap_(index + 1));
  // The same fineness AIS uses for shaded shapes (0.0008 of the part's size, x4).
  Bnd_Box box;
  BRepBndLib::Add(compound, box);
  double x0, y0, z0, x1, y1, z1;
  box.Get(x0, y0, z0, x1, y1, z1);
  const double size = std::max({x1 - x0, y1 - y0, z1 - z0, 1.0});
  BRepMesh_IncrementalMesh(compound, size * 0.0008 * 4, false, 20.0 * M_PI / 180.0, true);
  int nodes = 0, triangles = 0;
  for (int index : faces) {
    TopLoc_Location loc;
    Handle(Poly_Triangulation) t = BRep_Tool::Triangulation(TopoDS::Face(faceMap_(index + 1)), loc);
    if (t.IsNull()) continue;
    nodes += t->NbNodes();
    triangles += t->NbTriangles();
  }
  if (nodes == 0) return nullptr;
  Handle(Poly_Triangulation) all = new Poly_Triangulation(nodes, triangles, false, true);
  Handle(TColStd_HArray1OfInteger) colors = new TColStd_HArray1OfInteger(1, nodes);
  int nodeAt = 0, triAt = 0;
  for (int index : faces) {
    const TopoDS_Face face = TopoDS::Face(faceMap_(index + 1));
    TopLoc_Location loc;
    Handle(Poly_Triangulation) t = BRep_Tool::Triangulation(face, loc);
    if (t.IsNull()) continue;
    if (!t->HasNormals()) BRepLib_ToolTriangulatedShape::ComputeNormals(face, t);
    const gp_Trsf trsf = loc.Transformation();
    const bool reversed = face.Orientation() == TopAbs_REVERSED;
    const cad::FaceLook* look = size_t(index) < result_->faceLook.size() ? result_->faceLook[size_t(index)].get() : nullptr;
    const Quantity_Color color = look && look->colored ? Quantity_Color(look->r, look->g, look->b, Quantity_TOC_RGB) : kBody;
    double r, g, b;
    color.Values(r, g, b, Quantity_TOC_sRGB);
    const int packed = int(std::lround(r * 255)) | (int(std::lround(g * 255)) << 8) | (int(std::lround(b * 255)) << 16) | (255 << 24);
    for (int i = 1; i <= t->NbNodes(); ++i) {
      all->SetNode(nodeAt + i, t->Node(i).Transformed(trsf));
      gp_Dir n = t->Normal(i).Transformed(trsf);
      if (reversed) n.Reverse();
      all->SetNormal(nodeAt + i, n);
      colors->SetValue(nodeAt + i, packed);
    }
    for (int i = 1; i <= t->NbTriangles(); ++i) {
      int a, b2, c;
      t->Triangle(i).Get(a, b2, c);
      if (reversed) std::swap(b2, c);
      all->SetTriangle(triAt + i, Poly_Triangle(nodeAt + a, nodeAt + b2, nodeAt + c));
    }
    nodeAt += t->NbNodes();
    triAt += t->NbTriangles();
  }
  Handle(AIS_Triangulation) mesh = new AIS_Triangulation(all);
  mesh->SetColors(colors);
  mesh->SetMaterial(Graphic3d_NameOfMaterial_Satin);
  return mesh;
}

// Hidden (1) / see-through (2) / normal (0) for a lightweight part's mesh.
void Viewer::applyLightState(const QString& part, int state) {
  Handle(AIS_InteractiveObject) mesh = lightMeshes_.value(part);
  if (mesh.IsNull()) return;
  if (state == 1) {
    ctx_->Erase(mesh, false);
    return;
  }
  const double transparency = state == 2 ? 0.75 : xray_ ? 0.65 : 0.0;
  if (std::abs(mesh->Transparency() - transparency) > 1e-6) mesh->SetTransparency(transparency);
  if (!ctx_->IsDisplayed(mesh)) ctx_->Display(mesh, 0, -1, false);
  else ctx_->Redisplay(mesh, false);
}

Handle(AIS_ColoredShape) Viewer::partPresentation(const QString& part) const {
  return partShapes_.isEmpty() ? shape_ : partShapes_.value(part);
}

QList<Handle(AIS_ColoredShape)> Viewer::presentations() const {
  if (!partShapes_.isEmpty()) return partShapes_.values();
  QList<Handle(AIS_ColoredShape)> out;
  if (!shape_.IsNull()) out.push_back(shape_);
  return out;
}

void Viewer::showResult(BuildPtr result) {
  QElapsedTimer timing;
  timing.start();
  const int faces = result ? result->faceCount : 0;
  const bool sameShape = result && result_ && result->body == result_->body &&
                         result->faceOwner == result_->faceOwner && result->faceLook == result_->faceLook &&
                         partMap_ == displayedPartMap_;
  if (!sameShape) faceColors_.clear();  // an analysis of the old faces
  result_ = result;
  if (sameShape && hasBodyPresentation()) {
    ++skippedDisplayCount_;
    picks_.clear();
    emit picked(picks_);
    qInfo().noquote() << QString("[perf] Viewer::showResult faces=%1 skipped unchanged shape (%2 ms)").arg(faces).arg(timing.elapsed());
    return;
  }
  if (ctx_.IsNull()) return;
  ++displayCount_;
  // Parts whose faces are unchanged keep their presentation: no re-meshing, no new picking
  // structures. The engine hands back the very same shape for a part whose features and
  // placement did not change, so after editing one part only that part is redisplayed.
  QHash<QString, Handle(AIS_ColoredShape)> previous = partShapes_;
  QHash<QString, Handle(AIS_InteractiveObject)> previousMeshes = lightMeshes_;
  lightMeshes_.clear();
  if (!shape_.IsNull()) ctx_->Remove(shape_, false);
  shape_.Nullify();
  partShapes_.clear();
  reusedParts_.clear();
  displayedPartMap_ = partMap_;
  faceMap_.Clear();
  edgeMap_.Clear();
  partFaces_.clear();
  picks_.clear();
  if (result && result->body) {
    const TopoDS_Shape& s = cad::occtShape(result->body);
    // Same indexing as the engine's faces()/edges(), so picks map to its face->feature list.
    TopExp::MapShapes(s, TopAbs_FACE, faceMap_);
    TopExp::MapShapesAndAncestors(s, TopAbs_EDGE, TopAbs_FACE, edgeMap_);
    if (!result->parts.empty()) {
      // By the engine's part face ranges: an instance's faces belong to it, though their
      // features are the part it copies.
      for (const auto& pr : result->parts)
        for (int i = pr.faceStart; i < pr.faceStart + pr.faceCount && i < faceMap_.Extent(); ++i)
          partFaces_[QString::fromStdString(pr.id)].push_back(i);
    } else {
      for (int i = 1; i <= faceMap_.Extent() && size_t(i - 1) < result->faceOwner.size(); ++i) {
        const QString part = partMap_.value(QString::fromStdString(result->faceOwner[size_t(i - 1)]));
        partFaces_[part].push_back(i - 1);
      }
    }
    auto displayShape = [&](const Handle(AIS_ColoredShape)& shape) {
      shape->Attributes()->SetDeviationCoefficient(0.0008);
      shape->SetDisplayMode(AIS_Shaded);
      shape->SetColor(kBody);
      shape->SetMaterial(Graphic3d_NameOfMaterial_Satin);
      // Display with a selection mode: one shown with -1 is never registered for picking.
      ctx_->Display(shape, AIS_Shaded, AIS_Shape::SelectionMode(TopAbs_FACE), false);
      if (pickMode_ != "face") ctx_->Activate(shape, AIS_Shape::SelectionMode(TopAbs_EDGE));
      if (pickMode_ != "edge") ctx_->Activate(shape, AIS_Shape::SelectionMode(TopAbs_FACE));
    };
    if (partMap_.isEmpty()) {
      shape_ = new AIS_ColoredShape(s);
      displayShape(shape_);
    } else {
      BRep_Builder builder;
      for (auto it = partFaces_.cbegin(); it != partFaces_.cend(); ++it) {
        const QVector<int>& indices = it.value();
        Handle(AIS_ColoredShape) kept = previous.take(it.key());
        if (!kept.IsNull()) {
          // The same faces in the same order (same geometry and placement): keep it as it is.
          bool same = true;
          int n = 0;
          for (TopoDS_Iterator f(kept->Shape()); f.More() && same; f.Next(), ++n)
            same = n < indices.size() && f.Value().IsEqual(faceMap_(indices[n] + 1));
          if (same && n == indices.size()) {
            partShapes_.insert(it.key(), kept);
            reusedParts_.insert(it.key());
            Handle(AIS_InteractiveObject) mesh = previousMeshes.take(it.key());
            if (!mesh.IsNull()) lightMeshes_.insert(it.key(), mesh);
            continue;
          }
          ctx_->Remove(kept, false);
        }
        if (lightweight(it.key(), int(indices.size()))) {
          Handle(AIS_InteractiveObject) mesh = buildLightMesh(indices);
          if (!mesh.IsNull()) {
            TopoDS_Compound compound;
            builder.MakeCompound(compound);
            for (int index : indices) builder.Add(compound, faceMap_(index + 1));
            Handle(AIS_ColoredShape) shape = new AIS_ColoredShape(compound);
            partShapes_.insert(it.key(), shape);
            // Loaded for picking only (faces keep their indices); the mesh is what is drawn.
            ctx_->Load(shape, -1);
            if (pickMode_ != "face") ctx_->Activate(shape, AIS_Shape::SelectionMode(TopAbs_EDGE));
            if (pickMode_ != "edge") ctx_->Activate(shape, AIS_Shape::SelectionMode(TopAbs_FACE));
            ctx_->Display(mesh, 0, -1, false);
            lightMeshes_.insert(it.key(), mesh);
            continue;
          }
        }
        TopoDS_Compound compound;
        builder.MakeCompound(compound);
        for (int index : indices) builder.Add(compound, faceMap_(index + 1));
        Handle(AIS_ColoredShape) shape = new AIS_ColoredShape(compound);
        partShapes_.insert(it.key(), shape);
        displayShape(shape);
      }
    }
    restyle();
    reusedParts_.clear();  // later restyles (theme, edges) apply to every part again
    if (section_) setSection(true);
    if (firstFit_) { firstFit_ = false; view_->FitAll(0.08, false); }
    applyExplode();
  }
  // Parts that no longer exist: also when the new model has no parts (or no body yet), so a
  // model opened after another never shows the old one's parts.
  for (const auto& gone : previous) ctx_->Remove(gone, false);
  for (const auto& gone : previousMeshes) ctx_->Remove(gone, false);
  previous.clear();
  emit picked(picks_);
  view_->Invalidate();
  update();
  qInfo().noquote() << QString("[perf] Viewer::showResult faces=%1 parts=%2 kept=%3 %4 ms")
                           .arg(faces).arg(partShapes_.size()).arg(keptPartsLast_).arg(timing.elapsed());
}

// The middle of the faces drawn yellow, and how their part is placed in the view.
bool Viewer::previewFrame(gp_Pnt& center, gp_Trsf& placed) const {
  if (previewId_.isEmpty() || ctx_.IsNull() || !result_) return false;
  const std::string id = previewId_.toStdString();
  Bnd_Box box;
  Handle(AIS_ColoredShape) shape;
  for (size_t i = 0; i < result_->faceOwner.size(); ++i) {
    if (result_->faceOwner[i] != id) continue;
    shape = partPresentation(partMap_.value(previewId_));
    if (shape.IsNull() || int(i) + 1 > faceMap_.Extent()) return false;
    BRepBndLib::Add(faceMap_(int(i) + 1), box);
  }
  if (box.IsVoid() || shape.IsNull()) return false;
  double x0, y0, z0, x1, y1, z1;
  box.Get(x0, y0, z0, x1, y1, z1);
  placed = shape->LocalTransformation();
  center = gp_Pnt((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2).Transformed(placed);
  return true;
}

void Viewer::setDepthHandle(bool on, const P3& base, const P3& dir, double depth) {
  handleOn_ = on && depth > 0;
  handleBase_ = base;
  handleDir_ = dir;
  gp_Pnt center;
  gp_Trsf placed;
  if (handleOn_ && previewFrame(center, placed)) {  // follow the part where it is shown
    gp_Dir d(dir[0], dir[1], dir[2]);
    d.Transform(placed);
    const gp_Pnt a = center.Translated(gp_Vec(d) * (-depth / 2));
    handleBase_ = {a.X(), a.Y(), a.Z()};
    handleDir_ = {d.X(), d.Y(), d.Z()};
  }
  handleDepth_ = depth;
  if (!handleDrag_) drawDepthHandle();
}

void Viewer::drawDepthHandle() {
  if (ctx_.IsNull()) return;
  for (const auto& o : handleObjs_) ctx_->Remove(o, false);
  handleObjs_.clear();
  if (handleOn_) {
    const gp_Pnt a(handleBase_[0], handleBase_[1], handleBase_[2]);
    const gp_Dir d(handleDir_[0], handleDir_[1], handleDir_[2]);
    const gp_Pnt tip = a.Translated(gp_Vec(d) * handleDepth_);
    const double cone = std::max(2.0, handleDepth_ * 0.15);
    auto show = [this](const TopoDS_Shape& shape) {
      Handle(AIS_Shape) s = new AIS_Shape(shape);
      s->SetColor(kHighlight);
      s->SetWidth(2.5);
      ctx_->Display(s, AIS_Shaded, -1, false);
      ctx_->SetZLayer(s, Graphic3d_ZLayerId_Topmost);  // drawn over the model
      ctx_->Deactivate(s);
      handleObjs_.push_back(s);
    };
    try {
      show(TopoDS_Shape(BRepBuilderAPI_MakeEdge(a, tip).Edge()));
      show(BRepPrimAPI_MakeCone(gp_Ax2(tip, d), cone * 0.45, 0, cone).Shape());
    } catch (const Standard_Failure&) {
    }
    Handle(AIS_TextLabel) label = new AIS_TextLabel();
    label->SetText(TCollection_ExtendedString(QString("%1 mm").arg(handleDepth_, 0, 'g', 5).toStdWString().c_str()));
    label->SetPosition(tip.Translated(gp_Vec(d) * cone * 1.6));
    label->SetColor(kHighlight);
    label->SetHeight(22);
    label->SetFontAspect(Font_FA_Bold);
    ctx_->Display(label, false);
    ctx_->SetZLayer(label, Graphic3d_ZLayerId_Topmost);
    ctx_->Deactivate(label);
    handleObjs_.push_back(label);
  }
  if (!view_.IsNull()) view_->Invalidate();
  update();
}

QPointF Viewer::depthHandleTip() const {
  return toScreen({handleBase_[0] + handleDir_[0] * handleDepth_, handleBase_[1] + handleDir_[1] * handleDepth_,
                   handleBase_[2] + handleDir_[2] * handleDepth_});
}

bool Viewer::nearDepthHandle(const QPointF& p) const {
  return handleOn_ && QLineF(depthHandleTip(), p).length() < 14;
}

// The depth whose tip is nearest p, along the arrow as it appears on screen.
double Viewer::depthAtScreen(const QPointF& p) const {
  const QPointF a = toScreen(handleBase_), t = depthHandleTip(), d = t - a;
  const double l2 = d.x() * d.x() + d.y() * d.y();
  if (l2 < 1e-6) return handleDepth_;
  const double s = ((p - a).x() * d.x() + (p - a).y() * d.y()) / l2;
  return std::max(0.01, s * handleDepth_);
}

void Viewer::setPreviewOverlay(BuildPtr r, const QString& id) {
  if (ctx_.IsNull()) return;
  if (!overlay_.IsNull()) ctx_->Remove(overlay_, false);
  overlay_.Nullify();
  overlayFaces_ = 0;
  if (r && r->body && !id.isEmpty()) {
    // The body edges are picked on is the part as built, not where the assembly places it: take
    // the faces from that part's own (unplaced) solid, which keeps the same face order.
    const std::string owner = id.toStdString();
    TopoDS_Shape source = cad::occtShape(r->body);
    int start = 0, count = int(r->faceOwner.size());
    for (const auto& pr : r->parts) {
      bool here = false;
      for (int i = pr.faceStart; i < pr.faceStart + pr.faceCount && size_t(i) < r->faceOwner.size(); ++i) here |= r->faceOwner[size_t(i)] == owner;
      if (here && pr.body) {
        source = cad::occtShape(pr.body);
        start = pr.faceStart;
        count = pr.faceCount;
        break;
      }
    }
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(source, TopAbs_FACE, faces);
    BRep_Builder builder;
    TopoDS_Compound mine;
    builder.MakeCompound(mine);
    for (int i = 0; i < count && i < faces.Extent() && size_t(start + i) < r->faceOwner.size(); ++i)
      if (r->faceOwner[size_t(start + i)] == owner) {
        builder.Add(mine, faces(i + 1));
        ++overlayFaces_;
      }
    if (overlayFaces_ > 0) {
      Handle(AIS_Shape) s = new AIS_Shape(mine);
      s->SetColor(kPreview);
      s->SetTransparency(0.25);
      ctx_->Display(s, AIS_Shaded, -1, false);
      ctx_->SetZLayer(s, Graphic3d_ZLayerId_Topmost);  // over the body the edges are picked on
      ctx_->Deactivate(s);
      overlay_ = s;
    }
  }
  view_->Invalidate();
  update();
}

void Viewer::setPreviewFeature(const QString& id) {
  if (previewId_ == id) return;
  const bool had = !previewId_.isEmpty();
  previewId_ = id;
  if (had) restyle();  // back to the normal colors (and the new preview, if any)
  else applyPreview();
}

void Viewer::setAppearances(const QHash<QString, QColor>& features, const QHash<QString, QColor>& parts) {
  if (features == featureColors_ && parts == partColors_) return;
  const bool had = !featureColors_.isEmpty() || !partColors_.isEmpty();
  featureColors_ = features;
  partColors_ = parts;
  if (ctx_.IsNull()) return;
  if (had || !features.isEmpty() || !parts.isEmpty()) restyle();
  ctx_->UpdateCurrentViewer();
  update();
}

void Viewer::setTextures(const QHash<QString, QString>& partTextures) {
  if (partTextures == textures_) return;
  textures_ = partTextures;
  if (ctx_.IsNull()) return;
  restyle();
  ctx_->UpdateCurrentViewer();
  update();
}

namespace {
// A small seamless pattern (RGB) for a texture name; null for an unknown one.
Handle(Image_PixMap) texturePixmap(const QString& name) {
  const int n = 256;
  Handle(Image_PixMap) pix = new Image_PixMap();
  if (!pix->InitZero(Image_Format_RGB, n, n)) return {};
  auto put = [&](int x, int y, double r, double g, double b) {
    Standard_Byte* px = pix->ChangeRawValue(size_t(y), size_t(x));
    px[0] = Standard_Byte(std::clamp(r, 0.0, 1.0) * 255);
    px[1] = Standard_Byte(std::clamp(g, 0.0, 1.0) * 255);
    px[2] = Standard_Byte(std::clamp(b, 0.0, 1.0) * 255);
  };
  auto noise = [](int x, int y) {  // repeatable hash noise in 0..1
    unsigned h = unsigned(x) * 374761393u + unsigned(y) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return double(h & 0xffff) / 65535.0;
  };
  for (int y = 0; y < n; ++y)
    for (int x = 0; x < n; ++x) {
      if (name == "brushed") {  // fine streaks along x
        const double s = 0.78 + 0.12 * noise(x / 64, y) + 0.05 * noise(x, y);
        put(x, y, s, s, s * 1.02);
      } else if (name == "wood") {  // rings, a little wavy
        const double d = std::sqrt(double((x - n / 2) * (x - n / 2)) * 0.15 + double(y) * 2.0);
        const double ring = 0.5 + 0.5 * std::sin(d * 0.6 + 3 * std::sin(x * 2 * M_PI / n));
        put(x, y, 0.55 + 0.2 * ring, 0.36 + 0.13 * ring, 0.18 + 0.06 * ring);
      } else if (name == "carbon") {  // a 2 x 2 twill weave
        const int cx = (x / 32) % 2, cy = (y / 32) % 2, along = cx == cy;  // coarse enough to read, light
        const double t = along ? 0.5 + 0.5 * std::sin((x % 32) * M_PI / 32) : 0.5 + 0.5 * std::sin((y % 32) * M_PI / 32);
        const double v = 0.26 + 0.30 * t;  // enough to see edges and holes
        put(x, y, v, v, v * 1.1);
      } else if (name == "checker") {
        const double v = ((x / 32) + (y / 32)) % 2 ? 0.92 : 0.35;
        put(x, y, v, v, v);
      } else {
        return {};
      }
    }
  return pix;
}
}  // namespace

void Viewer::setFaceColors(const QHash<int, QColor>& colors) {
  if (colors.isEmpty() && faceColors_.isEmpty()) return;
  faceColors_ = colors;
  if (ctx_.IsNull()) return;
  restyle();
  ctx_->UpdateCurrentViewer();
  update();
}

void Viewer::applyFaceColors() {
  if (faceColors_.isEmpty() || ctx_.IsNull() || !hasBodyPresentation() || !result_) return;
  QList<Handle(AIS_ColoredShape)> changed;
  for (auto it = faceColors_.cbegin(); it != faceColors_.cend(); ++it) {
    const int i = it.key();
    if (i < 0 || i >= faceMap_.Extent()) continue;
    const QString owner = i < int(result_->faceOwner.size()) ? QString::fromStdString(result_->faceOwner[size_t(i)]) : QString();
    const QString part = partMap_.value(owner);
    if (lightMeshes_.contains(part)) continue;
    Handle(AIS_ColoredShape) shape = partShapes_.isEmpty() ? shape_ : partPresentation(part);
    if (shape.IsNull()) continue;
    const QColor c = it.value();
    shape->SetCustomColor(faceMap_(i + 1), Quantity_Color(c.redF(), c.greenF(), c.blueF(), Quantity_TOC_sRGB));
    if (!changed.contains(shape)) changed.push_back(shape);
  }
  for (const auto& shape : changed) ctx_->Redisplay(shape, false);
  view_->Invalidate();
}

void Viewer::setPointPickMode(bool on) {
  pointMode_ = on;
  hasLastPoint_ = false;
  setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
  if (!on) setPolylinePreview({});
  emit hintChanged(hint());
}

void Viewer::setSketch3dLines(const std::vector<std::vector<P3>>& lines) {
  if (ctx_.IsNull()) return;
  for (const auto& o : sketch3dObjs_) ctx_->Remove(o, false);
  sketch3dObjs_.clear();
  for (const auto& pts : lines)
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
      const gp_Pnt a(pts[i][0], pts[i][1], pts[i][2]), b(pts[i + 1][0], pts[i + 1][1], pts[i + 1][2]);
      if (a.Distance(b) < 1e-9) continue;
      Handle(AIS_Shape) s = new AIS_Shape(BRepBuilderAPI_MakeEdge(a, b).Edge());
      s->SetColor(Quantity_Color(0.1, 0.3, 0.75, Quantity_TOC_sRGB));
      s->SetWidth(2.5);
      ctx_->Display(s, AIS_WireFrame, -1, false);
      ctx_->Deactivate(s);
      sketch3dObjs_.push_back(s);
    }
  if (!view_.IsNull()) view_->Invalidate();
  update();
}

bool Viewer::pointAtScreen(const QPointF& p, P3& out) {
  Hit h;
  gp_Pnt q;
  // Snap: a corner or an edge's middle within 10 px of the click wins over the surface point.
  double best = 10;
  bool snapped = false;
  if (result_ && result_->body) {
    const TopoDS_Shape& body = cad::occtShape(result_->body);
    auto consider = [&](const gp_Pnt& c) {
      const double d = QLineF(toScreen({c.X(), c.Y(), c.Z()}), p).length();
      if (d < best) { best = d; q = c; snapped = true; }
    };
    for (TopExp_Explorer e(body, TopAbs_VERTEX); e.More(); e.Next()) consider(BRep_Tool::Pnt(TopoDS::Vertex(e.Current())));
    for (TopExp_Explorer e(body, TopAbs_EDGE); e.More(); e.Next()) {
      BRepAdaptor_Curve c(TopoDS::Edge(e.Current()));
      consider(c.Value((c.FirstParameter() + c.LastParameter()) / 2));
    }
  }
  if (snapped) {
  } else if (surfaceAt(p, h)) q = h.point;
  else {
    const P3 c = hasLastPoint_ ? lastPoint_ : P3{0, 0, 0};
    q = onViewPlane(p, gp_Pnt(c[0], c[1], c[2]));
  }
  auto r = [](double v) { return std::round(v * 100) / 100; };
  out = {r(q.X()), r(q.Y()), r(q.Z())};
  lastPoint_ = out;
  hasLastPoint_ = true;
  return true;
}

void Viewer::setPolylinePreview(const std::vector<P3>& pts) {
  if (ctx_.IsNull()) return;
  for (const auto& o : polyObjs_) ctx_->Remove(o, false);
  polyObjs_.clear();
  for (size_t i = 0; i < pts.size(); ++i) {
    const gp_Pnt a(pts[i][0], pts[i][1], pts[i][2]);
    TopoDS_Shape shape;
    if (i + 1 < pts.size()) {
      const gp_Pnt b(pts[i + 1][0], pts[i + 1][1], pts[i + 1][2]);
      if (a.Distance(b) < 1e-9) continue;
      shape = BRepBuilderAPI_MakeEdge(a, b).Edge();
    } else {
      shape = BRepBuilderAPI_MakeVertex(a).Vertex();
    }
    Handle(AIS_Shape) s = new AIS_Shape(shape);
    s->SetColor(kHighlight);
    s->SetWidth(3);
    ctx_->Display(s, AIS_WireFrame, -1, false);
    ctx_->SetZLayer(s, Graphic3d_ZLayerId_Topmost);
    ctx_->Deactivate(s);
    polyObjs_.push_back(s);
  }
  if (!view_.IsNull()) view_->Invalidate();
  update();
}

void Viewer::applyAppearances() {
  texturedParts_ = 0;
  if (!ctx_.IsNull() && hasBodyPresentation()) {  // textures: a pattern on the whole presentation
    QList<QPair<QString, Handle(AIS_ColoredShape)>> all;
    if (partShapes_.isEmpty()) all.push_back({QString(), shape_});
    for (auto it = partShapes_.cbegin(); it != partShapes_.cend(); ++it) all.push_back({it.key(), it.value()});
    for (const auto& [id, shape] : all) {
      if (shape.IsNull()) continue;
      const QString name = textures_.value(id);
      const Handle(Image_PixMap) pix = name.isEmpty() ? Handle(Image_PixMap)() : texturePixmap(name);
      Handle(Prs3d_Drawer) dr = shape->Attributes();
      const bool had = dr->HasOwnShadingAspect() && dr->ShadingAspect()->Aspect()->ToMapTexture();
      if (pix.IsNull() && !had) continue;
      dr->SetupOwnShadingAspect();
      const Handle(Graphic3d_AspectFillArea3d)& asp = dr->ShadingAspect()->Aspect();
      if (pix.IsNull()) {
        asp->SetTextureMapOff();
        asp->SetTextureMap(Handle(Graphic3d_TextureMap)());
      } else {
        Handle(Graphic3d_Texture2D) tex = new Graphic3d_Texture2D(pix);
        tex->EnableModulate();
        tex->EnableRepeat();
        asp->SetTextureMap(tex);
        asp->SetTextureMapOn();
        shape->SetTextureRepeatUV(gp_Pnt2d(3, 3));
        ++texturedParts_;
      }
      ctx_->Redisplay(shape, false);
    }
  }
  coloredFaces_ = 0;
  if ((featureColors_.isEmpty() && partColors_.isEmpty()) || ctx_.IsNull() || !hasBodyPresentation() || !result_) return;
  QList<Handle(AIS_ColoredShape)> changed;
  for (size_t i = 0; i < result_->faceOwner.size() && int(i) < faceMap_.Extent(); ++i) {
    const QString owner = QString::fromStdString(result_->faceOwner[i]);
    const QString part = partMap_.value(owner);
    QColor c = featureColors_.value(owner);
    if (!c.isValid()) c = partColors_.value(part);
    if (!c.isValid() || lightMeshes_.contains(part)) continue;
    Handle(AIS_ColoredShape) shape = partShapes_.isEmpty() ? shape_ : partPresentation(part);
    if (shape.IsNull()) continue;
    shape->SetCustomColor(faceMap_(int(i) + 1), Quantity_Color(c.redF(), c.greenF(), c.blueF(), Quantity_TOC_sRGB));
    ++coloredFaces_;
    if (!changed.contains(shape)) changed.push_back(shape);
  }
  for (const auto& shape : changed) ctx_->Redisplay(shape, false);
  view_->Invalidate();
}

int Viewer::shownObjects() const {
  if (ctx_.IsNull()) return 0;
  AIS_ListOfInteractive all;
  ctx_->DisplayedObjects(all);
  int n = 0;
  for (const auto& o : all) {
    bool basePlane = false;  // Origin and the XY/XZ/YZ planes are helpers, not the model's shapes
    for (const auto& b : basePlaneObjs_) basePlane = basePlane || b == o;
    if (!basePlane && Handle(AIS_Shape)::DownCast(o)) ++n;
  }
  return n;
}

void Viewer::resetForNewModel() {
  if (!ctx_.IsNull() && !ghost_.IsNull()) { ctx_->Remove(ghost_, false); ghost_.Nullify(); }
  draftOn_ = false;
  featureColors_.clear();
  partColors_.clear();
  setExplode({});
  firstFit_ = true;
}

void Viewer::setDraftAnalysis(bool on, const P3& pull, double minDeg) {
  const bool was = draftOn_;
  draftOn_ = on;
  const gp_Vec v(pull[0], pull[1], pull[2]);
  if (v.Magnitude() > 1e-9) draftPull_ = gp_Dir(v);
  draftMin_ = minDeg;
  draftCounts_ = {};
  if (on || was) restyle();
  ctx_->UpdateCurrentViewer();
  update();
}

void Viewer::applyDraftAnalysis() {
  if (!draftOn_ || ctx_.IsNull() || !hasBodyPresentation() || !result_) return;
  draftCounts_ = {};
  const Quantity_Color pos(0.30, 0.72, 0.40, Quantity_TOC_sRGB), neg(0.88, 0.28, 0.25, Quantity_TOC_sRGB), need(0.98, 0.82, 0.25, Quantity_TOC_sRGB);
  QList<Handle(AIS_ColoredShape)> changed;
  const double sinMin = std::sin(draftMin_ * M_PI / 180);
  for (int i = 0; i < faceMap_.Extent(); ++i) {
    const QString owner = i < int(result_->faceOwner.size()) ? QString::fromStdString(result_->faceOwner[i]) : QString();
    const QString part = partMap_.value(owner);
    if (lightMeshes_.contains(part)) continue;
    Handle(AIS_ColoredShape) shape = partShapes_.isEmpty() ? shape_ : partPresentation(part);
    if (shape.IsNull()) continue;
    try {
      const TopoDS_Face f = TopoDS::Face(faceMap_(i + 1));
      double u0, u1, v0, v1;
      BRepTools::UVBounds(f, u0, u1, v0, v1);
      BRepAdaptor_Surface ad(f);
      BRepLProp_SLProps props(ad, (u0 + u1) / 2, (v0 + v1) / 2, 1, 1e-7);
      if (!props.IsNormalDefined()) continue;
      gp_Dir n = props.Normal();
      if (f.Orientation() == TopAbs_REVERSED) n.Reverse();
      n.Transform(shape->LocalTransformation());
      const double s = n.Dot(draftPull_);  // sin of the draft angle
      const int k = std::abs(s) < sinMin - 1e-9 ? 2 : s > 0 ? 0 : 1;
      ++draftCounts_[k];
      shape->SetCustomColor(f, k == 0 ? pos : k == 1 ? neg : need);
      if (!changed.contains(shape)) changed.push_back(shape);
    } catch (const Standard_Failure&) {
    }
  }
  for (const auto& shape : changed) ctx_->Redisplay(shape, false);
  view_->Invalidate();
}

void Viewer::applyPreview() {
  previewFaces_ = 0;
  if (previewId_.isEmpty() || ctx_.IsNull() || !hasBodyPresentation() || !result_) return;
  QList<Handle(AIS_ColoredShape)> changed;
  const std::string id = previewId_.toStdString();
  for (size_t i = 0; i < result_->faceOwner.size(); ++i) {
    if (result_->faceOwner[i] != id) continue;
    const QString part = partMap_.value(previewId_);
    if (lightMeshes_.contains(part)) continue;
    Handle(AIS_ColoredShape) shape = partPresentation(part);
    if (shape.IsNull()) continue;
    shape->SetCustomColor(faceMap_(int(i) + 1), kPreview);
    ++previewFaces_;
    if (!changed.contains(shape)) changed.push_back(shape);
  }
  for (const auto& shape : changed) ctx_->Redisplay(shape, false);
  if (!changed.isEmpty()) {
    view_->Invalidate();
    update();
  }
}

void Viewer::restyle() {
  if (!hasBodyPresentation()) return;
  struct AfterRestyle {
    Viewer* v;
    ~AfterRestyle() { v->applyAppearances(); v->applyPreview(); v->applyDraftAnalysis(); v->applyFaceColors(); }
  } after{this};
  keptPartsLast_ = reusedParts_.size();
  keptPartsTotal_ += reusedParts_.size();
  for (auto it = partShapes_.cbegin(); it != partShapes_.cend(); ++it) {
    if (reusedParts_.contains(it.key())) continue;  // kept from the last display: already styled
    it.value()->ClearCustomAspects();
    it.value()->Attributes()->SetFaceBoundaryDraw(edges_);
    it.value()->Attributes()->SetFaceBoundaryAspect(new Prs3d_LineAspect(dark_ ? Quantity_Color(0.05, 0.05, 0.06, Quantity_TOC_sRGB) : Quantity_Color(0.15, 0.15, 0.16, Quantity_TOC_sRGB), Aspect_TOL_SOLID, 1.0));
  }
  if (!partShapes_.isEmpty()) {
    restylePartStates(false);
    return;
  }
  for (const auto& shape : presentations()) {
    shape->ClearCustomAspects();
    shape->Attributes()->SetFaceBoundaryDraw(edges_);
    shape->Attributes()->SetFaceBoundaryAspect(new Prs3d_LineAspect(dark_ ? Quantity_Color(0.05, 0.05, 0.06, Quantity_TOC_sRGB) : Quantity_Color(0.15, 0.15, 0.16, Quantity_TOC_sRGB), Aspect_TOL_SOLID, 1.0));
  }
  restylePartStates(false);
}

void Viewer::restylePartStates(bool onlyChanged, const QSet<QString>& affectedParts) {
  if (!hasBodyPresentation() || !result_) return;
  if (onlyChanged && facePartStates_.size() != int(result_->faceOwner.size())) { restyle(); return; }
  QElapsedTimer timing;
  if (onlyChanged) timing.start();
  int considered = 0, changedFaces = 0;
  // Faces with the same imported look and part state share one drawer. A visibility action
  // leaves unchanged face aspects alone instead of rebuilding the whole map.
  const bool partStates = !hiddenParts_.isEmpty() || !transparentParts_.isEmpty();
  if (!onlyChanged) {
    hiddenFaces_.clear();
    hasComponents_ = false;
    facePartStates_.resize(int(result_->faceOwner.size()));
    facePartStates_.fill(0);
  }
  QSet<QString> parts = affectedParts;
  if (!onlyChanged || parts.isEmpty())
    for (auto it = partFaces_.cbegin(); it != partFaces_.cend(); ++it) parts.insert(it.key());
  QList<Handle(AIS_ColoredShape)> redraw;
  for (const QString& part : parts) {
    Handle(AIS_ColoredShape) shape = partPresentation(part);
    if (shape.IsNull()) continue;
    if (lightMeshes_.contains(part)) {
      const int state = !partStates ? 0 : hiddenParts_.contains(part) ? 1 : transparentParts_.contains(part) ? 2 : 0;
      for (int index : partFaces_.value(part)) {
        ++considered;
        const cad::FaceLook* look = size_t(index) < result_->faceLook.size() ? result_->faceLook[size_t(index)].get() : nullptr;
        if (!onlyChanged && look && !look->component.empty()) hasComponents_ = true;
        if (state == 1) hiddenFaces_.insert(index);
        else hiddenFaces_.remove(index);
        facePartStates_[index] = state;
      }
      applyLightState(part, state);
      continue;
    }
    // A part kept from the last display already has these aspects: only the index bookkeeping
    // (face numbers can shift when an earlier part changed) is redone, no restyle or redisplay.
    const bool kept = !onlyChanged && reusedParts_.contains(part);
    bool partChanged = !onlyChanged && !kept;
    std::map<std::pair<const cad::FaceLook*, int>, Handle(AIS_ColoredDrawer)> drawers;
    AIS_DataMapOfShapeDrawer& aspects = shape->ChangeCustomAspectsMap();
    for (int index : partFaces_.value(part)) {
      const size_t i = size_t(index);
      ++considered;
      const cad::FaceLook* look = i < result_->faceLook.size() ? result_->faceLook[i].get() : nullptr;
      if (!onlyChanged && look && !look->component.empty()) hasComponents_ = true;
      if (look && !look->colored) look = nullptr;
      int state = 0;
      if (partStates) state = hiddenParts_.contains(part) ? 1 : transparentParts_.contains(part) ? 2 : 0;
      if (onlyChanged && facePartStates_[index] == state) continue;
      if (kept) {
        if (state == 1) hiddenFaces_.insert(index);
        facePartStates_[index] = state;
        continue;
      }
      partChanged = true;
      ++changedFaces;
      if (state == 1) hiddenFaces_.insert(index);
      else hiddenFaces_.remove(index);
      const TopoDS_Shape& face = faceMap_(index + 1);
      if (onlyChanged) aspects.UnBind(face);
      facePartStates_[index] = state;
      if (!look && state == 0) continue;
      auto& d = drawers[{look, state}];
      if (d.IsNull()) {
        d = shape->CustomAspects(face);
        if (look) shape->SetCustomColor(face, Quantity_Color(look->r, look->g, look->b, Quantity_TOC_RGB));
        if (state == 1) d->SetHidden(true);
        if (state == 2) shape->SetCustomTransparency(face, 0.75);
      } else {
        aspects.Bind(face, d);
      }
    }
    if (partChanged) redraw.push_back(shape);
  }
  if (redraw.isEmpty()) return;
  const qint64 restyleMs = onlyChanged ? timing.elapsed() : 0;
  for (const auto& shape : redraw) {
    shape->SetTransparency(xray_ ? 0.65 : 0.0);  // after the custom aspects, so x-ray reaches them too
    ctx_->Redisplay(shape, false);
  }
  if (onlyChanged) {
    const qint64 totalMs = timing.elapsed();
    ++visibilityUpdates_;
    visibilityConsidered_ += considered;
    visibilityChanged_ += changedFaces;
    visibilityRestyleMs_ += restyleMs;
    visibilityRedisplayMs_ += totalMs - restyleMs;
    qInfo().noquote() << QString("[perf] visibility parts=%1 considered=%2 changed=%3 restyle_ms=%4 redisplay_ms=%5 total_ms=%6")
                             .arg(redraw.size()).arg(considered).arg(changedFaces).arg(restyleMs).arg(totalMs - restyleMs).arg(totalMs);
  }
  view_->Invalidate();
  update();
}

void Viewer::setView(const QString& name) {
  if (view_.IsNull()) return;
  if (sketchMode_) { fit(); return; }
  rememberView();
  if (name == "normal") {
    for (const Pick& p : picks_) {
      if (p.kind != "face" || p.index < 0) continue;
      BRepAdaptor_Surface s(TopoDS::Face(faceMap_(p.index + 1)));
      if (s.GetType() != GeomAbs_Plane) continue;
      gp_Dir n = s.Plane().Axis().Direction();
      if (faceMap_(p.index + 1).Orientation() == TopAbs_REVERSED) n.Reverse();
      view_->SetProj(n.X(), n.Y(), n.Z());
      fit();
      return;
    }
    return;
  }
  static const std::map<QString, V3d_TypeOfOrientation> views = {
    {"front", V3d_Yneg}, {"back", V3d_Ypos}, {"left", V3d_Xneg}, {"right", V3d_Xpos},
    {"top", V3d_Zpos}, {"bottom", V3d_Zneg}, {"iso", V3d_XposYnegZpos}};
  auto it = views.find(name);
  if (it == views.end()) return;
  view_->SetProj(it->second);
  fit();
}

void Viewer::fit() {
  if (view_.IsNull()) return;
  view_->FitAll(0.08, false);
  view_->Invalidate();
  update();
}

void Viewer::setPartDatums(const std::vector<cad::Frame>& frames) {
  init();
  for (const auto& o : partDatumObjs_) ctx_->Remove(o, false);
  partDatumObjs_.clear();
  const double len = 15;
  for (const cad::Frame& f : frames) {
    const gp_Pnt o(f.origin.x, f.origin.y, f.origin.z);
    const struct { cad::Vec3 d; Quantity_Color c; } axes[] = {
        {f.xdir, Quantity_Color(0.85, 0.25, 0.2, Quantity_TOC_RGB)},
        {f.ydir, Quantity_Color(0.2, 0.65, 0.3, Quantity_TOC_RGB)},
        {f.normal, Quantity_Color(0.25, 0.45, 0.9, Quantity_TOC_RGB)}};
    for (const auto& a : axes) {
      try {
        Handle(AIS_Shape) s = new AIS_Shape(BRepBuilderAPI_MakeEdge(o, gp_Pnt(o.X() + a.d.x * len, o.Y() + a.d.y * len, o.Z() + a.d.z * len)).Edge());
        s->SetColor(a.c);
        s->SetWidth(3);
        s->SetInfiniteState(true);  // a helper: Fit zooms to the model
        ctx_->Display(s, AIS_WireFrame, AIS_Shape::SelectionMode(TopAbs_EDGE), false);
        ctx_->Deactivate(s);
        partDatumObjs_.push_back(s);
      } catch (const Standard_Failure&) {
      }
    }
  }
  view_->Invalidate();
  update();
}

void Viewer::setRefGeometry(const std::vector<cad::Frame>& planes, const std::vector<std::pair<cad::Vec3, cad::Vec3>>& axes) {
  init();
  for (const auto& o : refObjs_) ctx_->Remove(o, false);
  refObjs_.clear();
  double size = 40;
  if (result_ && result_->body) {
    Bnd_Box box;
    BRepBndLib::Add(cad::occtShape(result_->body), box);
    if (!box.IsVoid()) size = std::max(20.0, 0.6 * std::sqrt(box.SquareExtent()));
  }
  auto show = [this](const TopoDS_Shape& shape, const Quantity_Color& color, double transparency) {
    Handle(AIS_Shape) s = new AIS_Shape(shape);
    s->SetColor(color);
    s->SetTransparency(transparency);
    s->SetWidth(1.5);
    ctx_->Display(s, AIS_Shaded, -1, false);
    ctx_->Deactivate(s);
    refObjs_.push_back(s);
  };
  for (const cad::Frame& f : planes) {
    try {
      const gp_Pln plane(gp_Ax3(gp_Pnt(f.origin.x, f.origin.y, f.origin.z), gp_Dir(f.normal.x, f.normal.y, f.normal.z),
                                gp_Dir(f.xdir.x, f.xdir.y, f.xdir.z)));
      show(TopoDS_Shape(BRepBuilderAPI_MakeFace(plane, -size / 2, size / 2, -size / 2, size / 2).Face()), Quantity_Color(0.32, 0.58, 0.9, Quantity_TOC_RGB), 0.82);
    } catch (const Standard_Failure&) {
    }
  }
  for (const auto& [p, d] : axes) {
    try {
      const gp_Pnt a(p.x - d.x * size / 2, p.y - d.y * size / 2, p.z - d.z * size / 2), b(p.x + d.x * size / 2, p.y + d.y * size / 2, p.z + d.z * size / 2);
      show(TopoDS_Shape(BRepBuilderAPI_MakeEdge(a, b).Edge()), Quantity_Color(0.25, 0.45, 0.85, Quantity_TOC_RGB), 0.0);
    } catch (const Standard_Failure&) {
    }
  }
  view_->Invalidate();
  update();
}

void Viewer::setBasePlaneVisible(const QString& plane, bool visible) {
  init();
  if (plane != "Origin" && plane != "XY" && plane != "XZ" && plane != "YZ") return;
  if (visible) visibleBasePlanes_.insert(plane);
  else visibleBasePlanes_.remove(plane);
  if (!basePlaneObjs_.contains(plane) && visible) {
    const double size = 40.0;
    auto make = [this, &plane](const TopoDS_Shape& shape, const Quantity_Color& color, double transparency) {
      Handle(AIS_Shape) obj = new AIS_Shape(shape);
      obj->SetColor(color);
      obj->SetTransparency(transparency);
      obj->SetWidth(1.5);
      obj->SetInfiniteState(true);  // a helper, like the view cube: Fit zooms to the model, not to the planes
      ctx_->Display(obj, AIS_Shaded, AIS_Shape::SelectionMode(TopAbs_FACE), false);
      ctx_->Deactivate(obj);
      basePlaneObjs_[plane] = obj;
    };
    try {
      if (plane == "Origin") {
      const gp_Pnt o(0, 0, 0);
      BRepBuilderAPI_MakeEdge ex(o, gp_Pnt(size * .08, 0, 0)), ey(o, gp_Pnt(0, size * .08, 0)), ez(o, gp_Pnt(0, 0, size * .08));
      BRep_Builder builder;
      TopoDS_Compound axes;
      builder.MakeCompound(axes);
      builder.Add(axes, ex.Edge()); builder.Add(axes, ey.Edge()); builder.Add(axes, ez.Edge());
        make(axes, Quantity_Color(0.85, 0.3, 0.25, Quantity_TOC_RGB), 0.0);
      } else {
      gp_Dir normal = plane == "XY" ? gp_Dir(0,0,1) : plane == "XZ" ? gp_Dir(0,1,0) : gp_Dir(1,0,0);
      gp_Dir xdir = plane == "YZ" ? gp_Dir(0,1,0) : gp_Dir(1,0,0);
      gp_Pln pl(gp_Ax3(gp_Pnt(0,0,0), normal, xdir));
        make(BRepBuilderAPI_MakeFace(pl, -size/2, size/2, -size/2, size/2).Face(), Quantity_Color(0.32,0.58,0.9,Quantity_TOC_RGB), .82);
      }
    } catch (const Standard_Failure&) {}
  }
  if (basePlaneObjs_.contains(plane)) {
    const Handle(AIS_InteractiveObject)& object = basePlaneObjs_[plane];
    if (visible) ctx_->Display(object, false);
    else ctx_->Erase(object, false);
    ctx_->Deactivate(object);
  }
  view_->Invalidate();
  update();
}

QString Viewer::basePlaneAt(const QPointF& p, bool preferPlane) {
  if (view_.IsNull() || sketchMode_) return {};
  const Graphic3d_Vec2i px = pos(p);
  double o[3], v[3], nx, ny, nz;
  view_->ConvertWithProj(px.x(), px.y(), o[0], o[1], o[2], v[0], v[1], v[2]);
  view_->Proj(nx, ny, nz);
  const gp_Vec toEye(nx, ny, nz);
  const double half = 20.0;  // the squares setBasePlaneVisible draws are 40 mm
  QString best;
  double bestDepth = -1e300;
  for (const QString& plane : {QString("XY"), QString("XZ"), QString("YZ")}) {
    if (!visibleBasePlanes_.contains(plane) || !basePlaneObjs_.contains(plane)) continue;
    const int axis = plane == "XY" ? 2 : plane == "XZ" ? 1 : 0;
    if (std::abs(v[axis]) < 1e-9) continue;  // seen edge-on
    const double t = -o[axis] / v[axis];
    const double c[3] = {o[0] + v[0] * t, o[1] + v[1] * t, o[2] + v[2] * t};
    bool inside = true;
    for (int k = 0; k < 3; ++k)
      if (k != axis && std::abs(c[k]) > half) inside = false;
    if (!inside) continue;
    const double depth = gp_Vec(c[0], c[1], c[2]).Dot(toEye);  // larger is nearer the eye
    if (depth > bestDepth) { bestDepth = depth; best = plane; }
  }
  if (best.isEmpty()) return {};
  Hit h;
  if (surfaceAt(p, h) && (!preferPlane || gp_Vec(h.point.XYZ()).Dot(toEye) > bestDepth + 1e-6)) return {};
  return best;
}

void Viewer::styleBasePlanes() {
  if (ctx_.IsNull()) return;
  for (auto it = basePlaneObjs_.begin(); it != basePlaneObjs_.end(); ++it) {
    if (it.key() == "Origin") continue;
    Handle(AIS_Shape) s = Handle(AIS_Shape)::DownCast(it.value());
    if (s.IsNull()) continue;
    const bool hot = it.key() == selectedBasePlane_ || it.key() == hoverBasePlane_;
    s->SetColor(hot ? Quantity_Color(0.98, 0.62, 0.18, Quantity_TOC_RGB) : Quantity_Color(0.32, 0.58, 0.9, Quantity_TOC_RGB));
    s->SetTransparency(hot ? 0.45 : planePicking_ ? 0.6 : 0.82);
    if (ctx_->IsDisplayed(s)) {
      ctx_->Redisplay(s, false);
      ctx_->Deactivate(s);
    }
  }
  if (!view_.IsNull()) view_->Invalidate();
  update();
}

void Viewer::clearSelectedBasePlane() {
  if (selectedBasePlane_.isEmpty()) return;
  selectedBasePlane_.clear();
  styleBasePlanes();
}

void Viewer::setPlanePicking(bool on, const QString& hintText) {
  planePicking_ = on;
  planePickHint_ = hintText;
  hoverBasePlane_.clear();
  if (on) {
    selectedBasePlane_.clear();
    if (!ctx_.IsNull()) ctx_->ClearSelected(false);
    picks_.clear();
  }
  styleBasePlanes();
  emit hintChanged(hint());
}

void Viewer::beginSketch(const cad::Frame& frame) {
  init();
  if (sketchMode_) {
    view_->SetProj(frame.normal.x, frame.normal.y, frame.normal.z);
    view_->SetUp(frame.ydir.x, frame.ydir.y, frame.ydir.z);
    view_->Invalidate();
    update();
    return;
  }
  cameraBeforeSketch_ = new Graphic3d_Camera(view_->Camera());
  sketchMode_ = true;
  Handle(Graphic3d_Camera) camera = new Graphic3d_Camera(view_->Camera());
  view_->SetCamera(camera);
  camera->SetProjectionType(Graphic3d_Camera::Projection_Orthographic);
  camera->SetCenter(gp_Pnt(frame.origin.x, frame.origin.y, frame.origin.z));
  view_->SetProj(frame.normal.x, frame.normal.y, frame.normal.z);
  view_->SetUp(frame.ydir.x, frame.ydir.y, frame.ydir.z);
  myMouseGestureMap.Clear();
  myMouseGestureMap.Bind(Aspect_VKeyMouse_MiddleButton, AIS_MouseGesture_Pan);
  myMouseGestureMap.Bind(Aspect_VKeyMouse_MiddleButton | Aspect_VKeyFlags_CTRL, AIS_MouseGesture_Pan);
  myMouseGestureMap.Bind(Aspect_VKeyMouse_MiddleButton | Aspect_VKeyFlags_SHIFT, AIS_MouseGesture_Zoom);
  myMouseGestureMap.Bind(Aspect_VKeyMouse_RightButton, AIS_MouseGesture_Pan);
  if (hasBodyPresentation()) fit();
  else {
    camera->SetScale(100);
    view_->Invalidate();
    update();
  }
  emit hintChanged(hint());
}

void Viewer::endSketch() {
  if (!sketchMode_) return;
  sketchMode_ = false;
  if (!view_.IsNull() && !cameraBeforeSketch_.IsNull()) view_->SetCamera(cameraBeforeSketch_);
  cameraBeforeSketch_.Nullify();
  myMouseGestureMap.Clear();
  myMouseGestureMap.Bind(Aspect_VKeyMouse_MiddleButton, AIS_MouseGesture_RotateOrbit);
  myMouseGestureMap.Bind(Aspect_VKeyMouse_MiddleButton | Aspect_VKeyFlags_CTRL, AIS_MouseGesture_Pan);
  myMouseGestureMap.Bind(Aspect_VKeyMouse_MiddleButton | Aspect_VKeyFlags_SHIFT, AIS_MouseGesture_Zoom);
  myMouseGestureMap.Bind(Aspect_VKeyMouse_RightButton, AIS_MouseGesture_Pan);
  if (!view_.IsNull()) { view_->Invalidate(); update(); }
  emit hintChanged(hint());
}

bool Viewer::sketchOrthographic() const {
  return sketchMode_ && !view_.IsNull() && view_->Camera()->IsOrthographic();
}

void Viewer::setXray(bool on) { xray_ = on; restyle(); }

// ── Assembly parts: hover, hide, see-through ──────────────────────────────────────

void Viewer::setPartMap(const QHash<QString, QString>& featureToPart) { partMap_ = featureToPart; }

QString Viewer::partOfFace(int face) const {
  if (!result_ || face < 0) return {};
  for (const auto& pr : result_->parts)
    if (face >= pr.faceStart && face < pr.faceStart + pr.faceCount) return QString::fromStdString(pr.id);
  return size_t(face) < result_->faceOwner.size() ? partMap_.value(QString::fromStdString(result_->faceOwner[size_t(face)])) : QString();
}

void Viewer::emitPartDrag(const QPointF& at, bool finished) {
  if (view_.IsNull()) return;
  const Graphic3d_Vec2i px = pos(at);
  double o[3], v[3];
  view_->ConvertWithProj(px.x(), px.y(), o[0], o[1], o[2], v[0], v[1], v[2]);
  emit partDragged(dragPart_, {dragGrab_.X(), dragGrab_.Y(), dragGrab_.Z()}, {o[0], o[1], o[2]}, {v[0], v[1], v[2]}, finished);
}

bool Viewer::simulatePartDrag(const QString& part, double dx, double dy, int steps, std::function<void()> afterMove) {
  if (!result_ || view_.IsNull()) return false;
  // A visible point of the part: scan the screen around the middle of its box.
  QPointF from(-1, -1);
  for (const auto& pr : result_->parts) {
    if (QString::fromStdString(pr.id) != part) continue;
    const QPointF c = toScreen({(pr.bounds[0].x + pr.bounds[1].x) / 2, (pr.bounds[0].y + pr.bounds[1].y) / 2, (pr.bounds[0].z + pr.bounds[1].z) / 2});
    for (int r = 0; r < 200 && from.x() < 0; r += 3)
      for (int a = 0; a < 16 && from.x() < 0; ++a) {
        const QPointF q = c + QPointF(r * std::cos(a * M_PI / 8), r * std::sin(a * M_PI / 8));
        if (dynamicView_) {
          // Deformed bodies replace the normal selectable CAD shapes.
          dragPart_.clear();
          if (grabPlate(q) && dragPart_ == part) from = q;
          dragPart_.clear();
        } else if (partOfFace(faceAt(q)) == part) from = q;
      }
  }
  if (from.x() < 0) return false;
  auto send = [&](QEvent::Type t, const QPointF& p, Qt::MouseButtons held) {
    QMouseEvent ev(t, p, mapToGlobal(p), Qt::LeftButton, held, Qt::NoModifier);
    if (t == QEvent::MouseButtonPress) mousePressEvent(&ev);
    else if (t == QEvent::MouseMove) mouseMoveEvent(&ev);
    else mouseReleaseEvent(&ev);
  };
  send(QEvent::MouseButtonPress, from, Qt::LeftButton);
  for (int i = 1; i <= steps; ++i) {
    send(QEvent::MouseMove, from + QPointF(dx, dy) * (double(i) / steps), Qt::LeftButton);
    if (afterMove) afterMove();
  }
  send(QEvent::MouseButtonRelease, from + QPointF(dx, dy), Qt::NoButton);
  return true;
}

QString Viewer::partAt(const QPointF& at) {
  int f = faceAt(at);
  if (f < 0) return {};
  return partMap_.value(QString::fromStdString(result_->faceOwner[size_t(f)]));
}

int Viewer::faceAt(const QPointF& at) {
  if (ctx_.IsNull() || view_.IsNull() || !result_) return -1;
  Graphic3d_Vec2i p = pos(at);
  ctx_->MoveTo(p.x(), p.y(), view_, false);
  if (!ctx_->HasDetected() || !ctx_->HasDetectedShape() || !isBodyPresentation(ctx_->DetectedInteractive())) return -1;
  const TopoDS_Shape& s = ctx_->DetectedShape();
  int f = -1;
  if (s.ShapeType() == TopAbs_FACE) f = faceMap_.FindIndex(s) - 1;
  else if (s.ShapeType() == TopAbs_EDGE) {
    int ei = edgeMap_.FindIndex(s);
    if (ei > 0 && !edgeMap_(ei).IsEmpty()) f = faceMap_.FindIndex(edgeMap_(ei).First()) - 1;
  }
  if (f < 0 || size_t(f) >= result_->faceOwner.size()) return -1;
  return f;
}

void Viewer::setPartHidden(const QString& id, bool on) {
  if (hiddenParts_.contains(id) == on) return;
  if (on) { hiddenParts_.insert(id); transparentParts_.remove(id); }
  else hiddenParts_.remove(id);
  if (on && !ctx_.IsNull()) {
    QElapsedTimer timing;
    timing.start();
    ctx_->ClearSelected(false);  // nothing hidden stays selected
    visibilityClearSelectionMs_ += timing.elapsed();
  }
  restylePartStates(true, {id});
}

void Viewer::setPartTransparent(const QString& id, bool on) {
  if (transparentParts_.contains(id) == on) return;
  if (on) { transparentParts_.insert(id); hiddenParts_.remove(id); }
  else transparentParts_.remove(id);
  restylePartStates(true, {id});
}

void Viewer::setExplode(const QHash<QString, cad::Vec3>& offsets) {
  QSet<QString> touched;
  for (auto it = explode_.cbegin(); it != explode_.cend(); ++it) touched.insert(it.key());
  explode_ = offsets;
  for (auto it = explode_.cbegin(); it != explode_.cend(); ++it) touched.insert(it.key());
  if (ctx_.IsNull()) return;
  for (const QString& id : touched) locatePart(id);
  ctx_->UpdateCurrentViewer();
  view_->Invalidate();
  update();
}

void Viewer::locatePart(const QString& id) {
  const cad::Vec3 v = explode_.value(id);
  gp_Trsf t;
  t.SetTranslation(gp_Vec(v.x, v.y, v.z));
  if (motion_.contains(id)) t = t * motion_[id];
  if (id == "#body" && partShapes_.isEmpty() && !shape_.IsNull()) ctx_->SetLocation(shape_, TopLoc_Location(t));  // a single-part model
  if (partShapes_.contains(id)) ctx_->SetLocation(partShapes_[id], TopLoc_Location(t));
  if (lightMeshes_.contains(id)) ctx_->SetLocation(lightMeshes_[id], TopLoc_Location(t));
}

void Viewer::applyExplode() {
  if (clearMotionOnResult_) {
    clearMotionOnResult_ = false;
    QSet<QString> was;
    for (auto it = motion_.cbegin(); it != motion_.cend(); ++it) was.insert(it.key());
    motion_.clear();
    for (const QString& id : was) locatePart(id);
  }
  for (auto it = explode_.cbegin(); it != explode_.cend(); ++it) locatePart(it.key());
  for (auto it = motion_.cbegin(); it != motion_.cend(); ++it) locatePart(it.key());
  if (!triadPart_.isEmpty()) drawTriad();
}

void Viewer::setPartMotions(const QHash<QString, gp_Trsf>& transforms) {
  if (transforms.isEmpty()) return;
  // Install the whole pose before scheduling a paint. UpdateCurrentViewer here
  // would synchronously draw the assembly once for every individual part.
  for (auto it = transforms.cbegin(); it != transforms.cend(); ++it) {
    motion_[it.key()] = it.value();
    if (!ctx_.IsNull()) locatePart(it.key());
  }
  if (ctx_.IsNull()) return;
  view_->Invalidate();
  update();
}

void Viewer::clearPartMotion(bool onNextResult) {
  if (onNextResult) { clearMotionOnResult_ = true; return; }
  QSet<QString> was;
  for (auto it = motion_.cbegin(); it != motion_.cend(); ++it) was.insert(it.key());
  motion_.clear();
  if (ctx_.IsNull()) return;
  for (const QString& id : was) locatePart(id);
  ctx_->UpdateCurrentViewer();
  view_->Invalidate();
  update();
}

void Viewer::setTriad(const QString& part, const P3& center, double size) {
  triadPart_ = part;
  triadCenter_ = center;
  triadSize_ = size;
  drawTriad();
}

void Viewer::clearTriad() {
  triadPart_.clear();
  triadAxis_ = -1;
  drawTriad();
}

QPointF Viewer::triadTip(int axis) const {
  P3 t = triadCenter_;
  t[size_t(axis)] += triadSize_;
  return toScreen(t);
}

// The arrow under p: anywhere along its outer two thirds (shaft or cone), the nearest one.
int Viewer::triadAxisAt(const QPointF& p) const {
  if (triadPart_.isEmpty()) return -1;
  const QPointF c = toScreen(triadCenter_);
  int best = -1;
  double bestD = 16;
  for (int i = 0; i < 3; ++i) {
    const QPointF t = triadTip(i), a = c + (t - c) / 3.0, d = t - a;
    const double l2 = d.x() * d.x() + d.y() * d.y();
    const double s = l2 < 1e-9 ? 1 : std::clamp(((p - a).x() * d.x() + (p - a).y() * d.y()) / l2, 0.0, 1.0);
    const double dist = QLineF(a + d * s, p).length();
    if (dist < bestD) { bestD = dist; best = i; }
  }
  return best;
}

void Viewer::drawTriad(const gp_Trsf& moved) {
  if (ctx_.IsNull()) return;
  for (const auto& o : triadObjs_) ctx_->Remove(o, false);
  triadObjs_.clear();
  if (!triadPart_.isEmpty() && triadSize_ > 0) {
    const gp_Pnt c = gp_Pnt(triadCenter_[0], triadCenter_[1], triadCenter_[2]).Transformed(moved);
    const Quantity_Color colors[3] = {Quantity_Color(0.85, 0.2, 0.2, Quantity_TOC_sRGB), Quantity_Color(0.2, 0.7, 0.3, Quantity_TOC_sRGB),
                                      Quantity_Color(0.2, 0.4, 0.9, Quantity_TOC_sRGB)};
    const double cone = triadSize_ * 0.18;
    for (int i = 0; i < 3; ++i) {
      gp_Dir d(i == 0, i == 1, i == 2);
      d.Transform(moved);
      const gp_Pnt tip = c.Translated(gp_Vec(d) * triadSize_);
      for (const TopoDS_Shape& shape : {TopoDS_Shape(BRepBuilderAPI_MakeEdge(c, tip).Edge()),
                                        BRepPrimAPI_MakeCone(gp_Ax2(tip.Translated(gp_Vec(d) * -cone), d), cone * 0.4, 0, cone).Shape()}) {
        Handle(AIS_Shape) s = new AIS_Shape(shape);
        s->SetColor(colors[i]);
        s->SetWidth(3);
        ctx_->Display(s, AIS_Shaded, -1, false);
        ctx_->SetZLayer(s, Graphic3d_ZLayerId_Topmost);
        ctx_->Deactivate(s);
        triadObjs_.push_back(s);
      }
    }
  }
  if (!view_.IsNull()) view_->Invalidate();
  update();
}

void Viewer::simulateTriadDrag(int axis, double frac, bool rotate) {
  const QPointF c = toScreen(triadCenter_), tip = triadTip(axis), to = tip + (tip - c) * frac;
  const Qt::KeyboardModifiers mods = rotate ? Qt::ControlModifier : Qt::NoModifier;
  QMouseEvent press(QEvent::MouseButtonPress, tip, mapToGlobal(tip), Qt::LeftButton, Qt::LeftButton, mods);
  mousePressEvent(&press);
  QMouseEvent move(QEvent::MouseMove, to, mapToGlobal(to), Qt::NoButton, Qt::LeftButton, mods);
  mouseMoveEvent(&move);
  QMouseEvent release(QEvent::MouseButtonRelease, to, mapToGlobal(to), Qt::LeftButton, Qt::NoButton, mods);
  mouseReleaseEvent(&release);
}

void Viewer::dragTriad(int axis, const QPointF& from, const QPointF& to, bool rotate, bool finished) {
  if (triadPart_.isEmpty() || axis < 0 || axis > 2) return;
  const QPointF c = toScreen(triadCenter_), tip = triadTip(axis);
  gp_Dir d(axis == 0, axis == 1, axis == 2);
  double amount = 0;
  gp_Trsf t;
  if (rotate) {  // the angle swept around the triad's center on screen, signed by the axis' facing
    const double a0 = std::atan2(from.y() - c.y(), from.x() - c.x()), a1 = std::atan2(to.y() - c.y(), to.x() - c.x());
    double da = (a1 - a0) * 180 / M_PI;
    while (da > 180) da -= 360;
    while (da < -180) da += 360;
    double px = 0, py = 0, pz = 1;
    if (!view_.IsNull()) view_->Proj(px, py, pz);
    const double facing = gp_Vec(px, py, pz).Dot(gp_Vec(d)) >= 0 ? 1 : -1;
    amount = std::round(-da * facing);
    t.SetRotation(gp_Ax1(gp_Pnt(triadCenter_[0], triadCenter_[1], triadCenter_[2]), d), amount * M_PI / 180);
  } else {
    const QPointF v = tip - c, m = to - from;
    const double l2 = v.x() * v.x() + v.y() * v.y();
    amount = l2 < 1e-6 ? 0 : std::round((m.x() * v.x() + m.y() * v.y()) / l2 * triadSize_ * 10) / 10;
    t.SetTranslation(gp_Vec(d) * amount);
  }
  if (finished) {
    triadAxis_ = -1;
    clearPartMotion(true);  // the new placement's build replaces the preview
    emit hintChanged(hint());
  } else {
    setPartMotion(triadPart_, t);
    drawTriad(t);
    emit hintChanged(rotate ? QString("Turn %1°: release to apply").arg(amount) : QString("Move %1 mm: release to apply").arg(amount));
  }
  emit triadMoved(triadPart_, axis, amount, rotate, finished);
}

void Viewer::showAllParts() {
  restorePartStates({}, {});
}

void Viewer::restorePartStates(const QSet<QString>& hidden, const QSet<QString>& transparent) {
  const auto newlyHidden = hidden - hiddenParts_;
  const auto affected = newlyHidden | (hiddenParts_ - hidden) |
                        (transparent - transparentParts_) | (transparentParts_ - transparent);
  if (affected.isEmpty()) return;
  if (!newlyHidden.isEmpty() && !ctx_.IsNull()) ctx_->ClearSelected(false);
  hiddenParts_ = hidden;
  transparentParts_ = transparent;
  restylePartStates(true, affected);
}

cad::json Viewer::visibilityStats() const {
  return {{"updates", visibilityUpdates_}, {"considered", visibilityConsidered_},
          {"changed", visibilityChanged_}, {"restyleMs", visibilityRestyleMs_},
          {"redisplayMs", visibilityRedisplayMs_}, {"clearSelectionMs", visibilityClearSelectionMs_}};
}

void Viewer::setEdges(bool on) { edges_ = on; restyle(); }

void Viewer::setPickMode(const QString& kind) {
  pickMode_ = kind;
  // Picking edges for a fillet / chamfer: edges are one pixel wide, so take them within a few
  // pixels (scaled for high DPI). Elsewhere the default, so a click near an edge still gets the face.
  if (!ctx_.IsNull()) ctx_->SetPixelTolerance(kind == "edge" ? int(std::lround(5 * devicePixelRatioF())) : 2);
  if (ctx_.IsNull() || !hasBodyPresentation()) return;
  ctx_->ClearSelected(false);
  for (const auto& shape : presentations()) {
    if (kind == "face") ctx_->Deactivate(shape, AIS_Shape::SelectionMode(TopAbs_EDGE));
    else ctx_->Activate(shape, AIS_Shape::SelectionMode(TopAbs_EDGE));
    if (kind == "edge") ctx_->Deactivate(shape, AIS_Shape::SelectionMode(TopAbs_FACE));
    else ctx_->Activate(shape, AIS_Shape::SelectionMode(TopAbs_FACE));
  }
  ctx_->UpdateCurrentViewer();
  emit hintChanged(hint());
  update();
}

void Viewer::setSection(bool on) {
  section_ = on;
  if (view_.IsNull()) return;
  if (!clip_.IsNull()) { view_->RemoveClipPlane(clip_); clip_.Nullify(); }
  if (on && result_ && result_->body) {
    // The reference plane through the middle (or the face), then offset and turned about it.
    const auto& b = result_->bbox;
    gp_Pnt c((b[0].x + b[1].x) / 2, (b[0].y + b[1].y) / 2, (b[0].z + b[1].z) / 2);
    const SectionSpec& s = sectionSpec_;
    gp_Pnt o = c;
    gp_Dir n(0, 1, 0), x(1, 0, 0);  // front: keep the back half, looking from the front
    if (s.reference == "top") { n = gp_Dir(0, 0, 1); x = gp_Dir(1, 0, 0); }
    else if (s.reference == "right") { n = gp_Dir(1, 0, 0); x = gp_Dir(0, 1, 0); }
    else if (s.reference == "face") {
      gp_Pnt fo;
      if (planarFace(s.face, fo, n, x)) {
        n.Reverse();  // into the part: a positive offset cuts deeper
        o = c.Translated(gp_Vec(n) * gp_Vec(c, fo).Dot(gp_Vec(n)));  // the face's plane, across from the middle
      }
    }
    const gp_Dir y = n.Crossed(x);
    gp_Trsf turnX, turnY;
    turnX.SetRotation(gp_Ax1(o, x), s.rotX * M_PI / 180);
    turnY.SetRotation(gp_Ax1(o, y), s.rotY * M_PI / 180);
    gp_Dir cut = n.Transformed(turnY * turnX);
    o.Translate(gp_Vec(cut) * s.offset);
    if (s.flip) cut.Reverse();
    clip_ = new Graphic3d_ClipPlane(gp_Pln(o, cut));
    clip_->SetCapping(true);
    clip_->SetCappingColor(kHighlight);
    clip_->SetUseObjectMaterial(false);
    view_->AddClipPlane(clip_);
  }
  view_->Invalidate();
  update();
}

bool Viewer::setSectionPlane(const QString& reference, int face, double offset, double rotX, double rotY, bool flip) {
  gp_Pnt o;
  gp_Dir n, x;
  if (reference == "face" && !planarFace(face, o, n, x)) return false;
  sectionSpec_ = {reference, face, offset, rotX, rotY, flip};
  if (section_) setSection(true);
  return true;
}

std::array<double, 6> Viewer::sectionPlane() const {
  if (clip_.IsNull()) return {};
  const gp_Pln p = clip_->ToPlane();
  const gp_Pnt o = p.Location();
  const gp_Dir n = p.Axis().Direction();
  return {o.X(), o.Y(), o.Z(), n.X(), n.Y(), n.Z()};
}

bool Viewer::planarFace(int face, gp_Pnt& origin, gp_Dir& normal, gp_Dir& xdir) const {
  if (face < 0 || face >= faceMap_.Extent()) return false;
  try {
    BRepAdaptor_Surface ad(TopoDS::Face(faceMap_(face + 1)));
    if (ad.GetType() != GeomAbs_Plane) return false;
    gp_Trsf t;
    const QString owner = result_ && size_t(face) < result_->faceOwner.size() ? QString::fromStdString(result_->faceOwner[size_t(face)]) : QString();
    Handle(AIS_ColoredShape) s = partShapes_.isEmpty() ? shape_ : partPresentation(partMap_.value(owner));
    if (!s.IsNull()) t = s->LocalTransformation();
    const gp_Ax3 ax = ad.Plane().Position();
    origin = ax.Location().Transformed(t);
    normal = ax.Direction().Transformed(t);
    xdir = ax.XDirection().Transformed(t);
    if (faceMap_(face + 1).Orientation() == TopAbs_REVERSED) normal.Reverse();  // outward
    return true;
  } catch (const Standard_Failure&) {
    return false;
  }
}

void Viewer::clearPicks() {
  clearSelectedBasePlane();
  if (!ctx_.IsNull()) ctx_->ClearSelected(false);
  picks_.clear();
  emit picked(picks_);
  update();
}

void Viewer::OnSelectionChanged(const Handle(AIS_InteractiveContext)& ctx, const Handle(V3d_View)&) {
  picks_.clear();
  for (ctx->InitSelected(); ctx->MoreSelected(); ctx->NextSelected()) {
    if (!ctx->HasSelectedShape()) continue;
    const TopoDS_Shape& s = ctx->SelectedShape();
    Pick p;
    QString meshId;
    for (auto it = meshes_.begin(); it != meshes_.end(); ++it) if (it.value() == ctx->SelectedInteractive()) meshId = it.key();
    if (!meshId.isEmpty()) {
      picks_.push_back({"mesh", -1, meshId});
      continue;
    }
    if (s.ShapeType() == TopAbs_FACE) {
      p.kind = "face";
      p.index = faceMap_.FindIndex(s) - 1;
      if (result_ && p.index >= 0 && size_t(p.index) < result_->faceOwner.size()) p.feature = QString::fromStdString(result_->faceOwner[p.index]);
    } else if (s.ShapeType() == TopAbs_EDGE) {
      p.kind = "edge";
      p.index = edgeMap_.FindIndex(s) - 1;
      if (p.index >= 0 && !edgeMap_(p.index + 1).IsEmpty()) {
        int f = faceMap_.FindIndex(edgeMap_(p.index + 1).First()) - 1;
        if (result_ && f >= 0 && size_t(f) < result_->faceOwner.size()) p.feature = QString::fromStdString(result_->faceOwner[f]);
      }
    } else {
      continue;
    }
    if (p.index >= 0) picks_.push_back(p);
  }
  emit picked(picks_);
}

void Viewer::highlightFeatures(const QStringList& ids) {
  QList<int> faces;
  QSet<QString> selected;
  for (const QString& id : ids) selected.insert(id);
  if (result_) {
    for (size_t i = 0; i < result_->faceOwner.size(); ++i) {
      if (selected.contains(QString::fromStdString(result_->faceOwner[i]))) faces.push_back(int(i));
    }
  }
  highlightFaces(faces);
}

int Viewer::selectedFaceCount() const {
  if (ctx_.IsNull()) return 0;
  int n = 0;
  for (ctx_->InitSelected(); ctx_->MoreSelected(); ctx_->NextSelected())
    if (ctx_->HasSelectedShape() && ctx_->SelectedShape().ShapeType() == TopAbs_FACE) ++n;
  return n;
}

void Viewer::highlightFaces(const QList<int>& faces, const QList<int>& edges) {
  if (ctx_.IsNull() || !hasBodyPresentation()) return;
  QSet<int> selectedFaces, selectedEdges;
  for (int face : faces) selectedFaces.insert(face);
  for (int edge : edges) selectedEdges.insert(edge);
  ctx_->ClearSelected(false);
  AIS_NListOfEntityOwner owners;
  ctx_->MainSelector()->ActiveOwners(owners);
  for (const Handle(SelectMgr_EntityOwner)& owner : owners) {
    Handle(StdSelect_BRepOwner) bo = Handle(StdSelect_BRepOwner)::DownCast(owner);
    if (bo.IsNull() || !bo->HasShape() || !isBodyPresentation(bo->Selectable())) continue;
    const TopoDS_Shape& s = bo->Shape();
    int fi = s.ShapeType() == TopAbs_FACE ? faceMap_.FindIndex(s) - 1 : -1;
    int ei = s.ShapeType() == TopAbs_EDGE ? edgeMap_.FindIndex(s) - 1 : -1;
    if ((fi >= 0 && selectedFaces.contains(fi)) || (ei >= 0 && selectedEdges.contains(ei))) ctx_->AddOrRemoveSelected(bo, false);
  }
  ctx_->UpdateCurrentViewer();
  update();
}

void Viewer::flashChanges(const QStringList& added, const QStringList& modified, BuildPtr removedFrom) {
  if (ctx_.IsNull() || !hasBodyPresentation() || !result_) return;
  QList<Handle(AIS_ColoredShape)> changed;
  for (size_t i = 0; i < result_->faceOwner.size(); ++i) {
    QString owner = QString::fromStdString(result_->faceOwner[i]);
    if (!added.contains(owner) && !modified.contains(owner)) continue;
    if (lightMeshes_.contains(partMap_.value(owner))) continue;  // boards are not edited
    Handle(AIS_ColoredShape) shape = partPresentation(partMap_.value(owner));
    if (shape.IsNull()) continue;
    shape->SetCustomColor(faceMap_(int(i) + 1), added.contains(owner) ? kAdded : kModified);
    if (!changed.contains(shape)) changed.push_back(shape);
  }
  for (const auto& shape : changed) ctx_->Redisplay(shape, false);
  if (removedFrom && removedFrom->body) {
    ghost_ = new AIS_Shape(cad::occtShape(removedFrom->body));
    ghost_->SetColor(kRemoved);
    ghost_->SetTransparency(0.8);
    ctx_->Display(ghost_, AIS_Shaded, -1, false);
    ctx_->Deactivate(ghost_);
  }
  view_->Invalidate();
  update();
  flashTimer_.start(1800);
}

QImage Viewer::grabView(int width, int height) {
  if (view_.IsNull()) return {};
  Image_PixMap pix;
  if (!view_->ToPixMap(pix, width, height)) return {};
  QImage img(int(pix.Width()), int(pix.Height()), QImage::Format_RGB888);
  const bool bgr = pix.Format() == Image_Format_BGR || pix.Format() == Image_Format_BGRA || pix.Format() == Image_Format_BGR32;
  const int bpp = int(pix.SizePixelBytes());
  for (int y = 0; y < img.height(); ++y) {
    const int srcRow = pix.IsTopDown() ? y : img.height() - 1 - y;
    const uchar* src = pix.Data() + size_t(srcRow) * pix.SizeRowBytes();
    uchar* dst = img.scanLine(y);
    for (int x = 0; x < img.width(); ++x) {
      const uchar* p = src + x * bpp;
      dst[x * 3 + 0] = bgr ? p[2] : p[0];
      dst[x * 3 + 1] = p[1];
      dst[x * 3 + 2] = bgr ? p[0] : p[2];
    }
  }
  QPainter painter(&img);
  for (SketchEditor* editor : window()->findChildren<SketchEditor*>()) {
    if (!editor->isVisible()) continue;
    editor->render(painter, img.size());
  }
  return img;
}
