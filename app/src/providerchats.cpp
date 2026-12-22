#include "providerchats.h"
#include <QImageReader>
#include <QUrl>
#include "claudeprocess.h"

#include <QDateTime>
#include <QBuffer>
#include <QThread>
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

static void append(Chat& c, bool mine, QString text, const QJsonObject& item = {}) {
  if (mine) text = visiblePrompt(text);
  Message m{mine, text, item["id"].toString()};
  // Decode embedded attachments locally without requesting new images.
  for (const auto& part : item["content"].toArray()) {
    const auto obj = part.toObject();
    if (obj["type"] != "image") continue;
    auto url = obj["url"].toString();
    const auto source=obj["source"].toObject();
    if (url.isEmpty() && source["type"]=="base64")
      url="data:"+source["media_type"].toString()+";base64,"+source["data"].toString();
    static const QRegularExpression prefix("^data:image/(png|jpeg|webp);base64,");
    auto match = prefix.match(url);
    if (!match.hasMatch() || url.size()>12000000) continue;
    QBuffer bytes;
    bytes.setData(QByteArray::fromBase64(url.mid(match.capturedEnd()).toLatin1()));
    bytes.open(QIODevice::ReadOnly);
    QImageReader reader(&bytes, match.captured(1).toLatin1());
    const auto size=reader.size();
    if (size.isEmpty() || qint64(size.width())*size.height()>20000000) continue;
    reader.setScaledSize(size.scaled(480,360,Qt::KeepAspectRatio));
    m.preview=reader.read();
    break;
  }
  if (!mine && !c.cwd.isEmpty()) {
    // Show an existing local render, never fetch a URL or look outside
    // the conversation's workspace. Keep the original markdown as text.
    static const QRegularExpression image(R"(!\[[^\]]*\]\(([^)\n]+)\))");
    const auto match=image.match(text);
    auto path=QDir::fromNativeSeparators(QUrl::fromPercentEncoding(match.captured(1).toUtf8()));
    if (match.hasMatch() && !path.startsWith("//") && !path.contains("://") && !c.cwd.startsWith("//") &&
        !c.cwd.startsWith("\\\\")) {
      const auto root=QDir(c.cwd).canonicalPath();
      const auto file=QFileInfo(QDir(root),path).canonicalFilePath();
      auto ext=QFileInfo(file).suffix().toLower();
      if (!root.isEmpty() && file.startsWith(root+"/") && (ext=="jpg" || ext=="jpeg" || ext=="png" || ext=="webp") &&
          QFileInfo(file).size()<=16000000) {
        QImageReader reader(file,ext.toLatin1());
        const auto size=reader.size();
        if (!size.isEmpty() && qint64(size.width())*size.height()<=24000000) {
          reader.setScaledSize(size.scaled(560,400,Qt::KeepAspectRatio));
          m.preview=reader.read();
        }
      }
    }
  }
  if (!text.isEmpty() || !m.preview.isNull()) c.messages.append(m);
}

// A reader in a separate process sees an unfinished turn as interrupted
// until the owner persists its completion time.
static bool unfinished(const QJsonObject& row) {
  return row["status"]=="inProgress" || (row["status"]=="interrupted" && row["completedAt"].isNull());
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
  for (const auto& turn : t["turns"].toArray()) {
    const auto row = turn.toObject();
    c.awaitingReply = unfinished(row);
    for (const auto& item : row["items"].toArray()) {
      auto o = item.toObject();
      if (o["type"] == "agentMessage") append(c, false, o["text"].toString(),o);
      if (o["type"] != "userMessage") continue;
      QStringList texts;
      for (const auto& part : o["content"].toArray())
        if (part.toObject()["type"] == "text") texts << part.toObject()["text"].toString();
      append(c, true, texts.join("\n"),o);
    }
  }
  return c;
}

// A local app-server connection can also enqueue input for a thread owned
// by Desktop. Never resume or interrupt that owner's turn here.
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
    env.remove("CAD_MARKUP_AUTH");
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
    error = "Codex did not answer " + method + ".";
    return {};
  }
};

