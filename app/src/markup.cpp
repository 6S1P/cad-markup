#include "markup.h"

#include <cmath>
#include <functional>

namespace {
QString num(double v) { return QString::number(std::abs(v) < 5e-5 ? 0.0 : v, 'f', 1).replace(".0", ""); }
QString pt(const P3& p) { return QString("(%1, %2, %3)").arg(num(p[0]), num(p[1]), num(p[2])); }
}  // namespace

double Mark::length() const {
  if (points.size() < 2) return 0;
  const P3& a = points.front();
  const P3& b = points.back();
  return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

QString Mark::measureText() const {
  if (measure == "angle") return QString::number(angle, 'f', angle < 10 ? 2 : 1) + "°";
  const double l = length();
  const QString mm = QString::number(l, 'f', l < 10 ? 2 : 1) + " mm";
  if (measure == "normal") return mm + " ⊥";
  if (measure == "center") return mm + " center";
  return mm;
}

QString markTypeLabel(const QString& type) {
  if (type == "pin") return "Pin";
  if (type == "stroke") return "Stroke";
  if (type == "arrow") return "Arrow";
  if (type == "measure") return "Measure";
  return type;
}

int Markup::indexOf(int uid) const {
  for (int i = 0; i < marks_.size(); ++i) if (marks_[i].uid == uid) return i;
  return -1;
}

int Markup::add(Mark m) {
  m.uid = nextUid_++;
  if (m.intent.isEmpty()) m.intent = intent_;
  marks_.push_back(m);
  emit changed();
  return m.uid;
}

void Markup::remove(int uid) {
  int i = indexOf(uid);
  if (i < 0) return;
  marks_.removeAt(i);
  emit changed();
}

void Markup::setNote(int uid, const QString& note) {
  int i = indexOf(uid);
  if (i < 0 || marks_[i].note == note) return;
  marks_[i].note = note;
  emit noteChanged(uid);
}

void Markup::move(int uid, const Mark& m, bool done) {
  int i = indexOf(uid);
  if (i < 0) return;
  marks_[i].points = m.points;
  marks_[i].normal = m.normal;
  marks_[i].owner = m.owner;
  marks_[i].face = m.face;
  emit moved(uid);
  if (done) emit changed();
}

void Markup::clear() {
  if (marks_.isEmpty()) return;
  marks_.clear();
  emit changed();
}

QString Markup::describe(const std::function<QString(const QString&)>& ownerName) const {
  QStringList out;
  for (int i = 0; i < marks_.size(); ++i) {
    const Mark& m = marks_[i];
    QString s = QString("#%1 %2 (%3)").arg(i + 1).arg(markTypeLabel(m.type), m.intent);
    QString where;
    if (m.face >= 0) where = QString("face %1").arg(m.face);
    if (!m.owner.isEmpty()) where += (where.isEmpty() ? "" : " of ") + ownerName(m.owner);
    if (m.type == "pin") s += QString(" at %1").arg(pt(m.points.value(0)));
    else if (m.type == "arrow") {
      s += QString(" from %1 to %2").arg(pt(m.points.front()), pt(m.points.back()));
      if (m.points.size() == 2 && m.note.isEmpty()) s += " (pointing at the surface)";
    } else if (m.type == "measure" && m.measure == "angle")
      s += QString(" angle of %1° between the faces at %2 and %3").arg(QString::number(m.angle, 'f', 2), pt(m.points.front()), pt(m.points.back()));
    else if (m.type == "measure" && m.measure == "normal")
      s += QString(" %1 mm perpendicular distance between parallel faces, from %2 to %3").arg(num(m.length()), pt(m.points.front()), pt(m.points.back()));
    else if (m.type == "measure" && m.measure == "center")
      s += QString(" %1 mm from a hole / shaft axis (center), from %2 to %3").arg(num(m.length()), pt(m.points.front()), pt(m.points.back()));
    else if (m.type == "measure") s += QString(" %1 mm between %2 and %3").arg(num(m.length()), pt(m.points.front()), pt(m.points.back()));
    else if (m.type == "stroke") {
      double x0 = 1e18, y0 = 1e18, z0 = 1e18, x1 = -1e18, y1 = -1e18, z1 = -1e18;
      for (const P3& p : m.points) {
        x0 = std::min(x0, p[0]); y0 = std::min(y0, p[1]); z0 = std::min(z0, p[2]);
        x1 = std::max(x1, p[0]); y1 = std::max(y1, p[1]); z1 = std::max(z1, p[2]);
      }
      s += QString(" drawn from %1 to %2, spanning (%3, %4, %5) to (%6, %7, %8)")
               .arg(pt(m.points.front()), pt(m.points.back()), num(x0), num(y0), num(z0)).arg(num(x1), num(y1), num(z1));
    }
    if (!where.isEmpty()) s += " on " + where;
    if (m.type == "pin") s += QString(", surface normal (%1, %2, %3)").arg(num(m.normal[0]), num(m.normal[1]), num(m.normal[2]));
    s += m.note.trimmed().isEmpty() ? QString(" (no note)") : ": " + m.note.trimmed();
    out << s;
  }
  return out.join("\n");
}
