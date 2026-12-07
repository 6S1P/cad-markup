#include "drawing.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSignalBlocker>
#include <QDate>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPdfWriter>
#include <QPushButton>
#include <QTextStream>
#include <QVBoxLayout>
#include <cmath>

using cad::json;

namespace {
const char* kViewNames[4] = {"FRONT", "TOP", "RIGHT", "ISOMETRIC"};

QString num(double v) { return QString::number(std::abs(v) < 5e-4 ? 0.0 : v, 'f', std::abs(v - std::round(v)) < 5e-3 ? 0 : 1); }

// The largest standard scale (1:1, 1:2, 2:1, ...) that is not above s.
double standardScale(double s) {
  static const double scales[] = {20, 10, 5, 4, 2, 1.5, 1, 0.75, 0.5, 0.4, 0.25, 0.2, 0.1, 0.05, 0.04, 0.02, 0.01, 0.005, 0.002, 0.001};
  for (double c : scales)
    if (c <= s + 1e-9) return c;
  return s;
}

QString scaleText(double s) {
  if (s >= 1) return QString("%1:1").arg(num(s));
  return QString("1:%1").arg(num(1 / s));
}

void line(SheetData& d, SheetItem::Kind k, QList<QPointF> pts) { d.items.push_back({k, std::move(pts), {}, 0}); }
void text(SheetData& d, QPointF at, const QString& t, double size = 3.5, SheetItem::Kind k = SheetItem::Text) {
  SheetItem it;
  it.kind = k;
  it.points = {at};
  it.text = t;
  it.size = size;
  d.items.push_back(it);
}

// An arrow head at `tip`, pointing away from `from`.
void arrow(SheetData& d, QPointF from, QPointF tip) {
  const QPointF v = tip - from;
  const double l = std::hypot(v.x(), v.y());
  if (l < 1e-9) return;
  const QPointF u = v / l, n(-u.y(), u.x());
  line(d, SheetItem::Dim, {tip - u * 3 + n * 0.9, tip, tip - u * 3 - n * 0.9});
}

// A linear dimension between a and b (sheet mm), offset to the side `off`, showing `value`.
void dimension(SheetData& d, QPointF a, QPointF b, QPointF off, const QString& value) {
  const QPointF a2 = a + off, b2 = b + off;
  const double ol = std::hypot(off.x(), off.y());
  const QPointF ou = ol > 0 ? off / ol : QPointF();
  line(d, SheetItem::Dim, {a + ou * 1.5, a2 + ou * 1.5});  // extension lines (a small gap at the part)
  line(d, SheetItem::Dim, {b + ou * 1.5, b2 + ou * 1.5});
  line(d, SheetItem::Dim, {a2, b2});
  arrow(d, (a2 + b2) / 2, a2);
  arrow(d, (a2 + b2) / 2, b2);
  text(d, (a2 + b2) / 2 + ou * 2.2, value, 3.5, SheetItem::Dim);
}
}  // namespace

