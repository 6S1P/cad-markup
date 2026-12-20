// Feature tree, property panel, parameters panel.
#pragma once

#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QFormLayout>

#include "appmodel.h"

// A list of edits. (Qt signals can't carry nlohmann::json directly: its moc checks trip on it.)
struct OpList {
  std::vector<cad::json> ops;
  OpList() = default;
  OpList(std::vector<cad::json> v) : ops(std::move(v)) {}
  OpList(std::initializer_list<cad::json> l) : ops(l) {}
};

QIcon statusIcon(const QString& status, bool badge = false);

class FeatureTree : public QTreeWidget {
  Q_OBJECT
public:
  explicit FeatureTree(QWidget* parent = nullptr);
  void refresh(const cad::json& doc, BuildPtr build, const QSet<QString>& aiChanged);
  void collapseParts(const cad::json& doc);
  // The folder of the open file: reference imports (another .cad.json) open their part's own
  // feature tree in place, read from there.
  void setBaseDir(const QString& dir) { baseDir_ = dir; }
  // The rows shown now, top to bottom (kind, name, depth, type): what UI tests check.
  cad::json visibleRows() const;
  // Opens / closes the first row (part, group, folder or imported tree) whose name starts with
  // this text, as its chevron does. False when there is none. For UI tests.
  bool toggleRow(const QString& name);
  // Open a sub-assembly, part or copies group in the tree (SolidWorks' Open / Edit in context,
  // for the tree only): only its rows show, under a breadcrumb. "" = the whole model. The 3D
  // view does not change (Isolate does that).
  // Isolate: only these parts' rows (and the rows they sit in) show; empty = all.
  void setIsolated(const QStringList& parts);
  void enterScope(const QString& key);
  QString scope() const { return scope_; }
  bool enterRow(const QString& name);  // enterScope on the row named so (UI tests)
  int depthOffset() const { return scopeDepth_; }
  // A part's row, shown: its sub-assemblies and copies group open, scrolled to, selected.
  void revealPart(const QString& id);
  QStringList scopeParts() const;  // the parts inside the entered scope (empty: none entered)
  void setPartCollapsed(const QString& id, bool collapsed);
  QStringList collapsedParts() const;
  QStringList datumIds() const;
  void setFolderSuppressed(const QString& part, const QString& path, bool suppressed);
  void selectIds(const QStringList& ids);
  void setFilter(const QString& text);  // feature tree search (SolidWorks' filter box)
  int visibleFeatureCount() const;
  // Assembly parts: the one under the mouse in the 3D view, and which are hidden / see-through.
  void setHoverPart(const QString& id);
  void setPartStates(const QSet<QString>& hidden, const QSet<QString>& transparent);
  QStringList selectedIds() const;
  QString selectedDatum() const;  // a selected XY / XZ / YZ row ("" = none)
  QStringList designDrivers() const;
  QRect rowRect(const QString& id) const;  // that row (feature or reference plane) in viewport coordinates
  QPair<QString, QString> editTargets(const QString& id) const;
  int numberOf(const QString& featureId) const;  // the #number shown in the tree (0 = none)
  QString idOfNumber(int number) const;          // the feature shown as #number (empty = none)

signals:
  void selectionIds(const QStringList& ids);
  void dimensionsRequested(const QString& id);
  void parameterRequested(const QString& key);
  void editFeatureRequested(const QString& id);
  void editSketchRequested(const QString& id);
  void editOps(const OpList& ops, const QString& label);
  void removeMesh(const QString& id);
  void openSheet(const QString& id);
  void removeSheet(const QString& id);
  void renameSheet(const QString& id, const QString& name);
  void newSheet();
  // Assembly parts: action = select | move | assign (a feature to a part) | new | delete | rename:<name>
  void partAction(const QString& id, const QString& action);
  void partsSelected(const QStringList& parts);  // Shift / Ctrl click on part rows
  void countChanged(int features, int meshes, int sheets);
  void datumVisibilityChanged(const QString& id, bool visible);
  // The scope entered: names and keys from the top level down to it (empty = the whole model).
  void scopeChanged(const QStringList& names, const QStringList& keys);
  void openPartFile(const QString& path);  // an imported part's own .cad.json

protected:
  void dropEvent(QDropEvent* e) override;
  void contextMenuEvent(QContextMenuEvent* e) override;
  // The rollback bar (SolidWorks): drag it up to roll the model back, down to roll forward.
  void mousePressEvent(QMouseEvent* e) override;
  void mouseMoveEvent(QMouseEvent* e) override;
  void mouseReleaseEvent(QMouseEvent* e) override;

public:
  // Drops the rollback bar under the row at viewport y (as the mouse would).
  void dropRollbackBarAt(int y);
  int rowCenterY(const QString& featureId) const;  // viewport y of a feature row (-1 = none)

private:
  bool refreshing_ = false;
  bool barDrag_ = false;
  QString partAnchor_;          // the last part clicked without Shift (Shift selects from it)
  QStringList selectedParts_;
 public:
  // A part row clicked with these modifiers: select it alone, add / remove it (Ctrl), or every
  // part row from the anchor to it (Shift). Public for the test hook.
  void clickPart(const QString& id, Qt::KeyboardModifiers mods);
  QStringList selectedParts() const;  // part rows selected now
 private:
  void applyCollapse();
  void addSourceTree(QTreeWidgetItem* importRow, const cad::json& f, const QString& dir, QStringList ancestors, int depth,
                     const QString& key, int nesting);
  void toggleCollapsed(const QString& key);
  QSet<QString> collapsed_{"design"};  // part / folder rows that are closed (kept across refreshes)
  QSet<QString> seenKeys_;   // copies groups and imported trees seen so far: they start closed
  QString baseDir_;
  QSet<QString> isolated_;  // isolated parts (with what is inside them)
  QString scope_;       // the entered row's header key ("" = whole model)
  int scopeDepth_ = 0;  // its depth: rows inside draw that much further left
  bool chevronHit(const QTreeWidgetItem* it) const;  // the mouse is on that row's chevron
  void addMatesFolder(const cad::json& doc, const std::vector<int>& kids, const QString& parentId, int depth, const QStringList& ancestors);
  QString filter_;           // the search box: only rows whose name, type or id has it
  bool partHasBoard(const QString& id) const;
  cad::json lastDoc_;        // the document shown (folder menus need every feature's folder)
  BuildPtr lastBuild_;
  QSet<QString> hiddenDatums_;
  QSet<QString> hiddenParts_, transparentParts_;  // shown on the part rows (the viewer owns them)
};

