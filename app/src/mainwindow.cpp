#include "mainwindow.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyleHints>
#include <QToolBar>

#include "chatpanel.h"
#include "panels.h"
#include "relay.h"
#include "viewer.h"

using cad::json;

namespace {
// A small first model so a new document isn't empty: a 60 x 40 x 10 plate.
json starterDocument() {
  return json::parse(R"({"version": 1, "units": "mm", "parameters": {"width": 60, "depth": 40, "thickness": 10},
    "features": [
      {"id": "base_sketch", "type": "sketch", "name": "Base sketch", "plane": "XY",
       "entities": [{"type": "rectangle", "width": "width", "height": "depth"}]},
      {"id": "base", "type": "extrude", "name": "Base plate", "sketch": "base_sketch", "depth": "thickness"}]})");
}
}  // namespace

MainWindow::MainWindow() {
  model_ = new AppModel(this);
  buildUi();
  buildMenus();
  QSettings st;
  dark_ = st.value("dark", qApp->styleHints()->colorScheme() == Qt::ColorScheme::Dark).toBool();
  applyTheme(dark_);
  restoreGeometry(st.value("geometry").toByteArray());
  restoreState(st.value("windowState").toByteArray());

  connect(model_, &AppModel::rebuilt, this, &MainWindow::onRebuilt);
  connect(model_, &AppModel::busyChanged, this, [this](bool b) { busy_->setText(b ? "⟳ Rebuilding…" : ""); });
  connect(model_, &AppModel::dirtyChanged, this, [this]() { updateTitle(); });
  connect(model_, &AppModel::historyChanged, this, [this]() {
    const cad::History& h = model_->history();
    undoAct_->setEnabled(h.canUndo());
    redoAct_->setEnabled(h.canRedo());
    undoAct_->setText(h.canUndo() ? "Undo " + QString::fromStdString(h.nextUndo()->label) : "Undo");
    redoAct_->setText(h.canRedo() ? "Redo " + QString::fromStdString(h.nextRedo()->label) : "Redo");
  });
  connect(&autosaveTimer_, &QTimer::timeout, this, &MainWindow::autosave);
  autosaveTimer_.start(30'000);

  model_->load(starterDocument(), {});
  updateTitle();
  relay_->start();
}

void MainWindow::buildUi() {
  viewer_ = new Viewer(this);
  setCentralWidget(viewer_);
  setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowTabbedDocks);

  auto dock = [this](const QString& title, QWidget* w, Qt::DockWidgetArea area) {
    auto* d = new QDockWidget(title, this);
    d->setObjectName(title);
    d->setWidget(w);
    addDockWidget(area, d);
    return d;
  };
  tree_ = new FeatureTree(this);
  props_ = new PropertyPanel(this);
  params_ = new ParamsPanel(this);
  relay_ = new Relay(this);
  chat_ = new ChatPanel(this, relay_);
  dock("Features", tree_, Qt::LeftDockWidgetArea);
  auto* propDock = dock("Properties", props_, Qt::LeftDockWidgetArea);
  auto* paramDock = dock("Parameters", params_, Qt::LeftDockWidgetArea);
  tabifyDockWidget(propDock, paramDock);
  propDock->raise();
  auto* chatDock = dock("Claude", chat_, Qt::RightDockWidgetArea);
  chatDock->setMinimumWidth(320);
  resizeDocks({chatDock}, {380}, Qt::Horizontal);

  auto edits = [this](const OpList& ops, const QString& label) { edit(ops.ops, label); };
  connect(tree_, &FeatureTree::editOps, this, edits);
  connect(props_, &PropertyPanel::editOps, this, edits);
  connect(params_, &ParamsPanel::editOps, this, edits);
  connect(tree_, &FeatureTree::selectionIds, this, [this](const QStringList& ids) {
    viewer_->highlightFeatures(ids);
    showProperties(ids.value(0));
    chat_->selectionChanged();
  });
  connect(viewer_, &Viewer::picked, this, [this](const QList<Pick>& picks) {
    QStringList owners;
    for (const Pick& p : picks) if (!p.feature.isEmpty() && !owners.contains(p.feature)) owners << p.feature;
    tree_->selectIds(owners);
    if (!owners.isEmpty()) showProperties(owners.first());
    chat_->selectionChanged();
  });

  status_ = new QLabel(this);
  busy_ = new QLabel(this);
  busy_->setStyleSheet("color: #d9774b;");
  statusBar()->addWidget(busy_);
  statusBar()->addPermanentWidget(status_);
}

