// The 3D view: OpenCascade's own viewer (AIS/V3d) inside a native Qt widget.
// Mouse like SolidWorks and the web app: middle-drag rotates about the point under the
// cursor, Ctrl+middle or right-drag pans, the wheel zooms at the cursor, left-click picks.
#pragma once

#include <QWidget>
#include <QImage>
#include <QTimer>

#include <AIS_ColoredShape.hxx>
#include <AIS_InteractiveContext.hxx>
#include <AIS_ViewController.hxx>
#include <Graphic3d_ClipPlane.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <V3d_View.hxx>

#include "appmodel.h"

struct Pick {
  QString kind;     // "face" | "edge"
  int index = -1;   // engine face/edge index
  QString feature;  // owning feature (faces; for edges the first owning face's feature)
};

class Viewer : public QWidget, public AIS_ViewController {
  Q_OBJECT
public:
  explicit Viewer(QWidget* parent = nullptr);
  ~Viewer() override;

  void showResult(BuildPtr result);
  void setView(const QString& name);  // front back left right top bottom iso normal
  void fit();
  void setXray(bool on);
  void setSection(bool on);
  void setEdges(bool on);
  bool xray() const { return xray_; }
  bool section() const { return section_; }
  QList<Pick> picks() const { return picks_; }
  void clearPicks();
  // Highlight every face owned by these features (tree selection, AI change cards).
  void highlightFeatures(const QStringList& ids);
  void highlightFaces(const QList<int>& faces, const QList<int>& edges = {});
  // Briefly color faces: added (green) / modified (blue); `removedFrom` shows the old body in red.
  void flashChanges(const QStringList& added, const QStringList& modified, BuildPtr removedFrom);
  void setDark(bool dark);
  // Renders the 3D view offscreen (works even when the window is covered).
  QImage grabView(int width, int height);

  QPaintEngine* paintEngine() const override { return nullptr; }

signals:
  void picked(const QList<Pick>& picks);

protected:
  void paintEvent(QPaintEvent*) override;
  void resizeEvent(QResizeEvent*) override;
  void showEvent(QShowEvent*) override;
  void mousePressEvent(QMouseEvent*) override;
  void mouseReleaseEvent(QMouseEvent*) override;
  void mouseMoveEvent(QMouseEvent*) override;
  void wheelEvent(QWheelEvent*) override;
  void handleViewRedraw(const Handle(AIS_InteractiveContext)& ctx, const Handle(V3d_View)& view) override;
  void OnSelectionChanged(const Handle(AIS_InteractiveContext)& ctx, const Handle(V3d_View)& view) override;

private:
  void init();
  void restyle();
  Graphic3d_Vec2i pos(const QPointF& p) const;
  Aspect_VKeyFlags flags(Qt::KeyboardModifiers m) const;
  Aspect_VKeyMouse buttons(Qt::MouseButtons b) const;

  Handle(V3d_Viewer) viewer_;
  Handle(V3d_View) view_;
  Handle(AIS_InteractiveContext) ctx_;
  Handle(AIS_ColoredShape) shape_;
  Handle(AIS_Shape) ghost_;
  Handle(Graphic3d_ClipPlane) clip_;
  BuildPtr result_;
  TopTools_IndexedMapOfShape faceMap_;
  TopTools_IndexedDataMapOfShapeListOfShape edgeMap_;
  QList<Pick> picks_;
  QTimer flashTimer_;
  bool xray_ = false, section_ = false, edges_ = true, dark_ = false, firstFit_ = true;
};
