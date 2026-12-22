#include "appmodel.h"
#include "flex.h"

#include <algorithm>

#include <QThread>

#include <QFutureWatcher>
#include <QPromise>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

bool BuildResult::ok() const {
  if (!error.isEmpty()) return false;
  for (const auto& f : features) {
    if (f.status == "error") return false;
  }
  return true;
}

const std::map<std::string, double>& BuildResult::paramsOf(const std::string& featureId) const {
  if (const cad::FeatureStatus* f = status(featureId)) {
    auto it = partParams.find(f->part);
    if (it != partParams.end()) return it->second;
  }
  return params;
}

const cad::FeatureStatus* BuildResult::status(const std::string& id) const {
  for (const auto& f : features) {
    if (f.id == id) return &f;
  }
  return nullptr;
}

struct AppModel::Waiter {
  quint64 version;
  QPromise<BuildPtr> promise;
};

AppModel::AppModel(QObject* parent) : QObject(parent) {
  qRegisterMetaType<BuildPtr>();
  pool_.setMaxThreadCount(1);
  pool_.setExpiryTimeout(-1);  // keep the one kernel thread alive
  kernel_ = cad::makeOcctKernel();
  // Board / STEP imports load from a binary copy after the first time (MainBoard: 7 s -> 1.7 s).
  const QString cache = qEnvironmentVariableIsSet("CAD_MARKUP_PROFILE") ? qEnvironmentVariable("CAD_MARKUP_PROFILE") + "/cache"
                                                                     : QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
  kernel_->setStepCache(QDir::fromNativeSeparators(cache + "/step").toStdString());
  engine_ = std::make_unique<cad::Engine>(*kernel_);
  engine_->setProgress([this](int done, int total) {
    QMetaObject::invokeMethod(this, [this, done, total] { emit progress(done, total); }, Qt::QueuedConnection);
  }, &cancel_);
  // Parts build in parallel, one kernel per thread (dive computer case: 10.2 s -> 7.3 s).
  const std::string stepCache = QDir::fromNativeSeparators(cache + "/step").toStdString();
  engine_->setParallel([stepCache] {
    auto k = cad::makeOcctKernel();
    k->setStepCache(stepCache);
    return k;
  }, std::clamp(QThread::idealThreadCount(), 1, 4));
}

AppModel::~AppModel() { pool_.waitForDone(); }

const cad::Change& AppModel::apply(const std::vector<cad::json>& ops, const QString& label, const QString& group) {
  const cad::Change& c = history_.apply(ops, label.toStdString(), group.toStdString());
  emit historyBranched();
  changed(label);
  return c;
}

void AppModel::undo() {
  if (!history_.canUndo()) return;
  QString label = QString::fromStdString(history_.nextUndo()->label);
  try { history_.undo(); } catch (const cad::DocError&) { return; }
  changed("Undo " + label);
}

void AppModel::redo() {
  if (!history_.canRedo()) return;
  QString label = QString::fromStdString(history_.nextRedo()->label);
  try { history_.redo(); } catch (const cad::DocError&) { return; }
  changed("Redo " + label);
}

void AppModel::cancelPreview(const QString& group, bool dirtyBefore) {
  if (history_.canUndo() && history_.nextUndo()->group == group.toStdString()) {
    history_.discardLast();
  } else {
    history_.closeGroup();
  }
  ++version_;
  dirty_ = dirtyBefore;
  emit docChanged("Cancel edit");
  emit historyChanged();
  emit dirtyChanged(dirty_);
  scheduleRebuild();
}

void AppModel::revertOne(const cad::Change& change, size_t opIndex) {
  cad::Change copy = change;  // `change` may live in the history we are about to modify
  history_.revertOne(copy, opIndex);
  emit historyBranched();
  changed("Undo one change");
}

void AppModel::load(cad::json doc, const QString& path) {
  history_.reset(std::move(doc));
  path_ = path;
  dirty_ = false;
  changed("Open");
  dirty_ = false;
  emit dirtyChanged(false);
}

void AppModel::adopt(const AppModel& prepared) {
  Q_ASSERT(!busy_ && !prepared.busy_ && prepared.last_ && prepared.last_->version == prepared.version_);
  auto result=std::make_shared<BuildResult>(*prepared.last_);
  history_.reset(prepared.doc());
  path_=prepared.path_;
  dirty_=false;
  result->version=++version_;
  last_=result;
  emit docChanged("Open");
  emit historyChanged();
  emit dirtyChanged(false);
  emit rebuilt(last_);
}

void AppModel::changed(const QString& label) {
  ++version_;
  if (!dirty_ && label != "Open") { dirty_ = true; emit dirtyChanged(true); }
  emit docChanged(label);
  emit historyChanged();
  scheduleRebuild();
}

void AppModel::cancelRebuild() {
  if (!busy_) return;
  cancel_ = true;
  again_ = false;
}

