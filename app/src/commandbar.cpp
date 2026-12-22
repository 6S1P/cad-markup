#include "commandbar.h"

#include <QButtonGroup>
#include <QHBoxLayout>
#include <QMenu>
#include <QSet>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "theme.h"

namespace {
const char* kStyle =
      "#commandBar { background: {panel}; border-bottom: 1px solid {line}; }"
      "#commandBar QToolButton#cmd { border: 1px solid transparent; border-radius: 6px; padding: 3px 4px 2px 4px;"
      "  color: {text}; font-size: 11px; min-width: 52px; }"
      "#commandBar QToolButton#cmd:hover { background: {text6}; border-color: {line}; }"
      "#commandBar QToolButton#cmd:checked { background: {accent}; color: {accentInk}; border-color: {accent}; }"
      "#commandBar QToolButton#cmd:disabled { color: {muted}; }"
      "#commandBar QToolButton#cmd::menu-indicator { subcontrol-position: bottom right; width: 8px; }"
      "#commandBar QToolButton#cmdTab { border: none; border-bottom: 2px solid transparent; padding: 3px 12px;"
      "  color: {muted}; font-size: 12px; }"
      "#commandBar QToolButton#cmdTab:checked { color: {text}; border-bottom-color: {accent}; font-weight: 600; }"
      "#commandBar QFrame#cmdSep { background: {line}; }";
}  // namespace

CommandBar::CommandBar(QWidget* parent) : QWidget(parent) {
  setObjectName("commandBar");
  setAttribute(Qt::WA_StyledBackground);
  setStyleSheet(theme::css(kStyle));

  auto* v = new QVBoxLayout(this);
  v->setContentsMargins(8, 4, 8, 0);
  v->setSpacing(2);
  pages_ = new QStackedWidget(this);
  v->addWidget(pages_);
  auto* tabs = new QWidget(this);
  tabsLayout_ = new QHBoxLayout(tabs);
  tabsLayout_->setContentsMargins(0, 0, 0, 0);
  tabsLayout_->setSpacing(0);
  tabsLayout_->addStretch(1);
  v->addWidget(tabs);
  tabGroup_ = new QButtonGroup(this);
  tabGroup_->setExclusive(true);
}

void CommandBar::addTab(const QString& name) {
  if (pageOf_.contains(name)) return;
  auto* page = new QWidget(pages_);
  auto* row = new QHBoxLayout(page);
  row->setContentsMargins(0, 2, 0, 2);
  row->setSpacing(2);
  row->addStretch(1);
  pages_->addWidget(page);
  pageOf_[name] = page;
  rowOf_[name] = row;
  auto* tab = new QToolButton(this);
  tab->setObjectName("cmdTab");
  tab->setText(name);
  tab->setCheckable(true);
  tab->setCursor(Qt::PointingHandCursor);
  tabGroup_->addButton(tab);
  tabsLayout_->insertWidget(tabsLayout_->count() - 1, tab);
  tabButtons_[name] = tab;
  connect(tab, &QToolButton::clicked, this, [this, name]() { setCurrentTab(name); });
  if (tabButtons_.size() == 1) setCurrentTab(name);
}

QToolButton* CommandBar::makeButton(QWidget* parent, const Command& c) {
  auto* b = new QToolButton(parent);
  b->setObjectName("cmd");
  b->setText(c.text);
  b->setToolTip(c.tip.isEmpty() ? c.text : "<b>" + c.text.toHtmlEscaped() + "</b><br>" + c.tip.toHtmlEscaped());
  b->setIcon(theme::icon(c.icon));
  b->setIconSize(QSize(24, 24));
  b->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
  b->setCursor(Qt::PointingHandCursor);
  b->setProperty("command", c.id);
  icons_ << qMakePair(QPointer<QToolButton>(b), c.icon);
  return b;
}

QToolButton* CommandBar::addCommand(const QString& tab, const Command& c) {
  addTab(tab);
  QHBoxLayout* row = rowOf_[tab];
  auto* b = makeButton(pageOf_[tab], c);
  row->insertWidget(row->count() - 1, b);
  buttons_[c.id] = b;
  commands_[tab] << c;
  const QString id = c.id;
  connect(b, &QToolButton::clicked, this, [this, id]() { emit triggered(id); });
  return b;
}

