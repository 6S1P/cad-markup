// KiCad boards: finding kicad-cli, the STEP cache, and (when KiCad is installed) a real export
// of test/tiny.kicad_pcb, a small made-up board.
#include <doctest/doctest.h>

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include "kicad.h"

namespace {
QCoreApplication& app() {
  static int argc = 1;
  static char name[] = "test_markup";
  static char* argv[] = {name, nullptr};
  static QCoreApplication a(argc, argv);
  return a;
}
const QString kTiny = QStringLiteral(CADMARKUP_TEST_DIR "/tiny.kicad_pcb");
}  // namespace

TEST_CASE("kicad: board files and finding kicad-cli") {
  CHECK(kicad::isBoard("C:/x/MainBoard.kicad_pcb"));
  CHECK(kicad::isBoard("board.KICAD_PCB"));
  CHECK_FALSE(kicad::isBoard("board.kicad_pro"));
  CHECK_FALSE(kicad::isBoard("board.step"));

  // KICAD_CLI wins over everything else.
  QTemporaryDir dir;
  QString fake = dir.filePath("kicad-cli.exe");
  QFile(fake).open(QIODevice::WriteOnly);
  qputenv("KICAD_CLI", fake.toUtf8());
  CHECK(kicad::findCli() == QDir::fromNativeSeparators(fake));
  qunsetenv("KICAD_CLI");
  QStringList tried;
  kicad::findCli(&tried);
  CHECK(tried.contains("KICAD_CLI"));
  CHECK(kicad::notFoundMessage().contains("KICAD_CLI"));
}

TEST_CASE("kicad: the cached STEP follows the board's file and date") {
  QTemporaryDir dir;
  qputenv("CAD_MARKUP_PROFILE", dir.path().toUtf8());
  QString a = dir.filePath("A.kicad_pcb"), b = dir.filePath("sub/A.kicad_pcb");
  QDir().mkpath(dir.filePath("sub"));
  for (const QString& f : {a, b}) { QFile q(f); q.open(QIODevice::WriteOnly); q.write("(kicad_pcb)"); }
  QString ca = kicad::cachedStep(a);
  CHECK(ca.startsWith(dir.path() + "/cache/kicad/A-"));
  CHECK(ca.endsWith(".step"));
  CHECK(kicad::cachedStep(a) == ca);   // same board, same file
  CHECK(kicad::cachedStep(b) != ca);   // same name, other folder
  QThread::msleep(20);
  { QFile q(a); q.open(QIODevice::Append); q.write(" "); }
  CHECK(kicad::cachedStep(a) != ca);   // edited: a new export
  qunsetenv("CAD_MARKUP_PROFILE");
}

TEST_CASE("kicad: exports a board to STEP in the background, then reuses it") {
  app();
  if (kicad::findCli().isEmpty()) {
    MESSAGE("KiCad is not installed: export not tested");
    return;
  }
  QTemporaryDir dir;
  qputenv("CAD_MARKUP_PROFILE", dir.path().toUtf8());
  QObject ctx;
  auto run = [&]() {
    kicad::Export out;
    QEventLoop loop;
    kicad::exportStep(kTiny, &ctx, [&](kicad::Export e) { out = e; loop.quit(); });
    QTimer::singleShot(120000, &loop, &QEventLoop::quit);
    loop.exec();
    return out;
  };
  kicad::Export first = run();
  CHECK(first.error.isEmpty());
  CHECK_FALSE(first.reused);
  REQUIRE(QFileInfo(first.step).size() > 1000);
  QFile f(first.step);
  REQUIRE(f.open(QIODevice::ReadOnly));
  QByteArray step = f.readAll();
  CHECK(step.contains("tiny_PCB"));        // the board body, named by KiCad
  CHECK(step.contains("tiny_silkscreen")); // silkscreen was asked for
  kicad::Export again = run();
  CHECK(again.reused);
  CHECK(again.step == first.step);
  kicad::Export missing;
  {
    QEventLoop loop;
    kicad::exportStep(dir.filePath("nope.kicad_pcb"), &ctx, [&](kicad::Export e) { missing = e; loop.quit(); });
    loop.exec();
  }
  CHECK(missing.error.contains("no board file"));
  qunsetenv("CAD_MARKUP_PROFILE");
}
