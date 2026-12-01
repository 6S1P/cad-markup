#pragma once

#include <QLabel>
#include <QMainWindow>
#include <QSet>
#include <QTimer>

#include "appmodel.h"

class Viewer;
class FeatureTree;
class PropertyPanel;
class ParamsPanel;
class ChatPanel;
class Relay;
class QMenu;
class QAction;

class MainWindow : public QMainWindow {
  Q_OBJECT
public:
  MainWindow();
  bool openFile(const QString& path);
  void checkRecovery();

  // Applies an edit from any source. Returns the error (empty = done) instead of throwing.
  QString edit(const std::vector<cad::json>& ops, const QString& label, const QString& group = {});
  AppModel* model() { return model_; }
  Viewer* viewer() { return viewer_; }
  // What the user has selected, as text for the AI ("face 4 (plane +z) of Base plate").
  QString selectionContext() const;
  cad::json selectionJson() const;
  // Marks the features one AI turn changed (badges + a short color flash).
  void showAiChange(const cad::Change& change, BuildPtr before);
  // The whole window as an image (the 3D view rendered offscreen into it).
  QImage screenshot();

protected:
  void closeEvent(QCloseEvent* e) override;

private:
  void buildUi();
  void buildMenus();
  void applyTheme(bool dark);
  void newFile();
  void open();
  bool save();
  bool saveAs();
  bool saveTo(const QString& path);
  bool maybeSave();
  void exportStep();
  void addRecent(const QString& path);
  void refreshRecent();
  void updateTitle();
  void onRebuilt(BuildPtr r);
  void showProperties(const QString& id);
  void autosave();
  QString autosavePath() const;

  AppModel* model_;
  Viewer* viewer_;
  FeatureTree* tree_;
  PropertyPanel* props_;
  ParamsPanel* params_;
  ChatPanel* chat_;
  Relay* relay_;
  QLabel* status_;
  QLabel* busy_;
  QMenu* recentMenu_;
  QAction* undoAct_;
  QAction* redoAct_;
  QTimer autosaveTimer_;
  QSet<QString> aiChanged_;
  struct Flash { QStringList added, modified; BuildPtr before; bool pending = false; } flash_;
  bool dark_ = false;
};
