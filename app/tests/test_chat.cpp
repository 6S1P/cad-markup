#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include "../src/claudeprocess.h"
#include "../src/providerchats.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QFile>

TEST_CASE("provider switches carry dialogue across the same chat only") {
  ClaudeProcess chat("a", "Part", ".", false);
  chat.setModel("auto");
  CHECK(chat.withHistory("Make a plate") == "Make a plate");
  chat.remember("Plate made");
  chat.setModel("gpt");
  QString prompt = chat.withHistory("Add holes");
  CHECK(prompt.contains("Make a plate"));
  CHECK(prompt.contains("Plate made"));
  chat.remember("Four holes added");
  chat.setModel("sonnet");
  prompt = chat.withHistory("Make them larger");
  CHECK(prompt.contains("Add holes"));
  CHECK(prompt.contains("Four holes added"));
  CHECK_FALSE(prompt.contains("Plate made"));
  chat.remember("Done");
  CHECK(chat.withHistory("Next") == "Next");
  ClaudeProcess other("b", "Part", ".", false);
  other.setModel("gpt");
  CHECK(other.withHistory("Next") == "Next");
}

TEST_CASE("model and effort survive native session switches without replaying prior turns") {
  const QString id="01999999-1111-7000-8000-222222222222";
  ClaudeProcess chat(id,"Fixture",".",true);
  chat.setOptions("gpt","gpt-6.3-astra","high");
  chat.restoreCodexId(id);
  CHECK(chat.nativeId()==id);
  auto args=chat.codexArguments();
  CHECK(args.first()=="app-server");
  CHECK_FALSE(args.contains("--ephemeral"));
  CHECK(args.contains("hooks"));
  CHECK(args.contains("plugins"));
  CHECK(args.contains("shell_environment_policy.exclude=[\"CAD_MARKUP_AUTH\"]"));
  CHECK(args.join(" ").contains("bearer_token_env_var=\"CAD_MARKUP_AUTH\""));
  CHECK(chat.codexModel()=="gpt-6.3-astra");
  CHECK(chat.effort()=="high");
  CHECK(chat.withHistory("First")=="First");
  chat.remember("Done");
  CHECK(chat.withHistory("Second")=="Second");
  chat.remember("Done again");
  chat.setOptions("opus","","high");
  CHECK(chat.claudeArguments().join(" ")=="--resume "+id+" --model opus --effort high");
  CHECK(chat.withHistory("Now a fillet").contains("Second"));
  chat.remember("Added");
  chat.setOptions("gpt","gpt-6.3-astra","medium");
  CHECK(chat.nativeId()==id);
  auto back=chat.withHistory("Check");
  CHECK(back.contains("Now a fillet"));
  CHECK_FALSE(back.contains("Second"));
  chat.setModel("auto");
  CHECK_FALSE(chat.claudeArguments().contains("--effort"));
  CHECK_FALSE(chat.claudeArguments().contains("--model"));
}

TEST_CASE("Codex history shows only the dialogue for the selected thread") {
  QJsonArray messages;
  QString full(18000,'a');
  messages.append(QJsonObject{{"type","agentMessage"},{"text",full}});
  for (int i=0;i<45;++i) messages.append(QJsonObject{{"type","agentMessage"},{"text",QString::number(i)}});
  auto longChat=ProviderChats::codexThread({{"id","01999999-1111-7000-8000-222222222222"},
    {"turns",QJsonArray{QJsonObject{{"items",messages}}}}});
  REQUIRE(longChat.messages.size()==46);
  CHECK(longChat.messages.front().text==full);
  QImage tile(8,6,QImage::Format_RGB32);
  tile.fill(Qt::red);
  auto input=ProviderChats::codexInput("Here",{tile});
  auto images=ProviderChats::codexThread({{"id","01999999-1111-7000-8000-222222222222"},
    {"turns",QJsonArray{QJsonObject{{"items",QJsonArray{QJsonObject{{"type","userMessage"},{"content",input}}}}}}}});
  REQUIRE(images.messages.size()==1);
  CHECK(!images.messages[0].preview.isNull());
  const auto data=QJsonDocument::fromJson(R"json({
    "id":"01999999-1111-7000-8000-222222222222","name":"Mount","cwd":"C:/work",
    "model":"gpt-6.3-astra","reasoningEffort":"high","turns":[{"items":[
      {"type":"userMessage","content":[{"type":"text","text":"Change the plate\n\n[The model now (what cad_read gives; no need to read it again):\npart data]"}]},
      {"type":"mcpToolCall","text":"tool output"},{"type":"reasoning","text":"private"},
      {"type":"agentMessage","text":"Updated"}]}]})json").object();
  const auto chat=ProviderChats::codexThread(data);
  CHECK(chat.error.isEmpty());
  CHECK(chat.effort=="high");
  REQUIRE(chat.messages.size()==2);
  CHECK(chat.messages[0].text=="Change the plate");
  CHECK(chat.messages[1].text=="Updated");
  CHECK_FALSE(ProviderChats::validId("../wrong"));
}

TEST_CASE("Claude history handles text blocks, ignores tool results and preserves missing effort") {
  QTemporaryDir root;
  QFile file(root.filePath("01999999-1111-7000-8000-222222222222.jsonl"));
  REQUIRE(file.open(QIODevice::WriteOnly));
  file.write(R"json({"type":"user","cwd":"C:/fixture","message":{"content":"Bracket"}}
{"type":"assistant","message":{"model":"claude-sonnet-4-6","content":[{"type":"text","text":"Done"},{"type":"thinking","text":"other"}]}}
{"type":"user","message":{"content":[{"type":"tool_result","content":"tool output"}]}}
{"type":"custom-title","customTitle":"Plate"}
)json");
  file.close();
  auto chat=ProviderChats::claudeLog(file.fileName(),true);
  REQUIRE(chat.messages.size()==2);
  CHECK(chat.messages[1].text=="Done");
  CHECK(chat.title=="Plate");
  CHECK(chat.model=="claude-sonnet-4-6");
  CHECK(chat.effort.isEmpty());
  CHECK(ProviderChats::claudeLog(file.fileName(),false).messages.empty());
}
