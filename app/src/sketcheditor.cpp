#include "sketcheditor.h"

#include <QApplication>
#include <QGuiApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QMap>
#include <QPainterPath>
#include <QSet>
#include <QShortcut>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include "sketchrelations.h"
#include "sketchtools.h"
#include "theme.h"
#include "viewer.h"

using cad::json;

namespace {

double dot(QPointF a, QPointF b) { return a.x() * b.x() + a.y() * b.y(); }
double length(QPointF a) { return std::hypot(a.x(), a.y()); }
QPointF unit(QPointF a) {
  const double n = length(a);
  return n > 1e-9 ? a * (1 / n) : QPointF();
}

double segmentDistance(QPointF p, QPointF a, QPointF b) {
  const QPointF d = b - a;
  const double l2 = dot(d, d);
  const double t = l2 > 1e-9 ? std::clamp(dot(p - a, d) / l2, 0.0, 1.0) : 0;
  return length(p - (a + d * t));
}

// The center of the circle through three points (none if they are in a line).
std::optional<QPointF> arcCenter(QPointF a, QPointF through, QPointF b) {
  const double d = 2 * (a.x() * (through.y() - b.y()) + through.x() * (b.y() - a.y()) + b.x() * (a.y() - through.y()));
  if (std::abs(d) < 1e-9) return std::nullopt;
  const double aa = dot(a, a), mm = dot(through, through), bb = dot(b, b);
  return QPointF((aa * (through.y() - b.y()) + mm * (b.y() - a.y()) + bb * (a.y() - through.y())) / d,
                 (aa * (b.x() - through.x()) + mm * (a.x() - b.x()) + bb * (through.x() - a.x())) / d);
}

QVector<QPointF> arcPoints(QPointF a, QPointF through, QPointF b) {
  const std::optional<QPointF> center = arcCenter(a, through, b);
  if (!center) return {a, b};
  const QPointF c = *center;
  const double start = std::atan2(a.y() - c.y(), a.x() - c.x());
  const double middle = std::atan2(through.y() - c.y(), through.x() - c.x());
  const double end = std::atan2(b.y() - c.y(), b.x() - c.x());
  auto positive = [](double angle) {
    while (angle < 0) angle += 2 * M_PI;
    while (angle > 2 * M_PI) angle -= 2 * M_PI;
    return angle;
  };
  double span = positive(end - start);
  const double mid = positive(middle - start);
  if (mid > span) span -= 2 * M_PI;
  QVector<QPointF> out;
  const double radius = length(a - c);
  for (int i = 0; i <= 24; ++i) {
    const double angle = start + span * i / 24;
    out << c + QPointF(std::cos(angle), std::sin(angle)) * radius;
  }
  return out;
}

// Every value of an entity that a "free" mark can name (see engine/src/sketchanalysis.cpp).
std::vector<std::string> valueFields(const json& entity) {
  const std::string type = entity.value("type", "");
  std::vector<std::string> out;
  if (type == "line") out = {"a", "b"};
  else if (type == "point") out = {"at"};
  else if (type == "circle") out = {"center", entity.contains("d") ? "d" : "r"};
  else if (type == "rectangle") out = {entity.contains("corner") ? "corner" : "center", "width", "height"};
  else if (type == "polygon") {
    for (size_t k = 0; k < entity.value("points", json::array()).size(); ++k) out.push_back("points." + std::to_string(k));
  } else if (type == "path") {
    out.push_back("start");
    const json segments = entity.value("segments", json::array());
    for (size_t k = 0; k < segments.size(); ++k) {
      const std::string prefix = "segments." + std::to_string(k);
      if (segments[k].contains("line")) out.push_back(prefix + ".line");
      else {
        out.push_back(prefix + ".arc.through");
        out.push_back(prefix + ".arc.to");
      }
    }
  }
  return out;
}

// Giving a value a dimension fixes it: drop it from the entity's "free" mark.
void fixValues(json& entity, const std::vector<std::string>& fields) {
  if (!entity.contains("free")) return;
  json free = entity["free"];
  if (free.is_boolean()) {
    if (!free.get<bool>()) { entity.erase("free"); return; }
    free = json::array();
    for (const std::string& field : valueFields(entity)) free.push_back(field);
  }
  if (!free.is_array()) return;
  json kept = json::array();
  for (const json& item : free)
    if (!item.is_string() || std::find(fields.begin(), fields.end(), item.get<std::string>()) == fields.end()) kept.push_back(item);
  if (kept.empty()) entity.erase("free");
  else entity["free"] = kept;
}

// The fields holding the two ends of a straight segment (a line, or path segment `segment`).
std::vector<std::string> segmentEndFields(const json& entity, int segment) {
  if (entity.value("type", "") == "line") return {"a", "b"};
  std::string start = "start";
  if (segment > 0) {
    const json& previous = entity["segments"][size_t(segment - 1)];
    start = "segments." + std::to_string(segment - 1) + (previous.contains("line") ? ".line" : ".arc.to");
  }
  return {start, "segments." + std::to_string(segment) + ".line"};
}

void ensureEntityIds(json& feature) {
  std::set<std::string> used;
  for (json& entity : feature["entities"]) {
    const std::string id = entity.value("id", "");
    if (!id.empty() && !used.count(id)) used.insert(id);
    else entity.erase("id");
  }
  int next = 1;
  for (json& entity : feature["entities"]) {
    if (entity.contains("id")) continue;
    while (used.count("e" + std::to_string(next))) ++next;
    const std::string id = "e" + std::to_string(next++);
    entity["id"] = id;
    used.insert(id);
  }
}

json stableRef(const json& feature, int entity, int segment, const std::string& point = {}) {
  json out = {{"entity", feature["entities"][entity].value("id", "")}};
  if (segment >= 0) out["segment"] = segment;
  if (!point.empty()) out["point"] = point;
  return out;
}

bool isDimensionType(const std::string& type) { return type == "length" || type == "distance" || type == "angle"; }

void upgradeRelationRefs(json& feature) {
  json& relations = feature["relations"];
  for (json& relation : relations) {
    for (const char* key : {"a", "b", "guide"}) {
      if (!relation.contains(key)) continue;
      json& ref = relation[key];
      int entity = -1, segment = -1;
      std::string point;
      if (ref.is_number_integer()) entity = ref.get<int>();
      else if (ref.is_object() && ref.value("entity", json()).is_number_integer()) {
        entity = ref["entity"].get<int>();
        segment = ref.value("segment", -1);
        point = ref.value("point", "");  // a point of the entity stays that point
      }
      if (entity >= 0 && entity < int(feature["entities"].size())) ref = stableRef(feature, entity, segment, point);
    }
  }
}

QString relationGlyph(const std::string& type) {
  if (type == "parallel") return "∥";
  if (type == "perpendicular") return "⊥";
  if (type == "collinear") return "≡";
  if (type == "touch" || type == "tangent") return "T";
  if (type == "equal") return "=";
  if (type == "symmetric") return "S";
  if (type == "horizontal") return "—";
  if (type == "vertical") return "|";
  if (type == "coincident") return "●";
  if (type == "midpoint") return "M";
  if (type == "concentric") return "◎";
  return "?";
}

}  // namespace

void SketchEditor::constrainField(json& entity,const std::string& field) { fixValues(entity,{field}); }

SketchEditor::SketchEditor(Viewer* viewer)
    : QWidget(viewer->window(), Qt::Tool | Qt::FramelessWindowHint), viewer_(viewer) {
  setMouseTracking(true);
  setFocusPolicy(Qt::StrongFocus);
  setAttribute(Qt::WA_NoSystemBackground);
  setAttribute(Qt::WA_TranslucentBackground);
  viewer_->installEventFilter(this);
  viewer_->window()->installEventFilter(this);
  connect(viewer_, &Viewer::viewChanged, this, [this]() { update(); });

  bar_ = new QWidget(this);
  bar_->setStyleSheet("QWidget { background: rgba(28,29,32,220); border-radius: 6px; }"
                      "QToolButton { color: #eee; border: 0; padding: 5px 7px; }"
                      "QToolButton:checked { background: #a95835; border-radius: 4px; }");
  auto* layout = new QHBoxLayout(bar_);
  layout->setContentsMargins(4, 3, 4, 3);
  layout->setSpacing(1);
  auto add = [this, layout](const QString& text, const QString& tool, const QString& tip) {
    auto* button = new QToolButton(bar_);
    button->setText(text);
    button->setToolTip(tip);
    button->setCheckable(true);
    button->setAutoRaise(true);
    button->setProperty("sketchTool", tool);
    button->setChecked(tool == "select");
    connect(button, &QToolButton::clicked, this, [this, tool]() { setTool(tool); });
    layout->addWidget(button);
  };
  add("Select", "select", "Select sketch geometry · click a dimension to select it (drag moves it, Delete removes it), double-click to change it");
  add("Line", "line", "Draw lines: click the start again to close a profile, double-click to end");
  add("Centerline", "centerline", "Draw a centerline: a reference line that is not part of the profile");
  add("Rect", "rectangle", "Draw a rectangle by opposite corners");
  add("Circle", "circle", "Draw a circle by center and radius");
  add("∥", "parallel", "Parallel: select the reference line, then the line to move");
  add("⊥", "perpendicular", "Perpendicular: select the reference line, then the line to move");
  add("Collinear", "collinear", "Collinear: select the reference line, then the line to move");
  add("Touch", "tangent", "Touch/tangent: select two lines, circles, or a line and circle");
  add("Equal", "equal", "Equal length or radius: select the reference, then the entity to change");
  add("Symmetry", "symmetric", "Symmetry: select source, target, then a guide line");
  add("Dim", "dimension", "Smart Dimension: a line then empty space for its length, a circle then empty space for its "
                          "diameter, or two lines, points or circles for a distance or angle");
  auto* relations = new QToolButton(bar_);
  relations->setText("Relations");
  relations->setToolTip("Show relation symbols on the sketch");
  relations->setCheckable(true);
  relations->setChecked(true);
  relations->setAutoRaise(true);
  connect(relations, &QToolButton::toggled, this, [this](bool visible) {
    relationsVisible_ = visible;
    update();
  });
  layout->addWidget(relations);
  layout->addStretch(1);
  bar_->adjustSize();
  bar_->move(8, 8);
  hide();
}

void SketchEditor::setSketch(const json& feature, BuildPtr build) {
  // The same sketch rebuilt (after an edit): keep the tool's state, e.g. a chain of lines.
  const bool same = !feature_.empty() && feature_.value("id", "") == feature.value("id", "");
  feature_ = feature;
  build_ = std::move(build);
  if (!same) {
    setTool("select");
    drawing_.clear();
    picked_.clear();
    selected_ = {};
    multi_.clear();
    closeValueBox();
  }
  // Pieces that are gone (an undo, a delete) leave the selection.
  for (int k = int(multi_.size()) - 1; k >= 0; --k)
    if (multi_[k].entity >= int(feature_.value("entities", json::array()).size())) multi_.removeAt(k);
  evaluate();
  syncGeometry();
  show();
  raise();
  update();
}

void SketchEditor::clear() {
  setTool("select");
  selectedDimension_.clear();
  feature_ = json::object();
  entities_ = json::array();
  build_.reset();
  hasFrame_ = false;
  drawing_.clear();
  picked_.clear();
  definition_ = cad::SketchDefinition{};
  definitionValid_ = false;
  relationMarks_.clear();
  multi_.clear();
  closeValueBox();
  hide();
}

void SketchEditor::evaluate() {
  entities_ = feature_.value("entities", json::array());
  hasFrame_ = false;
  const std::string id = feature_.value("id", "");
  if (build_) {
    auto it = build_->sketchFrames.find(id);
    if (it != build_->sketchFrames.end()) {
      frame_ = it->second;
      hasFrame_ = true;
    }
  }
  if (!hasFrame_) {
    const std::string plane = feature_.contains("plane") && feature_["plane"].is_string()
                                  ? feature_["plane"].get<std::string>()
                                  : "XY";
    if (plane == "XZ" || plane == "front") frame_ = {{0, 0, 0}, {1, 0, 0}, {0, 0, 1}, {0, -1, 0}};
    else if (plane == "YZ" || plane == "right") frame_ = {{0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}};
    else frame_ = {};
    hasFrame_ = true;
  }
  if (build_) {
    try {
      notice_ = QString::fromStdString(cad::applySketchRelations(entities_, feature_.value("relations", json()), build_->paramsOf(feature_.value("id", std::string()))));
    } catch (const std::exception& e) {
      notice_ = e.what();
    }
  }
  definitionValid_ = false;
  try {
    definition_ = cad::analyzeSketchDefinition(entities_, feature_.value("relations", json()), build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{});
    definitionValid_ = true;
  } catch (const std::exception& e) {
    definition_ = cad::SketchDefinition{};
    if (notice_.isEmpty()) notice_ = e.what();
  }
}

QString SketchEditor::definitionStatus() const {
  if (!definitionValid_) return "Definition unavailable";
  if (definition_.conflicting) return "Conflicting relations";
  if (definition_.fullyDefined()) return "Fully defined";
  return QString("Underdefined · %1 DOF").arg(definition_.degreesOfFreedom);
}

QPointF SketchEditor::screen(cad::Vec2 p) const {
  const cad::Vec3 world = frame_.toWorld(p);
  return viewer_->toScreenPublic(P3{world.x, world.y, world.z});
}

QPointF SketchEditor::local(QPointF p) const { return hasFrame_ ? viewer_->sketchPoint(p, frame_) : QPointF(); }

double SketchEditor::number(const json& entity, const char* key) const {
  try {
    return cad::evalValue(entity.at(key), build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{}, std::string("sketch ") + key);
  } catch (...) {
    return 0;
  }
}

QPointF SketchEditor::point(const json& value) const {
  if (!value.is_array() || value.size() != 2) return {};
  try {
    const cad::Params params = build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{};
    return {cad::evalValue(value[0], params, "sketch point"), cad::evalValue(value[1], params, "sketch point")};
  } catch (...) {
    return {};
  }
}

void SketchEditor::setTool(const QString& tool) {
  const bool addRelation = tool == "add-relation";  // Add Relation: select, then pick from the fitting ones
  tool_ = addRelation ? QString("select") : tool;
  relateMode_ = addRelation;
  modelPick_ = modelHover_ = nullptr;
  selectedDimension_.clear();
  dimensionPicks_.clear();
  hoverRef_ = {};
  emit toolChanged(tool);
  drawing_.clear();
  picked_.clear();
  closeValueBox();
  if (tool_ != "select") multi_.clear();
  updateRelationBar();
  for (QToolButton* button : bar_->findChildren<QToolButton*>()) {
    if (!button->property("sketchTool").isValid()) continue;
    button->setChecked(button->property("sketchTool").toString() == tool);
  }
  setCursor(tool == "select" || tool == "parallel" || tool == "perpendicular" || tool == "collinear" ||
                    tool == "tangent" || tool == "equal" || tool == "symmetric"
                ? Qt::ArrowCursor
                : Qt::CrossCursor);
  notice_ = hint();
  update();
}

QString SketchEditor::hint() const {
  if (tool_ == "line")
    return drawing_.isEmpty() ? "Line: click the start"
                              : "Click the next point · click the start to close the profile · double-click or Esc to end";
  if (tool_ == "centerline")
    return drawing_.isEmpty() ? "Centerline (reference, not part of the profile): click its start" : "Click the centerline's end";
  if (tool_ == "rectangle") return drawing_.isEmpty() ? "Click one rectangle corner" : "Click the opposite corner";
  if (tool_ == "center-rectangle") return drawing_.isEmpty() ? "Click the rectangle's center" : "Click a corner";
  if (tool_ == "arc")
    return drawing_.isEmpty() ? "3 Point Arc: click its start" : drawing_.size() == 1 ? "Click its end" : "Click a point on the arc";
  if (tool_ == "slot")
    return drawing_.isEmpty() ? "Slot: click the first arc's center" : drawing_.size() == 1 ? "Click the second arc's center" : "Click to set the width";
  if (tool_ == "polygon")
    return (drawing_.isEmpty() ? QString("Polygon: click its center") : QString("Click a corner")) +
           QString(" · keys 3-9 set the sides (now %1)").arg(polygonSides_);
  if (tool_ == "point") return "Click to place a point";
  if (tool_ == "trim") return "Trim: click the piece to remove (cut at the nearest crossings)";
  if (tool_ == "extend") return "Extend: click near the end of a line to extend it to the next crossing";
  if (tool_ == "offset") return "Offset Entities: click a sketch entity, or a model face / edge";
  if (tool_ == "convert") return "Convert Entities: click a model face (its loops) or edge";
  if (tool_ == "mirror") return picked_.isEmpty() ? "Mirror Entities: click what to mirror" : "Click the centerline to mirror about";
  if (tool_ == "sketch-fillet") return "Sketch Fillet: click a corner of a contour or polygon";
  if (tool_ == "sketch-chamfer") return "Sketch Chamfer: click a corner of a contour or polygon";
  if (tool_ == "tangent-arc") return drawing_.isEmpty() ? "Tangent Arc: click the end of a line" : "Click where the arc ends";
  if (tool_ == "circle") return drawing_.isEmpty() ? "Click the circle center" : "Click a point on the circle";
  if (tool_ == "symmetric") return "Select source, target, then guide line";
  if (tool_ == "dimension")
    return !modelPick_.is_null() ? "Fixed reference selected · pick a sketch edge or point"
         : picked_.isEmpty() ? "Smart Dimension · pick sketch geometry, the origin, a model edge or a hole center"
                             : "Click a second line, circle or point for a distance or angle, or click empty space to place this one";
  if (tool_ == "parallel" || tool_ == "perpendicular" || tool_ == "collinear" || tool_ == "tangent" || tool_ == "equal")
    return "Select the reference, then the entity to change";
  if (relateMode_) return multi_.isEmpty() ? "Add Relation: click the entities or points to relate"
                                            : "Click more to add (again to take out) · pick a relation next to them · Esc ends";
  if (!multi_.isEmpty()) return "Ctrl-click adds to the selection · pick a relation next to it · Delete removes · Esc clears";
  return "Drag geometry to move or resize it · click (Ctrl-click for more) to add relations · Delete removes the picked side (double-click: the whole shape) · double-click a dimension to change it, drag it to move it";
}

