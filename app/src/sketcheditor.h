// A feature sketch drawn in its evaluated 2D plane. The transparent overlay keeps the
// OpenCascade model visible; dimensions and relation tools edit the ordinary feature JSON.
#pragma once

#include <functional>
#include <optional>
#include <QWidget>

#include "panels.h"
#include "sketchanalysis.h"

class Viewer;
class QLineEdit;
class QToolButton;

class SketchEditor : public QWidget {
  Q_OBJECT
public:
  explicit SketchEditor(Viewer* viewer);
  // Dimensioning a free sketch field turns just that field into a constraint.
  static void constrainField(cad::json& entity,const std::string& field);
  void setSketch(const cad::json& feature, BuildPtr build);
  void clear();
  // "select"; drawing: "line" (a chain of lines: closed it is a profile), "centerline", "rectangle",
  // "center-rectangle", "circle", "arc", "slot", "polygon", "point"; editing: "trim", "extend",
  // "offset", "mirror", "sketch-fillet"; "dimension" and the relation tools.
  void setTool(const QString& tool);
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
  // A mouse drag in the select tool from one sketch point to another (mm): what a hand drag does.
  void dragFromTo(double x0, double y0, double x1, double y1);
  // Delete / Backspace: the selected entity, or only the picked side of a rectangle or chain.
  bool deleteSelected();
  // Smart Dimension without the mouse: a length (b < 0), or a distance or angle between two
  // entities (or their points, e.g. "b" or "center"), set to `value` (a number or expression).
  bool addDimension(int a, const QString& pointA, int b, const QString& pointB, const QString& value);
  // Dimensions on the sketch, as in SolidWorks: a click selects one, a double-click edits it,
  // a drag moves its label (kept in the feature JSON as "label"/"labels") and Delete removes it
  // (a relation goes; an entity's own number becomes free).
  QString selectedDimension() const { return selectedDimension_; }
  bool deleteDimension(const QString& path);
  QList<QPair<QString, QPointF>> dimensionLabels() const;  // each shown dimension: its path and label (mm)
  // The editor's own toolbar (off when the command bar holds the sketch tools).
  void setToolbarVisible(bool visible);
  // A left click at x, y (mm in the sketch plane), as the mouse would (with snapping).
  void clickAt(double x, double y);
  void clickAt(double x, double y, Qt::KeyboardModifiers modifiers);  // Ctrl / Shift: add to the selection
  // Select-then-relate, as in SolidWorks: the relations that fit the selected entities and points
  // ("horizontal", "parallel", "coincident", "midpoint", ...), and adding one of them.
  QStringList selectionRelations() const;
  bool relateSelection(const QString& type);
  int selectionCount() const { return int(multi_.size()); }
  // The value box Smart Dimension opens at the dimension (instead of a dialog).
  bool valueBoxOpen() const;
  bool enterValue(const QString& text);  // types into it and presses Enter (tests)
  void clickScreen(QPointF viewerPx);  // a click of the tool at a point of the 3D view (tests)
  std::optional<QPointF> tangentAt(QPointF p) const;  // a line's direction out of its end at p
  // Ends the chain of lines being drawn (double-click or Esc): an open contour.
  void finishChain();
  // For construction: the selected entity becomes reference geometry, or back.
  bool toggleConstruction();
  void selectEntity(int index);
  int selectedEntity() const { return selected_.entity; }
  // Offset Entities: a copy of the selected entity by distance, outward (or to the left).
  bool offsetSelected(double distance);
  // Sketch Fillet: rounds corner "field" of entity "index" with radius r.
  bool filletCorner(int index, const QString& field, double r, bool chamfer = false);
  const cad::json& entities() const { return entities_; }
  cad::json relations() const { return feature_.value("relations", cad::json::array()); }
  QString notice() const { return notice_; }
  int polygonSides() const { return polygonSides_; }

signals:
  void modifyRequested(QString id, QString path, QPoint at);
  void toolChanged(const QString& tool);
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
    bool shown = true;  // false: a free (undimensioned) value, not drawn or clickable, as in SolidWorks
    QString path;  // "relations.N" or "entities.N.<field>" (empty: a line's length, a circle given by r)
    QString key;   // the label's own name: the path, else "entities.N.length" / "entities.N.r"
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
  // A dimension label's offset from its default place (sketch mm), stored with the dimension.
  QPointF labelOffset(const QString& path) const;
  static void setLabelOffset(cad::json& feature, const QString& path, QPointF offset);
  // One end of a distance: a point (a point, a circle's center) or a segment, in sketch mm.
  struct DimEnd {
    QPointF a, b;
    bool isPoint = true;
  };
  std::optional<DimEnd> dimensionEnd(const cad::json& ref) const;
  QString selectedDimension_;
  int labelDrag_ = -1;  // index in dimensions_ of the label being dragged
  bool labelMoved_ = false;
  QPointF labelFrom_, labelBase_;  // mm: where the drag started, the offset then
  Ref entityAt(QPointF px) const;
  int dimensionAt(QPointF px) const;
  void editDimension(int index);
  void addPoint(QPointF mm);
  void pressAt(QPointF px);
  struct Snap {
    QPointF mm;
    QString kind;  // "", "endpoint", "center", "origin", "start", "horizontal", "vertical"
  };
  Snap snap(QPointF px) const;
  bool exactClick_ = false;
 public:
  std::optional<double> offsetDistance_;  // test hook: Offset Entities without asking
 private:  // clickAt: the point is exact mm, not a pixel
  void commitEntities(const std::vector<cad::json>& added, int replace, const QString& label, bool autoRelate = false);
  void editEntityTool(QPointF px);
  QString drawingHint() const;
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
  Snap hoverSnap_;
  int polygonSides_ = 6;
  bool toolbarVisible_ = true;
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
  bool applyDimension(cad::json relation, const QString& value, const cad::json& projected = nullptr);
  cad::json modelReferenceAt(QPointF px) const;
  void dimensionToModel(Ref sketch, const cad::json& model);
  void drawDimensionPicks(QPainter& painter);
  cad::json modelHover_, modelPick_;
  QList<Ref> dimensionPicks_;
  void drawDimensionRelations(QPainter& painter);
  QList<Ref> multi_;  // the selection (select tool): entities, sides and points
  bool relateMode_ = false;  // Add Relation: every click adds to the selection (no Ctrl needed)
  Ref hoverRef_;      // what the cursor is over (select, Smart Dimension and relation tools)
  Qt::KeyboardModifiers pressMods_ = {};
  QPointF lastPressPx_;
  QLineEdit* valueBox_ = nullptr;
  std::function<bool(const QString&)> valueApply_;
  QWidget* relationBar_ = nullptr;
  Ref pointRefAt(QPointF px) const;
  QVector<QPointF> piecePoints(const Ref& ref) const;  // the piece in sketch mm (one point for a point)
  void drawPiece(QPainter& painter, const Ref& ref, const QColor& color, double width);
  void askValue(QPointF at, const QString& initial, std::function<bool(const QString&)> apply);
  void closeValueBox();
  void updateRelationBar();
  // anchor >= 0: that entity stays where it is if the relation can hold that way (the first pick).
  bool commitRelation(cad::json relation, const QString& label, int anchor = -1);
  cad::json dimensionFor(const QList<Ref>& picks) const;  // a length / distance / angle relation, or null
  bool dragging_ = false, dragMoved_ = false;
  PointHandle drag_;
  cad::json dragBase_;
  // Dragging a whole piece: a line or chain segment (moves), a rectangle side or corner (resizes),
  // a circle's edge (radius). Armed on the press, it starts once the mouse moves.
  bool startBodyDrag(QPointF px);
  void bodyDragTo(QPointF mm);
  bool bodyArmed_ = false, bodyDrag_ = false;
  int bodyEntity_ = -1, bodySegment_ = -1, rectMask_ = 0;  // rectMask_: 1 left, 2 right, 4 bottom, 8 top
  QPointF bodyFrom_, pressPx_;
};
