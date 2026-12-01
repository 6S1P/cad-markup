#include "panels.h"

#include <QContextMenuEvent>
#include <QDropEvent>
#include <QHeaderView>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QToolButton>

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

// ── Feature tree ──────────────────────────────────────────────────────────────────

FeatureTree::FeatureTree(QWidget* parent) : QTreeWidget(parent) {
  setHeaderHidden(true);
  setRootIsDecorated(false);
  setSelectionMode(QAbstractItemView::ExtendedSelection);
  setDragDropMode(QAbstractItemView::InternalMove);
  setDefaultDropAction(Qt::MoveAction);
  setEditTriggers(QAbstractItemView::EditKeyPressed | QAbstractItemView::SelectedClicked);
  setIconSize(QSize(16, 16));
  connect(this, &QTreeWidget::itemSelectionChanged, this, [this]() {
    if (!refreshing_) emit selectionIds(selectedIds());
  });
  connect(this, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* it, int) {
    if (refreshing_) return;
    QString id = it->data(0, Qt::UserRole).toString();
    if (id.isEmpty()) return;
    QString name = it->text(0).trimmed();
    if (name.isEmpty()) return;
    emit editOps({{{"op", "set"}, {"id", id.toStdString()}, {"path", "name"}, {"value", name.toStdString()}}}, "Rename");
  });
}

void FeatureTree::refresh(const json& doc, BuildPtr build, const QSet<QString>& aiChanged) {
  refreshing_ = true;
  QStringList keep = selectedIds();
  clear();
  std::string rollback = doc.value("rollback", "");
  bool past = false;
  for (const auto& f : doc["features"]) {
    QString id = QString::fromStdString(f.value("id", ""));
    QString name = QString::fromStdString(f.value("name", f.value("id", "")));
    QString type = QString::fromStdString(f.value("type", ""));
    auto* it = new QTreeWidgetItem(this);
    it->setText(0, name);
    it->setData(0, Qt::UserRole, id);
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
    it->setIcon(0, statusIcon(status, aiChanged.contains(id)));
    it->setToolTip(0, tip);
    if (past || status == "skipped") it->setForeground(0, palette().color(QPalette::Disabled, QPalette::Text));
    if (aiChanged.contains(id)) { QFont fo = it->font(0); fo.setBold(true); it->setFont(0, fo); }
    if (keep.contains(id)) it->setSelected(true);
    if (!rollback.empty() && f.value("id", "") == rollback) {
      auto* bar = new QTreeWidgetItem(this);
      bar->setText(0, "── Rollback ──  (right-click a feature to move it)");
      bar->setForeground(0, QColor("#d9774b"));
      bar->setFlags(Qt::ItemIsEnabled);
      past = true;
    }
  }
  refreshing_ = false;
}

void FeatureTree::selectIds(const QStringList& ids) {
  refreshing_ = true;
  clearSelection();
  for (int i = 0; i < topLevelItemCount(); ++i) {
    auto* it = topLevelItem(i);
    if (ids.contains(it->data(0, Qt::UserRole).toString())) { it->setSelected(true); scrollToItem(it); }
  }
  refreshing_ = false;
}

QStringList FeatureTree::selectedIds() const {
  QStringList out;
  for (auto* it : selectedItems()) {
    QString id = it->data(0, Qt::UserRole).toString();
    if (!id.isEmpty()) out << id;
  }
  return out;
}

void FeatureTree::dropEvent(QDropEvent* e) {
  QStringList before;
  for (int i = 0; i < topLevelItemCount(); ++i) before << topLevelItem(i)->data(0, Qt::UserRole).toString();
  QString moved = currentItem() ? currentItem()->data(0, Qt::UserRole).toString() : QString();
  QTreeWidget::dropEvent(e);
  if (moved.isEmpty()) return;
  QString after;
  bool found = false;
  for (int i = 0; i < topLevelItemCount(); ++i) {
    QString id = topLevelItem(i)->data(0, Qt::UserRole).toString();
    if (id == moved) { found = true; break; }
    if (!id.isEmpty()) after = id;
  }
  if (!found) return;
  json op = {{"op", "move"}, {"id", moved.toStdString()}};
  op["after"] = after.isEmpty() ? json(nullptr) : json(after.toStdString());
  emit editOps(OpList(std::vector<json>{op}), "Reorder");  // the engine checks the order; the tree refreshes either way
}