namespace {
using Poly = QList<QPointF>;

// The parts of segment p-q inside the circle (c, r), as 0..1 parameters (empty when outside).
bool clipToCircle(QPointF p, QPointF q, QPointF c, double r, double& t0, double& t1) {
  const QPointF d = q - p, f = p - c;
  const double A = d.x() * d.x() + d.y() * d.y(), B = 2 * (f.x() * d.x() + f.y() * d.y()), C = f.x() * f.x() + f.y() * f.y() - r * r;
  if (A < 1e-18) return C <= 0 && (t0 = 0, t1 = 1, true);
  const double disc = B * B - 4 * A * C;
  if (disc <= 0) return false;
  const double sq = std::sqrt(disc);
  t0 = std::max(0.0, (-B - sq) / (2 * A));
  t1 = std::min(1.0, (-B + sq) / (2 * A));
  return t1 > t0;
}

// 45 degree hatch lines (spacing mm) filling the region the segments bound (even-odd).
QList<Poly> hatch(const QList<Poly>& outline, double spacing) {
  // Rotate by -45 degrees so the hatch lines are horizontal, scan, rotate back.
  const double k = std::sqrt(0.5);
  auto rot = [k](QPointF p) { return QPointF(k * (p.x() + p.y()), k * (p.y() - p.x())); };
  auto back = [k](QPointF p) { return QPointF(k * (p.x() - p.y()), k * (p.x() + p.y())); };
  QList<QPair<QPointF, QPointF>> segs;
  double lo = 1e300, hi = -1e300;
  for (const Poly& l : outline)
    for (int i = 1; i < l.size(); ++i) {
      const QPointF a = rot(l[i - 1]), b = rot(l[i]);
      segs.push_back({a, b});
      lo = std::min({lo, a.y(), b.y()});
      hi = std::max({hi, a.y(), b.y()});
    }
  QList<Poly> out;
  for (double y = std::ceil(lo / spacing) * spacing + spacing / 2; y < hi; y += spacing) {
    std::vector<double> xs;
    for (const auto& s : segs) {
      const QPointF a = s.first, b = s.second;
      if ((a.y() > y) == (b.y() > y)) continue;
      xs.push_back(a.x() + (y - a.y()) / (b.y() - a.y()) * (b.x() - a.x()));
    }
    std::sort(xs.begin(), xs.end());
    for (size_t i = 0; i + 1 < xs.size(); i += 2) out.push_back({back(QPointF(xs[i], y)), back(QPointF(xs[i + 1], y))});
  }
  return out;
}

// A polyline that closes on itself and keeps one distance from its middle: a circle (center, r).
bool asCircle(const std::vector<std::array<double, 2>>& l, QPointF& c, double& r) {
  if (l.size() < 8) return false;
  const auto& f = l.front();
  const auto& e = l.back();
  if (std::hypot(f[0] - e[0], f[1] - e[1]) > 1e-3) return false;
  double cx = 0, cy = 0;
  for (size_t i = 0; i + 1 < l.size(); ++i) { cx += l[i][0]; cy += l[i][1]; }
  cx /= double(l.size() - 1);
  cy /= double(l.size() - 1);
  double mn = 1e300, mx = 0;
  for (const auto& p : l) {
    const double d = std::hypot(p[0] - cx, p[1] - cy);
    mn = std::min(mn, d);
    mx = std::max(mx, d);
  }
  if (mx < 1e-6 || (mx - mn) > 0.01 * mx) return false;
  c = QPointF(cx, cy);
  r = (mn + mx) / 2;
  return true;
}
}  // namespace

double autoSectionY(const cad::View2D& top, double lo, double hi) {
  std::vector<double> ys;
  for (const auto& l : top.visible) {
    QPointF c;
    double r = 0;
    if (asCircle(l, c, r) && 2 * r < 0.9 * (hi - lo)) ys.push_back(c.y());
  }
  double best = (lo + hi) / 2;
  int most = 0;
  for (double y : ys) {
    int n = 0;
    for (double z : ys) n += std::abs(z - y) < 0.05;
    if (n > most) { most = n; best = y; }
  }
  return best;
}

SheetData makeSheet(const cad::View2D views[4], const QString& title, const QString& material, double massG, bool hidden) {
  cad::View2D all[6];
  for (int i = 0; i < 4; ++i) all[i] = views[i];
  DrawingOptions o;
  o.hidden = hidden;
  return makeSheet(all, title, material, massG, o);
}