void AppModel::scheduleRebuild() {
  if (busy_) { again_ = true; ++coalescedCount_; return; }
  cancel_ = false;
  ++rebuildCount_;
  busy_ = true;
  emit busyChanged(true);
  cad::json doc = history_.doc();
  quint64 v = version_;
  cad::Engine* engine = engine_.get();
  cad::Kernel* kernel = kernel_.get();
  auto* watcher = new QFutureWatcher<BuildPtr>(this);
  connect(watcher, &QFutureWatcher<BuildPtr>::finished, this, [this, watcher]() {
    BuildPtr r = watcher->result();
    watcher->deleteLater();
    last_ = r;
    busy_ = false;
    const bool latest = r->version == version_;
    if (!latest) ++droppedResultCount_;
    qInfo().noquote() << QString("[perf] rebuild finished version=%1 current=%2 queued=%3 engine_ms=%4%5")
                             .arg(r->version).arg(version_).arg(again_).arg(r->ms).arg(latest ? "" : " (stale display dropped)");
    if (latest) emit rebuilt(r);
    for (auto it = waiters_.begin(); it != waiters_.end();) {
      if ((*it)->version <= r->version) {
        (*it)->promise.addResult(r);
        (*it)->promise.finish();
        it = waiters_.erase(it);
      } else {
        ++it;
      }
    }
    if (again_) { again_ = false; scheduleRebuild(); }
    else emit busyChanged(false);
  });
  // Relative import paths are read from the open file's folder.
  const std::string baseDir = path_.isEmpty() ? std::string() : QDir::toNativeSeparators(QFileInfo(path_).absolutePath()).toStdString();
  watcher->setFuture(QtConcurrent::run(&pool_, [doc, v, engine, kernel, baseDir]() -> BuildPtr {
    auto r = std::make_shared<BuildResult>();
    r->version = v;
    try {
      cad::Document d = cad::parseDocument(doc.dump());
      d.baseDir = baseDir;
      cad::RebuildResult rr = engine->rebuild(d);
      if (d.rollback.empty()) r->designChecks=cad::designChecks(*kernel,d,rr);
      r->body = rr.body;
      r->faceOwner = rr.faceOwner;
      r->faceLook = rr.faceLook;
      r->features = rr.features;
      r->parts = rr.parts;
      r->mates = rr.mates;
      r->before = std::move(rr.before);
      r->sketchFrames = std::move(rr.sketchFrames);
      r->refAxes = std::move(rr.refAxes);
      r->params = rr.parameters;
      r->partParams = rr.partParameters;
      {
        std::map<std::string, int> seen;
        for (const auto& [part, values] : rr.partParameters)
          for (const auto& [name, value] : values)
            if (!rr.parameters.count(name)) ++seen[name];
        for (const auto& [part, values] : rr.partParameters)
          for (const auto& [name, value] : values)
            if (seen.count(name) && seen[name] == 1) r->params[name] = value;
      }
      r->rebuilt = rr.rebuilt;
      r->reused = rr.reused;
      r->ms = rr.ms;
      if (r->body) {
        // Fill the shape's face/edge caches here, so the UI thread only reads them.
        const auto& faces=kernel->faces(r->body);
        r->faceCount = int(faces.size());
        for (size_t i=0;i<faces.size() && i<r->faceOwner.size();++i)
          r->anchors.emplace(r->faceOwner[i],faces[i].centroid);
        kernel->edges(r->body);
        if (rr.parts.empty()) {
          r->volume = kernel->volume(r->body);
          r->bbox = kernel->bounds(r->body);
        } else {
          // From the parts: the engine keeps them for parts that did not change (a board's
          // volume and box take seconds).
          r->volume = 0;
          bool first = true;
          for (const auto& p : rr.parts) {
            if (p.faceCount == 0) continue;
            r->volume += p.volume;
            const cad::Vec3 lo = p.bounds[0], hi = p.bounds[1];
            if (first) r->bbox = p.bounds;
            r->bbox[0] = {std::min(r->bbox[0].x, lo.x), std::min(r->bbox[0].y, lo.y), std::min(r->bbox[0].z, lo.z)};
            r->bbox[1] = {std::max(r->bbox[1].x, hi.x), std::max(r->bbox[1].y, hi.y), std::max(r->bbox[1].z, hi.z)};
            first = false;
          }
        }
      }
    } catch (const std::exception& e) {
      r->error = QString::fromStdString(e.what());
    } catch (...) {
      r->error = "unexpected engine failure";
    }
    return r;
  }));
}

QFuture<BuildPtr> AppModel::built() {
  if (!busy_ && last_ && last_->version >= version_) return QtFuture::makeReadyValueFuture(last_);
  auto w = std::make_shared<Waiter>();
  w->version = version_;
  w->promise.start();
  QFuture<BuildPtr> f = w->promise.future();
  waiters_.push_back(w);
  if (!busy_) scheduleRebuild();
  return f;
}
