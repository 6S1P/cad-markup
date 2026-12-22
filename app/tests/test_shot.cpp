// Runs the real app on each example with --shot --demo (a temp profile, so the user's
// settings and connection file are untouched) and checks what came out: the demo marks
// exist, both images were written, the model built without errors, and the 3D view in
// -screen.png (the real window) isn't mostly black.
//   test_shot <cadmarkup.exe> <examples dir>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <cmath>
#include <cstdio>

static int failures = 0;
static void check(bool ok, const QString& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
  std::fflush(stdout);
  if (!ok) ++failures;
}

// Share of pixels in the rect that are (nearly) black.
static double blackShare(const QImage& img, QRect r) {
  r = r.intersected(img.rect());
  if (r.isEmpty()) return 1;
  long black = 0, all = 0;
  for (int y = r.top(); y <= r.bottom(); y += 2)
    for (int x = r.left(); x <= r.right(); x += 2, ++all)
      if (qGray(img.pixel(x, y)) < 12) ++black;
  return double(black) / all;
}

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  if (argc < 3) {
    std::printf("usage: test_shot <cadmarkup.exe> <examples dir>\n");
    return 2;
  }
  QString exe = QString::fromLocal8Bit(argv[1]);
  QDir examples(QString::fromLocal8Bit(argv[2]));
  QTemporaryDir tmp;
  auto commandRun = [&](const QString& name, const QString& file, const QString& commands) {
    QString base = tmp.filePath("command-" + name);
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-command-" + name));
    env.insert("CAD_MARKUP_DEMO_COMMANDS", commands);
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {file, "--shot", base + ".png", "--light"});
    bool done = p.waitForFinished(120000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "command " + name + ": app ran and quit");
    QFile rf(base + "-report.json");
    return rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
  };
  auto checkClaude = [&] {
    // Speed and feel: the chat's model reaches Claude Code (--model), and while Claude edits,
    // the status line says what it is doing to which feature.
    {
      QString base = tmp.filePath("progress");
      QString log = tmp.filePath("fake-claude.log");
      QProcess p;
      QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
      env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-progress"));
      env.insert("CAD_MARKUP_CLAUDE", QDir(examples.filePath("../../test")).absoluteFilePath("fake-claude.mjs"));
      env.insert("FAKE_CLAUDE_LOG", log);
      env.insert("CAD_MARKUP_MODEL", "haiku");
      env.insert("CAD_MARKUP_DEMO_SEND", "edit please, slow");
      p.setProcessEnvironment(env);
      p.start(exe, {examples.filePath("bracket.cad.json"), "--shot", base + ".png", "--light"});
      bool done = p.waitForFinished(90000);
      if (!done) p.kill();
      check(done && p.exitCode() == 0, "progress: app ran and quit");
      QFile rf(base + "-report.json");
      QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
      QString st = rep["chatStatus"].toString();
      check(st.contains("Editing") && st.contains("Upright wall") && st.contains("Haiku"), "progress: status says what Claude edits (" + st + ")");
      QFile lf(log);
      QString args = lf.open(QIODevice::ReadOnly) ? QString::fromUtf8(lf.readAll()) : QString();
      check(args.contains("\"--model\",\"haiku\""), "progress: Claude Code started with --model haiku");
      check(args.contains("[The model now") && args.contains("Upright wall") && args.contains("Parameters:"),
            "progress: the message carries the model summary (no cad_read needed)");
    }
    // Agent speed (docs/ARCHITECTURE_TODO.md #15, #16): app chats load only the CAD tools, and an
    // "auto" chat (the default) runs edits on a fast model at low effort and plans new parts on
    // the default model at high effort, switched in place.
    for (const auto& [message, job] : std::initializer_list<std::pair<const char*, const char*>>{
             {"edit please", "edit"}, {"please design a holder for this", "plan"}}) {
      QString base = tmp.filePath(QString("route-") + job);
      QString log = tmp.filePath(QString("fake-claude-route-") + job + ".log");
      QProcess p;
      QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
      env.insert("CAD_MARKUP_PROFILE", tmp.filePath(QString("profile-route-") + job));
      env.insert("CAD_MARKUP_CLAUDE", QDir(examples.filePath("../../test")).absoluteFilePath("fake-claude.mjs"));
      env.insert("FAKE_CLAUDE_LOG", log);
      env.remove("CAD_MARKUP_MODEL");
      env.insert("CAD_MARKUP_DEMO_SEND", message);
      p.setProcessEnvironment(env);
      p.start(exe, {examples.filePath("bracket.cad.json"), "--shot", base + ".png", "--light"});
      bool done = p.waitForFinished(90000);
      if (!done) p.kill();
      check(done && p.exitCode() == 0, QString("route %1: app ran and quit").arg(job));
      QFile lf(log);
      QString logged = lf.open(QIODevice::ReadOnly) ? QString::fromUtf8(lf.readAll()) : QString();
      check(logged.contains("\"--strict-mcp-config\"") && !logged.contains("\"--model\""),
            QString("route %1: only the CAD tools, no fixed --model").arg(job));
      const bool edit = QString(job) == "edit";
      check(logged.contains(edit ? "\"model\":\"sonnet\"" : "\"model\":\"default\"") &&
                logged.contains(edit ? "\"effortLevel\":\"low\"" : "\"effortLevel\":\"high\""),
            QString("route %1: switched model and effort for the job").arg(job));
    }
    // Agent speed: while Claude is still writing a tool call, the status says so (not a frozen
    // "Thinking…"); after a turn, the status and turns.log say how long it took.
    {
      QString base = tmp.filePath("preparing");
      QProcess p;
      QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
      env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-preparing"));
      env.insert("CAD_MARKUP_CLAUDE", QDir(examples.filePath("../../test")).absoluteFilePath("fake-claude.mjs"));
      env.insert("CAD_MARKUP_DEMO_SEND", "think please");
      p.setProcessEnvironment(env);
      p.start(exe, {examples.filePath("bracket.cad.json"), "--shot", base + ".png", "--light"});
      bool done = p.waitForFinished(90000);
      if (!done) p.kill();
      check(done && p.exitCode() == 0, "preparing: app ran and quit");
      QFile rf(base + "-report.json");
      QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
      QString st = rep["chatStatus"].toString();
      check(st.contains("Preparing an edit"), "preparing: status says an edit is being written (" + st + ")");
    }
    {
      QString base = tmp.filePath("timing");
      QString profile = tmp.filePath("profile-timing");
      QProcess p;
      QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
      env.insert("CAD_MARKUP_PROFILE", profile);
      env.insert("CAD_MARKUP_CLAUDE", QDir(examples.filePath("../../test")).absoluteFilePath("fake-claude.mjs"));
      env.insert("CAD_MARKUP_DEMO_SEND", "edit please");
      p.setProcessEnvironment(env);
      p.start(exe, {examples.filePath("bracket.cad.json"), "--shot", base + ".png", "--light"});
      bool done = p.waitForFinished(90000);
      if (!done) p.kill();
      check(done && p.exitCode() == 0, "timing: app ran and quit");
      QFile rf(base + "-report.json");
      QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
      QString st = rep["chatStatus"].toString();
      check(st.contains("last turn") && st.contains("first edit") && st.contains("1 tool"), "timing: status shows the last turn (" + st + ")");
      QFile lf(profile + "/turns.log");
      QString line = lf.open(QIODevice::ReadOnly) ? QString::fromUtf8(lf.readAll()) : QString();
      check(line.contains("first_edit_ms=") && line.contains("tools=1"), "timing: turns.log has the turn (" + line.trimmed() + ")");
    }
  };
  if (app.arguments().contains("--chats")) {
    const auto fixture = [&](QString file) { return QDir(examples.filePath("../../test")).absoluteFilePath(file); };
    const auto root = tmp.filePath("codex");
    QDir().mkpath(root);
    QFile cache(root+"/models_cache.json");
    if (!cache.open(QIODevice::WriteOnly)) return 1;
    cache.write(R"({"models":[{"slug":"gpt-6.3-astra","display_name":"GPT-6.3-Astra","supported_reasoning_levels":[{"effort":"medium"},{"effort":"high"}]}]})");
    cache.close();
    auto runChat = [&](QString profile, QString name, QString commands) {
      QProcess p;
      auto env=QProcessEnvironment::systemEnvironment();
      for (const auto& key : env.keys()) if (key.startsWith("CAD_MARKUP_")) env.remove(key);
      env.insert("CODEX_HOME",root);
      env.insert("CLAUDE_CONFIG_DIR",tmp.filePath("claude"));
      env.insert("CAD_MARKUP_PROFILE",tmp.filePath(profile));
      env.insert("CAD_MARKUP_CLAUDE",fixture("fake-claude.mjs"));
      env.insert("CAD_MARKUP_CODEX",fixture("fake-codex.mjs"));
      env.insert("FAKE_CODEX_LOG",tmp.filePath("events.log"));
      if (name=="shared" || name=="started") env.insert("FAKE_CODEX_CONFLICT",name=="shared"?"before":"after");
      if (name=="browse") env.insert("FAKE_CODEX_REFRESH",tmp.filePath("refreshed"));
      env.insert("FAKE_CLAUDE_LOG",tmp.filePath("claude.log"));
      env.insert("CAD_MARKUP_DEMO_COMMANDS",commands);
      p.setProcessEnvironment(env);
      p.start(exe,{examples.filePath("bracket.cad.json"),"--shot",tmp.filePath(name+".png"),"--light"});
      bool done=p.waitForFinished(60000);
      if (!done) p.kill();
      check(done && p.exitCode()==0, name+" launched");
      QFile f(tmp.filePath(name+"-report.json"));
      if (!f.open(QIODevice::ReadOnly)) return QJsonObject();
      auto report=QJsonDocument::fromJson(f.readAll()).object();
      check(report["demoProblems"].toArray().isEmpty(), name+" controls available");
      return report;
    };
    auto checkCodex=[&](QJsonObject r) {
      auto opts=r["chatOptions"].toObject();
      check(opts["Provider"]=="Codex" && opts["Model"]=="GPT-6.3-Astra" && opts["Effort"]=="High",
            "shows Codex, GPT-6.3-Astra and High");
      check(r["chatCount"].toInt()==1 && r["chatStatus"].toString().contains("Saved in Codex"),"one native Codex chat");
    };
    checkCodex(runChat("profile","first","chat=Provider:gpt;chat=Model:gpt-6.3-astra;chat=Effort:high;chatsend=First"));
    checkCodex(runChat("profile","restore","wait=800;chatsend=Second"));
    const auto browse=runChat("fresh","browse","chat=Provider:gpt;chatopen;chatopen;chatsend=Third");
    checkCodex(browse);
    check(browse["chatReplies"].toInt()==3,"reopening appends the external reply once and keeps the new reply");
    QFile log(tmp.filePath("events.log"));
    if (!log.open(QIODevice::ReadOnly)) return 1;
    const auto events=log.readAll();
    check(events.count("thread/start")==1 && events.count("thread/list")==2 && events.count("thread/read")>=2,
          "create once, read on restore, browse from an independent profile");
    check(events.count("\"resume\":\"01999999-1111-7000-8000-222222222222\"")==3 &&
          events.count("\"effort\":\"high\"")==3,"all turns use the same Codex ID and high effort");
    auto shared=runChat("profile","shared","wait=800;chatsend=Shared question");
    checkCodex(shared);
    check(shared["chatReplies"].toInt()==3,"shared turn shows just the two new messages, once each");
    runChat("profile","started","wait=800;chatsend=Shared question");
    check(log.readAll().count("thread/queue/add")==1,"never queue twice after a turn has started");
    const auto queue=runChat("profile","queue","wait=800;chatclick=QueueTest-one;chatqueue=QueueTest-cancel;"
                             "chatcancel;chatenter=Correct direction;chatclick=QueueTest-two;chatqueue=QueueTest-three;"
                             "chatenter=QueueTest-unconfirmed;chatsend=");
    checkCodex(queue);
    check(queue["chatReplies"].toInt()==4,"one original reply and three completed turns");
    QStringList order;
    const auto followUps=log.readAll();
    check(followUps.count("turn/steer")==3 && followUps.count("\"steered\":true")==1 &&
          followUps.count("turn/start")==3,
          "steer the active turn, queue a rejected steer and never replay an unconfirmed one");
    for (const auto& line : followUps.split('\n')) {
      auto record=QJsonDocument::fromJson(line).object();
      for (auto key : {"begin","end"}) if (record.contains(key)) order << key+record[key].toString();
    }
    check(order==QStringList{"beginone","endone","begintwo","endtwo","beginthree","endthree"},
          "button and Enter queue once in order, skip canceled input and never overlap");
    QDir().mkpath(tmp.filePath("claude/projects/test"));
    const QString uuid="01999999-1111-7000-8000-333333333333";
    QFile session(tmp.filePath("claude/projects/test/"+uuid+".jsonl"));
    if (!session.open(QIODevice::WriteOnly)) return 1;
    session.write(QJsonDocument(QJsonObject{{"type","assistant"},{"cwd",tmp.path()},{"sessionId",uuid},
      {"effortLevel","high"},{"message",QJsonObject{{"model","claude-opus-4-6"},{"content","Done"}}}}).toJson(QJsonDocument::Compact));
    session.close();
    const auto claude=runChat("claude-profile","claude-browse","chatopen;chat=Model:sonnet;chat=Effort:high;chatsend=Continue");
    QFile cl(tmp.filePath("claude.log"));
    if (!cl.open(QIODevice::ReadOnly)) return 1;
    const auto cli=cl.readAll();
    check(!cli.contains("\"--name\""),"preserves the original Claude Code title");
    check(claude["chatOptions"].toObject()["Effort"]=="High" && cli.contains("\"--resume\",\""+uuid.toUtf8()+"\"") &&
          cli.contains("\"--model\",\"sonnet\"") && cli.contains("\"--effort\",\"high\""),"resume existing Claude Code chat and override model and effort");
    checkClaude();
    return failures ? 1 : 0;
  }
  if (app.arguments().contains("--dimensions")) {
    const auto bracket=examples.filePath("bracket.cad.json");
    const auto changed=commandRun("dimensions",bracket,
        "treedouble=base;wait=450;modify=depth:default:8;checkpoint=shared;undo;checkpoint=undo;redo;"
        "modify=depth:cancel:10;checkpoint=cancel;modify=depth:#:7;wait=700");
    auto checkpoint=[&](QString name) {
      QFile f(tmp.filePath("command-dimensions-"+name+".json"));
      return f.open(QIODevice::ReadOnly)?QJsonDocument::fromJson(f.readAll()).object():QJsonObject();
    };
    const auto shared=checkpoint("shared");
    check(shared["dimensionFeature"]=="base" && shared["editing"].toString().isEmpty() &&
          shared["drivers"].toObject()["t"].toDouble()==8,"double-click edits the shared driver on the full model");
    check(checkpoint("undo")["drivers"].toObject()["t"].toDouble()==5 &&
          checkpoint("cancel")["drivers"].toObject()["t"].toDouble()==8,"undo, redo and preview cancellation preserve the driver");
    bool detached=false;
    for (const auto& value : changed["dimensions"].toArray()) {
      const auto d=value.toObject();
      if (d["path"]=="depth") detached=d["raw"].toDouble()==7;
    }
    check(detached && changed["drivers"].toObject()["t"].toDouble()==8,
          "make independent only detaches the selected depth");
    const auto equations=commandRun("modify-equation",bracket,
        "treedouble=base_holes;wait=500;modify=points.0.0:default:=-w/2 + 9;wait=600;roundtrip;"
        "treeclick=design;checkpoint=drivers;treedouble=base_holes;wait=500");
    QFile copy(tmp.filePath("command-modify-equation.png.roundtrip.cad.json"));
    check(copy.open(QIODevice::ReadOnly) && copy.readAll().contains("-w/2 + 9"),"saved the edited equation to a new file");
    QFile rows(tmp.filePath("command-modify-equation-drivers.json"));
    int exposed=0;
    bool nested=false;
    if (rows.open(QIODevice::ReadOnly)) {
      const auto tree=QJsonDocument::fromJson(rows.readAll()).object()["treeRows"].toArray();
      for (int i=0;i<tree.size();++i) {
        const auto row=tree[i].toObject();
        if (row["kind"]=="parameter") ++exposed;
        if (i>0 && row["name"]=="base_sketch" && tree[i-1].toObject()["name"]=="Base plate")
          nested=row["depth"].toInt()>tree[i-1].toObject()["depth"].toInt();
      }
    }
    check(exposed==5 && nested,"design drivers and the nested profile are accessible after reopening");
    bool linked=false;
    for (const auto& value : equations["dimensions"].toArray())
      linked |= value.toObject()["raw"].toString()=="-w/2 + 9";
    check(linked && equations["drivers"].toObject()["w"].toDouble()==60,"editing a hole equation keeps its driver");
    const auto byName=commandRun("parameter-row",bracket,"treeclick=design;treedouble=param:t=6;wait=600");
    check(byName["drivers"].toObject()["t"].toDouble()==6,"double-click a Design Parameters row to edit its value");
    return failures ? 1 : 0;
  }
  struct Run { QString file, theme; };
  const QList<Run> runs = {{"bracket.cad.json", "--light"}, {"bracket.cad.json", "--dark"},
                           {"enclosure.cad.json", "--light"}, {"knob.cad.json", "--dark"},
                           {"flange.cad.json", "--light"}, {"box_and_lid.cad.json", "--dark"}};
  QJsonArray firstPinAt;  // where the demo pin lands on the bracket (light), to compare after a drag
  for (const Run& r : runs) {
    QString tag = r.file.section('.', 0, 0) + "-" + r.theme.mid(2);
    QString base = tmp.filePath(tag);
    QString out = base + ".png";
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-" + tag));
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {examples.filePath(r.file), "--shot", out, "--demo", r.theme});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, tag + ": app ran and quit");
    check(QFileInfo(out).size() > 1000, tag + ": offscreen image written");
    QImage screen(base + "-screen.png");
    check(!screen.isNull(), tag + ": -screen.png written");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    check(!rep.isEmpty(), tag + ": report written");
    if (tag == "bracket-light") firstPinAt = rep["marks"].toArray().first()["at"].toArray();
    QStringList types;
    int onModel = 0;
    for (const QJsonValue& m : rep["marks"].toArray()) {
      types << m["type"].toString();
      onModel += !m["owner"].toString().isEmpty();
    }
    check(types == QStringList({"pin", "stroke", "arrow", "measure"}), tag + ": the 4 demo marks exist (" + types.join(",") + ")");
    check(onModel >= 1, tag + ": at least one mark is on the model (" + QString::number(onModel) + ")");
    check(rep["describe"].toString().startsWith("#1 Pin"), tag + ": marks describe as text");
    check(rep["features"].toInt() > 0 && rep["errors"].toInt() == 0 && rep["faces"].toInt() > 0,
          tag + QString(": model built (%1 features, %2 errors)").arg(rep["features"].toInt()).arg(rep["errors"].toInt()));
    QJsonArray vr = rep["viewRect"].toArray();
    if (vr.size() == 4 && !screen.isNull()) {
      QRect view(vr[0].toInt(), vr[1].toInt(), vr[2].toInt(), vr[3].toInt());
      double share = blackShare(screen, view);
      check(view.width() > 100 && view.height() > 100 && share < 0.5,
            tag + QString(": 3D view in -screen.png is not mostly black (%1% black)").arg(int(share * 100)));
    }
  }
  // Mark editing (CAD_MARKUP_DEMO_EDIT): mark 1's badge dragged elsewhere, then Ctrl+Z with a
  // markup tool on takes back the last mark (the measure).
  {
    QString base = tmp.filePath("edit");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-edit"));
    env.insert("CAD_MARKUP_DEMO_EDIT", "1");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {examples.filePath("bracket.cad.json"), "--shot", base + ".png", "--demo", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "edit: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QStringList types;
    for (const QJsonValue& m : rep["marks"].toArray()) types << m["type"].toString();
    check(types == QStringList({"pin", "stroke", "arrow"}), "edit: Ctrl+Z took back the last mark (" + types.join(",") + ")");
    QJsonArray at = rep["marks"].toArray().first()["at"].toArray();
    double moved = at.size() == 3 && firstPinAt.size() == 3
                       ? std::hypot(at[0].toDouble() - firstPinAt[0].toDouble(), at[1].toDouble() - firstPinAt[1].toDouble(), at[2].toDouble() - firstPinAt[2].toDouble())
                       : 0;
    check(moved > 5, QString("edit: dragging the badge moved mark 1 (%1 mm)").arg(moved, 0, 'f', 1));
    check(!rep["marks"].toArray().first()["owner"].toString().isEmpty(), "edit: the moved pin is still on the model");
  }
  // Feature links: a reply that says "#4" (the fake Claude echoes the message) links to
  // feature #4; clicking it selects that feature.
  {
    QString base = tmp.filePath("link");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-link"));
    env.insert("CAD_MARKUP_CLAUDE", QDir(examples.filePath("../../test")).absoluteFilePath("fake-claude.mjs"));
    env.insert("CAD_MARKUP_DEMO_SEND", "Make #4 thicker, not the pin #1");
    env.insert("CAD_MARKUP_DEMO_LINK", "4");
    p.setProcessEnvironment(env);
    p.start(exe, {examples.filePath("bracket.cad.json"), "--shot", base + ".png", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "link: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonArray sel = rep["selected"].toArray();
    check(sel.size() == 1 && sel[0].toString() == "wall", "link: clicking #4 in the reply selected feature #4 (" +
                                                              (sel.size() ? sel[0].toString() : QString("nothing")) + ")");
  }
  checkClaude();
  // The Sketchbook: a sheet drawn with its tools (CAD_MARKUP_DEMO_SHEET), shown in the stage.
  {
    QString base = tmp.filePath("sheet");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-sheet"));
    env.insert("CAD_MARKUP_DEMO_SHEET", "1");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {"--shot", base + ".png", "--dark"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "sheet: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonArray sheets = rep["sheets"].toArray();
    check(sheets.size() == 1 && sheets[0].toInt() == 7, QString("sheet: one sheet with the 7 drawn entities (%1)").arg(sheets.size() ? sheets[0].toInt() : -1));
    check(rep["sheetOpen"].toBool(), "sheet: the sheet is open in the stage");
    QImage screen(base + "-screen.png");
    QJsonArray vr = rep["viewRect"].toArray();
    check(!screen.isNull(), "sheet: -screen.png written");
  }
  // Edit Feature: a real clicked selector edit, then exact cancel, one-step accept + undo/redo,
  // or an outside edit. The app writes these checks after capturing the images.
  for (const QString& action : {QString("cancel"), QString("accept"), QString("external")}) {
    QString base = tmp.filePath("feature-" + action);
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-feature-" + action));
    env.insert("CAD_MARKUP_DEMO_EDIT_SESSION", action);
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("edit_feature.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--edit", "top_fillet", "--edit-pick", "3", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "feature " + action + ": app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    check(rep["editRollback"].toString() == "top_fillet", "feature " + action + ": editing rolls later features back temporarily");
    if (action == "cancel") check(rep["editCancelExact"].toBool(), "feature cancel: document, history, redo and dirty state restored exactly");
    if (action == "accept") {
      check(rep["editAcceptUndoRedo"].toBool(), "feature accept: one undo step, exact undo and redo");
      check(rep["editRollbackRestored"].toBool(), "feature accept: later features are restored after editing");
    }
    if (action == "external") {
      check(rep["editExternalClosed"].toBool(), "feature external: session closed before the outside edit");
      check(rep["editExternalApplied"].toBool(), "feature external: outside edit applied");
    }
  }
  // A non-picking editor also opens after the file-load timer and keeps its sketch dropdown alive.
  {
    QString base = tmp.filePath("feature-extrude");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-feature-extrude"));
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("edit_feature.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--edit", "base", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "feature extrude: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    check(rep["editFeature"].toString() == "base", "feature extrude: typed panel is open for the base feature");
  }
  // Finishing one field must leave another field's debounced preview alive.
  {
    QString base = tmp.filePath("feature-debounce");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-feature-debounce"));
    env.insert("CAD_MARKUP_DEMO_DEBOUNCE", "1");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("edit_feature.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--edit", "top_fillet", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "feature debounce: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    check(rep["editName"].toString() == "Debounced fillet" && rep["editRadius"].toDouble() == 1.25,
          "feature debounce: the second pending field is previewed after the first field finishes");
  }
  // Numeric fields show evaluated values, expose raw expressions only in advanced mode,
  // and prevent accidental replacement of linked values.
  {
    QString base = tmp.filePath("feature-numeric");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-feature-numeric"));
    env.insert("CAD_MARKUP_DEMO_NUMERIC", "1");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("edit_feature.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--edit", "top_fillet", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "feature numeric: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonObject edit = rep["numericEdit"].toObject();
    check(edit["normal"].toString() == "2" && edit["expression"].toString() == "fillet_radius",
          "feature numeric: normal mode shows 2 and advanced mode shows fillet_radius");
    check(edit["protected"].toBool() && rep["numericSaved"].toString()=="fillet_radius",
          "feature numeric: a linked field cannot overwrite its driver");
  }
  // Ask AI to fix sends the preserved feature value and repair policy through the real chat path.
  {
    QString base = tmp.filePath("feature-repair");
    QString log = tmp.filePath("feature-repair-claude.log");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-feature-repair"));
    env.insert("CAD_MARKUP_CLAUDE", QDir(examples.filePath("../../test")).absoluteFilePath("fake-claude.mjs"));
    env.insert("FAKE_CLAUDE_LOG", log);
    env.insert("CAD_MARKUP_DEMO_REPAIR", "1");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("edit_feature.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--edit", "top_fillet", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "feature repair: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    check(rep["editedSketch"].toObject()["r"].toDouble() == -1,
          "feature repair: requesting help does not revert the user's value");
    QFile lf(log);
    QString args = lf.open(QIODevice::ReadOnly) ? QString::fromUtf8(lf.readAll()) : QString();
    check(args.contains("preserving my design intent") && args.contains("top_fillet") && args.contains("-1") &&
              args.contains("never silently rebind"),
          "feature repair: AI receives the feature, value, error and intent-preserving instructions");
  }
  // On-model sketch dimensions and relations edit the normal document in the active edit group.
  for (const QString& action : {QString("dimension"), QString("expression"), QString("invalid"), QString("relation")}) {
    QString base = tmp.filePath("sketch-" + action);
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-sketch-" + action));
    env.insert("CAD_MARKUP_DEMO_SKETCH", action);
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("sketch_editor.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--edit-sketch", "detail_sketch", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "sketch " + action + ": app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    check(rep["sketchEditorActive"].toBool() && rep["sketchDimensions"].toInt() == 4 &&
              rep["editMode"].toString() == "sketch" && rep["sketchOrthographic"].toBool(),
          "sketch " + action + ": geometry and dimensions are active in the orthographic 2D editor");
    // The fixture's sketch has only plain numbers: they are dimensions, so nothing is free.
    check(rep["sketchDegreesOfFreedom"].toInt() == 0 && rep["sketchDefinition"].toString() == "Fully defined",
          "sketch " + action + ": plain numbers are dimensions, so the sketch is fully defined");
    QJsonArray datums = rep["datumReferences"].toArray();
    check(datums.size() == 4 && datums[0].toString() == "origin" && datums[1].toString() == "XY" &&
              datums[2].toString() == "XZ" && datums[3].toString() == "YZ",
          "sketch " + action + ": permanent origin and global reference planes are in the tree");
    if (action == "dimension")
      check(rep["planeChoices"].toInt() == 4 && rep["planeReference"].toString().contains("face"),
            "sketch plane: global datums are offered without replacing a custom face reference");
    QJsonObject sketch = rep["editedSketch"].toObject();
    QJsonArray entities = sketch["entities"].toArray();
    check(entities.size() == 3, "sketch " + action + ": the original geometry is retained");
    if (action == "dimension")
      check(entities[0].toObject()["width"].toDouble() == 70, "sketch dimension: editing a dimension changes its value");
    else if (action == "expression")
      check(entities[0].toObject()["width"].toString() == "10 * 4 + 2", "sketch dimension: an expression stays parametric");
    else if (action == "invalid")
      check(entities[0].toObject()["width"].toDouble() == 20 && rep["historySize"].toInt() == 1,
            "sketch dimension: a non-positive value is rejected without another edit");
    else {
      QJsonArray relations = sketch["relations"].toArray();
      check(relations.size() == 1 && relations[0].toObject()["type"].toString() == "tangent" &&
                relations[0].toObject()["a"].toObject()["entity"].toString() == "e2" &&
                relations[0].toObject()["b"].toObject()["entity"].toString() == "e3",
            "sketch relation: touch/tangent uses stable entity ids between the guide and circle");
      check(rep["sketchRelations"].toInt() == 1, "sketch relation: the editor displays the saved relation");
    }
    QImage offscreen(base + ".png"), real(base + "-screen.png");
    check(!offscreen.isNull() && !real.isNull(), "sketch " + action + ": both view captures are written");
  }
  // Dragging a free point: the solver moves it, keeps the relations, and never moves numbers.
  {
    QString base = tmp.filePath("sketch-drag");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-sketch-drag"));
    env.insert("CAD_MARKUP_DEMO_SKETCH", "drag");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("sketch_drag.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--edit-sketch", "drag_sketch", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "sketch drag: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonArray entities = rep["editedSketch"].toObject()["entities"].toArray();
    QJsonArray baseEnd = entities.size() == 3 ? entities[1].toObject()["b"].toArray() : QJsonArray();
    QJsonArray postEnd = entities.size() == 3 ? entities[2].toObject()["b"].toArray() : QJsonArray();
    QJsonArray postStart = entities.size() == 3 ? entities[2].toObject()["a"].toArray() : QJsonArray();
    check(baseEnd.size() == 2 && baseEnd[0].toDouble() == 30 && baseEnd[1].toDouble() == 0,
          "sketch drag: a dimensioned point does not move");
    check(postEnd.size() == 2 && std::abs(postEnd[0].toDouble() - 30) < 1e-6 && std::abs(postEnd[1].toDouble() - 30) < 1e-6 &&
              postStart.size() == 2 && std::abs(postStart[0].toDouble() - 30) < 1e-6 && std::abs(postStart[1].toDouble()) < 1e-6,
          "sketch drag: the free end follows the cursor and the relations still hold");
    check(rep["historySize"].toInt() == 1 && rep["sketchDegreesOfFreedom"].toInt() == 1,
          "sketch drag: one undoable edit; the post's length is still free");
  }
  // Smart Dimension: a length on a free line drives it; one on numbers is refused.
  {
    QString base = tmp.filePath("sketch-smart-dimension");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-sketch-smart-dimension"));
    env.insert("CAD_MARKUP_DEMO_SKETCH", "smart-dimension");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("sketch_drag.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--edit-sketch", "drag_sketch", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "smart dimension: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonObject sketch = rep["editedSketch"].toObject();
    QJsonArray entities = sketch["entities"].toArray();
    QJsonArray relations = sketch["relations"].toArray();
    QJsonArray postEnd = entities.size() == 3 ? entities[2].toObject()["b"].toArray() : QJsonArray();
    QJsonObject last = relations.size() == 3 ? relations[2].toObject() : QJsonObject();
    check(relations.size() == 3 && last["type"].toString() == "length" && last["value"].toDouble() == 25 &&
              last["a"].toObject()["entity"].toString() == "post",
          "smart dimension: one length relation on the post (the one on the base was refused)");
    check(postEnd.size() == 2 && std::abs(postEnd[0].toDouble() - 30) < 1e-6 && std::abs(postEnd[1].toDouble() - 25) < 1e-6,
          "smart dimension: the post is now 25 long and still perpendicular");
    check(rep["historySize"].toInt() == 1 && rep["sketchDegreesOfFreedom"].toInt() == 0,
          "smart dimension: one undoable edit; the sketch is fully defined");
  }
  // Edit Feature opens a sketch's dependent solid; Edit Sketch returns to the same 2D session.
  {
    QString base = tmp.filePath("edit-modes");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-edit-modes"));
    env.insert("CAD_MARKUP_DEMO_MODE_SWITCH", "roundtrip");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("edit_feature.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--edit-sketch", "base_sketch", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "edit modes: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonObject checks = rep["editChecks"].toObject();
    check(checks["featureId"].toString() == "base" && checks["featureMode"].toString() == "feature" &&
              !checks["featureOverlay"].toBool(),
          "edit modes: Edit Feature shows the dependent extrude's rolled-back 3D body");
    check(checks["sketchId"].toString() == "base_sketch" && checks["sketchMode"].toString() == "sketch" &&
              rep["editMode"].toString() == "sketch" && rep["editRollback"].toString() == "base_sketch" &&
              rep["sketchOrthographic"].toBool(),
          "edit modes: Edit Sketch returns to the same sketch in a locked orthographic view");
  }
  // A model click selects and reveals the owning feature even when its part starts collapsed.
  {
    QString base = tmp.filePath("model-click");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-model-click"));
    env.insert("CAD_MARKUP_DEMO_MODEL_CLICK", "1");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {examples.filePath("box_and_lid.cad.json"), "--shot", base + ".png", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "model click: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonArray selected = rep["selected"].toArray(), visible = rep["visibleSelected"].toArray(), picks = rep["picks"].toArray();
    check(selected.size() == 1 && !picks.isEmpty() && picks[0].toObject()["feature"].toString() == selected[0].toString(),
          "model click: the clicked face selects its owning feature in the tree");
    check(visible == selected, "model click: the selected feature is revealed inside its initially collapsed part");
  }
  // Editing one part redisplays only that part (docs/ARCHITECTURE_TODO.md #1): the box keeps its
  // presentation, and clicking the model afterwards still maps to the right feature.
  {
    QString base = tmp.filePath("kept-parts");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-kept-parts"));
    env.insert("CAD_MARKUP_DEMO_OPS", R"([{"op": "set", "id": "lip", "path": "depth", "value": 4}])");
    env.insert("CAD_MARKUP_DEMO_MODEL_CLICK", "1");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {examples.filePath("box_and_lid.cad.json"), "--shot", base + ".png", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "kept parts: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    check(rep["historySize"].toInt() == 1 && rep["displays"].toInt() >= 2,
          "kept parts: the lid edit was applied and displayed");
    check(rep["keptPartsLast"].toInt() == 1, QString("kept parts: the unchanged box was kept, only the lid redisplayed (kept %1)")
                                                  .arg(rep["keptPartsLast"].toInt()));
    QJsonArray selected = rep["selected"].toArray(), picks = rep["picks"].toArray();
    check(selected.size() == 1 && !picks.isEmpty() && picks[0].toObject()["feature"].toString() == selected[0].toString(),
          "kept parts: a click after the partial redisplay still selects the owning feature");
  }
  // Alt+double-click retains the assembly whole-body selection while plain double-click edits.
  {
    QString base = tmp.filePath("body-double-click");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-body-double-click"));
    env.insert("CAD_MARKUP_DEMO_DOUBLE_CLICK", "body");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {examples.filePath("box_and_lid.cad.json"), "--shot", base + ".png", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "Alt double-click: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonArray picks = rep["picks"].toArray();
    check(picks.size() == 1 && picks[0].toObject()["kind"].toString() == "body",
          "Alt double-click: the whole assembly part is selected");
    check(rep["editFeature"].toString().isEmpty(),
          "Alt double-click: body selection does not open the feature editor");
  }
  // A message carries the full features of the selected part and one line per other part.
  {
    QString base = tmp.filePath("message-context");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-message-context"));
    env.insert("CAD_MARKUP_DEMO_CONTEXT", "lid");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {examples.filePath("box_and_lid.cad.json"), "--shot", base + ".png", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "message context: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    const QString context = rep["messageContext"].toString();
    check(context.contains("Features of part lid") && context.contains("{\"id\":\"lid_plate\""),
          "message context: the selected part's features come as full JSON");
    check(context.contains("Part box: 3 feature(s)") && !context.contains("\"thickness\""),
          "message context: the other part is one line, without its feature details");
  }
  // Release parts: every part gets rev A once; releasing again with nothing changed does nothing.
  {
    QString base = tmp.filePath("release-parts");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-release-parts"));
    env.insert("CAD_MARKUP_DEMO_RELEASE", "1");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {examples.filePath("box_and_lid.cad.json"), "--shot", base + ".png", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "release parts: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonObject revs = rep["partRevs"].toObject();
    check(revs["box"].toString() == "A" && revs["lid"].toString() == "A", "release parts: both parts are at rev A");
    check(rep["historySize"].toInt() == 1, "release parts: one undoable step; a second release with no change adds none");
  }
  // Folder labels select every feature below them, including nested folders, for model highlighting.
  {
    QString base = tmp.filePath("folder-selection");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-folder-selection"));
    env.insert("CAD_MARKUP_DEMO_FOLDER", "lid/Cover");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("part_folders.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "folder selection: app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QStringList selected;
    for (const QJsonValue& id : rep["selected"].toArray()) selected << id.toString();
    selected.sort();
    QStringList expected = {"lid_sketch", "lid_plate", "lip_sketch", "lip", "lid_hole"};
    expected.sort();
    check(selected == expected, "folder selection: parent folder selects all five nested features (" + selected.join(",") + ")");
    QStringList collapsed;
    for (const QJsonValue& id : rep["collapsedParts"].toArray()) collapsed << id.toString();
    collapsed.sort();
    check(collapsed == QStringList({"box", "lid"}), "folder selection: every part starts collapsed when the file opens");
  }
  // Command bar (SolidWorks style): Extruded Boss on a selected sketch opens the new feature's
  // options in place of the tree with OK / Cancel over the view; OK keeps it, Cancel removes it;
  // Fillet takes the edges selected before it.
  auto hasFeature = [](const QJsonObject& rep, const QString& name) {
    for (const QJsonValue& f : rep["docFeatures"].toArray())
      if (f.toObject()["name"].toString() == name) return true;
    return false;
  };
  {
    const QString folders = QDir(examples.filePath("../../app/tests")).absoluteFilePath("part_folders.cad.json");
    QJsonObject open = commandRun("extrude-open", folders, "select=lid_sketch;extrude");
    check(open["editing"].toString() == "extrude1" && hasFeature(open, "Boss-Extrude1"),
          "command extrude: a Boss-Extrude1 on the selected sketch is open for editing");
    check(open["statuses"].toObject()["extrude1"].toString() == "ok", "command extrude: the new extrude builds");
    check(open["cornerVisible"].toBool() && !open["treeVisible"].toBool(),
          "command extrude: options replace the tree, OK / Cancel over the view");
    check(open["previewFaces"].toInt() > 0, "command extrude: the feature being edited is drawn yellow");
    QJsonObject kept = commandRun("extrude-ok", folders, "select=lid_sketch;extrude;set=depth:4;accept");
    check(kept["editing"].toString().isEmpty() && hasFeature(kept, "Boss-Extrude1") && kept["treeVisible"].toBool() &&
              !kept["cornerVisible"].toBool(),
          "command extrude: OK keeps the feature and brings the tree back");
    check(kept["previewFaces"].toInt() == 0, "command extrude: after OK the yellow preview is gone");
    check(open["depthHandle"].toDouble() == 10, "command extrude: the depth arrow is shown, 10 mm long");
    QJsonObject dragged = commandRun("extrude-drag", folders, "select=lid_sketch;extrude;depthdrag=8");
    check(std::abs(dragged["depthHandle"].toDouble() - 8) < 0.05 && dragged["volume"].toDouble() < open["volume"].toDouble() - 1,
          "command extrude: dragging the depth arrow to 8 mm makes it 8 mm deep");
    check(kept["depthHandle"].toDouble() == 0, "command extrude: after OK the depth arrow is gone");
    QJsonObject parts = commandRun("parts-shift", folders, "partclick=box;partclick=lid:shift");
    check(parts["selected"].toArray().size() == 8, "tree: Shift-click selects every part from the first to the second (all 8 features)");
    QJsonObject fillet2 = commandRun("fillet-live", examples.filePath("bracket.cad.json"), "fillet;pick=edge:0");
    check(fillet2["previewOverlay"].toInt() > 0, "command fillet: the fillet shows yellow while edges are picked, before OK");
    {  // One fillet on several edges of different kinds, each added by a click in the view
      const QString bracket = examples.filePath("bracket.cad.json");
      QJsonObject mixed = commandRun("fillet-mixed", bracket, "fillet;wait=1500;viewpick=edge:4;wait=2000;viewpick=edge:6;wait=2000;viewpick=edge:7;wait=2000");
      check(mixed["editPicks"].toInt() == 3 && mixed["errors"].toInt() == 0 && mixed["volume"].toDouble() < 22264,
            "fillet: clicking a straight edge, then two hole edges, keeps all three in the one fillet");
      QJsonObject off = commandRun("fillet-unpick", bracket, "fillet;wait=1500;viewpick=edge:4;wait=2000;viewpick=edge:6;wait=2000;viewpick=edge:4;wait=2000");
      check(off["editPicks"].toInt() == 1, "fillet: clicking a picked edge again takes only that edge out");
      QJsonObject fresh = commandRun("sk-new-face", bracket, "select=base;pickfeature=base;sketch");
      check(fresh["editing"].toString() == "sketch1" && fresh["editMode"].toString() == "sketch",
            "Sketch on a face creates a profile instead of editing the owner's sketch");
      const QString rect = "sketch=XY;sk-rectangle;at=0,0;at=20,10";
      auto drawing = commandRun("sk-active-rectangle", bracket, rect);
      check(drawing["sketchToolChecked"].toBool() && drawing["sketchTool"].toString() == "rectangle",
            "Rectangle stays highlighted after drawing");
      auto saved = commandRun("sk-corner-save", bracket, rect + ";corner-ok");
      check(saved["editing"].toString().isEmpty() && hasFeature(saved, "Sketch1"), "corner check keeps the sketch");
      auto dropped = commandRun("sk-corner-drop", bracket, rect + ";corner-cancel");
      check(dropped["editing"].toString().isEmpty() && !hasFeature(dropped, "Sketch1"), "corner cross discards the sketch");
      auto boss = commandRun("sk-direct-boss", bracket, rect + ";sketch-extrude");
      check(boss["editing"].toString() == "extrude1" && boss["statuses"].toObject()["extrude1"].toString() == "ok",
            "Extrude from the drawing toolbar previews the active rectangle");
      QJsonObject onFace = commandRun("sk-on-face", bracket, "pickfeature=base;sk-circle;wait=2000");
      check(onFace["editMode"].toString() == "sketch" && onFace["sketchTool"].toString() == "circle",
            "sketch: Circle with a face picked starts a sketch on it with the circle tool");
    }
    {  // Sketch geometry drawn by hand drags and deletes, as in SolidWorks
      const QString bracket = examples.filePath("bracket.cad.json");
      auto only = [](const QJsonObject& rep) { const QJsonArray a = rep["sketchEntities"].toArray(); return a.size() == 1 ? a[0].toObject() : QJsonObject(); };
      const QJsonObject corner = only(commandRun("sk-drag-corner", bracket, "sketch=XY;tool=rectangle;at=0,0;at=20,10;tool=select;skdrag=20,10,30,15"));
      check(std::abs(corner["width"].toDouble() - 30) < 0.3 && std::abs(corner["height"].toDouble() - 15) < 0.3,
            "sketch: dragging a rectangle's far corner resizes it (20 x 10 -> 30 x 15)");
      const QJsonObject side = only(commandRun("sk-drag-side", bracket, "sketch=XY;tool=rectangle;at=0,0;at=20,10;tool=select;skdrag=10,0,10,-5"));
      check(std::abs(side["width"].toDouble() - 20) < 1e-6 && std::abs(side["height"].toDouble() - 15) < 0.3,
            "sketch: dragging a rectangle's bottom side down makes it taller");
      const QJsonObject line = only(commandRun("sk-drag-line", bracket, "sketch=XY;tool=line;at=0,30;at=20,30;endchain;tool=select;skdrag=10,30,10,40"));
      check(std::abs(line["start"].toArray()[1].toDouble() - 40) < 0.3, "sketch: dragging a line moves it");
      const QJsonObject circle = only(commandRun("sk-drag-circle", bracket, "sketch=XY;tool=circle;at=0,0;at=5,0;tool=select;skdrag=5,0,8,0"));
      check(std::abs(circle["r"].toDouble() - 8) < 0.3, "sketch: dragging a circle's edge changes its radius");
      const QJsonObject rest = only(commandRun("sk-delete-side", bracket, "sketch=XY;tool=rectangle;at=0,0;at=20,10;tool=select;at=10,0;skdelete"));
      check(rest["type"].toString() == "path" && rest["segments"].toArray().size() == 3, "sketch: Delete on one rectangle side leaves the other three");
      const QJsonObject gone = commandRun("sk-delete-line", bracket, "sketch=XY;tool=line;at=0,0;at=20,0;endchain;tool=select;at=10,0;skdelete");
      check(gone["sketchEntities"].toArray().isEmpty(), "sketch: Delete removes a selected line");
      // Smart Dimension: a value box at the dimension (no dialog), Enter sets it
      const QString external = "sketch=XY;sk-rectangle;at=5,2;at=10,6;sk-dimension;";
      auto outside = commandRun("sk-edge-gap", bracket, external + "at=10,4;at=30,4;skvalue=17");
      const auto profile = outside["sketchEntities"].toArray();
      check(profile.size() == 2 && profile[1].toObject()["construction"].toBool() &&
            std::abs(profile[0].toObject()["corner"].toArray()[0].toDouble() +
                     profile[0].toObject()["width"].toDouble() - 13) < 1e-5,
            "Smart Dimension sets a 17 mm gap to the model edge at x=30");
      auto origin = commandRun("sk-origin-gap", bracket, external + "at=0,0;at=5,4;skvalue=4");
      check(origin["sketchRelations"].toInt() == 1 && !origin["sketchValueBox"].toBool(),
            "Smart Dimension accepts the origin as the first reference");
      auto cancelled = commandRun("sk-edge-cancel", bracket, external + "at=30,4;at=10,4;tool=select");
      check(cancelled["sketchEntities"].toArray().size() == 1 && cancelled["sketchRelations"].toInt() == 0,
            "Leaving Smart Dimension before confirmation adds no construction geometry");
      // The 17 mm gap is drawn square to the two lines, across where they face each other (y 2..6).
      const QJsonArray gapLabel = outside["sketchDimensionLabels"].toObject()["relations.0"].toArray();
      check(gapLabel.size() == 2 && std::abs(gapLabel[0].toDouble() - 21.5) < 0.6 && std::abs(gapLabel[1].toDouble() - 4) < 0.6,
            "Smart Dimension between parallel lines sits square to them, not slanted (" +
                QString::number(gapLabel[0].toDouble()) + ", " + QString::number(gapLabel[1].toDouble()) + ")");
      const QString gap = external + "at=10,4;at=30,4;skvalue=17;tool=select;";
      auto moved = commandRun("sk-dim-drag", bracket, gap + "skdrag=21.5,4,21.5,9");
      const QJsonArray stored = moved["sketchRelationList"].toArray()[0].toObject()["label"].toArray();
      const QJsonArray movedLabel = moved["sketchDimensionLabels"].toObject()["relations.0"].toArray();
      check(stored.size() == 2 && std::abs(stored[1].toDouble() - 5) < 0.6 && movedLabel.size() == 2 &&
                std::abs(movedLabel[1].toDouble() - 9) < 0.6 && moved["sketchRelationList"].toArray()[0].toObject()["value"].toDouble() == 17,
            "dragging a dimension's label moves it (kept in the sketch) and keeps its value");
      auto deleted = commandRun("sk-dim-delete", bracket, gap + "at=21.5,4;skdelete");
      check(outside["sketchRelations"].toInt() == 1 && deleted["sketchRelations"].toInt() == 0 &&
                deleted["sketchEntities"].toArray().size() == 1 && deleted["sketchSelectedDimension"].toString().isEmpty(),
            "clicking a dimension and pressing Delete removes it (and the model edge projected for it)");
      // A fillet's round corner offers its center, as a circle does (the bracket's front corner, r 5).
      auto filletCenter = commandRun("sk-fillet-center", bracket, "sketch=XY;sk-rectangle;at=-10,-10;at=0,0;sk-dimension;at=-28.54,-18.54;at=-5,-10;skvalue=6");
      bool centerPicked = false;
      for (const QJsonValue& e : filletCenter["sketchEntities"].toArray()) {
        const QJsonArray p = e.toObject()["at"].toArray();
        centerPicked = centerPicked || (p.size() == 2 && std::abs(std::abs(p[0].toDouble()) - 25) < 1e-3 && std::abs(std::abs(p[1].toDouble()) - 15) < 1e-3);
      }
      check(centerPicked && filletCenter["sketchRelations"].toInt() == 1, "Smart Dimension picks the center of a fillet's round corner");
      {  // Sketch / Extrude with nothing selected: the next click on a blue plane, a face or a tree row says what to use
        const QString disc = tmp.filePath("disc.cad.json");
        QFile df(disc);
        if (df.open(QIODevice::WriteOnly))
          df.write(R"({"version": 1, "units": "mm", "features": [
            {"id": "s0", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 8}]},
            {"id": "disc", "type": "extrude", "name": "Disc", "sketch": "s0", "depth": 4}]})");
        df.close();
        // One run, many scenarios: each starts from the saved file (reload) and ends with a
        // checkpoint; the steps are clicks on the real buttons, tree rows and view.
        const QStringList scenarios = {
            "view=top;click=sketch;checkpoint=wait",
            "view=top;click=sketch;viewclick=16,-16,0;checkpoint=xy",
            "view=top;viewclick=16,-16,0;click=sketch;checkpoint=pre",
            "view=top;click=sketch;viewclick=0,0,4;checkpoint=face",
            "view=top;click=sketch;key=Escape;checkpoint=esc",
            "click=extrude;treeclick=s0;checkpoint=tree",
            "view=top;click=extrude;viewclick=16,-16,0;click=sk-line;at=12,-20;at=20,-20;at=20,-12;at=12,-12;at=12,-20;"
            "click=exit-sketch;accept;checkpoint=profile",
            "click=extrude-cut;treeclick=XZ;checkpoint=cut"};
        commandRun("plane-pick", disc, "fulltools;" + scenarios.join(";reload;") + ";reviewtools");
        auto at = [&](const QString& tag) {
          QFile f(tmp.filePath("command-plane-pick-" + tag + ".json"));
          return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
        };
        auto kinds = [](const QJsonObject& rep) { return rep["featureKinds"].toObject(); };
        auto clean = [](const QJsonObject& rep) { return rep["stepProblems"].toArray().isEmpty(); };
        const QJsonObject waiting = at("wait");
        check(clean(waiting) && waiting["planePick"].toString() == "sketch" && waiting["editing"].toString().isEmpty(),
              "Sketch with nothing selected waits for a plane (no menu)");
        const QJsonObject onPlane = at("xy");
        check(onPlane["editing"].toString() == "sketch1" && kinds(onPlane)["sketch1.plane"].toString() == "XY",
              "Sketch, then a click on the blue XY plane, sketches on XY");
        const QJsonObject pre = at("pre");
        check(pre["editing"].toString() == "sketch1" && kinds(pre)["sketch1.plane"].toString() == "XY",
              "a click on a blue plane, then Sketch, sketches on it");
        const QJsonObject onFace = at("face");
        check(onFace["editing"].toString() == "sketch1" && kinds(onFace)["sketch1.plane"].isObject(),
              "Sketch, then a click on a flat face, sketches on the face");
        const QJsonObject esc = at("esc");
        check(esc["planePick"].toString().isEmpty() && !kinds(esc).contains("sketch1"),
              "Esc (to whatever has the focus after clicking Sketch) stops choosing a plane");
        const QJsonObject useSketch = at("tree");
        check(useSketch["editing"].toString() == "extrude1" && kinds(useSketch)["extrude1.sketch"].toString() == "s0",
              "Extrude with nothing selected, then a sketch in the tree, extrudes that sketch");
        const QJsonObject newProfile = at("profile");
        check(clean(newProfile) && kinds(newProfile)["extrude1.sketch"].toString() == "sketch1" &&
                  std::abs(newProfile["volume"].toDouble() - (804.248 + 640)) < 1,
              "Extrude, a plane, a profile, Exit Sketch: the extrude carries on with the new sketch");
        const QJsonObject cutTree = at("cut");
        check(clean(cutTree) && cutTree["editing"].toString() == "sketch1" && kinds(cutTree)["sketch1.plane"].toString() == "XZ" &&
                  cutTree["pendingFeature"].toString() == "extrude-cut",
              "Extruded Cut, then the XZ plane in the tree, opens a sketch there for the cut");
      }
      const QString lineDim = "sketch=XY;tool=line;at=0,0;at=20,0;endchain;tool=dimension;at=10,0;at=10,10";
      check(commandRun("sk-dim-box", bracket, lineDim)["sketchValueBox"].toBool(), "Smart Dimension: a line, then a click to place it, opens the value box");
      const QJsonObject dim = only(commandRun("sk-dim-set", bracket, lineDim + ";skvalue=30"));
      const QJsonArray seg = dim["segments"].toArray();
      check(!seg.isEmpty() && std::abs(seg[0].toObject()["line"].toArray()[0].toDouble() - dim["start"].toArray()[0].toDouble() - 30) < 1e-6,
            "Smart Dimension: typing 30 and Enter makes the line 30 mm");
      // Select-then-relate: the relations that fit are offered; the first pick stays put
      const QString two = "sketch=XY;tool=line;at=0,0;at=20,4;endchain;tool=line;at=0,10;at=20,18;endchain;tool=select;at=10,2;skadd=10,14";
      const QJsonArray offered = commandRun("sk-offer", bracket, two)["sketchRelationsOffered"].toArray();
      check(offered.contains("parallel") && offered.contains("perpendicular") && !offered.contains("midpoint"),
            "relations: two lines offer parallel / perpendicular (not midpoint)");
      const QJsonArray par = commandRun("sk-parallel", bracket, two + ";skrelate=parallel")["sketchEntities"].toArray();
      check(par.size() == 2 && par[0].toObject()["segments"].toArray()[0].toObject()["line"].toArray()[1].toDouble() == 4,
            "relations: Parallel turns the second line, the first stays");
      const QJsonObject mid = commandRun("sk-midpoint", bracket, "sketch=XY;tool=line;at=0,0;at=20,0;endchain;tool=line;at=5,5;at=10,12;endchain;tool=select;at=5,5;skadd=12,0;skrelate=midpoint");
      check(mid["sketchRelationTypes"].toArray().contains("midpoint"), "relations: a point and a line offer and take Midpoint");
      const QJsonArray rel = commandRun("sk-relate-mode", bracket, "sketch=XY;tool=line;at=0,0;at=20,4;endchain;tool=line;at=0,10;at=20,18;endchain;tool=add-relation;at=10,2;at=10,14")["sketchRelationsOffered"].toArray();
      check(rel.contains("parallel"), "Add Relation: plain clicks add to the selection");
    }
    auto partOfNew = [](const QJsonObject& rep) { const QJsonArray a = rep["docFeatures"].toArray(); return a.isEmpty() ? QString() : a.last().toObject()["part"].toString(); };
    check(partOfNew(commandRun("part-row", folders, "partclick=box;chamfer")) == "box", "assembly: a chamfer with the Box part row selected goes in Box (not the last part)");
    check(partOfNew(commandRun("part-face", folders, "pick=face:0;shell")) == "box", "assembly: a shell on a picked Box face goes in Box");
    QJsonObject typed = commandRun("enter-once", examples.filePath("bracket.cad.json"), "fillet;pick=edge:0;type=r:2;enter");
    check(typed["editing"].toString() == "fillet1", "Enter in a box finishes the value, the feature stays open");
    QJsonObject twice = commandRun("enter-twice", examples.filePath("bracket.cad.json"), "fillet;pick=edge:0;type=r:2;enter;enter");
    check(twice["editing"].toString().isEmpty() && std::abs(twice["volume"].toDouble() - typed["volume"].toDouble()) < 1e-6,
          "a second Enter is OK, with the typed radius");
    QJsonObject lidFillet = commandRun("lid-fillet", folders, "partclick=lid;fillet;pick=edge:3");
    check(lidFillet["previewOverlay"].toInt() > 0, "assembly: the fillet preview on the lifted lid is drawn (on the lid as built)");
    {  // Measure: face-aware, as in SolidWorks
      const QJsonArray m = commandRun("measure-faces", examples.filePath("bracket.cad.json"),
                                      "measure=0,-12,5/0,17.5,40;measure=0,-12,5/0,15,25;measure=-20,-6.4,4/20,-6.4,4")["measures"].toArray();
      check(m.size() == 3 && m[0].toObject()["kind"].toString() == "normal" && std::abs(m[0].toObject()["length"].toDouble() - 35) < 1e-6,
            "measure: two parallel faces give the perpendicular distance (35 mm)");
      check(m.size() == 3 && m[1].toObject()["kind"].toString() == "angle" && std::abs(m[1].toObject()["angle"].toDouble() - 90) < 1e-6,
            "measure: two faces at an angle give the angle (90°)");
      check(m.size() == 3 && m[2].toObject()["kind"].toString() == "center" && std::abs(m[2].toObject()["length"].toDouble() - 40) < 1e-6,
            "measure: two holes give the center distance (40 mm)");
    }
    {  // Section View: reference, offset, rotation, a picked face
      const QJsonArray a = commandRun("section-top", examples.filePath("bracket.cad.json"), "section=top:2:30:0")["section"].toArray();
      check(a.size() == 6 && std::abs(a[4].toDouble() + 0.5) < 1e-6 && std::abs(a[5].toDouble() - std::sqrt(3.0) / 2) < 1e-6,
            "section: Top turned 30° about X");
      const QJsonArray f = commandRun("section-face", examples.filePath("bracket.cad.json"), "pick=face:0;section=face:1:0:0")["section"].toArray();
      check(f.size() == 6 && std::abs(f[5].toDouble() + 1) < 1e-6 && std::abs(f[2].toDouble() - 4) < 1e-6,
            "section: on a picked face, 1 mm into the part");
    }
    {  // Automatic sketch relations while drawing
      const QJsonArray r = commandRun("auto-relations", examples.filePath("bracket.cad.json"),
                                      "sketch=XY;tool=line;at=40,0;at=60,0;at=60,10;endchain;tool=line;at=60,10;at=45,25;endchain")["sketchRelationTypes"].toArray();
      check(r == QJsonArray({"horizontal", "vertical", "coincident"}), "sketch: lines drawn level / plumb / on an end get Horizontal, Vertical, Coincident");
    }
    {  // Sketch tools: Convert Entities, Tangent Arc, Sketch Chamfer
      const QString bracket = examples.filePath("bracket.cad.json");
      const QJsonArray c = commandRun("convert", bracket, "sketch=XY;tool=convert;at=21.7,-8")["sketchEntities"].toArray();
      check(c.size() == 1 && c[0].toObject()["converted"].toBool(), "sketch: Convert Entities copies a model edge (a hole) into the sketch");
      const QJsonArray t = commandRun("tangent-arc", bracket, "sketch=XY;tool=line;at=0,0;at=10,0;endchain;tool=tangent-arc;at=10,0;at=20,10")["sketchEntities"].toArray();
      const QJsonArray through = t.size() == 2 ? t[1].toObject()["segments"].toArray()[0].toObject()["arc"].toObject()["through"].toArray() : QJsonArray();
      check(through.size() == 2 && std::abs(through[0].toDouble() - (10 + 10 * std::sqrt(0.5))) < 1e-6 && std::abs(through[1].toDouble() - (10 - 10 * std::sqrt(0.5))) < 1e-6,
            "sketch: Tangent Arc leaves the line's end along the line");
      const QJsonArray ch = commandRun("sketch-chamfer", bracket, "sketch=XY;tool=line;at=0,0;at=10,0;at=10,10;endchain;chamfer=0:segments.0:2")["sketchEntities"].toArray();
      const QJsonArray seg = ch.size() == 1 ? ch[0].toObject()["segments"].toArray() : QJsonArray();
      check(seg.size() == 3 && seg[0].toObject()["line"].toArray() == QJsonArray({8, 0}) && seg[1].toObject()["line"].toArray() == QJsonArray({10, 2}),
            "sketch: Sketch Chamfer cuts the corner 2 mm each way (old relations dropped)");
      const double plain = commandRun("extrude-plain", bracket, "select=base_sketch;extrude;accept")["volume"].toDouble();
      const double drafted = commandRun("extrude-draft", bracket, "select=base_sketch;extrude;set=draft:3;accept")["volume"].toDouble();
      check(drafted > 0 && drafted < plain, "extrude: a draft angle makes the boss smaller");
      const QString sl = QDir(examples.filePath("../../app/tests")).absoluteFilePath("sweep_loft.cad.json");
      QJsonObject sw = commandRun("sweep", sl, "select=profile,path;sweep;accept");
      check(hasFeature(sw, "Sweep1") && std::abs(sw["volume"].toDouble() - 436.05) < 1, "command sweep: a circle along a line and an arc");
      QJsonObject lf = commandRun("loft", sl, "select=base,top;loft;accept");
      check(hasFeature(lf, "Loft1") && std::abs(lf["volume"].toDouble() - 840) < 1e-3, "command loft: a 12 mm square up to a 6 mm square (840 mm³)");
    }
    {  // Fillet / chamfer types, Draft, Rib, Wrap, undo inside an edit
      const QString bracket = examples.filePath("bracket.cad.json");
      const double constant = commandRun("fillet-const", bracket, "fillet;pick=edge:0;accept")["volume"].toDouble();
      check(commandRun("fillet-var", bracket, "fillet;pick=edge:0;set=r2:3;accept")["volume"].toDouble() < constant - 1,
            "fillet: variable size (1 -> 3) removes more than constant 1");
      QJsonObject face = commandRun("fillet-face", bracket, R"(fillet;set=faces:{"normal":"+z","feature":"base"};accept)");
      check(hasFeature(face, "Fillet1") && face["volume"].toDouble() < commandRun("plain", bracket, "")["volume"].toDouble(),
            "fillet: face fillet rounds the edges around a face");
      const double one = commandRun("chamfer-d", bracket, "chamfer;pick=edge:0;set=d:0.5;accept")["volume"].toDouble();
      check(commandRun("chamfer-dd", bracket, "chamfer;pick=edge:0;set=d:0.5;set=d2:0.8;accept")["volume"].toDouble() < one - 1e-3,
            "chamfer: distance-distance 0.5 x 0.8 removes more than 0.5 x 0.5");
      const QString rw = QDir(examples.filePath("../../app/tests")).absoluteFilePath("rib_wrap.cad.json");
      const double before = commandRun("rw-plain", rw, "")["volume"].toDouble();
      QJsonObject rib = commandRun("rib", rw, "select=rs;rib;accept");
      check(hasFeature(rib, "Rib1") && std::abs(rib["volume"].toDouble() - before - 588) < 15, "command rib: a 2 mm gusset fills the corner (around the post)");
      QJsonObject wrap = commandRun("wrap", rw, "select=lbl;wrap;accept");
      check(hasFeature(wrap, "Wrap1") && std::abs(wrap["volume"].toDouble() - before - 9.9) < 0.1,
            "command wrap: a 3 x 3 square rolled onto the r 5 post, raised 1 mm (9 + 4.5 / r)");
      QJsonObject draft = commandRun("draft", rw, R"(draft;set=faces:[{"normal":"+x","feature":"base"}];accept)");
      check(hasFeature(draft, "Draft1") && draft["volume"].toDouble() < before - 1, "command draft: the base's end face leans in");
      const double r2 = commandRun("edit-r2", bracket, "fillet;pick=edge:0;set=r:2")["volume"].toDouble();
      const double r3 = commandRun("edit-r3", bracket, "fillet;pick=edge:0;set=r:3")["volume"].toDouble();
      QJsonObject undo = commandRun("edit-undo", bracket, "fillet;pick=edge:0;set=r:2;set=r:3;undo");
      check(undo["editing"].toString() == "fillet1" && std::abs(undo["volume"].toDouble() - r2) < 1e-6, "Ctrl+Z inside an edit steps back one change and keeps the edit open");
      QJsonObject redo = commandRun("edit-redo", bracket, "fillet;pick=edge:0;set=r:2;set=r:3;undo;redo");
      check(redo["editing"].toString() == "fillet1" && std::abs(redo["volume"].toDouble() - r3) < 1e-6, "Ctrl+Y inside an edit steps forward again");
      QJsonObject wrong = commandRun("whats-wrong", bracket, "chamfer;pick=edge:0;set=d:5;accept");
      const QJsonArray items = wrong["whatsWrong"].toArray();
      check(items.size() == 1 && items[0].toObject()["feature"].toString() == "chamfer1" && !items[0].toObject()["fix"].toString().isEmpty() &&
                wrong["whatsWrongButton"].toString().contains("1 error"),
            "What's Wrong lists the failed chamfer with its fix, and the status bar button shows 1 error");
    }
    {  // Views, Select Other, assemblies (isolate, mates, interference, explode, edit in context), reference geometry
      const QString bracket = examples.filePath("bracket.cad.json");
      const QString pf = QDir(examples.filePath("../../app/tests")).absoluteFilePath("part_folders.cad.json");
      QJsonObject views = commandRun("view-history", bracket, "preset=top;preset=front;prevview");
      check(views["viewCube"].toBool() && views["viewHistory"].toInt() == 1 && std::abs(views["viewDir"].toArray()[2].toDouble() + 1) < 1e-6,
            "view cube shown; Previous View goes back from Front to Top");
      check(commandRun("select-other", bracket, "view=front")["underCenter"].toArray().size() >= 2, "Select Other lists the faces behind the front one");
      check(commandRun("isolate", pf, "partaction=isolate:lid")["hiddenParts"].toArray() == QJsonArray({"box"}), "Isolate hides every other part");
      const auto vis = commandRun("visibility-history", pf,
          "partaction=transparent:lid;partaction=hide:box;partaction=hide:lid;partaction=hide:lid;"
          "undo;checkpoint=one;redo;checkpoint=both;partaction=showall:;undo;checkpoint=restored;"
          "undo;partaction=isolate:box;undo;checkpoint=branch;reload");
      auto visibilityState = [&](const QString& name) {
        QFile f(tmp.filePath("command-visibility-history-" + name + ".json"));
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
      };
      for (const QString& name : {QString("one"), QString("branch")}) {
        const auto state = visibilityState(name);
        check(state["hiddenParts"].toArray() == QJsonArray({"box"}) &&
              state["transparentParts"].toArray() == QJsonArray({"lid"}) &&
              !state["isolated"].toBool() && !state["modelDirty"].toBool(),
              "Undo restores earlier hidden and transparent parts without editing the model");
      }
      check(visibilityState("both")["hiddenParts"].toArray().size() == 2 &&
            visibilityState("restored")["hiddenParts"].toArray().size() == 2,
            "Redo hide and undo Show all parts");
      check(vis["undoEnabled"] == false && vis["redoEnabled"] == false &&
            vis["hiddenParts"].toArray().isEmpty(), "Reload resets visibility history");
      QJsonObject ctx = commandRun("edit-in-context", pf, "partaction=editpart:lid;select=box_sketch;fillet");
      const QJsonArray df = ctx["docFeatures"].toArray();
      check(ctx["activePart"].toString() == "lid" && ctx["transparentParts"].toArray() == QJsonArray({"box"}) &&
                !df.isEmpty() && df.last().toObject()["part"].toString() == "lid",
            "Edit Part in context: the other parts fade and a new feature goes into the part being edited");
      const QJsonArray before = commandRun("interference", pf, "interference")["interference"].toArray();
      check(before.size() == 1 && before[0].toObject()["overlap"].toDouble() == 0 && std::abs(before[0].toObject()["clearance"].toDouble() - 12) < 0.01,
            "Interference Detection: the lifted lid clears the box by 12 mm");
      const QJsonArray mated = commandRun("mate", pf, "pick=face:22,9;mate;wait=2000;interference")["interference"].toArray();
      check(mated.size() == 1 && mated[0].toObject()["clearance"].toDouble() == 0, "Mate: the lid's underside goes onto the box rim (they touch)");
      check(commandRun("explode", pf, "explode")["exploded"].toInt() == 2, "Exploded View moves both parts apart");
      const QJsonObject triad = commandRun("triad", pf, "triad=lid:2:-5;wait=1500;interference");
      const QJsonArray moved = triad["interference"].toArray();
      check(triad["triadPart"].toString() == "lid" && moved.size() == 1 && std::abs(moved[0].toObject()["clearance"].toDouble() - 7) < 0.01,
            "Move with Triad: dragging the lid's z arrow 5 down leaves 7 mm of clearance");
      const QJsonObject motion = commandRun("motion", pf, "motion=lid");
      check(motion["motion"].toObject()["frames"].toInt() == 36 && motion["motion"].toObject()["collision"].isNull(),
            "Motion Study: the lifted lid turns all the way round without hitting the box");
      const QJsonObject states = commandRun("display-states", pf, "partaction=isolate:lid;displaystate=save:Lid only;partaction=showall:;displaystate=Lid only");
      check(states["displayState"].toString() == "Lid only" && states["hiddenParts"].toArray() == QJsonArray({"box"}),
            "Display States: a saved state brings back its hidden parts");
    }
    {  // Drag handles, Instant3D, Measure extras, Mass / Section Properties, Draft Analysis, hover tooltips
      const QString bracket = examples.filePath("bracket.cad.json");
      check(commandRun("section-arrow", bracket, "section=front:2:0:0;depthdrag=6")["section"].toArray()[1].toDouble() == 6,
            "Section View: dragging the plane's arrow moves the cut from 2 to 6 mm");
      check(std::abs(commandRun("instant3d", bracket, "pick=face:0;depthdrag=8;wait=1500")["volume"].toDouble() - 34183.62) < 1,
            "Instant3D: dragging a picked extrude face's arrow sets its depth 5 to 8");
      check(commandRun("measure-xyz", bracket, "measure=-20,-15,5/25,-5,5")["measureInfo"].toString().contains("dX 44.92  dY 10.06  dZ 0.00"),
            "Measure shows the XYZ deltas");
      const QJsonObject mass = commandRun("mass", bracket, R"(meta=material:"Aluminum 6061";mass;draftanalysis;tip=base;section=front:0:0:0;wait=1500)");
      check(std::abs(mass["mass"].toObject()["mass"].toDouble() - 60.115) < 0.01, "Mass Properties: the aluminum bracket weighs 60.1 g");
      check(mass["draftAnalysis"].toArray() == QJsonArray({6, 1, 9}), "Draft Analysis counts positive, negative and need-draft faces");
      check(mass["lastTip"].toString().contains("Depth: 5 mm = t"), "hover tooltip shows the feature's dimensions");
      check(std::abs(mass["sectionProps"].toObject()["area"].toDouble() - 300) < 0.01, "Section Properties: the cut's area");
    }
    {  // Workflow: configurations, tree filter, gestures, appearances, drawings, pack and go, custom keys, progress, panel groups
      const QString bracket = examples.filePath("bracket.cad.json");
      const QString out = tmp.path();  // drawings go to the test's temp folder, not the source tree
      QJsonObject wf = commandRun("workflow", bracket, R"(filter=hole;gesture=0,-60;meta=appearance:{"features":{"base":"#ff0000"}};wait=1000)");
      check(wf["treeVisibleFeatures"].toInt() == 2, "feature tree filter shows only the matching features");
      check(wf["viewDir"].toArray()[2].toDouble() == -1, "mouse gesture up turns to the Top view");
      check(wf["coloredFaces"].toInt() == 6, "Appearance colors the feature's faces");
      const QJsonObject cfg = commandRun("configurations", bracket, R"(meta=configurations:{"Long":{"parameters":{"w":80}}};meta=configuration:"Long";wait=1500)");
      check(std::abs(cfg["volume"].toDouble() - 29764.77) < 1, "a configuration's parameter values rebuild the part");
      const QJsonObject dwg = commandRun("drawing", bracket, "drawing=" + out + "/test-drawing.dxf;shortcut=draft-analysis:Ctrl+Alt+D;key=Ctrl+Alt+D");
      check(dwg["drawing"].toObject()["error"].toString().isEmpty() && dwg["drawing"].toObject()["visible"].toInt() > 50 &&
                dwg["drawing"].toObject()["hidden"].toInt() > 0,
            "Drawing: four views with visible and hidden lines, exported to DXF");
      const QJsonObject more = commandRun("drawing-more", bracket, "drawingviews=section,detail;drawing=" + out + "/test-drawing-more.png");
      QStringList texts;
      for (const QJsonValue& t : more["drawing"].toObject()["texts"].toArray()) texts << t.toString();
      check(texts.contains("SECTION A-A") && !texts.filter("DETAIL B").isEmpty() && !texts.filter("Ø").isEmpty(),
            "Drawing: section A-A, detail B and hole diameters (" + texts.join(" | ") + ")");
      check(std::abs(more["drawing"].toObject()["sectionAt"].toDouble() + 8) < 0.5,  // the base holes' row (y = -8), not the plate's middle
            "Drawing: Section A-A cuts through the row of holes by itself");
      const QJsonObject typedCut = commandRun("drawing-cut", bracket, "drawingviews=section,cuty=-10;drawing=" + out + "/test-drawing-cut.png");
      check(std::abs(typedCut["drawing"].toObject()["sectionAt"].toDouble() + 10) < 1e-6, "Drawing: a typed cut position moves Section A-A");
      check(dwg["customKeys"].toObject()["draft-analysis"].toString() == "Ctrl+Alt+D" && dwg["draftAnalysis"].toArray().size() == 3,
            "a custom keyboard shortcut runs its command");
      check(dwg["progress"].toArray()[1].toInt() == 8, "rebuild progress counts the features");
      const QJsonObject panel = commandRun("panel-groups", bracket, "select=base;fillet;fold=Fillet");
      const QJsonObject open = commandRun("panel-groups-open", bracket, "select=base;fillet;unfold=Fillet");
      const QString pf = QDir(examples.filePath("../../app/tests")).absoluteFilePath("part_folders.cad.json");
      const QJsonObject reopened = commandRun("open-another", pf, "explode;open=" + bracket);
      check(reopened["shownShapes"].toInt() == 1 && reopened["bodyObjects"].toInt() == 1 && reopened["exploded"].toInt() == 0,
            "opening another model shows only that model (nothing of the last one stays)");
      check(panel["panelGroups"].toArray().size() == 2 && panel["panelRows"].toInt() < open["panelRows"].toInt(),
            "edit panel: group boxes fold away");
      // Analyses, textures, Move Body triad, 3D sketch by hand, Instant3D on a fillet
      const QJsonObject thick = commandRun("thickness", bracket, "thickness=1");
      check(thick["analysis"].toObject()["kind"].toString() == "thickness" && thick["faceColors"].toInt() > 10 &&
                thick["analysis"].toObject()["min"].toDouble() > 0 && thick["analysis"].toObject()["min"].toDouble() <= 5 + 1e-6,
            "Thickness Analysis colors the faces; the bracket's thinnest wall is at most its 5 mm plate");
      const QString uc = QDir(examples.filePath("../../app/tests")).absoluteFilePath("undercut.cad.json");
      check(thick["legend"].toString().contains("under 1 mm"), "Thickness Analysis shows a color legend");
      const QJsonObject sideways = commandRun("undercut-x", bracket, "undercut=1,0,0");
      check(sideways["analysis"].toObject()["pull"].toArray()[0].toDouble() == 1 && sideways["analysis"].toObject()["trapped"].toInt() > 0,
            "Undercut Analysis along a chosen direction (+X): the base holes are trapped");
      const QJsonObject under = commandRun("undercut", uc, "undercut");
      check(under["analysis"].toObject()["trapped"].toInt() == 2 && under["faceColors"].toInt() == 2,
            "Undercut Analysis: the two plates' inner faces are trapped along Z");
      check(commandRun("texture", bracket, "texture=:wood;wait=500")["texturedParts"].toInt() == 1, "Texture: wood on the whole part");
      const double vol = commandRun("plain-volume", bracket, "")["volume"].toDouble();
      const QJsonObject moved = commandRun("move-body", bracket, "triad=#body:0:10;wait=1500;triad=#body:2:90:rotate;wait=1500");
      check(hasFeature(moved, "Body-Move1") && moved["statuses"].toObject()["move_body1"].toString() == "ok" &&
                std::abs(moved["volume"].toDouble() - vol) < 1e-6 && moved["docFeatures"].toArray().size() == 9,
            "Move with Triad on a single part: one Move Body feature holds the move and the turn");
      const QJsonObject drawn = commandRun("draw3d", bracket, "draw3d;draw3d=0,0,40/20,0,40/20,20,40;draw3d");
      check(drawn["statuses"].toObject()["sketch3d1"].toString() == "ok" && hasFeature(drawn, "3DSketch1"),
            "3D Sketch drawn by hand: three clicks make a 3D sketch");
      check(drawn["sketch3dLines"].toInt() == 2, "3D Sketch: the finished sketch stays drawn in the view (2 lines)");
      const QJsonObject flat = commandRun("flat-not-sheet", bracket, "flat-pattern");
      check(flat["docFeatures"].toArray().size() == 8, "Flat Pattern on a part that is not sheet metal adds nothing (it says why)");
      const QString lid = examples.filePath("box_and_lid.cad.json");
      const QString strip = QDir(examples.filePath("../../app/tests")).absoluteFilePath("plate.cad.json");
      const auto impact=commandRun("impact",QDir(examples.filePath("../../app/tests")).absoluteFilePath("impact.cad.json"),
                                   "click=live-fea;fea=frame:12");
      auto dynamic=impact["fea"].toObject();
      check(dynamic["bodies"].toInt()==2 && dynamic["samples"].toInt()==80 && dynamic["index"].toInt()==12 &&
            dynamic["peakMPa"].toDouble()>0,"Evaluate starts the preset impact study without a selection");
      const auto plate = commandRun("plate", strip,
          "partaction=flexible:strip;fea=focus;fea=hold;fea=spring;fea=grip:44,0,0,-4;checkpoint=pull;"
          "fea=release;checkpoint=free;fea=exit");
      auto fea = [&](const QString& tag) {
        QFile file(tmp.filePath("command-" + tag + ".json"));
        check(file.open(QIODevice::ReadOnly), "plate checkpoint " + tag);
        return QJsonDocument::fromJson(file.readAll()).object()["fea"].toObject();
      };
      const auto pulled = fea("plate-pull"), free = fea("plate-free");
      check(pulled["spring"].toBool() && pulled["held"].toInt() == 1 && pulled["moveMM"].toDouble() > 0 &&
            pulled["stressMPa"].toDouble() > 0 && pulled["gripN"].toDouble() > 0, "plate: hold a spring drag");
      check(std::abs(free["moveMM"].toDouble(-1)) < 1e-6 && free["peakMPa"].toDouble() > 0 && free["held"].toInt() == 0,
            "plate: release restores the unloaded shape and retains the peak");
      check(plate["fea"].isNull() && plate["historySize"].toInt(-1) == 0, "plate: exit without a document edit");
      // Move the round stop 1 mm into the strip, then pull the strip clear.
      // Reset must restore the initial load without retaining the held grip.
      QFile source(strip);
      check(source.open(QIODevice::ReadOnly), "plate: read strip");
      auto loaded = QJsonDocument::fromJson(source.readAll()).object();
      auto parts = loaded["parts"].toArray();
      auto pin = parts.at(1).toObject();
      pin["at"] = QJsonArray{43, 9, 0};
      parts[1] = pin;
      loaded["parts"] = parts;
      QFile fixture(tmp.filePath("preloaded.cad.json"));
      check(fixture.open(QIODevice::WriteOnly) && fixture.write(QJsonDocument(loaded).toJson()) > 0, "plate: write loaded strip");
      fixture.close();
      const auto loadedReport = commandRun("plate-load", fixture.fileName(),
          "partaction=flexible:strip;fea=focus;checkpoint=start;fea=hold;fea=grip:44,-1,0,-3;checkpoint=clear;fea=reset");
      const auto reset = loadedReport["fea"].toObject();
      const auto startLoad = fea("plate-load-start"), clear = fea("plate-load-clear");
      check(startLoad["contactN"].toDouble() > 0 && startLoad["stressMPa"].toDouble() > 0, "plate: preload on entry");
      check(clear["held"].toInt() == 1 && clear["contactN"].toDouble(-1) == 0, "plate: pull clear of stop");
      check(reset["held"].toInt(-1) == 0 && reset["contactN"] == startLoad["contactN"] &&
            reset["peakMPa"] == startLoad["stressMPa"], "plate: reset restores preload and clears stress history");
      // Burst moves are coalesced. Grab the moved part again and retrace the
      // same distance in four separate solves. No drag edits the document.
      const QJsonObject drag = commandRun("drag-return", lid,
          "view=top;partdrag=lid:40,0;checkpoint=out;partdrag=lid:-40,0,4");
      QFile dragCheckpoint(tmp.filePath("command-drag-return-out.json"));
      check(dragCheckpoint.open(QIODevice::ReadOnly), "part drag: first checkpoint written");
      auto originX = [](const QJsonObject& state) {
        return state["dragged"].toObject()["lid"].toObject()["origin"].toArray().at(0).toDouble(1e6);
      };
      const auto away = QJsonDocument::fromJson(dragCheckpoint.readAll()).object();
      check(away["dragged"].toObject().size() == 1 && std::abs(originX(away)) > 0.1,
            "part drag: the lid follows the release, leaving the box behind");
      // Allow two pixels out of 40 for the two screen-to-model picks and rounding.
      check(drag["dragStepMs"].toArray().size() == 4 && std::abs(originX(drag)) < std::abs(originX(away)) * 0.05 &&
                drag["historySize"].toInt() == 0, "part drag: re-grab and return without an edit");
      const QJsonObject liftY = commandRun("triad-drag", lid, "partclick=lid;triaddrag=lid:1:0.5;wait=1500");
      const QJsonArray at = liftY["docParts"].toArray()[1].toObject()["at"].toArray();
      check(at.size() == 3 && at[1].toDouble() > 1, "Move with Triad: dragging the Y arrow outward moves the part +Y");
      const QJsonObject inst = commandRun("instant3d-fillet", bracket, "pickfeature=bend");
      check(inst["handleKey"].toString() == "r" && std::abs(inst["depthHandleValue"].toDouble() - 2) < 1e-9,
            "Instant3D: a picked fillet face shows a radius arrow (r 2)");
      const QJsonObject bigger = commandRun("instant3d-fillet-drag", bracket, "pickfeature=corners;depthdrag=3;wait=1500");
      check(std::abs(bigger["volume"].toDouble() - vol) > 1, "Instant3D: dragging the fillet's arrow changes its radius (corner r 5 to 3)");
      check(bigger["handleKey"].toString() == "r" && std::abs(bigger["depthHandleValue"].toDouble() - 3) < 1e-6,
            "Instant3D: the radius arrow stays after the drag, ready for the next one");
      const QJsonObject afterMove = commandRun("instant3d-after-move", bracket, "triad=#body:0:10;wait=1500;triad=#body;pickfeature=corners;wait=500");
      check(afterMove["handleKey"].toString() == "r", "Instant3D: a fillet's arrow still shows after a Move Body");
      const QJsonObject trimmed = commandRun("trim", bracket, "trim;set=offset:3;accept");
      check(trimmed["statuses"].toObject()["trim1"].toString() == "ok" && std::abs(trimmed["volume"].toDouble() - 7113.33) < 1,
            "Surface Trim cuts the bracket at z = 3 (only the base plate stays)");
    }
    QJsonObject dropped = commandRun("extrude-cancel", folders, "select=lid_sketch;extrude-cut;cancel");
    check(dropped["editing"].toString().isEmpty() && !hasFeature(dropped, "Cut-Extrude1"),
          "command extruded cut: Cancel removes the new feature");
    QJsonObject nothing = commandRun("extrude-nosketch", folders, "extrude");
    check(nothing["editing"].toString().isEmpty() && !hasFeature(nothing, "Boss-Extrude1"),
          "command extrude: without a sketch selected nothing is added");
    QJsonObject fillet = commandRun("fillet", examples.filePath("bracket.cad.json"), "pick=edge:0,2;fillet");
    check(fillet["editing"].toString() == "fillet1" && fillet["statuses"].toObject()["fillet1"].toString() == "ok",
          "command fillet: the edges selected before it are filleted");
    // Sketching by hand (M2): a chain of lines closed on its start is a profile; a centerline is
    // reference geometry; Trim cuts at crossings; a sketch on a picked flat face extrudes from it.
    const QString bracket = examples.filePath("bracket.cad.json");
    const QString square = "sketch=XY;at=0,0;at=20,0;at=20,20;at=0,20;at=0,0";
    QJsonObject drawn = commandRun("sketch-draw", bracket, square + ";tool=centerline;at=10,-5;at=10,25;tool=circle;at=40,0;at=43,0");
    const QJsonArray entities = drawn["sketchEntities"].toArray();
    check(drawn["editing"].toString() == "sketch1" && entities.size() == 3 &&
              entities[0].toObject()["type"].toString() == "path" && !entities[0].toObject().contains("open") &&
              entities[0].toObject()["segments"].toArray().size() == 4,
          "sketch: a chain of lines ending on its start is a closed profile");
    check(entities.size() == 3 && entities[1].toObject()["type"].toString() == "line" &&
              entities[1].toObject()["construction"].toBool(),
          "sketch: a centerline is construction geometry");
    QJsonObject trimmed = commandRun("sketch-trim", bracket, square + ";tool=centerline;at=10,-5;at=10,25;tool=trim;at=15,0");
    const QJsonObject piece = trimmed["sketchEntities"].toArray().first().toObject();
    check(piece["open"].toBool() && piece["segments"].toArray().size() == 4, "sketch: Trim cuts the square open at the centerline");
    QJsonObject offset = commandRun("sketch-offset", bracket, square + ";pickent=0;offset=2");
    check(offset["sketchEntities"].toArray().size() == 2, "sketch: Offset Entities adds a copy");
    QJsonObject onFace = commandRun("sketch-face", bracket, "pick=face:5;sketch;at=0,0;at=4,0;at=4,4;at=0,4;at=0,0;extrude;accept");
    check(onFace["statuses"].toObject()["sketch1"].toString() == "ok" && onFace["statuses"].toObject()["extrude1"].toString() == "ok",
          "sketch: a sketch on a picked flat face extrudes");
    // Revolve (M3): a centerline in the sketch is the axis. A 10 x 10 profile 10..20 mm from it
    // makes a ring of pi (20^2 - 10^2) 10.
    QJsonObject plain = commandRun("revolve-none", bracket, "");
    QJsonObject ring = commandRun("revolve-axis", bracket, "sketch=XZ;tool=rectangle;at=60,0;at=70,10;tool=centerline;at=50,-10;at=50,20;revolve;accept");
    check(ring["statuses"].toObject()["revolve1"].toString() == "ok" &&
              std::abs(ring["volume"].toDouble() - plain["volume"].toDouble() - M_PI * 300 * 10) < 1,
          "revolve: the sketch centerline is the axis");
    // Reference geometry (M4): an offset plane holds a sketch; planes and axes show in the view.
    QJsonObject ref = commandRun("ref-geometry", bracket,
                                 "ref-plane;set=offset:30;accept;select=plane1;sketch;tool=circle;at=0,0;at=5,0;extrude;set=direction:reverse;accept;ref-axis;accept");
    const QJsonObject refStatus = ref["statuses"].toObject();
    check(refStatus["plane1"].toString() == "ok" && refStatus["sketch1"].toString() == "ok" && refStatus["extrude1"].toString() == "ok" &&
              refStatus["axis1"].toString() == "ok" && std::abs(ref["volume"].toDouble() - plain["volume"].toDouble() - M_PI * 25 * 10) < 1,
          "reference geometry: a sketch on an offset plane extrudes");
    check(ref["refGeometry"].toInt() == 2, "reference geometry: the plane and the axis are shown");
    // Rollback bar (M4): dragged below Base plate the later features are rolled back; dragged to the end they return.
    QJsonObject rolled = commandRun("rollbar", bracket, "rollbar=base");
    check(rolled["rollback"].toString() == "base" && rolled["volume"].toDouble() < plain["volume"].toDouble(),
          "rollback bar: dragged up, the model rolls back");
    QJsonObject back = commandRun("rollbar-end", bracket, "rollbar=base;rollbar=end");
    check(back["rollback"].isNull() && std::abs(back["volume"].toDouble() - plain["volume"].toDouble()) < 1e-6,
          "rollback bar: dragged to the end, every feature is back");
  }
  // Folder suppression includes nested folders and forms one undo step.
  for (const QString& action : {QString("suppressed"), QString("restored")}) {
    QString base = tmp.filePath("folder-suppress-" + action);
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-folder-suppress-" + action));
    env.insert("CAD_MARKUP_DEMO_FOLDER_SUPPRESS", "lid/Cover");
    if (action == "restored") env.insert("CAD_MARKUP_DEMO_FOLDER_UNDO", "1");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    QString fixture = QDir(examples.filePath("../../app/tests")).absoluteFilePath("part_folders.cad.json");
    p.start(exe, {fixture, "--shot", base + ".png", "--light"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "folder suppress " + action + ": app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QStringList suppressed;
    for (const QJsonValue& id : rep["suppressedFeatures"].toArray()) suppressed << id.toString();
    suppressed.sort();
    QStringList lid = {"lid_sketch", "lid_plate", "lip_sketch", "lip", "lid_hole"};
    lid.sort();
    check(suppressed == (action == "suppressed" ? lid : QStringList()),
          "folder suppress " + action + ": the whole nested folder changes together");
    check(rep["historySize"].toInt() == (action == "suppressed" ? 1 : 0),
          "folder suppress " + action + ": suppression is one history step and undo restores it");
  }
  // Visibility changes update their states and restore them without a document rebuild.
  for (const QString& action : {QString("changed"), QString("restored")}) {
    QString base = tmp.filePath("part-states-" + action);
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-part-states-" + action));
    env.insert("CAD_MARKUP_DEMO_PARTS", action == "changed" ? "hide=box;transparent=lid" : "hide=box;hide=lid;show=box;show=lid;transparent=lid;opaque=lid");
    env.remove("CAD_MARKUP_DEMO_SEND");
    p.setProcessEnvironment(env);
    p.start(exe, {examples.filePath("box_and_lid.cad.json"), "--shot", base + ".png", "--dark"});
    bool done = p.waitForFinished(90000);
    if (!done) p.kill();
    check(done && p.exitCode() == 0, "part states " + action + ": app ran and quit");
    QFile rf(base + "-report.json");
    QJsonObject rep = rf.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(rf.readAll()).object() : QJsonObject();
    QJsonArray hidden = rep["hiddenParts"].toArray(), transparent = rep["transparentParts"].toArray();
    if (action == "changed") {
      check(hidden.size() == 1 && hidden[0].toString() == "box", "part states changed: box is hidden");
      check(transparent.size() == 1 && transparent[0].toString() == "lid", "part states changed: lid is transparent");
    } else {
      check(hidden.isEmpty() && transparent.isEmpty(), "part states restored: show and opaque restore both parts");
    }
  }
  if (failures) {
    tmp.setAutoRemove(false);
    std::printf("kept the images in %s\n", qPrintable(QDir::toNativeSeparators(tmp.path())));
  }
  std::printf("%d failure(s)\n", failures);
  return failures ? 1 : 0;
}
