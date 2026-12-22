#pragma once

#include <QJsonObject>
#include <QJsonArray>
#include <QImage>
#include <QPromise>
#include <QStringList>
#include <QList>

namespace ProviderChats {
struct Model {
  QString id, label;
  QStringList efforts;
};
struct Message {
  bool mine;
  QString text;
  QString id;
  QImage preview{};
};
struct Chat {
  QString id, title, cwd, model, effort;
  bool codex = false;
  qint64 updated = 0;
  QList<Message> messages;
  bool awaitingReply = false;
  QString error;
};
struct Results {
  QList<Chat> chats;
  QString error;
  QString cursor;
};

QString executable();
QList<Model> models();
QStringList claudeEfforts(const QString& model);
bool validId(const QString& id);
QString visiblePrompt(QString text);
QJsonArray codexInput(const QString& prompt, const QList<QImage>& images);
Chat codexThread(const QJsonObject& thread);
Chat claudeLog(const QString& file, bool includeMessages);

// Use from a worker. Only create a provider session on the first Send.
Results recent(bool codex, const QString& cursor = {});
Chat read(bool codex, const QString& id);
Chat createCodex(const QString& cwd, const QString& title, const QString& model, const QString& effort);
void queueCodex(QPromise<Chat>& updates, QString id, QString clientId, QString prompt, QList<QImage> images);
} // namespace ProviderChats
