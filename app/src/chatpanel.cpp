#include "chatpanel.h"

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMessageBox>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QUuid>

#include "mainwindow.h"
#include "relay.h"
#include "viewer.h"

using cad::json;

ChatPanel::ChatPanel(MainWindow* win, Relay* relay) : QWidget(win), win_(win), relay_(relay) {
  auto* lay = new QVBoxLayout(this);
  lay->setContentsMargins(8, 8, 8, 8);
  lay->setSpacing(6);

  auto* head = new QHBoxLayout;
  sessions_ = new QComboBox(this);
  sessions_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  sessions_->setMinimumContentsLength(12);
  newBtn_ = new QPushButton("+ New", this);
  newBtn_->setToolTip("Start a new Claude session (uses your Claude login)");
  auto* help = new QToolButton(this);
  help->setText("⋯");
  help->setToolTip("Connect a Claude session / continue in Claude");
  head->addWidget(sessions_, 1);
  head->addWidget(newBtn_);
  head->addWidget(help);
  lay->addLayout(head);
  status_ = new QLabel(this);
  status_->setStyleSheet("color: #9a9993; font-size: 11px;");
  status_->setWordWrap(true);
  lay->addWidget(status_);

  pages_ = new QStackedWidget(this);
  lay->addWidget(pages_, 1);

  selection_ = new QLabel(this);
  selection_->setWordWrap(true);
  selection_->setStyleSheet("color: #d9774b; font-size: 11px;");
  selection_->hide();
  lay->addWidget(selection_);
  input_ = new QPlainTextEdit(this);
  input_->setPlaceholderText("Ask Claude… e.g. “make this boss 10 mm” or “add M3 holes in the corners”");
  input_->setFixedHeight(72);
  input_->installEventFilter(this);
  lay->addWidget(input_);
  auto* row = new QHBoxLayout;
  auto* hint = new QLabel("Enter to send · Shift+Enter new line", this);
  hint->setStyleSheet("color: #9a9993; font-size: 11px;");
  stopBtn_ = new QPushButton("Stop", this);
  stopBtn_->hide();
  sendBtn_ = new QPushButton("Send", this);
  sendBtn_->setDefault(true);
  row->addWidget(hint, 1);
  row->addWidget(stopBtn_);
  row->addWidget(sendBtn_);
  lay->addLayout(row);

  connect(sendBtn_, &QPushButton::clicked, this, &ChatPanel::send);
  connect(newBtn_, &QPushButton::clicked, this, [this]() {
    ClaudeProcess* p = newAppSession();
    sessions_->setCurrentIndex(sessions_->findData(p->id()));
    input_->setFocus();
  });
  connect(help, &QToolButton::clicked, this, &ChatPanel::showConnectHelp);
  connect(stopBtn_, &QPushButton::clicked, this, [this]() { if (auto* a = app(current())) a->interrupt(); });
  connect(sessions_, &QComboBox::currentIndexChanged, this, [this]() {
    QString id = current();
    if (!id.isEmpty()) pages_->setCurrentWidget(page(id).scroll);
    refreshSessions();
  });
  connect(relay_, &Relay::sessionsChanged, this, &ChatPanel::refreshSessions);
  // Follow the session that is talking, unless the user is in the middle of typing.
  auto follow = [this](const QString& sid) {
    int i = sessions_->findData(sid);
    if (i >= 0 && i != sessions_->currentIndex() && input_->toPlainText().isEmpty()) sessions_->setCurrentIndex(i);
  };
  connect(relay_, &Relay::reply, this, [this, follow](const QString& sid, const QString& text) { follow(sid); bubble(sid, text, false); });
  connect(relay_, &Relay::step, this, [this](const QString& sid, const QString& text, bool err) {
    if (!app(sid) || err) addStep(sid, text, err);  // app sessions show their own tool steps
  });
  connect(relay_, &Relay::edited, this, [this, follow](const QString& sid, const QString& group) { follow(sid); updateCard(sid, group); });
  connect(win_->model(), &AppModel::historyChanged, this, [this]() {
    for (auto it = pageMap_.begin(); it != pageMap_.end(); ++it)
      for (const QString& g : it.value().cards.keys()) updateCard(it.key(), g);
  });

  // Sessions started from the app earlier come back (not running until you message them).
  for (const QVariant& v : QSettings().value("appSessions").toList()) {
    QVariantMap m = v.toMap();
    auto* p = new ClaudeProcess(m["id"].toString(), m["name"].toString(), m["cwd"].toString(), m["started"].toBool(), this);
    apps_ << p;
    relay_->touch(p->id(), p->name(), "app");
  }
  refreshSessions();
}

// ── sessions ──────────────────────────────────────────────────────────────────────

