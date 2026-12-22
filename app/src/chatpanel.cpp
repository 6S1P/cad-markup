#include "chatpanel.h"

#include <QAbstractTextDocumentLayout>
#include <QMouseEvent>
#include <functional>
#include <QElapsedTimer>
#include <QApplication>
#include <QFileDialog>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QRegularExpression>
#include <QDesktopServices>
#include <QUrl>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QStyle>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <QUuid>

#include "featurelinks.h"
#include "mainwindow.h"
#include "markup.h"
#include "relay.h"
#include "sheet.h"
#include "sketchbook.h"
#include "theme.h"
#include "viewer.h"

using cad::json;

namespace {
QPixmap rounded(const QImage& img, int width, qreal dpr) {
  QImage scaled = img.scaledToWidth(int(width * dpr), Qt::SmoothTransformation);
  QPixmap out(scaled.size());
  out.fill(Qt::transparent);
  QPainter p(&out);
  p.setRenderHint(QPainter::Antialiasing);
  QPainterPath path;
  path.addRoundedRect(QRectF(QPointF(0, 0), QSizeF(scaled.size())), 9 * dpr, 9 * dpr);
  p.setClipPath(path);
  p.drawImage(0, 0, scaled);
  out.setDevicePixelRatio(dpr);
  return out;
}

void repolish(QWidget* w) {
  w->style()->unpolish(w);
  w->style()->polish(w);
}

// Long tokens (paths, JSON, snake_case ids) can't wrap at spaces, and one of them made the
// whole chat wider than its panel. A zero-width space after these characters lets them wrap.
QString breakable(QString t) {
  static const QRegularExpression re(R"(([/\\_.,:;=\{\}\[\]\(\)→-]))");
  return t.replace(re, QStringLiteral("\\1\u200B"));
}

// A label that acts on a click (rows of a change card: buttons can't wrap their text).
class ClickLabel : public QLabel {
public:
  using QLabel::QLabel;
  std::function<void()> onClick;

protected:
  void mousePressEvent(QMouseEvent* e) override {
    if (e->button() == Qt::LeftButton && onClick) onClick();
    QLabel::mousePressEvent(e);
  }
};

// Keeps a scroll area's content exactly as wide as its viewport, so nothing in the chat can
// push the rest off the right edge (there is no horizontal scrolling).
class WidthFollower : public QObject {
public:
  WidthFollower(QWidget* viewport, QWidget* content) : QObject(viewport), content_(content) { viewport->installEventFilter(this); }
  bool eventFilter(QObject* o, QEvent* e) override {
    if (e->type() == QEvent::Resize) content_->setMaximumWidth(static_cast<QWidget*>(o)->width());
    return false;
  }

private:
  QWidget* content_;
};
}  // namespace

// A thin bar under the chat header with a segment sliding across while Claude works, so
// it is visible at a glance that something is happening (the line under it says what).
class BusyBar : public QWidget {
public:
  explicit BusyBar(QWidget* parent) : QWidget(parent) {
    setFixedHeight(3);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    tick_.setInterval(16);
    connect(&tick_, &QTimer::timeout, this, [this]() { update(); });
  }
  void setActive(bool on) {
    if (on == tick_.isActive()) return;
    if (on) { clock_.start(); tick_.start(); } else tick_.stop();
    update();
  }

protected:
  void paintEvent(QPaintEvent*) override {
    if (!tick_.isActive()) return;  // idle: keeps its 3 px so the chat doesn't jump
    QPainter g(this);
    g.setRenderHint(QPainter::Antialiasing);
    g.setPen(Qt::NoPen);
    QColor track = theme::t().accent;
    track.setAlphaF(0.18);
    g.setBrush(track);
    g.drawRoundedRect(rect(), 1.5, 1.5);
    // One sweep every 1.4 s: a segment a third of the width, eased in and out.
    const double t = (clock_.elapsed() % 1400) / 1400.0;
    const double e = t < 0.5 ? 2 * t * t : 1 - 2 * (1 - t) * (1 - t);
    const double w = width() / 3.0;
    QRectF seg(-w + e * (width() + w), 0, w, height());
    g.setBrush(theme::t().accent);
    g.drawRoundedRect(seg.intersected(QRectF(rect())), 1.5, 1.5);
  }

private:
  QTimer tick_;
  QElapsedTimer clock_;
};

