#include "relay.h"

#include <QCoreApplication>
#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTcpServer>
#include <QUrlQuery>
#include <QUuid>

#include "mainwindow.h"
#include "selectors.h"
#include "flex.h"
#include "kicad.h"
#include "lint.h"
#include <QHttpServerConfiguration>
#include "stepcheck.h"
#include "viewer.h"

using cad::json;

namespace {

QJsonObject toQt(const json& j) { return QJsonDocument::fromJson(QByteArray::fromStdString(j.dump())).object(); }
json fromQt(const QByteArray& body) {
  try { return json::parse(body.toStdString()); } catch (...) { return json(); }
}
QString s(const std::string& v) { return QString::fromStdString(v); }

QString fmt(double v) { return QString::number(v, 'g', 6); }

// Saved models: Documents/CAD Markup/<name>.cad.json, plus saved.json with a note per name
// (what it is, where it came from) so any chat can find it again later.
json readIndex() {
  QFile f(MainWindow::libraryDir() + "/saved.json");
  if (!f.open(QIODevice::ReadOnly)) return json::object();
  try { json j = json::parse(f.readAll().toStdString()); return j.is_object() ? j : json::object(); } catch (...) { return json::object(); }
}
void writeIndex(const json& index) {
  QFile f(MainWindow::libraryDir() + "/saved.json");
  if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(QByteArray::fromStdString(index.dump(2) + "\n"));
}
QString safeName(QString n) {
  n = n.trimmed();
  n.replace(QRegularExpression(R"([<>:"/\\|?*\x00-\x1f])"), "-");
  return n.left(100);
}
// A saved model by name: exact (any case), else the only one whose name contains it.
QString findSaved(const QString& name, QString* err) {
  QDir dir(MainWindow::libraryDir());
  QStringList names;
  for (const QFileInfo& fi : dir.entryInfoList({"*.cad.json"}, QDir::Files)) names << fi.fileName().chopped(9);
  for (const QString& n : names) if (n.compare(name, Qt::CaseInsensitive) == 0) return dir.filePath(n + ".cad.json");
  QStringList hits;
  for (const QString& n : names) if (n.contains(name, Qt::CaseInsensitive)) hits << n;
  if (hits.size() == 1) return dir.filePath(hits[0] + ".cad.json");
  *err = hits.isEmpty() ? "No saved model called \"" + name + "\". Saved: " + (names.isEmpty() ? "none" : names.join(", "))
                        : "More than one saved model matches \"" + name + "\": " + hits.join(", ");
  return {};
}

const char* kInstructions =
    "These tools are the CAD Markup desktop app: a parametric CAD model (a .cad.json feature tree, mm, Z up) "
    "that the user sees and edits in the app. Read the model with cad_read, change it only with cad_edit "
    "(every edit goes through the app's undo stack and is shown to the user), check rules with cad_select. "
    "If the user talks to you from the app, answer with cad_reply and call cad_listen again when you are done. "
    "Call cad_read with what=\"playbook\" before your first edit: it has the modeling rules and the feature format.";

}  // namespace

Relay::Relay(MainWindow* win) : QObject(win), win_(win) {}
Relay::~Relay() = default;

