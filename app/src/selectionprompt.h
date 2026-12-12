#pragma once

#include <QStringList>
#include <QWidget>

class QLabel;
class QPushButton;
class QVBoxLayout;

// What a command needs before it can start (SolidWorks opens the PropertyManager with an empty,
// highlighted selection box). Shown in the PropertyManager area when a command is clicked without
// the selection it needs: the sketches / features it can use, then Continue.
class SelectionPrompt : public QWidget {
  Q_OBJECT
public:
  struct Choice {
    QString id, label;
  };
  struct Slot {
    QString label;            // "Sketch", "Profile", "Features to repeat"
    QList<Choice> choices;
    bool many = false;        // a checklist (pick several) instead of a drop-down (pick one)
    int defaultIndex = -1;    // drop-down: the choice shown first (-1 = the last one)
  };

  explicit SelectionPrompt(QWidget* parent = nullptr);
  // title: the command; text: what it needs; fields empty = only instructions and Cancel.
  void show(const QString& command, const QString& title, const QString& text, const QList<Slot>& fields, int minimum = 1);
  QString command() const { return command_; }
  QString title() const;
  QString text() const;
  QStringList chosen() const;  // the ids, slot by slot, in order

signals:
  void accepted(const QString& command, const QStringList& ids);
  void cancelled();

private:
  void updateOk();
  QString command_;
  int minimum_ = 1;
  QLabel* title_;
  QLabel* text_;
  QWidget* body_ = nullptr;
  QVBoxLayout* lay_;
  QPushButton* ok_;
  QList<QWidget*> inputs_;
};