ChatPanel::ChatPanel(MainWindow* win, Relay* relay, Markup* markup)
    : QWidget(win), win_(win), relay_(relay), markup_(markup), signIn_(new ClaudeSignIn(this)) {
  setObjectName("sidePanel");
  auto* lay = new QVBoxLayout(this);
  lay->setContentsMargins(14, 12, 14, 14);
  lay->setSpacing(8);

  auto* head = new QHBoxLayout;
  head->setSpacing(6);
  statusDot_ = new QLabel(this);
  statusDot_->setFixedSize(8, 8);
  sessions_ = new QComboBox(this);
  sessions_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  sessions_->setMinimumContentsLength(10);
  sessions_->setObjectName("chatSession");
  sessions_->setToolTip("Recent chats · use the folder to browse provider history");
  browseBtn_ = new QToolButton(this);
  browseBtn_->setObjectName("browseChats");
  browseBtn_->setIcon(theme::icon("open"));
  browseBtn_->setToolTip("Open an existing Codex or Claude Code chat");
  connect(browseBtn_, &QToolButton::clicked, this, &ChatPanel::chooseChat);
  newBtn_ = new QToolButton(this);
  newBtn_->setIcon(theme::icon("plus"));
  newBtn_->setToolTip("New chat");
  auto* more = new QToolButton(this);
  more->setIcon(theme::icon("more"));
  more->setToolTip("Chat settings and connections");
  head->addWidget(statusDot_);
  head->addWidget(sessions_, 1);
  head->addWidget(browseBtn_);
  head->addWidget(newBtn_);
  head->addWidget(more);
  lay->addLayout(head);
  setupChatOptions(lay);
  busyBar_ = new BusyBar(this);
  lay->addWidget(busyBar_);
  status_ = new QLabel(this);
  status_->setObjectName("panelHint");
  status_->setWordWrap(true);
  lay->addWidget(status_);

  pages_ = new QStackedWidget(this);
  lay->addWidget(pages_, 1);

  // Composer: marks, selection, text, send.
  composer_ = new QFrame(this);
  composer_->setObjectName("composer");
  auto* c = new QVBoxLayout(composer_);
  c->setContentsMargins(10, 10, 10, 8);
  c->setSpacing(6);
  marksBox_ = new QWidget(composer_);
  marksLay_ = new QVBoxLayout(marksBox_);
  marksLay_->setContentsMargins(0, 0, 0, 0);
  marksLay_->setSpacing(5);
  marksBox_->hide();
  c->addWidget(marksBox_);
  selection_ = new QLabel(composer_);
  selection_->setWordWrap(true);
  selection_->setObjectName("panelHint");
  selection_->hide();
  c->addWidget(selection_);
  input_ = new QPlainTextEdit(composer_);
  input_->setPlaceholderText("Ask AI to build or change the part…");
  input_->installEventFilter(this);
  input_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  c->addWidget(input_);
  auto* row = new QHBoxLayout;
  hint_ = new QLabel(composer_);
  hint_->setObjectName("panelHint");
  stopBtn_ = new QToolButton(composer_);
  stopBtn_->setObjectName("stopBtn");
  stopBtn_->setIcon(theme::icon("stop", theme::t().panel));
  stopBtn_->setToolTip("Stop");
  stopBtn_->hide();
  sendBtn_ = new QToolButton(composer_);
  sendBtn_->setObjectName("sendBtn");
  sendBtn_->setIcon(theme::icon("send", Qt::white));
  sendBtn_->setIconSize(QSize(18, 18));
  sendBtn_->setToolTip("Send (Enter)");
  row->addWidget(hint_, 1);
  row->addWidget(stopBtn_);
  row->addWidget(sendBtn_);
  c->addLayout(row);
  lay->addWidget(composer_);

  connect(input_->document(), &QTextDocument::contentsChanged, this, [this]() { fitInput(); updateComposer(); });
  connect(sendBtn_, &QToolButton::clicked, this, [this] { send(); });
  auto* newMenu = new QMenu(newBtn_);
  auto create = [this](QString model) {
    auto* p = newAppSession({},model);
    sessions_->setCurrentIndex(sessions_->findData(p->id()));
    input_->setFocus();
  };
  newMenu->addAction("New Codex chat",this,[this,create]{
    QSettings().setValue("defaultModel","gpt");
    create("gpt");
  });
  newMenu->addAction("New Claude Code chat",this,[this,create]{
    const auto model = QSettings().value("claudeModel","auto").toString();
    QSettings().setValue("defaultModel",model);
    create(model);
  });
  newMenu->addAction("Open existing chat…",this,&ChatPanel::chooseChat);
  newMenu->addSeparator();
  newMenu->addAction("New chat in a folder… (e.g. a repo)", this, [this]() {
    QString dir = QFileDialog::getExistingDirectory(this, "Folder for the new chat", QSettings().value("chatDir").toString());
    if (dir.isEmpty()) return;
    QSettings().setValue("chatDir", dir);
    ClaudeProcess* p = newAppSession({}, "default", dir);
    sessions_->setCurrentIndex(sessions_->findData(p->id()));
    warm(p);
    input_->setFocus();
  });
  newBtn_->setMenu(newMenu);
  newBtn_->setPopupMode(QToolButton::InstantPopup);
  newBtn_->setStyleSheet("QToolButton::menu-indicator { image: none; }");
  moreBtn_ = more;
  connect(more, &QToolButton::clicked, this, &ChatPanel::showMoreMenu);
  progressTimer_ = new QTimer(this);
  progressTimer_->setInterval(1000);
  connect(progressTimer_, &QTimer::timeout, this, &ChatPanel::updateProgress);
  // Typing into an empty chat starts a session right away, so Claude Code is up by Send.
  connect(input_->document(), &QTextDocument::contentsChanged, this, [this]() {
    if (current().isEmpty() && !input_->toPlainText().trimmed().isEmpty()) {
      ClaudeProcess* p = newAppSession();
      sessions_->setCurrentIndex(sessions_->findData(p->id()));
      warm(p);
    }
  });
  connect(stopBtn_, &QToolButton::clicked, this, [this]() {
    if (auto* a = app(current())) {
      cancelFollowUps(a->id());
      a->interrupt();
    }
  });
  connect(win_->model(), &AppModel::docChanged, this, [this](const QString& label) {
    if (label=="Open") {
      editor_ = editorKey().isEmpty() ? QString() : QSettings().value(editorKey()).toString();
      QTimer::singleShot(0,this,&ChatPanel::restoreEditor);
      for (const auto& id : followUps_.keys()) cancelFollowUps(id);
      sentSheets_.clear();
      updateComposer();
    }
  });
  connect(qApp,&QGuiApplication::applicationStateChanged,this,[this](Qt::ApplicationState state) {
    if (state!=Qt::ApplicationActive) return;
    if (auto* p=app(current())) loadMessages(p,true);
    else if (editor_=="claude:"+current()) restoreEditor();
  });
  connect(sessions_, &QComboBox::currentIndexChanged, this, [this]() {
    QString id = current();
    if (!id.isEmpty()) pages_->setCurrentWidget(page(id).scroll);
    if (ClaudeProcess* p = app(id)) loadMessages(p,true);
    refreshSessions();
  });
  connect(relay_, &Relay::sessionsChanged, this, &ChatPanel::refreshSessions);
  connect(relay_, &Relay::editorChanged, this, &ChatPanel::rememberEditor);
  connect(win_->model(), &AppModel::dirtyChanged, this, [this](bool dirty) {
    if (!dirty && !editor_.isEmpty() && !editorKey().isEmpty()) QSettings().setValue(editorKey(),editor_);
  });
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
  connect(markup_, &Markup::changed, this, &ChatPanel::rebuildMarks);
  connect(win_->model(), &AppModel::docChanged, this, [this]() { updateComposer(); });
  connect(signIn_, &ClaudeSignIn::changed, this, &ChatPanel::refreshSignInCards);
  connect(signIn_, &ClaudeSignIn::finished, this, [this](bool ok, const QString& err) {
    signInError_ = err;
    if (!ok) { refreshSignInCards(); return; }
    for (QPointer<QFrame>& card : signInCards_) {
      if (!card) continue;
      delete card->layout();
      for (QWidget* w : card->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) w->deleteLater();
      auto* l = new QHBoxLayout(card);
      l->setContentsMargins(12, 8, 12, 8);
      auto* done = new QLabel("✓  Signed in to Claude", card);
      l->addWidget(done);
    }
    signInCards_.clear();
    QMap<QString, Sent> again = retry_;
    retry_.clear();
    for (auto it = again.begin(); it != again.end(); ++it) {
      if (ClaudeProcess* p = app(it.key())) p->close();  // a fresh process picks up the new login
      QString sid = it.key();
      Sent msg = it.value();
      QTimer::singleShot(1200, this, [this, sid, msg]() { deliver(sid, msg); refreshSessions(); });
    }
  });

  const QString savedTarget = QSettings().value("chatTarget").toString();
  // Restore native references, never a private copy of provider transcripts.
  for (const QVariant& v : QSettings().value("appSessions").toList()) {
    QVariantMap m = v.toMap();
    if (!m["started"].toBool() && !ProviderChats::validId(m["codexId"].toString())) continue;
    auto* p = new ClaudeProcess(m["id"].toString(), m["name"].toString(), m["cwd"].toString(), m["started"].toBool(), this);
    p->setOptions(m["model"].toString(),m["codexModel"].toString(),m["effort"].toString());
    p->restoreCodexId(m["codexId"].toString());
    p->setAutoApprove(m["auto"].toBool());
    apps_ << p;
    relay_->touch(p->id(), p->name(), "app");
  }
  refreshSessions();
  if (int i = sessions_->findData(savedTarget); i>=0) sessions_->setCurrentIndex(i);
  if (auto* p = app(current())) loadMessages(p);
  fitInput();
  updateComposer();
}

// ── sessions ──────────────────────────────────────────────────────────────────────

QString ChatPanel::current() const { return sessions_->currentData().toString(); }

QString ChatPanel::editorKey() const {
  if (win_->model()->path().isEmpty()) return {};
  auto path=QFileInfo(win_->model()->path()).absoluteFilePath();
#ifdef Q_OS_WIN
  path=path.toCaseFolded();
#endif
  return "modelEditors/" + QString::fromLatin1(path.toUtf8().toHex());
}

void ChatPanel::rememberEditor(const QString& sid, const QString& desktopId) {
  auto* p=app(sid);
  const auto native=p ? p->nativeId() : desktopId;
  if (ProviderChats::validId(native))
    editor_=(p && p->model()!="gpt" ? "claude:" : "codex:") + native;
  else if (auto* session=relay_->session(sid); !p && session && ProviderChats::validId(sid) &&
           session->provider.startsWith("Claude",Qt::CaseInsensitive))
    editor_="claude:"+sid;
  else editor_="session:" + sid;
  if (!editorKey().isEmpty()) QSettings().setValue(editorKey(),editor_);
  restoreEditor();
}

void ChatPanel::restoreEditor() {
  if (editor_.isEmpty() || !input_->toPlainText().isEmpty() || anyBusy()) return;
  const QString id=editor_.section(':',1);
  if (editor_.startsWith("session:")) {
    int i=sessions_->findData(id);
    if (i>=0) sessions_->setCurrentIndex(i);
    return;
  }
  const bool codex=editor_.startsWith("codex:");
  for (auto* p : apps_) {
    if (p->nativeId()!=id || (p->model()=="gpt")!=codex) continue;
    const int i=sessions_->findData(p->id());
    if (i>=0) sessions_->setCurrentIndex(i);
    loadMessages(p,true);
    return;
  }
  if (!ProviderChats::validId(id)) return;
  QtConcurrent::run(ProviderChats::read,codex,id).then(this,
      [this,expected=editor_,key=editorKey(),before=current()](const ProviderChats::Chat& c) {
    if (!c.error.isEmpty() || key!=editorKey() || expected!=editor_ || current()!=before ||
        !input_->toPlainText().isEmpty() || anyBusy()) return;
    openProviderChat(c);
  });
}

ClaudeProcess* ChatPanel::app(const QString& id) const {
  for (ClaudeProcess* p : apps_) if (p->id() == id) return p;
  return nullptr;
}