QString Relay::playbook() {
  QFile f(":/ai/modeling-playbook.md");
  return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

QString Relay::mcpUrl(const QString& chatId) const {
  return QString("http://127.0.0.1:%1/mcp%2").arg(port_).arg(chatId.isEmpty() ? "" : "?chat=" + chatId);
}

// A Desktop-owned Codex thread cannot inherit Markup's per-process MCP
// configuration. This one-shot client uses the same authenticated MCP route.
// Usage: echo '{}' | cadmarkup --cad-call PID CHAT_UUID cad_read
int Relay::runClient(const QStringList& args) {
  auto fail = [](const char* message) { fprintf(stderr,"%s\n",message); return 1; };
  if (args.size()!=3 || QUuid(args[1]).isNull()) return fail("Expected PID, chat UUID and tool.");
  const auto dir = qEnvironmentVariable("CAD_MARKUP_PROFILE",QDir::homePath()+"/.cad-markup");
  QFile file(dir+"/desktop.json");
  if (!file.open(QIODevice::ReadOnly)) return fail("Open CAD Markup first.");
  const auto info = QJsonDocument::fromJson(file.readAll()).object();
  const int port = info["port"].toInt();
  const auto token = info["token"].toString();
  if (port<4330 || port>=4340 || token.size()!=64 || args[0].toLongLong()<=0 ||
      args[0].toLongLong()!=info["pid"].toInteger())
    return fail("The original CAD Markup window is unavailable. Send a new message from Markup.");
  QFile input;
  if (!input.open(stdin,QIODevice::ReadOnly)) return fail("Provide JSON on stdin.");
  const auto params = QJsonDocument::fromJson(input.readAll());
  if (!params.isObject()) return fail("Expected a JSON object on stdin.");
  const bool list = args[2]=="tools";
  QJsonObject rpc{{"jsonrpc","2.0"},{"id",1},{"method",list?"tools/list":"tools/call"}};
  auto arguments=params.object();
  auto native=qEnvironmentVariable("CODEX_THREAD_ID");
  if ((args[2]=="cad_stage" || args[2]=="cad_edit") && !QUuid(native).isNull()) arguments["threadId"]=native;
  if (!list) rpc["params"] = QJsonObject{{"name",args[2]},{"arguments",arguments}};
  QNetworkAccessManager client;
  client.setProxy(QNetworkProxy::NoProxy);
  QNetworkRequest request(QUrl(QString("http://127.0.0.1:%1/mcp?chat=%2").arg(port).arg(QUuid(args[1]).toString(QUuid::WithoutBraces))));
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
  request.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
  request.setRawHeader("Authorization","Bearer "+token.toUtf8());
  request.setTransferTimeout(600000);
  auto* reply = client.post(request,QJsonDocument(rpc).toJson(QJsonDocument::Compact));
  QEventLoop loop;
  connect(reply,&QNetworkReply::finished,&loop,&QEventLoop::quit);
  loop.exec();
  const auto result = QJsonDocument::fromJson(reply->readAll()).object()["result"].toObject();
  if (reply->error() || result.isEmpty()) return fail("The CAD Markup window did not confirm the call.");
  const auto output = QJsonDocument(result).toJson(QJsonDocument::Compact);
  fwrite(output.constData(),1,output.size(),stdout);
  return result["isError"].toBool() ? 1 : 0;
}

bool Relay::start() {
  // The token stays the same across restarts, so a Claude config that includes it keeps working.
  // CAD_MARKUP_PROFILE: a separate folder for a second (test) instance, so it does not take
  // over the connection file of the app you use.
  QString dir = qEnvironmentVariableIsSet("CAD_MARKUP_PROFILE") ? qEnvironmentVariable("CAD_MARKUP_PROFILE") : QDir::homePath() + "/.cad-markup";
  QDir().mkpath(dir);
  QString file = dir + "/desktop.json";
  json prev;
  { QFile f(file); if (f.open(QIODevice::ReadOnly)) prev = fromQt(f.readAll()); }
  token_ = prev.is_object() && prev.contains("token") ? s(prev["token"].get<std::string>()) : QString();
  if (token_.size() != 64) {
    token_.clear();
    for (int i = 0; i < 4; ++i) token_ += QString("%1").arg(QRandomGenerator::system()->generate64(), 16, 16, QChar('0'));
  }

  http_.route("/mcp", QHttpServerRequest::Method::Post, [this](const QHttpServerRequest& req) { return handleMcp(req); });
  http_.route("/mcp", QHttpServerRequest::Method::Get, [](const QHttpServerRequest&) {
    return QHttpServerResponse(QHttpServerResponse::StatusCode::MethodNotAllowed);
  });
  http_.route("/api/ping", [this](const QHttpServerRequest& req) {
    if (!authorized(req)) return QHttpServerResponse(QHttpServerResponse::StatusCode::Forbidden);
    return QHttpServerResponse(toQt({{"app", "cad-markup-desktop"}, {"port", port_}}));
  });
  // A picture of the whole window (for checking the app; the AI uses cad_view).
  http_.route("/api/screenshot", [this](const QHttpServerRequest& req) {
    if (!authorized(req)) return QHttpServerResponse(QHttpServerResponse::StatusCode::Forbidden);
    QByteArray png;
    QBuffer buf(&png);
    win_->screenshot().save(&buf, "PNG");
    return QHttpServerResponse("image/png", png);
  });
  // The cad-markup MCP server (server.mjs) forwards its cad_* tools here.
  http_.route("/api/tool", QHttpServerRequest::Method::Post, [this](const QHttpServerRequest& req) -> QFuture<QHttpServerResponse> {
    if (!authorized(req)) return QtFuture::makeReadyValueFuture(QHttpServerResponse(QHttpServerResponse::StatusCode::Forbidden));
    json b = fromQt(req.body());
    if (!b.is_object()) return QtFuture::makeReadyValueFuture(QHttpServerResponse(QHttpServerResponse::StatusCode::BadRequest));
    QString sid = s(b.value("session", "bridge"));
    auto& session = touch(sid, s(b.value("name", "Claude session")));
    if (session.kind=="bridge") {
      const auto reported = [&b](const char* key) {
        return b.contains(key) && b[key].is_string() ? s(b[key].get<std::string>()).simplified().left(96) : QString();
      };
      const auto provider=reported("provider"), model=reported("model"), effort=reported("effort");
      if (provider!=session.provider || model!=session.model || effort!=session.effort) {
        session.provider=provider;
        session.model=model;
        session.effort=effort;
        emit sessionsChanged();
      }
    }
    return callTool(sid, s(b.value("tool", "")), b.value("args", json::object())).then(this, [](const json& r) {
      return QHttpServerResponse(toQt(r));
    });
  });

  tcp_ = new QTcpServer(this);
  for (int p = 4330; p < 4340; ++p) {
    if (tcp_->listen(QHostAddress::LocalHost, quint16(p))) { port_ = p; break; }
  }
  // A tool call can take minutes (a KiCad board exports and loads in the background); Qt closes
  // a connection that sends nothing for 15 s by default, which dropped those replies.
  QHttpServerConfiguration config;
  config.setKeepAliveTimeout(std::chrono::hours(1));
  http_.setConfiguration(config);
  if (!port_ || !http_.bind(tcp_)) return false;

  json info = {{"app", "cad-markup-desktop"}, {"port", port_}, {"token", token_.toStdString()}, {"pid", QCoreApplication::applicationPid()},
               {"mcp", mcpUrl().toStdString()}};
  QFile f(file);
  if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(QByteArray::fromStdString(info.dump(2)));
  return true;
}

bool Relay::authorized(const QHttpServerRequest& req) const {
  const QHttpHeaders& h = req.headers();
  QByteArray host = h.value("host").toByteArray();
  if (!host.startsWith("127.0.0.1") && !host.startsWith("localhost")) return false;  // DNS rebinding
  QByteArray origin = h.value("origin").toByteArray();
  if (!origin.isEmpty() && !origin.startsWith("http://127.0.0.1") && !origin.startsWith("http://localhost")) return false;
  QByteArray auth = h.value("authorization").toByteArray();
  QByteArray tok = auth.startsWith("Bearer ") ? auth.mid(7) : h.value("x-cad-markup-token").toByteArray();
  return !token_.isEmpty() && tok == token_.toUtf8();
}

QHttpServerResponse Relay::rpcError(const json& id, int code, const QString& msg) {
  return QHttpServerResponse(toQt({{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", msg.toStdString()}}}}));
}

// Streamable-HTTP MCP, JSON responses only (no server-sent events needed for these tools).
QFuture<QHttpServerResponse> Relay::handleMcp(const QHttpServerRequest& req) {
  auto ready = [](QHttpServerResponse r) { return QtFuture::makeReadyValueFuture(std::move(r)); };
  if (!authorized(req)) return ready(QHttpServerResponse(QHttpServerResponse::StatusCode::Forbidden));
  json msg = fromQt(req.body());
  if (!msg.is_object()) return ready(rpcError(nullptr, -32700, "parse error"));
  json id = msg.value("id", json());
  std::string method = msg.value("method", "");
  if (id.is_null()) return ready(QHttpServerResponse(QHttpServerResponse::StatusCode::Accepted));  // notification

  QString chat = QUrlQuery(req.url()).queryItemValue("chat");
  QString sid = chat.isEmpty() ? QString::fromUtf8(req.headers().value("mcp-session-id").toByteArray()) : chat;

  if (method == "initialize") {
    json p = msg.value("params", json::object());
    if (sid.isEmpty()) sid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    std::string client = p.value("clientInfo", json::object()).value("name", "Claude session");
    RelaySession& sess = touch(sid, chat.isEmpty() ? (client == "claude-code" ? "Claude session" : s(client)) : QString(), chat.isEmpty() ? "bridge" : "app");
    (void)sess;
    json result = {{"protocolVersion", p.value("protocolVersion", "2025-06-18")},
                   {"capabilities", {{"tools", {{"listChanged", false}}}}},
                   {"serverInfo", {{"name", "cad-markup-desktop"}, {"version", CADMARKUP_VERSION}}},
                   {"instructions", kInstructions}};
    QHttpServerResponse r(toQt({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}}));
    QHttpHeaders h = r.headers();
    h.append("Mcp-Session-Id", sid.toUtf8());
    r.setHeaders(std::move(h));
    return ready(std::move(r));
  }
  if (sid.isEmpty()) sid = "anonymous";
  touch(sid, {}, chat.isEmpty() ? "bridge" : "app");
  if (method == "ping") return ready(QHttpServerResponse(toQt({{"jsonrpc", "2.0"}, {"id", id}, {"result", json::object()}})));
  if (method == "tools/list") return ready(QHttpServerResponse(toQt({{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"tools", toolList()}}}})));
  if (method == "tools/call") {
    json p = msg.value("params", json::object());
    return callTool(sid, s(p.value("name", "")), p.value("arguments", json::object())).then(this, [id](const json& r) {
      json content = json::array({{{"type", "text"}, {"text", r.value("text", "")}}});
      if (r.contains("image")) content.push_back({{"type", "image"}, {"data", r["image"]}, {"mimeType", "image/png"}});
      json result = {{"content", content}, {"isError", r.value("isError", false)}};
      return QHttpServerResponse(toQt({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}}));
    });
  }
  return ready(rpcError(id, -32601, "method not found: " + s(method)));
}

json Relay::toolList() {
  static const json tools = json::parse(R"TOOLS([
 {
  "name": "cad_listen",
  "description": "Wait for the user's next message from the CAD Markup app (with what they selected and the model's state). Returns after timeout_seconds with no message if they say nothing; call it again to keep listening.",
  "inputSchema": {
   "type": "object",
   "properties": {
    "timeout_seconds": {
     "type": "integer",
     "minimum": 5,
     "maximum": 600
    }
   }
  }
 },
 {
  "name": "cad_reply",
  "description": "Say something to the user in the app's chat sidebar (markdown). Use it for your answer and for short progress notes.",
  "inputSchema": {
   "type": "object",
   "properties": {
    "text": {
     "type": "string"
    }
   },
   "required": [
    "text"
   ]
  }
 },
 {
  "name":"cad_status","description":"Compact open file, version, unsaved state, readiness and background progress.","inputSchema":{"type":"object","properties":{}}
 },
 {
  "name":"cad_stage","description":"Prepare a related .cad.json in the background. Pass version and file from cad_status as version and base. Auto-publish after checks unless publish=false. Pass the actual Desktop threadId when editing from Desktop.","inputSchema":{"type":"object","properties":{"path":{"type":"string"},"base":{"type":"string"},"version":{"type":"integer"},"publish":{"type":"boolean"},"threadId":{"type":"string"}},"required":["path","base","version"]}
 },
 {
  "name":"cad_validate","description":"Wait for a staged job and return its compact validation result.","inputSchema":{"type":"object","properties":{"job":{"type":"string"}},"required":["job"]}
 },
 {
  "name":"cad_publish","description":"Switch to the checked model if still current and clean.","inputSchema":{"type":"object","properties":{"job":{"type":"string"}},"required":["job"]}
 },
 {
  "name": "cad_read",
  "description": "Read the model. what=summary (default: features in order with status and errors, parameters, volume, selection), document (the full .cad.json), feature (one feature's JSON + status; give id), playbook (modeling rules and the feature format), saved (the models the user saved, by name, with notes; open one with cad_open).",
  "inputSchema": {
   "type": "object",
   "properties": {
    "what": {
     "type": "string",
     "enum": [
      "summary",
      "document",
      "feature",
      "playbook",
      "saved"
     ]
    },
    "id": {
     "type": "string"
    }
   }
  }
 },
 {
  "name": "cad_edit",
  "description": "Change the model with document operations; they are applied together (all or nothing), go on the app's undo stack as part of this turn, and the model is rebuilt. Returns the rebuild report: fix any error it shows before you reply. Ops:\n{\"op\":\"set\",\"id\":\"f3\",\"path\":\"r\",\"value\":3} (nested path like entities.0.width; value null removes; name and suppressed are paths too)\n{\"op\":\"insert\",\"feature\":{...},\"after\":\"f5\"} (after null = first, omitted = last)\n{\"op\":\"delete\",\"id\":\"f7\"}  {\"op\":\"move\",\"id\":\"f7\",\"after\":\"f2\"}\n{\"op\":\"param\",\"name\":\"w\",\"value\":60} (value null deletes)  {\"op\":\"rollback\",\"id\":null}\nAn import feature's file may be a KiCad board (.kicad_pcb): KiCad exports it to STEP (colors, tracks, pads, silkscreen) and the feature keeps the board as \"source\". To add a board as its own part, cad_open its path instead.",
  "inputSchema": {
   "type": "object",
   "properties": {
    "threadId": {"type":"string","description":"Editing Desktop thread ID, if available"},
    "ops": {
     "type": "array",
     "items": {
      "type": "object",
      "description": "One edit: {op: set|insert|delete|move|param|rollback|meta (key design), ...}"
     }
    },
    "summary": {
     "type": "string",
     "description": "short label for the undo history, e.g. 'Thicker wall'"
    }
   },
   "required": [
    "ops"
   ]
  }
 },
 {
  "name": "cad_select",
  "description": "Test a face or edge selector (the rules fillet/chamfer/shell/sketch planes use) on the current model: lists what it matches (with the faces' bounding box in mm) and highlights it in the app. Keys include feature/type/normal/parallel/axis/radius/at/all/ids, plus near (nearest item to each [x,y,z] point), tol (near distance, default 0.5 mm), and exclude (subtract a selector). Keep user-made near/exclude parts when changing rules. {\"component\": \"J1\"} picks an imported component (a KiCad footprint) by reference: use it to find where a connector, button or mounting hole is.",
  "inputSchema": {
   "type": "object",
   "properties": {
    "selector": {
     "description": "selector object or array of them"
    },
    "kind": {
     "type": "string",
     "enum": [
      "faces",
      "edges"
     ]
    }
   },
   "required": [
    "selector",
    "kind"
   ]
  }
 },
 {
  "name": "cad_flex",
  "description": "Flex test: push parameters to their ends, rebuild each case, and report what breaks (features that fail, parts that start to overlap). Check meaningful changes using design ranges. ranges: {\"name\": [low, high]}; use part.name for local drivers. Defaults honor design ranges, integer counts and fixed exclusions.",
  "inputSchema": {"type": "object", "properties": {"ranges": {"type": "object", "description": "parameter -> [low, high]"}}}
 },
 {
  "name": "cad_view",
  "description": "See the 3D view as an image (what the user sees, or from a standard view). Use it to check a result visually.",
  "inputSchema": {"type": "object", "properties": {"view": {"type": "string", "enum": ["iso", "front", "back", "left", "right", "top", "bottom"]}, "width": {"type": "integer"}, "height": {"type": "integer"}}}
 },
 {
  "name": "cad_save",
  "description": "Save the model open in the app under a name, when the user asks to save it (e.g. \"save this as dive computer case\"). Saving again under the same name updates it. Any later chat can find it with cad_read what=saved and open it with cad_open.",
  "inputSchema": {"type": "object", "properties": {
   "name": {"type": "string", "description": "short, clear name, e.g. 'Dive computer case'"},
   "note": {"type": "string", "description": "what it is and where it came from (repo, branch, script, version), so it can be found and rebuilt later"}},
   "required": ["name"]}
 },
 {
  "name": "cad_open",
  "description": "Open a saved model in the app by name (from cad_read what=saved; a unique part of the name is enough), or any .cad.json / .step / .stl / .kicad_pcb by path (a STEP or STL is imported into the model open now; a KiCad board becomes a new part named after it, in KiCad's colors, with tracks, pads and silkscreen). Refuses if the open model has unsaved changes, unless discard=true.",
  "inputSchema": {"type": "object", "properties": {
   "name": {"type": "string"}, "path": {"type": "string"}, "discard": {"type": "boolean"}}}
 },
 {
  "name":"cad_open_bambu",
  "description":"On request open one part in Bambu Studio for manual slicing. Use an exact assembly part ID or omit part for the current selection or standalone model. Never slices or prints.",
  "inputSchema":{"type":"object","properties":{"part":{"type":"string","minLength":1}},"additionalProperties":false}
 },
 {
  "name": "cad_export_step",
  "description": "Export the current solid to a STEP file (mm).",
  "inputSchema": {
   "type": "object",
   "properties": {
    "path": {
     "type": "string"
    }
   },
   "required": [
    "path"
   ]
  }
 }
])TOOLS");
  return tools;
}

