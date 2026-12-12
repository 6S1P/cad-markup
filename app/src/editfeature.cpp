#include "editfeature.h"
#include "theme.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using cad::json;

namespace {
json valueAt(const json& root, const QString& path) {
  const json* node = &root;
  for (const QString& part : path.split('.', Qt::SkipEmptyParts)) {
    if (node->is_object() && node->contains(part.toStdString())) node = &(*node)[part.toStdString()];
    else if (node->is_array()) {
      bool ok = false;
      int index = part.toInt(&ok);
      if (!ok || index < 0 || size_t(index) >= node->size()) return nullptr;
      node = &(*node)[size_t(index)];
    } else return nullptr;
  }
  return *node;
}

void setAt(json& root, const QString& path, const json& value) {
  json* node = &root;
  const QStringList parts = path.split('.', Qt::SkipEmptyParts);
  for (int i = 0; i + 1 < parts.size(); ++i) {
    const QString& part = parts[i];
    if (node->is_array()) node = &(*node)[size_t(part.toInt())];
    else node = &(*node)[part.toStdString()];
  }
  if (node->is_array()) (*node)[size_t(parts.last().toInt())] = value;
  else (*node)[parts.last().toStdString()] = value;
}

bool numberList(const json& v, size_t minSize, size_t maxSize) {
  return v.is_array() && v.size() >= minSize && v.size() <= maxSize &&
         std::all_of(v.begin(), v.end(), [](const json& x) { return x.is_number(); });
}

QString vectorText(const json& v) {
  QStringList parts;
  for (const json& x : v) parts << QString::number(x.get<double>(), 'g', 10);
  return parts.join(", ");
}

// "1, 2, 3" or "1 2 3" -> [1, 2, 3]; false when a part is not a number.
bool parseVector(const QString& text, json& out) {
  out = json::array();
  for (const QString& part : text.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts)) {
    bool ok = false;
    const double d = part.toDouble(&ok);
    if (!ok || !std::isfinite(d)) return false;
    out.push_back(d);
  }
  return !out.empty();
}

const char* kErrorStyle = "background: rgba(217,83,79,.12); border: 1px solid rgba(217,83,79,.45); border-radius: 6px; padding: 6px;";
const char* kHintStyle = "background: rgba(66,133,244,.10); border: 1px solid rgba(66,133,244,.40); border-radius: 6px; padding: 6px;";

QString pretty(const QString& text) {
  QString out = text;
  out.replace('_', ' ');
  if (!out.isEmpty()) out[0] = out[0].toUpper();
  return out;
}
}  // namespace

EditFeaturePanel::EditFeaturePanel(QWidget* parent) : QWidget(parent) {
  auto* lay = new QVBoxLayout(this);
  setFocusPolicy(Qt::ClickFocus);  // takes focus back from a box after Enter
  lay->setContentsMargins(10, 8, 10, 8);
  lay->setSpacing(6);
  auto* head = new QHBoxLayout;
  auto* accept = new QPushButton("✓", this);
  auto* cancel = new QPushButton("✕", this);
  accept->setToolTip("Keep this edit as one undo step (Enter)");
  cancel->setToolTip("Restore the feature exactly (Esc)");
  accept->setProperty("primary", true);
  accept->setFixedWidth(36);
  cancel->setFixedWidth(36);
  title_ = new QLabel(this);
  title_->setStyleSheet("font-weight: 600; font-size: 13px;");
  expressions_ = new QCheckBox("Expressions", this);
  expressions_->setObjectName("editExpressions");
  expressions_->setToolTip("Show and edit raw parameter expressions instead of evaluated numbers");
  // PropertyManager header (SolidWorks): OK / Cancel, then the feature name on its own line.
  head->addWidget(accept);
  head->addWidget(cancel);
  head->addStretch(1);
  head->addWidget(expressions_);
  lay->addLayout(head);
  title_->setWordWrap(true);
  title_->setStyleSheet("font-weight: 600; font-size: 14px; padding: 2px 0;");
  lay->addWidget(title_);
  connect(accept, &QPushButton::clicked, this, [this]() { flush(); emit accepted(); });
  connect(cancel, &QPushButton::clicked, this, [this]() { discardPending(); emit cancelled(); });
  connect(expressions_, &QCheckBox::toggled, this, [this](bool) {
    if (feature_.empty()) return;
    flush();
    const json feature = feature_, doc = doc_;
    const BuildPtr build = build_;
    const cad::FeatureStatus status = status_;
    const bool hasStatus = hasStatus_;
    showFeature(feature, doc, build);
    if (hasStatus) setStatus(&status);
  });
  for (Qt::Key key : {Qt::Key_Return, Qt::Key_Enter, Qt::Key_Escape}) {
    auto* shortcut = new QShortcut(QKeySequence(key), this);
    shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, key]() {
      if (key == Qt::Key_Escape) { pressEscape(); return; }
      pressEnter();
    });
  }

  error_ = new QLabel(this);
  error_->setWordWrap(true);
  error_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  error_->setStyleSheet(kErrorStyle);
  error_->hide();
  fix_ = new QPushButton(this);
  fix_->hide();
  repair_ = new QPushButton("Ask AI to fix", this);
  repair_->setObjectName("repairFeature");
  repair_->setToolTip("Preserve your requested values and ask AI to repair references or surrounding features");
  repair_->hide();
  lay->addWidget(error_);
  lay->addWidget(fix_);
  lay->addWidget(repair_);
  connect(repair_, &QPushButton::clicked, this, [this]() { emit repairRequested(id_); });
  connect(fix_, &QPushButton::clicked, this, [this]() {
    if (fixOp_.is_null()) return;
    const QString path = QString::fromStdString(fixOp_.value("path", ""));
    emitNow(path, fixOp_.value("value", json()));
  });

  auto* scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  form_ = new QWidget(scroll);
  rows_ = new QFormLayout(form_);
  rows_->setContentsMargins(0, 4, 0, 0);
  rows_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  rows_->setRowWrapPolicy(QFormLayout::WrapLongRows);  // a long label goes above its box instead of squeezing it
  scroll->setWidget(form_);
  lay->addWidget(scroll, 1);

  debounce_.setSingleShot(true);
  debounce_.setInterval(300);
  connect(&debounce_, &QTimer::timeout, this, [this]() {
    const QSet<QString> pending = pending_;
    for (const QString& path : pending) {
      auto it = edits_.find(path);
      json value;
      if (it != edits_.end() && fieldValue(path, value)) emitNow(path, value);
    }
  });
}

QString EditFeaturePanel::pickKind() const {
  if (type_ == "fillet" || type_ == "chamfer") return feature_.contains("faces") && !feature_["faces"].is_null() ? "face" : "edge";
  if (type_ == "shell" || type_ == "draft" || type_ == "thicken") return "face";
  if (type_ == "edge_flange") return "edge";
  return {};
}

// Enter in a box only finishes that value (SolidWorks); Enter again is OK.
void EditFeaturePanel::pressEnter() {
  QWidget* focus = focusWidget();
  if (focus && focus != this && isAncestorOf(focus) && (qobject_cast<QLineEdit*>(focus) || qobject_cast<QComboBox*>(focus))) {
    flush();
    setFocus(Qt::OtherFocusReason);
    return;
  }
  flush();
  emit accepted();
}

