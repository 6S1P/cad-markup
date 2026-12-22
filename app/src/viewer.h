// The 3D view: OpenCascade's own viewer (AIS/V3d) inside a native Qt widget.
// Mouse like SolidWorks and the web app: middle-drag rotates about the point under the
// cursor, Ctrl+middle or right-drag pans, the wheel zooms at the cursor. The left button
// depends on the tool: select (pick faces / edges / marks) or a markup tool (pin, pen,
// arrow, measure, erase). Marks are drawn on top of the model with numbered badges.
#pragma once

#include <functional>

#include <QWidget>
#include <QImage>
#include <QColor>
#include <QHash>
#include <QMap>
#include <QSet>
#include <QTimer>

#include <AIS_ColoredShape.hxx>
#include <AIS_InteractiveContext.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>
#include <AIS_ViewController.hxx>
#include <Graphic3d_ClipPlane.hxx>
#include <Graphic3d_Camera.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <V3d_View.hxx>

#include "appmodel.h"
#include "markup.h"
namespace cad::fea { struct Section; struct Plane; struct Field; struct Stop; struct Replay; }

struct Pick {
  QString kind;     // "face" | "edge" | "mesh" | "body" (feature = the part id)
  int index = -1;   // engine face/edge index (-1 for a mesh)
  QString feature;  // owning feature (faces; for edges the first owning face's feature), or the mesh id
};

// A reference mesh (STL) shown next to the model, for markup only.
struct MeshRef {
  QString id, name, file;
};

class Viewer : public QWidget, public AIS_ViewController {
  Q_OBJECT
public:
  explicit Viewer(QWidget* parent = nullptr);
  ~Viewer() override;

