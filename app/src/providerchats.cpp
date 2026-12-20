#include "providerchats.h"
#include "claudeprocess.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <appmodel.h>
#include <vector>
#endif

namespace ProviderChats {
QString executable() {
  if (qEnvironmentVariableIsSet("CAD_MARKUP_CODEX")) return qEnvironmentVariable("CAD_MARKUP_CODEX");
#ifdef Q_OS_WIN
  const auto exe = QStandardPaths::findExecutable("codex.exe");
  if (!exe.isEmpty()) return exe;
  const auto shim = QStandardPaths::findExecutable("codex.cmd");
  if (!shim.isEmpty()) {
    const auto script = QFileInfo(shim).absolutePath() + "/node_modules/@openai/codex/bin/codex.js";
    if (QFile::exists(script)) return script;
  }
  // Desktop installs bundle the CLI without adding it to Explorer's PATH.
  // Ask Windows for this user's registered package, including its current version.
  constexpr auto family = L"OpenAI.Codex_2p2nqsd0c76g0";
  UINT32 count = 0, length = 0;
  if (GetPackagesByPackageFamily(family,&count,nullptr,&length,nullptr) != ERROR_INSUFFICIENT_BUFFER) return {};
  std::vector<PWSTR> names(count);
  std::vector<WCHAR> buffer(length);
  if (GetPackagesByPackageFamily(family,&count,names.data(),&length,buffer.data()) != ERROR_SUCCESS) return {};
  for (UINT32 i=0; i<count; ++i) {
    UINT32 size = 0;
    if (GetPackagePathByFullName(names[i],&size,nullptr) != ERROR_INSUFFICIENT_BUFFER) continue;
    std::vector<WCHAR> path(size);
    if (GetPackagePathByFullName(names[i],&size,path.data()) != ERROR_SUCCESS) continue;
    const auto cli = QDir::fromNativeSeparators(QString::fromWCharArray(path.data())) + "/app/resources/codex.exe";
    if (QFile::exists(cli)) return cli;
  }
  return {};
#else
  return QStandardPaths::findExecutable("codex");
#endif
}

bool validId(const QString& id) {
  return !QUuid(id).isNull() && QUuid(id).toString(QUuid::WithoutBraces).compare(id, Qt::CaseInsensitive) == 0;
}

QList<Model> models() {
  QList<Model> out;
  const QString home = qEnvironmentVariable("CODEX_HOME", QDir::homePath() + "/.codex");
  QFile cache(home + "/models_cache.json");
  if (cache.open(QIODevice::ReadOnly)) {
    const auto entries = QJsonDocument::fromJson(cache.readAll()).object()["models"].toArray();
    for (const auto& entry : entries) {
      const auto o = entry.toObject();
      if (o["visibility"].toString("list") != "list") continue;
      const QString id = o["slug"].toString();
      if (id.isEmpty() || id.startsWith('-')) continue;
      Model m{id, o["display_name"].toString(id), {}};
      for (const auto& level : o["supported_reasoning_levels"].toArray()) {
        auto effort = level.toObject()["effort"].toString();
        if (!effort.isEmpty() && !m.efforts.contains(effort)) m.efforts << effort;
      }
      out << m;
    }
  }
  return out;
}

QStringList claudeEfforts(const QString& model) {
  if (model.contains("haiku", Qt::CaseInsensitive) || model == "auto") return {};
  QStringList levels{"low","medium","high"};
  if (model.contains("opus", Qt::CaseInsensitive)) levels << "xhigh" << "max";
  return levels;
}

// Only show visible dialogue. Never reconstruct a chat by feeding its old
// tool calls, hidden reasoning or CAD snapshots to a different conversation.
QString visiblePrompt(QString text) {
  const auto marker = text.indexOf("\n\n[The model now (what cad_read gives");
  if (marker >= 0) text.truncate(marker);
  if (text.startsWith("Earlier conversation (context only):")) {
    const QString prefix = "\n\nCurrent user request:\n";
    const auto start = text.indexOf(prefix);
    if (start >= 0) text = text.mid(start + prefix.size());
  }
  return text.trimmed();
}

static void append(Chat& c, bool mine, QString text) {
  if (mine) text = visiblePrompt(text);
  if (text.isEmpty()) return;
  c.messages.append(Message{mine, text.left(16000)});
  if (c.messages.size() > 40) c.messages.removeFirst();
}

Chat codexThread(const QJsonObject& t) {
  Chat c;
  c.codex = true;
  c.id = t["id"].toString();
  c.cwd = t["cwd"].toString();
  c.title = t["name"].toString().trimmed();
  if (c.title.isEmpty()) c.title = t["preview"].toString().simplified().left(90);
  if (c.title.isEmpty()) c.title = "Codex " + c.id.left(8);
  c.model = t["model"].toString();
  c.effort = t["reasoningEffort"].toString();
  c.updated = t["updatedAt"].toInteger();
  if (!validId(c.id)) c.error = "Codex returned an invalid thread ID.";
  if (t["status"].toObject()["type"] == "active") c.error = "This chat is busy in Codex. Wait until it finishes.";
  for (const auto& turn : t["turns"].toArray()) {
    for (const auto& item : turn.toObject()["items"].toArray()) {
      auto o = item.toObject();
      if (o["type"] == "agentMessage") append(c, false, o["text"].toString());
      if (o["type"] != "userMessage") continue;
      QStringList texts;
      for (const auto& part : o["content"].toArray())
        if (part.toObject()["type"] == "text") texts << part.toObject()["text"].toString();
      append(c, true, texts.join("\n"));
    }
  }
  return c;
}

// Short-lived official app-server stdio connection for the provider's
// user-visible thread list, history and initial thread creation. No turn runs
// here. The existing isolated exec path handles every actual CAD request.
class Codex {
  QProcess process;
  int sequence = 0;
  void write(const QJsonObject& o) {
    process.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n");
  }
public:
  QString error;
  Codex() {
    auto env = ClaudeProcess::cleanEnvironment();
    env.remove("OPENAI_API_KEY");
    env.remove("CODEX_API_KEY");
    process.setProcessEnvironment(env);
    process.setStandardErrorFile(QProcess::nullDevice());
    QString exe = executable();
    if (exe.isEmpty()) { error = "Codex CLI was not found."; return; }
    QStringList args{"app-server"};
    if (exe.endsWith(".mjs") || exe.endsWith(".js")) { args.prepend(exe); exe = "node"; }
    process.start(exe, args);
    if (!process.waitForStarted(4000)) { error = process.errorString(); return; }
    request("initialize", {{"clientInfo",QJsonObject{{"name","cad_markup"},{"version","1.0"}}},
                           {"capabilities",QJsonObject{{"experimentalApi",true}}}});
    if (error.isEmpty()) write({{"method","initialized"}});
  }
  ~Codex() {
    if (process.state() == QProcess::NotRunning) return;
    process.closeWriteChannel();
    if (!process.waitForFinished(1200)) { process.kill(); process.waitForFinished(1000); }
  }
  QJsonObject request(const QString& method, const QJsonObject& params) {
    if (!error.isEmpty()) return {};
    write({{"id",++sequence},{"method",method},{"params",params}});
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 15000) {
      while (process.canReadLine()) {
        auto reply = QJsonDocument::fromJson(process.readLine()).object();
        if (reply.contains("method") || reply["id"].toInt() != sequence) continue;
        if (reply.contains("error")) error = reply["error"].toObject()["message"].toString("Codex request failed.").left(350);
        return reply["result"].toObject();
      }
      if (process.state() == QProcess::NotRunning) break;
      process.waitForReadyRead(400);
    }
    error = "Codex did not answer " + method + ". Check the CLI version and login.";
    return {};
  }
};

