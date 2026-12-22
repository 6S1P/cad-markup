// The open document: undo history + rebuilds on a worker thread.
//
// Every change goes through apply() as document operations (engine/src/docops.h), so the
// user's edits and the AI's edits share one undo stack. Rebuilds run on one background
// thread (the kernel is not thread-safe, so all kernel work is queued there) and the UI
// gets the result as a BuildPtr. An engine error never throws out of here.
#pragma once

#include <QFuture>
#include <QObject>
#include <QThreadPool>
#include <QStringList>
#include <functional>
#include <memory>

#include "docops.h"
#include "engine.h"
#include "kernel.h"

struct BuildResult {
  quint64 version = 0;  // document version this result belongs to
  cad::Shape body;
  std::vector<std::string> faceOwner;
  std::vector<cad::FaceLookPtr> faceLook;  // per face: color / component name from an import, or null
  std::map<std::string,cad::Vec3> anchors;
  cad::json designChecks = cad::json::array();
  std::vector<cad::FeatureStatus> features;
  std::vector<cad::PartResult> parts;  // assemblies: one per part (empty = a single part)
  std::vector<cad::MateStatus> mates;  // every listed mate after the solve
  std::map<std::string, cad::State> before;  // pre-feature bodies and owners for edit picking
  std::map<std::string, cad::Frame> sketchFrames;  // evaluated planes: sketches and reference planes
  std::map<std::string, std::pair<cad::Vec3, cad::Vec3>> refAxes;  // reference axes: point, direction
  // The shared parameters plus every part's own whose name no other part uses (for values not
  // tied to one feature); paramsOf(feature) is exact.
  std::map<std::string, double> params;
  std::map<std::string, std::map<std::string, double>> partParams;  // parts with their own: shared + own
  const std::map<std::string, double>& paramsOf(const std::string& featureId) const;
  QString error;  // the whole document failed (bad parameters, unreadable)
  double volume = 0;
  std::array<cad::Vec3, 2> bbox{};
  int faceCount = 0, rebuilt = 0, reused = 0;
  double ms = 0;
  bool ok() const;
  const cad::FeatureStatus* status(const std::string& id) const;
};
using BuildPtr = std::shared_ptr<const BuildResult>;
Q_DECLARE_METATYPE(BuildPtr)

class AppModel : public QObject {
  Q_OBJECT
public:
  explicit AppModel(QObject* parent = nullptr);
  ~AppModel() override;

  const cad::json& doc() const { return history_.doc(); }
  cad::History& history() { return history_; }
  quint64 version() const { return version_; }
  BuildPtr last() const { return last_; }
  bool busy() const { return busy_; }
  quint64 rebuildCount() const { return rebuildCount_; }
  quint64 coalescedCount() const { return coalescedCount_; }
  quint64 droppedResultCount() const { return droppedResultCount_; }

  // Edits. Throw cad::DocError (with a readable message) if the change is invalid.
  const cad::Change& apply(const std::vector<cad::json>& ops, const QString& label, const QString& group = {});
  void undo();
  void redo();
  void cancelPreview(const QString& group, bool dirtyBefore);
  void revertOne(const cad::Change& change, size_t opIndex);
  void load(cad::json doc, const QString& path);  // new/open: clears history
  void adopt(const AppModel& prepared);

  QString path() const { return path_; }
  void setPath(const QString& p) { path_ = p; }
  bool dirty() const { return dirty_; }
  void markSaved() { dirty_ = false; emit dirtyChanged(false); }

  // A future that resolves with the build of the current document (or a newer one).
  QFuture<BuildPtr> built();
  // Runs work on the kernel thread (selectors, export...). fn gets the kernel and the last build.
  template <class R>
  QFuture<R> onKernel(std::function<R(cad::Kernel&, BuildPtr)> fn);

  cad::Kernel& kernelUnsafe() { return *kernel_; }  // only from the kernel thread

  void cancelRebuild();  // stops the running rebuild after the feature it is on
signals:
  void progress(int done, int total);  // features done in the running rebuild
  void docChanged(const QString& label);
  void rebuilt(BuildPtr result);
  void busyChanged(bool busy);
  void dirtyChanged(bool dirty);
  void historyChanged();
  void historyBranched();

private:
  void changed(const QString& label);
  void scheduleRebuild();

  cad::History history_;
  quint64 version_ = 0;
  QString path_;
  bool dirty_ = false;
  bool busy_ = false, again_ = false;
  std::atomic<bool> cancel_{false};
  quint64 rebuildCount_ = 0, coalescedCount_ = 0, droppedResultCount_ = 0;
  BuildPtr last_;
  QThreadPool pool_;  // one thread: all kernel work
  std::unique_ptr<cad::Kernel> kernel_;
  std::unique_ptr<cad::Engine> engine_;
  struct Waiter;
  std::vector<std::shared_ptr<Waiter>> waiters_;
};

#include <QtConcurrent/QtConcurrentRun>

template <class R>
QFuture<R> AppModel::onKernel(std::function<R(cad::Kernel&, BuildPtr)> fn) {
  BuildPtr b = last_;
  cad::Kernel* k = kernel_.get();
  return QtConcurrent::run(&pool_, [fn, b, k]() { return fn(*k, b); });
}
