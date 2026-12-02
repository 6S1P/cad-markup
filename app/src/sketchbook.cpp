#include "sketchbook.h"

#include <QInputDialog>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>
#include <cmath>

#include "theme.h"

using sheet::json;

namespace {

struct Ink {
  QColor bg, minor, major, axis, line, dim, text, sel, preview;
};

Ink inkFor(bool dark) {
  if (dark) return {QColor("#1b1c1f"), QColor("#26282c"), QColor("#33363b"), QColor("#4a4e55"), QColor("#e8e8e8"),
                    QColor("#5b9bff"), QColor("#f0c060"), QColor("#f08a4b"), QColor("#9aa0a8")};
  return {QColor("#ffffff"), QColor("#eef0f3"), QColor("#dde1e6"), QColor("#b9c0c9"), QColor("#1d2025"),
          QColor("#2f6fe0"), QColor("#a5650a"), QColor("#e2672d"), QColor("#8a919a")};
}

double gridStep(double scale) {
  for (double s : {1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0})
    if (s * scale >= 7) return s;
  return 200;
}

// Draws the grid and the entities with `map` (mm -> px) at `scale` px/mm.
void drawSheet(QPainter& p, const json& s, const std::function<QPointF(QPointF)>& map, double scale, QRectF area,
               const Ink& ink, int selected) {
  p.fillRect(area, ink.bg);
  // Grid: minor lines, every 5th (or 10 mm) major, the axes darker.
  double step = gridStep(scale);
  QPointF lo = map(QPointF(0, 0));
  auto mmAt = [&](QPointF px) { return QPointF((px.x() - lo.x()) / scale, -(px.y() - lo.y()) / scale); };
  QPointF tl = mmAt(area.topLeft()), br = mmAt(area.bottomRight());
  for (int pass = 0; pass < 2; ++pass)
    for (int axis = 0; axis < 2; ++axis) {
      double from = axis ? br.y() : tl.x(), to = axis ? tl.y() : br.x();
      for (double v = std::floor(from / step) * step; v <= to; v += step) {
        bool major = std::fmod(std::abs(std::round(v / step)), 5) == 0;
        if (major != (pass == 1)) continue;
        p.setPen(QPen(std::abs(v) < 1e-9 ? ink.axis : major ? ink.major : ink.minor, 1));
        if (axis) p.drawLine(QPointF(area.left(), map(QPointF(0, v)).y()), QPointF(area.right(), map(QPointF(0, v)).y()));
        else p.drawLine(QPointF(map(QPointF(v, 0)).x(), area.top()), QPointF(map(QPointF(v, 0)).x(), area.bottom()));
      }
    }
  if (!s.contains("entities") || !s["entities"].is_array()) return;
  QFont f = p.font();
  int i = -1;
  for (const auto& e : s["entities"]) {
    ++i;
    std::string t = e.value("type", "");
    QColor c = i == selected ? ink.sel : t == "dim" ? ink.dim : t == "text" ? ink.text : ink.line;
    p.setPen(QPen(c, i == selected ? 2.5 : 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    if (t == "line") {
      p.drawLine(map(sheet::pt(e["a"])), map(sheet::pt(e["b"])));
    } else if (t == "rect") {
      p.drawRect(QRectF(map(sheet::pt(e["a"])), map(sheet::pt(e["b"]))).normalized());
    } else if (t == "circle" || t == "arc") {
      QPointF c0 = map(sheet::pt(e["center"]));
      double r = e.value("r", 0.0) * scale;
      QRectF box(c0.x() - r, c0.y() - r, 2 * r, 2 * r);
      if (t == "circle") p.drawEllipse(box);
      else {
        double a0 = e.value("start", 0.0), span = std::fmod(e.value("end", 0.0) - a0 + 720, 360);
        if (span < 1e-6) span = 360;
        p.drawArc(box, int(a0 * 16), int(span * 16));
      }
      p.setPen(QPen(c, 1));
      p.drawLine(c0 + QPointF(-3, 0), c0 + QPointF(3, 0));
      p.drawLine(c0 + QPointF(0, -3), c0 + QPointF(0, 3));
    } else if (t == "dim") {
      QPointF a = sheet::pt(e["a"]), b = sheet::pt(e["b"]);
      QPointF d = b - a;
      double L = std::hypot(d.x(), d.y());
      if (L < 1e-9) continue;
      QPointF n(-d.y() / L, d.x() / L);
      double off = e.value("offset", 0.0);
      QPointF A = map(a + n * off), B = map(b + n * off);
      p.setPen(QPen(c, 1));
      p.drawLine(map(a), A + (A - map(a)) * (4 / std::max(1.0, std::hypot((A - map(a)).x(), (A - map(a)).y()))));
      p.drawLine(map(b), B + (B - map(b)) * (4 / std::max(1.0, std::hypot((B - map(b)).x(), (B - map(b)).y()))));
      p.setPen(QPen(c, 1.4));
      p.drawLine(A, B);
      QPointF u = (B - A) / std::max(1e-9, std::hypot((B - A).x(), (B - A).y()));
      QPointF v(-u.y(), u.x());
      for (auto [tip, dir] : {std::pair{A, u}, std::pair{B, -u}}) {
        QPainterPath head;
        head.moveTo(tip);
        head.lineTo(tip + dir * 8 + v * 3);
        head.lineTo(tip + dir * 8 - v * 3);
        head.closeSubpath();
        p.fillPath(head, c);
      }
      QString text = QString::fromStdString(e.value("text", ""));
      if (text.isEmpty()) text = sheet::num(L);
      QFont df = f;
      df.setPointSizeF(f.pointSizeF() * 0.95);
      df.setWeight(QFont::DemiBold);
      p.setFont(df);
      QRectF tr = QFontMetricsF(df).boundingRect(text).adjusted(-4, -1, 4, 1);
      QPointF mid = (A + B) / 2 - v * (tr.height() / 2 + 3) * (v.y() > 0 ? 1 : -1);
      tr.moveCenter(mid);
      p.fillRect(tr, ink.bg);
      p.setPen(c);
      p.drawText(tr, Qt::AlignCenter, text);
      p.setFont(f);
    } else if (t == "text") {
      QFont tf = f;
      tf.setPixelSize(std::max(8, int(e.value("size", 5.0) * scale)));
      p.setFont(tf);
      p.setPen(c);
      p.drawText(map(sheet::pt(e["at"])), QString::fromStdString(e.value("text", "")));
      p.setFont(f);
    }
  }
}

double distToSeg(QPointF p, QPointF a, QPointF b) {
  QPointF d = b - a;
  double l2 = d.x() * d.x() + d.y() * d.y();
  double t = l2 > 0 ? std::clamp(((p - a).x() * d.x() + (p - a).y() * d.y()) / l2, 0.0, 1.0) : 0;
  QPointF q = a + d * t;
  return std::hypot(p.x() - q.x(), p.y() - q.y());
}

double angleOf(QPointF c, QPointF p) {
  double a = std::atan2(p.y() - c.y(), p.x() - c.x()) * 180 / M_PI;
  return a < 0 ? a + 360 : a;
}

}  // namespace

SheetView::SheetView(QWidget* parent) : QWidget(parent) {
  setMouseTracking(true);
  setFocusPolicy(Qt::StrongFocus);
  setMinimumSize(200, 200);
}

void SheetView::setSheet(const json& s) {
  bool same = s.value("id", "") == sheet_.value("id", "");
  sheet_ = s;
  if (!same) {
    pts_.clear();
    selected_ = -1;
    fitted_ = false;
    if (width() > 0) fit();
  }
  if (selected_ >= sheet::count(sheet_)) selected_ = -1;
  update();
}

void SheetView::setTool(const QString& t) {
  tool_ = t;
  pts_.clear();
  if (t != "select") selected_ = -1;
  setCursor(t == "select" ? Qt::ArrowCursor : Qt::CrossCursor);
  emit toolChanged(t);
  emit hintChanged(hint());
  update();
}

QString SheetView::hint() const {
  if (tool_ == "select") return "Click an entity to select it · Delete removes it · double-click a dimension or note to type its value";
  if (tool_ == "line") return pts_.isEmpty() ? "Click the start of a line" : "Click the end (keeps going; Esc to stop)";
  if (tool_ == "rect") return pts_.isEmpty() ? "Click one corner" : "Click the opposite corner";
  if (tool_ == "circle") return pts_.isEmpty() ? "Click the center" : "Click a point on the circle";
  if (tool_ == "arc") return pts_.isEmpty() ? "Click the center" : pts_.size() == 1 ? "Click where the arc starts" : "Click where it ends (counter-clockwise)";
  if (tool_ == "dim") return pts_.isEmpty() ? "Click the first point" : pts_.size() == 1 ? "Click the second point" : "Click to place the dimension line";
  if (tool_ == "text") return "Click where the note goes";
  return {};
}

void SheetView::fit() {
  QRectF b = sheet::bounds(sheet_);
  if (b.isEmpty() && b.width() == 0 && b.height() == 0) b = QRectF(-50, -40, 100, 80);
  b = b.adjusted(-10, -10, 10, 10);
  center_ = b.center();
  scale_ = std::clamp(std::min(width() / b.width(), height() / b.height()), 0.2, 80.0);
  fitted_ = true;
  update();
}

QPointF SheetView::toScreen(QPointF mm) const {
  return {width() / 2.0 + (mm.x() - center_.x()) * scale_, height() / 2.0 - (mm.y() - center_.y()) * scale_};
}

QPointF SheetView::toMm(QPointF px) const {
  return {center_.x() + (px.x() - width() / 2.0) / scale_, center_.y() - (px.y() - height() / 2.0) / scale_};
}

int SheetView::needed() const {
  if (tool_ == "text") return 1;
  if (tool_ == "arc" || tool_ == "dim") return 3;
  return 2;
}

QPointF SheetView::snap(QPointF px, bool free) const {
  QPointF mm = toMm(px);
  if (free) return mm;
  // Ends and centers of what's drawn, then the grid.
  double best = 10;
  QPointF hit;
  bool found = false;
  auto consider = [&](QPointF q) {
    QPointF s = toScreen(q);
    double d = std::hypot(s.x() - px.x(), s.y() - px.y());
    if (d < best) { best = d; hit = q; found = true; }
  };
  for (QPointF q : pts_) consider(q);
  if (sheet::count(sheet_))
    for (const auto& e : sheet_["entities"]) {
      std::string t = e.value("type", "");
      if (t == "line" || t == "dim") { consider(sheet::pt(e["a"])); consider(sheet::pt(e["b"])); }
      if (t == "rect") {
        QRectF r(sheet::pt(e["a"]), sheet::pt(e["b"]));
        for (QPointF q : {r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight(), r.center()}) consider(q);
      }
      if (t == "circle" || t == "arc") consider(sheet::pt(e["center"]));
    }
  if (found) return hit;
  double step = gridStep(scale_) >= 5 ? 5 : 1;
  if (scale_ >= 12) step = 0.5;
  return {std::round(mm.x() / step) * step, std::round(mm.y() / step) * step};
}

void SheetView::commit(json e, const QString& label) {
  json s = sheet_;
  if (!s.contains("entities") || !s["entities"].is_array()) s["entities"] = json::array();
  s["entities"].push_back(e);
  sheet_ = s;
  emit edited(QString::fromStdString(s.dump()), label);
}

void SheetView::addPoint(QPointF mm) {
  pts_ << mm;
  if (pts_.size() < needed()) { emit hintChanged(hint()); update(); return; }
  QPointF a = pts_.value(0), b = pts_.value(1), c = pts_.value(2);
  json e;
  QString label;
  if (tool_ == "line") {
    if (a == b) { pts_.removeLast(); return; }
    e = {{"type", "line"}, {"a", sheet::pt(a)}, {"b", sheet::pt(b)}};
    label = "Sketch a line";
  } else if (tool_ == "rect") {
    if (a.x() == b.x() || a.y() == b.y()) { pts_.removeLast(); return; }
    e = {{"type", "rect"}, {"a", sheet::pt(a)}, {"b", sheet::pt(b)}};
    label = "Sketch a rectangle";
  } else if (tool_ == "circle") {
    double r = std::hypot(b.x() - a.x(), b.y() - a.y());
    if (r < 1e-6) { pts_.removeLast(); return; }
    e = {{"type", "circle"}, {"center", sheet::pt(a)}, {"r", std::round(r * 100) / 100}};
    label = "Sketch a circle";
  } else if (tool_ == "arc") {
    double r = std::hypot(b.x() - a.x(), b.y() - a.y());
    if (r < 1e-6) { pts_.clear(); return; }
    e = {{"type", "arc"}, {"center", sheet::pt(a)}, {"r", std::round(r * 100) / 100},
         {"start", std::round(angleOf(a, b) * 10) / 10}, {"end", std::round(angleOf(a, c) * 10) / 10}};
    label = "Sketch an arc";
  } else if (tool_ == "dim") {
    QPointF d = b - a;
    double L = std::hypot(d.x(), d.y());
    if (L < 1e-6) { pts_.clear(); return; }
    QPointF n(-d.y() / L, d.x() / L);
    double off = (c - a).x() * n.x() + (c - a).y() * n.y();
    e = {{"type", "dim"}, {"a", sheet::pt(a)}, {"b", sheet::pt(b)}, {"offset", std::round(off * 100) / 100}};
    label = "Add a dimension";
  } else if (tool_ == "text") {
    bool ok = false;
    QString text = QInputDialog::getText(this, "Note", "Text on the sheet:", QLineEdit::Normal, {}, &ok);
    pts_.clear();
    if (!ok || text.trimmed().isEmpty()) return;
    e = {{"type", "text"}, {"at", sheet::pt(a)}, {"text", text.trimmed().toStdString()}, {"size", std::round(14 / scale_ * 10) / 10}};
    label = "Add a note";
  }
  pts_.clear();
  if (tool_ == "line") pts_ << b;  // keep drawing from the end
  commit(e, label);
  emit hintChanged(hint());
  update();
}

int SheetView::entityAt(QPointF px) const {
  if (!sheet::count(sheet_)) return -1;
  int best = -1;
  double bestD = 8;
  int i = -1;
  for (const auto& e : sheet_["entities"]) {
    ++i;
    std::string t = e.value("type", "");
    double d = 1e9;
    if (t == "line" || t == "dim") d = distToSeg(px, toScreen(sheet::pt(e["a"])), toScreen(sheet::pt(e["b"])));
    else if (t == "rect") {
      QRectF r = QRectF(toScreen(sheet::pt(e["a"])), toScreen(sheet::pt(e["b"]))).normalized();
      for (auto [a, b] : {std::pair{r.topLeft(), r.topRight()}, {r.topRight(), r.bottomRight()},
                          {r.bottomRight(), r.bottomLeft()}, {r.bottomLeft(), r.topLeft()}})
        d = std::min(d, distToSeg(px, a, b));
    } else if (t == "circle" || t == "arc") {
      QPointF c = toScreen(sheet::pt(e["center"]));
      d = std::abs(std::hypot(px.x() - c.x(), px.y() - c.y()) - e.value("r", 0.0) * scale_);
    } else if (t == "text") {
      QPointF a = toScreen(sheet::pt(e["at"]));
      double h = e.value("size", 5.0) * scale_;
      QRectF r(a.x(), a.y() - h, std::max(20.0, h * 0.6 * e.value("text", "").size()), h);
      d = r.adjusted(-4, -4, 4, 4).contains(px) ? 0 : 1e9;
    }
    if (d < bestD) { bestD = d; best = i; }
  }
  return best;
}

void SheetView::editText(int i) {
  json e = sheet_["entities"][i];
  std::string t = e.value("type", "");
  if (t != "dim" && t != "text") return;
  QString cur = QString::fromStdString(e.value("text", ""));
  if (t == "dim" && cur.isEmpty()) cur = sheet::num(std::hypot((sheet::pt(e["b"]) - sheet::pt(e["a"])).x(), (sheet::pt(e["b"]) - sheet::pt(e["a"])).y()));
  bool ok = false;
  QString text = QInputDialog::getText(this, t == "dim" ? "Dimension" : "Note",
                                       t == "dim" ? "The value you mean (e.g. 45 or \"w\"):" : "Text:", QLineEdit::Normal, cur, &ok);
  if (!ok) return;
  json s = sheet_;
  if (text.trimmed().isEmpty() && t == "dim") s["entities"][i].erase("text");
  else s["entities"][i]["text"] = text.trimmed().toStdString();
  sheet_ = s;
  emit edited(QString::fromStdString(s.dump()), t == "dim" ? "Set a dimension" : "Edit a note");
  update();
}

void SheetView::paintEvent(QPaintEvent*) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  Ink ink = inkFor(theme::dark());
  drawSheet(p, sheet_, [this](QPointF q) { return toScreen(q); }, scale_, rect(), ink, selected_);
  // The entity being drawn, up to the cursor.
  if (!pts_.isEmpty() && hasHover_) {
    QVector<QPointF> q = pts_;
    q << hover_;
    p.setPen(QPen(ink.preview, 1.4, Qt::DashLine));
    QPointF a = toScreen(q[0]), b = toScreen(q[1]);
    if (tool_ == "line" || (tool_ == "dim" && q.size() == 2)) p.drawLine(a, b);
    else if (tool_ == "rect") p.drawRect(QRectF(a, b).normalized());
    else if (tool_ == "circle" || tool_ == "arc") {
      double r = std::hypot(b.x() - a.x(), b.y() - a.y());
      if (tool_ == "circle" || q.size() == 2) p.drawEllipse(a, r, r);
      else {
        double a0 = angleOf(q[0], q[1]), span = std::fmod(angleOf(q[0], q[2]) - a0 + 720, 360);
        p.drawArc(QRectF(a.x() - r, a.y() - r, 2 * r, 2 * r), int(a0 * 16), int(span * 16));
      }
    } else if (tool_ == "dim") {
      json e = {{"type", "dim"}, {"a", sheet::pt(q[0])}, {"b", sheet::pt(q[1])}, {"offset", 0}};
      QPointF d = q[1] - q[0];
      double L = std::hypot(d.x(), d.y());
      if (L > 1e-9) {
        QPointF n(-d.y() / L, d.x() / L);
        e["offset"] = (q[2] - q[0]).x() * n.x() + (q[2] - q[0]).y() * n.y();
        json tmp = {{"entities", json::array({e})}};
        drawSheet(p, tmp, [this](QPointF x) { return toScreen(x); }, scale_, QRectF(), ink, -1);
      }
    }
    if (tool_ == "line" || tool_ == "rect" || tool_ == "circle") {
      QPointF d = q[1] - q[0];
      QString len = tool_ == "rect" ? sheet::num(std::abs(d.x())) + " × " + sheet::num(std::abs(d.y())) : sheet::num(std::hypot(d.x(), d.y()));
      p.setPen(ink.dim);
      p.drawText(b + QPointF(12, -10), len + " mm");
    }
  }
  if (hasHover_ && tool_ != "select") {
    QPointF h = toScreen(hover_);
    p.setPen(QPen(ink.sel, 1.2));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(h, 3.5, 3.5);
  }
  // Scale and cursor position.
  p.setPen(ink.preview);
  QString info = QString("grid %1 mm").arg(sheet::num(gridStep(scale_)));
  if (hasHover_) info += QString("   x %1  y %2").arg(sheet::num(hover_.x()), sheet::num(hover_.y()));
  p.drawText(QRectF(10, height() - 26, width() - 20, 20), Qt::AlignLeft | Qt::AlignVCenter, info);
}

void SheetView::mousePressEvent(QMouseEvent* e) {
  setFocus();
  if (e->button() == Qt::MiddleButton || e->button() == Qt::RightButton) {
    panning_ = true;
    panFrom_ = e->pos();
    pressAt_ = e->pos();
    return;
  }
  if (e->button() != Qt::LeftButton) return;
  pressAt_ = e->pos();
  if (tool_ == "select") {
    selected_ = entityAt(e->position());
    update();
    return;
  }
  addPoint(snap(e->position(), e->modifiers() & Qt::ShiftModifier));
}

void SheetView::mouseMoveEvent(QMouseEvent* e) {
  if (panning_) {
    QPoint d = e->pos() - panFrom_;
    panFrom_ = e->pos();
    center_ -= QPointF(d.x() / scale_, -d.y() / scale_);
    update();
    return;
  }
  hover_ = snap(e->position(), e->modifiers() & Qt::ShiftModifier);
  hasHover_ = true;
  update();
}

void SheetView::mouseReleaseEvent(QMouseEvent* e) {
  if (panning_) {
    panning_ = false;
    // A right-click without dragging ends a chain of lines.
    if (e->button() == Qt::RightButton && (e->pos() - pressAt_).manhattanLength() < 4) { pts_.clear(); emit hintChanged(hint()); update(); }
    return;
  }
  // Press-drag-release works like two clicks for two-point tools.
  if (e->button() == Qt::LeftButton && tool_ != "select" && tool_ != "text" && pts_.size() == 1 && needed() == 2 &&
      (e->pos() - pressAt_).manhattanLength() > 8)
    addPoint(snap(e->position(), e->modifiers() & Qt::ShiftModifier));
}

void SheetView::mouseDoubleClickEvent(QMouseEvent* e) {
  int i = entityAt(e->position());
  if (tool_ == "select" && i >= 0) editText(i);
}

void SheetView::wheelEvent(QWheelEvent* e) {
  QPointF at = e->position();
  QPointF before = toMm(at);
  scale_ = std::clamp(scale_ * std::pow(1.0015, e->angleDelta().y()), 0.2, 80.0);
  QPointF after = toMm(at);
  center_ += before - after;
  update();
}

void SheetView::keyPressEvent(QKeyEvent* e) {
  if (e->key() == Qt::Key_Escape) {
    if (!pts_.isEmpty()) pts_.clear();
    else if (tool_ != "select") setTool("select");
    selected_ = -1;
    emit hintChanged(hint());
    update();
    return;
  }
  if ((e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) && selected_ >= 0 && selected_ < sheet::count(sheet_)) {
    json s = sheet_;
    s["entities"].erase(s["entities"].begin() + selected_);
    sheet_ = s;
    selected_ = -1;
    emit edited(QString::fromStdString(s.dump()), "Delete from the sheet");
    update();
    return;
  }
  if (e->key() == Qt::Key_F) { fit(); return; }
  QWidget::keyPressEvent(e);
}

void SheetView::resizeEvent(QResizeEvent*) {
  if (!fitted_) fit();
}

QImage SheetView::render(const json& s, QSize size) {
  QImage img(size, QImage::Format_RGB32);
  QRectF b = sheet::bounds(s);
  if (b.width() == 0 && b.height() == 0) b = QRectF(-50, -40, 100, 80);
  b = b.adjusted(-10, -10, 10, 10);
  double scale = std::min(size.width() / b.width(), size.height() / b.height());
  QPointF c = b.center();
  auto map = [&](QPointF q) {
    return QPointF(size.width() / 2.0 + (q.x() - c.x()) * scale, size.height() / 2.0 - (q.y() - c.y()) * scale);
  };
  QPainter p(&img);
  p.setRenderHint(QPainter::Antialiasing);
  QFont f = p.font();
  f.setPixelSize(15);
  p.setFont(f);
  Ink ink = inkFor(false);
  drawSheet(p, s, map, scale, QRectF(QPointF(0, 0), size), ink, -1);
  p.setPen(ink.preview);
  p.drawText(QRectF(10, size.height() - 28, size.width() - 20, 22), Qt::AlignLeft | Qt::AlignVCenter,
             QString("%1 · grid %2 mm").arg(QString::fromStdString(s.value("name", "")), sheet::num(gridStep(scale))));
  return img;
}