void EditFeaturePanel::pressEscape() {
  QWidget* focus = focusWidget();
  if (focus && focus != this && isAncestorOf(focus) && qobject_cast<QLineEdit*>(focus)) {
    for (auto it = edits_.begin(); it != edits_.end(); ++it) {
      if (it.value() != focus) continue;
      const QString path = it.key();
      if (pending_.contains(path) || (originals_.contains(path) && it.value()->text() != originals_[path])) {
        pending_.remove(path);
        if (pending_.isEmpty()) debounce_.stop();
        refreshing_ = true;
        if (originals_.contains(path)) it.value()->setText(originals_[path]);
        refreshing_ = false;
      }
      setFocus(Qt::OtherFocusReason);
      return;
    }
  }
  discardPending();
  emit cancelled();
}

void EditFeaturePanel::flush() {
  debounce_.stop();
  const QSet<QString> pending = pending_;
  for (const QString& path : pending) {
    auto it = edits_.find(path);
    json value;
    if (it != edits_.end() && fieldValue(path, value)) emitNow(path, value);
  }
}

void EditFeaturePanel::discardPending() {
  debounce_.stop();
  pending_.clear();
  refreshing_ = true;
  for (auto it = originals_.begin(); it != originals_.end(); ++it)
    if (edits_.contains(it.key())) edits_[it.key()]->setText(it.value());
  refreshing_ = false;
}

void EditFeaturePanel::setExpressionMode(bool on) { expressions_->setChecked(on); }

bool EditFeaturePanel::expressionMode() const { return expressions_->isChecked(); }

