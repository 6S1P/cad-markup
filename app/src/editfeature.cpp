#include "editfeature.h"
#include "theme.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLineEdit>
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
  error_->setStyleSheet("background: rgba(217,83,79,.12); border: 1px solid rgba(217,83,79,.45); border-radius: 6px; padding: 6px;");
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
      if (it == edits_.end() || !fieldValue(path, value)) continue;
      // Finish entering a formula before turning the field into a protected link.
      if (numeric_.contains(path) && value.is_string()) continue;
      emitNow(path, value);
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

void EditFeaturePanel::focusPrimaryNumber() {
  QStringList preferred;
  if (type_ == "fillet") preferred = {"r", "r2"};
  else if (type_ == "chamfer") preferred = {"d", "d2"};
  else if (type_ == "extrude" || type_ == "extrude_cut" || type_ == "shell") preferred = {"depth", "thickness"};
  else if (type_ == "hole") preferred = {"d", "depth", "cbore_d"};
  for (const QString& key : preferred) {
    if (edits_.contains(key) && numeric_.contains(key) && edits_[key]->isVisible()) {
      edits_[key]->setFocus(Qt::OtherFocusReason);
      edits_[key]->selectAll();
      return;
    }
  }
  for (auto it = edits_.begin(); it != edits_.end(); ++it) {
    if (numeric_.contains(it.key()) && it.value()->isVisible()) {
      it.value()->setFocus(Qt::OtherFocusReason);
      it.value()->selectAll();
      return;
    }
  }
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
  inactive_.clear();
  originals_.clear();
  numeric_.clear();
  consumed_.clear();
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
      auto show = [this](const char* key, bool on) {
        if (!containers_.contains(key)) return;
        auto* row=containers_[key];
        if (on) inactive_.remove(row);
        else inactive_.insert(row);
        rows_->setRowVisible(row,on);
      };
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
    consumed_ << "op";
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
    if (feature_.contains("points") && feature_["points"].is_array()) {
      for (int i=0;i<int(feature_["points"].size());++i) {
        const auto path=QString("points.%1.").arg(i);
        addText(path+"0",QString("Hole %1 · X").arg(i+1),true);
        addText(path+"1",QString("Hole %1 · Y").arg(i+1),true);
      }
    }
    if (expressionMode() || !feature_.contains("points")) addText("points", "All points [[x, y], …]");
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
    auto depthVisible = [this, end]() { if (containers_.contains("depth")) containers_["depth"]->setVisible(end->currentData().toString() != "true"); };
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
    addText("features", "Features [id, …]");
    addText("direction", "Direction");
    addText("count", "Count (including original)", true);
    addText("spacing", "Spacing", true);
    if (feature_.contains("extent")) addText("extent", "Extent", true);
    if (feature_.contains("direction2")) addText("direction2", "Second direction");
    if (feature_.contains("count2")) addText("count2", "Second count", true);
    if (feature_.contains("spacing2")) addText("spacing2", "Second spacing", true);
    if (feature_.contains("extent2")) addText("extent2", "Second extent", true);
  } else if (type_ == "circular_pattern") {
    consumed_ << "features" << "axis" << "count" << "angle";
    addText("features", "Features [id, …]");
    addText("axis", "Axis");
    addText("count", "Count (including original)", true);
    addText("angle", "Angle (degrees)", true);
    if (!feature_.contains("angle")) {
      edits_["angle"]->setText("360");
      originals_["angle"] = "360";
    }
  } else if (type_ == "mirror") {
    consumed_ << "features" << "plane";
    addText("features", "Features [id, …]");
    addPlaneField("plane", "Mirror plane");
  } else if (type_ == "plane") {
    consumed_ << "plane" << "offset" << "angle" << "axis" << "points";
    if (feature_.contains("points")) addText("points", "Through points [[x, y, z] ×3]");
    else {
      addPlaneField("plane", "Reference");
      addText("offset", "Offset distance", true);
      addText("angle", "Angle (degrees)", true);
      if (feature_.contains("axis")) addText("axis", "About axis");
    }
  } else if (type_ == "axis") {
    consumed_ << "axis" << "points";
    if (feature_.contains("points")) addText("points", "Through points [[x, y, z] ×2]");
    else addText("axis", "Axis (x / y / z, an axis id, or JSON)");
  } else if (type_ == "sketch") {
    consumed_ << "plane" << "entities" << "relations";
    addPlaneField("plane", "Plane");
    auto* note = new QLabel("The 2D view is normal to the sketch. Double-click a dimension to enter a number or an expression; drag it to move it, Delete removes it. Relation tools: parallel, perpendicular, collinear, tangent, equal and symmetry.", form_);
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
  if (!status || (status->message.empty() && status->warning.empty())) return;
  // A new fillet / chamfer / shell has nothing picked yet: the Edges / Faces box already says to
  // click the model, so that is not shown as an error.
  if (status->message.find("needs \"edges\" or \"faces\"") != std::string::npos) return;
  QString text = QString::fromStdString(status->message.empty() ? "⚠ " + status->warning : status->message);
  if (!status->suggestion.empty()) text += "\n→ " + QString::fromStdString(status->suggestion);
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
  auto* edit = new QLineEdit(displayValue(path), form_);
  edit->setObjectName("edit:" + path);
  if (valueAt(feature_,path).is_null()) edit->setPlaceholderText(path=="name"?id_:"Optional");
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
  if (numeric) {
    edit->setReadOnly(valueAt(feature_,path).is_string());
    auto* modify=new QPushButton("Σ",box);
    modify->setVisible(edit->isReadOnly());
    modify->setFixedWidth(32);
    modify->setToolTip("Modify linked dimension · "+showValue(valueAt(feature_,path)));
    connect(modify,&QPushButton::clicked,this,[this,path,edit]{emit modifyRequested(id_,path,edit->mapToGlobal(QPoint()));});
    lay->addWidget(modify);
  }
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
      if (f.value("id", "") == id.toStdString()) combo->setItemText(i, f.contains("name") ? QString::fromStdString(f.value("name", "")) + " [" + id + "]" : id);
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
      auto* field=rows_->itemAt(r,QFormLayout::FieldRole);
      rows_->setRowVisible(r,groups_[i]->isChecked() && (!field || !inactive_.contains(field->widget())));
    }
  }
}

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
  if (!edits_.contains(path) || edits_[path]->isReadOnly()) return false;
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
  const auto node=valueAt(feature_,path);
  if (node.is_null()) return {};
  if (build_ && numeric_.contains(path) && !expressionMode() && node.is_string()) try {
    return QString::number(cad::evalValue(node,build_->paramsOf(id_.toStdString()),"dimension"),'g',12);
  } catch (...) {}
  return editableValue(node, build_, numeric_.contains(path), expressionMode());
}

void EditFeaturePanel::updateEvaluated(const QString& path) {
  if (!evaluated_.contains(path) || !edits_.contains(path)) return;
  QLabel* label = evaluated_[path];
  label->clear();
  label->setToolTip({});
  if (edits_[path]->text().isEmpty() && valueAt(feature_,path).is_null()) return;
  if (edits_[path]->isReadOnly() && !expressionMode()) {
    label->setText("linked");
    label->setToolTip(showValue(valueAt(feature_,path)));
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
  if (numeric_.contains(path) && edits_.contains(path) && value.is_string()) {
    edits_[path]->setReadOnly(true);
    if (auto* button=containers_[path]->findChild<QPushButton*>()) {
      button->setToolTip("Modify linked dimension · "+showValue(value));
      button->show();
    }
  }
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
