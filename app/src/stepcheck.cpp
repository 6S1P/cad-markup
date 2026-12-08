#include "stepcheck.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

namespace stepcheck {
namespace {

constexpr int kTimeoutMs = 5 * 60 * 1000;  // a file the helper can't load in 5 minutes would hang the app too

QString helperPath() {
  QString env = qEnvironmentVariable("CAD_MARKUP_ENGINE");
  if (!env.isEmpty()) return env;
  QString dir = QCoreApplication::applicationDirPath();
  for (QString p : {dir + "/cadengine.exe", dir + "/engine/cadengine.exe", dir + "/cadengine", dir + "/engine/cadengine"})
    if (QFile::exists(p)) return p;
  return {};
}

bool isStep(const QString& file) {
  static const QRegularExpression re(R"(\.(step|stp)$)", QRegularExpression::CaseInsensitiveOption);
  return re.match(file).hasMatch();
}

// The file (path, size, date) and the app version (a newer OpenCascade may read it differently).
QString cacheKey(const QFileInfo& fi) {
  return fi.absoluteFilePath() + "|" + QString::number(fi.size()) + "|" + QString::number(fi.lastModified().toMSecsSinceEpoch()) +
         "|" + QCoreApplication::applicationVersion();
}

struct Result {
  QString error;
  nlohmann::json report;
};

// Files that passed are remembered on disk too, so opening a model with big boards does not
// check them again every time (the MainBoard takes ~17 s).
QString cacheBase() {
  return qEnvironmentVariableIsSet("CAD_MARKUP_PROFILE") ? qEnvironmentVariable("CAD_MARKUP_PROFILE") + "/cache"
                                                        : QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
}
QString diskPath() { return cacheBase() + "/stepcheck.json"; }

// The helper reads the STEP into the engine's STEP cache too (the same folder as the app's
// engine uses), so the app then loads the fast binary copy instead of reading the STEP again.
QStringList helperArgs(const QString& docPath, const QString& meshPath) {
  return {docPath, "--mesh", meshPath, "--step-cache", QDir::fromNativeSeparators(cacheBase() + "/step")};
}

QHash<QString, Result> loadDisk() {
  QHash<QString, Result> c;
  QFile f(diskPath());
  if (!f.open(QIODevice::ReadOnly)) return c;
  auto j = nlohmann::json::parse(f.readAll().toStdString(), nullptr, false);
  if (!j.is_object()) return c;
  for (auto it = j.begin(); it != j.end(); ++it) c.insert(QString::fromStdString(it.key()), Result{{}, it.value()});
  return c;
}

QHash<QString, Result>& cache() {
  static QHash<QString, Result> c = loadDisk();
  return c;
}

void remember(const QString& key, const Result& r) {
  cache().insert(key, r);
  if (!r.error.isEmpty()) return;  // a refusal is checked again next time (it may have been a slow moment)
  nlohmann::json j = nlohmann::json::object();
  for (auto it = cache().cbegin(); it != cache().cend(); ++it) {
    if (!it.value().error.isEmpty()) continue;
    if (!QFileInfo::exists(it.key().section('|', 0, 0))) continue;  // forget files that are gone
    j[it.key().toStdString()] = it.value().report;
  }
  QDir().mkpath(QFileInfo(diskPath()).absolutePath());
  QSaveFile f(diskPath());
  if (!f.open(QIODevice::WriteOnly)) return;
  f.write(QByteArray::fromStdString(j.dump()));
  f.commit();
}

// Writes the one-import document the helper loads. Returns its path ("" if it can't).
QString writeCheckDoc(const QTemporaryDir& tmp, const QFileInfo& fi) {
  nlohmann::ordered_json doc = {{"version", 1}, {"units", "mm"}, {"parameters", nlohmann::ordered_json::object()},
                                {"features", {{{"id", "check"}, {"type", "import"}, {"name", "check"},
                                               {"file", QDir::fromNativeSeparators(fi.absoluteFilePath()).toStdString()}}}}};
  QString docPath = tmp.filePath("check.cad.json");
  QFile f(docPath);
  if (!f.open(QIODevice::WriteOnly)) return {};
  f.write(QByteArray::fromStdString(doc.dump()));
  return docPath;
}

// What the finished (or timed-out) helper means.
Result interpret(QProcess& proc, bool timedOut, const QString& name) {
  Result r;
  if (timedOut) {
    r.error = QString("%1 was not imported: loading it took more than %2 minutes, so it would freeze the app. "
                      "Import smaller files (e.g. one STEP per part) instead.").arg(name).arg(kTimeoutMs / 60000);
  } else if (proc.exitStatus() == QProcess::CrashExit || proc.exitCode() > 2 || proc.exitCode() < 0) {
    // 0 = fine, 1 = a feature failed, 2 = unusable file: the engine reports those normally.
    r.error = QString("%1 was not imported: it crashes the CAD kernel (OpenCascade) while loading, which would close "
                      "the app. Import smaller files instead (e.g. one STEP per part), or re-export it.").arg(name);
  } else {
    QByteArray out = proc.readAll();  // the JSON report (OpenCascade may print lines around it)
    int a = out.indexOf('{'), b = out.lastIndexOf('}');
    if (a >= 0 && b > a) r.report = nlohmann::json::parse(out.mid(a, b - a + 1).toStdString(), nullptr, false);
    if (r.report.is_discarded()) r.report = nlohmann::json();
  }
  return r;
}

}  // namespace

void checkLater(const QString& file, QObject* ctx, std::function<void(QString, nlohmann::json)> done) {
  QFileInfo fi(file);
  QString helper = helperPath();
  if (!isStep(file) || !fi.exists() || helper.isEmpty()) {
    QTimer::singleShot(0, ctx, [done]() { done({}, {}); });
    return;
  }
  const QString key = cacheKey(fi);
  if (cache().contains(key)) {
    Result r = cache().value(key);
    QTimer::singleShot(0, ctx, [done, r]() { done(r.error, r.report); });
    return;
  }
  auto tmp = std::make_shared<QTemporaryDir>();
  QString docPath = tmp->isValid() ? writeCheckDoc(*tmp, fi) : QString();
  if (docPath.isEmpty()) {
    QTimer::singleShot(0, ctx, [done]() { done({}, {}); });
    return;
  }
  auto* proc = new QProcess(ctx);
  auto* timer = new QTimer(proc);
  timer->setSingleShot(true);
  proc->setProcessChannelMode(QProcess::SeparateChannels);
  auto finish = [proc, timer, tmp, done, key, name = fi.fileName()](bool timedOut) {
    if (proc->property("handled").toBool()) return;
    proc->setProperty("handled", true);
    timer->stop();
    if (timedOut) { proc->kill(); proc->waitForFinished(3000); }
    Result r = interpret(*proc, timedOut, name);
    remember(key, r);
    proc->deleteLater();
    done(r.error, r.report);
  };
  QObject::connect(proc, &QProcess::finished, ctx, [finish]() { finish(false); });
  QObject::connect(proc, &QProcess::errorOccurred, ctx, [finish, proc](QProcess::ProcessError e) {
    if (e == QProcess::FailedToStart) { proc->setProperty("handled", true); proc->deleteLater(); }
  });
  QObject::connect(timer, &QTimer::timeout, ctx, [finish]() { finish(true); });
  proc->start(helper, helperArgs(docPath, tmp->filePath("mesh.json")));  // meshing can crash too
  timer->start(kTimeoutMs);
}

QString check(const QString& file) {
  if (!isStep(file)) return {};
  QFileInfo fi(file);
  if (!fi.exists()) return {};  // the engine reports a missing file as a normal feature error
  const QString key = cacheKey(fi);
  if (cache().contains(key)) return cache().value(key).error;

  QString helper = helperPath();
  if (helper.isEmpty()) return {};  // can't check: load it as before
  QTemporaryDir tmp;
  if (!tmp.isValid()) return {};
  QString docPath = writeCheckDoc(tmp, fi);
  if (docPath.isEmpty()) return {};

  QProcess proc;
  proc.setProcessChannelMode(QProcess::SeparateChannels);
  QEventLoop loop;
  QTimer timer;
  timer.setSingleShot(true);
  QObject::connect(&proc, &QProcess::finished, &loop, &QEventLoop::quit);
  QObject::connect(&proc, &QProcess::errorOccurred, &loop, [&](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) loop.quit(); });
  QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
  proc.start(helper, helperArgs(docPath, tmp.filePath("mesh.json")));
  if (!proc.waitForStarted(5000)) return {};
  timer.start(kTimeoutMs);
  loop.exec(QEventLoop::ExcludeUserInputEvents);  // keep painting; no clicks meanwhile

  const bool timedOut = proc.state() != QProcess::NotRunning;
  if (timedOut) {
    proc.kill();
    proc.waitForFinished(3000);
  }
  Result r = interpret(proc, timedOut, fi.fileName());
  remember(key, r);
  return r.error;
}

QStringList guardDocument(nlohmann::ordered_json& doc) {
  QStringList out;
  if (!doc.contains("features") || !doc["features"].is_array()) return out;
  for (auto& f : doc["features"]) {
    if (f.value("type", "") != "import" || f.value("suppressed", false)) continue;
    QString err = check(QString::fromStdString(f.value("file", "")));
    if (err.isEmpty()) continue;
    f["suppressed"] = true;
    out << QString("\"%1\" is suppressed. %2").arg(QString::fromStdString(f.value("name", f.value("id", ""))), err);
  }
  return out;
}

}  // namespace stepcheck
