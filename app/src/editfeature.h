#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QPushButton>
#include <QSet>
#include <QTimer>

#include "panels.h"

class EditFeaturePanel : public QWidget {
  Q_OBJECT
public:
  explicit EditFeaturePanel(QWidget* parent = nullptr);
  void pressEnter();  // Enter: leave the box being typed in, or (none) OK
  // Esc backs out one step (SolidWorks): first leaves the number being typed (its old value
  // back), then cancels the edit.
  void pressEscape();
  void showFeature(const cad::json& feature, const cad::json& doc, BuildPtr build);
  void setStatus(const cad::FeatureStatus* status);
  void setBuild(BuildPtr build);
  void setPickDisplay(bool on);
  void setSelection(const QString& rule, const QStringList& rows);
  void flush();
  void discardPending();
  void setExpressionMode(bool on);
  bool expressionMode() const;
  QString featureId() const { return id_; }
  QString pickKind() const;

signals:
  void editOps(const OpList& ops, const QString& label);
  void accepted();
  void cancelled();
  void editSketchRequested(const QString& id);
  void repairRequested(const QString& id);
  void removePickRequested(int index);
  void hoverPickRequested(int index);
  void pickDisplayRequested(bool on);
  void faceSelectorRequested(const QString& path);  // fill "path" with the face selected in the view

private:
  QLineEdit* addText(const QString& path, const QString& label, bool numeric = false);
  QComboBox* addCombo(const QString& path, const QString& label, const QStringList& values,
                      const QString& current);
  void addPlaneField(const QString& path, const QString& label);
  QCheckBox* addCheck(const QString& path, const QString& label, bool checked);
  void addGenericRows(const cad::json& node, const QString& path, int depth);
  void addSketchFields(const QString& path, const QString& label = "Sketch");
  void addSelectionFields(const QString& path, const QString& label);
  // A checklist of earlier features (or sketches) for a list-of-ids field: patterns, mirror, loft, knit.
  void addIdListField(const QString& path, const QString& label, bool sketches);
  // X / Y / Z or a reference axis, for a direction or axis field.
  void addAxisField(const QString& path, const QString& label);
  // Shows or hides a field row (end conditions, hole depth); folding a group keeps it hidden.
  void setFieldVisible(const QString& path, bool on);
  bool awaitingPicks() const;  // a pick-based feature with nothing picked yet
  void updateEvaluated(const QString& path);
  bool fieldValue(const QString& path, cad::json& value) const;
  QString displayValue(const QString& path) const;
  void emitNow(const QString& path, const cad::json& value);

  QString id_, type_;
  cad::json feature_, doc_;
  BuildPtr build_;
  bool refreshing_ = false;
  QSet<QString> consumed_;
  QLabel* title_;
  QCheckBox* expressions_;
  QLabel* error_;
  QPushButton* fix_;
  QPushButton* repair_;
  QWidget* form_;
  QFormLayout* rows_;
  // Collapsible group boxes (SolidWorks' PropertyManager): a header row; the rows after it, up to
  // the next header, fold away. Folded titles are remembered.
  QList<class QToolButton*> groups_;
  void addGroup(const QString& title, const QString& icon);
  void applyGroups();
public:
  QStringList groupTitles() const;
  void setGroupCollapsed(const QString& title, bool collapsed);
  int visibleRowCount() const;
  QStringList visibleLabels() const;   // the labels of the rows shown (for the app tests)
  QString message() const;             // the text above the form ("" = none)
  bool messageIsHint() const { return messageHint_; }
private:
  QLabel* selectionRule_ = nullptr;
  QListWidget* selection_ = nullptr;
  QCheckBox* pickDisplay_ = nullptr;
  cad::json fixOp_;
  cad::FeatureStatus status_;
  bool hasStatus_ = false;
  bool messageHint_ = false;
  QTimer debounce_;
  QMap<QString, QLineEdit*> edits_;
  QMap<QString, QLabel*> evaluated_;
  QMap<QString, QWidget*> containers_;
  QMap<QString, QString> originals_;
  QSet<QString> pending_, numeric_;
  QSet<QString> vectors_;          // fields shown as "x, y, z" (a list of numbers)
  QSet<QString> pointLists_;       // fields shown as "x, y; x, y" (a list of points)
  QSet<QWidget*> hiddenFields_;    // rows hidden by the feature's options
};