Chat createCodex(const QString& cwd, const QString& title, const QString& model, const QString& effort) {
  Codex server;
  QJsonObject params{{"cwd",cwd},{"sandbox","read-only"},{"approvalPolicy","never"},{"ephemeral",false}};
  if (!model.isEmpty()) params["model"] = model;
  if (!effort.isEmpty()) params["config"] = QJsonObject{{"model_reasoning_effort",effort}};
  auto start = server.request("thread/start", params);
  auto c = codexThread(start["thread"].toObject());
  if (!server.error.isEmpty()) c.error = server.error;
  if (c.error.isEmpty()) {
    // Older versions may not support naming. The thread ID is authoritative.
    server.request("thread/name/set", {{"threadId",c.id},{"name",title.left(90)}});
    c.model = start["model"].toString(c.model);
    c.effort = start["reasoningEffort"].toString(c.effort);
  }
  return c;
}

static QList<QFileInfo> claudeFiles(const QString& id = {}) {
  const QString home = qEnvironmentVariable("CLAUDE_CONFIG_DIR", QDir::homePath() + "/.claude");
  QDir root(home + "/projects");
  QList<QFileInfo> files;
  for (const auto& dir : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
    QDir folder(dir.absoluteFilePath());
    files += folder.entryInfoList({(id.isEmpty() ? "*" : id) + ".jsonl"}, QDir::Files | QDir::NoSymLinks);
  }
  std::sort(files.begin(), files.end(), [](const auto& a, const auto& b){ return a.lastModified() > b.lastModified(); });
  return files;
}