void SketchEditor::drawDimension(QPainter& painter, QPointF anchor, const QString& text, Dimension dimension) {
  if (dimension.key.isEmpty()) {
    const QString entity = "entities." + QString::number(dimension.entity);
    if (!dimension.path.isEmpty()) dimension.key = dimension.path;
    else if (dimension.kind == Dimension::Kind::Line && dimension.segment < 0) dimension.key = entity + ".length";
    else if (dimension.kind == Dimension::Kind::Circle) dimension.key = entity + ".r";
  }
  if (!dimension.shown) {  // kept (Smart Dimension edits it), but a free value shows no number
    dimension.hit = QRectF(anchor, QSizeF(1, 1));
    dimensions_.push_back(std::move(dimension));
    return;
  }
  if (dimension.kind != Dimension::Kind::Relation && !dimension.key.isEmpty()) {  // moved by hand
    const QPointF offset = labelOffset(dimension.key);
    anchor += screen({offset.x(), offset.y()}) - screen({0, 0});
  }
  const bool chosen = !dimension.key.isEmpty() && dimension.key == selectedDimension_;
  QFont font = painter.font();
  font.setPointSizeF(9);
  font.setWeight(QFont::DemiBold);
  painter.setFont(font);
  QRectF box = QFontMetricsF(font).boundingRect(text).adjusted(-6, -3, 6, 3);
  box.moveCenter(anchor);
  painter.setPen(QPen(chosen ? QColor("#35e4ff") : theme::t().accent, chosen ? 2 : 1));
  painter.setBrush(QColor(28, 29, 32, 225));
  painter.drawRoundedRect(box, 4, 4);
  painter.drawText(box, Qt::AlignCenter, text);
  dimension.hit = box.adjusted(-4, -4, 4, 4);
  dimensions_.push_back(std::move(dimension));
}