void EditFeaturePanel::showFeature(const json& feature, const json& doc, BuildPtr build) {
  discardPending();
  refreshing_ = true;
  while (rows_->rowCount()) rows_->removeRow(0);
  groups_.clear();
  QTimer::singleShot(0, this, [this] { applyGroups(); });  // after the rows are in
  edits_.clear();
  evaluated_.clear();
  containers_.clear();
  originals_.clear();
  numeric_.clear();
  consumed_.clear();
  vectors_.clear();
  pointLists_.clear();
  hiddenFields_.clear();
  selectionRule_ = nullptr;
  selection_ = nullptr;
  pickDisplay_ = nullptr;
  feature_ = feature;
  doc_ = doc;
  build_ = std::move(build);
  id_ = QString::fromStdString(feature_.value("id", ""));
  type_ = QString::fromStdString(feature_.value("type", ""));
  int number = 0;
  for (const auto& f : doc_.value("features", json::array())) {
    ++number;
    if (f.value("id", "") == id_.toStdString()) break;
  }
  const QString featureName = QString::fromStdString(feature_.value("name", std::string()));
  title_->setText(featureName.isEmpty() ? QString("%1 #%2").arg(pretty(type_)).arg(number)
                                        : QString("%1<br><span style=\"font-weight:400; font-size:11px;\">%2 #%3</span>")
                                              .arg(featureName.toHtmlEscaped(), pretty(type_)).arg(number));
  error_->hide();
  fix_->hide();
  repair_->hide();
  fixOp_ = json();
  hasStatus_ = false;
  consumed_ = {"id", "type", "name", "suppressed"};

  auto value = [this](const char* key, json fallback) -> json {
    return feature_.contains(key) ? feature_[key] : fallback;
  };
  auto sketch = [this]() { addSketchFields("sketch"); };
  auto editSketch = [this]() {
    auto* button = new QPushButton("Edit sketch", form_);
    connect(button, &QPushButton::clicked, this, [this]() {
      QString id = valueAt(feature_, "sketch").is_string() ? QString::fromStdString(valueAt(feature_, "sketch").get<std::string>()) : QString();
      if (!id.isEmpty()) emit editSketchRequested(id);
    });
    rows_->addRow("", button);
  };
  auto op = [this, &value]() {
    bool hasEarlierBody = false;
    for (const auto& f : doc_.value("features", json::array())) {
      if (f.value("id", "") == id_.toStdString()) break;
      const std::string type = f.value("type", "");
      if ((type == "extrude" || type == "revolve" || type == "import") &&
          !f.value("suppressed", false) && f.value("op", "") != "cut") hasEarlierBody = true;
    }
    addCombo("op", "Operation", {"new", "add", "cut"}, QString::fromStdString(value("op", hasEarlierBody ? "add" : "new").get<std::string>()));
  };

  addText("name", "Name");
  addCheck("suppressed", "Suppressed", feature_.value("suppressed", false));
  addGroup(pretty(type_), type_);
  if (type_ == "extrude") {
    consumed_ << "sketch" << "through_all" << "depth" << "direction" << "op" << "end" << "vertex" << "face" << "offset"
              << "depth2" << "draft" << "thin";
    sketch();
    editSketch();
    // SolidWorks end conditions: Blind, Through All, Through All - Both, Mid-Plane, and Reverse
    // Direction. They map onto "through_all" and "direction".
    const json through = value("through_all", false);
    const bool isThrough = through.is_boolean() ? through.get<bool>() : through == json("true");
    const std::string defaultDirection = feature_.value("op", "") == "cut" ? (isThrough ? "both" : "reverse") : "normal";
    const json dirValue = value("direction", defaultDirection);
    const std::string direction = dirValue.is_string() ? dirValue.get<std::string>() : defaultDirection;
    auto* end = new QComboBox(form_);
    end->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    end->addItem("Blind", "blind");
    end->addItem("Through All", "through");
    end->addItem("Through All - Both", "through-both");
    end->addItem("Mid-Plane", "mid");
    end->addItem("Up To Vertex", "up_to_vertex");
    end->addItem("Up To Surface", "up_to_surface");
    end->addItem("Offset From Surface", "offset_from_surface");
    end->addItem("Up To Next", "up_to_next");
    const std::string endKey = feature_.value("end", "blind");
    end->setCurrentIndex(endKey != "blind" && end->findData(QString::fromStdString(endKey)) >= 0
                             ? end->findData(QString::fromStdString(endKey))
                             : end->findData(isThrough ? (direction == "both" ? "through-both" : "through") : direction == "both" ? "mid" : "blind"));
    rows_->addRow("End condition", end);
    containers_["through_all"] = end;
    auto* reverse = new QCheckBox("Reverse direction", form_);
    reverse->setChecked(direction == "reverse");
    rows_->addRow("", reverse);
    containers_["direction"] = reverse;
    addText("depth", "Depth", true);
    if (!feature_.contains("depth")) {
      edits_["depth"]->setText("10");
      originals_["depth"] = "10";
    }
    addText("vertex", "Vertex [x, y, z]");
    auto* face = new QPushButton(feature_.contains("face") ? "Face set · use the selected face instead" : "Use the face selected in the view", form_);
    face->setToolTip("Select a flat face parallel to the sketch in the 3D view, then click here");
    rows_->addRow("Surface", face);
    containers_["face"] = face;
    connect(face, &QPushButton::clicked, this, [this]() { emit faceSelectorRequested("face"); });
    addText("offset", "Offset distance", true);
    addText("depth2", "Direction 2 depth", true);
    addText("draft", "Draft angle (°, in)", true);
    addText("thin", "Thin feature wall", true);
    op();
    auto sync = [this, end, reverse]() {
      const QString mode = end->currentData().toString();
      const bool both = mode == "mid" || mode == "through-both";
      const bool upTo = mode.startsWith("up_to") || mode == "offset_from_surface";
      reverse->setEnabled(!both && (!upTo || mode == "up_to_next"));
      auto show = [this](const char* key, bool on) { setFieldVisible(key, on); };
      show("depth", mode == "blind" || mode == "mid");
      show("vertex", mode == "up_to_vertex");
      show("face", mode == "up_to_surface" || mode == "offset_from_surface");
      show("offset", mode == "offset_from_surface");
      show("depth2", mode == "blind");
      show("draft", mode == "blind" && !both);
    };
    auto apply = [this, end, reverse, sync]() {
      sync();
      if (refreshing_) return;
      const QString mode = end->currentData().toString();
      const bool through = mode == "through" || mode == "through-both";
      const std::string dir = mode == "mid" || mode == "through-both" ? "both" : reverse->isChecked() ? "reverse" : "normal";
      std::vector<json> ops;
      const bool upTo = mode.startsWith("up_to") || mode == "offset_from_surface";
      const json endValue = upTo ? json(mode.toStdString()) : json();
      if (valueAt(feature_, "end") != endValue && !(endValue.is_null() && !feature_.contains("end"))) {
        if (upTo) setAt(feature_, "end", endValue);
        else feature_.erase("end");
        ops.push_back({{"op", "set"}, {"id", id_.toStdString()}, {"path", "end"}, {"value", endValue}});
      }
      if (mode == "up_to_vertex" && !feature_.contains("vertex")) {
        setAt(feature_, "vertex", json::array({0, 0, 20}));
        ops.push_back({{"op", "set"}, {"id", id_.toStdString()}, {"path", "vertex"}, {"value", json::array({0, 0, 20})}});
      }
      if ((mode == "up_to_surface" || mode == "offset_from_surface") && !feature_.contains("face")) emit faceSelectorRequested("face");
      if (valueAt(feature_, "through_all") != json(through)) {
        setAt(feature_, "through_all", through);
        ops.push_back({{"op", "set"}, {"id", id_.toStdString()}, {"path", "through_all"}, {"value", through}});
      }
      if (valueAt(feature_, "direction") != json(dir)) {
        setAt(feature_, "direction", dir);
        ops.push_back({{"op", "set"}, {"id", id_.toStdString()}, {"path", "direction"}, {"value", dir}});
      }
      if (!ops.empty()) emit editOps(OpList(std::move(ops)), "Edit feature");
    };
    connect(end, &QComboBox::activated, this, apply);
    connect(reverse, &QCheckBox::toggled, this, apply);
    sync();
  } else if (type_ == "revolve") {
    consumed_ << "sketch" << "axis" << "angle" << "op";
    sketch();
    editSketch();
    // Axis: the sketch's horizontal or vertical axis, or one of its centerlines (as in SolidWorks).
    auto* axis = new QComboBox(form_);
    axis->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    axis->addItem("Sketch horizontal axis", QString::fromStdString(json("x").dump()));
    axis->addItem("Sketch vertical axis", QString::fromStdString(json("y").dump()));
    for (const auto& f : doc_.value("features", json::array())) {
      if (f.value("id", "") != feature_.value("sketch", "") || !feature_["sketch"].is_string()) continue;
      int n = 0;
      for (const json& e : f.value("entities", json::array())) {
        if (e.value("type", "") != "line" || !e["a"].is_array() || !e["b"].is_array()) continue;
        try {
          const double ax = e["a"][0].get<double>(), ay = e["a"][1].get<double>();
          const json a = {{"point", {ax, ay}}, {"dir", {e["b"][0].get<double>() - ax, e["b"][1].get<double>() - ay}}};
          axis->addItem(QString("Centerline%1").arg(++n), QString::fromStdString(a.dump()));
        } catch (const std::exception&) {
        }
      }
    }
    const QString current = QString::fromStdString(value("axis", "y").dump());
    if (axis->findData(current) < 0) axis->addItem("Custom: " + current, current);
    axis->setCurrentIndex(axis->findData(current));
    rows_->addRow("Axis of revolution", axis);
    containers_["axis"] = axis;
    connect(axis, &QComboBox::activated, this, [this, axis](int) {
      if (!refreshing_) emitNow("axis", json::parse(axis->currentData().toString().toStdString()));
    });
    addText("angle", "Angle (degrees)", true);
    if (!feature_.contains("angle")) {
      edits_["angle"]->setText("360");
      originals_["angle"] = "360";
    }
    op();
  } else if (type_ == "fillet" || type_ == "chamfer") {
    const bool isFillet = type_ == "fillet";
    const QString key = isFillet ? "r" : "d", key2 = isFillet ? "r2" : "d2";
    consumed_ << key << key2 << "edges" << "faces";
    auto has = [this](const QString& k) { return feature_.contains(k.toStdString()) && !feature_[k.toStdString()].is_null(); };
    const QString mode = has("faces") ? "face" : has(key2) ? "variable" : "constant";
    // SolidWorks types: constant size, variable size (or distance-distance), face fillet.
    auto* kind = new QComboBox(form_);
    kind->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    kind->addItem(isFillet ? "Constant size" : "Distance", "constant");
    kind->addItem(isFillet ? "Variable size" : "Distance-distance", "variable");
    kind->addItem(isFillet ? "Face fillet" : "Face chamfer", "face");
    kind->setCurrentIndex(kind->findData(mode));
    rows_->addRow(isFillet ? "Fillet type" : "Chamfer type", kind);
    connect(kind, &QComboBox::activated, this, [this, kind, key, key2, has](int) {
      if (refreshing_) return;
      const QString next = kind->currentData().toString();
      std::vector<json> ops;
      auto set = [&](const QString& k, const json& v) {
        if (v.is_null()) feature_.erase(k.toStdString());
        else setAt(feature_, k, v);
        ops.push_back({{"op", "set"}, {"id", id_.toStdString()}, {"path", k.toStdString()}, {"value", v}});
      };
      if (next == "variable" && !has(key2)) set(key2, valueAt(feature_, key).is_null() ? json(1) : valueAt(feature_, key));
      if (next != "variable" && has(key2)) set(key2, json());
      if (next == "face" && !has("faces")) { set("faces", json::array()); if (has("edges")) set("edges", json()); }
      if (next != "face" && has("faces")) { set("faces", json()); if (!has("edges")) set("edges", json::array()); }
      if (!ops.empty()) emit editOps(OpList(std::move(ops)), "Edit feature");
    });
    addText(key, isFillet ? (mode == "variable" ? "Start radius" : "Radius") : (mode == "variable" ? "Distance 1" : "Distance"), true);
    if (!feature_.contains(key.toStdString())) {
      edits_[key]->setText("1");
      originals_[key] = "1";
    }
    if (mode == "variable") addText(key2, isFillet ? "End radius" : "Distance 2", true);
    if (mode == "face") addSelectionFields("faces", "Faces (every edge around them; click the model to add or remove)");
    else addSelectionFields("edges", "Edges (click the model to add or remove)");
  } else if (type_ == "thicken") {
    consumed_ << "faces" << "thickness" << "flip" << "op";
    addText("thickness", "Thickness", true);
    addCheck("flip", "Inward (cut)", feature_.value("flip", false));
    addSelectionFields("faces", "Faces to thicken (click the model to add or remove)");
  } else if (type_ == "cavity") {
    consumed_ << "margin" << "shrink" << "parting_z";
    addText("margin", "Block margin", true);
    addText("shrink", "Shrinkage (%)", true);
    addText("parting_z", "Parting plane Z (empty = middle)", true);
  } else if (type_ == "base_flange") {
    consumed_ << "sketch" << "thickness" << "bend_radius";
    addSketchFields("sketch", "Sheet outline");
    editSketch();
    addText("thickness", "Sheet thickness", true);
    addText("bend_radius", "Bend radius", true);
  } else if (type_ == "edge_flange") {
    consumed_ << "edges" << "edge" << "length" << "thickness" << "radius";
    addText("length", "Flange length", true);
    addText("thickness", "Sheet thickness", true);
    addText("radius", "Bend radius", true);
    addSelectionFields("edges", "Edge (one straight edge of the sheet)");
  } else if (type_ == "structural_member") {
    consumed_ << "sketch" << "size" << "wall" << "corners";
    addSketchFields("sketch", "Layout sketch (lines)");
    editSketch();
    addText("size", "Square tube size", true);
    addText("wall", "Wall (0 = solid bar)", true);
    addCombo("corners", "Corners", {"miter", "overlap"}, QString::fromStdString(feature_.value("corners", "miter")));
  } else if (type_ == "flat_pattern") {
    consumed_ << "k_factor";
    addText("k_factor", "K-factor (0.44 = typical; 0.5 = neutral axis in the middle)", true);
  } else if (type_ == "knit") {
    consumed_ << "tolerance" << "op" << "sketches";
    addIdListField("sketches", "Sketches to knit (their regions are the patches)", true);
    addText("tolerance", "Knit tolerance (gaps up to this close)", true);
    op();
  } else if (type_ == "trim") {
    consumed_ << "plane" << "offset" << "flip";
    addCombo("plane", "Trim plane", {"XY", "XZ", "YZ"}, feature_.contains("plane") && feature_["plane"].is_string() ? QString::fromStdString(feature_["plane"].get<std::string>()) : "XY");
    addText("offset", "Offset", true);
    addCheck("flip", "Keep the other side", feature_.value("flip", false));
  } else if (type_ == "rib") {
    consumed_ << "sketch" << "thickness" << "flip";
    addSketchFields("sketch", "Rib sketch (an open line)");
    editSketch();
    addText("thickness", "Thickness", true);
    addCheck("flip", "Flip material side", feature_.value("flip", false));
  } else if (type_ == "wrap") {
    consumed_ << "sketch" << "face" << "depth" << "kind" << "method";
    addSketchFields("sketch", "Profile");
    editSketch();
    addCombo("kind", "Type", {"emboss", "deboss"}, QString::fromStdString(feature_.value("kind", "emboss")));
    addCombo("method", "Method", {"unroll", "project"}, QString::fromStdString(feature_.value("method", "unroll")));
    addText("depth", "Depth", true);
    auto* face = new QPushButton(feature_.contains("face") ? "Face set · use the selected cylinder instead" : "Use the cylinder face selected in the view", form_);
    rows_->addRow("Face", face);
    containers_["face"] = face;
    connect(face, &QPushButton::clicked, this, [this]() { emit faceSelectorRequested("face"); });
  } else if (type_ == "draft") {
    consumed_ << "angle" << "faces" << "neutral" << "reverse";
    addText("angle", "Draft angle (°)", true);
    addCheck("reverse", "Reverse direction (flare out)", feature_.value("reverse", false));
    auto* neutral = new QPushButton("Neutral plane: use the face selected in the view", form_);
    neutral->setToolTip("The neutral face keeps its size; the faces lean away from it. Default: the bottom face.");
    rows_->addRow("Neutral plane", neutral);
    containers_["neutral"] = neutral;
    connect(neutral, &QPushButton::clicked, this, [this]() { emit faceSelectorRequested("neutral"); });
    addSelectionFields("faces", "Faces to draft (click the model to add or remove)");
  } else if (type_ == "sweep") {
    consumed_ << "sketch" << "path" << "op" << "twist" << "end_scale";
    addSketchFields("sketch", "Profile");
    addSketchFields("path", "Path");
    addText("twist", "Twist along path (°)", true);
    addText("end_scale", "End size (× the profile)", true);
    op();
  } else if (type_ == "loft") {
    consumed_ << "op" << "sketches";
    addIdListField("sketches", "Profiles (lofted in this order)", true);
    op();
  } else if (type_ == "shell") {
    consumed_ << "thickness" << "faces";
    addText("thickness", "Thickness", true);
    if (!feature_.contains("thickness")) {
      edits_["thickness"]->setText("1");
      originals_["thickness"] = "1";
    }
    addSelectionFields("faces", "Faces to remove (click the model to add or remove)");
  } else if (type_ == "hole") {
    consumed_ << "plane" << "points" << "size" << "kind" << "d" << "depth" << "through" << "cbore_d" << "cbore_depth";
    addPlaneField("plane", "Plane / face");
    pointLists_ << "points";
    addText("points", "Hole centers (x, y in mm; ; between holes)");
    if (feature_.contains("size")) {
      auto* size = addCombo("size", "Thread size", {"M2", "M2.5", "M3", "M4", "M5", "M6", "M8", "M10", "M12"},
                            QString::fromStdString(feature_.value("size", "M3")));
      size->setEditable(true);
      connect(size->lineEdit(), &QLineEdit::editingFinished, this, [this, size]() { emitNow("size", size->currentText().toStdString()); });
    } else {
      addText("d", "Diameter", true);
      if (!feature_.contains("d")) {
        edits_["d"]->setText("3.4");
        originals_["d"] = "3.4";
      }
    }
    if (feature_.contains("size")) addCombo("kind", "Hole kind", {"clearance", "tap"}, QString::fromStdString(feature_.value("kind", "clearance")));
    auto* end = addCombo("through", "End condition", {"false", "true"}, feature_.value("through", false) ? "true" : "false");
    end->setItemText(0, "Blind");
    end->setItemText(1, "Through all");
    addText("depth", "Depth", true);
    if (!feature_.contains("depth")) {
      edits_["depth"]->setText("10");
      originals_["depth"] = "10";
    }
    auto depthVisible = [this, end]() { setFieldVisible("depth", end->currentData().toString() != "true"); };
    connect(end, &QComboBox::activated, this, depthVisible);
    depthVisible();
    // Hole type (Hole Wizard): simple, or counterbore with its own diameter and depth.
    auto* kind = new QComboBox(form_);
    kind->addItem("Simple", "simple");
    kind->addItem("Counterbore", "cbore");
    kind->setCurrentIndex(feature_.contains("cbore_d") ? 1 : 0);
    rows_->addRow("Hole type", kind);
    if (feature_.contains("cbore_d")) {
      addText("cbore_d", "Counterbore diameter", true);
      addText("cbore_depth", "Counterbore depth", true);
    }
    connect(kind, &QComboBox::activated, this, [this, kind](int) {
      if (refreshing_) return;
      std::vector<json> ops;
      if (kind->currentData().toString() == "cbore" && !feature_.contains("cbore_d")) {
        double d = 3;
        try { d = feature_.value("d", json(3)).get<double>(); } catch (...) {}
        ops.push_back({{"op", "set"}, {"id", id_.toStdString()}, {"path", "cbore_d"}, {"value", d * 1.8}});
        ops.push_back({{"op", "set"}, {"id", id_.toStdString()}, {"path", "cbore_depth"}, {"value", d}});
      } else if (kind->currentData().toString() == "simple" && feature_.contains("cbore_d")) {
        ops.push_back({{"op", "set"}, {"id", id_.toStdString()}, {"path", "cbore_d"}, {"value", nullptr}});
        ops.push_back({{"op", "set"}, {"id", id_.toStdString()}, {"path", "cbore_depth"}, {"value", nullptr}});
      }
      if (!ops.empty()) emit editOps(OpList(std::move(ops)), "Hole type");
    });
  } else if (type_ == "linear_pattern") {
    consumed_ << "features" << "direction" << "count" << "spacing" << "extent" << "direction2" << "count2" << "spacing2" << "extent2";
    addIdListField("features", "Features to repeat", false);
    addAxisField("direction", "Direction");
    addText("count", "Count (including original)", true);
    addText("spacing", "Spacing", true);
    if (feature_.contains("extent")) addText("extent", "Extent", true);
    if (feature_.contains("direction2")) addAxisField("direction2", "Second direction");
    if (feature_.contains("count2")) addText("count2", "Second count", true);
    if (feature_.contains("spacing2")) addText("spacing2", "Second spacing", true);
    if (feature_.contains("extent2")) addText("extent2", "Second extent", true);
  } else if (type_ == "circular_pattern") {
    consumed_ << "features" << "axis" << "count" << "angle";
    addIdListField("features", "Features to repeat", false);
    addAxisField("axis", "Axis");
    addText("count", "Count (including original)", true);
    addText("angle", "Angle (degrees)", true);
    if (!feature_.contains("angle")) {
      edits_["angle"]->setText("360");
      originals_["angle"] = "360";
    }
  } else if (type_ == "mirror") {
    consumed_ << "features" << "plane";
    addIdListField("features", "Features to mirror", false);
    addPlaneField("plane", "Mirror plane");
  } else if (type_ == "plane") {
    consumed_ << "plane" << "offset" << "angle" << "axis" << "points";
    if (feature_.contains("points")) addText("points", "Through points [[x, y, z] ×3]");
    else if (feature_.contains("midplane")) {
      consumed_ << "midplane";
      auto* note = new QLabel("Halfway between the two parallel faces you picked. To use other faces, Cancel, "
                              "Ctrl-click the two faces and click Mid Plane again.", form_);
      note->setWordWrap(true);
      note->setObjectName("panelHint");
      rows_->addRow(note);
    } else {
      addPlaneField("plane", "Reference");
      addText("offset", "Offset distance", true);
      addText("angle", "Angle (degrees)", true);
      if (feature_.contains("axis")) addText("axis", "About axis");
    }
  } else if (type_ == "axis") {
    consumed_ << "axis" << "points";
    if (feature_.contains("points")) addText("points", "Through points [[x, y, z] ×2]");
    else addAxisField("axis", "Axis");
  } else if (type_ == "coordinate_system") {
    consumed_ << "origin" << "x" << "z";
    addText("origin", "Origin (x, y, z in mm)");
    addText("x", "X direction (x, y, z)");
    addText("z", "Z direction (x, y, z)");
  } else if (type_ == "point") {
    consumed_ << "at" << "face";
    if (feature_.contains("face")) {
      auto* note = new QLabel("At the center of the face you picked.", form_);
      note->setObjectName("panelHint");
      rows_->addRow(note);
    } else {
      addText("at", "Position (x, y, z in mm)");
    }
    auto* face = new QPushButton("Use the center of the face selected in the view", form_);
    rows_->addRow("", face);
    connect(face, &QPushButton::clicked, this, [this]() { emit faceSelectorRequested("face"); });
  } else if (type_ == "sketch") {
    consumed_ << "plane" << "entities" << "relations";
    addPlaneField("plane", "Plane");
    auto* note = new QLabel("The 2D view is normal to the sketch. Click a dimension to enter a number, or enable Use expression in its dialog. Relation tools: parallel, perpendicular, collinear, tangent, equal and symmetry.", form_);
    note->setWordWrap(true);
    note->setObjectName("panelHint");
    rows_->addRow(note);
  }
  // Assemblies: which part the feature builds in (Edit Part in SolidWorks), as a list of parts.
  const json parts = doc_.value("parts", json::array());
  if (parts.is_array() && !parts.empty() && !expressionMode()) {
    consumed_ << "part";
    auto* combo = new QComboBox(form_);
    combo->setObjectName("edit:part");
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(10);
    combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    for (const auto& p : parts)
      combo->addItem(QString::fromStdString(p.value("name", p.value("id", ""))), QString::fromStdString(p.value("id", "")));
    const QString current = QString::fromStdString(feature_.value("part", parts[0].value("id", "")));
    combo->setCurrentIndex(std::max(0, combo->findData(current)));
    combo->setToolTip("The part this feature is built in");
    rows_->addRow("In part", combo);
    containers_["part"] = combo;
    connect(combo, &QComboBox::activated, this, [this, combo](int) {
      if (!refreshing_) emitNow("part", combo->currentData().toString().toStdString());
    });
  }
  for (auto it = feature_.begin(); it != feature_.end(); ++it) {
    const QString key = QString::fromStdString(it.key());
    if (!consumed_.contains(key)) addGenericRows(it.value(), key, 0);
  }
  for (auto it = edits_.begin(); it != edits_.end(); ++it) updateEvaluated(it.key());
  refreshing_ = false;
}

