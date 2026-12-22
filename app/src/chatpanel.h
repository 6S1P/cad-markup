// The chat sidebar sends messages to a native Codex or Claude Code session, which
// changes the model through the app's CAD tools. Each AI turn's edits show as a change
// card whose lines can be clicked (select) or undone one by one.
//
// The composer at the bottom lists the user's marks on the model (numbered like the
// badges in the view), each with its own note field; Send sends the message, the marks
// and a screenshot of the view with the marks on it.
#pragma once

#include <QComboBox>
#include "providerchats.h"
#include <QHash>
#include <nlohmann/json.hpp>
#include <vector>
#include <QFrame>
#include <QLabel>
#include <QMap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "claudeprocess.h"
#include "markup.h"

class MainWindow;
class Relay;
class Markup;
class BusyBar;

class ChatPanel : public QWidget {
  Q_OBJECT
public:
  ChatPanel(MainWindow* win, Relay* relay, Markup* markup);
  void selectionChanged();
  void setDark(bool dark);
  void showConnectHelp();
  void shutdown();
  void focusInput();
  void focusMarkNote(int uid);
  void sendText(const QString& text);  // as if typed and sent (screenshot runs)
  bool anyBusy() const;                // some chat's Claude is mid-turn

signals:
  void busyChanged();

public:
  QString statusText() const;          // the line under the header (checks)
  void rememberEditor(const QString& sid, const QString& desktopId = {});

protected:
  bool eventFilter(QObject* o, QEvent* e) override;

private:
  struct Page {
    QScrollArea* scroll = nullptr;
    QVBoxLayout* list = nullptr;
    QWidget* empty = nullptr;         // shown until the first message
    QLabel* live = nullptr;           // reply streaming in
    QString liveText;
    QMap<QString, QWidget*> cards;    // AI turn group -> change card
  };
  struct Sent {
    QString text;
    QList<QImage> images;
    std::map<std::string, std::string> sheets;
  };
  struct FollowUp {
    Sent message;
    QPushButton* cancel;
    bool steer;
    QString request;
  };
  QMap<QString,QList<FollowUp>> followUps_;
  void cancelFollowUps(const QString& sid);
  void sendNext(ClaudeProcess* p);
  bool wantsSteer() const;
  void steerPending(ClaudeProcess* p);
  bool canSubmit() const;
  Page& page(const QString& sessionId);
  QWidget* makeEmptyState();
  void addRow(const QString& sid, QWidget* w, Qt::Alignment align = {});
  QLabel* bubble(const QString& sessionId, const QString& text, bool mine, const QImage& shot = {}, const QStringList& marks = {},
                 const QVector<Mark>& sentMarks = {});
  void addStep(const QString& sessionId, const QString& text, bool error = false);
  void addNote(const QString& sessionId, const QString& text);
  void updateCard(const QString& sessionId, const QString& group);
  void scrollDown(const QString& sessionId);
  void send(bool queueOnly = false);
  void deliver(const QString& sid, const Sent& msg);
  ClaudeProcess* newAppSession(const QString& name = {}, const QString& model = QString("default"), const QString& cwd = {});
  void warm(ClaudeProcess* p);         // start Claude Code for a chat that was opened
  QString defaultModel() const;
  void setupChatOptions(QVBoxLayout* layout);
  void updateChatOptions();
  void chooseChat();
  void openProviderChat(const ProviderChats::Chat& chat);
  void loadMessages(ClaudeProcess* p, bool refresh = false);
  void restoreEditor();
  QString editor_;
  QString editorKey() const;
  void showMessages(const QString& sid, const ProviderChats::Chat& chat);
  QString defaultEffort(const QString& model) const;
  QString defaultCodex() const;
  QList<ProviderChats::Model> catalog_;
  QSet<QString> historyRequested_;
  QSet<QString> loading_;
  QHash<QString,QString> lastItem_;
  QHash<QString,QString> lastReply_;  // per native thread, for explicit refresh without losing edit cards
  QComboBox *providers_, *efforts_;
  QToolButton* browseBtn_;
  void showMoreMenu();
  // "Editing #4 "Upright wall"" for a tool call, from its input.
  QString describeTool(const QString& name, const QJsonObject& input) const;
  void updateProgress();
  ClaudeProcess* app(const QString& id) const;
  void wire(ClaudeProcess* p);
  void refreshSessions();
  void saveAppSessions();
  QString current() const;
  QString systemPrompt() const;
  void rebuildMarks();
  void updateComposer();
  // Sketchbook sheets that changed since they were last sent (they go with the next message).
  std::vector<nlohmann::ordered_json> pendingSheets() const;
  void fitInput();
  // Sign-in.
  bool isAuthError(const QString& text) const;
  void needSignIn(const QString& sid);
  void refreshSignInCards();
  // Allow / Deny card for a tool that needs the user's OK.
  void addPermissionCard(ClaudeProcess* p, const QString& requestId, const QString& tool, const QJsonObject& input);
  void closePermissionCard(const QString& requestId, const QString& outcome);
  QString toolDetail(const QString& tool, const QJsonObject& input) const;

  MainWindow* win_;
  Relay* relay_;
  Markup* markup_;
  QComboBox *sessions_, *models_;
  QToolButton* newBtn_;
  QToolButton* moreBtn_ = nullptr;
  QLabel* status_;
  BusyBar* busyBar_ = nullptr;          // moving bar under the header while Claude works
  QTimer* progressTimer_ = nullptr;     // ticks while Claude works, for the elapsed time
  QMap<QString, QString> activity_;     // session -> what it is doing now
  QMap<QString, qint64> turnStart_;     // session -> when the current turn started (ms since epoch)
  // Per-turn timing (docs/AGENT_SPEED.md): ms after the turn started, -1 = not yet.
  struct TurnTiming { qint64 firstText = -1, firstTool = -1, firstEdit = -1; int tools = 0; QString thought; };
  QMap<QString, TurnTiming> timing_;    // session -> the current turn
  QMap<QString, QString> lastTurn_;     // session -> "last turn 42 s, first edit 12 s, 7 tools"
  void markTiming(const QString& sessionId, qint64 TurnTiming::*field);
  void finishTiming(ClaudeProcess* p);
  QLabel* statusDot_;
  QStackedWidget* pages_;
  QMap<QString, Page> pageMap_;
  QFrame* composer_;
  QWidget* marksBox_;
  QVBoxLayout* marksLay_;
  QMap<int, QWidget*> markRows_;
  QHash<QObject*, QVector<Mark>> recall_;  // sent bubble -> the marks it carried
  QLabel* selection_;
  QPlainTextEdit* input_;
  QLabel* hint_;
  QToolButton* sendBtn_;
  QToolButton* stopBtn_;
  QList<ClaudeProcess*> apps_;
  QSet<ClaudeProcess*> wired_;
  std::map<std::string, std::string> sentSheets_;  // sheet id -> what was sent
  QMap<QString, Sent> lastSent_;     // per session: what was sent last (resent after a sign-in)
  QMap<QString, Sent> retry_;        // sessions waiting for a sign-in
  ClaudeSignIn* signIn_;
  QString signInError_;
  QList<QPointer<QFrame>> signInCards_;
  QMap<QString, QPointer<QFrame>> permCards_;  // request id -> its card, while open
  bool dark_ = false;
};
