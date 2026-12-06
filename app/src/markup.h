// The user's markup on the model: numbered pins, strokes, arrows and measurements, each
// with an intent (remove / add / change / note) and a note. Marks are drawn on the model
// (viewer.h) and listed in the chat composer (chatpanel.h), where the user writes the
// note for each; Send turns them into text + a screenshot for Claude.
#pragma once

#include <QObject>
#include <QString>
#include <QVector>
#include <functional>
#include <array>

using P3 = std::array<double, 3>;

struct Mark {
  int uid = 0;            // stable id (the number shown is the position in the list)
  QString type;           // pin | stroke | arrow | measure
  QString intent;         // remove | add | change | note
  QVector<P3> points;     // model space, mm
  P3 normal{0, 0, 1};     // surface normal at the first point
  QString note;
  QString owner;          // feature id or mesh id under the first point ("" = none)
  int face = -1;          // engine face index under the first point (-1 = none / mesh)
  double length() const;  // measure: distance between the two points
  // Measure between two faces (SolidWorks): "" = point to point, "normal" = parallel faces (the
  // points are one face's point and its foot on the other), "angle" = faces at an angle,
  // "center" = between round faces' axes or an axis and a face.
  QString measure;
  double angle = 0;       // degrees, for "angle"
  QString measureText() const;  // "15.4 mm", "15.4 mm ⊥", "45°", "12 mm center"
};

class Markup : public QObject {
  Q_OBJECT
public:
  using QObject::QObject;
  const QVector<Mark>& marks() const { return marks_; }
  int count() const { return int(marks_.size()); }
  bool isEmpty() const { return marks_.isEmpty(); }
  int indexOf(int uid) const;

  int add(Mark m);  // returns its uid
  void remove(int uid);
  void setNote(int uid, const QString& note);
  // Moves a mark (dragging its badge): new points and what is under them. `done` = the drag
  // ended (lists refresh then; during the drag only the view redraws).
  void move(int uid, const Mark& moved, bool done);
  void clear();

  QString intent() const { return intent_; }
  void setIntent(const QString& i) { intent_ = i; emit intentChanged(i); }

  // "#1 Pin (change) on face 3 of "Upright wall" [wall] at (10, 0, 25) mm: make it 5 mm thick"
  QString describe(const std::function<QString(const QString&)>& ownerName) const;

signals:
  void changed();               // list changed (add / remove / clear)
  void noteChanged(int uid);
  void moved(int uid);          // points changed (dragging)
  void intentChanged(const QString& intent);
  void focusRequested(int uid); // the chat asks the view to show this mark

private:
  QVector<Mark> marks_;
  int nextUid_ = 1;
  QString intent_ = "change";
};

QString markTypeLabel(const QString& type);
