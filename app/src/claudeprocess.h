// A Claude Code session started by the app (C++ version of chat.mjs from the web app).
//
// Runs `claude -p` with stream-json in and out, using the user's own Claude login (no API
// key). Its only tools are the app's CAD tools (the relay's MCP endpoint); Claude Code's
// own tools (shell, files, web) are switched off. It is an ordinary saved Claude Code
// session, so `claude --resume <id>` opens the same conversation in a terminal.
#pragma once

#include <QJsonObject>
#include <QObject>
#include <QProcess>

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

  // mcpUrl/token: the relay; systemPrompt: appended to Claude Code's own.
  void configure(const QString& mcpUrl, const QString& token, const QString& systemPrompt);
  void send(const QString& text);
  void interrupt();
  void close();

  static QString findClaude();

signals:
  void delta(const QString& text);
  void text(const QString& text);
  void tool(const QString& summary);
  void toolError(const QString& text);
  void busyChanged(bool busy);
  void error(const QString& message);
  void startedChanged();

private:
  bool start();
  void write(const QJsonObject& o);
  void onLine(const QByteArray& line);
  void setBusy(bool b);

  QString id_, name_, cwd_;
  bool started_;
  QString mcpUrl_, token_, systemPrompt_;
  QProcess* proc_ = nullptr;
  QByteArray buf_;
  QString stderr_;
  bool busy_ = false, closing_ = false;
};