RelaySession& Relay::touch(const QString& id, const QString& name, const QString& kind) {
  RelaySession& s = sessions_[id];
  bool isNew = s.id.isEmpty();
  s.id = id;
  if (!name.isEmpty()) s.name = name;
  if (s.name.isEmpty()) s.name = kind == "app" ? "Claude (app)" : "Claude session";
  if (isNew) s.kind = kind;
  s.lastSeen = QDateTime::currentMSecsSinceEpoch();
  if (isNew) emit sessionsChanged();
  return s;
}

RelaySession* Relay::session(const QString& id) {
  auto it = sessions_.find(id);
  return it == sessions_.end() ? nullptr : &it->second;
}

std::vector<RelaySession*> Relay::sessions() {
  std::vector<RelaySession*> out;
  qint64 now = QDateTime::currentMSecsSinceEpoch();
  for (auto& [id, s] : sessions_) {
    if (s.kind == "bridge" && !s.listening && !s.working && now - s.lastSeen > 15 * 60 * 1000) continue;
    out.push_back(&s);
  }
  return out;
}

QString Relay::newTurn() {
  turn_ = QString::number(++turnCount_);
  win_->model()->history().closeGroup();
  return turn_;
}

json Relay::done(const QString& text, bool error) const { return {{"text", text.toStdString()}, {"isError", error}}; }