void MainWindow::buildMenus() {
  QMenu* file = menuBar()->addMenu("&File");
  file->addAction("&New", QKeySequence::New, this, &MainWindow::newFile);
  file->addAction("&Open…", QKeySequence::Open, this, &MainWindow::open);
  recentMenu_ = file->addMenu("Open &recent");
  file->addAction("&Save", QKeySequence::Save, this, &MainWindow::save);
  file->addAction("Save &as…", QKeySequence::SaveAs, this, &MainWindow::saveAs);
  file->addSeparator();
  file->addAction("Export &STEP…", this, &MainWindow::exportStep);
  file->addSeparator();
  file->addAction("E&xit", QKeySequence::Quit, this, &QWidget::close);
  refreshRecent();

  QMenu* editM = menuBar()->addMenu("&Edit");
  undoAct_ = editM->addAction("Undo", QKeySequence::Undo, this, [this]() { model_->undo(); });
  redoAct_ = editM->addAction("Redo", QKeySequence::Redo, this, [this]() { model_->redo(); });
  undoAct_->setEnabled(false);
  redoAct_->setEnabled(false);

  QMenu* view = menuBar()->addMenu("&View");
  const QList<QPair<QString, QString>> views = {{"Front", "front"}, {"Back", "back"}, {"Left", "left"}, {"Right", "right"},
                                                {"Top", "top"}, {"Bottom", "bottom"}, {"Isometric", "iso"}, {"Normal to selection", "normal"}};
  for (int i = 0; i < views.size(); ++i) {
    QString name = views[i].second;
    view->addAction(views[i].first, QKeySequence(Qt::CTRL | (Qt::Key_1 + i)), this, [this, name]() { viewer_->setView(name); });
  }
  view->addAction("Fit", QKeySequence(Qt::Key_F), this, [this]() { viewer_->fit(); });
  view->addSeparator();
  auto toggle = [&](const QString& text, QKeySequence key, bool on, std::function<void(bool)> fn) {
    QAction* a = view->addAction(text);
    a->setShortcut(key);
    a->setCheckable(true);
    a->setChecked(on);
    connect(a, &QAction::toggled, this, fn);
    return a;
  };
  QAction* xray = toggle("X-ray", QKeySequence(Qt::Key_X), false, [this](bool b) { viewer_->setXray(b); });
  QAction* section = toggle("Section", QKeySequence(), false, [this](bool b) { viewer_->setSection(b); });
  QAction* edges = toggle("Edges", QKeySequence(), true, [this](bool b) { viewer_->setEdges(b); });
  view->addSeparator();
  QAction* dark = toggle("Dark theme", QKeySequence(), dark_, [this](bool b) { applyTheme(b); });
  connect(this, &QObject::objectNameChanged, dark, [] {});  // keeps `dark` alive in this scope

  QMenu* help = menuBar()->addMenu("&Help");
  help->addAction("Connect a Claude session…", this, [this]() { chat_->showConnectHelp(); });
  help->addAction("About CAD Markup", this, [this]() {
    QMessageBox::about(this, "CAD Markup", "<b>CAD Markup</b> " CADMARKUP_VERSION "<br>AI-first parametric CAD.<br>Engine: OpenCascade.");
  });

  // One slim toolbar: the few things used all the time.
  QToolBar* tb = addToolBar("Main");
  tb->setObjectName("Main");
  tb->setMovable(false);
  tb->addAction("New", this, &MainWindow::newFile);
  tb->addAction("Open", this, &MainWindow::open);
  tb->addAction("Save", this, &MainWindow::save);
  tb->addSeparator();
  tb->addAction(undoAct_);
  tb->addAction(redoAct_);
  tb->addSeparator();
  for (QString v : {"iso", "front", "top", "right"}) tb->addAction(v == "iso" ? "Iso" : v.at(0).toUpper() + v.mid(1), this, [this, v]() { viewer_->setView(v); });
  tb->addAction("Fit", this, [this]() { viewer_->fit(); });
  tb->addSeparator();
  tb->addAction(xray);
  tb->addAction(section);
  tb->addAction(edges);
}

void MainWindow::applyTheme(bool dark) {
  dark_ = dark;
  QSettings().setValue("dark", dark);
  qApp->setStyle("Fusion");
  QPalette p;
  if (dark) {
    p.setColor(QPalette::Window, QColor(36, 36, 34));
    p.setColor(QPalette::WindowText, QColor(236, 235, 231));
    p.setColor(QPalette::Base, QColor(28, 28, 27));
    p.setColor(QPalette::AlternateBase, QColor(43, 43, 41));
    p.setColor(QPalette::Text, QColor(236, 235, 231));
    p.setColor(QPalette::Button, QColor(43, 43, 41));
    p.setColor(QPalette::ButtonText, QColor(236, 235, 231));
    p.setColor(QPalette::ToolTipBase, QColor(43, 43, 41));
    p.setColor(QPalette::ToolTipText, QColor(236, 235, 231));
    p.setColor(QPalette::PlaceholderText, QColor(154, 153, 147));
    p.setColor(QPalette::Disabled, QPalette::Text, QColor(120, 120, 115));
    p.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(120, 120, 115));
  } else {
    p.setColor(QPalette::Window, QColor(244, 244, 242));
    p.setColor(QPalette::Base, QColor(255, 255, 255));
    p.setColor(QPalette::AlternateBase, QColor(247, 247, 245));
    p.setColor(QPalette::Button, QColor(250, 250, 248));
  }
  p.setColor(QPalette::Highlight, QColor(217, 119, 75));
  p.setColor(QPalette::HighlightedText, Qt::white);
  qApp->setPalette(p);
  viewer_->setDark(dark);
  chat_->setDark(dark);
}