QString ChatPanel::current() const { return sessions_->currentData().toString(); }

ClaudeProcess* ChatPanel::app(const QString& id) const {
  for (ClaudeProcess* p : apps_) if (p->id() == id) return p;
  return nullptr;
}

QString ChatPanel::systemPrompt() const {
  return "You are the AI inside the CAD Markup desktop app, a parametric CAD program. The user talks to you in its chat "
         "sidebar next to the 3D model; your text replies are shown there (markdown is fine, keep them short). You change "
         "the model only with the cad_* tools: cad_read to look, cad_edit to change (it rebuilds and reports errors: fix "
         "them before you reply), cad_select to test edge/face rules. Act first instead of asking questions, and say which "
         "assumptions you made. Each user message includes what they selected, so \"this\" means the selection.\n\n" +
         Relay::playbook();
}

ClaudeProcess* ChatPanel::newAppSession(const QString& nameIn) {
  QString base = win_->model()->path().isEmpty() ? "New model" : QFileInfo(win_->model()->path()).completeBaseName().remove(".cad");
  QString name = nameIn.isEmpty() ? "CAD: " + base : nameIn;
  QString cwd = win_->model()->path().isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
                                                : QFileInfo(win_->model()->path()).absolutePath();
  auto* p = new ClaudeProcess(QUuid::createUuid().toString(QUuid::WithoutBraces), name, cwd, false, this);
  apps_ << p;
  relay_->touch(p->id(), name, "app");
  saveAppSessions();
  refreshSessions();
  return p;
}

void ChatPanel::saveAppSessions() {
  QVariantList list;
  for (ClaudeProcess* p : apps_) list << QVariantMap{{"id", p->id()}, {"name", p->name()}, {"cwd", p->cwd()}, {"started", p->started()}};
  QSettings().setValue("appSessions", list);
}

void ChatPanel::refreshSessions() {
  QString keep = current();
  if (keep.isEmpty()) keep = QSettings().value("chatTarget").toString();
  sessions_->blockSignals(true);
  sessions_->clear();
  for (RelaySession* s : relay_->sessions()) {
    QString label = s->name;
    if (ClaudeProcess* p = app(s->id)) label = p->name() + (p->busy() ? "  · working" : "");
    else label += s->listening ? "  · listening" : s->working ? "  · working" : "";
    sessions_->addItem(label, s->id);
  }
  if (sessions_->count() == 0) sessions_->addItem("No Claude session yet: press + New", QString());
  int i = sessions_->findData(keep);
  sessions_->setCurrentIndex(i >= 0 ? i : 0);
  sessions_->blockSignals(false);
  QString id = current();
  QSettings().setValue("chatTarget", id);
  if (!id.isEmpty()) pages_->setCurrentWidget(page(id).scroll);

  QString st;
  bool busy = false;
  if (ClaudeProcess* p = app(id)) {
    busy = p->busy();
    st = busy ? "Working…" : p->running() ? "Ready" : "Starts when you send a message · your Claude login";
  } else if (RelaySession* s = relay_->session(id)) {
    st = s->listening ? "Listening" : s->working ? "Working…" : "Connected, not listening. In that Claude session, say “listen to the CAD app”.";
    if (!s->inbox.empty()) st += QString(" · %1 message(s) waiting").arg(s->inbox.size());
  } else {
    st = "Press + New to start Claude here, or connect a session from Claude (⋯).";
  }
  status_->setText(st);
  stopBtn_->setVisible(busy);
}

// ── thread ───────────────────────────────────────────────────────────────────────

ChatPanel::Page& ChatPanel::page(const QString& sid) {
  auto it = pageMap_.find(sid);
  if (it != pageMap_.end()) return it.value();
  Page p;
  p.scroll = new QScrollArea(pages_);
  p.scroll->setWidgetResizable(true);
  p.scroll->setFrameShape(QFrame::NoFrame);
  auto* inner = new QWidget(p.scroll);
  p.list = new QVBoxLayout(inner);
  p.list->setContentsMargins(2, 2, 2, 2);
  p.list->setSpacing(8);
  p.list->addStretch();
  p.scroll->setWidget(inner);
  pages_->addWidget(p.scroll);
  return pageMap_.insert(sid, p).value();
}

void ChatPanel::scrollDown(const QString& sid) {
  QScrollArea* sa = page(sid).scroll;
  QTimer::singleShot(0, sa, [sa]() { sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->maximum()); });
}

