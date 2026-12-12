// MainWindow: --shot and --edit-perf runs used by the app tests (tests/test_shot.cpp,
// tests/test_edit_perf.cpp). Not used in normal sessions.
#ifdef _WIN32
#include <windows.h>  // PrintWindow, for screenshot runs
#endif
#include "mainwindow.h"

#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QTextDocumentFragment>

#include <cmath>
#include <functional>
#include <set>

#include "chatpanel.h"
#include "commandbar.h"
#include "docops.h"
#include "drawing.h"
#include "editfeature.h"
#include "features.h"
#include "flex.h"
#include "lint.h"
#include "markup.h"
#include "model.h"
#include "panels.h"
#include "relay.h"
#include "selectors.h"
#include "sheet.h"
#include "sketchbook.h"
#include "sketcheditor.h"
#include "stepcheck.h"
#include "theme.h"
#include "updater.h"
#include "viewer.h"

using cad::json;

void MainWindow::runEditPerfCheck(const QString& path) {
  editPerfReport_ = {{"radii", json::array()}, {"picks", json::array()}, {"accepted", false}, {"maxUiGapMs", 0}};
  auto heartbeatClock = std::make_shared<QElapsedTimer>();
  heartbeatClock->start();
  auto* heartbeat = new QTimer(this);
  connect(heartbeat, &QTimer::timeout, this, [this, heartbeatClock]() {
    const qint64 gap = heartbeatClock->restart();
    editPerfReport_["maxUiGapMs"] = std::max<qint64>(editPerfReport_["maxUiGapMs"].get<qint64>(), gap);
  });
  heartbeat->start(50);

  auto waitStart = std::make_shared<QElapsedTimer>();
  waitStart->start();
  auto whenIdle = std::make_shared<std::function<void(std::function<void()>)>>();
  *whenIdle = [this, whenIdle, waitStart, path](std::function<void()> then) {
    const bool current = model_->last() && model_->last()->version == model_->version();
    if (current && !model_->busy() && !editSelectionBusy_) { QTimer::singleShot(0, this, then); return; }
    if (waitStart->elapsed() > 10 * 60 * 1000) {
      editPerfReport_["error"] = "timed out waiting for the edit preview";
      runShot(path, false);
      return;
    }
    QTimer::singleShot(50, this, [whenIdle, then]() { (*whenIdle)(then); });
  };
  auto record = [this](const char* group, const QString& action, qint64 started, quint64 rebuilds,
                       quint64 displays, quint64 dropped) {
    json step = {{"action", action.toStdString()}, {"ms", static_cast<double>(started)},
                 {"rebuilds", model_->rebuildCount() - rebuilds},
                 {"displays", viewer_->displayCount() - displays},
                 {"droppedResults", model_->droppedResultCount() - dropped},
                 {"engineMs", model_->last() ? model_->last()->ms : 0}};
    editPerfReport_[group].push_back(step);
    qInfo().noquote() << "[perf] edit step " << QString::fromStdString(step.dump());
  };

  auto finish = [this, path, heartbeat, heartbeatClock, record](quint64 rebuilds, quint64 displays, quint64 dropped) {
    QElapsedTimer elapsed;
    elapsed.start();
    acceptEdit();
    record("accept", "accept", elapsed.elapsed(), rebuilds, displays, dropped);
    editPerfReport_["accepted"] = editId_.isEmpty();
    editPerfReport_["maxUiGapMs"] = std::max<qint64>(editPerfReport_["maxUiGapMs"].get<qint64>(), heartbeatClock->elapsed());
    heartbeat->stop();
    heartbeat->deleteLater();
    QTimer::singleShot(0, this, [this, path]() { runShot(path, false); });
  };
  auto radiusStep = std::make_shared<std::function<void(int)>>();
  auto pickStep = std::make_shared<std::function<void(int)>>();
  auto burstStep = std::make_shared<std::function<void()>>();
  *pickStep = [this, whenIdle, record, finish, pickStep, path](int step) {
    if (step == 2) {
      finish(model_->rebuildCount(), viewer_->displayCount(), model_->droppedResultCount());
      return;
    }
    const int index = editSelectionIds_.value(step == 0 ? 0 : 1, -1);
    if (index < 0) {
      editPerfReport_["error"] = "not enough selected edges for the performance scenario";
      runShot(path, false);
      return;
    }
    QElapsedTimer elapsed;
    elapsed.start();
    const quint64 rebuilds = model_->rebuildCount(), displays = viewer_->displayCount(), dropped = model_->droppedResultCount();
    const quint64 version = model_->version();
    toggleEditPick(index);
    auto changed = std::make_shared<std::function<void()>>();
    *changed = [this, whenIdle, record, pickStep, elapsed, rebuilds, displays, dropped, version, index, step, changed]() {
      if (model_->version() == version) { QTimer::singleShot(25, this, *changed); return; }
      (*whenIdle)([this, record, pickStep, elapsed, rebuilds, displays, dropped, index, step]() {
        record("picks", QString("toggle edge %1").arg(index), elapsed.elapsed(), rebuilds, displays, dropped);
        (*pickStep)(step + 1);
      });
    };
    QTimer::singleShot(25, this, *changed);
  };
  *burstStep = [this, whenIdle, record, pickStep, path]() {
    auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
    if (!radius) {
      editPerfReport_["error"] = "radius field not found for burst";
      runShot(path, false);
      return;
    }
    QElapsedTimer elapsed;
    elapsed.start();
    const quint64 rebuilds = model_->rebuildCount(), displays = viewer_->displayCount(), dropped = model_->droppedResultCount();
    for (double value : {0.25, 0.35, 0.45}) {
      radius->setText(QString::number(value));
      editPanel_->flush();
    }
    (*whenIdle)([this, record, pickStep, elapsed, rebuilds, displays, dropped]() {
      record("burst", "three rapid radius edits", elapsed.elapsed(), rebuilds, displays, dropped);
      (*pickStep)(0);
    });
  };
  *radiusStep = [this, whenIdle, record, radiusStep, burstStep, path](int step) {
    if (step == 3) { (*burstStep)(); return; }
    auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
    if (!radius) {
      editPerfReport_["error"] = "radius field not found";
      runShot(path, false);
      return;
    }
    QElapsedTimer elapsed;
    elapsed.start();
    const quint64 rebuilds = model_->rebuildCount(), displays = viewer_->displayCount(), dropped = model_->droppedResultCount();
    const double value = 0.2 + step * 0.1;
    radius->setText(QString::number(value));
    editPanel_->flush();
    (*whenIdle)([this, record, radiusStep, elapsed, rebuilds, displays, dropped, step, value]() {
      record("radii", QString("radius %1").arg(value), elapsed.elapsed(), rebuilds, displays, dropped);
      (*radiusStep)(step + 1);
    });
  };
  (*radiusStep)(0);
}

