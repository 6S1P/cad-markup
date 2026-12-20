#include "claudeprocess.h"
#include "providerchats.h"
#include <QtConcurrent/QtConcurrentRun>

#include <QBuffer>
#include <QCoreApplication>
#include <QFutureWatcher>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUuid>
#include <QTimer>

// A private stdio server owns one Markup turn. Keeping its input channel
// open lets us address follow-ups to that turn without starting another writer.
class CodexTurn : public QProcess {
public:
  using QProcess::QProcess;
  QString turn, failure;
  bool conflict = false, done = false, answered = false, cancelled = false;
  QSet<QString> steering;

  void rpc(const QString& id, const QString& method, const QJsonObject& params = {}) {
    QJsonObject msg{{"method",method},{"params",params}};
    if (!id.isEmpty()) msg["id"] = id;
    write(QJsonDocument(msg).toJson(QJsonDocument::Compact)+"\n");
  }
  void finish(const QString& reason = {}) {
    if (done) return;
    done = true;
    failure = reason;
    closeWriteChannel();
    QTimer::singleShot(2500,this,[this] { if (state()!=NotRunning) kill(); });
  }
};

ClaudeProcess::ClaudeProcess(QString id, QString name, QString cwd, bool started, QObject* parent)
    : QObject(parent), id_(std::move(id)), name_(std::move(name)), cwd_(std::move(cwd)), started_(started) {}

ClaudeProcess::~ClaudeProcess() {
  shared_.cancel();
  if (gpt_) {
    gpt_->disconnect(this);
    gpt_->kill();
    gpt_->waitForFinished();
  }
  if (proc_) {
    proc_->disconnect(this);
    proc_->closeWriteChannel();
    if (!proc_->waitForFinished(1500)) proc_->kill();
  }
}

QString ClaudeProcess::resumeCommand() const {
  auto quote = [](QString s) { return "'" + s.replace("'","''") + "'"; };
  QString command = "claude --resume";
  if (model_=="gpt") {
    const auto cli = ProviderChats::executable();
    if (cli.isEmpty()) command = "codex resume";
    else command = (cli.endsWith(".js") ? QString("node ") : QString("& ")) +
                   quote(QDir::toNativeSeparators(cli)) + " resume";
  }
  return "Set-Location -LiteralPath " + quote(QDir::toNativeSeparators(cwd_)) + "; " + command + " " + nativeId();
}

void ClaudeProcess::setModel(const QString& model) {
  setOptions(model, codexModel_, {});
}

void ClaudeProcess::restoreCodexId(const QString& id) {
  if (ProviderChats::validId(id)) codexId_ = id;
}

void ClaudeProcess::setOptions(const QString& model, const QString& codexModel, const QString& effort) {
  if (busy_ || (model == model_ && codexModel == codexModel_ && effort == effort_)) return;
  model_ = model;
  codexModel_ = codexModel;
  effort_ = effort;
  job_.clear();
  if (running()) close();
}

QStringList ClaudeProcess::claudeArguments() const {
  QStringList args;
  args << (started_ ? "--resume" : "--session-id") << id_;
  if (!model_.isEmpty() && model_ != "auto") args << "--model" << model_;
  if (!effort_.isEmpty() && model_ != "auto") args << "--effort" << effort_;
  return args;
}

QString ClaudeProcess::modelLabel(const QString& m) {
  if (m == "gpt") return "GPT";
  if (m == "opus") return "Opus";
  if (m == "sonnet") return "Sonnet";
  if (m == "haiku") return "Haiku";
  if (m == "auto") return "Auto";
  return m.isEmpty() ? "Default model" : m;
}

void ClaudeProcess::configure(const QString& mcpUrl, const QString& token, const QString& systemPrompt) {
  mcpUrl_ = mcpUrl;
  token_ = token;
  systemPrompt_ = systemPrompt;
}

