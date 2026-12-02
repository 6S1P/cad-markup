#include "kicad.h"

#include <QCollator>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>
#include <algorithm>
#include <memory>

namespace kicad {
namespace {

constexpr int kTimeoutMs = 10 * 60 * 1000;  // a big board with many 3D models takes a minute or two

// The step export options this kicad-cli knows (KiCad 8 lacks some of them), asked once.
QStringList stepOptions(const QString& cli) {
  static QHash<QString, QStringList> known;
  if (known.contains(cli)) return known.value(cli);
  QProcess p;
  p.start(cli, {"pcb", "export", "step", "--help"});
  p.waitForFinished(20000);
  const QString help = QString::fromUtf8(p.readAllStandardOutput() + p.readAllStandardError());
  QStringList opts{"--force"};
  for (QString o : {"--subst-models", "--include-tracks", "--include-pads", "--include-silkscreen"})
    if (help.contains(o)) opts << o;
  known.insert(cli, opts);
  return opts;
}

QString cacheDir() {
  QString base = qEnvironmentVariableIsSet("CAD_MARKUP_PROFILE") ? qEnvironmentVariable("CAD_MARKUP_PROFILE") + "/cache"
                                                                : QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
  return base + "/kicad";
}

QString hash8(const QString& s) {
  return QString::fromLatin1(QCryptographicHash::hash(s.toUtf8(), QCryptographicHash::Sha1).toHex().left(8));
}

// <board>-<path hash>-: every cached version of one board starts with this.
QString cachePrefix(const QFileInfo& fi) {
  return fi.completeBaseName() + "-" + hash8(QDir::fromNativeSeparators(fi.absoluteFilePath()).toLower()) + "-";
}

// Versions of KiCad installed in `dir` (e.g. 10.0, 9.0), newest first.
QStringList versionDirs(const QString& dir) {
  QStringList v = QDir(dir).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
  QCollator c;
  c.setNumericMode(true);
  std::sort(v.begin(), v.end(), [&](const QString& a, const QString& b) { return c.compare(a, b) > 0; });
  return v;
}

struct Running {
  std::vector<std::function<void(Export)>> waiting;
};
QHash<QString, std::shared_ptr<Running>>& running() {
  static QHash<QString, std::shared_ptr<Running>> r;
  return r;
}

}  // namespace

bool isBoard(const QString& path) { return path.endsWith(".kicad_pcb", Qt::CaseInsensitive); }

QString findCli(QStringList* tried) {
  auto ok = [](const QString& p) { return !p.isEmpty() && QFileInfo(p).isFile(); };
  QString env = qEnvironmentVariable("KICAD_CLI");
  if (tried) *tried << "KICAD_CLI" << "PATH";
  if (ok(env)) return QDir::fromNativeSeparators(env);
  QString onPath = QStandardPaths::findExecutable("kicad-cli");
  if (ok(onPath)) return onPath;
#ifdef _WIN32
  // Installed for all users (Program Files) or only for this user (AppData\Local\Programs).
  QStringList roots;
  for (const char* var : {"ProgramW6432", "ProgramFiles", "ProgramFiles(x86)"})
    if (qEnvironmentVariableIsSet(var)) roots << qEnvironmentVariable(var) + "/KiCad";
  if (qEnvironmentVariableIsSet("LOCALAPPDATA")) roots << qEnvironmentVariable("LOCALAPPDATA") + "/Programs/KiCad";
  roots.removeDuplicates();
  for (const QString& root : roots) {
    if (tried) *tried << QDir::toNativeSeparators(root + "\\<version>\\bin");
    for (const QString& v : versionDirs(root))
      if (QString p = root + "/" + v + "/bin/kicad-cli.exe"; ok(p)) return p;
    if (QString p = root + "/bin/kicad-cli.exe"; ok(p)) return p;  // an install without a version folder
  }
#elif defined(__APPLE__)
  if (tried) *tried << "/Applications/KiCad";
  if (QString p = "/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli"; ok(p)) return p;
#else
  for (QString p : {"/usr/bin/kicad-cli", "/usr/local/bin/kicad-cli"}) {
    if (tried) *tried << p;
    if (ok(p)) return p;
  }
#endif
  return {};
}

QString notFoundMessage() {
  QStringList tried;
  findCli(&tried);
  return "KiCad isn't installed (or kicad-cli can't be found), so the board can't be turned into 3D. "
         "Install KiCad 8 or newer from kicad.org, or set the KICAD_CLI environment variable to the full path of "
         "kicad-cli. Looked in: " + tried.join(", ") + ".";
}

QString cachedStep(const QString& board) {
  QFileInfo fi(board);
  const QString state = QString::number(fi.size()) + "|" + QString::number(fi.lastModified().toMSecsSinceEpoch());
  return cacheDir() + "/" + cachePrefix(fi) + hash8(state) + ".step";
}

void exportStep(const QString& board, QObject* ctx, std::function<void(Export)> done) {
  auto later = [ctx, done](Export e) { QTimer::singleShot(0, ctx, [done, e]() { done(e); }); };
  QFileInfo fi(board);
  if (!fi.isFile()) return later({{}, "There is no board file " + QDir::toNativeSeparators(board) + "."});
  const QString step = cachedStep(board);
  if (QFileInfo(step).size() > 0) return later({step, {}, true});
  const QString cli = findCli();
  if (cli.isEmpty()) return later({{}, notFoundMessage()});

  // One kicad-cli run per board at a time; later callers wait for it.
  QPointer<QObject> guard(ctx);
  auto deliver = [guard, done](Export e) {
    if (guard) done(e);
  };
  if (auto r = running().value(step)) {
    r->waiting.push_back(deliver);
    return;
  }
  auto r = std::make_shared<Running>();
  r->waiting.push_back(deliver);
  running().insert(step, r);

  QDir().mkpath(cacheDir());
  const QString tmp = step + ".part";
  QFile::remove(tmp);
  auto* proc = new QProcess();  // not parented: an export goes on if the asking window goes away
  auto* timer = new QTimer(proc);
  timer->setSingleShot(true);
  proc->setProcessChannelMode(QProcess::MergedChannels);
  auto finish = [proc, timer, step, tmp, name = fi.fileName(), prefix = cachePrefix(fi)](bool timedOut, bool failedToStart) {
    if (proc->property("handled").toBool()) return;
    proc->setProperty("handled", true);
    timer->stop();
    if (timedOut) { proc->kill(); proc->waitForFinished(3000); }
    Export e;
    const QString log = QString::fromUtf8(proc->readAll()).trimmed();
    if (failedToStart) e.error = "kicad-cli could not be started (" + proc->errorString() + ").";
    else if (timedOut) e.error = QString("KiCad took more than %1 minutes to export %2.").arg(kTimeoutMs / 60000).arg(name);
    else if (proc->exitStatus() != QProcess::NormalExit || proc->exitCode() != 0 || QFileInfo(tmp).size() == 0)
      e.error = "KiCad could not export " + name + " to STEP" + (log.isEmpty() ? QString(".") : ":\n" + log.right(1200));
    if (e.error.isEmpty()) {
      // Older exports of the same board are not needed any more.
      QDir dir(QFileInfo(step).absolutePath());
      for (const QString& old : dir.entryList({prefix + "*.step"}, QDir::Files)) dir.remove(old);
      if (QFile::rename(tmp, step)) e.step = step;
      else e.error = "Could not write " + QDir::toNativeSeparators(step) + ".";
    }
    QFile::remove(tmp);
    auto r = running().take(step);
    proc->deleteLater();
    if (r) for (auto& w : r->waiting) w(e);
  };
  QObject::connect(proc, &QProcess::finished, proc, [finish]() { finish(false, false); });
  QObject::connect(proc, &QProcess::errorOccurred, proc, [finish](QProcess::ProcessError err) {
    if (err == QProcess::FailedToStart) finish(false, true);
  });
  QObject::connect(timer, &QTimer::timeout, proc, [finish]() { finish(true, false); });
  QStringList args{"pcb", "export", "step"};
  args << stepOptions(cli) << "-o" << QDir::toNativeSeparators(tmp) << QDir::toNativeSeparators(fi.absoluteFilePath());
  proc->start(cli, args);
  timer->start(kTimeoutMs);
}

}  // namespace kicad