  void showResult(BuildPtr result);
  void showPlate(const QString& id, const cad::fea::Plane& plane, const cad::fea::Section& section,
                 const cad::fea::Field& field, const std::vector<cad::fea::Stop>& stops,
                 const std::vector<int>& grips, int quantity, double scale);
  void focusPlate();
  void clearPlate();
  void showTransient(const cad::fea::Replay& replay, size_t sample, double scale);
  void clearTransient();
  // Shows these meshes (loaded once per file). Returns the files that could not be read.
  QStringList showMeshes(const QList<MeshRef>& meshes);
  void setView(const QString& name);  // front back left right top bottom iso normal
  void fit();
  // View history (SolidWorks Previous View, Ctrl+Shift+Z): the camera before each view change.
  void rememberView();
  bool previousView();
  bool nextView();
  int viewHistorySize() const { return int(viewBack_.size()); }
  std::array<double, 3> viewDirection() const;  // from the eye toward the model
  // Select Other (SolidWorks): everything under a point, front to back (faces and edges).
  QList<Pick> picksUnder(const QPointF& at);
  // Picks one of them (Ctrl: add to the selection).
  void selectOther(const QPointF& at, int index, bool add);
  bool viewCubeVisible() const { return !viewCube_.IsNull(); }
  void beginSketch(const cad::Frame& frame);
  void endSketch();
  bool sketchMode() const { return sketchMode_; }
  bool sketchOrthographic() const;
  bool hitsModel(const QPointF& p) { Hit h; return surfaceAt(p, h); }  // is the model (or a mesh) under this point?
  void setXray(bool on);
  void setSection(bool on);
  // Section View (SolidWorks): a reference plane ("front" / "top" / "right" through the model's
  // middle, or a flat face), then an offset along it and turns about its own X and Y; flip keeps
  // the other side. Returns false when "face" has no flat face to use.
  bool setSectionPlane(const QString& reference, int face, double offset, double rotX, double rotY, bool flip);
  std::array<double, 6> sectionPlane() const;
  // Draft analysis (SolidWorks): faces green with enough positive draft along the pull, red with
  // negative, yellow when steeper than minDeg (they need draft to come out of a mold).
  void setDraftAnalysis(bool on, const P3& pull = {0, 0, 1}, double minDeg = 1);
  bool draftAnalysis() const { return draftOn_; }
  // Mouse gestures (SolidWorks): Shift + right-drag a short way, then let go; the direction picks
  // a view. Returns the view for a drag of (dx, dy) pixels ("" = too short) and turns to it.
  QString gestureTo(double dx, double dy);
  // Another model is being opened: drop what belonged to the last one (removed-material ghost,
  // analysis colors, explode offsets).
  void resetForNewModel();
  int bodyObjects() const { return (shape_.IsNull() ? 0 : 1) + int(partShapes_.size()) + (ghost_.IsNull() ? 0 : 1); }
  int shownObjects() const;  // everything in the 3D view that holds model shapes (tests)
  // Appearances (SolidWorks): a color per feature or per part ("#rrggbb"); a feature's wins.
  void setAppearances(const QHash<QString, QColor>& features, const QHash<QString, QColor>& parts);
  // Textures (appearances): a pattern ("brushed", "wood", "carbon", "checker") per part, "" for a
  // single-part model. texturedParts() counts the presentations wearing one.
  void setTextures(const QHash<QString, QString>& partTextures);
  int texturedParts() const { return texturedParts_; }
  // Thickness / undercut analysis: faces (build face indices) in these colors; empty = off. A new
  // model build turns it off (its faces are not the same).
  void setFaceColors(const QHash<int, QColor>& colors);
  int faceColorCount() const { return int(faceColors_.size()); }
  // 3D sketch drawn by hand: in point mode a click gives the model point under it (or, off the
  // model, on the view plane through the last point) instead of selecting.
  void setPointPickMode(bool on);
  bool pointAtScreen(const QPointF& p, P3& out);
  void setPolylinePreview(const std::vector<P3>& points);
  // The model's 3D sketches, drawn as dark lines (they make no faces of their own).
  void setSketch3dLines(const std::vector<std::vector<P3>>& lines);
  int sketch3dLineCount() const { return int(sketch3dObjs_.size()); }
  int coloredFaces() const { return coloredFaces_; }
  std::array<int, 3> draftCounts() const { return draftCounts_; }  // positive, negative, needs draft  // origin, normal of the cut (tests)
  void setEdges(bool on);
  // "edge" / "face" restricts picking for Edit Feature; empty restores normal picking.
  void setPickMode(const QString& kind);
  bool xray() const { return xray_; }
  bool section() const { return section_; }
  QList<Pick> picks() const { return picks_; }
  void clearPicks();
  void setPicks(const QList<Pick>& picks) { picks_ = picks; }
  // Reference geometry shown with the model: planes as see-through squares, axes as lines.
  void setRefGeometry(const std::vector<cad::Frame>& planes, const std::vector<std::pair<cad::Vec3, cad::Vec3>>& axes);
  void setBasePlaneVisible(const QString& plane, bool visible);
  // The blue XY / XZ / YZ plane under p ("" = none). With preferPlane the nearer of plane and model
  // wins; else a plane only counts where the model is not under the cursor.
  QString basePlaneAt(const QPointF& p, bool preferPlane);
  // A click on a blue plane selects it (Sketch then sketches on it); "" = none selected.
  QString selectedBasePlane() const { return selectedBasePlane_; }
  void clearSelectedBasePlane();
  // Choosing where to sketch: the planes light up under the mouse and win over the model behind them.
  void setPlanePicking(bool on, const QString& hint = {});
  bool planePicking() const { return planePicking_; }
  int refGeometryCount() const { return int(refObjs_.size()); }
  // Each selected part's own datum (origin with its x, y, z axes) where the part sits; empty clears.
  void setPartDatums(const std::vector<cad::Frame>& frames);
  // While a feature is edited its faces are drawn yellow, as SolidWorks previews a feature.
  void setPreviewFeature(const QString& id);
  // While edges / faces are picked on the body before the feature, the feature's new faces from
  // the latest build (r) drawn yellow over it, so the result shows before OK. null = hide.
  void setPreviewOverlay(BuildPtr r, const QString& id);
  int previewOverlayFaces() const { return overlayFaces_; }
  // Extrude depth handle (SolidWorks): an arrow from base along dir, depth long. Dragging its
  // tip changes the depth; double-clicking it asks for a value. off = hide.
  void setDepthHandle(bool on, const P3& base = {}, const P3& dir = {}, double depth = 0);
  bool depthHandleShown() const { return handleOn_; }
  // As if the tip were dragged to screen point p: the depth it gives (for tests).
  double depthAtScreen(const QPointF& p) const;
  QPointF depthHandleTip() const;
  QPointF depthHandleBase() const { return toScreen(handleBase_); }
  double depthHandleDepth() const { return handleDepth_; }
  // What the arrow sets ("Depth", "Radius", "Distance", "Thickness", "Offset"): its hint and typed-value box.
  void setDepthHandleLabel(const QString& l) { handleLabel_ = l; }
  QString depthHandleLabel() const { return handleLabel_; }
  int previewFaceCount() const { return previewFaces_; }  // scripted selection (test runs)
  // The whole body (an assembly part, "" for a single-part model) as the selection.
  void selectBody(const QString& partId, const QStringList& featureIds);
  // Highlight every face owned by these features (tree selection, AI change cards).
  void highlightFeatures(const QStringList& ids);
  void highlightFaces(const QList<int>& faces, const QList<int>& edges = {});
  int selectedFaceCount() const;  // faces lit up (selected) in the view
  // Briefly color faces: added (green) / modified (blue); `removedFrom` shows the old body in red.
  void flashChanges(const QStringList& added, const QStringList& modified, BuildPtr removedFrom);
  void setDark(bool dark);
  // Assembly parts: which part each feature builds (set on every rebuild), the part under a
  // point, and hiding / see-through per part (view only, not saved).
  void setPartMap(const QHash<QString, QString>& featureToPart);
  QString partAt(const QPointF& p);
  // The face under a point (index into the build's faces), or -1. Also moves OCCT's hover highlight.
  int faceAt(const QPointF& p);
  // "U3 · ESP32-S3-MINI-1": the imported component under a point (empty if none).
  QString componentAt(const QPointF& p);
  void setPartHidden(const QString& id, bool on);
  void setPartTransparent(const QString& id, bool on);
  void showAllParts();
  void restorePartStates(const QSet<QString>& hidden, const QSet<QString>& transparent);
  // Exploded view: each part's drawing moved by its offset (display only; empty = collapse).
  void setExplode(const QHash<QString, cad::Vec3>& offsets);
  int explodedParts() const { return int(explode_.size()); }
  // A part moved / turned in the view only (a triad drag, a motion study), on top of its explode
  // offset. clearPartMotion(true) waits for the next model shown (so a part does not jump back
  // before its new placement is built).
  void setPartMotions(const QHash<QString, gp_Trsf>& transforms);
  void setPartMotion(const QString& id, const gp_Trsf& t) { setPartMotions({{id, t}}); }
  void clearPartMotion(bool onNextResult = false);
  // Triad (SolidWorks Move with Triad): three arrows (x red, y green, z blue) on a part. Dragging
  // an arrow tip moves the part along it; Ctrl + drag turns it about that axis. triadMoved says
  // how far (mm or degrees); the caller writes the placement when finished.
  // ("#body": the whole body of a single-part model.)
  void setTriad(const QString& part, const P3& center, double size);
  void clearTriad();
  QString triadPart() const { return triadPart_; }
  QPointF triadTip(int axis) const;
  // Test hook: presses on that arrow's tip, drags it frac of its on-screen length outward, releases.
  void simulateTriadDrag(int axis, double frac, bool rotate = false);
  // Test hook: presses on a visible point of the part, drags the mouse (dx, dy) px in steps, releases.
  bool simulatePartDrag(const QString& part, double dx, double dy, int steps = 8, std::function<void()> afterMove = {});
  // The part of an assembly whose face this is (by the build's face ranges, so copies count).
  QString partOfFace(int face) const;
  // The drag as if the tip of arrow `axis` (pressed at `from`) went to `to` (also for tests).
  void dragTriad(int axis, const QPointF& from, const QPointF& to, bool rotate, bool finished);
  const QSet<QString>& hiddenParts() const { return hiddenParts_; }
  const QSet<QString>& transparentParts() const { return transparentParts_; }
  // Renders the 3D view offscreen (works even when the window is covered).
  QImage grabView(int width, int height);