QLabel* ChatPanel::bubble(const QString& sid, const QString& text, bool mine) {
  Page& pg = page(sid);
  auto* l = new QLabel;
  l->setTextFormat(mine ? Qt::PlainText : Qt::MarkdownText);
  l->setText(text);
  l->setWordWrap(true);
  l->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
  l->setOpenExternalLinks(true);
  l->setProperty("mine", mine);
  QString bg = mine ? (dark_ ? "#4a3428" : "#f6e3d9") : (dark_ ? "#2f2f2d" : "#f3f3f1");
  l->setStyleSheet(QString("QLabel { background: %1; border-radius: 10px; padding: 8px 10px; }").arg(bg));
  auto* row = new QHBoxLayout;
  l->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
  if (mine) row->addStretch(1);
  row->addWidget(l, 6);  // bubbles take most of the width; a small gap on the other side
  if (!mine) row->addStretch(1);
  pg.list->addLayout(row);
  scrollDown(sid);
  return l;
}

void ChatPanel::addStep(const QString& sid, const QString& text, bool error) {
  auto* l = new QLabel("› " + text);
  l->setWordWrap(true);
  l->setStyleSheet(QString("color: %1; font-family: Consolas, monospace; font-size: 11px; padding-left: 4px;").arg(error ? "#d9534f" : "#9a9993"));
  page(sid).list->addWidget(l);
  scrollDown(sid);
}

void ChatPanel::addNote(const QString& sid, const QString& text) {
  auto* l = new QLabel(text);
  l->setWordWrap(true);
  l->setAlignment(Qt::AlignCenter);
  l->setStyleSheet("color: #9a9993; font-size: 11px;");
  page(sid).list->addWidget(l);
  scrollDown(sid);
}

// A change card: every edit of one AI turn, each line clickable and undoable on its own.
void ChatPanel::updateCard(const QString& sid, const QString& group) {
  Page& pg = page(sid);
  const cad::Change* change = nullptr;
  const auto& steps = win_->model()->history().steps();
  for (auto it = steps.rbegin(); it != steps.rend(); ++it) if (QString::fromStdString(it->group) == group) { change = &*it; break; }
  QWidget* card = pg.cards.value(group);
  if (!card) {
    if (!change) return;
    card = new QFrame;
    card->setObjectName("card");
    pg.cards[group] = card;
    pg.list->addWidget(card);
    pg.live = nullptr;  // text after the card starts a new bubble
  }
  delete card->layout();
  for (QWidget* w : card->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) w->deleteLater();
  card->setStyleSheet(QString("#card { border: 1px solid %1; border-radius: 10px; background: %2; }")
                          .arg(dark_ ? "#4a4a46" : "#e4e3df", dark_ ? "#262624" : "#ffffff"));
  auto* lay = new QVBoxLayout(card);
  lay->setContentsMargins(10, 8, 10, 8);
  lay->setSpacing(2);
  auto* title = new QLabel(change ? "<b>Changes</b>  <span style='color:#9a9993'>(click to select · ↶ to undo one)</span>"
                                  : "<b>Changes</b>  <span style='color:#9a9993'>undone</span>");
  lay->addWidget(title);
  if (!change) return;
  for (size_t i = 0; i < change->lines.size(); ++i) {
    auto* row = new QHBoxLayout;
    QString id = QString::fromStdString(change->ids[i]);
    std::string op = change->ops[i].value("op", "");
    QString color = op == "insert" ? "#4caf7a" : op == "delete" ? "#d9534f" : "#3f85f2";
    auto* line = new QPushButton(QString::fromStdString(change->lines[i]));
    line->setFlat(true);
    line->setCursor(Qt::PointingHandCursor);
    line->setStyleSheet(QString("QPushButton { text-align: left; border: 0; padding: 2px 4px; border-left: 3px solid %1; }").arg(color));
    connect(line, &QPushButton::clicked, this, [this, id]() {
      if (id.isEmpty()) return;
      win_->viewer()->highlightFeatures({id});
    });
    auto* undo = new QToolButton;
    undo->setText("↶");
    undo->setToolTip("Undo just this change");
    cad::Change copy = *change;
    connect(undo, &QToolButton::clicked, this, [this, copy, i]() {
      try { win_->model()->revertOne(copy, i); }
      catch (const std::exception& e) { QMessageBox::warning(this, "Undo", e.what()); }
    });
    row->addWidget(line, 1);
    row->addWidget(undo);
    lay->addLayout(row);
  }
  scrollDown(sid);
}

// ── sending ──────────────────────────────────────────────────────────────────────

QString ChatPanel::contextFor(const QString& text) const {
  QString sel = win_->selectionContext();
  return text + (sel.isEmpty() ? "" : "\n\n[Selected in the app: " + sel + "]");
}

