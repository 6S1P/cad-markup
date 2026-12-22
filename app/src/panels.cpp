#include "panels.h"

#include <QApplication>
#include <QMouseEvent>

#include <algorithm>
#include <set>

#include "model.h"

#include <QContextMenuEvent>
#include <QRegularExpression>
#include <QDropEvent>
#include <QHeaderView>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QCursor>
#include <functional>
#include <cmath>
#include <QToolButton>
#include <QStyledItemDelegate>
#include <QMap>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "sheet.h"
#include "theme.h"
#include "sketchanalysis.h"
#include <QDialogButtonBox>

using cad::json;

QIcon statusIcon(const QString& status, bool badge) {
  QPixmap pm(32, 32);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing);
  QColor c = status == "error" ? QColor("#d9534f") : status == "warning" ? QColor("#e0a800")
           : status == "skipped" ? QColor("#9a9993") : QColor("#4caf7a");
  p.setBrush(c);
  p.setPen(Qt::NoPen);
  p.drawEllipse(QRectF(8, 8, 14, 14));
  if (badge) {  // changed by the AI
    p.setBrush(QColor("#d9774b"));
    p.drawEllipse(QRectF(20, 2, 10, 10));
  }
  return QIcon(pm);
}

cad::json parseTyped(const QString& text) {
  QString t = text.trimmed();
  if (t.isEmpty()) return nullptr;
  try {
    json v = json::parse(t.toStdString());
    if (!v.is_string()) return v;
  } catch (...) {
  }
  return t.toStdString();
}

QString showValue(const json& v) {
  if (v.is_string()) return QString::fromStdString(v.get<std::string>());
  if (v.is_number_float()) {
    double d = v.get<double>();
    return QString::number(d, 'g', 10);
  }
  return QString::fromStdString(v.dump());
}

bool evaluatedNumber(const json& value, const BuildPtr& build, double& result) {
  if (!value.is_number() && !value.is_string()) return false;
  try {
    result = cad::evalValue(value, build ? build->params : cad::Params{}, "value");
    return std::isfinite(result);
  } catch (...) {
    return false;
  }
}

QString editableValue(const json& value, const BuildPtr& build, bool numeric, bool expressions) {
  double result = 0;
  if (numeric && !expressions && evaluatedNumber(value, build, result)) return QString::number(result, 'g', 12);
  return showValue(value);
}

// ── Feature tree ──────────────────────────────────────────────────────────────────

namespace {
enum Role {
  IdRole = Qt::UserRole, NumRole, StatusRole, TypeRole, AiRole, KindRole,
  DepthRole,      // indentation level (inside a part / folder)
  HeaderKeyRole,  // part and folder rows: the key they collapse under ("part:<id>", "folder:<part>/<path>")
  AncestorsRole,  // every row: the header keys above it (hidden when one of them is collapsed)
  FolderRole,     // folder rows: the folder path; PartRole: the part it belongs to
  PartRole,
  CollapsedRole,  // part and folder rows: collapsed
  HoverPartRole,  // part rows: the mouse is over this part in the 3D view
  MembersRole,    // copies group rows: the part ids in the group
  SourceRole,     // rows of an imported part's own tree: the .cad.json they come from
  FeatureIconRole, ParameterRole, OwnerRole,
  BaseTypeRole    // part rows: their own label ("defined", "assembly · 3"), shown when not hidden
};
constexpr int kIndent = 16;

// One row: [ 3 ]  Upright wall   extrude        ●
class RowDelegate : public QStyledItemDelegate {
  mutable QHash<QString,QIcon> icons_;
public:
  using QStyledItemDelegate::QStyledItemDelegate;
  QSize sizeHint(const QStyleOptionViewItem& o, const QModelIndex& i) const override {
    return QSize(QStyledItemDelegate::sizeHint(o, i).width(), i.data(KindRole).toString() == "rollback" ? 26 : 34);
  }
  void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
    const theme::Tokens& t = theme::t();
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    QRectF r = QRectF(opt.rect).adjusted(6, 1, -6, -1);
    const QString kind = idx.data(KindRole).toString();
    if (kind == "rollback") {
      const bool atEnd = idx.data(TypeRole).toString() == "end";  // nothing rolled back: a quiet bar
      const QColor color = atEnd ? t.muted : t.accent;
      p->setPen(QPen(color, atEnd ? 1.0 : 1.5, atEnd ? Qt::SolidLine : Qt::DashLine));
      p->drawLine(QPointF(r.left() + 4, r.center().y()), QPointF(r.right() - 4, r.center().y()));
      QFont f = opt.font;
      f.setPointSizeF(f.pointSizeF() - 1);
      p->setFont(f);
      QString label = atEnd ? "  rollback bar  " : "  rolled back here  ";
      QRectF lr(r.center().x() - QFontMetricsF(f).horizontalAdvance(label) / 2, r.top(), QFontMetricsF(f).horizontalAdvance(label), r.height());
      p->fillRect(lr, t.panel);
      p->setPen(color);
      p->drawText(lr, Qt::AlignCenter, label);
      p->restore();
      return;
    }
    const bool selected = opt.state & QStyle::State_Selected;
    const bool hover = opt.state & QStyle::State_MouseOver;
    if (idx.data(HoverPartRole).toBool()) {  // hovered in the 3D view: accent tint and a bar
      p->setPen(Qt::NoPen);
      p->setBrush(t.accent);
      p->setOpacity(0.18);
      p->drawRoundedRect(r, 8, 8);
      p->setOpacity(1);
      p->drawRoundedRect(QRectF(r.left(), r.top() + 6, 3, r.height() - 12), 1.5, 1.5);
    }
    if (selected || hover) {
      p->setPen(Qt::NoPen);
      p->setBrush(selected ? theme::t().accent : t.text);
      p->setOpacity(selected ? 0.14 : 0.05);
      p->drawRoundedRect(r, 8, 8);
      p->setOpacity(1);
    }
    // Inside a part / folder: indented. Part and folder rows get a chevron (click to collapse).
    const auto* tree = qobject_cast<const FeatureTree*>(parent());
    r.setLeft(r.left() + kIndent * std::max(0, idx.data(DepthRole).toInt() - (tree ? tree->depthOffset() : 0)));
    if (kind == "part" || kind == "folder" || kind == "datumHeader" || kind == "group" || kind == "mates" || !idx.data(HeaderKeyRole).toString().isEmpty()) {
      const bool collapsed = idx.data(CollapsedRole).toBool();
      QPointF c(r.left() + 11, r.center().y());
      QPainterPath chev;
      if (collapsed) { chev.moveTo(c + QPointF(-2, -4)); chev.lineTo(c + QPointF(2, 0)); chev.lineTo(c + QPointF(-2, 4)); }
      else { chev.moveTo(c + QPointF(-4, -2)); chev.lineTo(c + QPointF(0, 2)); chev.lineTo(c + QPointF(4, -2)); }
      p->setPen(QPen(t.muted, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      p->setBrush(Qt::NoBrush);
      p->drawPath(chev);
      r.setLeft(r.left() + 16);
    }
    if (kind == "designHeader" || kind == "folder" || kind == "datumHeader" || kind == "group" || kind == "mates") {  // group icon, name, and optional feature count
      QRectF ic(r.left() + 6, r.center().y() - 7, 18, 14);
      p->setPen(QPen(t.muted, 1.2));
      p->setBrush(t.panel2);
      if (kind == "group") {  // copies of one part: two stacked cards
        p->drawRoundedRect(QRectF(ic.left() + 4, ic.top(), 13, 10), 2, 2);
        p->drawRoundedRect(QRectF(ic.left(), ic.top() + 4, 13, 10), 2, 2);
      } else {
        QPainterPath folder;
        folder.moveTo(ic.left(), ic.top() + 2);
        folder.lineTo(ic.left() + 6, ic.top() + 2);
        folder.lineTo(ic.left() + 8, ic.top() + 4);
        folder.lineTo(ic.right(), ic.top() + 4);
        folder.lineTo(ic.right(), ic.bottom());
        folder.lineTo(ic.left(), ic.bottom());
        folder.closeSubpath();
        p->drawPath(folder);
      }
      QFont tf = opt.font;
      tf.setPointSizeF(tf.pointSizeF() - 1);
      QString count = idx.data(TypeRole).toString();
      double cw = QFontMetricsF(tf).horizontalAdvance(count);
      p->setFont(tf);
      p->setPen(t.muted);
      p->drawText(QRectF(r.right() - 8 - cw, r.top(), cw, r.height()), Qt::AlignVCenter | Qt::AlignRight, count);
      QFont f = opt.font;
      f.setWeight(QFont::DemiBold);
      p->setFont(f);
      p->setPen(t.text);
      QRectF nr(ic.right() + 8, r.top(), r.right() - 16 - cw - ic.right() - 8, r.height());
      p->drawText(nr, Qt::AlignVCenter | Qt::AlignLeft, QFontMetricsF(f).elidedText(idx.data(Qt::DisplayRole).toString(), Qt::ElideRight, nr.width()));
      p->restore();
      return;
    }
    const QString status = idx.data(StatusRole).toString();
    const bool dim = status == "skipped" || idx.data(Qt::ForegroundRole).isValid();
    // Number pill.
    QString num = kind == "mesh" ? "M" + idx.data(NumRole).toString()
                  : kind == "sheet" ? "S" + idx.data(NumRole).toString()
                  : kind == "part" ? "P" + idx.data(NumRole).toString() : idx.data(NumRole).toString();
    QFont nf = opt.font;
    nf.setPointSizeF(nf.pointSizeF() - 1);
    nf.setWeight(QFont::DemiBold);
    QRectF pill(r.left() + 6, r.center().y() - 10, std::max(22.0, QFontMetricsF(nf).horizontalAdvance(num) + 12), 20);
    p->setPen(Qt::NoPen);
    p->setBrush(selected ? t.accent : t.panel2);
    p->drawRoundedRect(pill, 10, 10);
    if (!selected) { p->setPen(QPen(t.line, 1)); p->setBrush(Qt::NoBrush); p->drawRoundedRect(pill.adjusted(0.5, 0.5, -0.5, -0.5), 10, 10); }
    p->setFont(nf);
    p->setPen(selected ? t.accentInk : t.muted);
    p->drawText(pill, Qt::AlignCenter, num);
    const auto icon=idx.data(FeatureIconRole).toString();
    if (!icon.isEmpty()) {
      const auto color=dim?t.muted:t.text;
      const auto key=icon+color.name();
      if (!icons_.contains(key)) icons_[key]=theme::icon(icon,color);
      icons_[key].paint(p,QRect(int(pill.right()+6),int(r.center().y()-8),16,16));
      pill.setRight(pill.right()+18);
    }
    // Status dot (only when something needs attention) and the AI badge.
    double right = r.right() - 8;
    auto dot = [&](const QColor& c) {
      p->setPen(Qt::NoPen);
      p->setBrush(c);
      p->drawEllipse(QPointF(right - 4, r.center().y()), 4, 4);
      right -= 14;
    };
    if (status == "error") dot(t.danger);
    else if (status == "warning") dot(QColor("#e0a800"));
    if (idx.data(AiRole).toBool()) {
      QIcon ai = theme::icon("sparkle", t.accent);
      ai.paint(p, QRect(int(right - 14), int(r.center().y() - 7), 14, 14));
      right -= 18;
    }
    // Type, right aligned and muted.
    QFont tf = opt.font;
    tf.setPointSizeF(tf.pointSizeF() - 1);
    QString type = idx.data(TypeRole).toString();
    if (kind=="feature" && !icon.isEmpty() && type!="failed" && type!="suppressed" && type!="rolled back" && type!="external" && !type.contains("free") && !type.contains("shared") && type!="conflict" && type!="defined") type.clear();
    double tw = QFontMetricsF(tf).horizontalAdvance(type);
    p->setFont(tf);
    p->setPen(t.muted);
    p->drawText(QRectF(right - tw, r.top(), tw, r.height()), Qt::AlignVCenter | Qt::AlignRight, type);
    right -= tw + 10;
    // Name.
    QFont f = opt.font;
    if (idx.data(AiRole).toBool()) f.setWeight(QFont::DemiBold);
    p->setFont(f);
    p->setPen(dim ? t.muted : t.text);
    QRectF nr(pill.right() + 10, r.top(), right - pill.right() - 10, r.height());
    p->drawText(nr, Qt::AlignVCenter | Qt::AlignLeft, QFontMetricsF(f).elidedText(idx.data(Qt::DisplayRole).toString(), Qt::ElideRight, nr.width()));
    p->restore();
  }
};

QString typeLabel(const QString& type) {
  static const QMap<QString, QString> m = {{"sketch", "sketch"}, {"extrude", "extrude"}, {"revolve", "revolve"}, {"fillet", "fillet"},
                                            {"chamfer", "chamfer"}, {"shell", "shell"}, {"hole", "hole"}, {"import", "imported"},
                                            {"linear_pattern", "pattern"}, {"circular_pattern", "pattern"}, {"mirror", "mirror"},
                                            {"sweep", "sweep"}, {"loft", "loft"}, {"draft", "draft"}, {"rib", "rib"}, {"wrap", "wrap"},
                                            {"thicken", "thicken"}, {"cavity", "cavity"}, {"base_flange", "base flange"}, {"edge_flange", "edge flange"},
                                            {"structural_member", "structural member"}, {"flat_pattern", "flat pattern"}, {"knit", "knit"}, {"trim", "trim"}, {"sketch3d", "3D sketch"}};
  return m.value(type, type);
}
}  // namespace

FeatureTree::FeatureTree(QWidget* parent) : QTreeWidget(parent) {
  setHeaderHidden(true);
  setRootIsDecorated(false);
  setItemDelegate(new RowDelegate(this));
  setMouseTracking(true);
  setIndentation(0);
  setUniformRowHeights(false);
  setFocusPolicy(Qt::NoFocus);
  setSelectionMode(QAbstractItemView::ExtendedSelection);
  setDragDropMode(QAbstractItemView::InternalMove);
  setDefaultDropAction(Qt::MoveAction);
  setEditTriggers(QAbstractItemView::EditKeyPressed);
  setIconSize(QSize(16, 16));
  connect(this, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* it) {
    if (!it) return;
    const QString kind = it->data(0, KindRole).toString();
    if (kind == "sheet") emit openSheet(it->data(0, IdRole).toString());
    if (kind == "designHeader") { toggleCollapsed("design"); return; }
    if (kind == "datumHeader") toggleCollapsed(it->data(0, HeaderKeyRole).toString());
    const bool onChevron = chevronHit(it);
    if (kind == "mates") { toggleCollapsed(it->data(0, HeaderKeyRole).toString()); return; }
    if (kind == "mate") { emit partAction(it->data(0, PartRole).toString(), "select"); return; }
    if (kind == "group") {  // chevron: open / close; the rest: every copy selected
      if (onChevron) toggleCollapsed(it->data(0, HeaderKeyRole).toString());
      else {
        selectedParts_ = it->data(0, MembersRole).toStringList();
        emit partsSelected(selectedParts_);
        refreshing_ = true;
        for (int i = 0; i < topLevelItemCount(); ++i) {
          auto* row = topLevelItem(i);
          if (row->data(0, KindRole).toString() == "part") row->setSelected(selectedParts_.contains(row->data(0, IdRole).toString()));
        }
        refreshing_ = false;
      }
      return;
    }
    if ((kind == "feature" || kind == "srcfeature") && !it->data(0, HeaderKeyRole).toString().isEmpty() && onChevron) {
      toggleCollapsed(it->data(0, HeaderKeyRole).toString());  // an imported part's own tree
      return;
    }
    // A row of an imported part's own tree: its faces are the import's, so the part lights up.
    auto importedPart = [](QTreeWidgetItem* row) {
      for (const QString& k : row->data(0, AncestorsRole).toStringList())
        if (k.startsWith("import:")) return k.mid(7).section('/', 0, 0);
      return QString();
    };
    if (kind == "srcfeature" && !importedPart(it).isEmpty()) {
      emit partsSelected({importedPart(it)});
      return;
    }
    if (kind == "folder") {
      if (chevronHit(it)) {
        toggleCollapsed(it->data(0, HeaderKeyRole).toString());
      } else if (!it->data(0, SourceRole).toString().isEmpty()) {
        if (importedPart(it).isEmpty()) toggleCollapsed(it->data(0, HeaderKeyRole).toString());
        else emit partsSelected({importedPart(it)});
      } else {
        const QString part = it->data(0, PartRole).toString(), path = it->data(0, FolderRole).toString();
        const json parts = lastDoc_.value("parts", json::array());
        QStringList ids;
        for (const auto& f : lastDoc_.value("features", json::array())) {
          std::string fpart = f.value("part", std::string());
          if (fpart.empty() && !parts.empty()) fpart = parts[0].value("id", "");
          const QString folder = QString::fromStdString(f.value("folder", std::string()));
          if (QString::fromStdString(fpart) == part && (folder == path || folder.startsWith(path + "/")))
            ids << QString::fromStdString(f.value("id", ""));
        }
        selectIds(ids);
        emit selectionIds(ids);
      }
      return;
    }
    if (kind == "part") {
      // The chevron opens / closes the part; the rest of the row highlights it.
      if (chevronHit(it)) toggleCollapsed(it->data(0, HeaderKeyRole).toString());
      else clickPart(it->data(0, IdRole).toString(), QApplication::keyboardModifiers());
    }
  });
  connect(this, &QTreeWidget::itemSelectionChanged, this, [this]() {
    if (!refreshing_) emit selectionIds(selectedIds());
  });
  connect(this, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* it, int) {
    if (!it) return;
    const QString kind = it->data(0, KindRole).toString();
    if (kind == "parameter") { emit parameterRequested(it->data(0, ParameterRole).toString()); return; }
    if (kind == "feature") emit dimensionsRequested(it->data(0, IdRole).toString());
    if (kind == "part" || kind == "group") enterScope(it->data(0, HeaderKeyRole).toString());
    if (kind == "srcfeature") emit openPartFile(it->data(0, SourceRole).toString());
  });
  // itemChanged also fires for visibility badges and foreground brushes.
  // Only a text change on an editable row can be a rename.
  connect(model(), &QAbstractItemModel::dataChanged, this,
          [this](const QModelIndex& first, const QModelIndex& last, const QList<int>& roles) {
    if (refreshing_ || first != last || first.column() != 0 ||
        (!roles.contains(Qt::DisplayRole) && !roles.contains(Qt::EditRole))) return;
    auto* it = itemFromIndex(first);
    if (!it || !(it->flags() & Qt::ItemIsEditable)) return;
    QString id = it->data(0, IdRole).toString();
    if (id.isEmpty()) return;
    QString name = it->text(0).trimmed();
    if (name.startsWith("↳ ")) name = name.mid(2).trimmed();
    name.remove(QRegularExpression(" · rev [A-Z]+\\*?$"));
    if (name.isEmpty()) return;
    // Only a real rename: other row data changing must not become an edit.
    const QString kind = it->data(0, KindRole).toString();
    const json list = kind == "part" ? lastDoc_.value("parts", json::array()) : kind == "feature" ? lastDoc_.value("features", json::array()) : json::array();
    for (const auto& x : list)
      if (QString::fromStdString(x.value("id", "")) == id && QString::fromStdString(x.value("name", x.value("id", ""))) == name) return;
    if (kind == "sheet") { emit renameSheet(id, name); return; }
    if (kind == "part") { emit partAction(id, "rename:" + name); return; }
    if (kind != "feature") return;
    emit editOps({{{"op", "set"}, {"id", id.toStdString()}, {"path", "name"}, {"value", name.toStdString()}}}, "Rename");
  });
}