QString ChatPanel::systemPrompt() const {
  return "You are the AI inside the CAD Markup desktop app, a parametric CAD program. The user talks to you in its chat "
         "sidebar next to the 3D model; your text replies are shown there (markdown is fine, keep them short).\n\n"
         "Use the connected CAD tools directly. Keep changes within the user request.\n\n"
         "The model in the app is changed only with the cad_* tools: cad_read to look, cad_edit to change (it rebuilds "
         "and reports errors: fix them before you reply), cad_select to test edge/face rules, cad_view to see it. To bring "
         "in an existing design, import its STEP file as an \"import\" feature with cad_edit, or rebuild it as features. A KiCad "
         "board (.kicad_pcb): cad_open its path, which adds it as a new part in its KiCad colors. "
         "Saved models: when the user asks to save, cad_save it under a clear name; when they ask for a model by name "
         "(\"pull up the dive computer case\"), check cad_read what=\"saved\" first and cad_open it instead of rebuilding. "
         "Act first instead of asking questions, and say which assumptions you made. Each user message includes what "
         "they selected, so \"this\" means the selection.\n\nThe user gives feedback by marking up the model: numbered pins, strokes, arrows and "
         "measurements, each with an intent (remove / add / change / note) and their note, with coordinates in mm in model "
         "space and the face/feature under it. A screenshot of the view with the numbered badges comes with the message. "
         "\"#2\" in the user's text means mark 2. Features are numbered in the feature tree in order (feature #1, #2 ...); "
         "the summary from cad_read uses the same numbers. Each user message ends with that summary as it is when they "
         "send it (features, parameters, errors, volume), so start working from it: don't call cad_read for the summary at "
         "the start of a turn.\n\n" +
         Relay::playbook();
}

QString ChatPanel::defaultModel() const {
  if (qEnvironmentVariableIsSet("CAD_MARKUP_MODEL")) return qEnvironmentVariable("CAD_MARKUP_MODEL");
  if (!QSettings().contains("defaultModel") && qEnvironmentVariableIsSet("CAD_MARKUP_CLAUDE")) return "auto";
  return QSettings().contains("defaultModel") ? QSettings().value("defaultModel").toString() : QString("gpt");
}

void ChatPanel::warm(ClaudeProcess* p) {
  if (!p || p->running() || signIn_->running() || !retry_.isEmpty()) return;
  p->configure(relay_->mcpUrl(p->id()), relay_->token(), systemPrompt());
  wire(p);
  p->warm();
  refreshSessions();
}

ClaudeProcess* ChatPanel::newAppSession(const QString& nameIn, const QString& modelIn, const QString& cwdIn) {
  const QString model = modelIn == "default" ? defaultModel() : modelIn;
  QString base = !cwdIn.isEmpty() ? QDir(cwdIn).dirName()
                 : win_->model()->path().isEmpty() ? "New part" : QFileInfo(win_->model()->path()).completeBaseName().remove(".cad");
  QString name = nameIn.isEmpty() ? base : nameIn;
  QString cwd = !cwdIn.isEmpty() ? cwdIn
                : win_->model()->path().isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
                                                  : QFileInfo(win_->model()->path()).absolutePath();
  auto* p = new ClaudeProcess(QUuid::createUuid().toString(QUuid::WithoutBraces), name, cwd, false, this);
  p->setOptions(model,defaultCodex(),defaultEffort(model));
  p->setAutoApprove(QSettings().value("autoApprove", false).toBool());
  apps_ << p;
  relay_->touch(p->id(), name, "app");
  saveAppSessions();
  refreshSessions();
  return p;
}

void ChatPanel::saveAppSessions() {
  QVariantList list;
  // A draft belongs to the current window until a provider assigns a session.
  for (ClaudeProcess* p : apps_) {
    if (!p->started() && p->codexId().isEmpty()) continue;
    list << QVariantMap{{"id", p->id()}, {"name", p->name()}, {"cwd", p->cwd()}, {"started", p->started()}, {"model", p->model()}, {"codexModel", p->codexModel()}, {"effort", p->effort()},
                        {"codexId", p->codexId()}, {"auto", p->autoApprove()}};
  }
  QSettings().setValue("appSessions", list);
}

void ChatPanel::refreshSessions() {
  QString keep = current();
  if (keep.isEmpty()) keep = QSettings().value("chatTarget").toString();
  sessions_->blockSignals(true);
  sessions_->clear();
  for (RelaySession* s : relay_->sessions()) {
    QString label = s->name;
    if (ClaudeProcess* p = app(s->id)) label = p->name();
    else label += "  (connected)";
    sessions_->addItem(label, s->id);
    if (auto* p = app(s->id)) {
      const auto info = (p->model()=="gpt"?QString("Codex"):QString("Claude Code")) + " · " + p->activeLabel();
      sessions_->setItemData(sessions_->count()-1, info+"\n"+p->cwd()+"\n"+p->nativeId(), Qt::ToolTipRole);
    }
  }
  if (sessions_->count() == 0) sessions_->addItem("New chat", QString());
  int i = sessions_->findData(keep);
  sessions_->setCurrentIndex(i >= 0 ? i : 0);
  sessions_->blockSignals(false);
  QString id = current();
  QSettings().setValue("chatTarget", id);
  pages_->setCurrentWidget(page(id).scroll);

  updateChatOptions();
  QString st;
  bool busy = false, live = false;
  if (ClaudeProcess* p = app(id)) {
    busy = p->busy();
    live = p->running();
    st = busy ? activity_.value(id, "Working…") : p->running() ? "Ready" : "Send to start a saved chat";
    if (!busy && lastTurn_.contains(id)) st += " · " + lastTurn_[id];
    if (p->model()=="auto" && busy) st += " · " + p->activeLabel();
    if (!p->nativeId().isEmpty() && !busy) st = (p->model()=="gpt" ? "Saved in Codex" : "Saved in Claude Code") +
        (lastTurn_.contains(id) ? " · " + lastTurn_[id] : QString());
  } else if (RelaySession* s = relay_->session(id)) {
    busy = s->working;
    live = s->listening;
    st = s->listening ? "Listening" : s->working ? "Working…" : "Connected, not listening. In that Claude session, say “listen to the CAD app”.";
    if (!s->inbox.empty()) st += QString(" · %1 message(s) waiting").arg(s->inbox.size());
  } else {
    st = "Send to start a saved chat";
  }
  if (signIn_->running() || !retry_.isEmpty()) st = "Waiting for you to sign in";
  status_->setText(st);
  QColor dot = busy ? theme::t().accent : live ? theme::t().ok : theme::t().line;
  statusDot_->setStyleSheet(QString("background: %1; border-radius: 4px;").arg(dot.name()));
  busyBar_->setActive(busy);
  stopBtn_->setVisible(busy && app(id));
  updateComposer();
}

// ── thread ───────────────────────────────────────────────────────────────────────

QWidget* ChatPanel::makeEmptyState() {
  auto* w = new QWidget;
  w->setObjectName("emptyState");
  auto* l = new QVBoxLayout(w);
  l->setContentsMargins(4, 30, 4, 10);
  l->setSpacing(10);
  auto* icon = new QLabel(w);
  icon->setPixmap(theme::icon("sparkle", theme::t().accent).pixmap(30, 30));
  icon->setAlignment(Qt::AlignCenter);
  auto* head = new QLabel("<b>Tell AI what to make or change</b>", w);
  head->setAlignment(Qt::AlignCenter);
  auto* sub = new QLabel("Draw on the model to point at things: pins, strokes, arrows and measurements show up in your message, "
                         "numbered, each with its own note.", w);
  sub->setWordWrap(true);
  sub->setAlignment(Qt::AlignCenter);
  sub->setObjectName("panelHint");
  l->addWidget(icon);
  l->addWidget(head);
  l->addWidget(sub);
  l->addSpacing(6);
  for (QString s : {"Make a 60 × 40 × 3 mm mounting plate with M3 holes in the corners",
                    "Round all the outside edges 1 mm",
                    "Make the wall at #1 twice as thick"}) {
    // A label (it wraps; a button would not) that fills the composer when clicked.
    auto* b = new QLabel(s, w);
    b->setWordWrap(true);
    b->setCursor(Qt::PointingHandCursor);
    b->setProperty("suggestion", s);
    b->setStyleSheet(theme::css("QLabel { border: 1px solid {line}; border-radius: 10px; padding: 8px 11px; color: {text}; background: {panel}; }"
                                "QLabel:hover { border-color: {accent}; background: {accent12}; }"));
    b->setAttribute(Qt::WA_Hover);
    b->installEventFilter(this);
    l->addWidget(b);
  }
  return w;
}

ChatPanel::Page& ChatPanel::page(const QString& sid) {
  auto it = pageMap_.find(sid);
  if (it != pageMap_.end()) return it.value();
  Page p;
  p.scroll = new QScrollArea(pages_);
  p.scroll->setWidgetResizable(true);
  p.scroll->setFrameShape(QFrame::NoFrame);
  p.scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto* inner = new QWidget(p.scroll);
  inner->setObjectName("sidePanel");
  p.list = new QVBoxLayout(inner);
  p.list->setContentsMargins(0, 4, 4, 4);
  p.list->setSpacing(10);
  p.empty = makeEmptyState();
  p.list->addWidget(p.empty);
  p.list->addStretch();
  p.scroll->setWidget(inner);
  new WidthFollower(p.scroll->viewport(), inner);
  pages_->addWidget(p.scroll);
  return pageMap_.insert(sid, p).value();
}

