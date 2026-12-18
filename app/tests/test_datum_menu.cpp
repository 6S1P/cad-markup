#include "panels.h"

#include <QContextMenuEvent>
#include <QMenu>
#include <QTest>
#include <QTimer>

class DatumMenuTest : public QObject {
  Q_OBJECT
private slots:
  void visibilityDoesNotRename() {
    FeatureTree tree;
    const auto doc = cad::json::parse(R"({"features":[{"id":"s","type":"sketch","name":"Profile"}]})");
    tree.refresh(doc, {}, {});
    tree.resize(360, 500);
    tree.show();
    QApplication::processEvents();

    QStringList changes;
    std::vector<cad::json> edits;
    connect(&tree, &FeatureTree::editOps, this, [&](const OpList& ops, const QString&) {
      edits.insert(edits.end(), ops.ops.begin(), ops.ops.end());
    });
    connect(&tree, &FeatureTree::datumVisibilityChanged, this, [&](const QString& id, bool shown) {
      changes << id + (shown ? "+" : "-");
    });
    auto choose = [&](QString row, QString label) {
      changes.clear();
      const auto items = tree.findItems(row, Qt::MatchExactly);
      QCOMPARE(items.size(), 1);
      auto* view = tree.viewport();
      const QPoint at = tree.visualItemRect(items.first()).center();
      QCOMPARE(tree.itemAt(at), items.first());
      QTest::mouseClick(view, Qt::RightButton, {}, at);
      bool clicked = false;
      QTimer::singleShot(0, &tree, [&]() {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        for (auto* action : menu->actions()) {
          if (action->text() != label) continue;
          clicked = true;
          QTest::mouseClick(menu, Qt::LeftButton, {}, menu->actionGeometry(action).center());
          return;
        }
        menu->close();
      });
      QContextMenuEvent event(QContextMenuEvent::Mouse, at, view->mapToGlobal(at));
      QApplication::sendEvent(view, &event);
      QVERIFY(clicked);
      QVERIFY(edits.empty());
    };
    for (const QString& id : tree.datumIds()) {
      const QString row = id == "origin" ? "Origin" : id + " plane";
      choose(row, "Hide");
      QCOMPARE(changes, QStringList{id + "-"});
      tree.refresh(doc, {}, {});
      choose(row, "Show");
      QCOMPARE(changes, QStringList{id + "+"});
    }
    choose("Reference geometry", "Hide all reference geometry");
    QCOMPARE(changes, QStringList({"origin-", "XY-", "XZ-", "YZ-"}));
    choose("Reference geometry", "Show all reference geometry");
    QCOMPARE(changes, QStringList({"origin+", "XY+", "XZ+", "YZ+"}));

    // A real feature text edit must still reach the document exactly once.
    const auto rows = tree.findItems("Profile", Qt::MatchExactly);
    QCOMPARE(rows.size(), 1);
    rows.first()->setText(0, "New profile");
    QCOMPARE(edits.size(), size_t(1));
    QVERIFY(edits.front() == cad::json::parse(R"({"op":"set","id":"s","path":"name","value":"New profile"})"));
  }
};

QTEST_MAIN(DatumMenuTest)
#include "test_datum_menu.moc"
