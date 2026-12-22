#include "chatpanel.h"
#include "relay.h"
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QHeaderView>
#include <QLineEdit>
#include <QMessageBox>
#include <QSettings>
#include <QTreeWidget>
#include <QTimer>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>

namespace {
QString displayEffort(QString value) {
  if (value == "xhigh") return "Extra high";
  if (value.isEmpty()) return "Default";
  value[0] = value[0].toUpper();
  return value;
}

void selectValue(QComboBox* box, const QString& id, const QString& fallback) {
  int i = box->findData(id);
  if (i < 0) {
    box->addItem(fallback,id);
    i = box->count()-1;
  }
  box->setCurrentIndex(i);
  box->setToolTip(box->accessibleName()+" · "+box->currentText());
}

QString effortKey(const QString& model, const QString& codex) {
  return "effort/" + (model == "gpt" ? "codex-" + codex : "claude-" + model);
}
} // namespace

QString ChatPanel::defaultCodex() const {
  return qEnvironmentVariable("CAD_MARKUP_CODEX_MODEL",QSettings().value("codexModel").toString());
}

QString ChatPanel::defaultEffort(const QString& model) const {
  if (model == "auto") return {};
  return qEnvironmentVariable("CAD_MARKUP_EFFORT",QSettings().value(effortKey(model,defaultCodex())).toString());
}

void ChatPanel::setupChatOptions(QVBoxLayout* layout) {
  catalog_ = ProviderChats::models();
  auto* row = new QHBoxLayout;
  row->setSpacing(5);
  auto add = [this,row](const QString& name, int stretch) {
    auto* column = new QVBoxLayout;
    column->setSpacing(3);
    auto* label = new QLabel(name,this);
    label->setObjectName("panelHint");
    auto* box = new QComboBox(this);
    box->setObjectName("chat"+name);
    box->setAccessibleName(name);
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    box->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    auto* arrow = new QLabel("▾",box);
    arrow->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* inner = new QHBoxLayout(box);
    inner->setContentsMargins(0,0,6,0);
    inner->addStretch();
    inner->addWidget(arrow);
    column->addWidget(label);
    column->addWidget(box);
    row->addLayout(column,stretch);
    return box;
  };
  providers_ = add("Provider",26);
  models_ = add("Model",47);
  efforts_ = add("Effort",27);
  layout->addLayout(row);
  auto change = [this](bool providerChanged, bool effortChanged) {
    auto* p = app(current());
    if (anyBusy() || (!p && !current().isEmpty())) return;
    QSettings settings;
    const bool codex = providers_->currentData() == "gpt";
    const QString model = codex ? "gpt" : providerChanged ? settings.value("claudeModel","auto").toString() : models_->currentData().toString();
    const QString gpt = codex && !providerChanged ? models_->currentData().toString()
                     : p && !p->codexModel().isEmpty() ? p->codexModel() : defaultCodex();
    const QString key = effortKey(model,gpt);
    QString effort = effortChanged ? efforts_->currentData().toString() : settings.value(key).toString();
    if (model == "auto") effort.clear();
    settings.setValue("defaultModel",model);
    if (codex) settings.setValue("codexModel",gpt);
    else settings.setValue("claudeModel",model);
    settings.setValue(key,effort);
    if (p) {
      p->setOptions(model,gpt,effort);
      if (providerChanged) loadMessages(p,true);
      saveAppSessions();
    }
    refreshSessions();
  };
  connect(providers_,&QComboBox::activated,this,[change]{ change(true,false); });
  connect(models_,&QComboBox::activated,this,[change]{ change(false,false); });
  connect(efforts_,&QComboBox::activated,this,[change]{ change(false,true); });
}

void ChatPanel::updateChatOptions() {
  auto* p = app(current());
  const bool idle = !anyBusy();
  browseBtn_->setEnabled(idle);
  newBtn_->setEnabled(idle);
  for (auto* box : {providers_,models_,efforts_}) {
    box->clear();
    box->setEnabled(idle);
  }
  if (!p && !current().isEmpty()) {
    auto* s = relay_->session(current());
    if (!s) return;
    for (auto [box,text] : {qMakePair(providers_,s->provider),qMakePair(models_,s->model),qMakePair(efforts_,s->effort)}) {
      box->addItem(text.isEmpty() ? "External" : text);
      box->setEnabled(false);
      box->setToolTip("Controlled by the connected session · "+box->currentText());
    }
    return;
  }
  const QString provider = p ? p->model() : defaultModel();
  const bool codex = provider == "gpt";
  const QString model = codex ? (p ? p->codexModel() : defaultCodex()) : provider;
  const QString effort = p ? p->effort() : defaultEffort(provider);
  providers_->addItem("Codex","gpt");
  providers_->addItem("Claude","claude");
  providers_->setCurrentIndex(codex ? 0 : 1);
  providers_->setToolTip("Switch provider · shares recent conversation text with the selected provider");
  QStringList levels;
  if (codex) {
    models_->addItem("Default",QString());
    for (const auto& entry : catalog_) {
      models_->addItem(entry.label,entry.id);
      if (entry.id == model) levels = entry.efforts;
    }
    if (models_->findData(model) <= 0) levels = {"low","medium","high"};
    if (catalog_.isEmpty()) models_->addItem("GPT-6.3-Astra","gpt-6.3-astra");
  } else {
    models_->addItem("Auto","auto");
    models_->addItem("Default",QString());
    for (QString id : {"opus","sonnet","haiku"}) models_->addItem(ClaudeProcess::modelLabel(id),id);
    levels = ProviderChats::claudeEfforts(model);
  }
  selectValue(models_,model,model);
  if (provider=="auto") {
    efforts_->addItem(p && p->activeJob()=="plan" ? "High" : p && p->activeJob()=="edit" ? "Low" : "Auto");
    efforts_->setToolTip("Auto uses low effort for edits and high effort for planning.");
    efforts_->setEnabled(false);
  } else {
    efforts_->addItem("Default",QString());
    for (const auto& level : levels) efforts_->addItem(displayEffort(level),level);
    selectValue(efforts_,effort,displayEffort(effort));
    efforts_->setEnabled(idle && efforts_->count()>1);
  }
}