QString Relay::pngBase64(const QImage& img) {
  QByteArray png;
  QBuffer buf(&png);
  img.save(&buf, "PNG");
  return QString::fromLatin1(png.toBase64());
}

QString Relay::summary() const { return summaryFor(QString(), false); }

QString Relay::focusPart() const {
  const json& doc = win_->model()->doc();
  if (!doc.contains("parts") || !doc["parts"].is_array() || doc["parts"].empty()) return QString();
  const std::string first = doc["parts"][0].value("id", "");
  auto partOf = [&](const std::string& id) -> std::string {
    for (const auto& f : doc["features"])
      if (f.value("id", "") == id) return f.value("part", first);
    for (const auto& p : doc["parts"])
      if (p.value("id", "") == id) return id;  // a whole part picked
    return "";
  };
  for (const auto& pick : win_->selectionJson()) {
    const std::string part = partOf(pick.value("feature", ""));
    if (!part.empty()) return s(part);
  }
  for (const auto& p : doc["parts"])
    if (s(p.value("id", "")) == lastEditPart_) return lastEditPart_;
  if (win_->treeScopeParts().size() == 1) return win_->treeScopeParts().first();  // one part opened in the tree
  return QString();
}

QString Relay::messageContext() const {
  const QString focus = focusPart();
  const auto& doc = win_->model()->doc();
  if (doc.contains("parts") && doc["parts"].size()>40) {
    QString out = QString("Large assembly %1 · %2 parts · version %3. Use cad_status for readiness, cad_read for details.")
        .arg(QFileInfo(win_->model()->path()).fileName()).arg(doc["parts"].size()).arg(win_->model()->version());
    if (!focus.isEmpty()) out += "\nFocus part: "+focus;
    out += "\nSelection: "+win_->selectionContext()+"\nTree: "+win_->treeScopePath();
    for (const auto& f : doc.at("features"))
      if (!focus.isEmpty() && f.value("part","")==focus.toStdString() && out.size()<3000) out+="\n"+s(f.dump()).left(800);
    return out;
  }
  QString out = summaryFor(focus, true);
  if (!lastEditReport_.isEmpty()) out += "\nLast edit's result: " + lastEditReport_;
  return out;
}

