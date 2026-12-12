// MainWindow: the feature tree and editing features: edits and undo, rebuild results, the
// PropertyManager edit session (picks, depth handle) and feature labels.
#include "mainwindow.h"

#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>

#include <cmath>
#include <functional>
#include <set>

#include "chatpanel.h"
#include "commandbar.h"
#include "docops.h"
#include "drawing.h"
#include "editfeature.h"
#include "features.h"
#include "flex.h"
#include "lint.h"
#include "markup.h"
#include "model.h"
#include "panels.h"
#include "relay.h"
#include "selectors.h"
#include "sheet.h"
#include "sketchbook.h"
#include "sketcheditor.h"
#include "theme.h"
#include "updater.h"
#include "viewer.h"

using cad::json;

namespace {

struct PickSnapshot {
  QString id, group;
  quint64 version = 0;
  BuildPtr display;
  cad::Shape preShape;
  QVector<int> indices;
  QString rule;
  QStringList rows;
  QString error;
};
}  // namespace

QString MainWindow::featureTip(const QString& featureId) const {
  const json& doc = model_->doc();
  const json* f = nullptr;
  if (doc.contains("features") && doc["features"].is_array())
    for (const auto& x : doc["features"])
      if (x.value("id", "") == featureId.toStdString()) f = &x;
  if (!f) return {};
  static const std::vector<std::pair<const char*, const char*>> dims = {
      {"depth", "Depth"}, {"depth2", "Depth 2"}, {"r", "Radius"}, {"r2", "Radius 2"}, {"d", "Distance"}, {"d2", "Distance 2"},
      {"distance", "Distance"}, {"angle", "Angle"}, {"thickness", "Thickness"}, {"offset", "Offset"}, {"count", "Count"},
      {"spacing", "Spacing"}, {"diameter", "Diameter"}, {"draft", "Draft"}};
  const BuildPtr b = model_->last();
  QStringList lines;
  const QString name = QString::fromStdString(f->value("name", f->value("id", "")));
  lines << QString("<b>%1</b> <span style='color:gray'>%2</span>").arg(name.toHtmlEscaped(), QString::fromStdString(f->value("type", "")));
  for (const auto& [key, label] : dims) {
    if (!f->contains(key)) continue;
    const json& v = (*f)[key];
    double num = 0;
    if (!evaluatedNumber(v, b, num)) continue;
    const bool angle = std::string(key) == "angle" || std::string(key) == "draft";
    const bool count = std::string(key) == "count";
    QString text = QString::number(num, 'g', 6) + (angle ? "°" : count ? "" : " mm");
    if (v.is_string()) text += " = " + QString::fromStdString(v.get<std::string>()).toHtmlEscaped();
    lines << QString("%1: %2").arg(label, text);
  }
  if (const auto* st = b ? b->status(featureId.toStdString()) : nullptr; st && !st->message.empty())
    lines << QString("<span style='color:#d9534f'>%1</span>").arg(QString::fromStdString(st->message).toHtmlEscaped());
  return lines.join("<br>");
}

json MainWindow::featureJson(const QString& id) const {
  for (const auto& f : model_->doc().value("features", json::array()))
    if (f.value("id", "") == id.toStdString()) return f;
  return json();
}

// One step back (or forward) inside the open edit: the feature goes back to how it was.
bool MainWindow::editStep(bool redo) {
  std::vector<json>& from = redo ? editRedo_ : editUndo_;
  if (editId_.isEmpty() || from.empty()) return false;
  const json target = from.back();
  from.pop_back();
  const json now = featureJson(editId_);
  std::vector<json> ops;
  std::set<std::string> keys;
  for (auto it = target.begin(); it != target.end(); ++it) keys.insert(it.key());
  for (auto it = now.begin(); it != now.end(); ++it) keys.insert(it.key());
  for (const std::string& key : keys) {
    if (key == "id") continue;
    const json want = target.contains(key) ? target[key] : json();
    if (now.value(key, json()) != want) ops.push_back({{"op", "set"}, {"id", editId_.toStdString()}, {"path", key}, {"value", want}});
  }
  editUndoing_ = true;
  const QString error = ops.empty() ? QString() : edit(ops, QString(redo ? "Redo in " : "Undo in ") + ownerLabel(editId_), editGroup_);
  editUndoing_ = false;
  if (!error.isEmpty()) return true;
  (redo ? editUndo_ : editRedo_).push_back(now);
  updateUndo();
  if (editMode_ != "sketch") editPanel_->showFeature(featureJson(editId_), model_->doc(), model_->last());
  noteStatus(QString(redo ? "Redo" : "Undo") + " inside the edit (" + QString::number(editUndo_.size()) + " more to undo)");
  return true;
}