void SketchEditor::draw(QPainter& painter) {
  dimensions_.clear();
  relationMarks_.clear();
  if (!hasFrame_) return;
  painter.setRenderHint(QPainter::Antialiasing);
  const QColor geometry("#1f6fe0"), construction("#7d848d"), selected = theme::t().accent;
  const QColor defined("#15181c"), conflict("#e86a61");
  auto underdefined = [this](int entity, int segment = -1) {
    if (entity < 0 || entity >= int(definition_.entities.size())) return true;
    const cad::SketchEntityDefinition& definition = definition_.entities[size_t(entity)];
    if (segment >= 0 && segment < int(definition.segments.size())) return definition.segments[size_t(segment)];
    return definition.underdefined;
  };
  auto conflicting = [this](int entity) {
    return entity >= 0 && entity < int(definition_.entities.size()) && definition_.entities[size_t(entity)].conflicting;
  };
  auto entityColor = [&](int entity, int segment, bool chosen) {
    if (chosen) return selected;
    if (conflicting(entity)) return conflict;
    return underdefined(entity, segment) ? geometry : defined;
  };
  auto polyline = [&painter](const QVector<QPointF>& points) {
    if (points.size() < 2) return;
    painter.setBrush(Qt::NoBrush);  // lines, never a filled shape (a label's brush may be left over)
    QPainterPath path(points.first());
    for (int i = 1; i < points.size(); ++i) path.lineTo(points[i]);
    painter.drawPath(path);
  };
  auto project = [this](const QVector<QPointF>& points) {
    QVector<QPointF> out;
    for (QPointF p : points) out << screen({p.x(), p.y()});
    return out;
  };

  const QPointF origin = screen({0, 0});
  const QPointF xDirection = screen({10, 0}) - origin;
  const QPointF yDirection = screen({0, 10}) - origin;
  painter.setPen(QPen(QColor("#e86a61"), 1.4));
  if (length(xDirection) > 1e-6) {
    const QPointF end = origin + unit(xDirection) * 44;
    painter.drawLine(origin, end);
    painter.drawText(end + QPointF(4, 4), "X");
  }
  painter.setPen(QPen(QColor("#62bd82"), 1.4));
  if (length(yDirection) > 1e-6) {
    const QPointF end = origin + unit(yDirection) * 44;
    painter.drawLine(origin, end);
    painter.drawText(end + QPointF(4, 4), "Y");
  }
  painter.setPen(QPen(theme::t().text, 1.2));
  painter.setBrush(QColor(28, 29, 32, 220));
  painter.drawEllipse(origin, 4, 4);
  painter.drawText(origin + QPointF(8, 14), "Origin");

  for (int i = 0; i < int(entities_.size()); ++i) {
    const json& e = entities_[i];
    const std::string type = e.value("type", "");
    // The whole entity selected; a picked side or point is drawn over it below.
    const bool onePiece = false;
    const bool chosen = multi_.contains(Ref{i, -1, {}});
    auto freeValue = [&e](const char* field) {
      const auto it = e.find("free");
      if (it == e.end()) return false;
      if (it->is_boolean()) return it->get<bool>();
      if (!it->is_array()) return false;
      for (const json& item : *it)
        if (item.is_string() && item.get<std::string>() == field) return true;
      return false;
    };
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(entityColor(i, -1, chosen), chosen ? 2.4 : 1.7,
                        e.value("construction", type == "line") ? Qt::DashDotLine : Qt::SolidLine,
                        Qt::RoundCap, Qt::RoundJoin));
    if (type == "point") {
      painter.setBrush(entityColor(i, -1, chosen));
      painter.drawEllipse(screen({point(e["at"]).x(), point(e["at"]).y()}), 3.2, 3.2);
      painter.setBrush(Qt::NoBrush);
    } else if (type == "line") {
      const QPointF a = point(e["a"]), b = point(e["b"]);
      polyline(project({a, b}));
      Dimension lineLength("", {}, length(b - a), i, -1, Dimension::Kind::Line);
      lineLength.shown = !e.value("converted", false) && !freeValue("a") && !freeValue("b");
      drawDimension(painter, screen({float((a.x() + b.x()) / 2), float((a.y() + b.y()) / 2)}) + QPointF(0, -15),
                    QString::number(std::round((length(b - a)) * 100) / 100, 'g', 10) + " mm", lineLength);
    } else if (type == "rectangle") {
      const double w = number(e, "width"), h = number(e, "height");
      QPointF c(0, 0);
      if (e.contains("center")) c = point(e["center"]);
      else if (e.contains("corner")) c = point(e["corner"]) + QPointF(w / 2, h / 2);
      const QPointF p[4] = {c + QPointF(-w / 2, -h / 2), c + QPointF(w / 2, -h / 2),
                            c + QPointF(w / 2, h / 2), c + QPointF(-w / 2, h / 2)};
      polyline(project({p[0], p[1], p[2], p[3], p[0]}));
      Dimension width("entities." + QString::number(i) + ".width", {}, w, i, -1, Dimension::Kind::Field);
      Dimension height("entities." + QString::number(i) + ".height", {}, h, i, -1, Dimension::Kind::Field);
      width.shown = !freeValue("width");
      height.shown = !freeValue("height");
      drawDimension(painter, screen({c.x(), c.y() - h / 2}) + QPointF(0, 20), QString::number(std::round((w) * 100) / 100, 'g', 10) + " mm", width);
      drawDimension(painter, screen({c.x() + w / 2, c.y()}) + QPointF(38, 0), QString::number(std::round((h) * 100) / 100, 'g', 10) + " mm", height);
    } else if (type == "circle") {
      const QPointF c = e.contains("center") ? point(e["center"]) : QPointF();
      const double r = e.contains("d") ? number(e, "d") / 2 : number(e, "r");
      QVector<QPointF> points;
      for (int k = 0; k <= 64; ++k) {
        const double a = 2 * M_PI * k / 64;
        points << c + QPointF(std::cos(a), std::sin(a)) * r;
      }
      polyline(project(points));
      painter.drawLine(screen({c.x() - 1, c.y()}), screen({c.x() + 1, c.y()}));
      painter.drawLine(screen({c.x(), c.y() - 1}), screen({c.x(), c.y() + 1}));
      Dimension diameter(e.contains("d") ? "entities." + QString::number(i) + ".d" : "", {}, 2 * r, i, -1, Dimension::Kind::Circle);
      diameter.shown = !freeValue(e.contains("d") ? "d" : "r");
      drawDimension(painter, screen({c.x() + r * 0.7, c.y() + r * 0.7}) + QPointF(28, -12),
                    "Ø " + QString::number(std::round((2 * r) * 100) / 100, 'g', 10) + " mm", diameter);
    } else if (type == "polygon") {
      QVector<QPointF> points;
      for (const json& p : e["points"]) points << point(p);
      if (!points.isEmpty()) points << points.first();
      polyline(project(points));
    } else if (type == "path") {
      QPointF a = point(e["start"]);
      for (int s = 0; s < int(e["segments"].size()); ++s) {
        const json& segment = e["segments"][s];
        const bool piece = chosen || (onePiece && selected_.segment == s);
        painter.setPen(QPen(entityColor(i, s, piece), piece ? 2.4 : 1.7,
                            e.value("construction", false) ? Qt::DashDotLine : Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        if (segment.contains("line")) {
          const QPointF b = point(segment["line"]);
          polyline(project({a, b}));
          if (chosen)
            drawDimension(painter, screen({(a.x() + b.x()) / 2, (a.y() + b.y()) / 2}) + QPointF(0, -14),
                          QString::number(std::round((length(b - a)) * 100) / 100, 'g', 10) + " mm",
                          {"", {}, length(b - a), i, s, Dimension::Kind::Line});
          a = b;
        } else {
          const QPointF through = point(segment["arc"]["through"]), b = point(segment["arc"]["to"]);
          polyline(project(arcPoints(a, through, b)));
          a = b;
        }
      }
    }
  }

  // Selected pieces (sides, points), what the cursor is over, and Smart Dimension's picks.
  for (const Ref& ref : multi_)
    if (ref.segment >= 0 || !ref.point.empty()) drawPiece(painter, ref, selected, 3);
  if (tool_ == "dimension") drawDimensionPicks(painter);
  else for (const Ref& ref : picked_) drawPiece(painter, ref, selected, 3);
  if (hoverRef_.entity >= 0 && !multi_.contains(hoverRef_) && !picked_.contains(hoverRef_) &&
      (tool_ == "select" || tool_ == "parallel" || tool_ == "perpendicular" || tool_ == "collinear" ||
       tool_ == "tangent" || tool_ == "equal" || tool_ == "symmetric")) {
    QColor glow = selected;
    glow.setAlpha(130);
    drawPiece(painter, hoverRef_, glow, 5);
  }
  // Smart Dimension: the value it will make follows the cursor.
  if (tool_ == "dimension" && modelHover_.is_null() && picked_.size() == 1 && hasHover_ && picked_[0].entity >= 0 && picked_[0].entity < int(entities_.size())) {
    QList<Ref> picks = picked_;
    if (hoverRef_.entity >= 0 && !(hoverRef_ == picked_[0])) picks << hoverRef_;
    QString text;
    const Ref a = picks[0];
    const json& ea = entities_[size_t(a.entity)];
    const std::string typeA = ea.value("type", "");
    if (picks.size() == 1 && a.point.empty() && typeA == "circle") {
      text = "Ø " + QString::number(std::round((ea.contains("d") ? number(ea, "d") : 2 * number(ea, "r")) * 100) / 100, 'g', 10);
    } else if (picks.size() == 1 && a.point.empty() && typeA == "rectangle" && a.segment >= 0) {
      text = QString::number(std::round(number(ea, a.segment % 2 ? "height" : "width") * 100) / 100, 'g', 10);
    } else {
      const json relation = dimensionFor(picks);
      if (!relation.is_null()) {
        try {
          const double v = cad::measureSketch(entities_, relation, build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{});
          text = QString::number(std::round(v * 100) / 100, 'g', 10) + (relation["type"] == "angle" ? QString::fromUtf8("\u00b0") : QString());
        } catch (const std::exception&) {
        }
      }
    }
    if (!text.isEmpty()) {
      const QPointF cursor = screen({hover_.x(), hover_.y()});
      const QPointF from = relationAnchor(picks[0]), to = picks.size() > 1 ? relationAnchor(picks[1]) : from;
      painter.setPen(QPen(selected, 1, Qt::DashLine));
      painter.drawLine((from + to) * 0.5, cursor);
      QFont font = painter.font();
      font.setPointSizeF(9);
      font.setWeight(QFont::DemiBold);
      painter.setFont(font);
      QRectF box = QFontMetricsF(font).boundingRect(text).adjusted(-6, -3, 6, 3);
      box.moveCenter(cursor + QPointF(0, -16));
      painter.setPen(QPen(selected, 1));
      painter.setBrush(QColor(28, 29, 32, 225));
      painter.drawRoundedRect(box, 4, 4);
      painter.drawText(box, Qt::AlignCenter, text);
      painter.setBrush(Qt::NoBrush);
    }
  }

  drawDimensionRelations(painter);
  if (relationsVisible_) drawRelations(painter);

  // What the drawing tool will make, up to the (snapped) cursor.
  auto pathPoints = [](const json& path) {
    QVector<QPointF> out;
    auto at = [](const json& v) { return QPointF(v[0].get<double>(), v[1].get<double>()); };
    QPointF a = at(path["start"]);
    out << a;
    for (const json& s : path["segments"]) {
      if (s.contains("line")) out << (a = at(s["line"]));
      else {
        const QVector<QPointF> arc = arcPoints(a, at(s["arc"]["through"]), at(s["arc"]["to"]));
        out << arc.mid(1);
        a = at(s["arc"]["to"]);
      }
    }
    return out;
  };
  if (!drawing_.isEmpty() && hasHover_) {
    painter.setPen(QPen(selected, 1.5, tool_ == "centerline" ? Qt::DashDotLine : Qt::DashLine));
    const QPointF a = drawing_.first(), b = hoverSnap_.mm;
    if (tool_ == "line") polyline(project(QVector<QPointF>(drawing_) << b));
    else if (tool_ == "centerline") polyline(project({a, b}));
    else if (tool_ == "rectangle" || tool_ == "center-rectangle") {
      const QPointF h = tool_ == "rectangle" ? (b - a) / 2 : b - a, c = tool_ == "rectangle" ? (a + b) / 2 : a;
      const QPointF p1 = c - QPointF(std::abs(h.x()), std::abs(h.y())), p2 = c + QPointF(std::abs(h.x()), std::abs(h.y()));
      polyline(project({p1, {p2.x(), p1.y()}, p2, {p1.x(), p2.y()}, p1}));
    } else if (tool_ == "circle") {
      QVector<QPointF> points;
      const double r = length(b - a);
      for (int k = 0; k <= 48; ++k) points << a + QPointF(std::cos(2 * M_PI * k / 48), std::sin(2 * M_PI * k / 48)) * r;
      polyline(project(points));
    } else if (tool_ == "polygon" && length(b - a) > 1e-9) {
      QVector<QPointF> points;
      for (const json& p : sketchtools::regularPolygon(a, b, polygonSides_)["points"]) points << QPointF(p[0].get<double>(), p[1].get<double>());
      points << points.first();
      polyline(project(points));
    } else if (tool_ == "arc" || tool_ == "slot") {
      if (drawing_.size() == 1) polyline(project({a, b}));
      else if (tool_ == "arc") polyline(project(arcPoints(a, b, drawing_[1])));
      else {
        const QPointF d = unit(drawing_[1] - a);
        const double half = std::abs((b - a).x() * d.y() - (b - a).y() * d.x());
        if (half > 1e-9) polyline(project(pathPoints(sketchtools::slot(a, drawing_[1], half))));
      }
    }
  }
  static const QSet<QString> drawingTools = {"line", "centerline", "rectangle", "center-rectangle", "circle",
                                             "arc", "slot", "polygon", "point", "tangent-arc"};
  if (hasHover_ && drawingTools.contains(tool_) && !hoverSnap_.kind.isEmpty()) {
    // Inference: the snapped point, and what it snapped to.
    const QPointF at = screen({hoverSnap_.mm.x(), hoverSnap_.mm.y()});
    const QColor snapColor("#f0a33a");
    painter.setPen(QPen(snapColor, 1.6));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(at, 5, 5);
    static const QMap<QString, QString> glyphs = {{"endpoint", "●"}, {"center", "⊙"}, {"origin", "⊕"}, {"start", "Close"},
                                                  {"horizontal", "—"}, {"vertical", "|"}};
    painter.setFont(QFont(painter.font().family(), 9, QFont::DemiBold));
    painter.drawText(at + QPointF(10, -9), glyphs.value(hoverSnap_.kind, hoverSnap_.kind));
  }
  if (definitionValid_ && !entities_.empty()) {
    const QString status = definitionStatus();
    const QColor statusColor = definition_.conflicting ? conflict : definition_.fullyDefined() ? defined : geometry;
    painter.setFont(QFont(painter.font().family(), 9, QFont::DemiBold));
    const int statusWidth = QFontMetrics(painter.font()).horizontalAdvance(status) + 18;
    QRectF statusRect(10, height() - 64, statusWidth, 24);
    painter.setPen(QPen(statusColor, 1));
    painter.setBrush(QColor(250, 250, 248, 235));
    painter.drawRoundedRect(statusRect, 4, 4);
    painter.drawText(statusRect, Qt::AlignCenter, status);
  }
  painter.setPen(Qt::white);
  painter.setBrush(QColor(28, 29, 32, 215));
  QRectF hintRect(10, height() - 34, std::min(width() - 20, 850), 24);
  painter.drawRoundedRect(hintRect, 4, 4);
  painter.drawText(hintRect.adjusted(7, 0, -7, 0), Qt::AlignVCenter | Qt::AlignLeft,
                   QFontMetricsF(painter.font()).elidedText(notice_.isEmpty() ? hint() : notice_, Qt::ElideRight, int(hintRect.width() - 14)));
}

SketchEditor::Ref SketchEditor::relationRef(const json& value) const {
  Ref out;
  if (value.is_number_integer()) {
    out.entity = value.get<int>();
  } else if (value.is_object()) {
    out.segment = value.value("segment", -1);
    out.point = value.value("point", "");
    if (value.value("entity", json()).is_number_integer()) out.entity = value["entity"].get<int>();
    else if (value.value("entity", json()).is_string()) {
      const std::string id = value["entity"].get<std::string>();
      for (int i = 0; i < int(entities_.size()); ++i) {
        if (entities_[i].value("id", "") == id) {
          out.entity = i;
          break;
        }
      }
    }
  }
  return out;
}

QPointF SketchEditor::relationAnchor(Ref ref) const {
  if (ref.entity < 0 || ref.entity >= int(entities_.size())) return {};
  if (!ref.point.empty())
    for (const PointHandle& handle : pointHandles())
      if (handle.entity == ref.entity && handle.field == ref.point) return screen({handle.mm.x(), handle.mm.y()});
  const json& e = entities_[ref.entity];
  const std::string type = e.value("type", "");
  QPointF at;
  if (type == "line") {
    at = (point(e["a"]) + point(e["b"])) * 0.5;
  } else if (type == "point") {
    at = point(e["at"]);
  } else if (type == "circle") {
    const QPointF c = e.contains("center") ? point(e["center"]) : QPointF();
    const double r = e.contains("d") ? number(e, "d") / 2 : number(e, "r");
    at = c + QPointF(r * 0.7, r * 0.7);
  } else if (type == "rectangle") {
    const double w = number(e, "width"), h = number(e, "height");
    QPointF c;
    if (e.contains("center")) c = point(e["center"]);
    else if (e.contains("corner")) c = point(e["corner"]) + QPointF(w / 2, h / 2);
    if (ref.segment >= 0 && ref.segment < 4) {
      const QPointF p[4] = {c + QPointF(-w / 2, -h / 2), c + QPointF(w / 2, -h / 2),
                            c + QPointF(w / 2, h / 2), c + QPointF(-w / 2, h / 2)};
      at = (p[ref.segment] + p[(ref.segment + 1) % 4]) * 0.5;
    } else {
      at = c;
    }
  } else if (type == "polygon") {
    for (const json& p : e["points"]) at += point(p);
    if (!e["points"].empty()) at /= double(e["points"].size());
  } else if (type == "path") {
    at = point(e["start"]);
    if (ref.segment >= 0 && ref.segment < int(e["segments"].size())) {
      const json& segment = e["segments"][ref.segment];
      if (segment.contains("arc")) at = point(segment["arc"]["through"]);
      else {
        const QPointF a = ref.segment == 0 ? point(e["start"])
                                           : point(e["segments"][ref.segment - 1].contains("line")
                                                       ? e["segments"][ref.segment - 1]["line"]
                                                       : e["segments"][ref.segment - 1]["arc"]["to"]);
        at = (a + point(segment["line"])) * 0.5;
      }
    }
  }
  return screen({at.x(), at.y()});
}

void SketchEditor::drawRelations(QPainter& painter) {
  std::map<std::pair<int, int>, int> relationSlots;
  painter.setFont(QFont(painter.font().family(), 10, QFont::Bold));
  for (const json& relation : feature_.value("relations", json::array())) {
    const std::string type = relation.value("type", "");
    if (isDimensionType(type)) continue;  // drawn as dimensions (drawDimensionRelations)
    QString label = type == "touch" || type == "tangent" ? "Touch / tangent" : QString::fromStdString(type);
    if (!label.isEmpty()) label[0] = label[0].toUpper();
    for (const char* key : {"a", "b", "guide"}) {
      if (!relation.contains(key)) continue;
      const Ref ref = relationRef(relation[key]);
      if (ref.entity < 0 || ref.entity >= int(entities_.size())) continue;
      const int slot = relationSlots[{ref.entity, ref.segment}]++;
      QRectF box(0, 0, 20, 20);
      box.moveCenter(relationAnchor(ref) + QPointF(13 + 21 * slot, -13));
      painter.setPen(QPen(QColor("#9aa0a8"), 1));
      painter.setBrush(QColor(28, 29, 32, 225));
      painter.drawRoundedRect(box, 4, 4);
      painter.setPen(QColor("#f0f0ee"));
      painter.drawText(box, Qt::AlignCenter, relationGlyph(type));
      relationMarks_.push_back({box.adjusted(-3, -3, 3, 3), label});
    }
  }
}

// Length / distance / angle dimensions stored as relations: their value at the middle, clickable.
void SketchEditor::drawDimensionRelations(QPainter& painter) {
  const json relations = feature_.value("relations", json::array());
  const cad::Params params = build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{};
  for (int i = 0; i < int(relations.size()); ++i) {
    const json& relation = relations[size_t(i)];
    const std::string type = relation.value("type", "");
    if (!isDimensionType(type)) continue;
    double value = 0;
    try {
      value = cad::evalValue(relation.value("value", json(0)), params, "sketch dimension");
    } catch (const std::exception&) {
      continue;
    }
    const QString path = "relations." + QString::number(i);
    const QPointF offset = labelOffset(path);
    const bool chosen = selectedDimension_ == path;
    const QColor ink = chosen ? QColor("#35e4ff") : theme::t().accent;
    const QString text = type == "angle" ? QString::number(value, 'g', 6) + QString::fromUtf8("\u00b0") : QString::number(value, 'g', 6);
    const Dimension dimension(path, {}, value, -1, -1, Dimension::Kind::Relation);
    const std::optional<DimEnd> ea = dimensionEnd(relation.value("a", json()));
    const std::optional<DimEnd> eb = relation.contains("b") ? dimensionEnd(relation["b"]) : std::nullopt;
    if (type != "distance" || !ea || !eb) {  // a length or an angle: the label by its entities
      const QPointF a = relationAnchor(relationRef(relation.value("a", json())));
      const QPointF b = relation.contains("b") ? relationAnchor(relationRef(relation["b"])) : a;
      if (relation.contains("b")) {
        painter.setPen(QPen(ink, 1, Qt::DashLine));
        painter.drawLine(a, b);
      }
      const QPointF shift = screen({offset.x(), offset.y()}) - screen({0, 0});
      drawDimension(painter, (a + b) * 0.5 + QPointF(0, -14) + shift, text, dimension);
      continue;
    }
    // A distance, as SolidWorks draws it: the dimension line square to the lines (or from a point
    // to its foot on a line), extension lines out to it, arrows, and the value on it.
    auto foot = [](QPointF p, const DimEnd& end) {
      if (end.isPoint) return end.a;
      const QPointF d = unit(end.b - end.a);
      return end.a + d * dot(p - end.a, d);
    };
    QPointF from, to;
    if (ea->isPoint && eb->isPoint) {
      from = ea->a;
      to = eb->a;
    } else if (ea->isPoint) {
      from = ea->a;
      to = foot(from, *eb);
    } else if (eb->isPoint) {
      to = eb->a;
      from = foot(to, *ea);
    } else {  // two parallel lines: across the part where they face each other
      const QPointF d = unit(ea->b - ea->a);
      const double la = length(ea->b - ea->a), t0 = dot(eb->a - ea->a, d), t1 = dot(eb->b - ea->a, d);
      const double lo = std::max(0.0, std::min(t0, t1)), hi = std::min(la, std::max(t0, t1));
      const double t = lo <= hi ? (lo + hi) / 2 : (la / 2 + (t0 + t1) / 2) / 2;
      from = ea->a + d * t;
      to = foot(from, *eb);
    }
    const QPointF middle = (from + to) * 0.5;
    const QPointF span = to - from;
    if (length(span) < 1e-9) {
      drawDimension(painter, screen({middle.x() + offset.x(), middle.y() + offset.y()}), text, dimension);
      continue;
    }
    // The label's offset slides the dimension line along the lines (or sideways for two points).
    const QPointF n(-span.y() / length(span), span.x() / length(span));
    const double side = dot(offset, n);
    const QPointF p0 = from + n * side, p1 = to + n * side, label = middle + offset;
    auto px = [this](QPointF mm) { return screen({mm.x(), mm.y()}); };
    auto nearestOn = [](const DimEnd& end, QPointF p) {
      if (end.isPoint) return end.a;
      const QPointF d = end.b - end.a;
      const double l2 = dot(d, d);
      return end.a + d * (l2 > 1e-12 ? std::clamp(dot(p - end.a, d) / l2, 0.0, 1.0) : 0.0);
    };
    painter.setBrush(Qt::NoBrush);
    for (const auto& [end, tip] : {std::pair{*ea, p0}, std::pair{*eb, p1}}) {  // extension lines
      const QPointF base = px(nearestOn(end, tip)), reach = px(tip);
      if (length(reach - base) < 2) continue;
      painter.setPen(QPen(ink, 1, Qt::SolidLine));
      painter.drawLine(base + unit(reach - base) * 3, reach + unit(reach - base) * 6);
    }
    const QPointF s0 = px(p0), s1 = px(p1), sl = px(label);
    painter.setPen(QPen(ink, chosen ? 1.8 : 1.2, Qt::SolidLine));
    painter.drawLine(s0, s1);
    // The value past an end: the dimension line reaches out to it.
    const QPointF along = unit(s1 - s0);
    const double reach = dot(sl - s0, along), full = length(s1 - s0);
    if (reach < 0) painter.drawLine(s0, s0 + along * reach);
    if (reach > full) painter.drawLine(s1, s0 + along * reach);
    painter.setBrush(ink);
    painter.setPen(Qt::NoPen);
    for (const auto& [tip, back] : {std::pair{s0, along}, std::pair{s1, -along}}) {  // arrowheads
      if (full < 14) continue;
      const QPointF side2(-back.y(), back.x());
      painter.drawPolygon(QPolygonF({tip, tip + back * 8 + side2 * 3, tip + back * 8 - side2 * 3}));
    }
    painter.setBrush(Qt::NoBrush);
    drawDimension(painter, sl, text, dimension);
  }
}

std::optional<SketchEditor::DimEnd> SketchEditor::dimensionEnd(const json& value) const {
  const Ref ref = relationRef(value);
  if (ref.entity < 0 || ref.entity >= int(entities_.size())) return std::nullopt;
  const json& e = entities_[size_t(ref.entity)];
  if (ref.point.empty() && e.value("type", "") == "circle") {  // a circle counts as its center
    try {
      const QPointF c = e.contains("center") ? point(e["center"]) : QPointF();
      return DimEnd{c, c, true};
    } catch (const std::exception&) {
      return std::nullopt;
    }
  }
  const QVector<QPointF> piece = piecePoints(ref);
  if (piece.size() == 1) return DimEnd{piece[0], piece[0], true};
  if (piece.size() == 2) return DimEnd{piece[0], piece[1], false};
  return std::nullopt;
}

QPointF SketchEditor::labelOffset(const QString& path) const {
  const QStringList parts = path.split('.');
  const json* stored = nullptr;  // points into feature_ / entities_ (never into a copy)
  if (parts.size() == 2 && parts[0] == "relations") {
    const auto relations = feature_.find("relations");
    const int i = parts[1].toInt();
    if (relations != feature_.end() && relations->is_array() && i >= 0 && i < int(relations->size()) &&
        (*relations)[size_t(i)].contains("label"))
      stored = &(*relations)[size_t(i)]["label"];
  } else if (parts.size() == 3 && parts[0] == "entities") {
    const int i = parts[1].toInt();
    if (i >= 0 && i < int(entities_.size())) {
      const auto labels = entities_[size_t(i)].find("labels");
      if (labels != entities_[size_t(i)].end() && labels->is_object()) {
        const auto it = labels->find(parts[2].toStdString());
        if (it != labels->end()) stored = &*it;
      }
    }
  }
  if (!stored || !stored->is_array() || stored->size() != 2 || !(*stored)[0].is_number() || !(*stored)[1].is_number()) return {};
  return {(*stored)[0].get<double>(), (*stored)[1].get<double>()};
}

void SketchEditor::setLabelOffset(json& feature, const QString& path, QPointF offset) {
  const QStringList parts = path.split('.');
  const json xy = json::array({std::round(offset.x() * 1000) / 1000, std::round(offset.y() * 1000) / 1000});
  if (parts.size() == 2 && parts[0] == "relations") {
    const int i = parts[1].toInt();
    if (feature.contains("relations") && i >= 0 && i < int(feature["relations"].size())) feature["relations"][size_t(i)]["label"] = xy;
  } else if (parts.size() == 3 && parts[0] == "entities") {
    const int i = parts[1].toInt();
    if (feature.contains("entities") && i >= 0 && i < int(feature["entities"].size()))
      feature["entities"][size_t(i)]["labels"][parts[2].toStdString()] = xy;
  }
}

QList<QPair<QString, QPointF>> SketchEditor::dimensionLabels() const {
  QList<QPair<QString, QPointF>> out;
  for (const Dimension& d : dimensions_)
    if (d.shown && !d.key.isEmpty()) out << qMakePair(d.key, local(d.hit.center()));
  return out;
}

bool SketchEditor::deleteDimension(const QString& path) {
  const QStringList parts = path.split('.');
  json next = feature_;
  ensureEntityIds(next);
  if (next.contains("relations") && next["relations"].is_array()) upgradeRelationRefs(next);
  QString label;
  if (parts.size() == 2 && parts[0] == "relations") {
    const int i = parts[1].toInt();
    if (!next.contains("relations") || i < 0 || i >= int(next["relations"].size())) return false;
    const json gone = next["relations"][size_t(i)];
    next["relations"].erase(size_t(i));
    // A model edge or point projected only for this dimension goes with it.
    std::set<std::string> used;
    for (const json& relation : next["relations"])
      for (const char* key : {"a", "b", "guide"})
        if (relation.contains(key) && relation[key].is_object() && relation[key].value("entity", json()).is_string())
          used.insert(relation[key]["entity"].get<std::string>());
    for (const char* key : {"a", "b"}) {
      if (!gone.contains(key) || !gone[key].is_object() || !gone[key].value("entity", json()).is_string()) continue;
      const std::string id = gone[key]["entity"].get<std::string>();
      if (used.count(id)) continue;
      json& entities = next["entities"];
      for (size_t k = 0; k < entities.size(); ++k)
        if (entities[k].value("id", "") == id && entities[k].value("converted", false) && entities[k].value("construction", false)) {
          entities.erase(k);
          break;
        }
    }
    label = "Delete dimension";
  } else if (parts.size() == 3 && parts[0] == "entities") {
    // An entity's own number (a rectangle's width, a circle's diameter): it becomes free, as an
    // undimensioned value is in SolidWorks; the shape stays where it is.
    const int i = parts[1].toInt();
    if (i < 0 || i >= int(next["entities"].size())) return false;
    json& e = next["entities"][size_t(i)];
    const std::string field = parts[2].toStdString();
    const std::vector<std::string> fields = field == "length" ? std::vector<std::string>{"a", "b"} : std::vector<std::string>{field};
    if (e.contains("free") && e["free"].is_boolean() && e["free"].get<bool>()) return false;
    if (!e.contains("free") || !e["free"].is_array()) e["free"] = json::array();
    for (const std::string& f : fields)
      if (std::find(e["free"].begin(), e["free"].end(), json(f)) == e["free"].end()) e["free"].push_back(f);
    if (e.contains("labels") && e["labels"].is_object()) e["labels"].erase(field);
    label = "Delete dimension";
  } else {
    return false;
  }
  selectedDimension_.clear();
  closeValueBox();
  const std::string id = feature_.value("id", "");
  json ops = json::array({{{"op", "set"}, {"id", id}, {"path", "entities"}, {"value", next["entities"]}}});
  if (next.contains("relations")) ops.push_back({{"op", "set"}, {"id", id}, {"path", "relations"}, {"value", next["relations"]}});
  emitFeature(next, ops, label);
  notice_ = "Dimension deleted";
  return true;
}

void SketchEditor::render(QPainter& painter, const QSize& size) {
  if (!isVisible() || width() <= 0 || height() <= 0) return;
  painter.save();
  painter.scale(double(size.width()) / width(), double(size.height()) / height());
  draw(painter);
  if (toolbarVisible_) bar_->render(&painter, bar_->pos());
  painter.restore();
}

void SketchEditor::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  // Windows sends clicks on fully transparent pixels of a see-through window to the window below
  // (the 3D view, which then selects faces): an almost invisible fill keeps every click here.
  painter.setCompositionMode(QPainter::CompositionMode_Source);
  painter.fillRect(rect(), QColor(0, 0, 0, 1));
  painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
  draw(painter);
}