QToolButton* CommandBar::addMenu(const QString& tab, const Command& head, const QList<Command>& items) {
  addTab(tab);
  QHBoxLayout* row = rowOf_[tab];
  auto* b = makeButton(pageOf_[tab], head);
  // As in SolidWorks: the button runs the last item used (at first the first one); its arrow
  // opens the list.
  b->setPopupMode(QToolButton::MenuButtonPopup);
  if (!items.isEmpty()) b->setProperty("defaultId", items.first().id);
  connect(b, &QToolButton::clicked, this, [this, b]() {
    const QString id = b->property("defaultId").toString();
    if (!id.isEmpty()) emit triggered(id);
  });
  auto* menu = new QMenu(b);
  for (const Command& c : items) {
    if (c.id.startsWith("sk-")) buttons_[c.id] = b;
    QAction* a = menu->addAction(theme::icon(c.icon), c.text);
    a->setToolTip(c.tip);
    const QString id = c.id;
    connect(a, &QAction::triggered, this, [this, b, id]() {
      b->setProperty("defaultId", id);
      emit triggered(id);
    });
    commands_[tab] << c;
  }
  b->setMenu(menu);
  row->insertWidget(row->count() - 1, b);
  buttons_[head.id] = b;
  return b;
}

void CommandBar::addSeparator(const QString& tab) {
  addTab(tab);
  auto* sep = new QFrame(pageOf_[tab]);
  sep->setObjectName("cmdSep");
  sep->setFixedWidth(1);
  sep->setMinimumHeight(36);
  QHBoxLayout* row = rowOf_[tab];
  row->insertSpacing(row->count() - 1, 4);
  row->insertWidget(row->count() - 1, sep);
  row->insertSpacing(row->count() - 1, 4);
}

void CommandBar::setFullTools(bool full, bool sketchEditing) {
  // Keep commands registered for shortcuts and the full ribbon. Sketch edits
  // still need their tools and Exit even when started from the tree.
  tabButtons_["Features"]->setVisible(full);
  tabButtons_["Sketch"]->setVisible(full || sketchEditing);
  static const QSet<QString> review = {"motion", "explode", "isolate", "interference",
                                       "measure", "section", "xray", "live-fea", "mass-properties", "whats-wrong"};
  for (const auto& tab : {QString("Assembly"), QString("Evaluate")}) {
    auto* page = pageOf_[tab];
    for (auto it = buttons_.cbegin(); it != buttons_.cend(); ++it)
      if (page->isAncestorOf(it.value())) it.value()->setVisible(full || review.contains(it.key()));
    for (auto* sep : page->findChildren<QFrame*>("cmdSep")) sep->setVisible(full);
  }
  if (tabButtons_[currentTab()]->isHidden()) setCurrentTab("Markup");
}

void CommandBar::setCurrentTab(const QString& name) {
  if (!pageOf_.contains(name)) return;
  if (tabButtons_[name]->isHidden()) return;
  const bool changed = pages_->currentWidget() != pageOf_[name];
  pages_->setCurrentWidget(pageOf_[name]);
  tabButtons_[name]->setChecked(true);
  if (changed) emit tabChanged(name);
}

QString CommandBar::currentTab() const { return pageOf_.key(pages_->currentWidget()); }

QToolButton* CommandBar::tabButtonFor(const QString& id) const {
  QToolButton* b = button(id);
  for (auto it = pageOf_.begin(); b && it != pageOf_.end(); ++it)
    if (it.value()->isAncestorOf(b)) return tabButtons_.value(it.key());
  return nullptr;
}

QList<CommandBar::Command> CommandBar::commands(const QString& tab) const { return commands_.value(tab); }

const CommandBar::Command* CommandBar::command(const QString& id) const {
  for (const auto& list : commands_)
    for (const Command& c : list)
      if (c.id == id) return &c;
  return nullptr;
}

void CommandBar::setChecked(const QString& id, bool checked) {
  if (QToolButton* b = buttons_.value(id)) {
    b->setCheckable(checked || b->isCheckable());
    b->setChecked(checked);
  }
}

void CommandBar::refreshIcons() {
  setStyleSheet(theme::css(kStyle));  // the theme changed
  for (auto& [b, name] : icons_)
    if (b) b->setIcon(theme::icon(name));
}