void EditFeaturePanel::setStatus(const cad::FeatureStatus* status) {
  hasStatus_ = status != nullptr;
  if (status) status_ = *status;
  error_->hide();
  fix_->hide();
  repair_->hide();
  fixOp_ = json();
  messageHint_ = false;
  if (!status || (status->message.empty() && status->warning.empty())) return;
  // Nothing picked yet (a new fillet, shell, draft, thicken, edge flange): say what to click, as a
  // hint, not as a red error with "Ask AI to fix".
  if (awaitingPicks()) {
    const QString what = type_ == "shell" ? "the faces to remove (open faces)"
                       : type_ == "draft" ? "the side faces to draft"
                       : type_ == "thicken" ? "the faces to thicken"
                       : type_ == "edge_flange" ? "one straight edge of the sheet"
                       : pickKind() == "face" ? "the faces" : "the edges";
    error_->setText("Click " + what + " on the model. They are listed below as you pick them.");
    error_->setStyleSheet(kHintStyle);
    error_->show();
    messageHint_ = true;
    return;
  }
  error_->setStyleSheet(kErrorStyle);
  QString text = QString::fromStdString(status->message.empty() ? "⚠ " + status->warning : status->message);
  QString suggestion = QString::fromStdString(status->suggestion);
  error_->setToolTip({});
  // Engine messages a user can't act on, said in terms of what they see in this panel.
  if (type_ == "hole" && text.contains("removes nothing")) {
    error_->setToolTip(text);
    text = "⚠ This hole doesn't reach the part yet. Pick the Plane / face it goes into, then type the hole centers (x, y in mm on that plane).";
    suggestion.clear();
  } else if (text.contains("StdFail_NotDone") || text.contains("command not done")) {
    error_->setToolTip(text);  // the kernel's words, for whoever debugs it
    text = "The geometry kernel couldn't build this shape with these values.";
    if (suggestion.isEmpty())
      suggestion = type_ == "revolve" ? "Check that the sketch is closed and lies on one side of the axis."
                                      : "Check that the sketch is closed and the sizes are reasonable, or Ask AI to fix.";
  }
  if (!suggestion.isEmpty()) text += "\n→ " + suggestion;
  error_->setText(text);
  error_->show();
  if (status->status == "error") repair_->show();
  if (status->fix.is_object() && status->fix.contains("path") && status->fix.contains("value")) {
    fixOp_ = {{"op", "set"}, {"id", id_.toStdString()}, {"path", status->fix["path"]}, {"value", status->fix["value"]}};
    const json& v = status->fix["value"];
    fix_->setText(v.is_number() ? "Use " + showValue(v) : "Apply suggestion");
    fix_->show();
  }
}