QString Relay::summaryFor(const QString& focus, bool full) const {
  AppModel* m = win_->model();
  const json& doc = m->doc();
  BuildPtr b = m->last();
  QStringList out;
  QString file = m->path().isEmpty() ? "an unsaved model" : QFileInfo(m->path()).fileName();
  if (b && b->body) {
    out << QString("Model: %1 · volume %2 mm³ · bounding box (%3, %4, %5) to (%6, %7, %8) mm · %9 faces")
               .arg(file).arg(fmt(b->volume)).arg(fmt(b->bbox[0].x)).arg(fmt(b->bbox[0].y)).arg(fmt(b->bbox[0].z))
               .arg(fmt(b->bbox[1].x)).arg(fmt(b->bbox[1].y)).arg(fmt(b->bbox[1].z)).arg(b->faceCount);
  } else {
    out << "Model: " + file + " (no solid yet)";
  }
  if (b && !b->error.isEmpty()) out << "Document error: " + b->error;
  if (!win_->treeScopePath().isEmpty())  // what the user has open in the tree: likely what they mean
    out << "The user has opened " + win_->treeScopePath() + " in the feature tree (parts in it: " + win_->treeScopeParts().join(", ") +
               "). Work there unless they say otherwise.";
  QStringList params;
  std::map<std::string, std::set<std::string>> users;  // shared parameter -> parts using it
  try {
    users = cad::parameterUsers(cad::parseDocument(doc.dump()));
  } catch (const std::exception&) {
  }
  for (auto it = doc["parameters"].begin(); it != doc["parameters"].end(); ++it) {
    QString v = it.value().is_string() ? s(it.value().get<std::string>()) : s(it.value().dump());
    if (b && it.value().is_string() && b->params.count(it.key())) v += " = " + fmt(b->params.at(it.key()));
    auto u = users.find(it.key());
    if (u != users.end()) {
      QStringList parts;
      for (const auto& p : u->second) parts << s(p);
      v += " [" + (parts.isEmpty() ? QString("unused") : parts.join(", ")) + "]";
    }
    params << s(it.key()) + "=" + v;
  }
  out << (users.empty() ? "Parameters: " : "Shared parameters [the parts each one affects]: ") +
             (params.isEmpty() ? QString("(none)") : params.join(", "));
  const bool hasParts = doc.contains("parts") && doc["parts"].is_array() && !doc["parts"].empty();
  if (hasParts) {
    out << "Parts (an assembly: each part's features build its own solid, which is then placed; features without \"part\" belong to the first):";
    for (const auto& p : doc["parts"]) {
      QString line = QString("  %1 · \"%2\"").arg(s(p.value("id", "")), s(p.value("name", p.value("id", ""))));
      if (p.value("skeleton", false)) line += " · skeleton: sketches only, every part may build on them";
      if (p.contains("in")) line += " · in " + s(p.value("in", "")) + " (placed in its coordinates)";
      if (p.contains("instance_of")) line += " · instance of " + s(p.value("instance_of", "")) + " (no features of its own)";
      if (p.contains("at")) line += " · at " + s(p["at"].dump());
      if (p.contains("rotate")) line += " · rotate " + s(p["rotate"].dump());
      if (p.contains("parameters") && p["parameters"].is_object() && !p["parameters"].empty()) {
        QStringList own;
        for (auto it = p["parameters"].begin(); it != p["parameters"].end(); ++it)
          own << s(it.key()) + "=" + (it.value().is_string() ? s(it.value().get<std::string>()) : s(it.value().dump()));
        line += " · own parameters (set with {op: \"param\", part, name, value}): " + own.join(", ");
      }
      if (b)
        for (const auto& pr : b->parts)
          if (pr.id == p.value("id", "")) {
            line += QString(" · %1 mm³").arg(fmt(pr.volume));
            if (!pr.rev.empty()) line += " · rev " + s(pr.rev) + (pr.modified ? " (modified since released)" : "");
            if (pr.dof >= 0) line += " · mates: " + s(pr.motion);
            else if (pr.fixed && !b->mates.empty()) line += " · fixed";
            if (!pr.error.empty()) line += " · ERROR: " + s(pr.error);
          }
      out << line;
    }
  }
  // Full feature JSON for the part being worked on (or the whole single-part model), unless it is
  // very large; other parts get one line each.
  const QString firstPart = hasParts ? s(doc["parts"][0].value("id", "")) : QString();
  const bool focused = full && hasParts && !focus.isEmpty();
  bool withJson = full && (!hasParts || focused);
  if (withJson) {
    size_t size = 0;
    for (const auto& f : doc["features"])
      if (!focused || s(f.value("part", firstPart.toStdString())) == focus) size += f.dump().size();
    if (size > 40000) withJson = false;
  }
  out << (focused ? "Features of part " + focus + " (numbered as in the app's feature tree; ids are permanent; full JSON below each):"
                  : QString("Features (numbered as in the app's feature tree; ids are permanent") + (withJson ? "; full JSON below each):" : "):"));
  std::map<QString, QStringList> otherIds;
  std::map<QString, int> otherErrors;
  int number = 0;
  for (const auto& f : doc["features"]) {
    QString id = s(f.value("id", ""));
    if (focused) {
      const QString part = s(f.value("part", firstPart.toStdString()));
      if (part != focus) {
        ++number;
        otherIds[part] << id;
        if (const cad::FeatureStatus* st = b ? b->status(id.toStdString()) : nullptr)
          if (st->status == "error") ++otherErrors[part];
        continue;
      }
    }
    QString line = QString("  #%1 %2 · %3 · \"%4\"").arg(++number).arg(id, s(f.value("type", "")), s(f.value("name", f.value("id", ""))));
    if (f.contains("folder") && f["folder"].is_string()) line += " · folder \"" + s(f["folder"].get<std::string>()) + "\"";
    if (hasParts) line += " · part " + s(f.value("part", doc["parts"][0].value("id", "")));
    if (f.value("suppressed", false)) line += " · suppressed";
    if (const cad::FeatureStatus* st = b ? b->status(id.toStdString()) : nullptr) {
      if (st->status == "error") line += " · ERROR: " + s(st->message) + (st->suggestion.empty() ? "" : " → " + s(st->suggestion));
      else if (st->status == "skipped") line += " · skipped";
      if (!st->warning.empty()) line += " · warning: " + s(st->warning);
    }
    out << line;
    if (withJson) out << "    " + s(f.dump());
  }
  for (const auto& [part, ids] : otherIds)
    out << QString("Part %1: %2 feature(s) (%3)%4; read them with cad_read what=feature when needed")
               .arg(part).arg(ids.size())
               .arg(ids.size() > 6 ? ids.mid(0, 3).join(", ") + ", ... " + ids.back() : ids.join(", "))
               .arg(otherErrors[part] ? QString(", %1 failing").arg(otherErrors[part]) : QString());
  if (doc.contains("rollback")) out << "Rolled back after: " + s(doc["rollback"].get<std::string>());
  if (doc.contains("meshes") && doc["meshes"].is_array() && !doc["meshes"].empty()) {
    out << "Reference meshes (shown for markup; not editable, not part of the solid):";
    for (const auto& m : doc["meshes"]) out << QString("  %1 · \"%2\" · %3").arg(s(m.value("id", "")), s(m.value("name", "")), s(m.value("file", "")));
  }
  const auto drivers=win_->designDrivers();
  if (!drivers.isEmpty()) out<<"Editable under Design Parameters: "+drivers.join(", ");
  if (doc.contains("design")) out<<"Design settings: "+s(doc["design"].dump());
  if (auto b=win_->model()->last(); b && !b->designChecks.empty()) out<<"Measured design checks: "+s(b->designChecks.dump());
  const QStringList hints = lint();
  if (!hints.isEmpty()) out << "Model lint (review new findings, suggestions are optional):\n" + hints.join("\n");
  QString sel = win_->selectionContext();
  if (!sel.isEmpty()) out << "The user has selected: " + sel;
  return out.join("\n");
}

QStringList Relay::lint() const {
  QStringList out;
  try {
    for (const auto& i : cad::lintDocument(cad::parseDocument(win_->model()->doc().dump())))
      out << "- " + s(i.severity) + " " + s(i.feature) + " [" + s(i.rule) + "] " + s(i.message);
  } catch (const std::exception&) {
    // a document that does not parse is reported as a rebuild error instead
  }
  return out;
}

QFuture<json> Relay::listen(RelaySession& sess, int timeoutS) {
  if (sess.kind == "app") return QtFuture::makeReadyValueFuture(done("This session runs inside the app: the user's messages arrive as your normal messages, so there is nothing to wait for."));
  sess.listening = true;
  sess.working = false;
  emit sessionsChanged();
  if (!sess.inbox.empty()) {
    json m = sess.inbox.front();
    sess.inbox.erase(sess.inbox.begin());
    sess.listening = false;
    sess.working = true;
    emit sessionsChanged();
    return QtFuture::makeReadyValueFuture(m);
  }
  if (sess.waiter) { sess.waiter->addResult(done("Replaced by a newer cad_listen call.")); sess.waiter->finish(); }
  auto p = std::make_shared<QPromise<json>>();
  p->start();
  sess.waiter = p;
  sess.waitTimer = std::make_shared<QTimer>();
  sess.waitTimer->setSingleShot(true);
  QString id = sess.id;
  connect(sess.waitTimer.get(), &QTimer::timeout, this, [this, id]() {
    RelaySession* s = session(id);
    if (!s || !s->waiter) return;
    auto w = s->waiter;
    s->waiter.reset();
    s->listening = false;
    emit sessionsChanged();
    w->addResult(done("No message yet. Call cad_listen again to keep listening (stop when the user is done)."));
    w->finish();
  });
  sess.waitTimer->start(timeoutS * 1000);
  return p->future();
}

void Relay::deliver(const QString& sessionId, const json& message) {
  RelaySession* sess = session(sessionId);
  if (!sess) return;
  QString text = "Message from the user in the CAD Markup app:\n" + s(message.value("text", "")) +
                 "\n\n" + messageContext();
  if (!sess->playbookSent) {
    text += "\n\n--- Modeling playbook (read once) ---\n" + playbook();
    sess->playbookSent = true;
  }
  text += "\n\nAnswer with cad_reply. Then call cad_listen again to keep the conversation going.";
  json m = done(text);
  if (message.contains("image")) m["image"] = message["image"];  // the view with the user's marks
  if (sess->waiter) {
    auto w = sess->waiter;
    sess->waiter.reset();
    if (sess->waitTimer) sess->waitTimer->stop();
    sess->listening = false;
    sess->working = true;
    emit sessionsChanged();
    w->addResult(m);
    w->finish();
  } else {
    sess->inbox.push_back(m);
    emit sessionsChanged();
  }
}