// The npm install puts a claude.cmd shim on PATH that QProcess won't run directly; find
// the real claude.exe behind it (or the native installer's ~/.local/bin/claude.exe).
QString ClaudeProcess::findClaude() {
  QString env = qEnvironmentVariable("CAD_MARKUP_CLAUDE");
  if (!env.isEmpty()) return env;
  QString native = QDir::homePath() + "/.local/bin/claude.exe";
  if (QFile::exists(native)) return native;
  QString exe = QStandardPaths::findExecutable("claude.exe");
  if (!exe.isEmpty()) return exe;
  QString shim = QStandardPaths::findExecutable("claude.cmd");
  if (shim.isEmpty()) shim = QStandardPaths::findExecutable("claude");
  if (shim.endsWith(".cmd", Qt::CaseInsensitive)) {
    QFile f(shim);
    if (f.open(QIODevice::ReadOnly)) {
      auto m = QRegularExpression(R"re("%dp0%\\([^"]+\.exe)")re").match(QString::fromUtf8(f.readAll()));
      if (m.hasMatch()) {
        QString target = QFileInfo(shim).absolutePath() + "/" + m.captured(1);
        if (QFile::exists(target)) return target;
      }
    }
  }
  return shim;
}

// If the app itself was started from inside a Claude Code session, don't hand that
// session's private wiring (host auth, ids) to this one.
QProcessEnvironment ClaudeProcess::cleanEnvironment() {
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  bool hosted = env.contains("CLAUDECODE") || env.contains("CLAUDE_CODE_SDK_HAS_HOST_AUTH_REFRESH");
  static const QRegularExpression strip("^(CLAUDECODE$|CLAUDE_CODE_|CLAUDE_AGENT_SDK_|CLAUDE_PID$|CLAUDE_EFFORT$|CLAUDE_PREVIEW_)");
  for (const QString& k : env.keys()) if (strip.match(k).hasMatch()) env.remove(k);
  if (hosted) env.remove("ANTHROPIC_BASE_URL");
  return env;
}

bool ClaudeProcess::start() {
  if (closing_ && proc_ && !proc_->waitForFinished(1000)) {
    emit error("Previous session is closing. Please retry.");
    return false;
  }
  if (running()) return true;
  QString exe = findClaude();
  if (exe.isEmpty()) {
    emit error("Claude Code was not found. Install it (npm install -g @anthropic-ai/claude-code), run `claude` once and /login.");
    return false;
  }
  QJsonObject server{{"type", "http"}, {"url", mcpUrl_}, {"headers", QJsonObject{{"Authorization", "Bearer " + token_}}}};
  QJsonObject mcp{{"mcpServers", QJsonObject{{"cad", server}}}};
  QStringList args = {"-p", "--input-format", "stream-json", "--output-format", "stream-json", "--verbose",
                      "--include-partial-messages",
                      // All of Claude Code's own tools plus the app's CAD tools (always allowed).
                      // Only the CAD server: the user's other MCP servers (KiCad alone has 250+
                      // tools) would be re-sent with every step and slow each one down
                      // (docs/ARCHITECTURE_TODO.md #15). Anything that needs an OK asks in the chat.
                      "--mcp-config", QString::fromUtf8(QJsonDocument(mcp).toJson(QJsonDocument::Compact)),
                      "--strict-mcp-config",
                      "--allowedTools", "mcp__cad__*", "--permission-prompt-tool", "stdio"};
  if (!started_) args << "--name" << name_;
  args << claudeArguments();
  job_.clear();  // a new process starts on the default model; route() sets it per message
  if (!systemPrompt_.isEmpty()) args << "--append-system-prompt" << systemPrompt_;

  proc_ = new QProcess(this);
  proc_->setProcessEnvironment(cleanEnvironment());
  proc_->setWorkingDirectory(cwd_);
  QStringList pre;
  if (exe.endsWith(".mjs") || exe.endsWith(".js")) { pre << exe; exe = "node"; }  // test stand-in
  connect(proc_, &QProcess::readyReadStandardOutput, this, [this]() {
    buf_ += proc_->readAllStandardOutput();
    int i;
    while ((i = buf_.indexOf('\n')) >= 0) {
      QByteArray line = buf_.left(i).trimmed();
      buf_.remove(0, i + 1);
      if (!line.isEmpty()) onLine(line);
    }
  });
  connect(proc_, &QProcess::readyReadStandardError, this, [this]() { stderr_ = (stderr_ + QString::fromUtf8(proc_->readAllStandardError())).right(3000); });
  connect(proc_, &QProcess::finished, this, [this](int code) {
    bool was = busy_ && !gpt_;
    proc_->deleteLater();
    proc_ = nullptr;
    if (!pending_.isEmpty()) { pending_.clear(); emit permissionsDropped(); }
    if (!gpt_ && model_ != "gpt") setBusy(false);
    if (was && !closing_) emit error(QString("Claude Code stopped (exit %1). %2").arg(code).arg(stderr_.trimmed().right(300)));
    closing_ = false;
  });
  connect(proc_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
    if (e == QProcess::FailedToStart) { emit error("Could not start Claude Code: " + proc_->errorString()); setBusy(false); }
  });
  proc_->start(exe, pre + args);
  return proc_->waitForStarted(5000);
}

void ClaudeProcess::write(const QJsonObject& o) {
  if (proc_) proc_->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n");
}

// "auto": switch the running session's model and effort for this message (Claude Code's
// set_model and apply_flag_settings control requests), only when the job changes.
void ClaudeProcess::route(bool plan) {
  if (model_ != "auto") return;
  const QString job = plan ? "plan" : "edit";
  if (job == job_) return;
  job_ = job;
  auto request = [this](const QJsonObject& r) {
    write({{"type", "control_request"}, {"request_id", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"request", r}});
  };
  // Edits: Sonnet, little deliberation. Planning a new part: the session's default model, thinking hard.
  request({{"subtype", "set_model"}, {"model", plan ? QJsonValue("default") : QJsonValue("sonnet")}});
  request({{"subtype", "apply_flag_settings"}, {"settings", QJsonObject{{"effortLevel", plan ? "high" : "low"}}}});
}

QString ClaudeProcess::activeLabel() const {
  if (model_ != "auto") {
    const QString label = model_=="gpt" ? (codexModel_.isEmpty() ? "Codex default" : codexModel_) : modelLabel(model_);
    return label + (effort_.isEmpty() ? QString() : " · " + effort_);
  }
  if (job_ == "edit") return "Auto · Sonnet, quick";
  if (job_ == "plan") return "Auto · default model, planning";
  return "Auto";
}

bool ClaudeProcess::isPlanning(const QString& text, bool emptyModel) {
  if (emptyModel) return true;  // a new part from nothing
  if (text.contains("Sketchbook (design intent")) return true;  // sheets describe a new part
  static const QRegularExpression words(
      R"(\b(design|redesign|from scratch|new part|plan|create|build|make an? (new )?\w+ (for|that|to|with|around)|add an? (enclosure|case|housing|lid|bracket|mount|holder))\b)",
      QRegularExpression::CaseInsensitiveOption);
  return words.match(text).hasMatch();
}

// Each provider resumes its own saved thread. Carry only new dialogue from the other provider.
QString ClaudeProcess::withHistory(const QString& message) {
  QString prior = model_ == "gpt" ? pendingCodex_ : pendingClaude_;
  QString entry = "\nUser: " + message;
  if (model_ == "gpt") pendingClaude_ = (pendingClaude_ + entry).right(48000);
  else pendingCodex_ = (pendingCodex_ + entry).right(48000);
  if (prior.isEmpty()) return message;
  return "Earlier conversation (context only):" + prior + "\n\nCurrent user request:\n" + message;
}

void ClaudeProcess::remember(const QString& reply) {
  QString entry = "\n" + modelLabel(model_) + ": " + reply;
  if (model_ == "gpt") pendingClaude_ = (pendingClaude_ + entry).right(48000);
  else pendingCodex_ = (pendingCodex_ + entry).right(48000);
  if (model_ == "gpt") pendingCodex_.clear();
  else pendingClaude_.clear();
}

QStringList ClaudeProcess::codexArguments() const {
  // Keep the secret out of the command, transcript and model's shell.
  return {"app-server","--disable","hooks","--disable","plugins",
          "-c","shell_environment_policy.exclude=[\"CAD_MARKUP_AUTH\"]",
          "-c","mcp_servers={cad={url=\"" + mcpUrl_ + "\",bearer_token_env_var=\"CAD_MARKUP_AUTH\","
               "default_tools_approval_mode=\"approve\",required=true}}"};
}

bool ClaudeProcess::steer(const QString& key, const QString& prompt, const QList<QImage>& images) {
  if (!gpt_ || gpt_->done || gpt_->cancelled || gpt_->turn.isEmpty()) return false;
  const auto input = ProviderChats::codexInput(prompt,images);
  if (input.isEmpty()) return false;
  gpt_->steering.insert(key);
  gpt_->rpc(key,"turn/steer",{{"threadId",codexId_},{"expectedTurnId",gpt_->turn},
                              {"clientUserMessageId",key},{"input",input}});
  return true;
}

void ClaudeProcess::sendGpt(const QString& prompt, const QList<QImage>& images) {
  codexItem_.clear();
  QString exe = ProviderChats::executable();
  if (exe.isEmpty() || !QDir(cwd_).exists()) {
    emit error(exe.isEmpty() ? "Install Codex CLI and run codex login with ChatGPT." : "Chat folder unavailable: " + cwd_);
    setBusy(false);
    return;
  }
  if (codexId_.isEmpty()) {
    // Create a regular interactive thread so Codex's own picker can find it.
    const auto ticket = ++creating_;
    setBusy(true);
    QtConcurrent::run(ProviderChats::createCodex, cwd_, name_, codexModel_, effort_)
      .then(this, [this,ticket,prompt,images](const ProviderChats::Chat& chat) {
        if (ticket != creating_ || !busy_) return;
        if (!chat.error.isEmpty()) { emit error(chat.error); setBusy(false); return; }
        codexId_ = chat.id;
        // Keep the provider's resolved defaults visible in the sidebar.
        if (codexModel_.isEmpty()) codexModel_ = chat.model;
        if (effort_.isEmpty()) effort_ = chat.effort;
        emit startedChanged();
        sendGpt(prompt,images);
      });
    return;
  }
  const auto input = ProviderChats::codexInput(prompt+"\n\n[CAD Markup instructions]\n"+systemPrompt_,images);
  if (input.isEmpty()) { emit error("Could not prepare the markup screenshot."); setBusy(false); return; }
  auto args = codexArguments();
  if (exe.endsWith(".mjs") || exe.endsWith(".js")) { args.prepend(exe); exe = "node"; }
  auto env = cleanEnvironment();
  env.remove("OPENAI_API_KEY");
  env.remove("CODEX_API_KEY");
  env.insert("CAD_MARKUP_AUTH", token_);
  auto* child = gpt_ = new CodexTurn(this);
  child->setProcessEnvironment(env);
  child->setWorkingDirectory(cwd_);
  child->setStandardErrorFile(QProcess::nullDevice());
  auto consume = [this,child,input] {
    while (child->canReadLine()) {
      const auto event = QJsonDocument::fromJson(child->readLine()).object();
      if (child->done || child->cancelled) continue;
      const auto method = event["method"].toString();
      const auto id = event["id"].toString();
      const auto result = event["result"].toObject();
      const auto params = event["params"].toObject();
      if (event.contains("id") && !method.isEmpty()) {
        // Never grant an interactive permission on the user's behalf.
        QJsonObject reject{{"id",event["id"]},{"error",QJsonObject{{"code",-32601},{"message","Unsupported request"}}}};
        child->write(QJsonDocument(reject).toJson(QJsonDocument::Compact)+"\n");
      } else if (child->steering.remove(id)) {
        if (event.contains("error")) emit steerResult(id,false);
        else if (result["turnId"]==child->turn) emit steerResult(id,true);
        else child->finish("Could not confirm the follow-up. Check the chat before resending.");
      } else if (event.contains("error")) {
        const auto reason = event["error"].toObject()["message"].toString("Codex request failed.");
        // Only a refused resume is safe to hand off. Never replay turn/start.
        child->conflict = id=="resume" && reason.contains("thread "+codexId_+" already has an active writer");
        child->finish(reason);
      } else if (id=="init") {
        child->rpc({},"initialized");
        QJsonObject resume{{"threadId",codexId_},{"cwd",cwd_},{"sandbox","read-only"},
                           {"approvalPolicy","never"},{"excludeTurns",true}};
        if (!codexModel_.isEmpty()) resume["model"] = codexModel_;
        child->rpc("resume","thread/resume",resume);
      } else if (id=="resume") {
        if (result["thread"].toObject()["id"]!=codexId_) {
          child->finish("Codex did not resume the selected chat.");
          continue;
        }
        QJsonObject turn{{"threadId",codexId_},{"input",input}};
        if (!effort_.isEmpty()) turn["effort"] = effort_;
        if (!codexModel_.isEmpty()) turn["model"] = codexModel_;
        child->rpc("start","turn/start",turn);
      } else if (id=="start") {
        child->turn = result["turn"].toObject()["id"].toString();
        if (child->turn.isEmpty()) child->finish("Codex did not return a turn ID.");
        else emit steerReady();
      } else if (params["threadId"]==codexId_ && !child->turn.isEmpty()) {
        const auto turn = params["turn"].toObject();
        if (method=="turn/completed" && turn["id"]==child->turn) {
          child->finish(turn["status"]=="completed" ? QString() :
                        turn["error"].toObject()["message"].toString("The Codex turn stopped."));
          continue;
        }
        if (params["turnId"]!=child->turn) continue;
        const auto item = params["item"].toObject();
        if (method=="item/completed" && item["type"]=="agentMessage") {
          child->answered = true;
          codexItem_ = item["id"].toString();
          emit text(item["text"].toString());
        } else if (item["type"]=="mcpToolCall") {
          if (method=="item/started") emit toolStarting(item["tool"].toString());
          if (method=="item/completed" && item["status"]=="failed")
            emit toolError(item["tool"].toString()+": "+item["error"].toObject()["message"].toString());
        }
      }
    }
  };
  connect(child,&QProcess::readyReadStandardOutput,this,consume);
  connect(child,&QProcess::finished,this,[this,child,consume,prompt,images] {
    consume();
    gpt_ = nullptr;
    child->deleteLater();
    if (!child->cancelled) {
      if (child->conflict) return sendShared(prompt,images);
      if (!child->failure.isEmpty()) emit error("Codex failed. "+child->failure.replace(token_,"[hidden]").right(400));
      else if (!child->done || !child->answered) emit error("Codex ended without confirming a reply.");
    }
    setBusy(false);
  });
  connect(child,&QProcess::errorOccurred,this,[this,child](QProcess::ProcessError e) {
    if (e!=QProcess::FailedToStart) return;
    emit error("Cannot launch Codex: "+child->errorString());
    gpt_ = nullptr;
    child->deleteLater();
    setBusy(false);
  });
  setBusy(true);
  child->start(exe,args);
  child->rpc("init","initialize",{{"clientInfo",QJsonObject{{"name","cad_markup"},{"version","1.0"}}},
                                  {"capabilities",QJsonObject{{"experimentalApi",true}}}});
  QTimer::singleShot(60000,child,[child] {
    if (child->turn.isEmpty()) child->finish("Codex did not confirm startup. Check the chat before resending.");
  });
}

void ClaudeProcess::sendShared(const QString& prompt, const QList<QImage>& images) {
  // The Desktop process owns its own permissions, model and MCP connections.
  // Give it a local CAD client without putting the relay secret in history.
  const auto exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).replace("'","''");
  const auto context = QString("\n\n[CAD Markup instructions]\nReply here. Use only CAD tools for model changes. "
    "For the open part, pipe a JSON argument object to this PowerShell command, replacing cad_read with the tool name as needed. "
    "For tool schemas use tools. Read the playbook before editing.\n"
    "'{\"what\":\"playbook\"}' | & '%1' --cad-call %2 %3 cad_read | Out-String")
    .arg(exe,QString::number(QCoreApplication::applicationPid()),id_);
  auto* watcher = new QFutureWatcher<ProviderChats::Chat>(this);
  connect(watcher,&QFutureWatcherBase::progressTextChanged,this,&ClaudeProcess::sharedProgress);
  connect(watcher,&QFutureWatcherBase::resultReadyAt,this,[this,watcher](int index) {
    if (watcher->isCanceled()) return;
    const auto chat = watcher->resultAt(index);
    if (!chat.error.isEmpty()) { emit error(chat.error); return; }
    for (const auto& msg : chat.messages) {
      if (msg.mine) continue;
      codexItem_ = msg.id;
      emit text(msg.text);
    }
  });
  connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher] {
    if (watcher->isCanceled()) emit error("Stopped waiting. Check Codex to stop a turn that already started.");
    watcher->deleteLater();
    setBusy(false);
  });
  auto future = QtConcurrent::run(ProviderChats::queueCodex,codexId_,QUuid::createUuid().toString(QUuid::WithoutBraces),
                                  prompt+context,images);
  shared_ = future;
  emit sharedProgress("Sending to open Codex chat…");
  watcher->setFuture(future);
}