SheetData makeSheet(const cad::View2D views[6], const QString& title, const QString& material, double massG, const DrawingOptions& opt) {
  SheetData d;
  const bool hidden = opt.hidden;
  const double W = d.width, H = d.height, m = 10;
  // Border and title block (bottom right).
  line(d, SheetItem::Frame, {{m, m}, {W - m, m}, {W - m, H - m}, {m, H - m}, {m, m}});
  const double tbW = 170, tbH = 36, tx = W - m - tbW, ty = H - m - tbH;
  line(d, SheetItem::Frame, {{tx, H - m}, {tx, ty}, {W - m, ty}});
  line(d, SheetItem::Frame, {{tx, ty + 14}, {W - m, ty + 14}});
  line(d, SheetItem::Frame, {{tx, ty + 25}, {W - m, ty + 25}});
  line(d, SheetItem::Frame, {{tx + 85, ty + 14}, {tx + 85, H - m}});
  // Cells above the title block: top | iso over front | right; with a section or detail view a
  // third column: detail over section.
  const bool extra = opt.section || opt.detail;
  const int cols = extra ? 3 : 2;
  const double gx = m + 8, gy = m + 8, cw = (W - 2 * gx) / cols, ch = (ty - 6 - gy) / 2;
  QRectF cells[6] = {QRectF(gx, gy + ch, cw, ch), QRectF(gx, gy, cw, ch), QRectF(gx + cw, gy + ch, cw, ch), QRectF(gx + cw, gy, cw, ch),
                     QRectF(gx + 2 * cw, gy + ch, cw, ch), QRectF(gx + 2 * cw, gy, cw, ch)};
  const int count = opt.section ? 5 : 4;
  double s = 1e9;
  for (int i = 0; i < count; ++i) {
    const double w = views[i].box[2] - views[i].box[0], h = views[i].box[3] - views[i].box[1];
    if (w > 1e-9) s = std::min(s, (cells[i].width() - 30) / w);
    if (h > 1e-9) s = std::min(s, (cells[i].height() - 26) / h);
  }
  if (s > 1e8) s = 1;
  s = standardScale(s);
  d.scale = s;
  d.sectionAt = opt.sectionAt;
  auto mapper = [&](int i, double scale) {
    const cad::View2D& v = views[i];
    const QPointF mid((v.box[0] + v.box[2]) / 2, (v.box[1] + v.box[3]) / 2);
    const QPointF c = cells[i].center();
    return [c, mid, scale](const std::array<double, 2>& p) { return QPointF(c.x() + (p[0] - mid.x()) * scale, c.y() - (p[1] - mid.y()) * scale); };
  };
  for (int i = 0; i < count; ++i) {
    const cad::View2D& v = views[i];
    const auto at = mapper(i, s);
    const QPointF c = cells[i].center();
    for (const auto& l : v.visible) {
      QList<QPointF> pts;
      for (const auto& p : l) pts << at(p);
      line(d, SheetItem::Visible, pts);
    }
    if (hidden && i != 3)
      for (const auto& l : v.hidden) {
        QList<QPointF> pts;
        for (const auto& p : l) pts << at(p);
        line(d, SheetItem::Hidden, pts);
      }
    const QPointF lo = at({v.box[0], v.box[1]}), hi = at({v.box[2], v.box[3]});  // lo: bottom left on the sheet
    text(d, QPointF(c.x(), lo.y() + 14), i == 4 ? "SECTION A-A" : kViewNames[i], 3);
    const double w = v.box[2] - v.box[0], h = v.box[3] - v.box[1];
    if (i == 0) {  // front: overall width below, height on the left
      dimension(d, lo, QPointF(hi.x(), lo.y()), QPointF(0, 7), num(w));
      dimension(d, lo, QPointF(lo.x(), hi.y()), QPointF(-7, 0), num(h));
    } else if (i == 2) {  // right: the depth below
      dimension(d, lo, QPointF(hi.x(), lo.y()), QPointF(0, 7), num(w));
    } else if (i == 1) {  // top: width above and depth on the left, then every hole's diameter
      dimension(d, QPointF(lo.x(), hi.y()), hi, QPointF(0, -7), num(w));
      // The depth: on the left, or on the right when the cut line's label would sit on its number.
      const bool cutNearMiddle = opt.section && std::abs(at({0, opt.sectionAt}).y() - (lo.y() + hi.y()) / 2) < 8;
      if (cutNearMiddle) dimension(d, QPointF(hi.x(), lo.y()), hi, QPointF(12, 0), num(h));
      else dimension(d, lo, QPointF(lo.x(), hi.y()), QPointF(-7, 0), num(h));
      QList<double> done;
      for (const auto& l : v.visible) {
        QPointF cc;
        double r = 0;
        if (!asCircle(l, cc, r) || done.size() >= 6) continue;
        bool seen = false;
        for (double x : done) seen = seen || std::abs(x - r) < 1e-3;
        if (seen || 2 * r > 0.9 * std::min(w, h)) continue;  // one label per size; not the outline
        done << r;
        const QPointF ctr = at({cc.x(), cc.y()});
        const QPointF edge = ctr + QPointF(r * s, -r * s) * std::sqrt(0.5), knee = edge + QPointF(6, -6);
        line(d, SheetItem::Dim, {edge, knee, knee + QPointF(10, 0)});
        arrow(d, knee, edge);
        text(d, knee + QPointF(5, -2.2), "Ø" + num(2 * r), 3.5, SheetItem::Dim);
      }
      if (opt.section) {  // the cutting line A-A across the top view, through the section's plane
        const double y = at({0, opt.sectionAt}).y();
        line(d, SheetItem::Dim, {QPointF(lo.x() - 3.5, y), QPointF(hi.x() + 3.5, y)});  // inside the dimension lines (7 out)
        for (double x : {lo.x() - 3.5, hi.x() + 3.5}) {
          arrow(d, QPointF(x, y), QPointF(x, y + 6));  // looking toward the back (the arrows point the way it is seen)
          text(d, QPointF(x, y + 9), "A", 4, SheetItem::Dim);
        }
      }
    } else if (i == 4) {
      QList<Poly> outline;
      for (const auto& l : v.cut) {
        Poly pts;
        for (const auto& p : l) pts << at(p);
        outline << pts;
        line(d, SheetItem::Visible, pts);
      }
      for (const Poly& h : hatch(outline, 2.5)) line(d, SheetItem::Dim, h);
      dimension(d, lo, QPointF(hi.x(), lo.y()), QPointF(0, 7), num(w));
    }
  }
  if (opt.detail) {  // detail B: the busiest spot of the front view, twice the sheet scale
    const cad::View2D& v = views[0];
    const double w = v.box[2] - v.box[0], h = v.box[3] - v.box[1];
    const double r = 0.2 * std::max(w, h);
    std::vector<std::array<double, 2>> pts;
    for (const auto& l : v.visible)
      for (const auto& p : l) pts.push_back(p);
    // Score a spot by how many separate lines (visible and hidden) pass inside the circle: corners
    // where many edges meet, hole outlines, steps. Up to 5 spots, each clear of the ones before.
    auto score = [&](const std::array<double, 2>& c) {
      int n = 0;
      for (const auto* set : {&v.visible, &v.hidden})
        for (const auto& l : *set)
          for (const auto& p : l)
            if (std::hypot(p[0] - c[0], p[1] - c[1]) < r) { ++n; break; }
      return n;
    };
    std::vector<std::pair<int, std::array<double, 2>>> scored;
    for (size_t i = 0; i < pts.size(); i += std::max<size_t>(1, pts.size() / 400)) scored.push_back({score(pts[i]), pts[i]});
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::array<double, 2>> spots;
    for (const auto& sp : scored) {
      bool clear = true;
      for (const auto& q : spots) clear = clear && std::hypot(q[0] - sp.second[0], q[1] - sp.second[1]) > 1.5 * r;
      if (clear) spots.push_back(sp.second);
      if (spots.size() >= 5) break;
    }
    std::array<double, 2> best{v.box[0] + 0.25 * w, v.box[1] + 0.25 * h};
    if (!spots.empty()) best = spots[size_t(std::max(0, opt.detailSpot)) % spots.size()];
    const auto at = mapper(0, s);
    const QPointF bc = at(best);
    Poly ring, ring2;
    const double fit = (std::min(cells[5].width(), cells[5].height()) - 30) / (2 * r);
    const double ds = opt.detailScale > 0 ? std::min(opt.detailScale * s, fit) : std::min(standardScale(2 * s), fit);
    const QPointF dc = cells[5].center();
    for (int i = 0; i <= 48; ++i) {
      const double a = 2 * M_PI * i / 48;
      ring << bc + QPointF(std::cos(a), std::sin(a)) * r * s;
      ring2 << dc + QPointF(std::cos(a), std::sin(a)) * r * ds;
    }
    line(d, SheetItem::Dim, ring);
    text(d, bc + QPointF(r * s * 0.75 + 3, -r * s * 0.75 - 3), "B", 4, SheetItem::Dim);
    line(d, SheetItem::Frame, ring2);
    auto clipped = [&](const std::vector<std::vector<std::array<double, 2>>>& lines, SheetItem::Kind kind) {
      for (const auto& l : lines)
        for (size_t i = 1; i < l.size(); ++i) {
          const QPointF p(l[i - 1][0], l[i - 1][1]), q(l[i][0], l[i][1]);
          double t0, t1;
          if (!clipToCircle(p, q, QPointF(best[0], best[1]), r, t0, t1)) continue;
          auto put = [&](QPointF x) { return dc + QPointF(x.x() - best[0], -(x.y() - best[1])) * ds; };
          line(d, kind, {put(p + (q - p) * t0), put(p + (q - p) * t1)});
        }
    };
    clipped(v.visible, SheetItem::Visible);
    if (hidden) clipped(v.hidden, SheetItem::Hidden);
    text(d, QPointF(dc.x(), dc.y() + r * ds + 8), "DETAIL B  " + scaleText(ds), 3);
  }
  text(d, QPointF(tx + 85, ty + 7), title.isEmpty() ? "Part" : title, 6);
  text(d, QPointF(tx + 42.5, ty + 19.5), "Material: " + (material.isEmpty() ? "-" : material), 3);
  text(d, QPointF(tx + 127.5, ty + 19.5), massG > 0 ? QString("Mass: %1 g").arg(QString::number(massG, 'f', 1)) : "Mass: -", 3);
  text(d, QPointF(tx + 42.5, ty + 30.5), "Scale " + scaleText(s) + "  ·  Units: mm", 3);
  text(d, QPointF(tx + 127.5, ty + 30.5), QDate::currentDate().toString(Qt::ISODate) + "  ·  Third angle", 3);
  return d;
}

