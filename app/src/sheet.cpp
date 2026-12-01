#include "sheet.h"

#include <QStringList>
#include <cmath>

namespace sheet {

QPointF pt(const json& v) {
  if (!v.is_array() || v.size() < 2 || !v[0].is_number() || !v[1].is_number()) return {};
  return {v[0].get<double>(), v[1].get<double>()};
}

json pt(QPointF p) { return json::array({std::round(p.x() * 100) / 100, std::round(p.y() * 100) / 100}); }

QString num(double v) {
  if (std::abs(v) < 5e-5) v = 0;
  QString s = QString::number(v, 'f', 2);
  while (s.contains('.') && (s.endsWith('0') || s.endsWith('.'))) s.chop(1);
  return s;
}

namespace {
QString p2(QPointF p) { return QString("(%1, %2)").arg(num(p.x()), num(p.y())); }
double len(QPointF a, QPointF b) { return std::hypot(b.x() - a.x(), b.y() - a.y()); }
}  // namespace

int count(const json& s) { return s.contains("entities") && s["entities"].is_array() ? int(s["entities"].size()) : 0; }

QRectF bounds(const json& s) {
  QRectF r;
  bool any = false;
  auto add = [&](QRectF b) { r = any ? r.united(b) : b; any = true; };
  if (!count(s)) return {};
  for (const auto& e : s["entities"]) {
    std::string t = e.value("type", "");
    if (t == "line" || t == "rect") add(QRectF(pt(e["a"]), pt(e["b"])).normalized());
    else if (t == "dim") {
      QPointF a = pt(e["a"]), b = pt(e["b"]), d = b - a;
      double L = std::hypot(d.x(), d.y()), off = e.value("offset", 0.0);
      QPointF n = L > 1e-9 ? QPointF(-d.y() / L, d.x() / L) * (off + (off < 0 ? -4 : 4)) : QPointF();
      add(QRectF(a, b).normalized().united(QRectF(a + n, b + n).normalized()));
    }
    else if (t == "circle" || t == "arc") {
      double r0 = e.value("r", 0.0);
      QPointF c = pt(e["center"]);
      add(QRectF(c.x() - r0, c.y() - r0, 2 * r0, 2 * r0));
    } else if (t == "text") {
      QPointF a = pt(e["at"]);
      double sz = e.value("size", 5.0);
      add(QRectF(a.x(), a.y(), sz * 0.6 * QString::fromStdString(e.value("text", "")).size(), sz));
    }
  }
  return r;
}

QString summary(const json& s) {
  int n = count(s);
  return n ? QString("%1 entit%2").arg(n).arg(n == 1 ? "y" : "ies") : QString("empty");
}

QString describe(const json& s, int number) {
  QStringList out;
  out << QString("Sheet S%1 \"%2\" (2D sketch, mm, y up; %3):")
             .arg(number)
             .arg(QString::fromStdString(s.value("name", s.value("id", ""))), summary(s));
  if (!count(s)) return out.join("\n");
  for (const auto& e : s["entities"]) {
    std::string t = e.value("type", "");
    if (t == "line") {
      QPointF a = pt(e["a"]), b = pt(e["b"]);
      out << QString("- line %1 to %2, %3 mm").arg(p2(a), p2(b), num(len(a, b)));
    } else if (t == "rect") {
      QRectF r = QRectF(pt(e["a"]), pt(e["b"])).normalized();
      out << QString("- rectangle %1 x %2 mm, corners %3 and %4, center %5")
                 .arg(num(r.width()), num(r.height()), p2(r.topLeft()), p2(r.bottomRight()), p2(r.center()));
    } else if (t == "circle") {
      double r = e.value("r", 0.0);
      out << QString("- circle center %1, d %2 mm (r %3)").arg(p2(pt(e["center"])), num(2 * r), num(r));
    } else if (t == "arc") {
      out << QString("- arc center %1, r %2 mm, from %3° to %4° (counter-clockwise)")
                 .arg(p2(pt(e["center"])), num(e.value("r", 0.0)), num(e.value("start", 0.0)), num(e.value("end", 0.0)));
    } else if (t == "dim") {
      QPointF a = pt(e["a"]), b = pt(e["b"]);
      QString text = QString::fromStdString(e.value("text", ""));
      QString drawn = num(len(a, b));
      if (!text.isEmpty() && text != drawn)
        out << QString("- dimension between %1 and %2: the user wants \"%3\" (drawn %4 mm)").arg(p2(a), p2(b), text, drawn);
      else
        out << QString("- dimension between %1 and %2: %3 mm").arg(p2(a), p2(b), drawn);
    } else if (t == "text") {
      out << QString("- note \"%1\" at %2").arg(QString::fromStdString(e.value("text", "")), p2(pt(e["at"])));
    }
  }
  return out.join("\n");
}

json make(const QString& id, const QString& name) {
  return {{"id", id.toStdString()}, {"name", name.toStdString()}, {"entities", json::array()}};
}

QString nextId(const json& sheets) {
  for (int i = 1;; ++i) {
    std::string id = "sheet" + std::to_string(i);
    bool used = false;
    if (sheets.is_array())
      for (const auto& s : sheets) used |= s.value("id", "") == id;
    if (!used) return QString::fromStdString(id);
  }
}

}  // namespace sheet
