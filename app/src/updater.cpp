#include "updater.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QRegularExpression>
#include <QSettings>
#include <QtConcurrent>
#include <cstdint>

#ifdef _WIN32
#include <windows.h>
#endif

#ifndef CADMARKUP_CHANNEL
#define CADMARKUP_CHANNEL "dev"
#endif

namespace {

const char* kRepo = "https://github.com/6S1P/cad-markup";
constexpr int kCheckEveryMs = 60 * 60 * 1000;

// The parts of Velopack's C API (Velopack.h, velopack_libc 1.2.161) the app uses. The DLL is
// loaded at runtime: it is built with MSVC, and a plain C interface works from MinGW too.
struct VAsset {
  char* PackageId;
  char* Version;
  char* Type;
  char* FileName;
  char* SHA1;
  char* SHA256;
  uint64_t Size;
  char* NotesMarkdown;
  char* NotesHtml;
};
struct VInfo {
  VAsset* TargetFullRelease;
  VAsset* BaseRelease;
  VAsset** DeltasToTarget;
  size_t DeltasToTargetCount;
  bool IsDowngrade;
};
struct VOptions {
  bool AllowVersionDowngrade;
  char* ExplicitChannel;
  int32_t MaximumDeltasBeforeFallback;
};
enum : int8_t { UPDATE_ERROR = -1, UPDATE_AVAILABLE = 0, NO_UPDATE_AVAILABLE = 1, REMOTE_IS_EMPTY = 2 };

struct Api {
  bool ok = false;
  void (*app_run)(void*) = nullptr;
  void* (*new_source_github)(const char*, const char*, bool) = nullptr;
  void* (*new_source_http_url)(const char*) = nullptr;
  bool (*new_update_manager)(const char*, VOptions*, void*, void**) = nullptr;
  bool (*new_update_manager_with_source)(void*, VOptions*, void*, void**) = nullptr;
  size_t (*get_current_version)(void*, char*, size_t) = nullptr;
  int8_t (*check_for_updates)(void*, VInfo**) = nullptr;
  bool (*download_updates)(void*, VInfo*, void (*)(void*, size_t), void*) = nullptr;
  bool (*wait_exit_then_apply_updates)(void*, VAsset*, bool, bool, char**, size_t) = nullptr;
  void (*free_update_manager)(void*) = nullptr;
  void (*free_update_info)(VInfo*) = nullptr;
  size_t (*get_last_error)(char*, size_t) = nullptr;
};

Api& api() {
  static Api a = [] {
    Api r;
#ifdef _WIN32
    // velopack.dll next to the exe (the release packs it there). Not found: a dev build, no updates.
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe, n);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    HMODULE h = LoadLibraryW((dir + L"velopack.dll").c_str());
    if (!h) return r;
    auto get = [h](auto& fn, const char* name) { fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(h, name)); return fn != nullptr; };
    r.ok = get(r.app_run, "vpkc_app_run") && get(r.new_source_github, "vpkc_new_source_github") &&
           get(r.new_source_http_url, "vpkc_new_source_http_url") && get(r.new_update_manager, "vpkc_new_update_manager") &&
           get(r.new_update_manager_with_source, "vpkc_new_update_manager_with_source") &&
           get(r.get_current_version, "vpkc_get_current_version") && get(r.check_for_updates, "vpkc_check_for_updates") &&
           get(r.download_updates, "vpkc_download_updates") && get(r.wait_exit_then_apply_updates, "vpkc_wait_exit_then_apply_updates") &&
           get(r.free_update_manager, "vpkc_free_update_manager") && get(r.free_update_info, "vpkc_free_update_info") &&
           get(r.get_last_error, "vpkc_get_last_error");
#endif
    return r;
  }();
  return a;
}

QString vpkError() {
  if (!api().ok) return "the updater library is missing";
  char buf[1024] = {};
  api().get_last_error(buf, sizeof buf);
  return QString::fromUtf8(buf).trimmed();
}

QString str(const char* s) { return s ? QString::fromUtf8(s) : QString(); }

// Semver order for "1.2.3" and "1.2.3-dev.4" (numeric pre-release parts compare as numbers).
int compareVersions(QString a, QString b) {
  a.remove(QRegularExpression("^v")); b.remove(QRegularExpression("^v"));
  a = a.section('+', 0, 0); b = b.section('+', 0, 0);
  QStringList ca = a.section('-', 0, 0).split('.'), cb = b.section('-', 0, 0).split('.');
  for (int i = 0; i < 3; ++i) {
    int x = ca.value(i).toInt(), y = cb.value(i).toInt();
    if (x != y) return x < y ? -1 : 1;
  }
  QString pa = a.section('-', 1), pb = b.section('-', 1);
  if (pa.isEmpty() || pb.isEmpty()) return pa.isEmpty() == pb.isEmpty() ? 0 : (pa.isEmpty() ? 1 : -1);
  QStringList xa = pa.split('.'), xb = pb.split('.');
  for (int i = 0; i < std::max(xa.size(), xb.size()); ++i) {
    if (i >= xa.size()) return -1;
    if (i >= xb.size()) return 1;
    bool na, nb;
    int x = xa[i].toInt(&na), y = xb[i].toInt(&nb);
    if (na && nb && x != y) return x < y ? -1 : 1;
    if (!(na && nb) && xa[i] != xb[i]) return xa[i] < xb[i] ? -1 : 1;
  }
  return 0;
}

}  // namespace

