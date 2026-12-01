// The Claude chat sidebar. The app is a relay: messages go to a Claude session (one the
// app starts with your Claude login, or one you connected from Claude), and that session
// changes the model through the app's CAD tools. Each AI turn's edits show as a change
// card whose lines can be clicked (select) or undone one by one.
#pragma once

#include <QComboBox>
#include <QLabel>
#include <QMap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QStackedWidget>
#include <QVBoxLayout>

#include "claudeprocess.h"

class MainWindow;
class Relay;

class ChatPanel : public QWidget {
  Q_OBJECT
public:
  ChatPanel(MainWindow* win, Relay* relay);
  void selectionChanged();
  void setDark(bool dark);
  void showConnectHelp();
  void shutdown();

protected:
  bool eventFilter(QObject* o, QEvent* e) override;

private:
  struct Page {
    QScrollArea* scroll = nullptr;
    QVBoxLayout* list = nullptr;
    QLabel* live = nullptr;           // reply streaming in
    QString liveText;
    QMap<QString, QWidget*> cards;    // AI turn group -> change card
  };
  Page& page(const QString& sessionId);
  QLabel* bubble(const QString& sessionId, const QString& text, bool mine);
  void addStep(const QString& sessionId, const QString& text, bool error = false);
  void addNote(const QString& sessionId, const QString& text);
  void updateCard(const QString& sessionId, const QString& group);
  void scrollDown(const QString& sessionId);
  void send();
  ClaudeProcess* newAppSession(const QString& name = {});
  ClaudeProcess* app(const QString& id) const;
  void refreshSessions();
  void saveAppSessions();
  QString current() const;
  QString systemPrompt() const;
  QString contextFor(const QString& text) const;

  MainWindow* win_;
  Relay* relay_;
  QComboBox* sessions_;
  QPushButton* newBtn_;
  QLabel* status_;
  QStackedWidget* pages_;
  QMap<QString, Page> pageMap_;
  QLabel* selection_;
  QPlainTextEdit* input_;
  QPushButton* sendBtn_;
  QPushButton* stopBtn_;
  QList<ClaudeProcess*> apps_;
  QSet<ClaudeProcess*> wired_;
  bool dark_ = false;
};