QJsonArray codexInput(const QString& prompt, const QList<QImage>& images) {
  QJsonArray input{QJsonObject{{"type","text"},{"text",prompt},{"text_elements",QJsonArray{}}}};
  for (const auto& image : images) {
    QBuffer png;
    if (!png.open(QIODevice::WriteOnly) || !image.save(&png,"PNG")) return {};
    input.append(QJsonObject{{"type","image"},{"url","data:image/png;base64," + QString::fromLatin1(png.data().toBase64())}});
  }
  return input;
}

void queueCodex(QPromise<Chat>& updates, QString id, QString clientId, QString prompt, QList<QImage> images) {
  Chat result;
  result.id = id;
  result.codex = true;
  auto fail = [&](QString message) {
    result.error = message;
    updates.addResult(result);
  };
  if (!validId(id) || !validId(clientId)) return fail("Invalid Codex chat or message ID.");
  const auto input = codexInput(prompt,images);
  if (input.isEmpty()) return fail("Could not prepare the markup screenshot.");
  Codex server;
  if (updates.isCanceled()) return;
  const auto receipt = server.request("thread/queue/add",{{"threadId",id},{"input",input},{"clientUserMessageId",clientId}})
                           ["queuedSubmission"].toObject();
  const auto queueId = receipt["id"].toString();
  if (queueId.isEmpty() || receipt["clientUserMessageId"]!=clientId)
    return fail("Codex has this chat open. Delivery could not be confirmed. Check its queue before resending. " + server.error);

  QElapsedTimer clock;
  clock.start();
  bool pickedUp = false;
  QSet<QString> delivered;
  updates.setProgressRange(0,2);
  updates.setProgressValueAndText(1,"Queued in Codex…");
  while (!updates.isCanceled()) {
    const auto page = server.request("thread/turns/list",{{"threadId",id},{"limit",12},{"itemsView","summary"},{"deferImages",true}});
    if (!server.error.isEmpty() || !page["data"].isArray())
      return fail("Message queued. Check Codex for the reply. " + server.error);
    for (const auto& turn : page["data"].toArray()) {
      const auto row = turn.toObject();
      // Match the persisted input, even if another turn finishes while
      // this message waits. Only deliver new items after that input.
      const auto items = row["items"].toArray();
      qsizetype first = 0;
      while (first<items.size()) {
        const auto item = items[first].toObject();
        if (item["type"]=="userMessage" && item["clientId"]==clientId) break;
        ++first;
      }
      if (first==items.size()) continue;
      if (!pickedUp) updates.setProgressValueAndText(2,"Working in Codex…");
      pickedUp = true;
      result.messages.clear();
      for (auto i=first+1; i<items.size(); ++i) {
        const auto item = items[i].toObject();
        const auto key = item["id"].toString();
        if (item["type"]!="agentMessage" || delivered.contains(key) || item["text"].toString().isEmpty()) continue;
        delivered.insert(key);
        result.messages.append({false,item["text"].toString(),key});
      }
      if (!result.messages.isEmpty()) updates.addResult(result);
      if (!unfinished(row)) {
        if (row["status"]=="failed") fail("Codex failed. " + row["error"].toObject()["message"].toString());
        else if (row["status"]=="interrupted") fail("Stopped in Codex.");
        return;
      }
      break;
    }
    if (clock.elapsed() > (pickedUp ? 1800000 : 90000))
      return fail(pickedUp ? "Check Codex for progress on this turn." : "Still queued. Check the message in Codex before resending.");
    for (int i=0; i<20 && !updates.isCanceled(); ++i) QThread::msleep(100);
  }
  if (!pickedUp) server.request("thread/queue/delete",{{"threadId",id},{"queuedSubmissionId",queueId}});
}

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
  const qint64 tail = includeMessages ? f.size() : 65536;
  QString first;
  while (!f.atEnd()) {
    if (f.pos() > 32768 && f.size() - f.pos() > tail) {
      f.seek(f.size() - tail);
      f.readLine();
    }
    const auto row = QJsonDocument::fromJson(f.readLine()).object();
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
    if (includeMessages) append(c, mine, text, {{"id",row["uuid"]},{"content",msg["content"]}});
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