class PropertyPanel : public QWidget {
  Q_OBJECT
public:
  explicit PropertyPanel(QWidget* parent = nullptr);
  void showFeature(const cad::json& feature, const cad::FeatureStatus* status, BuildPtr build = nullptr);
  void clear();
  QString featureId() const { return id_; }

signals:
  void editOps(const OpList& ops, const QString& label);
  void modifyRequested(QString id, QString path, QPoint at);
  void repairRequested(const QString& id);

private:
  void addRows(const cad::json& node, const QString& path, int depth);
  QString id_;
  cad::json feature_;
  BuildPtr build_;
  cad::FeatureStatus status_;
  bool hasStatus_ = false;
  QCheckBox* expressions_;
  QLabel* title_;
  QLabel* error_;
  QPushButton* fix_;
  QPushButton* repair_;
  QWidget* form_;
  QFormLayout* rows_;
  cad::json fixOp_;
};

class ParamsPanel : public QWidget {
  Q_OBJECT
public:
  explicit ParamsPanel(QWidget* parent = nullptr);
  void refresh(const cad::json& doc, BuildPtr build);

signals:
  void editOps(const OpList& ops, const QString& label);
  void parameterRequested(const QString& key);

private:
  cad::json doc_;
  static cad::json paramOp(const QString& label, const cad::json& value);
  QTableWidget* table_;
  bool refreshing_ = false;
};

// Parses what the user typed: numbers, true/false and JSON stay as they are; anything
// else ("w/2 + 3") is kept as an expression string.
cad::json parseTyped(const QString& text);
QString showValue(const cad::json& v);
bool evaluatedNumber(const cad::json& value, const BuildPtr& build, double& result);
QString editableValue(const cad::json& value, const BuildPtr& build, bool numeric, bool expressions);
