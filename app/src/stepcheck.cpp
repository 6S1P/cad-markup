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

}  // namespace

QString check(const QString& file) {
  if (!isStep(file)) return {};
  QFileInfo fi(file);
  if (!fi.exists()) return {};  // the engine reports a missing file as a normal feature error
  static QHash<QString, QString> cache;
  const QString key = fi.absoluteFilePath() + "|" + QString::number(fi.size()) + "|" + QString::number(fi.lastModified().toMSecsSinceEpoch());
  if (cache.contains(key)) return cache.value(key);

  QString helper = helperPath();
  if (helper.isEmpty()) return {};  // can't check: load it as before
  QTemporaryDir tmp;
  if (!tmp.isValid()) return {};
  nlohmann::ordered_json doc = {{"version", 1}, {"units", "mm"}, {"parameters", nlohmann::ordered_json::object()},
                                {"features", {{{"id", "check"}, {"type", "import"}, {"name", "check"},
                                               {"file", QDir::fromNativeSeparators(fi.absoluteFilePath()).toStdString()}}}}};
  QString docPath = tmp.filePath("check.cad.json");
  {
    QFile f(docPath);
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write(QByteArray::fromStdString(doc.dump()));
  }

  QProcess proc;
  proc.setProcessChannelMode(QProcess::MergedChannels);
  QEventLoop loop;
  QTimer timer;
  timer.setSingleShot(true);
  QObject::connect(&proc, &QProcess::finished, &loop, &QEventLoop::quit);
  QObject::connect(&proc, &QProcess::errorOccurred, &loop, [&](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) loop.quit(); });
  QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
  proc.start(helper, {docPath, "--mesh", tmp.filePath("mesh.json")});
  if (!proc.waitForStarted(5000)) return {};
  timer.start(kTimeoutMs);
  loop.exec(QEventLoop::ExcludeUserInputEvents);  // keep painting; no clicks meanwhile

  QString name = fi.fileName();
  QString result;
  if (proc.state() != QProcess::NotRunning) {
    proc.kill();
    proc.waitForFinished(3000);
    result = QString("%1 was not imported: loading it took more than %2 minutes, so it would freeze the app. "
                     "Import smaller files (e.g. one STEP per part) instead.").arg(name).arg(kTimeoutMs / 60000);
  } else if (proc.exitStatus() == QProcess::CrashExit || proc.exitCode() > 2 || proc.exitCode() < 0) {
    // 0 = fine, 1 = a feature failed, 2 = unusable file: the engine reports those normally.
    result = QString("%1 was not imported: it crashes the CAD kernel (OpenCascade) while loading, which would close "
                     "the app. Import smaller files instead (e.g. one STEP per part), or re-export it.").arg(name);
  }
  cache.insert(key, result);
  return result;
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