void SketchEditor::syncGeometry() {
  setGeometry(QRect(viewer_->mapToGlobal(QPoint(0, 0)), viewer_->size()));
  bar_->adjustSize();
  bar_->move(8, 8);
}

bool SketchEditor::eventFilter(QObject* watched, QEvent* event) {
  if ((watched == viewer_ || watched == viewer_->window()) &&
      (event->type() == QEvent::Move || event->type() == QEvent::Resize)) {
    syncGeometry();
  }
  if (watched == viewer_ && event->type() == QEvent::Hide) hide();
  if (watched == viewer_ && event->type() == QEvent::Show && !feature_.empty()) {
    syncGeometry();
    show();
  }
  return QWidget::eventFilter(watched, event);
}

int SketchEditor::dimensionAt(QPointF px) const {
  for (int i = 0; i < int(dimensions_.size()); ++i)
    if (dimensions_[size_t(i)].shown && dimensions_[size_t(i)].hit.contains(px)) return i;
  return -1;
}

SketchEditor::Ref SketchEditor::entityAt(QPointF px) const {
  Ref best;
  double distance = 9;
  auto consider = [&best, &distance, px](Ref ref, QPointF a, QPointF b) {
    const double d = segmentDistance(px, a, b);
    if (d < distance) { distance = d; best = ref; }
  };
  for (int i = 0; i < int(entities_.size()); ++i) {
    const json& e = entities_[i];
    const std::string type = e.value("type", "");
    if (type == "line") {
      consider({i, -1}, screen({point(e["a"]).x(), point(e["a"]).y()}), screen({point(e["b"]).x(), point(e["b"]).y()}));
    } else if (type == "point") {
      const QPointF p = screen({point(e["at"]).x(), point(e["at"]).y()});
      consider({i, -1}, p, p);
    } else if (type == "rectangle") {
      const double w = number(e, "width"), h = number(e, "height");
      QPointF c;
      if (e.contains("center")) c = point(e["center"]);
      else if (e.contains("corner")) c = point(e["corner"]) + QPointF(w / 2, h / 2);
      const QPointF p[4] = {c + QPointF(-w / 2, -h / 2), c + QPointF(w / 2, -h / 2),
                            c + QPointF(w / 2, h / 2), c + QPointF(-w / 2, h / 2)};
      for (int s = 0; s < 4; ++s)
        consider({i, s}, screen({p[s].x(), p[s].y()}), screen({p[(s + 1) % 4].x(), p[(s + 1) % 4].y()}));
    } else if (type == "circle") {
      const QPointF c = e.contains("center") ? point(e["center"]) : QPointF();
      const double r = e.contains("d") ? number(e, "d") / 2 : number(e, "r");
      QVector<QPointF> points;
      for (int k = 0; k <= 48; ++k) points << c + QPointF(std::cos(2 * M_PI * k / 48), std::sin(2 * M_PI * k / 48)) * r;
      for (int k = 0; k + 1 < points.size(); ++k)
        consider({i, -1}, screen({points[k].x(), points[k].y()}), screen({points[k + 1].x(), points[k + 1].y()}));
    } else if (type == "polygon") {
      const json& points = e["points"];
      for (int s = 0; s < int(points.size()); ++s) {
        const QPointF a = point(points[s]), b = point(points[(s + 1) % int(points.size())]);
        consider({i, -1}, screen({a.x(), a.y()}), screen({b.x(), b.y()}));
      }
    } else if (type == "path") {
      QPointF a = point(e["start"]);
      for (int s = 0; s < int(e["segments"].size()); ++s) {
        const json& segment = e["segments"][s];
        const bool straight = segment.contains("line");
        const QPointF b = point(straight ? segment["line"] : segment["arc"]["to"]);
        QVector<QPointF> points = straight ? QVector<QPointF>{a, b} : arcPoints(a, point(segment["arc"]["through"]), b);
        for (int k = 0; k + 1 < points.size(); ++k)
          consider({i, straight ? s : -1}, screen({points[k].x(), points[k].y()}), screen({points[k + 1].x(), points[k + 1].y()}));
        a = b;
      }
    }
  }
  return best;
}

void SketchEditor::mousePressEvent(QMouseEvent* event) {
  setFocus();
  if (event->button() == Qt::MiddleButton || event->button() == Qt::RightButton) {
    QApplication::sendEvent(viewer_, event);
    return;
  }
  if (event->button() != Qt::LeftButton) return;
  // The keyboard asked directly too: this tool window is not always the active one, and then a
  // click's own modifiers can miss a held Ctrl.
  pressMods_ = event->modifiers() | QGuiApplication::queryKeyboardModifiers();
  pressAt(event->position());
  pressMods_ = {};
}

void SketchEditor::clickAt(double x, double y, Qt::KeyboardModifiers modifiers) {
  pressMods_ = modifiers;
  clickAt(x, y);
  pressMods_ = {};
}

void SketchEditor::clickAt(double x, double y) {
  hover_ = QPointF(x, y);
  hasHover_ = true;
  exactClick_ = true;
  pressAt(screen({x, y}));
  exactClick_ = false;
}

// Inferencing, as in SolidWorks: the cursor snaps to points nearby (ends, centers, the origin,
// the chain's start), else lines up horizontally or vertically with the last point.
SketchEditor::Snap SketchEditor::snap(QPointF px) const {
  Snap out{exactClick_ ? hover_ : local(px), ""};
  double best = exactClick_ ? 0.5 : 10;
  auto consider = [&](QPointF mm, const char* kind) {
    const double d = length(screen({mm.x(), mm.y()}) - px);
    if (d < best) {
      best = d;
      out = {mm, kind};
    }
  };
  consider({0, 0}, "origin");
  for (const PointHandle& handle : pointHandles()) {
    if (handle.field.find(".through") != std::string::npos) continue;
    consider(handle.mm, handle.field == "center" ? "center" : "endpoint");
  }
  for (int i = 0; i < int(entities_.size()); ++i) {
    const json& e = entities_[size_t(i)];
    if (e.value("type", "") != "rectangle") continue;
    const double w = number(e, "width"), h = number(e, "height");
    QPointF c;
    if (e.contains("center")) c = point(e["center"]);
    else if (e.contains("corner")) c = point(e["corner"]) + QPointF(w / 2, h / 2);
    for (QPointF corner : {QPointF(-w, -h), QPointF(w, -h), QPointF(w, h), QPointF(-w, h)}) consider(c + corner / 2, "endpoint");
  }
  for (int k = 1; k < drawing_.size(); ++k) consider(drawing_[k], "endpoint");
  if (!drawing_.isEmpty()) consider(drawing_.first(), tool_ == "line" && drawing_.size() >= 2 ? "start" : "endpoint");
  if (!out.kind.isEmpty() || drawing_.isEmpty()) return out;
  const QPointF last = drawing_.last();
  const double scale = length(screen({1, 0}) - screen({0, 0}));  // px per mm
  if (scale <= 1e-9) return out;
  if (std::abs(out.mm.y() - last.y()) * scale < 7 && std::abs(out.mm.x() - last.x()) * scale > 7) out = {{out.mm.x(), last.y()}, "horizontal"};
  else if (std::abs(out.mm.x() - last.x()) * scale < 7 && std::abs(out.mm.y() - last.y()) * scale > 7) out = {{last.x(), out.mm.y()}, "vertical"};
  return out;
}

void SketchEditor::pressAt(QPointF px) {
  lastPressPx_ = px;
  if (valueBox_ && valueBox_->isVisible()) closeValueBox();  // a click elsewhere: as Esc
  static const QSet<QString> drawingTools = {"line", "centerline", "rectangle", "center-rectangle", "circle",
                                             "arc", "slot", "polygon", "point", "tangent-arc"};
  if (drawingTools.contains(tool_)) {
    hoverSnap_ = snap(px);
    addPoint(hoverSnap_.mm);
    return;
  }
  if (tool_ == "convert") {
    QString what;
    const auto entities = viewer_->convertAt(viewer_->mapFromGlobal(mapToGlobal(px.toPoint())), frame(), &what);
    if (entities.empty()) { notice_ = "Convert Entities: click a face or an edge of the model"; update(); return; }
    commitEntities(entities, -1, "Convert Entities");
    notice_ = QString("Converted the %1 (%2 entities) · click another, or Esc").arg(what).arg(entities.size());
    update();
    return;
  }
  if (tool_ == "offset" && entityAt(px).entity < 0) {  // Offset Entities on the model: its edges, offset
    QString what;
    const auto entities = viewer_->convertAt(viewer_->mapFromGlobal(mapToGlobal(px.toPoint())), frame(), &what);
    if (!entities.empty()) {
      bool ok = false;
      const double d = offsetDistance_ ? *offsetDistance_ : QInputDialog::getDouble(this, "Offset Entities", "Distance (mm, negative: inward):", 2, -1e6, 1e6, 3, &ok);
      if (!offsetDistance_ && !ok) return;
      const sketchtools::Eval eval{[this](const json& v) { return point(v); }, [this](const json& e, const char* key) { return number(e, key); }};
      std::vector<json> moved;
      QString why;
      for (const json& e : entities)
        if (auto o = sketchtools::offset(e, d, eval, &why)) { (*o)["converted"] = true; moved.push_back(*o); }
      if (moved.empty()) { notice_ = why.isEmpty() ? "Could not offset that" : why; update(); return; }
      commitEntities(moved, -1, "Offset Entities");
      return;
    }
  }
  if (tool_ == "trim" || tool_ == "extend" || tool_ == "offset" || tool_ == "sketch-fillet" || tool_ == "sketch-chamfer" || tool_ == "mirror") {
    editEntityTool(px);
    return;
  }
  if (tool_ == "select") {
    const int dimension = dimensionAt(px);
    if (dimension >= 0) {  // select it; a drag moves its label, a double-click edits it
      const Dimension& d = dimensions_[size_t(dimension)];
      selectedDimension_ = d.key;
      multi_.clear();
      selected_ = {};
      updateRelationBar();
      if (!d.key.isEmpty()) {
        labelDrag_ = dimension;
        labelMoved_ = false;
        labelFrom_ = local(px);
        labelBase_ = labelOffset(d.key);
        pressPx_ = px;
      }
      notice_ = d.key.isEmpty() ? "Double-click to change the value"
                                : "Drag to move the dimension · double-click to change it · Delete removes it";
      update();
      return;
    }
    selectedDimension_.clear();
    Ref hit = pointRefAt(px);
    if (hit.entity < 0) hit = entityAt(px);
    if (relateMode_ || (pressMods_ & (Qt::ControlModifier | Qt::ShiftModifier))) {  // add to (or take out of) the selection
      if (hit.entity >= 0) {
        if (multi_.contains(hit)) multi_.removeAll(hit);
        else multi_ << hit;
      }
      selected_ = multi_.isEmpty() ? Ref{} : multi_.last();
      notice_ = hint();
      updateRelationBar();
      update();
      return;
    }
    multi_.clear();
    if (hit.entity >= 0) multi_ << hit;
    selected_ = hit;
    // A rectangle's other corners resize it (the point handles only hold its anchor corner).
    if (startBodyDrag(px)) {
      if (!hit.point.empty()) selected_ = hit;
      multi_ = {selected_};
    } else {
      for (const PointHandle& handle : pointHandles())
        if (length(screen({handle.mm.x(), handle.mm.y()}) - px) <= 8 && startDrag(handle)) break;
    }
    notice_ = hint();
    updateRelationBar();
    update();
    return;
  }
  if (tool_ == "dimension") {
    Ref ref = pointRefAt(px);
    if (ref.entity < 0) ref = entityAt(px);
    hoverRef_ = ref;
    modelHover_ = ref.entity < 0 ? modelReferenceAt(px) : json(nullptr);
    if (ref.entity >= 0 && !modelPick_.is_null()) {
      dimensionToModel(ref, modelPick_);
      return;
    }
    if (!modelHover_.is_null()) {
      if (picked_.isEmpty()) {
        modelPick_ = modelHover_;
        notice_ = hint();
        update();
      } else dimensionToModel(picked_.first(), modelHover_);
      return;
    }
    if (ref.entity < 0) {
      if (picked_.size() == 1) finishDimension();
      update();
      return;
    }
    if (!picked_.empty() && picked_.back() == ref) return;
    picked_ << ref;
    notice_ = hint();
    if (picked_.size() == 2) finishDimension();
    update();
    return;
  }
  const Ref ref = entityAt(px);
  if (ref.entity < 0) { notice_ = "Select a sketch entity"; update(); return; }
  if (!picked_.empty() && picked_.back() == ref) return;
  picked_ << ref;
  if ((tool_ == "symmetric" && picked_.size() == 3) || (tool_ != "symmetric" && picked_.size() == 2)) finishRelation();
  update();
}

void SketchEditor::mouseMoveEvent(QMouseEvent* event) {
  if (event->buttons() & (Qt::MiddleButton | Qt::RightButton)) {
    QApplication::sendEvent(viewer_, event);
    return;
  }
  hover_ = local(event->position());
  hasHover_ = true;
  if (labelDrag_ >= 0 && (event->buttons() & Qt::LeftButton)) {  // a dimension's label follows the mouse
    if (!labelMoved_ && length(event->position() - pressPx_) <= 3) return;
    labelMoved_ = true;
    setLabelOffset(feature_, selectedDimension_, labelBase_ + (hover_ - labelFrom_));
    entities_ = feature_.value("entities", json::array());
    update();
    return;
  }
  hoverSnap_ = tool_ == "select" ? Snap{hover_, ""} : snap(event->position());
  if (!(event->buttons() & Qt::LeftButton)) {
    hoverRef_ = pointRefAt(event->position());
    if (hoverRef_.entity < 0) hoverRef_ = entityAt(event->position());
    if (tool_ == "dimension") modelHover_ = hoverRef_.entity < 0 ? modelReferenceAt(event->position()) : json(nullptr);
  }
  if (bodyArmed_ && !bodyDrag_ && (event->buttons() & Qt::LeftButton) && length(event->position() - pressPx_) > 3) {
    bodyDrag_ = true;
    dragMoved_ = false;
    dragBase_ = entities_;
  }
  if (bodyDrag_) {
    bodyDragTo(hover_);
    return;
  }
  if (dragging_) {
    dragTo(hover_);
    return;
  }
  const RelationMark* hovered = nullptr;
  if (relationsVisible_) {
    for (const RelationMark& mark : relationMarks_) {
      if (mark.hit.contains(event->position())) {
        hovered = &mark;
        break;
      }
    }
  }
  if (hovered) QToolTip::showText(event->globalPosition().toPoint(), hovered->label, this);
  else QToolTip::hideText();
  update();
}