QString MainWindow::edit(const std::vector<json>& opsIn, const QString& label, const QString& group) {
  if (!editId_.isEmpty() && group != editGroup_ && !closingEdit_)
    closeEditForExternal(QString("%1 was changed outside the editor; edit closed").arg(ownerLabel(editId_)));
  std::vector<json> ops = opsIn;
  // A change inside the open edit can be undone on its own (Ctrl+Z) without closing the edit.
  const json before = !editId_.isEmpty() && !group.isEmpty() && group == editGroup_ && !editUndoing_ ? featureJson(editId_) : json();
  for (json& op : ops) {  // the tree's "suppress / unsuppress" toggles the current value
    if (op.value("value", json()) == "__toggle__") {
      bool now = false;
      for (const auto& f : model_->doc()["features"]) if (f.value("id", "") == op["id"]) now = f.value("suppressed", false);
      op["value"] = !now;
    }
  }
  try {
    model_->apply(ops, label, group);
    if (group.isEmpty()) aiChanged_.clear();  // user edits clear the AI badges
    if (!before.is_null() && before != featureJson(editId_)) {
      editUndo_.push_back(before);
      editRedo_.clear();
      updateUndo();
    }
    return {};
  } catch (const cad::DocError& e) {
    status_->setText(QString("Not changed: ") + e.what());
    tree_->refresh(model_->doc(), model_->last(), aiChanged_);  // undo a refused drag in the tree
    if (group.isEmpty()) QMessageBox::warning(this, "Can't make that change", e.what());
    return QString::fromUtf8(e.what());
  }
}

void MainWindow::onRebuilt(BuildPtr r) {
  BuildPtr previous = viewer_ ? flash_.before : nullptr;
  bool wasWelcome = stageStack_->currentWidget() == welcome_;
  updateStage();
  {  // which part each feature builds: for hovering, hiding and see-through parts
    QHash<QString, QString> partOf;
    const json& doc = model_->doc();
    if (doc.contains("parts") && doc["parts"].is_array() && !doc["parts"].empty()) {
      const std::string first = doc["parts"][0].value("id", "");
      for (const auto& f : doc["features"]) partOf[QString::fromStdString(f.value("id", ""))] = QString::fromStdString(f.value("part", first));
    }
    viewer_->setPartMap(partOf);
  }
  applyAppearances();
  applyTextures();
  const bool pickingPreBody = !editId_.isEmpty() && editPrePick_ && !editPanel_->pickKind().isEmpty();
  if (!pickingPreBody) viewer_->showResult(r);
  if (legend_ && legend_->isVisible() && !viewer_->faceColorCount()) { legend_->hide(); lastAnalysis_ = json(); }  // the model changed
  {  // 3D sketches: their points as dark lines
    std::vector<std::vector<P3>> lines;
    for (const auto& f : model_->doc().value("features", json::array())) {
      if (f.value("type", "") != "sketch3d" || f.value("suppressed", false) || !f.contains("points") || !f["points"].is_array()) continue;
      const auto& params = r->paramsOf(f.value("id", ""));
      std::vector<P3> pts;
      try {
        for (const auto& q : f["points"])
          if (q.is_array() && q.size() == 3) pts.push_back({cad::evalValue(q[0], params, "point"), cad::evalValue(q[1], params, "point"), cad::evalValue(q[2], params, "point")});
      } catch (const std::exception&) {
        pts.clear();
      }
      if (pts.size() > 1) lines.push_back(pts);
    }
    viewer_->setSketch3dLines(lines);
  }
  if (!instantKeep_.isEmpty() && editId_.isEmpty()) {  // the Instant3D arrow stays for the next drag
    int face = -1;
    const std::string want = instantKeep_.toStdString();
    if (instantFace_ >= 0 && size_t(instantFace_) < r->faceOwner.size() && r->faceOwner[size_t(instantFace_)] == want) face = instantFace_;
    for (size_t i = 0; face < 0 && i < r->faceOwner.size(); ++i)
      if (r->faceOwner[i] == want) face = int(i);
    instantKeep_.clear();
    if (face >= 0) {
      viewer_->setPicks({Pick{"face", face, QString::fromStdString(want)}});
      updateDepthHandle();
    }
  }
  else qInfo().noquote() << QString("[perf] onRebuilt version=%1 full display deferred during pre-feature picking").arg(r->version);
  viewer_->setPreviewOverlay(pickingPreBody ? r : nullptr, editId_);  // the result, before OK
  syncMeshes();
  if (wasWelcome && stageStack_->currentWidget() == viewArea_) QTimer::singleShot(150, viewer_, &Viewer::fit);
  {  // reference planes and axes
    std::vector<cad::Frame> planes;
    std::vector<std::pair<cad::Vec3, cad::Vec3>> axes;
    for (const auto& f : model_->doc().value("features", json::array())) {
      const std::string id = f.value("id", ""), type = f.value("type", "");
      if (type == "plane" && r->sketchFrames.count(id)) planes.push_back(r->sketchFrames.at(id));
      if (type == "axis" && r->refAxes.count(id)) axes.push_back(r->refAxes.at(id));
      if (type == "coordinate_system") {
        if (r->sketchFrames.count(id)) planes.push_back(r->sketchFrames.at(id));
        for (const char* s : {"/x", "/y", "/z"})
          if (r->refAxes.count(id + s)) axes.push_back(r->refAxes.at(id + s));
      }
    }
    viewer_->setRefGeometry(planes, axes);
  }
  tree_->refresh(model_->doc(), r, aiChanged_);
  params_->refresh(model_->doc(), r);
  {  // the What's Wrong button: shown while the rebuild has errors or warnings
    int errors = 0, warnings = 0;
    for (const auto& i : whatsWrongItems()) (i.value("kind", "") == "error" ? errors : warnings)++;
    QStringList parts;
    if (errors) parts << QString("%1 error%2").arg(errors).arg(errors == 1 ? "" : "s");
    if (warnings) parts << QString("%1 warning%2").arg(warnings).arg(warnings == 1 ? "" : "s");
    whatsWrong_->setText("⚠ " + parts.join(", ") + " · What's wrong?");
    whatsWrong_->setStyleSheet(theme::css(errors ? "color: {danger}; border: none;" : "color: #b38600; border: none;"));
    whatsWrong_->setVisible(errors + warnings > 0);
  }
  if (!editId_.isEmpty()) {
    if (editMode_ == "sketch")
      for (const auto& f : model_->doc().value("features", json::array()))
        if (f.value("id", "") == editId_.toStdString()) {
          sketchEditor_->setSketch(f, r);
          viewer_->beginSketch(sketchEditor_->frame());
          break;
        }
    editPanel_->setBuild(r);
    editPanel_->setStatus(r->status(editId_.toStdString()));
    refreshEditSelection(r);
    updateDepthHandle();
  } else {
    showProperties(props_->featureId());
  }
  if (flash_.pending && r->version == model_->version()) {
    bool lostMaterial = previous && previous->body && r->volume < previous->volume - 1e-6;
    viewer_->flashChanges(flash_.added, flash_.modified, lostMaterial ? previous : nullptr);
    flash_.pending = false;
  }
  int errors = 0;
  for (const auto& f : r->features) errors += f.status == "error";
  QString s;
  if (!r->error.isEmpty()) s = "⚠ " + r->error;
  else if (r->body) s = QString("%1%2 mm³ · %3 faces · %4 ms")
                          .arg(errors ? QString("%1 error%2 · ").arg(errors).arg(errors > 1 ? "s" : "") : "")
                          .arg(r->volume, 0, 'f', 1).arg(r->faceCount).arg(r->ms, 0, 'f', 0);
  if (!statusNote_.isEmpty()) s = statusNote_ + (s.isEmpty() ? "" : " · " + s);
  status_->setText(s);
  updateTitle();
}

