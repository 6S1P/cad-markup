#include "drawing.h"

#include <QCheckBox>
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

SheetData makeSheet(const cad::View2D views[4], const QString& title, const QString& material, double massG, bool hidden) {
  SheetData d;
  const double W = d.width, H = d.height, m = 10;
  // Border and title block (bottom right).
  line(d, SheetItem::Frame, {{m, m}, {W - m, m}, {W - m, H - m}, {m, H - m}, {m, m}});
  const double tbW = 170, tbH = 36, tx = W - m - tbW, ty = H - m - tbH;
  line(d, SheetItem::Frame, {{tx, H - m}, {tx, ty}, {W - m, ty}});
  line(d, SheetItem::Frame, {{tx, ty + 14}, {W - m, ty + 14}});
  line(d, SheetItem::Frame, {{tx, ty + 25}, {W - m, ty + 25}});
  line(d, SheetItem::Frame, {{tx + 85, ty + 14}, {tx + 85, H - m}});
  // Two by two cells above the title block: top | iso over front | right.
  const double gx = m + 8, gy = m + 8, cw = (W - 2 * gx) / 2, ch = (ty - 6 - gy) / 2;
  const QRectF cells[4] = {QRectF(gx, gy + ch, cw, ch), QRectF(gx, gy, cw, ch), QRectF(gx + cw, gy + ch, cw, ch), QRectF(gx + cw, gy, cw, ch)};
  double s = 1e9;
  for (int i = 0; i < 4; ++i) {
    const double w = views[i].box[2] - views[i].box[0], h = views[i].box[3] - views[i].box[1];
    if (w > 1e-9) s = std::min(s, (cells[i].width() - 30) / w);
    if (h > 1e-9) s = std::min(s, (cells[i].height() - 26) / h);
  }
  if (s > 1e8) s = 1;
  s = standardScale(s);
  d.scale = s;
  for (int i = 0; i < 4; ++i) {
    const cad::View2D& v = views[i];
    const QPointF mid((v.box[0] + v.box[2]) / 2, (v.box[1] + v.box[3]) / 2);
    const QPointF c = cells[i].center();
    auto at = [&](const std::array<double, 2>& p) { return QPointF(c.x() + (p[0] - mid.x()) * s, c.y() - (p[1] - mid.y()) * s); };
    for (const auto& l : v.visible) {
      QList<QPointF> pts;
      for (const auto& p : l) pts << at(p);
      line(d, SheetItem::Visible, pts);
    }
    if (hidden && i < 3)
      for (const auto& l : v.hidden) {
        QList<QPointF> pts;
        for (const auto& p : l) pts << at(p);
        line(d, SheetItem::Hidden, pts);
      }
    const QPointF lo = at({v.box[0], v.box[1]}), hi = at({v.box[2], v.box[3]});  // lo: bottom left on the sheet
    text(d, QPointF(c.x(), lo.y() + 14), kViewNames[i], 3);
    const double w = v.box[2] - v.box[0], h = v.box[3] - v.box[1];
    if (i == 0) {  // front: overall width below, height on the left
      dimension(d, lo, QPointF(hi.x(), lo.y()), QPointF(0, 7), num(w));
      dimension(d, lo, QPointF(lo.x(), hi.y()), QPointF(-7, 0), num(h));
    } else if (i == 2) {  // right: the depth below
      dimension(d, lo, QPointF(hi.x(), lo.y()), QPointF(0, 7), num(w));
    }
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
    cad::View2D v[4];
    double mass = 0;
    QString error;
  };
  QPointer<DrawingDialog> self(this);
  model_->onKernel<std::shared_ptr<Out>>([hidden, density](cad::Kernel& k, BuildPtr r) {
    auto o = std::make_shared<Out>();
    if (!r || !r->body) { o->error = "Build a solid first"; return o; }
    try {
      const cad::Vec3 dirs[4][2] = {{{0, -1, 0}, {1, 0, 0}}, {{0, 0, 1}, {1, 0, 0}}, {{1, 0, 0}, {0, 1, 0}}, {{1, -1, 1}, {1, 1, 0}}};
      for (int i = 0; i < 4; ++i) o->v[i] = k.project(r->body, dirs[i][0], dirs[i][1], hidden && i < 3);
      if (density > 0) o->mass = k.volume(r->body) * density / 1000;
    } catch (const std::exception& e) {
      o->error = e.what();
    }
    return o;
  }).then(this, [self, material, done](const std::shared_ptr<Out>& o) {
    if (!self) return;
    if (!o->error.isEmpty()) { self->setWindowTitle("Drawing: " + o->error); if (done) done(); return; }
    self->view_->setSheet(makeSheet(o->v, self->title_, material, o->mass, self->hidden_));
    if (done) done();
  });
}
