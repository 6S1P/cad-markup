// A Claude Code session started by the app.
//
// Runs `claude -p` with stream-json in and out, using the user's own Claude login (no API
// key). It has everything a terminal session has (shell, files, git, web, the user's MCP
// servers and CLAUDE.md) plus the app's CAD tools (the relay's MCP endpoint). Tools that
// need permission ask in the chat (Allow / Deny cards) unless auto-approve is on, and
// whatever the user already allows in their Claude Code settings runs without asking.
// It is an ordinary saved Claude Code
// session, so `claude --resume <id>` opens the same conversation in a terminal.
#pragma once

#include <QJsonObject>
#include <QFuture>
#include <QMap>
#include <QSet>
#include <QObject>
#include <QImage>
#include <QProcess>
#include <QProcessEnvironment>

class CodexTurn;
class ClaudeProcess : public QObject {
  Q_OBJECT
public:
  ClaudeProcess(QString id, QString name, QString cwd, bool started, QObject* parent = nullptr);
  ~ClaudeProcess() override;

  QString id() const { return id_; }
  QString name() const { return name_; }
  QString cwd() const { return cwd_; }
  bool started() const { return started_; }
  bool running() const { return proc_ && proc_->state() != QProcess::NotRunning; }
  bool busy() const { return busy_; }
  QString resumeCommand() const;
  // The model for this chat: "auto", "" (Claude Code's default), "opus", "sonnet", "haiku".
  // Changing it restarts the process on the next message (the conversation resumes).
  // "auto" picks per message (see send): a fast model at low effort for edits, the default
  // model at high effort to plan new parts, switched in place without a restart.
  QString model() const { return model_; }
  void setModel(const QString& model);
  void setOptions(const QString& providerModel, const QString& codexModel, const QString& effort);
  QString codexModel() const { return codexModel_; }
  QString effort() const { return effort_; }
  QString codexId() const { return codexId_; }
  QString codexItem() const { return codexItem_; }
  QString nativeId() const { return model_ == "gpt" ? codexId_ : started_ ? id_ : QString(); }
  void restoreCodexId(const QString& id);
  QStringList codexArguments() const;
  QStringList claudeArguments() const;
  static QString modelLabel(const QString& model);
  // What this chat runs on now: the model label, or for "auto" the job it was routed to.
  QString activeLabel() const;
  QString activeJob() const { return job_; }  // "auto" only: "edit", "plan" or "" (nothing sent yet)
  // Is this message a planning job (a new part, a sketchbook, "design ...") rather than an edit?
  static bool isPlanning(const QString& text, bool emptyModel);
  // Starts Claude Code now (a chat was opened), so the first message doesn't wait for it.
  bool warm() { return model_ == "gpt" || start(); }
  QString withHistory(const QString& message);
  void remember(const QString& reply);

  // mcpUrl/token: the relay; systemPrompt: appended to Claude Code's own.
  void configure(const QString& mcpUrl, const QString& token, const QString& systemPrompt);
  // text plus optional images (PNG screenshots of the markup). plan: route an "auto" chat to
  // the planning model for this message (ignored for a chat with a fixed model).
  void send(const QString& text, const QList<QImage>& images = {}, bool plan = false);
  bool desktopOwned() const { return shared_.isRunning(); }
  bool steer(const QString& key, const QString& prompt, const QList<QImage>& images);
  void interrupt();
  void close();

  // Permission: auto-approve answers every request with allow (no cards). always: also
  // allow this tool without asking for the rest of the chat.
  bool autoApprove() const { return autoApprove_; }
  void setAutoApprove(bool on) { autoApprove_ = on; }
  void answerPermission(const QString& requestId, bool allow, bool always = false);

  static QString findClaude();
  // The environment for Claude Code, minus any host session's private wiring.
  static QProcessEnvironment cleanEnvironment();

signals:
  void delta(const QString& text);
  void thinking(const QString& text);       // streamed thinking, when the model shows it
  void toolStarting(const QString& name);   // Claude started writing a tool call (its input isn't complete yet)
  void text(const QString& text);
  void tool(const QString& summary);
  void toolUse(const QString& name, const QJsonObject& input);  // the same, with the tool's input
  void toolError(const QString& text);
  void busyChanged(bool busy);
  void error(const QString& message);
  void startedChanged();
  void sharedProgress(const QString& status);
  void steerReady();
  void steerResult(const QString& key, bool accepted);
  // Claude wants to use a tool that needs the user's OK; answer with answerPermission().
  void permissionRequest(const QString& requestId, const QString& tool, const QJsonObject& input);
  void permissionsDropped();  // the turn ended: open requests are moot

private:
  bool start();
  void write(const QJsonObject& o);
  void onLine(const QByteArray& line);
  void setBusy(bool b);

  void route(bool plan);

  void sendGpt(const QString& prompt, const QList<QImage>& images);
  void sendShared(const QString& prompt, const QList<QImage>& images);
  QFuture<void> shared_;
  QString codexItem_;
  CodexTurn* gpt_ = nullptr;
  QString pendingCodex_, pendingClaude_;
  QString codexModel_, effort_, codexId_;
  int creating_ = 0;
  QString id_, name_, cwd_, model_;
  QString job_;  // "auto": the job the running process is set up for
  bool started_;
  QString mcpUrl_, token_, systemPrompt_;
  QProcess* proc_ = nullptr;
  QByteArray buf_;
  QString stderr_;
  bool busy_ = false, closing_ = false;
  bool autoApprove_ = false;
  QSet<QString> alwaysAllow_;                 // tools allowed for the rest of this chat
  QMap<QString, QPair<QString, QJsonObject>> pending_;  // request id -> tool, input
};

// Signs in to Claude Code without a terminal: runs `claude auth login`, which opens the
// browser. It usually finishes by itself; if the sign-in page shows a code instead, the
// app passes it in with submitCode().
class ClaudeSignIn : public QObject {
  Q_OBJECT
public:
  using QObject::QObject;
  bool running() const { return proc_ && proc_->state() != QProcess::NotRunning; }
  QString url() const { return url_; }
  void start();
  void submitCode(const QString& code);
  void cancel();

signals:
  void changed();                              // running / url changed
  void finished(bool ok, const QString& error);

private:
  QProcess* proc_ = nullptr;
  QString url_, out_;
  bool cancelled_ = false;
};