// cad_edit with KiCad boards: exports them one after the other, then applies the edit with
// each board's STEP as the import's file and the board as its "source".
QFuture<json> Relay::exportBoards(const QString& sid, const QStringList& boards, const json& args) {
  auto p = std::make_shared<QPromise<json>>();
  p->start();
  auto steps = std::make_shared<QHash<QString, QString>>();
  auto next = std::make_shared<std::function<void(int)>>();
  *next = [this, sid, boards, args, p, steps, next](int i) {
    if (i == boards.size()) {
      json a = args;
      for (json& op : a["ops"]) {
        std::string kind = op.value("op", "");
        if (kind == "insert" && op.contains("feature") && steps->contains(s(op["feature"].value("file", "")))) {
          QString board = s(op["feature"]["file"].get<std::string>());
          op["feature"]["file"] = QDir::fromNativeSeparators(steps->value(board)).toStdString();
          op["feature"]["source"] = QDir::fromNativeSeparators(QFileInfo(board).absoluteFilePath()).toStdString();
        }
      }
      std::vector<json> extra;
      for (json& op : a["ops"]) {
        if (op.value("op", "") == "set" && op.value("path", "") == "file" && op["value"].is_string() &&
            steps->contains(s(op["value"].get<std::string>()))) {
          QString board = s(op["value"].get<std::string>());
          op["value"] = QDir::fromNativeSeparators(steps->value(board)).toStdString();
          extra.push_back({{"op", "set"}, {"id", op.value("id", "")}, {"path", "source"},
                           {"value", QDir::fromNativeSeparators(QFileInfo(board).absoluteFilePath()).toStdString()}});
        }
      }
      for (json& e : extra) a["ops"].push_back(e);
      callTool(sid, "cad_edit", a).then(this, [p](const json& r) { p->addResult(r); p->finish(); });
      QTimer::singleShot(0, this, [next]() { *next = nullptr; });  // ends the self-reference, after this call
      return;
    }
    const QString board = boards[i];
    emit step(sid, "Exporting " + QFileInfo(board).fileName() + " from KiCad…", false);
    kicad::exportStep(board, this, [this, sid, board, i, p, steps, next](kicad::Export e) {
      if (!e.error.isEmpty()) {
        emit step(sid, "Board not exported", true);
        p->addResult(done("Not applied (nothing changed): " + e.error, true));
        p->finish();
        QTimer::singleShot(0, this, [next]() { *next = nullptr; });  // ends the self-reference, after this call
        return;
      }
      steps->insert(board, e.step);
      (*next)(i + 1);
    });
  };
  (*next)(0);
  return p->future();
}