void ChatPanel::scrollDown(const QString& sid) {
  QScrollArea* sa = page(sid).scroll;
  QTimer::singleShot(0, sa, [sa]() { sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->maximum()); });
}

void ChatPanel::addRow(const QString& sid, QWidget* w, Qt::Alignment align) {
  Page& pg = page(sid);
  if (pg.empty) { pg.empty->hide(); }
  auto* row = new QHBoxLayout;
  row->setContentsMargins(0, 0, 0, 0);
  if (align & Qt::AlignRight) row->addStretch(1);
  if (align & Qt::AlignHCenter) row->addStretch(1);
  row->addWidget(w, align ? 0 : 1);
  if (align & Qt::AlignLeft) row->addStretch(1);
  if (align & Qt::AlignHCenter) row->addStretch(1);
  pg.list->addLayout(row);
  scrollDown(sid);
}

QLabel* ChatPanel::bubble(const QString& sid, const QString& text, bool mine, const QImage& shot, const QStringList& marks,
                          const QVector<Mark>& sentMarks) {
  auto* frame = new QFrame;
  frame->setObjectName(mine ? "bubbleMine" : "bubbleClaude");
  frame->setMaximumWidth(mine ? 460 : 16777215);
  auto* v = new QVBoxLayout(frame);
  v->setContentsMargins(12, 9, 12, 9);
  v->setSpacing(7);
  if (!shot.isNull()) {
    auto* img = new QLabel(frame);
    img->setPixmap(rounded(shot, 280, devicePixelRatioF()));
    img->setToolTip(mine ? "Attached image" : "Local render");
    if (!sentMarks.isEmpty()) {
      img->setToolTip("The view you sent · click to show these marks on the model again");
      img->setProperty("recallIndex", -1);
      img->setCursor(Qt::PointingHandCursor);
      img->installEventFilter(this);
    }
    v->addWidget(img);
  }
  if (!sentMarks.isEmpty()) {
    recall_[frame] = sentMarks;
    connect(frame, &QObject::destroyed, this, [this, frame]() { recall_.remove(frame); });
  }
  for (int i = 0; i < marks.size(); ++i) {
    auto* l = new QLabel(marks[i], frame);
    l->setTextFormat(Qt::RichText);
    l->setWordWrap(true);
    if (i < sentMarks.size()) {
      l->setProperty("recallIndex", i);
      l->setCursor(Qt::PointingHandCursor);
      l->setToolTip("Show this mark on the model again");
      l->installEventFilter(this);
    }
    v->addWidget(l);
  }
  auto* l = new QLabel(frame);
  l->setTextFormat(mine ? Qt::PlainText : Qt::MarkdownText);
  l->setText(mine ? breakable(text) : linkFeatureRefs(text));
  l->setWordWrap(true);
  l->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
  // "#3" in Claude's text links to feature #3 in the tree; other links open in the browser.
  connect(l, &QLabel::linkActivated, this, [this](const QString& url) {
    if (int n = featureRefNumber(url)) win_->selectFeatureNumber(n);
    else QDesktopServices::openUrl(QUrl(url));
  });
  connect(l, &QLabel::linkHovered, l, [l](const QString& url) {
    int n = featureRefNumber(url);
    l->setToolTip(n ? QString("Select feature #%1 in the tree and on the model").arg(n) : url);
  });
  l->setVisible(!text.isEmpty() || !mine);
  v->addWidget(l);
  addRow(sid, frame, mine ? Qt::AlignRight : Qt::Alignment());
  return l;
}

void ChatPanel::addStep(const QString& sid, const QString& text, bool error) {
  auto* l = new QLabel("› " + breakable(text));
  l->setWordWrap(true);
  l->setStyleSheet(theme::css(QString("color: %1; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 8.5pt; padding-left: 4px;")
                                  .arg(error ? "{danger}" : "{muted}")));
  addRow(sid, l);
  page(sid).live = nullptr;
}