// A reference import of another .cad.json: its part's own feature tree, in place under the
// import row (read only here: it is edited in its own file). Nested references open too.
void FeatureTree::addSourceTree(QTreeWidgetItem* importRow, const json& f, const QString& dir, QStringList ancestors, int depth,
                                const QString& key, int nesting) {
  const QString file = QString::fromStdString(f.value("file", std::string()));
  if (!file.endsWith(".cad.json", Qt::CaseInsensitive) || nesting > 6) return;
  const QString path = QDir::isAbsolutePath(file) || dir.isEmpty() ? file : QDir(dir).filePath(file);
  QFile in(path);
  if (!in.open(QIODevice::ReadOnly)) return;
  json src;
  try { src = json::parse(in.readAll().toStdString()); } catch (...) { return; }
  if (!src.contains("features") || !src["features"].is_array()) return;
  // A source with parts: only the features of the part taken ("source_part"; else its first).
  std::string part = f.value("source_part", std::string());
  const bool srcParts = src.contains("parts") && src["parts"].is_array() && !src["parts"].empty();
  if (srcParts && part.empty()) part = src["parts"][0].value("id", "");
  importRow->setData(0, HeaderKeyRole, key);
  importRow->setData(0, SourceRole, path);
  if (!seenKeys_.contains(key)) { seenKeys_.insert(key); collapsed_.insert(key); }
  importRow->setData(0, CollapsedRole, collapsed_.contains(key));
  importRow->setToolTip(0, importRow->toolTip(0) + "\nOpens to show " + QFileInfo(path).fileName() + "'s own feature tree (edit it in its file)");
  ancestors << key;
  const int base = depth + 1;
  QStringList curFolder, folderKeys;
  QStringList anc = ancestors;
  int number = 0;
  for (const auto& sf : src["features"]) {
    ++number;
    if (srcParts) {
      std::string fp = sf.value("part", std::string());
      if (fp.empty()) fp = src["parts"][0].value("id", "");
      if (fp != part) continue;
    }
    QStringList segs = QString::fromStdString(sf.value("folder", std::string())).split('/', Qt::SkipEmptyParts);
    for (QString& seg : segs) seg = seg.trimmed();
    int same = 0;
    while (same < segs.size() && same < curFolder.size() && segs[same] == curFolder[same]) ++same;
    folderKeys = folderKeys.mid(0, same);
    anc = ancestors + folderKeys;
    for (int k = same; k < segs.size(); ++k) {
      const QString fkey = key + "/folder:" + segs.mid(0, k + 1).join('/');
      folderKeys << fkey;
      auto* fr = new QTreeWidgetItem(this);
      fr->setText(0, segs[k]);
      fr->setData(0, KindRole, "folder");
      fr->setData(0, DepthRole, base + k);
      fr->setData(0, HeaderKeyRole, fkey);
      fr->setData(0, AncestorsRole, anc);
      fr->setData(0, SourceRole, path);
      fr->setData(0, CollapsedRole, collapsed_.contains(fkey));
      fr->setToolTip(0, "Folder in " + QFileInfo(path).fileName());
      fr->setFlags(Qt::ItemIsEnabled);
      anc << fkey;
    }
    curFolder = segs;
    auto* row = new QTreeWidgetItem(this);
    const QString sid = QString::fromStdString(sf.value("id", ""));
    const QString stype = QString::fromStdString(sf.value("type", ""));
    row->setText(0, QString::fromStdString(sf.value("name", sf.value("id", ""))));
    row->setData(0, KindRole, "srcfeature");
    row->setData(0, NumRole, number);
    row->setData(0, TypeRole, typeLabel(stype));
    row->setData(0, DepthRole, base + int(segs.size()));
    row->setData(0, AncestorsRole, anc);
    row->setData(0, SourceRole, path);
    row->setData(0, StatusRole, sf.value("suppressed", false) ? "skipped" : "ok");
    row->setToolTip(0, QString("#%1 · %2 · %3 in %4 (read only here: open the part to edit it)").arg(number).arg(stype, sid, QFileInfo(path).fileName()));
    row->setFlags(Qt::ItemIsEnabled);
    if (stype == "import") addSourceTree(row, sf, QFileInfo(path).absolutePath(), anc, base + int(segs.size()), key + "/" + sid, nesting + 1);
  }
}

bool FeatureTree::chevronHit(const QTreeWidgetItem* it) const {
  const int depth = std::max(0, it->data(0, DepthRole).toInt() - scopeDepth_);
  return viewport()->mapFromGlobal(QCursor::pos()).x() < 6 + kIndent * depth + 24;
}

void FeatureTree::enterScope(const QString& key) {
  const QTreeWidgetItem* row = nullptr;
  for (int i = 0; i < topLevelItemCount() && !key.isEmpty(); ++i)
    if (topLevelItem(i)->data(0, HeaderKeyRole).toString() == key) row = topLevelItem(i);
  QStringList names, keys;
  if (row) {
    scope_ = key;
    scopeDepth_ = row->data(0, DepthRole).toInt();
    collapsed_.remove(key);  // entering opens it
    for (const QString& a : row->data(0, AncestorsRole).toStringList())
      for (int i = 0; i < topLevelItemCount(); ++i)
        if (topLevelItem(i)->data(0, HeaderKeyRole).toString() == a) { names << topLevelItem(i)->text(0); keys << a; }
    names << row->text(0);
    keys << key;
  } else {
    scope_.clear();
    scopeDepth_ = 0;
  }
  applyCollapse();
  scrollToTop();
  viewport()->update();
  emit scopeChanged(names, keys);
}

QStringList FeatureTree::scopeParts() const {
  QStringList out;
  if (scope_.isEmpty()) return out;
  for (int i = 0; i < topLevelItemCount(); ++i) {
    const QTreeWidgetItem* it = topLevelItem(i);
    if (it->data(0, KindRole).toString() == "part" &&
        (it->data(0, HeaderKeyRole).toString() == scope_ || it->data(0, AncestorsRole).toStringList().contains(scope_)))
      out << it->data(0, IdRole).toString();
  }
  return out;
}

void FeatureTree::revealPart(const QString& id) {
  for (int i = 0; i < topLevelItemCount(); ++i) {
    QTreeWidgetItem* it = topLevelItem(i);
    if (it->data(0, KindRole).toString() != "part" || it->data(0, IdRole).toString() != id) continue;
    const QStringList ancestors = it->data(0, AncestorsRole).toStringList();
    if (!scope_.isEmpty() && !ancestors.contains(scope_) && it->data(0, HeaderKeyRole).toString() != scope_) enterScope({});
    for (const QString& a : ancestors) collapsed_.remove(a);
    applyCollapse();
    refreshing_ = true;
    it->setSelected(true);
    refreshing_ = false;
    scrollToItem(it);
    viewport()->update();
    return;
  }
}