QFuture<json> Relay::callTool(const QString& sid, const QString& name, const json& args) {
  RelaySession& sess = touch(sid, {});
  AppModel* model = win_->model();
  auto ready = [](json j) { return QtFuture::makeReadyValueFuture(std::move(j)); };
  try {
    if (name=="cad_status" || name=="cad_stage" || name=="cad_validate" || name=="cad_publish")
      return revisionTool(sid,name,args);
    if (name == "cad_listen") return listen(sess, std::clamp(args.value("timeout_seconds", 300), 5, 600));
    if (name == "cad_reply") {
      emit reply(sid, s(args.value("text", "")));
      return ready(done("Shown in the app."));
    }
    if (name == "cad_read") {
      std::string what = args.value("what", "summary");
      if (what == "playbook") { sess.playbookSent = true; return ready(done(playbook())); }
      if (what == "saved") {
        json index = readIndex();
        QStringList out;
        for (const QFileInfo& fi : QDir(MainWindow::libraryDir()).entryInfoList({"*.cad.json"}, QDir::Files, QDir::Time)) {
          QString n = fi.fileName().chopped(9);
          json e = index.value(n.toStdString(), json::object());
          out << QString("- %1 · saved %2%3").arg(n, fi.lastModified().toString("yyyy-MM-dd HH:mm"),
                                                  e.contains("note") ? " · " + s(e["note"].get<std::string>()) : QString());
        }
        QString cur = model->path();
        return ready(done(out.isEmpty() ? "No saved models yet (folder " + QDir::toNativeSeparators(MainWindow::libraryDir()) + ")."
                                        : "Saved models, newest first (open with cad_open):\n" + out.join("\n") +
                                              (cur.isEmpty() ? QString() : "\nOpen now: " + QDir::toNativeSeparators(cur))));
      }
      if (what == "document") return ready(done(s(model->doc().dump(1))));
      if (what == "feature") {
        std::string id = args.value("id", "");
        for (const auto& f : model->doc()["features"]) {
          if (f.value("id", "") != id) continue;
          QString out = s(f.dump(1));
          BuildPtr b = model->last();
          if (const cad::FeatureStatus* st = b ? b->status(id) : nullptr) {
            out += "\nstatus: " + s(st->status);
            if (!st->message.empty()) out += "\nerror: " + s(st->message);
            if (!st->suggestion.empty()) out += "\nsuggestion: " + s(st->suggestion);
            if (!st->warning.empty()) out += "\nwarning: " + s(st->warning);
          }
          return ready(done(out));
        }
        return ready(done("No feature \"" + s(id) + "\".", true));
      }
      return ready(done(summary()));
    }
    if (name == "cad_edit") {
      if (!args.contains("ops") || !args["ops"].is_array()) return ready(done("cad_edit needs \"ops\": an array of operations.", true));
      std::vector<json> ops(args["ops"].begin(), args["ops"].end());
      // KiCad boards in import features: export them first (in the background), then run the
      // same edit with each board's STEP file and the board kept as "source".
      QStringList boards;
      for (const json& op : ops) {
        std::string kind = op.value("op", "");
        if (kind == "insert" && op.contains("feature") && op["feature"].value("type", "") == "import" &&
            kicad::isBoard(s(op["feature"].value("file", ""))))
          boards << s(op["feature"].value("file", ""));
        if (kind == "set" && op.value("path", "") == "file" && op.contains("value") && op["value"].is_string() &&
            kicad::isBoard(s(op["value"].get<std::string>())))
          boards << s(op["value"].get<std::string>());
      }
      boards.removeDuplicates();
      if (!boards.isEmpty()) return exportBoards(sid, boards, args);
      // STEP files this edit would load (a new import, a new file, or an import turned back on):
      // test them in a helper process first, since one that crashes the kernel closes the app.
      QStringList files;
      auto importFile = [&](const std::string& id) -> std::string {
        for (const auto& f : model->doc()["features"]) if (f.value("id", "") == id && f.value("type", "") == "import") return f.value("file", "");
        return "";
      };
      for (const json& op : ops) {
        std::string kind = op.value("op", "");
        if (kind == "insert" && op.contains("feature") && op["feature"].value("type", "") == "import") files << s(op["feature"].value("file", ""));
        if (kind == "set" && op.value("path", "") == "file" && op.contains("value") && op["value"].is_string() && !importFile(op.value("id", "")).empty())
          files << s(op["value"].get<std::string>());
        if (kind == "set" && op.value("path", "") == "suppressed" && !(op.contains("value") && op["value"] == true)) files << s(importFile(op.value("id", "")));
      }
      for (const QString& f : files) {
        QString bad = stepcheck::check(f);
        if (!bad.isEmpty()) {
          emit step(sid, "Import refused: " + QFileInfo(f).fileName(), true);
          return ready(done("Not applied (nothing changed): " + bad, true));
        }
      }
      QString label = "AI: " + s(args.value("summary", "edit"));
      QString group = "ai-" + (turn_.isEmpty() ? newTurn() : turn_) + "-" + sid;
      BuildPtr before = model->last();
      const QStringList lintBefore = lint();
      QString err = win_->edit(ops, label, group);
      // the part this edit worked on, for the next message's context
      for (const json& op : ops) {
        std::string part;
        if (op.contains("feature") && op["feature"].is_object()) part = op["feature"].value("part", "");
        for (const auto& f : model->doc()["features"])
          if (part.empty() && op.contains("id") && f.value("id", "") == op.value("id", "")) part = f.value("part", "");
        if (!part.empty()) lastEditPart_ = s(part);
      }
      if (!err.isEmpty()) {
        emit step(sid, "Edit refused: " + err, true);
        return ready(done("Not applied (nothing changed): " + err, true));
      }
      const cad::Change* change = model->history().nextUndo();
      win_->showAiChange(*change, before);
      emit edited(sid, group);
      return model->built().then(this, [this, lintBefore, sid, version=model->version(), desktop=s(args.value("threadId",""))](BuildPtr r) {
        QStringList out;
        int errors = 0;
        for (const auto& f : r->features) {
          if (f.status == "error") {
            ++errors;
            QString line = "- " + s(f.id) + " (" + s(f.name) + "): " + s(f.message);
            if (!f.suggestion.empty()) line += " → " + s(f.suggestion);
            if (f.fix.is_object()) line += " [fix: set " + s(f.fix["path"].get<std::string>()) + " = " + s(f.fix["value"].dump()) + "]";
            out << line;
          } else if (!f.warning.empty()) {
            out << "- " + s(f.id) + " warning: " + s(f.warning);
          }
        }
        for (const auto& part : r->parts) if (!part.error.empty()) { ++errors; out<<s(part.id)+" · "+s(part.error); }
        for (const auto& check : r->designChecks) {
          if (!check.value("ok",false)) ++errors;
          out<<"Design check: "+s(check.dump());
        }
        QString head = !r->error.isEmpty() ? "Rebuild failed: " + r->error
                       : errors ? QString("Applied, but %1 failure(s). Review the affected features and checks:").arg(errors)
                                : QString("Applied and rebuilt OK. Volume %1 mm³, %2 faces").arg(fmt(r->volume)).arg(r->faceCount) +
                                      // The box shows at once whether a sketch plane or extrude went the intended way.
                                      (r->body ? QString(", bounding box (%1, %2, %3) to (%4, %5, %6) mm.")
                                                     .arg(fmt(r->bbox[0].x)).arg(fmt(r->bbox[0].y)).arg(fmt(r->bbox[0].z))
                                                     .arg(fmt(r->bbox[1].x)).arg(fmt(r->bbox[1].y)).arg(fmt(r->bbox[1].z))
                                               : QString("."));
        QStringList hints;
        for (const QString& h : lint())
          if (!lintBefore.contains(h)) hints << h;
        if (!hints.isEmpty()) out << "New model lint (modeling-practice hints):" << hints;
        const QString report = head + (out.isEmpty() ? "" : "\n" + out.join("\n"));
        lastEditReport_ = report.left(2000);
        if (!errors && r->error.isEmpty() && r->version==version && version==win_->model()->version())
          emit editorChanged(sid,desktop);
        return done(report, errors > 0 || !r->error.isEmpty());
      });
    }
    if (name == "cad_select") {
      json sel = args.value("selector", json());
      bool edges = args.value("kind", "faces") == "edges";
      return model->onKernel<json>([sel, edges](cad::Kernel& k, BuildPtr b) -> json {
        if (!b || !b->body) return {{"error", "there is no solid yet"}};
        cad::State st;
        st.body = b->body;
        st.faceOwner = b->faceOwner;
        st.faceLook = b->faceLook;
        try {
          std::vector<int> ids = edges ? cad::selectEdges(k, st, sel, b->params) : cad::selectFaces(k, st, sel, b->params);
          json list = json::array();
          for (int i : ids) {
            json e = {{"index", i}};
            if (edges) {
              const cad::EdgeInfo& ei = k.edges(b->body)[i];
              e["type"] = ei.kind == cad::CurveKind::Line ? "line" : ei.kind == cad::CurveKind::Circle ? "circle" : "other";
              e["length"] = ei.length;
              if (ei.radius > 0) e["radius"] = ei.radius;
            } else {
              const cad::FaceInfo& fi = k.faces(b->body)[i];
              e["feature"] = size_t(i) < b->faceOwner.size() ? b->faceOwner[i] : "";
              if (size_t(i) < b->faceLook.size() && b->faceLook[i] && !b->faceLook[i]->component.empty())
                e["component"] = b->faceLook[i]->component;
              e["area"] = fi.area;
              if (fi.kind == cad::SurfaceKind::Plane) e["normal"] = {fi.normal.x, fi.normal.y, fi.normal.z};
              if (fi.radius > 0) e["radius"] = fi.radius;
            }
            list.push_back(e);
          }
          json out = {{"matches", list}};
          if (!edges && !ids.empty()) {  // where they are (a component's outline, say), in mm
            auto bb = k.faceBounds(b->body, ids);
            auto r1 = [](double v) { return std::round(v * 1000) / 1000; };
            out["bbox"] = {{"min", {r1(bb[0].x), r1(bb[0].y), r1(bb[0].z)}}, {"max", {r1(bb[1].x), r1(bb[1].y), r1(bb[1].z)}}};
          }
          return out;
        } catch (const cad::FeatureError& e) {
          return {{"error", std::string(e.what()) + (e.suggestion.empty() ? "" : " (" + e.suggestion + ")")}};
        }
      }).then(this, [this, sid, edges](const json& r) {
        if (r.contains("error")) return done(s(r["error"].get<std::string>()), true);
        QList<int> idx;
        for (const auto& m : r["matches"]) idx << m["index"].get<int>();
        if (edges) win_->viewer()->highlightFaces({}, idx);
        else win_->viewer()->highlightFaces(idx);
        emit step(sid, QString("Selected %1 %2").arg(idx.size()).arg(edges ? "edge(s)" : "face(s)"), false);
        QString box = r.contains("bbox") ? QString(" · bounding box %1 to %2 mm").arg(s(r["bbox"]["min"].dump()), s(r["bbox"]["max"].dump())) : QString();
        return done(QString("%1 match(es)%2: %3").arg(idx.size()).arg(box, s(r["matches"].dump())));
      });
    }
    if (name == "cad_flex") {
      std::map<std::string, std::pair<double, double>> ranges;
      if (args.contains("ranges") && args["ranges"].is_object())
        for (auto it = args["ranges"].begin(); it != args["ranges"].end(); ++it) {
          const json& r = it.value();
          if (!r.is_array() || r.size() != 2 || !r[0].is_number() || !r[1].is_number())
            return ready(done("cad_flex: each range must be [low, high] numbers (" + s(it.key()) + ")", true));
          ranges[it.key()] = {r[0].get<double>(), r[1].get<double>()};
        }
      emit step(sid, "Flex test", false);
      const std::string text = model->doc().dump();
      const auto folder=QFileInfo(model->path()).absolutePath().toStdString();
      return model->onKernel<json>([text, ranges, folder](cad::Kernel& k, BuildPtr) -> json {
        try {
          auto doc=cad::parseDocument(text);
          doc.baseDir=folder;
          return cad::flexJson(cad::flexTest(k, doc, ranges));
        } catch (const std::exception& e) {
          return {{"error", e.what()}};
        }
      }).then(this, [this](const json& r) {
        if (r.contains("error")) return done("Flex test failed: " + s(r["error"].get<std::string>()), true);
        QStringList out;
        int bad = 0;
        if (!r["checks"].empty()) out<<"Nominal checks: "+s(r["checks"].dump());
        for (const auto& c : r["cases"]) {
          if (c["ok"].get<bool>()) continue;
          ++bad;
          QString line = QString("- %1 = %2:").arg(s(c["parameter"].get<std::string>()), fmt(c["value"].get<double>()));
          if (c.contains("checks")) line+=" "+s(c["checks"].dump());
          if (c.contains("error")) line += " error: " + s(c["error"].get<std::string>());
          for (const auto& f : c.value("failed", json::array()))
            line += " " + s(f["id"].get<std::string>()) + " fails (" + s(f["message"].get<std::string>()) + ");";
          for (const auto& o : c.value("overlaps", json::array()))
            line += QString(" parts %1 and %2 overlap by %3 mm³;").arg(s(o["a"].get<std::string>()), s(o["b"].get<std::string>()), fmt(o["volume"].get<double>()));
          out << line;
        }
        QString head = bad ? QString("Flex test: %1 of %2 cases break:").arg(bad).arg(r["cases"].size())
                           : QString("Flex test: all %1 cases rebuild cleanly, no new overlaps.").arg(r["cases"].size());
        if (!r.value("ok",false) && !bad) head="Nominal verification failed.";
        else if (r["cases"].empty()) head="No independent drivers varied.";
        if (!r["nominal_failed"].empty()) out << "Already failing at the nominal values: " + s(r["nominal_failed"].dump());
        if (!r["nominal_overlaps"].empty()) out << "Parts overlapping at the nominal values (reported only when it grows): " + s(r["nominal_overlaps"].dump());
        return done(head + (out.isEmpty() ? "" : "\n" + out.join("\n")), !r.value("ok",false));
      });
    }
    if (name == "cad_view") {
      std::string view = args.value("view", "");
      if (!view.empty()) win_->viewer()->setView(s(view));
      QImage img = win_->viewer()->grabView(args.value("width", 900), args.value("height", 650));
      if (img.isNull()) return ready(done("The 3D view is not ready yet.", true));
      QByteArray png;
      QBuffer buf(&png);
      img.save(&buf, "PNG");
      json out = done(view.empty() ? "The 3D view as the user sees it." : "The 3D view from " + s(view) + ".");
      out["image"] = png.toBase64().toStdString();
      return ready(out);
    }
    if (name == "cad_save") {
      QString n = safeName(s(args.value("name", "")));
      if (n.isEmpty()) return ready(done("Give the model a name.", true));
      QDir().mkpath(MainWindow::libraryDir());
      QString path = MainWindow::libraryDir() + "/" + n + ".cad.json";
      if (!win_->saveTo(path)) return ready(done("Could not write " + QDir::toNativeSeparators(path), true));
      json index = readIndex();
      json e = index.value(n.toStdString(), json::object());
      if (args.contains("note") && args["note"].is_string()) e["note"] = args["note"];
      e["saved"] = QDateTime::currentDateTime().toString(Qt::ISODate).toStdString();
      index[n.toStdString()] = e;
      writeIndex(index);
      emit step(sid, "Saved as \"" + n + "\"", false);
      return ready(done("Saved as \"" + n + "\" (" + QDir::toNativeSeparators(path) + "). Any chat can open it with cad_open."));
    }
    if (name == "cad_open") {
      QString path = s(args.value("path", ""));
      QString err;
      if (path.isEmpty()) path = findSaved(s(args.value("name", "")), &err);
      if (path.isEmpty()) return ready(done(err.isEmpty() ? "Give a name or a path." : err, true));
      if (!QFileInfo::exists(path)) return ready(done("No file " + path, true));
      if (kicad::isBoard(path)) {
        emit step(sid, "Exporting " + QFileInfo(path).fileName() + " from KiCad…", false);
        auto p = std::make_shared<QPromise<json>>();
        p->start();
        win_->importBoard(path, [this, p, sid, path, model](const QString& err) {
          if (!err.isEmpty()) {
            emit step(sid, "Board not imported", true);
            p->addResult(done(err, true));
            p->finish();
            return;
          }
          emit step(sid, "Imported " + QFileInfo(path).fileName(), false);
          model->built().then(this, [this, p, path](BuildPtr) {
            p->addResult(done("Imported the KiCad board " + QDir::toNativeSeparators(path) + " as a new part.\n\n" + summary()));
            p->finish();
          });
        });
        return p->future();
      }
      const bool replaces = !QRegularExpression(R"(\.(step|stp|stl)$)", QRegularExpression::CaseInsensitiveOption).match(path).hasMatch();
      if (replaces && model->dirty() && !args.value("discard", false))
        return ready(done("The model open now has unsaved changes. cad_save it first (if the user wants to keep it), "
                          "or call cad_open again with discard=true.", true));
      if (!win_->openFile(path)) {
        QStringList w = win_->importWarnings();
        return ready(done(w.isEmpty() ? "Could not open " + QDir::toNativeSeparators(path) + " (not a valid model?)" : w.join("\n"), true));
      }
      emit step(sid, "Opened " + QFileInfo(path).fileName(), false);
      QString head = "Opened " + QDir::toNativeSeparators(path) + ".\n";
      if (QStringList w = win_->importWarnings(); !w.isEmpty()) head += "Warning: " + w.join("\n") + "\n";
      return model->built().then(this, [this, head](BuildPtr) { return done(head + "\n" + summary()); });  // after the rebuild
    }
    if (name == "cad_open_bambu") {
      const auto part=s(args.value("part",""));
      if (args.size() > (args.contains("part") ? 1u : 0u) || (args.contains("part") && part.trimmed().isEmpty()))
        return ready(done("Pass only an exact part ID, or omit part for the selection.",true));
      return win_->openInBambu(part).then(this,[this,sid](const MainWindow::BambuResult& result){
        emit step(sid,result.message,!result.ok);
        return done(result.message,!result.ok);
      });
    }
    if (name == "cad_export_step") {
      QString path = s(args.value("path", ""));
      if (path.isEmpty()) return ready(done("give a path", true));
      QString base = QFileInfo(path).completeBaseName();
      return model->onKernel<QString>([path, base](cad::Kernel& k, BuildPtr b) -> QString {
        if (!b || !b->body) return "there is no solid yet";
        try { k.writeStep(b->body, path.toStdString(), base.toStdString()); return {}; }
        catch (const std::exception& e) { return e.what(); }
      }).then(this, [this, sid, path](const QString& err) {
        if (!err.isEmpty()) return done("Export failed: " + err, true);
        emit step(sid, "Exported " + path, false);
        return done("Exported " + path);
      });
    }
  } catch (const std::exception& e) {
    return ready(done(QString("Bad arguments for %1: %2").arg(name, e.what()), true));
  }
  return ready(done("Unknown tool " + name, true));
}