void ChatPanel::addNote(const QString& sid, const QString& text) {
  auto* l = new QLabel(text);
  l->setWordWrap(true);
  l->setAlignment(Qt::AlignCenter);
  l->setObjectName("panelHint");
  addRow(sid, l);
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
    addRow(sid, card);
    pg.live = nullptr;  // text after the card starts a new bubble
  }
  delete card->layout();
  for (QWidget* w : card->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) w->deleteLater();
  auto* lay = new QVBoxLayout(card);
  lay->setContentsMargins(12, 9, 8, 9);
  lay->setSpacing(3);
  auto* title = new QLabel(change ? theme::css("<b>Changes</b>&nbsp;&nbsp;<span style='color:{muted}'>click to show · ↶ to undo one</span>")
                                  : theme::css("<b>Changes</b>&nbsp;&nbsp;<span style='color:{muted}'>undone</span>"));
  lay->addWidget(title);
  if (!change) return;
  for (size_t i = 0; i < change->lines.size(); ++i) {
    auto* row = new QHBoxLayout;
    QString id = QString::fromStdString(change->ids[i]);
    std::string op = change->ops[i].value("op", "");
    QString color = op == "insert" ? theme::t().ok.name() : op == "delete" ? theme::t().danger.name() : "#3e7bfa";
    auto* line = new ClickLabel(breakable(QString::fromStdString(change->lines[i])));
    line->setTextFormat(Qt::PlainText);
    line->setWordWrap(true);
    line->setCursor(Qt::PointingHandCursor);
    line->setAttribute(Qt::WA_Hover);
    line->setStyleSheet(theme::css(QString("QLabel { border-left: 3px solid %1; padding: 3px 8px; background: transparent; }"
                                           "QLabel:hover { background: {text6}; }").arg(color)));
    line->onClick = [this, id]() {
      if (!id.isEmpty()) win_->viewer()->highlightFeatures({id});
    };
    auto* undo = new QToolButton;
    undo->setIcon(theme::icon("undo", theme::t().muted));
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

// ── marks in the composer ─────────────────────────────────────────────────────────

void ChatPanel::rebuildMarks() {
  int newest = markup_->isEmpty() ? 0 : markup_->marks().back().uid;
  bool added = newest && !markRows_.contains(newest);
  for (QWidget* w : markRows_) w->deleteLater();
  markRows_.clear();
  const auto& marks = markup_->marks();
  for (int i = 0; i < marks.size(); ++i) {
    const Mark& m = marks[i];
    auto* row = new QFrame(marksBox_);
    row->setObjectName("markRow");
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(6, 4, 4, 4);
    h->setSpacing(7);
    auto* badge = new QToolButton(row);
    badge->setIcon(QIcon(theme::badge(i + 1, theme::markColor(m.intent), 20)));
    badge->setIconSize(QSize(20, 20));
    badge->setToolTip("Show it on the model");
    badge->setStyleSheet("QToolButton { padding: 0; }");
    int uid = m.uid;
    connect(badge, &QToolButton::clicked, this, [this, uid]() { emit markup_->focusRequested(uid); });
    auto* kind = new QLabel(markTypeLabel(m.type) + (m.type == "measure" ? " " + m.measureText() : QString()), row);
    kind->setObjectName("panelHint");
    auto* note = new QLineEdit(m.note, row);
    note->setPlaceholderText(m.type == "measure" ? "Note (optional)" : m.intent == "remove" ? "What should go?" : m.intent == "add" ? "What should be added?" : "What should change here?");
    connect(note, &QLineEdit::textEdited, this, [this, uid](const QString& t) { markup_->setNote(uid, t); });
    connect(note, &QLineEdit::returnPressed, this, [this]() { input_->setFocus(); });
    auto* del = new QToolButton(row);
    del->setIcon(theme::icon("close", theme::t().muted));
    del->setIconSize(QSize(14, 14));
    del->setToolTip("Remove this mark");
    connect(del, &QToolButton::clicked, this, [this, uid]() { markup_->remove(uid); });
    h->addWidget(badge);
    h->addWidget(kind);
    h->addWidget(note, 1);
    h->addWidget(del);
    marksLay_->addWidget(row);
    markRows_[uid] = row;
    // Clicking the row (not its note field) shows the mark on the model.
    row->setProperty("markUid", uid);
    row->setCursor(Qt::PointingHandCursor);
    row->setToolTip("Click to show it on the model");
    row->installEventFilter(this);
  }
  marksBox_->setVisible(!marks.isEmpty());
  updateComposer();
  if (added) focusMarkNote(newest);
}

void ChatPanel::focusMarkNote(int uid) {
  QWidget* row = markRows_.value(uid);
  if (!row) return;
  if (auto* e = row->findChild<QLineEdit*>()) QTimer::singleShot(0, e, [e]() { e->setFocus(); });
}

void ChatPanel::focusInput() { input_->setFocus(); }

void ChatPanel::sendText(const QString& text) {
  input_->setPlainText(text);
  send();
}

void ChatPanel::fitInput() {
  // A plain text document's layout measures its height in lines (wrapped lines included).
  QFontMetrics fm(input_->font());
  int lines = std::max(1, input_->document()->documentLayout()->documentSize().toSize().height());
  int h = std::clamp(lines * fm.lineSpacing() + 14, fm.lineSpacing() * 2 + 14, fm.lineSpacing() * 8 + 14);
  input_->setFixedHeight(h);
}

bool ChatPanel::canSubmit() const {
  auto* p = app(current());
  return !anyBusy() || (p && (p->busy() || followUps_.contains(p->id())));
}

bool ChatPanel::wantsSteer() const {
  auto* p = app(current());
  return p && p->busy() && p->model()=="gpt" && !p->desktopOwned() &&
         QSettings().value("steerCodex",true).toBool();
}

void ChatPanel::updateComposer() {
  const bool hasText = !input_->toPlainText().trimmed().isEmpty();
  const int n = markup_->count();
  const int sheets = int(pendingSheets().size());
  const bool queue = anyBusy() && canSubmit();
  const bool steer = queue && wantsSteer();
  sendBtn_->setEnabled(canSubmit() && (hasText || n > 0 || sheets > 0));
  sendBtn_->setToolTip(steer ? "Steer now (Enter) · Queue instead (Ctrl+Enter)" :
                       queue ? "Queue for the next turn (Enter)" : "Send (Enter)");
  const auto count = followUps_.contains(current()) ? followUps_[current()].size() : 0;
  stopBtn_->setToolTip(count ? "Stop and cancel queued messages" : "Stop");
  QStringList going;
  if (n) going << QString("%1 mark%2").arg(n).arg(n > 1 ? "s" : "");
  if (sheets) going << QString("%1 sketch sheet%2").arg(sheets).arg(sheets > 1 ? "s" : "");
  hint_->setText(going.isEmpty() ? (count ? QString("%1 queued").arg(count) :
                 steer ? "Enter to steer · Ctrl+Enter to queue" :
                 queue ? "Enter to queue a follow-up" : "Draw on the model to point at things")
                                 : going.join(" and ") + (n + sheets > 1 ? " go" : " goes") + " with your message");
  input_->setPlaceholderText(n || sheets ? "Anything else? (optional)" :
                             steer ? "Guide the current reply…" :
                             queue ? "Queue a follow-up…" : "Ask AI to build or change the part…");
}

// ── sending ──────────────────────────────────────────────────────────────────────

void ChatPanel::send(bool queueOnly) {
  if (!canSubmit()) return;
  QString text = input_->toPlainText().trimmed();
  const std::vector<json> sheets = pendingSheets();
  if (text.isEmpty() && markup_->isEmpty() && sheets.empty()) return;
  QString sid = current();
  if (sid.isEmpty()) {  // no session yet: start one, seamlessly
    ClaudeProcess* p = newAppSession();
    sessions_->setCurrentIndex(sessions_->findData(p->id()));
    sid = p->id();
  }
  Sent msg;
  QStringList markLines;
  QImage shot;
  QString full = text;
  if (!markup_->isEmpty()) {
    shot = win_->viewShot();
    if (!shot.isNull()) msg.images << shot;
    full += QString(full.isEmpty() ? "" : "\n\n") +
            "Markup on the model (numbers match the badges in the screenshot; coordinates in mm, model space):\n" +
            markup_->describe([this](const QString& id) { return win_->ownerLabel(id); });
    const auto& marks = markup_->marks();
    for (int i = 0; i < marks.size(); ++i) {
      const Mark& m = marks[i];
      QString note = m.note.trimmed().isEmpty() ? theme::css("<span style='color:{muted}'>" + markTypeLabel(m.type) + "</span>") : m.note.toHtmlEscaped();
      markLines << QString("<span style='background:%1;color:white;border-radius:8px;font-weight:600'>&nbsp;%2&nbsp;</span>&nbsp; %3")
                       .arg(theme::markColor(m.intent).name()).arg(i + 1).arg(note);
    }
  }
  if (!sheets.empty()) {
    full += QString(full.isEmpty() ? "" : "\n\n") +
            "Sketchbook (design intent for a new part, drawn on blank 2D sheets in mm; build it as proper parametric "
            "features with named dimensions, not by tracing the lines; an image of each sheet comes with the message):";
    const json all = win_->sheets();
    for (const json& s : sheets) {
      int number = 0;
      for (size_t i = 0; i < all.size(); ++i)
        if (all[i].value("id", "") == s.value("id", "")) number = int(i) + 1;
      full += "\n" + sheet::describe(s, number);
      QImage img = SheetView::render(s, QSize(1000, 750));
      msg.images << img;
      if (shot.isNull()) shot = img;
      markLines << QString("<b>S%1</b>&nbsp; %2 <span style='color:%3'>(%4)</span>")
                       .arg(number)
                       .arg(QString::fromStdString(s.value("name", "")).toHtmlEscaped(), theme::t().muted.name(), sheet::summary(s));
      msg.sheets[s.value("id", "")] = s.dump();
    }
  }
  QString sel = win_->selectionContext();
  if (!sel.isEmpty()) full += "\n\n[Selected in the app: " + sel + "]";
  msg.text = full;
  input_->clear();
  const QVector<Mark> sentMarks = markup_->marks();
  markup_->clear();
  win_->viewer()->hideRecalled();
  auto* body = bubble(sid, text, true, shot, markLines, sentMarks);
  if (!sel.isEmpty()) addNote(sid, "with your selection: " + sel);
  if (anyBusy()) {
    auto* cancel = new QPushButton("Queued · Cancel", body->parentWidget());
    cancel->setObjectName("cancelFollowUp");
    cancel->setProperty("ghost",true);
    body->parentWidget()->layout()->addWidget(cancel);
    const bool steer = !queueOnly && wantsSteer();
    followUps_[sid].append({std::move(msg),cancel,steer,{}});
    connect(cancel,&QPushButton::clicked,this,[this,sid,cancel] {
      auto it = followUps_.find(sid);
      if (it==followUps_.end()) return;
      it->removeIf([cancel](const FollowUp& f) { return f.cancel==cancel; });
      if (it->isEmpty()) followUps_.erase(it);
      cancel->setText("Canceled");
      cancel->setEnabled(false);
      updateComposer();
    });
    if (steer) steerPending(app(sid));
    updateComposer();
    return;
  }
  deliver(sid, msg);
  refreshSessions();
}

void ChatPanel::steerPending(ClaudeProcess* p) {
  auto it = followUps_.find(p->id());
  if (it==followUps_.end()) return;
  for (auto& f : *it) {
    if (!f.steer || !f.request.isEmpty()) continue;
    const QString key = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!p->steer(key,f.message.text,f.message.images)) return;
    f.request = key;
    f.cancel->setEnabled(false);
    f.cancel->setText("Steering…");
  }
}

void ChatPanel::cancelFollowUps(const QString& sid) {
  for (const auto& f : followUps_.take(sid)) {
    f.cancel->setText(f.request.isEmpty() ? "Not sent" : "Delivery unconfirmed");
    f.cancel->setEnabled(false);
  }
  updateComposer();
}

void ChatPanel::sendNext(ClaudeProcess* p) {
  const auto sid = p->id();
  auto it = followUps_.find(sid);
  if (it==followUps_.end() || p->busy()) return;
  // A lost acknowledgement must never cause a second edit, even when an
  // explicit queue entry came first. Never steer a different turn either.
  for (auto f=it->begin(); f!=it->end();) {
    if (f->request.isEmpty()) {
      f->steer = false;
      ++f;
    } else {
      f->cancel->setText("Delivery unconfirmed");
      f=it->erase(f);
    }
  }
  if (it->isEmpty()) { followUps_.erase(it); refreshSessions(); return; }
  auto next = it->takeFirst();
  if (it->isEmpty()) followUps_.erase(it);
  next.cancel->hide();
  next.cancel->deleteLater();
  deliver(sid,next.message);
  refreshSessions();
}