Chat claudeLog(const QString& file, bool includeMessages) {
  Chat c;
  QFileInfo info(file);
  c.id = info.completeBaseName();
  c.updated = info.lastModified().toSecsSinceEpoch();
  QFile f(file);
  if (!validId(c.id) || !f.open(QIODevice::ReadOnly)) { c.error = "Cannot open this Claude Code chat."; return c; }
  const qint64 tail = includeMessages ? 2*1024*1024 : 65536;
  QString first;
  while (!f.atEnd()) {
    if (f.pos() > 32768 && f.size() - f.pos() > tail) {
      f.seek(f.size() - tail);
      f.readLine();
    }
    const auto row = QJsonDocument::fromJson(f.readLine(4*1024*1024)).object();
    if (row["isSidechain"].toBool() || row["isMeta"].toBool()) continue;
    if (row.contains("sessionId") && row["sessionId"].toString() != c.id) continue;
    if (c.cwd.isEmpty()) c.cwd = row["cwd"].toString();
    if (row["type"] == "custom-title") c.title = row["customTitle"].toString();
    if (row["type"] == "ai-title" && c.title.isEmpty()) c.title = row["aiTitle"].toString();
    const bool mine = row["type"] == "user";
    if (!mine && row["type"] != "assistant") continue;
    const auto msg = row["message"].toObject();
    const auto model = msg["model"].toString();
    if (!mine && model.startsWith("claude-")) c.model = model;
    if (!row["effortLevel"].toString().isEmpty()) c.effort = row["effortLevel"].toString();
    QString text = msg["content"].toString();
    for (const auto& part : msg["content"].toArray())
      if (part.toObject()["type"] == "text") text += part.toObject()["text"].toString();
    if (mine && first.isEmpty()) first = visiblePrompt(text).simplified().left(90);
    if (includeMessages) append(c, mine, text);
  }
  if (c.title.isEmpty()) c.title = first.isEmpty() ? "Claude " + c.id.left(8) : first;
  if (c.cwd.isEmpty()) c.error = "Claude Code did not record this chat's working folder.";
  return c;
}

Results recent(bool codex, const QString& cursor) {
  Results out;
  if (codex) {
    Codex server;
    QJsonObject params{{"currentAccountOnly",true},{"limit",60},{"sortKey","updated_at"},
                       {"sourceKinds",QJsonArray{"cli","vscode","appServer","exec"}}};
    if (!cursor.isEmpty()) params["cursor"] = cursor;
    const auto result = server.request("thread/list", params);
    out.error = server.error;
    out.cursor = result["nextCursor"].toString();
    for (const auto& entry : result["data"].toArray()) {
      const auto chat = codexThread(entry.toObject());
      if (validId(chat.id)) out.chats.append(chat);
    }
  } else {
    const auto files = claudeFiles();
    int start = qMax(0, cursor.toInt());
    for (const auto& file : files.mid(start,60)) {
      auto chat = claudeLog(file.absoluteFilePath(),false);
      if (chat.error.isEmpty()) out.chats.append(chat);
    }
    if (files.size() > start + 60) out.cursor = QString::number(start+60);
  }
  return out;
}

Chat read(bool codex, const QString& id) {
  Chat c;
  if (!validId(id)) { c.error = "Invalid chat ID."; return c; }
  if (codex) {
    Codex server;
    const auto result = server.request("thread/read",{{"threadId",id},{"includeTurns",true}});
    c = codexThread(result["thread"].toObject());
    if (c.id != id) c.error = "Codex did not return the selected thread.";
    if (!server.error.isEmpty()) c.error = server.error;
  } else {
    auto files = claudeFiles(id);
    if (files.isEmpty()) c.error = "Claude Code chat unavailable in the current profile.";
    else c = claudeLog(files.first().absoluteFilePath(),true);
  }
  return c;
}
} // namespace ProviderChats