bool FeatureTree::enterRow(const QString& name) {
  for (int i = 0; i < topLevelItemCount(); ++i)
    if (topLevelItem(i)->text(0) == name && !topLevelItem(i)->data(0, HeaderKeyRole).toString().isEmpty()) {
      enterScope(topLevelItem(i)->data(0, HeaderKeyRole).toString());
      return true;
    }
  return false;
}

// Mates of the parts at one assembly level (the top, or the parts in one sub-assembly), in a
// folder at that level: what holds them together, without opening every part.
void FeatureTree::addMatesFolder(const json& doc, const std::vector<int>& kids, const QString& parentId, int depth, const QStringList& ancestors) {
  const json& parts = doc["parts"];
  auto nameOf = [&](const std::string& id) {
    for (const auto& q : parts)
      if (q.value("id", "") == id) return QString::fromStdString(q.value("name", id));
    return QString::fromStdString(id);
  };
  int count = 0;
  for (int k : kids) count += int(parts[size_t(k)].value("mates", json::array()).size());
  if (count == 0) return;
  const QString key = "mates:" + parentId;
  if (!seenKeys_.contains(key)) { seenKeys_.insert(key); collapsed_.insert(key); }
  auto* fr = new QTreeWidgetItem(this);
  fr->setText(0, "Mates");
  fr->setData(0, KindRole, "mates");
  fr->setData(0, DepthRole, depth);
  fr->setData(0, HeaderKeyRole, key);
  fr->setData(0, AncestorsRole, ancestors);
  fr->setData(0, CollapsedRole, collapsed_.contains(key));
  fr->setData(0, TypeRole, QString::number(count));
  fr->setToolTip(0, "The mates between the parts at this level");
  fr->setFlags(Qt::ItemIsEnabled);
  const QStringList inside = ancestors + QStringList{key};
  for (int k : kids) {
    const json& p = parts[size_t(k)];
    const std::string pid = p.value("id", "");
    int index = 0;
    for (const auto& m : p.value("mates", json::array())) {
      ++index;
      const std::string type = m.value("type", "");
      std::string to;
      if (m.contains("to") && m["to"].is_object()) to = m["to"].value("part", "");
      auto* row = new QTreeWidgetItem(this);
      row->setText(0, nameOf(pid) + (to.empty() ? QString() : "  ↔  " + nameOf(to)));
      row->setData(0, KindRole, "mate");
      row->setData(0, NumRole, index);
      row->setData(0, TypeRole, QString::fromStdString(type).replace('_', ' '));
      row->setData(0, DepthRole, depth + 1);
      row->setData(0, AncestorsRole, inside);
      row->setData(0, PartRole, QString::fromStdString(pid));
      QString tip = QString("%1 mate %2 of %3").arg(QString::fromStdString(type)).arg(index).arg(nameOf(pid));
      if (m.value("suppressed", false)) {  // kept, not solved: greyed, like a suppressed feature
        row->setData(0, TypeRole, "suppressed · " + QString::fromStdString(type).replace('_', ' '));
        row->setForeground(0, palette().brush(QPalette::Disabled, QPalette::Text));
        tip += "\nsuppressed: kept in the file, not solved (right-click to unsuppress)";
      }
      if (lastBuild_)
        for (const auto& st : lastBuild_->mates)
          if (st.part == pid && st.index == index && !st.ok) {
            row->setData(0, StatusRole, "error");
            tip += "\ndoes not hold: " + QString::fromStdString(st.message);
          }
      row->setToolTip(0, tip + "\nClick to select the part");
      row->setFlags(Qt::ItemIsEnabled);
    }
  }
}

bool FeatureTree::toggleRow(const QString& name) {
  for (bool exact : {true, false})  // the row named exactly that, else the first that starts with it
    for (int i = 0; i < topLevelItemCount(); ++i) {
      const QTreeWidgetItem* it = topLevelItem(i);
      if (it->isHidden() || it->data(0, HeaderKeyRole).toString().isEmpty()) continue;
      if (exact ? it->text(0) != name : !it->text(0).startsWith(name)) continue;
      toggleCollapsed(it->data(0, HeaderKeyRole).toString());
      return true;
    }
  return false;
}

json FeatureTree::visibleRows() const {
  json rows = json::array();
  for (int i = 0; i < topLevelItemCount(); ++i) {
    const QTreeWidgetItem* it = topLevelItem(i);
    if (it->isHidden()) continue;
    rows.push_back({{"kind", it->data(0, KindRole).toString().toStdString()}, {"name", it->text(0).toStdString()},
                    {"depth", it->data(0, DepthRole).toInt()}, {"type", it->data(0, TypeRole).toString().toStdString()},
                    {"opens", !it->data(0, HeaderKeyRole).toString().isEmpty()}, {"open", !it->data(0, CollapsedRole).toBool()}});
  }
  return rows;
}