void EditFeaturePanel::setBuild(BuildPtr build) {
  build_ = std::move(build);
  refreshing_ = true;
  for (auto it = edits_.begin(); it != edits_.end(); ++it) {
    const QString path = it.key();
    if (numeric_.contains(path) && !expressionMode() && !pending_.contains(path)) {
      const QString shown = displayValue(path);
      it.value()->setText(shown);
      originals_[path] = shown;
    }
    updateEvaluated(path);
  }
  refreshing_ = false;
}

void EditFeaturePanel::setPickDisplay(bool on) {
  if (pickDisplay_) pickDisplay_->setChecked(on);
}

void EditFeaturePanel::setSelection(const QString& rule, const QStringList& rows) {
  if (selectionRule_) selectionRule_->setText(rule);
  if (!selection_) return;
  selection_->clear();
  for (int i = 0; i < rows.size(); ++i) {
    auto* item = new QListWidgetItem(selection_);
    auto* row = new QWidget(selection_);
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(4, 1, 1, 1);
    auto* text = new QLabel(rows[i], row);
    text->setToolTip(rows[i]);
    auto* remove = new QPushButton("×", row);
    remove->setFixedSize(24, 22);
    remove->setStyleSheet("padding: 0px;");
    remove->setToolTip("Remove from this selector");
    lay->addWidget(text, 1);
    lay->addWidget(remove);
    selection_->setItemWidget(item, row);
    item->setSizeHint(row->sizeHint());
    connect(remove, &QPushButton::clicked, this, [this, i]() { emit removePickRequested(i); });
  }
}