void ClaudeProcess::send(const QString& text, const QList<QImage>& images, bool plan) {
  if (model_ == "gpt") return sendGpt(text, images);
  if (!start()) return;
  route(plan);
  setBusy(true);
  QJsonArray content{QJsonObject{{"type", "text"}, {"text", text}}};
  for (const QImage& img : images) {
    QByteArray png;
    QBuffer buf(&png);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    content.append(QJsonObject{{"type", "image"}, {"source", QJsonObject{{"type", "base64"}, {"media_type", "image/png"}, {"data", QString::fromLatin1(png.toBase64())}}}});
  }
  write({{"type", "user"}, {"message", QJsonObject{{"role", "user"}, {"content", content}}}});
}

void ClaudeProcess::interrupt() {
  if (shared_.isRunning()) { shared_.cancel(); return; }
  if (model_=="gpt" && !gpt_ && busy_) { ++creating_; setBusy(false); return; }
  if (gpt_) {
    gpt_->cancelled = true;
    if (!gpt_->turn.isEmpty()) gpt_->rpc("stop","turn/interrupt",{{"threadId",codexId_},{"turnId",gpt_->turn}});
    gpt_->finish();
    return;
  }
  if (!busy_) return;
  write({{"type", "control_request"}, {"request_id", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"request", QJsonObject{{"subtype", "interrupt"}}}});
}