  // Markup.
  void setMarkup(Markup* markup);
  void setTool(const QString& tool);  // select | pin | pen | arrow | measure | erase
  QString tool() const { return tool_; }
  void pulseMark(int uid);            // briefly enlarges a mark's badge
  void zoomToMark(int uid);           // brings a mark into view (keeps the direction) and pulses it
  // Shows marks from a sent message again (lighter), until Esc or hideRecalled().
  void showRecalled(const QVector<Mark>& marks, int focus);
  void hideRecalled();
  int recalledCount() const { return int(recalled_.size()); }
  QPointF toScreenPublic(const P3& p) const { return toScreen(p); }
  // Test hook: the Measure tool clicked at the screen points of a and b.
  bool measureBetween(const P3& a, const P3& b);
  // Convert Entities (SolidWorks): the model edge, or every loop of the face, under viewer point
  // p, projected onto the sketch plane as sketch entities (lines, arcs, circles; other curves
  // as short lines). "what" says what was hit ("edge" / "face" / "").
  std::vector<cad::json> convertAt(const QPointF& p, const cad::Frame& frame, QString* what = nullptr);
  QPointF sketchPoint(const QPointF& p, const cad::Frame& frame) const;
  bool cancelDrafting();              // drops a mark being drawn; false if there was none
  QString hint() const;
  QString measureInfo() const { return measureInfo_; }
  bool hasGeometry() const;
  BuildPtr displayedResult() const { return result_; }
  quint64 displayCount() const { return displayCount_; }
  quint64 skippedDisplayCount() const { return skippedDisplayCount_; }
  // Part presentations kept (not rebuilt) by the last display, and in all displays so far.
  int keptPartsLast() const { return keptPartsLast_; }
  quint64 keptPartsTotal() const { return keptPartsTotal_; }
  cad::json visibilityStats() const;

