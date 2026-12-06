// A feature sketch drawn in its evaluated 2D plane. The transparent overlay keeps the
// OpenCascade model visible; dimensions and relation tools edit the ordinary feature JSON.
#pragma once

#include <QWidget>

#include "panels.h"
#include "sketchanalysis.h"

class Viewer;
class QToolButton;

class SketchEditor : public QWidget {
  Q_OBJECT
public:
  explicit SketchEditor(Viewer* viewer);
  void setSketch(const cad::json& feature, BuildPtr build);
  void clear();
  void setTool(const QString& tool);  // "select", "line", "rectangle", "circle", "dimension", ...
  QString tool() const { return tool_; }
  void render(QPainter& painter, const QSize& size);
  int dimensionCount() const { return int(dimensions_.size()); }
  int relationCount() const { return int(feature_.value("relations", cad::json::array()).size()); }
  int degreesOfFreedom() const { return definition_.degreesOfFreedom; }
  QString definitionStatus() const;
  const cad::Frame& frame() const { return frame_; }
  bool setDimensionText(int index, const QString& text, bool expression = false);
  bool addRelation(const QString& type, int a, int b, int guide = -1);
  // Drags a point of an entity ("a", "center", "points.2", "segments.0.line", ...) to x, y (mm)
  // and lets go, as the mouse would. False if the point is fixed by its numbers.
  bool dragPoint(int entity, const QString& field, double x, double y);
  // Smart Dimension without the mouse: a length (b < 0), or a distance or angle between two
  // entities (or their points, e.g. "b" or "center"), set to `value` (a number or expression).
  bool addDimension(int a, const QString& pointA, int b, const QString& pointB, const QString& value);

signals:
  void editOps(const OpList& ops, const QString& label);

protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void paintEvent(QPaintEvent*) override;
  void mousePressEvent(QMouseEvent*) override;
  void mouseMoveEvent(QMouseEvent*) override;
  void mouseReleaseEvent(QMouseEvent*) override;
  void mouseDoubleClickEvent(QMouseEvent*) override;
  void wheelEvent(QWheelEvent*) override;
  void keyPressEvent(QKeyEvent*) override;

private:
  struct Ref {
    int entity = -1;
    int segment = -1;
    std::string point;  // a point of the entity ("a", "center", ...), for Smart Dimension
    bool operator==(const Ref& other) const {
      return entity == other.entity && segment == other.segment && point == other.point;
    }
  };
  struct Dimension {
    QRectF hit;
    QString path;
    double value = 0;
    int entity = -1;
    int segment = -1;
    enum class Kind { Field, Line, Circle, Relation } kind = Kind::Field;  // Relation: path "relations.N"
    Dimension(QString p = {}, QRectF h = {}, double v = 0, int e = -1, int s = -1, Kind k = Kind::Field)
        : hit(h), path(std::move(p)), value(v), entity(e), segment(s), kind(k) {}
  };
  struct RelationMark {
    QRectF hit;
    QString label;
  };

  void syncGeometry();
  QString hint() const;
  void evaluate();
  QPointF screen(cad::Vec2 p) const;
  QPointF local(QPointF p) const;
  double number(const cad::json& entity, const char* key) const;
  QPointF point(const cad::json& value) const;
  void draw(QPainter& painter);
  void drawDimension(QPainter& painter, QPointF anchor, const QString& text, Dimension dimension);
  Ref entityAt(QPointF px) const;
  int dimensionAt(QPointF px) const;
  void editDimension(int index);
  void addPoint(QPointF mm);
  void finishRelation();
  void drawRelations(QPainter& painter);
  Ref relationRef(const cad::json& value) const;
  QPointF relationAnchor(Ref ref) const;
  void emitFeature(const cad::json& next, const cad::json& op, const QString& label);
  cad::json relationRef(const cad::json& feature, Ref ref) const;

  Viewer* viewer_;
  cad::json feature_ = cad::json::object();
  cad::json entities_ = cad::json::array();
  BuildPtr build_;
  cad::Frame frame_;
  bool hasFrame_ = false;
  QString tool_ = "select", notice_;
  QWidget* bar_ = nullptr;
  QList<Ref> picked_;
  Ref selected_;
  QVector<QPointF> drawing_;
  QPointF hover_;
  bool hasHover_ = false;
  std::vector<Dimension> dimensions_;
  cad::SketchDefinition definition_;
  bool definitionValid_ = false;
  bool relationsVisible_ = true;
  std::vector<RelationMark> relationMarks_;

  // Dragging a free point: the solver moves the other free values so the relations hold.
  struct PointHandle {
    int entity = -1;
    std::string field;
    QPointF mm;
  };
  std::vector<PointHandle> pointHandles() const;
  bool startDrag(const PointHandle& handle);
  void dragTo(QPointF mm);
  void finishDrag();
  void finishDimension();
  bool applyDimension(cad::json relation, const QString& value);
  void drawDimensionRelations(QPainter& painter);
  bool dragging_ = false, dragMoved_ = false;
  PointHandle drag_;
  cad::json dragBase_;
};