void ClaudeProcess::close() {
  if (!proc_) return;
  closing_ = true;
  proc_->closeWriteChannel();
}

void ClaudeProcess::setBusy(bool b) {
  if (busy_ == b) return;
  busy_ = b;
  emit busyChanged(b);
}

void ClaudeProcess::onLine(const QByteArray& line) {
  QJsonObject ev = QJsonDocument::fromJson(line).object();
  QString type = ev["type"].toString();
  // Claude can start a turn by itself (a background job it started has finished): show it as
  // working again, so the progress bar and status follow it.
  if (!busy_ && (type == "stream_event" || type == "assistant")) setBusy(true);
  if (type == "system") {
    if (ev["subtype"].toString() == "init" && !closing_) {
      if (model_.isEmpty()) model_ = ev["model"].toString();
      if (model_!="auto" && effort_.isEmpty()) effort_ = ev["effortLevel"].toString();
      started_ = true;
      emit startedChanged();
    }
  } else if (type == "stream_event") {
    QJsonObject e = ev["event"].toObject();
    QString et = e["type"].toString();
    QJsonObject d = e["delta"].toObject();
    if (et == "content_block_delta" && d["type"].toString() == "text_delta") emit delta(d["text"].toString());
    else if (et == "content_block_delta" && d["type"].toString() == "thinking_delta") emit thinking(d["thinking"].toString());
    // A tool call starts streaming: its input can take many seconds to write (a big cad_edit).
    else if (et == "content_block_start" && e["content_block"].toObject()["type"].toString() == "tool_use")
      emit toolStarting(e["content_block"].toObject()["name"].toString().replace("mcp__cad__", ""));
  } else if (type == "assistant") {
    for (const auto& b : ev["message"].toObject()["content"].toArray()) {
      QJsonObject o = b.toObject();
      if (o["type"].toString() == "text" && !o["text"].toString().isEmpty()) emit text(o["text"].toString());
      else if (o["type"].toString() == "tool_use") {
        QString name = o["name"].toString().replace("mcp__cad__", "");
        QJsonObject in = o["input"].toObject();
        QString detail = in["summary"].toString();
        if (detail.isEmpty()) detail = in["what"].toString();
        if (name == "cad_reply") continue;  // its text shows as a reply anyway
        emit tool(name + (detail.isEmpty() ? "" : ": " + detail));
        emit toolUse(name, in);
      }
    }
  } else if (type == "user") {
    for (const auto& b : ev["message"].toObject()["content"].toArray()) {
      QJsonObject o = b.toObject();
      if (o["type"].toString() == "tool_result" && o["is_error"].toBool()) {
        QJsonValue c = o["content"];
        emit toolError(c.isString() ? c.toString() : c.toArray().first().toObject()["text"].toString());
      }
    }
  } else if (type == "control_request") {
    // A tool that needs an OK: the CAD tools, auto-approve and "always" answer at once;
    // anything else becomes an Allow / Deny card in the chat.
    QJsonObject r = ev["request"].toObject();
    QString rid = ev["request_id"].toString();
    if (r["subtype"].toString() != "can_use_tool") {
      write({{"type", "control_response"}, {"response", QJsonObject{{"subtype", "success"}, {"request_id", rid}, {"response", QJsonObject{}}}}});
      return;
    }
    QString tool = r["tool_name"].toString();
    pending_[rid] = {tool, r["input"].toObject()};
    if (tool.startsWith("mcp__cad__") || autoApprove_ || alwaysAllow_.contains(tool)) answerPermission(rid, true);
    else emit permissionRequest(rid, tool, r["input"].toObject());
  } else if (type == "result") {
    if (!pending_.isEmpty()) { pending_.clear(); emit permissionsDropped(); }
    setBusy(false);
  }
}