void Updater::startup() {
  if (api().ok) api().app_run(nullptr);  // handles --veloapp-install / -updated / -uninstall and exits for those
}

QString Updater::channel() { return CADMARKUP_CHANNEL; }

Updater::Updater(QObject* parent) : QObject(parent) {
  if (!api().ok) return;
  // CAD_MARKUP_UPDATE_URL: a local folder or URL with a release feed, for testing updates.
  QString test = qEnvironmentVariable("CAD_MARKUP_UPDATE_URL");
  bool made = !test.isEmpty() ? api().new_update_manager(test.toUtf8().constData(), nullptr, nullptr, &mgr_)
                              : api().new_update_manager_with_source(api().new_source_github(kRepo, nullptr, channel() == "dev"), nullptr, nullptr, &mgr_);
  if (!made) { mgr_ = nullptr; log("updates off (not installed): " + vpkError()); return; }  // e.g. run from a build folder
  log(QString("started %1 (%2 channel), source %3").arg(currentVersion(), channel(), test.isEmpty() ? QString(kRepo) : test));
  state_ = State::Idle;
  timer_.setInterval(kCheckEveryMs);
  connect(&timer_, &QTimer::timeout, this, [this]() { checkNow(false); });
  timer_.start();
  QTimer::singleShot(8000, this, [this]() { checkNow(false); });
}

Updater::~Updater() {
  timer_.stop();
  // A check or download still running on the worker thread keeps using the manager: leave it.
  if (busy_) return;
  if (pending_) api().free_update_info(static_cast<VInfo*>(pending_));
  if (mgr_) api().free_update_manager(mgr_);
}

QString Updater::currentVersion() const {
  if (!mgr_) return QCoreApplication::applicationVersion();
  char buf[128] = {};
  api().get_current_version(mgr_, buf, sizeof buf);
  return QString::fromUtf8(buf);
}

void Updater::setState(State s) {
  static const char* names[] = {"off", "idle", "checking", "downloading", "ready", "error"};
  log(QString("state %1%2%3").arg(names[int(s)], s == State::Ready ? " " + readyVersion_ : QString(),
                                  s == State::Error ? ": " + error_ : QString()));
  state_ = s;
  emit changed();
}

// updates.log next to the settings (the test profile's folder in a test instance).
void Updater::log(const QString& line) {
  QString dir = qEnvironmentVariableIsSet("CAD_MARKUP_PROFILE") ? qEnvironmentVariable("CAD_MARKUP_PROFILE")
                                                                 : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  QDir().mkpath(dir);
  QFile f(dir + "/updates.log");
  if (f.size() > 512 * 1024) f.remove();  // keep it small
  if (f.open(QIODevice::Append | QIODevice::Text))
    f.write((QDateTime::currentDateTime().toString(Qt::ISODate) + "  " + line + "\n").toUtf8());
}

void Updater::checkNow(bool userAsked) {
  if (!mgr_) {
    if (userAsked) emit message("Updates work in the installed app. This copy runs from a build folder.");
    return;
  }
  if (busy_ || state_ == State::Ready) {
    if (userAsked && state_ == State::Ready) emit message(QString("Version %1 is downloaded: click Restart in the top bar.").arg(readyVersion_));
    return;
  }
  busy_ = true;
  setState(State::Checking);
  void* mgr = mgr_;
  QPointer<Updater> self(this);
  // Check, and if there is something new, download it, all on a worker thread.
  (void)QtConcurrent::run([mgr, self, userAsked]() {
    VInfo* info = nullptr;
    int8_t r = api().check_for_updates(mgr, &info);
    QString skip = QSettings().value("skipVersion").toString();
    if (r == UPDATE_AVAILABLE && info && info->TargetFullRelease && str(info->TargetFullRelease->Version) == skip) {
      api().free_update_info(info);  // the version the user went back from: wait for a newer one
      info = nullptr;
      r = NO_UPDATE_AVAILABLE;
    }
    if (r == UPDATE_AVAILABLE && info) {
      QMetaObject::invokeMethod(qApp, [self]() { if (self) { self->progress_ = 0; self->setState(State::Downloading); } });
      auto progress = [](void* ud, size_t p) {
        auto* s = static_cast<QPointer<Updater>*>(ud);
        QPointer<Updater> u = *s;
        QMetaObject::invokeMethod(qApp, [u, p]() { if (u) { u->progress_ = int(p); emit u->changed(); } });
      };
      QPointer<Updater> ud = self;
      if (!api().download_updates(mgr, info, progress, &ud)) r = UPDATE_ERROR;
    }
    QString err = r == UPDATE_ERROR ? vpkError() : QString();
    QMetaObject::invokeMethod(qApp, [self, r, info, err, userAsked]() {
      if (!self) return;
      self->error_ = err;
      self->finishCheck(r, info, userAsked);
    });
  });
}