QString MainWindow::edit(const std::vector<json>& opsIn, const QString& label, const QString& group) {
  std::vector<json> ops = opsIn;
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
    return {};
  } catch (const cad::DocError& e) {
    statusBar()->showMessage(QString("Not changed: ") + e.what(), 8000);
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
  tree_->refresh(model_->doc(), model_->last(), aiChanged_);
}

void MainWindow::onRebuilt(BuildPtr r) {
  BuildPtr previous = viewer_ ? flash_.before : nullptr;
  viewer_->showResult(r);
  tree_->refresh(model_->doc(), r, aiChanged_);
  params_->refresh(model_->doc(), r);
  showProperties(props_->featureId());
  if (flash_.pending && r->version == model_->version()) {
    bool lostMaterial = previous && previous->body && r->volume < previous->volume - 1e-6;
    viewer_->flashChanges(flash_.added, flash_.modified, lostMaterial ? previous : nullptr);
    flash_.pending = false;
  }
  int errors = 0;
  for (const auto& f : r->features) errors += f.status == "error";
  QString s;
  if (!r->error.isEmpty()) s = "⚠ " + r->error;
  else s = QString("%1 features%2 · volume %3 mm³ · %4 faces · %5 ms (%6 rebuilt, %7 cached)")
               .arg(r->features.size()).arg(errors ? QString(" · %1 error(s)").arg(errors) : "")
               .arg(r->volume, 0, 'f', 1).arg(r->faceCount).arg(r->ms, 0, 'f', 0).arg(r->rebuilt).arg(r->reused);
  status_->setText(s);
}

void MainWindow::showProperties(const QString& id) {
  if (id.isEmpty()) { props_->clear(); return; }
  for (const auto& f : model_->doc()["features"]) {
    if (QString::fromStdString(f.value("id", "")) == id) {
      BuildPtr b = model_->last();
      props_->showFeature(f, b ? b->status(id.toStdString()) : nullptr);
      return;
    }
  }
  props_->clear();
}

QString MainWindow::selectionContext() const {
  QStringList parts;
  BuildPtr b = model_->last();
  auto nameOf = [this](const QString& id) {
    for (const auto& f : model_->doc()["features"]) if (QString::fromStdString(f.value("id", "")) == id) return QString::fromStdString(f.value("name", f.value("id", "")));
    return id;
  };
  for (const Pick& p : viewer_->picks()) {
    QString d = QString("%1 %2").arg(p.kind).arg(p.index);
    if (b && b->body && p.kind == "face") {
      const auto& fi = model_->kernelUnsafe().faces(b->body);  // caches are filled on the worker; read-only here
      if (p.index < int(fi.size())) {
        const cad::FaceInfo& f = fi[p.index];
        if (f.kind == cad::SurfaceKind::Plane) d += QString(" (plane, normal %1 %2 %3)").arg(f.normal.x, 0, 'g', 3).arg(f.normal.y, 0, 'g', 3).arg(f.normal.z, 0, 'g', 3);
        else if (f.radius > 0) d += QString(" (round, r %1)").arg(f.radius, 0, 'g', 4);
      }
    }
    if (!p.feature.isEmpty()) d += " of " + nameOf(p.feature) + " [" + p.feature + "]";
    parts << d;
  }
  if (parts.isEmpty()) {
    for (const QString& id : tree_->selectedIds()) parts << "feature " + nameOf(id) + " [" + id + "]";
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
    p.drawImage(QRectF(r.topLeft() * shot.devicePixelRatio() / shot.devicePixelRatio(), QSizeF(r.size())), view);
  }
  return shot;
}

// ── Files ─────────────────────────────────────────────────────────────────────────

void MainWindow::newFile() {
  if (!maybeSave()) return;
  aiChanged_.clear();
  model_->load(starterDocument(), {});
  viewer_->fit();
  updateTitle();
}

void MainWindow::open() {
  if (!maybeSave()) return;
  QString path = QFileDialog::getOpenFileName(this, "Open model", QSettings().value("lastDir").toString(), "CAD Markup models (*.cad.json *.json)");
  if (!path.isEmpty()) openFile(path);
}