void ChatPanel::send() {
  QString text = input_->toPlainText().trimmed();
  if (text.isEmpty()) return;
  QString sid = current();
  if (sid.isEmpty()) {  // no session yet: start one, seamlessly
    ClaudeProcess* p = newAppSession();
    sessions_->setCurrentIndex(sessions_->findData(p->id()));
    sid = p->id();
  }
  input_->clear();
  relay_->newTurn();
  QString sel = win_->selectionContext();
  bubble(sid, text + (sel.isEmpty() ? "" : "\n— selected: " + sel), true);
  page(sid).live = nullptr;
  if (ClaudeProcess* p = app(sid)) {
    if (!p->running()) {
      p->configure(relay_->mcpUrl(p->id()), relay_->token(), systemPrompt());
      connect(p, &ClaudeProcess::delta, this, [this, p](const QString& t) {
        Page& pg = page(p->id());
        if (!pg.live) { pg.liveText.clear(); pg.live = bubble(p->id(), "", false); }
        pg.liveText += t;
        pg.live->setText(pg.liveText);
        scrollDown(p->id());
      }, Qt::UniqueConnection);
      connect(p, &ClaudeProcess::text, this, [this, p](const QString& t) {
        Page& pg = page(p->id());
        if (pg.live) pg.live->setText(t);
        else bubble(p->id(), t, false);
        pg.live = nullptr;
        if (t.contains("authenticate") || t.contains("/login"))
          addNote(p->id(), "Claude Code isn't logged in. Open a terminal, run `claude`, type /login once, then send again.");
      }, Qt::UniqueConnection);
      connect(p, &ClaudeProcess::tool, this, [this, p](const QString& t) { page(p->id()).live = nullptr; addStep(p->id(), t); }, Qt::UniqueConnection);
      connect(p, &ClaudeProcess::toolError, this, [this, p](const QString& t) { addStep(p->id(), t.left(300), true); }, Qt::UniqueConnection);
      connect(p, &ClaudeProcess::error, this, [this, p](const QString& t) { addNote(p->id(), t); }, Qt::UniqueConnection);
      connect(p, &ClaudeProcess::busyChanged, this, [this]() { refreshSessions(); }, Qt::UniqueConnection);
      connect(p, &ClaudeProcess::startedChanged, this, [this]() { saveAppSessions(); }, Qt::UniqueConnection);
    }
    p->send(contextFor(text));
  } else {
    relay_->deliver(sid, {{"text", contextFor(text).toStdString()}});
    if (RelaySession* s = relay_->session(sid); s && !s->working)
      addNote(sid, "Waiting for this session to listen. In Claude, say “listen to the CAD app”.");
  }
  refreshSessions();
}

bool ChatPanel::eventFilter(QObject* o, QEvent* e) {
  if (o == input_ && e->type() == QEvent::KeyPress) {
    auto* k = static_cast<QKeyEvent*>(e);
    if ((k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) && !(k->modifiers() & Qt::ShiftModifier)) {
      send();
      return true;
    }
  }
  return QWidget::eventFilter(o, e);
}

void ChatPanel::selectionChanged() {
  QString sel = win_->selectionContext();
  selection_->setText(sel.isEmpty() ? "" : "Goes with your message: " + sel);
  selection_->setVisible(!sel.isEmpty());
}

void ChatPanel::setDark(bool dark) { dark_ = dark; }

void ChatPanel::showConnectHelp() {
  QDialog d(this);
  d.setWindowTitle("Claude sessions");
  auto* lay = new QVBoxLayout(&d);
  QString id = current();
  QString text;
  if (ClaudeProcess* p = app(id)) {
    text += "<b>Continue this session in Claude</b><br>It is a normal Claude Code session. In a terminal:<br><code>" +
            p->resumeCommand().toHtmlEscaped() + "</code><br>(Don't use it here and there at the same time.)<br><br>";
  }
  QString add = QString("claude mcp add --transport http cad-desktop %1 --header \"Authorization: Bearer %2\"").arg(relay_->mcpUrl(), relay_->token());
  text += "<b>Connect a Claude session you already have</b><br>"
          "Sessions that have the CAD Markup MCP server get the CAD tools automatically while this app is open. "
          "Otherwise add the app once:<br><code>" + add.toHtmlEscaped() + "</code><br><br>"
          "Then, in that session, say: <i>“listen to the CAD app”</i>. It shows up in the list here, and what you type "
          "in this sidebar goes to it.";
  auto* label = new QLabel(text);
  label->setWordWrap(true);
  label->setTextInteractionFlags(Qt::TextSelectableByMouse);
  label->setMinimumWidth(520);
  lay->addWidget(label);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  auto* copy = buttons->addButton("Copy the command", QDialogButtonBox::ActionRole);
  connect(copy, &QPushButton::clicked, &d, [add]() { QApplication::clipboard()->setText(add); });
  connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
  lay->addWidget(buttons);
  d.exec();
}

void ChatPanel::shutdown() {
  saveAppSessions();
  for (ClaudeProcess* p : apps_) p->close();
}