void paintSheet(QPainter& p, const SheetData& s, double k) {
  p.save();
  p.setRenderHint(QPainter::Antialiasing);
  p.fillRect(QRectF(0, 0, s.width * k, s.height * k), Qt::white);
  for (const SheetItem& it : s.items) {
    if (it.kind == SheetItem::Text || (it.kind == SheetItem::Dim && !it.text.isEmpty())) {
      QFont f("Arial");
      f.setPixelSize(std::max(1, int(std::lround(it.size * k))));
      p.setFont(f);
      p.setPen(it.kind == SheetItem::Dim ? QColor(20, 60, 160) : Qt::black);
      const QPointF a = it.points.value(0) * k;
      const QRectF r(a.x() - 200 * k, a.y() - it.size * k, 400 * k, it.size * 2 * k);
      p.drawText(r, Qt::AlignCenter, it.text);
      continue;
    }
    QPen pen(it.kind == SheetItem::Dim ? QColor(20, 60, 160) : Qt::black);
    pen.setWidthF((it.kind == SheetItem::Visible ? 0.5 : it.kind == SheetItem::Frame ? 0.6 : 0.25) * k);
    pen.setCapStyle(Qt::RoundCap);
    if (it.kind == SheetItem::Hidden) {
      pen.setColor(QColor(90, 90, 90));
      pen.setDashPattern({8, 6});
    }
    p.setPen(pen);
    QPainterPath path;
    for (int i = 0; i < it.points.size(); ++i) {
      if (i == 0) path.moveTo(it.points[i] * k);
      else path.lineTo(it.points[i] * k);
    }
    p.drawPath(path);
  }
  p.restore();
}