void FeatureTree::refresh(const json& doc, BuildPtr build, const QSet<QString>& aiChanged) {
  refreshing_ = true;
  lastBuild_ = build;
  QStringList keep = selectedIds();
  clear();
  std::string rollback = doc.value("rollback", "");
  const json& features = doc["features"];
  int rollbackAt = -1;
  for (size_t i = 0; i < features.size(); ++i)
    if (!rollback.empty() && features[i].value("id", "") == rollback) rollbackAt = int(i);
  // Assemblies: a header row per part, then its features. Numbers stay the document order
  // (what Claude's summary uses), so they can skip inside a part.
  std::vector<std::pair<int, int>> rows;  // (part index or -1, feature index or -1 for the header)
  const bool hasParts = doc.contains("parts") && doc["parts"].is_array() && !doc["parts"].empty();
  // Sub-assemblies: a part sits under the part it is "in", indented, and folds with it.
  std::map<int, int> partLevel;              // part index -> nesting depth (0 = top level)
  std::map<int, QStringList> partAncestors;  // part index -> header keys of the parts it sits in
  std::vector<int> partOrder;                // parents first, each followed by what sits in it
  // Copies: parts of one assembly level that are the same part (instance_of) fold under one
  // group row, "Bushing Hinge ×16", placed where the first of them is.
  struct CopiesGroup { QString key, label; QStringList members; int level = 0; QStringList ancestors; };
  std::map<int, CopiesGroup> groupBefore;   // part index -> the group row shown just before it
  std::map<int, int> childCount;            // part index -> parts sitting in it
  if (hasParts) {
    const json& parts = doc["parts"];
    std::map<std::string, int> index;
    for (size_t p = 0; p < parts.size(); ++p) index[parts[p].value("id", "")] = int(p);
    auto rootOf = [&](int p) {
      const std::string of = parts[size_t(p)].value("instance_of", "");
      return of.empty() || !index.count(of) ? parts[size_t(p)].value("id", "") : of;
    };
    std::function<void(int, int, QStringList)> visit;
    // One assembly level: copies of a part together (the original first), as groups.
    auto visitLevel = [&](const std::vector<int>& kids, int level, const QStringList& keys, const QString& parentId) {
      std::vector<std::string> roots;
      std::map<std::string, std::vector<int>> byRoot;
      for (int q : kids) {
        const std::string r = rootOf(q);
        if (!byRoot.count(r)) roots.push_back(r);
        byRoot[r].push_back(q);
      }
      for (const std::string& r : roots) {
        std::vector<int>& m = byRoot[r];
        if (m.size() < 2) { visit(m[0], level, keys); continue; }
        std::stable_partition(m.begin(), m.end(), [&](int q) { return parts[size_t(q)].value("id", "") == r; });
        CopiesGroup g;
        g.key = "group:" + parentId + "/" + QString::fromStdString(r);
        QString name = QString::fromStdString(parts[size_t(index.count(r) ? index[r] : m[0])].value("name", r));
        name.remove(QRegularExpression("\\s*-\\s*\\d+$"));  // "Bushing Hinge-2" names the copies "Bushing Hinge"
        g.label = name;
        g.level = level;
        g.ancestors = keys;
        for (int q : m) g.members << QString::fromStdString(parts[size_t(q)].value("id", ""));
        groupBefore[m[0]] = g;
        for (int q : m) visit(q, level + 1, keys + QStringList{g.key});
      }
    };
    visit = [&](int p, int level, QStringList keys) {
      if (partLevel.count(p) || level > 32) return;  // a broken "in" cycle shows flat
      partLevel[p] = level;
      partAncestors[p] = keys;
      partOrder.push_back(p);
      const QString pid = QString::fromStdString(parts[size_t(p)].value("id", ""));
      keys << "part:" + pid;
      std::vector<int> kids;
      for (size_t q = 0; q < parts.size(); ++q)
        if (parts[q].value("in", "") == parts[size_t(p)].value("id", "") && !parts[q].value("in", "").empty()) kids.push_back(int(q));
      childCount[p] = int(kids.size());
      visitLevel(kids, level + 1, keys, pid);
    };
    std::vector<int> top;
    for (size_t p = 0; p < parts.size(); ++p) {
      const std::string in = parts[p].value("in", "");
      if (in.empty() || !index.count(in)) top.push_back(int(p));
    }
    visitLevel(top, 0, {}, "");
    for (size_t p = 0; p < parts.size(); ++p)
      if (!partLevel.count(int(p))) visit(int(p), 0, {});
    // Copies groups start closed the first time they are shown.
    for (const auto& [p, g] : groupBefore)
      if (!seenKeys_.contains(g.key)) { seenKeys_.insert(g.key); collapsed_.insert(g.key); }
  }
  if (!hasParts) {
    for (size_t i = 0; i < features.size(); ++i) rows.push_back({-1, int(i)});
  } else {
    const json& parts = doc["parts"];
    for (int pi : partOrder) {
      const size_t p = size_t(pi);
      rows.push_back({int(p), -1});
      for (size_t i = 0; i < features.size(); ++i) {
        std::string part = features[i].value("part", std::string());
        if (part.empty()) part = parts[0].value("id", "");
        if (part == parts[p].value("id", "")) rows.push_back({int(p), int(i)});
      }
    }
  }
  // Folders (display only): a feature's optional "folder" ("Boss ears" or "Bezel/Boss ears")
  // groups it under collapsible folder rows inside its part. Consecutive features in the same
  // folder share the rows; the build order never changes.
  lastDoc_ = doc;
  const auto metadata=doc.value("design",json::object()).value("parameters",json::object());
  auto* design=new QTreeWidgetItem(this);
  design->setText(0,"Design Parameters");
  design->setData(0,KindRole,"designHeader");
  design->setData(0,HeaderKeyRole,"design");
  design->setFlags(Qt::ItemIsEnabled);
  design->setToolTip(0,"Double-click a driver to change it. Manage all values in Evaluate → Equations.");
  int drivers=0;
  auto addDrivers=[&](const json& values,const std::string& part) {
    for (auto it=values.begin();it!=values.end();++it) {
      const std::string key=part.empty()?it.key():part+"."+it.key();
      const auto info=metadata.value(key,json::object());
      if (!info.value("show",it.value().is_number())) continue;
      auto* row=new QTreeWidgetItem(this);
      row->setText(0,QString::fromStdString(info.value("label",key)));
      row->setData(0,KindRole,"parameter");
      row->setData(0,ParameterRole,QString::fromStdString(key));
      row->setData(0,NumRole,"Σ");
      row->setData(0,DepthRole,1);
      row->setData(0,AncestorsRole,QStringList{"design"});
      row->setFlags(Qt::ItemIsEnabled);
      QString shown=showValue(it.value());
      if (build) {
        const auto& resolved=build->partParams.count(part)?build->partParams.at(part):build->params;
        if (resolved.count(it.key())) shown=QString::number(resolved.at(it.key()),'g',8);
      }
      row->setData(0,TypeRole,shown+" "+QString::fromStdString(info.value("unit","")));
      row->setToolTip(0,QString::fromStdString(key)+" = "+showValue(it.value())+" · Double-click to modify");
      ++drivers;
    }
  };
  auto global=doc.value("parameters",json::object());
  const auto active=doc.value("configuration",json());
  if (active.is_string() && doc.contains("configurations") && doc["configurations"].contains(active.get<std::string>())) {
    const auto& config=doc["configurations"][active.get<std::string>()];
    if (config.contains("parameters") && config["parameters"].is_object()) global.update(config["parameters"]);
  }
  addDrivers(global,"");
  for (const auto& p : doc.value("parts",json::array())) addDrivers(p.value("parameters",json::object()),p.value("id",""));
  design->setData(0,TypeRole,QString::number(drivers));
  if (!drivers) delete design;
  auto* references = new QTreeWidgetItem(this);
  references->setText(0, "Reference geometry");
  references->setData(0, KindRole, "datumHeader");
  references->setData(0, HeaderKeyRole, "references");
  references->setData(0, CollapsedRole, collapsed_.contains("references"));
  references->setToolTip(0, "Permanent global references. They are not features and never change position in the feature history.");
  references->setFlags(Qt::ItemIsEnabled);
  references->setData(0, TypeRole, "shown");
  const struct { const char* id; const char* name; const char* tip; } datums[] = {
    {"origin", "Origin", "Global origin [0, 0, 0] · the permanent zero point for sketch coordinates"},
    {"XY", "XY plane", "Permanent global XY datum · use \"XY\" as a sketch plane"},
    {"XZ", "XZ plane", "Permanent global XZ datum · use \"XZ\" as a sketch plane"},
    {"YZ", "YZ plane", "Permanent global YZ datum · use \"YZ\" as a sketch plane"},
  };
  for (const auto& datum : datums) {
    auto* it = new QTreeWidgetItem(this);
    it->setText(0, datum.name);
    it->setData(0, IdRole, datum.id);
    it->setData(0, NumRole, datum.id == std::string("origin") ? "O" : "");
    it->setData(0, KindRole, "datum");
    const bool hidden = hiddenDatums_.contains(datum.id);
    it->setData(0, TypeRole, hidden ? "hidden" : "shown");
    if (hidden) it->setForeground(0, palette().brush(QPalette::Disabled, QPalette::Text));
    it->setData(0, DepthRole, 1);
    it->setData(0, AncestorsRole, QStringList{"references"});
    it->setToolTip(0, datum.tip);
    it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
  }
  if (hasParts) {
    std::vector<int> top;
    for (int p : partOrder) {
      const std::string in = doc["parts"][size_t(p)].value("in", "");
      bool known = false;
      for (const auto& q : doc["parts"]) known |= !in.empty() && q.value("id", "") == in;
      if (!known) top.push_back(p);
    }
    addMatesFolder(doc, top, "", 0, {});
  }
  QString curPart;          // part id of the rows being added ("" without parts)
  QStringList curFolder;    // folder path segments open right now
  QStringList ancestors;    // header keys above the next row
  auto folderCount = [&](const QString& part, const QString& path) {
    int n = 0;
    for (const auto& f : features) {
      QString fp = QString::fromStdString(f.value("folder", std::string()));
      std::string fpart = f.value("part", std::string());
      if (fpart.empty() && hasParts) fpart = doc["parts"][0].value("id", "");
      if (QString::fromStdString(fpart) == part && (fp == path || fp.startsWith(path + "/"))) ++n;
    }
    return n;
  };
  int number = 0, curLevel = 0;
  // Group exclusive profiles in the display only. Stable feature numbers,
  // rollback and engine dependencies always use the document indices.
  std::map<std::string,std::set<int>> consumers;
  for (int i=0;i<int(features.size());++i)
    for (const auto& ref : cad::featureRefs(features[i])) consumers[ref].insert(i);
  std::map<int,int> owners;
  std::map<int,std::vector<int>> profiles;
  for (int i=0;i<int(features.size());++i) {
    const auto& s=features[i];
    if (s.value("type","")!="sketch") continue;
    const auto& uses=consumers[s.value("id","")];
    if (uses.size()!=1) continue;
    const int owner=*uses.begin();
    const auto& f=features[owner];
    const auto part=hasParts?doc["parts"][0].value("id",""):std::string();
    if (s.value("part",part)!=f.value("part",part) || (rollbackAt>=i && rollbackAt<owner)) continue;
    if (s.contains("folder") && s["folder"]!=f.value("folder","")) continue;
    owners[i]=owner;
    profiles[owner].push_back(i);
  }
  auto displayRows=rows;
  displayRows.clear();
  for (auto row : rows) {
    if (owners.count(row.second)) continue;
    displayRows.push_back(row);
    if (profiles.count(row.second)) for (const auto i : profiles.at(row.second)) displayRows.push_back({row.first,i});
  }
  for (auto [pIndex, fIndex] : displayRows) {
    if (fIndex < 0) {
      const json& p = doc["parts"][pIndex];
      QString pid = QString::fromStdString(p.value("id", ""));
      if (groupBefore.count(pIndex)) {
        const CopiesGroup& g = groupBefore[pIndex];
        auto* gr = new QTreeWidgetItem(this);
        gr->setText(0, QString("%1 ×%2").arg(g.label).arg(g.members.size()));
        gr->setData(0, KindRole, "group");
        gr->setData(0, DepthRole, g.level);
        gr->setData(0, HeaderKeyRole, g.key);
        gr->setData(0, AncestorsRole, g.ancestors);
        gr->setData(0, CollapsedRole, collapsed_.contains(g.key));
        gr->setData(0, MembersRole, g.members);
        gr->setData(0, TypeRole, QString("%1 copies").arg(g.members.size()));
        gr->setToolTip(0, QString("%1 copies of one part: editing it changes them all.\nClick to select them all · chevron opens or closes").arg(g.members.size()));
        gr->setFlags(Qt::ItemIsEnabled);
      }
      curPart = pid;
      curFolder.clear();
      const QString key = "part:" + pid;
      curLevel = partLevel[pIndex];
      ancestors = partAncestors[pIndex];
      const QStringList above = ancestors;
      ancestors << key;
      const int partNo = pIndex + 1;  // document order, as Claude's summary numbers parts
      auto* it = new QTreeWidgetItem(this);
      it->setText(0, QString::fromStdString(p.value("name", p.value("id", ""))));
      it->setData(0, IdRole, pid);
      it->setData(0, NumRole, partNo);
      it->setData(0, DepthRole, curLevel);
      it->setData(0, AncestorsRole, above);
      it->setData(0, TypeRole, hiddenParts_.contains(pid) ? "hidden" : transparentParts_.contains(pid) ? "see-through" : "part");
      if (hiddenParts_.contains(pid)) it->setForeground(0, palette().color(QPalette::Disabled, QPalette::Text));
      it->setData(0, KindRole, "part");
      it->setData(0, HeaderKeyRole, key);
      it->setData(0, CollapsedRole, collapsed_.contains(key));
      QString tip = QString("Part P%1 · %2").arg(partNo).arg(pid);
      int ownFeatures = 0;
      for (const auto& f : features) {
        std::string fp = f.value("part", std::string());
        if (fp.empty()) fp = doc["parts"][0].value("id", "");
        ownFeatures += QString::fromStdString(fp) == pid;
      }
      if (childCount[pIndex] > 0 && ownFeatures == 0 && !hiddenParts_.contains(pid) && !transparentParts_.contains(pid)) {
        it->setData(0, TypeRole, QString("assembly · %1").arg(childCount[pIndex]));
        tip += QString("\nSub-assembly of %1 parts").arg(childCount[pIndex]);
      }
      if (p.contains("in")) {
        QString parent = QString::fromStdString(p.value("in", ""));
        for (const auto& q : doc["parts"])
          if (q.value("id", "") == p.value("in", "")) parent = QString::fromStdString(q.value("name", q.value("id", "")));
        tip += "\nin " + parent + " (placed in its coordinates, moves with it)";
      }
      if (p.contains("at")) tip += "\nat " + QString::fromStdString(p["at"].dump());
      if (p.contains("rotate")) tip += "\nrotate " + QString::fromStdString(p["rotate"].dump());
      if (build)
        for (const auto& pr : build->parts)
          if (pr.id == pid.toStdString()) {
            tip += QString("\n%1 mm³").arg(pr.volume, 0, 'f', 1);
            if (!pr.rev.empty()) {
              // Shown after the name; the rename check below strips it again.
              it->setText(0, it->text(0) + " · rev " + QString::fromStdString(pr.rev) + (pr.modified ? "*" : ""));
              tip += "\nrev " + QString::fromStdString(pr.rev) + (pr.modified ? " · modified since its release (Release parts bumps it)" : " · released");
            }
            // Its own datum, and what the mates leave free (SolidWorks' (f) fixed / (-) under defined).
            auto v = [](cad::Vec3 a) { return QString("[%1, %2, %3]").arg(a.x, 0, 'g', 6).arg(a.y, 0, 'g', 6).arg(a.z, 0, 'g', 6); };
            tip += "\nown datum: origin " + v(pr.frame.origin) + " · x " + v(pr.frame.xdir) + " · z " + v(pr.frame.normal);
            const bool shown = !hiddenParts_.contains(pid) && !transparentParts_.contains(pid) && !(childCount[pIndex] > 0 && ownFeatures == 0);
            if (pr.dof >= 0) {
              tip += "\nmates: " + QString::fromStdString(pr.motion);
              if (shown) it->setData(0, TypeRole, pr.motion.rfind("over", 0) == 0 ? "over-defined" : pr.dof == 0 ? "defined" : QString("%1 DOF").arg(pr.dof));
            } else if (pr.fixed && build->mates.size() > 0) {
              tip += "\nfixed: mates move other parts, not this one";
              if (shown) it->setData(0, TypeRole, "fixed");
            }
            for (const auto& m : build->mates)
              if (m.part == pr.id && !m.ok) {
                tip += QString("\nmate %1 (%2) does not hold").arg(m.index).arg(QString::fromStdString(m.type));
                it->setData(0, StatusRole, "error");
              }
            if (!pr.error.empty()) { tip += "\n" + QString::fromStdString(pr.error); it->setData(0, StatusRole, "error"); }
          }
      it->setToolTip(0, tip + "\nRight-click to move it · double-click to open it in the tree.");
      it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
      if (childCount[pIndex] > 0) {
        std::vector<int> kids;
        for (int q : partOrder)
          if (doc["parts"][size_t(q)].value("in", "") == p.value("id", "")) kids.push_back(q);
        addMatesFolder(doc, kids, pid, curLevel + 1, ancestors);
      }
      continue;
    }
    const json& f = features[fIndex];
    number = fIndex + 1;
    // Folder rows this feature needs that are not open yet.
    const int base = hasParts ? 1 + curLevel : 0;
    const auto& folderSource=owners.count(fIndex)?features[owners.at(fIndex)]:f;
    QStringList segs = QString::fromStdString(folderSource.value("folder", std::string())).split('/', Qt::SkipEmptyParts);
    for (QString& s : segs) s = s.trimmed();
    int same = 0;
    while (same < segs.size() && same < curFolder.size() && segs[same] == curFolder[same]) ++same;
    ancestors = ancestors.mid(0, base + same);
    for (int k = same; k < segs.size(); ++k) {
      const QString path = segs.mid(0, k + 1).join('/');
      const QString key = "folder:" + curPart + "/" + path;
      auto* fr = new QTreeWidgetItem(this);
      fr->setText(0, segs[k]);
      fr->setData(0, KindRole, "folder");
      fr->setData(0, DepthRole, base + k);
      fr->setData(0, HeaderKeyRole, key);
      fr->setData(0, AncestorsRole, ancestors);
      fr->setData(0, FolderRole, path);
      fr->setData(0, PartRole, curPart);
      fr->setData(0, CollapsedRole, collapsed_.contains(key));
      fr->setData(0, TypeRole, QString::number(folderCount(curPart, path)));
      fr->setToolTip(0, QString("Folder \"%1\" (only groups the tree; the build order stays as numbered).\nClick to highlight its features on the model · chevron opens or closes · right-click to rename or remove.").arg(path));
      fr->setFlags(Qt::ItemIsEnabled);
      ancestors << key;
    }
    curFolder = segs;
    const bool past = rollbackAt >= 0 && fIndex > rollbackAt;
    QString id = QString::fromStdString(f.value("id", ""));
    QString name = QString::fromStdString(f.value("name", f.value("id", "")));
    QString type = QString::fromStdString(f.value("type", ""));
    auto* it = new QTreeWidgetItem(this);
    it->setData(0, DepthRole, base + int(segs.size()));
    it->setData(0, AncestorsRole, ancestors);
    it->setText(0, name);
    it->setData(0, Qt::UserRole, id);
    it->setData(0, NumRole, number);
    it->setData(0, TypeRole, typeLabel(type));
    if (owners.count(fIndex)) {
      const auto owner=QString::fromStdString(features[owners.at(fIndex)].value("id",""));
      it->setData(0,OwnerRole,owner);
      it->setData(0,DepthRole,base+int(segs.size())+1);
      it->setData(0,AncestorsRole,ancestors+QStringList{"profile:"+owner});
    }
    if (profiles.count(fIndex)) it->setData(0,HeaderKeyRole,"profile:"+id);
    static const QMap<QString,QString> icons={{"linear_pattern","linearPattern"},{"circular_pattern","circularPattern"},
      {"base_flange","baseFlange"},{"edge_flange","edgeFlange"},{"flat_pattern","flatPattern"},{"structural_member","structuralMember"}};
    it->setData(0,FeatureIconRole,type=="extrude" && f.value("op","")=="cut"?"extrudeCut":icons.value(type,type));
    if (type=="import" && f.contains("file")) it->setData(0,TypeRole,"external");
    if (type=="sketch") {
      QStringList states;
      if (consumers[id.toStdString()].size()>1) states<<"shared";
      if (build) try {
        const auto def=cad::analyzeSketchDefinition(f.value("entities",json::array()),f.value("relations",json::array()),build->paramsOf(id.toStdString()));
        if (def.conflicting) states<<"conflict";
        else if (def.degreesOfFreedom) states<<QString("%1 free").arg(def.degreesOfFreedom);
        else states<<"defined";
      } catch (...) {}
      if (!states.empty()) it->setData(0,TypeRole,states.join(" · "));
    }
    it->setData(0, AiRole, aiChanged.contains(id));
    it->setData(0, KindRole, "feature");
    it->setFlags(it->flags() | Qt::ItemIsEditable | Qt::ItemIsDragEnabled);
    it->setFlags(it->flags() & ~Qt::ItemIsDropEnabled);
    QString status = "ok";
    QString tip = type + " · " + id;
    if (const cad::FeatureStatus* s = build ? build->status(id.toStdString()) : nullptr) {
      status = QString::fromStdString(s->status);
      if (status == "ok" && !s->warning.empty()) status = "warning";
      if (!s->message.empty()) tip += "\n" + QString::fromStdString(s->message);
      if (!s->warning.empty()) tip += "\n⚠ " + QString::fromStdString(s->warning);
      if (!s->suggestion.empty()) tip += "\n→ " + QString::fromStdString(s->suggestion);
    }
    if (f.value("suppressed", false)) status = "skipped";
    if (past) it->setData(0,TypeRole,"rolled back");
    else if (status=="skipped") it->setData(0,TypeRole,"suppressed");
    else if (status=="error") it->setData(0,TypeRole,"failed");
    it->setData(0, StatusRole, status);
    it->setToolTip(0, QString("#%1 · ").arg(number) + tip);
    if (past || status == "skipped") it->setForeground(0, palette().color(QPalette::Disabled, QPalette::Text));
    if (keep.contains(id)) it->setSelected(true);
    if (type == "import") addSourceTree(it, f, baseDir_, ancestors, base + int(segs.size()), "import:" + curPart + "/" + id, 0);
    if ((owners.count(fIndex) && profiles.at(owners.at(fIndex)).back()==fIndex ? owners.at(fIndex) : fIndex)==rollbackAt && !profiles.count(fIndex)) {
      auto* bar = new QTreeWidgetItem(this);
      bar->setData(0, KindRole, "rollback");
      bar->setData(0, AncestorsRole, ancestors);
      bar->setToolTip(0, "Features below the line are rolled back. Drag the bar down (or right-click a feature → Roll to end) to bring them back.");
      bar->setFlags(Qt::ItemIsEnabled);
    }
  }
  if (rollbackAt < 0 && !features.empty()) {  // the bar at the end, ready to drag up
    auto* bar = new QTreeWidgetItem(this);
    bar->setData(0, KindRole, "rollback");
    bar->setData(0, TypeRole, "end");
    bar->setToolTip(0, "Rollback bar: drag it up to see the model as it was before the features below it.");
    bar->setFlags(Qt::ItemIsEnabled);
  }
  number = int(features.size());
  int meshNo = 0;
  if (doc.contains("meshes") && doc["meshes"].is_array()) {
    for (const auto& m : doc["meshes"]) {
      auto* it = new QTreeWidgetItem(this);
      it->setText(0, QString::fromStdString(m.value("name", m.value("id", ""))));
      it->setData(0, IdRole, QString::fromStdString(m.value("id", "")));
      it->setData(0, NumRole, ++meshNo);
      it->setData(0, TypeRole, "mesh");
      it->setData(0, KindRole, "mesh");
      it->setToolTip(0, QString::fromStdString(m.value("file", "")) + "\nA reference mesh: you can mark it up, but it can't be edited.");
      it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    }
  }
  int sheetNo = 0;
  if (doc.contains("sheets") && doc["sheets"].is_array()) {
    for (const auto& s : doc["sheets"]) {
      auto* it = new QTreeWidgetItem(this);
      it->setText(0, QString::fromStdString(s.value("name", s.value("id", ""))));
      it->setData(0, IdRole, QString::fromStdString(s.value("id", "")));
      it->setData(0, NumRole, ++sheetNo);
      it->setData(0, TypeRole, "sheet");
      it->setData(0, KindRole, "sheet");
      it->setToolTip(0, QString("Sketchbook sheet S%1: a 2D sketch in mm (%2). Click to open it; it goes to Claude with your next message when it changed.")
                            .arg(sheetNo).arg(sheet::summary(s)));
      it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
    }
  }
  refreshing_ = false;
  if (!scope_.isEmpty()) enterScope(scope_);  // still there? (else back to the whole model)
  applyCollapse();
  emit countChanged(number, meshNo, sheetNo);
}