  QPaintEngine* paintEngine() const override { return nullptr; }

signals:
  void escapedIdle();
  // The mouse rested on a face of this feature (hover tooltip), or it was double-clicked.
  void featureTipRequested(const QString& featureId, const QPoint& globalPos, bool pinned);  // Esc with nothing left to back out of in the view (exit isolate, analysis, ...)
  void picked(const QList<Pick>& picks);
  void bodyRequested(const QString& featureId, bool wholeBody);  // double-click a face; Alt selects its whole body
  void hoverPartChanged(const QString& partId);  // the part under the mouse ("" = none)
  void partMenuRequested(const QString& partId, const QPoint& globalPos);  // right-click without dragging
  void markClicked(int uid);
  void depthDragged(double depth, bool finished);
  void depthEditRequested();
  void triadMoved(const QString& part, int axis, double amount, bool rotate, bool finished);
  // Left-drag on a part of an assembly: the point grabbed (where the part is now) and the ray
  // from the eye through the mouse; the caller moves the parts as their mates allow.
  void partDragged(const QString& part, const P3& grab, const P3& rayPoint, const P3& rayDir, bool finished);
  void triadTypeRequested(const QString& part, int axis, bool rotate);  // a double-click on an arrow
  void pointTypeRequested();  // a right-click while picking points: type one
  void pointPicked(const P3& point);
  void basePlanePicked(const QString& plane);  // a click on a blue plane ("XY", "XZ", "YZ")
  void hintChanged(const QString& hint);
  void viewChanged();

protected:
  void paintEvent(QPaintEvent*) override;
  void resizeEvent(QResizeEvent*) override;
  void showEvent(QShowEvent*) override;
  void mousePressEvent(QMouseEvent*) override;
  void mouseReleaseEvent(QMouseEvent*) override;
  void mouseMoveEvent(QMouseEvent*) override;
  void mouseDoubleClickEvent(QMouseEvent*) override;
  void leaveEvent(QEvent*) override;
  void wheelEvent(QWheelEvent*) override;
  void keyPressEvent(QKeyEvent*) override;
  void handleViewRedraw(const Handle(AIS_InteractiveContext)& ctx, const Handle(V3d_View)& view) override;
  void OnSelectionChanged(const Handle(AIS_InteractiveContext)& ctx, const Handle(V3d_View)& view) override;

private:
  struct Hit {
    gp_Pnt point;
    gp_Dir normal;
    QString owner;
    int face = -1;
  };
  Hit measureFirst_;
  QString measureInfo_;  // face area / perimeter, then the last result's XYZ deltas and minimum distance
  QString faceInfo(const Hit& h) const;
  QString measureExtras(const Mark& m, const Hit& a, const Hit& b) const;
  // Turns a point-to-point measure into a face measure when the two faces allow it.
  void smartMeasure(Mark& m, const Hit& a, const Hit& b) const;
  void init();
  void restyle();
  void restylePartStates(bool onlyChanged, const QSet<QString>& affectedParts = {});
  bool hasBodyPresentation() const;
  bool isBodyPresentation(const Handle(SelectMgr_SelectableObject)& object) const;
  Handle(AIS_ColoredShape) partPresentation(const QString& part) const;
  QList<Handle(AIS_ColoredShape)> presentations() const;
  Graphic3d_Vec2i pos(const QPointF& p) const;
  Aspect_VKeyFlags flags(Qt::KeyboardModifiers m) const;
  Aspect_VKeyMouse buttons(Qt::MouseButtons b) const;
  bool surfaceAt(const QPointF& p, Hit& hit);
  gp_Pnt onViewPlane(const QPointF& p, const gp_Pnt& through) const;
  QPointF toScreen(const P3& p) const;
  int markAt(const QPointF& p, int* point = nullptr) const;  // uid of the mark under the cursor (0 = none); which point
  P3 anchorOf(const Mark& m) const;   // where its badge is
  void dragMark(const QPointF& p, bool done);
  void drawMark(const Mark& m, int number, bool draft, bool recalled);
  double modelSize() const;
  void drawMarks();
  void markupPress(QMouseEvent* e);
  void markupMove(QMouseEvent* e);
  void markupRelease(QMouseEvent* e);
  void cancelDraft();
  void redraw();
  void clickSelect(const QPointF& at, Qt::KeyboardModifiers mods);