void MainWindow::showProperties(const QString& id) {
  if (!editId_.isEmpty()) return;
  if (id.isEmpty()) { props_->clear(); return; }
  for (const auto& f : model_->doc()["features"]) {
    if (QString::fromStdString(f.value("id", "")) == id) {
      BuildPtr b = model_->last();
      props_->showFeature(f, b ? b->status(id.toStdString()) : nullptr, b);
      return;
    }
  }
  props_->clear();
}

void MainWindow::beginEditSession() {
  editGroup_ = QString("edit:%1:%2").arg(editId_).arg(++editCounter_);
  editUndo_.clear();
  editRedo_.clear();
  editHistoryStart_ = model_->history().size();
  editDocBefore_ = model_->doc();
  editDirtyBefore_ = model_->dirty();
  editEdgesBefore_ = edgesAct_->isChecked();
  editDetailsBefore_ = details_->isVisible();
  editToolBefore_ = viewer_->tool();
  editLeftState_ = leftSplit_->saveState();
  leftSplit_->setSizes({170, 530});
}

void MainWindow::showEditTarget(const json& feature, bool sketch, int pick) {
  editMode_ = sketch ? "sketch" : "feature";
  pendingEditPick_ = pick;
  editFullAfterPick_ = pick >= 0;
  editPrePick_ = true;
  editSelectionIds_.clear();
  editPreDisplay_.reset();
  editPreShape_.reset();
  editPreDisplayId_.clear();
  closingEdit_ = false;
  edit({{{"op", "rollback"}, {"id", editId_.toStdString()}}}, "Edit " + ownerLabel(editId_), editGroup_);
  if (sketch) {
    sketchEditor_->setSketch(feature, model_->last());
    viewer_->beginSketch(sketchEditor_->frame());
  } else {
    sketchEditor_->clear();
    viewer_->endSketch();
  }
  viewer_->setPreviewFeature(sketch ? QString() : editId_);
  updateDepthHandle();
  editPanel_->showFeature(feature, model_->doc(), model_->last());
  editPanel_->setStatus(model_->last() ? model_->last()->status(editId_.toStdString()) : nullptr);
  propertyStack_->setCurrentWidget(editPanel_);
  // PropertyManager (SolidWorks): the feature's options fill the left panel; the tree comes
  // back on OK / Cancel. The confirmation corner shows over the 3D view.
  tree_->hide();
  if (QWidget* treeBox = leftSplit_->widget(0)) treeBox->hide();  // the filter box too: the options get the full height
  details_->tabBar()->hide();
  details_->setCurrentWidget(propertyStack_);
  corner_->show();
  placeCorner();
  if (commands_) commands_->setCurrentTab(sketch ? "Sketch" : "Features");
  detailsAct_->setChecked(true);
  details_->setCurrentWidget(propertyStack_);
  tree_->selectIds({editId_});
  setTool("select");
  viewer_->setPickMode(editPanel_->pickKind());
  if (editPanel_->pickKind() == "edge") edgesAct_->setChecked(true);
  updateStage(true);
  if (model_->last() && model_->last()->version == model_->version()) refreshEditSelection(model_->last());
  else model_->built().then(this, [this](BuildPtr b) { if (!editId_.isEmpty()) refreshEditSelection(b); });
}