void FeatureTree::collapseParts(const json& doc) {
  collapsed_ = seenKeys_;
  collapsed_.insert("design");  // copies groups and imported trees start closed again
  for (const auto& p : doc.value("parts", json::array())) collapsed_.insert("part:" + QString::fromStdString(p.value("id", "")));
  applyCollapse();
}

QStringList FeatureTree::datumIds() const {
  QStringList out;
  for (int i = 0; i < topLevelItemCount(); ++i)
    if (topLevelItem(i)->data(0, KindRole).toString() == "datum") out << topLevelItem(i)->data(0, IdRole).toString();
  return out;
}

void FeatureTree::setPartCollapsed(const QString& id, bool collapsed) {
  const QString key = "part:" + id;
  if (collapsed) collapsed_.insert(key);
  else collapsed_.remove(key);
  applyCollapse();
  viewport()->update();
}

QStringList FeatureTree::collapsedParts() const {
  QStringList out;
  for (int i = 0; i < topLevelItemCount(); ++i) {
    const QTreeWidgetItem* it = topLevelItem(i);
    if (it->data(0, KindRole).toString() == "part" && it->data(0, CollapsedRole).toBool())
      out << it->data(0, IdRole).toString();
  }
  return out;
}

// Hides the rows under collapsed parts and folders (the rows stay in the list, so numbering,
// selection and reordering work as before).
void FeatureTree::applyCollapse() {
  // Changing row data fires itemChanged, which would otherwise look like a rename.
  const bool was = refreshing_;
  refreshing_ = true;
  // Searching: a row shows when it matches; a part / folder row when anything under it does.
  QSet<QString> openHeaders;
  auto matches = [this](const QTreeWidgetItem* it) {
    return it->data(0, Qt::DisplayRole).toString().contains(filter_, Qt::CaseInsensitive) ||
           it->data(0, Qt::UserRole).toString().contains(filter_, Qt::CaseInsensitive) ||
           it->data(0, Qt::ToolTipRole).toString().contains(filter_, Qt::CaseInsensitive);
  };
  if (!filter_.isEmpty())
    for (int i = 0; i < topLevelItemCount(); ++i) {
      const QTreeWidgetItem* it = topLevelItem(i);
      if (matches(it)) {
        openHeaders.insert(it->data(0,HeaderKeyRole).toString());
        for (const QString& a : it->data(0, AncestorsRole).toStringList()) openHeaders.insert(a);
      }
    }
  // Isolated: a row shows when it is in an isolated part, or holds one (its sub-assembly, group).
  QSet<QString> holding;
  if (!isolated_.isEmpty())
    for (int i = 0; i < topLevelItemCount(); ++i) {
      const QTreeWidgetItem* it = topLevelItem(i);
      if (it->data(0, KindRole).toString() == "part" && isolated_.contains(it->data(0, IdRole).toString()))
        for (const QString& a : it->data(0, AncestorsRole).toStringList()) holding.insert(a);
    }
  auto isolatedRow = [&](const QTreeWidgetItem* it, const QString& key) {
    const QString kind = it->data(0, KindRole).toString();
    if (holding.contains(key)) return true;
    QStringList chain = it->data(0, AncestorsRole).toStringList();
    chain << key;
    bool inPart = false;
    for (const QString& a : chain)
      if (a.startsWith("part:")) {
        inPart = true;
        if (isolated_.contains(a.mid(5))) return true;
      }
    if (kind == "part") return isolated_.contains(it->data(0, IdRole).toString());
    // Not in any part: reference geometry and the rollback bar stay; the top level's mates go.
    return !inPart && kind != "mates" && kind != "mate" && kind != "group";
  };
  for (int i = 0; i < topLevelItemCount(); ++i) {
    QTreeWidgetItem* it = topLevelItem(i);
    QString key = it->data(0, HeaderKeyRole).toString();
    if (!key.isEmpty()) it->setData(0, CollapsedRole, filter_.isEmpty() && collapsed_.contains(key));
    bool hide = false;
    QStringList ancestors = it->data(0, AncestorsRole).toStringList();
    // Inside an entered scope only what is closed below it hides rows (it may sit in a closed group).
    if (!scope_.isEmpty()) ancestors = key == scope_ ? QStringList() : ancestors.mid(ancestors.indexOf(scope_) + 1);
    if (!filter_.isEmpty()) hide = key.isEmpty() ? !matches(it) : !openHeaders.contains(key);
    else
      for (const QString& a : ancestors) hide |= collapsed_.contains(a);
    if (!scope_.isEmpty() && key != scope_ && !it->data(0, AncestorsRole).toStringList().contains(scope_)) hide = true;
    if (!isolated_.isEmpty() && !isolatedRow(it, key)) hide = true;
    it->setHidden(hide);
  }
  refreshing_ = was;
}

void FeatureTree::setIsolated(const QStringList& parts) {
  isolated_ = QSet<QString>(parts.begin(), parts.end());
  // Open the way down to them.
  for (int i = 0; i < topLevelItemCount(); ++i) {
    const QTreeWidgetItem* it = topLevelItem(i);
    if (it->data(0, KindRole).toString() == "part" && isolated_.contains(it->data(0, IdRole).toString()))
      for (const QString& a : it->data(0, AncestorsRole).toStringList()) collapsed_.remove(a);
  }
  applyCollapse();
}

void FeatureTree::setFilter(const QString& text) {
  filter_ = text.trimmed();
  applyCollapse();
}

int FeatureTree::visibleFeatureCount() const {
  int n = 0;
  for (int i = 0; i < topLevelItemCount(); ++i)
    n += !topLevelItem(i)->isHidden() && topLevelItem(i)->data(0, KindRole).toString() == "feature";
  return n;
}

void FeatureTree::toggleCollapsed(const QString& key) {
  if (collapsed_.contains(key)) collapsed_.remove(key);
  else collapsed_.insert(key);
  applyCollapse();
  viewport()->update();
}

// Features (of one part) in this folder or below it, and the folder ops for them.
static std::vector<json> folderOps(const json& doc, const QString& part, const QString& path, const std::function<json(const QString&)>& newFolder,
                                   const std::string& field = "folder") {
  std::vector<json> ops;
  const bool hasParts = doc.contains("parts") && doc["parts"].is_array() && !doc["parts"].empty();
  for (const auto& f : doc["features"]) {
    std::string fpart = f.value("part", std::string());
    if (fpart.empty() && hasParts) fpart = doc["parts"][0].value("id", "");
    QString fp = QString::fromStdString(f.value("folder", std::string()));
    if (QString::fromStdString(fpart) != part || !(fp == path || fp.startsWith(path + "/"))) continue;
    ops.push_back({{"op", "set"}, {"id", f.value("id", "")}, {"path", field}, {"value", newFolder(fp)}});
  }
  return ops;
}

void FeatureTree::setFolderSuppressed(const QString& part, const QString& path, bool suppressed) {
  auto ops = folderOps(lastDoc_, part, path, [suppressed](const QString&) { return json(suppressed); }, "suppressed");
  if (!ops.empty()) emit editOps(OpList(ops), suppressed ? "Suppress folder" : "Unsuppress folder");
}

int FeatureTree::numberOf(const QString& id) const {
  for (int i = 0; i < topLevelItemCount(); ++i)
    if (topLevelItem(i)->data(0, IdRole).toString() == id && topLevelItem(i)->data(0, KindRole).toString() == "feature")
      return topLevelItem(i)->data(0, NumRole).toInt();
  return 0;
}

QString FeatureTree::idOfNumber(int n) const {
  for (int i = 0; i < topLevelItemCount(); ++i)
    if (topLevelItem(i)->data(0, KindRole).toString() == "feature" && topLevelItem(i)->data(0, NumRole).toInt() == n)
      return topLevelItem(i)->data(0, IdRole).toString();
  return {};
}

void FeatureTree::selectIds(const QStringList& ids) {
  refreshing_ = true;
  for (int i = 0; i < topLevelItemCount(); ++i) {
    auto* it = topLevelItem(i);
    if (it->data(0, KindRole).toString() != "feature" || !ids.contains(it->data(0, IdRole).toString())) continue;
    const QStringList ancestors = it->data(0, AncestorsRole).toStringList();
    if (!scope_.isEmpty() && !ancestors.contains(scope_)) { scope_.clear(); scopeDepth_ = 0; emit scopeChanged({}, {}); }
    for (const QString& ancestor : ancestors) collapsed_.remove(ancestor);
  }
  applyCollapse();
  clearSelection();
  for (int i = 0; i < topLevelItemCount(); ++i) {
    auto* it = topLevelItem(i);
    if (ids.contains(it->data(0, Qt::UserRole).toString())) {
      it->setSelected(true);
      setCurrentItem(it, 0, QItemSelectionModel::NoUpdate);
      scrollToItem(it);
    }
  }
  refreshing_ = false;
}