void Updater::finishCheck(int r, void* infoPtr, bool userAsked) {
  busy_ = false;
  auto* info = static_cast<VInfo*>(infoPtr);
  if (r == UPDATE_AVAILABLE && info) {
    if (pending_) api().free_update_info(static_cast<VInfo*>(pending_));
    pending_ = info;
    readyVersion_ = str(info->TargetFullRelease->Version);
    // Kept for the "What's new" note after the restart.
    QSettings().setValue("update/notes", str(info->TargetFullRelease->NotesMarkdown));
    QSettings().setValue("update/version", readyVersion_);
    setState(State::Ready);
    if (userAsked) emit message(QString("Version %1 is downloaded: click Restart in the top bar.").arg(readyVersion_));
    return;
  }
  if (info) api().free_update_info(info);
  setState(r == UPDATE_ERROR ? State::Error : State::Idle);
  if (userAsked) emit message(r == UPDATE_ERROR ? "Could not check for updates: " + error_
                                                : QString("CAD Markup %1 is up to date (%2 channel).").arg(currentVersion(), channel()));
}

bool Updater::applyAndRestart() {
  if (!pending_) return false;
  auto* info = static_cast<VInfo*>(pending_);
  if (!api().wait_exit_then_apply_updates(mgr_, info->TargetFullRelease, true, true, nullptr, 0)) {
    error_ = vpkError();
    emit message("Could not start the update: " + error_);
    return false;
  }
  return true;
}

void Updater::rollBack() {
  if (!mgr_) { emit message("Going back to an older version works in the installed app only."); return; }
  if (busy_) { emit message("An update check is running. Try again in a moment."); return; }
  // The newest release on this channel that is older than this one.
  auto* net = new QNetworkAccessManager(this);
  QNetworkRequest req(QUrl("https://api.github.com/repos/6S1P/cad-markup/releases?per_page=60"));
  req.setRawHeader("Accept", "application/vnd.github+json");
  QNetworkReply* reply = net->get(req);
  connect(reply, &QNetworkReply::finished, this, [this, reply, net]() {
    reply->deleteLater();
    net->deleteLater();
    if (reply->error() != QNetworkReply::NoError) { emit message("Could not list the releases: " + reply->errorString()); return; }
    const QString cur = currentVersion();
    QString best, bestTag;
    for (const QJsonValue& v : QJsonDocument::fromJson(reply->readAll()).array()) {
      QJsonObject o = v.toObject();
      if (o["draft"].toBool() || o["prerelease"].toBool() != (channel() == "dev")) continue;
      QString tag = o["tag_name"].toString(), ver = tag;
      ver.remove(QRegularExpression("^v"));
      if (compareVersions(ver, cur) < 0 && (best.isEmpty() || compareVersions(ver, best) > 0)) { best = ver; bestTag = tag; }
    }
    if (best.isEmpty()) { emit message("There is no older version on the " + channel() + " channel."); return; }
    busy_ = true;
    setState(State::Downloading);
    progress_ = 0;
    QString url = QString("%1/releases/download/%2").arg(kRepo, bestTag);
    QPointer<Updater> self(this);
    QString chan = channel();
    (void)QtConcurrent::run([self, url, chan, cur, best]() {
      QByteArray c = chan.toUtf8();
      VOptions opt{true, c.data(), -1};  // allow the downgrade; a full package
      void* mgr = nullptr;
      VInfo* info = nullptr;
      QString err;
      bool ok = api().new_update_manager(url.toUtf8().constData(), &opt, nullptr, &mgr) &&
                api().check_for_updates(mgr, &info) == UPDATE_AVAILABLE && info && api().download_updates(mgr, info, nullptr, nullptr);
      if (!ok) err = vpkError();
      QMetaObject::invokeMethod(qApp, [self, ok, err, mgr, info, cur, best]() {
        if (!self) return;
        self->busy_ = false;
        if (!ok) { self->setState(State::Error); emit self->message("Could not download version " + best + ": " + err); return; }
        QSettings().setValue("skipVersion", cur);  // don't update straight back to the version that had the problem
        QSettings().setValue("update/notes", QString("You went back to %1. Updates to %2 are skipped; the next newer version installs as usual.").arg(best, cur));
        QSettings().setValue("update/version", best);
        if (!api().wait_exit_then_apply_updates(mgr, info->TargetFullRelease, true, true, nullptr, 0)) {
          self->setState(State::Error);
          emit self->message("Could not start the update: " + vpkError());
          return;
        }
        self->rollbackMgr_ = mgr;
        self->rollbackInfo_ = info;
        emit self->rollbackReady();
      });
    });
  });
}