void SketchEditor::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::MiddleButton || event->button() == Qt::RightButton) QApplication::sendEvent(viewer_, event);
  if (event->button() == Qt::LeftButton && labelDrag_ >= 0) {
    const bool moved = labelMoved_;
    labelDrag_ = -1;
    labelMoved_ = false;
    if (moved) {  // one undo step for the whole drag
      const std::string id = feature_.value("id", "");
      const bool relation = selectedDimension_.startsWith("relations.");
      const char* path = relation ? "relations" : "entities";
      emitFeature(feature_, {{"op", "set"}, {"id", id}, {"path", path}, {"value", feature_[path]}}, "Move dimension");
    }
    return;
  }
  if (event->button() == Qt::LeftButton && dragging_) finishDrag();
  if (event->button() == Qt::LeftButton && (bodyArmed_ || bodyDrag_)) {
    const bool moved = bodyDrag_;
    bodyArmed_ = bodyDrag_ = false;
    if (moved) finishDrag();
  }
}

namespace {
// Whether a value of a hand-sketched entity may move (see "free" in engine/src/sketchanalysis.cpp).
bool freeField(const json& e, const std::string& field) {
  const auto it = e.find("free");
  if (it == e.end()) return false;
  if (it->is_boolean()) return it->get<bool>();
  if (!it->is_array()) return false;
  for (const json& item : *it)
    if (item.is_string() && item.get<std::string>() == field) return true;
  return false;
}
}  // namespace

bool SketchEditor::startBodyDrag(QPointF px) {
  bodyArmed_ = bodyDrag_ = false;
  rectMask_ = 0;
  bodySegment_ = -1;
  // A rectangle corner first: it is a point, and points win over the sides they end.
  for (int i = 0; i < int(entities_.size()); ++i) {
    const json& e = entities_[size_t(i)];
    if (e.value("type", "") != "rectangle") continue;
    const double w = number(e, "width"), h = number(e, "height");
    const QPointF lo = e.contains("center") ? point(e["center"]) - QPointF(w / 2, h / 2) : e.contains("corner") ? point(e["corner"]) : QPointF();
    const int masks[4] = {1 | 4, 2 | 4, 2 | 8, 1 | 8};
    const QPointF corners[4] = {lo, lo + QPointF(w, 0), lo + QPointF(w, h), lo + QPointF(0, h)};
    for (int k = 0; k < 4; ++k) {
      if (length(screen({corners[k].x(), corners[k].y()}) - px) > 8) continue;
      if (k == 0 && e.contains("corner")) return false;  // the anchor: the point drag moves the rectangle
      bodyEntity_ = i;
      rectMask_ = masks[k];
    }
    if (rectMask_) break;
  }
  if (!rectMask_) {
    // On a point of another entity: that is the point drag's.
    for (const PointHandle& handle : pointHandles())
      if (length(screen({handle.mm.x(), handle.mm.y()}) - px) <= 8) return false;
    const Ref ref = entityAt(px);
    if (ref.entity < 0) return false;
    const json& e = entities_[size_t(ref.entity)];
    const std::string type = e.value("type", "");
    bodyEntity_ = ref.entity;
    bodySegment_ = ref.segment;
    if (type == "rectangle") rectMask_ = ref.segment == 0 ? 4 : ref.segment == 1 ? 2 : ref.segment == 2 ? 8 : ref.segment == 3 ? 1 : 0;
    if (type == "rectangle" && !rectMask_) return false;
    selected_ = ref;
  } else {
    selected_ = {bodyEntity_, -1, {}};
  }
  const json& e = entities_[size_t(bodyEntity_)];
  bool free = false;
  for (const std::string& field : valueFields(e)) free = free || freeField(e, field);
  if (!free) {
    notice_ = "This is set by its dimensions: double-click a dimension to change it";
    return false;
  }
  bodyArmed_ = true;
  bodyFrom_ = local(px);
  pressPx_ = px;
  return true;
}

void SketchEditor::bodyDragTo(QPointF mm) {
  if (bodyEntity_ < 0 || bodyEntity_ >= int(dragBase_.size())) return;
  json next = dragBase_;
  json& e = next[size_t(bodyEntity_)];
  const std::string type = e.value("type", "");
  const QPointF d = mm - bodyFrom_;
  auto xy = [](QPointF p) { return json::array({p.x(), p.y()}); };
  auto canMove = [&](const std::string& field) { return freeField(e, field); };
  auto shift = [&](json& value, const std::string& field) {
    if (canMove(field)) value = xy(point(value) + d);
  };
  if (type == "rectangle") {
    const double w = number(e, "width"), h = number(e, "height");
    const bool centered = e.contains("center");
    QPointF lo = centered ? point(e["center"]) - QPointF(w / 2, h / 2) : point(e["corner"]);
    QPointF hi = lo + QPointF(w, h);
    if (rectMask_ & 1) lo.setX(lo.x() + d.x());
    if (rectMask_ & 2) hi.setX(hi.x() + d.x());
    if (rectMask_ & 4) lo.setY(lo.y() + d.y());
    if (rectMask_ & 8) hi.setY(hi.y() + d.y());
    const QPointF a(std::min(lo.x(), hi.x()), std::min(lo.y(), hi.y())), b(std::max(lo.x(), hi.x()), std::max(lo.y(), hi.y()));
    if (b.x() - a.x() < 1e-3 || b.y() - a.y() < 1e-3) return;
    const std::string at = centered ? "center" : "corner";
    const bool widthChanges = rectMask_ & 3, heightChanges = rectMask_ & 12;
    if ((widthChanges && !canMove("width")) || (heightChanges && !canMove("height"))) {
      notice_ = "That side is set by a dimension: click it to change the number";
      update();
      return;
    }
    if (((rectMask_ & 1) || (rectMask_ & 4) || centered) && !canMove(at)) return;
    e["width"] = b.x() - a.x();
    e["height"] = b.y() - a.y();
    e[at] = xy(centered ? (a + b) / 2 : a);
  } else if (type == "circle") {
    const QPointF c = e.contains("center") ? point(e["center"]) : QPointF();
    const double r = length(mm - c);
    const std::string field = e.contains("d") ? "d" : "r";
    if (!canMove(field) || r < 1e-3) return;
    e[field] = field == "d" ? 2 * r : r;
  } else if (type == "line") {
    shift(e["a"], "a");
    shift(e["b"], "b");
  } else if (type == "point") {
    shift(e["at"], "at");
  } else if (type == "polygon") {
    for (size_t k = 0; k < e["points"].size(); ++k) shift(e["points"][k], "points." + std::to_string(k));
  } else if (type == "path") {
    json& segments = e["segments"];
    auto end = [&](int k) -> std::pair<json*, std::string> {  // the point a segment ends at
      if (k < 0) return {&e["start"], "start"};
      const std::string prefix = "segments." + std::to_string(k);
      if (segments[size_t(k)].contains("line")) return {&segments[size_t(k)]["line"], prefix + ".line"};
      return {&segments[size_t(k)]["arc"]["to"], prefix + ".arc.to"};
    };
    if (bodySegment_ >= 0 && bodySegment_ < int(segments.size()) && segments[size_t(bodySegment_)].contains("line")) {
      // One straight piece of a chain: its two ends move, the neighbours stretch.
      auto [from, fromField] = end(bodySegment_ - 1);
      auto [to, toField] = end(bodySegment_);
      shift(*from, fromField);
      shift(*to, toField);
      // A closed chain's first point is also its last one.
      if (bodySegment_ == 0 && !e.value("open", true) && !segments.empty()) {
        auto [last, lastField] = end(int(segments.size()) - 1);
        if (length(point(*last) - point(dragBase_[size_t(bodyEntity_)]["start"])) < 1e-9) shift(*last, lastField);
      }
    } else {  // an arc: the whole chain moves
      shift(e["start"], "start");
      for (size_t k = 0; k < segments.size(); ++k) {
        const std::string prefix = "segments." + std::to_string(k);
        if (segments[k].contains("line")) shift(segments[k]["line"], prefix + ".line");
        else {
          shift(segments[k]["arc"]["through"], prefix + ".arc.through");
          shift(segments[k]["arc"]["to"], prefix + ".arc.to");
        }
      }
    }
  } else {
    return;
  }
  const cad::Params params = build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{};
  try {
    const cad::SketchSolve s = cad::solveSketch(next, feature_.value("relations", json()), params);
    if (!s.solved) return;  // the relations cannot follow there
    entities_ = next;
    dragMoved_ = true;
    definition_ = cad::analyzeSketchDefinition(entities_, feature_.value("relations", json()), params);
    definitionValid_ = true;
  } catch (const std::exception&) {
    return;
  }
  update();
}