QLineEdit* EditFeaturePanel::addText(const QString& path, const QString& label, bool numeric) {
  if (numeric) numeric_.insert(path);
  const json current = valueAt(feature_, path);
  if (!expressionMode() && numberList(current, 2, 3)) vectors_.insert(path);
  auto* edit = new QLineEdit(displayValue(path), form_);
  edit->setObjectName("edit:" + path);
  edit->setCursorPosition(0);  // a long name shows its start, not its end
  if (current.is_null()) {
    edit->setPlaceholderText("optional");
    edit->setToolTip("Optional: leave empty when not used");
  }
  edit->setMinimumWidth(80);
  auto* evaluated = new QLabel(form_);
  evaluated->setObjectName("panelHint");
  evaluated->setMinimumWidth(42);
  auto* box = new QWidget(form_);
  auto* lay = new QHBoxLayout(box);
  lay->setContentsMargins(0, 0, 0, 0);
  lay->setSpacing(4);
  lay->addWidget(edit, 1);
  lay->addWidget(evaluated);
  rows_->addRow(label, box);
  edits_[path] = edit;
  evaluated_[path] = evaluated;
  containers_[path] = box;
  originals_[path] = edit->text();
  connect(edit, &QLineEdit::textChanged, this, [this, path](const QString&) {
    if (refreshing_) return;
    pending_.insert(path);
    updateEvaluated(path);
    debounce_.start();
  });
  connect(edit, &QLineEdit::editingFinished, this, [this, path]() {
    if (refreshing_ || !pending_.contains(path)) return;
    json value;
    if (fieldValue(path, value)) emitNow(path, value);
  });
  if (numeric) {
    edit->setToolTip(expressionMode() ? "A number, parameter name, or expression such as width/2 + 3"
                                      : "Enter a number. Turn on Expressions to edit parameters or formulas");
  }
  return edit;
}

QComboBox* EditFeaturePanel::addCombo(const QString& path, const QString& label, const QStringList& values, const QString& current) {
  auto* combo = new QComboBox(form_);
  combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  combo->setMinimumContentsLength(8);
  combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  for (const QString& value : values) combo->addItem(value, value);
  int index = combo->findData(current);
  if (index < 0) {
    combo->addItem(current, current);
    index = combo->count() - 1;
  }
  combo->setCurrentIndex(index);
  rows_->addRow(label, combo);
  containers_[path] = combo;
  connect(combo, &QComboBox::activated, this, [this, combo, path](int) {
    if (!refreshing_) emitNow(path, combo->currentData().toString().toStdString());
  });
  return combo;
}

void EditFeaturePanel::addPlaneField(const QString& path, const QString& label) {
  if (expressionMode()) {
    addText(path, label + " (datum ID or JSON)");
    return;
  }
  auto* combo = new QComboBox(form_);
  combo->setObjectName("edit:" + path);
  combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  combo->setMinimumContentsLength(12);
  combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  auto add = [combo](const QString& text, const json& value) {
    combo->addItem(text, QString::fromStdString(value.dump()));
  };
  add("XY — global top plane", "XY");
  add("XZ — global front plane", "XZ");
  add("YZ — global right plane", "YZ");
  for (const auto& f : doc_.value("features", json::array())) {  // reference planes before this feature
    if (f.value("id", "") == id_.toStdString()) break;
    if (f.value("type", "") == "plane") add(QString::fromStdString(f.value("name", f.value("id", ""))) + " — reference plane", f.value("id", ""));
  }
  const json current = valueAt(feature_, path);
  int index = combo->findData(QString::fromStdString(current.dump()));
  if (index < 0) {
    add(current.is_string() ? "Custom reference — " + showValue(current) : "Custom face / frame — " + showValue(current), current);
    index = combo->count() - 1;
  }
  combo->setCurrentIndex(index);
  combo->setToolTip("Global datum IDs never depend on face numbering. Turn on Expressions to edit a custom face or frame reference.");
  rows_->addRow(label, combo);
  containers_[path] = combo;
  connect(combo, &QComboBox::activated, this, [this, combo, path](int) {
    if (refreshing_) return;
    try {
      emitNow(path, json::parse(combo->currentData().toString().toStdString()));
    } catch (...) {
    }
  });
}

QCheckBox* EditFeaturePanel::addCheck(const QString& path, const QString& label, bool checked) {
  auto* check = new QCheckBox(form_);
  check->setChecked(checked);
  rows_->addRow(label, check);
  containers_[path] = check;
  connect(check, &QCheckBox::toggled, this, [this, path](bool on) { if (!refreshing_) emitNow(path, on); });
  return check;
}

