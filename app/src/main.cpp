#include <QApplication>
#include <QIcon>
#include <QTimer>

#include "mainwindow.h"

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  QApplication::setOrganizationName("CAD Markup");
  QApplication::setApplicationName("CAD Markup");
  QApplication::setApplicationVersion(CADMARKUP_VERSION);
  QApplication::setWindowIcon(QIcon(":/icon.png"));

  MainWindow w;
  w.resize(1500, 920);
  w.show();
  // A file passed on the command line (double-click / "Open with") wins over recovery.
  QStringList args = QApplication::arguments();
  if (args.size() > 1) QTimer::singleShot(0, &w, [&w, args]() { w.openFile(args.at(1)); });
  else QTimer::singleShot(0, &w, &MainWindow::checkRecovery);
  return app.exec();
}