void ChatPanel::deliver(const QString& sid, const Sent& msg) {
  for (const auto& [id, data] : msg.sheets) sentSheets_[id] = data;
  relay_->newTurn();
  page(sid).live = nullptr;
  lastSent_[sid] = msg;
  if (ClaudeProcess* p = app(sid)) {
    p->configure(relay_->mcpUrl(p->id()), relay_->token(), systemPrompt());
    wire(p);
    // The model as it is now, so Claude can start editing without a cad_read round trip
    // (docs/AGENT_SPEED.md). Built at send time, so a retry gets the current model too.
    // An "auto" chat plans new parts on the default model and does edits on a fast one.
    const bool plan = ClaudeProcess::isPlanning(msg.text, win_->model()->doc().value("features", json::array()).empty());
    p->send(p->withHistory(msg.text) + "\n\n[The model now (what cad_read gives; no need to read it again):\n" + relay_->messageContext() + "]", msg.images, plan);
  } else {
    json m = {{"text", msg.text.toStdString()}};
    if (!msg.images.isEmpty()) m["image"] = Relay::pngBase64(msg.images.first()).toStdString();
    relay_->deliver(sid, m);
    if (RelaySession* s = relay_->session(sid); s && !s->working && !s->listening)
      addNote(sid, "Waiting for this session to listen. In Claude, say “listen to the CAD app”.");
  }
}

void ChatPanel::wire(ClaudeProcess* p) {
  if (wired_.contains(p)) return;  // connect once (Qt::UniqueConnection does not work with lambdas)
  wired_.insert(p);
  connect(p,&ClaudeProcess::steerReady,this,[this,p] { steerPending(p); });
  connect(p,&ClaudeProcess::steerResult,this,[this,p](const QString& key,bool accepted) {
    auto it = followUps_.find(p->id());
    if (it==followUps_.end()) return;
    for (auto f=it->begin(); f!=it->end(); ++f) {
      if (f->request!=key) continue;
      if (!accepted) {
        f->request.clear();
        f->steer = false;
        f->cancel->setEnabled(true);
        f->cancel->setText("Queued · Cancel");
      } else {
        for (const auto& [id,data] : f->message.sheets) sentSheets_[id] = data;
        p->withHistory(f->message.text);
        f->cancel->hide();
        f->cancel->deleteLater();
        it->erase(f);
        if (it->isEmpty()) followUps_.erase(it);
      }
      updateComposer();
      return;
    }
  });
  connect(p, &ClaudeProcess::delta, this, [this, p](const QString& t) {
    Page& pg = page(p->id());
    if (!pg.live) { pg.liveText.clear(); pg.live = bubble(p->id(), "", false); }
    pg.liveText += t;
    pg.live->setText(linkFeatureRefs(pg.liveText));
    scrollDown(p->id());
  });
  connect(p, &ClaudeProcess::text, this, [this, p](const QString& t) {
    Page& pg = page(p->id());
    if (p->model() != "gpt" && isAuthError(t)) {
      if (pg.live) { pg.live->parentWidget()->hide(); pg.live = nullptr; }
      needSignIn(p->id());
      return;
    }
    p->remember(t);
    if (p->model()=="gpt") lastItem_[p->nativeId()] = p->codexItem();
    else lastItem_.remove(p->nativeId());
    if (!p->nativeId().isEmpty()) lastReply_[p->nativeId()] = t;
    if (pg.live) pg.live->setText(linkFeatureRefs(t));
    else bubble(p->id(), t, false);
    pg.live = nullptr;
  });
  connect(p, &ClaudeProcess::toolUse, this, [this, p](const QString& name, const QJsonObject& input) {
    QString what = describeTool(name, input);
    markTiming(p->id(), &TurnTiming::firstTool);
    if (name == "cad_edit") markTiming(p->id(), &TurnTiming::firstEdit);
    timing_[p->id()].tools++;
    activity_[p->id()] = what + "…";
    addStep(p->id(), what);
    updateProgress();
  });
  connect(p, &ClaudeProcess::delta, this, [this, p]() {
    markTiming(p->id(), &TurnTiming::firstText);
    if (activity_.value(p->id()) != "Writing…") { activity_[p->id()] = "Writing…"; updateProgress(); }
  });
  // Thinking: the status line shows the end of the latest thought, so a long think isn't a
  // frozen "Thinking…".
  connect(p, &ClaudeProcess::thinking, this, [this, p](const QString& t) {
    QString& th = timing_[p->id()].thought;
    th = (th + t).right(400);
    QString tail = th.simplified();
    int cut = std::max(tail.lastIndexOf(". ", tail.size() - 3), tail.lastIndexOf("\n"));
    if (cut > 0 && tail.size() - cut > 20) tail = tail.mid(cut + 2);
    if (tail.size() > 80) tail = "…" + tail.right(80);
    activity_[p->id()] = "Thinking: " + tail;
    updateProgress();
  });
  // A tool call is being written: say so right away (a big cad_edit takes a while to stream).
  connect(p, &ClaudeProcess::toolStarting, this, [this, p](const QString& name) {
    QString what = name == "cad_edit" ? "Preparing an edit"
                 : name == "cad_reply" ? "Writing a reply"
                 : name.startsWith("cad_") ? describeTool(name, {})
                 : name.startsWith("mcp__") ? describeTool(name, {})   // "kicad: get board info"
                 : "Using " + name;
    activity_[p->id()] = what + "…";
    updateProgress();
  });
  connect(p, &ClaudeProcess::toolError, this, [this, p](const QString& t) { addStep(p->id(), t.left(300), true); });
  connect(p, &ClaudeProcess::error, this, [this, p](const QString& t) {
    cancelFollowUps(p->id());
    if (p->model() != "gpt" && isAuthError(t)) needSignIn(p->id());
    else if (!retry_.contains(p->id())) addNote(p->id(), t);
  });
  connect(p,&ClaudeProcess::sharedProgress,this,[this,p](const QString& state) {
    activity_[p->id()] = state;
    updateComposer();
    updateProgress();
  });
  connect(p, &ClaudeProcess::busyChanged, this, [this, p](bool busy) {
    if (busy) {
      turnStart_[p->id()] = QDateTime::currentMSecsSinceEpoch();
      timing_[p->id()] = {};
      activity_[p->id()] = "Thinking…";
      progressTimer_->start();
    } else {
      finishTiming(p);
      activity_.remove(p->id());
      turnStart_.remove(p->id());
      bool any = false;
      for (ClaudeProcess* a : apps_) any |= a->busy();
      if (!any) progressTimer_->stop();
      // Let the provider finish handling its result before starting a new
      // turn. Keep the queue bound to the original chat across tab switches.
      if (followUps_.contains(p->id())) QTimer::singleShot(0,this,[this,p] { sendNext(p); });
    }
    refreshSessions();
    emit busyChanged();
    updateProgress();
  });
  connect(p, &ClaudeProcess::startedChanged, this, [this]() { saveAppSessions(); refreshSessions(); });
  connect(p, &ClaudeProcess::permissionRequest, this, [this, p](const QString& rid, const QString& tool, const QJsonObject& input) {
    activity_[p->id()] = "Waiting for your OK…";
    addPermissionCard(p, rid, tool, input);
    updateProgress();
  });
  connect(p, &ClaudeProcess::permissionsDropped, this, [this]() {
    for (const QString& rid : permCards_.keys()) closePermissionCard(rid, "No longer needed");
  });
}

// ── permission cards ─────────────────────────────────────────────────────────────

QString ChatPanel::toolDetail(const QString& tool, const QJsonObject& in) const {
  if (in.contains("command")) return in["command"].toString();
  if (in.contains("file_path")) return QDir::toNativeSeparators(in["file_path"].toString());
  if (in.contains("url")) return in["url"].toString();
  if (in.contains("path")) return QDir::toNativeSeparators(in["path"].toString());
  if (in.contains("pattern")) return in["pattern"].toString();
  if (in.contains("query")) return in["query"].toString();
  QString all = QString::fromUtf8(QJsonDocument(in).toJson(QJsonDocument::Compact));
  return all.size() > 400 ? all.left(400) + "…" : (all == "{}" ? tool : all);
}

void ChatPanel::addPermissionCard(ClaudeProcess* p, const QString& rid, const QString& tool, const QJsonObject& input) {
  auto* card = new QFrame;
  card->setObjectName("loginCard");
  auto* v = new QVBoxLayout(card);
  v->setContentsMargins(14, 12, 14, 12);
  v->setSpacing(8);
  auto* title = new QLabel("<b>Allow this?</b>&nbsp; " + describeTool(tool, input).toHtmlEscaped(), card);
  title->setWordWrap(true);
  v->addWidget(title);
  auto* detail = new QLabel(breakable(toolDetail(tool, input)), card);
  detail->setWordWrap(true);
  detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
  detail->setStyleSheet(theme::css("font-family: 'Cascadia Mono', Consolas, monospace; font-size: 8.5pt; color: {muted};"));
  v->addWidget(detail);
  auto* row = new QHBoxLayout;
  auto* allow = new QPushButton("Allow", card);
  allow->setProperty("primary", true);
  QString short_ = tool.startsWith("mcp__") ? tool.section("__", 1, 1) + " " + tool.section("__", 2) : tool;
  auto* always = new QPushButton("Always allow " + short_, card);
  auto* deny = new QPushButton("Deny", card);
  deny->setProperty("ghost", true);
  for (QPushButton* b : {allow, always, deny}) b->setCursor(Qt::PointingHandCursor);
  QPointer<ClaudeProcess> pp = p;
  auto answer = [this, pp, rid](bool ok, bool always) {
    if (pp) pp->answerPermission(rid, ok, always);
    closePermissionCard(rid, ok ? (always ? "✓ Allowed (always, in this chat)" : "✓ Allowed") : "Denied");
    if (pp && pp->busy()) { activity_[pp->id()] = "Working…"; updateProgress(); }
  };
  connect(allow, &QPushButton::clicked, this, [answer]() { answer(true, false); });
  connect(always, &QPushButton::clicked, this, [answer]() { answer(true, true); });
  connect(deny, &QPushButton::clicked, this, [answer]() { answer(false, false); });
  row->addWidget(allow);
  row->addWidget(always);
  row->addWidget(deny);
  row->addStretch();
  v->addLayout(row);
  permCards_[rid] = card;
  addRow(p->id(), card);
  page(p->id()).live = nullptr;
  QApplication::alert(window());  // flash the taskbar if the app is in the background
}