void SketchEditor::dragFromTo(double x0, double y0, double x1, double y1) {
  const QPointF from = screen({x0, y0}), to = screen({x1, y1});
  QMouseEvent press(QEvent::MouseButtonPress, from, mapToGlobal(from), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(this, &press);
  for (int k = 1; k <= 4; ++k) {
    const QPointF at = from + (to - from) * (k / 4.0);
    QMouseEvent move(QEvent::MouseMove, at, mapToGlobal(at), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(this, &move);
  }
  QMouseEvent release(QEvent::MouseButtonRelease, to, mapToGlobal(to), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(this, &release);
}

bool SketchEditor::deleteSelected() {
  if (!selectedDimension_.isEmpty()) return deleteDimension(selectedDimension_);
  if (multi_.size() > 1) {
    // Several picked: each whole entity goes (from the last, so the earlier numbers hold).
    std::set<int> gone;
    for (const Ref& r : multi_)
      if (r.entity >= 0 && r.entity < int(entities_.size())) gone.insert(r.entity);
    multi_.clear();
    selected_ = {};
    updateRelationBar();
    if (gone.empty()) return false;
    json next = feature_;
    ensureEntityIds(next);
    const bool hasRelations = next.contains("relations") && next["relations"].is_array();
    if (hasRelations) upgradeRelationRefs(next);
    json kept = json::array();
    std::set<std::string> ids;
    for (int i = 0; i < int(next["entities"].size()); ++i)
      if (!gone.count(i)) {
        kept.push_back(next["entities"][size_t(i)]);
        ids.insert(next["entities"][size_t(i)].value("id", ""));
      }
    next["entities"] = kept;
    json ops = json::array({{{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "entities"}, {"value", kept}}});
    if (hasRelations) {  // relations that named what went go with it
      json relations = json::array();
      for (const json& relation : next["relations"]) {
        bool ok = true;
        for (const char* key : {"a", "b", "guide"})
          if (relation.contains(key) && relation[key].is_object() && relation[key].value("entity", json()).is_string())
            ok = ok && ids.count(relation[key]["entity"].get<std::string>());
        if (ok) relations.push_back(relation);
      }
      next["relations"] = relations;
      ops.push_back({{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "relations"}, {"value", relations}});
    }
    emitFeature(next, ops, "Delete sketch geometry");
    notice_ = hint();
    return true;
  }
  if (selected_.entity < 0 || selected_.entity >= int(entities_.size())) return false;
  const json& e = entities_[size_t(selected_.entity)];
  const std::string type = e.value("type", "");
  const int s = selected_.segment;
  auto xy = [](QPointF p) { return json::array({p.x(), p.y()}); };
  std::vector<json> rest;  // what stays in its place
  if (type == "rectangle" && s >= 0 && s < 4) {
    // One side: the other three stay, as a chain of lines (as SolidWorks does).
    const double w = number(e, "width"), h = number(e, "height");
    const QPointF lo = e.contains("center") ? point(e["center"]) - QPointF(w / 2, h / 2) : point(e["corner"]);
    const QPointF p[4] = {lo, lo + QPointF(w, 0), lo + QPointF(w, h), lo + QPointF(0, h)};
    json chain = {{"type", "path"}, {"open", true}, {"start", xy(p[(s + 1) % 4])}, {"segments", json::array()}, {"free", true}};
    for (int k = 2; k <= 4; ++k) chain["segments"].push_back({{"line", xy(p[(s + k) % 4])}});
    if (e.value("construction", false)) chain["construction"] = true;
    rest.push_back(chain);
  } else if (type == "path" && s >= 0 && s < int(e["segments"].size())) {
    // One piece of a chain: the pieces before and after it stay, each a chain of its own (a closed
    // chain opens there instead).
    const json& segments = e["segments"];
    auto endOf = [&](int k) { return k < 0 ? e["start"] : segments[size_t(k)].contains("line") ? segments[size_t(k)]["line"] : segments[size_t(k)]["arc"]["to"]; };
    auto piece = [&](const json& start, const std::vector<json>& parts) {
      json out = e;
      out.erase("id");
      out["open"] = true;
      out["start"] = start;
      out["segments"] = parts;
      out["free"] = true;
      return out;
    };
    std::vector<json> before(segments.begin(), segments.begin() + s), after(segments.begin() + s + 1, segments.end());
    const bool closed = !e.value("open", true);
    if (closed) {
      std::vector<json> around = after;
      if (length(point(endOf(int(segments.size()) - 1)) - point(e["start"])) > 1e-9) around.push_back({{"line", e["start"]}});
      around.insert(around.end(), before.begin(), before.end());
      if (!around.empty()) rest.push_back(piece(endOf(s), around));
    } else {
      if (!before.empty()) rest.push_back(piece(e["start"], before));
      if (!after.empty()) rest.push_back(piece(endOf(s), after));
    }
  }
  const int index = selected_.entity;
  selected_ = {};
  commitEntities(rest, index, "Delete sketch geometry");
  notice_ = hint();
  update();
  return true;
}

std::vector<SketchEditor::PointHandle> SketchEditor::pointHandles() const {
  std::vector<PointHandle> out;
  for (int i = 0; i < int(entities_.size()); ++i) {
    const json& e = entities_[size_t(i)];
    auto add = [&](const std::string& field, const json& value) {
      try {
        out.push_back({i, field, point(value)});
      } catch (const std::exception&) {
      }
    };
    const std::string type = e.value("type", "");
    if (type == "line") {
      add("a", e["a"]);
      add("b", e["b"]);
    } else if (type == "point") {
      add("at", e["at"]);
    } else if (type == "circle" && e.contains("center")) {
      add("center", e["center"]);
    } else if (type == "rectangle") {
      if (e.contains("center")) add("center", e["center"]);
      else if (e.contains("corner")) add("corner", e["corner"]);
    } else if (type == "polygon") {
      for (size_t k = 0; k < e["points"].size(); ++k) add("points." + std::to_string(k), e["points"][k]);
    } else if (type == "path") {
      add("start", e["start"]);
      for (size_t k = 0; k < e["segments"].size(); ++k) {
        const json& segment = e["segments"][k];
        const std::string prefix = "segments." + std::to_string(k);
        if (segment.contains("line")) add(prefix + ".line", segment["line"]);
        else {
          add(prefix + ".arc.through", segment["arc"]["through"]);
          add(prefix + ".arc.to", segment["arc"]["to"]);
        }
      }
    }
  }
  return out;
}

bool SketchEditor::startDrag(const PointHandle& handle) {
  // Only a point with a free coordinate moves; the solver says so without moving anything.
  json probe = entities_;
  const cad::SketchDrag at{handle.entity, handle.field, handle.mm.x(), handle.mm.y()};
  try {
    const cad::SketchSolve s = cad::solveSketch(probe, feature_.value("relations", json()), build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{}, &at);
    if (!s.message.empty() && !s.moved) {
      notice_ = QString::fromStdString(s.message);
      update();
      return false;
    }
  } catch (const std::exception&) {
    return false;
  }
  dragging_ = true;
  dragMoved_ = false;
  drag_ = handle;
  dragBase_ = entities_;
  return true;
}

void SketchEditor::dragTo(QPointF mm) {
  json next = dragBase_;
  const cad::SketchDrag at{drag_.entity, drag_.field, mm.x(), mm.y()};
  const cad::Params params = build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{};
  try {
    const cad::SketchSolve s = cad::solveSketch(next, feature_.value("relations", json()), params, &at);
    if (!s.solved) return;  // the cursor is somewhere the relations cannot follow
    entities_ = next;
    dragMoved_ = true;
    definition_ = cad::analyzeSketchDefinition(entities_, feature_.value("relations", json()), params);
    definitionValid_ = true;
  } catch (const std::exception&) {
    return;
  }
  update();
}

void SketchEditor::finishDrag() {
  dragging_ = false;
  if (!dragMoved_) return;
  json next = feature_;
  next["entities"] = entities_;
  emitFeature(next, {{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "entities"}, {"value", next["entities"]}},
              "Drag sketch geometry");
}

// Use the same projection as Convert Entities, but only take the nearest
// straight segment or point. Never turn a face interior into a dimension.
json SketchEditor::modelReferenceAt(QPointF px) const {
  if (!hasFrame_) return nullptr;
  auto at = [this](QPointF p) { return screen({p.x(), p.y()}); };
  auto fixedPoint = [](QPointF p) -> json {
    return {{"type", "point"}, {"at", {p.x(), p.y()}}, {"construction", true}, {"converted", true}};
  };
  if (length(px - at({})) <= 8) return fixedPoint({});
  json best = nullptr;
  double nearest = 8;
  QString what;
  for (const auto& e : viewer_->convertAt(px, frame(), &what)) {
    if (e.value("type", "") == "circle") {
      const QPointF c = point(e.at("center"));
      const double radius = length(at(c + QPointF(number(e, "r"), 0)) - at(c));
      const double d = length(px - at(c));
      if (std::min(d, std::abs(d - radius)) < nearest) {
        nearest = std::min(d, std::abs(d - radius));
        best = fixedPoint(c);
      }
    } else if (e.value("type", "") == "path") {
      QPointF a = point(e.at("start"));
      for (const auto& seg : e.at("segments")) {
        const bool line = seg.contains("line");
        const QPointF b = point(line ? seg.at("line") : seg.at("arc").at("to"));
        if (length(px - at(a)) <= 8) return fixedPoint(a);
        if (length(px - at(b)) <= 8) return fixedPoint(b);
        const double d = segmentDistance(px, at(a), at(b));
        if (line && d < nearest && length(b - a) > 1e-6) {
          nearest = d;
          best = {{"type", "line"}, {"a", {a.x(), a.y()}}, {"b", {b.x(), b.y()}}, {"construction", true}, {"converted", true}};
        }
        if (!line) {  // an arc (a fillet's round corner): its center, as for a circle
          const QPointF through = point(seg.at("arc").at("through"));
          if (const std::optional<QPointF> c = arcCenter(a, through, b)) {
            double onArc = length(px - at(*c));
            const QVector<QPointF> curve = arcPoints(a, through, b);
            for (int k = 0; k + 1 < curve.size(); ++k) onArc = std::min(onArc, segmentDistance(px, at(curve[k]), at(curve[k + 1])));
            if (onArc < nearest) {
              nearest = onArc;
              best = fixedPoint(*c);
            }
          }
        }
        a = b;
      }
    }
  }
  return best;
}

void SketchEditor::dimensionToModel(Ref sketch, const json& model) {
  // Stage a fixed projection. Esc leaves the profile and undo stack untouched.
  json test = entities_;
  const int index = int(test.size());
  test.push_back(model);
  json relation = {{"type", "distance"}, {"a", index}, {"b", relationRef(feature_, sketch)}};
  if (model.contains("at")) relation["a"] = {{"entity", index}, {"point", "at"}};
  if (model.contains("a") && sketch.point.empty()) {
    const auto ends = piecePoints(sketch);
    if (ends.size() == 2) {
      const QPointF a = point(model.at("b")) - point(model.at("a")), b = ends[1] - ends[0];
      if (std::abs(a.x()*b.y() - a.y()*b.x()) > 0.02 * length(a) * length(b)) relation["type"] = "angle";
    }
  }
  try {
    const double value = cad::measureSketch(test, relation, build_ ? build_->paramsOf(feature_.value("id", "")) : cad::Params{});
    modelPick_ = model;
    dimensionPicks_ = {sketch};
    picked_.clear();
    askValue(lastPressPx_, QString::number(value, 'g', 8),
             [this, relation, model](const QString& text) { return applyDimension(relation, text, model); });
  } catch (const std::exception& e) {
    notice_ = e.what();
    update();
  }
}

void SketchEditor::drawDimensionPicks(QPainter& painter) {
  painter.save();
  const QColor hover("#35e4ff"), chosen("#ffac39"), outline("#182330");
  const auto& refs = valueBoxOpen() ? dimensionPicks_ : picked_;
  auto tag = [&](QPointF anchor, QString text, QColor color) {
    QRectF box = QFontMetricsF(painter.font()).boundingRect(text).adjusted(-6, -3, 6, 3);
    box.moveCenter(anchor + QPointF(0, 22));
    box.moveLeft(qBound(3., box.left(), qMax(3., width() - box.width() - 3)));
    if (box.bottom() > height() - 66) box.moveBottom(anchor.y() - 10);
    painter.setPen(QPen(color, 1));
    painter.setBrush(outline);
    painter.drawRoundedRect(box, 4, 4);
    painter.drawText(box, Qt::AlignCenter, text);
  };
  auto mark = [&](Ref r, bool active) {
    if (r.entity < 0 || r.entity >= int(entities_.size())) return;
    const QColor color = active ? chosen : hover;
    drawPiece(painter, r, outline, 7);
    drawPiece(painter, r, color, 4);
    const auto& e = entities_[r.entity];
    QString type = !r.point.empty() ? "point" : r.segment >= 0 ? "edge" : QString::fromStdString(e.value("type", ""));
    tag(relationAnchor(r), (active ? "Selected " : "Pick ") + type, color);
  };
  for (const Ref& ref : refs) mark(ref, true);
  if (!valueBoxOpen() && !refs.contains(hoverRef_)) mark(hoverRef_, false);
  const bool fixed = !modelPick_.is_null();
  const json& model = fixed ? modelPick_ : modelHover_;
  if (!model.is_null()) {
    const QColor color = fixed ? chosen : hover;
    const bool line = model.contains("a");
    auto pos = [this](QPointF p) { return screen({p.x(), p.y()}); };
    const QPointF a = pos(point(model.at(line ? "a" : "at")));
    const QPointF b = line ? pos(point(model.at("b"))) : a;
    for (int w : {7, 4}) {
      painter.setPen(QPen(w == 7 ? outline : color, w, Qt::SolidLine, Qt::RoundCap));
      painter.setBrush(Qt::NoBrush);
      if (line) painter.drawLine(a, b);
      else painter.drawEllipse(a, 6, 6);
    }
    const QString label = line ? "Model edge" : length(a - screen({0, 0})) < 0.01 ? "Origin" : "Reference point";
    tag((a+b)/2, label, color);
  }
  painter.restore();
}

void SketchEditor::finishDimension() {
  const QList<Ref> picks = picked_;
  picked_.clear();
  if (picks.isEmpty()) return;
  const Ref a = picks[0];
  const json& ea = entities_[size_t(a.entity)];
  const std::string typeA = ea.value("type", "");
  if (picks.size() == 1) {
    // One pick: a circle's diameter or a rectangle's side are values of the entity itself.
    if (a.point.empty() && (typeA == "circle" || typeA == "rectangle")) {
      for (int i = 0; i < int(dimensions_.size()); ++i) {
        const Dimension& d = dimensions_[size_t(i)];
        if (d.entity != a.entity) continue;
        const bool wanted = typeA == "circle" ? d.kind == Dimension::Kind::Circle
                                              : d.path.endsWith(a.segment == 1 || a.segment == 3 ? ".height" : ".width");
        if (wanted) { editDimension(i); return; }
      }
      return;
    }
    if (!a.point.empty()) { notice_ = "A point needs a second pick to measure to"; update(); return; }
  }
  const json relation = dimensionFor(picks);
  if (relation.is_null()) { notice_ = "That cannot be dimensioned"; update(); return; }
  double current = 0;
  try {
    current = cad::measureSketch(entities_, relation, build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{});
  } catch (const std::exception& e) {
    notice_ = e.what();
    update();
    return;
  }
  dimensionPicks_ = picks;
  // As in SolidWorks: the value box opens where the dimension is placed; Enter sets it.
  askValue(lastPressPx_, QString::number(std::round(current * 1e4) / 1e4, 'g', 10),
           [this, relation](const QString& text) { return applyDimension(relation, text); });
}

json SketchEditor::dimensionFor(const QList<Ref>& picks) const {
  if (picks.isEmpty() || picks[0].entity < 0 || picks[0].entity >= int(entities_.size())) return nullptr;
  const Ref a = picks[0];
  const json& ea = entities_[size_t(a.entity)];
  if (picks.size() == 1) {
    if (!a.point.empty()) return nullptr;
    return {{"type", "length"}, {"a", relationRef(feature_, a)}};
  }
  const Ref b = picks[1];
  if (b.entity < 0 || b.entity >= int(entities_.size())) return nullptr;
  json relation = {{"type", "distance"}, {"a", relationRef(feature_, a)}, {"b", relationRef(feature_, b)}};
  // Two lines that are not parallel make an angle.
  const json& eb = entities_[size_t(b.entity)];
  auto lineDir = [&](const json& e, const Ref& r) -> QPointF {
    if (!r.point.empty()) return {};
    const std::string type = e.value("type", "");
    if (type == "line") return point(e["b"]) - point(e["a"]);
    if (type == "rectangle" && r.segment >= 0) return r.segment % 2 ? QPointF(0, 1) : QPointF(1, 0);
    if (type == "path" && r.segment >= 0) {
      const QVector<QPointF> ends = piecePoints(r);
      if (ends.size() == 2) return ends[1] - ends[0];
    }
    return {};
  };
  const QPointF da = lineDir(ea, a), db = lineDir(eb, b);
  if (length(da) > 1e-9 && length(db) > 1e-9) {
    const double sine = std::abs(da.x() * db.y() - da.y() * db.x()) / (length(da) * length(db));
    if (sine > 0.02) relation["type"] = "angle";
  }
  return relation;
}

// Adds a dimension relation with `value` (a number, else an expression); refused if the
// sketch cannot take it (its numbers would have to move).
bool SketchEditor::applyDimension(json relation, const QString& value, const json& projected) {
  bool isNumber = false;
  const double number = value.trimmed().toDouble(&isNumber);
  relation["value"] = isNumber ? json(number) : json(value.trimmed().toStdString());
  json next = feature_;
  if (!projected.is_null()) next["entities"].push_back(projected);
  ensureEntityIds(next);
  upgradeRelationRefs(next);
  // ids may have just been given: point the references at them
  for (const char* key : {"a", "b"}) {
    if (!relation.contains(key)) continue;
    const Ref r = relationRef(relation[key]);
    if (r.entity >= 0) relation[key] = relationRef(next, r);
  }
  next["relations"].push_back(relation);
  json test = next["entities"];
  try {
    const std::string conflict = cad::applySketchRelations(test, next["relations"], build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{});
    if (!conflict.empty()) throw std::runtime_error(conflict);
  } catch (const std::exception& e) {
    notice_ = e.what();
    update();
    return false;
  }
  next["entities"] = test;
  json ops = json::array({{{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "entities"}, {"value", next["entities"]}},
                          {{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "relations"}, {"value", next["relations"]}}});
  emitFeature(next, ops, "Add " + QString::fromStdString(relation["type"].get<std::string>()) + " dimension");
  return true;
}

bool SketchEditor::addDimension(int a, const QString& pointA, int b, const QString& pointB, const QString& value) {
  if (a < 0 || a >= int(entities_.size()) || b >= int(entities_.size())) return false;
  json next = feature_;
  ensureEntityIds(next);
  json relation;
  if (b < 0) {
    relation = {{"type", "length"}, {"a", stableRef(next, a, -1, pointA.toStdString())}};
  } else {
    relation = {{"type", "distance"}, {"a", stableRef(next, a, -1, pointA.toStdString())}, {"b", stableRef(next, b, -1, pointB.toStdString())}};
    const json& ea = entities_[size_t(a)];
    const json& eb = entities_[size_t(b)];
    if (pointA.isEmpty() && pointB.isEmpty() && ea.value("type", "") == "line" && eb.value("type", "") == "line") {
      const QPointF da = point(ea["b"]) - point(ea["a"]), db = point(eb["b"]) - point(eb["a"]);
      if (std::abs(da.x() * db.y() - da.y() * db.x()) / (length(da) * length(db)) > 0.02) relation["type"] = "angle";
    }
  }
  if (next["entities"] != feature_["entities"]) feature_ = next;  // ids first, so references hold
  return applyDimension(relation, value);
}

bool SketchEditor::dragPoint(int entity, const QString& field, double x, double y) {
  for (const PointHandle& handle : pointHandles()) {
    if (handle.entity != entity || handle.field != field.toStdString()) continue;
    if (!startDrag(handle)) return false;
    dragTo({x, y});
    finishDrag();
    return dragMoved_;
  }
  return false;
}

void SketchEditor::mouseDoubleClickEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && tool_ == "line") finishChain();
  if (event->button() == Qt::LeftButton && tool_ == "select" && dimensionAt(event->position()) >= 0) {
    editDimension(dimensionAt(event->position()));  // SolidWorks' Modify box
    return;
  }
  if (event->button() == Qt::LeftButton && tool_ == "select") {  // the whole rectangle / chain, not one side
    const Ref ref = entityAt(event->position());
    if (ref.entity >= 0) {
      selected_ = {ref.entity, -1, {}};
      notice_ = "Delete removes the whole shape · click one side to pick only it";
      update();
    }
  }
}

void SketchEditor::wheelEvent(QWheelEvent* event) { QApplication::sendEvent(viewer_, event); }

void SketchEditor::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape) {
    if (!modelPick_.is_null()) { modelPick_ = nullptr; notice_ = hint(); update(); return; }
    if (tool_ == "line" && drawing_.size() >= 2) finishChain();
    else if (!drawing_.isEmpty() || !picked_.isEmpty()) {
      drawing_.clear();
      picked_.clear();
      notice_ = hint();
      update();
    } else if (tool_ == "select" && (!multi_.isEmpty() || relateMode_)) {
      if (multi_.isEmpty()) setTool("select");  // a second Esc ends Add Relation
      multi_.clear();
      selected_ = {};
      updateRelationBar();
      notice_ = hint();
      update();
    } else setTool("select");
    return;
  }
  if (tool_ == "polygon" && event->key() >= Qt::Key_3 && event->key() <= Qt::Key_9) {
    polygonSides_ = event->key() - Qt::Key_0;
    notice_ = hint();
    update();
    return;
  }
  if (event->key() == Qt::Key_F) { viewer_->fit(); return; }
  if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && deleteSelected()) return;
  QWidget::keyPressEvent(event);
}

// One click of a drawing tool. The tool stays on after each shape, as in SolidWorks (Esc ends it).
void SketchEditor::addPoint(QPointF mm) {
  auto same = [](QPointF a, QPointF b) { return length(a - b) < 1e-9; };
  auto xy = [](QPointF p) { return json::array({p.x(), p.y()}); };
  json e;
  if (tool_ == "point") {
    e = {{"type", "point"}, {"at", xy(mm)}};
  } else if (tool_ == "tangent-arc") {
    // Tangent Arc: from the end of a line, leaving in the line's direction.
    if (drawing_.isEmpty()) {
      if (!tangentAt(mm)) { notice_ = "Tangent Arc starts at the end of a line"; update(); return; }
      drawing_ << mm;
      notice_ = hint();
      update();
      return;
    }
    const QPointF p0 = drawing_.first(), p1 = mm;
    const auto t = tangentAt(p0);
    const auto arc = t ? sketchtools::tangentArc(p0, *t, p1) : std::nullopt;
    if (!arc) { notice_ = "The arc would be straight: click off the line's direction"; update(); return; }
    e = *arc;
  } else if (tool_ == "line") {
    // A chain of lines: ending on its start closes it into a profile.
    if (!drawing_.isEmpty() && same(mm, drawing_.last())) { finishChain(); return; }
    if (drawing_.size() < 2 || !same(mm, drawing_.first())) {
      drawing_ << mm;
      notice_ = hint();
      update();
      return;
    }
    e = {{"type", "path"}, {"start", xy(drawing_.first())}, {"segments", json::array()}};
    for (int k = 1; k < drawing_.size(); ++k) e["segments"].push_back({{"line", xy(drawing_[k])}});
    e["segments"].push_back({{"line", xy(drawing_.first())}});
  } else {
    drawing_ << mm;
    const int needed = tool_ == "arc" || tool_ == "slot" ? 3 : 2;
    if (drawing_.size() < needed) { notice_ = hint(); update(); return; }
    const QPointF a = drawing_[0], b = drawing_[1];
    if (same(a, b)) { drawing_.removeLast(); return; }
    if (tool_ == "centerline") {
      e = {{"type", "line"}, {"a", xy(a)}, {"b", xy(b)}, {"construction", true}};
    } else if (tool_ == "rectangle" || tool_ == "center-rectangle") {
      const bool corner = tool_ == "rectangle";
      const double w = std::abs(b.x() - a.x()) * (corner ? 1 : 2), h = std::abs(b.y() - a.y()) * (corner ? 1 : 2);
      if (w < 1e-6 || h < 1e-6) { drawing_.removeLast(); return; }
      e = {{"type", "rectangle"}, {"width", w}, {"height", h}};
      if (corner) e["corner"] = xy({std::min(a.x(), b.x()), std::min(a.y(), b.y())});
      else e["center"] = xy(a);
    } else if (tool_ == "circle") {
      e = {{"type", "circle"}, {"center", xy(a)}, {"r", length(b - a)}};
    } else if (tool_ == "polygon") {
      e = sketchtools::regularPolygon(a, b, polygonSides_);
    } else if (tool_ == "arc") {
      const QPointF through = drawing_[2];
      if (std::abs((b - a).x() * (through - a).y() - (b - a).y() * (through - a).x()) < 1e-9) { drawing_.removeLast(); return; }
      e = {{"type", "path"}, {"open", true}, {"start", xy(a)}, {"segments", json::array({{{"arc", {{"through", xy(through)}, {"to", xy(b)}}}}})}};
    } else if (tool_ == "slot") {
      const QPointF d = unit(b - a), c = drawing_[2] - a;
      const double half = std::abs(c.x() * d.y() - c.y() * d.x());
      if (half < 1e-6) { drawing_.removeLast(); return; }
      e = sketchtools::slot(a, b, half);
    }
  }
  if (e.is_null()) return;
  e["free"] = true;  // sketched by hand, not given a value yet: draggable until dimensioned
  drawing_.clear();
  commitEntities({e}, -1, "Sketch geometry", true);
  notice_ = hint();
}