  Handle(V3d_Viewer) viewer_;
  Handle(V3d_View) view_;
  Handle(Graphic3d_Camera) cameraBeforeSketch_;
  std::vector<Handle(Graphic3d_Camera)> viewBack_, viewForward_;
  qint64 lastWheelMs_ = 0;
  QHash<QString, cad::Vec3> explode_;
  QHash<QString, gp_Trsf> motion_;
  QHash<QString, QString> textures_;
  int texturedParts_ = 0;
  QHash<int, QColor> faceColors_;
  void applyFaceColors();
  bool pointMode_ = false;
  bool planePicking_ = false;
  QString planePickHint_, selectedBasePlane_, hoverBasePlane_;
  void styleBasePlanes();
  P3 lastPoint_{};
  bool hasLastPoint_ = false;
  std::vector<Handle(AIS_InteractiveObject)> polyObjs_, sketch3dObjs_;
  bool clearMotionOnResult_ = false;
  void applyExplode();
  void locatePart(const QString& id);
  QString triadPart_;
  P3 triadCenter_{};
  double triadSize_ = 0;
  int triadAxis_ = -1;
  bool triadRotate_ = false;
  QPointF triadFrom_;
  std::vector<Handle(AIS_InteractiveObject)> triadObjs_;
  void drawTriad(const gp_Trsf& moved = gp_Trsf());
  int triadAxisAt(const QPointF& p) const;
  Handle(AIS_InteractiveObject) viewCube_;
  bool clickViewCube(const QPointF& at);
  QList<Handle(SelectMgr_EntityOwner)> ownersUnder(const QPointF& at);
  Pick pickOf(const Handle(SelectMgr_EntityOwner)& owner) const;
  bool sketchMode_ = false;
  Handle(AIS_InteractiveContext) ctx_;
  Handle(AIS_ColoredShape) shape_;
  QHash<QString, Handle(AIS_ColoredShape)> partShapes_;
  // Lightweight parts (imported boards: only imports, many faces). Their exact shape is only
  // loaded for picking (never drawn); what is drawn is one colored triangle mesh.
  QHash<QString, Handle(AIS_InteractiveObject)> lightMeshes_;
  bool lightweight(const QString& part, int faceCount) const;
  Handle(AIS_InteractiveObject) buildLightMesh(const QVector<int>& faces) const;
  void applyLightState(const QString& part, int state);
  QSet<QString> reusedParts_;  // during showResult: parts whose presentation was kept
  int keptPartsLast_ = 0;
  quint64 keptPartsTotal_ = 0;
  QHash<QString, QString> displayedPartMap_;
  Handle(AIS_Shape) ghost_;
  Handle(Graphic3d_ClipPlane) clip_;
  struct SectionSpec {
    QString reference = "front";
    int face = -1;
    double offset = 0, rotX = 0, rotY = 0;
    bool flip = false;
  } sectionSpec_;
  bool planarFace(int face, gp_Pnt& origin, gp_Dir& normal, gp_Dir& xdir) const;  // as placed in the view
  BuildPtr result_;
  quint64 displayCount_ = 0, skippedDisplayCount_ = 0;
  TopTools_IndexedMapOfShape faceMap_;
  TopTools_IndexedDataMapOfShapeListOfShape edgeMap_;
  QList<Pick> picks_;
  QTimer flashTimer_;
  QTimer tipTimer_;
  bool gesture_ = false;  // Shift + right-drag: a mouse gesture
  QPointF gestureFrom_;     // hover dwell: then the feature under the mouse and its dimensions
  QPointF tipAt_;
  bool xray_ = false, section_ = false, edges_ = true, dark_ = false, firstFit_ = true;
  QString pickMode_;
  int drawnW_ = -1, drawnH_ = -1;  // window size the view last drew at (see paintEvent)