void DrawingSheetView::paintEvent(QPaintEvent*) {
  QPainter p(this);
  p.fillRect(rect(), QColor(120, 122, 128));
  const double k = std::min((width() - 20) / sheet_.width, (height() - 20) / sheet_.height);
  p.translate((width() - sheet_.width * k) / 2, (height() - sheet_.height * k) / 2);
  paintSheet(p, sheet_, k);
}

QString writePdf(const SheetData& s, const QString& path) {
  QPdfWriter pdf(path);
  pdf.setPageSize(QPageSize(QPageSize::A3));
  pdf.setPageOrientation(QPageLayout::Landscape);
  pdf.setPageMargins(QMarginsF(0, 0, 0, 0));
  pdf.setResolution(300);
  pdf.setTitle("Drawing");
  QPainter p;
  if (!p.begin(&pdf)) return "Cannot write " + path;
  paintSheet(p, s, pdf.width() / s.width);
  p.end();
  return {};
}

QString writeDxf(const SheetData& s, const QString& path) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return "Cannot write " + path;
  QTextStream o(&f);
  auto g = [&o](int code, const QString& v) { o << code << "\n" << v << "\n"; };
  auto n = [](double v) { return QString::number(v, 'f', 4); };
  // R12: layers, then lines and text in sheet mm (y up).
  g(0, "SECTION");
  g(2, "TABLES");
  g(0, "TABLE");
  g(2, "LTYPE");
  g(0, "LTYPE"); g(2, "CONTINUOUS"); g(70, "0"); g(3, "Solid"); g(72, "65"); g(73, "0"); g(40, "0.0");
  g(0, "LTYPE"); g(2, "HIDDEN"); g(70, "0"); g(3, "Hidden"); g(72, "65"); g(73, "2"); g(40, "4.0"); g(49, "2.5"); g(49, "-1.5");
  g(0, "ENDTAB");
  g(0, "TABLE");
  g(2, "LAYER");
  for (auto [name, color, type] : {std::tuple{"VISIBLE", "7", "CONTINUOUS"}, std::tuple{"HIDDEN", "8", "HIDDEN"},
                                   std::tuple{"DIM", "5", "CONTINUOUS"}, std::tuple{"FRAME", "7", "CONTINUOUS"}, std::tuple{"TEXT", "7", "CONTINUOUS"}}) {
    g(0, "LAYER"); g(2, name); g(70, "0"); g(62, color); g(6, type);
  }
  g(0, "ENDTAB");
  g(0, "ENDSEC");
  g(0, "SECTION");
  g(2, "ENTITIES");
  for (const SheetItem& it : s.items) {
    const QString layer = it.kind == SheetItem::Visible ? "VISIBLE" : it.kind == SheetItem::Hidden ? "HIDDEN" : it.kind == SheetItem::Dim ? "DIM"
                        : it.kind == SheetItem::Frame ? "FRAME" : "TEXT";
    if (!it.text.isEmpty()) {
      const QPointF a = it.points.value(0);
      g(0, "TEXT"); g(8, layer); g(10, n(a.x())); g(20, n(s.height - a.y())); g(30, "0"); g(40, n(it.size)); g(1, it.text);
      g(72, "1"); g(73, "2"); g(11, n(a.x())); g(21, n(s.height - a.y())); g(31, "0");
      continue;
    }
    for (int i = 1; i < it.points.size(); ++i) {
      g(0, "LINE"); g(8, layer);
      g(10, n(it.points[i - 1].x())); g(20, n(s.height - it.points[i - 1].y())); g(30, "0");
      g(11, n(it.points[i].x())); g(21, n(s.height - it.points[i].y())); g(31, "0");
    }
  }
  g(0, "ENDSEC");
  g(0, "EOF");
  return {};
}