void ChatPanel::showMessages(const QString& sid, const ProviderChats::Chat& chat) {
  if (!chat.error.isEmpty()) { addNote(sid,chat.error); return; }
  // Leave the live change cards and screenshots in place when reopening a chat.
  // Include replies added in the provider since the last displayed exchange.
  int first = 0;
  const auto previous = lastReply_.value(chat.id);
  const auto cursor = lastItem_.value(chat.id);
  if (!cursor.isEmpty() || !previous.isEmpty()) {
    for (int i=chat.messages.size()-1; i>=0; --i) {
      const auto& msg = chat.messages[i];
      if (!cursor.isEmpty() ? msg.id==cursor : (!msg.mine && msg.text==previous)) { first=i+1; break; }
    }
    if (!first && !chat.messages.isEmpty()) addNote(sid,"Recent messages from the saved chat");
  }
  if (!chat.messages.isEmpty()) lastItem_[chat.id] = chat.messages.last().id;
  for (int i=first; i<chat.messages.size(); ++i) {
    const auto& msg = chat.messages[i];
    bubble(sid,msg.text,msg.mine,msg.preview);
    if (!msg.mine) lastReply_[chat.id] = msg.text;
  }
}

void ChatPanel::loadMessages(ClaudeProcess* p, bool refresh) {
  if (!p || p->nativeId().isEmpty() || p->busy()) return;
  const auto sid = p->id(), id = p->nativeId();
  if (loading_.contains(id) || (historyRequested_.contains(id) && !refresh)) return;
  loading_.insert(id);
  historyRequested_.insert(id);
  const auto cursor = lastItem_.value(id), reply = lastReply_.value(id);
  QtConcurrent::run(ProviderChats::read,p->model()=="gpt",id).then(this,[this,sid,id,cursor,reply,refresh](const ProviderChats::Chat& chat) {
    loading_.remove(id);
    auto* target=app(sid);
    if (!target || target->nativeId()!=id || target->busy() || !chat.error.isEmpty()) historyRequested_.remove(id);
    if (!target || target->nativeId()!=id || target->busy() || (refresh && !chat.error.isEmpty())) return;
    if (cursor!=lastItem_.value(id) || reply!=lastReply_.value(id)) return;
    showMessages(sid,chat);
    if (chat.awaitingReply) QTimer::singleShot(3500,this,[this,sid,id] {
      auto* p = app(sid);
      if (current()==sid && p && p->nativeId()==id && isActiveWindow()) loadMessages(p,true);
    });
  });
}

void ChatPanel::openProviderChat(const ProviderChats::Chat& chat) {
  if (anyBusy()) return;
  ClaudeProcess* target = nullptr;
  for (auto* p : apps_)
    if (chat.codex ? p->codexId()==chat.id : p->id()==chat.id) { target=p; break; }
  if (!target && !chat.codex && relay_->session(chat.id)) {
    sessions_->setCurrentIndex(sessions_->findData(chat.id));
    showMessages(chat.id,chat);
    return;
  }
  if (!target) {
    const QString sid = chat.codex ? QUuid::createUuid().toString(QUuid::WithoutBraces) : chat.id;
    target = new ClaudeProcess(sid,chat.title,chat.cwd,!chat.codex,this);
    if (chat.codex) target->restoreCodexId(chat.id);
    apps_ << target;
  }
  // An idle Claude process may predate edits made in the terminal. Resume it
  // from disk on the next send, even if its settings haven't changed.
  if (target->running()) target->close();
  const bool same = target->nativeId()==chat.id;
  target->setOptions(chat.codex ? QString("gpt") : chat.model,chat.codex ? chat.model : target->codexModel(),
                     chat.effort.isEmpty() && same ? target->effort() : chat.effort);
  historyRequested_.insert(chat.id);
  relay_->touch(target->id(),target->name(),"app");
  saveAppSessions();
  refreshSessions();
  sessions_->setCurrentIndex(sessions_->findData(target->id()));
  showMessages(target->id(),chat);
  input_->setFocus();
}