void EditFeaturePanel::addGenericRows(const json& node, const QString& path, int depth) {
  const bool point = node.is_array() && node.size() <= 3 && std::all_of(node.begin(), node.end(), [](const json& v) { return v.is_primitive(); });
  if ((node.is_object() || (node.is_array() && !point)) && depth < 3 && !node.empty()) {
    for (auto it = node.begin(); it != node.end(); ++it) {
      const QString key = node.is_array() ? QString::number(std::distance(node.begin(), it)) : QString::fromStdString(it.key());
      addGenericRows(it.value(), path + "." + key, depth + 1);
    }
    return;
  }
  QString label = path;
  label.replace(".", " › ");
  double evaluated = 0;
  addText(path, label, node.is_number() || evaluatedNumber(node, build_, evaluated));
}

void EditFeaturePanel::addSketchFields(const QString& path, const QString& label) {
  QStringList ids;
  for (const auto& f : doc_.value("features", json::array())) {
    const QString id = QString::fromStdString(f.value("id", ""));
    if (id == id_) break;
    if (f.value("type", "") == "sketch") ids << id;
  }
  const json currentValue = valueAt(feature_, path);
  const QString current = currentValue.is_string() ? QString::fromStdString(currentValue.get<std::string>()) : QString();
  auto* combo = addCombo(path, label, ids, current);
  for (int i = 0; i < combo->count(); ++i) {
    const QString id = combo->itemData(i).toString();
    for (const auto& f : doc_.value("features", json::array()))
      if (f.value("id", "") == id.toStdString()) combo->setItemText(i, QString::fromStdString(f.value("name", f.value("id", ""))) + " [" + id + "]");
  }
}

void EditFeaturePanel::addGroup(const QString& title, const QString& icon) {
  auto* b = new QToolButton(form_);
  b->setText(title);
  b->setCheckable(true);
  b->setChecked(!QSettings().value("panelCollapsed/" + title, false).toBool());
  b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  b->setArrowType(b->isChecked() ? Qt::DownArrow : Qt::RightArrow);
  if (!icon.isEmpty()) b->setIcon(theme::icon(icon));
  b->setAutoRaise(true);
  b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  b->setStyleSheet("QToolButton { font-weight: 600; text-align: left; padding: 3px 2px; border-bottom: 1px solid rgba(128,128,128,.35); }");
  b->setToolTip("Click to fold or unfold");
  connect(b, &QToolButton::toggled, this, [this, b, title](bool open) {
    b->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    QSettings().setValue("panelCollapsed/" + title, !open);
    applyGroups();
  });
  rows_->addRow(b);
  groups_ << b;
}

void EditFeaturePanel::applyGroups() {
  QList<int> starts;
  for (QToolButton* g : groups_) {
    int row = -1;
    QFormLayout::ItemRole role;
    rows_->getWidgetPosition(g, &row, &role);
    starts << row;
  }
  for (int i = 0; i < groups_.size(); ++i) {
    if (starts[i] < 0) continue;
    const int end = i + 1 < starts.size() && starts[i + 1] >= 0 ? starts[i + 1] : rows_->rowCount();
    for (int r = starts[i] + 1; r < end; ++r) {
      QLayoutItem* field = rows_->itemAt(r, QFormLayout::FieldRole);
      const bool hidden = field && field->widget() && hiddenFields_.contains(field->widget());
      rows_->setRowVisible(r, groups_[i]->isChecked() && !hidden);
    }
  }
}

void EditFeaturePanel::setFieldVisible(const QString& path, bool on) {
  QWidget* w = containers_.value(path);
  if (!w) return;
  if (on) hiddenFields_.remove(w);
  else hiddenFields_.insert(w);
  rows_->setRowVisible(w, on);
  applyGroups();  // a folded group keeps the row hidden
}

void EditFeaturePanel::addIdListField(const QString& path, const QString& label, bool sketches) {
  if (expressionMode()) {
    addText(path, label + " (JSON list of ids)");
    return;
  }
  static const QSet<std::string> notSolid = {"sketch", "plane", "axis", "point", "coordinate_system"};
  auto* list = new QListWidget(form_);
  list->setObjectName("edit:" + path);
  list->setToolTip(sketches ? "Check the sketches to use" : "Check the features to use");
  const json current = valueAt(feature_, path);
  QStringList chosen;
  if (current.is_array())
    for (const json& v : current)
      if (v.is_string()) chosen << QString::fromStdString(v.get<std::string>());
  int shown = 0;
  for (const auto& f : doc_.value("features", json::array())) {
    const std::string id = f.value("id", "");
    if (id == id_.toStdString()) break;
    const std::string type = f.value("type", "");
    if (sketches ? type != "sketch" : notSolid.contains(type)) continue;
    const QString qid = QString::fromStdString(id);
    auto* item = new QListWidgetItem(QString::fromStdString(f.value("name", id)), list);
    item->setData(Qt::UserRole, qid);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
    item->setCheckState(chosen.contains(qid) ? Qt::Checked : Qt::Unchecked);
    item->setToolTip(QString::fromStdString(type) + " · " + qid);
    ++shown;
  }
  if (!shown) new QListWidgetItem(sketches ? "No sketches before this feature" : "No features before this one", list);
  list->setFixedHeight(std::min(160, 8 + 22 * std::max(1, shown)));
  list->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  auto* title = new QLabel(label, form_);
  title->setWordWrap(true);
  rows_->addRow(title);
  rows_->addRow(list);
  containers_[path] = list;
  connect(list, &QListWidget::itemChanged, this, [this, list, path](QListWidgetItem*) {
    if (refreshing_) return;
    // Keep the order already chosen (it matters for a loft); newly checked ones go at the end.
    QStringList checked;
    for (int i = 0; i < list->count(); ++i)
      if (list->item(i)->checkState() == Qt::Checked) checked << list->item(i)->data(Qt::UserRole).toString();
    json out = json::array();
    const json before = valueAt(feature_, path);
    if (before.is_array())
      for (const json& v : before)
        if (v.is_string() && checked.contains(QString::fromStdString(v.get<std::string>()))) out.push_back(v);
    for (const QString& id : checked)
      if (std::find(out.begin(), out.end(), json(id.toStdString())) == out.end()) out.push_back(id.toStdString());
    emitNow(path, out);
  });
}

void EditFeaturePanel::addAxisField(const QString& path, const QString& label) {
  const json current = valueAt(feature_, path);
  if (expressionMode()) {
    addText(path, label + " (x / y / z, an axis id, or JSON)");
    return;
  }
  auto* combo = new QComboBox(form_);
  combo->setObjectName("edit:" + path);
  combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  auto add = [combo](const QString& text, const json& v) { combo->addItem(text, QString::fromStdString(v.dump())); };
  add("X axis (global)", "x");
  add("Y axis (global)", "y");
  add("Z axis (global)", "z");
  for (const auto& f : doc_.value("features", json::array())) {
    if (f.value("id", "") == id_.toStdString()) break;
    if (f.value("type", "") == "axis") add(QString::fromStdString(f.value("name", f.value("id", ""))) + " (reference axis)", f.value("id", ""));
  }
  int index = combo->findData(QString::fromStdString(current.dump()));
  if (index < 0 && current.is_string()) {  // "-x", "X": same axis written another way
    const QString c = QString::fromStdString(current.get<std::string>()).toLower();
    if (c == "x" || c == "y" || c == "z") index = combo->findData(QString::fromStdString(json(c.toStdString()).dump()));
  }
  if (index < 0 && !current.is_null()) {
    add("Custom: " + showValue(current), current);
    index = combo->count() - 1;
  }
  combo->setCurrentIndex(std::max(0, index));
  combo->setToolTip("Turn on Expressions to type another direction");
  rows_->addRow(label, combo);
  containers_[path] = combo;
  connect(combo, &QComboBox::activated, this, [this, combo, path](int) {
    if (refreshing_) return;
    try {
      emitNow(path, json::parse(combo->currentData().toString().toStdString()));
    } catch (...) {
    }
  });
}