void ChatPanel::closePermissionCard(const QString& rid, const QString& outcome) {
  QPointer<QFrame> card = permCards_.take(rid);
  if (!card) return;
  for (QPushButton* b : card->findChildren<QPushButton*>()) b->hide();
  auto* l = new QLabel(outcome, card);
  l->setObjectName("panelHint");
  card->layout()->addWidget(l);
}

// ── signing in (no terminal) ─────────────────────────────────────────────────────

bool ChatPanel::isAuthError(const QString& t) const {
  static const QRegularExpression re(R"(Failed to authenticate|not logged in|run /login|Invalid API key|OAuth (session|token)[^.]*expired)",
                                     QRegularExpression::CaseInsensitiveOption);
  return re.match(t).hasMatch();
}

void ChatPanel::needSignIn(const QString& sid) {
  cancelFollowUps(sid);
  if (lastSent_.contains(sid)) retry_[sid] = lastSent_[sid];
  for (const QPointer<QFrame>& c : signInCards_) if (c && c->property("sid").toString() == sid) return;
  auto* card = new QFrame;
  card->setObjectName("loginCard");
  card->setProperty("sid", sid);
  signInCards_ << card;
  addRow(sid, card);
  refreshSignInCards();
  refreshSessions();
}

void ChatPanel::refreshSignInCards() {
  for (const QPointer<QFrame>& cardPtr : signInCards_) {
    QFrame* card = cardPtr;
    if (!card) continue;
    delete card->layout();
    for (QWidget* w : card->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) w->deleteLater();
    auto* v = new QVBoxLayout(card);
    v->setContentsMargins(14, 12, 14, 12);
    v->setSpacing(8);
    auto* title = new QLabel("<b>Sign in to Claude</b>", card);
    auto* text = new QLabel("Claude needs you to sign in (or your sign-in expired). Your message is sent again once you're in.", card);
    text->setWordWrap(true);
    v->addWidget(title);
    v->addWidget(text);
    if (!signInError_.isEmpty()) {
      auto* err = new QLabel(signInError_, card);
      err->setWordWrap(true);
      err->setStyleSheet(theme::css("color: {danger};"));
      v->addWidget(err);
    }
    if (!signIn_->running()) {
      auto* b = new QPushButton(signInError_.isEmpty() ? "Sign in" : "Try again", card);
      b->setProperty("primary", true);
      b->setCursor(Qt::PointingHandCursor);
      connect(b, &QPushButton::clicked, this, [this]() { signInError_.clear(); signIn_->start(); });
      auto* row = new QHBoxLayout;
      row->addWidget(b);
      row->addStretch();
      v->addLayout(row);
      continue;
    }
    auto* wait = new QLabel(card);
    wait->setTextFormat(Qt::RichText);
    wait->setOpenExternalLinks(true);
    wait->setWordWrap(true);
    wait->setText(theme::css("<span style='color:{muted}'>Finish signing in in your browser.</span>") +
                  (signIn_->url().isEmpty() ? QString() : QString(" <a href='%1'>Browser didn't open?</a>").arg(signIn_->url().toHtmlEscaped())));
    v->addWidget(wait);
    auto* row = new QHBoxLayout;
    auto* code = new QLineEdit(card);
    code->setPlaceholderText("Code from the page, if it shows one");
    auto* submit = new QPushButton("Submit", card);
    submit->setProperty("primary", true);
    auto go = [this, code, submit]() {
      if (code->text().trimmed().isEmpty()) return;
      submit->setEnabled(false);
      signIn_->submitCode(code->text());
    };
    connect(submit, &QPushButton::clicked, this, go);
    connect(code, &QLineEdit::returnPressed, this, go);
    auto* cancel = new QPushButton("Cancel", card);
    cancel->setProperty("ghost", true);
    connect(cancel, &QPushButton::clicked, this, [this]() { signIn_->cancel(); });
    row->addWidget(code, 1);
    row->addWidget(submit);
    v->addLayout(row);
    auto* r2 = new QHBoxLayout;
    r2->addWidget(cancel);
    r2->addStretch();
    v->addLayout(r2);
  }
  refreshSessions();
}

// ── misc ─────────────────────────────────────────────────────────────────────────

bool ChatPanel::eventFilter(QObject* o, QEvent* e) {
  if (e->type() == QEvent::MouseButtonPress && o->property("markUid").isValid()) {
    emit markup_->focusRequested(o->property("markUid").toInt());
    return false;
  }
  // A row (or the screenshot) of a sent message: show those marks on the model again.
  if (e->type() == QEvent::MouseButtonPress && o->property("recallIndex").isValid()) {
    QObject* frame = o->parent();
    if (recall_.contains(frame)) {
      win_->viewer()->showRecalled(recall_.value(frame), o->property("recallIndex").toInt());
      win_->showModel();
    }
    return true;
  }
  if (e->type() == QEvent::MouseButtonRelease && o->property("suggestion").isValid()) {
    input_->setPlainText(o->property("suggestion").toString());
    input_->setFocus();
    input_->moveCursor(QTextCursor::End);
    return true;
  }
  if (o == input_ && e->type() == QEvent::KeyPress) {
    auto* k = static_cast<QKeyEvent*>(e);
    if ((k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) && !(k->modifiers() & Qt::ShiftModifier)) {
      send(k->modifiers().testFlag(Qt::ControlModifier));
      return true;
    }
  }
  if (o == input_ && (e->type() == QEvent::FocusIn || e->type() == QEvent::FocusOut)) {
    composer_->setProperty("focused", e->type() == QEvent::FocusIn);
    repolish(composer_);
  }
  return QWidget::eventFilter(o, e);
}

void ChatPanel::selectionChanged() {
  QString sel = win_->selectionContext();
  selection_->setText(sel.isEmpty() ? "" : "Goes with your message: " + sel);
  selection_->setVisible(!sel.isEmpty());
}

void ChatPanel::setDark(bool dark) {
  dark_ = dark;
  newBtn_->setIcon(theme::icon("plus"));
  stopBtn_->setIcon(theme::icon("stop", theme::t().panel));
  rebuildMarks();
  refreshSessions();
}