void SketchEditor::finishChain() {
  if (tool_ != "line" || drawing_.size() < 2) {
    drawing_.clear();
    update();
    return;
  }
  json e = {{"type", "path"}, {"open", true}, {"start", {drawing_.first().x(), drawing_.first().y()}}, {"segments", json::array()}};
  for (int k = 1; k < drawing_.size(); ++k) e["segments"].push_back({{"line", {drawing_[k].x(), drawing_[k].y()}}});
  e["free"] = true;
  drawing_.clear();
  commitEntities({e}, -1, "Sketch geometry", true);
  notice_ = hint();
}

// Adds entities (replace < 0) or puts them in place of entity "replace". Relations that named
// an entity which is gone are dropped with it.
void SketchEditor::commitEntities(const std::vector<json>& added, int replace, const QString& label, bool autoRelate) {
  json next = feature_;
  if (!next.contains("entities") || !next["entities"].is_array()) next["entities"] = json::array();
  ensureEntityIds(next);
  const bool hasRelations = next.contains("relations") && next["relations"].is_array();
  if (hasRelations) upgradeRelationRefs(next);
  const json replaced = replace >= 0 && replace < int(next["entities"].size()) ? next["entities"][size_t(replace)] : json();
  json entities = json::array();
  for (int i = 0; i < int(next["entities"].size()); ++i) {
    if (i != replace) entities.push_back(next["entities"][size_t(i)]);
    else for (const json& e : added) entities.push_back(e);
  }
  if (replace < 0) for (const json& e : added) entities.push_back(e);
  next["entities"] = entities;
  ensureEntityIds(next);
  json ops = json::array({{{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "entities"}, {"value", next["entities"]}}});
  if (hasRelations) {
    std::set<std::string> ids;
    for (const json& e : next["entities"]) ids.insert(e.value("id", ""));
    // A replaced entity whose corners changed (sketch fillet / chamfer) loses its relations: they
    // name its pieces by number, and the numbers moved.
    if (replaced.is_object() && added.size() == 1) {
      auto pieces = [](const json& e) { return e.value("segments", json::array()).size() + e.value("points", json::array()).size(); };
      if (pieces(added[0]) != pieces(replaced)) ids.erase(replaced.value("id", ""));
    }
    json kept = json::array();
    for (const json& relation : next["relations"]) {
      bool ok = true;
      for (const char* key : {"a", "b", "guide"})
        if (relation.contains(key) && relation[key].is_object() && relation[key].value("entity", json()).is_string())
          ok = ok && ids.count(relation[key]["entity"].get<std::string>());
      if (ok) kept.push_back(relation);
    }
    if (kept != feature_["relations"]) {
      next["relations"] = kept;
      ops.push_back({{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "relations"}, {"value", kept}});
    }
  }
  if (replace < 0 && autoRelate) {
    // Automatic relations, as SolidWorks adds them while drawing: straight pieces drawn level or
    // plumb get Horizontal / Vertical, and ends dropped on another entity's point get Coincident.
    json relations = next.value("relations", json::array());
    const size_t before = relations.size();
    const std::vector<PointHandle> existing = pointHandles();  // the entities before this commit
    const size_t first = next["entities"].size() - added.size();
    for (size_t n = first; n < next["entities"].size(); ++n) {
      const json& e = next["entities"][n];
      const std::string id = e.value("id", ""), type = e.value("type", "");
      std::vector<std::pair<std::string, QPointF>> ends;  // this entity's points
      auto level = [&](QPointF p, QPointF q, const json& ref) {
        if (length(q - p) < 1e-9) return;
        if (std::abs(q.y() - p.y()) < 1e-9) relations.push_back({{"type", "horizontal"}, {"a", ref}});
        else if (std::abs(q.x() - p.x()) < 1e-9) relations.push_back({{"type", "vertical"}, {"a", ref}});
      };
      try {
        if (type == "line") {
          const QPointF a = point(e["a"]), b = point(e["b"]);
          ends = {{"a", a}, {"b", b}};
          level(a, b, {{"entity", id}});
        } else if (type == "path") {
          QPointF at = point(e["start"]);
          ends.push_back({"start", at});
          for (size_t k = 0; k < e["segments"].size(); ++k) {
            const json& s = e["segments"][k];
            const std::string prefix = "segments." + std::to_string(k);
            if (s.contains("line")) {
              const QPointF to = point(s["line"]);
              level(at, to, {{"entity", id}, {"segment", int(k)}});
              ends.push_back({prefix + ".line", to});
              at = to;
            } else if (s.contains("arc")) {
              at = point(s["arc"]["to"]);
              ends.push_back({prefix + ".arc.to", at});
            }
          }
        } else if (type == "circle" && e.contains("center")) {
          ends = {{"center", point(e["center"])}};
        } else if (type == "point") {
          ends = {{"at", point(e["at"])}};
        }
      } catch (const std::exception&) {
        continue;
      }
      std::set<std::string> joined;
      for (const auto& [field, p] : ends)
        for (const PointHandle& h : existing) {
          if (h.entity < 0 || h.entity >= int(next["entities"].size()) || length(h.mm - p) > 1e-9) continue;
          if (field.find(".through") != std::string::npos || h.field.find(".through") != std::string::npos) continue;
          const std::string other = next["entities"][size_t(h.entity)].value("id", "");
          if (other.empty() || other == id || joined.count(field)) continue;
          joined.insert(field);
          relations.push_back({{"type", "coincident"}, {"a", {{"entity", id}, {"point", field}}}, {"b", {{"entity", other}, {"point", h.field}}}});
        }
    }
    if (relations.size() > before) {
      next["relations"] = relations;
      ops.push_back({{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "relations"}, {"value", relations}});
    }
  }
  if (replace >= 0 && replace == selected_.entity) selected_ = {};
  emitFeature(next, ops, label);
}

void SketchEditor::editEntityTool(QPointF px) {
  const sketchtools::Eval eval{[this](const json& v) { return point(v); },
                               [this](const json& e, const char* key) { return number(e, key); }};
  QString why;
  if (tool_ == "sketch-fillet" || tool_ == "sketch-chamfer") {
    const bool cut = tool_ == "sketch-chamfer";
    for (const PointHandle& handle : pointHandles()) {
      if (length(screen({handle.mm.x(), handle.mm.y()}) - px) > 8) continue;
      bool ok = false;
      const double r = QInputDialog::getDouble(this, cut ? "Sketch Chamfer" : "Sketch Fillet", cut ? "Distance (mm):" : "Radius (mm):", 2, 0.001, 1e6, 3, &ok);
      if (ok) filletCorner(handle.entity, QString::fromStdString(handle.field), r, cut);
      return;
    }
    notice_ = "Click a corner point";
    update();
    return;
  }
  const Ref ref = entityAt(px);
  if (ref.entity < 0) { notice_ = "Click a sketch entity"; update(); return; }
  if (tool_ == "mirror") {
    if (picked_.isEmpty()) {
      picked_ << ref;
      selected_ = ref;
      notice_ = hint();
      update();
      return;
    }
    const json& axis = entities_[size_t(ref.entity)];
    if (axis.value("type", "") != "line") { notice_ = "Mirror about a centerline: click a centerline"; update(); return; }
    const auto m = sketchtools::mirrored(entities_[size_t(picked_.first().entity)], point(axis["a"]), point(axis["b"]), eval);
    picked_.clear();
    if (m) commitEntities({*m}, -1, "Mirror Entities");
    return;
  }
  if (tool_ == "offset") {
    selected_ = ref;
    bool ok = false;
    const double d = QInputDialog::getDouble(this, "Offset Entities", "Distance (mm, negative: inward):", 2, -1e6, 1e6, 3, &ok);
    if (ok) offsetSelected(d);
    return;
  }
  if (tool_ == "trim") {
    const auto pieces = sketchtools::trim(entities_, ref.entity, local(px), eval, &why);
    if (pieces) commitEntities(*pieces, ref.entity, "Trim Entities");
  } else {
    const auto longer = sketchtools::extend(entities_, ref.entity, local(px), eval, &why);
    if (longer) commitEntities({*longer}, ref.entity, "Extend Entities");
  }
  if (!why.isEmpty()) {
    notice_ = why;
    update();
  }
}

// The direction a line (or a path's straight piece) leaves its end at p, for Tangent Arc.
std::optional<QPointF> SketchEditor::tangentAt(QPointF p) const {
  for (const PointHandle& h : pointHandles()) {
    if (length(h.mm - p) > 1e-6) continue;
    const json& e = entities_[size_t(h.entity)];
    const std::string type = e.value("type", "");
    try {
      if (type == "line") {
        const QPointF a = point(e["a"]), b = point(e["b"]);
        return h.field == "b" ? unit(b - a) : unit(a - b);
      }
      if (type == "path") {
        std::vector<QPointF> pts{point(e["start"])};
        std::vector<bool> arc{false};
        for (const json& s : e["segments"]) {
          pts.push_back(point(s.contains("line") ? s["line"] : s["arc"]["to"]));
          arc.push_back(!s.contains("line"));
        }
        const size_t n = pts.size();
        if (h.field == "start" && n > 1 && !arc[1]) return unit(pts[0] - pts[1]);
        if (n > 1 && h.field == "segments." + std::to_string(n - 2) + ".line") return unit(pts[n - 1] - pts[n - 2]);
      }
    } catch (const std::exception&) {
    }
  }
  return std::nullopt;
}

void SketchEditor::clickScreen(QPointF viewerPx) {
  pressAt(mapFromGlobal(viewer_->mapToGlobal(viewerPx.toPoint())));
}

void SketchEditor::setToolbarVisible(bool visible) {
  toolbarVisible_ = visible;
  bar_->setVisible(visible);
}

bool SketchEditor::toggleConstruction() {
  if (selected_.entity < 0 || selected_.entity >= int(entities_.size())) { notice_ = "Select an entity first"; update(); return false; }
  json next = feature_;
  json& e = next["entities"][size_t(selected_.entity)];
  const bool now = !e.value("construction", e.value("type", "") == "line");
  if (now || e.value("type", "") == "line") e["construction"] = now;
  else e.erase("construction");
  emitFeature(next, {{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "entities"}, {"value", next["entities"]}},
              now ? "For construction" : "Not for construction");
  return true;
}

void SketchEditor::selectEntity(int index) {
  selected_ = index >= 0 && index < int(entities_.size()) ? Ref{index, -1, {}} : Ref{};
  multi_.clear();
  if (selected_.entity >= 0) multi_ << selected_;
  update();
}

bool SketchEditor::offsetSelected(double distance) {
  if (selected_.entity < 0 || selected_.entity >= int(entities_.size())) { notice_ = "Select an entity to offset"; update(); return false; }
  const sketchtools::Eval eval{[this](const json& v) { return point(v); },
                               [this](const json& e, const char* key) { return number(e, key); }};
  QString why;
  const auto out = sketchtools::offset(entities_[size_t(selected_.entity)], distance, eval, &why);
  if (!out) { notice_ = why; update(); return false; }
  commitEntities({*out}, -1, "Offset Entities");
  return true;
}

bool SketchEditor::filletCorner(int index, const QString& field, double r, bool chamfer) {
  if (index < 0 || index >= int(entities_.size())) return false;
  const sketchtools::Eval eval{[this](const json& v) { return point(v); },
                               [this](const json& e, const char* key) { return number(e, key); }};
  QString why;
  const auto out = chamfer ? sketchtools::chamfer(entities_[size_t(index)], field.toStdString(), r, eval, &why)
                           : sketchtools::fillet(entities_[size_t(index)], field.toStdString(), r, eval, &why);
  if (!out) { notice_ = why; update(); return false; }
  commitEntities({*out}, index, chamfer ? "Sketch Chamfer" : "Sketch Fillet");
  return true;
}

void SketchEditor::editDimension(int index) {
  if (index < 0 || index >= int(dimensions_.size())) return;
  const Dimension& dimension = dimensions_[size_t(index)];
  const QString number = QString::number(std::round(dimension.value * 1e4) / 1e4, 'g', 12);
  QString expression = number;
  if (dimension.kind == Dimension::Kind::Relation) {
    const json& original = feature_["relations"][dimension.path.section('.', 1, 1).toInt()]["value"];
    if (original.is_string()) expression = QString::fromStdString(original.get<std::string>());
  } else if (dimension.kind != Dimension::Kind::Line && !dimension.path.isEmpty()) {
    const json& original = feature_["entities"][dimension.entity][dimension.path.section('.', -1).toStdString()];
    if (original.is_string()) expression = QString::fromStdString(original.get<std::string>());
  }

  // The value box at the dimension (SolidWorks' Modify box): a number, or an expression such as
  // w/2 (anything that is not a plain number is kept as an expression).
  const QPointF at = dimension.shown ? dimension.hit.center() : lastPressPx_;
  QString path=dimension.path;
  if (dimension.kind==Dimension::Kind::Relation) path+=".value";
  if (dimension.kind==Dimension::Kind::Circle && path.isEmpty()) path=QString("entities.%1.r").arg(dimension.entity);
  if (!path.isEmpty() && dimension.kind!=Dimension::Kind::Line) {
    const auto& original=dimension.kind==Dimension::Kind::Relation ?
      feature_["relations"][dimension.path.section('.',1,1).toInt()]["value"] :
      feature_["entities"][dimension.entity][path.section('.',-1).toStdString()];
    if (original.is_string()) {
      emit modifyRequested(QString::fromStdString(feature_.value("id","")),path,mapToGlobal(at.toPoint()));
      return;
    }
  }
  askValue(at, expression, [this, index](const QString& text) {
    bool isNumber = false;
    text.trimmed().toDouble(&isNumber);
    return setDimensionText(index, text, !isNumber);
  });
}

SketchEditor::Ref SketchEditor::pointRefAt(QPointF px) const {
  Ref best;
  double distance = 8;
  for (const PointHandle& handle : pointHandles()) {
    if (handle.field.find(".through") != std::string::npos) continue;
    const double d = length(screen({handle.mm.x(), handle.mm.y()}) - px);
    if (d <= distance) {
      distance = d;
      best = {handle.entity, -1, handle.field};
    }
  }
  return best;
}

QVector<QPointF> SketchEditor::piecePoints(const Ref& ref) const {
  if (ref.entity < 0 || ref.entity >= int(entities_.size())) return {};
  if (!ref.point.empty()) {
    for (const PointHandle& handle : pointHandles())
      if (handle.entity == ref.entity && handle.field == ref.point) return {handle.mm};
    return {};
  }
  const json& e = entities_[size_t(ref.entity)];
  const std::string type = e.value("type", "");
  try {
    if (type == "line") return {point(e["a"]), point(e["b"])};
    if (type == "point") return {point(e["at"])};
    if (type == "rectangle") {
      const double w = number(e, "width"), h = number(e, "height");
      const QPointF lo = e.contains("center") ? point(e["center"]) - QPointF(w / 2, h / 2) : point(e["corner"]);
      const QPointF p[4] = {lo, lo + QPointF(w, 0), lo + QPointF(w, h), lo + QPointF(0, h)};
      if (ref.segment >= 0 && ref.segment < 4) return {p[ref.segment], p[(ref.segment + 1) % 4]};
      return {p[0], p[1], p[2], p[3], p[0]};
    }
    if (type == "circle") {
      const QPointF c = e.contains("center") ? point(e["center"]) : QPointF();
      const double r = e.contains("d") ? number(e, "d") / 2 : number(e, "r");
      QVector<QPointF> out;
      for (int k = 0; k <= 64; ++k) out << c + QPointF(std::cos(2 * M_PI * k / 64), std::sin(2 * M_PI * k / 64)) * r;
      return out;
    }
    if (type == "polygon") {
      QVector<QPointF> out;
      for (const json& p : e["points"]) out << point(p);
      if (!out.isEmpty()) out << out.first();
      return out;
    }
    if (type == "path") {
      QVector<QPointF> out;
      QPointF a = point(e["start"]);
      for (int s = 0; s < int(e["segments"].size()); ++s) {
        const json& segment = e["segments"][size_t(s)];
        const bool straight = segment.contains("line");
        const QPointF b = point(straight ? segment["line"] : segment["arc"]["to"]);
        QVector<QPointF> piece = straight ? QVector<QPointF>{a, b} : arcPoints(a, point(segment["arc"]["through"]), b);
        if (ref.segment == s) return piece;
        if (ref.segment < 0) out += piece;
        a = b;
      }
      return out;
    }
  } catch (const std::exception&) {
  }
  return {};
}

