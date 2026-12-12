#include "mainwindow.h"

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

QFrame* vline(QWidget* parent) {
  auto* f = new QFrame(parent);
  f->setFixedSize(1, 22);
  f->setStyleSheet(theme::css("background: {line};"));
  return f;
}
}  // namespace

MainWindow::MainWindow() {
  model_ = new AppModel(this);
  markup_ = new Markup(this);
  QSettings st;
  dark_ = st.value("dark", true).toBool();  // dark by default; the toggle is remembered
  theme::apply(dark_);
  buildUi();
  applyTheme(dark_);
  restoreGeometry(st.value("geometry").toByteArray());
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
  sketchEditor_->setToolbarVisible(false);  // the sketch tools are on the command bar's Sketch tab
  tree_ = new FeatureTree(this);
  props_ = new PropertyPanel(this);
  editPanel_ = new EditFeaturePanel(this);
  propertyStack_ = new QStackedWidget(this);
  propertyStack_->addWidget(props_);
  propertyStack_->addWidget(editPanel_);
  prompt_ = new SelectionPrompt(this);
  propertyStack_->addWidget(prompt_);
  connect(prompt_, &SelectionPrompt::cancelled, this, &MainWindow::closePrompt);
  connect(prompt_, &SelectionPrompt::accepted, this, [this](const QString& command, const QStringList& ids) {
    closePrompt();
    forcedSelection_ = ids;
    runCommand(command);
    forcedSelection_.clear();
  });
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
  left->setMinimumWidth(220);
  right->setMinimumWidth(330);
  split_->setSizes({270, 900, 400});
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
    const QStringList c = t.mid(rel ? 1 : 0).split(QRegularExpression("[,\s]+"), Qt::SkipEmptyParts);
    if (c.size() != 3) { noteStatus("3D sketch: type three numbers, x, y, z"); return; }
    P3 p{c[0].toDouble(), c[1].toDouble(), c[2].toDouble()};
    if (rel && !draw3d_.empty()) for (int i = 0; i < 3; ++i) p[size_t(i)] += draw3d_.back()[size_t(i)];
    addDraw3dPoint(p);
  });
  connect(viewer_, &Viewer::depthEditRequested, this, [this]() {
    bool ok = false;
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
  connect(tree_, &FeatureTree::removeMesh, this, [this](const QString& id) {
    json meshes = json::array();
    for (const auto& m : model_->doc().value("meshes", json::array())) if (m.value("id", "") != id.toStdString()) meshes.push_back(m);
    edit({{{"op", "meshes"}, {"value", meshes}}}, "Remove mesh");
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
    viewer_->highlightFeatures(ids);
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
    if (!ids.isEmpty() && stageStack_->currentWidget() == sheetArea_) updateStage(true);
    viewer_->highlightFeatures(ids);
    showProperties(ids.value(0));
    chat_->selectionChanged();
  });
  connect(viewer_, &Viewer::escapedIdle, this, &MainWindow::escapeStep);
  connect(viewer_, &Viewer::featureTipRequested, this, [this](const QString& id, const QPoint& at, bool pinned) {
    lastTip_ = featureTip(id);
    if (lastTip_.isEmpty()) return;
    // Double-click: the dimensions stay up a while (SolidWorks shows them in the view).
    QToolTip::showText(at, lastTip_, viewer_, {}, pinned ? 6000 : 4000);
  });
  connect(viewer_, &Viewer::picked, this, [this](const QList<Pick>&) {
    if (editId_.isEmpty()) updateDepthHandle();  // Instant3D arrow on a picked extrude face
  });
  connect(viewer_, &Viewer::picked, this, [this](const QList<Pick>& picks) {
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
    if (!wholeBody) { openEditFeature(featureId); return; }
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
      m.addAction("Isolate", this, [this, id]() { partAction(id, "isolate"); });
      m.addAction(activePart_ == id ? "Exit Edit Part" : "Edit Part (in context)", this, [this, id]() { partAction(id, "editpart"); });
      if (!boardSources(id).isEmpty()) {
        m.addSeparator();
        m.addAction("Refresh from KiCad", this, [this, id]() { partAction(id, "kicad"); });
      }
    }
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

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
  if (watched == viewer_ && (event->type() == QEvent::Resize || event->type() == QEvent::Move || event->type() == QEvent::Show))
    placeCorner();
  return QMainWindow::eventFilter(watched, event);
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

  // Views as a segmented control, then display toggles.
  auto* seg = new QFrame(bar);
  seg->setObjectName("segment");
  auto* sl = new QHBoxLayout(seg);
  sl->setContentsMargins(2, 2, 2, 2);
  sl->setSpacing(0);
  auto* views = new QButtonGroup(seg);
  for (auto [label, name] : std::initializer_list<std::pair<const char*, const char*>>{{"Iso", "iso"}, {"Front", "front"}, {"Top", "top"}, {"Right", "right"}}) {
    auto* b = new QToolButton(seg);
    b->setText(label);
    b->setCheckable(true);
    b->setCursor(Qt::PointingHandCursor);
    QString n = name;
    connect(b, &QToolButton::clicked, this, [this, n]() { viewer_->setView(n); });
    views->addButton(b);
    sl->addWidget(b);
    if (n == "iso") b->setChecked(true);
  }
  h->addWidget(seg);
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
    if (editStep(false)) return;
    if (!editId_.isEmpty()) closeEditForExternal("Edit closed before undo");
    model_->undo();
  });
  redoAct_ = add(editM, "Redo", QKeySequence(Qt::CTRL | Qt::Key_Y), [this]() {  // Ctrl+Shift+Z is Previous View
    if (editStep(true)) return;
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
    QMessageBox::about(this, "CAD Markup", QString("<b>CAD Markup</b> %1 (%2 channel)<br>Mark up a part, and Claude builds it.<br>Engine: OpenCascade.")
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
    auto* bl = new QVBoxLayout(box);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(4);
    treeFilter_ = new QLineEdit(box);
    treeFilter_->setObjectName("treeFilter");
    treeFilter_->setPlaceholderText("Filter features (name or type)");
    treeFilter_->setClearButtonEnabled(true);
    connect(treeFilter_, &QLineEdit::textChanged, tree_, &FeatureTree::setFilter);
    bl->addWidget(treeFilter_);
    bl->addWidget(tree_, 1);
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
  // Confirmation corner (SolidWorks): OK / Cancel at the top right of the 3D view while a
  // feature or sketch is being edited. A native window, so it sits above the OpenGL view.
  corner_ = new QFrame(viewArea_);
  corner_->setObjectName("confirmCorner");
  corner_->setAttribute(Qt::WA_NativeWindow);
  corner_->setAttribute(Qt::WA_StyledBackground);
  corner_->setStyleSheet(theme::css(
      "#confirmCorner { background: {panel}; border: 1px solid {line}; border-radius: 6px; }"
      "#confirmCorner QToolButton { border: none; border-radius: 4px; font-size: 18px; font-weight: 700; min-width: 34px; min-height: 30px; }"
      "#confirmCorner QToolButton#ok { color: {ok}; } #confirmCorner QToolButton#cancel { color: {danger}; }"
      "#confirmCorner QToolButton:hover { background: {text10}; }"));
  auto* cornerLayout = new QHBoxLayout(corner_);
  cornerLayout->setContentsMargins(3, 3, 3, 3);
  cornerLayout->setSpacing(2);
  auto* cornerOk = new QToolButton(corner_);
  cornerOk->setObjectName("ok");
  cornerOk->setText("✓");
  cornerOk->setToolTip("OK: keep it (Enter)");
  auto* cornerCancel = new QToolButton(corner_);
  cornerCancel->setObjectName("cancel");
  cornerCancel->setText("✕");
  cornerCancel->setToolTip("Cancel: put everything back (Esc)");
  cornerLayout->addWidget(cornerOk);
  cornerLayout->addWidget(cornerCancel);
  connect(cornerOk, &QToolButton::clicked, this, [this]() { acceptEdit(); });
  connect(cornerCancel, &QToolButton::clicked, this, [this]() { cancelEdit(); });
  corner_->hide();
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
      else if (!editId_.isEmpty()) acceptEdit();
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
  auto* sub = new QLabel("Import a model to mark it up, or describe a new part to Claude in the chat. "
                         "Mark up what you want changed and Claude builds it.", col);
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
  card("sparkle", "Describe it to Claude", "“A 60 × 40 mm bracket with two M3 holes”", [this]() { chat_->focusInput(); });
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

// A warning box after the current call returns (a tool call from Claude must not wait on it).
void MainWindow::warnLater(const QString& title, const QString& text) {
  QTimer::singleShot(0, this, [this, title, text]() { QMessageBox::warning(this, title, text); });
}

void MainWindow::updateTitle() {
  QString name = !model_->path().isEmpty() ? QFileInfo(model_->path()).fileName()
                 : !windowFilePath().isEmpty() ? QFileInfo(windowFilePath()).completeBaseName() : "Untitled";
  QString shown = name;
  shown.remove(".cad.json");
  setWindowTitle(QString("%1%2 — CAD Markup").arg(shown, model_->dirty() ? " •" : ""));
  if (docTitle_) docTitle_->setText(shown);
  if (docSub_) docSub_->setText(model_->path().isEmpty() ? (model_->dirty() ? "Not saved yet" : "New part") : model_->dirty() ? "Edited" : "Saved");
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
