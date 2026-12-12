#include "theme.h"

#include <QApplication>
#include <QFont>
#include <QHash>
#include <QPainter>
#include <QPalette>
#include <QStyleFactory>
#include <QSvgRenderer>

namespace theme {
namespace {

bool gDark = false;

Tokens light() {
  return {QColor("#f4f4f2"), QColor("#ffffff"), QColor("#f7f7f5"), QColor("#e4e3df"), QColor("#1d1d1b"),
          QColor("#7a7974"), QColor("#d9774b"), QColor("#ffffff"), QColor("#eceae6"), QColor("#e5484d"), QColor("#30a46c")};
}
Tokens darkTokens() {
  return {QColor("#1b1b1a"), QColor("#242422"), QColor("#2b2b29"), QColor("#393936"), QColor("#ecebe7"),
          QColor("#9a9993"), QColor("#e08a5f"), QColor("#ffffff"), QColor("#20201f"), QColor("#f2555a"), QColor("#3dbb7f")};
}
Tokens gTokens = light();

// 24x24 line icons, stroke = currentColor (drawn for this app).
const QHash<QString, QString>& svgs() {
  static const QHash<QString, QString> m = {
    {"menu", R"(<path d="M4 7h16M4 12h16M4 17h16"/>)"},
    // Modeling commands (command bar).
    {"sketch", R"(<path d="M3 20h18"/><path d="m6 16 9.5-9.5 3 3L9 19H6z"/><path d="m13.5 8.5 3 3"/>)"},
    {"exitSketch", R"(<path d="m4 15 8.5-8.5 3 3L7 18H4z"/><path d="m14 18.5 2.5 2.5 4.5-5"/>)"},
    {"extrude", R"(<path d="M4 16.5 12 20l8-3.5-8-3.5z"/><path d="M4 16.5V12M20 16.5V12" opacity=".45"/><path d="M12 13V3.5M8.8 6.7 12 3.5l3.2 3.2"/>)"},
    {"extrudeCut", R"(<path d="M3 9.5 12 5l9 4.5-9 4.5z"/><path d="M3 9.5v5.5l9 4.5 9-4.5V9.5"/><ellipse cx="12" cy="9.5" rx="3.4" ry="1.6"/><path d="M8.6 9.5v4M15.4 9.5v4" opacity=".55"/>)"},
    {"revolve", R"(<path d="M12 2.5v19" stroke-dasharray="2 2"/><path d="M12 6.5c4.5 0 7 2.4 7 5.5s-2.5 5.5-7 5.5"/><path d="M12 6.5C7.5 6.5 5 8.9 5 12s2.5 5.5 7 5.5" opacity=".45"/><path d="m16.2 15.6 2.8 1.9-2.4 2.1"/>)"},
    {"sweep", R"(<path d="M4 18c3 0 4-3 6-7s4-6 10-6" stroke-dasharray="2 2"/><ellipse cx="5" cy="17" rx="2" ry="3"/><ellipse cx="19" cy="6" rx="2" ry="3"/><path d="M5 14c3 0 4-3 6-7 1-2 4-4 8-4M5 20c4 0 5-3 7-7 1-2 3-4 7-4" opacity=".55"/>)"},
    {"rib", R"(<path d="M4 20h16M4 20V4"/><path d="M4 9 15 20" /><path d="M4 9l2 0 11 11" opacity=".5"/>)"},
    {"wrap", R"(<ellipse cx="12" cy="5" rx="6" ry="2"/><path d="M6 5v14c0 1.1 2.7 2 6 2s6-.9 6-2V5"/><path d="M9 10h5v5H9z"/>)"},
    {"error", R"(<circle cx="12" cy="12" r="9"/><path d="M12 7v6M12 16.5v.5"/>)"},
    {"warning", R"(<path d="M12 3 2 20h20z"/><path d="M12 9v5M12 17v.5"/>)"},
    {"keyboard", R"(<rect x="2" y="6" width="20" height="12" rx="2"/><path d="M6 10h1M10 10h1M14 10h1M18 10h1M7 14h10"/>)"},
    {"equations", R"(<path d="M9 4c-2 0-2 2-2.5 5L5 20"/><path d="M4 10h6"/><path d="M13 11l6 7M19 11l-6 7"/>)"},
    {"configurations", R"(<rect x="3" y="12" width="12" height="8"/><path d="M6 12V8h12v8h-3"/><path d="M9 8V4h12v8h-3"/>)"},
    {"appearance", R"(<path d="M12 3a9 9 0 1 0 0 18c1.5 0 2-1 2-2s-1-1.5-1-2.5S14 15 15 15h3a3 3 0 0 0 3-3c0-5-4-9-9-9z"/><circle cx="7.5" cy="11" r="1.2"/><circle cx="10" cy="7" r="1.2"/><circle cx="15" cy="7.5" r="1.2"/>)"},
    {"drawing", R"(<rect x="3" y="4" width="18" height="16"/><rect x="6" y="7" width="5" height="5"/><rect x="13" y="7" width="5" height="5"/><path d="M14 17h5M3 15h5"/>)"},
    {"packandgo", R"(<path d="M3 8l9-4 9 4v9l-9 4-9-4z"/><path d="M3 8l9 4 9-4M12 12v9"/>)"},
    {"thicken", R"(<path d="M3 15c4-4 14-4 18 0"/><path d="M3 19c4-4 14-4 18 0"/><path d="M12 5v6M9 8l3-3 3 3"/>)"},
    {"structural", R"(<path d="M4 20V8l4-4h12v12l-4 4z"/><path d="M4 8h12v12M16 8l4-4"/>)"},
    {"cavity", R"(<rect x="3" y="4" width="18" height="16"/><path d="M3 12h18"/><circle cx="12" cy="12" r="4"/>)"},
    {"sheetmetal", R"(<path d="M3 17l7-4V5L3 9z"/><path d="M10 13l11 0V5H10"/>)"},
    {"mass", R"(<path d="M7 8h10l3 12H4z"/><circle cx="12" cy="5.5" r="2.5"/>)"},
    {"interference", R"(<rect x="3" y="6" width="11" height="11"/><rect x="10" y="3" width="11" height="11"/><path d="M10 6h4v8h-4z" fill="currentColor" opacity=".35"/>)"},
    {"explode", R"(<rect x="9" y="9" width="6" height="6"/><path d="M4 4l3 3M20 4l-3 3M4 20l3-3M20 20l-3-3"/><path d="M4 4h3M4 4v3M20 4h-3M20 4v3M4 20h3M4 20v-3M20 20h-3M20 20v-3" opacity=".6"/>)"},
    {"mate", R"(<path d="M3 15h8v5H3zM13 4h8v5h-8z"/><path d="M7 15v-4h10V9" stroke-dasharray="2 2"/>)"},
    {"draft", R"(<path d="M3 20h18"/><path d="M6 20 8 6h8l2 14"/><path d="M8 6 6 20" stroke-dasharray="2 2" opacity=".5"/>)"},
    {"loft", R"(<path d="M3 18.5 9 16l6 2.5-6 2.5z"/><path d="M8 5.5 12 4l4 1.5L12 7z"/><path d="M3 18.5 8 5.5M15 18.5l1-13M9 21l3-14" opacity=".55"/>)"},
    {"revolveCut", R"(<path d="M12 2.5v19" stroke-dasharray="2 2"/><path d="M4 9h16v8H4z"/><path d="M9 9c0 2.5 1.3 4 3 4s3-1.5 3-4"/>)"},
    {"fillet", R"(<path d="M4 20V11a7 7 0 0 1 7-7h9"/><path d="M4 20h16V4" opacity=".4"/>)"},
    {"chamfer", R"(<path d="M4 20V10l6-6h10"/><path d="M4 20h16V4" opacity=".4"/>)"},
    {"shell", R"(<path d="M3 8l9-4 9 4v8l-9 4-9-4z"/><path d="m7 9.6 5-2.2 5 2.2v4.8l-5 2.2-5-2.2z"/>)"},
    {"hole", R"(<path d="M3 9l9-4 9 4-9 4z"/><path d="M3 9v6l9 4 9-4V9"/><ellipse cx="12" cy="9" rx="2.8" ry="1.3"/><path d="M9.2 9v5.5M14.8 9v5.5" opacity=".55"/>)"},
    {"linearPattern", R"(<rect x="2.5" y="9" width="5" height="6" rx="1"/><rect x="9.5" y="9" width="5" height="6" rx="1" opacity=".6"/><rect x="16.5" y="9" width="5" height="6" rx="1" opacity=".35"/><path d="M3 19h18M18 17l3 2-3 2"/>)"},
    {"circularPattern", R"(<circle cx="12" cy="12" r="7" stroke-dasharray="2 2.2"/><circle cx="12" cy="5" r="2"/><circle cx="18.1" cy="15.5" r="2" opacity=".6"/><circle cx="5.9" cy="15.5" r="2" opacity=".35"/>)"},
    {"mirror", R"(<path d="M12 2.5v19" stroke-dasharray="2 2"/><path d="M9.5 6.5 4 17.5h5.5z"/><path d="m14.5 6.5 5.5 11h-5.5z" opacity=".55"/>)"},
    {"plane", R"(<path d="M2.5 16.5 7 7.5h14.5L17 16.5z"/>)"},
    {"axis", R"(<path d="M3.5 20.5 20.5 3.5" stroke-dasharray="4 2 1 2"/><circle cx="12" cy="12" r="1.6"/>)"},
    {"refGeometry", R"(<path d="M2.5 17.5 6.5 9.5h14l-4 8z"/><path d="M12 2.5v17" stroke-dasharray="3 2"/>)"},
    {"centerline", R"(<path d="M3.5 20.5 20.5 3.5" stroke-dasharray="5 2 1 2"/>)"},
    {"rectangle", R"(<rect x="4" y="6" width="16" height="12" rx=".5"/><circle cx="4" cy="6" r="1.2"/><circle cx="20" cy="18" r="1.2"/>)"},
    {"slot", R"(<rect x="3" y="8" width="18" height="8" rx="4"/><path d="M7 12h10" stroke-dasharray="2 1.5"/>)"},
    {"polygon", R"(<path d="M12 3.5 19.5 8v8L12 20.5 4.5 16V8z"/>)"},
    {"point", R"(<circle cx="12" cy="12" r="2.2"/><path d="M12 4v3M12 17v3M4 12h3M17 12h3"/>)"},
    {"trim", R"(<circle cx="6" cy="7" r="2.5"/><circle cx="6" cy="17" r="2.5"/><path d="M8.2 8.4 20 17M8.2 15.6 20 7"/>)"},
    {"extend", R"(<path d="M3 12h11"/><path d="M14 12h4" stroke-dasharray="1.5 1.5"/><path d="M20 5v14"/><path d="m11 9 3 3-3 3"/>)"},
    {"offset", R"(<path d="M4 18V9a4 4 0 0 1 4-4h12"/><path d="M8 20v-7a4 4 0 0 1 4-4h8" stroke-dasharray="2.2 1.6"/>)"},
    {"mirrorEntities", R"(<path d="M12 2.5v19" stroke-dasharray="5 2 1 2"/><circle cx="7" cy="12" r="3"/><circle cx="17" cy="12" r="3" opacity=".55"/>)"},
    {"sketchFillet", R"(<path d="M5 20v-8a7 7 0 0 1 7-7h7"/><circle cx="12" cy="12" r=".9"/>)"},
    {"relations", R"(<path d="M6 4v13h13"/><path d="M6 13h4v4" opacity=".55"/>)"},
    {"dimension", R"(<path d="M4 6v12M20 6v12M4 12h16"/><path d="m7 9.6-3 2.4 3 2.4M17 9.6l3 2.4-3 2.4"/>)"},
    {"check", R"(<path d="m4.5 12.5 5 5 10-11"/>)"},
    {"flex", R"(<path d="M4 18c3-8 5-12 8-12s5 4 8 12"/><path d="M4 21h16" opacity=".45"/>)"},
    {"lint", R"(<path d="M9 11l2 2 4-4"/><path d="M12 3 4.5 6v5c0 4.6 3.2 8.4 7.5 10 4.3-1.6 7.5-5.4 7.5-10V6z"/>)"},
    {"view", R"(<path d="M12 3 20 7.5v9L12 21l-8-4.5v-9z"/><path d="M12 12 20 7.5M12 12v9M12 12 4 7.5"/>)"},
    {"new", R"(<path d="M6 3h8l4 4v14H6z"/><path d="M14 3v4h4M12 11v6M9 14h6"/>)"},
    {"open", R"(<path d="M3 7a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z"/>)"},
    {"save", R"(<path d="M5 4h11l3 3v13H5z"/><path d="M8 4v5h7V4M8 20v-6h8v6"/>)"},
    {"import", R"(<path d="M12 3v11M7.5 9.5 12 14l4.5-4.5"/><path d="M4 15v4a1 1 0 0 0 1 1h14a1 1 0 0 0 1-1v-4"/>)"},
    {"undo", R"(<path d="M9 7 4 12l5 5"/><path d="M4 12h11a5 5 0 0 1 0 10h-2"/>)"},
    {"redo", R"(<path d="m15 7 5 5-5 5"/><path d="M20 12H9a5 5 0 0 0 0 10h2"/>)"},
    {"fit", R"(<path d="M4 9V4h5M20 9V4h-5M4 15v5h5M20 15v5h-5"/>)"},
    {"cube", R"(<path d="m12 3 8 4.5v9L12 21l-8-4.5v-9z"/><path d="m4 7.5 8 4.5 8-4.5M12 12v9"/>)"},
    {"xray", R"(<path d="M2.5 12s3.5-6.5 9.5-6.5 9.5 6.5 9.5 6.5-3.5 6.5-9.5 6.5S2.5 12 2.5 12z"/><circle cx="12" cy="12" r="3"/>)"},
    {"section", R"(<path d="m12 3 8 4.5v9L12 21l-8-4.5v-9z" stroke-dasharray="2 2.2"/><path d="M3 13.5 21 9.5"/>)"},
    {"edges", R"(<rect x="5" y="5" width="14" height="14" rx="1"/><circle cx="5" cy="5" r="1.2" fill="currentColor"/><circle cx="19" cy="19" r="1.2" fill="currentColor"/>)"},
    {"sun", R"(<circle cx="12" cy="12" r="4"/><path d="M12 2v2M12 20v2M4.9 4.9l1.4 1.4M17.7 17.7l1.4 1.4M2 12h2M20 12h2M4.9 19.1l1.4-1.4M17.7 6.3l1.4-1.4"/>)"},
    {"moon", R"(<path d="M20 14.5A8 8 0 1 1 9.5 4a6.5 6.5 0 0 0 10.5 10.5z"/>)"},
    {"select", R"(<path d="m5 3 14 7.5-6 1.5-2.5 6.5z"/>)"},
    {"pin", R"(<path d="M12 21s-6.5-6.2-6.5-11a6.5 6.5 0 0 1 13 0c0 4.8-6.5 11-6.5 11z"/><circle cx="12" cy="10" r="2.3"/>)"},
    {"pen", R"(<path d="M4 20c3-1 4-5 7-6s5 2 9-3"/><path d="M15.5 4.5 19.5 8.5"/>)"},
    {"arrow", R"(<path d="M5 19 19 5M10 5h9v9"/>)"},
    {"measure", R"(<path d="m3.5 15.5 12-12 5 5-12 12z"/><path d="m8 11 2 2M11 8l2 2M14 5l2 2"/>)"},
    {"erase", R"(<path d="m16 4 4.5 4.5L10 19H5.5L3 16.5z"/><path d="M9.5 9.5 15 15M13 20h8"/>)"},
    {"trash", R"(<path d="M4 7h16M9 7V4h6v3M6 7l1 13h10l1-13"/>)"},
    {"send", R"(<path d="M12 19V5M6 11l6-6 6 6"/>)"},
    {"stop", R"(<rect x="7" y="7" width="10" height="10" rx="1.5" fill="currentColor"/>)"},
    {"plus", R"(<path d="M12 5v14M5 12h14"/>)"},
    {"more", R"(<circle cx="6" cy="12" r="1.3" fill="currentColor"/><circle cx="12" cy="12" r="1.3" fill="currentColor"/><circle cx="18" cy="12" r="1.3" fill="currentColor"/>)"},
    {"close", R"(<path d="M6 6l12 12M18 6 6 18"/>)"},
    {"focus", R"(<circle cx="12" cy="12" r="3"/><path d="M12 2v4M12 18v4M2 12h4M18 12h4"/>)"},
    {"layers", R"(<path d="m12 3 9 5-9 5-9-5z"/><path d="m3 13 9 5 9-5"/>)"},
    {"sliders", R"(<path d="M4 7h10M18 7h2M4 17h4M12 17h8"/><circle cx="16" cy="7" r="2"/><circle cx="10" cy="17" r="2"/>)"},
    {"sparkle", R"(<path d="M12 3c.8 4.5 2.5 6.2 7 7-4.5.8-6.2 2.5-7 7-.8-4.5-2.5-6.2-7-7 4.5-.8 6.2-2.5 7-7z"/>)"},
    {"sheet", R"(<path d="M6 3h9l4 4v14H6z"/><path d="M9 16l3-5 3 3 2-2"/>)"},
    {"line", R"(<path d="M5 19 19 5"/><circle cx="5" cy="19" r="1.5"/><circle cx="19" cy="5" r="1.5"/>)"},
    {"rect", R"(<rect x="4.5" y="6.5" width="15" height="11" rx="0.5"/>)"},
    {"circle", R"(<circle cx="12" cy="12" r="7.5"/><path d="M12 11v2M11 12h2"/>)"},
    {"arc", R"(<path d="M5 18a8 8 0 0 1 13-11"/><circle cx="5" cy="18" r="1.4"/><circle cx="18" cy="7" r="1.4"/>)"},
    {"dim", R"(<path d="M4 8v8M20 8v8M4 12h16"/><path d="m7 10-3 2 3 2M17 10l3 2-3 2"/>)"},
    {"text", R"(<path d="M6 6h12M12 6v13M9 19h6"/>)"},
    {"image", R"(<rect x="3.5" y="5" width="17" height="14" rx="2"/><circle cx="9" cy="10" r="1.6"/><path d="m4 17 5-4.5 4 3.5 3-2.5 4 3.5"/>)"},
  };
  return m;
}

}  // namespace

bool dark() { return gDark; }
const Tokens& t() { return gTokens; }

QString css(const QString& tplIn) {
  QString s = tplIn;
  const Tokens& k = gTokens;
  const QList<QPair<QString, QColor>> map = {{"{bg}", k.bg}, {"{panel2}", k.panel2}, {"{panel}", k.panel}, {"{line}", k.line},
                                             {"{text}", k.text}, {"{muted}", k.muted}, {"{accentInk}", k.accentInk},
                                             {"{accent}", k.accent}, {"{stage}", k.stage}, {"{danger}", k.danger}, {"{ok}", k.ok}};
  for (const auto& [key, c] : map) s.replace(key, c.name());
  // Tints: {accent12} = accent at 12 % over the panel, {accent25}, {text8}.
  auto mix = [](QColor a, QColor b, double f) {
    return QColor::fromRgbF(a.redF() * f + b.redF() * (1 - f), a.greenF() * f + b.greenF() * (1 - f), a.blueF() * f + b.blueF() * (1 - f)).name();
  };
  s.replace("{accent12}", mix(k.accent, k.panel, 0.12));
  s.replace("{accent25}", mix(k.accent, k.panel, 0.25));
  s.replace("{accent90}", mix(k.accent, QColor(0, 0, 0), 0.9));
  s.replace("{text6}", mix(k.text, k.panel, 0.06));
  s.replace("{text10}", mix(k.text, k.panel, 0.10));
  return s;
}

QIcon icon(const QString& name, const QColor& colorIn) {
  QColor color = colorIn.isValid() ? colorIn : gTokens.text;
  QIcon out;
  for (int px : {16, 20, 24, 32, 40, 48}) {
    QString body = svgs().value(name);
    QString svg = QString(R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="%1" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">%2</svg>)")
                      .arg(color.name(), body.replace("currentColor", color.name()));
    QSvgRenderer r(svg.toUtf8());
    QPixmap pm(px, px);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    r.render(&p);
    p.end();
    out.addPixmap(pm, QIcon::Normal);
    QPixmap dim(px, px);
    dim.fill(Qt::transparent);
    QPainter d(&dim);
    d.setOpacity(0.35);
    d.drawPixmap(0, 0, pm);
    d.end();
    out.addPixmap(dim, QIcon::Disabled);
  }
  return out;
}

QPixmap badge(int n, const QColor& color, int px) {
  const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
  QPixmap pm(int(px * dpr), int(px * dpr));
  pm.setDevicePixelRatio(dpr);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(QPen(Qt::white, 1.6));
  p.setBrush(color);
  p.drawEllipse(QRectF(1, 1, px - 2, px - 2));
  QFont f("Segoe UI", -1, QFont::Bold);
  f.setPixelSize(int(px * (n >= 10 ? 0.46 : 0.55)));
  p.setFont(f);
  p.setPen(Qt::white);
  p.drawText(QRectF(0, 0, px, px), Qt::AlignCenter, QString::number(n));
  return pm;
}

QColor markColor(const QString& kind) {
  if (kind == "remove") return QColor("#e5484d");
  if (kind == "add") return QColor("#30a46c");
  if (kind == "change") return QColor("#3e7bfa");
  return QColor("#f5a524");  // note
}

void apply(bool isDark) {
  gDark = isDark;
  gTokens = isDark ? darkTokens() : light();
  const Tokens& k = gTokens;
  qApp->setStyle(QStyleFactory::create("Fusion"));
  QFont f("Segoe UI Variable Text");
  if (!QFontInfo(f).exactMatch()) f = QFont("Segoe UI");
  f.setPointSizeF(9.5);
  qApp->setFont(f);

  QPalette p;
  p.setColor(QPalette::Window, k.bg);
  p.setColor(QPalette::WindowText, k.text);
  p.setColor(QPalette::Base, k.panel);
  p.setColor(QPalette::AlternateBase, k.panel2);
  p.setColor(QPalette::Text, k.text);
  p.setColor(QPalette::Button, k.panel);
  p.setColor(QPalette::ButtonText, k.text);
  p.setColor(QPalette::ToolTipBase, k.panel);
  p.setColor(QPalette::ToolTipText, k.text);
  p.setColor(QPalette::PlaceholderText, k.muted);
  p.setColor(QPalette::Mid, k.line);
  p.setColor(QPalette::Highlight, k.accent);
  p.setColor(QPalette::HighlightedText, k.accentInk);
  p.setColor(QPalette::Link, k.accent);
  for (auto role : {QPalette::Text, QPalette::ButtonText, QPalette::WindowText}) p.setColor(QPalette::Disabled, role, k.muted);
  qApp->setPalette(p);

  qApp->setStyleSheet(css(R"(
    QMainWindow, QDialog { background: {bg}; }
    QToolTip { background: {panel}; color: {text}; border: 1px solid {line}; border-radius: 6px; padding: 4px 7px; }
    QMenu { background: {panel}; border: 1px solid {line}; border-radius: 10px; padding: 5px; }
    QMenu::item { padding: 6px 26px 6px 12px; border-radius: 6px; }
    QMenu::item:selected { background: {accent12}; color: {text}; }
    QMenu::item:disabled { color: {muted}; }
    QMenu::separator { height: 1px; background: {line}; margin: 4px 6px; }
    QMenu::indicator { width: 14px; left: 6px; }

    /* Top bar */
    #topBar { background: {panel}; border-bottom: 1px solid {line}; }
    #topBar QToolButton { border: 0; border-radius: 8px; padding: 5px; background: transparent; }
    #topBar QToolButton:hover { background: {text6}; }
    #topBar QToolButton:checked { background: {accent12}; }
    #topBar QToolButton:disabled { background: transparent; }
    #docTitle { font-weight: 600; font-size: 10.5pt; }
    #docSub { color: {muted}; }
    #segment { background: {panel2}; border: 1px solid {line}; border-radius: 9px; }
    #segment QToolButton { padding: 4px 9px; border-radius: 7px; color: {muted}; font-weight: 500; }
    #segment QToolButton:hover { color: {text}; background: transparent; }
    #segment QToolButton:checked { background: {panel}; color: {text}; }

    /* Side panels */
    #sidePanel { background: {panel}; border: 0; }
    #leftPanel { border-right: 1px solid {line}; }
    #rightPanel { border-left: 1px solid {line}; background: {panel}; }
    #panelTitle { font-weight: 600; font-size: 10pt; }
    #panelHint, .muted { color: {muted}; }
    QLabel#sectionLabel { color: {muted}; font-size: 8pt; font-weight: 600; letter-spacing: 0.5px; }

    QTreeView, QTreeWidget, QTableWidget, QListWidget { background: transparent; border: 0; outline: 0; }
    QTreeView::item { border-radius: 7px; padding: 0; }
    QTreeView::item:hover { background: {text6}; }
    QTreeView::item:selected { background: {accent12}; color: {text}; }
    QHeaderView::section { background: {panel2}; color: {muted}; border: 0; border-bottom: 1px solid {line}; padding: 5px 8px; font-weight: 600; }
    QTableWidget { gridline-color: {line}; }
    QTableWidget::item:selected { background: {accent12}; color: {text}; }

    /* Viewer area */
    #stage { background: {stage}; }
    #toolRail { background: {panel}; border: 1px solid {line}; border-radius: 12px; }
    #toolRail QToolButton { border: 0; border-radius: 9px; padding: 7px; background: transparent; }
    #toolRail QToolButton:hover { background: {text6}; }
    #toolRail QToolButton:checked { background: {accent}; }
    #swatch { border-radius: 9px; border: 2px solid transparent; }
    #toolRail QToolButton#swatch { padding: 5px; }
    #toolRail QToolButton#swatch:checked { background: {text10}; }
    #hintBar { color: {muted}; }

    /* Inputs and buttons */
    QLineEdit, QPlainTextEdit, QTextEdit, QSpinBox, QDoubleSpinBox {
      background: {panel}; border: 1px solid {line}; border-radius: 8px; padding: 5px 8px; selection-background-color: {accent25}; selection-color: {text};
    }
    QLineEdit:focus, QPlainTextEdit:focus, QTextEdit:focus { border-color: {accent}; }
    QComboBox { background: {panel}; border: 1px solid {line}; border-radius: 8px; padding: 5px 9px; }
    QComboBox:hover { border-color: {muted}; }
    QComboBox::drop-down { border: 0; width: 18px; }
    QComboBox QAbstractItemView { background: {panel}; border: 1px solid {line}; border-radius: 8px; selection-background-color: {accent12}; selection-color: {text}; padding: 4px; outline: 0; }
    QPushButton { background: {panel}; border: 1px solid {line}; border-radius: 8px; padding: 6px 12px; }
    QPushButton:hover { border-color: {muted}; }
    QPushButton:pressed { background: {text6}; }
    QPushButton:disabled { color: {muted}; }
    QPushButton[primary="true"] { background: {accent}; color: {accentInk}; border: 1px solid {accent}; font-weight: 600; }
    QPushButton[primary="true"]:hover { background: {accent90}; border-color: {accent90}; }
    QPushButton[primary="true"]:disabled { background: {accent25}; border-color: {accent25}; }
    QPushButton[ghost="true"] { background: transparent; border: 0; color: {muted}; padding: 4px 8px; }
    QPushButton[ghost="true"]:hover { color: {text}; background: {text6}; }
    QToolButton { border: 0; border-radius: 7px; padding: 4px; background: transparent; }
    QToolButton:hover { background: {text6}; }

    /* Chat */
    #composer { background: {panel}; border: 1px solid {line}; border-radius: 14px; }
    #composer[focused="true"] { border-color: {accent}; }
    #composer QPlainTextEdit { border: 0; background: transparent; padding: 2px 2px; }
    #sendBtn { background: {accent}; border-radius: 15px; padding: 0; min-width: 30px; min-height: 30px; max-width: 30px; max-height: 30px; }
    #sendBtn:hover { background: {accent90}; }
    #sendBtn:disabled { background: {accent25}; }
    #stopBtn { background: {text}; border-radius: 15px; min-width: 30px; min-height: 30px; max-width: 30px; max-height: 30px; }
    #markRow { background: {panel2}; border: 1px solid {line}; border-radius: 10px; }
    #markRow QLineEdit { border: 0; background: transparent; padding: 2px 0; }
    #bubbleMine { background: {accent12}; border-radius: 14px; }
    #bubbleClaude { background: {panel2}; border: 1px solid {line}; border-radius: 14px; }
    #card { background: {panel}; border: 1px solid {line}; border-radius: 12px; }
    #loginCard { background: {accent12}; border: 1px solid {accent25}; border-radius: 12px; }
    #emptyState { color: {muted}; }

    QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
    QScrollBar::handle:vertical { background: {text10}; border-radius: 3px; min-height: 30px; }
    QScrollBar::handle:vertical:hover { background: {muted}; }
    QScrollBar::add-line, QScrollBar::sub-line { height: 0; width: 0; }
    QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
    QScrollBar:horizontal { background: transparent; height: 10px; margin: 2px; }
    QScrollBar::handle:horizontal { background: {text10}; border-radius: 3px; min-width: 30px; }
    QSplitter::handle { background: transparent; }
    QStatusBar { background: {panel}; border-top: 1px solid {line}; color: {muted}; }
    QStatusBar::item { border: 0; }
    QDockWidget { titlebar-close-icon: none; }
    QDockWidget::title { background: {panel}; padding: 6px 10px; border-bottom: 1px solid {line}; font-weight: 600; }
    QTabBar::tab { background: transparent; padding: 6px 12px; border: 0; color: {muted}; }
    QTabBar::tab:selected { color: {text}; border-bottom: 2px solid {accent}; }
    QCheckBox::indicator { width: 15px; height: 15px; }
    QListWidget::indicator { width: 13px; height: 13px; border: 1px solid {muted}; border-radius: 3px; background: {panel}; }
    QListWidget::indicator:checked { background: {accent}; border-color: {accent}; }
  )"));
}

}  // namespace theme
