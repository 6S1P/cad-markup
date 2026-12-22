// The integration test checks the actual arguments handed to the detached process.
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

int main(int argc,char** argv) {
  QCoreApplication app(argc,argv);
  const QString log=qEnvironmentVariable("FAKE_BAMBU_LOG");
  if (log.isEmpty()) return 1;
  QFile file(log);
  if (!file.open(QIODevice::Append)) return 2;
  file.write(QJsonDocument(QJsonArray::fromStringList(app.arguments().mid(1))).toJson(QJsonDocument::Compact)+"\n");
  return 0;
}
