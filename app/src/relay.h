// The relay: how Claude sessions reach the app.
//
// The app serves a small MCP endpoint on 127.0.0.1 (http://127.0.0.1:<port>/mcp, a random
// token required). Its tools are the engine's functions: read the model, edit it (through
// the undo stack), select by rule, export, plus cad_listen / cad_reply for the chat.
// Sessions the app starts (claudeprocess.h) get it via --mcp-config; any other Claude
// session can add it, or reach it through the existing cad-markup MCP server, which
// forwards to /api/tool. Connection details are written to ~/.cad-markup/desktop.json.
#pragma once

#include <QFuture>
#include <QHttpServer>
#include <QObject>
#include <QPromise>
#include <QImage>
#include <QTimer>
#include <map>
#include <memory>

#include "model.h"

class MainWindow;
class QTcpServer;

struct RelaySession {
  QString id, name;
  QString provider, model, effort;  // reported by a connected client, if available
  QString kind = "bridge";  // "bridge" (connected from Claude) or "app" (started by the app)
  qint64 lastSeen = 0;
  bool listening = false;   // waiting in cad_listen
  bool working = false;     // got a message, hasn't listened again yet
  bool playbookSent = false;
  std::vector<cad::json> inbox;
  std::shared_ptr<QPromise<cad::json>> waiter;
  std::shared_ptr<QTimer> waitTimer;
};

class Relay : public QObject {
  Q_OBJECT
public:
  explicit Relay(MainWindow* win);
  ~Relay() override;
  bool start();
  static int runClient(const QStringList& args);
  int port() const { return port_; }
  QString token() const { return token_; }
  QString mcpUrl(const QString& chatId = {}) const;

  std::vector<RelaySession*> sessions();
  RelaySession* session(const QString& id);
  RelaySession& touch(const QString& id, const QString& name, const QString& kind = "bridge");
  // A chat message from the user to a session that connected from Claude.
  void deliver(const QString& sessionId, const cad::json& message);
  // Each user message starts a new AI turn; all AI edits in one turn are one undo step.
  QString newTurn();
  QString turn() const { return turn_; }

  // Runs a CAD tool for a session. Result: {"text": "...", "isError": bool}.
  QFuture<cad::json> callTool(const QString& sessionId, const QString& name, const cad::json& args);
  // cad_edit whose imports name KiCad boards: exports them, then runs the edit with their STEPs.
  QFuture<cad::json> exportBoards(const QString& sessionId, const QStringList& boards, const cad::json& args);
  static cad::json toolList();
  QString summary() const;   // compact model summary for the AI
  QStringList lint() const;  // the model's lint hints, one line each
  // What a new message carries: the summary with the full features of the part being worked on
  // (the selection's, else the last edited one; all features when there are no parts), one line
  // per other part, and the last edit's report, so Claude rarely needs cad_read first.
  QString messageContext() const;
  static QString playbook();
  static QString pngBase64(const QImage& img);

signals:
  void sessionsChanged();
  void reply(const QString& sessionId, const QString& text);
  void step(const QString& sessionId, const QString& text, bool error);
  void edited(const QString& sessionId, const QString& group);
  void editorChanged(const QString& sessionId, const QString& desktopId);

private:
  struct Revision;
  std::shared_ptr<Revision> revision_;
  QFuture<cad::json> revisionTool(const QString& sid, const QString& name, const cad::json& args);
  cad::json publishRevision();
  QString summaryFor(const QString& focusPart, bool full) const;
  QString focusPart() const;          // the part the user is working on ("" = unknown)
  QString lastEditPart_;              // part of the last cad_edit
  QString lastEditReport_;            // what the last cad_edit returned
  QHttpServerResponse rpcError(const cad::json& id, int code, const QString& msg);
  QFuture<QHttpServerResponse> handleMcp(const QHttpServerRequest& req);
  bool authorized(const QHttpServerRequest& req) const;
  QFuture<cad::json> listen(RelaySession& s, int timeoutS);
  cad::json done(const QString& text, bool error = false) const;

  MainWindow* win_;
  QHttpServer http_;
  QTcpServer* tcp_ = nullptr;
  int port_ = 0;
  QString token_;
  QString turn_;
  int turnCount_ = 0;
  std::map<QString, RelaySession> sessions_;
};
