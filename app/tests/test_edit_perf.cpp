// Drives a full edit session on a synthetic 10k-face model and checks rebuild/display counts.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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

static void checkPreviewSteps(const QJsonArray& steps, const QString& name) {
  check(steps.size() == (name == "radii" ? 3 : 2), QString("%1: expected scenario step count").arg(name));
  for (int i = 0; i < steps.size(); ++i) {
    const QJsonObject step = steps[i].toObject();
    check(step["rebuilds"].toInt() == 1,
          QString("%1 %2: exactly one rebuild (engine %3 ms, total %4 ms)")
              .arg(name).arg(i + 1).arg(step["engineMs"].toDouble()).arg(step["ms"].toDouble()));
    check(step["displays"].toInt() == 0,
          QString("%1 %2: unchanged pre-feature body was not displayed again").arg(name).arg(i + 1));
  }
}

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  if (argc < 4) {
    std::printf("usage: test_edit_perf <cadmarkup.exe> <large edit fixture> <large visibility fixture>\n");
    return 2;
  }
  const QString exe = QString::fromLocal8Bit(argv[1]);
  const QString fixture = QString::fromLocal8Bit(argv[2]);
  const QString visibilityFixture = QString::fromLocal8Bit(argv[3]);
  QTemporaryDir tmp;
  const QString base = tmp.filePath("large-edit");
  QProcess p;
  p.setProcessChannelMode(QProcess::ForwardedChannels);
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile"));
  env.insert("CAD_MARKUP_DEMO_EDIT_PERF", "session");
  env.remove("CAD_MARKUP_DEMO_SEND");
  p.setProcessEnvironment(env);
  p.start(exe, {fixture, "--shot", base + ".png", "--edit", "outer_fillet", "--light"});
  const bool done = p.waitForFinished(15 * 60 * 1000);
  if (!done) p.kill();
  check(done && p.exitCode() == 0, "large edit: app stayed in the event loop and quit normally");
  check(QFileInfo(base + ".png").size() > 1000, "large edit: offscreen screenshot written");
  check(QFileInfo(base + "-screen.png").size() > 1000, "large edit: real-window screenshot written");
  QFile reportFile(base + "-report.json");
  const QJsonObject report = reportFile.open(QIODevice::ReadOnly)
                                 ? QJsonDocument::fromJson(reportFile.readAll()).object()
                                 : QJsonObject();
  check(report["faces"].toInt() >= 10000 && report["faces"].toInt() <= 20000,
        QString("large edit: synthetic model has %1 faces").arg(report["faces"].toInt()));
  const QJsonObject perf = report["editPerf"].toObject();
  check(perf["accepted"].toBool(), "large edit: three radius changes and two picks accepted");
  check(perf["error"].isUndefined(), QString("large edit: no scenario error (%1)").arg(perf["error"].toString()));
  checkPreviewSteps(perf["radii"].toArray(), "radii");
  const QJsonArray burst = perf["burst"].toArray();
  check(burst.size() == 1 && burst[0].toObject()["rebuilds"].toInt() == 2,
        "large edit: three edits during a rebuild coalesce into one follow-up");
  check(burst.size() == 1 && burst[0].toObject()["droppedResults"].toInt() >= 1,
        "large edit: a superseded rebuild result is not displayed");
  check(burst.size() == 1 && burst[0].toObject()["displays"].toInt() == 0,
        "large edit: the coalesced preview does not redisplay the picking body");
  checkPreviewSteps(perf["picks"].toArray(), "picks");
  const QJsonArray accept = perf["accept"].toArray();
  check(accept.size() == 1 && accept[0].toObject()["displays"].toInt() <= 1,
        "large edit: accept displays the final body at most once");
  std::printf("large edit: maximum UI event gap %lld ms\n", static_cast<long long>(perf["maxUiGapMs"].toDouble()));

  const QString visibilityBase = tmp.filePath("large-visibility");
  QProcess visibilityProcess;
  visibilityProcess.setProcessChannelMode(QProcess::ForwardedChannels);
  QProcessEnvironment visibilityEnv = QProcessEnvironment::systemEnvironment();
  visibilityEnv.insert("CAD_MARKUP_PROFILE", tmp.filePath("profile-visibility"));
  visibilityEnv.insert("CAD_MARKUP_DEMO_PARTS", "hide=lid;show=lid;transparent=lid;opaque=lid;hide=heavy;show=heavy");
  visibilityEnv.remove("CAD_MARKUP_DEMO_SEND");
  visibilityEnv.remove("CAD_MARKUP_DEMO_EDIT_PERF");
  visibilityProcess.setProcessEnvironment(visibilityEnv);
  visibilityProcess.start(exe, {visibilityFixture, "--shot", visibilityBase + ".png", "--light"});
  const bool visibilityDone = visibilityProcess.waitForFinished(15 * 60 * 1000);
  if (!visibilityDone) visibilityProcess.kill();
  check(visibilityDone && visibilityProcess.exitCode() == 0, "large visibility: app ran and quit");
  check(QFileInfo(visibilityBase + ".png").size() > 1000, "large visibility: offscreen screenshot written");
  check(QFileInfo(visibilityBase + "-screen.png").size() > 1000, "large visibility: real-window screenshot written");
  QFile visibilityFile(visibilityBase + "-report.json");
  const QJsonObject visibilityReport = visibilityFile.open(QIODevice::ReadOnly)
                                           ? QJsonDocument::fromJson(visibilityFile.readAll()).object()
                                           : QJsonObject();
  const QJsonObject visibility = visibilityReport["visibilityPerf"].toObject();
  check(visibilityReport["faces"].toInt() == 10590, "large visibility: synthetic assembly face count");
  check(visibility["updates"].toInt() == 6, "large visibility: all six state changes were applied");
  check(visibility["considered"].toInt() == 21192,
        "large visibility: only faces in affected parts are examined");
  check(visibility["changed"].toInt() == 21192, "large visibility: every examined face changed state");
  check(visibilityReport["hiddenParts"].toArray().isEmpty() && visibilityReport["transparentParts"].toArray().isEmpty(),
        "large visibility: hide/show and transparency restore both parts");
  std::printf("large visibility: restyle %lld ms, redisplay %lld ms, clear selection %lld ms\n",
              static_cast<long long>(visibility["restyleMs"].toDouble()),
              static_cast<long long>(visibility["redisplayMs"].toDouble()),
              static_cast<long long>(visibility["clearSelectionMs"].toDouble()));
  if (failures) {
    tmp.setAutoRemove(false);
    std::printf("kept the images and report in %s\n", qPrintable(QDir::toNativeSeparators(tmp.path())));
  }
  std::printf("%d failure(s)\n", failures);
  return failures ? 1 : 0;
}