void MainWindow::openEditFeature(const QString& requestedId, int pick) {
  if (requestedId.isEmpty()) return;
  QString id = requestedId;
  json feature;
  for (const auto& f : model_->doc().value("features", json::array()))
    if (f.value("id", "") == id.toStdString()) { feature = f; break; }
  if (feature.is_null()) { noteStatus("That feature no longer exists"); return; }
  if (feature.value("type", "") == "sketch") {
    for (const auto& f : model_->doc().value("features", json::array())) {
      const std::string type = f.value("type", "");
      if ((type == "extrude" || type == "revolve") && f.value("sketch", "") == id.toStdString()) {
        id = QString::fromStdString(f.value("id", ""));
        feature = f;
        break;
      }
    }
    if (feature.value("type", "") == "sketch") { openSketchEditor(id); return; }
  }
  if (!editId_.isEmpty() && editId_ != id) {
    const bool relatedSketch = editMode_ == "sketch" && feature.value("sketch", "") == editId_.toStdString();
    if (!relatedSketch) {
      QMessageBox box(QMessageBox::Question, "Edit another feature",
                      "Keep the current feature edit, discard it, or stay here?", QMessageBox::NoButton, this);
      QPushButton* apply = box.addButton("Apply", QMessageBox::AcceptRole);
      box.addButton("Discard", QMessageBox::DestructiveRole);
      box.addButton(QMessageBox::Cancel);
      box.exec();
      if (box.clickedButton() == apply) acceptEdit();
      else if (box.buttonRole(box.clickedButton()) == QMessageBox::DestructiveRole) cancelEdit();
      else return;
    }
  }
  if (!editId_.isEmpty()) {
    if (editId_ == id && editMode_ == "feature") {
      if (pick >= 0) toggleEditPick(pick);
      return;
    }
    editPanel_->flush();
    editId_ = id;
    showEditTarget(feature, false, pick);
    return;
  }
  editId_ = id;
  beginEditSession();
  showEditTarget(feature, false, pick);
}

void MainWindow::openSketchEditor(const QString& id) {
  if (id.isEmpty()) return;
  json feature;
  for (const auto& f : model_->doc().value("features", json::array()))
    if (f.value("id", "") == id.toStdString() && f.value("type", "") == "sketch") { feature = f; break; }
  if (feature.is_null()) { noteStatus("That sketch no longer exists"); return; }
  if (!editId_.isEmpty() && (editId_ != id || editMode_ != "sketch")) {
    bool relatedFeature = false;
    if (editMode_ == "feature")
      for (const auto& f : model_->doc().value("features", json::array()))
        if (f.value("id", "") == editId_.toStdString()) { relatedFeature = f.value("sketch", "") == id.toStdString(); break; }
    if (!relatedFeature) {
      QMessageBox box(QMessageBox::Question, "Edit another feature",
                      "Keep the current feature edit, discard it, or stay here?", QMessageBox::NoButton, this);
      QPushButton* apply = box.addButton("Apply", QMessageBox::AcceptRole);
      box.addButton("Discard", QMessageBox::DestructiveRole);
      box.addButton(QMessageBox::Cancel);
      box.exec();
      if (box.clickedButton() == apply) acceptEdit();
      else if (box.buttonRole(box.clickedButton()) == QMessageBox::DestructiveRole) cancelEdit();
      else return;
    }
  }
  if (!editId_.isEmpty()) {
    if (editId_ == id && editMode_ == "sketch") return;
    editPanel_->flush();
    editId_ = id;
    showEditTarget(feature, true);
    return;
  }
  editId_ = id;
  beginEditSession();
  showEditTarget(feature, true);
}

void MainWindow::acceptEdit() {
  if (editId_.isEmpty()) return;
  editPanel_->flush();
  const json rollback = editDocBefore_.value("rollback", json());
  edit({{{"op", "rollback"}, {"id", rollback}}}, "Edit " + ownerLabel(editId_), editGroup_);
  model_->history().closeGroup();
  finishEditUi();
  updateUndo();
}

void MainWindow::cancelEdit() {
  if (editId_.isEmpty()) return;
  closingEdit_ = true;
  editPanel_->discardPending();
  const QString group = editGroup_;
  const bool dirty = editDirtyBefore_;
  model_->cancelPreview(group, dirty);
  finishEditUi();
}

