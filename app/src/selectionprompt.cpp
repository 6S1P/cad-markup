#include "selectionprompt.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QShortcut>
#include <QVBoxLayout>

#include <algorithm>

SelectionPrompt::SelectionPrompt(QWidget* parent) : QWidget(parent) {
  lay_ = new QVBoxLayout(this);
  lay_->setContentsMargins(10, 8, 10, 8);
  lay_->setSpacing(8);
  auto* head = new QHBoxLayout;
  ok_ = new QPushButton("✓", this);
  ok_->setObjectName("promptOk");
  ok_->setProperty("primary", true);
  ok_->setFixedWidth(36);
  ok_->setToolTip("Continue with the selection (Enter)");
  auto* cancel = new QPushButton("✕", this);
  cancel->setObjectName("promptCancel");
  cancel->setFixedWidth(36);
  cancel->setToolTip("Cancel (Esc)");
  head->addWidget(ok_);
  head->addWidget(cancel);
  head->addStretch(1);
  lay_->addLayout(head);
  title_ = new QLabel(this);
  title_->setWordWrap(true);
  title_->setStyleSheet("font-weight: 600; font-size: 14px; padding: 2px 0;");
  lay_->addWidget(title_);
  text_ = new QLabel(this);
  text_->setObjectName("promptText");
  text_->setWordWrap(true);
  text_->setStyleSheet("background: rgba(66,133,244,.10); border: 1px solid rgba(66,133,244,.40); border-radius: 6px; padding: 6px;");
  lay_->addWidget(text_);
  lay_->addStretch(1);
  connect(ok_, &QPushButton::clicked, this, [this]() {
    if (ok_->isEnabled()) emit accepted(command_, chosen());
  });
  connect(cancel, &QPushButton::clicked, this, &SelectionPrompt::cancelled);
  auto* enter = new QShortcut(QKeySequence(Qt::Key_Return), this);
  enter->setContext(Qt::WidgetWithChildrenShortcut);
  connect(enter, &QShortcut::activated, ok_, &QPushButton::click);
  auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
  esc->setContext(Qt::WidgetWithChildrenShortcut);
  connect(esc, &QShortcut::activated, this, &SelectionPrompt::cancelled);
}

void SelectionPrompt::show(const QString& command, const QString& title, const QString& text, const QList<Slot>& fields, int minimum) {
  command_ = command;
  minimum_ = minimum;
  title_->setText(title);
  text_->setText(text);
  inputs_.clear();
  delete body_;
  body_ = new QWidget(this);
  auto* form = new QFormLayout(body_);
  form->setContentsMargins(0, 0, 0, 0);
  form->setRowWrapPolicy(QFormLayout::WrapAllRows);  // label above its box: the panel is narrow
  for (const Slot& field : fields) {
    if (field.choices.isEmpty()) {
      auto* none = new QLabel("Nothing in the model can be used for this yet.", body_);
      none->setObjectName("panelHint");
      none->setWordWrap(true);
      form->addRow(field.label, none);
      inputs_ << none;
      continue;
    }
    if (field.many) {
      auto* list = new QListWidget(body_);
      for (const Choice& c : field.choices) {
        auto* item = new QListWidgetItem(c.label, list);
        item->setData(Qt::UserRole, c.id);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
      }
      list->setFixedHeight(std::min(220, 8 + 22 * int(field.choices.size())));
      connect(list, &QListWidget::itemChanged, this, &SelectionPrompt::updateOk);
      form->addRow(field.label, list);
      inputs_ << list;
    } else {
      auto* combo = new QComboBox(body_);
      for (const Choice& c : field.choices) combo->addItem(c.label, c.id);
      const int index = field.defaultIndex >= 0 && field.defaultIndex < combo->count() ? field.defaultIndex : combo->count() - 1;
      combo->setCurrentIndex(index);
      connect(combo, &QComboBox::currentIndexChanged, this, &SelectionPrompt::updateOk);
      form->addRow(field.label, combo);
      inputs_ << combo;
    }
  }
  lay_->insertWidget(3, body_);
  ok_->setVisible(!fields.isEmpty());
  updateOk();
  QWidget::show();
}

QString SelectionPrompt::title() const { return title_->text(); }
QString SelectionPrompt::text() const { return text_->text(); }

QStringList SelectionPrompt::chosen() const {
  QStringList ids;
  for (QWidget* w : inputs_) {
    if (auto* combo = qobject_cast<QComboBox*>(w)) {
      if (combo->currentIndex() >= 0) ids << combo->currentData().toString();
    } else if (auto* list = qobject_cast<QListWidget*>(w)) {
      for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->checkState() == Qt::Checked) ids << list->item(i)->data(Qt::UserRole).toString();
    }
  }
  return ids;
}

void SelectionPrompt::updateOk() {
  const QStringList ids = chosen();
  // Two drop-downs (sweep: profile and path) must not name the same sketch.
  const bool distinct = QSet<QString>(ids.begin(), ids.end()).size() == ids.size();
  ok_->setEnabled(ids.size() >= minimum_ && distinct);
  ok_->setToolTip(!distinct ? "Pick two different sketches" : ids.size() < minimum_ ? QString("Pick at least %1").arg(minimum_) : "Continue (Enter)");
}