void FeatureTree::clickPart(const QString& id, Qt::KeyboardModifiers mods) {
  QStringList order;  // part rows top to bottom
  for (int i = 0; i < topLevelItemCount(); ++i)
    if (topLevelItem(i)->data(0, KindRole).toString() == "part") order << topLevelItem(i)->data(0, IdRole).toString();
  if ((mods & Qt::ShiftModifier) && order.contains(partAnchor_) && order.contains(id)) {
    const int a = order.indexOf(partAnchor_), b = order.indexOf(id);
    selectedParts_ = order.mid(std::min(a, b), std::abs(a - b) + 1);
  } else if (mods & Qt::ControlModifier) {
    if (selectedParts_.contains(id)) selectedParts_.removeAll(id);
    else selectedParts_ << id;
    partAnchor_ = id;
  } else {
    selectedParts_ = {id};
    partAnchor_ = id;
  }
  if (selectedParts_.size() == 1 && !(mods & (Qt::ShiftModifier | Qt::ControlModifier))) emit partAction(id, "select");
  else emit partsSelected(selectedParts_);
  refreshing_ = true;  // the part rows show selected along with their features
  for (int i = 0; i < topLevelItemCount(); ++i) {
    auto* it = topLevelItem(i);
    if (it->data(0, KindRole).toString() == "part") it->setSelected(selectedParts_.contains(it->data(0, IdRole).toString()));
  }
  refreshing_ = false;
}

QStringList FeatureTree::selectedParts() const {
  QStringList out;
  for (auto* it : selectedItems())
    if (it->data(0, KindRole).toString() == "part") out << it->data(0, IdRole).toString();
  return out;
}

// Return the profile and solid feature separately. A standalone sketch has
// no feature editor until an operation consumes it.
QPair<QString, QString> FeatureTree::editTargets(const QString& id) const {
  QPair<QString, QString> targets;
  if (id.isEmpty() || !lastDoc_.contains("features")) return targets;
  const auto& features = lastDoc_.at("features");
  for (const auto& f : features) {
    if (f.value("id", "") != id.toStdString()) continue;
    if (f.value("type", "") == "sketch") {
      targets.first = id;
      for (const auto& op : features) {
        const auto type = op.value("type", "");
        if ((type == "extrude" || type == "revolve") && op.value("sketch", "") == id.toStdString()) {
          targets.second = QString::fromStdString(op.value("id", ""));
          break;
        }
      }
    } else {
      targets.second = id;
      if (f.contains("sketch") && f["sketch"].is_string())
        targets.first = QString::fromStdString(f["sketch"].get<std::string>());
    }
    break;
  }
  return targets;
}

QStringList FeatureTree::designDrivers() const {
  QStringList keys;
  for (int i=0;i<topLevelItemCount();++i) {
    const auto key=topLevelItem(i)->data(0,ParameterRole).toString();
    if (!key.isEmpty()) keys<<key;
  }
  return keys;
}

QRect FeatureTree::rowRect(const QString& id) const {
  if (id.startsWith("param:"))
    for (int i=0;i<topLevelItemCount();++i)
      if (topLevelItem(i)->data(0,ParameterRole).toString()==id.mid(6)) return visualItemRect(topLevelItem(i));
  for (int i = 0; i < topLevelItemCount(); ++i)
    if (topLevelItem(i)->data(0, IdRole).toString() == id) return visualItemRect(topLevelItem(i));
  for (int i = 0; i < topLevelItemCount(); ++i)  // a folder, group or part by its key ("group:/bush")
    if (topLevelItem(i)->data(0, HeaderKeyRole).toString() == id) return visualItemRect(topLevelItem(i));
  return {};
}

QString FeatureTree::selectedDatum() const {
  for (auto* it : selectedItems()) {
    const QString id = it->data(0, IdRole).toString();
    if (it->data(0, KindRole).toString() == "datum" && id != "origin") return id;
  }
  return {};
}

QStringList FeatureTree::selectedIds() const {
  QStringList out;
  for (auto* it : selectedItems()) {
    QString id = it->data(0, Qt::UserRole).toString();
    if (!id.isEmpty() && it->data(0, KindRole).toString() == "feature") out << id;
  }
  return out;
}

void FeatureTree::mousePressEvent(QMouseEvent* e) {
  QTreeWidgetItem* it = itemAt(e->position().toPoint());
  if (e->button() == Qt::LeftButton && it && it->data(0, KindRole).toString() == "rollback") {
    barDrag_ = true;
    viewport()->setCursor(Qt::SizeVerCursor);
    e->accept();
    return;
  }
  QTreeWidget::mousePressEvent(e);
}

void FeatureTree::mouseMoveEvent(QMouseEvent* e) {
  if (barDrag_) {
    if (QTreeWidgetItem* it = itemAt(e->position().toPoint())) setCurrentItem(it, 0, QItemSelectionModel::NoUpdate);
    e->accept();
    return;
  }
  QTreeWidget::mouseMoveEvent(e);
}

void FeatureTree::mouseReleaseEvent(QMouseEvent* e) {
  if (barDrag_) {
    barDrag_ = false;
    viewport()->unsetCursor();
    dropRollbackBarAt(e->position().toPoint().y());
    e->accept();
    return;
  }
  QTreeWidget::mouseReleaseEvent(e);
}

int FeatureTree::rowCenterY(const QString& featureId) const {
  for (int i = 0; i < topLevelItemCount(); ++i) {
    QTreeWidgetItem* it = topLevelItem(i);
    if (it->data(0, KindRole).toString() == "feature" && it->data(0, Qt::UserRole).toString() == featureId)
      return visualItemRect(it).center().y();
  }
  return -1;
}

void FeatureTree::dropRollbackBarAt(int y) {
  // The bar goes below the last feature row at or above y; below every feature = roll to end.
  QString after;
  bool belowAll = true;
  for (int i = 0; i < topLevelItemCount(); ++i) {
    QTreeWidgetItem* it = topLevelItem(i);
    if (it->isHidden() || it->data(0, KindRole).toString() != "feature") continue;
    const QRect r = visualItemRect(it);
    if (!it->data(0,OwnerRole).toString().isEmpty()) continue;
    if (r.center().y() <= y) after = it->data(0, Qt::UserRole).toString();
    else belowAll = false;
  }
  if (belowAll || after.isEmpty()) {
    if (lastDoc_.value("rollback", json()).is_string()) emit editOps({{{"op", "rollback"}, {"id", nullptr}}}, "Roll to end");
    return;
  }
  if (lastDoc_.value("rollback", "") != after.toStdString()) emit editOps({{{"op", "rollback"}, {"id", after.toStdString()}}}, "Rollback");
}

void FeatureTree::dropEvent(QDropEvent* e) {
  QStringList before;
  for (int i = 0; i < topLevelItemCount(); ++i) before << topLevelItem(i)->data(0, Qt::UserRole).toString();
  QString moved = currentItem() ? currentItem()->data(0, Qt::UserRole).toString() : QString();
  // Dropped onto a folder row: the feature goes into that folder (SolidWorks), order unchanged.
  if (QTreeWidgetItem* target = itemAt(e->position().toPoint());
      target && target->data(0, KindRole).toString() == "folder" && !moved.isEmpty() && currentItem() &&
      currentItem()->data(0, KindRole).toString() == "feature") {
    e->setDropAction(Qt::IgnoreAction);
    e->accept();
    std::vector<json> ops;
    for (QTreeWidgetItem* s : selectedItems())
      if (s->data(0, KindRole).toString() == "feature")
        ops.push_back({{"op", "set"}, {"id", s->data(0, Qt::UserRole).toString().toStdString()}, {"path", "folder"}, {"value", target->data(0, FolderRole).toString().toStdString()}});
    if (!ops.empty()) emit editOps(OpList(ops), "Move to folder " + target->data(0, FolderRole).toString());
    return;
  }
  QTreeWidget::dropEvent(e);
  if (moved.isEmpty()) return;
  QString after;
  bool found = false;
  for (int i = 0; i < topLevelItemCount(); ++i) {
    QString id = topLevelItem(i)->data(0, Qt::UserRole).toString();
    if (id == moved) { found = true; break; }
    if (!topLevelItem(i)->data(0,OwnerRole).toString().isEmpty()) continue;
    if (!id.isEmpty() && topLevelItem(i)->data(0, KindRole).toString() == "feature") after = id;  // not part / mesh rows
  }
  if (!found) return;
  json op = {{"op", "move"}, {"id", moved.toStdString()}};
  op["after"] = after.isEmpty() ? json(nullptr) : json(after.toStdString());
  emit editOps(OpList(std::vector<json>{op}), "Reorder");  // the engine checks the order; the tree refreshes either way
}

// A part with an import that came from a KiCad board (it can be refreshed from KiCad).
bool FeatureTree::partHasBoard(const QString& id) const {
  const json parts = lastDoc_.value("parts", json::array());
  for (const auto& f : lastDoc_.value("features", json::array())) {
    if (f.value("type", "") != "import" || !QString::fromStdString(f.value("source", "")).endsWith(".kicad_pcb", Qt::CaseInsensitive)) continue;
    std::string p = f.value("part", std::string());
    if (p.empty() && !parts.empty()) p = parts[0].value("id", "");
    if (p == id.toStdString()) return true;
  }
  return false;
}

