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
  struct Run { QString file, theme; };
  const QList<Run> runs = {{"bracket.cad.json", "--light"}, {"bracket.cad.json", "--dark"},
                           {"enclosure.cad.json", "--light"}, {"knob.cad.json", "--dark"},
                           {"flange.cad.json", "--light"}};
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
  if (failures) {
    tmp.setAutoRemove(false);
    std::printf("kept the images in %s\n", qPrintable(QDir::toNativeSeparators(tmp.path())));
  }
  std::printf("%d failure(s)\n", failures);
  return failures ? 1 : 0;
}
