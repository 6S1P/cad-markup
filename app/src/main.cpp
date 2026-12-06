#include <QApplication>
#include <QIcon>
#include <QSettings>
#include <QTimer>

#include "mainwindow.h"
#include "updater.h"

// cadmarkup [file] [--shot out.png] [--demo] [--edit id | --edit-sketch id [--edit-pick n]] [--dark | --light]
//   file        a .cad.json part, or a STEP / STL model to import
//   --shot      save a screenshot of the window to out.png once it has loaded, then quit
//   --demo      draw a few marks first (pin, stroke, arrow, measure), as a user would
//   --edit      open feature id's 3D Edit Feature panel before the screenshot
//   --edit-sketch open sketch id's 2D editor before the screenshot
//   --edit-pick toggle zero-based edge n in that feature's pre-feature body
int main(int argc, char** argv) {
  Updater::startup();  // first: Velopack's install / update hooks run here and exit

  QApplication app(argc, argv);
  QApplication::setOrganizationName("CAD Markup");
  QApplication::setApplicationName("CAD Markup");
  QApplication::setApplicationVersion(CADMARKUP_VERSION);
  QApplication::setWindowIcon(QIcon(":/icon.png"));
  if (qEnvironmentVariableIsSet("CAD_MARKUP_PROFILE")) {  // a test instance: its own settings, not the registry
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, qEnvironmentVariable("CAD_MARKUP_PROFILE"));
  }

  QStringList args = QApplication::arguments().mid(1);
  QString shot, file, edit, editSketch;
  int editPick = -1;
  bool demo = false;
  for (int i = 0; i < args.size(); ++i) {
    if (args[i] == "--shot" && i + 1 < args.size()) shot = args[++i];
    else if (args[i] == "--edit" && i + 1 < args.size()) edit = args[++i];
    else if (args[i] == "--edit-sketch" && i + 1 < args.size()) editSketch = args[++i];
    else if (args[i] == "--edit-pick" && i + 1 < args.size()) editPick = args[++i].toInt();
    else if (args[i] == "--demo") demo = true;
    else if (args[i] == "--dark") QSettings().setValue("dark", true);
    else if (args[i] == "--light") QSettings().setValue("dark", false);
    else if (!args[i].startsWith("--")) file = args[i];
  }

  MainWindow w;
  w.resize(1500, 920);
  if (!shot.isEmpty()) w.setAttribute(Qt::WA_ShowWithoutActivating);  // a screenshot run does not take the focus
  w.show();
  // A file passed on the command line (double-click / "Open with") wins over recovery.
  if (!file.isEmpty()) QTimer::singleShot(0, &w, [&w, file]() { w.openFile(file); });
  else if (shot.isEmpty()) QTimer::singleShot(0, &w, &MainWindow::checkRecovery);
  if (!edit.isEmpty()) QTimer::singleShot(0, &w, [&w, edit, editPick]() {
    w.openEditFeature(edit, editPick);
  });
  if (!editSketch.isEmpty()) QTimer::singleShot(0, &w, [&w, editSketch]() { w.openSketchEditor(editSketch); });
  if (shot.isEmpty()) QTimer::singleShot(300, &w, &MainWindow::showWhatsNew);
  if (!shot.isEmpty()) w.runShot(shot, demo);
  return app.exec();
}