void ChatPanel::chooseChat() {
  if (anyBusy()) return;
  QDialog dialog(this);
  dialog.setObjectName("chatPicker");
  if (window()->windowOpacity()==0) { dialog.setAttribute(Qt::WA_ShowWithoutActivating); dialog.setWindowOpacity(0); }
  dialog.setWindowTitle("Open existing chat");
  dialog.resize(740,480);
  auto* layout = new QVBoxLayout(&dialog);
  auto* row = new QHBoxLayout;
  auto* provider = new QComboBox;
  provider->addItems({"Codex","Claude Code"});
  provider->setCurrentIndex(providers_->currentData()=="gpt" ? 0 : 1);
  auto* search = new QLineEdit;
  search->setPlaceholderText("Filter loaded chats by title, folder or model");
  row->addWidget(provider);
  row->addWidget(search,1);
  layout->addLayout(row);
  auto* list = new QTreeWidget;
  list->setHeaderLabels({"Chat","Model","Effort","Last active"});
  list->setRootIsDecorated(false);
  list->header()->setStretchLastSection(false);
  list->header()->setSectionResizeMode(0,QHeaderView::Stretch);
  list->setColumnWidth(1,170);
  list->setColumnWidth(2,96);
  list->setColumnWidth(3,124);
  layout->addWidget(list,1);
  auto* status = new QLabel;
  status->setWordWrap(true);
  status->setTextFormat(Qt::PlainText);
  layout->addWidget(status);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Open|QDialogButtonBox::Cancel);
  auto* more = buttons->addButton("Load older chats",QDialogButtonBox::ActionRole);
  auto* open = buttons->button(QDialogButtonBox::Open);
  layout->addWidget(buttons);
  QList<ProviderChats::Chat> chats;
  ProviderChats::Chat selected;
  QString cursor;
  auto filter = [&] {
    const auto query = search->text().trimmed();
    for (int i=0; i<chats.size(); ++i) {
      const auto& c = chats[i];
      list->topLevelItem(i)->setHidden(!(c.title+" "+c.cwd+" "+c.model).contains(query,Qt::CaseInsensitive));
    }
    open->setEnabled(list->isEnabled() && list->currentItem() && !list->currentItem()->isHidden());
  };
  auto load = [&](bool reset) {
    if (reset) { list->clear(); chats.clear(); cursor.clear(); }
    provider->setEnabled(false);
    list->setEnabled(false);
    open->setEnabled(false);
    more->hide();
    status->setText("Loading local chats…");
    QtConcurrent::run(ProviderChats::recent,provider->currentIndex()==0,cursor)
      .then(&dialog,[&](const ProviderChats::Results& result) {
        provider->setEnabled(true);
        list->setEnabled(true);
        cursor = result.cursor;
        more->setVisible(!cursor.isEmpty());
        for (const auto& c : result.chats) {
          auto* item = new QTreeWidgetItem(list,{c.title,c.model.isEmpty()?"Default":c.model,
              c.effort.isEmpty()?"—":displayEffort(c.effort),
              QDateTime::fromSecsSinceEpoch(c.updated).toString("MMM d, HH:mm")});
          item->setToolTip(0,c.title+"\n"+c.cwd+"\n"+c.id);
          item->setToolTip(1,c.model);
          chats.append(c);
        }
        status->setText(!result.error.isEmpty() ? result.error : chats.isEmpty() ? "No saved chats found in this local profile." :
          provider->currentIndex()==0 ? "Keep the chat open in Codex. Shared messages use its model and permissions."
                                      : "Finish any active turn in Claude Code first.");
        filter();
      });
  };
  auto resume = [&] {
    const int i = list->indexOfTopLevelItem(list->currentItem());
    if (i<0 || !list->isEnabled() || list->currentItem()->isHidden()) return;
    const auto c = chats[i];
    if (!QDir(c.cwd).exists() || c.cwd.isEmpty()) { status->setText("Folder unavailable · "+c.cwd); return; }
    list->setEnabled(false);
    open->setEnabled(false);
    more->setEnabled(false);
    provider->setEnabled(false);
    status->setText("Opening chat…");
    QtConcurrent::run(ProviderChats::read,c.codex,c.id).then(&dialog,[&](const ProviderChats::Chat& chat) {
      if (chat.error.isEmpty()) { selected=chat; dialog.accept(); return; }
      status->setText(chat.error);
      list->setEnabled(true);
      provider->setEnabled(true);
      more->setEnabled(true);
      filter();
    });
  };
  connect(search,&QLineEdit::textChanged,&dialog,filter);
  connect(provider,&QComboBox::currentIndexChanged,&dialog,[&]{ load(true); });
  connect(list,&QTreeWidget::currentItemChanged,&dialog,[&]{ open->setEnabled(list->currentItem()!=nullptr); });
  connect(more,&QPushButton::clicked,&dialog,[&]{ load(false); });
  connect(list,&QTreeWidget::itemDoubleClicked,&dialog,resume);
  connect(buttons,&QDialogButtonBox::accepted,&dialog,resume);
  connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
  load(true);
  if (dialog.exec()==QDialog::Accepted && !selected.id.isEmpty()) openProviderChat(selected);
}