void FeatureTree::contextMenuEvent(QContextMenuEvent* e) {
  auto* it = itemAt(e->pos());
  QString id = it ? it->data(0, Qt::UserRole).toString() : QString();
  QMenu m(this);
  if (!id.isEmpty()) {
    std::string sid = id.toStdString();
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
  form_ = new QWidget(this);
  rows_ = new QFormLayout(form_);
  rows_->setContentsMargins(0, 4, 0, 0);
  rows_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  lay->addWidget(title_);
  lay->addWidget(error_);
  lay->addWidget(fix_);
  lay->addWidget(form_);
  lay->addStretch();
  clear();
}

void PropertyPanel::clear() {
  id_.clear();
  title_->setText("Select a feature to edit it");
  error_->hide();
  fix_->hide();
  while (rows_->rowCount()) rows_->removeRow(0);
}

void PropertyPanel::showFeature(const json& f, const cad::FeatureStatus* s) {
  clear();
  id_ = QString::fromStdString(f.value("id", ""));
  title_->setText(QString::fromStdString(f.value("name", f.value("id", ""))) + "   <span style='color:gray;font-weight:400'>" +
                  QString::fromStdString(f.value("type", "")) + " · " + id_ + "</span>");
  title_->setTextFormat(Qt::RichText);
  if (s && (!s->message.empty() || !s->warning.empty())) {
    QString text = QString::fromStdString(s->message.empty() ? "⚠ " + s->warning : s->message);
    if (!s->suggestion.empty()) text += "\n→ " + QString::fromStdString(s->suggestion);
    error_->setText(text);
    error_->show();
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
  if ((node.is_object() || (node.is_array() && !point)) && depth < 3 && !node.empty()) {
    for (auto it = node.begin(); it != node.end(); ++it) {
      QString key = node.is_array() ? QString::number(std::distance(node.begin(), it)) : QString::fromStdString(it.key());
      addRows(it.value(), path + "." + key, depth + 1);
    }
    return;
  }
  auto* edit = new QLineEdit(showValue(node), form_);
  QString original = edit->text();
  std::string sid = id_.toStdString(), spath = path.toStdString();
  connect(edit, &QLineEdit::editingFinished, this, [this, edit, original, sid, spath]() {
    if (edit->text() == original) return;
    emit editOps({{{"op", "set"}, {"id", sid}, {"path", spath}, {"value", parseTyped(edit->text())}}}, "Edit " + QString::fromStdString(spath));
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
  auto* add = new QPushButton("+ Parameter", this);
  lay->addWidget(table_);
  lay->addWidget(add);
  connect(add, &QPushButton::clicked, this, [this]() {
    bool ok = false;
    QString name = QInputDialog::getText(this, "New parameter", "Name (letters, digits, _):", QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    emit editOps({{{"op", "param"}, {"name", name.toStdString()}, {"value", 10}}}, "Add parameter");
  });
  connect(table_, &QTableWidget::cellChanged, this, [this](int row, int col) {
    if (refreshing_ || col != 1) return;
    std::string name = table_->item(row, 0)->text().toStdString();
    emit editOps({{{"op", "param"}, {"name", name}, {"value", parseTyped(table_->item(row, 1)->text())}}}, "Edit parameter " + QString::fromStdString(name));
  });
  table_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(table_, &QWidget::customContextMenuRequested, this, [this](const QPoint& p) {
    int row = table_->rowAt(p.y());
    if (row < 0) return;
    std::string name = table_->item(row, 0)->text().toStdString();
    QMenu m(this);
    m.addAction("Delete parameter", [this, name]() { emit editOps({{{"op", "param"}, {"name", name}, {"value", nullptr}}}, "Delete parameter"); });
    m.exec(table_->viewport()->mapToGlobal(p));
  });
}

void ParamsPanel::refresh(const json& doc, BuildPtr build) {
  refreshing_ = true;
  table_->setRowCount(0);
  if (doc.contains("parameters")) {
    for (auto it = doc["parameters"].begin(); it != doc["parameters"].end(); ++it) {
      int r = table_->rowCount();
      table_->insertRow(r);
      auto* name = new QTableWidgetItem(QString::fromStdString(it.key()));
      name->setFlags(name->flags() & ~Qt::ItemIsEditable);
      table_->setItem(r, 0, name);
      table_->setItem(r, 1, new QTableWidgetItem(showValue(it.value())));
      QString val;
      if (build) {
        auto p = build->params.find(it.key());
        if (p != build->params.end()) val = QString::number(p->second, 'g', 8);
      }
      auto* v = new QTableWidgetItem(val);
      v->setFlags(v->flags() & ~Qt::ItemIsEditable);
      v->setForeground(QColor("#9a9993"));
      table_->setItem(r, 2, v);
    }
  }
  refreshing_ = false;
}