void FeatureTree::contextMenuEvent(QContextMenuEvent* e) {
  auto* it = itemAt(e->pos());
  QString id = it ? it->data(0, Qt::UserRole).toString() : QString();
  const QString kind = it ? it->data(0, KindRole).toString() : QString();
  QMenu m(this);
  if (kind=="parameter" || kind=="designHeader") {
    const auto key=it->data(0,ParameterRole).toString();
    if (!key.isEmpty()) m.addAction("Modify…",this,[this,key]{emit parameterRequested(key);});
    m.addAction("Manage Equations…",this,[this]{emit parameterRequested({});});
    m.exec(e->globalPos());
    return;
  }
  if (kind == "datum" || kind == "datumHeader") {
    // A menu runs a nested event loop. Resolve rows by ID after it closes
    // because a model rebuild may have replaced the original items.
    const bool folder = kind == "datumHeader";
    const QStringList ids = folder ? datumIds() : QStringList{id};
    const bool show = std::all_of(ids.begin(), ids.end(), [this](const QString& key) {
      return hiddenDatums_.contains(key);
    });
    const QString label = folder ? (show ? "Show all reference geometry" : "Hide all reference geometry")
                                 : (show ? "Show" : "Hide");
    QAction* toggle = m.addAction(label);
    if (m.exec(e->globalPos()) != toggle) return;
    for (const QString& key : ids) {
      if (show) hiddenDatums_.remove(key); else hiddenDatums_.insert(key);
      for (int row = 0; row < topLevelItemCount(); ++row) {
        auto* child = topLevelItem(row);
        if (child->data(0, KindRole) != "datum" || child->data(0, IdRole) != key) continue;
        child->setData(0, TypeRole, show ? "shown" : "hidden");
        child->setForeground(0, show ? QBrush() : palette().brush(QPalette::Disabled, QPalette::Text));
        break;
      }
      emit datumVisibilityChanged(key, show);
    }
    return;
  }
  if (kind == "group") {  // copies of one part
    const QStringList members = it->data(0, MembersRole).toStringList();
    const QString key = it->data(0, HeaderKeyRole).toString();
    m.addAction("Open in tree (only these)", [this, key]() { enterScope(key); });
    m.addAction("Isolate", [this, members]() { emit partAction(members.join(','), "isolate"); });
    m.addAction("New sub-assembly from these copies…", [this, members]() { emit partAction(members.join(','), "subassembly"); });
    if (!hiddenParts_.isEmpty() || !transparentParts_.isEmpty()) m.addAction("Show all parts", [this]() { emit partAction({}, "showall"); });
    m.exec(e->globalPos());
    return;
  }
  if (kind == "srcfeature" || (kind == "folder" && !it->data(0, SourceRole).toString().isEmpty())) {
    const QString source = it->data(0, SourceRole).toString();
    if (source.endsWith(".cad.json", Qt::CaseInsensitive)) {
      m.addAction("Open part (edit it there)", [this, source]() { emit openPartFile(source); });
      m.exec(e->globalPos());
    }
    return;
  }
  if (kind == "mate") {  // Suppress: keep the mate but stop solving it (to drag what it held)
    const QString part = it->data(0, PartRole).toString();
    const int index = it->data(0, NumRole).toInt();
    const bool off = it->data(0, TypeRole).toString().startsWith("suppressed");
    m.addAction(off ? "Unsuppress mate" : "Suppress mate", [this, part, index, off]() {
      emit partAction(part, QString("%1:%2").arg(off ? "unsuppressmate" : "suppressmate").arg(index));
    });
    m.addAction("Select the part", [this, part]() { emit partAction(part, "select"); });
    m.exec(e->globalPos());
    return;
  }
  if (kind == "mates") return;
  if (it && it->data(0, KindRole).toString() == "mesh") {
    m.addAction("Remove mesh", [this, id]() { emit removeMesh(id); });
    m.exec(e->globalPos());
    return;
  }
  if (it && it->data(0, KindRole).toString() == "part") {
    const bool hidden = hiddenParts_.contains(id), clear = transparentParts_.contains(id);
    m.addAction(hidden ? "Show" : "Hide", [this, id, hidden]() { emit partAction(id, hidden ? "show" : "hide"); });
    m.addAction(clear ? "Make opaque" : "Make transparent", [this, id, clear]() { emit partAction(id, clear ? "opaque" : "transparent"); });
    m.addAction("Isolate", [this, id]() { emit partAction(id, "isolate"); });
    m.addAction("Material…", [this, id]() { emit partAction(id, "material"); });
    const QString key = it->data(0, HeaderKeyRole).toString();
    m.addAction("Open in tree (only this)", [this, key]() { enterScope(key); });
    m.addAction("Edit Part (in context)", [this, id]() { emit partAction(id, "editpart"); });
    if (!hiddenParts_.isEmpty() || !transparentParts_.isEmpty()) m.addAction("Show all parts", [this]() { emit partAction({}, "showall"); });
    m.addSeparator();
    if (partHasBoard(id)) m.addAction("Refresh from KiCad", [this, id]() { emit partAction(id, "kicad"); });
    m.addAction("Move or turn…", [this, id]() { emit partAction(id, "move"); });
    m.addAction("Export this part as STEP…", [this, id]() { emit partAction(id, "export"); });
    m.addAction("Open in Bambu Studio", [this, id]() { emit partAction(id, "bambu"); });
    m.addAction("Release parts (bump changed revisions)", [this]() { emit partAction({}, "release"); });
    m.addAction("Rename", [this, it]() { editItem(it, 0); });
    m.addAction("New part", [this]() { emit partAction({}, "new"); });
    {  // the selected part rows (or this one) into a new sub-assembly
      QStringList chosen = selectedParts_.contains(id) ? selectedParts_ : QStringList{id};
      m.addAction(chosen.size() > 1 ? QString("New sub-assembly from these %1 parts…").arg(chosen.size()) : QString("New sub-assembly from this part…"),
                  [this, chosen]() { emit partAction(chosen.join(','), "subassembly"); });
    }
    m.addSeparator();
    m.addAction("Delete part (when empty)", [this, id]() { emit partAction(id, "delete"); });
    m.exec(e->globalPos());
    return;
  }
  if (it && it->data(0, KindRole).toString() == "folder") {
    const QString path = it->data(0, FolderRole).toString(), part = it->data(0, PartRole).toString();
    const QString parent = path.contains('/') ? path.section('/', 0, -2) : QString();
    m.addAction("Rename folder…", [this, path, part]() {
      bool ok = false;
      QString name = QInputDialog::getText(this, "Rename folder", "Folder name:", QLineEdit::Normal, path.section('/', -1), &ok).trimmed();
      if (!ok || name.isEmpty()) return;
      QString to = (path.contains('/') ? path.section('/', 0, -2) + "/" : QString()) + name.replace('/', '-');
      auto ops = folderOps(lastDoc_, part, path, [&](const QString& fp) { return json((to + fp.mid(path.size())).toStdString()); });
      if (!ops.empty()) emit editOps(OpList(ops), "Rename folder");
    });
    m.addAction("Remove folder (keep its features)", [this, path, part, parent]() {
      auto ops = folderOps(lastDoc_, part, path, [&](const QString& fp) {
        QString rest = fp.mid(path.size());  // "" or "/sub"
        QString to = parent.isEmpty() ? rest.mid(1) : parent + rest;
        return to.isEmpty() ? json(nullptr) : json(to.toStdString());
      });
      if (!ops.empty()) emit editOps(OpList(ops), "Remove folder");
    });
    m.addSeparator();
    m.addAction("Suppress all features in folder", [this, path, part]() { setFolderSuppressed(part, path, true); });
    m.addAction("Unsuppress all features in folder", [this, path, part]() { setFolderSuppressed(part, path, false); });
    m.exec(e->globalPos());
    return;
  }
  if (it && it->data(0, KindRole).toString() == "sheet") {
    m.addAction("Open", [this, id]() { emit openSheet(id); });
    m.addAction("Rename", [this, it]() { editItem(it, 0); });
    m.addSeparator();
    m.addAction("Delete sheet", [this, id]() { emit removeSheet(id); });
    m.addSeparator();
    m.addAction("New sketch sheet", [this]() { emit newSheet(); });
    m.exec(e->globalPos());
    return;
  }
  if (!id.isEmpty()) {
    std::string sid = id.toStdString();
    if (it->data(0, KindRole).toString() == "feature") {
      const auto targets = editTargets(id);
      m.addAction("Show Dimensions",this,[this,id]{emit dimensionsRequested(id);});
      auto* deps=m.addMenu("Parents and children");
      std::set<std::string> parents,children;
      for (const auto& f : lastDoc_["features"]) {
        for (const auto& ref : cad::featureRefs(f)) {
          if (f.value("id","")==sid) parents.insert(ref);
          if (ref==sid) children.insert(f.value("id",""));
        }
      }
      for (const auto& f : lastDoc_["features"]) {
        const auto ref=f.value("id","");
        if (!parents.count(ref) && !children.count(ref)) continue;
        deps->addAction(QString(parents.count(ref)?"Parent · ":"Child · ")+QString::fromStdString(f.value("name",ref)),this,[this,ref]{
          QStringList ids{QString::fromStdString(ref)}; selectIds(ids); emit selectionIds(ids);
        });
      }
      if (deps->isEmpty()) deps->addAction("No direct references")->setEnabled(false);
      if (!targets.first.isEmpty())
        m.addAction("Edit Sketch", [this, targets]() { emit editSketchRequested(targets.first); });
      if (!targets.second.isEmpty())
        m.addAction("Edit Feature", [this, targets]() { emit editFeatureRequested(targets.second); });
    }
    m.addAction("Rename", [this, it]() { editItem(it, 0); });
    bool suppressed = it->foreground(0).color() == palette().color(QPalette::Disabled, QPalette::Text) && it->icon(0).cacheKey();
    m.addAction("Suppress / unsuppress", [this, sid, suppressed]() {
      (void)suppressed;
      emit editOps({{{"op", "set"}, {"id", sid}, {"path", "suppressed"}, {"value", "__toggle__"}}}, "Suppress");
    });
    m.addAction("Roll back to here", [this, sid]() { emit editOps({{{"op", "rollback"}, {"id", sid}}}, "Rollback"); });
    m.addSeparator();
    m.addAction("Delete", [this, sid]() { emit editOps({{{"op", "delete"}, {"id", sid}}}, "Delete"); });
  }
  m.addAction("Roll to end", [this]() { emit editOps({{{"op", "rollback"}, {"id", nullptr}}}, "Roll to end"); });
  m.addSeparator();
  if (it && it->data(0, KindRole).toString() == "feature") {
    // Folders: for the clicked feature, or all selected ones if it is one of them.
    QStringList ids = it->isSelected() ? selectedIds() : QStringList{id};
    m.addAction(ids.size() > 1 ? QString("Move %1 features to folder…").arg(ids.size()) : QString("Move to folder…"), [this, ids]() {
      QStringList existing;
      for (const auto& f : lastDoc_["features"]) {
        QString fp = QString::fromStdString(f.value("folder", std::string()));
        if (!fp.isEmpty() && !existing.contains(fp)) existing << fp;
      }
      existing.sort();
      existing.prepend("(no folder)");
      bool ok = false;
      QString to = QInputDialog::getItem(this, "Move to folder", "Folder (type a new name; \"A/B\" nests B in A):", existing, existing.size() > 1 ? 1 : 0, true, &ok).trimmed();
      if (!ok) return;
      std::vector<json> ops;
      for (const QString& fid : ids)
        ops.push_back({{"op", "set"}, {"id", fid.toStdString()}, {"path", "folder"},
                       {"value", to.isEmpty() || to == "(no folder)" ? json(nullptr) : json(to.toStdString())}});
      emit editOps(OpList(ops), "Move to folder");
    });
    m.addAction("Move to part…", [this, id]() { emit partAction(id, "assign"); });
    for (const auto& f : lastDoc_["features"])
      if (QString::fromStdString(f.value("id", "")) == id && f.value("type", "") == "import" &&
          QString::fromStdString(f.value("file", "")).endsWith(".cad.json", Qt::CaseInsensitive)) {
        const QString source = it->data(0, SourceRole).toString();  // resolved from the open file's folder
        if (!source.isEmpty()) m.addAction("Open referenced model (edit it there)", [this, source]() { emit openPartFile(source); });
        else m.addAction("Open referenced model (edit it there)", [this, id]() { emit partAction(id, "open-source"); });
      }
  }
  m.addAction("New part", [this]() { emit partAction({}, "new"); });
  m.addAction("New sketch sheet", [this]() { emit newSheet(); });
  m.exec(e->globalPos());
}

// ── Property panel ────────────────────────────────────────────────────────────────

PropertyPanel::PropertyPanel(QWidget* parent) : QWidget(parent) {
  auto* lay = new QVBoxLayout(this);
  lay->setContentsMargins(10, 8, 10, 8);
  title_ = new QLabel(this);
  title_->setStyleSheet("font-weight: 600; font-size: 13px;");
  error_ = new QLabel(this);
  error_->setWordWrap(true);
  error_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  error_->setStyleSheet("background: rgba(217,83,79,.12); border: 1px solid rgba(217,83,79,.45); border-radius: 6px; padding: 6px;");
  fix_ = new QPushButton("Apply suggestion", this);
  fix_->setVisible(false);
  connect(fix_, &QPushButton::clicked, this, [this]() { if (!fixOp_.is_null()) emit editOps(OpList(std::vector<json>{fixOp_}), "Apply suggestion"); });
  repair_ = new QPushButton("Ask AI to fix", this);
  repair_->setObjectName("repairFeature");
  repair_->setToolTip("Preserve your requested values and ask AI to repair references or surrounding features");
  repair_->hide();
  connect(repair_, &QPushButton::clicked, this, [this]() { emit repairRequested(id_); });
  expressions_ = new QCheckBox("Expressions", this);
  expressions_->setObjectName("propertyExpressions");
  expressions_->setToolTip("Show and edit raw parameter expressions instead of evaluated numbers");
  connect(expressions_, &QCheckBox::toggled, this, [this](bool) {
    if (!feature_.is_object() || feature_.empty()) return;
    const json feature = feature_;
    const cad::FeatureStatus status = status_;
    const bool hasStatus = hasStatus_;
    const BuildPtr build = build_;
    showFeature(feature, hasStatus ? &status : nullptr, build);
  });
  form_ = new QWidget(this);
  rows_ = new QFormLayout(form_);
  rows_->setContentsMargins(0, 4, 0, 0);
  rows_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  lay->addWidget(title_);
  lay->addWidget(error_);
  lay->addWidget(fix_);
  lay->addWidget(repair_);
  lay->addWidget(expressions_);
  lay->addWidget(form_);
  lay->addStretch();
  clear();
}

void PropertyPanel::clear() {
  id_.clear();
  feature_.clear();
  build_.reset();
  hasStatus_ = false;
  title_->setText("Select a feature to edit it");
  error_->hide();
  fix_->hide();
  repair_->hide();
  while (rows_->rowCount()) rows_->removeRow(0);
}

void PropertyPanel::showFeature(const json& f, const cad::FeatureStatus* s, BuildPtr build) {
  clear();
  feature_ = f;
  build_ = std::move(build);
  if (s) { status_ = *s; hasStatus_ = true; }
  id_ = QString::fromStdString(f.value("id", ""));
  title_->setText(QString::fromStdString(f.value("name", f.value("id", ""))) + "   <span style='color:gray;font-weight:400'>" +
                  QString::fromStdString(f.value("type", "")) + " · " + id_ + "</span>");
  title_->setTextFormat(Qt::RichText);
  if (s && (!s->message.empty() || !s->warning.empty())) {
    QString text = QString::fromStdString(s->message.empty() ? "⚠ " + s->warning : s->message);
    if (!s->suggestion.empty()) text += "\n→ " + QString::fromStdString(s->suggestion);
    error_->setText(text);
    error_->show();
    if (s->status == "error") repair_->show();
    if (s->fix.is_object() && s->fix.contains("path")) {
      fixOp_ = {{"op", "set"}, {"id", id_.toStdString()}, {"path", s->fix["path"]}, {"value", s->fix["value"]}};
      fix_->setText("Apply suggestion: " + QString::fromStdString(s->fix["path"].get<std::string>()) + " = " + showValue(s->fix["value"]));
      fix_->show();
    }
  }
  for (auto it = f.begin(); it != f.end(); ++it) {
    if (it.key() == "id" || it.key() == "type" || it.key() == "name") continue;
    addRows(it.value(), QString::fromStdString(it.key()), 0);
  }
}