void ClaudeProcess::answerPermission(const QString& rid, bool allow, bool always) {
  if (!pending_.contains(rid)) return;
  auto [tool, input] = pending_.take(rid);
  if (allow && always) alwaysAllow_.insert(tool);
  QJsonObject resp = allow ? QJsonObject{{"behavior", "allow"}, {"updatedInput", input}}
                           : QJsonObject{{"behavior", "deny"}, {"message", "The user declined this in the CAD Markup app."}};
  write({{"type", "control_response"}, {"response", QJsonObject{{"subtype", "success"}, {"request_id", rid}, {"response", resp}}}});
}

// ── Sign-in ──────────────────────────────────────────────────────────────────────

void ClaudeSignIn::start() {
  if (running()) return;
  QString exe = ClaudeProcess::findClaude();
  if (exe.isEmpty()) { emit finished(false, "Claude Code was not found on this computer."); return; }
  url_.clear();
  out_.clear();
  cancelled_ = false;
  proc_ = new QProcess(this);
  proc_->setProcessEnvironment(ClaudeProcess::cleanEnvironment());
  proc_->setProcessChannelMode(QProcess::MergedChannels);
  QStringList pre;
  if (exe.endsWith(".mjs") || exe.endsWith(".js")) { pre << exe; exe = "node"; }  // test stand-in
  connect(proc_, &QProcess::readyRead, this, [this]() {
    out_ = (out_ + QString::fromUtf8(proc_->readAll())).right(4000);
    static const QRegularExpression urlRe(R"(https://\S+)");
    auto m = urlRe.match(out_);
    if (m.hasMatch() && m.captured(0) != url_) { url_ = m.captured(0); emit changed(); }
  });
  connect(proc_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
    proc_->deleteLater();
    proc_ = nullptr;
    QString err;
    if (code != 0 && !cancelled_) {
      QStringList lines;
      for (QString l : out_.split('\n')) {
        l = l.trimmed();
        if (!l.isEmpty() && !l.contains("http") && !l.contains("Paste code", Qt::CaseInsensitive)) lines << l;
      }
      err = lines.isEmpty() ? QString("Sign-in did not finish (exit %1).").arg(code) : lines.mid(std::max<qsizetype>(0, lines.size() - 2)).join(' ');
    }
    emit changed();
    emit finished(code == 0, cancelled_ ? QString() : err);
  });
  proc_->start(exe, pre + QStringList{"auth", "login"});
  emit changed();
}

void ClaudeSignIn::submitCode(const QString& code) {
  if (running()) proc_->write(code.trimmed().toUtf8() + "\n");
}

void ClaudeSignIn::cancel() {
  if (!running()) return;
  cancelled_ = true;
  proc_->kill();
}
