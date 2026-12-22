#ifdef _WIN32
#include <windows.h>  // PrintWindow, for screenshot runs
#endif
#include "mainwindow.h"
#include "dimensions.h"

#include <QActionGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QSlider>
#include <QLabel>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDebug>
#include <QFormLayout>
#include <QColorDialog>
#include <QInputDialog>
#include <functional>
#include <set>
#include <QApplication>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QDir>
#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QToolTip>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QCursor>
#include <QListWidget>
#include <QGridLayout>
#include <QMenu>
#include "features.h"
#include <gp_Ax1.hxx>
#include <gp_Quaternion.hxx>
#include <gp_Trsf.hxx>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <cmath>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QKeyEvent>
#include <QTableWidget>
#include <QStyle>
#include <QRegularExpression>
#include <QTextDocumentFragment>
#include <QScreen>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabWidget>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QToolButton>
#include <QWidgetAction>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "chatpanel.h"
#include "commandbar.h"
#include "flex.h"
#include "lint.h"
#include "model.h"
#include "docops.h"
#include "drawing.h"
#include "editfeature.h"
#include "kicad.h"
#include "stepcheck.h"
#include "markup.h"
#include "panels.h"
#include "relay.h"
#include "sheet.h"
#include "selectors.h"
#include "sketchbook.h"
#include "sketcheditor.h"
#include "theme.h"
#include "updater.h"
#include "viewer.h"

using cad::json;

namespace {
// A person's click, for test runs: the mouse moves there, presses and lets go (through
// QApplication, so the focus moves as it does for a real click).
void humanClick(QWidget* w, const QPoint& at) {
  if (!w) return;
  const QPointF p(at), g(w->mapToGlobal(at));
  QMouseEvent move(QEvent::MouseMove, p, g, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(w, &move);
  QMouseEvent press(QEvent::MouseButtonPress, p, g, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(w, &press);
  QMouseEvent release(QEvent::MouseButtonRelease, p, g, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(w, &release);
}

// "Start from a plate": a 60 x 40 x 10 plate with its sizes as parameters.
json plateDocument() {
  return json::parse(R"({"version": 1, "units": "mm", "parameters": {"width": 60, "depth": 40, "thickness": 10},
    "features": [
      {"id": "base_sketch", "type": "sketch", "name": "Base sketch", "plane": "XY",
       "entities": [{"type": "rectangle", "width": "width", "height": "depth"}]},
      {"id": "base", "type": "extrude", "name": "Base plate", "sketch": "base_sketch", "depth": "thickness"}]})");
}

QFrame* vline(QWidget* parent) {
  auto* f = new QFrame(parent);
  f->setFixedSize(1, 22);
  f->setStyleSheet(theme::css("background: {line};"));
  return f;
}

bool isModelFile(const QString& path) {
  QString p = path.toLower();
  return p.endsWith(".step") || p.endsWith(".stp") || p.endsWith(".stl") || p.endsWith(".kicad_pcb");
}

// "MainBoard" -> "mainboard": a part id from a name, unique among `parts`.
std::string partIdFor(const QString& name, const json& parts) {
  std::string base;
  for (QChar c : name.toLower()) base += (c.isLetterOrNumber() && c.unicode() < 128) ? char(c.unicode()) : '_';
  if (base.empty() || !std::isalpha((unsigned char)base[0])) base = "board_" + base;
  auto used = [&](const std::string& id) {
    for (const auto& p : parts) if (p.value("id", "") == id) return true;
    return false;
  };
  std::string id = base;
  for (int i = 2; used(id); ++i) id = base + "_" + std::to_string(i);
  return id;
}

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

MainWindow::MainWindow() {
  model_ = new AppModel(this);
  markup_ = new Markup(this);
  QSettings st;
  dark_ = st.value("dark", true).toBool();  // dark by default; the toggle is remembered
  theme::apply(dark_);
  buildUi();
  applyTheme(dark_);
  hasSavedGeometry_ = restoreGeometry(st.value("geometry").toByteArray());
  setAcceptDrops(true);

  connect(model_, &AppModel::rebuilt, this, &MainWindow::onRebuilt);
  connect(model_, &AppModel::busyChanged, this, [this](bool b) {
    busy_->setText(b ? "Rebuilding…" : "");
    if (!b) { rebuildBar_->hide(); stopRebuild_->hide(); }
    else rebuildShowAt_.start();
  });
  // A rebuild that takes a while shows how far it is and a Stop button (Esc stops it too).
  connect(model_, &AppModel::progress, this, [this](int done, int total) {
    lastProgress_ = {done, total};
    if (!model_->busy() || total <= 0) return;
    rebuildBar_->setRange(0, total);
    rebuildBar_->setValue(done);
    busy_->setText(QString("Rebuilding %1 / %2").arg(done).arg(total));
    if (rebuildShowAt_.isValid() && rebuildShowAt_.elapsed() > 400) { rebuildBar_->show(); stopRebuild_->show(); }
  });
  connect(model_, &AppModel::dirtyChanged, this, [this]() { updateTitle(); });
  connect(model_, &AppModel::historyBranched, this, [this]() { visibilityRedo_.clear(); });
  connect(model_, &AppModel::historyChanged, this, &MainWindow::updateUndo);
  connect(markup_, &Markup::changed, this, &MainWindow::updateUndo);
  connect(&autosaveTimer_, &QTimer::timeout, this, &MainWindow::autosave);
  autosaveTimer_.start(30'000);

  model_->load(cad::newDocument(), {});
  updateTitle();
  updateStage();
  relay_->start();
}

// ── Layout ────────────────────────────────────────────────────────────────────────

QToolButton* MainWindow::iconButton(const QString& icon, const QString& tip, QWidget* parent) {
  auto* b = new QToolButton(parent);
  b->setIcon(theme::icon(icon));
  b->setIconSize(QSize(18, 18));
  b->setToolTip(tip);
  b->setCursor(Qt::PointingHandCursor);
  icons_ << qMakePair(QPointer<QAbstractButton>(b), icon);
  return b;
}

void MainWindow::refreshIcons() {
  for (auto& [b, name] : icons_) {
    if (!b) continue;
    QColor c = b->objectName() == "railTool" && b->isChecked() ? theme::t().accentInk : QColor();
    auto* tb = qobject_cast<QToolButton*>(b.data());
    if (tb && tb->defaultAction()) tb->defaultAction()->setIcon(theme::icon(name, c));
    else b->setIcon(theme::icon(name, c));
  }
}

void MainWindow::buildUi() {
  relay_ = new Relay(this);
  viewer_ = new Viewer(this);
  viewer_->setMarkup(markup_);
  sketchEditor_ = new SketchEditor(viewer_);
  dimensions_=new Dimensions(viewer_);
  dimensions_->modify=[this](ModelDimension d,QPoint p){ modify(d,p); };
  sketchEditor_->installEventFilter(this);
  sketchEditor_->setToolbarVisible(false);  // the sketch tools are on the command bar's Sketch tab
  tree_ = new FeatureTree(this);
  props_ = new PropertyPanel(this);
  editPanel_ = new EditFeaturePanel(this);
  propertyStack_ = new QStackedWidget(this);
  propertyStack_->addWidget(props_);
  propertyStack_->addWidget(editPanel_);
  params_ = new ParamsPanel(this);
  chat_ = new ChatPanel(this, relay_, markup_);
  chat_->setObjectName("sidePanel");
  chat_->setAttribute(Qt::WA_StyledBackground);
  updater_ = new Updater(this);
  connect(updater_, &Updater::changed, this, &MainWindow::refreshUpdatePill);
  if (qEnvironmentVariableIsSet("CAD_MARKUP_TEST_AUTORESTART"))  // update tests: restart as soon as an update is ready
    connect(updater_, &Updater::changed, this, [this]() { if (updater_->state() == Updater::State::Ready && !updating_) restartForUpdate(); });
  connect(updater_, &Updater::message, this, [this](const QString& t) { QMessageBox::information(this, "Updates", t); });
  connect(updater_, &Updater::rollbackReady, this, &MainWindow::quitForUpdate);
  connect(chat_, &ChatPanel::busyChanged, this, [this]() {
    if (restartWhenIdle_ && !chat_->anyBusy()) { restartWhenIdle_ = false; restartForUpdate(); }
  });

  auto* central = new QWidget(this);
  auto* v = new QVBoxLayout(central);
  v->setContentsMargins(0, 0, 0, 0);
  v->setSpacing(0);
  v->addWidget(buildTopBar());
  v->addWidget(buildCommandBar());
  applyCustomShortcuts();
  split_ = new QSplitter(Qt::Horizontal, central);
  split_->setHandleWidth(1);
  split_->setChildrenCollapsible(false);
  QWidget* left = buildLeftPanel();
  auto* right = new QWidget(split_);
  right->setObjectName("rightPanel");
  auto* rl = new QVBoxLayout(right);
  rl->setContentsMargins(0, 0, 0, 0);
  rl->addWidget(chat_);
  right->setAttribute(Qt::WA_StyledBackground);
  split_->addWidget(left);
  split_->addWidget(buildStage());
  split_->addWidget(right);
  split_->setStretchFactor(1, 1);
  left->setMinimumWidth(260);
  right->setMinimumWidth(330);
  split_->setSizes({305, 865, 400});
  QByteArray saved = QSettings().value("split").toByteArray();
  if (!saved.isEmpty()) split_->restoreState(saved);
  v->addWidget(split_, 1);
  setCentralWidget(central);

  auto edits = [this](const OpList& ops, const QString& label) { edit(ops.ops, label); };
  connect(tree_, &FeatureTree::editOps, this, edits);
  connect(props_, &PropertyPanel::editOps, this, edits);
  connect(props_, &PropertyPanel::repairRequested, this, &MainWindow::askAiToRepair);
  connect(editPanel_, &EditFeaturePanel::editOps, this, [this](const OpList& ops, const QString&) {
    if (!editId_.isEmpty()) edit(ops.ops, "Edit " + ownerLabel(editId_), editGroup_);
  });
  connect(sketchEditor_, &SketchEditor::toolChanged, this, [this](const QString& tool) {
    for (const auto& cmd : commands_->commands("Sketch"))
      if (cmd.id.startsWith("sk-")) commands_->setChecked(cmd.id, false);
    commands_->setChecked("sk-" + tool, true);
  });
  connect(sketchEditor_, &SketchEditor::editOps, this, [this](const OpList& ops, const QString&) {
    if (!editId_.isEmpty()) edit(ops.ops, "Edit " + ownerLabel(editId_), editGroup_);
  });
  connect(viewer_, &Viewer::depthDragged, this, [this](double depth, bool finished) {
    if (editId_.isEmpty() && sectionAct_ && sectionAct_->isChecked() && secOffset_) {  // the section plane's arrow
      secOffset_->setValue(depth);
      if (finished) updateDepthHandle();
      return;
    }
    setEditDepth(depth);
  });
  connect(viewer_, &Viewer::partDragged, this, &MainWindow::partDragged);
  connect(viewer_, &Viewer::triadMoved, this, [this](const QString& part, int axis, double amount, bool rotate, bool finished) {
    if (finished) moveWithTriad(part, axis, amount, rotate);
  });
  connect(viewer_, &Viewer::triadTypeRequested, this, [this](const QString& part, int axis, bool rotate) {
    bool ok = false;
    const QString a = QString("XYZ")[axis];
    const double v = rotate ? QInputDialog::getDouble(this, "Move with Triad", "Turn about " + a + " (degrees):", 90, -360, 360, 2, &ok)
                            : QInputDialog::getDouble(this, "Move with Triad", "Move along " + a + " (mm):", 10, -1e6, 1e6, 3, &ok);
    if (ok) moveWithTriad(part, axis, v, rotate);
  });
  connect(viewer_, &Viewer::pointPicked, this, [this](const P3& p) { addDraw3dPoint(p); });
  connect(viewer_, &Viewer::pointTypeRequested, this, [this]() {  // "x, y, z", or "@dx, dy, dz" from the last point
    bool ok = false;
    const QString t = QInputDialog::getText(this, "3D sketch point", "Point x, y, z in mm (start with @ for a step from the last point):", QLineEdit::Normal, draw3d_.empty() ? "0, 0, 0" : "@10, 0, 0", &ok).trimmed();
    if (!ok || t.isEmpty()) return;
    const bool rel = t.startsWith('@');
    const QStringList c = t.mid(rel ? 1 : 0).split(QRegularExpression(R"([,\s]+)"), Qt::SkipEmptyParts);
    if (c.size() != 3) { noteStatus("3D sketch: type three numbers, x, y, z"); return; }
    P3 p{c[0].toDouble(), c[1].toDouble(), c[2].toDouble()};
    if (rel && !draw3d_.empty()) for (int i = 0; i < 3; ++i) p[size_t(i)] += draw3d_.back()[size_t(i)];
    addDraw3dPoint(p);
  });
  connect(viewer_, &Viewer::depthEditRequested, this, [this]() {
    bool ok = false;
    if (!sectionAct_->isChecked() || !editId_.isEmpty()) {
      modifyField(editId_.isEmpty()?instantId_:editId_,editId_.isEmpty()?handleKey_:"depth",QCursor::pos());
      return;
    }
    const QString label = viewer_->depthHandleLabel();
    const double depth = QInputDialog::getDouble(this, label, label + " (mm):", viewer_->depthHandleDepth(), 0.01, 1e6, 3, &ok);
    if (ok) setEditDepth(depth);
  });
  connect(editPanel_, &EditFeaturePanel::faceSelectorRequested, this, [this](const QString& path) {
    int face = -1;
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face" && p.index >= 0) { face = p.index; break; }
    if (face < 0) { noteStatus("Select a flat face in the view, then click Use the face selected"); return; }
    const QString id = editId_, group = editGroup_;
    model_->onKernel<json>([face](cad::Kernel& k, BuildPtr b) -> json {
      if (!b || !b->body) return {};
      const auto& faces = k.faces(b->body);
      if (face >= int(faces.size())) return {};
      const cad::FaceInfo& info = faces[size_t(face)];
      json sel = {{"near", json::array({json::array({info.centroid.x, info.centroid.y, info.centroid.z})})}};
      if (face < int(b->faceOwner.size()) && !b->faceOwner[size_t(face)].empty()) sel["feature"] = b->faceOwner[size_t(face)];
      return sel;
    }).then(this, [this, id, group, path](const json& sel) {
      if (sel.is_null() || editId_ != id) return;
      edit({{{"op", "set"}, {"id", id.toStdString()}, {"path", path.toStdString()}, {"value", sel}}}, "Edit " + ownerLabel(id), group);
      for (const auto& g : model_->doc().value("features", json::array()))
        if (QString::fromStdString(g.value("id", "")) == id) editPanel_->showFeature(g, model_->doc(), model_->last());
    });
  });
  connect(editPanel_, &EditFeaturePanel::accepted, this, &MainWindow::acceptEdit);
  connect(editPanel_, &EditFeaturePanel::cancelled, this, &MainWindow::cancelEdit);
  connect(editPanel_, &EditFeaturePanel::repairRequested, this, &MainWindow::askAiToRepair);
  connect(editPanel_, &EditFeaturePanel::editSketchRequested, this, [this](const QString& id) { openSketchEditor(id); });
  connect(editPanel_, &EditFeaturePanel::pickDisplayRequested, this, &MainWindow::setEditPickDisplay);
  connect(editPanel_, &EditFeaturePanel::removePickRequested, this, [this](int row) {
    if (row >= 0 && row < editSelectionIds_.size()) toggleEditPick(editSelectionIds_[row]);
  });
  connect(editPanel_, &EditFeaturePanel::hoverPickRequested, this, [this](int row) {
    if (!editId_.isEmpty() && row >= 0 && row < editSelectionIds_.size()) {
      QList<int> selected;
      for (int index : editSelectionIds_) selected << index;
      if (!selected.contains(editSelectionIds_[row])) selected << editSelectionIds_[row];
      if (editPanel_->pickKind() == "edge") viewer_->highlightFaces({}, selected);
      else viewer_->highlightFaces(selected);
    }
  });
  connect(params_, &ParamsPanel::editOps, this, edits);
  connect(editPanel_, &EditFeaturePanel::modifyRequested,this,&MainWindow::modifyField);
  connect(props_, &PropertyPanel::modifyRequested,this,&MainWindow::modifyField);
  connect(sketchEditor_, &SketchEditor::modifyRequested,this,&MainWindow::modifyField);
  connect(tree_, &FeatureTree::dimensionsRequested,this,&MainWindow::showDimensions);
  auto parameter=[this](QString key){ if (key.isEmpty()) runCommand("equations"); else modifyField({},key,QCursor::pos()); };
  connect(tree_, &FeatureTree::parameterRequested,this,parameter);
  connect(params_, &ParamsPanel::parameterRequested,this,parameter);
  connect(tree_, &FeatureTree::removeMesh, this, [this](const QString& id) {
    json meshes = json::array();
    for (const auto& m : model_->doc().value("meshes", json::array())) if (m.value("id", "") != id.toStdString()) meshes.push_back(m);
    edit({{{"op", "meshes"}, {"value", meshes}}}, "Remove mesh");
  });
  connect(tree_, &FeatureTree::datumVisibilityChanged, viewer_, [this](const QString& id, bool visible) {
    viewer_->setBasePlaneVisible(id == "origin" ? "Origin" : id, visible);
  });
  connect(tree_, &FeatureTree::countChanged, this, [this](int features, int meshes, int sheets) {
    QStringList parts;
    if (features) parts << QString("%1 feature%2").arg(features).arg(features == 1 ? "" : "s");
    if (meshes) parts << QString("%1 mesh%2").arg(meshes).arg(meshes == 1 ? "" : "es");
    if (sheets) parts << QString("%1 sheet%2").arg(sheets).arg(sheets == 1 ? "" : "s");
    treeCount_->setText(parts.join(" · "));
  });
  connect(tree_, &FeatureTree::openSheet, this, &MainWindow::openSheet);
  connect(tree_, &FeatureTree::editFeatureRequested, this, [this](const QString& id) { openEditFeature(id); });
  connect(tree_, &FeatureTree::editSketchRequested, this, [this](const QString& id) { openSketchEditor(id); });
  connect(tree_, &FeatureTree::partAction, this, &MainWindow::partAction);
  connect(tree_, &FeatureTree::partsSelected, this, [this](const QStringList& parts) {
    const json& doc = model_->doc();
    const json docParts = doc.value("parts", json::array());
    const std::string first = docParts.empty() ? "" : docParts[0].value("id", "");
    QStringList ids;
    for (const auto& f : doc.value("features", json::array()))
      if (parts.contains(QString::fromStdString(f.value("part", first)))) ids << QString::fromStdString(f.value("id", ""));
    showModel();
    tree_->selectIds(ids);
    highlightParts(parts);
    // The selected parts' own datums (origin and axes where each part sits).
    std::vector<cad::Frame> frames;
    if (const BuildPtr b = model_->last())
      for (const auto& pr : b->parts)
        if (parts.contains(QString::fromStdString(pr.id))) frames.push_back(pr.frame);
    viewer_->setPartDatums(frames);
    chat_->selectionChanged();
  });
  connect(tree_, &FeatureTree::newSheet, this, &MainWindow::newSheet);
  connect(tree_, &FeatureTree::removeSheet, this, [this](const QString& id) {
    json keep = json::array();
    for (const auto& s : sheets()) if (s.value("id", "") != id.toStdString()) keep.push_back(s);
    edit({{{"op", "sheets"}, {"value", keep}}}, "Delete sheet");
  });
  connect(tree_, &FeatureTree::renameSheet, this, [this](const QString& id, const QString& name) {
    for (json s : sheets())
      if (s.value("id", "") == id.toStdString()) { s["name"] = name.toStdString(); editSheet(s, "Rename sheet"); }
  });
  connect(tree_, &FeatureTree::selectionIds, this, [this](const QStringList& ids) {
    if (!planePick_.isEmpty()) {  // choosing where to sketch (or, for Extrude, which sketch): a row is the answer
      const QString mode = planePick_;
      std::string plane = tree_->selectedDatum().toStdString();
      QString sketch;
      for (const QString& id : ids)
        for (const auto& f : model_->doc().value("features", json::array()))
          if (f.value("id", "") == id.toStdString()) {
            if (plane.empty() && f.value("type", "") == "plane") plane = id.toStdString();
            if (sketch.isEmpty() && f.value("type", "") == "sketch" && mode != "sketch") sketch = id;
          }
      // After the tree's own click handling: the new feature refreshes the tree.
      if (!sketch.isEmpty()) {
        endPlanePick();
        QTimer::singleShot(0, this, [this, mode, sketch]() { tree_->selectIds({sketch}); insertFeature(mode); });
        return;
      }
      if (!plane.empty()) {
        QTimer::singleShot(0, this, [this, mode, plane]() { planePicked(mode, plane); });
        return;
      }
    }
    if (editId_.isEmpty()) {
      if (!ids.contains(dimensions_->feature)) dimensions_->clear();
      if (!ids.isEmpty() && !viewer_->picks().isEmpty()) {
        viewer_->setPicks({});
        updateDepthHandle();
      }
    }
    if (!ids.isEmpty() && stageStack_->currentWidget() == sheetArea_) updateStage(true);
    viewer_->highlightFeatures(ids);
    showProperties(ids.value(0));
    chat_->selectionChanged();
  });
  connect(viewer_, &Viewer::escapedIdle, this, &MainWindow::escapeStep);
  connect(viewer_, &Viewer::featureTipRequested, this, [this](const QString& id, const QPoint& at, bool pinned) {
    lastTip_ = featureTip(id);
    if (lastTip_.isEmpty() || !dimensions_->feature.isEmpty()) return;
    // Double-click: the dimensions stay up a while (SolidWorks shows them in the view).
    QToolTip::showText(at, lastTip_, viewer_, {}, pinned ? 6000 : 4000);
  });
  connect(viewer_, &Viewer::picked, this, [this](const QList<Pick>&) {
    if (editId_.isEmpty() && dimensions_->feature.isEmpty()) updateDepthHandle();  // Instant3D arrow on a picked extrude face
  });
  connect(viewer_, &Viewer::basePlanePicked, this, [this](const QString& plane) {
    if (!planePick_.isEmpty()) planePicked(planePick_, plane.toStdString());
    else noteStatus(QString("%1 plane selected · Sketch sketches on it").arg(plane));
  });
  connect(viewer_, &Viewer::picked, this, [this](const QList<Pick>& picks) {
    if (!planePick_.isEmpty() && editId_.isEmpty()) {  // a face clicked while choosing where to sketch
      for (const Pick& p : picks)
        if (p.kind == "face" && p.index >= 0) {
          const QString mode = planePick_;
          endPlanePick();
          sketchOnFace(p.index, mode);
          return;
        }
    }
    if (!editId_.isEmpty() && editPrePick_ && !editPanel_->pickKind().isEmpty()) {
      // The view keeps the whole selection (the feature's edges plus the click), so toggle the one
      // the click changed: a new edge is added, one that was there is taken out.
      QList<int> now;
      for (const Pick& p : picks)
        if (p.kind == editPanel_->pickKind()) now << p.index;
      for (int index : now)
        if (!editSelectionIds_.contains(index)) { toggleEditPick(index); return; }
      for (int index : editSelectionIds_)
        if (!now.contains(index)) { toggleEditPick(index); return; }
      return;
    }
    QStringList owners;
    for (const Pick& p : picks) if (p.kind != "mesh" && p.kind != "body" && !p.feature.isEmpty() && !owners.contains(p.feature)) owners << p.feature;
    tree_->selectIds(owners);
    if (!owners.isEmpty()) showProperties(owners.first());
    chat_->selectionChanged();
  });
  connect(viewer_, &Viewer::bodyRequested, this, [this](const QString& featureId, bool wholeBody) {
    if (!wholeBody) { showDimensions(featureId); return; }
    const json& doc = model_->doc();
    const bool hasParts = doc.contains("parts") && doc["parts"].is_array() && !doc["parts"].empty();
    auto partOf = [&](const json& f) {
      std::string p = f.value("part", std::string());
      return p.empty() && hasParts ? doc["parts"][0].value("id", std::string()) : p;
    };
    std::string part;
    for (const auto& f : doc["features"]) if (f.value("id", "") == featureId.toStdString()) part = partOf(f);
    QStringList ids;
    for (const auto& f : doc["features"]) if (!hasParts || partOf(f) == part) ids << QString::fromStdString(f.value("id", ""));
    viewer_->selectBody(QString::fromStdString(part), ids);
  });
  // Assemblies: hovering a part lights up its tree row; right-click it to hide it or see through it.
  connect(viewer_, &Viewer::hoverPartChanged, tree_, &FeatureTree::setHoverPart);
  connect(viewer_, &Viewer::partMenuRequested, this, [this](const QString& id, const QPoint& at) {
    const bool anyChanged = !viewer_->hiddenParts().isEmpty() || !viewer_->transparentParts().isEmpty();
    const QPointF local = viewer_->mapFromGlobal(at);
    const QList<Pick> under = viewer_->picksUnder(local);
    if (id.isEmpty() && !anyChanged && under.isEmpty()) return;  // not on the model, nothing to show again
    QMenu m(this);
    if (!under.isEmpty()) {  // the context toolbar (SolidWorks): the face under the cursor, then a command on it
      auto* bar = new QWidget(&m);
      auto* row = new QHBoxLayout(bar);
      row->setContentsMargins(6, 4, 6, 4);
      row->setSpacing(2);
      const bool face = under.first().kind == "face";
      for (auto [cmd, icon, tip] : std::initializer_list<std::tuple<const char*, const char*, const char*>>{
               {"sketch", "sketch", "Sketch on this face"}, {"fillet", "fillet", "Fillet"}, {"chamfer", "chamfer", "Chamfer"},
               {"view:normal", "view", "Normal To"}, {"appearance", "appearance", "Appearance"}, {"measure", "measure", "Measure"},
               {"mass-properties", "mass", "Mass Properties"}}) {
        if (!face && QString(cmd) == "sketch") continue;
        auto* b = new QToolButton(bar);
        b->setIcon(theme::icon(icon));
        b->setIconSize(QSize(18, 18));
        b->setAutoRaise(true);
        b->setToolTip(tip);
        const QString c = cmd;
        connect(b, &QToolButton::clicked, this, [this, &m, local, c]() {
          m.close();
          viewer_->selectOther(local, 0, false);  // the face (or edge) under the cursor
          if (c.startsWith("view:")) viewer_->setView(c.mid(5));
          else runCommand(c);
        });
        row->addWidget(b);
      }
      row->addStretch();
      auto* wa = new QWidgetAction(&m);
      wa->setDefaultWidget(bar);
      m.addAction(wa);
      m.addSeparator();
      contextBarShown_ = row->count() - 1;
    }
    if (!under.isEmpty()) {  // Select Other (SolidWorks): everything under the cursor, front to back
      const auto owner=under.first().feature;
      if (!owner.isEmpty()) {
        m.addAction("Show Dimensions",this,[this,owner]{showDimensions(owner);});
        m.addAction("Edit Feature",this,[this,owner]{openEditFeature(owner);});
        const auto f=featureJson(owner);
        if (f.contains("sketch") && f["sketch"].is_string())
          m.addAction("Edit Sketch",this,[this,f]{openSketchEditor(QString::fromStdString(f["sketch"].get<std::string>()));});
      }
      QMenu* other = m.addMenu("Select Other");
      for (int i = 0; i < under.size(); ++i) {
        QString owner = under[i].feature;
        for (const auto& f : model_->doc().value("features", json::array()))
          if (QString::fromStdString(f.value("id", "")) == owner) owner = QString::fromStdString(f.value("name", f.value("id", "")));
        const QString label = QString("%1 %2%3").arg(under[i].kind == "edge" ? "Edge" : "Face").arg(under[i].index)
                                  .arg(owner.isEmpty() ? QString() : " · " + owner);
        other->addAction(label, this, [this, local, i]() {
          viewer_->selectOther(local, i, QApplication::keyboardModifiers() & (Qt::ControlModifier | Qt::ShiftModifier));
        });
      }
      m.addSeparator();
    }
    if (!id.isEmpty()) {
      QString name = id;
      for (const auto& p : model_->doc().value("parts", json::array()))
        if (QString::fromStdString(p.value("id", "")) == id) name = QString::fromStdString(p.value("name", p.value("id", "")));
      m.addSection(name);
      m.addAction("Hide", this, [this, id]() { partAction(id, "hide"); });
      const bool clear = viewer_->transparentParts().contains(id);
      m.addAction(clear ? "Make opaque" : "Make transparent", this, [this, id, clear]() { partAction(id, clear ? "opaque" : "transparent"); });
      m.addAction("Select this part", this, [this, id]() { partAction(id, "select"); });
      m.addAction("Open in Bambu Studio", this, [this, id]() { openInBambu(id); });
      m.addAction("Isolate", this, [this, id]() { partAction(id, "isolate"); });
      m.addAction("Material…", this, [this, id]() { partAction(id, "material"); });
      m.addAction(activePart_ == id ? "Exit Edit Part" : "Edit Part (in context)", this, [this, id]() { partAction(id, "editpart"); });
      if (!boardSources(id).isEmpty()) {
        m.addSeparator();
        m.addAction("Refresh from KiCad", this, [this, id]() { partAction(id, "kicad"); });
      }
    }
    if (id.isEmpty() && !under.isEmpty() && model_->last() && model_->last()->parts.empty())
      m.addAction("Open in Bambu Studio", this, [this]() { openInBambu(); });
    if (anyChanged) {
      if (!id.isEmpty()) m.addSeparator();
      m.addAction("Show all parts (Exit Isolate)", this, [this]() { partAction({}, "showall"); });
    }
    m.exec(at);
  });
  connect(model_, &AppModel::docChanged, this, [this]() { watchBoards(); });  // live link to KiCad boards
  connect(viewer_, &Viewer::markClicked, chat_, &ChatPanel::focusMarkNote);
  connect(viewer_, &Viewer::hintChanged, hint_, &QLabel::setText);
  hint_->setText(viewer_->hint());
}

QWidget* MainWindow::buildCommandBar() {
  commands_ = new CommandBar(this);
  using C = CommandBar::Command;
  const QString F = "Features", A = "Assembly", S = "Sketch", E = "Evaluate", M = "Markup";
  commands_->addCommand(F, C{"extrude", "extrude", "Extruded\nBoss/Base", "Extrude the selected sketch, or click one (or a plane for a new sketch) after"});
  commands_->addCommand(F, C{"revolve", "revolve", "Revolved\nBoss/Base", "Revolve a sketch around an axis"});
  commands_->addCommand(F, C{"sweep", "sweep", "Swept\nBoss/Base", "Sweep a profile sketch along a path sketch (select both, profile first)"});
  commands_->addCommand(F, C{"loft", "loft", "Lofted\nBoss/Base", "Loft through profile sketches (select them in order)"});
  commands_->addSeparator(F);
  commands_->addCommand(F, C{"extrude-cut", "extrudeCut", "Extruded\nCut", "Cut material with an extruded sketch"});
  commands_->addCommand(F, C{"revolve-cut", "revolveCut", "Revolved\nCut", "Cut material by revolving a sketch"});
  commands_->addCommand(F, C{"hole", "hole", "Hole", "Holes through or into a face"});
  commands_->addSeparator(F);
  commands_->addCommand(F, C{"fillet", "fillet", "Fillet", "Round edges (select edges first, or pick them after)"});
  commands_->addCommand(F, C{"chamfer", "chamfer", "Chamfer", "Bevel edges"});
  commands_->addCommand(F, C{"shell", "shell", "Shell", "Hollow the part, removing the faces you pick"});
  commands_->addCommand(F, C{"rib", "rib", "Rib", "A wall from an open sketch line to the body (select the sketch)"});
  commands_->addCommand(F, C{"wrap", "wrap", "Wrap", "Emboss or deboss a sketch onto a cylinder (select the sketch, pick the cylinder)"});
  commands_->addCommand(F, C{"thicken", "thicken", "Thicken", "Grow the selected faces outward (surfacing)"});
  commands_->addCommand(F, C{"base-flange", "sheetmetal", "Base\nFlange", "Sheet metal: a plate from the selected sketch"});
  commands_->addCommand(F, C{"edge-flange", "sheetmetal", "Edge\nFlange", "Sheet metal: bend a flange up along the selected edge"});
  commands_->addCommand(F, C{"flat-pattern", "sheetmetal", "Flat\nPattern", "Sheet metal: unfold the part into its flat blank (K-factor bend allowance)"});
  commands_->addCommand(F, C{"knit", "thicken", "Knit\nSurface", "Surfacing: sew the selected sketches' regions (surface patches) into a closed solid"});
  commands_->addCommand(F, C{"trim", "extrudeCut", "Trim", "Surfacing: cut the body with a plane, keeping one side"});
  commands_->addCommand(F, C{"structural-member", "structural", "Structural\nMember", "Weldments: square tube along the lines of the selected sketch"});
  commands_->addCommand(F, C{"cavity", "cavity", "Mold\nCavity", "Mold tools: core and cavity blocks around the part"});
  commands_->addCommand(F, C{"draft", "draft", "Draft", "Lean faces from a neutral plane, for molding (pick the side faces)"});
  commands_->addSeparator(F);
  commands_->addCommand(F, C{"linear-pattern", "linearPattern", "Linear\nPattern", "Repeat features in a row"});
  commands_->addCommand(F, C{"circular-pattern", "circularPattern", "Circular\nPattern", "Repeat features around an axis"});
  commands_->addCommand(F, C{"mirror", "mirror", "Mirror", "Mirror features about a plane"});
  commands_->addSeparator(F);
  commands_->addMenu(F, C{"ref-geometry", "refGeometry", "Reference\nGeometry", "Planes and axes to build from"},
                     {C{"ref-plane", "plane", "Plane", "Offset from a plane (select one in the tree first), at an angle, or through 3 points"},
                      C{"ref-axis", "axis", "Axis", "Through the origin, two points, a straight edge or a cylinder's axis"},
                      C{"ref-midplane", "plane", "Mid Plane", "Halfway between two parallel faces (pick both first)"},
                      C{"ref-csys", "axis", "Coordinate System", "An origin with its own X, Y, Z (planes and axes to build from)"},
                      C{"ref-point", "point", "Point", "A point (the center of a picked face), usable as Up To Vertex"}});

  // Assembly (SolidWorks' Assembly tab). Left-drag a part in the view to move it as its mates allow.
  commands_->addCommand(A, C{"insert-component", "import", "Insert\nComponent", "Add a part from a .cad.json or STEP file (as a new part, at its own origin)"});
  commands_->addCommand(A, C{"new-subassembly", "layers", "New\nSub-assembly", "Group the selected parts (Ctrl-click them in the tree) into a sub-assembly"});
  commands_->addSeparator(A);
  commands_->addMenu(A, C{"mate-menu", "mate", "Mate", "Assembly mates: pick a face on the part to move, then a face on the part to mate it to"},
                     {C{"mate", "mate", "Mate (coincident / concentric)", "Flat faces: coincident; round faces: concentric"},
                      C{"mate-distance", "mate", "Distance", "The flat faces parallel, 5 mm apart (edit the distance in the part's mates)"},
                      C{"mate-angle", "mate", "Angle", "Turn the part so the flat faces are 90 degrees apart (edit the angle in the part's mates)"},
                      C{"mate-parallel", "mate", "Parallel", "Turn the part so the flat faces face the same way"},
                      C{"mate-perpendicular", "mate", "Perpendicular", "Turn the part so the flat faces are square to each other"}});
  commands_->addCommand(A, C{"move-part", "explode", "Move with\nTriad", "Assembly: arrows on the selected part; drag one to move the part along it, Ctrl + drag to turn it"});
  commands_->addCommand(A, C{"motion", "circularPattern", "Motion\nStudy", "Assembly: a motor turns the selected part about its round face's axis; stops at the first collision"});
  commands_->addCommand(A, C{"display-states", "configurations", "Display\nStates", "Save and switch named sets of hidden / see-through parts"});
  commands_->addCommand(A, C{"explode", "explode", "Exploded\nView", "Move the parts apart to see how they go together (click again to collapse)"});
  commands_->addSeparator(A);
  commands_->addCommand(A, C{"isolate", "xray", "Isolate", "Show only the selected parts (and what is inside them); the tree shows only them too"});
  commands_->addCommand(A, C{"interference", "interference", "Interference\nDetection", "Parts that overlap, and the clearance between the others"});

  commands_->addCommand(S, C{"sketch", "sketch", "Sketch",
                             "Sketch on the selected plane or flat face, or click one after"});
  commands_->addCommand(S, C{"sketch-extrude", "extrude", "Extrude", "Finish this sketch and preview a boss extrusion"})->hide();
  commands_->addCommand(S, C{"sk-dimension", "dimension", "Smart\nDimension", "Dimension a line, circle, distance or angle"});
  commands_->addCommand(S, C{"sketch3d-draw", "sketch", "3D\nSketch", "Draw a 3D sketch by hand: click points on the model or in space; click again to finish"});
  commands_->addSeparator(S);
  commands_->addCommand(S, C{"sk-line", "line", "Line", "Chain of lines: click the start again to close a profile (L)"});
  commands_->addCommand(S, C{"sk-centerline", "centerline", "Centerline", "Reference line: guides relations and mirrors, not part of the profile"});
  commands_->addMenu(S, C{"sk-rectangles", "rectangle", "Rectangle", "Rectangles"},
                     {C{"sk-rectangle", "rectangle", "Corner Rectangle", "Two opposite corners"},
                      C{"sk-center-rectangle", "rectangle", "Center Rectangle", "Center, then a corner"}});
  commands_->addCommand(S, C{"sk-circle", "circle", "Circle", "Center and radius"});
  commands_->addMenu(S, C{"sk-arcs", "arc", "Arc", "Arcs"},
                     {C{"sk-arc", "arc", "3 Point Arc", "Start, end, then a point on the arc"},
                      C{"sk-tangent-arc", "arc", "Tangent Arc", "From the end of a line, along it"}});
  commands_->addCommand(S, C{"sk-slot", "slot", "Slot", "Two arc centers, then the width"});
  commands_->addCommand(S, C{"sk-polygon", "polygon", "Polygon", "Center, then a corner (keys 3-9: sides)"});
  commands_->addCommand(S, C{"sk-point", "point", "Point", "A reference point"});
  commands_->addSeparator(S);
  commands_->addCommand(S, C{"sk-trim", "trim", "Trim\nEntities", "Click the piece to remove"});
  commands_->addCommand(S, C{"sk-extend", "extend", "Extend\nEntities", "Extend a line to the next crossing"});
  commands_->addCommand(S, C{"sk-convert", "offset", "Convert\nEntities", "Model edges onto the sketch: click a face (its loops) or an edge"});
  commands_->addCommand(S, C{"sk-offset", "offset", "Offset\nEntities", "A copy at a distance: a sketch entity, or a model face / edge"});
  commands_->addCommand(S, C{"sk-mirror", "mirrorEntities", "Mirror\nEntities", "Mirror about a centerline"});
  commands_->addMenu(S, C{"sk-corners", "sketchFillet", "Sketch\nFillet", "Corners"},
                     {C{"sk-sketch-fillet", "sketchFillet", "Sketch Fillet", "Round a corner"},
                      C{"sk-sketch-chamfer", "sketchFillet", "Sketch Chamfer", "Cut a corner straight"}});
  commands_->addCommand(S, C{"sk-construction", "centerline", "For\nConstruction", "The selected entity becomes reference geometry, or back"});
  commands_->addSeparator(S);
  commands_->addMenu(S, C{"sk-relations", "relations", "Add\nRelation", "Constrain sketch geometry"},
                     {C{"sk-add-relation", "relations", "Add Relation", "Select entities or points (Ctrl-click for more): the relations that fit show next to them"},
                      C{"sk-parallel", "relations", "Parallel", "Reference line, then the line to move"},
                      C{"sk-perpendicular", "relations", "Perpendicular", "Reference line, then the line to move"},
                      C{"sk-collinear", "relations", "Collinear", "Reference line, then the line to move"},
                      C{"sk-tangent", "relations", "Tangent / touch", "Two lines, circles, or a line and a circle"},
                      C{"sk-equal", "relations", "Equal", "Reference, then the entity to change"},
                      C{"sk-symmetric", "relations", "Symmetric", "Source, target, then a guide line"}});
  commands_->addCommand(S, C{"exit-sketch", "exitSketch", "Exit\nSketch", "Close the sketch, keeping it (Enter)"});

  commands_->addCommand(E, C{"measure", "measure", "Measure", "Measure distances on the model (M)"});
  commands_->addCommand(E, C{"section", "section", "Section\nView", "Cut the view open"});
  commands_->addCommand(E, C{"xray", "xray", "X-ray", "See through the model"});
  commands_->addCommand(E, C{"live-fea", "draft", "Live\nFEA", "Run the configured flexible bodies together, preview a selected plate, or exit the active study"});
  commands_->addSeparator(E);
  commands_->addCommand(E, C{"appearance", "appearance", "Appearance", "Color the selected features (or the faces' features, or the part)"});
  commands_->addMenu(E, C{"texture", "appearance", "Texture", "A texture on the selected part (or the whole model)"},
                     {C{"texture-brushed", "appearance", "Brushed metal", ""}, C{"texture-wood", "appearance", "Wood", ""},
                      C{"texture-carbon", "appearance", "Carbon fiber", ""}, C{"texture-checker", "appearance", "Checker", ""},
                      C{"texture-none", "appearance", "No texture", ""}});
  commands_->addCommand(E, C{"pack-and-go", "packandgo", "Pack\nand Go", "Copy the model and every file it references (STEP, KiCad, STL, images) into one folder"});
  commands_->addCommand(E, C{"drawing", "drawing", "Make\nDrawing", "A drawing sheet: front, top, right and isometric views with dimensions; export PDF or DXF"});
  commands_->addCommand(E, C{"customize-keys", "keyboard", "Customize\nKeys", "Give any command a keyboard shortcut"});
  commands_->addCommand(E, C{"configurations", "configurations", "Configurations", "Named variants of the part: parameter values and suppressed features (a design table)"});
  commands_->addCommand(E, C{"equations", "equations", "Equations", "Parameters and equations: names, expressions (w/2 + 3), values, where each is used"});
  commands_->addCommand(E, C{"mass-properties", "mass", "Mass\nProperties", "Material, mass, center of gravity and moments of inertia"});
  commands_->addCommand(E, C{"draft-analysis", "draft", "Draft\nAnalysis", "Color faces by draft along the pull direction (a selected flat face, else Top)"});
  commands_->addCommand(E, C{"thickness-analysis", "shell", "Thickness\nAnalysis", "Color faces by wall thickness: red under 1 mm, yellow under 2 mm (click again to turn off)"});
  commands_->addCommand(E, C{"undercut-analysis", "draft", "Undercut\nAnalysis", "Color the faces a mold could not pull out along the selected flat face's normal (else Top) red"});
  commands_->addCommand(E, C{"whats-wrong", "error", "What's\nWrong", "Every rebuild error and warning, and how to fix it"});
  commands_->addCommand(E, C{"check", "lint", "Check\nModel", "Modeling-practice hints: unnamed features, fillets mid-tree, sizes that should match"});
  commands_->addCommand(E, C{"flex", "flex", "Flex\nTest", "Test design ranges, fixed interfaces and new collisions"});

  commands_->addCommand(M, C{"pin", "pin", "Pin", "Pin a note on the model (P)"});
  commands_->addCommand(M, C{"pen", "pen", "Draw", "Draw on the model (D)"});
  commands_->addCommand(M, C{"arrow", "arrow", "Arrow", "Point at something (A)"});
  commands_->addCommand(M, C{"erase", "erase", "Erase", "Erase a mark (E)"});
  commands_->addCommand(M, C{"clear-marks", "trash", "Clear\nMarks", "Remove all marks"});
  commands_->setFullTools(fullToolsAct_->isChecked(), false);
  commands_->setCurrentTab(fullToolsAct_->isChecked() ? F : M);
  connect(commands_, &CommandBar::triggered, this, &MainWindow::runCommand);
  return commands_;
}

// Opens on the screen it fits: the size it had last time if that still fits this screen (a
// laptop after a big monitor, or another display scale), else most of the screen, centered.
void MainWindow::fitToScreen() {
  QScreen* sc = screen() ? screen() : QGuiApplication::primaryScreen();
  if (!sc) { resize(1500, 920); return; }
  const QRect avail = sc->availableGeometry();
  if (hasSavedGeometry_ && (isMaximized() || avail.contains(frameGeometry().adjusted(8, 0, -8, -8)))) return;
  const QSize size(std::min(1500, int(avail.width() * 0.92)), std::min(920, int(avail.height() * 0.9)));
  resize(size);
  move(avail.center() - QPoint(size.width() / 2, size.height() / 2));
  // The panels need more room than this screen has: use all of it.
  if (minimumSizeHint().width() > avail.width() || minimumSizeHint().height() > avail.height()) setWindowState(Qt::WindowMaximized);
}

void MainWindow::runCommand(const QString& id) {
  static const QSet<QString> featureCommands = {"extrude", "extrude-cut", "revolve", "revolve-cut", "hole", "fillet",
                                                 "sweep", "loft", "draft", "rib", "wrap", "thicken", "cavity", "base-flange", "edge-flange", "flat-pattern", "knit", "trim", "structural-member", "chamfer", "shell", "linear-pattern", "circular-pattern", "mirror",
                                                 "ref-plane", "ref-axis", "ref-midplane", "ref-csys", "ref-point"};
  if (id == "sketch-extrude") { runCommand("extrude"); return; }
  if (!planePick_.isEmpty() && id != "sketch" && !id.startsWith("sk-")) endPlanePick();  // another command: stop choosing
  if (featureCommands.contains(id)) {
    lastCommand_ = id;
    insertFeature(id);
    return;
  }
  if (id.startsWith("sk-")) {
    const QString tool = id.mid(3);
    if (editId_.isEmpty() || editMode_ != "sketch") {
      if (tool == "construction") { noteStatus("Create a sketch or choose Edit Sketch in the tree"); return; }
      // As in SolidWorks: a sketch tool with no sketch open starts one (on the selected face or
      // sketch, else the plane you pick) with that tool ready.
      if (planePick_ != "sketch") runCommand("sketch");
      if (editId_.isEmpty() || editMode_ != "sketch") { pendingSketchTool_ = tool; return; }
    }
    if (tool == "construction") { sketchEditor_->toggleConstruction(); return; }
    lastCommand_ = id;
    sketchEditor_->setTool(tool);
    sketchEditor_->setFocus();
    return;
  }
  if (id == "sketch" || id == "exit-sketch") {
    pendingSketchTool_.clear();
    if (id == "exit-sketch") {
      if (editMode_ == "sketch") acceptEdit();
      return;
    }
    if (!editId_.isEmpty() && editMode_ == "sketch") return;
    // A face pick also selects its owning feature in the tree.
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face" && p.index >= 0) { sketchOnFace(p.index); return; }
    if (!viewer_->selectedBasePlane().isEmpty()) { newSketch(viewer_->selectedBasePlane().toStdString()); return; }
    if (!tree_->selectedDatum().isEmpty()) { newSketch(tree_->selectedDatum().toStdString()); return; }
    for (const QString& sel : tree_->selectedIds())
      for (const auto& f : model_->doc().value("features", json::array()))
        if (f.value("type", "") == "plane" && f.value("id", "") == sel.toStdString()) {
          newSketch(sel.toStdString());
          return;
        }
    // Nothing selected: as in SolidWorks, the next click on a plane or a flat face says where.
    if (planePick_ == "sketch") { endPlanePick(); noteStatus("Sketch cancelled"); return; }
    beginPlanePick("sketch");
    return;
  }
  if (id == "measure" || id == "pin" || id == "pen" || id == "arrow" || id == "erase") { setTool(id); return; }
  if (id == "clear-marks") { markup_->clear(); return; }
  if (id == "section") { sectionAct_->trigger(); return; }
  if (id == "xray") { xrayAct_->trigger(); return; }
  if (id == "check") { showLint(); return; }
  if (id == "whats-wrong") { showWhatsWrong(); return; }
  if (id == "mate") { addMate({}); return; }
  if (id.startsWith("mate-")) { addMate(id.mid(5)); return; }
  if (id == "move-part") { toggleTriad(selectedPart()); return; }
  if (id == "live-fea") {
    if (dynamic_ || physics_) endPhysics();
    else if (model_->doc().contains("design") && model_->doc().at("design").contains("fea")) beginDynamic();
    else if (!selectedPart().isEmpty()) beginPhysics(selectedPart());
    else noteStatus("Ask the agent to configure design.fea, or select a plate for a single-part preview.");
    return;
  }
  if (id == "insert-component") { insertComponent(); return; }
  if (id == "new-subassembly" || id == "isolate") {
    QStringList chosen = tree_->selectedParts();
    if (chosen.isEmpty() && !selectedPart().isEmpty()) chosen = {selectedPart()};
    if (chosen.isEmpty()) { noteStatus(id == "isolate" ? "Isolate: select parts first (in the tree or the view)" : "New Sub-assembly: Ctrl-click the parts in the tree first"); return; }
    partAction(chosen.join(','), id == "isolate" ? "isolate" : "subassembly");
    return;
  }
  if (id == "motion" && !studyFrames_.empty()) {
    if (motionTimer_ || physics_ || dynamic_ || dragBusy_) { noteStatus("Finish the active study first."); return; }
    motionTimer_=new QTimer(this);
    connect(motionTimer_,&QTimer::timeout,this,[this,index=size_t(0),v=model_->version()]() mutable {
      if (v!=model_->version() || index>=studyFrames_.size()) {
        motionTimer_->stop();
        motionTimer_->deleteLater();
        motionTimer_=nullptr;
        viewer_->clearPartMotion();
        return;
      }
      showDragFrames(studyFrames_[index++],false);
    });
    motionTimer_->start(33);
    return;
  }
  if (id == "motion") { runMotion(selectedPart(), true); return; }
  if (id == "display-states") { displayStatesMenu(); return; }
  if (id == "thickness-analysis") {  // asks for the limit (the hook passes it instead)
    if (!(viewer_->faceColorCount() && lastAnalysis_.value("kind", "") == "thickness")) {
      bool ok = false;
      const double t = QInputDialog::getDouble(this, "Thickness Analysis", "Flag walls thinner than (mm); twice that shows yellow:", thicknessMin_, 0.01, 1000, 2, &ok);
      if (!ok) return;
      thicknessMin_ = t;
    }
    thicknessAnalysis(thicknessMin_);
    return;
  }
  if (id == "undercut-analysis") {  // pull along the selected flat face's normal, else ask
    bool face = false;
    for (const Pick& p : viewer_->picks()) face = face || (p.kind == "face" && p.index >= 0);
    if (!face && !(viewer_->faceColorCount() && lastAnalysis_.value("kind", "") == "undercut")) {
      bool ok = false;
      const QStringList dirs = {"+Z (up)", "-Z (down)", "+X", "-X", "+Y", "-Y"};
      const QString d = QInputDialog::getItem(this, "Undercut Analysis", "Pull the part out of the mold along (or select a flat face first):", dirs, 0, false, &ok);
      if (!ok) return;
      const int i = int(dirs.indexOf(d)), ax = i / 2 == 0 ? 2 : i / 2 == 1 ? 0 : 1;
      cad::Vec3 pull{0, 0, 0};
      (ax == 0 ? pull.x : ax == 1 ? pull.y : pull.z) = i % 2 ? -1 : 1;
      undercutAnalysis(pull);
      return;
    }
    undercutAnalysis();
    return;
  }
  if (id.startsWith("texture-")) { setTexture(selectedPart(), id.mid(8) == "none" ? QString() : id.mid(8)); return; }
  if (id == "sketch3d-draw") { toggleDraw3d(); return; }
  if (id == "interference") { checkInterference(true); return; }
  if (id == "mass-properties") { massProperties(true); return; }
  if (id == "configurations") { showConfigurations(); return; }
  if (id == "drawing") {
    if (!model_->last() || !model_->last()->body) { noteStatus("Drawing: build a solid first"); return; }
    const QString title = model_->path().isEmpty() ? "Part" : QFileInfo(model_->path()).completeBaseName().remove(".cad");
    (new DrawingDialog(model_, title, this))->show();
    return;
  }
  if (id == "customize-keys") { showCustomizeShortcuts(); return; }
  if (id == "pack-and-go") {
    const QStringList refs = fileReferences();
    const QString dir = QFileDialog::getExistingDirectory(this, QString("Pack and Go: copy the model and %1 referenced file(s) to").arg(refs.size()));
    if (dir.isEmpty()) return;
    const QString err = packAndGo(dir);
    if (err.isEmpty()) noteStatus(QString("Packed the model and %1 file(s) into %2").arg(refs.size()).arg(QDir::toNativeSeparators(dir)));
    else QMessageBox::warning(this, "Pack and Go", err);
    return;
  }
  if (id == "appearance") {
    const QColor c = QColorDialog::getColor(QColor(180, 182, 190), this, "Appearance");
    if (c.isValid()) setAppearance(c);
    return;
  }
  if (id == "equations") {  // the Parameters tab is the equations manager: names, expressions, values
    detailsAct_->setChecked(true);
    details_->setVisible(true);
    details_->setCurrentWidget(params_);
    return;
  }
  if (id == "draft-analysis") { toggleDraftAnalysis(); return; }
  if (id == "explode") { toggleExplode(); return; }
  if (id == "flex") { runFlexTest(); return; }
}

// A new feature, filled from the selection, opened for editing (OK keeps it, Cancel removes it).
void MainWindow::insertFeature(const QString& command) {
  struct Kind { const char* type; const char* op; const char* name; };
  static const QMap<QString, Kind> kinds = {
    {"extrude", {"extrude", "", "Boss-Extrude"}}, {"extrude-cut", {"extrude", "cut", "Cut-Extrude"}},
    {"revolve", {"revolve", "", "Revolve"}}, {"revolve-cut", {"revolve", "cut", "Cut-Revolve"}},
    {"thicken", {"thicken", "", "Thicken"}}, {"cavity", {"cavity", "", "Cavity"}}, {"base-flange", {"base_flange", "", "Base-Flange"}},
    {"edge-flange", {"edge_flange", "", "Edge-Flange"}}, {"structural-member", {"structural_member", "", "Structural Member"}},
    {"flat-pattern", {"flat_pattern", "", "Flat-Pattern"}}, {"knit", {"knit", "", "Surface-Knit"}}, {"trim", {"trim", "", "Surface-Trim"}},
    {"draft", {"draft", "", "Draft"}}, {"rib", {"rib", "", "Rib"}}, {"wrap", {"wrap", "", "Wrap"}}, {"sweep", {"sweep", "", "Sweep"}}, {"loft", {"loft", "", "Loft"}},
    {"hole", {"hole", "", "Hole"}}, {"fillet", {"fillet", "", "Fillet"}}, {"chamfer", {"chamfer", "", "Chamfer"}},
    {"shell", {"shell", "", "Shell"}}, {"linear-pattern", {"linear_pattern", "", "LPattern"}},
    {"circular-pattern", {"circular_pattern", "", "CirPattern"}}, {"mirror", {"mirror", "", "Mirror"}},
    {"ref-plane", {"plane", "", "Plane"}}, {"ref-axis", {"axis", "", "Axis"}}, {"ref-midplane", {"plane", "mid", "Plane"}},
    {"ref-csys", {"coordinate_system", "", "Coordinate System"}}, {"ref-point", {"point", "", "Point"}}};
  const Kind kind = kinds.value(command);
  if (!kind.type) return;
  // In a sketch, Extrude / Revolve use that sketch (and close it), as in SolidWorks.
  QString sketchId = !editId_.isEmpty() && editMode_ == "sketch" ? editId_ : QString();
  pendingFeature_.clear();  // this command is the one to run, not the one waiting for the sketch
  if (!editId_.isEmpty()) acceptEdit();
  const json& doc = model_->doc();
  const json features = doc.value("features", json::array());
  auto featureOf = [&](const QString& id) -> json {
    for (const auto& f : features)
      if (QString::fromStdString(f.value("id", "")) == id) return f;
    return json();
  };
  // Edges (fillet, chamfer) or faces (shell) selected on the model before the command.
  const QString pickKind = command == "fillet" || command == "chamfer" ? "edge" : command == "shell" || command == "draft" ? "face" : QString();
  QVector<int> picks;
  if (!pickKind.isEmpty())
    for (const Pick& p : viewer_->picks())
      if (p.kind == pickKind && p.index >= 0) picks << p.index;
  const QStringList selected = tree_->selectedIds();
  QStringList solidSources;  // features a pattern or mirror repeats
  QStringList selectedSketches;  // sweep (profile, path) and loft (profiles in order)
  if (!sketchId.isEmpty()) selectedSketches << sketchId;
  for (const QString& id : selected) {
    const json f = featureOf(id);
    if (f.is_null()) continue;
    if (f.value("type", "") == "sketch" && !selectedSketches.contains(id)) selectedSketches << id;
    if (sketchId.isEmpty() && f.value("type", "") == "sketch") sketchId = id;
    if (f.value("type", "") != "sketch") solidSources << id;
  }
  const std::string type = kind.type;
  json f = {{"type", type}};
  std::string part;
  if (type == "extrude" || type == "revolve") {
    if (sketchId.isEmpty()) {  // as in SolidWorks: pick the sketch now, or a plane for a new one
      beginPlanePick(command);
      return;
    }
    f["sketch"] = sketchId.toStdString();
    part = featureOf(sketchId).value("part", std::string());
    if (type == "extrude") f["depth"] = std::string(kind.op) == "cut" ? 5 : 10;
    else {
      f["axis"] = "y";
      // A centerline in the sketch is the axis, as in SolidWorks.
      for (const json& e : featureOf(sketchId).value("entities", json::array()))
        if (e.value("type", "") == "line" && e["a"].is_array() && e["b"].is_array() && e["a"][0].is_number() && e["a"][1].is_number() &&
            e["b"][0].is_number() && e["b"][1].is_number()) {
          const double ax = e["a"][0].get<double>(), ay = e["a"][1].get<double>();
          f["axis"] = {{"point", {ax, ay}}, {"dir", {e["b"][0].get<double>() - ax, e["b"][1].get<double>() - ay}}};
          break;
        }
      f["angle"] = 360;
    }
    if (std::string(kind.op) == "cut") f["op"] = "cut";
  } else if (type == "sweep" || type == "loft") {
    if (selectedSketches.size() < 2) {
      noteStatus(type == "sweep" ? "Select the profile sketch, then Shift-select the path sketch, then click Sweep"
                                 : "Select two or more profile sketches in order, then click Loft");
      return;
    }
    part = featureOf(selectedSketches[0]).value("part", std::string());
    if (type == "sweep") {
      f["sketch"] = selectedSketches[0].toStdString();
      f["path"] = selectedSketches[1].toStdString();
    } else {
      json ids = json::array();
      for (const QString& id : selectedSketches) ids.push_back(id.toStdString());
      f["sketches"] = ids;
    }
  } else if (type == "fillet") {
    f["r"] = 1;
  } else if (type == "chamfer") {
    f["d"] = 1;
  } else if (type == "plane" && std::string(kind.op) == "mid") {
    QList<int> faces;
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face" && p.index >= 0) faces << p.index;
    if (faces.size() != 2) { noteStatus("Mid Plane: Ctrl-click two parallel faces first"); return; }
    f["midplane"] = json::array({{{"ids", {faces[0]}}}, {{"ids", {faces[1]}}}});
  } else if (type == "plane") {
    // Offset from the plane selected in the tree (a reference plane or a sketch's plane).
    json base = "XY";
    for (const QString& id : selected) {
      const json g = featureOf(id);
      if (g.value("type", "") == "plane") { base = id.toStdString(); break; }
      if (g.value("type", "") == "sketch" && g.contains("plane")) { base = g["plane"]; break; }
    }
    f["plane"] = base;
    f["offset"] = 10;
  } else if (type == "axis") {
    f["axis"] = "z";
  } else if (type == "coordinate_system") {
    f["origin"] = json::array({0, 0, 0});
    f["x"] = json::array({1, 0, 0});
    f["z"] = json::array({0, 0, 1});
  } else if (type == "point") {
    int face = -1;
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face" && p.index >= 0) { face = p.index; break; }
    if (face >= 0) f["face"] = {{"ids", {face}}};
    else f["at"] = json::array({0, 0, 0});
  } else if (type == "thicken") {
    f["faces"] = json::array();
    f["thickness"] = 2;
  } else if (type == "flat_pattern") {
    f["k_factor"] = 0.44;
    bool sheet = false;  // only a sheet metal part unfolds: say so instead of adding a broken feature
    for (const auto& g : model_->doc().value("features", json::array()))
      sheet = sheet || (g.value("type", "") == "base_flange" && (f.value("part", "").empty() || g.value("part", "") == f.value("part", "")));
    if (!sheet) {
      noteStatus("Flat Pattern unfolds sheet metal: make the part with Base Flange (and Edge Flange) first");
      return;
    }
  } else if (type == "trim") {
    f["plane"] = "XY";
    f["offset"] = 0;
  } else if (type == "knit") {
    json ids = json::array();
    for (const QString& id : selected)
      if (featureOf(id).value("type", "") == "sketch") ids.push_back(id.toStdString());
    if (ids.size() < 2) {
      noteStatus("Select the sketches to knit (their regions are the surface patches) in the tree first");
      return;
    }
    f["sketches"] = ids;
    f["tolerance"] = 0.01;
  } else if (type == "cavity") {
    f["margin"] = 10;
    f["shrink"] = 0.5;
  } else if (type == "edge_flange") {
    f["edges"] = json::array();
    f["length"] = 10;
    f["thickness"] = 1;
    f["radius"] = 1;
    for (const auto& g : model_->doc().value("features", json::array()))  // the sheet's own thickness
      if (g.value("type", "") == "base_flange" && g.contains("thickness")) f["thickness"] = g["thickness"];
  } else if (type == "base_flange" || type == "structural_member" || type == "rib" || type == "wrap") {
    if (sketchId.isEmpty()) {
      noteStatus(QString("Select a sketch first, then click %1").arg(kind.name));
      return;
    }
    f["sketch"] = sketchId.toStdString();
    part = featureOf(sketchId).value("part", std::string());
    if (type == "rib") f["thickness"] = 2;
    else if (type == "base_flange") { f["thickness"] = 1; f["bend_radius"] = 1; }
    else if (type == "structural_member") { f["size"] = 20; f["wall"] = 2; }
    else {
      f["depth"] = 1;
      f["kind"] = "emboss";
      f["face"] = {{"type", "cylinder"}};
    }
  } else if (type == "draft") {
    f["faces"] = json::array();
    f["neutral"] = {{"normal", "-z"}};
    f["angle"] = 1;
  } else if (type == "shell") {
    f["thickness"] = 1;
  } else if (type == "hole") {
    f["plane"] = "XY";
    f["points"] = json::array({json::array({0, 0})});
    f["d"] = 3;
    f["through"] = true;
  } else {
    if (solidSources.isEmpty()) {
      noteStatus(QString("Select the features to %1 in the tree first").arg(type == "mirror" ? "mirror" : "repeat"));
      return;
    }
    json ids = json::array();
    for (const QString& id : solidSources) ids.push_back(id.toStdString());
    f["features"] = ids;
    if (type == "linear_pattern") {
      f["direction"] = "x";
      f["count"] = 3;
      f["spacing"] = 10;
    } else if (type == "circular_pattern") {
      f["axis"] = "z";
      f["count"] = 4;
    } else {
      f["plane"] = "YZ";
    }
  }
  {
    QStringList hints;
    if (!sketchId.isEmpty()) hints << sketchId;
    for (const Pick& p : viewer_->picks())
      if ((p.kind == "face" || p.kind == "edge") && !p.feature.isEmpty()) hints << p.feature;
    hints << solidSources;
    if (part.empty()) part = targetPart(hints);
  }
  if (!part.empty()) f["part"] = part;
  // SolidWorks-style names (Boss-Extrude1, Fillet2, ...) and a fresh id.
  int number = 1;
  QSet<QString> ids, names;
  for (const auto& g : features) {
    ids << QString::fromStdString(g.value("id", ""));
    names << QString::fromStdString(g.value("name", ""));
  }
  while (names.contains(QString("%1%2").arg(kind.name).arg(number))) ++number;
  const QString name = QString("%1%2").arg(kind.name).arg(number);
  QString id = QString::fromStdString(type) + QString::number(number);
  for (int k = number; ids.contains(id); ++k) id = QString::fromStdString(type) + QString::number(k + 1);
  f["id"] = id.toStdString();
  f["name"] = name.toStdString();
  json op = {{"op", "insert"}, {"feature", f}};
  if (doc.contains("rollback") && doc["rollback"].is_string()) op["after"] = doc["rollback"];
  editId_ = id;
  beginEditSession();
  const QString error = edit({op}, "Insert " + name, editGroup_);
  if (!error.isEmpty()) {
    editId_.clear();
    editGroup_.clear();
    noteStatus(error);
    return;
  }
  queuedPicks_ = picks.mid(1);
  showEditTarget(f, false, picks.value(0, -1));
}

// Sketch, or Extrude / Revolve with no sketch: the next click on a blue plane, a flat face or a
// plane in the tree (for a feature also a sketch in the tree) says what to use, as in SolidWorks.
void MainWindow::beginPlanePick(const QString& mode) {
  if (!editId_.isEmpty()) acceptEdit();
  planePick_ = mode;
  const QString name = mode == "extrude" ? "Extruded Boss/Base" : mode == "extrude-cut" ? "Extruded Cut" : mode == "revolve" ? "Revolved Boss/Base" : "Revolved Cut";
  const QString hint = mode == "sketch"
      ? "Sketch: click a plane (blue) or a flat face to sketch on · Esc cancels"
      : name + ": click a sketch in the tree to use it, or a plane (blue) / flat face to draw a new one · Esc cancels";
  tree_->selectIds({});  // so the click on a row is a change of selection
  viewer_->setPlanePicking(true, hint);
}

void MainWindow::endPlanePick() {
  if (planePick_.isEmpty()) return;
  planePick_.clear();
  viewer_->setPlanePicking(false);
}

// A new sketch on the plane picked for mode; a feature command runs on it when the sketch is closed.
// mode by value: callers pass planePick_, which endPlanePick clears.
void MainWindow::planePicked(QString mode, const json& plane) {
  endPlanePick();
  newSketch(plane);
  if (mode == "sketch" || editId_.isEmpty()) return;  // (the sketch opens for drawing after its rebuild)
  pendingFeature_ = mode;
  noteStatus("Draw the profile, then Exit Sketch: " + QString(mode).replace('-', ' ') + " continues with it");
}

json MainWindow::interactionState() const {
  json s = {{"editing", editId_.toStdString()}, {"editMode", editMode_.toStdString()}, {"planePick", planePick_.toStdString()},
            {"pendingFeature", pendingFeature_.toStdString()}, {"selectedBasePlane", viewer_->selectedBasePlane().toStdString()},
            {"hint", hint_->text().toStdString()}};
  json selected = json::array();
  for (const QString& id : tree_->selectedIds()) selected.push_back(id.toStdString());
  s["selected"] = selected;
  s["treeRows"] = tree_->visibleRows();
  s["hiddenParts"] = json::array();
  s["transparentParts"] = json::array();
  for (const auto& id : viewer_->hiddenParts()) s["hiddenParts"].push_back(id.toStdString());
  for (const auto& id : viewer_->transparentParts()) s["transparentParts"].push_back(id.toStdString());
  s["isolated"] = isolated_;
  s["modelDirty"] = model_->dirty();
  s["undoEnabled"] = undoAct_->isEnabled();
  s["redoEnabled"] = redoAct_->isEnabled();
  s["undoLabel"] = undoAct_->text().toStdString();
  s["dimensionFeature"]=dimensions_->feature.toStdString();
  s["drivers"]=model_->doc().value("parameters",json::object());
  s["dimensions"]=json::array();
  for (const auto& d : dimensions_->items) s["dimensions"].push_back({
    {"id",d.id.toStdString()},{"path",d.path.toStdString()},{"raw",d.value},{"value",d.evaluated}});
  json dragged = json::object();  // parts a drag moved: their origin and x axis now
  for (auto it = dragFrames_.cbegin(); it != dragFrames_.cend(); ++it)
    dragged[it.key().toStdString()] = {{"origin", {it->origin.x, it->origin.y, it->origin.z}}, {"x", {it->xdir.x, it->xdir.y, it->xdir.z}}};
  s["dragged"] = dragged;
  s["dragNote"] = dragNote_.toStdString();
  s["fea"] = physicsState();
  s["dragStepMs"] = dragStepMs_;
  s["exitIsolation"] = exitIsolate_ && !exitIsolate_->isHidden();
  s["selectedFaces"] = viewer_->selectedFaceCount();
  s["treeCrumbs"] = treeCrumbs_ && treeCrumbs_->isVisible() ? treeCrumbs_->text().toStdString() : std::string();
  s["file"] = model_->path().toStdString();
  json kinds = json::object();  // feature id -> type, each sketch's plane, each feature's sketch
  for (const auto& f : model_->doc().value("features", json::array())) {
    kinds[f.value("id", "")] = f.value("type", "");
    if (f.value("type", "") == "sketch" && f.contains("plane")) kinds[f.value("id", "") + ".plane"] = f["plane"];
    if (f.contains("sketch") && f["sketch"].is_string()) kinds[f.value("id", "") + ".sketch"] = f["sketch"];
  }
  s["featureKinds"] = kinds;
  if (const BuildPtr b = model_->last()) s["volume"] = b->volume;
  QWidget* focus = QApplication::focusWidget();
  s["focus"] = focus ? focus->metaObject()->className() : "";
  json problems = json::array();
  for (const QString& p : demoProblems_) problems.push_back(p.toStdString());
  s["stepProblems"] = problems;
  return s;
}

// The picked face's plane, as a rule that survives rebuilds: the face made by that feature,
// flat, nearest its center.
void MainWindow::sketchOnFace(int face, const QString& pickMode) {
  if (model_->busy()) {
    if (!pickMode.isEmpty()) beginPlanePick(pickMode);
    noteStatus("Wait for the rebuild, then click again");
    return;
  }
  facePending_ = true;
  model_->onKernel<json>([face](cad::Kernel& k, BuildPtr b) -> json {
    if (!b || !b->body) return {{"error", "There is no solid to sketch on"}};
    const auto& faces = k.faces(b->body);
    if (face < 0 || face >= int(faces.size())) return {{"error", "That face is gone"}};
    const cad::FaceInfo& info = faces[size_t(face)];
    if (info.kind != cad::SurfaceKind::Plane) return {{"error", "Sketch on a flat face (or pick a plane)"}};
    json sel = {{"type", "plane"}, {"near", json::array({json::array({info.centroid.x, info.centroid.y, info.centroid.z})})}};
    if (face < int(b->faceOwner.size()) && !b->faceOwner[size_t(face)].empty()) sel["feature"] = b->faceOwner[size_t(face)];
    return {{"plane", {{"face", sel}}}};
  }).then(this, [this, pickMode](const json& result) {
    facePending_ = false;
    if (result.contains("error")) {
      if (!pickMode.isEmpty()) beginPlanePick(pickMode);  // keep choosing
      noteStatus(QString::fromStdString(result["error"].get<std::string>()));
      return;
    }
    if (!pickMode.isEmpty()) planePicked(pickMode, result["plane"]);
    else newSketch(result["plane"]);
  });
}

void MainWindow::newSketch(const json& plane) {
  if (!editId_.isEmpty()) acceptEdit();
  viewer_->clearSelectedBasePlane();  // used: the next Sketch asks again
  const json& doc = model_->doc();
  const json features = doc.value("features", json::array());
  int number = 1;
  QSet<QString> ids, names;
  for (const auto& g : features) {
    ids << QString::fromStdString(g.value("id", ""));
    names << QString::fromStdString(g.value("name", ""));
  }
  while (names.contains(QString("Sketch%1").arg(number)) || ids.contains(QString("sketch%1").arg(number))) ++number;
  const QString id = QString("sketch%1").arg(number), name = QString("Sketch%1").arg(number);
  json f = {{"id", id.toStdString()}, {"type", "sketch"}, {"name", name.toStdString()}, {"plane", plane}, {"entities", json::array()}};
  {
    QStringList hints;  // a sketch on a face is in that face's part
    if (plane.is_object() && plane.contains("face") && plane["face"].contains("feature"))
      hints << QString::fromStdString(plane["face"].at("feature").get<std::string>());
    const std::string part = targetPart(hints);
    if (!part.empty()) f["part"] = part;
  }
  json op = {{"op", "insert"}, {"feature", f}};
  if (doc.contains("rollback") && doc["rollback"].is_string()) op["after"] = doc["rollback"];
  editId_ = id;
  beginEditSession();
  const QString error = edit({op}, "Insert " + name, editGroup_);
  if (!error.isEmpty()) {
    editId_.clear();
    editGroup_.clear();
    noteStatus(error);
    return;
  }
  showEditTarget(f, true);
  sketchEditor_->setTool(pendingSketchTool_.isEmpty() ? QString("line") : pendingSketchTool_);
  pendingSketchTool_.clear();
}

// S: the commands for what you are doing, at the cursor.
void MainWindow::showShortcutBox() {
  const QString tab = !editId_.isEmpty() && editMode_ == "sketch" ? "Sketch" : commands_->currentTab() == "Markup" ? "Markup" : "Features";
  auto* box = new QFrame(this, Qt::Popup);
  box->setAttribute(Qt::WA_DeleteOnClose);
  box->setObjectName("shortcutBox");
  box->setStyleSheet(theme::css("#shortcutBox { background: {panel}; border: 1px solid {line}; border-radius: 6px; }"
                                "#shortcutBox QToolButton { border: none; border-radius: 4px; padding: 4px; }"
                                "#shortcutBox QToolButton:hover { background: {text10}; }"));
  auto* grid = new QGridLayout(box);
  grid->setContentsMargins(4, 4, 4, 4);
  grid->setSpacing(2);
  int i = 0;
  for (const CommandBar::Command& c : commands_->commands(tab)) {
    auto* b = new QToolButton(box);
    b->setIcon(theme::icon(c.icon));
    b->setIconSize(QSize(22, 22));
    b->setToolTip(QString(c.text).replace('\n', ' '));
    const QString id = c.id;
    connect(b, &QToolButton::clicked, this, [this, box, id]() { box->close(); runCommand(id); });
    grid->addWidget(b, i / 6, i % 6);
    ++i;
  }
  box->adjustSize();
  box->move(QCursor::pos() - QPoint(box->width() / 2, box->height() / 2));
  box->show();
}

// Space: the standard views.
void MainWindow::showViewMenu() {
  QMenu m(this);
  for (auto [label, name, key] : std::initializer_list<std::tuple<const char*, const char*, const char*>>{
           {"Front", "front", "Ctrl+1"}, {"Back", "back", "Ctrl+2"}, {"Left", "left", "Ctrl+3"}, {"Right", "right", "Ctrl+4"},
           {"Top", "top", "Ctrl+5"}, {"Bottom", "bottom", "Ctrl+6"}, {"Isometric", "iso", "Ctrl+7"}, {"Normal To", "normal", "Ctrl+8"}}) {
    const QString n = name;
    QAction* a = m.addAction(QString("%1\t%2").arg(label, key), this, [this, n]() { viewer_->setView(n); });
    a->setIcon(theme::icon("view"));
  }
  m.addSeparator();
  m.addAction("Zoom to fit\tF", this, [this]() { viewer_->fit(); });
  m.exec(QCursor::pos());
}

void MainWindow::applySection() {
  if (!secRef_) return;
  QString ref = secRef_->currentData().toString();
  if (ref == "face") {
    for (const Pick& p : viewer_->picks())  // a face selected now replaces the one in use
      if (p.kind == "face" && p.index >= 0) { secFace_ = p.index; break; }
  }
  if (!viewer_->setSectionPlane(ref, secFace_, secOffset_->value(), secRotX_->value(), secRotY_->value(), secFlip_->isChecked())) {
    noteStatus("Select a flat face for the section, then choose Selected face");
    secRef_->setCurrentIndex(0);
    viewer_->setSectionPlane("front", -1, secOffset_->value(), secRotX_->value(), secRotY_->value(), secFlip_->isChecked());
  }
  updateDepthHandle();
  updateSectionProps();
}

void MainWindow::updateSectionProps() {
  if (!secProps_ || !sectionAct_ || !sectionAct_->isChecked()) return;
  const auto sp = viewer_->sectionPlane();
  if (sp[3] == 0 && sp[4] == 0 && sp[5] == 0) return;
  const cad::Vec3 o{sp[0], sp[1], sp[2]}, n{sp[3], sp[4], sp[5]};
  model_->onKernel<json>([o, n](cad::Kernel& k, BuildPtr r) -> json {
    if (!r || !r->body) return json();
    try {
      const cad::MassProps m = k.sectionProps(r->body, o, n);
      return {{"area", m.area}, {"centroid", {m.centroid.x, m.centroid.y, m.centroid.z}}};
    } catch (const std::exception&) {
      return json();
    }
  }).then(this, [this](const json& j) {
    lastSectionProps_ = j;
    if (j.is_null()) { secProps_->clear(); return; }
    auto n = [](double v) { return QString::number(std::abs(v) < 5e-4 ? 0.0 : v, 'f', 2); };
    const double a = j["area"].get<double>();
    secProps_->setText(a <= 0 ? "Section: the plane misses the part"
                              : QString("Section area %1 mm²\nCenter %2, %3, %4").arg(n(a), n(j["centroid"][0].get<double>()), n(j["centroid"][1].get<double>()), n(j["centroid"][2].get<double>())));
    placeCorner();
  });
}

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

void MainWindow::escapeStep() {
  if (physics_ || dynamic_) { endPhysics(); return; }
  if (editId_.isEmpty() && !dimensions_->feature.isEmpty()) { dimensions_->clear(); return; }
  if (!planePick_.isEmpty()) {
    endPlanePick();
    pendingSketchTool_.clear();
    noteStatus("Cancelled");
    return;
  }
  if (model_->busy() && stopRebuild_->isVisible()) { stopRebuild_->click(); return; }
  if (viewer_->draftAnalysis()) { toggleDraftAnalysis(); return; }
  if (exploded_) { toggleExplode(); return; }
  if (!activePart_.isEmpty()) { partAction(activePart_, "editpart"); return; }
  if (isolated_) { partAction("", "showall"); noteStatus("Showing all parts"); return; }
}

void MainWindow::toggleDraftAnalysis() {
  if (viewer_->draftAnalysis()) {
    viewer_->setDraftAnalysis(false);
    noteStatus("Draft analysis off");
    return;
  }
  // Pull direction: the selected flat face's normal, else +Z (Top).
  P3 pull{0, 0, 1};
  const BuildPtr b = model_->last();
  for (const Pick& p : viewer_->picks())
    if (p.kind == "face" && p.index >= 0 && b && b->body) {
      const auto& fs = model_->onKernel<cad::Vec3>([i = p.index](cad::Kernel& k, BuildPtr r) {
        const auto& all = k.faces(r->body);
        return i < int(all.size()) && all[i].kind == cad::SurfaceKind::Plane ? all[i].normal : cad::Vec3{};
      }).result();
      if (fs.x != 0 || fs.y != 0 || fs.z != 0) pull = {fs.x, fs.y, fs.z};
      break;
    }
  viewer_->setDraftAnalysis(true, pull, 1);
  const auto c = viewer_->draftCounts();
  noteStatus(QString("Draft analysis (pull %1, %2, %3; min 1°): %4 positive (green), %5 negative (red), %6 need draft (yellow). Click again to turn off")
                 .arg(pull[0]).arg(pull[1]).arg(pull[2]).arg(c[0]).arg(c[1]).arg(c[2]));
}

void MainWindow::placeCorner() {
  if (viewPresets_) {
    const QRect v = viewer_->geometry();
    viewPresets_->adjustSize();
    const int inset = qMax(64, qMin(v.width(), v.height()) / 7);
    const bool beside = v.width() >= inset + viewPresets_->width() + 8;
    viewPresets_->move(v.left() + (beside ? inset : 8),
                       v.bottom() - viewPresets_->height() - (beside ? 10 : inset));
    viewPresets_->raise();
  }
  if (sectionPanel_ && sectionPanel_->isVisible()) {
    sectionPanel_->adjustSize();
    const QRect v = viewer_->geometry();
    sectionPanel_->move(v.left() + 12, v.top() + 12);
    sectionPanel_->raise();
  }
  if (sketchCorner_ && !sketchCorner_->isHidden()) {
    sketchCorner_->adjustSize();
    sketchCorner_->move(sketchEditor_->width() - sketchCorner_->width() - 12, 12);
    sketchCorner_->raise();
  }
  if (!corner_ || !corner_->isVisible()) return;
  corner_->adjustSize();
  const QRect r = viewer_->geometry();
  corner_->move(r.right() - corner_->width() - 12, r.top() + 12);
  corner_->raise();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
  if (watched == sketchEditor_ && event->type() == QEvent::Resize) placeCorner();
  if (watched == viewer_ && (event->type() == QEvent::Resize || event->type() == QEvent::Move || event->type() == QEvent::Show))
    placeCorner();
  return QMainWindow::eventFilter(watched, event);
}

// Check Model: the lint hints, each a click away from its feature.
void MainWindow::toggleExplode() {
  const BuildPtr b = model_->last();
  if (!exploded_ && (!b || b->parts.size() < 2)) { noteStatus("Exploded view needs an assembly: two or more parts"); return; }
  exploded_ = !exploded_;
  QHash<QString, cad::Vec3> offsets;
  if (exploded_) {
    cad::Vec3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
    for (const auto& pr : b->parts) {
      if (!pr.shape) continue;
      lo = {std::min(lo.x, pr.bounds[0].x), std::min(lo.y, pr.bounds[0].y), std::min(lo.z, pr.bounds[0].z)};
      hi = {std::max(hi.x, pr.bounds[1].x), std::max(hi.y, pr.bounds[1].y), std::max(hi.z, pr.bounds[1].z)};
    }
    const cad::Vec3 mid = (lo + hi) * 0.5;
    const double size = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, 1.0});
    std::map<std::string, json> own;
    for (const auto& p : model_->doc().value("parts", json::array())) own[p.value("id", "")] = p.value("explode", json());
    int n = 0;
    for (const auto& pr : b->parts) {
      if (!pr.shape || pr.skeleton) continue;
      const json& e = own[pr.id];
      cad::Vec3 v{0, 0, 0};
      if (e.is_array() && e.size() == 3 && e[0].is_number()) v = {e[0].get<double>(), e[1].get<double>(), e[2].get<double>()};
      else {
        const cad::Vec3 c = (pr.bounds[0] + pr.bounds[1]) * 0.5;
        v = c - mid;
        const double len = std::sqrt(cad::dot(v, v));
        v = len > 1e-6 * size ? v * (0.6 * size / len) : cad::Vec3{0, 0, 0.6 * size * (n % 2 ? -1 : 1)};
      }
      ++n;
      offsets[QString::fromStdString(pr.id)] = v;
    }
  }
  if (editId_.isEmpty()) dimensions_->clear();
  viewer_->setExplode(offsets);
  if (exploded_) viewer_->fit();
  noteStatus(exploded_ ? "Exploded view: click Exploded View again to collapse" : "Collapsed");
}

void MainWindow::applyAppearances() {
  QHash<QString, QColor> features, parts;
  const json a = model_->doc().value("appearance", json::object());
  auto read = [](const json& m, QHash<QString, QColor>& out) {
    if (!m.is_object()) return;
    for (auto it = m.begin(); it != m.end(); ++it)
      if (it.value().is_string()) out[QString::fromStdString(it.key())] = QColor(QString::fromStdString(it.value().get<std::string>()));
  };
  if (a.is_object()) {
    read(a.value("features", json::object()), features);
    read(a.value("parts", json::object()), parts);
  }
  if (model_->doc().contains("parts")) for (const auto& p : model_->doc()["parts"]) {
    if (!p.is_object() || !p.contains("material") || p["material"] != "Carbon fiber (quasi-isotropic)") continue;
    const QString id = QString::fromStdString(p.value("id", ""));
    if (!parts.contains(id)) parts[id] = QColor("#414950");
  }
  viewer_->setAppearances(features, parts);
}

void MainWindow::setAppearance(const QColor& c) {
  QStringList ids;
  for (const Pick& p : viewer_->picks())
    if (!p.feature.isEmpty() && !ids.contains(p.feature)) ids << p.feature;
  if (ids.isEmpty()) ids = tree_->selectedIds();
  json a = model_->doc().value("appearance", json::object());
  if (!a.is_object()) a = json::object();
  if (ids.isEmpty()) {
    const json parts = model_->doc().value("parts", json::array());
    const QString part = !activePart_.isEmpty() ? activePart_ : parts.size() == 1 ? QString::fromStdString(parts[0].value("id", "")) : QString();
    if (part.isEmpty()) { noteStatus("Appearance: select features or faces first"); return; }
    a["parts"][part.toStdString()] = c.name().toStdString();
  } else {
    for (const QString& id : ids) a["features"][id.toStdString()] = c.name().toStdString();
  }
  edit({{{"op", "meta"}, {"key", "appearance"}, {"value", a}}}, "Appearance " + c.name());
}

namespace {
// Keys whose string values may name a file.
bool fileKey(const std::string& k) { return k == "source" || k == "path" || k == "file" || k == "image" || k == "step"; }
// Calls fn(value) for each string under a file key, anywhere in the document.
void forFileRefs(json& j, const std::function<void(json&)>& fn) {
  if (j.is_object()) {
    for (auto it = j.begin(); it != j.end(); ++it) {
      if (fileKey(it.key()) && it.value().is_string()) fn(it.value());
      else forFileRefs(it.value(), fn);
    }
  } else if (j.is_array()) {
    for (auto& x : j) forFileRefs(x, fn);
  }
}
}  // namespace

QStringList MainWindow::fileReferences() const {
  const QDir base = QFileInfo(model_->path()).absoluteDir();
  QStringList out;
  json doc = model_->doc();
  forFileRefs(doc, [&](json& v) {
    const QString s = QString::fromStdString(v.get<std::string>());
    if (s.isEmpty()) return;
    const QFileInfo fi(QDir::isAbsolutePath(s) ? s : base.absoluteFilePath(s));
    if (fi.isFile() && !out.contains(fi.absoluteFilePath())) out << fi.absoluteFilePath();
  });
  return out;
}

QString MainWindow::packAndGo(const QString& folder) {
  QDir out(folder);
  if (!out.exists() && !QDir().mkpath(folder)) return "Cannot make the folder " + folder;
  const QDir base = QFileInfo(model_->path()).absoluteDir();
  json doc = model_->doc();
  QHash<QString, QString> copied;  // source -> name in the folder
  QString err;
  forFileRefs(doc, [&](json& v) {
    const QString s = QString::fromStdString(v.get<std::string>());
    if (s.isEmpty()) return;
    const QFileInfo fi(QDir::isAbsolutePath(s) ? s : base.absoluteFilePath(s));
    if (!fi.isFile()) return;
    QString name = copied.value(fi.absoluteFilePath());
    if (name.isEmpty()) {
      name = fi.fileName();
      for (int n = 2; QFileInfo::exists(out.filePath(name)) && QFileInfo(out.filePath(name)).absoluteFilePath() != fi.absoluteFilePath(); ++n)
        name = fi.completeBaseName() + QString("_%1.").arg(n) + fi.suffix();
      if (QFileInfo(out.filePath(name)).absoluteFilePath() != fi.absoluteFilePath()) {
        QFile::remove(out.filePath(name));
        if (!QFile::copy(fi.absoluteFilePath(), out.filePath(name))) err = "Could not copy " + fi.absoluteFilePath();
      }
      copied[fi.absoluteFilePath()] = name;
    }
    v = name.toStdString();  // relative to the packed model
  });
  if (!err.isEmpty()) return err;
  const QString docName = model_->path().isEmpty() ? "model.cad.json" : QFileInfo(model_->path()).fileName();
  QFile f(out.filePath(docName));
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return "Cannot write " + f.fileName();
  f.write(QByteArray::fromStdString(doc.dump(2)));
  return {};
}

void MainWindow::applyCustomShortcuts() {
  QSettings s;
  s.beginGroup("shortcuts");
  const QStringList ids = s.childKeys();
  QSet<QString> seen;
  for (const QString& id : ids) {
    const QKeySequence key(s.value(id).toString());
    if (key.isEmpty()) continue;
    seen.insert(id);
    QAction* a = customKeys_.value(id);
    if (!a) {
      a = new QAction(this);
      a->setShortcutContext(Qt::WindowShortcut);
      connect(a, &QAction::triggered, this, [this, id]() { runCommand(id); });
      addAction(a);
      customKeys_[id] = a;
    }
    a->setShortcut(key);
  }
  s.endGroup();
  for (auto it = customKeys_.begin(); it != customKeys_.end();) {
    if (!seen.contains(it.key())) { removeAction(it.value()); it.value()->deleteLater(); it = customKeys_.erase(it); }
    else ++it;
  }
}

void MainWindow::setCustomShortcut(const QString& commandId, const QKeySequence& key) {
  QSettings s;
  s.beginGroup("shortcuts");
  if (!key.isEmpty())  // one command per key: the key leaves any other command
    for (const QString& other : s.childKeys())
      if (other != commandId && QKeySequence(s.value(other).toString()) == key) s.remove(other);
  if (key.isEmpty()) s.remove(commandId);
  else s.setValue(commandId, key.toString());
  s.endGroup();
  applyCustomShortcuts();
}

void MainWindow::showCustomizeShortcuts() {
  auto* d = new QDialog(this);
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle("Customize keyboard shortcuts");
  d->resize(560, 520);
  auto* lay = new QVBoxLayout(d);
  auto* search = new QLineEdit(d);
  search->setPlaceholderText("Search commands");
  search->setClearButtonEnabled(true);
  lay->addWidget(search);
  auto* table = new QTableWidget(d);
  table->setColumnCount(3);
  table->setHorizontalHeaderLabels({"Tab", "Command", "Shortcut"});
  table->verticalHeader()->hide();
  table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  QSettings s;
  for (const QString& tab : {QString("Features"), QString("Assembly"), QString("Sketch"), QString("Evaluate"), QString("Markup")})
    for (const auto& c : commands_->commands(tab)) {
      const int r = table->rowCount();
      table->insertRow(r);
      table->setItem(r, 0, new QTableWidgetItem(tab));
      auto* name = new QTableWidgetItem(theme::icon(c.icon), QString(c.text).replace('\n', ' '));
      name->setToolTip(c.tip);
      name->setData(Qt::UserRole, c.id);
      table->setItem(r, 1, name);
      auto* edit = new QKeySequenceEdit(QKeySequence(s.value("shortcuts/" + c.id).toString()), table);
      edit->setMaximumSequenceLength(1);
      edit->setClearButtonEnabled(true);
      const QString id = c.id;
      connect(edit, &QKeySequenceEdit::editingFinished, this, [this, edit, id]() { setCustomShortcut(id, edit->keySequence()); });
      table->setCellWidget(r, 2, edit);
    }
  table->resizeColumnToContents(0);
  connect(search, &QLineEdit::textChanged, table, [table](const QString& t) {
    for (int r = 0; r < table->rowCount(); ++r) table->setRowHidden(r, !table->item(r, 1)->text().contains(t, Qt::CaseInsensitive));
  });
  lay->addWidget(table, 1);
  lay->addWidget(new QLabel("Click a Shortcut cell and press the keys. A key already used by another command moves to this one.", d));
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, d);
  connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
  lay->addWidget(buttons);
  d->show();
}

void MainWindow::showConfigurations() {
  auto* d = new QDialog(this);
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle("Configurations (design table)");
  d->resize(640, 360);
  auto* lay = new QVBoxLayout(d);
  auto* top = new QHBoxLayout;
  top->addWidget(new QLabel("Active:", d));
  auto* active = new QComboBox(d);
  top->addWidget(active, 1);
  lay->addLayout(top);
  lay->addWidget(new QLabel("Each row is a configuration. An empty cell keeps the default value; Suppressed lists feature ids (comma separated).", d));
  auto* table = new QTableWidget(d);
  lay->addWidget(table, 1);
  auto* buttons = new QHBoxLayout;
  auto* add = new QPushButton("Add configuration", d);
  auto* del = new QPushButton("Delete", d);
  buttons->addWidget(add);
  buttons->addWidget(del);
  buttons->addStretch();
  auto* close = new QPushButton("Close", d);
  buttons->addWidget(close);
  lay->addLayout(buttons);
  connect(close, &QPushButton::clicked, d, &QDialog::close);
  auto refreshing = std::make_shared<bool>(false);
  auto fill = [this, table, active, refreshing]() {
    *refreshing = true;
    const json& doc = model_->doc();
    const json cfgs = doc.value("configurations", json::object());
    QStringList params;
    const json defaults = doc.value("parameters", json::object());
    for (auto it = defaults.begin(); it != defaults.end(); ++it) params << QString::fromStdString(it.key());
    QStringList cols = params;
    cols << "Suppressed";
    table->clear();
    table->setColumnCount(cols.size());
    table->setHorizontalHeaderLabels(cols);
    table->setRowCount(int(cfgs.size()));
    QStringList names;
    int row = 0;
    for (auto it = cfgs.begin(); it != cfgs.end(); ++it, ++row) {
      names << QString::fromStdString(it.key());
      table->setVerticalHeaderItem(row, new QTableWidgetItem(QString::fromStdString(it.key())));
      const json ps = it.value().value("parameters", json::object());
      for (int c = 0; c < params.size(); ++c) {
        const std::string k = params[c].toStdString();
        table->setItem(row, c, new QTableWidgetItem(ps.contains(k) ? showValue(ps[k]) : QString()));
      }
      QStringList sup;
      for (const auto& s : it.value().value("suppressed", json::array())) if (s.is_string()) sup << QString::fromStdString(s.get<std::string>());
      table->setItem(row, int(params.size()), new QTableWidgetItem(sup.join(", ")));
    }
    table->resizeColumnsToContents();
    active->clear();
    active->addItem("Default");
    active->addItems(names);
    const QString cur = QString::fromStdString(doc.value("configuration", ""));
    active->setCurrentIndex(std::max(0, active->findText(cur)));
    *refreshing = false;
  };
  fill();
  connect(model_, &AppModel::docChanged, d, [fill](const QString&) { fill(); });
  connect(active, &QComboBox::activated, d, [this, active](int i) {
    edit({{{"op", "meta"}, {"key", "configuration"}, {"value", i <= 0 ? json() : json(active->itemText(i).toStdString())}}},
         i <= 0 ? QString("Default configuration") : "Configuration " + active->itemText(i));
  });
  connect(table, &QTableWidget::cellChanged, d, [this, table, refreshing](int row, int col) {
    if (*refreshing || !table->verticalHeaderItem(row)) return;
    json cfgs = model_->doc().value("configurations", json::object());
    const std::string name = table->verticalHeaderItem(row)->text().toStdString();
    json& c = cfgs[name];
    if (!c.is_object()) c = json::object();
    const QString text = table->item(row, col) ? table->item(row, col)->text().trimmed() : QString();
    if (col == table->columnCount() - 1) {
      json list = json::array();
      for (const QString& s : text.split(',', Qt::SkipEmptyParts)) list.push_back(s.trimmed().toStdString());
      if (list.empty()) c.erase("suppressed");
      else c["suppressed"] = list;
    } else {
      const std::string p = table->horizontalHeaderItem(col)->text().toStdString();
      if (!c.contains("parameters") || !c["parameters"].is_object()) c["parameters"] = json::object();
      const auto old=c["parameters"].value(p,model_->doc().value("parameters",json::object()).value(p,json()));
      if (old.is_string() &&
          (text.isEmpty() || parseTyped(text).is_number()) &&
          QMessageBox::question(table,"Remove equation","Replace the configuration equation for "+QString::fromStdString(p)+"?",
                                QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) {
        QSignalBlocker guard(table);
        table->item(row,col)->setText(c["parameters"].contains(p)?showValue(old):QString());
        return;
      }
      if (text.isEmpty()) c["parameters"].erase(p);
      else c["parameters"][p] = parseTyped(text);
      if (c["parameters"].empty()) c.erase("parameters");
    }
    edit({{{"op", "meta"}, {"key", "configurations"}, {"value", cfgs}}}, "Edit configuration " + QString::fromStdString(name));
  });
  connect(add, &QPushButton::clicked, d, [this, d]() {
    bool ok = false;
    const QString name = QInputDialog::getText(d, "New configuration", "Name:", QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    json cfgs = model_->doc().value("configurations", json::object());
    if (cfgs.contains(name.toStdString())) return;
    cfgs[name.toStdString()] = json::object();
    edit({{{"op", "meta"}, {"key", "configurations"}, {"value", cfgs}}}, "Add configuration " + name);
  });
  connect(del, &QPushButton::clicked, d, [this, table]() {
    const int row = table->currentRow();
    if (row < 0 || !table->verticalHeaderItem(row)) return;
    const std::string name = table->verticalHeaderItem(row)->text().toStdString();
    json cfgs = model_->doc().value("configurations", json::object());
    cfgs.erase(name);
    std::vector<json> ops{{{"op", "meta"}, {"key", "configurations"}, {"value", cfgs.empty() ? json() : cfgs}}};
    if (model_->doc().value("configuration", "") == name) ops.insert(ops.begin(), json{{"op", "meta"}, {"key", "configuration"}, {"value", nullptr}});
    edit(ops, "Delete configuration " + QString::fromStdString(name));
  });
  d->show();
}

void MainWindow::massProperties(bool showDialog) {
  const BuildPtr b = model_->last();
  if (!b || (!b->body && b->parts.empty())) { noteStatus("Mass properties: build a solid first"); return; }
  // Each part's material, else the document's.
  const json& doc = model_->doc();
  const std::string docMaterial = doc.value("material", "");
  std::map<std::string, std::string> partMaterial;
  for (const auto& p : doc.value("parts", json::array())) partMaterial[p.value("id", "")] = p.value("material", "");
  model_->onKernel<json>([docMaterial, partMaterial](cad::Kernel& k, BuildPtr r) -> json {
    json rows = json::array();
    if (!r) return rows;
    auto row = [&](const std::string& id, const std::string& name, const cad::Shape& s, std::string material) {
      if (!s) return;
      if (material.empty()) material = docMaterial;
      const cad::MassProps m = k.massProps(s);
      const double rho = cad::densityOf(material) / 1000;  // g/mm³
      rows.push_back({{"id", id}, {"name", name}, {"material", material}, {"density", rho * 1000}, {"volume", m.volume}, {"area", m.area},
                      {"mass", rho * m.volume}, {"cog", {m.centroid.x, m.centroid.y, m.centroid.z}},
                      {"inertia", {m.inertia[0] * rho, m.inertia[1] * rho, m.inertia[2] * rho, m.inertia[3] * rho, m.inertia[4] * rho, m.inertia[5] * rho}},
                      {"principal", {m.principal[0] * rho, m.principal[1] * rho, m.principal[2] * rho}}});
    };
    try {
      bool any = false;
      for (const auto& p : r->parts)
        if (!p.skeleton && p.shape) { row(p.id, p.name, p.shape, partMaterial.count(p.id) ? partMaterial.at(p.id) : ""); any = true; }
      if (!any) row("", "Body", r->body, "");
    } catch (const std::exception&) {
    }
    return rows;
  }).then(this, [this, showDialog](const json& rows) {
    // The total: mass-weighted center of gravity (or volume-weighted while there is no material).
    double mass = 0, vol = 0, area = 0;
    std::array<double, 3> cog{0, 0, 0};
    bool haveMass = !rows.empty();
    for (const auto& r : rows) haveMass = haveMass && r.value("mass", 0.0) > 0;
    for (const auto& r : rows) {
      const double w = haveMass ? r.value("mass", 0.0) : r.value("volume", 0.0);
      mass += r.value("mass", 0.0);
      vol += r.value("volume", 0.0);
      area += r.value("area", 0.0);
      for (int i = 0; i < 3; ++i) cog[i] += w * r["cog"][i].get<double>();
    }
    const double wsum = haveMass ? mass : vol;
    if (wsum > 0) for (double& c : cog) c /= wsum;
    lastMass_ = {{"rows", rows}, {"mass", mass}, {"volume", vol}, {"area", area}, {"cog", {cog[0], cog[1], cog[2]}}, {"hasMaterial", haveMass}};
    auto n = [](double v, int d = 2) { return QString::number(std::abs(v) < 5e-7 ? 0.0 : v, 'f', d); };
    noteStatus(haveMass ? QString("Mass %1 g · volume %2 mm³").arg(n(mass), n(vol)) : QString("Volume %1 mm³ · set a material for the mass").arg(n(vol)));
    if (!showDialog) return;
    auto* d = new QDialog(this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle("Mass Properties");
    d->resize(680, 420);
    auto* lay = new QVBoxLayout(d);
    auto* top = new QHBoxLayout;
    top->addWidget(new QLabel("Material:", d));
    auto* mat = new QComboBox(d);
    mat->addItem("(none)");
    for (const auto& m : cad::materials()) mat->addItem(QString("%1  (%2 g/cm³)").arg(m.name).arg(m.density), QString(m.name));
    const QString cur = QString::fromStdString(model_->doc().value("material", ""));
    for (int i = 1; i < mat->count(); ++i) if (mat->itemData(i).toString() == cur) mat->setCurrentIndex(i);
    top->addWidget(mat, 1);
    lay->addLayout(top);
    connect(mat, &QComboBox::activated, d, [this, d, mat](int i) {
      const json v = i <= 0 ? json() : json(mat->itemData(i).toString().toStdString());
      edit({{{"op", "meta"}, {"key", "material"}, {"value", v}}}, "Material " + (i <= 0 ? QString("none") : mat->itemData(i).toString()));
      d->close();
      QTimer::singleShot(300, this, [this] { massProperties(true); });  // after the rebuild
    });
    auto* summary = new QLabel(d);
    summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QString s = haveMass ? QString("<b>Mass</b> %1 g<br>").arg(n(mass)) : QString("<b>Mass</b>: choose a material<br>");
    s += QString("<b>Volume</b> %1 mm³ &nbsp; <b>Surface area</b> %2 mm²<br>").arg(n(vol), n(area));
    s += QString("<b>Center of %1</b> X %2 &nbsp; Y %3 &nbsp; Z %4 mm").arg(haveMass ? "gravity" : "volume", n(cog[0]), n(cog[1]), n(cog[2]));
    if (rows.size() == 1 && haveMass) {
      const auto& I = rows[0]["inertia"];
      const auto& P = rows[0]["principal"];
      s += QString("<br><b>Moments of inertia</b> at the center of gravity (g·mm²):<br>Ixx %1 &nbsp; Iyy %2 &nbsp; Izz %3<br>Ixy %4 &nbsp; Ixz %5 &nbsp; Iyz %6<br><b>Principal</b> %7 &nbsp; %8 &nbsp; %9")
               .arg(n(I[0].get<double>(), 1), n(I[1].get<double>(), 1), n(I[2].get<double>(), 1), n(I[3].get<double>(), 1), n(I[4].get<double>(), 1), n(I[5].get<double>(), 1))
               .arg(n(P[0].get<double>(), 1), n(P[1].get<double>(), 1), n(P[2].get<double>(), 1));
    }
    summary->setText(s);
    lay->addWidget(summary);
    if (rows.size() > 1) {
      auto* list = new QTreeWidget(d);
      list->setHeaderLabels({"Part", "Material", "Mass (g)", "Volume (mm³)", "Center of gravity (mm)"});
      list->setRootIsDecorated(false);
      for (const auto& r : rows) {
        auto* it = new QTreeWidgetItem(list);
        it->setText(0, QString::fromStdString(r.value("name", "")));
        it->setText(1, QString::fromStdString(r.value("material", "")));
        it->setText(2, r.value("mass", 0.0) > 0 ? n(r["mass"].get<double>()) : "-");
        it->setText(3, n(r.value("volume", 0.0)));
        it->setText(4, QString("%1, %2, %3").arg(n(r["cog"][0].get<double>()), n(r["cog"][1].get<double>()), n(r["cog"][2].get<double>())));
      }
      for (int c = 0; c < 5; ++c) list->resizeColumnToContents(c);
      lay->addWidget(list, 1);
      lay->addWidget(new QLabel("A part's own \"material\" wins over the document's.", d));
    } else {
      lay->addStretch(1);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, d);
    connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
    lay->addWidget(buttons);
    d->show();
  });
}

void MainWindow::checkInterference(bool showDialog) {
  const BuildPtr b = model_->last();
  if (!b || b->parts.size() < 2) { noteStatus("Interference detection needs an assembly: two or more parts"); return; }
  noteStatus("Checking interference…");
  model_->onKernel<json>([](cad::Kernel& k, BuildPtr r) -> json {
    json out = json::array();
    if (!r) return out;
    cad::RebuildResult view;
    view.parts = r->parts;
    std::map<std::pair<std::string, std::string>, double> overlap;
    for (const auto& o : cad::partOverlaps(k, view)) overlap[{o.a, o.b}] = o.volume;
    for (size_t i = 0; i < r->parts.size(); ++i)
      for (size_t j = i + 1; j < r->parts.size(); ++j) {
        const auto& a = r->parts[i];
        const auto& c = r->parts[j];
        if (!a.shape || !c.shape || a.skeleton || c.skeleton) continue;
        json row = {{"a", a.id}, {"b", c.id}, {"aName", a.name}, {"bName", c.name}};
        const auto it = overlap.find({a.id, c.id});
        row["overlap"] = it == overlap.end() ? 0.0 : it->second;
        try { row["clearance"] = it == overlap.end() ? k.minDistance(a.shape, c.shape) : 0.0; } catch (const std::exception&) { row["clearance"] = json(); }
        out.push_back(row);
      }
    return out;
  }).then(this, [this, showDialog](const json& rows) {
    lastInterference_ = rows;
    int clashes = 0;
    for (const auto& r : rows) clashes += r.value("overlap", 0.0) > 0;
    noteStatus(clashes ? QString("Interference: %1 pair(s) of parts overlap").arg(clashes) : "No interference: no parts overlap");
    if (!showDialog) return;
    auto* d = new QDialog(this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle("Interference Detection");
    d->resize(560, 300);
    auto* lay = new QVBoxLayout(d);
    lay->addWidget(new QLabel(clashes ? QString("%1 interference(s). Red rows overlap; the rest show their clearance.").arg(clashes)
                                      : "No interferences. Clearance between each two parts:", d));
    auto* list = new QTreeWidget(d);
    list->setHeaderLabels({"Part", "Part", "Overlap (mm³)", "Clearance (mm)"});
    list->setRootIsDecorated(false);
    for (const auto& r : rows) {
      auto* it = new QTreeWidgetItem(list);
      it->setText(0, QString::fromStdString(r.value("aName", "")));
      it->setText(1, QString::fromStdString(r.value("bName", "")));
      const double o = r.value("overlap", 0.0);
      it->setText(2, o > 0 ? QString::number(o, 'f', 3) : "-");
      it->setText(3, r["clearance"].is_number() ? QString::number(r["clearance"].get<double>(), 'f', 3) : "-");
      if (o > 0) for (int c = 0; c < 4; ++c) it->setForeground(c, theme::t().danger);
    }
    for (int c = 0; c < 4; ++c) list->resizeColumnToContents(c);
    lay->addWidget(list, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, d);
    connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
    lay->addWidget(buttons);
    d->show();
  });
}

void MainWindow::thicknessAnalysis(double minT) {
  if (viewer_->faceColorCount() && lastAnalysis_.value("kind", "") == "thickness") {
    viewer_->setFaceColors({});
    lastAnalysis_ = json();
    showLegend({});
    noteStatus("Thickness analysis off");
    return;
  }
  lastAnalysis_ = json();
  model_->onKernel<std::vector<double>>([](cad::Kernel& k, BuildPtr r) {
    return r && r->body ? k.faceThickness(r->body) : std::vector<double>();
  }).then(this, [this, minT](const std::vector<double>& t) {
    QHash<int, QColor> colors;
    int thin = 0, close = 0, ok = 0;
    double least = 1e300;
    for (size_t i = 0; i < t.size(); ++i) {
      if (t[i] < 0) continue;
      least = std::min(least, t[i]);
      if (t[i] < minT) { colors[int(i)] = QColor(225, 70, 60); ++thin; }
      else if (t[i] < 2 * minT) { colors[int(i)] = QColor(245, 205, 60); ++close; }
      else { colors[int(i)] = QColor(80, 180, 105); ++ok; }
    }
    viewer_->setFaceColors(colors);
    showLegend({{QColor(225, 70, 60), QString("under %1 mm (%2 faces)").arg(minT).arg(thin)},
                {QColor(245, 205, 60), QString("%1 to %2 mm (%3)").arg(minT).arg(2 * minT).arg(close)},
                {QColor(80, 180, 105), QString("%1 mm or more (%2)").arg(2 * minT).arg(ok)}});
    lastAnalysis_ = {{"kind", "thickness"}, {"thin", thin}, {"near", close}, {"ok", ok}, {"min", least < 1e300 ? least : 0}};
    noteStatus(QString("Thickness analysis: %1 faces under %2 mm (red), %3 under %4 mm (yellow), %5 thicker; thinnest %6 mm. Click again to turn off")
                   .arg(thin).arg(minT).arg(close).arg(2 * minT).arg(ok).arg(least < 1e300 ? least : 0, 0, 'f', 2));
  });
}

void MainWindow::undercutAnalysis(cad::Vec3 given) {
  if (viewer_->faceColorCount() && lastAnalysis_.value("kind", "") == "undercut") {
    viewer_->setFaceColors({});
    lastAnalysis_ = json();
    showLegend({});
    noteStatus("Undercut analysis off");
    return;
  }
  lastAnalysis_ = json();
  int face = -1;
  for (const Pick& p : viewer_->picks())
    if (p.kind == "face" && p.index >= 0) { face = p.index; break; }
  model_->onKernel<std::pair<cad::Vec3, std::vector<int>>>([face, given](cad::Kernel& k, BuildPtr r) {
    cad::Vec3 pull{0, 0, 1};
    if (!r || !r->body) return std::make_pair(pull, std::vector<int>());
    const auto& all = k.faces(r->body);
    if (dot(given, given) > 0) pull = given;
    else if (face >= 0 && face < int(all.size()) && all[size_t(face)].kind == cad::SurfaceKind::Plane) pull = all[size_t(face)].normal;
    return std::make_pair(pull, k.undercutFaces(r->body, pull));
  }).then(this, [this](const std::pair<cad::Vec3, std::vector<int>>& got) {
    QHash<int, QColor> colors;
    int trapped = 0;
    for (size_t i = 0; i < got.second.size(); ++i)
      if (got.second[i]) { colors[int(i)] = QColor(225, 70, 60); ++trapped; }
    viewer_->setFaceColors(colors);
    showLegend({{QColor(225, 70, 60), QString("trapped: %1 faces").arg(trapped)},
                {QColor(160, 160, 165), QString("pulls out along (%1, %2, %3)").arg(got.first.x).arg(got.first.y).arg(got.first.z)}});
    lastAnalysis_ = {{"kind", "undercut"}, {"trapped", trapped}, {"pull", {got.first.x, got.first.y, got.first.z}}};
    noteStatus(QString("Undercut analysis (pull %1, %2, %3): %4 faces trapped (red)%5")
                   .arg(got.first.x).arg(got.first.y).arg(got.first.z).arg(trapped).arg(trapped ? "" : ": none, the part pulls out cleanly"));
  });
}

void MainWindow::showLegend(const QList<QPair<QColor, QString>>& rows) {
  if (!legend_) {
    legend_ = new QLabel(viewer_);
    legend_->setAttribute(Qt::WA_TransparentForMouseEvents);
    legend_->setStyleSheet("background: rgba(255,255,255,220); border: 1px solid #ccc; border-radius: 4px; padding: 6px; color: #222;");
  }
  if (rows.isEmpty()) { legend_->hide(); return; }
  QString html;
  for (const auto& r : rows)
    html += QString("<div><span style='color:%1; font-size:14px'>&#9632;</span> %2</div>").arg(r.first.name(), r.second.toHtmlEscaped());
  legend_->setText(html);
  legend_->adjustSize();
  legend_->move(12, 12);
  legend_->show();
  legend_->raise();
}

void MainWindow::setTexture(const QString& part, const QString& name) {
  json a = model_->doc().value("appearance", json::object());
  if (!a.is_object()) a = json::object();
  if (!a.contains("textures") || !a["textures"].is_object()) a["textures"] = json::object();
  const std::string key = part.toStdString();  // "" = the whole model (a single part)
  if (name.isEmpty()) a["textures"].erase(key);
  else a["textures"][key] = name.toStdString();
  const QString err = edit({{{"op", "meta"}, {"key", "appearance"}, {"value", a}}}, "Texture " + (name.isEmpty() ? QString("off") : name));
  if (!err.isEmpty()) noteStatus(err);
  applyTextures();
}

void MainWindow::applyTextures() {
  QHash<QString, QString> t;
  const json a = model_->doc().value("appearance", json::object());
  const bool parts = model_->doc().contains("parts") && model_->doc()["parts"].is_array() && !model_->doc()["parts"].empty();
  if (a.is_object() && a.contains("textures") && a["textures"].is_object())
    for (auto it = a["textures"].begin(); it != a["textures"].end(); ++it)
      if (it.value().is_string()) {
        const QString key = QString::fromStdString(it.key());
        if (key.isEmpty() && parts)  // the whole model: every part
          for (const auto& p : model_->doc()["parts"]) t[QString::fromStdString(p.value("id", ""))] = QString::fromStdString(it.value().get<std::string>());
        else t[key] = QString::fromStdString(it.value().get<std::string>());
      }
  viewer_->setTextures(t);
}

void MainWindow::toggleDraw3d() {
  if (drawing3d_) {  // finish: the points become a 3D sketch
    drawing3d_ = false;
    viewer_->setPointPickMode(false);
    if (draw3d_.size() < 2) { draw3d_.clear(); noteStatus("3D sketch: needs two or more points; nothing made"); return; }
    json pts = json::array();
    for (const P3& p : draw3d_) pts.push_back({p[0], p[1], p[2]});
    draw3d_.clear();
    QSet<QString> ids;
    for (const auto& g : model_->doc().value("features", json::array())) ids.insert(QString::fromStdString(g.value("id", "")));
    int n = 1;
    while (ids.contains(QString("sketch3d%1").arg(n))) ++n;
    json f = {{"id", QString("sketch3d%1").arg(n).toStdString()}, {"type", "sketch3d"}, {"name", QString("3DSketch%1").arg(n).toStdString()}, {"points", pts}};
    const std::string part = targetPart({});
    if (!part.empty()) f["part"] = part;
    const json features = model_->doc().value("features", json::array());
    json op = {{"op", "insert"}, {"feature", f}};
    if (!features.empty()) op["after"] = features.back().value("id", "");
    const QString err = edit({op}, "3D sketch");
    noteStatus(err.isEmpty() ? QString("3D sketch made from %1 points (use it as a sweep path)").arg(pts.size()) : err);
    return;
  }
  drawing3d_ = true;
  draw3d_.clear();
  viewer_->setPointPickMode(true);
  noteStatus("3D sketch: click points on the model (or in space, on the view plane through the last point); click 3D Sketch again to finish");
}

void MainWindow::addDraw3dPoint(const P3& p) {
  if (!drawing3d_) return;
  draw3d_.push_back(p);
  viewer_->setPolylinePreview(draw3d_);
  noteStatus(QString("3D sketch: point %1 at (%2, %3, %4); click 3D Sketch again to finish").arg(draw3d_.size()).arg(p[0]).arg(p[1]).arg(p[2]));
}

QString MainWindow::selectedPart() const {
  const BuildPtr b = model_->last();
  if (!b) return {};
  for (const Pick& p : viewer_->picks()) {
    if (p.kind == "body" && !p.feature.isEmpty()) return p.feature;
    if (p.kind == "face" && p.index >= 0)
      for (const auto& pr : b->parts)
        if (p.index >= pr.faceStart && p.index < pr.faceStart + pr.faceCount) return QString::fromStdString(pr.id);
  }
  for (const QString& id : tree_->selectedIds()) {
    for (const auto& pr : b->parts)
      if (pr.id == id.toStdString()) return id;
    for (const auto& f : model_->doc().value("features", json::array()))
      if (f.value("id", "") == id.toStdString() && f.contains("part")) return QString::fromStdString(f["part"].get<std::string>());
  }
  return {};
}

// Dragging a part (SolidWorks): it moves only as its mates allow, and parts mated to it follow.
// Shown, not saved: the next rebuild puts everything back where the file says.
// Lights up these parts in the view with everything in them (a sub-assembly's parts, down
// through its own sub-assemblies), by their faces, so copies light up too.
// Isolate in the tree too: only the isolated parts' rows, and a button to bring the rest back.
void MainWindow::showIsolation(const QStringList& parts) {
  isolationParts_ = parts;
  if (tree_) tree_->setIsolated(parts);
  if (exitIsolate_) {
    exitIsolate_->setVisible(!parts.isEmpty());
    exitIsolate_->setText(parts.isEmpty() ? "Exit isolation" : QString("Exit isolation (%1 part%2 shown)").arg(parts.size()).arg(parts.size() == 1 ? "" : "s"));
  }
}

void MainWindow::highlightParts(const QStringList& parts) {
  QSet<QString> all(parts.begin(), parts.end());
  const json docParts = model_->doc().value("parts", json::array());
  for (bool grew = true; grew;) {
    grew = false;
    for (const auto& p : docParts) {
      const QString id = QString::fromStdString(p.value("id", "")), in = QString::fromStdString(p.value("in", ""));
      if (!in.isEmpty() && all.contains(in) && !all.contains(id)) { all.insert(id); grew = true; }
    }
  }
  QList<int> faces;
  if (const BuildPtr b = model_->last())
    for (const auto& pr : b->parts)
      if (all.contains(QString::fromStdString(pr.id)))
        for (int i = pr.faceStart; i < pr.faceStart + pr.faceCount; ++i) faces << i;
  viewer_->highlightFaces(faces);
}

static gp_Ax3 dragAxes(const cad::Frame& fr) {
  return gp_Ax3(gp_Pnt(fr.origin.x, fr.origin.y, fr.origin.z), gp_Dir(fr.normal.x, fr.normal.y, fr.normal.z), gp_Dir(fr.xdir.x, fr.xdir.y, fr.xdir.z));
}

void MainWindow::partDragged(const QString& part, const P3& grab, const P3& rayPoint, const P3& rayDir, bool finished) {
  if (dynamic_) return;  // the replay panel accepts temporary loads, never permanent assembly edits
  if (physics_ && dragPlate(part, grab, rayPoint, rayDir, finished)) return;
  const BuildPtr b = model_->last();
  if (!b || b->version != model_->version() || b->parts.size() < 2 || part.isEmpty()) return;
  if (!dragDoc_ || dragDocVersion_ != b->version) {
    try {
      dragDoc_ = std::make_shared<cad::Document>(cad::parseDocument(model_->doc().dump()));
      dragDocVersion_ = b->version;
    } catch (const std::exception&) {
      return;
    }
  }
  cad::DragRequest q;
  q.part = part.toStdString();
  if (!dragActive_) {
    dragGrab0_ = gp_Pnt(grab[0], grab[1], grab[2]);
    for (const auto& pr : b->parts)
      if (pr.id == q.part) dragPress_ = dragFrames_.value(part, pr.frame);
  }
  dragActive_ = !finished;
  q.rayPoint = {rayPoint[0], rayPoint[1], rayPoint[2]};
  q.rayDir = cad::normalized(cad::Vec3{rayDir[0], rayDir[1], rayDir[2]});
  dragPending_ = std::move(q);
  if (!dragBusy_) runPartDrag();
}

void MainWindow::runPartDrag() {
  if (!dragPending_) return;
  cad::DragRequest q = std::move(*dragPending_);
  dragPending_.reset();
  // Mouse moves coalesce while the kernel works. Only now do we know the pose
  // the next solve starts from, including where it carried the grabbed point.
  for (auto it = dragFrames_.cbegin(); it != dragFrames_.cend(); ++it) q.start[it.key().toStdString()] = it.value();
  gp_Pnt g = dragGrab0_;
  try {
    gp_Trsf t;
    t.SetDisplacement(dragAxes(dragPress_), dragAxes(dragFrames_.value(QString::fromStdString(q.part), dragPress_)));
    g.Transform(t);
  } catch (const Standard_Failure&) {
  }
  q.grab = {g.X(), g.Y(), g.Z()};
  if (physics_) setPhysicsDrag(q);
  dragBusy_ = true;
  const std::shared_ptr<cad::Document> doc = dragDoc_;
  model_->onKernel<cad::DragResult>([doc, q](cad::Kernel& k, BuildPtr b) -> cad::DragResult {
    if (!b) return {};
    cad::RebuildResult r;
    r.parts = b->parts;
    r.parameters = b->params;
    r.partParameters = b->partParams;
    r.faceOwner = b->faceOwner;
    try {
      cad::Engine e(k);
      return e.dragParts(*doc, r, q);
    } catch (const std::exception& ex) {
      cad::DragResult bad;
      bad.why = ex.what();
      return bad;
    }
  }).then(this, [this, part = q.part, doc](const cad::DragResult& got) {
    if (doc != dragDoc_ && physicsMoving()) return;
    dragBusy_ = false;
    const BuildPtr b = model_->last();
    if (!b || doc != dragDoc_ || dragDocVersion_ != model_->version()) {
      if (dragPending_ && dragDocVersion_ == model_->version()) runPartDrag();
      return;
    }
    if (!got.frames.empty() && physics_) {
      advancePhysics(got.frames);
      return;
    }
    if (!got.frames.empty()) showDragFrames(got.frames, true);
    // Why it does not move, said once.
    QString name = QString::fromStdString(part);
    QString motion;
    for (const auto& pr : b->parts)
      if (pr.id == part) { name = QString::fromStdString(pr.name.empty() ? pr.id : pr.name); motion = QString::fromStdString(pr.motion); }
    QString note;
    if (!got.why.empty()) note = QString::fromStdString(got.why);
    else if (motion == "fully defined") note = name + " is fully defined by its mates";
    else note = "Dragging " + name + (motion.isEmpty() ? QString(": free") : ": " + motion) + ". Shown only: a rebuild puts it back";
    if (note != dragNote_) { dragNote_ = note; noteStatus(note); }
    if (dragPending_) runPartDrag();
  });
}

void MainWindow::showDragFrames(const std::map<std::string, cad::Frame>& frames, bool remember) {
  auto b = model_->last();
  if (!b) return;
  QHash<QString, gp_Trsf> transforms;
  for (const auto& pr : b->parts) {
    auto it = frames.find(pr.id);
    if (it == frames.end()) continue;
    const QString pid = QString::fromStdString(pr.id);
    try {
      gp_Trsf t;
      t.SetDisplacement(dragAxes(pr.frame), dragAxes(it->second));
      transforms[pid] = t;
      if (remember) dragFrames_[pid] = it->second;
    } catch (const Standard_Failure&) {
    }
  }
  viewer_->setPartMotions(transforms);
  viewer_->clearPartMotion(true);  // a rebuild can also interrupt an unfinished drag
}

void MainWindow::toggleTriad(const QString& part) {
  if (!viewer_->triadPart().isEmpty() && (part.isEmpty() || part == viewer_->triadPart())) {
    viewer_->clearTriad();
    noteStatus("Move with Triad off");
    return;
  }
  const BuildPtr b = model_->last();
  if (b && b->parts.empty() && b->body) {  // a single-part model: the triad moves the whole body (Move Body)
    const cad::Vec3 c = (b->bbox[0] + b->bbox[1]) * 0.5, span = b->bbox[1] - b->bbox[0];
    viewer_->setTriad("#body", {c.x, c.y, c.z}, std::max(5.0, 0.4 * std::max({span.x, span.y, span.z})));
    noteStatus("Drag an arrow tip to move the body along it; Ctrl + drag to turn it (a Move Body feature). Click Move with Triad again to finish");
    return;
  }
  const cad::PartResult* pr = nullptr;
  if (b)
    for (const auto& q : b->parts)
      if (q.id == part.toStdString() && q.shape) pr = &q;
  if (!pr) { noteStatus("Move with Triad: select a part of an assembly first (click one of its faces)"); return; }
  const cad::Vec3 c = (pr->bounds[0] + pr->bounds[1]) * 0.5, span = pr->bounds[1] - pr->bounds[0];
  viewer_->setTriad(part, {c.x, c.y, c.z}, std::max(5.0, 0.4 * std::max({span.x, span.y, span.z})));
  noteStatus("Drag an arrow tip to move " + part + " along it; Ctrl + drag to turn it. Click Move with Triad again to finish");
}

// The part's placement moved by the drag: "at" for a move; for a turn about the triad's center, the
// new rotation is the turn after the old one (one axis-angle) and "at" turns about the center too.
void MainWindow::moveWithTriad(const QString& part, int axis, double amount, bool rotate) {
  if (std::abs(amount) < 1e-9) return;
  if (part == "#body") {  // a single body: the last feature becomes / stays a Move Body holding the total
    const BuildPtr b = model_->last();
    if (!b) return;
    const cad::Vec3 center = (b->bbox[0] + b->bbox[1]) * 0.5;
    const json features = model_->doc().value("features", json::array());
    json last = features.empty() ? json() : features.back();
    const bool reuse = last.is_object() && last.value("type", "") == "move_body";
    gp_Trsf old;
    if (reuse) {
      try {
        const auto& params = b->paramsOf(last.value("id", ""));
        if (last.contains("rotate") && last["rotate"].is_object()) {
          const json& r = last["rotate"];
          const json ax = r.value("axis", json::array({0, 0, 1})), pt = r.value("point", json::array({0, 0, 0}));
          gp_Trsf rt;
          rt.SetRotation(gp_Ax1(gp_Pnt(cad::evalValue(pt[0], params, "point"), cad::evalValue(pt[1], params, "point"), cad::evalValue(pt[2], params, "point")),
                                gp_Dir(cad::evalValue(ax[0], params, "axis"), cad::evalValue(ax[1], params, "axis"), cad::evalValue(ax[2], params, "axis"))),
                         cad::evalValue(r.value("angle", json(0)), params, "angle") * M_PI / 180);
          old = rt;
        }
        if (last.contains("translate") && last["translate"].is_array()) {
          const json& t = last["translate"];
          gp_Trsf tt;
          tt.SetTranslation(gp_Vec(cad::evalValue(t[0], params, "translate"), cad::evalValue(t[1], params, "translate"), cad::evalValue(t[2], params, "translate")));
          old = tt * old;
        }
      } catch (const std::exception&) {
      }
    }
    // The body shown now already has `old` applied: its center is where the turn happens.
    const gp_Dir d(axis == 0, axis == 1, axis == 2);
    gp_Trsf step;
    if (rotate) step.SetRotation(gp_Ax1(gp_Pnt(center.x, center.y, center.z), d), amount * M_PI / 180);
    else step.SetTranslation(gp_Vec(d) * amount);
    const gp_Trsf total = step * old;
    const gp_Quaternion q = total.GetRotation();
    gp_Vec ax;
    double angle = 0;
    q.GetVectorAndAngle(ax, angle);
    const gp_XYZ t = total.TranslationPart();
    auto r4 = [](double v) { return std::round(v * 1e4) / 1e4; };
    json f = reuse ? last : json{{"type", "move_body"}};
    f.erase("rotate");
    if (std::abs(angle) > 1e-9)
      f["rotate"] = {{"axis", json::array({r4(ax.X()), r4(ax.Y()), r4(ax.Z())})}, {"angle", r4(angle * 180 / M_PI)}, {"point", json::array({0, 0, 0})}};
    f["translate"] = json::array({r4(t.X()), r4(t.Y()), r4(t.Z())});
    QString err;
    if (reuse) err = edit({{{"op", "set"}, {"id", f.value("id", "")}, {"path", "rotate"}, {"value", f.value("rotate", json())}},
                           {{"op", "set"}, {"id", f.value("id", "")}, {"path", "translate"}, {"value", f["translate"]}}}, "Move Body");
    else {
      QSet<QString> ids;
      for (const auto& g : features) ids.insert(QString::fromStdString(g.value("id", "")));
      int n = 1;
      while (ids.contains(QString("move_body%1").arg(n))) ++n;
      f["id"] = QString("move_body%1").arg(n).toStdString();
      f["name"] = QString("Body-Move%1").arg(n).toStdString();
      json op = {{"op", "insert"}, {"feature", f}};
      if (!features.empty()) op["after"] = features.back().value("id", "");
      err = edit({op}, "Move Body");
    }
    if (!err.isEmpty()) { noteStatus(err); return; }
    if (!rotate) {
      cad::Vec3 c = center;
      (axis == 0 ? c.x : axis == 1 ? c.y : c.z) += amount;
      const cad::Vec3 span = b->bbox[1] - b->bbox[0];
      viewer_->setTriad("#body", {c.x, c.y, c.z}, std::max(5.0, 0.4 * std::max({span.x, span.y, span.z})));
    }
    noteStatus(QString(rotate ? "Turned the body %1° about %2" : "Moved the body %1 mm along %2").arg(amount).arg(QString("XYZ")[axis]));
    return;
  }
  json parts = model_->doc().value("parts", json::array());
  const BuildPtr b = model_->last();
  cad::Vec3 center{};
  if (b)
    for (const auto& q : b->parts)
      if (q.id == part.toStdString()) center = (q.bounds[0] + q.bounds[1]) * 0.5;
  const gp_Dir d(axis == 0, axis == 1, axis == 2);
  for (auto& p : parts) {
    if (p.value("id", "") != part.toStdString()) continue;
    // "at" may hold expressions ("h + lift"): a move keeps them ("(h + lift) + 5"); a turn needs
    // their values.
    json atJson = p.contains("at") && p["at"].is_array() && p["at"].size() == 3 ? p["at"] : json::array({0, 0, 0});
    gp_XYZ at(0, 0, 0);
    try {
      std::map<std::string, double> params = b ? b->params : std::map<std::string, double>();
      if (b && b->partParams.count(part.toStdString())) params = b->partParams.at(part.toStdString());
      at = gp_XYZ(cad::evalValue(atJson[0], params, "at"), cad::evalValue(atJson[1], params, "at"), cad::evalValue(atJson[2], params, "at"));
    } catch (const std::exception&) {
    }
    if (!rotate) {
      json& c = atJson[size_t(axis)];
      if (c.is_number()) c = std::round((c.get<double>() + amount) * 1e4) / 1e4;
      else c = "(" + c.get<std::string>() + ") " + (amount < 0 ? "- " : "+ ") + QString::number(std::abs(amount)).toStdString();
      p["at"] = atJson;
      continue;
    } else {
      gp_Quaternion old;
      if (p.contains("rotate") && p["rotate"].is_object()) {
        const json& r = p["rotate"];
        gp_Vec ax(0, 0, 1);
        if (r.value("axis", json("z")) == "x") ax = gp_Vec(1, 0, 0);
        else if (r.value("axis", json("z")) == "y") ax = gp_Vec(0, 1, 0);
        else if (r.contains("axis") && r["axis"].is_array() && r["axis"].size() == 3 && r["axis"][0].is_number())
          ax = gp_Vec(r["axis"][0].get<double>(), r["axis"][1].get<double>(), r["axis"][2].get<double>());
        if (r.value("angle", json(0)).is_number() && ax.Magnitude() > 1e-12) old.SetVectorAndAngle(ax, r["angle"].get<double>() * M_PI / 180);
      }
      gp_Quaternion turn(gp_Vec(d), amount * M_PI / 180);
      gp_Quaternion total = turn * old;
      gp_Vec ax;
      double angle = 0;
      total.GetVectorAndAngle(ax, angle);
      auto r3 = [](double v) { return std::round(v * 1e6) / 1e6; };
      if (std::abs(angle) < 1e-9) p.erase("rotate");
      else p["rotate"] = {{"axis", json::array({r3(ax.X()), r3(ax.Y()), r3(ax.Z())})}, {"angle", r3(angle * 180 / M_PI)}};
      const gp_XYZ c(center.x, center.y, center.z);
      gp_Trsf t;
      t.SetRotation(gp_Ax1(gp_Pnt(c), d), amount * M_PI / 180);
      gp_XYZ rel = at - c;
      t.Transforms(rel);
      at = rel + c;
    }
    auto r4 = [](double v) { return std::round(v * 1e4) / 1e4; };
    p["at"] = json::array({r4(at.X()), r4(at.Y()), r4(at.Z())});
  }
  const QString err = edit({{{"op", "parts"}, {"value", parts}}}, (rotate ? "Turn " : "Move ") + part);
  if (!err.isEmpty()) { noteStatus(err); return; }
  if (!rotate && viewer_->triadPart() == part) {  // the triad follows the part
    cad::Vec3 c = center, span{};
    (axis == 0 ? c.x : axis == 1 ? c.y : c.z) += amount;
    for (const auto& q : b->parts)
      if (q.id == part.toStdString()) span = q.bounds[1] - q.bounds[0];
    viewer_->setTriad(part, {c.x, c.y, c.z}, std::max(5.0, 0.4 * std::max({span.x, span.y, span.z})));
  }
  noteStatus(QString(rotate ? "Turned %1 %2° about %3" : "Moved %1 %2 mm along %3").arg(part).arg(amount).arg(QString("XYZ")[axis]) +
             (model_->doc().value("parts", json::array()).dump().find("\"mates\"") != std::string::npos ? " (its mates still hold it where they say)" : ""));
}

// Motion Study (a rotary motor): the part turns about the axis of its biggest round face (else its
// own z axis through its middle) in 10 degree steps; the turn stops at the first step where it hits
// another part.
void MainWindow::runMotion(const QString& part, bool animate) {
  const BuildPtr b = model_->last();
  if (!b || b->parts.size() < 2 || part.isEmpty()) { noteStatus("Motion Study: select a part of an assembly first (click one of its faces)"); return; }
  if (motionTimer_) { motionTimer_->stop(); motionTimer_->deleteLater(); motionTimer_ = nullptr; viewer_->clearPartMotion(); }
  lastMotion_ = json();
  const std::string id = part.toStdString();
  const int forced = motionAxis_;
  model_->onKernel<json>([id, forced](cad::Kernel& k, BuildPtr r) -> json {
    const cad::PartResult* me = nullptr;
    for (const auto& q : r->parts)
      if (q.id == id && q.shape) me = &q;
    if (!me) return {{"error", "no solid"}};
    cad::Vec3 center = (me->bounds[0] + me->bounds[1]) * 0.5, axis{0, 0, 1};
    double best = 0;
    const auto& faces = k.faces(r->body);
    for (int i = me->faceStart; i < me->faceStart + me->faceCount && i < int(faces.size()); ++i)
      if (faces[size_t(i)].kind == cad::SurfaceKind::Cylinder && faces[size_t(i)].area > best) {
        best = faces[size_t(i)].area;
        center = faces[size_t(i)].center;
        axis = cad::normalized(faces[size_t(i)].axis);
      }
    if (forced >= 0) {  // the axis the user picked, through the part's middle
      center = (me->bounds[0] + me->bounds[1]) * 0.5;
      axis = {double(forced == 0), double(forced == 1), double(forced == 2)};
    }
    // Touching parts at the start (mated) do not count: only a new overlap is a collision.
    std::vector<std::pair<std::string, double>> others;
    for (const auto& q : r->parts)
      if (q.id != id && q.shape && !q.skeleton) others.push_back({q.id, k.minDistance(me->shape, q.shape)});
    int frames = 0;
    json hit;
    for (int step = 1; step <= 36; ++step) {
      const cad::Shape turned = k.rotate(me->shape, center, axis, step * 10.0);
      for (const auto& o : others) {
        const cad::PartResult* q = nullptr;
        for (const auto& c : r->parts)
          if (c.id == o.first) q = &c;
        if (o.second > 1e-6 && k.minDistance(turned, q->shape) < 1e-6) hit = {{"part", o.first}, {"angle", step * 10}};
      }
      if (!hit.is_null()) break;
      frames = step;
    }
    return {{"part", id}, {"frames", frames}, {"collision", hit}, {"center", {center.x, center.y, center.z}}, {"axis", {axis.x, axis.y, axis.z}}};
  }).then(this, [this, part, animate](const json& got) {
    lastMotion_ = got;
    if (got.contains("error")) { noteStatus("Motion Study: " + QString::fromStdString(got["error"].get<std::string>())); return; }
    const int frames = got["frames"].get<int>();
    const json& c = got["center"];
    const json& a = got["axis"];
    const gp_Ax1 ax(gp_Pnt(c[0].get<double>(), c[1].get<double>(), c[2].get<double>()), gp_Dir(a[0].get<double>(), a[1].get<double>(), a[2].get<double>()));
    const QString result = got["collision"].is_null() ? QString("%1 turns all the way round freely").arg(part)
                                                      : QString("%1 hits %2 at %3°").arg(part, QString::fromStdString(got["collision"]["part"].get<std::string>())).arg(got["collision"]["angle"].get<int>());
    noteStatus("Motion Study: " + result);
    if (animate) showMotionBar(part, ax, frames * 10, result);
    if (!animate || frames == 0) return;
    // Play it: 2 degrees a frame up to the last free step, then back to rest.
    motionTimer_ = new QTimer(this);
    auto step = std::make_shared<int>(0);
    connect(motionTimer_, &QTimer::timeout, this, [this, part, ax, frames, step]() {
      if (++*step > frames * 5) {
        motionTimer_->stop();
        motionTimer_->deleteLater();
        motionTimer_ = nullptr;
        viewer_->clearPartMotion();
        return;
      }
      gp_Trsf t;
      t.SetRotation(ax, *step * 2 * M_PI / 180);
      viewer_->setPartMotion(part, t);
    });
    motionTimer_->start(30);
  });
}

void MainWindow::showMotionBar(const QString& part, const gp_Ax1& ax, int maxDeg, const QString& result) {
  if (motionBar_) motionBar_->deleteLater();
  motionBar_ = new QFrame(viewer_);
  motionBar_->setObjectName("motionBar");
  motionBar_->setStyleSheet("#motionBar { background: rgba(255,255,255,235); border: 1px solid #ccc; border-radius: 6px; } QLabel { color: #222; }");
  auto* lay = new QHBoxLayout(motionBar_);
  lay->setContentsMargins(10, 6, 10, 6);
  auto* label = new QLabel("Motion: " + result, motionBar_);
  auto* axis = new QComboBox(motionBar_);
  axis->addItems({"Axis: auto", "Axis: X", "Axis: Y", "Axis: Z"});
  axis->setCurrentIndex(motionAxis_ + 1);
  auto* slider = new QSlider(Qt::Horizontal, motionBar_);
  slider->setRange(0, std::max(0, maxDeg));
  slider->setMinimumWidth(180);
  auto* deg = new QLabel("0°", motionBar_);
  deg->setMinimumWidth(36);
  auto* play = new QPushButton("Play", motionBar_);
  auto* close = new QPushButton("Close", motionBar_);
  lay->addWidget(label);
  lay->addWidget(axis);
  lay->addWidget(slider, 1);
  lay->addWidget(deg);
  lay->addWidget(play);
  lay->addWidget(close);
  connect(slider, &QSlider::valueChanged, this, [this, part, ax, deg](int v) {
    if (motionTimer_) { motionTimer_->stop(); motionTimer_->deleteLater(); motionTimer_ = nullptr; }
    deg->setText(QString("%1°").arg(v));
    gp_Trsf t;
    t.SetRotation(ax, v * M_PI / 180);
    viewer_->setPartMotion(part, t);
  });
  connect(play, &QPushButton::clicked, this, [this, part] { runMotion(part, true); });
  connect(axis, &QComboBox::currentIndexChanged, this, [this, part](int i) {
    motionAxis_ = i - 1;
    runMotion(part, true);
  });
  connect(close, &QPushButton::clicked, this, [this] {
    if (motionTimer_) { motionTimer_->stop(); motionTimer_->deleteLater(); motionTimer_ = nullptr; }
    viewer_->clearPartMotion();
    motionBar_->deleteLater();
    motionBar_ = nullptr;
  });
  motionBar_->adjustSize();
  motionBar_->move(std::max(8, (viewer_->width() - motionBar_->width()) / 2), viewer_->height() - motionBar_->height() - 40);
  motionBar_->show();
  motionBar_->raise();
}

void MainWindow::saveDisplayState(const QString& name) {
  if (name.isEmpty()) return;
  json states = model_->doc().value("display_states", json::object());
  if (!states.is_object()) states = json::object();
  json hidden = json::array(), see = json::array();
  for (const QString& id : viewer_->hiddenParts()) hidden.push_back(id.toStdString());
  for (const QString& id : viewer_->transparentParts()) see.push_back(id.toStdString());
  states[name.toStdString()] = {{"hidden", hidden}, {"transparent", see}, {"exploded", exploded_}};
  const QString err = edit({{{"op", "meta"}, {"key", "display_states"}, {"value", states}}}, "Save display state " + name);
  if (err.isEmpty()) { displayState_ = name; noteStatus("Saved display state \"" + name + "\""); }
}

void MainWindow::applyDisplayState(const QString& name) {
  const json states = model_->doc().value("display_states", json::object());
  if (!states.is_object() || !states.contains(name.toStdString())) { noteStatus("No display state \"" + name + "\""); return; }
  const json& s = states[name.toStdString()];
  viewer_->showAllParts();
  for (const auto& id : s.value("hidden", json::array()))
    if (id.is_string()) viewer_->setPartHidden(QString::fromStdString(id.get<std::string>()), true);
  for (const auto& id : s.value("transparent", json::array()))
    if (id.is_string()) viewer_->setPartTransparent(QString::fromStdString(id.get<std::string>()), true);
  if (s.value("exploded", false) != exploded_) toggleExplode();
  displayState_ = name;
  noteStatus("Display state \"" + name + "\"");
}

void MainWindow::displayStatesMenu() {
  QMenu menu(this);
  const json states = model_->doc().value("display_states", json::object());
  if (states.is_object())
    for (auto it = states.begin(); it != states.end(); ++it) {
      const QString name = QString::fromStdString(it.key());
      QAction* a = menu.addAction(name, this, [this, name]() { applyDisplayState(name); });
      a->setCheckable(true);
      a->setChecked(name == displayState_);
    }
  if (!menu.isEmpty()) menu.addSeparator();
  menu.addAction("Save the current view as a display state...", this, [this]() {
    bool ok = false;
    const QString name = QInputDialog::getText(this, "Display state", "Name (hidden and see-through parts, exploded or not):", QLineEdit::Normal,
                                               QString("Display State %1").arg(model_->doc().value("display_states", json::object()).size() + 1), &ok);
    if (ok) saveDisplayState(name.trimmed());
  });
  menu.exec(QCursor::pos());
}

void MainWindow::addMate(const QString& typeIn) {
  const json& doc = model_->doc();
  if (!doc.contains("parts") || !doc["parts"].is_array() || doc["parts"].size() < 2) { noteStatus("Mate needs an assembly: two or more parts"); return; }
  QList<Pick> faces;
  for (const Pick& p : viewer_->picks())
    if (p.kind == "face" && p.index >= 0) faces << p;
  if (faces.size() != 2) { noteStatus("Mate: Ctrl-click a face on the part to move, then a face on the part to mate it to"); return; }
  const BuildPtr b = model_->last();
  if (!b) return;
  auto partOfFace = [&](int face) -> std::string {
    for (const auto& pr : b->parts)
      if (face >= pr.faceStart && face < pr.faceStart + pr.faceCount) return pr.id;
    return {};
  };
  const std::string moving = partOfFace(faces[0].index), fixed = partOfFace(faces[1].index);
  if (moving.empty() || fixed.empty() || moving == fixed) { noteStatus("Mate: the two faces must be on two different parts"); return; }
  const int fa = faces[0].index, fb = faces[1].index;
  const QString type = typeIn;
  model_->onKernel<json>([fa, fb](cad::Kernel& k, BuildPtr r) -> json {
    if (!r || !r->body) return {};
    const auto& all = k.faces(r->body);
    if (fa >= int(all.size()) || fb >= int(all.size())) return {};
    auto sel = [&](int f) {
      const cad::FaceInfo& i = all[size_t(f)];
      // The center of a ring-shaped face is off the face: allow up to the face size. Mates pick
      // faces in the part's own coordinates (they stay put when the part moves): convert.
      const cad::Vec3 span = i.bounds[1] - i.bounds[0];
      cad::Vec3 c = i.centroid;
      for (const auto& pr : r->parts)
        if (f >= pr.faceStart && f < pr.faceStart + pr.faceCount) {
          const cad::Vec3 d = c - pr.frame.origin;
          c = {cad::dot(d, pr.frame.xdir), cad::dot(d, pr.frame.ydir), cad::dot(d, pr.frame.normal)};
        }
      json s = {{"near", json::array({json::array({c.x, c.y, c.z})})},
                {"tol", std::max(0.5, std::sqrt(cad::dot(span, span)))}};
      if (f < int(r->faceOwner.size())) s["feature"] = r->faceOwner[size_t(f)];
      return s;
    };
    const bool round = all[size_t(fa)].kind == cad::SurfaceKind::Cylinder && all[size_t(fb)].kind == cad::SurfaceKind::Cylinder;
    return {{"a", sel(fa)}, {"b", sel(fb)}, {"round", round}};
  }).then(this, [this, moving, fixed, type](const json& got) {
    if (got.is_null()) return;
    json parts = model_->doc()["parts"];
    for (auto& p : parts) {
      if (p.value("id", "") != moving) continue;
      if (!p.contains("mates") || !p["mates"].is_array()) p["mates"] = json::array();
      const std::string t = !type.isEmpty() ? type.toStdString() : got.value("round", false) ? "concentric" : "coincident";
      json mate = {{"type", t}, {"face", got["a"]}, {"to", {{"part", fixed}, {"face", got["b"]}}}};
      if (t == "distance") mate["distance"] = 5;
      if (t == "angle") mate["angle"] = 90;
      p["mates"].push_back(mate);
    }
    const QString err = edit({{{"op", "parts"}, {"value", parts}}}, "Mate " + QString::fromStdString(moving) + " to " + QString::fromStdString(fixed));
    if (err.isEmpty()) noteStatus("Mated " + QString::fromStdString(moving) + " to " + QString::fromStdString(fixed) + " (edit or remove it in the part's mates)");
  });
}

json MainWindow::whatsWrongItems() const {
  json items = json::array();
  const BuildPtr r = model_->last();
  if (!r) return items;
  if (!r->error.isEmpty()) items.push_back({{"kind", "error"}, {"feature", ""}, {"name", "Document"}, {"message", r->error.toStdString()}, {"fix", ""}});
  std::map<std::string, std::string> names;
  for (const auto& f : model_->doc().value("features", json::array())) names[f.value("id", "")] = f.value("name", f.value("id", ""));
  for (const auto& pr : r->parts)
    if (!pr.error.empty()) items.push_back({{"kind", "error"}, {"feature", ""}, {"name", pr.name.empty() ? pr.id : pr.name}, {"message", pr.error}, {"fix", "fix or remove the part's placement / mates"}});
  for (const auto& s : r->features) {
    const bool error = s.status == "error";
    if (!error && s.warning.empty()) continue;
    items.push_back({{"kind", error ? "error" : "warning"}, {"feature", s.id}, {"name", names.count(s.id) && !names[s.id].empty() ? names[s.id] : s.id},
                     {"message", error ? s.message : s.warning}, {"fix", error ? s.suggestion : ""}});
  }
  if (!model_->doc().contains("rollback")) for (const auto& check : r->designChecks) {
    if (check.value("ok",false)) continue;
    const auto id=check.value("feature","");
    const auto message=check.value("name","Design check")+" · "+check.value("error","outside the specified limits");
    items.push_back({{"kind","error"},{"feature",id},{"name",names.count(id)?names[id]:id},
                     {"message",message},{"fix","Open Check Model to compare actual and required values."}});
  }
  return items;
}

void MainWindow::showWhatsWrong() {
  const json items = whatsWrongItems();
  auto* d = new QDialog(this);
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle("What's Wrong");
  d->resize(720, 360);
  auto* lay = new QVBoxLayout(d);
  lay->addWidget(new QLabel(items.empty() ? "No rebuild errors or warnings." : "Double-click a row to edit that feature.", d));
  auto* list = new QTreeWidget(d);
  list->setHeaderLabels({"Type", "Feature", "Description", "How to fix"});
  list->setRootIsDecorated(false);
  list->setWordWrap(true);
  for (const auto& i : items) {
    auto* it = new QTreeWidgetItem(list);
    const bool error = i.value("kind", "") == "error";
    it->setText(0, error ? "Error" : "Warning");
    it->setIcon(0, theme::icon(error ? "error" : "warning", error ? theme::t().danger : QColor("#e0a800")));
    it->setText(1, QString::fromStdString(i.value("name", "")));
    it->setText(2, QString::fromStdString(i.value("message", "")));
    it->setText(3, QString::fromStdString(i.value("fix", "")));
    it->setToolTip(2, it->text(2));
    it->setData(0, Qt::UserRole, QString::fromStdString(i.value("feature", "")));
  }
  list->setColumnWidth(0, 80);
  list->setColumnWidth(1, 120);
  list->setColumnWidth(2, 300);
  connect(list, &QTreeWidget::itemDoubleClicked, this, [this, d](QTreeWidgetItem* it) {
    const QString id = it->data(0, Qt::UserRole).toString();
    if (id.isEmpty()) return;
    tree_->selectIds({id});
    openEditFeature(id);
    d->close();
  });
  lay->addWidget(list, 1);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, d);
  connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
  lay->addWidget(buttons);
  d->show();
}

void MainWindow::showLint() {
  std::vector<cad::LintIssue> issues;
  try {
    issues = cad::lintDocument(cad::parseDocument(model_->doc().dump()));
    if (const auto build=model_->last()) {
      for (const auto& f : build->features)
        if (f.status=="error") issues.push_back({f.id,"rebuild",f.message+" "+f.suggestion,"error"});
      for (const auto& check : build->designChecks)
        if (!check.at("ok").get<bool>()) issues.push_back({check.value("feature",""),"design",check.dump(),"error"});
    }
  } catch (const std::exception& e) {
    QMessageBox::warning(this, "Check model", e.what());
    return;
  }
  QDialog d(this);
  d.setWindowTitle("Check model");
  d.resize(620, 380);
  auto* lay = new QVBoxLayout(&d);
  auto* head = new QLabel(issues.empty() ? "No issues detected by the available checks."
                                         : QString("%1 finding(s). Double-click one to select its feature.").arg(issues.size()), &d);
  lay->addWidget(head);
  auto* list = new QListWidget(&d);
  list->setWordWrap(true);
  for (const auto& i : issues) {
    auto* it = new QListWidgetItem(QString::fromStdString(i.severity+" · "+i.feature+" [" + i.rule + "] " + i.message), list);
    it->setData(Qt::UserRole, QString::fromStdString(i.feature));
  }
  connect(list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* it) {
    const QString id = it->data(Qt::UserRole).toString();
    if (!id.isEmpty()) { tree_->selectIds({id}); viewer_->highlightFeatures({id}); }
  });
  lay->addWidget(list, 1);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &d);
  connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
  lay->addWidget(buttons);
  d.exec();
}

// Keep potentially expensive variations on the build thread.
void MainWindow::runFlexTest() {
  noteStatus("Flex test: rebuilding at each parameter's ends…");
  const std::string text = model_->doc().dump();
  const auto folder=QFileInfo(model_->path()).absolutePath().toStdString();
  model_->onKernel<QString>([text,folder](cad::Kernel& k, BuildPtr) -> QString {
    try {
      cad::Document doc = cad::parseDocument(text);
      doc.baseDir=folder;
      const cad::json report = cad::flexJson(cad::flexTest(k, doc, {}));
      QStringList lines;
      lines<<QString("%1 variation(s) · %2").arg(report.at("cases").size()).arg(report.value("ok",false)?"No failures detected":"Review failures");
      for (const auto& f : report.at("nominal_failed")) lines<<"Already failing · "+QString::fromStdString(f.dump());
      for (const auto& check : report.at("checks")) lines<<"Nominal · "+QString::fromStdString(check.dump());
      for (const auto& c : report.value("cases", cad::json::array())) {
        QString line = QString::fromStdString(c.value("parameter", "")) + " = " + QString::number(c.value("value", 0.0));
        if (c.value("ok",false)) line+=" · OK";
        if (c.contains("error")) line+=" · "+QString::fromStdString(c.value("error",""));
        for (const auto& check : c.value("checks",json::array())) if (!check.value("ok",false)) line+=" · "+QString::fromStdString(check.dump());
        if (c.contains("failed")) line += " · fails: " + QString::fromStdString(c["failed"].dump());
        if (c.contains("overlaps")) line += " · overlaps: " + QString::fromStdString(c["overlaps"].dump());
        lines << line;
      }
      return lines.join("\n");
    } catch (const std::exception& e) {
      return QString("Flex test failed: ") + e.what();
    }
  }).then(this, [this](const QString& result) {
    noteStatus("Flex test done");
    QMessageBox::information(this, "Flex test", result);
  });
}

QWidget* MainWindow::buildTopBar() {
  auto* bar = new QWidget(this);
  bar->setObjectName("topBar");
  bar->setAttribute(Qt::WA_StyledBackground);
  bar->setFixedHeight(52);
  auto* h = new QHBoxLayout(bar);
  h->setContentsMargins(10, 6, 12, 6);
  h->setSpacing(4);

  // Menu (everything, with shortcuts), logo, document name.
  auto* menuBtn = iconButton("menu", "Menu", bar);
  auto* menu = new QMenu(this);
  buildMenu(menu);
  connect(menuBtn, &QToolButton::clicked, this, [menuBtn, menu]() { menu->exec(menuBtn->mapToGlobal(QPoint(0, menuBtn->height() + 4))); });
  auto* logo = new QLabel(bar);
  logo->setPixmap(QIcon(":/icon.png").pixmap(22, 22));
  auto* names = new QVBoxLayout;
  names->setSpacing(0);
  docTitle_ = new QLabel(bar);
  docTitle_->setObjectName("docTitle");
  docSub_ = new QLabel(bar);
  docSub_->setObjectName("docSub");
  names->addWidget(docTitle_);
  names->addWidget(docSub_);
  h->addWidget(menuBtn);
  h->addSpacing(4);
  h->addWidget(logo);
  h->addSpacing(6);
  h->addLayout(names);
  h->addSpacing(18);

  auto* importBtn = iconButton("import", "Import a model: STEP to build on, STL to mark up (Ctrl+I)", bar);
  connect(importBtn, &QToolButton::clicked, this, &MainWindow::importModel);
  auto* openBtn = iconButton("open", "Open (Ctrl+O)", bar);
  connect(openBtn, &QToolButton::clicked, this, &MainWindow::open);
  auto* saveBtn = iconButton("save", "Save (Ctrl+S)", bar);
  connect(saveBtn, &QToolButton::clicked, this, &MainWindow::save);
  auto* undoBtn = iconButton("undo", "Undo (Ctrl+Z)", bar);
  auto* redoBtn = iconButton("redo", "Redo (Ctrl+Y)", bar);
  connect(undoBtn, &QToolButton::clicked, undoAct_, &QAction::trigger);
  connect(redoBtn, &QToolButton::clicked, redoAct_, &QAction::trigger);
  auto syncUndo = [undoBtn, redoBtn, this]() {
    undoBtn->setEnabled(undoAct_->isEnabled());
    redoBtn->setEnabled(redoAct_->isEnabled());
    undoBtn->setToolTip(undoAct_->text() + " (Ctrl+Z)");
    redoBtn->setToolTip(redoAct_->text() + " (Ctrl+Y)");
  };
  connect(undoAct_, &QAction::changed, this, syncUndo);
  connect(redoAct_, &QAction::changed, this, syncUndo);
  syncUndo();
  for (QWidget* w : {(QWidget*)importBtn, (QWidget*)openBtn, (QWidget*)saveBtn}) h->addWidget(w);
  h->addSpacing(6);
  h->addWidget(vline(bar));
  h->addSpacing(6);
  h->addWidget(undoBtn);
  h->addWidget(redoBtn);
  h->addStretch(1);
  // "Update ready · Restart" (or the download progress); hidden otherwise.
  updatePill_ = new QPushButton(bar);
  updatePill_->setCursor(Qt::PointingHandCursor);
  connect(updatePill_, &QPushButton::clicked, this, &MainWindow::restartForUpdate);
  h->addWidget(updatePill_);
  h->addSpacing(10);
  refreshUpdatePill();

  auto* fitBtn = iconButton("fit", "Fit (F)", bar);
  connect(fitBtn, &QToolButton::clicked, this, [this]() { viewer_->fit(); });
  h->addWidget(fitBtn);
  h->addSpacing(6);
  h->addWidget(vline(bar));
  h->addSpacing(6);
  auto toggle = [&](QAction* a, const QString& icon) {
    auto* b = iconButton(icon, a->text() + (a->shortcut().isEmpty() ? "" : " (" + a->shortcut().toString() + ")"), bar);
    a->setIcon(theme::icon(icon));
    b->setDefaultAction(a);
    b->setToolTip(a->toolTip());
    h->addWidget(b);
  };
  toggle(xrayAct_, "xray");
  toggle(sectionAct_, "section");
  toggle(edgesAct_, "edges");
  h->addSpacing(6);
  h->addWidget(vline(bar));
  h->addSpacing(6);
  toggle(detailsAct_, "sliders");
  auto* themeBtn = iconButton(dark_ ? "sun" : "moon", "Light / dark", bar);
  connect(themeBtn, &QToolButton::clicked, this, [this, themeBtn]() {
    darkAct_->setChecked(!dark_);
    for (auto& [b, name] : icons_) if (b == themeBtn) name = dark_ ? "sun" : "moon";
    refreshIcons();
  });
  h->addWidget(themeBtn);
  return bar;
}

void MainWindow::buildMenu(QMenu* m) {
  auto add = [this, m](QMenu* menu, const QString& text, QKeySequence key, auto fn) {
    QAction* a = menu->addAction(text, key, this, fn);
    addAction(a);  // shortcuts work without a menu bar
    return a;
  };
  QMenu* file = m->addMenu("File");
  add(file, "New", QKeySequence::New, [this]() { newFile(); });
  add(file, "Open…", QKeySequence::Open, [this]() { open(); });
  recentMenu_ = file->addMenu("Open recent");
  add(file, "Import a model…", QKeySequence(Qt::CTRL | Qt::Key_I), [this]() { importModel(); });
  file->addSeparator();
  add(file, "Save", QKeySequence::Save, [this]() { save(); });
  add(file, "Save as…", QKeySequence::SaveAs, [this]() { saveAs(); });
  add(file, "Export STEP…", QKeySequence(), [this]() { exportStep(); });
  add(file, "Open in Bambu Studio", {}, [this]() { openInBambu(); });
  file->addSeparator();
  add(file, "Exit", QKeySequence::Quit, [this]() { close(); });
  refreshRecent();

  QMenu* editM = m->addMenu("Edit");
  undoAct_ = add(editM, "Undo", QKeySequence::Undo, [this]() {
    // While marking up (a markup tool is on), Ctrl+Z takes back the mark being drawn, then the
    // last mark, before it touches the model.
    if (stageStack_->currentWidget() == viewArea_ && viewer_->tool() != "select") {
      if (viewer_->cancelDrafting()) return;
      if (!markup_->isEmpty()) { markup_->remove(markup_->marks().back().uid); return; }
    }
    if (stepVisibility(false) || editStep(false)) return;
    if (!editId_.isEmpty()) closeEditForExternal("Edit closed before undo");
    model_->undo();
  });
  redoAct_ = add(editM, "Redo", QKeySequence(Qt::CTRL | Qt::Key_Y), [this]() {  // Ctrl+Shift+Z is Previous View
    if (stepVisibility(true) || editStep(true)) return;
    if (!editId_.isEmpty()) closeEditForExternal("Edit closed before redo");
    model_->redo();
  });
  undoAct_->setEnabled(false);
  redoAct_->setEnabled(false);
  editM->addSeparator();
  add(editM, "Clear all marks", QKeySequence(), [this]() { markup_->clear(); });
  add(editM, "New sketch sheet", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_K), [this]() { newSheet(); });

  QMenu* view = m->addMenu("View");
  const QList<QPair<QString, QString>> views = {{"Front", "front"}, {"Back", "back"}, {"Left", "left"}, {"Right", "right"},
                                                {"Top", "top"}, {"Bottom", "bottom"}, {"Isometric", "iso"}, {"Normal to selection", "normal"}};
  for (int i = 0; i < views.size(); ++i) {
    QString name = views[i].second;
    add(view, views[i].first, QKeySequence(Qt::CTRL | (Qt::Key_1 + i)), [this, name]() { viewer_->setView(name); });
  }
  add(view, "Fit", QKeySequence(Qt::Key_F), [this]() { viewer_->fit(); });
  add(view, "Previous View", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z), [this]() {
    if (!viewer_->previousView()) noteStatus("No earlier view");
  });
  add(view, "Next View", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Y), [this]() {
    if (!viewer_->nextView()) noteStatus("No later view");
  });
  view->addSeparator();
  auto toggle = [&](const QString& text, QKeySequence key, bool on, std::function<void(bool)> fn) {
    QAction* a = view->addAction(text);
    a->setShortcut(key);
    a->setCheckable(true);
    a->setChecked(on);
    a->setToolTip(text + (key.isEmpty() ? "" : " (" + key.toString() + ")"));
    connect(a, &QAction::toggled, this, fn);
    addAction(a);
    return a;
  };
  xrayAct_ = toggle("X-ray", QKeySequence(Qt::Key_X), false, [this](bool b) { viewer_->setXray(b); });
  sectionAct_ = toggle("Section", QKeySequence(), false, [this](bool b) {
    if (b) {  // a flat face selected first is the section's reference (SolidWorks)
      for (const Pick& p : viewer_->picks())
        if (p.kind == "face" && p.index >= 0 && viewer_->setSectionPlane("face", p.index, 0, 0, 0, false)) {
          secFace_ = p.index;
          if (secRef_) secRef_->setCurrentIndex(secRef_->findData("face"));
          if (secOffset_) { secOffset_->setValue(0); secRotX_->setValue(0); secRotY_->setValue(0); secFlip_->setChecked(false); }
          break;
        }
    }
    viewer_->setSection(b);
    updateDepthHandle();
    if (sectionPanel_) {
      sectionPanel_->setVisible(b);
      placeCorner();
    }
  });
  edgesAct_ = toggle("Edges", QKeySequence(), true, [this](bool b) { viewer_->setEdges(b); });
  fullToolsAct_ = toggle("Show all modeling tools", {}, QSettings().value("fullModelingTools", false).toBool(), [this](bool full) {
    QSettings().setValue("fullModelingTools", full);
    commands_->setFullTools(full, !commands_->button("sketch")->isEnabled());
  });
  view->addSeparator();
  detailsAct_ = toggle("Feature details", QKeySequence(), false, [this](bool b) { details_->setVisible(b); QSettings().setValue("details", b); });
  detailsAct_->setToolTip("Feature details: properties and parameters (normally Claude does the building)");
  darkAct_ = toggle("Dark theme", QKeySequence(), dark_, [this](bool b) { applyTheme(b); });

  QMenu* help = m->addMenu("Help");
  help->addAction("Connect a Claude session…", this, [this]() { chat_->showConnectHelp(); });
  help->addSeparator();
  help->addAction("Check for updates", this, [this]() { updater_->checkNow(true); });
  help->addAction("Go back to the previous version…", this, [this]() {
    if (QMessageBox::question(this, "Go back to the previous version",
                              "Download the version before this one and restart into it? Your file, unsaved changes and chat "
                              "come back. Updates to this version are skipped; the next newer one installs as usual.") == QMessageBox::Yes)
      updater_->rollBack();
  });
  help->addSeparator();
  help->addAction("About CAD Markup", this, [this]() {
    QMessageBox::about(this, "CAD Markup", QString("<b>CAD Markup</b> %1 (%2 channel)<br>Mark up a part, and your AI builds it.<br>Engine: OpenCascade.")
                                               .arg(updater_->currentVersion(), Updater::channel()));
  });
}

QWidget* MainWindow::buildLeftPanel() {
  auto* panel = new QWidget(this);
  panel->setObjectName("leftPanel");
  panel->setAttribute(Qt::WA_StyledBackground);
  panel->setStyleSheet(theme::css("#leftPanel { background: {panel}; border-right: 1px solid {line}; }"));
  auto* v = new QVBoxLayout(panel);
  v->setContentsMargins(8, 12, 8, 8);
  v->setSpacing(6);
  auto* head = new QHBoxLayout;
  head->setContentsMargins(8, 0, 4, 0);
  auto* title = new QLabel("Model", panel);
  title->setObjectName("panelTitle");
  treeCount_ = new QLabel(panel);
  treeCount_->setObjectName("panelHint");
  head->addWidget(title);
  head->addStretch();
  head->addWidget(treeCount_);
  v->addLayout(head);

  auto* split = new QSplitter(Qt::Vertical, panel);
  leftSplit_ = split;
  split->setChildrenCollapsible(false);
  {  // the tree with its search box (SolidWorks' feature tree filter)
    auto* box = new QWidget(panel);
    treeBox_ = box;
    auto* bl = new QVBoxLayout(box);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(4);
    treeFilter_ = new QLineEdit(box);
    treeFilter_->setObjectName("treeFilter");
    treeFilter_->setPlaceholderText("Filter features (name or type)");
    treeFilter_->setClearButtonEnabled(true);
    connect(treeFilter_, &QLineEdit::textChanged, tree_, &FeatureTree::setFilter);
    treeCrumbs_ = new QLabel(box);
    treeCrumbs_->setObjectName("treeCrumbs");
    treeCrumbs_->setWordWrap(true);
    treeCrumbs_->setTextFormat(Qt::RichText);
    treeCrumbs_->hide();
    connect(treeCrumbs_, &QLabel::linkActivated, this, [this](const QString& link) {
      if (link == "back") {
        const QString to = backStack_.value(backStack_.size() - 1);
        if (to.isEmpty() || !maybeSave()) return;
        backStack_.removeLast();
        const QStringList keep = backStack_;
        openFile(to);
        backStack_ = keep;
        updateCrumbs();
      } else if (link.startsWith("scope:")) {
        tree_->enterScope(link.mid(6));
      }
    });
    connect(tree_, &FeatureTree::scopeChanged, this, [this](const QStringList& names, const QStringList& keys) {
      crumbNames_ = names;
      crumbKeys_ = keys;
      updateCrumbs();
    });
    connect(tree_, &FeatureTree::openPartFile, this, &MainWindow::openPartFrom);
    exitIsolate_ = new QPushButton("Exit isolation", box);
    exitIsolate_->setObjectName("exitIsolate");
    exitIsolate_->setToolTip("Show every part again, in the view and in the tree (Esc)");
    exitIsolate_->hide();
    connect(exitIsolate_, &QPushButton::clicked, this, [this]() { partAction("", "showall"); noteStatus("Showing all parts"); });
    bl->addWidget(exitIsolate_);
    bl->addWidget(treeCrumbs_);
    bl->addWidget(treeFilter_);
    bl->addWidget(tree_, 1);
    auto* actions = new QWidget(box);
    auto* row = new QHBoxLayout(actions);
    row->setContentsMargins(0, 0, 0, 0);
    auto* profile = new QPushButton("Edit Sketch", actions);
    auto* feature = new QPushButton("Edit Feature", actions);
    row->addWidget(profile);
    row->addWidget(feature);
    actions->hide();
    connect(tree_, &QTreeWidget::itemSelectionChanged, actions, [this, actions, profile, feature]() {
      const auto ids = tree_->selectedIds();
      const auto targets = tree_->editTargets(ids.size() == 1 ? ids.first() : QString());
      profile->setVisible(!targets.first.isEmpty());
      feature->setVisible(!targets.second.isEmpty());
      actions->setVisible(!targets.first.isEmpty() || !targets.second.isEmpty());
    });
    connect(profile, &QPushButton::clicked, this, [this]() {
      openSketchEditor(tree_->editTargets(tree_->selectedIds().value(0)).first);
    });
    connect(feature, &QPushButton::clicked, this, [this]() {
      openEditFeature(tree_->editTargets(tree_->selectedIds().value(0)).second);
    });
    bl->addWidget(actions);
    split->addWidget(box);
  }
  details_ = new QTabWidget(panel);
  details_->setDocumentMode(true);
  details_->addTab(propertyStack_, "Properties");
  details_->addTab(params_, "Parameters");
  details_->setVisible(QSettings().value("details", false).toBool());
  split->addWidget(details_);
  split->setSizes({400, 260});
  v->addWidget(split, 1);
  return panel;
}

QWidget* MainWindow::buildStage() {
  auto* stage = new QWidget(this);
  stage->setObjectName("stage");
  stage->setAttribute(Qt::WA_StyledBackground);
  auto* v = new QVBoxLayout(stage);
  v->setContentsMargins(0, 0, 0, 0);
  v->setSpacing(0);
  stageStack_ = new QStackedWidget(stage);
  welcome_ = buildWelcome();
  stageStack_->addWidget(welcome_);

  viewArea_ = new QWidget(stage);
  auto* h = new QHBoxLayout(viewArea_);
  h->setContentsMargins(10, 10, 10, 0);
  h->setSpacing(10);

  // The markup tool rail: tools, then the intent colors, then clear.
  auto* rail = new QFrame(viewArea_);
  markupRail_ = rail;
  rail->setObjectName("toolRail");
  auto* rv = new QVBoxLayout(rail);
  rv->setContentsMargins(5, 6, 5, 6);
  rv->setSpacing(2);
  auto* tools = new QButtonGroup(rail);
  for (auto [name, icon, tip, key] : std::initializer_list<std::tuple<const char*, const char*, const char*, Qt::Key>>{
           {"select", "select", "Select and rotate", Qt::Key_V}, {"pin", "pin", "Pin a note", Qt::Key_P},
           {"pen", "pen", "Draw", Qt::Key_D}, {"arrow", "arrow", "Arrow", Qt::Key_A},
           {"measure", "measure", "Measure", Qt::Key_M}, {"erase", "erase", "Erase a mark", Qt::Key_E}}) {
    auto* b = iconButton(icon, QString("%1 (%2)").arg(tip, QKeySequence(key).toString()), rail);
    b->setObjectName("railTool");
    b->setIconSize(QSize(20, 20));
    b->setCheckable(true);
    QString n = name;
    connect(b, &QToolButton::clicked, this, [this, n]() { setTool(n); });
    auto* a = new QAction(this);
    a->setShortcut(key);
    a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(a, &QAction::triggered, this, [this, n]() { setTool(n); });
    viewArea_->addAction(a);
    tools->addButton(b);
    rv->addWidget(b);
    toolButtons_[n] = b;
  }
  toolButtons_["select"]->setChecked(true);
  auto* sep = new QFrame(rail);
  sep->setFixedHeight(1);
  sep->setStyleSheet(theme::css("background: {line}; margin: 4px 4px;"));
  rv->addSpacing(4);
  rv->addWidget(sep);
  rv->addSpacing(4);
  auto* intents = new QButtonGroup(rail);
  int k = 0;
  for (auto [name, label] : std::initializer_list<std::pair<const char*, const char*>>{
           {"change", "Change"}, {"add", "Add"}, {"remove", "Remove"}, {"note", "Note"}}) {
    auto* b = new QToolButton(rail);
    b->setObjectName("swatch");
    b->setCheckable(true);
    b->setCursor(Qt::PointingHandCursor);
    b->setToolTip(QString("%1 (%2): the color of new marks").arg(label).arg(++k));
    QPixmap pm(36, 36);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(theme::markColor(name));
    p.drawEllipse(QRectF(8, 8, 20, 20));
    p.end();
    b->setIcon(QIcon(pm));
    b->setIconSize(QSize(18, 18));
    QString n = name;
    connect(b, &QToolButton::clicked, this, [this, n]() { markup_->setIntent(n); });
    auto* a = new QAction(this);
    a->setShortcut(Qt::Key_0 + k);
    a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(a, &QAction::triggered, b, &QToolButton::click);
    viewArea_->addAction(a);
    intents->addButton(b);
    rv->addWidget(b);
    intentButtons_[n] = b;
  }
  intentButtons_["change"]->setChecked(true);
  rv->addStretch(1);
  auto* clear = iconButton("trash", "Clear all marks", rail);
  clear->setObjectName("railTool");
  connect(clear, &QToolButton::clicked, markup_, &Markup::clear);
  rv->addWidget(clear);
  h->addWidget(rail, 0, Qt::AlignTop);
  h->addWidget(viewer_, 1);
  for (const QString& datum : {QString("Origin"), QString("XY"), QString("XZ"), QString("YZ")})
    viewer_->setBasePlaneVisible(datum, true);

  // Datum visibility is controlled from its feature tree context menu.

  // Keep the standard views available in menus, not over the model viewport.
  auto* seg = new QFrame(viewArea_);
  viewPresets_ = seg;
  seg->setObjectName("segment");
  seg->hide();
  seg->setAttribute(Qt::WA_NativeWindow);
  seg->setAttribute(Qt::WA_StyledBackground);
  auto* row = new QHBoxLayout(seg);
  row->setContentsMargins(2, 2, 2, 2);
  row->setSpacing(0);
  auto addView = [this, seg, row](QString label, QString name, int key, double x, double y, double z) {
    auto* b = new QToolButton(seg);
    b->setText(label);
    b->setObjectName("view-" + name);
    b->setToolTip(QString("%1 view (Ctrl+%2)").arg(label).arg(key));
    b->setCursor(Qt::PointingHandCursor);
    b->setFocusPolicy(Qt::NoFocus);
    b->setCheckable(true);
    row->addWidget(b);
    connect(b, &QToolButton::clicked, this, [this, name]() { viewer_->setView(name); });
    // The cube, shortcuts and orbiting also change the camera.
    connect(viewer_, &Viewer::viewChanged, b, [this, b, x, y, z]() {
      const auto d = viewer_->viewDirection();
      b->setChecked(d[0]*x + d[1]*y + d[2]*z > 0.99999);
    });
  };
  const double iso = 1.0 / std::sqrt(3.0);
  addView("Iso", "iso", 7, -iso, iso, -iso);
  addView("Front", "front", 1, 0, 1, 0);
  addView("Top", "top", 5, 0, 0, -1);
  addView("Right", "right", 4, -1, 0, 0);
  // Confirmation corner (SolidWorks): OK / Cancel at the top right of the 3D view while a
  // feature or sketch is being edited. A native window, so it sits above the OpenGL view.
  // The sketch canvas is a separate top-level window. Its controls must
  // belong to that window too, or the canvas receives their mouse clicks.
  auto makeCorner = [this](QWidget* parent) {
    auto* frame = new QFrame(parent);
    frame->setObjectName("confirmCorner");
    if (parent == viewArea_) frame->setAttribute(Qt::WA_NativeWindow);
    frame->setCursor(Qt::ArrowCursor);
    frame->setAttribute(Qt::WA_StyledBackground);
    frame->setStyleSheet(theme::css(
        "#confirmCorner { background: {panel}; border: 1px solid {line}; border-radius: 6px; }"
        "#confirmCorner QToolButton { border: none; border-radius: 4px; font-size: 18px; font-weight: 700; min-width: 34px; min-height: 30px; }"
        "#confirmCorner QToolButton#ok { color: {ok}; } #confirmCorner QToolButton#cancel { color: {danger}; }"
        "#confirmCorner QToolButton:hover { background: {text10}; }"));
    auto* cornerLayout = new QHBoxLayout(frame);
    cornerLayout->setContentsMargins(3, 3, 3, 3);
    cornerLayout->setSpacing(2);
    auto* cornerOk = new QToolButton(frame);
    cornerOk->setObjectName("ok");
    cornerOk->setText("✓");
    cornerOk->setToolTip("OK: keep it (Enter)");
    auto* cornerCancel = new QToolButton(frame);
    cornerCancel->setObjectName("cancel");
    cornerCancel->setText("✕");
    cornerCancel->setToolTip("Cancel: put everything back (Esc)");
    cornerLayout->addWidget(cornerOk);
    cornerLayout->addWidget(cornerCancel);
    connect(cornerOk, &QToolButton::clicked, this, [this]() { acceptEdit(); });
    connect(cornerCancel, &QToolButton::clicked, this, [this]() { cancelEdit(); });
    frame->hide();
    return frame;
  };
  corner_ = makeCorner(viewArea_);
  sketchCorner_ = makeCorner(sketchEditor_);
  // Section View panel (SolidWorks' Section View PropertyManager, kept small, over the view).
  sectionPanel_ = new QFrame(viewArea_);
  sectionPanel_->setObjectName("sectionPanel");
  sectionPanel_->setAttribute(Qt::WA_NativeWindow);
  sectionPanel_->setAttribute(Qt::WA_StyledBackground);
  sectionPanel_->setStyleSheet(theme::css("#sectionPanel { background: {panel}; border: 1px solid {line}; border-radius: 6px; }"));
  {
    auto* form = new QFormLayout(sectionPanel_);
    form->setContentsMargins(10, 8, 10, 8);
    form->setSpacing(5);
    auto* title = new QLabel("<b>Section View</b>", sectionPanel_);
    form->addRow(title);
    secRef_ = new QComboBox(sectionPanel_);
    secRef_->setObjectName("section:reference");
    secRef_->addItem("Front", "front");
    secRef_->addItem("Top", "top");
    secRef_->addItem("Right", "right");
    secRef_->addItem("Selected face", "face");
    secRef_->setToolTip("The plane to cut on: a global plane through the middle, or a flat face (select it, then choose Selected face)");
    form->addRow("Reference", secRef_);
    auto spin = [this, form](const QString& name, const QString& label, double lo, double hi, double step, const QString& suffix) {
      auto* s = new QDoubleSpinBox(sectionPanel_);
      s->setObjectName("section:" + name);
      s->setRange(lo, hi);
      s->setSingleStep(step);
      s->setDecimals(2);
      s->setSuffix(suffix);
      s->setKeyboardTracking(false);
      form->addRow(label, s);
      connect(s, &QDoubleSpinBox::valueChanged, this, [this]() { applySection(); });
      return s;
    };
    secOffset_ = spin("offset", "Offset", -10000, 10000, 1, " mm");
    secRotX_ = spin("rotx", "Rotate X", -180, 180, 5, "°");
    secRotY_ = spin("roty", "Rotate Y", -180, 180, 5, "°");
    secFlip_ = new QCheckBox("Flip side", sectionPanel_);
    form->addRow(secFlip_);
    secProps_ = new QLabel(sectionPanel_);
    secProps_->setObjectName("section:properties");
    secProps_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    secProps_->setToolTip("Section Properties: the area of the cut and its center");
    form->addRow(secProps_);
    connect(secRef_, &QComboBox::activated, this, [this]() { applySection(); });
    connect(secFlip_, &QCheckBox::toggled, this, [this]() { applySection(); });
  }
  sectionPanel_->hide();
  viewer_->installEventFilter(this);
  // SolidWorks keys over the 3D view: S = shortcut box, Space = view orientation, Enter = OK
  // while editing or repeat the last command.
  for (auto [key, what] : std::initializer_list<std::pair<Qt::Key, const char*>>{
           {Qt::Key_S, "shortcuts"}, {Qt::Key_Space, "views"}, {Qt::Key_Return, "enter"}, {Qt::Key_Enter, "enter"}}) {
    auto* a = new QAction(this);
    a->setShortcut(key);
    a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    const QString w = what;
    connect(a, &QAction::triggered, this, [this, w]() {
      if (w == "shortcuts") showShortcutBox();
      else if (w == "views") showViewMenu();
      else if (!editId_.isEmpty()) editPanel_->pressEnter();
      else if (!lastCommand_.isEmpty()) runCommand(lastCommand_);
    });
    viewArea_->addAction(a);
  }
  stageStack_->addWidget(viewArea_);
  stageStack_->addWidget(buildSheetArea());
  v->addWidget(stageStack_, 1);

  // Bottom line: what the current tool does, rebuild state, model stats.
  auto* bottom = new QHBoxLayout;
  bottom->setContentsMargins(70, 6, 14, 8);
  hint_ = new QLabel(stage);
  hint_->setObjectName("hintBar");
  busy_ = new QLabel(stage);
  busy_->setStyleSheet(theme::css("color: {accent};"));
  status_ = new QLabel(stage);
  status_->setObjectName("hintBar");
  bottom->addWidget(hint_);
  bottom->addStretch();
  bottom->addWidget(busy_);
  rebuildBar_ = new QProgressBar(stage);
  rebuildBar_->setFixedWidth(120);
  rebuildBar_->setTextVisible(false);
  rebuildBar_->setMaximumHeight(8);
  rebuildBar_->hide();
  bottom->addWidget(rebuildBar_);
  stopRebuild_ = new QPushButton("Stop", stage);
  stopRebuild_->setToolTip("Stop the rebuild after the feature it is on (Esc)");
  stopRebuild_->hide();
  connect(stopRebuild_, &QPushButton::clicked, this, [this] { model_->cancelRebuild(); noteStatus("Rebuild stopped: the rest is not built (rebuild again to finish)"); });
  bottom->addWidget(stopRebuild_);
  bottom->addSpacing(10);
  whatsWrong_ = new QPushButton(stage);
  whatsWrong_->setFlat(true);
  whatsWrong_->setCursor(Qt::PointingHandCursor);
  whatsWrong_->setToolTip("What's wrong: the rebuild errors and warnings, and how to fix them");
  whatsWrong_->hide();
  connect(whatsWrong_, &QPushButton::clicked, this, &MainWindow::showWhatsWrong);
  bottom->addWidget(whatsWrong_);
  bottom->addSpacing(6);
  bottom->addWidget(status_);
  v->addLayout(bottom);
  return stage;
}

QWidget* MainWindow::buildWelcome() {
  auto* w = new QWidget(this);
  auto* outer = new QVBoxLayout(w);
  outer->addStretch(2);
  auto* col = new QWidget(w);
  col->setMaximumWidth(560);
  auto* v = new QVBoxLayout(col);
  v->setSpacing(10);
  auto* icon = new QLabel(col);
  icon->setPixmap(theme::icon("cube", theme::t().accent).pixmap(44, 44));
  auto* title = new QLabel("Start a part", col);
  title->setStyleSheet("font-size: 20pt; font-weight: 600;");
  auto* sub = new QLabel("Import a model to mark it up, or describe a new part in the chat. "
                         "Mark up what you want changed and your AI builds it.", col);
  sub->setWordWrap(true);
  sub->setObjectName("panelHint");
  sub->setStyleSheet("font-size: 10.5pt;");
  v->addWidget(icon);
  v->addWidget(title);
  v->addWidget(sub);
  v->addSpacing(14);
  auto* cards = new QHBoxLayout;
  cards->setSpacing(10);
  auto card = [&](const QString& ic, const QString& head, const QString& text, std::function<void()> fn) {
    auto* b = new QPushButton(col);
    b->setCursor(Qt::PointingHandCursor);
    b->setMinimumHeight(132);
    b->setStyleSheet(theme::css("QPushButton { background: {panel}; border: 1px solid {line}; border-radius: 14px; text-align: left; padding: 14px; }"
                                "QPushButton:hover { border-color: {accent}; }"));
    auto* l = new QVBoxLayout(b);
    l->setContentsMargins(14, 14, 14, 12);
    auto* i = new QLabel(b);
    i->setPixmap(theme::icon(ic, theme::t().accent).pixmap(24, 24));
    auto* h = new QLabel("<b>" + head + "</b>", b);
    auto* t = new QLabel(text, b);
    t->setWordWrap(true);
    t->setObjectName("panelHint");
    for (QLabel* x : {i, h, t}) x->setAttribute(Qt::WA_TransparentForMouseEvents);
    l->addWidget(i);
    l->addStretch();
    l->addWidget(h);
    l->addWidget(t);
    connect(b, &QPushButton::clicked, this, fn);
    cards->addWidget(b, 1);
  };
  card("import", "Import a model", "STEP or STL, or drop a file here", [this]() { importModel(); });
  card("sparkle", "Describe a part", "“A 60 × 40 mm bracket with two M3 holes”", [this]() { chat_->focusInput(); });
  card("open", "Open a part", ".cad.json files made here", [this]() { open(); });
  card("sheet", "Sketch an idea", "A blank sheet in mm: lines, circles, dimensions", [this]() { newSheet(); });
  v->addLayout(cards);
  v->addSpacing(8);
  auto* plate = new QPushButton("or start from a simple plate", col);
  plate->setProperty("ghost", true);
  plate->setCursor(Qt::PointingHandCursor);
  connect(plate, &QPushButton::clicked, this, &MainWindow::startPlate);
  auto* pr = new QHBoxLayout;
  pr->addWidget(plate);
  pr->addStretch();
  v->addLayout(pr);
  recentBox_ = new QWidget(col);
  new QVBoxLayout(recentBox_);
  recentBox_->layout()->setContentsMargins(0, 10, 0, 0);
  recentBox_->layout()->setSpacing(2);
  v->addWidget(recentBox_);
  auto* row = new QHBoxLayout;
  row->addStretch(1);
  row->addWidget(col, 4);
  row->addStretch(1);
  outer->addLayout(row);
  outer->addStretch(3);
  return w;
}

void MainWindow::setTool(const QString& tool) {
  if (tool!="select") dimensions_->clear();
  viewer_->setTool(tool);
  if (toolButtons_.contains(tool)) toolButtons_[tool]->setChecked(true);
  refreshIcons();
  if (tool != "select") viewer_->setFocus();
  updateUndo();
}

void MainWindow::applyTheme(bool dark) {
  dark_ = dark;
  QSettings().setValue("dark", dark);
  theme::apply(dark);
  refreshIcons();
  if (commands_) commands_->refreshIcons();
  viewer_->setDark(dark);
  chat_->setDark(dark);
  tree_->viewport()->update();
  for (QWidget* w : findChildren<QWidget*>()) {
    // Widgets that built their own style sheet from the tokens.
    if (w->objectName() == "leftPanel") w->setStyleSheet(theme::css("#leftPanel { background: {panel}; border-right: 1px solid {line}; }"));
  }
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
  const auto ops=target.get<std::vector<json>>();
  json work=model_->doc();
  const auto now=cad::applyOps(work,ops).inverse;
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
  const bool remember = !editId_.isEmpty() && !group.isEmpty() && group==editGroup_ && !editUndoing_ &&
      !ops.empty() && ops.front().value("op","")!="rollback";
  for (json& op : ops) {  // the tree's "suppress / unsuppress" toggles the current value
    if (op.value("value", json()) == "__toggle__") {
      bool now = false;
      for (const auto& f : model_->doc()["features"]) if (f.value("id", "") == op["id"]) now = f.value("suppressed", false);
      op["value"] = !now;
    }
  }
  try {
    const auto& change=model_->apply(ops, label, group);
    if (group.isEmpty()) aiChanged_.clear();  // user edits clear the AI badges
    if (remember) {
      editUndo_.push_back(std::vector<json>(change.inverse.begin(),change.inverse.begin()+ops.size()));
      editRedo_.clear();
      updateUndo();
    }
    return {};
  } catch (const cad::DocError& e) {
    status_->setText(QString("Not changed: ") + e.what());
    tree_->setBaseDir(QFileInfo(model_->path()).absolutePath());
    tree_->refresh(model_->doc(), model_->last(), aiChanged_);  // undo a refused drag in the tree
    if (group.isEmpty()) QMessageBox::warning(this, "Can't make that change", e.what());
    return QString::fromUtf8(e.what());
  }
}

void MainWindow::showAiChange(const cad::Change& change, BuildPtr before) {
  aiChanged_.clear();
  QStringList added, modified;
  bool removed = false;
  for (size_t i = 0; i < change.ops.size(); ++i) {
    QString id = QString::fromStdString(change.ids[i]);
    std::string op = change.ops[i].value("op", "");
    if (!id.isEmpty()) aiChanged_.insert(id);
    if (op == "insert") added << id;
    else if (op == "delete") removed = true;
    else if (!id.isEmpty()) modified << id;
  }
  flash_ = {added, modified, before, true};
  if (removed) flash_.before = before;
  tree_->setBaseDir(QFileInfo(model_->path()).absolutePath());
  tree_->refresh(model_->doc(), model_->last(), aiChanged_);
}

void MainWindow::syncMeshes() {
  QList<MeshRef> meshes;
  for (const auto& m : model_->doc().value("meshes", json::array())) {
    meshes << MeshRef{QString::fromStdString(m.value("id", "")), QString::fromStdString(m.value("name", "")), QString::fromStdString(m.value("file", ""))};
  }
  QStringList failed = viewer_->showMeshes(meshes);
  if (!failed.isEmpty()) status_->setText("Could not read " + failed.join(", "));
}

void MainWindow::updateStage(bool toModel) {
  const json& doc = model_->doc();
  // An open sheet stays open (through edits and undo) until the user goes back to the model.
  if (!toModel && sheetArea_ && stageStack_->currentWidget() == sheetArea_) {
    for (const auto& s : sheets())
      if (s.value("id", "") == sheetView_->sheetId().toStdString()) {
        sheetView_->setSheet(s);
        sheetTitle_->setText(QString::fromStdString(s.value("name", "")));
        hint_->setVisible(true);
        hint_->setText(sheetView_->hint());
        return;
      }
  }
  bool has = !doc.value("features", json::array()).empty() || !doc.value("meshes", json::array()).empty();
  if (stageStack_->currentWidget() == sheetArea_) hint_->setText(viewer_->hint());
  stageStack_->setCurrentWidget(has ? viewArea_ : welcome_);
  hint_->setVisible(has);
  if (!has) treeCount_->setText("empty");
  if (!has) refreshRecent();
}

void MainWindow::onRebuilt(BuildPtr r) {
  studyFrames_.clear();
  if (physics_ || dynamic_) endPhysics();
  dragActive_ = false;
  dragPending_.reset();
  dragDoc_.reset();
  dragDocVersion_ = ~0ull;
  dragNote_.clear();
  dragStepMs_.clear();
  dragFrames_.clear();  // a drag lasts until the next rebuild puts the parts back where their mates say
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
  tree_->setBaseDir(QFileInfo(model_->path()).absolutePath());
  tree_->refresh(model_->doc(), r, aiChanged_);
  params_->refresh(model_->doc(), r);
  if (!dimensions_->feature.isEmpty()) {
    dimensions_->refresh(model_->doc(),r);
    if (editId_.isEmpty() && !dimensions_->feature.isEmpty()) {
      tree_->selectIds({dimensions_->feature});
      viewer_->highlightFeatures({dimensions_->feature});
    }
  }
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

void MainWindow::askAiToRepair(const QString& id) {
  if (id.isEmpty()) return;
  json feature;
  for (const auto& f : model_->doc().value("features", json::array()))
    if (f.value("id", "") == id.toStdString()) { feature = f; break; }
  if (feature.is_null()) return;
  QString error;
  if (BuildPtr build = model_->last()) {
    if (const cad::FeatureStatus* status = build->status(id.toStdString())) {
      error = QString::fromStdString(!status->message.empty() ? status->message : status->warning);
      if (!status->suggestion.empty()) error += "\nEngine suggestion: " + QString::fromStdString(status->suggestion);
    }
    if (error.isEmpty() && !build->error.isEmpty()) error = build->error;
  }
  if (error.isEmpty()) error = "The current preview does not build the user's intended geometry.";
  const QString prompt = QString(
      "Repair %1 while preserving my design intent. My requested feature JSON is:\n%2\n\nCurrent build error:\n%3\n\n"
      "Keep every user-entered value unchanged unless the requested geometry is impossible. Fix surrounding dependencies and broken references "
      "instead of reverting my change. Preserve permanent feature/entity IDs, global datum planes, and geometric selectors; never silently rebind "
      "a reference to unrelated geometry. Explain each repair. If the geometry is impossible, explain why and propose alternatives before changing "
      "any requested value.")
      .arg(ownerLabel(id), QString::fromStdString(feature.dump(2)), error);
  chat_->sendText(prompt);
  noteStatus("Asked AI to repair " + ownerLabel(id));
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
  dimensions_->clear();
  if (!sketch) dimensions_->feature=editId_;
  dimensions_->editing=!sketch;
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
  QTimer::singleShot(0, editPanel_, [this]() { editPanel_->focusPrimaryNumber(); });
  editPanel_->setStatus(model_->last() ? model_->last()->status(editId_.toStdString()) : nullptr);
  propertyStack_->setCurrentWidget(editPanel_);
  // PropertyManager (SolidWorks): the feature's options fill the left panel; the tree comes
  // back on OK / Cancel. The confirmation corner shows over the 3D view.
  treeBox_->hide();
  details_->tabBar()->hide();
  details_->setCurrentWidget(propertyStack_);
  markupRail_->setVisible(!sketch);
  viewPresets_->setVisible(!sketch);
  corner_->setVisible(!sketch);
  sketchCorner_->setVisible(sketch);
  commands_->button("sketch")->setEnabled(!sketch);
  commands_->button("sketch-extrude")->setVisible(sketch);
  commands_->setFullTools(fullToolsAct_->isChecked(), sketch);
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
  if (editMode_ == "sketch" && sketchEditor_->tool() == "line") sketchEditor_->finishChain();
  // Extrude with nothing selected, then a plane: closing the new sketch carries on with the extrude.
  const QString feature = editMode_ == "sketch" ? std::exchange(pendingFeature_, QString()) : QString();
  const QString sketch = editId_;
  editPanel_->flush();
  const json rollback = editDocBefore_.value("rollback", json());
  edit({{{"op", "rollback"}, {"id", rollback}}}, "Edit " + ownerLabel(editId_), editGroup_);
  model_->history().closeGroup();
  finishEditUi();
  updateUndo();
  if (!feature.isEmpty()) {
    tree_->selectIds({sketch});
    insertFeature(feature);
  }
}

void MainWindow::cancelEdit() {
  if (editId_.isEmpty()) return;
  pendingFeature_.clear();
  closingEdit_ = true;
  editPanel_->discardPending();
  const QString group = editGroup_;
  const bool dirty = editDirtyBefore_;
  model_->cancelPreview(group, dirty);
  finishEditUi();
}

// SolidWorks' drag arrow: from the middle of the profile along the extrude, as long as the depth.
void MainWindow::showDimensions(const QString& id) {
  if (!editId_.isEmpty() || !planePick_.isEmpty()) return;
  setTool("select");
  tree_->selectIds({id});
  viewer_->setPicks({});
  viewer_->highlightFeatures({id});
  viewer_->setDepthHandle(false);
  dimensions_->feature=id;
  dimensions_->refresh(model_->doc(),model_->last());
  noteStatus(dimensions_->items.empty()?"No displayed dimensions · Right-click for Edit Feature":
             "Double-click a dimension to modify it · Drag to reposition · Esc to hide");
  viewer_->setFocus();
}

void MainWindow::modifyField(const QString& id,const QString& path,const QPoint& anchor) {
  ModelDimension d;
  d.id=id; d.path=path; d.unit=dimensionUnit(path);
  d.label=path;
  try {
    if (id.isEmpty()) {
      const auto doc=cad::parseDocument(model_->doc().dump());
      const auto dot=path.lastIndexOf('.');
      const auto name=path.mid(dot+1).toStdString();
      const auto settings=doc.design.value("parameters",json::object()).value(path.toStdString(),json::object());
      d.unit=QString::fromStdString(settings.value("unit",""));
      if (dot<0) {
        d.value=doc.parameters.at(name);
        d.evaluated=cad::resolveParameters(doc.parameters).at(name);
      } else for (const auto& p : doc.parts) if (p.id==path.left(dot).toStdString()) {
        d.value=p.parameters.at(name);
        d.evaluated=cad::resolvePartParameters(doc.parameters,p.parameters,p.id).at(name);
      }
    } else {
      if (!model_->last()) return;
      const auto f=featureJson(id);
      d.label=ownerLabel(id)+" · "+path;
      d.value=dimensionField(f,path);
      if (path.startsWith("entities.") && path.endsWith(".r") &&
          f.at("entities").at(path.section('.',1,1).toInt()).value("type","")=="circle")
        d.label=ownerLabel(id)+" · Radius";
      if (path.startsWith("relations.") && f.at("relations").at(path.section('.',1,1).toInt()).value("type","")=="angle") d.unit="°";
      d.evaluated=cad::evalValue(d.value,model_->last()->paramsOf(id.toStdString()),path.toStdString());
    }
  } catch (const std::exception& e) { noteStatus(e.what()); }
  if (!d.value.is_null()) modify(d,anchor); // repairable equations also remain accessible
}

void MainWindow::modify(ModelDimension d,QPoint anchor) {
  if (!editId_.isEmpty()) editPanel_->flush();
  modifyDimension(editMode_=="sketch"?static_cast<QWidget*>(sketchEditor_):this,anchor,model_,viewer_,d,
      [this,d](const json& op){
        const auto error=edit({op},"Modify "+d.label,editGroup_);
        if (!editId_.isEmpty() && editMode_!="sketch")
          editPanel_->showFeature(featureJson(editId_),model_->doc(),model_->last());
        return error;
      });
}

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
  if (f.contains(key) && r) try {
    if (std::abs(cad::evalValue(f[key],r->paramsOf(id.toStdString()),key)-depth)<1e-9) return;
  } catch (const std::exception&) {}
  if (f.contains(key) && f[key].is_string()) {
    const auto driver=qualifiedDriver(model_->doc(),id,showValue(f[key]));
    const auto parsed=cad::parseDocument(model_->doc().dump());
    bool independent=parsed.parameters.contains(f[key].get<std::string>()) && parsed.parameters.at(f[key].get<std::string>()).is_number();
    for (const auto& part : parsed.parts)
      if (driver==QString::fromStdString(part.id)+"."+showValue(f[key]))
        independent=part.parameters.contains(f[key].get<std::string>()) && part.parameters.at(f[key].get<std::string>()).is_number();
    if (!independent) { updateDepthHandle(); modifyField(id,QString::fromStdString(key),QCursor::pos()); return; }
    edit({parameterEdit(model_->doc(),driver,depth)},label,editGroup_);
  }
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
  dimensions_->clear();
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
  treeBox_->show();
  details_->tabBar()->show();
  corner_->hide();
  sketchCorner_->hide();
  markupRail_->show();
  viewPresets_->show();
  placeCorner();
  commands_->button("sketch")->setEnabled(true);
  commands_->button("sketch-extrude")->hide();
  commands_->setFullTools(fullToolsAct_->isChecked(), false);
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

QString MainWindow::selectionContext() const {
  QStringList parts;
  BuildPtr b = model_->last();
  for (const Pick& p : viewer_->picks()) {
    if (p.kind == "mesh") { parts << ownerLabel(p.feature); continue; }
    if (p.kind == "body") {  // the whole body: an assembly part, or the one solid
      QString name;
      for (const auto& pt : model_->doc().value("parts", json::array()))
        if (QString::fromStdString(pt.value("id", "")) == p.feature) name = QString::fromStdString(pt.value("name", pt.value("id", "")));
      parts << (p.feature.isEmpty() ? QString("the whole body") : QString("the whole body of part \"%1\" [%2]").arg(name, p.feature));
      continue;
    }
    QString d = QString("%1 %2").arg(p.kind).arg(p.index);
    if (b && b->body && p.kind == "face") {
      const auto& fi = model_->kernelUnsafe().faces(b->body);  // caches are filled on the worker; read-only here
      if (p.index < int(fi.size())) {
        const cad::FaceInfo& f = fi[p.index];
        if (f.kind == cad::SurfaceKind::Plane) d += QString(" (plane, normal %1 %2 %3)").arg(f.normal.x, 0, 'g', 3).arg(f.normal.y, 0, 'g', 3).arg(f.normal.z, 0, 'g', 3);
        else if (f.radius > 0) d += QString(" (round, r %1)").arg(f.radius, 0, 'g', 4);
      }
    }
    if (!p.feature.isEmpty()) d += " of " + ownerLabel(p.feature);
    parts << d;
  }
  if (parts.isEmpty()) {
    for (const QString& id : tree_->selectedIds()) parts << ownerLabel(id);
  }
  return parts.join("; ");
}

json MainWindow::selectionJson() const {
  json out = json::array();
  for (const Pick& p : viewer_->picks()) out.push_back({{"kind", p.kind.toStdString()}, {"index", p.index}, {"feature", p.feature.toStdString()}});
  if (out.empty()) for (const QString& id : tree_->selectedIds()) out.push_back({{"kind", "feature"}, {"feature", id.toStdString()}});
  return out;
}

QImage MainWindow::screenshot() {
  QImage shot = grab().toImage();
  QRect r(viewer_->mapTo(this, QPoint(0, 0)), viewer_->size());
  QImage view = viewer_->grabView(int(r.width() * devicePixelRatioF()), int(r.height() * devicePixelRatioF()));
  if (!view.isNull()) {
    QPainter p(&shot);
    p.drawImage(QRectF(r.topLeft(), QSizeF(r.size())), view);
    if (dimensions_->isVisible()) { p.translate(r.topLeft()); dimensions_->draw(p); }
  }
  return shot;
}

QImage MainWindow::viewShot() {
  if (stageStack_->currentWidget() != viewArea_) return {};
  // Big enough to read, small enough to send: at most 1400 px wide.
  double scale = std::min(1.0, 1400.0 / std::max(1, viewer_->width()));
  return viewer_->grabView(int(viewer_->width() * scale), int(viewer_->height() * scale));
}

void MainWindow::setEditRadiusForTest(double value) {
  const auto driver=qualifiedDriver(model_->doc(),editId_,showValue(featureJson(editId_).at("r")));
  edit({parameterEdit(model_->doc(),driver,value)},"Edit radius",editGroup_);
}

void MainWindow::runEditPerfCheck(const QString& path) {
  editPerfReport_ = {{"radii", json::array()}, {"picks", json::array()}, {"accepted", false}, {"maxUiGapMs", 0}};
  auto heartbeatClock = std::make_shared<QElapsedTimer>();
  heartbeatClock->start();
  auto* heartbeat = new QTimer(this);
  connect(heartbeat, &QTimer::timeout, this, [this, heartbeatClock]() {
    const qint64 gap = heartbeatClock->restart();
    editPerfReport_["maxUiGapMs"] = std::max<qint64>(editPerfReport_["maxUiGapMs"].get<qint64>(), gap);
  });
  heartbeat->start(50);

  auto waitStart = std::make_shared<QElapsedTimer>();
  waitStart->start();
  auto whenIdle = std::make_shared<std::function<void(std::function<void()>)>>();
  *whenIdle = [this, whenIdle, waitStart, path](std::function<void()> then) {
    const bool current = model_->last() && model_->last()->version == model_->version();
    if (current && !model_->busy() && !editSelectionBusy_) { QTimer::singleShot(0, this, then); return; }
    if (waitStart->elapsed() > 10 * 60 * 1000) {
      editPerfReport_["error"] = "timed out waiting for the edit preview";
      runShot(path, false);
      return;
    }
    QTimer::singleShot(50, this, [whenIdle, then]() { (*whenIdle)(then); });
  };
  auto record = [this](const char* group, const QString& action, qint64 started, quint64 rebuilds,
                       quint64 displays, quint64 dropped) {
    json step = {{"action", action.toStdString()}, {"ms", static_cast<double>(started)},
                 {"rebuilds", model_->rebuildCount() - rebuilds},
                 {"displays", viewer_->displayCount() - displays},
                 {"droppedResults", model_->droppedResultCount() - dropped},
                 {"engineMs", model_->last() ? model_->last()->ms : 0}};
    editPerfReport_[group].push_back(step);
    qInfo().noquote() << "[perf] edit step " << QString::fromStdString(step.dump());
  };

  auto finish = [this, path, heartbeat, heartbeatClock, record](quint64 rebuilds, quint64 displays, quint64 dropped) {
    QElapsedTimer elapsed;
    elapsed.start();
    acceptEdit();
    record("accept", "accept", elapsed.elapsed(), rebuilds, displays, dropped);
    editPerfReport_["accepted"] = editId_.isEmpty();
    editPerfReport_["maxUiGapMs"] = std::max<qint64>(editPerfReport_["maxUiGapMs"].get<qint64>(), heartbeatClock->elapsed());
    heartbeat->stop();
    heartbeat->deleteLater();
    QTimer::singleShot(0, this, [this, path]() { runShot(path, false); });
  };
  auto radiusStep = std::make_shared<std::function<void(int)>>();
  auto pickStep = std::make_shared<std::function<void(int)>>();
  auto burstStep = std::make_shared<std::function<void()>>();
  *pickStep = [this, whenIdle, record, finish, pickStep, path](int step) {
    if (step == 2) {
      finish(model_->rebuildCount(), viewer_->displayCount(), model_->droppedResultCount());
      return;
    }
    const int index = editSelectionIds_.value(step == 0 ? 0 : 1, -1);
    if (index < 0) {
      editPerfReport_["error"] = "not enough selected edges for the performance scenario";
      runShot(path, false);
      return;
    }
    QElapsedTimer elapsed;
    elapsed.start();
    const quint64 rebuilds = model_->rebuildCount(), displays = viewer_->displayCount(), dropped = model_->droppedResultCount();
    const quint64 version = model_->version();
    toggleEditPick(index);
    auto changed = std::make_shared<std::function<void()>>();
    *changed = [this, whenIdle, record, pickStep, elapsed, rebuilds, displays, dropped, version, index, step, changed]() {
      if (model_->version() == version) { QTimer::singleShot(25, this, *changed); return; }
      (*whenIdle)([this, record, pickStep, elapsed, rebuilds, displays, dropped, index, step]() {
        record("picks", QString("toggle edge %1").arg(index), elapsed.elapsed(), rebuilds, displays, dropped);
        (*pickStep)(step + 1);
      });
    };
    QTimer::singleShot(25, this, *changed);
  };
  *burstStep = [this, whenIdle, record, pickStep, path]() {
    auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
    if (!radius) {
      editPerfReport_["error"] = "radius field not found for burst";
      runShot(path, false);
      return;
    }
    QElapsedTimer elapsed;
    elapsed.start();
    const quint64 rebuilds = model_->rebuildCount(), displays = viewer_->displayCount(), dropped = model_->droppedResultCount();
    for (double value : {0.25, 0.35, 0.45}) {
      if (radius->isReadOnly()) setEditRadiusForTest(value);
      else { radius->setText(QString::number(value)); editPanel_->flush(); }
    }
    (*whenIdle)([this, record, pickStep, elapsed, rebuilds, displays, dropped]() {
      record("burst", "three rapid radius edits", elapsed.elapsed(), rebuilds, displays, dropped);
      (*pickStep)(0);
    });
  };
  *radiusStep = [this, whenIdle, record, radiusStep, burstStep, path](int step) {
    if (step == 3) { (*burstStep)(); return; }
    auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
    if (!radius) {
      editPerfReport_["error"] = "radius field not found";
      runShot(path, false);
      return;
    }
    QElapsedTimer elapsed;
    elapsed.start();
    const quint64 rebuilds = model_->rebuildCount(), displays = viewer_->displayCount(), dropped = model_->droppedResultCount();
    const double value = 0.2 + step * 0.1;
    if (radius->isReadOnly()) setEditRadiusForTest(value);
    else { radius->setText(QString::number(value)); editPanel_->flush(); }
    (*whenIdle)([this, record, radiusStep, elapsed, rebuilds, displays, dropped, step, value]() {
      record("radii", QString("radius %1").arg(value), elapsed.elapsed(), rebuilds, displays, dropped);
      (*radiusStep)(step + 1);
    });
  };
  (*radiusStep)(0);
}

void MainWindow::runShot(const QString& path, bool demoMarks) {
  // --demo on an empty part: the part appears while the welcome screen is up (as when
  // Claude builds the first features), then the marks are drawn on it.
  int start = 2500;
  if (demoMarks && model_->doc().value("features", json::array()).empty() && model_->path().isEmpty()) {
    QTimer::singleShot(1500, this, [this]() { if (stageStack_->currentWidget() == welcome_) startPlate(); });
    start = 3500;
  }
  // Big imports (a PCB with hundreds of parts) take longer than the usual pause: wait until the
  // STEP check and the rebuild are done (at most 10 minutes), then the usual pause.
  auto waited = std::make_shared<QElapsedTimer>();
  waited->start();
  auto whenLoaded = std::make_shared<std::function<void(std::function<void()>)>>();
  *whenLoaded = [this, waited, whenLoaded](std::function<void()> then) {
    if ((checkingSteps_ || boardImports_ > 0 || model_->busy() || editSelectionBusy_) && waited->elapsed() < 10 * 60 * 1000)
      QTimer::singleShot(250, this, [whenLoaded, then]() { (*whenLoaded)(then); });
    else
      then();
  };
  // CAD_MARKUP_DEMO_OPS='[{"op": ...}]': once the model is shown, apply these document ops (one
  // undoable edit), let it rebuild and redisplay, then carry on (the report says what was kept).
  if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_OPS") && !demoOpsDone_) {
    QTimer::singleShot(start, this, [this, whenLoaded, path, demoMarks]() {
      (*whenLoaded)([this, path, demoMarks]() {
        demoOpsDone_ = true;
        try {
          const json ops = json::parse(qEnvironmentVariable("CAD_MARKUP_DEMO_OPS").toStdString());
          model_->apply(ops.get<std::vector<json>>(), "Demo edit");
        } catch (const std::exception& e) {
          qWarning().noquote() << "CAD_MARKUP_DEMO_OPS:" << e.what();
        }
        QTimer::singleShot(100, this, [this, path, demoMarks]() { runShot(path, demoMarks); });
      });
    });
    return;
  }
  if (qEnvironmentVariable("CAD_MARKUP_DEMO_EDIT_PERF") == "session" && editPerfReport_.is_null()) {
    QTimer::singleShot(start, this, [this, whenLoaded, path]() {
      (*whenLoaded)([this, path]() { runEditPerfCheck(path); });
    });
    return;
  }
  QTimer::singleShot(start, this, [this, whenLoaded, path, demoMarks, start]() {
   (*whenLoaded)([this, path, demoMarks, start]() {
   QTimer::singleShot(model_->last() && model_->last()->ms > 2000 ? start : 0, this, [this, path, demoMarks]() {
    auto mouse = [this](QEvent::Type t, QPointF at, Qt::MouseButton b, Qt::MouseButtons held) {
      QMouseEvent e(t, at, viewer_->mapToGlobal(at), b, held, Qt::NoModifier);
      QApplication::sendEvent(viewer_, &e);
    };
    // The nearest point to (fx, fy) (fractions of the view) that is on the model, so the
    // demo marks land on any part, not only the one they were placed for.
    auto snap = [this](QPointF f) {
      auto hits = [this](QPointF g) { return viewer_->hitsModel(QPointF(viewer_->width() * g.x(), viewer_->height() * g.y())); };
      if (hits(f)) return f;
      for (double r = 0.02; r < 0.5; r += 0.02)
        for (int k = 0; k < 16; ++k) {
          QPointF g = f + QPointF(r * std::cos(k * M_PI / 8), r * std::sin(k * M_PI / 8));
          if (g.x() > 0.02 && g.x() < 0.98 && g.y() > 0.02 && g.y() < 0.98 && hits(g)) return g;
        }
      return f;
    };
    auto click = [&](double fx, double fy) {
      QPointF s = snap(QPointF(fx, fy));
      QPointF at(viewer_->width() * s.x(), viewer_->height() * s.y());
      mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
      mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
    };
    auto drag = [&](QList<QPointF> pts) {
      QPointF shift = snap(pts.first()) - pts.first();
      for (QPointF& p : pts) p += shift;
      auto px = [this](QPointF f) { return QPointF(viewer_->width() * f.x(), viewer_->height() * f.y()); };
      mouse(QEvent::MouseButtonPress, px(pts.first()), Qt::LeftButton, Qt::LeftButton);
      for (const QPointF& p : pts) mouse(QEvent::MouseMove, px(p), Qt::NoButton, Qt::LeftButton);
      mouse(QEvent::MouseButtonRelease, px(pts.last()), Qt::LeftButton, Qt::NoButton);
    };
    if (demoMarks && stageStack_->currentWidget() == viewArea_) {
      setTool("pin");
      click(0.78, 0.30);
      markup_->setNote(markup_->marks().value(0).uid, "Make this wall 2 mm thinner");
      markup_->setIntent("add");
      intentButtons_["add"]->setChecked(true);
      setTool("pen");
      QList<QPointF> stroke;
      for (int i = 0; i <= 24; ++i) stroke << QPointF(0.30 + 0.012 * i, 0.68 + 0.03 * std::sin(i / 3.0));
      drag(stroke);
      if (!markup_->isEmpty()) markup_->setNote(markup_->marks().back().uid, "A rib along here");
      markup_->setIntent("remove");
      intentButtons_["remove"]->setChecked(true);
      setTool("arrow");
      click(0.62, 0.55);
      markup_->setIntent("note");
      intentButtons_["note"]->setChecked(true);
      setTool("measure");
      click(0.40, 0.25);
      click(0.62, 0.40);
      setTool("pin");
      // CAD_MARKUP_DEMO_EDIT: drag mark 1's badge to another spot, then Ctrl+Z the last mark.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_EDIT") && markup_->count() == 4) {
        P3 a = markup_->marks()[0].points[0];
        QPointF from = viewer_->toScreenPublic(a);

        QPointF to = snap(QPointF(0.5, 0.5));
        to = QPointF(viewer_->width() * to.x(), viewer_->height() * to.y());
        mouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        for (int i = 1; i <= 10; ++i) mouse(QEvent::MouseMove, from + (to - from) * (i / 10.0), Qt::NoButton, Qt::LeftButton);
        mouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
        undoAct_->trigger();
      }
    }
    // CAD_MARKUP_DEMO_SHEET: draw a sketch sheet with the Sketchbook tools, like a user.
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_SHEET")) {
      newSheet();
      // CAD_MARKUP_DEMO_LINK=n: click the "#n" link in Claude's reply.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_LINK")) {
        QString url = "cadfeature:" + qEnvironmentVariable("CAD_MARKUP_DEMO_LINK");
        for (QLabel* l : chat_->findChildren<QLabel*>())
          if (l->text().contains("(" + url + ")")) { emit l->linkActivated(url); break; }
      }
      QApplication::processEvents();
      sheetView_->fit();
      auto at = [this](double x, double y, QEvent::Type t) {
        QPointF px = sheetView_->toScreen(QPointF(x, y));
        QMouseEvent e(t, px, sheetView_->mapToGlobal(px), Qt::LeftButton, t == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(sheetView_, &e);
      };
      auto clicks = [&](const QString& tool, std::initializer_list<QPointF> pts) {
        sheetView_->setTool(tool);
        for (QPointF p : pts) { at(p.x(), p.y(), QEvent::MouseButtonPress); at(p.x(), p.y(), QEvent::MouseButtonRelease); }
      };
      clicks("rect", {{0, 0}, {60, 40}});
      clicks("circle", {{15, 20}, {20, 20}});
      clicks("circle", {{45, 20}, {50, 20}});
      clicks("arc", {{30, 40}, {38, 40}, {22, 40}});
      clicks("dim", {{0, 0}, {60, 0}, {30, -8}});
      clicks("dim", {{60, 0}, {60, 40}, {68, 20}});
      clicks("line", {{-10, 20}, {-25, 20}});
      sheetView_->setTool("line");
      at(-25, 30, QEvent::MouseMove);
      sheetView_->fit();
    }
    // CAD_MARKUP_DEMO_SEND: also send a message (with a test stand-in for Claude Code).
    int wait = 600;
    // The debounce and repair scenarios specifically exercise a local radius.
    if ((qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_DEBOUNCE") || qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_REPAIR")) &&
        !editId_.isEmpty() && featureJson(editId_).value("r",json()).is_string()) {
      edit({{{"op","set"},{"id",editId_.toStdString()},{"path","r"},{"value",2}}},"Make independent",editGroup_);
      editPanel_->showFeature(featureJson(editId_),model_->doc(),model_->last());
    }
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_DEBOUNCE") && !editId_.isEmpty()) {
      auto* name = editPanel_->findChild<QLineEdit*>("edit:name");
      auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
      if (name && radius) {
        name->setText("Debounced fillet");
        radius->setText("1.25");
        emit name->editingFinished();
        wait = 1200;
      }
    }
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_NUMERIC") && !editId_.isEmpty()) {
      auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
      if (radius) {
        editTestReport_["normal"] = radius->text().toStdString();
        editPanel_->setExpressionMode(true);
        radius = editPanel_->findChild<QLineEdit*>("edit:r");
        editTestReport_["expression"] = radius ? radius->text().toStdString() : "";
        editPanel_->setExpressionMode(false);
        radius = editPanel_->findChild<QLineEdit*>("edit:r");
        if (radius) {
          editTestReport_["protected"]=radius->isReadOnly();
          radius->setText("2.5");
          editPanel_->flush();
        }
      }
    }
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_REPAIR") && !editId_.isEmpty()) {
      auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
      if (radius) {
        radius->setText("-1");
        editPanel_->flush();
        askAiToRepair(editId_);
        wait = 5000;
      }
    }
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_SEND")) {
      chat_->sendText(qEnvironmentVariable("CAD_MARKUP_DEMO_SEND"));
      wait = qMax(5000, qEnvironmentVariableIntValue("CAD_MARKUP_DEMO_WAIT_MS"));
      // CAD_MARKUP_DEMO_ALLOW: click Allow on the permission card Claude asks for.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_ALLOW"))
        QTimer::singleShot(3000, this, [this]() {
          for (QPushButton* b : chat_->findChildren<QPushButton*>())
            if (b->text() == "Allow" && b->isVisible()) { b->click(); break; }
        });
    }
    QTimer::singleShot(wait, this, [this, path, snap]() {
      const QStringList initiallyCollapsed = tree_->collapsedParts();
      // CAD_MARKUP_DEMO_EDIT with a send: click the first mark row of the sent message, which
      // shows its marks on the model again.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_EDIT"))
        for (QLabel* l : chat_->findChildren<QLabel*>())
          if (l->property("recallIndex").isValid() && l->property("recallIndex").toInt() == 0) {
            QMouseEvent e(QEvent::MouseButtonPress, QPointF(2, 2), l->mapToGlobal(QPointF(2, 2)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(l, &e);
            break;
          }
      // CAD_MARKUP_DEMO_LINK=n: click the "#n" link in Claude's reply.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_LINK")) {
        QString url = "cadfeature:" + qEnvironmentVariable("CAD_MARKUP_DEMO_LINK");
        for (QLabel* l : chat_->findChildren<QLabel*>())
          if (l->text().contains("(" + url + ")")) { emit l->linkActivated(url); break; }
      }
      auto treeClick = [this](QTreeWidgetItem* it, double x) {
        tree_->scrollToItem(it);
        QApplication::processEvents();
        QPointF at(tree_->visualItemRect(it).left() + x, tree_->visualItemRect(it).center().y());
        for (QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
          QMouseEvent click(type, at, tree_->viewport()->mapToGlobal(at.toPoint()), Qt::LeftButton,
                            type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
          QApplication::sendEvent(tree_->viewport(), &click);
        }
      };
      // CAD_MARKUP_DEMO_FOLDER=part/name: open the part, then click a folder label to select its features.
      const QString folderSpec = qEnvironmentVariable("CAD_MARKUP_DEMO_FOLDER");
      if (!folderSpec.isEmpty()) {
        const QString part = folderSpec.section('/', 0, 0), folder = folderSpec.section('/', 1);
        tree_->setPartCollapsed(part, false);
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
          QTreeWidgetItem* it = tree_->topLevelItem(i);
          if (it->text(0) != folder || !it->toolTip(0).startsWith("Folder \"")) continue;
          treeClick(it, 100);
          break;
        }
      }
      const QString suppressFolder = qEnvironmentVariable("CAD_MARKUP_DEMO_FOLDER_SUPPRESS");
      if (!suppressFolder.isEmpty()) {
        tree_->setFolderSuppressed(suppressFolder.section('/', 0, 0), suppressFolder.section('/', 1), true);
        if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_FOLDER_UNDO")) model_->undo();
      }
      // CAD_MARKUP_DEMO_PARTS="hide=bezel;transparent=acrylic_window;hover": part view states, and
      // a mouse move over the middle of the view (hovering lights up that part's tree row).
      for (const QString& item : qEnvironmentVariable("CAD_MARKUP_DEMO_PARTS").split(';', Qt::SkipEmptyParts)) {
        if (item == "hover") {
          QPointF mid(viewer_->width() / 2.0, viewer_->height() / 2.0);
          QMouseEvent move(QEvent::MouseMove, mid, viewer_->mapToGlobal(mid), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
          QApplication::sendEvent(viewer_, &move);
        } else {
          partAction(item.section('=', 1), item.section('=', 0, 0));
        }
      }
      // CAD_MARKUP_DEMO_COMMANDS="select=lid_sketch;extrude;set=depth:4;accept": select tree rows,
      // run command-bar commands, change a field of the feature being edited, OK / Cancel.
      // Each step waits for the rebuild it started.
      for (const QString& item : qEnvironmentVariable("CAD_MARKUP_DEMO_COMMANDS").split(';', Qt::SkipEmptyParts)) {
        if (item.startsWith("select=")) tree_->selectIds(item.mid(7).split(',', Qt::SkipEmptyParts));
        else if (item.startsWith("chat=")) {
          const auto key=item.mid(5).section(':',0,0);
          auto* combo=chat_->findChild<QComboBox*>("chat"+key);
          const auto value=item.section(':',1);
          const int index=combo ? combo->findData(value) : -1;
          if (index<0 || !combo->isEnabled()) demoProblems_<<item+": unavailable";
          else {
            combo->setCurrentIndex(index);
            emit combo->activated(index);
          }
        }
        else if (item=="chatopen") {
          QTimer poll;
          QElapsedTimer clock;
          clock.start();
          bool clicked=false;
          connect(&poll,&QTimer::timeout,this,[&] {
            auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!d || d->objectName()!="chatPicker") return;
            if (clock.elapsed()>10000) { demoProblems_<<"Chat picker timeout"; d->reject(); return; }
            auto* rows=d->findChild<QTreeWidget*>();
            if (!clicked && rows && rows->isEnabled() && rows->topLevelItemCount()) {
              clicked=true;
              rows->setCurrentItem(rows->topLevelItem(0));
              d->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Open)->click();
            }
          });
          poll.start(100);
          chat_->findChild<QToolButton*>("browseChats")->click();
        }
        else if ((item.startsWith("chatclick=") || item.startsWith("chatenter=") || item.startsWith("chatqueue=") || item=="chatcancel") &&
                 qEnvironmentVariableIsSet("CAD_MARKUP_CODEX") && qEnvironmentVariableIsSet("CAD_MARKUP_CLAUDE")) {
          if (item=="chatcancel") {
            auto* b=chat_->findChild<QPushButton*>("cancelFollowUp");
            if (b && b->isEnabled()) b->click();
            else demoProblems_<<"No queued message to cancel";
          } else {
            auto* editor=chat_->findChild<QPlainTextEdit*>();
            auto* button=chat_->findChild<QToolButton*>("sendBtn");
            editor->setPlainText(item.mid(10));
            if (!item.startsWith("chatclick=")) {
              QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,item.startsWith("chatqueue=")?Qt::ControlModifier:Qt::NoModifier);
              QApplication::sendEvent(editor,&enter);
            } else button->click();
            if (!editor->toPlainText().isEmpty()) demoProblems_<<"Follow-up was not accepted";
          }
        }
        else if (item.startsWith("chatsend=") && qEnvironmentVariableIsSet("CAD_MARKUP_CODEX") &&
                 qEnvironmentVariableIsSet("CAD_MARKUP_CLAUDE")) {
          chat_->sendText(item.mid(9));
          QElapsedTimer wait;
          wait.start();
          while (chat_->anyBusy() && wait.elapsed()<12000)
            QApplication::processEvents(QEventLoop::AllEvents,30);
        }
        else if (item == "corner-ok" || item == "corner-cancel") {
          auto* b = sketchCorner_->findChild<QToolButton*>(item == "corner-ok" ? "ok" : "cancel");
          if (b && sketchEditor_->childAt(b->mapTo(sketchEditor_, b->rect().center())) == b) b->click();
        }
        else if (item.startsWith("sketch=")) newSketch(item.mid(7).toStdString());
        else if (item.startsWith("tool=")) sketchEditor_->setTool(item.mid(5));
        else if (item.startsWith("at=")) sketchEditor_->clickAt(item.mid(3).section(',', 0, 0).toDouble(), item.mid(3).section(',', 1).toDouble());
        else if (item == "endchain") sketchEditor_->finishChain();
        else if (item.startsWith("skdrag=")) {  // skdrag=x0,y0,x1,y1: a mouse drag in the sketch (mm)
          const QStringList v = item.mid(7).split(',');
          if (v.size() == 4) sketchEditor_->dragFromTo(v[0].toDouble(), v[1].toDouble(), v[2].toDouble(), v[3].toDouble());
        }
        else if (item == "skdelete") sketchEditor_->deleteSelected();  // the Delete key in the sketch
        // Steps a person takes, through the real widgets: the mouse moves, presses and lets go on
        // the button, tree row or view; keys go to whatever has the focus then.
        else if (item.startsWith("viewclick=")) {  // viewclick=x,y,z: a click in the 3D view at that model point
          const QStringList c = item.mid(10).split(',');
          if (c.size() == 3) humanClick(viewer_, viewer_->toScreenPublic(P3{c[0].toDouble(), c[1].toDouble(), c[2].toDouble()}).toPoint());
        }
        else if (item == "fulltools" || item == "reviewtools") fullToolsAct_->setChecked(item == "fulltools");
        else if (item.startsWith("click=")) {  // click=extrude: its tab (if not shown), then its button
          const QString id = item.mid(6);
          QToolButton* tab = commands_->tabButtonFor(id);
          if (tab && !tab->isChecked()) humanClick(tab, tab->rect().center());
          QToolButton* b = commands_->button(id);
          if (b && b->isVisible() && b->isEnabled() && !b->menu()) humanClick(b, b->rect().center());
          else demoProblems_ << "click=" + id + ": no button to click";
        }
        else if (item.startsWith("treeenter=")) {  // treeenter=Boom Top-3: double-click that row (opens it in the tree)
          if (!tree_->enterRow(item.mid(10))) demoProblems_ << item + ": no such row";
        }
        else if (item.startsWith("crumb=")) {  // crumb=back / crumb=scope:<key>: a breadcrumb link
          emit treeCrumbs_->linkActivated(item.mid(6));
        }
        else if (item.startsWith("openpart=")) openPartFrom(item.mid(9));  // openpart=<file>: Open part from the tree
        else if (item.startsWith("treeopen=")) {  // treeopen=Boom Top: that row's chevron
          if (!tree_->toggleRow(item.mid(9))) demoProblems_ << item + ": no such row";
        }
        else if (item.startsWith("treedouble=")) {
          const auto target=item.mid(11);
          const auto r=tree_->rowRect(target.section('=',0,0));
          if (r.isValid() && target.startsWith("param:")) {
            QTimer::singleShot(100,this,[this,target] {
              auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
              if (!dialog || dialog->objectName()!="modifyDimension") { demoProblems_<<"Missing parameter editor"; return; }
              auto* input=dialog->findChild<QLineEdit*>("modifyValue");
              input->setText(target.section('=',1));
              auto* apply=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
              if (apply->isEnabled()) apply->click();
              else {demoProblems_<<"Invalid parameter edit"; dialog->reject();}
            });
          }
          if (r.isValid()) {
            const QPoint pos(r.left()+r.width()/3,r.center().y());
            humanClick(tree_->viewport(),pos);
            QMouseEvent e(QEvent::MouseButtonDblClick,pos,tree_->viewport()->mapToGlobal(pos),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(tree_->viewport(),&e);
            QMouseEvent up(QEvent::MouseButtonRelease,pos,tree_->viewport()->mapToGlobal(pos),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(tree_->viewport(),&up);
          } else demoProblems_<<item+": no such row";
        }
        else if (item.startsWith("modify=")) {
          const auto parts=item.mid(7).split(':');
          bool found=false;
          const auto visible=dimensions_->items;
          for (auto dim : visible) if (dim.path==parts.value(0)) {
            found=true;
            const QPoint pos=dim.hit.center().toPoint();
            QTimer::singleShot(100,this,[this,parts,path]{
              auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
              if (!dialog) {demoProblems_<<"Modify did not open";return;}
              if (parts.value(1)=="capture") {
                auto image=screenshot();
                QPainter painter(&image);
                painter.drawPixmap(mapFromGlobal(dialog->mapToGlobal(QPoint())),dialog->grab());
                painter.end();
                image.save(path+".modify.png");
                dialog->reject();
                return;
              }
              auto* mode=dialog->findChild<QComboBox*>("dimensionMode");
              if (mode && parts.value(1)!="default" && parts.value(1)!="cancel") {
                const int i=mode->findData(parts.value(1));
                if (i<0) { demoProblems_<<"Missing Modify option"; dialog->reject(); return; }
                mode->setCurrentIndex(i);
              }
              auto* input=dialog->findChild<QLineEdit*>("modifyValue");
              if (input) input->setText(parts.mid(2).join(":"));
              if (parts.value(1)=="cancel") { QTimer::singleShot(800,dialog,&QDialog::reject); return; }
              auto* buttons=dialog->findChild<QDialogButtonBox*>();
              if (!buttons || !buttons->button(QDialogButtonBox::Ok)->isEnabled()) {
                demoProblems_<<"Invalid dimension input"; dialog->reject();
              } else buttons->button(QDialogButtonBox::Ok)->click();
            });
            QMouseEvent e(QEvent::MouseButtonDblClick,pos,viewer_->mapToGlobal(pos),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(viewer_,&e);
            break;
          }
          if (!found) demoProblems_<<item+": no dimension";
        }
        else if (item.startsWith("treeclick=")) {  // treeclick=XZ: a click on that row's name
          const QRect r = tree_->rowRect(item.mid(10));
          if (r.isValid()) humanClick(tree_->viewport(), QPoint(r.left() + r.width() / 3, r.center().y()));
          else demoProblems_ << item + ": no such row";
        }
        else if (item.startsWith("key=")) {  // key=Escape / Ctrl+Alt+M: pressed with the focus where it is
          const QKeySequence k(item.mid(4));
          bool custom = false;  // a custom shortcut (sent events do not reach Qt's shortcut map)
          for (QAction* a : customKeys_)
            if (!k.isEmpty() && a->shortcut() == k) { a->trigger(); custom = true; }
          QWidget* target = QApplication::focusWidget() ? QApplication::focusWidget() : static_cast<QWidget*>(this);
          if (!custom && !k.isEmpty())
            for (QEvent::Type type : {QEvent::KeyPress, QEvent::KeyRelease}) {
              QKeyEvent e(type, k[0].key(), k[0].keyboardModifiers());
              QApplication::sendEvent(target, &e);
            }
        }
        else if (item.startsWith("checkpoint=")) {  // what a test checks, now, in <shot>-<name>.json (one run, many scenarios)
          QString base = path;
          base.replace(QRegularExpression(R"(\.png$)", QRegularExpression::CaseInsensitiveOption), "");
          QFile cf(base + "-" + item.mid(11) + ".json");
          if (cf.open(QIODevice::WriteOnly)) cf.write(QByteArray::fromStdString(interactionState().dump(2)));
        }
        else if (item=="roundtrip") {
          const auto copy=path+".roundtrip.cad.json";
          if (!editId_.isEmpty() || QFile::exists(copy) || !saveTo(copy) || !openFile(copy))
            demoProblems_<<"Save and reopen failed";
        }
        else if (item == "reload") {  // start the next scenario from the file as saved
          endPlanePick();
          pendingSketchTool_.clear();
          viewer_->clearPicks();
          tree_->selectIds({});
          openFile(model_->path());
          model_->markSaved();
        }
        else if (item.startsWith("skadd=")) {  // skadd=x,y: a Ctrl-click in the sketch (adds to the selection)
          sketchEditor_->clickAt(item.mid(6).section(',', 0, 0).toDouble(), item.mid(6).section(',', 1).toDouble(), Qt::ControlModifier);
        }
        else if (item.startsWith("skrelate=")) sketchEditor_->relateSelection(item.mid(9));  // a button of the relation bar
        else if (item.startsWith("skvalue=")) sketchEditor_->enterValue(item.mid(8));  // typed in the dimension box, Enter
        else if (item.startsWith("rollbar="))  // drag the rollback bar below a feature, or to the end
          tree_->dropRollbackBarAt(item.mid(8) == "end" ? 100000 : tree_->rowCenterY(item.mid(8)) + 1);
        else if (item.startsWith("pickent=")) sketchEditor_->selectEntity(item.mid(8).toInt());
        else if (item.startsWith("offset=")) sketchEditor_->offsetSelected(item.mid(7).toDouble());
        else if (item.startsWith("chamfer="))
          sketchEditor_->filletCorner(item.mid(8).section(':', 0, 0).toInt(), item.mid(8).section(':', 1, 1), item.mid(8).section(':', 2).toDouble(), true);
        else if (item.startsWith("corner="))
          sketchEditor_->filletCorner(item.mid(7).section(':', 0, 0).toInt(), item.mid(7).section(':', 1, 1), item.mid(7).section(':', 2).toDouble());
        else if (item.startsWith("pick=")) {  // pick=edge:3,7
          QList<Pick> picks;
          for (const QString& n : item.mid(5).section(':', 1).split(',', Qt::SkipEmptyParts)) picks.push_back(Pick{item.mid(5).section(':', 0, 0), n.toInt(), {}});
          if (const BuildPtr b = model_->last())  // a face knows its feature (and so its part)
            for (Pick& pk : picks)
              if (pk.kind == "face" && pk.index >= 0 && size_t(pk.index) < b->faceOwner.size()) pk.feature = QString::fromStdString(b->faceOwner[size_t(pk.index)]);
          if (!editId_.isEmpty() && !picks.isEmpty() && picks.first().kind == editPanel_->pickKind()) toggleEditPick(picks.first().index);  // inside a command: add it
          else viewer_->setPicks(picks);
          if (editId_.isEmpty()) updateDepthHandle();  // Instant3D arrow, as a click shows it
        }
        else if (item.startsWith("viewpick=")) {  // viewpick=edge:N: a click in the view on that edge, inside a command
          // The view sends its whole selection (the feature's edges, with the clicked one toggled).
          const QString kind = item.mid(9).section(':', 0, 0);
          const int n = item.mid(9).section(':', 1).toInt();
          QList<int> now(editSelectionIds_.begin(), editSelectionIds_.end());
          if (now.contains(n)) now.removeAll(n);
          else now << n;
          QList<Pick> picks;
          for (int i : now) picks.push_back(Pick{kind, i, {}});
          emit viewer_->picked(picks);
        }
        else if (item == "accept") acceptEdit();
        else if (item == "undo") undoAct_->trigger();
        else if (item == "prevview") viewer_->previousView();
        else if (item.startsWith("preset=")) {
          if (auto* button = viewPresets_->findChild<QToolButton*>("view-" + item.mid(7))) button->click();
        }
        else if (item.startsWith("view=")) viewer_->setView(item.mid(5));
        else if (item == "mate" || item.startsWith("mate=")) addMate(item.mid(5));
        else if (item.startsWith("triad=")) {  // triad=part:axis:amount[:rotate]: Move with Triad, dragged that far
          const QStringList t = item.mid(6).split(':');
          toggleTriad(t.value(0));
          if (t.size() >= 3) moveWithTriad(t.value(0), t.value(1).toInt(), t.value(2).toDouble(), t.value(3) == "rotate");
        }
        else if (item.startsWith("insert=")) insertComponent(item.mid(7));  // insert=path: Insert Component
        else if (item.startsWith("partdrag=")) {  // partdrag=part:dx,dy[,steps]
          const QStringList d = item.mid(9).section(':', 1).split(',');
          const int steps = std::clamp(d.value(2).toInt(), 1, 1000);
          auto waitForDrag = [this] {
            QElapsedTimer w;
            w.start();
            while ((dragBusy_ || dragPending_ || physicsMoving()) && w.elapsed() < 30000) QApplication::processEvents(QEventLoop::AllEvents, 20);
            QApplication::processEvents();
            return w.nsecsElapsed() / 1e6;
          };
          // Default: a burst of moves while the first solve runs. With a step
          // count, wait after each move to sample a complete series of poses.
          dragStepMs_.clear();
          viewer_->simulatePartDrag(item.mid(9).section(':', 0, 0), d.value(0).toDouble(), d.value(1).toDouble(),
                                    d.size() < 3 ? 8 : steps, [&] {
            if (d.size() >= 3 && (dragBusy_ || dragPending_)) dragStepMs_.push_back(waitForDrag());
          });
          waitForDrag();
        }
        else if (item.startsWith("triaddrag=")) {  // triaddrag=part:axis:frac: the mouse drags that arrow's tip outward
          const QStringList t = item.mid(10).split(':');
          if (viewer_->triadPart().isEmpty()) toggleTriad(t.value(0));
          viewer_->simulateTriadDrag(t.value(1).toInt(), t.value(2).toDouble(), t.value(3) == "rotate");
        }
        else if (item.startsWith("motion=")) {
          runMotion(item.mid(7), false);
          QElapsedTimer w;
          w.start();
          while (lastMotion_.is_null() && w.elapsed() < 60000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        else if (item.startsWith("displaystate=save:")) saveDisplayState(item.mid(18));
        else if (item.startsWith("displaystate=")) applyDisplayState(item.mid(13));
        else if (item == "draftanalysis") toggleDraftAnalysis();
        else if (item.startsWith("tip=")) lastTip_ = featureTip(item.mid(4));
        else if (item.startsWith("filter=")) treeFilter_->setText(item.mid(7));
        else if (item.startsWith("open=")) {  // open=path: open another model, as File > Open
          openFile(item.mid(5));
          QElapsedTimer w;
          w.start();
          while ((model_->busy() || !model_->last() || model_->last()->version != model_->version()) && w.elapsed() < 60000)
            QApplication::processEvents(QEventLoop::AllEvents, 20);
          QApplication::processEvents();
        }
        else if (item.startsWith("drawing=")) {  // drawing=path.pdf|.dxf: make the sheet (not shown) and export it
          lastDrawing_ = json();
          const QString path = item.mid(8);
          auto* d = new DrawingDialog(model_, "Test", this);
          d->setAttribute(Qt::WA_DontShowOnScreen);
          d->options_ = drawingOptions_;
          d->rebuild([this, d, path]() {
            QString err;
            if (path.endsWith(".png", Qt::CaseInsensitive)) {  // a picture of the sheet (tests)
              QImage img(int(d->sheet().width * 4), int(d->sheet().height * 4), QImage::Format_RGB32);
              QPainter p(&img);
              paintSheet(p, d->sheet(), 4);
              p.end();
              if (!img.save(path)) err = "cannot write " + path;
            } else {
              err = path.endsWith(".dxf", Qt::CaseInsensitive) ? writeDxf(d->sheet(), path) : writePdf(d->sheet(), path);
            }
            int vis = 0, hid = 0;
            json texts = json::array();
            for (const auto& it : d->sheet().items) {
              vis += it.kind == SheetItem::Visible;
              hid += it.kind == SheetItem::Hidden;
              if (!it.text.isEmpty()) texts.push_back(it.text.toStdString());
            }
            lastDrawing_ = {{"error", err.toStdString()}, {"scale", d->sheet().scale}, {"visible", vis}, {"hidden", hid}, {"bytes", QFileInfo(path).size()}, {"texts", texts}, {"sectionAt", d->sheet().sectionAt}};
            d->deleteLater();
          });
          QElapsedTimer w;
          w.start();
          while (lastDrawing_.is_null() && w.elapsed() < 60000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        else if (item.startsWith("thickness=") || item.startsWith("undercut")) {  // undercut[=x,y,z]
          lastAnalysis_ = json();
          if (item.startsWith("undercut=")) {
            const QStringList c = item.mid(9).split(',');
            undercutAnalysis({c.value(0).toDouble(), c.value(1).toDouble(), c.value(2).toDouble()});
          } else if (item == "undercut") undercutAnalysis();
          else thicknessAnalysis(item.mid(10).toDouble());
          QElapsedTimer w;
          w.start();
          while (lastAnalysis_.is_null() && w.elapsed() < 60000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        else if (item.startsWith("texture=")) setTexture(item.mid(8).section(':', 0, 0), item.mid(8).section(':', 1));
        else if (item == "draw3d") toggleDraw3d();
        else if (item.startsWith("pickfeature=")) {  // pickfeature=id: click the first face that feature made
          if (const BuildPtr b = model_->last())
            for (size_t i = 0; i < b->faceOwner.size(); ++i)
              if (b->faceOwner[i] == item.mid(12).toStdString()) {
                viewer_->setPicks({Pick{"face", int(i), item.mid(12)}});
                if (editId_.isEmpty()) updateDepthHandle();
                break;
              }
        }
        else if (item.startsWith("draw3d=")) {  // draw3d=x,y,z/x,y,z: clicks at those model points' screen positions
          for (const QString& q : item.mid(7).split('/', Qt::SkipEmptyParts)) {
            const QStringList c = q.split(',');
            P3 at;
            if (c.size() == 3 && viewer_->pointAtScreen(viewer_->toScreenPublic({c[0].toDouble(), c[1].toDouble(), c[2].toDouble()}), at)) addDraw3dPoint(at);
          }
        }
        else if (item.startsWith("drawingviews=")) {  // drawingviews=section,detail: the next drawing= has them
          drawingOptions_.section = item.contains("section");
          drawingOptions_.detail = item.contains("detail");
          for (const QString& o : item.mid(13).split(',')) {  // spot=N (1-based), scale=N, cuty=Y
            if (o.startsWith("spot=")) drawingOptions_.detailSpot = o.mid(5).toInt() - 1;
            if (o.startsWith("scale=")) drawingOptions_.detailScale = o.mid(6).toDouble();
            if (o.startsWith("cuty=")) { drawingOptions_.sectionAuto = false; drawingOptions_.sectionY = o.mid(5).toDouble(); }
          }
        }
        else if (item.startsWith("shortcut=")) setCustomShortcut(item.mid(9).section(':', 0, 0), QKeySequence(item.mid(9).section(':', 1)));
        else if (item.startsWith("gesture=")) viewer_->gestureTo(item.mid(8).section(',', 0, 0).toDouble(), item.mid(8).section(',', 1).toDouble());
        else if (item.startsWith("fold=")) { editPanel_->setGroupCollapsed(item.mid(5), true); QApplication::processEvents(); }
        else if (item.startsWith("unfold=")) editPanel_->setGroupCollapsed(item.mid(7), false);
        else if (item.startsWith("packandgo=")) lastPack_ = packAndGo(item.mid(10)).isEmpty() ? fileReferences().size() : -1;
        else if (item == "mass") {
          lastMass_ = json();
          massProperties(false);
          QElapsedTimer w;
          w.start();
          while (lastMass_.is_null() && w.elapsed() < 30000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        } else if (item.startsWith("meta=")) {  // meta=key:json
          const int c = item.indexOf(':');
          edit({{{"op", "meta"}, {"key", item.mid(5, c - 5).toStdString()}, {"value", json::parse(item.mid(c + 1).toStdString())}}}, "meta");
        }
        else if (item == "interference") {
          lastInterference_ = json();
          checkInterference(false);
          QElapsedTimer w;
          w.start();
          while (lastInterference_.is_null() && w.elapsed() < 30000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        } else if (item.startsWith("wait=")) {  // wait=ms: let async work (kernel jobs) finish
          QElapsedTimer w;
          w.start();
          while (w.elapsed() < item.mid(5).toInt()) QApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        else if (item == "explode") toggleExplode();
        else if (item.startsWith("fea=")) physicsDemo(item.mid(4));
        else if (item.startsWith("partaction=")) partAction(item.mid(11).section(":", 1), item.mid(11).section(":", 0, 0));  // partaction=isolate:box
        else if (item == "nextview") viewer_->nextView();
        else if (item.startsWith("selectother=")) {  // selectother=x,y:index (viewer pixels)
          const QStringList xy = item.mid(12).section(':', 0, 0).split(',');
          if (xy.size() == 2) viewer_->selectOther(QPointF(xy[0].toDouble(), xy[1].toDouble()), item.section(':', 1).toInt(), false);
        }
        else if (item == "redo") redoAct_->trigger();
        else if (item.startsWith("type=")) {  // type=r:2 types into a box (focus stays in it)
          if (auto* box = editPanel_->findChild<QLineEdit*>("edit:" + item.mid(5).section(':', 0, 0))) {
            box->setFocus();
            box->setText(item.mid(5).section(':', 1));
          }
        } else if (item == "enter") editPanel_->pressEnter();
        else if (item.startsWith("clickmodel=")) {  // clickmodel=x,y,z: the sketch tool clicks where that model point shows
          const QStringList c = item.mid(11).split(',');
          if (item.contains(":")) sketchEditor_->offsetDistance_ = item.section(':', 1).toDouble();
          sketchEditor_->clickScreen(viewer_->toScreenPublic(P3{c.value(0).toDouble(), c.value(1).toDouble(), c.value(2).section(':', 0, 0).toDouble()}));
        }
        else if (item.startsWith("measure=")) {  // measure=x,y,z/x,y,z: Measure clicks at two model points
          const QStringList ends = item.mid(8).split('/');
          auto p = [](const QString& s) { const QStringList c = s.split(','); return P3{c.value(0).toDouble(), c.value(1).toDouble(), c.value(2).toDouble()}; };
          if (ends.size() == 2) viewer_->measureBetween(p(ends[0]), p(ends[1]));
        }
        else if (item == "cancel") cancelEdit();
        else if (item.startsWith("section=")) {  // section=ref:offset:rotx:roty[:flip]; ref face uses the picked face
          const QStringList v = item.mid(8).split(':');
          if (!sectionAct_->isChecked()) sectionAct_->setChecked(true);
          secRef_->setCurrentIndex(std::max(0, secRef_->findData(v.value(0))));
          secOffset_->setValue(v.value(1).toDouble());
          secRotX_->setValue(v.value(2).toDouble());
          secRotY_->setValue(v.value(3).toDouble());
          secFlip_->setChecked(v.value(4) == "flip");
          applySection();
        }
        else if (item.startsWith("partclick=")) {  // partclick=id or id:shift / id:ctrl
          const QString how = item.mid(10).section(':', 1);
          tree_->clickPart(item.mid(10).section(':', 0, 0), how == "shift" ? Qt::ShiftModifier : how == "ctrl" ? Qt::ControlModifier : Qt::NoModifier);
        } else if (item.startsWith("depthdrag=")) {  // drag the depth arrow's tip to where depth N would be
          if (viewer_->depthHandleShown()) {
            const double want = item.mid(10).toDouble(), now = viewer_->depthHandleDepth();
            const QPointF a = viewer_->depthHandleBase(), t = viewer_->depthHandleTip();
            setEditDepth(std::round(viewer_->depthAtScreen(a + (t - a) * (want / now)) * 100) / 100);
          }
        } else if (item.startsWith("set=") && !editId_.isEmpty()) {
          const QString path = item.mid(4).section(':', 0, 0), value = item.mid(4).section(':', 1);
          bool number = false;
          const double n = value.toDouble(&number);
          json v = number ? json(n) : json(value.toStdString());
          if (value.startsWith("{") || value.startsWith("[")) v = json::parse(value.toStdString(), nullptr, false);
          edit({{{"op", "set"}, {"id", editId_.toStdString()}, {"path", path.toStdString()}, {"value", v}}}, "Edit " + ownerLabel(editId_), editGroup_);
        } else runCommand(item);
        QApplication::processEvents();  // what the step queued (a tree pick finishes after its click), as for a person
        QElapsedTimer waited;
        waited.start();
        while ((model_->busy() || !model_->last() || model_->last()->version != model_->version()) && waited.elapsed() < 30000)
          QApplication::processEvents(QEventLoop::AllEvents, 20);
        while (((item == "sketch" && editId_.isEmpty()) || facePending_) && waited.elapsed() < 5000)  // a face sketch asks the kernel first
          QApplication::processEvents(QEventLoop::AllEvents, 20);
        // Picks made before the command are added one by one, each after a rebuild.
        while ((pendingEditPick_ >= 0 || !queuedPicks_.isEmpty() || pickJobs_ > 0 || editSelectionBusy_ || model_->busy()) &&
               waited.elapsed() < 30000)
          QApplication::processEvents(QEventLoop::AllEvents, 20);
        while ((model_->busy() || !model_->last() || model_->last()->version != model_->version()) && waited.elapsed() < 30000)
          QApplication::processEvents(QEventLoop::AllEvents, 20);
      }
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_MODEL_CLICK")) {
        QPointF s = snap(QPointF(0.5, 0.5));
        QPointF at(viewer_->width() * s.x(), viewer_->height() * s.y());
        for (QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
          QMouseEvent e(type, at, viewer_->mapToGlobal(at), Qt::LeftButton,
                        type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
          QApplication::sendEvent(viewer_, &e);
        }
      }
      if (qEnvironmentVariable("CAD_MARKUP_DEMO_DOUBLE_CLICK") == "body") {
        QPointF s = snap(QPointF(0.5, 0.5));
        QPointF at(viewer_->width() * s.x(), viewer_->height() * s.y());
        for (QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease,
                                  QEvent::MouseButtonDblClick, QEvent::MouseButtonRelease}) {
          QMouseEvent e(type, at, viewer_->mapToGlobal(at), Qt::LeftButton,
                        type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::AltModifier);
          QApplication::sendEvent(viewer_, &e);
        }
      }
      const QString modeSwitch = qEnvironmentVariable("CAD_MARKUP_DEMO_MODE_SWITCH");
      if (modeSwitch == "roundtrip" && editMode_ == "sketch") {
        const QString sketchId = editId_;
        openEditFeature(sketchId);
        editTestReport_["featureId"] = editId_.toStdString();
        editTestReport_["featureMode"] = editMode_.toStdString();
        editTestReport_["featureOverlay"] = sketchEditor_->isVisible();
        openSketchEditor(sketchId);
        editTestReport_["sketchId"] = editId_.toStdString();
        editTestReport_["sketchMode"] = editMode_.toStdString();
      }
      const QString sketchAction = qEnvironmentVariable("CAD_MARKUP_DEMO_SKETCH");
      if (sketchAction == "dimension") sketchEditor_->setDimensionText(0, "70");
      if (sketchAction == "expression") sketchEditor_->setDimensionText(0, "10 * 4 + 2", true);
      if (sketchAction == "invalid") sketchEditor_->setDimensionText(0, "-1");
      if (sketchAction == "relation") sketchEditor_->addRelation("tangent", 1, 2);
      if (sketchAction == "drag") {
        sketchEditor_->dragPoint(1, "b", 50, 50);  // a dimensioned point: refused, nothing changes
        sketchEditor_->dragPoint(2, "b", 40, 30);  // the free post: follows up, stays perpendicular
      }
      if (sketchAction == "smart-dimension") {
        sketchEditor_->addDimension(1, "", -1, "", "40");  // the base is a number: refused
        sketchEditor_->addDimension(2, "", -1, "", "25");  // the free post gets a length
      }
      QApplication::processEvents();
      // captured even when other windows cover it.
      QString screenPath = path;
      screenPath.replace(QRegularExpression(R"(\.png$)", QRegularExpression::CaseInsensitiveOption), "");
#ifdef _WIN32
      HWND hwnd = (HWND)winId();
      RECT rc;
      GetWindowRect(hwnd, &rc);
      HDC screenDc = GetDC(nullptr);
      HDC dc = CreateCompatibleDC(screenDc);
      HBITMAP bmp = CreateCompatibleBitmap(screenDc, rc.right - rc.left, rc.bottom - rc.top);
      HGDIOBJ old = SelectObject(dc, bmp);
      PrintWindow(hwnd, dc, 2 /* PW_RENDERFULLCONTENT */);
      SelectObject(dc, old);
      if (dimensions_->isVisible()) {
        // PrintWindow captures the main HWND only. Include the actual
        // translucent tool window just as for the sketch editor below.
        QImage image=QImage::fromHBITMAP(bmp);
        const qreal dpr=devicePixelRatioF();
        const QPointF topLeft=QPointF(dimensions_->mapToGlobal(QPoint()))*dpr-QPointF(rc.left,rc.top);
        QPainter painter(&image);
        painter.drawPixmap(QRectF(topLeft,QSizeF(dimensions_->size())*dpr),dimensions_->grab(),QRectF());
        painter.end();
        image.save(screenPath+"-screen.png");
      } else if (sketchEditor_->isVisible()) {
        QScreen* screen = QGuiApplication::screenAt(QPoint(rc.left + (rc.right - rc.left) / 2, rc.top + (rc.bottom - rc.top) / 2));
        if (screen && windowOpacity() > 0.99) {
          const qreal dpr = screen->devicePixelRatio();
          screen->grabWindow(0, rc.left / dpr, rc.top / dpr, (rc.right - rc.left) / dpr, (rc.bottom - rc.top) / dpr)
              .toImage().save(screenPath + "-screen.png");
        } else {
          // Invisible (a test run): the window's own pixels, with the sketch overlay
          // (its own window) painted on top where it sits.
          QImage image = QImage::fromHBITMAP(bmp);
          QPainter painter(&image);
          const qreal dpr = devicePixelRatioF();
          const QPoint at = sketchEditor_->mapToGlobal(QPoint(0, 0)) - QPoint(int(rc.left / dpr), int(rc.top / dpr));
          painter.drawPixmap(QRectF(QPointF(at) * dpr, QSizeF(sketchEditor_->size()) * dpr), sketchEditor_->grab(),
                             QRectF());
          painter.end();
          image.save(screenPath + "-screen.png");
        }

      } else {
        QImage::fromHBITMAP(bmp).save(screenPath + "-screen.png");
      }
      DeleteObject(bmp);
      DeleteDC(dc);
      ReleaseDC(nullptr, screenDc);
      RECT vr;
      GetWindowRect((HWND)viewer_->winId(), &vr);
      json viewRect = {vr.left - rc.left, vr.top - rc.top, vr.right - vr.left, vr.bottom - vr.top};
#else
      json viewRect = json::array();
#endif
      screenshot().save(path);  // after: rendering offscreen must not disturb the view
      // A report next to the images for automated checks (app/tests): what was drawn and
      // where the 3D view is in -screen.png (x, y, w, h in its pixels).
      json marks = json::array();
      for (const Mark& m : markup_->marks())
        marks.push_back({{"type", m.type.toStdString()}, {"intent", m.intent.toStdString()},
                         {"owner", m.owner.toStdString()}, {"points", int(m.points.size())}, {"note", m.note.toStdString()},
                         {"at", {m.points.value(0)[0], m.points.value(0)[1], m.points.value(0)[2]}}});
      json report = {{"marks", marks}, {"viewRect", viewRect}, {"features", 0}, {"errors", 0}, {"faces", 0},
                     {"describe", markup_->describe([this](const QString& id) { return id; }).toStdString()}};
      json sheetCounts = json::array();
      for (const auto& s : sheets()) sheetCounts.push_back(sheet::count(s));
      report["sheets"] = sheetCounts;
      report["sheetOpen"] = stageStack_->currentWidget() == sheetArea_;
      report["recalled"] = viewer_->recalledCount();
      report["chatStatus"] = chat_->statusText().toStdString();
      for (const QString field : {"Provider","Model","Effort"}) {
        const auto* combo=chat_->findChild<QComboBox*>("chat"+field);
        report["chatOptions"][field.toStdString()]=combo->currentText().toStdString();
      }
      report["chatReplies"]=chat_->findChildren<QFrame*>("bubbleClaude").size();
      report["chatCount"]=chat_->findChild<QComboBox*>("chatSession")->count();
      report["hint"] = hint_->text().toStdString();
      json selected = json::array();
      for (const QString& id : tree_->selectedIds()) selected.push_back(id.toStdString());
      report["selected"] = selected;
      report["editing"] = editId_.toStdString();
      report["editMode"] = editMode_.toStdString();
      report.update(interactionState());
      report["editPicks"] = int(editSelectionIds_.size());
      report["sketchToolChecked"] = commands_->button("sk-" + sketchEditor_->tool()) && commands_->button("sk-" + sketchEditor_->tool())->isChecked();
      report["sketchTool"] = sketchEditor_->tool().toStdString();
      {
        json offered = json::array();
        for (const QString& r : sketchEditor_->selectionRelations()) offered.push_back(r.toStdString());
        report["sketchRelationsOffered"] = offered;
        report["sketchValueBox"] = sketchEditor_->valueBoxOpen();
      }
      report["editMode"] = editMode_.toStdString();
      report["commandTab"] = commands_ ? commands_->currentTab().toStdString() : "";
      report["cornerVisible"] = corner_ && corner_->isVisible();
      report["treeVisible"] = tree_->isVisible();
      report["lastCommand"] = lastCommand_.toStdString();
      report["refGeometry"] = viewer_->refGeometryCount();
      report["rollback"] = model_->doc().value("rollback", json());
      report["previewFaces"] = viewer_->previewFaceCount();
      report["viewHistory"] = viewer_->viewHistorySize();
      report["interference"] = lastInterference_;
      report["mass"] = lastMass_;
      report["sectionProps"] = lastSectionProps_;
      if (viewer_->draftAnalysis()) { const auto c = viewer_->draftCounts(); report["draftAnalysis"] = {c[0], c[1], c[2]}; }
      report["exploded"] = viewer_->explodedParts();
      report["triadPart"] = viewer_->triadPart().toStdString();

      report["analysis"] = lastAnalysis_;
      report["faceColors"] = viewer_->faceColorCount();
      report["texturedParts"] = viewer_->texturedParts();
      report["handleKey"] = handleKey_.toStdString();
      report["sketch3dLines"] = viewer_->sketch3dLineCount();
      report["legend"] = legend_ && legend_->isVisible() ? QTextDocumentFragment::fromHtml(legend_->text()).toPlainText().toStdString() : std::string();
      report["depthHandleValue"] = viewer_->depthHandleShown() ? viewer_->depthHandleDepth() : 0.0;
      report["motion"] = lastMotion_;
      report["displayState"] = displayState_.toStdString();
      report["docParts"] = model_->doc().value("parts", json::array());
      report["activePart"] = activePart_.toStdString();
      report["viewCube"] = viewer_->viewCubeVisible();
      report["viewDir"] = [this]() { const auto d = viewer_->viewDirection(); return json::array({d[0], d[1], d[2]}); }();
      {
        json under = json::array();
        for (const Pick& p : viewer_->picksUnder(QPointF(viewer_->width() / 2.0, viewer_->height() / 2.0)))
          under.push_back(p.kind.toStdString() + ":" + std::to_string(p.index));
        report["underCenter"] = under;
      }
      {
        const auto sp = viewer_->sectionPlane();
        report["section"] = {sp[0], sp[1], sp[2], sp[3], sp[4], sp[5]};
        report["sectionPanel"] = sectionPanel_ && sectionPanel_->isVisible();
      }
      {
        json measures = json::array();
        for (const Mark& m : markup_->marks())
          if (m.type == "measure") measures.push_back({{"kind", m.measure.toStdString()}, {"text", m.measureText().toStdString()}, {"length", m.length()}, {"angle", m.angle}});
        report["measures"] = measures;
        report["measureInfo"] = viewer_->measureInfo().toStdString();
        report["lastTip"] = lastTip_.toStdString();
        report["treeVisibleFeatures"] = tree_->visibleFeatureCount();
        report["coloredFaces"] = viewer_->coloredFaces();
        report["packed"] = lastPack_;
        report["shownShapes"] = viewer_->shownObjects();
        report["bodyObjects"] = viewer_->bodyObjects();
        report["drawing"] = lastDrawing_;
        { json k = json::object(); for (auto it = customKeys_.begin(); it != customKeys_.end(); ++it) k[it.key().toStdString()] = it.value()->shortcut().toString().toStdString(); report["customKeys"] = k; }
        { json g = json::array(); for (const QString& t : editPanel_->groupTitles()) g.push_back(t.toStdString()); report["panelGroups"] = g; }
        report["panelRows"] = editPanel_->visibleRowCount();
        report["progress"] = {lastProgress_.first, lastProgress_.second};
      }
      report["previewOverlay"] = viewer_->previewOverlayFaces();
      report["depthHandle"] = viewer_->depthHandleShown() ? viewer_->depthHandleDepth() : 0.0;
      report["sketchEntities"] = sketchEditor_->isVisible() ? sketchEditor_->entities() : json::array();
      report["sketchSelectedDimension"] = sketchEditor_->selectedDimension().toStdString();
      {  // each shown dimension label: its key and where it is (sketch mm)
        json labels = json::object();
        for (const auto& [key, at] : sketchEditor_->dimensionLabels()) labels[key.toStdString()] = {at.x(), at.y()};
        report["sketchDimensionLabels"] = labels;
        report["sketchRelationList"] = sketchEditor_->isVisible() ? sketchEditor_->relations() : json::array();
        report["sketchNotice"] = sketchEditor_->notice().toStdString();
      }
      report["sketchStatus"] = sketchEditor_->definitionStatus().toStdString();
      {
        json types = json::array();
        for (const auto& f : model_->doc().value("features", json::array()))
          if (QString::fromStdString(f.value("id", "")) == editId_) for (const auto& r : f.value("relations", json::array())) types.push_back(r.value("type", ""));
        report["sketchRelationTypes"] = types;
      }
      json docFeatures = json::array();
      for (const auto& f : model_->doc().value("features", json::array()))
        docFeatures.push_back({{"id", f.value("id", "")}, {"name", f.value("name", "")}, {"type", f.value("type", "")}, {"part", f.value("part", "")}});
      report["docFeatures"] = docFeatures;
      if (model_->last()) {
        json statuses = json::object();
        for (const auto& s : model_->last()->features) statuses[s.id] = s.status;
        report["statuses"] = statuses;
        report["whatsWrong"] = whatsWrongItems();
        report["whatsWrongButton"] = whatsWrong_ && !whatsWrong_->isHidden() ? whatsWrong_->text().toStdString() : "";
        report["volume"] = model_->last()->volume;
      }
      json visibleSelected = json::array();
      for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        const QTreeWidgetItem* it = tree_->topLevelItem(i);
        if (it->isSelected() && !it->isHidden() && it->data(0, Qt::UserRole).toString() != "")
          visibleSelected.push_back(it->data(0, Qt::UserRole).toString().toStdString());
      }
      report["visibleSelected"] = visibleSelected;
      json collapsedParts = json::array(), suppressedFeatures = json::array();
      for (const QString& id : initiallyCollapsed) collapsedParts.push_back(id.toStdString());
      for (const auto& f : model_->doc().value("features", json::array()))
        if (f.value("suppressed", false)) suppressedFeatures.push_back(f.value("id", ""));
      report["collapsedParts"] = collapsedParts;
      json datumReferences = json::array();
      for (const QString& id : tree_->datumIds()) datumReferences.push_back(id.toStdString());
      report["datumReferences"] = datumReferences;
      if (auto* plane = editPanel_->findChild<QComboBox*>("edit:plane")) {
        report["planeReference"] = plane->currentData().toString().toStdString();
        report["planeChoices"] = plane->count();
      }
      report["suppressedFeatures"] = suppressedFeatures;
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_RELEASE")) {
        partAction({}, "release");
        for (QElapsedTimer t; !t.isValid() || (model_->busy() && t.elapsed() < 30000);) {
          if (!t.isValid()) t.start();
          QApplication::processEvents(QEventLoop::AllEvents, 50);
        }
        partAction({}, "release");  // nothing changed since: no second history step
        json revs = json::object();
        for (const auto& p : model_->doc().value("parts", json::array())) revs[p.value("id", "")] = p.value("rev", "");
        report["partRevs"] = revs;
      }
      report["historySize"] = model_->history().size();
      if (qEnvironmentVariable("CAD_MARKUP_DEMO_CONTEXT") == "lid") {
        tree_->selectIds({"lid_plate"});
        QApplication::processEvents();
        report["messageContext"] = relay_->messageContext().toStdString();
      }
      report["displays"] = viewer_->displayCount();
      report["keptPartsLast"] = viewer_->keptPartsLast();
      report["editFeature"] = editId_.toStdString();
      report["editMode"] = editMode_.toStdString();
      report["editRollback"] = model_->doc().value("rollback", "");
      report["sketchOrthographic"] = viewer_->sketchOrthographic();
      report["sketchEditorActive"] = sketchEditor_->isVisible();
      report["sketchDimensions"] = sketchEditor_->dimensionCount();
      report["sketchRelations"] = sketchEditor_->relationCount();
      report["sketchDegreesOfFreedom"] = sketchEditor_->degreesOfFreedom();
      report["sketchDefinition"] = sketchEditor_->definitionStatus().toStdString();
      for (const auto& f : model_->doc().value("features", json::array()))
        if (f.value("id", "") == editId_.toStdString()) report["editedSketch"] = f;
      json viewerPicks = json::array();
      for (const Pick& p : viewer_->picks()) viewerPicks.push_back({{"kind", p.kind.toStdString()}, {"feature", p.feature.toStdString()}});
      report["picks"] = viewerPicks;
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_DEBOUNCE")) {
        for (const auto& f : model_->doc().value("features", json::array())) {
          if (f.value("id", "") != editId_.toStdString()) continue;
          report["editName"] = f.value("name", "");
          report["editRadius"] = f.value("r", 0.0);
        }
      }
      if (!editPerfReport_.is_null()) report["editPerf"] = editPerfReport_;
      if (!editTestReport_.is_null()) {
        report["editChecks"] = editTestReport_;
        if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_NUMERIC")) report["numericEdit"] = editTestReport_;
      }
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_NUMERIC"))
        for (const auto& f : model_->doc().value("features", json::array()))
          if (f.value("id", "") == editId_.toStdString()) report["numericSaved"] = f.value("r", json());
      report["visibilityPerf"] = viewer_->visibilityStats();
      json hiddenParts = json::array(), transparentParts = json::array();
      for (const QString& id : viewer_->hiddenParts()) hiddenParts.push_back(id.toStdString());
      for (const QString& id : viewer_->transparentParts()) transparentParts.push_back(id.toStdString());
      report["hiddenParts"] = hiddenParts;
      report["transparentParts"] = transparentParts;
      if (BuildPtr b = model_->last()) {
        int errors = 0;
        for (const auto& f : b->features) errors += f.status == "error";
        report["features"] = int(b->features.size());
        report["errors"] = errors;
        report["faces"] = b->faceCount;
      }
      // Screenshot tests can exercise the real edit-session lifecycle after the images are captured.
      const QString sessionCheck = qEnvironmentVariable("CAD_MARKUP_DEMO_EDIT_SESSION");
      if (!sessionCheck.isEmpty() && !editId_.isEmpty()) {
        const json original = editDocBefore_, edited = model_->doc();
        const size_t start = editHistoryStart_;
        const bool dirty = editDirtyBefore_;
        if (sessionCheck == "cancel") {
          cancelEdit();
          report["editCancelExact"] = model_->doc() == original && model_->history().size() == start &&
                                      !model_->history().canRedo() && model_->dirty() == dirty;
        } else if (sessionCheck == "accept") {
          json expected = edited;
          if (original.contains("rollback")) expected["rollback"] = original["rollback"];
          else expected.erase("rollback");
          acceptEdit();
          const bool oneStep = model_->history().size() == start + 1;
          model_->undo();
          const bool undoExact = model_->doc() == original;
          model_->redo();
          report["editRollbackRestored"] = model_->doc() == expected;
          report["editAcceptUndoRedo"] = oneStep && undoExact && model_->doc() == expected;
        } else if (sessionCheck == "external") {
          edit({{{"op", "set"}, {"id", "base"}, {"path", "depth"}, {"value", 12}}}, "AI: outside edit", "ai-outside-test");
          report["editExternalClosed"] = editId_.isEmpty() && model_->history().size() == start + 2;
          report["editExternalApplied"] = model_->doc() != edited;
        }
      }
      QFile rf(screenPath + "-report.json");
      if (rf.open(QIODevice::WriteOnly)) rf.write(QByteArray::fromStdString(report.dump(2)));
      rf.close();
      if (!editId_.isEmpty()) cancelEdit();  // else closing would cancel it and mark the model unsaved again
      model_->markSaved();  // a screenshot run never asks to save
      close();
    });
   });
   });
  });
}

// ── Files ─────────────────────────────────────────────────────────────────────────

void MainWindow::resetModelState() {
  if (dynamic_ || physics_) endPhysics();
  flash_ = {};  // a change flash of the old model must not compare against the new one
  dimensions_->clear();
  visibilityUndo_.clear();
  visibilityRedo_.clear();
  viewer_->resetForNewModel();
  exploded_ = false;
  isolated_ = false;
  showIsolation({});
  activePart_.clear();
  fadedForContext_.clear();
  instantId_.clear();
  lastInterference_ = json();
  lastMass_ = json();
  if (treeFilter_) treeFilter_->clear();
  viewer_->showAllParts();
  tree_->setPartStates({}, {});
}

void MainWindow::newFile() {
  if (!maybeSave()) return;
  if (!editId_.isEmpty()) cancelEdit();
  resetModelState();
  aiChanged_.clear();
  markup_->clear();
  model_->load(cad::newDocument(), {});
  updateTitle();
  updateStage();
}

void MainWindow::startPlate() {
  if (!editId_.isEmpty()) cancelEdit();
  resetModelState();
  aiChanged_.clear();
  model_->load(plateDocument(), {});
  updateTitle();
  QTimer::singleShot(300, viewer_, &Viewer::fit);
}

void MainWindow::open() {
  if (!maybeSave()) return;
  QString path = QFileDialog::getOpenFileName(this, "Open", startDir(),
                                              "CAD Markup parts (*.cad.json *.json);;Models to import (*.step *.stp *.stl *.kicad_pcb)");
  if (path.isEmpty()) return;
  if (isModelFile(path)) importPath(path);
  else openFile(path);
}

QString MainWindow::switchBlocker() const {
  if (model_->dirty()) return "unsaved changes";
  if (model_->busy() || dragBusy_ || checkingSteps_) return "model busy";
  if (!editId_.isEmpty() || !pendingFeature_.isEmpty() || dragActive_ || physics_ || dynamic_ || exploded_ || motionTimer_ ||
      !activePart_.isEmpty() || !backStack_.isEmpty() || QApplication::activeModalWidget()) return "active edit or study";
  if (!markup_->isEmpty()) return "unsent marks";
  return {};
}

void MainWindow::adoptRevision(const AppModel& prepared) {
  // Refresh like a normal parameter edit, without opening a blank model,
  // fitting the camera or clearing the user's part display states.
  auto selected=tree_->selectedIds();
  const auto parts=tree_->selectedParts();
  QStringList keep;
  if (isolated_ && model_->last()) {
    for (const auto& part:model_->last()->parts) {
      auto id=QString::fromStdString(part.id);
      if (!viewer_->hiddenParts().contains(id)) keep<<id;
    }
  }
  flash_={};
  aiChanged_.clear();
  dimensions_->clear();
  viewer_->clearPicks();
  lastInterference_={};
  lastMass_={};
  importWarnings_.clear();
  model_->adopt(prepared);
  QSet<QString> remaining;
  for (const auto& part:model_->last()->parts) remaining.insert(QString::fromStdString(part.id));
  keep.removeIf([&](const QString& id){return !remaining.contains(id);});
  if (isolated_) {
    if (keep.isEmpty()) partAction("", "showall");
    else partAction(keep.join(','),"isolate");
  }
  // The carried view is the starting state of the new document. Undo
  // must never restore a visibility snapshot belonging to another revision.
  visibilityUndo_.clear();
  visibilityRedo_.clear();
  updateUndo();
  tree_->setPartStates(viewer_->hiddenParts(),viewer_->transparentParts());
  selected.removeIf([this](const QString& id){return !model_->last()->status(id.toStdString());});
  if (!selected.isEmpty()) {
    tree_->selectIds(selected);
    viewer_->highlightFeatures(selected);
  } else {
    bool more=false;
    for(const auto& id:parts) if(remaining.contains(id)) {
      tree_->clickPart(id,more ? Qt::ControlModifier : Qt::NoModifier);
      more=true;
    }
  }
  addRecent(model_->path());
  updateTitle();
  noteStatus("Ready · " + QFileInfo(model_->path()).fileName());
}

bool MainWindow::openFile(const QString& path) {
  if (!editId_.isEmpty()) cancelEdit();
  backStack_.clear();  // a part opened from an assembly puts it back after this
  tree_->enterScope({});
  if (isModelFile(path)) return importPath(path);
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) { QMessageBox::warning(this, "Open", "Cannot open " + path); return false; }
  json doc;
  try {
    doc = json::parse(f.readAll().toStdString());
    cad::migrateDocument(doc);  // a file from an older version opens in the current format
    cad::parseDocument(doc.dump());  // reject broken files with a clear message
  } catch (const std::exception& e) {
    QMessageBox::warning(this, "Open", QString("%1 is not a valid model:\n%2").arg(path, e.what()));
    return false;
  }
  importWarnings_ = guardImports(doc);
  resetModelState();  // hidden parts, explode, isolate, flashes: they belong to the file that was open
  tree_->collapseParts(doc);
  aiChanged_.clear();
  markup_->clear();
  model_->load(doc, path);
  QTimer::singleShot(0, this, &MainWindow::syncStaleBoards);
  QSettings().setValue("lastDir", QFileInfo(path).absolutePath());
  addRecent(path);
  updateTitle();
  QTimer::singleShot(300, viewer_, &Viewer::fit);
  return true;
}

// Insert Component: a new part made of one file (a .cad.json part keeps its own feature tree,
// opened in place in the tree; STEP comes in as a solid). It sits at its own origin; mate it.
void MainWindow::insertComponent(const QString& given) {
  QString path = given;
  if (path.isEmpty())
    path = QFileDialog::getOpenFileName(this, "Insert Component", startDir(), "Parts (*.cad.json *.step *.stp);;CAD Markup part (*.cad.json);;STEP (*.step *.stp)");
  if (path.isEmpty()) return;
  if (!editId_.isEmpty()) cancelEdit();
  const QFileInfo fi(path);
  QSettings().setValue("lastDir", fi.absolutePath());
  const bool cad = path.endsWith(".cad.json", Qt::CaseInsensitive);
  if (!cad) {
    checkingSteps_ = true;
    const QString bad = stepcheck::check(QDir::fromNativeSeparators(fi.absoluteFilePath()));
    checkingSteps_ = false;
    if (!bad.isEmpty()) { warnLater("Insert Component", bad); return; }
  }
  QString name = fi.fileName();
  name = cad ? name.left(name.size() - 9) : fi.completeBaseName();
  // A file next to the model is referenced by a relative path, so the folder can move.
  QString file = QDir::fromNativeSeparators(fi.absoluteFilePath());
  if (!model_->path().isEmpty()) {
    const QString rel = QDir(QFileInfo(model_->path()).absolutePath()).relativeFilePath(fi.absoluteFilePath());
    if (!rel.startsWith("..")) file = rel;
  }
  const json& doc = model_->doc();
  json parts = doc.contains("parts") && doc["parts"].is_array() ? doc["parts"] : json::array();
  if (parts.empty() && !doc.value("features", json::array()).empty()) parts.push_back({{"id", "part1"}, {"name", "Part 1"}});
  std::string base = name.toStdString();
  int n = 1;
  for (const auto& p : parts) {
    const std::string pn = p.value("name", "");
    if (pn == base || pn.rfind(base + "-", 0) == 0) ++n;
  }
  json part = {{"id", partIdFor(name, parts)}, {"name", base + "-" + std::to_string(n)}};
  parts.push_back(part);
  json feature = {{"type", "import"}, {"name", base}, {"part", part["id"]}, {"file", file.toStdString()}};
  const QString err = edit({{{"op", "parts"}, {"value", parts}}, {{"op", "insert"}, {"feature", feature}}}, "Insert " + fi.fileName());
  if (!err.isEmpty()) { warnLater("Insert Component", err); return; }
  noteStatus("Inserted " + QString::fromStdString(part["name"].get<std::string>()) + " at its own origin: mate it, or drag it into place");
}

void MainWindow::importModel() {
  QString path = QFileDialog::getOpenFileName(this, "Import a model", startDir(),
                                              "Models (*.step *.stp *.stl *.kicad_pcb);;STEP, to build on (*.step *.stp);;KiCad board, as a new part (*.kicad_pcb);;"
                                              "STL mesh, to mark up (*.stl)");
  if (!path.isEmpty()) importPath(path);
}

// STEP becomes an "import" feature (the start of the solid, editable further); STL is a
// reference mesh (shown for markup only).
bool MainWindow::importPath(const QString& path) {
  if (!editId_.isEmpty()) cancelEdit();
  if (kicad::isBoard(path)) {
    importBoard(path);
    return true;  // goes on in the background
  }
  QFileInfo fi(path);
  QSettings().setValue("lastDir", fi.absolutePath());
  const json& doc = model_->doc();
  QString file = QDir::fromNativeSeparators(fi.absoluteFilePath());
  QString name = fi.completeBaseName();
  std::string ext = fi.suffix().toLower().toStdString();
  if (ext == "stl") {
    json meshes = doc.value("meshes", json::array());
    int n = 1;
    std::set<std::string> ids;
    for (const auto& m : meshes) ids.insert(m.value("id", ""));
    while (ids.count("mesh" + std::to_string(n))) ++n;
    meshes.push_back({{"id", "mesh" + std::to_string(n)}, {"name", fi.fileName().toStdString()}, {"file", file.toStdString()}});
    if (!edit({{{"op", "meshes"}, {"value", meshes}}}, "Import " + fi.fileName()).isEmpty()) return false;
  } else {
    // A STEP file that crashes the kernel would close the app: test it in a helper first.
    checkingSteps_ = true;
    QString bad = stepcheck::check(file);
    checkingSteps_ = false;
    importWarnings_ = bad.isEmpty() ? QStringList() : QStringList{bad};
    if (!bad.isEmpty()) { warnLater("Import", bad); return false; }
    json feature = {{"type", "import"}, {"name", name.toStdString()}, {"file", file.toStdString()}};
    if (!edit({{{"op", "insert"}, {"feature", feature}}}, "Import " + fi.fileName()).isEmpty()) return false;
  }
  if (model_->path().isEmpty()) setWindowFilePath(path);
  updateTitle();
  QTimer::singleShot(400, viewer_, &Viewer::fit);
  return true;
}

void MainWindow::importBoard(const QString& board, std::function<void(QString)> done) {
  const QFileInfo fi(board);
  const QString name = fi.completeBaseName();
  QSettings().setValue("lastDir", fi.absolutePath());
  auto fail = [this, done](const QString& err) {
    --boardImports_;
    status_->setText({});
    if (done) done(err);
    else warnLater("KiCad board", err);
  };
  ++boardImports_;
  status_->setText("Exporting " + name + " from KiCad…");
  kicad::exportStep(board, this, [=](kicad::Export ex) {
    if (!ex.error.isEmpty()) return fail(ex.error);
    status_->setText("Loading " + name + "…");
    // Loaded in the helper first (a crash there doesn't take the app down).
    stepcheck::checkLater(ex.step, this, [=](QString bad, json) {
      if (!bad.isEmpty()) return fail(bad);
      const json& doc = model_->doc();
      json parts = doc.contains("parts") && doc["parts"].is_array() ? doc["parts"] : json::array();
      if (parts.empty() && !doc.value("features", json::array()).empty())
        parts.push_back({{"id", "part1"}, {"name", "Part 1"}});  // what was there becomes the first part
      // No placement: the board sits at KiCad's own coordinates (as kicad-cli exports it), so
      // boards drawn to line up in KiCad line up here too.
      json part = {{"id", partIdFor(name, parts)}, {"name", name.toStdString()}};
      parts.push_back(part);
      json feature = {{"type", "import"}, {"name", name.toStdString()}, {"part", part["id"]},
                      {"file", QDir::fromNativeSeparators(ex.step).toStdString()},
                      {"source", QDir::fromNativeSeparators(fi.absoluteFilePath()).toStdString()}};
      QString err = edit({{{"op", "parts"}, {"value", parts}}, {{"op", "insert"}, {"feature", feature}}}, "Import " + fi.fileName());
      if (!err.isEmpty()) return fail(err);
      --boardImports_;
      noteStatus("Imported " + name + " from KiCad");
      if (model_->path().isEmpty() && windowFilePath().isEmpty()) setWindowFilePath(board);
      updateTitle();
      QTimer::singleShot(400, viewer_, &Viewer::fit);
      if (done) done({});
    });
  });
}

// A note that stays in front of the status (the rebuild that follows would replace it at once).
void MainWindow::noteStatus(const QString& note) {
  statusNote_ = note;
  status_->setText(note);
  QTimer::singleShot(10000, this, [this, note]() {
    if (statusNote_ != note) return;
    statusNote_.clear();
    QString t = status_->text();
    if (t.startsWith(note)) status_->setText(t.mid(note.size()).remove(QRegularExpression("^ · ")));
  });
}

QStringList MainWindow::boardSources(const QString& partId) const {
  const json& doc = model_->doc();
  const bool hasParts = doc.contains("parts") && doc["parts"].is_array() && !doc["parts"].empty();
  QStringList out;
  for (const auto& f : doc.value("features", json::array())) {
    if (f.value("type", "") != "import" || !f.contains("source") || !f["source"].is_string()) continue;
    std::string part = f.value("part", std::string());
    if (part.empty() && hasParts) part = doc["parts"][0].value("id", "");
    if (!partId.isEmpty() && part != partId.toStdString()) continue;
    QString src = QString::fromStdString(f["source"].get<std::string>());
    if (kicad::isBoard(src) && !out.contains(src)) out << src;
  }
  return out;
}

// Keeps the watcher on exactly the boards the model's imports came from.
void MainWindow::watchBoards() {
  if (!boardWatch_) {
    boardWatch_ = new QFileSystemWatcher(this);
    boardTimer_ = new QTimer(this);
    boardTimer_->setSingleShot(true);
    boardTimer_->setInterval(1500);  // KiCad writes the file in steps; act once it is done
    connect(boardWatch_, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
      // Saving by replacing the file drops it from the watcher: watch it again.
      if (QFileInfo::exists(path) && !boardWatch_->files().contains(path)) boardWatch_->addPath(path);
      boardsChanged_.insert(path);
      boardTimer_->start();
    });
    connect(boardTimer_, &QTimer::timeout, this, [this]() {
      const QSet<QString> changed = std::exchange(boardsChanged_, {});
      for (const QString& b : changed) {
        if (!QFileInfo::exists(b)) {  // still being replaced: try again shortly
          boardsChanged_.insert(b);
          boardTimer_->start();
          continue;
        }
        for (const QString& src : boardSources())
          if (QFileInfo(src).absoluteFilePath() == QFileInfo(b).absoluteFilePath()) refreshBoard(src, "changed");
      }
    });
  }
  QStringList want;
  for (const QString& b : boardSources())
    if (QFileInfo::exists(b)) want << QDir::toNativeSeparators(QFileInfo(b).absoluteFilePath());
  QStringList have = boardWatch_->files();
  for (const QString& f : have) if (!want.contains(f)) boardWatch_->removePath(f);
  for (const QString& f : want) if (!have.contains(f)) boardWatch_->addPath(f);
}

void MainWindow::syncStaleBoards() {
  for (const QString& b : boardSources()) {
    if (!QFileInfo::exists(b)) continue;  // the board isn't on this PC: keep the STEP there is
    const QString want = QDir::fromNativeSeparators(kicad::cachedStep(b));
    bool stale = false;
    for (const auto& f : model_->doc()["features"])
      if (f.value("type", "") == "import" && QString::fromStdString(f.value("source", "")) == b) {
        QString file = QString::fromStdString(f.value("file", ""));
        stale |= file != want || !QFileInfo::exists(file);
      }
    if (stale) refreshBoard(b, "open");
  }
}

void MainWindow::refreshBoard(const QString& board, const QString& why, std::function<void(QString)> done) {
  const QString name = QFileInfo(board).completeBaseName();
  auto fail = [this, done, name, why](const QString& err) {
    --boardImports_;
    status_->setText({});
    if (done) done(err);
    else if (why == "menu") warnLater("Refresh from KiCad", err);
    else noteStatus(name + " not updated from KiCad: " + err.left(160));
  };
  if (boardsRefreshing_.contains(board)) {  // one at a time; once more afterwards if it changed again
    boardsAgain_.insert(board);
    if (done) done({});
    return;
  }
  boardsRefreshing_.insert(board);
  ++boardImports_;
  status_->setText("Updating " + name + " from KiCad…");
  kicad::exportStep(board, this, [=](kicad::Export ex) {
    auto finished = [this, board, why]() {
      boardsRefreshing_.remove(board);
      if (boardsAgain_.remove(board)) refreshBoard(board, why);
    };
    if (!ex.error.isEmpty()) { finished(); return fail(ex.error); }
    stepcheck::checkLater(ex.step, this, [=](QString bad, json) {
      finished();
      if (!bad.isEmpty()) return fail(bad);
      // Every import of this board now reads the new STEP; parts keep their placement.
      std::vector<json> ops;
      const std::string step = QDir::fromNativeSeparators(ex.step).toStdString();
      for (const auto& f : model_->doc()["features"])
        if (f.value("type", "") == "import" && QString::fromStdString(f.value("source", "")) == board && f.value("file", "") != step)
          ops.push_back({{"op", "set"}, {"id", f.value("id", "")}, {"path", "file"}, {"value", step}});
      --boardImports_;
      if (ops.empty()) {
        noteStatus(name + " is up to date with KiCad");
        if (done) done({});
        return;
      }
      QString err = edit(ops, "Update " + name + " from KiCad");
      if (!err.isEmpty()) {
        ++boardImports_;
        return fail(err);
      }
      noteStatus(QString("Updated %1 from KiCad%2").arg(name, why == "changed" ? " (the board was saved)" : ""));
      if (done) done({});
    });
  });
}

bool MainWindow::save() { return model_->path().isEmpty() ? saveAs() : saveTo(model_->path()); }

bool MainWindow::saveAs() {
  QString base = windowFilePath().isEmpty() ? "part" : QFileInfo(windowFilePath()).completeBaseName();
  QString path = QFileDialog::getSaveFileName(this, "Save", startDir() + "/" + base + ".cad.json", "CAD Markup parts (*.cad.json)");
  if (path.isEmpty()) return false;
  if (!path.endsWith(".json")) path += ".cad.json";
  return saveTo(path);
}

// Suppresses import features whose STEP file would crash the kernel, and says so.
QStringList MainWindow::guardImports(json& doc) {
  status_->setText("Checking imported STEP files…");
  QApplication::setOverrideCursor(Qt::BusyCursor);
  checkingSteps_ = true;
  QStringList w = stepcheck::guardDocument(doc);
  checkingSteps_ = false;
  QApplication::restoreOverrideCursor();
  status_->setText({});
  if (!w.isEmpty()) warnLater("Import", w.join("\n\n"));
  return w;
}

// A warning box after the current call returns (a tool call from Claude must not wait on it).
void MainWindow::warnLater(const QString& title, const QString& text) {
  QTimer::singleShot(0, this, [this, title, text]() { QMessageBox::warning(this, title, text); });
}

QString MainWindow::libraryDir() {
  QString env = qEnvironmentVariable("CAD_MARKUP_LIBRARY");
  return env.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + "/CAD Markup" : env;
}

QString MainWindow::startDir() {
  QString last = QSettings().value("lastDir").toString();
  if (!last.isEmpty() && QDir(last).exists()) return last;
  QDir().mkpath(libraryDir());
  return libraryDir();
}

bool MainWindow::saveTo(const QString& path) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) { QMessageBox::warning(this, "Save", "Cannot write " + path); return false; }
  f.write(QByteArray::fromStdString(model_->doc().dump(2) + "\n"));
  f.close();
  model_->setPath(path);
  model_->markSaved();
  QFile::remove(autosavePath());
  addRecent(path);
  updateTitle();
  status_->setText("Saved " + QFileInfo(path).fileName());
  return true;
}

QStringList MainWindow::designDrivers() const { return tree_->designDrivers(); }

QStringList MainWindow::treeScopeParts() const { return tree_->scopeParts(); }

// Opens an imported part's own file, remembering the assembly so the breadcrumb can go back.
void MainWindow::openPartFrom(const QString& path) {
  if (!QFileInfo::exists(path)) { noteStatus("The referenced model is not there: " + QDir::toNativeSeparators(path)); return; }
  const QString from = model_->path();
  if (!maybeSave()) return;
  QStringList keep = backStack_;
  if (!openFile(path)) return;
  if (!from.isEmpty()) keep << from;
  backStack_ = keep;
  updateCrumbs();
}

void MainWindow::updateCrumbs() {
  if (!treeCrumbs_) return;
  const QString link = "color:" + theme::t().accent.name() + ";text-decoration:none";
  QStringList bits;
  if (!backStack_.isEmpty())
    bits << QString("<a href=\"back\" style=\"%1\">‹ Back to %2</a>").arg(link, QFileInfo(backStack_.last()).completeBaseName().remove(".cad").toHtmlEscaped());
  if (!crumbKeys_.isEmpty()) {
    QStringList path;
    const QString root = model_->path().isEmpty() ? QString("Model") : QFileInfo(model_->path()).completeBaseName().remove(".cad");
    path << QString("<a href=\"scope:\" style=\"%1\">%2</a>").arg(link, root.toHtmlEscaped());
    for (int i = 0; i < crumbKeys_.size(); ++i)
      path << (i + 1 < crumbKeys_.size() ? QString("<a href=\"scope:%1\" style=\"%2\">%3</a>").arg(crumbKeys_[i].toHtmlEscaped(), link, crumbNames_[i].toHtmlEscaped())
                                         : "<b>" + crumbNames_[i].toHtmlEscaped() + "</b>");
    bits << path.join(" › ");
  }
  treeCrumbs_->setText(bits.join("<br>"));
  treeCrumbs_->setVisible(!bits.isEmpty());
}

bool MainWindow::maybeSave() {
  if (!editId_.isEmpty()) cancelEdit();
  if (!model_->dirty()) return true;
  auto r = QMessageBox::question(this, "Unsaved changes", "Save changes to this part first?",
                                 QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
  if (r == QMessageBox::Save) return save();
  return r == QMessageBox::Discard;
}

void MainWindow::exportStep() {
  BuildPtr b = model_->last();
  if (!b || !b->body) { QMessageBox::information(this, "Export STEP", "There is no solid to export yet."); return; }
  QString base = model_->path().isEmpty() ? "part" : QFileInfo(model_->path()).completeBaseName().remove(".cad");
  QString path = QFileDialog::getSaveFileName(this, "Export STEP", startDir() + "/" + base + ".step", "STEP (*.step *.stp)");
  if (path.isEmpty()) return;
  auto fut = model_->onKernel<QString>([path, base](cad::Kernel& k, BuildPtr b) -> QString {
    try { k.writeStep(b->body, path.toStdString(), base.toStdString()); return {}; }
    catch (const std::exception& e) { return e.what(); }
  });
  fut.then(this, [this, path](const QString& err) {
    if (err.isEmpty()) status_->setText("Exported " + QFileInfo(path).fileName());
    else QMessageBox::warning(this, "Export STEP", err);
  });
}

void MainWindow::addRecent(const QString& pathIn) {
  QString path = QDir::toNativeSeparators(QFileInfo(pathIn).absoluteFilePath());
  QSettings st;
  QStringList r;
  for (const QString& p : st.value("recent").toStringList()) {
    QString n = QDir::toNativeSeparators(QFileInfo(p).absoluteFilePath());
    if (n.compare(path, Qt::CaseInsensitive) != 0 && !r.contains(n, Qt::CaseInsensitive)) r << n;
  }
  r.prepend(path);
  st.setValue("recent", r.mid(0, 10));
  refreshRecent();
}

void MainWindow::refreshRecent() {
  QStringList recent = QSettings().value("recent").toStringList();
  if (recentMenu_) {
    recentMenu_->clear();
    for (const QString& p : recent) recentMenu_->addAction(p, this, [this, p]() { if (maybeSave()) openFile(p); });
    recentMenu_->setEnabled(!recentMenu_->isEmpty());
  }
  if (!recentBox_) return;
  for (QWidget* w : recentBox_->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) w->deleteLater();
  int shown = 0;
  QStringList seen;
  for (const QString& p : recent) {
    QString key = QFileInfo(p).absoluteFilePath().toLower();
    if (!QFile::exists(p) || shown >= 4 || seen.contains(key)) continue;
    seen << key;
    if (!shown++) {
      auto* l = new QLabel("RECENT", recentBox_);
      l->setObjectName("sectionLabel");
      recentBox_->layout()->addWidget(l);
    }
    auto* b = new QPushButton(QFileInfo(p).fileName().remove(".cad.json") + "   ·  " + QFileInfo(p).absoluteDir().dirName(), recentBox_);
    b->setToolTip(QDir::toNativeSeparators(p));
    b->setProperty("ghost", true);
    b->setCursor(Qt::PointingHandCursor);
    b->setStyleSheet("text-align: left;");
    connect(b, &QPushButton::clicked, this, [this, p]() { if (maybeSave()) openFile(p); });
    recentBox_->layout()->addWidget(b);
  }
}

void MainWindow::updateTitle() {
  QString name = !model_->path().isEmpty() ? QFileInfo(model_->path()).fileName()
                 : !windowFilePath().isEmpty() ? QFileInfo(windowFilePath()).completeBaseName() : "Untitled";
  QString shown = name;
  shown.remove(".cad.json");
  // Show the assembly revision separately from its name and pose. Only use
  // explicit filename tokens, never guess from part revision labels.
  static const QRegularExpression rev(R"((?:^|\s)(R\d+)(?=\s|$))");
  const auto match = rev.match(shown);
  if (match.hasMatch()) {
    const QString label = match.captured(1);
    shown.remove(match.capturedStart(), match.capturedLength());
    shown = "Rev " + label + (shown.trimmed().isEmpty() ? QString() : " · " + shown.trimmed());
  }
  setWindowTitle(QString("%1%2 — CAD Markup").arg(shown, model_->dirty() ? " •" : ""));
  if (docTitle_) docTitle_->setText(shown);
  if (docSub_) docSub_->setText(model_->path().isEmpty() ? (model_->dirty() ? "Not saved yet" : "New part") : model_->dirty() ? "Edited" : "Saved");
}

// ── Drag and drop ────────────────────────────────────────────────────────────────

void MainWindow::dragEnterEvent(QDragEnterEvent* e) {
  if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* e) {
  for (const QUrl& u : e->mimeData()->urls()) {
    QString p = u.toLocalFile();
    if (p.isEmpty()) continue;
    if (isModelFile(p)) importPath(p);
    else if (p.endsWith(".json") && maybeSave()) openFile(p);
  }
}

// ── Autosave and crash recovery ──────────────────────────────────────────────────

QString MainWindow::autosavePath() const {
  QString dir = qEnvironmentVariableIsSet("CAD_MARKUP_PROFILE") ? qEnvironmentVariable("CAD_MARKUP_PROFILE")
                                                                 : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  QDir().mkpath(dir);
  return dir + "/autosave.cad.json";
}

void MainWindow::autosave() {
  if (!model_->dirty()) return;
  QFile f(autosavePath());
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
  json wrap = {{"path", model_->path().toStdString()}, {"document", model_->doc()}};
  f.write(QByteArray::fromStdString(wrap.dump()));
}

void MainWindow::checkRecovery() {
  // Back from an update restart: reopen what was open, unsaved changes included, without asking.
  QSettings st;
  const bool resumed = st.value("resume/pending").toBool();
  const QString resumeFile = st.value("resume/file").toString();
  st.remove("resume");
  if (resumed) Updater::log("resumed after update: " + (resumeFile.isEmpty() ? QString("(no file)") : resumeFile));
  QFile f(autosavePath());
  if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
    if (resumed && !resumeFile.isEmpty() && QFileInfo::exists(resumeFile)) openFile(resumeFile);
    return;
  }
  json wrap;
  try { wrap = json::parse(f.readAll().toStdString()); } catch (...) { f.close(); QFile::remove(autosavePath()); return; }
  f.close();
  QString path = QString::fromStdString(wrap.value("path", ""));
  auto r = resumed ? QMessageBox::Yes
                   : QMessageBox::question(this, "Recover unsaved work?",
                                           QString("CAD Markup closed before %1 was saved. Recover the unsaved changes?").arg(path.isEmpty() ? "a new part" : QFileInfo(path).fileName()));
  if (r == QMessageBox::Yes) {
    try { cad::migrateDocument(wrap["document"]); } catch (const std::exception&) {}
    guardImports(wrap["document"]);  // the crash may have been one of its STEP imports
    model_->load(wrap["document"], path);
    model_->apply({}, "Recovered");  // marks it unsaved
    updateTitle();
  }
  QFile::remove(autosavePath());
}

void MainWindow::closeEvent(QCloseEvent* e) {
  if (!updating_) {  // an update restart keeps unsaved work in the autosave instead of asking
    if (!maybeSave()) { e->ignore(); return; }
    QFile::remove(autosavePath());
  }
  QSettings st;
  st.setValue("geometry", saveGeometry());
  st.setValue("split", split_->saveState());
  chat_->shutdown();
  e->accept();
  // Closing the window ends the app, even while a tooltip (an imported component's name) is
  // still up: Qt counts it as an open window and would otherwise keep running unseen.
  QToolTip::hideText();
  QTimer::singleShot(0, qApp, &QCoreApplication::quit);
}

// ── Updates ───────────────────────────────────────────────────────────────────────

void MainWindow::refreshUpdatePill() {
  if (!updatePill_) return;
  using S = Updater::State;
  S s = updater_->state();
  updatePill_->setVisible(s == S::Downloading || s == S::Ready);
  updatePill_->setEnabled(s == S::Ready && !restartWhenIdle_);
  updatePill_->setProperty("primary", s == S::Ready);
  updatePill_->setText(s == S::Downloading ? QString("Downloading update… %1%").arg(updater_->progress())
                       : restartWhenIdle_  ? QString("Restarting when Claude is done…")
                                           : QString("Update ready · Restart"));
  updatePill_->setToolTip(s == S::Ready ? QString("Version %1 is downloaded. Restart to use it: your file, unsaved changes and chat come back.").arg(updater_->readyVersion())
                                        : QString("Downloading the next version in the background"));
  updatePill_->style()->unpolish(updatePill_);
  updatePill_->style()->polish(updatePill_);
}

void MainWindow::restartForUpdate() {
  if (chat_->anyBusy()) {  // never cut Claude off mid-turn: restart once it is done
    restartWhenIdle_ = true;
    refreshUpdatePill();
    return;
  }
  if (!updater_->applyAndRestart()) { restartWhenIdle_ = false; refreshUpdatePill(); return; }
  quitForUpdate();
}

void MainWindow::quitForUpdate() {
  // What to reopen after the restart: unsaved changes go to the autosave, the chat list and
  // the open chat are in the settings already (chats resume their Claude Code session).
  autosave();
  QSettings st;
  st.setValue("resume/pending", true);
  st.setValue("resume/file", model_->path());
  updating_ = true;
  close();
}

void MainWindow::showWhatsNew() {
  QSettings st;
  const QString now = updater_->currentVersion(), last = st.value("lastRunVersion").toString();
  st.setValue("lastRunVersion", now);
  if (last.isEmpty() || last == now) return;
  QString notes = st.value("update/version").toString() == now ? st.value("update/notes").toString() : QString();
  st.remove("update");
  // A plain dialog: QMessageBox sizes markdown text too small and clips it.
  QDialog d(this);
  d.setWindowTitle("What's new");
  auto* lay = new QVBoxLayout(&d);
  lay->setContentsMargins(20, 16, 20, 14);
  auto* text = new QLabel(&d);
  text->setTextFormat(Qt::MarkdownText);
  text->setWordWrap(true);
  text->setFixedWidth(460);
  text->setText(QString("**CAD Markup is updated to %1**\n\n%2").arg(now, notes.trimmed().isEmpty() ? QString("(no notes for this version)") : notes));
  lay->addWidget(text);
  auto* ok = new QDialogButtonBox(QDialogButtonBox::Ok, &d);
  connect(ok, &QDialogButtonBox::accepted, &d, &QDialog::accept);
  lay->addWidget(ok);
  d.exec();
}

// ── Sketchbook ────────────────────────────────────────────────────────────────────

json MainWindow::sheets() const {
  const json& doc = model_->doc();
  return doc.contains("sheets") && doc["sheets"].is_array() ? doc["sheets"] : json::array();
}

QWidget* MainWindow::buildSheetArea() {
  sheetArea_ = new QWidget(this);
  auto* h = new QHBoxLayout(sheetArea_);
  h->setContentsMargins(10, 10, 10, 0);
  h->setSpacing(10);
  auto* rail = new QFrame(sheetArea_);
  rail->setObjectName("toolRail");
  auto* rv = new QVBoxLayout(rail);
  rv->setContentsMargins(5, 6, 5, 6);
  rv->setSpacing(2);
  sheetView_ = new SheetView(sheetArea_);
  auto* group = new QButtonGroup(rail);
  for (auto [name, tip, key] : std::initializer_list<std::tuple<const char*, const char*, Qt::Key>>{
           {"select", "Select", Qt::Key_V}, {"line", "Line", Qt::Key_L}, {"rect", "Rectangle", Qt::Key_R},
           {"circle", "Circle", Qt::Key_C}, {"arc", "Arc", Qt::Key_A}, {"dim", "Dimension", Qt::Key_D}, {"text", "Note", Qt::Key_T}}) {
    auto* b = iconButton(name, QString("%1 (%2)").arg(tip, QKeySequence(key).toString()), rail);
    b->setObjectName("railTool");
    b->setIconSize(QSize(20, 20));
    b->setCheckable(true);
    QString n = name;
    connect(b, &QToolButton::clicked, this, [this, n]() { sheetView_->setTool(n); });
    auto* a = new QAction(this);
    a->setShortcut(key);
    a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(a, &QAction::triggered, this, [this, n]() { sheetView_->setTool(n); });
    sheetArea_->addAction(a);
    group->addButton(b);
    rv->addWidget(b);
    sheetTools_[n] = b;
  }
  rv->addStretch(1);
  auto* back = iconButton("cube", "Back to the model", rail);
  back->setObjectName("railTool");
  connect(back, &QToolButton::clicked, this, [this]() { updateStage(true); });
  rv->addWidget(back);
  h->addWidget(rail, 0, Qt::AlignTop);

  auto* col = new QVBoxLayout;
  col->setSpacing(6);
  auto* head = new QHBoxLayout;
  sheetTitle_ = new QLabel(sheetArea_);
  sheetTitle_->setObjectName("panelTitle");
  auto* note = new QLabel("Sketchbook · goes to Claude as design intent with your next message", sheetArea_);
  note->setObjectName("panelHint");
  head->addWidget(sheetTitle_);
  head->addSpacing(10);
  head->addWidget(note);
  head->addStretch();
  col->addLayout(head);
  col->addWidget(sheetView_, 1);
  h->addLayout(col, 1);

  connect(sheetView_, &SheetView::toolChanged, this, [this](const QString& t) {
    if (auto* b = sheetTools_.value(t)) b->setChecked(true);
  });
  connect(sheetView_, &SheetView::hintChanged, this, [this](const QString& t) {
    if (stageStack_->currentWidget() == sheetArea_) hint_->setText(t);
  });
  connect(sheetView_, &SheetView::edited, this, [this](const QString& s, const QString& label) {
    editSheet(json::parse(s.toStdString()), label);
  });
  sheetView_->setTool("line");
  return sheetArea_;
}

void MainWindow::editSheet(const json& sheet, const QString& label) {
  json all = sheets();
  bool found = false;
  for (auto& s : all)
    if (s.value("id", "") == sheet.value("id", "")) { s = sheet; found = true; }
  if (!found) all.push_back(sheet);
  edit({{{"op", "sheets"}, {"value", all}}}, label);
}

void MainWindow::openSheet(const QString& id) {
  for (const auto& s : sheets())
    if (s.value("id", "") == id.toStdString()) {
      sheetView_->setSheet(s);
      sheetTitle_->setText(QString::fromStdString(s.value("name", "")));
      stageStack_->setCurrentWidget(sheetArea_);
      hint_->setVisible(true);
      hint_->setText(sheetView_->hint());
      sheetView_->setFocus();
      return;
    }
}

void MainWindow::newSheet() {
  json all = sheets();
  QString id = sheet::nextId(all);
  json s = sheet::make(id, QString("Sheet %1").arg(all.size() + 1));
  editSheet(s, "New sketch sheet");
  openSheet(id);
  sheetView_->setTool("line");
}

// Undo takes back marks first while a markup tool is on (see the Undo action), so it is
// available then even when the model has no history.
void MainWindow::updateUndo() {
  const auto* back = nextVisibility(false);
  const auto* forward = nextVisibility(true);
  const cad::History& h = model_->history();
  bool marking = stageStack_ && stageStack_->currentWidget() == viewArea_ && viewer_->tool() != "select" && !markup_->isEmpty();
  const bool inEdit = !editId_.isEmpty();
  undoAct_->setEnabled(back || h.canUndo() || marking || (inEdit && !editUndo_.empty()));
  redoAct_->setEnabled(forward || h.canRedo() || (inEdit && !editRedo_.empty()));
  undoAct_->setText(marking ? "Undo the last mark" : back ? "Undo " + back->label : inEdit && !editUndo_.empty() ? "Undo in this edit"
                    : h.canUndo() ? "Undo " + QString::fromStdString(h.nextUndo()->label) : "Undo");
  redoAct_->setText(forward ? "Redo " + forward->label : inEdit && !editRedo_.empty() ? "Redo in this edit" : h.canRedo() ? "Redo " + QString::fromStdString(h.nextRedo()->label) : "Redo");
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

// ── Assemblies ────────────────────────────────────────────────────────────────────

// Anchor view operations between document steps. They never enter the document,
// trigger a rebuild, or turn a clean model into an unsaved one.
MainWindow::Visibility MainWindow::visibility() const {
  return {viewer_->hiddenParts(), viewer_->transparentParts(), isolationParts_};
}

void MainWindow::recordVisibility(const Visibility& before, const QString& label) {
  const auto after = visibility();
  if (before.hidden == after.hidden && before.transparent == after.transparent && before.isolation == after.isolation) return;
  visibilityUndo_.push_back({model_->history().size(), label, before, after});
  visibilityRedo_.clear();
  updateUndo();
}

const MainWindow::VisibilityStep* MainWindow::nextVisibility(bool redo) const {
  const auto& stack = redo ? visibilityRedo_ : visibilityUndo_;
  return !stack.empty() && stack.back().depth == model_->history().size() ? &stack.back() : nullptr;
}

bool MainWindow::stepVisibility(bool redo) {
  const auto* step = nextVisibility(redo);
  if (!step) return false;
  const auto state = redo ? step->after : step->before;
  (redo ? visibilityUndo_ : visibilityRedo_).push_back(*step);
  (redo ? visibilityRedo_ : visibilityUndo_).pop_back();
  if (physics_ || dynamic_) endPhysics();
  viewer_->restorePartStates(state.hidden, state.transparent);
  tree_->setPartStates(state.hidden, state.transparent);
  isolated_ = !state.isolation.isEmpty();
  showIsolation(state.isolation);
  updateUndo();
  return true;
}

void MainWindow::partAction(const QString& id, const QString& action) {
  if (action == "bambu") { openInBambu(id); return; }
  if (action == "material") { partMaterial(id); return; }
  if (action == "flexible") { beginPhysics(id); return; }
  if ((physics_ || dynamic_) && (action == "hide" || action == "show" || action == "showall" || action == "isolate" ||
                   action == "transparent" || action == "opaque" || action == "editpart")) endPhysics();
  const json& doc = model_->doc();
  json parts = doc.contains("parts") && doc["parts"].is_array() ? doc["parts"] : json::array();
  auto partOf = [&](const json& f) {
    std::string p = f.value("part", std::string());
    return p.empty() && !parts.empty() ? parts[0].value("id", "") : p;
  };
  auto report = [this](const QString& err) { if (!err.isEmpty()) QMessageBox::warning(this, "Parts", err); };
  if (action == "release") {
    BuildPtr b = model_->last();
    if (!b || model_->busy()) { report("Wait for the rebuild to finish, then release."); return; }
    std::vector<std::string> changes;
    cad::RebuildResult view;
    view.parts = b->parts;
    json next = cad::releaseParts(parts, view, &changes);
    if (changes.empty()) { status_->setText("Release: no part changed since its revision"); return; }
    QStringList lines;
    for (const auto& c : changes) lines << QString::fromStdString(c);
    report(edit({{{"op", "parts"}, {"value", next}}}, "Release: " + lines.join(", ")));
    status_->setText("Released " + lines.join(", "));
    return;
  }
  if (action == "export") {
    BuildPtr b = model_->last();
    const cad::PartResult* part = nullptr;
    if (b)
      for (const auto& pr : b->parts)
        if (pr.id == id.toStdString()) part = &pr;
    if (!part || !part->shape) { report("This part has no solid to export yet."); return; }
    // Exports carry the revision: Bezel_revD.step (a modified part says so: Bezel_revD-modified).
    QString base = QString::fromStdString(part->name.empty() ? part->id : part->name);
    base.replace(QRegularExpression("[^A-Za-z0-9_-]+"), "_");
    if (!part->rev.empty()) base += "_rev" + QString::fromStdString(part->rev) + (part->modified ? "-modified" : "");
    QString path = QFileDialog::getSaveFileName(this, "Export part as STEP", startDir() + "/" + base + ".step", "STEP (*.step *.stp)");
    if (path.isEmpty()) return;
    cad::Shape shape = part->shape;
    model_->onKernel<QString>([path, base, shape](cad::Kernel& k, BuildPtr) -> QString {
      try { k.writeStep(shape, path.toStdString(), base.toStdString()); return {}; }
      catch (const std::exception& e) { return e.what(); }
    }).then(this, [this, path](const QString& err) {
      if (err.isEmpty()) status_->setText("Exported " + QFileInfo(path).fileName());
      else QMessageBox::warning(this, "Export STEP", err);
    });
    return;
  }
  if (action == "open-source") {  // a referenced .cad.json: it is edited at its source
    for (const auto& f : doc["features"])
      if (QString::fromStdString(f.value("id", "")) == id) {
        QString file = QString::fromStdString(f.value("file", ""));
        if (QDir::isRelativePath(file) && !model_->path().isEmpty()) file = QFileInfo(model_->path()).dir().filePath(file);
        openPartFrom(file);
      }
    return;
  }
  // View only (not saved): hide a part, or make it see-through.
  if (action == "editpart") {  // toggles: the same part again (or none) leaves the context
    const bool leave = activePart_ == id || id.isEmpty();
    for (const QString& f : fadedForContext_) viewer_->setPartTransparent(f, false);
    fadedForContext_.clear();
    activePart_ = leave ? QString() : id;
    if (!leave)
      for (const auto& p : parts) {
        const QString other = QString::fromStdString(p.value("id", ""));
        if (other == id || viewer_->transparentParts().contains(other) || viewer_->hiddenParts().contains(other)) continue;
        viewer_->setPartTransparent(other, true);
        fadedForContext_.insert(other);
      }
    tree_->setPartStates(viewer_->hiddenParts(), viewer_->transparentParts());
    noteStatus(leave ? "Back to the assembly" : "Editing part " + id + " in context: new features go into it (right-click > Edit Part again to leave)");
    return;
  }
  if (action == "isolate") {  // SolidWorks Isolate: only this part shown (Show all parts / Exit Isolate brings the rest back)
    const auto before = visibility();
    // Several parts (a copies group: "a,b,c"), and everything inside a sub-assembly.
    QSet<QString> keep;
    for (const QString& one : id.split(',', Qt::SkipEmptyParts)) keep.insert(one);
    for (bool grew = true; grew;) {
      grew = false;
      for (const auto& p : parts) {
        const QString pid = QString::fromStdString(p.value("id", "")), in = QString::fromStdString(p.value("in", ""));
        if (!in.isEmpty() && keep.contains(in) && !keep.contains(pid)) { keep.insert(pid); grew = true; }
      }
    }
    for (const auto& p : parts) {
      const QString other = QString::fromStdString(p.value("id", ""));
      viewer_->setPartHidden(other, !keep.contains(other));
    }
    tree_->setPartStates(viewer_->hiddenParts(), viewer_->transparentParts());
    isolated_ = true;
    showIsolation(QStringList(keep.begin(), keep.end()));
    recordVisibility(before, "Isolate");
    noteStatus("Isolated " + id + ": Esc, or right-click > Exit Isolate, brings the others back");
    return;
  }
  if (action == "hide" || action == "show" || action == "transparent" || action == "opaque" || action == "showall") {
    const auto before = visibility();
    if (action == "showall") { viewer_->showAllParts(); isolated_ = false; showIsolation({}); }
    else if (action == "hide" || action == "show") viewer_->setPartHidden(id, action == "hide");
    else viewer_->setPartTransparent(id, action == "transparent");
    recordVisibility(before, action == "hide" ? "Hide part" : action == "show" ? "Show part" :
                     action == "showall" ? "Show all parts" : action == "transparent" ? "Make transparent" : "Make opaque");
    tree_->setPartStates(viewer_->hiddenParts(), viewer_->transparentParts());
    return;
  }
  if (action == "kicad") {  // the part's (or, without an id, every) KiCad board, exported again
    for (const QString& b : boardSources(id)) refreshBoard(b, "menu");
    return;
  }
  if (action == "select") {
    QStringList ids;
    for (const auto& f : doc["features"]) if (partOf(f) == id.toStdString()) ids << QString::fromStdString(f.value("id", ""));
    showModel();
    tree_->selectIds(ids);
    tree_->revealPart(id);  // its row, opened up through its sub-assemblies and copies group
    highlightParts({id});
    std::vector<cad::Frame> frames;  // the part's own datum, where it sits
    if (const BuildPtr b = model_->last())
      for (const auto& pr : b->parts)
        if (pr.id == id.toStdString()) frames.push_back(pr.frame);
    viewer_->setPartDatums(frames);
    chat_->selectionChanged();
    return;
  }
  auto newPartId = [&]() {
    for (int i = 1;; ++i) {
      std::string pid = "part" + std::to_string(i);
      bool used = false;
      for (const auto& p : parts) used |= p.value("id", "") == pid;
      if (!used) return pid;
    }
  };
  if (action.startsWith("subassembly")) {  // "a,b,c": a new sub-assembly holding these parts ("subassembly=Name" names it)
    const QStringList chosen = id.split(',', Qt::SkipEmptyParts);
    if (chosen.isEmpty()) return;
    // It sits where they sit: in their common parent, if they have one.
    std::string parent;
    bool first = true, same = true;
    for (const auto& p : parts)
      if (chosen.contains(QString::fromStdString(p.value("id", "")))) {
        const std::string in = p.value("in", "");
        if (first) { parent = in; first = false; } else same &= in == parent;
      }
    if (!same) parent.clear();
    bool ok = action.contains('=');
    const QString name = ok ? action.section('=', 1).trimmed()
                            : QInputDialog::getText(this, "New sub-assembly", "Name:", QLineEdit::Normal, "Sub-assembly", &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    const std::string pid = newPartId();
    json group = {{"id", pid}, {"name", name.toStdString()}};
    if (!parent.empty()) group["in"] = parent;
    // At the origin of its parent, so every part keeps its place (their "at" now counts from it).
    json out = json::array();
    bool placed = false;
    for (auto p : parts) {
      if (!placed && chosen.contains(QString::fromStdString(p.value("id", "")))) { out.push_back(group); placed = true; }
      if (chosen.contains(QString::fromStdString(p.value("id", "")))) p["in"] = pid;
      out.push_back(p);
    }
    report(edit({{{"op", "parts"}, {"value", out}}}, "New sub-assembly"));
    noteStatus(QString("%1 parts are in %2 now. Double-click it in the tree to open it there.").arg(chosen.size()).arg(name));
    return;
  }
  if (action == "new") {
    if (parts.empty()) parts.push_back({{"id", newPartId()}, {"name", "Part 1"}});
    std::string pid = newPartId();
    parts.push_back({{"id", pid}, {"name", "Part " + std::to_string(parts.size() + 1)}});
    report(edit({{{"op", "parts"}, {"value", parts}}}, "New part"));
    hint_->setText("New part: ask Claude to build it (\"in the new part, make ...\"), or right-click a feature → Move to part");
    return;
  }
  if (action.startsWith("suppressmate:") || action.startsWith("unsuppressmate:")) {  // a mate kept but not solved, or back
    const bool off = action.startsWith("suppressmate:");
    const int index = action.section(':', 1).toInt();
    for (auto& p : parts)
      if (p.value("id", "") == id.toStdString() && p.contains("mates") && p["mates"].is_array() && index >= 1 && index <= int(p["mates"].size())) {
        json& m = p["mates"][size_t(index - 1)];
        if (off) m["suppressed"] = true;
        else m.erase("suppressed");
      }
    report(edit({{{"op", "parts"}, {"value", parts}}}, off ? "Suppress mate" : "Unsuppress mate"));
    return;
  }
  if (action.startsWith("rename:")) {
    for (auto& p : parts) if (p.value("id", "") == id.toStdString()) p["name"] = action.mid(7).toStdString();
    report(edit({{{"op", "parts"}, {"value", parts}}}, "Rename part"));
    return;
  }
  if (action == "delete") {
    QStringList copies;
    for (const auto& p : parts)
      if (p.value("instance_of", "") == id.toStdString()) copies << QString::fromStdString(p.value("name", p.value("id", "")));
    if (!copies.isEmpty()) {
      report("These parts are instances of this one: " + copies.join(", ") + ". Delete them first.");
      return;
    }
    json keep = json::array();
    std::string parentOfDeleted;
    for (const auto& p : parts)
      if (p.value("id", "") == id.toStdString()) parentOfDeleted = p.value("in", "");
    for (const auto& p : parts) {
      if (p.value("id", "") == id.toStdString()) continue;
      json q = p;
      // Parts that sat in the deleted one move up to its parent.
      if (q.value("in", "") == id.toStdString()) {
        if (parentOfDeleted.empty()) q.erase("in");
        else q["in"] = parentOfDeleted;
      }
      keep.push_back(q);
    }
    for (const auto& f : doc["features"])
      if (partOf(f) == id.toStdString()) {
        report("This part still has features. Delete them or move them to another part first.");
        return;
      }
    // Features without "part" belong to the first part; if that one goes, pin them to theirs.
    std::vector<json> ops;
    if (!parts.empty() && parts[0].value("id", "") == id.toStdString() && keep.size() == 1) keep = json(nullptr);
    ops.push_back({{"op", "parts"}, {"value", keep}});
    report(edit(ops, "Delete part"));
    return;
  }
  if (action == "move") {
    json* part = nullptr;
    for (auto& p : parts) if (p.value("id", "") == id.toStdString()) part = &p;
    if (!part) return;
    QDialog d(this);
    d.setWindowTitle("Move or turn " + QString::fromStdString(part->value("name", "")));
    auto* form = new QFormLayout(&d);
    auto num = [&](double v, double lo, double hi, const QString& suffix) {
      auto* s = new QDoubleSpinBox(&d);
      s->setRange(lo, hi);
      s->setDecimals(2);
      s->setSuffix(suffix);
      s->setValue(v);
      return s;
    };
    json at = part->value("at", json::array({0, 0, 0}));
    auto val = [](const json& v) { return v.is_number() ? v.get<double>() : 0.0; };
    QDoubleSpinBox* x = num(val(at[0]), -1e5, 1e5, " mm");
    QDoubleSpinBox* y = num(val(at[1]), -1e5, 1e5, " mm");
    QDoubleSpinBox* z = num(val(at[2]), -1e5, 1e5, " mm");
    json rot = part->value("rotate", json::object());
    auto* axis = new QComboBox(&d);
    axis->addItems({"z", "y", "x"});
    if (rot.contains("axis") && rot["axis"].is_string()) axis->setCurrentText(QString::fromStdString(rot["axis"].get<std::string>()));
    QDoubleSpinBox* angle = num(rot.contains("angle") ? val(rot["angle"]) : 0, -360, 360, "°");
    form->addRow("X", x);
    form->addRow("Y", y);
    form->addRow("Z", z);
    form->addRow("Turn about", axis);
    form->addRow("Angle", angle);
    auto* note = new QLabel("The part turns about its own origin, then moves.", &d);
    note->setObjectName("panelHint");
    form->addRow(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    form->addRow(buttons);
    if (d.exec() != QDialog::Accepted) return;
    if (x->value() == 0 && y->value() == 0 && z->value() == 0) part->erase("at");
    else (*part)["at"] = {x->value(), y->value(), z->value()};
    if (angle->value() == 0) part->erase("rotate");
    else (*part)["rotate"] = {{"axis", axis->currentText().toStdString()}, {"angle", angle->value()}};
    report(edit({{{"op", "parts"}, {"value", parts}}}, "Move part"));
    return;
  }
  if (action == "assign") {
    // The feature goes with everything it is tied to (its sketch, the features built on it).
    std::set<std::string> group = {id.toStdString()};
    for (bool grew = true; grew;) {
      grew = false;
      for (const auto& f : doc["features"]) {
        std::string fid = f.value("id", "");
        for (const auto& ref : cad::featureRefs(f)) {
          if (group.count(fid) && !group.count(ref)) { group.insert(ref); grew = true; }
          if (group.count(ref) && !group.count(fid)) { group.insert(fid); grew = true; }
        }
      }
    }
    QStringList names;
    for (const auto& p : parts) names << QString::fromStdString(p.value("name", p.value("id", "")));
    names << "New part";
    bool ok = false;
    QString pick = QInputDialog::getItem(this, "Move to part",
                                         group.size() > 1 ? QString("Moves %1 features (this one and the ones tied to it) to:").arg(group.size())
                                                          : QString("Move it to:"),
                                         names, 0, false, &ok);
    if (!ok) return;
    std::vector<json> ops;
    std::string target;
    int index = int(names.indexOf(pick));
    if (index == names.size() - 1) {
      if (parts.empty()) parts.push_back({{"id", newPartId()}, {"name", "Part 1"}});
      target = newPartId();
      parts.push_back({{"id", target}, {"name", "Part " + std::to_string(parts.size() + 1)}});
      ops.push_back({{"op", "parts"}, {"value", parts}});
    } else {
      target = parts[index].value("id", "");
    }
    for (const auto& fid : group) ops.push_back({{"op", "set"}, {"id", fid}, {"path", "part"}, {"value", target}});
    report(edit(ops, "Move to part"));
  }
}