  // Reference meshes.
  QMap<QString, Handle(AIS_Shape)> meshes_;      // mesh id -> shown mesh
  QMap<QString, TopoDS_Shape> meshCache_;        // file -> loaded mesh
  QList<MeshRef> pendingMeshes_;                 // the latest list (shown once the view exists)

  // Markup.
  Markup* markup_ = nullptr;
  QString tool_ = "select";
  std::vector<Handle(AIS_InteractiveObject)> markObjs_;
  std::vector<Handle(AIS_InteractiveObject)> refObjs_;  // reference planes and axes
  std::vector<Handle(AIS_InteractiveObject)> partDatumObjs_;  // selected parts' own datums
  QMap<QString, Handle(AIS_InteractiveObject)> basePlaneObjs_;
  QSet<QString> visibleBasePlanes_{"Origin", "XY", "XZ", "YZ"};
  QString previewId_;
  Handle(AIS_InteractiveObject) overlay_;
  int overlayFaces_ = 0;
  bool handleOn_ = false, handleDrag_ = false;
  P3 handleBase_{}, handleDir_{};
  double handleDepth_ = 0;
  QString handleLabel_ = "Depth";
  std::vector<Handle(AIS_InteractiveObject)> handleObjs_;
  void drawDepthHandle();
  bool previewFrame(gp_Pnt& center, gp_Trsf& placed) const;  // middle of the yellow faces, as shown
  bool nearDepthHandle(const QPointF& p) const;
  int previewFaces_ = 0;
  void applyPreview();
  bool draftOn_ = false;
  gp_Dir draftPull_{0, 0, 1};
  double draftMin_ = 1;
  std::array<int, 3> draftCounts_{};
  void applyDraftAnalysis();
  QHash<QString, QColor> featureColors_, partColors_;  // appearances
  void applyAppearances();
  int coloredFaces_ = 0;
  Mark draft_;           // the mark being drawn (empty type = none)
  bool drafting_ = false;
  QPointF pressPos_;
  QPointF lastScreen_;
  int pulseUid_ = 0;
  int dragUid_ = 0, dragPoint_ = -1;  // the mark whose badge is being dragged; measure end being moved (-1 = all)
  bool dragged_ = false, overBadge_ = false;
  QPointF dragFrom_;
  QPointF leftFrom_;      // where the left button went down (select tool: a click selects)
  bool leftDown_ = false;
  QString dragPart_;          // left button down on this part: a drag may follow
  struct PlateView;
  std::shared_ptr<PlateView> plateView_;
  struct DynamicView;
  std::shared_ptr<DynamicView> dynamicView_;
  bool grabPlate(const QPointF& p);
  bool partDragging_ = false;
  gp_Pnt dragGrab_;
  void emitPartDrag(const QPointF& at, bool finished);
  QPointF rightFrom_;     // right button: a click (no drag) opens the part menu
  bool rightDown_ = false;
  QHash<QString, QString> partMap_;               // feature id -> part id
  QSet<QString> hiddenParts_, transparentParts_;
  QSet<int> hiddenFaces_;                         // faces of hidden parts (not pickable)
  QVector<int> facePartStates_;                   // last drawn state: visible, hidden, transparent
  QHash<QString, QVector<int>> partFaces_;         // global face indices for each assembly part
  quint64 visibilityUpdates_ = 0, visibilityConsidered_ = 0, visibilityChanged_ = 0;
  qint64 visibilityRestyleMs_ = 0, visibilityRedisplayMs_ = 0, visibilityClearSelectionMs_ = 0;
  QString hoverPart_;
  bool hasComponents_ = false;  // the build has imported components with names
  QString componentOf(int face) const;
  QString hoverComponent_;  // shown as a tooltip while the mouse is over an imported component
  QVector<Mark> recalled_;
  QTimer pulseTimer_;
};