bool MainWindow::openFile(const QString& path) {
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) { QMessageBox::warning(this, "Open", "Cannot open " + path); return false; }
  json doc;
  try {
    doc = json::parse(f.readAll().toStdString());
    cad::parseDocument(doc.dump());  // reject broken files with a clear message
  } catch (const std::exception& e) {
    QMessageBox::warning(this, "Open", QString("%1 is not a valid model:\n%2").arg(path, e.what()));
    return false;
  }
  aiChanged_.clear();
  model_->load(doc, path);
  QSettings().setValue("lastDir", QFileInfo(path).absolutePath());
  addRecent(path);
  updateTitle();
  QTimer::singleShot(300, viewer_, &Viewer::fit);
  return true;
}

bool MainWindow::save() { return model_->path().isEmpty() ? saveAs() : saveTo(model_->path()); }

bool MainWindow::saveAs() {
  QString path = QFileDialog::getSaveFileName(this, "Save model", QSettings().value("lastDir").toString() + "/model.cad.json", "CAD Markup models (*.cad.json)");
  if (path.isEmpty()) return false;
  if (!path.endsWith(".json")) path += ".cad.json";
  return saveTo(path);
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
  statusBar()->showMessage("Saved " + path, 3000);
  return true;
}

bool MainWindow::maybeSave() {
  if (!model_->dirty()) return true;
  auto r = QMessageBox::question(this, "Unsaved changes", "Save changes to this model first?",
                                 QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
  if (r == QMessageBox::Save) return save();
  return r == QMessageBox::Discard;
}

void MainWindow::exportStep() {
  BuildPtr b = model_->last();
  if (!b || !b->body) { QMessageBox::information(this, "Export STEP", "There is no solid to export yet."); return; }
  QString base = model_->path().isEmpty() ? "model" : QFileInfo(model_->path()).completeBaseName().remove(".cad");
  QString path = QFileDialog::getSaveFileName(this, "Export STEP", QSettings().value("lastDir").toString() + "/" + base + ".step", "STEP (*.step *.stp)");
  if (path.isEmpty()) return;
  auto fut = model_->onKernel<QString>([path, base](cad::Kernel& k, BuildPtr b) -> QString {
    try { k.writeStep(b->body, path.toStdString(), base.toStdString()); return {}; }
    catch (const std::exception& e) { return e.what(); }
  });
  fut.then(this, [this, path](const QString& err) {
    if (err.isEmpty()) statusBar()->showMessage("Exported " + path, 4000);
    else QMessageBox::warning(this, "Export STEP", err);
  });
}

void MainWindow::addRecent(const QString& path) {
  QSettings st;
  QStringList r = st.value("recent").toStringList();
  r.removeAll(path);
  r.prepend(path);
  st.setValue("recent", r.mid(0, 10));
  refreshRecent();
}

void MainWindow::refreshRecent() {
  recentMenu_->clear();
  for (const QString& p : QSettings().value("recent").toStringList()) {
    recentMenu_->addAction(p, this, [this, p]() { if (maybeSave()) openFile(p); });
  }
  recentMenu_->setEnabled(!recentMenu_->isEmpty());
}

void MainWindow::updateTitle() {
  QString name = model_->path().isEmpty() ? "Untitled" : QFileInfo(model_->path()).fileName();
  setWindowTitle(QString("%1%2 — CAD Markup").arg(name, model_->dirty() ? " •" : ""));
}

// ── Autosave and crash recovery ──────────────────────────────────────────────────

QString MainWindow::autosavePath() const {
  QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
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
  QFile f(autosavePath());
  if (!f.exists() || !f.open(QIODevice::ReadOnly)) return;
  json wrap;
  try { wrap = json::parse(f.readAll().toStdString()); } catch (...) { f.close(); QFile::remove(autosavePath()); return; }
  f.close();
  QString path = QString::fromStdString(wrap.value("path", ""));
  auto r = QMessageBox::question(this, "Recover unsaved work?",
                                 QString("CAD Markup closed before %1 was saved. Recover the unsaved changes?").arg(path.isEmpty() ? "a new model" : QFileInfo(path).fileName()));
  if (r == QMessageBox::Yes) {
    model_->load(wrap["document"], path);
    model_->apply({}, "Recovered");  // marks it unsaved
    updateTitle();
  }
  QFile::remove(autosavePath());
}

void MainWindow::closeEvent(QCloseEvent* e) {
  if (!maybeSave()) { e->ignore(); return; }
  QFile::remove(autosavePath());
  QSettings st;
  st.setValue("geometry", saveGeometry());
  st.setValue("windowState", saveState());
  chat_->shutdown();
  e->accept();
}