DrawingDialog::DrawingDialog(AppModel* model, const QString& title, QWidget* parent) : QDialog(parent), model_(model), title_(title) {
  setAttribute(Qt::WA_DeleteOnClose);
  setWindowTitle("Drawing: " + title);
  resize(1100, 800);
  auto* lay = new QVBoxLayout(this);
  view_ = new DrawingSheetView(this);
  lay->addWidget(view_, 1);
  auto* row = new QHBoxLayout;
  auto* hidden = new QCheckBox("Hidden lines", this);
  hidden->setChecked(true);
  connect(hidden, &QCheckBox::toggled, this, [this](bool on) { hidden_ = on; rebuild(); });
  row->addWidget(hidden);
  auto* section = new QCheckBox("Section A-A", this);
  connect(section, &QCheckBox::toggled, this, [this](bool on) { options_.section = on; rebuild(); });
  row->addWidget(section);
  // Where A-A cuts: Auto (through the row with the most holes) or a typed model Y.
  cutAt_ = new QDoubleSpinBox(this);
  cutAt_->setRange(-1e5, 1e5);
  cutAt_->setDecimals(1);
  cutAt_->setPrefix("at Y ");
  cutAt_->setSuffix(" mm");
  cutAt_->setToolTip("Where Section A-A cuts (model Y). Untick Auto to type it; Auto cuts through the row with the most holes");
  cutAt_->setEnabled(false);
  auto* cutAuto = new QCheckBox("Auto", this);
  cutAuto->setChecked(true);
  cutAuto->setEnabled(false);
  connect(section, &QCheckBox::toggled, this, [this, cutAuto](bool on) { cutAuto->setEnabled(on); cutAt_->setEnabled(on && !cutAuto->isChecked()); });
  connect(cutAuto, &QCheckBox::toggled, this, [this](bool on) {
    options_.sectionAuto = on;
    cutAt_->setEnabled(!on && options_.section);
    if (!on) options_.sectionY = cutAt_->value();
    rebuild();
  });
  connect(cutAt_, &QDoubleSpinBox::editingFinished, this, [this] {
    if (options_.sectionAuto) return;
    options_.sectionY = cutAt_->value();
    rebuild();
  });
  row->addWidget(cutAuto);
  row->addWidget(cutAt_);
  auto* detail = new QCheckBox("Detail view", this);
  row->addWidget(detail);
  auto* spot = new QComboBox(this);
  for (int i = 1; i <= 5; ++i) spot->addItem(QString("spot %1").arg(i));
  spot->setToolTip("Which busy spot of the front view the detail circle shows (spot 1 is the busiest)");
  spot->setEnabled(false);
  auto* dscale = new QComboBox(this);
  dscale->addItems({"2:1", "3:1", "4:1", "5:1"});
  dscale->setToolTip("The detail view's scale, relative to the sheet");
  dscale->setEnabled(false);
  connect(detail, &QCheckBox::toggled, this, [this, spot, dscale](bool on) {
    options_.detail = on;
    spot->setEnabled(on);
    dscale->setEnabled(on);
    rebuild();
  });
  connect(spot, &QComboBox::currentIndexChanged, this, [this](int i) { options_.detailSpot = i; rebuild(); });
  connect(dscale, &QComboBox::currentIndexChanged, this, [this](int i) { options_.detailScale = i + 2; rebuild(); });
  row->addWidget(spot);
  row->addWidget(dscale);
  row->addStretch();
  auto* pdf = new QPushButton("Export PDF…", this);
  auto* dxf = new QPushButton("Export DXF…", this);
  auto* close = new QPushButton("Close", this);
  row->addWidget(pdf);
  row->addWidget(dxf);
  row->addWidget(close);
  lay->addLayout(row);
  connect(close, &QPushButton::clicked, this, &QDialog::close);
  auto save = [this](const QString& ext) {
    const QString base = model_->path().isEmpty() ? "drawing" : QFileInfo(model_->path()).completeBaseName().remove(".cad");
    const QString path = QFileDialog::getSaveFileName(this, "Export drawing", base + "." + ext, ext.toUpper() + " (*." + ext + ")");
    if (path.isEmpty()) return;
    const QString err = ext == "pdf" ? writePdf(sheet(), path) : writeDxf(sheet(), path);
    if (!err.isEmpty()) QMessageBox::warning(this, "Drawing", err);
  };
  connect(pdf, &QPushButton::clicked, this, [save] { save("pdf"); });
  connect(dxf, &QPushButton::clicked, this, [save] { save("dxf"); });
  rebuild();
}