// SolidWorks' drag arrow: from the middle of the profile along the extrude, as long as the depth.
void MainWindow::updateDepthHandle() {
  // Section View on and nothing being edited: the arrow drags the section plane (its offset).
  if (editId_.isEmpty() && sectionAct_ && sectionAct_->isChecked() && secOffset_) {
    const auto sp = viewer_->sectionPlane();
    const double s = secFlip_ && secFlip_->isChecked() ? -1 : 1;  // the reported normal is flipped too
    const double off = secOffset_->value();
    const P3 dir{sp[3] * s, sp[4] * s, sp[5] * s};
    viewer_->setDepthHandleLabel("Offset");
    viewer_->setDepthHandle(true, {sp[0] - dir[0] * off, sp[1] - dir[1] * off, sp[2] - dir[2] * off}, dir, off);
    return;
  }
  const BuildPtr r = model_->last();
  // Instant3D (SolidWorks): with nothing open, one picked face of an extrude shows its depth arrow.
  instantId_.clear();
  if (editId_.isEmpty()) {
    QList<Pick> faces;
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face") faces << p;
    if (faces.size() == 1 && !faces[0].feature.isEmpty()) instantId_ = faces[0].feature;
  }
  const QString target = !editId_.isEmpty() ? (editMode_ != "sketch" ? editId_ : QString()) : instantId_;
  json f;
  if (!target.isEmpty())
    for (const auto& g : model_->doc().value("features", json::array()))
      if (g.value("id", "") == target.toStdString()) f = g;
  handleKey_ = "depth";
  viewer_->setDepthHandleLabel("Depth");
  // Instant3D on a fillet, chamfer or shell face: an arrow out of the picked face, as long as the
  // radius / distance / thickness; dragging it sets that.
  static const QMap<QString, QString> sizeKeys = {{"fillet", "r"}, {"chamfer", "d"}, {"shell", "thickness"}};
  const QString ftype = f.is_object() ? QString::fromStdString(f.value("type", "")) : QString();
  if (r && r->body && sizeKeys.contains(ftype) && editId_.isEmpty()) {
    const QString key = sizeKeys.value(ftype);
    double value = 0;
    const json v = f.value(key.toStdString(), json());
    if (v.is_number()) value = v.get<double>();
    else if (v.is_string() && r->paramsOf(target.toStdString()).count(v.get<std::string>())) value = r->paramsOf(target.toStdString()).at(v.get<std::string>());
    int face = -1;
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face" && p.index >= 0) face = p.index;
    if (value > 0 && face >= 0) {
      const auto at = model_->onKernel<std::pair<cad::Vec3, cad::Vec3>>([face](cad::Kernel& k, BuildPtr b) {
        cad::Vec3 p{}, n{};  // out of the face at a point on it, along the surface normal there
        if (!k.facePointNormal(b->body, face, p, n)) return std::make_pair(cad::Vec3{}, cad::Vec3{});
        return std::make_pair(p, n);
      }).result();
      if (dot(at.second, at.second) > 0) {
        handleKey_ = key;
        viewer_->setDepthHandleLabel(key == "r" ? "Radius" : key == "d" ? "Distance" : "Thickness");
        viewer_->setDepthHandle(true, {at.first.x, at.first.y, at.first.z}, {at.second.x, at.second.y, at.second.z}, value);
        return;
      }
    }
  }
  if (!r || !f.is_object() || f.value("type", "") != "extrude" || f.value("through_all", false) || !f.contains("sketch") ||
      !f["sketch"].is_string() || !r->sketchFrames.count(f["sketch"].get<std::string>())) {
    viewer_->setDepthHandle(false);
    return;
  }
  const std::string sketchId = f["sketch"];
  double depth = 0;
  if (f.contains("depth") && f["depth"].is_number()) depth = f["depth"].get<double>();
  else if (f.contains("depth") && f["depth"].is_string()) {
    const auto& params = r->paramsOf(target.toStdString());
    const auto it = params.find(f["depth"].get<std::string>());
    if (it != params.end()) depth = it->second;
    else {  // an expression: read the depth off the built body is not possible, so no handle
      viewer_->setDepthHandle(false);
      return;
    }
  }
  // Profile middle: the box around every number pair in the sketch's entities (sketch units).
  double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
  std::function<void(const json&)> walk = [&](const json& j) {
    if (j.is_array() && j.size() == 2 && j[0].is_number() && j[1].is_number()) {
      for (int i = 0; i < 2; ++i) { lo[i] = std::min(lo[i], j[i].get<double>()); hi[i] = std::max(hi[i], j[i].get<double>()); }
    } else if (j.is_array() || j.is_object())
      for (const auto& c : j) walk(c);
  };
  for (const auto& g : model_->doc().value("features", json::array()))
    if (g.value("id", "") == sketchId) walk(g.value("entities", json::array()));
  const cad::Frame& fr = r->sketchFrames.at(sketchId);
  const cad::Vec2 mid = lo[0] <= hi[0] ? cad::Vec2{(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2} : cad::Vec2{0, 0};
  cad::Vec3 base = fr.toWorld(mid), dir = fr.normal;
  const std::string direction = f.value("direction", f.value("op", "") == "cut" ? "reverse" : "normal");
  if (direction == "reverse") dir = dir * -1.0;
  if (direction == "both") base = base - dir * (depth / 2);
  viewer_->setDepthHandle(true, {base.x, base.y, base.z}, {dir.x, dir.y, dir.z}, depth);
}

void MainWindow::setEditDepth(double depth) {
  if (editId_.isEmpty() && sectionAct_ && sectionAct_->isChecked() && secOffset_) {  // the section plane's arrow: its offset
    secOffset_->setValue(depth);
    return;
  }
  const QString id = !editId_.isEmpty() ? editId_ : instantId_;  // the open edit, or Instant3D
  if (id.isEmpty() || depth <= 0) return;
  json f;
  for (const auto& g : model_->doc().value("features", json::array()))
    if (g.value("id", "") == id.toStdString()) f = g;
  if (!f.is_object()) return;
  const BuildPtr r = model_->last();
  const QString label = (editId_.isEmpty() ? "Instant3D: " : "Edit ") + ownerLabel(id);
  if (editId_.isEmpty()) {
    instantKeep_ = id;
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face") instantFace_ = p.index;
  }
  const std::string key = (editId_.isEmpty() ? handleKey_ : QString("depth")).toStdString();
  if (f.contains(key) && f[key].is_string() && r && r->paramsOf(id.toStdString()).count(f[key].get<std::string>()))
    edit({{{"op", "param"}, {"name", f[key].get<std::string>()}, {"value", depth}}}, label, editGroup_);
  else
    edit({{{"op", "set"}, {"id", id.toStdString()}, {"path", key}, {"value", depth}}}, label, editGroup_);
  if (editId_.isEmpty()) { updateDepthHandle(); return; }
  for (const auto& g : model_->doc().value("features", json::array()))  // the panel shows the new depth
    if (g.value("id", "") == editId_.toStdString()) editPanel_->showFeature(g, model_->doc(), model_->last());
}

std::string MainWindow::targetPart(const QStringList& hints) const {
  const json& doc = model_->doc();
  const json parts = doc.value("parts", json::array());
  if (!parts.is_array() || parts.empty()) return {};
  if (!activePart_.isEmpty()) return activePart_.toStdString();
  const json features = doc.value("features", json::array());
  auto partOf = [&](const QString& id) -> std::string {
    for (const auto& f : features)
      if (QString::fromStdString(f.value("id", "")) == id) return f.value("part", parts[0].value("id", ""));
    return {};
  };
  for (const QString& h : hints)
    if (const std::string p = partOf(h); !p.empty()) return p;
  if (const QStringList rows = tree_->selectedParts(); !rows.isEmpty()) return rows.first().toStdString();
  for (const QString& id : tree_->selectedIds())
    if (const std::string p = partOf(id); !p.empty()) return p;
  return features.empty() ? parts[0].value("id", "") : features.back().value("part", parts[0].value("id", ""));
}

void MainWindow::finishEditUi() {
  editUndo_.clear();
  editRedo_.clear();
  closingEdit_ = true;
  editId_.clear();
  editGroup_.clear();
  editMode_ = "feature";
  editSelectionIds_.clear();
  queuedPicks_.clear();
  pendingEditPick_ = -1;
  editSelectionBusy_ = false;
  sketchEditor_->clear();
  viewer_->endSketch();
  viewer_->setPreviewFeature({});
  viewer_->setPreviewOverlay(nullptr, {});
  viewer_->setDepthHandle(false);
  viewer_->setPickMode({});
  edgesAct_->setChecked(editEdgesBefore_);
  propertyStack_->setCurrentWidget(props_);
  tree_->show();
  if (QWidget* treeBox = leftSplit_->widget(0)) treeBox->show();
  details_->tabBar()->show();
  corner_->hide();
  leftSplit_->restoreState(editLeftState_);
  detailsAct_->setChecked(editDetailsBefore_);
  setTool(editToolBefore_.isEmpty() ? "select" : editToolBefore_);
  if (model_->last()) viewer_->showResult(model_->last());
  editPreDisplay_.reset();
  editPreShape_.reset();
  editPreDisplayId_.clear();
  showProperties(tree_->selectedIds().value(0));
  closingEdit_ = false;
}

void MainWindow::closeEditForExternal(const QString& reason) {
  noteStatus(reason);
  acceptEdit();
}

void MainWindow::refreshEditSelection(BuildPtr build) {
  if (editId_.isEmpty() || !build || editPanel_->pickKind().isEmpty()) return;
  QElapsedTimer timing;
  timing.start();
  const QString id = editId_;
  const QString group = editGroup_;
  const QString kind = editPanel_->pickKind();
  json selector;
  for (const auto& f : model_->doc().value("features", json::array()))
    if (f.value("id", "") == id.toStdString()) {
      selector = f.value(kind == "edge" ? "edges" : "faces", json::array());
      break;
    }
  int added = 0, excluded = 0;
  std::function<void(const json&, bool)> countPoints = [&](const json& node, bool inExclude) {
    if (node.is_array()) {
      for (const auto& child : node) countPoints(child, inExclude);
      return;
    }
    if (!node.is_object()) return;
    for (auto it = node.begin(); it != node.end(); ++it) {
      if (it.key() == "exclude") countPoints(it.value(), true);
      else if (it.key() == "near" && it.value().is_array()) (inExclude ? excluded : added) += int(it.value().size());
    }
  };
  countPoints(selector, false);
  json primary = selector.is_array() && !selector.empty() ? selector[0] : selector;
  QString description = kind == "edge" ? "geometric edge rules" : "geometric face rules";
  if (primary.is_object() && primary.contains("feature")) {
    const QString feature = QString::fromStdString(primary.value("feature", ""));
    const int number = tree_->numberOf(feature);
    const QString at = QString::fromStdString(primary.value("at", ""));
    const QString normal = QString::fromStdString(primary.value("normal", ""));
    const QString direction = !at.isEmpty() ? at : normal;
    const QString item = kind == "edge" ? "edges" : "faces";
    const QString where = direction == "+z" ? "top" : direction == "-z" ? "bottom" : direction.isEmpty() ? "" : direction + " ";
    description = QString("%1%2 of #%3").arg(where, item).arg(number > 0 ? number : 0);
  } else if (primary.is_object() && primary.contains("near")) {
    description = kind == "edge" ? "clicked edges" : "clicked faces";
  }
  const QString selectionSummary = QString("Rule: %1 · %2 excluded · %3 added").arg(description).arg(excluded).arg(added);
  editSelectionBusy_ = true;
  const bool showPreBody = editPrePick_;
  const cad::Shape cachedShape = editPreShape_;
  const QString cachedId = editPreDisplayId_;
  model_->onKernel<PickSnapshot>([id, group, kind, selector, selectionSummary, showPreBody, cachedShape, cachedId](cad::Kernel& k, BuildPtr b) -> PickSnapshot {
    PickSnapshot out;
    out.id = id;
    out.group = group;
    if (!b) { out.error = "The model has not been built yet"; return out; }
    out.version = b->version;
    auto before = b->before.find(id.toStdString());
    if (before == b->before.end() || !before->second.body) { out.error = "There is no solid before this feature"; return out; }
    const cad::State& state = before->second;
    out.preShape = state.body;
    try {
      std::vector<std::string> warnings;
      const std::vector<int> picked = kind == "edge" ? cad::selectEdges(k, state, selector, b->paramsOf(id.toStdString()), &warnings)
                                                      : cad::selectFaces(k, state, selector, b->paramsOf(id.toStdString()), &warnings);
      if (showPreBody && (cachedId != id || cachedShape != state.body)) {
        auto display = std::make_shared<BuildResult>();
        display->version = b->version;
        display->body = state.body;
        display->faceOwner = state.faceOwner;
        display->faceLook = state.faceLook;
        display->features = b->features;
        display->params = b->params;
        display->partParams = b->partParams;
        display->faceCount = int(k.faces(state.body).size());
        k.edges(state.body);
        display->volume = k.volume(state.body);
        display->bbox = k.bounds(state.body);
        out.display = std::move(display);
      }
      out.rule = QString("%1 · %2 %3 selected")
                     .arg(selectionSummary)
                     .arg(picked.size())
                     .arg(kind == "edge" ? "edges" : "faces");
      if (!warnings.empty()) out.rule += "\n" + QString::fromStdString(warnings.front());
      if (kind == "edge") {
        const auto& infos = k.edges(state.body);
        for (int index : picked) {
          if (index < 0 || size_t(index) >= infos.size()) continue;
          const cad::EdgeInfo& e = infos[size_t(index)];
          out.indices << index;
          if (e.kind == cad::CurveKind::Line) {
            const double ax = std::abs(e.dir.x), ay = std::abs(e.dir.y), az = std::abs(e.dir.z);
            const QString axis = ax >= ay && ax >= az ? "x" : ay >= az ? "y" : "z";
            out.rows << QString("Edge %1: line along %2, %3 mm").arg(index).arg(axis).arg(e.length, 0, 'g', 5);
          } else if (e.kind == cad::CurveKind::Circle) {
            out.rows << QString("Edge %1: circle r %2, %3 mm").arg(index).arg(e.radius, 0, 'g', 5).arg(e.length, 0, 'g', 5);
          } else out.rows << QString("Edge %1: curve, %2 mm").arg(index).arg(e.length, 0, 'g', 5);
        }
      } else {
        const auto& infos = k.faces(state.body);
        for (int index : picked) {
          if (index < 0 || size_t(index) >= infos.size()) continue;
          const cad::FaceInfo& f = infos[size_t(index)];
          out.indices << index;
          if (f.kind == cad::SurfaceKind::Plane) {
            const double ax = std::abs(f.normal.x), ay = std::abs(f.normal.y), az = std::abs(f.normal.z);
            const QString axis = ax >= ay && ax >= az ? (f.normal.x < 0 ? "-x" : "+x") : ay >= az ? (f.normal.y < 0 ? "-y" : "+y") : (f.normal.z < 0 ? "-z" : "+z");
            out.rows << QString("Face %1: plane %2, %3 mm²").arg(index).arg(axis).arg(f.area, 0, 'g', 5);
          } else if (f.kind == cad::SurfaceKind::Cylinder) out.rows << QString("Face %1: cylinder r %2, %3 mm²").arg(index).arg(f.radius, 0, 'g', 5).arg(f.area, 0, 'g', 5);
          else out.rows << QString("Face %1: surface, %2 mm²").arg(index).arg(f.area, 0, 'g', 5);
        }
      }
    } catch (const std::exception& e) {
      out.error = e.what();
    }
    return out;
  }).then(this, [this, timing](const PickSnapshot& snap) {
    if (editId_ != snap.id || editGroup_ != snap.group) return;
    if (snap.version == model_->version()) editSelectionBusy_ = false;
    if (snap.version != model_->version()) return;
    if (!snap.error.isEmpty()) {
      editPanel_->setSelection(snap.error, {});
      editSelectionIds_.clear();
      return;
    }
    editSelectionIds_ = snap.indices;
    editPanel_->setSelection(snap.rule, snap.rows);
    if (editPrePick_) {
      if (snap.display) {
        editPreDisplay_ = snap.display;
        editPreShape_ = snap.preShape;
        editPreDisplayId_ = snap.id;
      }
      BuildPtr current = viewer_->displayedResult();
      if (editPreDisplay_ && editPreDisplayId_ == snap.id &&
          (!current || current->body != editPreShape_)) viewer_->showResult(editPreDisplay_);
    }
    qInfo().noquote() << QString("[perf] refreshEditSelection version=%1 new_pre_display=%2 total_%3_ms")
                             .arg(snap.version).arg(bool(snap.display)).arg(timing.elapsed());
    QList<int> selected;
    for (int index : editSelectionIds_) selected << index;
    if (editPrePick_) {
      if (editPanel_->pickKind() == "edge") viewer_->highlightFaces({}, selected);
      else viewer_->highlightFaces(selected);
    }
    if (pendingEditPick_ >= 0) {
      const int pick = pendingEditPick_;
      pendingEditPick_ = -1;
      toggleEditPick(pick);
    }
  });
}

void MainWindow::toggleEditPick(int index) {
  if (editId_.isEmpty() || editPanel_->pickKind().isEmpty() || index < 0) return;
  if (model_->busy()) { noteStatus("Wait for the rebuild, then pick again"); return; }
  BuildPtr b = model_->last();
  if (!b || b->version != model_->version()) return;
  const QString id = editId_;
  const QString group = editGroup_;
  const QString kind = editPanel_->pickKind();
  const bool add = !editSelectionIds_.contains(index);
  json selector;
  for (const auto& f : model_->doc().value("features", json::array()))
    if (f.value("id", "") == id.toStdString()) {
      selector = f.value(kind == "edge" ? "edges" : "faces", json::array());
      break;
    }
  ++pickJobs_;
  model_->onKernel<json>([id, group, kind, selector, index, add](cad::Kernel& k, BuildPtr b) -> json {
    json out = {{"id", id.toStdString()}, {"group", group.toStdString()}, {"version", b ? b->version : 0}};
    if (!b) { out["error"] = "The model has not been built yet"; return out; }
    auto before = b->before.find(id.toStdString());
    if (before == b->before.end() || !before->second.body) { out["error"] = "There is no solid before this feature"; return out; }
    try {
      out["selector"] = kind == "edge" ? cad::toggleEdge(k, selector, before->second, index, add, b->paramsOf(id.toStdString()))
                                       : cad::toggleFace(k, selector, before->second, index, add, b->paramsOf(id.toStdString()));
    } catch (const std::exception& e) {
      out["error"] = e.what();
    }
    return out;
  }).then(this, [this, index, add, group](const json& result) {
    --pickJobs_;
    if (editId_.isEmpty() || QString::fromStdString(result.value("id", "")) != editId_ ||
        QString::fromStdString(result.value("group", "")) != editGroup_ || result.value("version", quint64(0)) != model_->version()) return;
    if (result.contains("error")) { noteStatus(QString::fromStdString(result["error"].get<std::string>())); return; }
    const json& next = result["selector"];
    if (next.is_null() || (next.is_array() && next.empty())) {
      noteStatus(QString("Select at least one %1").arg(editPanel_->pickKind()));
      return;
    }
    const QString path = editPanel_->pickKind() == "edge" ? "edges" : "faces";
    const QString error = edit({{{"op", "set"}, {"id", editId_.toStdString()}, {"path", path.toStdString()}, {"value", next}}}, "Edit " + ownerLabel(editId_), editGroup_);
    if (!error.isEmpty()) return;
    if (add) editSelectionIds_ << index;
    else editSelectionIds_.removeAll(index);
    if (!queuedPicks_.isEmpty()) {  // the rest of a selection made before the command
      const int next = queuedPicks_.takeFirst();
      model_->built().then(this, [this, group, next](BuildPtr) { if (editGroup_ == group) toggleEditPick(next); });
    }
    if (editFullAfterPick_) {
      editFullAfterPick_ = false;
      model_->built().then(this, [this, group](BuildPtr) { if (editGroup_ == group) editPanel_->setPickDisplay(false); });
    }
  });
}

void MainWindow::setEditPickDisplay(bool on) {
  if (editId_.isEmpty()) return;
  editPrePick_ = on;
  viewer_->setPickMode(on ? editPanel_->pickKind() : QString());
  if (on) refreshEditSelection(model_->last());
  else {
    editSelectionBusy_ = false;
    viewer_->setPreviewOverlay(nullptr, {});
    if (model_->last()) viewer_->showResult(model_->last());
  }
}

QString MainWindow::ownerLabel(const QString& id) const {
  for (const auto& f : model_->doc()["features"]) {
    if (QString::fromStdString(f.value("id", "")) == id)
      return QString("feature #%1 \"%2\" [%3]").arg(tree_->numberOf(id)).arg(QString::fromStdString(f.value("name", f.value("id", ""))), id);
  }
  for (const auto& m : model_->doc().value("meshes", json::array())) {
    if (QString::fromStdString(m.value("id", "")) == id) return QString("mesh \"%1\" [%2]").arg(QString::fromStdString(m.value("name", "")), id);
  }
  return id;
}

// Undo takes back marks first while a markup tool is on (see the Undo action), so it is
// available then even when the model has no history.
void MainWindow::updateUndo() {
  const cad::History& h = model_->history();
  bool marking = stageStack_ && stageStack_->currentWidget() == viewArea_ && viewer_->tool() != "select" && !markup_->isEmpty();
  const bool inEdit = !editId_.isEmpty();
  undoAct_->setEnabled(h.canUndo() || marking || (inEdit && !editUndo_.empty()));
  redoAct_->setEnabled(h.canRedo() || (inEdit && !editRedo_.empty()));
  undoAct_->setText(marking ? "Undo the last mark" : inEdit && !editUndo_.empty() ? "Undo in this edit"
                    : h.canUndo() ? "Undo " + QString::fromStdString(h.nextUndo()->label) : "Undo");
  redoAct_->setText(inEdit && !editRedo_.empty() ? "Redo in this edit" : h.canRedo() ? "Redo " + QString::fromStdString(h.nextRedo()->label) : "Redo");
}

// A "#3" link in the chat: select that feature in the tree and highlight it on the model.
bool MainWindow::selectFeatureNumber(int n) {
  QString id = tree_->idOfNumber(n);
  if (id.isEmpty()) {
    hint_->setText(QString("There is no feature #%1 now (the tree has changed?)").arg(n));
    return false;
  }
  showModel();
  tree_->selectIds({id});
  viewer_->highlightFeatures({id});
  showProperties(id);
  chat_->selectionChanged();
  return true;
}