void MainWindow::runShot(const QString& path, bool demoMarks) {
  // --demo on an empty part: the part appears while the welcome screen is up (as when
  // Claude builds the first features), then the marks are drawn on it.
  int start = 2500;
  if (demoMarks && model_->doc().value("features", json::array()).empty() && model_->path().isEmpty()) {
    QTimer::singleShot(1500, this, [this]() { if (stageStack_->currentWidget() == welcome_) startPlate(); });
    start = 3500;
  }
  // Big imports (a PCB with hundreds of parts) take longer than the usual pause: wait until the
  // STEP check and the rebuild are done (at most 10 minutes), then the usual pause.
  auto waited = std::make_shared<QElapsedTimer>();
  waited->start();
  auto whenLoaded = std::make_shared<std::function<void(std::function<void()>)>>();
  *whenLoaded = [this, waited, whenLoaded](std::function<void()> then) {
    if ((checkingSteps_ || boardImports_ > 0 || model_->busy() || editSelectionBusy_) && waited->elapsed() < 10 * 60 * 1000)
      QTimer::singleShot(250, this, [whenLoaded, then]() { (*whenLoaded)(then); });
    else
      then();
  };
  // CAD_MARKUP_DEMO_OPS='[{"op": ...}]': once the model is shown, apply these document ops (one
  // undoable edit), let it rebuild and redisplay, then carry on (the report says what was kept).
  if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_OPS") && !demoOpsDone_) {
    QTimer::singleShot(start, this, [this, whenLoaded, path, demoMarks]() {
      (*whenLoaded)([this, path, demoMarks]() {
        demoOpsDone_ = true;
        try {
          const json ops = json::parse(qEnvironmentVariable("CAD_MARKUP_DEMO_OPS").toStdString());
          model_->apply(ops.get<std::vector<json>>(), "Demo edit");
        } catch (const std::exception& e) {
          qWarning().noquote() << "CAD_MARKUP_DEMO_OPS:" << e.what();
        }
        QTimer::singleShot(100, this, [this, path, demoMarks]() { runShot(path, demoMarks); });
      });
    });
    return;
  }
  if (qEnvironmentVariable("CAD_MARKUP_DEMO_EDIT_PERF") == "session" && editPerfReport_.is_null()) {
    QTimer::singleShot(start, this, [this, whenLoaded, path]() {
      (*whenLoaded)([this, path]() { runEditPerfCheck(path); });
    });
    return;
  }
  QTimer::singleShot(start, this, [this, whenLoaded, path, demoMarks, start]() {
   (*whenLoaded)([this, path, demoMarks, start]() {
   QTimer::singleShot(model_->last() && model_->last()->ms > 2000 ? start : 0, this, [this, path, demoMarks]() {
    auto mouse = [this](QEvent::Type t, QPointF at, Qt::MouseButton b, Qt::MouseButtons held) {
      QMouseEvent e(t, at, viewer_->mapToGlobal(at), b, held, Qt::NoModifier);
      QApplication::sendEvent(viewer_, &e);
    };
    // The nearest point to (fx, fy) (fractions of the view) that is on the model, so the
    // demo marks land on any part, not only the one they were placed for.
    auto snap = [this](QPointF f) {
      auto hits = [this](QPointF g) { return viewer_->hitsModel(QPointF(viewer_->width() * g.x(), viewer_->height() * g.y())); };
      if (hits(f)) return f;
      for (double r = 0.02; r < 0.5; r += 0.02)
        for (int k = 0; k < 16; ++k) {
          QPointF g = f + QPointF(r * std::cos(k * M_PI / 8), r * std::sin(k * M_PI / 8));
          if (g.x() > 0.02 && g.x() < 0.98 && g.y() > 0.02 && g.y() < 0.98 && hits(g)) return g;
        }
      return f;
    };
    auto click = [&](double fx, double fy) {
      QPointF s = snap(QPointF(fx, fy));
      QPointF at(viewer_->width() * s.x(), viewer_->height() * s.y());
      mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
      mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
    };
    auto drag = [&](QList<QPointF> pts) {
      QPointF shift = snap(pts.first()) - pts.first();
      for (QPointF& p : pts) p += shift;
      auto px = [this](QPointF f) { return QPointF(viewer_->width() * f.x(), viewer_->height() * f.y()); };
      mouse(QEvent::MouseButtonPress, px(pts.first()), Qt::LeftButton, Qt::LeftButton);
      for (const QPointF& p : pts) mouse(QEvent::MouseMove, px(p), Qt::NoButton, Qt::LeftButton);
      mouse(QEvent::MouseButtonRelease, px(pts.last()), Qt::LeftButton, Qt::NoButton);
    };
    if (demoMarks && stageStack_->currentWidget() == viewArea_) {
      setTool("pin");
      click(0.78, 0.30);
      markup_->setNote(markup_->marks().value(0).uid, "Make this wall 2 mm thinner");
      markup_->setIntent("add");
      intentButtons_["add"]->setChecked(true);
      setTool("pen");
      QList<QPointF> stroke;
      for (int i = 0; i <= 24; ++i) stroke << QPointF(0.30 + 0.012 * i, 0.68 + 0.03 * std::sin(i / 3.0));
      drag(stroke);
      if (!markup_->isEmpty()) markup_->setNote(markup_->marks().back().uid, "A rib along here");
      markup_->setIntent("remove");
      intentButtons_["remove"]->setChecked(true);
      setTool("arrow");
      click(0.62, 0.55);
      markup_->setIntent("note");
      intentButtons_["note"]->setChecked(true);
      setTool("measure");
      click(0.40, 0.25);
      click(0.62, 0.40);
      setTool("pin");
      // CAD_MARKUP_DEMO_EDIT: drag mark 1's badge to another spot, then Ctrl+Z the last mark.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_EDIT") && markup_->count() == 4) {
        P3 a = markup_->marks()[0].points[0];
        QPointF from = viewer_->toScreenPublic(a);

        QPointF to = snap(QPointF(0.5, 0.5));
        to = QPointF(viewer_->width() * to.x(), viewer_->height() * to.y());
        mouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        for (int i = 1; i <= 10; ++i) mouse(QEvent::MouseMove, from + (to - from) * (i / 10.0), Qt::NoButton, Qt::LeftButton);
        mouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
        undoAct_->trigger();
      }
    }
    // CAD_MARKUP_DEMO_SHEET: draw a sketch sheet with the Sketchbook tools, like a user.
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_SHEET")) {
      newSheet();
      // CAD_MARKUP_DEMO_LINK=n: click the "#n" link in Claude's reply.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_LINK")) {
        QString url = "cadfeature:" + qEnvironmentVariable("CAD_MARKUP_DEMO_LINK");
        for (QLabel* l : chat_->findChildren<QLabel*>())
          if (l->text().contains("(" + url + ")")) { emit l->linkActivated(url); break; }
      }
      QApplication::processEvents();
      sheetView_->fit();
      auto at = [this](double x, double y, QEvent::Type t) {
        QPointF px = sheetView_->toScreen(QPointF(x, y));
        QMouseEvent e(t, px, sheetView_->mapToGlobal(px), Qt::LeftButton, t == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(sheetView_, &e);
      };
      auto clicks = [&](const QString& tool, std::initializer_list<QPointF> pts) {
        sheetView_->setTool(tool);
        for (QPointF p : pts) { at(p.x(), p.y(), QEvent::MouseButtonPress); at(p.x(), p.y(), QEvent::MouseButtonRelease); }
      };
      clicks("rect", {{0, 0}, {60, 40}});
      clicks("circle", {{15, 20}, {20, 20}});
      clicks("circle", {{45, 20}, {50, 20}});
      clicks("arc", {{30, 40}, {38, 40}, {22, 40}});
      clicks("dim", {{0, 0}, {60, 0}, {30, -8}});
      clicks("dim", {{60, 0}, {60, 40}, {68, 20}});
      clicks("line", {{-10, 20}, {-25, 20}});
      sheetView_->setTool("line");
      at(-25, 30, QEvent::MouseMove);
      sheetView_->fit();
    }
    // CAD_MARKUP_DEMO_SEND: also send a message (with a test stand-in for Claude Code).
    int wait = 600;
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_DEBOUNCE") && !editId_.isEmpty()) {
      auto* name = editPanel_->findChild<QLineEdit*>("edit:name");
      auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
      if (name && radius) {
        name->setText("Debounced fillet");
        radius->setText("1.25");
        emit name->editingFinished();
        wait = 1200;
      }
    }
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_NUMERIC") && !editId_.isEmpty()) {
      auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
      if (radius) {
        editTestReport_["normal"] = radius->text().toStdString();
        editPanel_->setExpressionMode(true);
        radius = editPanel_->findChild<QLineEdit*>("edit:r");
        editTestReport_["expression"] = radius ? radius->text().toStdString() : "";
        editPanel_->setExpressionMode(false);
        radius = editPanel_->findChild<QLineEdit*>("edit:r");
        if (radius) {
          radius->setText("2.5");
          editPanel_->flush();
        }
      }
    }
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_REPAIR") && !editId_.isEmpty()) {
      auto* radius = editPanel_->findChild<QLineEdit*>("edit:r");
      if (radius) {
        radius->setText("-1");
        editPanel_->flush();
        askAiToRepair(editId_);
        wait = 5000;
      }
    }
    if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_SEND")) {
      chat_->sendText(qEnvironmentVariable("CAD_MARKUP_DEMO_SEND"));
      wait = 5000;
      // CAD_MARKUP_DEMO_ALLOW: click Allow on the permission card Claude asks for.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_ALLOW"))
        QTimer::singleShot(3000, this, [this]() {
          for (QPushButton* b : chat_->findChildren<QPushButton*>())
            if (b->text() == "Allow" && b->isVisible()) { b->click(); break; }
        });
    }
    QTimer::singleShot(wait, this, [this, path, snap]() {
      const QStringList initiallyCollapsed = tree_->collapsedParts();
      // CAD_MARKUP_DEMO_EDIT with a send: click the first mark row of the sent message, which
      // shows its marks on the model again.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_EDIT"))
        for (QLabel* l : chat_->findChildren<QLabel*>())
          if (l->property("recallIndex").isValid() && l->property("recallIndex").toInt() == 0) {
            QMouseEvent e(QEvent::MouseButtonPress, QPointF(2, 2), l->mapToGlobal(QPointF(2, 2)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(l, &e);
            break;
          }
      // CAD_MARKUP_DEMO_LINK=n: click the "#n" link in Claude's reply.
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_LINK")) {
        QString url = "cadfeature:" + qEnvironmentVariable("CAD_MARKUP_DEMO_LINK");
        for (QLabel* l : chat_->findChildren<QLabel*>())
          if (l->text().contains("(" + url + ")")) { emit l->linkActivated(url); break; }
      }
      auto treeClick = [this](QTreeWidgetItem* it, double x) {
        tree_->scrollToItem(it);
        QApplication::processEvents();
        QPointF at(tree_->visualItemRect(it).left() + x, tree_->visualItemRect(it).center().y());
        for (QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
          QMouseEvent click(type, at, tree_->viewport()->mapToGlobal(at.toPoint()), Qt::LeftButton,
                            type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
          QApplication::sendEvent(tree_->viewport(), &click);
        }
      };
      // CAD_MARKUP_DEMO_FOLDER=part/name: open the part, then click a folder label to select its features.
      const QString folderSpec = qEnvironmentVariable("CAD_MARKUP_DEMO_FOLDER");
      if (!folderSpec.isEmpty()) {
        const QString part = folderSpec.section('/', 0, 0), folder = folderSpec.section('/', 1);
        tree_->setPartCollapsed(part, false);
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
          QTreeWidgetItem* it = tree_->topLevelItem(i);
          if (it->text(0) != folder || !it->toolTip(0).startsWith("Folder \"")) continue;
          treeClick(it, 100);
          break;
        }
      }
      const QString suppressFolder = qEnvironmentVariable("CAD_MARKUP_DEMO_FOLDER_SUPPRESS");
      if (!suppressFolder.isEmpty()) {
        tree_->setFolderSuppressed(suppressFolder.section('/', 0, 0), suppressFolder.section('/', 1), true);
        if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_FOLDER_UNDO")) model_->undo();
      }
      // CAD_MARKUP_DEMO_PARTS="hide=bezel;transparent=acrylic_window;hover": part view states, and
      // a mouse move over the middle of the view (hovering lights up that part's tree row).
      for (const QString& item : qEnvironmentVariable("CAD_MARKUP_DEMO_PARTS").split(';', Qt::SkipEmptyParts)) {
        if (item == "hover") {
          QPointF mid(viewer_->width() / 2.0, viewer_->height() / 2.0);
          QMouseEvent move(QEvent::MouseMove, mid, viewer_->mapToGlobal(mid), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
          QApplication::sendEvent(viewer_, &move);
        } else {
          partAction(item.section('=', 1), item.section('=', 0, 0));
        }
      }
      // CAD_MARKUP_DEMO_COMMANDS="select=lid_sketch;extrude;set=depth:4;accept": select tree rows,
      // run command-bar commands, change a field of the feature being edited, OK / Cancel.
      // Each step waits for the rebuild it started.
      for (const QString& item : qEnvironmentVariable("CAD_MARKUP_DEMO_COMMANDS").split(';', Qt::SkipEmptyParts)) {
        if (item.startsWith("select=")) tree_->selectIds(item.mid(7).split(',', Qt::SkipEmptyParts));
        else if (item.startsWith("sketch=")) newSketch(item.mid(7).toStdString());
        else if (item.startsWith("tool=")) sketchEditor_->setTool(item.mid(5));
        else if (item.startsWith("at=")) sketchEditor_->clickAt(item.mid(3).section(',', 0, 0).toDouble(), item.mid(3).section(',', 1).toDouble());
        else if (item == "endchain") sketchEditor_->finishChain();
        else if (item.startsWith("skdrag=")) {  // skdrag=x0,y0,x1,y1: a mouse drag in the sketch (mm)
          const QStringList v = item.mid(7).split(',');
          if (v.size() == 4) sketchEditor_->dragFromTo(v[0].toDouble(), v[1].toDouble(), v[2].toDouble(), v[3].toDouble());
        }
        else if (item == "skdelete") sketchEditor_->deleteSelected();  // the Delete key in the sketch
        else if (item.startsWith("skadd=")) {  // skadd=x,y: a Ctrl-click in the sketch (adds to the selection)
          sketchEditor_->clickAt(item.mid(6).section(',', 0, 0).toDouble(), item.mid(6).section(',', 1).toDouble(), Qt::ControlModifier);
        }
        else if (item.startsWith("skrelate=")) sketchEditor_->relateSelection(item.mid(9));  // a button of the relation bar
        else if (item.startsWith("skvalue=")) sketchEditor_->enterValue(item.mid(8));  // typed in the dimension box, Enter
        else if (item.startsWith("rollbar="))  // drag the rollback bar below a feature, or to the end
          tree_->dropRollbackBarAt(item.mid(8) == "end" ? 100000 : tree_->rowCenterY(item.mid(8)) + 1);
        else if (item.startsWith("pickent=")) sketchEditor_->selectEntity(item.mid(8).toInt());
        else if (item.startsWith("offset=")) sketchEditor_->offsetSelected(item.mid(7).toDouble());
        else if (item.startsWith("chamfer="))
          sketchEditor_->filletCorner(item.mid(8).section(':', 0, 0).toInt(), item.mid(8).section(':', 1, 1), item.mid(8).section(':', 2).toDouble(), true);
        else if (item.startsWith("corner="))
          sketchEditor_->filletCorner(item.mid(7).section(':', 0, 0).toInt(), item.mid(7).section(':', 1, 1), item.mid(7).section(':', 2).toDouble());
        else if (item.startsWith("pick=")) {  // pick=edge:3,7
          QList<Pick> picks;
          for (const QString& n : item.mid(5).section(':', 1).split(',', Qt::SkipEmptyParts)) picks.push_back(Pick{item.mid(5).section(':', 0, 0), n.toInt(), {}});
          if (const BuildPtr b = model_->last())  // a face knows its feature (and so its part)
            for (Pick& pk : picks)
              if (pk.kind == "face" && pk.index >= 0 && size_t(pk.index) < b->faceOwner.size()) pk.feature = QString::fromStdString(b->faceOwner[size_t(pk.index)]);
          if (!editId_.isEmpty() && !picks.isEmpty() && picks.first().kind == editPanel_->pickKind()) toggleEditPick(picks.first().index);  // inside a command: add it
          else viewer_->setPicks(picks);
          if (editId_.isEmpty()) updateDepthHandle();  // Instant3D arrow, as a click shows it
        }
        else if (item.startsWith("viewpick=")) {  // viewpick=edge:N: a click in the view on that edge, inside a command
          // The view sends its whole selection (the feature's edges, with the clicked one toggled).
          const QString kind = item.mid(9).section(':', 0, 0);
          const int n = item.mid(9).section(':', 1).toInt();
          QList<int> now(editSelectionIds_.begin(), editSelectionIds_.end());
          if (now.contains(n)) now.removeAll(n);
          else now << n;
          QList<Pick> picks;
          for (int i : now) picks.push_back(Pick{kind, i, {}});
          emit viewer_->picked(picks);
        }
        else if (item.startsWith("prompt=")) {  // prompt=id1,id2: choose these in the selection prompt, then Continue
          const QString command = prompt_->command();
          if (propertyStack_->currentWidget() == prompt_ && !command.isEmpty()) {
            closePrompt();
            forcedSelection_ = item.mid(7).split(',', Qt::SkipEmptyParts);
            runCommand(command);
            forcedSelection_.clear();
          }
        }
        else if (item == "accept") acceptEdit();
        else if (item == "undo") undoAct_->trigger();
        else if (item == "prevview") viewer_->previousView();
        else if (item.startsWith("view=")) viewer_->setView(item.mid(5));
        else if (item == "mate" || item.startsWith("mate=")) addMate(item.mid(5));
        else if (item.startsWith("triad=")) {  // triad=part:axis:amount[:rotate]: Move with Triad, dragged that far
          const QStringList t = item.mid(6).split(':');
          toggleTriad(t.value(0));
          if (t.size() >= 3) moveWithTriad(t.value(0), t.value(1).toInt(), t.value(2).toDouble(), t.value(3) == "rotate");
        }
        else if (item.startsWith("triaddrag=")) {  // triaddrag=part:axis:frac: the mouse drags that arrow's tip outward
          const QStringList t = item.mid(10).split(':');
          if (viewer_->triadPart().isEmpty()) toggleTriad(t.value(0));
          viewer_->simulateTriadDrag(t.value(1).toInt(), t.value(2).toDouble(), t.value(3) == "rotate");
        }
        else if (item.startsWith("motion=")) {
          runMotion(item.mid(7), false);
          QElapsedTimer w;
          w.start();
          while (lastMotion_.is_null() && w.elapsed() < 60000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        else if (item.startsWith("displaystate=save:")) saveDisplayState(item.mid(18));
        else if (item.startsWith("displaystate=")) applyDisplayState(item.mid(13));
        else if (item == "draftanalysis") toggleDraftAnalysis();
        else if (item.startsWith("tip=")) lastTip_ = featureTip(item.mid(4));
        else if (item.startsWith("filter=")) treeFilter_->setText(item.mid(7));
        else if (item.startsWith("open=")) {  // open=path: open another model, as File > Open
          openFile(item.mid(5));
          QElapsedTimer w;
          w.start();
          while ((model_->busy() || !model_->last() || model_->last()->version != model_->version()) && w.elapsed() < 60000)
            QApplication::processEvents(QEventLoop::AllEvents, 20);
          QApplication::processEvents();
        }
        else if (item.startsWith("drawing=")) {  // drawing=path.pdf|.dxf: make the sheet (not shown) and export it
          lastDrawing_ = json();
          const QString path = item.mid(8);
          auto* d = new DrawingDialog(model_, "Test", this);
          d->setAttribute(Qt::WA_DontShowOnScreen);
          d->options_ = drawingOptions_;
          d->rebuild([this, d, path]() {
            QString err;
            if (path.endsWith(".png", Qt::CaseInsensitive)) {  // a picture of the sheet (tests)
              QImage img(int(d->sheet().width * 4), int(d->sheet().height * 4), QImage::Format_RGB32);
              QPainter p(&img);
              paintSheet(p, d->sheet(), 4);
              p.end();
              if (!img.save(path)) err = "cannot write " + path;
            } else {
              err = path.endsWith(".dxf", Qt::CaseInsensitive) ? writeDxf(d->sheet(), path) : writePdf(d->sheet(), path);
            }
            int vis = 0, hid = 0;
            json texts = json::array();
            for (const auto& it : d->sheet().items) {
              vis += it.kind == SheetItem::Visible;
              hid += it.kind == SheetItem::Hidden;
              if (!it.text.isEmpty()) texts.push_back(it.text.toStdString());
            }
            lastDrawing_ = {{"error", err.toStdString()}, {"scale", d->sheet().scale}, {"visible", vis}, {"hidden", hid}, {"bytes", QFileInfo(path).size()}, {"texts", texts}, {"sectionAt", d->sheet().sectionAt}};
            d->deleteLater();
          });
          QElapsedTimer w;
          w.start();
          while (lastDrawing_.is_null() && w.elapsed() < 60000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        else if (item.startsWith("thickness=") || item.startsWith("undercut")) {  // undercut[=x,y,z]
          lastAnalysis_ = json();
          if (item.startsWith("undercut=")) {
            const QStringList c = item.mid(9).split(',');
            undercutAnalysis({c.value(0).toDouble(), c.value(1).toDouble(), c.value(2).toDouble()});
          } else if (item == "undercut") undercutAnalysis();
          else thicknessAnalysis(item.mid(10).toDouble());
          QElapsedTimer w;
          w.start();
          while (lastAnalysis_.is_null() && w.elapsed() < 60000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        else if (item.startsWith("texture=")) setTexture(item.mid(8).section(':', 0, 0), item.mid(8).section(':', 1));
        else if (item == "draw3d") toggleDraw3d();
        else if (item.startsWith("pickfeature=")) {  // pickfeature=id: click the first face that feature made
          if (const BuildPtr b = model_->last())
            for (size_t i = 0; i < b->faceOwner.size(); ++i)
              if (b->faceOwner[i] == item.mid(12).toStdString()) {
                viewer_->setPicks({Pick{"face", int(i), item.mid(12)}});
                if (editId_.isEmpty()) updateDepthHandle();
                break;
              }
        }
        else if (item.startsWith("draw3d=")) {  // draw3d=x,y,z/x,y,z: clicks at those model points' screen positions
          for (const QString& q : item.mid(7).split('/', Qt::SkipEmptyParts)) {
            const QStringList c = q.split(',');
            P3 at;
            if (c.size() == 3 && viewer_->pointAtScreen(viewer_->toScreenPublic({c[0].toDouble(), c[1].toDouble(), c[2].toDouble()}), at)) addDraw3dPoint(at);
          }
        }
        else if (item.startsWith("drawingviews=")) {  // drawingviews=section,detail: the next drawing= has them
          drawingOptions_.section = item.contains("section");
          drawingOptions_.detail = item.contains("detail");
          for (const QString& o : item.mid(13).split(',')) {  // spot=N (1-based), scale=N, cuty=Y
            if (o.startsWith("spot=")) drawingOptions_.detailSpot = o.mid(5).toInt() - 1;
            if (o.startsWith("scale=")) drawingOptions_.detailScale = o.mid(6).toDouble();
            if (o.startsWith("cuty=")) { drawingOptions_.sectionAuto = false; drawingOptions_.sectionY = o.mid(5).toDouble(); }
          }
        }
        else if (item.startsWith("shortcut=")) setCustomShortcut(item.mid(9).section(':', 0, 0), QKeySequence(item.mid(9).section(':', 1)));
        else if (item.startsWith("key=")) {  // key=Ctrl+Alt+M: press it in the window
          const QKeySequence k(item.mid(4));
          for (QAction* a : customKeys_) if (a->shortcut() == k) a->trigger();
        }
        else if (item.startsWith("gesture=")) viewer_->gestureTo(item.mid(8).section(',', 0, 0).toDouble(), item.mid(8).section(',', 1).toDouble());
        else if (item.startsWith("fold=")) { editPanel_->setGroupCollapsed(item.mid(5), true); QApplication::processEvents(); }
        else if (item.startsWith("unfold=")) editPanel_->setGroupCollapsed(item.mid(7), false);
        else if (item.startsWith("packandgo=")) lastPack_ = packAndGo(item.mid(10)).isEmpty() ? fileReferences().size() : -1;
        else if (item == "mass") {
          lastMass_ = json();
          massProperties(false);
          QElapsedTimer w;
          w.start();
          while (lastMass_.is_null() && w.elapsed() < 30000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        } else if (item.startsWith("meta=")) {  // meta=key:json
          const int c = item.indexOf(':');
          edit({{{"op", "meta"}, {"key", item.mid(5, c - 5).toStdString()}, {"value", json::parse(item.mid(c + 1).toStdString())}}}, "meta");
        }
        else if (item == "interference") {
          lastInterference_ = json();
          checkInterference(false);
          QElapsedTimer w;
          w.start();
          while (lastInterference_.is_null() && w.elapsed() < 30000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        } else if (item.startsWith("wait=")) {  // wait=ms: let async work (kernel jobs) finish
          QElapsedTimer w;
          w.start();
          while (w.elapsed() < item.mid(5).toInt()) QApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        else if (item == "explode") toggleExplode();
        else if (item.startsWith("partaction=")) partAction(item.mid(11).section(":", 1), item.mid(11).section(":", 0, 0));  // partaction=isolate:box
        else if (item == "nextview") viewer_->nextView();
        else if (item.startsWith("selectother=")) {  // selectother=x,y:index (viewer pixels)
          const QStringList xy = item.mid(12).section(':', 0, 0).split(',');
          if (xy.size() == 2) viewer_->selectOther(QPointF(xy[0].toDouble(), xy[1].toDouble()), item.section(':', 1).toInt(), false);
        }
        else if (item == "redo") redoAct_->trigger();
        else if (item.startsWith("type=")) {  // type=r:2 types into a box (focus stays in it)
          if (auto* box = editPanel_->findChild<QLineEdit*>("edit:" + item.mid(5).section(':', 0, 0))) {
            box->setFocus();
            box->setText(item.mid(5).section(':', 1));
          }
        } else if (item == "enter") editPanel_->pressEnter();
        else if (item.startsWith("clickmodel=")) {  // clickmodel=x,y,z: the sketch tool clicks where that model point shows
          const QStringList c = item.mid(11).split(',');
          if (item.contains(":")) sketchEditor_->offsetDistance_ = item.section(':', 1).toDouble();
          sketchEditor_->clickScreen(viewer_->toScreenPublic(P3{c.value(0).toDouble(), c.value(1).toDouble(), c.value(2).section(':', 0, 0).toDouble()}));
        }
        else if (item.startsWith("measure=")) {  // measure=x,y,z/x,y,z: Measure clicks at two model points
          const QStringList ends = item.mid(8).split('/');
          auto p = [](const QString& s) { const QStringList c = s.split(','); return P3{c.value(0).toDouble(), c.value(1).toDouble(), c.value(2).toDouble()}; };
          if (ends.size() == 2) viewer_->measureBetween(p(ends[0]), p(ends[1]));
        }
        else if (item == "cancel") cancelEdit();
        else if (item.startsWith("section=")) {  // section=ref:offset:rotx:roty[:flip]; ref face uses the picked face
          const QStringList v = item.mid(8).split(':');
          if (!sectionAct_->isChecked()) sectionAct_->setChecked(true);
          secRef_->setCurrentIndex(std::max(0, secRef_->findData(v.value(0))));
          secOffset_->setValue(v.value(1).toDouble());
          secRotX_->setValue(v.value(2).toDouble());
          secRotY_->setValue(v.value(3).toDouble());
          secFlip_->setChecked(v.value(4) == "flip");
          applySection();
        }
        else if (item.startsWith("partclick=")) {  // partclick=id or id:shift / id:ctrl
          const QString how = item.mid(10).section(':', 1);
          tree_->clickPart(item.mid(10).section(':', 0, 0), how == "shift" ? Qt::ShiftModifier : how == "ctrl" ? Qt::ControlModifier : Qt::NoModifier);
        } else if (item.startsWith("depthdrag=")) {  // drag the depth arrow's tip to where depth N would be
          if (viewer_->depthHandleShown()) {
            const double want = item.mid(10).toDouble(), now = viewer_->depthHandleDepth();
            const QPointF a = viewer_->depthHandleBase(), t = viewer_->depthHandleTip();
            setEditDepth(std::round(viewer_->depthAtScreen(a + (t - a) * (want / now)) * 100) / 100);
          }
        } else if (item.startsWith("set=") && !editId_.isEmpty()) {
          const QString path = item.mid(4).section(':', 0, 0), value = item.mid(4).section(':', 1);
          bool number = false;
          const double n = value.toDouble(&number);
          json v = number ? json(n) : json(value.toStdString());
          if (value.startsWith("{") || value.startsWith("[")) v = json::parse(value.toStdString(), nullptr, false);
          edit({{{"op", "set"}, {"id", editId_.toStdString()}, {"path", path.toStdString()}, {"value", v}}}, "Edit " + ownerLabel(editId_), editGroup_);
        } else runCommand(item);
        QElapsedTimer waited;
        waited.start();
        while ((model_->busy() || !model_->last() || model_->last()->version != model_->version()) && waited.elapsed() < 30000)
          QApplication::processEvents(QEventLoop::AllEvents, 20);
        while (item == "sketch" && editId_.isEmpty() && waited.elapsed() < 5000)  // a face sketch asks the kernel first
          QApplication::processEvents(QEventLoop::AllEvents, 20);
        // Picks made before the command are added one by one, each after a rebuild.
        while ((pendingEditPick_ >= 0 || !queuedPicks_.isEmpty() || pickJobs_ > 0 || editSelectionBusy_ || model_->busy()) &&
               waited.elapsed() < 30000)
          QApplication::processEvents(QEventLoop::AllEvents, 20);
        while ((model_->busy() || !model_->last() || model_->last()->version != model_->version()) && waited.elapsed() < 30000)
          QApplication::processEvents(QEventLoop::AllEvents, 20);
      }
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_MODEL_CLICK")) {
        QPointF s = snap(QPointF(0.5, 0.5));
        QPointF at(viewer_->width() * s.x(), viewer_->height() * s.y());
        for (QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
          QMouseEvent e(type, at, viewer_->mapToGlobal(at), Qt::LeftButton,
                        type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
          QApplication::sendEvent(viewer_, &e);
        }
      }
      if (qEnvironmentVariable("CAD_MARKUP_DEMO_DOUBLE_CLICK") == "body") {
        QPointF s = snap(QPointF(0.5, 0.5));
        QPointF at(viewer_->width() * s.x(), viewer_->height() * s.y());
        for (QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease,
                                  QEvent::MouseButtonDblClick, QEvent::MouseButtonRelease}) {
          QMouseEvent e(type, at, viewer_->mapToGlobal(at), Qt::LeftButton,
                        type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::AltModifier);
          QApplication::sendEvent(viewer_, &e);
        }
      }
      const QString modeSwitch = qEnvironmentVariable("CAD_MARKUP_DEMO_MODE_SWITCH");
      if (modeSwitch == "roundtrip" && editMode_ == "sketch") {
        const QString sketchId = editId_;
        openEditFeature(sketchId);
        editTestReport_["featureId"] = editId_.toStdString();
        editTestReport_["featureMode"] = editMode_.toStdString();
        editTestReport_["featureOverlay"] = sketchEditor_->isVisible();
        openSketchEditor(sketchId);
        editTestReport_["sketchId"] = editId_.toStdString();
        editTestReport_["sketchMode"] = editMode_.toStdString();
      }
      const QString sketchAction = qEnvironmentVariable("CAD_MARKUP_DEMO_SKETCH");
      if (sketchAction == "dimension") sketchEditor_->setDimensionText(0, "70");
      if (sketchAction == "expression") sketchEditor_->setDimensionText(0, "10 * 4 + 2", true);
      if (sketchAction == "invalid") sketchEditor_->setDimensionText(0, "-1");
      if (sketchAction == "relation") sketchEditor_->addRelation("tangent", 1, 2);
      if (sketchAction == "drag") {
        sketchEditor_->dragPoint(1, "b", 50, 50);  // a dimensioned point: refused, nothing changes
        sketchEditor_->dragPoint(2, "b", 40, 30);  // the free post: follows up, stays perpendicular
      }
      if (sketchAction == "smart-dimension") {
        sketchEditor_->addDimension(1, "", -1, "", "40");  // the base is a number: refused
        sketchEditor_->addDimension(2, "", -1, "", "25");  // the free post gets a length
      }
      QApplication::processEvents();
      // captured even when other windows cover it.
      QString screenPath = path;
      screenPath.replace(QRegularExpression(R"(\.png$)", QRegularExpression::CaseInsensitiveOption), "");
#ifdef _WIN32
      HWND hwnd = (HWND)winId();
      RECT rc;
      GetWindowRect(hwnd, &rc);
      HDC screenDc = GetDC(nullptr);
      HDC dc = CreateCompatibleDC(screenDc);
      HBITMAP bmp = CreateCompatibleBitmap(screenDc, rc.right - rc.left, rc.bottom - rc.top);
      HGDIOBJ old = SelectObject(dc, bmp);
      PrintWindow(hwnd, dc, 2 /* PW_RENDERFULLCONTENT */);
      SelectObject(dc, old);
      if (sketchEditor_->isVisible()) {
        QScreen* screen = QGuiApplication::screenAt(QPoint(rc.left + (rc.right - rc.left) / 2, rc.top + (rc.bottom - rc.top) / 2));
        if (screen && windowOpacity() > 0.99) {
          const qreal dpr = screen->devicePixelRatio();
          screen->grabWindow(0, rc.left / dpr, rc.top / dpr, (rc.right - rc.left) / dpr, (rc.bottom - rc.top) / dpr)
              .toImage().save(screenPath + "-screen.png");
        } else {
          // Invisible (a test run): the window's own pixels, with the sketch overlay
          // (its own window) painted on top where it sits.
          QImage image = QImage::fromHBITMAP(bmp);
          QPainter painter(&image);
          const qreal dpr = devicePixelRatioF();
          const QPoint at = sketchEditor_->mapToGlobal(QPoint(0, 0)) - QPoint(int(rc.left / dpr), int(rc.top / dpr));
          painter.drawPixmap(QRectF(QPointF(at) * dpr, QSizeF(sketchEditor_->size()) * dpr), sketchEditor_->grab(),
                             QRectF());
          painter.end();
          image.save(screenPath + "-screen.png");
        }

      } else {
        QImage::fromHBITMAP(bmp).save(screenPath + "-screen.png");
      }
      DeleteObject(bmp);
      DeleteDC(dc);
      ReleaseDC(nullptr, screenDc);
      RECT vr;
      GetWindowRect((HWND)viewer_->winId(), &vr);
      json viewRect = {vr.left - rc.left, vr.top - rc.top, vr.right - vr.left, vr.bottom - vr.top};
#else
      json viewRect = json::array();
#endif
      screenshot().save(path);  // after: rendering offscreen must not disturb the view
      // A report next to the images for automated checks (app/tests): what was drawn and
      // where the 3D view is in -screen.png (x, y, w, h in its pixels).
      json marks = json::array();
      for (const Mark& m : markup_->marks())
        marks.push_back({{"type", m.type.toStdString()}, {"intent", m.intent.toStdString()},
                         {"owner", m.owner.toStdString()}, {"points", int(m.points.size())}, {"note", m.note.toStdString()},
                         {"at", {m.points.value(0)[0], m.points.value(0)[1], m.points.value(0)[2]}}});
      json report = {{"marks", marks}, {"viewRect", viewRect}, {"features", 0}, {"errors", 0}, {"faces", 0},
                     {"describe", markup_->describe([this](const QString& id) { return id; }).toStdString()}};
      json sheetCounts = json::array();
      for (const auto& s : sheets()) sheetCounts.push_back(sheet::count(s));
      report["sheets"] = sheetCounts;
      report["sheetOpen"] = stageStack_->currentWidget() == sheetArea_;
      report["recalled"] = viewer_->recalledCount();
      report["chatStatus"] = chat_->statusText().toStdString();
      report["hint"] = hint_->text().toStdString();
      json selected = json::array();
      for (const QString& id : tree_->selectedIds()) selected.push_back(id.toStdString());
      report["selected"] = selected;
      report["editing"] = editId_.toStdString();
      report["prompt"] = propertyStack_->currentWidget() == prompt_ ? prompt_->command().toStdString() : std::string();
      report["promptTitle"] = propertyStack_->currentWidget() == prompt_ ? prompt_->title().toStdString() : std::string();
      report["editMessage"] = editPanel_->message().toStdString();
      report["editMessageHint"] = editPanel_->messageIsHint();
      { json l = json::array(); for (const QString& t : editPanel_->visibleLabels()) l.push_back(t.toStdString()); report["panelLabels"] = l; }
      report["editPicks"] = int(editSelectionIds_.size());
      report["sketchTool"] = sketchEditor_->tool().toStdString();
      {
        json offered = json::array();
        for (const QString& r : sketchEditor_->selectionRelations()) offered.push_back(r.toStdString());
        report["sketchRelationsOffered"] = offered;
        report["sketchValueBox"] = sketchEditor_->valueBoxOpen();
      }
      report["editMode"] = editMode_.toStdString();
      report["commandTab"] = commands_ ? commands_->currentTab().toStdString() : "";
      report["cornerVisible"] = corner_ && corner_->isVisible();
      report["treeVisible"] = tree_->isVisible();
      report["lastCommand"] = lastCommand_.toStdString();
      report["refGeometry"] = viewer_->refGeometryCount();
      report["rollback"] = model_->doc().value("rollback", json());
      report["previewFaces"] = viewer_->previewFaceCount();
      report["viewHistory"] = viewer_->viewHistorySize();
      report["interference"] = lastInterference_;
      report["mass"] = lastMass_;
      report["sectionProps"] = lastSectionProps_;
      if (viewer_->draftAnalysis()) { const auto c = viewer_->draftCounts(); report["draftAnalysis"] = {c[0], c[1], c[2]}; }
      report["exploded"] = viewer_->explodedParts();
      report["triadPart"] = viewer_->triadPart().toStdString();
      report["analysis"] = lastAnalysis_;
      report["faceColors"] = viewer_->faceColorCount();
      report["texturedParts"] = viewer_->texturedParts();
      report["handleKey"] = handleKey_.toStdString();
      report["sketch3dLines"] = viewer_->sketch3dLineCount();
      report["legend"] = legend_ && legend_->isVisible() ? QTextDocumentFragment::fromHtml(legend_->text()).toPlainText().toStdString() : std::string();
      report["depthHandleValue"] = viewer_->depthHandleShown() ? viewer_->depthHandleDepth() : 0.0;
      report["motion"] = lastMotion_;
      report["displayState"] = displayState_.toStdString();
      report["docParts"] = model_->doc().value("parts", json::array());
      report["activePart"] = activePart_.toStdString();
      report["viewCube"] = viewer_->viewCubeVisible();
      report["viewDir"] = [this]() { const auto d = viewer_->viewDirection(); return json::array({d[0], d[1], d[2]}); }();
      {
        json under = json::array();
        for (const Pick& p : viewer_->picksUnder(QPointF(viewer_->width() / 2.0, viewer_->height() / 2.0)))
          under.push_back(p.kind.toStdString() + ":" + std::to_string(p.index));
        report["underCenter"] = under;
      }
      {
        const auto sp = viewer_->sectionPlane();
        report["section"] = {sp[0], sp[1], sp[2], sp[3], sp[4], sp[5]};
        report["sectionPanel"] = sectionPanel_ && sectionPanel_->isVisible();
      }
      {
        json measures = json::array();
        for (const Mark& m : markup_->marks())
          if (m.type == "measure") measures.push_back({{"kind", m.measure.toStdString()}, {"text", m.measureText().toStdString()}, {"length", m.length()}, {"angle", m.angle}});
        report["measures"] = measures;
        report["measureInfo"] = viewer_->measureInfo().toStdString();
        report["lastTip"] = lastTip_.toStdString();
        report["treeVisibleFeatures"] = tree_->visibleFeatureCount();
        report["coloredFaces"] = viewer_->coloredFaces();
        report["packed"] = lastPack_;
        report["shownShapes"] = viewer_->shownObjects();
        report["bodyObjects"] = viewer_->bodyObjects();
        report["drawing"] = lastDrawing_;
        { json k = json::object(); for (auto it = customKeys_.begin(); it != customKeys_.end(); ++it) k[it.key().toStdString()] = it.value()->shortcut().toString().toStdString(); report["customKeys"] = k; }
        { json g = json::array(); for (const QString& t : editPanel_->groupTitles()) g.push_back(t.toStdString()); report["panelGroups"] = g; }
        report["panelRows"] = editPanel_->visibleRowCount();
        report["progress"] = {lastProgress_.first, lastProgress_.second};
      }
      report["previewOverlay"] = viewer_->previewOverlayFaces();
      report["depthHandle"] = viewer_->depthHandleShown() ? viewer_->depthHandleDepth() : 0.0;
      report["sketchEntities"] = sketchEditor_->isVisible() ? sketchEditor_->entities() : json::array();
      report["sketchStatus"] = sketchEditor_->definitionStatus().toStdString();
      {
        json types = json::array();
        for (const auto& f : model_->doc().value("features", json::array()))
          if (QString::fromStdString(f.value("id", "")) == editId_) for (const auto& r : f.value("relations", json::array())) types.push_back(r.value("type", ""));
        report["sketchRelationTypes"] = types;
      }
      json docFeatures = json::array();
      for (const auto& f : model_->doc().value("features", json::array()))
        docFeatures.push_back({{"id", f.value("id", "")}, {"name", f.value("name", "")}, {"type", f.value("type", "")}, {"part", f.value("part", "")}});
      report["docFeatures"] = docFeatures;
      if (model_->last()) {
        json statuses = json::object();
        for (const auto& s : model_->last()->features) statuses[s.id] = s.status;
        report["statuses"] = statuses;
        report["whatsWrong"] = whatsWrongItems();
        report["whatsWrongButton"] = whatsWrong_ && !whatsWrong_->isHidden() ? whatsWrong_->text().toStdString() : "";
        report["volume"] = model_->last()->volume;
      }
      json visibleSelected = json::array();
      for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        const QTreeWidgetItem* it = tree_->topLevelItem(i);
        if (it->isSelected() && !it->isHidden() && it->data(0, Qt::UserRole).toString() != "")
          visibleSelected.push_back(it->data(0, Qt::UserRole).toString().toStdString());
      }
      report["visibleSelected"] = visibleSelected;
      json collapsedParts = json::array(), suppressedFeatures = json::array();
      for (const QString& id : initiallyCollapsed) collapsedParts.push_back(id.toStdString());
      for (const auto& f : model_->doc().value("features", json::array()))
        if (f.value("suppressed", false)) suppressedFeatures.push_back(f.value("id", ""));
      report["collapsedParts"] = collapsedParts;
      json datumReferences = json::array();
      for (const QString& id : tree_->datumIds()) datumReferences.push_back(id.toStdString());
      report["datumReferences"] = datumReferences;
      if (auto* plane = editPanel_->findChild<QComboBox*>("edit:plane")) {
        report["planeReference"] = plane->currentData().toString().toStdString();
        report["planeChoices"] = plane->count();
      }
      report["suppressedFeatures"] = suppressedFeatures;
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_RELEASE")) {
        partAction({}, "release");
        for (QElapsedTimer t; !t.isValid() || (model_->busy() && t.elapsed() < 30000);) {
          if (!t.isValid()) t.start();
          QApplication::processEvents(QEventLoop::AllEvents, 50);
        }
        partAction({}, "release");  // nothing changed since: no second history step
        json revs = json::object();
        for (const auto& p : model_->doc().value("parts", json::array())) revs[p.value("id", "")] = p.value("rev", "");
        report["partRevs"] = revs;
      }
      report["historySize"] = model_->history().size();
      if (qEnvironmentVariable("CAD_MARKUP_DEMO_CONTEXT") == "lid") {
        tree_->selectIds({"lid_plate"});
        QApplication::processEvents();
        report["messageContext"] = relay_->messageContext().toStdString();
      }
      report["displays"] = viewer_->displayCount();
      report["keptPartsLast"] = viewer_->keptPartsLast();
      report["editFeature"] = editId_.toStdString();
      report["editMode"] = editMode_.toStdString();
      report["editRollback"] = model_->doc().value("rollback", "");
      report["sketchOrthographic"] = viewer_->sketchOrthographic();
      report["sketchEditorActive"] = sketchEditor_->isVisible();
      report["sketchDimensions"] = sketchEditor_->dimensionCount();
      report["sketchRelations"] = sketchEditor_->relationCount();
      report["sketchDegreesOfFreedom"] = sketchEditor_->degreesOfFreedom();
      report["sketchDefinition"] = sketchEditor_->definitionStatus().toStdString();
      for (const auto& f : model_->doc().value("features", json::array()))
        if (f.value("id", "") == editId_.toStdString()) report["editedSketch"] = f;
      json viewerPicks = json::array();
      for (const Pick& p : viewer_->picks()) viewerPicks.push_back({{"kind", p.kind.toStdString()}, {"feature", p.feature.toStdString()}});
      report["picks"] = viewerPicks;
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_DEBOUNCE")) {
        for (const auto& f : model_->doc().value("features", json::array())) {
          if (f.value("id", "") != editId_.toStdString()) continue;
          report["editName"] = f.value("name", "");
          report["editRadius"] = f.value("r", 0.0);
        }
      }
      if (!editPerfReport_.is_null()) report["editPerf"] = editPerfReport_;
      if (!editTestReport_.is_null()) {
        report["editChecks"] = editTestReport_;
        if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_NUMERIC")) report["numericEdit"] = editTestReport_;
      }
      if (qEnvironmentVariableIsSet("CAD_MARKUP_DEMO_NUMERIC"))
        for (const auto& f : model_->doc().value("features", json::array()))
          if (f.value("id", "") == editId_.toStdString()) report["numericSaved"] = f.value("r", json());
      report["visibilityPerf"] = viewer_->visibilityStats();
      json hiddenParts = json::array(), transparentParts = json::array();
      for (const QString& id : viewer_->hiddenParts()) hiddenParts.push_back(id.toStdString());
      for (const QString& id : viewer_->transparentParts()) transparentParts.push_back(id.toStdString());
      report["hiddenParts"] = hiddenParts;
      report["transparentParts"] = transparentParts;
      if (BuildPtr b = model_->last()) {
        int errors = 0;
        for (const auto& f : b->features) errors += f.status == "error";
        report["features"] = int(b->features.size());
        report["errors"] = errors;
        report["faces"] = b->faceCount;
      }
      // Screenshot tests can exercise the real edit-session lifecycle after the images are captured.
      const QString sessionCheck = qEnvironmentVariable("CAD_MARKUP_DEMO_EDIT_SESSION");
      if (!sessionCheck.isEmpty() && !editId_.isEmpty()) {
        const json original = editDocBefore_, edited = model_->doc();
        const size_t start = editHistoryStart_;
        const bool dirty = editDirtyBefore_;
        if (sessionCheck == "cancel") {
          cancelEdit();
          report["editCancelExact"] = model_->doc() == original && model_->history().size() == start &&
                                      !model_->history().canRedo() && model_->dirty() == dirty;
        } else if (sessionCheck == "accept") {
          json expected = edited;
          if (original.contains("rollback")) expected["rollback"] = original["rollback"];
          else expected.erase("rollback");
          acceptEdit();
          const bool oneStep = model_->history().size() == start + 1;
          model_->undo();
          const bool undoExact = model_->doc() == original;
          model_->redo();
          report["editRollbackRestored"] = model_->doc() == expected;
          report["editAcceptUndoRedo"] = oneStep && undoExact && model_->doc() == expected;
        } else if (sessionCheck == "external") {
          edit({{{"op", "set"}, {"id", "base"}, {"path", "depth"}, {"value", 12}}}, "AI: outside edit", "ai-outside-test");
          report["editExternalClosed"] = editId_.isEmpty() && model_->history().size() == start + 2;
          report["editExternalApplied"] = model_->doc() != edited;
        }
      }
      QFile rf(screenPath + "-report.json");
      if (rf.open(QIODevice::WriteOnly)) rf.write(QByteArray::fromStdString(report.dump(2)));
      rf.close();
      if (!editId_.isEmpty()) cancelEdit();  // else closing would cancel it and mark the model unsaved again
      model_->markSaved();  // a screenshot run never asks to save
      close();
    });
   });
   });
  });
}
