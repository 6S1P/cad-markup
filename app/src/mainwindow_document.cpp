// MainWindow: the document: new / open / import / save / export, KiCad boards, recent files,
// drag and drop, autosave and recovery, Pack and Go, and Sketchbook sheets.
#include "mainwindow.h"

#include <QApplication>
#include <QButtonGroup>
#include <QDir>
#include <QDragEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>
#include <functional>
#include <set>

#include "chatpanel.h"
#include "commandbar.h"
#include "docops.h"
#include "drawing.h"
#include "features.h"
#include "flex.h"
#include "kicad.h"
#include "lint.h"
#include "markup.h"
#include "model.h"
#include "panels.h"
#include "relay.h"
#include "selectors.h"
#include "sheet.h"
#include "sketchbook.h"
#include "sketcheditor.h"
#include "stepcheck.h"
#include "theme.h"
#include "updater.h"
#include "viewer.h"

using cad::json;

namespace {
// "Start from a plate": a 60 x 40 x 10 plate with its sizes as parameters.
json plateDocument() {
  return json::parse(R"({"version": 1, "units": "mm", "parameters": {"width": 60, "depth": 40, "thickness": 10},
    "features": [
      {"id": "base_sketch", "type": "sketch", "name": "Base sketch", "plane": "XY",
       "entities": [{"type": "rectangle", "width": "width", "height": "depth"}]},
      {"id": "base", "type": "extrude", "name": "Base plate", "sketch": "base_sketch", "depth": "thickness"}]})");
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
}  // namespace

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

// ── Files ─────────────────────────────────────────────────────────────────────────

void MainWindow::resetModelState() {
  flash_ = {};  // a change flash of the old model must not compare against the new one
  viewer_->resetForNewModel();
  exploded_ = false;
  isolated_ = false;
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

bool MainWindow::openFile(const QString& path) {
  if (!editId_.isEmpty()) cancelEdit();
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
