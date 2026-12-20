#pragma once

#include <QJsonObject>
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
};
struct Chat {
  QString id, title, cwd, model, effort;
  bool codex = false;
  qint64 updated = 0;
  QList<Message> messages;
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
Chat codexThread(const QJsonObject& thread);
Chat claudeLog(const QString& file, bool includeMessages);

// Use from a worker. Only create a provider session on the first Send.
Results recent(bool codex, const QString& cursor = {});
Chat read(bool codex, const QString& id);
Chat createCodex(const QString& cwd, const QString& title, const QString& model, const QString& effort);
} // namespace ProviderChats