void ChatPanel::showConnectHelp() {
  QDialog d(this);
  d.setWindowTitle("Provider sessions");
  auto* lay = new QVBoxLayout(&d);
  lay->setContentsMargins(18, 16, 18, 14);
  QString id = current();
  QString text;
  if (ClaudeProcess* p = app(id); p && !p->nativeId().isEmpty()) {
    text += "<b>Resume this chat in a terminal</b><br><code>" +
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
  if (auto* p = app(id); p && !p->nativeId().isEmpty()) {
    auto* resume = buttons->addButton("Copy resume command", QDialogButtonBox::ActionRole);
    connect(resume,&QPushButton::clicked,&d,[p] { QApplication::clipboard()->setText(p->resumeCommand()); });
  }
  auto* copy = buttons->addButton("Copy MCP setup command", QDialogButtonBox::ActionRole);
  connect(copy, &QPushButton::clicked, &d, [add]() { QApplication::clipboard()->setText(add); });
  connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
  lay->addWidget(buttons);
  d.exec();
}

void ChatPanel::shutdown() {
  followUps_.clear();
  saveAppSessions();
  signIn_->cancel();
  for (ClaudeProcess* p : apps_) p->close();
}

std::vector<json> ChatPanel::pendingSheets() const {
  std::vector<json> out;
  for (const json& s : win_->sheets()) {
    if (!sheet::count(s)) continue;
    const auto id = s.value("id", "");
    const auto it = sentSheets_.find(id);
    const std::string* last = it == sentSheets_.end() ? nullptr : &it->second;
    auto queued = followUps_.constFind(current());
    if (queued!=followUps_.cend()) {
      for (const auto& f : *queued) {
        auto q = f.message.sheets.find(id);
        if (q!=f.message.sheets.end()) last = &q->second;
      }
    }
    if (!last || *last != s.dump()) out.push_back(s);
  }
  return out;
}

// ── progress ─────────────────────────────────────────────────────────────────────

QString ChatPanel::describeTool(const QString& name, const QJsonObject& in) const {
  auto feature = [this](const QString& id) {
    QString l = win_->ownerLabel(id);  // feature #3 "Upright wall" [wall]
    l.remove(QRegularExpression(R"(\s*\[[^\]]*\]$)"));
    return l.startsWith("feature ") ? l.mid(8) : l;
  };
  if (name == "cad_read") {
    QString what = in["what"].toString("summary");
    if (what == "feature") return "Reading " + feature(in["id"].toString());
    if (what == "playbook") return "Reading the modeling playbook";
    if (what == "document") return "Reading the whole document";
    return "Reading the model";
  }
  if (name == "cad_edit") {
    QStringList parts;
    for (const QJsonValue& v : in["ops"].toArray()) {
      QJsonObject op = v.toObject();
      QString kind = op["op"].toString();
      if (kind == "insert") {
        QJsonObject f = op["feature"].toObject();
        parts << "adding \"" + f["name"].toString(f["id"].toString()) + "\"";
      } else if (kind == "param") {
        parts << "parameter " + op["name"].toString();
      } else if (kind == "delete") {
        parts << "deleting " + feature(op["id"].toString());
      } else if (op.contains("id") && !op["id"].isNull()) {
        parts << feature(op["id"].toString());
      } else if (!kind.isEmpty()) {
        parts << kind;
      }
    }
    parts.removeDuplicates();
    QString list = parts.mid(0, 3).join(", ") + (parts.size() > 3 ? QString(" and %1 more").arg(parts.size() - 3) : QString());
    QString summary = in["summary"].toString();
    return "Editing " + (list.isEmpty() ? QString("the model") : list) + (summary.isEmpty() ? QString() : " (" + summary + ")");
  }
  if (name == "cad_select") return "Testing a selector on the " + in["kind"].toString("faces");
  if (name == "cad_flex") return QString("Flex-testing the parameters");
  if (name == "cad_view") return "Looking at the " + (in["view"].toString().isEmpty() ? QString("view") : in["view"].toString() + " view");
  if (name == "cad_export_step") return "Exporting a STEP file";
  if (name == "cad_open_bambu") return "Opening the part in Bambu Studio";
  if (name == "cad_save") return "Saving the model as \"" + in["name"].toString() + "\"";
  if (name == "cad_open") return "Opening \"" + in["name"].toString(in["path"].toString()) + "\"";
  // Claude Code's own tools and other MCP servers.
  auto file = [](const QJsonValue& v) { return QFileInfo(v.toString()).fileName(); };
  auto clip = [](QString t) { t = t.simplified(); return t.size() > 70 ? t.left(70) + "…" : t; };
  if (name == "Bash" || name == "PowerShell")
    return in.contains("description") ? clip(in["description"].toString()) : "Running " + clip(in["command"].toString());
  if (name == "Read") return "Reading " + file(in["file_path"]);
  if (name == "Edit" || name == "MultiEdit") return "Editing " + file(in["file_path"]);
  if (name == "Write") return "Writing " + file(in["file_path"]);
  if (name == "NotebookEdit") return "Editing " + file(in["notebook_path"]);
  if (name == "Grep") return "Searching for " + clip(in["pattern"].toString());
  if (name == "Glob") return "Looking for files " + clip(in["pattern"].toString());
  if (name == "WebFetch") return "Reading " + QUrl(in["url"].toString()).host();
  if (name == "WebSearch") return "Searching the web for " + clip(in["query"].toString());
  if (name == "Task" || name == "Agent") return "Running a helper: " + clip(in["description"].toString());
  if (name == "TodoWrite") return "Planning the steps";
  if (name.startsWith("mcp__")) {  // mcp__fusion__fusion_mcp_execute -> "fusion: fusion mcp execute"
    QString server = name.section("__", 1, 1), tool = name.section("__", 2);
    return server + ": " + tool.replace('_', ' ');
  }
  return name;
}

void ChatPanel::markTiming(const QString& sid, qint64 TurnTiming::*field) {
  TurnTiming& t = timing_[sid];
  qint64 t0 = turnStart_.value(sid, 0);
  if (t.*field < 0 && t0) t.*field = QDateTime::currentMSecsSinceEpoch() - t0;
}

// The turn ended: show how long it took in the status line, and log it to turns.log (next to
// the settings) so prompt speed can be compared over time.
void ChatPanel::finishTiming(ClaudeProcess* p) {
  QString sid = p->id();
  qint64 t0 = turnStart_.value(sid, 0);
  if (!t0) return;
  TurnTiming t = timing_.take(sid);
  auto sec = [](qint64 ms) { return QString::number(ms / 1000.0, 'f', ms < 10000 ? 1 : 0) + " s"; };
  qint64 total = QDateTime::currentMSecsSinceEpoch() - t0;
  QStringList parts{"last turn " + sec(total)};
  if (t.firstEdit >= 0) parts << "first edit " + sec(t.firstEdit);
  else if (t.firstText >= 0) parts << "first text " + sec(t.firstText);
  if (t.tools) parts << QString("%1 tool%2").arg(t.tools).arg(t.tools == 1 ? "" : "s");
  lastTurn_[sid] = parts.join(", ");

  QString dir = qEnvironmentVariableIsSet("CAD_MARKUP_PROFILE") ? qEnvironmentVariable("CAD_MARKUP_PROFILE")
                                                                 : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  QDir().mkpath(dir);
  QFile f(dir + "/turns.log");
  if (f.size() > 512 * 1024) f.remove();
  auto ms = [](qint64 v) { return v < 0 ? QString("-") : QString::number(v); };
  if (f.open(QIODevice::Append | QIODevice::Text))
    f.write(QString("%1  model=%2 total_ms=%3 first_text_ms=%4 first_tool_ms=%5 first_edit_ms=%6 tools=%7\n")
                .arg(QDateTime::currentDateTime().toString(Qt::ISODate), p->model().isEmpty() ? "default" : p->model() == "auto" ? "auto-" + p->activeJob() : p->model(), ms(total),
                     ms(t.firstText), ms(t.firstTool), ms(t.firstEdit))
                .arg(t.tools)
                .toUtf8());
}

void ChatPanel::updateProgress() {
  QString id = current();
  ClaudeProcess* p = app(id);
  if (!p || !p->busy()) return;
  qint64 t0 = turnStart_.value(id, 0);
  int s = t0 ? int((QDateTime::currentMSecsSinceEpoch() - t0) / 1000) : 0;
  status_->setText(QString("%1 %2 s · %3").arg(activity_.value(id, "Working…")).arg(s).arg(p->activeLabel()));
}

void ChatPanel::showMoreMenu() {
  QMenu m(this);
  if (providers_->currentData()=="gpt") {
    auto* steer = m.addAction("Steer active Codex turns with Enter");
    steer->setCheckable(true);
    steer->setChecked(QSettings().value("steerCodex",true).toBool());
    connect(steer,&QAction::toggled,this,[this](bool on) {
      QSettings().setValue("steerCodex",on);
      updateComposer();
    });
  }
  if (ClaudeProcess* p = app(current())) {
    QAction* autoA = m.addAction("Auto-approve everything (no Allow cards)", this, [this, p](bool on) {
      p->setAutoApprove(on);
      QSettings().setValue("autoApprove", on);  // new chats start the same way
      saveAppSessions();
      refreshSessions();
    });
    autoA->setVisible(p->model() != "gpt");
    autoA->setCheckable(true);
    autoA->setChecked(p->autoApprove());
    m.addAction("Folder: " + QDir::toNativeSeparators(p->cwd()), this, [p]() { QDesktopServices::openUrl(QUrl::fromLocalFile(p->cwd())); });
    m.addSeparator();
  }
  m.addAction("Open existing Codex or Claude Code chat…",this,&ChatPanel::chooseChat);
  m.addAction("Connect a session · continue in a terminal…", this, &ChatPanel::showConnectHelp);
  m.exec(moreBtn_->mapToGlobal(QPoint(0, moreBtn_->height())));
}

QString ChatPanel::statusText() const { return status_->text(); }

bool ChatPanel::anyBusy() const {
  if (!followUps_.isEmpty()) return true;
  for (ClaudeProcess* p : apps_) if (p->busy()) return true;
  return false;
}