// Scalars get one field each; small objects/arrays are opened up one or two levels
// (entities.0.width), points ([x, y]) and deeper things stay as JSON text.
void PropertyPanel::addRows(const json& node, const QString& path, int depth) {
  bool point = node.is_array() && node.size() <= 3 && std::all_of(node.begin(), node.end(), [](const json& v) { return v.is_primitive(); });
  if ((node.is_object() || (node.is_array() && (!point || path.startsWith("points.") || path.startsWith("entities.") || std::any_of(node.begin(),node.end(),[](const json& v){return v.is_string();})))) && depth < 5 && !node.empty()) {
    for (auto it = node.begin(); it != node.end(); ++it) {
      QString key = node.is_array() ? QString::number(std::distance(node.begin(), it)) : QString::fromStdString(it.key());
      addRows(it.value(), path + "." + key, depth + 1);
    }
    return;
  }
  double evaluated = 0;
  bool numeric=node.is_number();
  if (build_ && node.is_string()) try {
    evaluated=cad::evalValue(node,build_->paramsOf(id_.toStdString()),"dimension");
    numeric=true;
  } catch (...) {}

  auto* edit = new QLineEdit(numeric && node.is_string() && !expressions_->isChecked() ?
      QString::number(evaluated,'g',12) : showValue(node),form_);
  edit->setObjectName("property:" + path);
  if (numeric && node.is_string()) {
    edit->setReadOnly(true);
    auto* action=edit->addAction(theme::icon("equations"),QLineEdit::TrailingPosition);
    action->setToolTip("Modify linked dimension · "+showValue(node));
    connect(action,&QAction::triggered,this,[this,path,edit] { emit modifyRequested(id_,path,edit->mapToGlobal(QPoint())); });
  }
  QString original = edit->text();
  std::string sid = id_.toStdString(), spath = path.toStdString();
  connect(edit, &QLineEdit::editingFinished, this, [this, edit, original, sid, spath, numeric]() {
    if (edit->isReadOnly() || edit->text() == original) return;
    json value;
    if (numeric && !expressions_->isChecked()) {
      bool ok = false;
      const double number = edit->text().trimmed().toDouble(&ok);
      if (!ok || !std::isfinite(number)) { edit->setToolTip("Enter a number, or turn on Expressions"); return; }
      value = number;
    } else {
      value = parseTyped(edit->text());
    }
    emit editOps({{{"op", "set"}, {"id", sid}, {"path", spath}, {"value", value}}}, "Edit " + QString::fromStdString(spath));
  });
  QString label = path;
  label.replace(".", " › ");
  rows_->addRow(label, edit);
}

// ── Parameters ────────────────────────────────────────────────────────────────────

ParamsPanel::ParamsPanel(QWidget* parent) : QWidget(parent) {
  auto* lay = new QVBoxLayout(this);
  lay->setContentsMargins(6, 6, 6, 6);
  table_ = new QTableWidget(0, 3, this);
  table_->setHorizontalHeaderLabels({"Name", "Value or expression", "="});
  table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  table_->verticalHeader()->hide();
  table_->setToolTip("Double-click to modify · Right-click for visibility, rename and flex options");
  auto* add = new QPushButton("+ Parameter", this);
  lay->addWidget(table_);
  lay->addWidget(add);
  connect(add, &QPushButton::clicked, this, [this]() {
    bool ok = false;
    QString name = QInputDialog::getText(this, "New parameter", "Name (letters, digits, _):", QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (!QRegularExpression("^[A-Za-z_][A-Za-z0-9_]*$").match(name).hasMatch() || name=="pi" ||
        doc_.value("parameters",json::object()).contains(name.toStdString())) {
      QMessageBox::warning(this,"New parameter","Choose an unused parameter identifier.");
      return;
    }
    emit editOps({{{"op", "param"}, {"name", name.toStdString()}, {"value", 10}}}, "Add parameter");
  });
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  connect(table_,&QTableWidget::cellDoubleClicked,this,[this](int row,int) {
    emit parameterRequested(table_->item(row,0)->text());
  });
  table_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(table_, &QWidget::customContextMenuRequested, this, [this](const QPoint& p) {
    int row = table_->rowAt(p.y());
    if (row < 0) return;
    const QString label = table_->item(row, 0)->text();
    QMenu m(this);
    m.addAction("Modify…",[this,label]{emit parameterRequested(label);});
    auto design=doc_.value("design",json::object());
    const auto key=label.toStdString();
    const auto info=design.value("parameters",json::object()).value(key,json::object());
    const bool shown=info.value("show",parseTyped(table_->item(row,1)->text()).is_number());
    m.addAction(shown?"Hide from Design Parameters":"Show in Design Parameters",[this,design,key,shown]() mutable {
      design["parameters"][key]["show"]=!shown;
      emit editOps({{{"op","meta"},{"key","design"},{"value",design}}},"Organize design parameters");
    });
    const bool fixed=info.value("fixed",false);
    m.addAction(fixed?"Include in automatic flex":"Keep fixed during flex",[this,design,key,fixed]() mutable {
      design["parameters"][key]["fixed"]=!fixed;
      emit editOps({{{"op","meta"},{"key","design"},{"value",design}}},"Set flex behavior");
    });
    m.addAction("Design settings…",[this,design,key,info]() mutable {
      QDialog dialog(this);
      dialog.setWindowTitle("Design settings · "+QString::fromStdString(key));
      auto* form=new QFormLayout(&dialog);
      auto* label=new QLineEdit(QString::fromStdString(info.value("label","")));
      label->setPlaceholderText(QString::fromStdString(key));
      auto* unit=new QLineEdit(QString::fromStdString(info.value("unit","")));
      unit->setPlaceholderText("mm, ° or blank");
      auto* low=new QLineEdit;
      auto* high=new QLineEdit;
      if (info.contains("range")) {
        low->setText(QString::number(info["range"][0].get<double>(),'g',16));
        high->setText(QString::number(info["range"][1].get<double>(),'g',16));
      }
      auto* integer=new QCheckBox("Whole numbers for flex");
      integer->setChecked(info.value("integer",false));
      form->addRow("Display name",label);
      form->addRow("Unit label",unit);
      form->addRow("Flex minimum",low);
      form->addRow("Flex maximum",high);
      form->addRow(integer);
      auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
      form->addRow(buttons);
      connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
      connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
      auto& meta=design["parameters"][key];
      if (meta.is_null()) meta=json::object();
      while (dialog.exec()==QDialog::Accepted) {
        if (low->text().isEmpty() && high->text().isEmpty()) meta.erase("range");
        else {
          bool ok1=false,ok2=false;
          double a=low->text().toDouble(&ok1), b=high->text().toDouble(&ok2);
          if (!ok1 || !ok2 || !std::isfinite(a) || !std::isfinite(b) || a>b ||
              (integer->isChecked() && (a!=std::round(a) || b!=std::round(b)))) {
            QMessageBox::warning(this,"Flex range","Enter two ordered limits or leave both blank. Check whole numbers.");
            continue;
          }
          meta["range"]={a,b};
        }
        if (label->text().trimmed().isEmpty()) meta.erase("label");
        else meta["label"]=label->text().trimmed().toStdString();
        meta["unit"]=unit->text().trimmed().toStdString();
        meta["integer"]=integer->isChecked();
        emit editOps({{{"op","meta"},{"key","design"},{"value",design}}},"Edit design settings");
        break;
      }
    });
    m.addAction("Rename parameter…",[this,label] {
      const int dot=label.lastIndexOf('.');
      const auto old=label.mid(dot+1);
      const auto next=QInputDialog::getText(this,"Rename parameter","New name",QLineEdit::Normal,old).trimmed();
      if (next.isEmpty() || next==old) return;
      try {
        auto ops=cad::renameParameter(doc_,dot<0?"":label.left(dot).toStdString(),old.toStdString(),next.toStdString());
        emit editOps(OpList(ops),"Rename "+label);
      } catch (const std::exception& e) { QMessageBox::warning(this,"Rename parameter",e.what()); }
    });
    m.addAction("Delete parameter", [this, label]() {
      if (QMessageBox::question(this,"Delete parameter","Remove "+label+"? Dependent features may fail.",
          QMessageBox::Yes|QMessageBox::No,QMessageBox::No)==QMessageBox::Yes)
        emit editOps({paramOp(label, nullptr)}, "Delete parameter");
    });
    m.exec(table_->viewport()->mapToGlobal(p));
  });
}

// A row is "name" (shared) or "part.name" (a part's own parameter).
json ParamsPanel::paramOp(const QString& label, const json& value) {
  const int dot = label.lastIndexOf('.');
  json op = {{"op", "param"}, {"name", (dot < 0 ? label : label.mid(dot + 1)).toStdString()}, {"value", value}};
  if (dot >= 0) op["part"] = label.left(dot).toStdString();
  return op;
}

void ParamsPanel::refresh(const json& doc, BuildPtr build) {
  doc_=doc;
  refreshing_ = true;
  table_->setRowCount(0);
  auto addRow = [&](const QString& label, const json& value, const std::map<std::string, double>* values, const std::string& name,
                    const QString& tip) {
    int r = table_->rowCount();
    table_->insertRow(r);
    auto* item = new QTableWidgetItem(label);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    item->setToolTip(tip);
    table_->setItem(r, 0, item);
    table_->setItem(r, 1, new QTableWidgetItem(showValue(value)));
    QString val;
    if (values) {
      auto p = values->find(name);
      if (p != values->end()) val = QString::number(p->second, 'g', 8);
    }
    auto* v = new QTableWidgetItem(val);
    v->setFlags(v->flags() & ~Qt::ItemIsEditable);
    v->setForeground(QColor("#9a9993"));
    table_->setItem(r, 2, v);
  };
  // Shared parameters, with the parts each one affects.
  std::map<std::string, std::set<std::string>> users;
  auto shared=doc.value("parameters",json::object());
  try {
    const auto active=cad::parseDocument(doc.dump());
    users = cad::parameterUsers(active);
    shared = active.parameters;
  } catch (const std::exception&) {
  }
  if (doc.contains("parameters")) {
    const auto cfg=doc.value("configuration",json());
    for (auto it = shared.begin(); it != shared.end(); ++it) {
      QString tip;
      if (users.count(it.key())) {
        QStringList parts;
        for (const auto& p : users[it.key()]) parts << QString::fromStdString(p);
        tip = parts.isEmpty() ? "Shared; no part uses it" : "Shared; changing it affects: " + parts.join(", ");
      }
      if (!doc["parameters"].contains(it.key()) || doc["parameters"][it.key()]!=it.value())
        tip+=" · Active configuration "+showValue(cfg);
      addRow(QString::fromStdString(it.key()), it.value(), build ? &build->params : nullptr, it.key(), tip);
    }
  }
  // Each part's own parameters, as part.name.
  for (const auto& part : doc.value("parts", json::array())) {
    if (!part.contains("parameters") || !part["parameters"].is_object()) continue;
    const std::string pid = part.value("id", "");
    const std::map<std::string, double>* values = nullptr;
    if (build) {
      auto it = build->partParams.find(pid);
      if (it != build->partParams.end()) values = &it->second;
    }
    for (auto it = part["parameters"].begin(); it != part["parameters"].end(); ++it)
      addRow(QString::fromStdString(pid + "." + it.key()), it.value(), values, it.key(),
             "Only part " + QString::fromStdString(part.value("name", pid)) + " sees it");
  }
  refreshing_ = false;
}

// ── Assembly parts: hover from the 3D view, hidden / see-through ──────────────────


void FeatureTree::setHoverPart(const QString& id) {
  // Changing row data fires itemChanged, which would otherwise look like a rename.
  const bool was = refreshing_;
  refreshing_ = true;
  for (int i = 0; i < topLevelItemCount(); ++i) {
    QTreeWidgetItem* it = topLevelItem(i);
    if (it->data(0, KindRole).toString() != "part") continue;
    const bool on = !id.isEmpty() && it->data(0, IdRole).toString() == id;
    if (it->data(0, HoverPartRole).toBool() != on) it->setData(0, HoverPartRole, on);
  }
  refreshing_ = was;
}

void FeatureTree::setPartStates(const QSet<QString>& hidden, const QSet<QString>& transparent) {
  // Changing row data fires itemChanged, which would otherwise look like a rename.
  const bool was = refreshing_;
  refreshing_ = true;
  hiddenParts_ = hidden;
  transparentParts_ = transparent;
  for (int i = 0; i < topLevelItemCount(); ++i) {
    QTreeWidgetItem* it = topLevelItem(i);
    if (it->data(0, KindRole).toString() != "part") continue;
    const QString pid = it->data(0, IdRole).toString();
    if (!it->data(0, BaseTypeRole).isValid()) it->setData(0, BaseTypeRole, it->data(0, TypeRole));
    it->setData(0, TypeRole, hidden.contains(pid) ? QVariant("hidden") : transparent.contains(pid) ? QVariant("see-through") : it->data(0, BaseTypeRole));
    it->setForeground(0, hidden.contains(pid) ? palette().color(QPalette::Disabled, QPalette::Text) : QBrush());
  }
  refreshing_ = was;
}
