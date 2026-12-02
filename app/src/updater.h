// Updates through Velopack (https://velopack.io).
//
// The installed app lives in %LocalAppData%\CADMarkup (per user, no admin). Velopack's C
// library (velopack.dll, next to the exe) is loaded at runtime, so a dev build without it
// simply has no updates. The app checks GitHub Releases at start and every hour, downloads an
// update in the background (deltas when it can), and shows "Update ready · Restart" in the
// top bar. It never restarts by itself: the user clicks, and if Claude is mid-turn the restart
// waits for it. Releases are built by .github/workflows/release.yml: channel "dev" (every merge
// to main, GitHub pre-releases) and "stable" (promoted by hand).
#pragma once

#include <QObject>
#include <QString>
#include <QTimer>

class Updater : public QObject {
  Q_OBJECT
public:
  enum class State { Off, Idle, Checking, Downloading, Ready, Error };

  // First thing in main(), before QApplication: lets Velopack handle its install / update /
  // uninstall hooks (it may exit the process for those).
  static void startup();

  explicit Updater(QObject* parent = nullptr);
  ~Updater() override;

  bool available() const { return mgr_ != nullptr; }  // installed through Velopack
  State state() const { return state_; }
  int progress() const { return progress_; }         // while downloading, 0..100
  QString currentVersion() const;
  QString readyVersion() const { return readyVersion_; }
  QString lastError() const { return error_; }
  static QString channel();                           // "dev" or "stable"

  void checkNow(bool userAsked = false);
  // Hands the downloaded update to Velopack, which applies it once this process has exited and
  // starts the app again. The caller must quit right after a true return.
  bool applyAndRestart();
  // Go back to the release before this one (a full download). True: quit now, like apply.
  void rollBack();

signals:
  void changed();                       // state / progress
  void message(const QString& text);    // for a user-initiated check or rollback
  void rollbackReady();                 // quit now: the older version is applied on exit

private:
  void setState(State s);
  void finishCheck(int result, void* info, bool userAsked);

public:
  static void log(const QString& line);  // updates.log, for finding update problems later

private:

  void* mgr_ = nullptr;                 // vpkc_update_manager_t*
  void* pending_ = nullptr;             // vpkc_update_info_t* downloaded, waiting for a restart
  void* rollbackMgr_ = nullptr;
  void* rollbackInfo_ = nullptr;
  State state_ = State::Off;
  int progress_ = 0;
  QString readyVersion_, error_;
  QTimer timer_;
  bool busy_ = false;
};