void DrawingDialog::rebuild(std::function<void()> done) {
  const bool hidden = hidden_;
  const json& doc = model_->doc();
  const QString material = QString::fromStdString(doc.value("material", ""));
  const double density = cad::densityOf(material.toStdString());
  struct Out {
    cad::View2D v[6];
    double sectionAt = 0, lo = 0, hi = 0;
    double mass = 0;
    QString error;
  };
  QPointer<DrawingDialog> self(this);
  const bool section = options_.section, sectionAuto = options_.sectionAuto;
  const double sectionY = options_.sectionY;
  model_->onKernel<std::shared_ptr<Out>>([hidden, density, section, sectionAuto, sectionY](cad::Kernel& k, BuildPtr r) {
    auto o = std::make_shared<Out>();
    if (!r || !r->body) { o->error = "Build a solid first"; return o; }
    try {
      const cad::Vec3 dirs[4][2] = {{{0, -1, 0}, {1, 0, 0}}, {{0, 0, 1}, {1, 0, 0}}, {{1, 0, 0}, {0, 1, 0}}, {{1, -1, 1}, {1, 1, 0}}};
      for (int i = 0; i < 4; ++i) o->v[i] = k.project(r->body, dirs[i][0], dirs[i][1], hidden && i < 3);
      if (section) {  // A-A: a cut front to back at sectionAt, seen from the front
        const auto b = k.bounds(r->body);
        o->lo = b[0].y;
        o->hi = b[1].y;
        o->sectionAt = sectionAuto ? autoSectionY(o->v[1], b[0].y, b[1].y) : std::clamp(sectionY, b[0].y + 1e-3, b[1].y - 1e-3);
        cad::Vec3 at = (b[0] + b[1]) * 0.5;
        at.y = o->sectionAt;
        o->v[4] = k.sectionView(r->body, at, {0, -1, 0}, {1, 0, 0}, hidden);
      }
      if (density > 0) o->mass = k.volume(r->body) * density / 1000;
    } catch (const std::exception& e) {
      o->error = e.what();
    }
    return o;
  }).then(this, [self, material, done](const std::shared_ptr<Out>& o) {
    if (!self) return;
    if (!o->error.isEmpty()) { self->setWindowTitle("Drawing: " + o->error); if (done) done(); return; }
    DrawingOptions opt = self->options_;
    opt.hidden = self->hidden_;
    opt.sectionAt = o->sectionAt;
    self->sectionLo_ = o->lo;
    self->sectionHi_ = o->hi;
    if (self->cutAt_ && opt.section) {
      const QSignalBlocker block(self->cutAt_);
      self->cutAt_->setRange(o->lo, o->hi);
      self->cutAt_->setValue(o->sectionAt);
    }
    self->view_->setSheet(makeSheet(o->v, self->title_, material, o->mass, opt));
    if (done) done();
  });
}