bool EditFeaturePanel::awaitingPicks() const {
  const QString kind = pickKind();
  if (kind.isEmpty()) return false;
  auto empty = [this](const char* key) {
    return !feature_.contains(key) || feature_[key].is_null() || (feature_[key].is_array() && feature_[key].empty());
  };
  if (kind == "face") return empty("faces");
  return empty("edges") && empty("edge");
}

QStringList EditFeaturePanel::visibleLabels() const {
  QStringList out;
  for (int r = 0; r < rows_->rowCount(); ++r) {
    QLayoutItem* label = rows_->itemAt(r, QFormLayout::LabelRole);
    if (label && label->widget() && label->widget()->isVisibleTo(form_))
      if (auto* l = qobject_cast<QLabel*>(label->widget())) out << l->text();
  }
  return out;
}

QString EditFeaturePanel::message() const { return error_->isVisibleTo(this) ? error_->text() : QString(); }

QStringList EditFeaturePanel::groupTitles() const {
  QStringList out;
  for (QToolButton* g : groups_) out << g->text();
  return out;
}

void EditFeaturePanel::setGroupCollapsed(const QString& title, bool collapsed) {
  for (QToolButton* g : groups_)
    if (g->text() == title) g->setChecked(!collapsed);
}

int EditFeaturePanel::visibleRowCount() const {
  int n = 0;
  for (int r = 0; r < rows_->rowCount(); ++r) {
    QLayoutItem* it = rows_->itemAt(r, QFormLayout::FieldRole);
    if (!it) it = rows_->itemAt(r, QFormLayout::SpanningRole);
    if (it && it->widget() && it->widget()->isVisibleTo(form_)) ++n;
  }
  return n;
}

void EditFeaturePanel::addSelectionFields(const QString&, const QString& label) {
  addGroup(label, "select");
  selectionRule_ = new QLabel(form_);
  selectionRule_->setWordWrap(true);
  selectionRule_->setObjectName("panelHint");
  rows_->addRow(selectionRule_);
  selection_ = new QListWidget(form_);
  selection_->setMinimumHeight(96);
  selection_->setMaximumHeight(180);
  selection_->setToolTip("Click an item to highlight it. Use × or Delete to remove it.");
  rows_->addRow(selection_);
  pickDisplay_ = new QCheckBox("Pick on the pre-feature body", form_);
  pickDisplay_->setChecked(true);
  pickDisplay_->setToolTip("Uncheck to see the model through this feature; later features stay rolled back until editing finishes");
  rows_->addRow(pickDisplay_);
  connect(pickDisplay_, &QCheckBox::toggled, this, [this](bool on) { if (!refreshing_) emit pickDisplayRequested(on); });
  connect(selection_, &QListWidget::currentRowChanged, this, [this](int row) { if (row >= 0) emit hoverPickRequested(row); });
  auto* remove = new QShortcut(QKeySequence(Qt::Key_Delete), selection_);
  remove->setContext(Qt::WidgetWithChildrenShortcut);
  connect(remove, &QShortcut::activated, this, [this]() {
    if (selection_ && selection_->currentRow() >= 0) emit removePickRequested(selection_->currentRow());
  });
}

bool EditFeaturePanel::fieldValue(const QString& path, json& value) const {
  if (!edits_.contains(path)) return false;
  const QString text = edits_[path]->text().trimmed();
  if (text.isEmpty()) {  // an empty box means "not set" (the key is removed)
    value = nullptr;
    return true;
  }
  if (vectors_.contains(path)) {
    if (text.startsWith('[')) {  // JSON typed or pasted in: keep it working
      value = parseTyped(text);
      return value.is_array();
    }
    return parseVector(text, value);
  }
  if (pointLists_.contains(path) && !text.startsWith('[')) {
    value = json::array();
    for (const QString& point : text.split(';', Qt::SkipEmptyParts)) {
      json p;
      if (!parseVector(point, p) || p.size() < 2 || p.size() > 3) return false;
      value.push_back(p);
    }
    return !value.empty();
  }
  if (numeric_.contains(path) && !expressionMode()) {
    bool ok = false;
    const double number = edits_[path]->text().trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(number)) return false;
    value = number;
    return true;
  }
  value = parseTyped(edits_[path]->text());
  return true;
}

QString EditFeaturePanel::displayValue(const QString& path) const {
  const json v = valueAt(feature_, path);
  if (v.is_null()) return {};
  if (vectors_.contains(path) && numberList(v, 1, 4)) return vectorText(v);
  if (pointLists_.contains(path) && v.is_array() && std::all_of(v.begin(), v.end(), [](const json& p) { return numberList(p, 2, 3); })) {
    QStringList points;
    for (const json& p : v) points << vectorText(p);
    return points.join("; ");
  }
  return editableValue(v, build_, numeric_.contains(path), expressionMode());
}

void EditFeaturePanel::updateEvaluated(const QString& path) {
  if (!evaluated_.contains(path) || !edits_.contains(path)) return;
  QLabel* label = evaluated_[path];
  label->clear();
  label->setToolTip({});
  if (edits_[path]->text().trimmed().isEmpty()) return;  // not set
  if (vectors_.contains(path) || pointLists_.contains(path)) {
    json value;
    if (!fieldValue(path, value)) {
      label->setText("?");
      label->setToolTip(pointLists_.contains(path) ? "Type x, y for each hole, with ; between holes: 10, 5; 20, 5"
                                                   : "Type numbers separated by commas: 0, 0, 1");
    }
    return;
  }
  if (numeric_.contains(path) && !expressionMode()) {
    json value;
    if (!fieldValue(path, value)) {
      label->setText("?");
      label->setToolTip("Enter a number, or turn on Expressions");
    }
    return;
  }
  const json value = parseTyped(edits_[path]->text());
  if (!value.is_string() || !build_) return;
  try {
    const double result = cad::evalValue(value, build_->paramsOf(id_.toStdString()), path.toStdString());
    label->setText("= " + QString::number(result, 'g', 8));
    label->setToolTip("Evaluated with the document parameters");
  } catch (const std::exception& e) {
    if (numeric_.contains(path)) {
      label->setText("?");
      label->setToolTip(e.what());
    }
  }
}

void EditFeaturePanel::emitNow(const QString& path, const json& value) {
  pending_.remove(path);
  if (pending_.isEmpty()) debounce_.stop();
  if (path.isEmpty()) return;
  if (valueAt(feature_, path) == value) {
    originals_[path] = edits_.value(path) ? edits_[path]->text() : QString();
    return;
  }
  setAt(feature_, path, value);
  const QString shown = displayValue(path);
  originals_[path] = shown;
  if (edits_.contains(path) && edits_[path]->text() != shown) {
    refreshing_ = true;
    edits_[path]->setText(shown);
    refreshing_ = false;
  }
  updateEvaluated(path);
  emit editOps({{{"op", "set"}, {"id", id_.toStdString()}, {"path", path.toStdString()}, {"value", value}}}, "Edit feature");
}