void SketchEditor::drawPiece(QPainter& painter, const Ref& ref, const QColor& color, double width) {
  const QVector<QPointF> mm = piecePoints(ref);
  if (mm.isEmpty()) return;
  painter.setBrush(Qt::NoBrush);
  if (mm.size() == 1) {  // a point: a ring around it
    painter.setPen(QPen(color, 2));
    painter.setBrush(color);
    painter.drawEllipse(screen({mm[0].x(), mm[0].y()}), width + 1, width + 1);
    painter.setBrush(Qt::NoBrush);
    return;
  }
  QPainterPath path;
  for (int k = 0; k < mm.size(); ++k) {
    const QPointF p = screen({mm[k].x(), mm[k].y()});
    if (k == 0) path.moveTo(p);
    else path.lineTo(p);
  }
  painter.setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  painter.drawPath(path);
}

void SketchEditor::askValue(QPointF at, const QString& initial, std::function<bool(const QString&)> apply) {
  if (!valueBox_) {
    valueBox_ = new QLineEdit(this);
    valueBox_->setObjectName("dimensionValue");
    valueBox_->setToolTip("A number, or an expression such as w/2 · Enter sets it · Esc cancels");
    valueBox_->setStyleSheet(QString("QLineEdit { background: #fffdf8; color: #15181c; border: 2px solid %1; border-radius: 4px;"
                                     " padding: 2px 6px; font-weight: 600; }").arg(theme::t().accent.name()));
    connect(valueBox_, &QLineEdit::returnPressed, this, [this]() {
      if (!valueApply_) { closeValueBox(); return; }
      const auto apply = valueApply_;
      if (apply(valueBox_->text())) closeValueBox();
      else valueBox_->selectAll();  // refused: the reason is in the hint line; try another value
    });
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), valueBox_, nullptr, nullptr, Qt::WidgetShortcut);
    connect(escape, &QShortcut::activated, this, [this]() { closeValueBox(); });
  }
  valueApply_ = std::move(apply);
  valueBox_->setText(initial);
  valueBox_->resize(120, 28);
  QPointF place = at + QPointF(12, -36);
  place.setX(std::clamp(place.x(), 4.0, double(width() - valueBox_->width() - 4)));
  place.setY(std::clamp(place.y(), 4.0, double(height() - valueBox_->height() - 4)));
  valueBox_->move(place.toPoint());
  valueBox_->show();
  valueBox_->raise();
  valueBox_->setFocus();
  valueBox_->selectAll();
  notice_ = "Type the value (or an expression) and press Enter · Esc cancels";
  update();
}

void SketchEditor::closeValueBox() {
  valueApply_ = nullptr;
  if (!valueBox_ || !valueBox_->isVisible()) return;
  valueBox_->hide();
  dimensionPicks_.clear();
  modelPick_ = modelHover_ = nullptr;
  setFocus();
  notice_ = hint();
  update();
}

bool SketchEditor::valueBoxOpen() const { return valueBox_ && valueBox_->isVisible(); }

bool SketchEditor::enterValue(const QString& text) {
  if (!valueBoxOpen()) return false;
  valueBox_->setText(text);
  emit valueBox_->returnPressed();
  return !valueBoxOpen();
}

namespace {
enum class PieceKind { None, Point, Line, Circle };
}  // namespace

QStringList SketchEditor::selectionRelations() const {
  auto kindOf = [this](const Ref& r) {
    if (r.entity < 0 || r.entity >= int(entities_.size())) return PieceKind::None;
    if (!r.point.empty()) return PieceKind::Point;
    const json& e = entities_[size_t(r.entity)];
    const std::string type = e.value("type", "");
    if (type == "line") return PieceKind::Line;
    if (type == "circle") return PieceKind::Circle;
    if (type == "rectangle" && r.segment >= 0) return PieceKind::Line;
    if (type == "path" && r.segment >= 0 && r.segment < int(e["segments"].size()) && e["segments"][size_t(r.segment)].contains("line"))
      return PieceKind::Line;
    return PieceKind::None;
  };
  QList<PieceKind> kinds;
  for (const Ref& r : multi_) kinds << kindOf(r);
  if (kinds.contains(PieceKind::None)) return {};
  const auto count = [&kinds](PieceKind k) { return int(std::count(kinds.begin(), kinds.end(), k)); };
  const int lines = count(PieceKind::Line), points = count(PieceKind::Point), circles = count(PieceKind::Circle);
  if (kinds.size() == 1) return lines ? QStringList{"horizontal", "vertical"} : QStringList{};
  if (kinds.size() == 2) {
    if (lines == 2) return {"parallel", "perpendicular", "collinear", "equal"};
    if (points == 2) return {"coincident", "horizontal", "vertical"};
    if (points == 1 && lines == 1) return {"coincident", "midpoint"};
    if (points == 1 && circles == 1) return {"coincident", "concentric"};
    if (circles == 2) return {"equal", "concentric", "tangent"};
    if (lines == 1 && circles == 1) return {"tangent"};
    return {};
  }
  if (kinds.size() == 3 && lines >= 1) {
    // Two of a kind about a line: symmetric (whole lines or circles, about the last line picked).
    const Ref& guide = multi_.last();
    if (kindOf(guide) != PieceKind::Line) return {};
    const json& a = entities_[size_t(multi_[0].entity)];
    const json& b = entities_[size_t(multi_[1].entity)];
    const std::string ta = a.value("type", ""), tb = b.value("type", "");
    if (ta == tb && (ta == "line" || ta == "circle") && multi_[0].point.empty() && multi_[1].point.empty()) return {"symmetric"};
  }
  return {};
}

bool SketchEditor::relateSelection(const QString& type) {
  if (!selectionRelations().contains(type)) { notice_ = "That relation does not fit the selection"; update(); return false; }
  json next = feature_;
  ensureEntityIds(next);
  upgradeRelationRefs(next);
  json relation = {{"type", type.toStdString()}};
  if (multi_.size() == 1) {
    relation["a"] = relationRef(next, multi_[0]);
  } else {
    relation["a"] = relationRef(next, multi_[0]);
    relation["b"] = relationRef(next, multi_[1]);
    if (type == "symmetric") relation["guide"] = relationRef(next, multi_[2]);
  }
  if (next["entities"] != feature_["entities"]) feature_ = next;  // ids first, so references hold
  QString label = type;
  label[0] = label[0].toUpper();
  // As in SolidWorks, the first pick stays put and the others move to it.
  int anchor = multi_.size() > 1 ? multi_[0].entity : -1;
  for (int k = 1; k < int(multi_.size()); ++k)
    if (multi_[k].entity == anchor) anchor = -1;
  const bool ok = commitRelation(relation, "Add " + type + " relation", anchor);
  if (ok) {
    multi_.clear();
    selected_ = {};
    updateRelationBar();
    notice_ = label + " added";
    update();
  }
  return ok;
}

void SketchEditor::updateRelationBar() {
  const QStringList fits = tool_ == "select" ? selectionRelations() : QStringList();
  if (fits.isEmpty()) {
    if (relationBar_) relationBar_->hide();
    return;
  }
  if (!relationBar_) {
    relationBar_ = new QWidget(this);
    relationBar_->setObjectName("relationBar");
    relationBar_->setAttribute(Qt::WA_StyledBackground);
    relationBar_->setStyleSheet("QWidget#relationBar { background: rgba(28,29,32,235); border-radius: 6px; }"
                                "QToolButton { color: #f0f0ee; border: 0; padding: 4px 8px; font-weight: 600; }"
                                "QToolButton:hover { background: #a95835; border-radius: 4px; }");
    auto* layout = new QHBoxLayout(relationBar_);
    layout->setContentsMargins(4, 3, 4, 3);
    layout->setSpacing(2);
  }
  auto* layout = static_cast<QHBoxLayout*>(relationBar_->layout());
  while (QLayoutItem* item = layout->takeAt(0)) {
    delete item->widget();
    delete item;
  }
  for (const QString& type : fits) {
    auto* button = new QToolButton(relationBar_);
    QString name = type;
    name[0] = name[0].toUpper();
    button->setText(relationGlyph(type.toStdString()) + " " + name);
    button->setToolTip("Add a " + type + " relation");
    button->setProperty("relation", type);
    connect(button, &QToolButton::clicked, this, [this, type]() { relateSelection(type); });
    layout->addWidget(button);
    button->show();  // added to a bar that may already be showing
  }
  relationBar_->adjustSize();
  QPointF place = lastPressPx_ + QPointF(18, 18);
  place.setX(std::clamp(place.x(), 4.0, double(width() - relationBar_->width() - 4)));
  place.setY(std::clamp(place.y(), 4.0, double(height() - relationBar_->height() - 70)));
  relationBar_->move(place.toPoint());
  relationBar_->show();
  relationBar_->raise();
}

bool SketchEditor::commitRelation(json relation, const QString& label, int anchor) {
  json next = feature_;
  ensureEntityIds(next);
  upgradeRelationRefs(next);
  next["relations"].push_back(relation);
  const cad::Params params = build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{};
  json test = next["entities"];
  bool solved = false;
  if (anchor >= 0 && anchor < int(test.size()) && test[size_t(anchor)].contains("free")) {
    json pinned = test;  // the anchor's values held for this solve, then marked free again
    const json free = pinned[size_t(anchor)]["free"];
    pinned[size_t(anchor)].erase("free");
    try {
      if (cad::applySketchRelations(pinned, next["relations"], params).empty()) {
        pinned[size_t(anchor)]["free"] = free;
        test = pinned;
        solved = true;
      }
    } catch (const std::exception&) {
    }
  }
  try {
    if (!solved) {
      const std::string conflict = cad::applySketchRelations(test, next["relations"], params);
      if (!conflict.empty()) throw std::runtime_error(conflict);
    }
  } catch (const std::exception& e) {
    notice_ = e.what();
    update();
    return false;
  }
  next["entities"] = test;  // the free geometry where the relation put it
  json ops = json::array({{{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "relations"}, {"value", next["relations"]}}});
  if (next["entities"] != feature_["entities"]) {
    json entitiesOp = {{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "entities"}, {"value", next["entities"]}};
    ops.insert(ops.begin(), entitiesOp);
  }
  emitFeature(next, ops, label);
  return true;
}

bool SketchEditor::setDimensionText(int index, const QString& text, bool expressionMode) {
  if (index < 0 || index >= int(dimensions_.size()) || text.trimmed().isEmpty()) return false;
  const Dimension& dimension = dimensions_[size_t(index)];
  json next = feature_;
  json op = {{"op", "set"}, {"id", feature_.value("id", "")}};
  try {
    json entered;
    if (expressionMode) {
      entered = parseTyped(text.trimmed());
    } else {
      bool ok = false;
      const double number = text.trimmed().toDouble(&ok);
      if (!ok || !std::isfinite(number)) { notice_ = "Enter a number, or enable Use expression"; update(); return false; }
      entered = number;
    }
    const double evaluated = cad::evalValue(entered, build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{}, "sketch dimension");
    if (evaluated <= 0) { notice_ = "Dimensions must be greater than zero"; update(); return false; }
    if (dimension.kind == Dimension::Kind::Relation) {
      const int n = dimension.path.section('.', 1, 1).toInt();
      next["relations"][size_t(n)]["value"] = entered;
      json test = next["entities"];
      const std::string conflict = cad::applySketchRelations(test, next["relations"], build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{});
      if (!conflict.empty()) throw std::runtime_error(conflict);
      op["path"] = dimension.path.toStdString() + ".value";
      op["value"] = entered;
    } else if (dimension.kind == Dimension::Kind::Field) {
      op["path"] = dimension.path.toStdString();
      op["value"] = entered;
      json* node = &next;
      const QStringList parts = dimension.path.split('.');
      for (int i = 0; i + 1 < parts.size(); ++i) node = parts[i] == "entities" ? &(*node)["entities"] : &(*node)[parts[i].toInt()];
      (*node)[parts.last().toStdString()] = entered;
      if (parts.size() >= 3 && parts[0] == "entities")
        fixValues(next["entities"][parts[1].toInt()], {parts.mid(2).join('.').toStdString()});
    } else if (dimension.kind == Dimension::Kind::Circle) {
      if (dimension.path.isEmpty()) {
        op["path"] = "entities." + std::to_string(dimension.entity) + ".r";
        op["value"] = entered.is_number() ? json(evaluated / 2) : json("(" + text.trimmed().toStdString() + ")/2");
        next["entities"][dimension.entity]["r"] = op["value"];
      } else {
        op["path"] = dimension.path.toStdString();
        op["value"] = entered;
        next["entities"][dimension.entity]["d"] = entered;
      }
      fixValues(next["entities"][dimension.entity], {"r", "d"});
    } else {
      json& e = next["entities"][dimension.entity];
      QPointF a, b;
      if (e.value("type", "") == "line") {
        a = point(e["a"]);
        b = point(e["b"]);
      } else {
        a = dimension.segment == 0 ? point(e["start"]) : point(e["segments"][dimension.segment - 1].contains("line")
                                                                    ? e["segments"][dimension.segment - 1]["line"]
                                                                    : e["segments"][dimension.segment - 1]["arc"]["to"]);
        b = point(e["segments"][dimension.segment]["line"]);
      }
      const auto& end=e.value("type","")=="line"?e["b"]:e["segments"][dimension.segment]["line"];
      if (end.at(0).is_string() || end.at(1).is_string() || entered.is_string())
        throw std::runtime_error("Use a driving Smart Dimension to preserve endpoint equations");
      const QPointF direction = unit(b - a);
      if (direction == QPointF()) return false;
      const json endpoint = json::array({a.x() + direction.x() * evaluated, a.y() + direction.y() * evaluated});
      if (e.value("type", "") == "line") e["b"] = endpoint;
      else e["segments"][dimension.segment]["line"] = endpoint;
      // A length is not stored as its own value yet (Smart Dimension will), so typing one fixes
      // both ends of the segment.
      fixValues(e, segmentEndFields(e, dimension.segment));
      op["path"] = "entities";
      op["value"] = next["entities"];
    }
  } catch (const std::exception& e) {
    notice_ = e.what();
    update();
    return false;
  }
  // A changed "free" mark must reach the document too, not only the edited value.
  if (next["entities"] != feature_["entities"] && op["path"] != "entities") {
    bool onlyValue = true;
    for (size_t i = 0; i < next["entities"].size() && i < feature_["entities"].size(); ++i)
      if (next["entities"][i].value("free", json()) != feature_["entities"][i].value("free", json())) onlyValue = false;
    if (!onlyValue) {
      op["path"] = "entities";
      op["value"] = next["entities"];
    }
  }
  emitFeature(next, op, "Edit sketch dimension");
  return true;
}

json SketchEditor::relationRef(const json& feature, Ref ref) const {
  return stableRef(feature, ref.entity, ref.segment, ref.point);
}

void SketchEditor::finishRelation() {
  json next = feature_;
  ensureEntityIds(next);
  upgradeRelationRefs(next);
  json relation = {{"type", tool_.toStdString()}, {"a", relationRef(next, picked_[0])}, {"b", relationRef(next, picked_[1])}};
  if (tool_ == "symmetric") relation["guide"] = relationRef(next, picked_[2]);
  next["relations"].push_back(relation);
  json test = next["entities"];
  try {
    const std::string conflict = cad::applySketchRelations(test, next["relations"], build_ ? build_->paramsOf(feature_.value("id", std::string())) : cad::Params{});
    if (!conflict.empty()) throw std::runtime_error(conflict);
  } catch (const std::exception& e) {
    notice_ = e.what();
    picked_.clear();
    update();
    return;
  }
  next["entities"] = test;  // the free geometry where the relation put it
  json ops = json::array({{{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "relations"}, {"value", next["relations"]}}});
  if (next["entities"] != feature_["entities"]) {
    json entitiesOp = {{"op", "set"}, {"id", feature_.value("id", "")}, {"path", "entities"}, {"value", next["entities"]}};
    ops.insert(ops.begin(), entitiesOp);
  }
  emitFeature(next, ops, "Add " + tool_ + " relation");
  setTool("select");
}

bool SketchEditor::addRelation(const QString& type, int a, int b, int guide) {
  if (a < 0 || b < 0 || a >= int(entities_.size()) || b >= int(entities_.size())) return false;
  setTool(type);
  picked_ = {{a, -1}, {b, -1}};
  if (type == "symmetric") {
    if (guide < 0 || guide >= int(entities_.size())) return false;
    picked_ << Ref{guide, -1};
  }
  finishRelation();
  return true;
}

void SketchEditor::emitFeature(const json& next, const json& op, const QString& label) {
  feature_ = next;
  evaluate();
  std::vector<json> ops;
  if (op.is_array()) {
    for (const json& item : op) ops.push_back(item);
  } else {
    ops.push_back(op);
  }
  emit editOps(OpList(std::move(ops)), label);
  update();
}
