// The command bar (like SolidWorks' CommandManager): tabs of big icon buttons with their names
// under them. Each button has a command id; clicking emits triggered(id). Tabs: Features,
// Sketch, Evaluate, Markup.
#pragma once

#include <QHash>
#include <QPointer>
#include <QWidget>

class QButtonGroup;
class QHBoxLayout;
class QStackedWidget;
class QToolButton;

class CommandBar : public QWidget {
  Q_OBJECT
public:
  struct Command {
    QString id, icon, text, tip;
  };

  explicit CommandBar(QWidget* parent = nullptr);
  void addTab(const QString& name);
  QToolButton* addCommand(const QString& tab, const Command& command);
  // A button with a drop-down of commands (Reference Geometry ▾).
  QToolButton* addMenu(const QString& tab, const Command& head, const QList<Command>& items);
  void addSeparator(const QString& tab);
  void setCurrentTab(const QString& name);
  void setFullTools(bool full, bool sketchEditing);
  QString currentTab() const;
  QList<Command> commands(const QString& tab) const;  // for the S shortcut box
  const Command* command(const QString& id) const;
  QToolButton* button(const QString& id) const { return buttons_.value(id); }
  QToolButton* tabButtonFor(const QString& id) const;  // the tab that shows that command's button
  void setChecked(const QString& id, bool checked);  // a tool that stays on (sketch line, ...)
  void refreshIcons();

signals:
  void triggered(const QString& id);
  void tabChanged(const QString& name);

private:
  QToolButton* makeButton(QWidget* parent, const Command& command);

  QHBoxLayout* tabsLayout_;
  QButtonGroup* tabGroup_;
  QStackedWidget* pages_;
  QHash<QString, QWidget*> pageOf_;
  QHash<QString, QHBoxLayout*> rowOf_;
  QHash<QString, QToolButton*> tabButtons_;
  QHash<QString, QToolButton*> buttons_;
  QHash<QString, QList<Command>> commands_;
  QList<QPair<QPointer<QToolButton>, QString>> icons_;
};
