#pragma once

#include <optional>

#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QSet>

#include <QLabel>
#include <QMainWindow>
#include <gp_Ax1.hxx>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include "appmodel.h"
#include "drawing.h"
#include "markup.h"

class Viewer;
class Dimensions;
struct ModelDimension;
class CommandBar;
class SketchEditor;
class FeatureTree;
class PropertyPanel;
class EditFeaturePanel;
class ParamsPanel;
class ChatPanel;
class Relay;
class Markup;
class SheetView;
class QMenu;
class QAction;
class QAbstractButton;
class QStackedWidget;
class QToolButton;
class QTabWidget;
class QSplitter;
class QPushButton;
class Updater;

class MainWindow : public QMainWindow {
  Q_OBJECT
public:
  void fitToScreen();  // the saved size if it fits this screen, else most of the screen
  MainWindow();
  bool openFile(const QString& path);
  QString switchBlocker() const;
  void adoptRevision(const AppModel& prepared);
  struct BambuResult { bool ok; QString message; };
  QFuture<BambuResult> openInBambu(const QString& part = {});
  bool saveTo(const QString& path);
  // Why STEP imports were refused or suppressed by the last open / import (empty: none).
  QStringList importWarnings() const { return importWarnings_; }
  // Imports a KiCad board (.kicad_pcb) as a new assembly part, in the background: KiCad exports
  // it to STEP (cached), the STEP is checked, then the part is added. `done` gets "" or why not
  // (without `done`, a problem is shown in a message box).
  void importBoard(const QString& board, std::function<void(QString)> done = {});
  // Live link: exports a KiCad board again and points every import of it at the new STEP
  // (their parts stay where they are). `why` is "changed" (the file changed), "open" (stale
  // after opening) or "menu". `done` gets "" or why not.
  void refreshBoard(const QString& board, const QString& why, std::function<void(QString)> done = {});
  QStringList boardSources(const QString& partId = {}) const;  // .kicad_pcb files imports came from
  // Where models saved by name live (Documents/CAD Markup; CAD_MARKUP_LIBRARY overrides).
  static QString libraryDir();
  static QString startDir();  // where file dialogs open: the last folder used, else the library
  void checkRecovery();
  // After start-up: "What's new" if this version is new since the last run.
  void showWhatsNew();

  // Applies an edit from any source. Returns the error (empty = done) instead of throwing.
  QString edit(const std::vector<cad::json>& ops, const QString& label, const QString& group = {});
  AppModel* model() { return model_; }
  Viewer* viewer() { return viewer_; }
  Markup* markup() { return markup_; }
  // What the user has selected, as text for the AI ("face 4 (plane +z) of Base plate").
  QString selectionContext() const;
  cad::json selectionJson() const;
  // The sub-assembly / part opened in the tree (breadcrumb text, "" = none) and the parts in it.
  QString treeScopePath() const { return crumbNames_.join(" › "); }
  QStringList treeScopeParts() const;
  QStringList designDrivers() const;
  // "feature #3 "Upright wall" [wall]" or "mesh "bracket.stl" [mesh1]".
  QString ownerLabel(const QString& id) const;
  // Marks the features one AI turn changed (badges + a short color flash).
  void showAiChange(const cad::Change& change, BuildPtr before);
  // The whole window as an image (the 3D view rendered offscreen into it).
  QImage screenshot();
  // Just the 3D view, with the marks on it, at the size it has on screen.
  QImage viewShot();
  // For docs and checks: optionally draw a few marks like a user, save the window, quit.
  void runShot(const QString& path, bool demoMarks);
  // Sketchbook: the sheets in the document, and opening one in the stage.
  cad::json sheets() const;
  void openSheet(const QString& id);
  void newSheet();
  void showModel() { updateStage(true); }  // leaves a sheet for the 3D view
  bool selectFeatureNumber(int n);
  void openEditFeature(const QString& id, int pick = -1);
  void openSketchEditor(const QString& id);
  void partAction(const QString& id, const QString& action);  // assembly parts (see FeatureTree::partAction)         // the #n in the tree

protected:
  void closeEvent(QCloseEvent* e) override;
  bool eventFilter(QObject* watched, QEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* e) override;
  void dropEvent(QDropEvent* e) override;

private:
  friend class Relay;
  std::vector<std::map<std::string,cad::Frame>> studyFrames_;
  void buildUi();
  QWidget* buildTopBar();
  QWidget* buildCommandBar();
  // SolidWorks-style commands (the command bar, S box, Enter to repeat): "extrude", "fillet",
  // "sk-line", "measure", ...
  void runCommand(const QString& id);
  void insertFeature(const QString& command);
  // A new, empty sketch on a plane ("XY", "XZ", "YZ" or {"face": selector}), opened for drawing.
  void newSketch(const cad::json& plane);
  void sketchOnFace(int face, const QString& pickMode = {});
  // Sketch / Extrude with nothing selected: click a plane, a flat face or (Extrude) a sketch.
  void beginPlanePick(const QString& mode);
  void endPlanePick();
  void planePicked(QString mode, const cad::json& plane);
  cad::json interactionState() const;  // for tests: what is being edited, picked, waiting
  void showShortcutBox();
  void showViewMenu();
  void placeCorner();
  // Section View panel over the view: reference plane / face, offset, rotation, flip.
  void applySection();
  QFrame* sectionPanel_ = nullptr;
  class QComboBox* secRef_ = nullptr;
  class QDoubleSpinBox *secOffset_ = nullptr, *secRotX_ = nullptr, *secRotY_ = nullptr;
  class QCheckBox* secFlip_ = nullptr;
  class QLabel* secProps_ = nullptr;  // Section Properties: area and centroid of the cut
  void updateSectionProps();
  cad::json lastSectionProps_;
  void toggleDraftAnalysis();
  int secFace_ = -1;
  void showLint();
  // What's Wrong (SolidWorks): every rebuild error and warning, with how to fix it.
  cad::json whatsWrongItems() const;
  void showWhatsWrong();
  // Mate (SolidWorks): two faces picked on two parts; the second part slides onto the first.
  void addMate(const QString& type);
  // Interference Detection (SolidWorks): parts that overlap (mm³) and the clearance between the others.
  void checkInterference(bool showDialog);
  void massProperties(bool showDialog);
  void showConfigurations();
  // Pack and Go (SolidWorks): the document and every file it references, copied into one folder
  // with the references pointing at the copies. Returns "" or what went wrong.
  QString packAndGo(const QString& folder);
  QStringList fileReferences() const;  // files the document points to (absolute paths that exist)
  void applyAppearances();          // the document's "appearance" colors, to the viewer
  void setAppearance(const QColor& c);  // the selected features (or the picked faces' features, or the active part)  // configurations as a design table: rows = configurations, columns = parameters  // SolidWorks' Mass Properties: material, mass, center of gravity, moments
  cad::json lastMass_;
  bool isolated_ = false;
  QStringList isolationParts_;
  struct Visibility {
    QSet<QString> hidden, transparent;
    QStringList isolation;
  };
  struct VisibilityStep {
    size_t depth;
    QString label;
    Visibility before, after;
  };
  std::vector<VisibilityStep> visibilityUndo_, visibilityRedo_;
  Visibility visibility() const;
  void recordVisibility(const Visibility& before, const QString& label);
  const VisibilityStep* nextVisibility(bool redo) const;
  bool stepVisibility(bool redo);
  void resetModelState();  // before another model loads: nothing of the last one carries over
  class QLineEdit* treeFilter_ = nullptr;
  // Tree breadcrumb: the scope entered in the tree, and the assemblies an "Open part" came from.
  class QLabel* treeCrumbs_ = nullptr;
  QStringList crumbNames_, crumbKeys_;
  QStringList backStack_;  // files to go back to (the last is the assembly this part was opened from)
  void updateCrumbs();
  void openPartFrom(const QString& path);
  int lastPack_ = 0;
  cad::json lastDrawing_;  // tests: the exported drawing's scale and line counts
  int contextBarShown_ = 0;
  // Customizable keyboard shortcuts (SolidWorks' Customize > Keyboard): a key per command, kept
  // in the settings ("shortcuts/<command id>").
  QHash<QString, QAction*> customKeys_;
  void applyCustomShortcuts();
  void setCustomShortcut(const QString& commandId, const QKeySequence& key);
  void showCustomizeShortcuts();  // buttons on the last context toolbar (tests)
  class QProgressBar* rebuildBar_ = nullptr;
  QPushButton* stopRebuild_ = nullptr;
  QElapsedTimer rebuildShowAt_;
  std::pair<int, int> lastProgress_{0, 0};
  QString featureTip(const QString& featureId) const;  // "Extrude1 (extrude): depth 10 mm, ..."
  QString lastTip_;
  void escapeStep();  // Esc in the view with nothing selected: leave analysis, edit-in-context, isolate
  // Exploded view: parts move apart (a part's own "explode": [x, y, z], else away from the middle).
  void toggleExplode();
  bool exploded_ = false;
  // Assemblies: the part a pick / tree selection is on ("" = none), Move with Triad, Motion Study
  // (a rotary motor turning a part, with the first collision), Display States (saved hide /
  // see-through / exploded sets).
  QString selectedPart() const;
  void toggleTriad(const QString& part);
  void moveWithTriad(const QString& part, int axis, double amount, bool rotate);
  void runMotion(const QString& part, bool animate);
  // The Motion Study bar over the view: the axis (auto = the part's biggest round face, or X / Y / Z
  // through its middle), a slider over the free range, Play and Close.
  void showMotionBar(const QString& part, const gp_Ax1& ax, int maxDeg, const QString& result);
  QWidget* motionBar_ = nullptr;
  int motionAxis_ = -1;  // -1 auto, else 0 / 1 / 2
  cad::json lastMotion_;
  DrawingOptions drawingOptions_;  // test runs: views for the next drawing
  QTimer* motionTimer_ = nullptr;
  void saveDisplayState(const QString& name);
  void applyDisplayState(const QString& name);
  void displayStatesMenu();
  QString displayState_;
  cad::json lastInterference_;
  QPushButton* whatsWrong_ = nullptr;
  void runFlexTest();
  QWidget* buildLeftPanel();
  QWidget* buildStage();
  QWidget* buildWelcome();
  QWidget* buildSheetArea();
  void editSheet(const cad::json& sheet, const QString& label);
  void buildMenu(QMenu* menu);
  void applyTheme(bool dark);
  QToolButton* iconButton(const QString& icon, const QString& tip, QWidget* parent);
  void refreshIcons();
  void newFile();
  void startPlate();
  void open();
  void importModel();
  bool importPath(const QString& path);
  bool save();
  bool saveAs();
  bool maybeSave();
  QStringList guardImports(cad::json& doc);
  void warnLater(const QString& title, const QString& text);
  void exportStep();
  void addRecent(const QString& path);
  void refreshRecent();
  void updateTitle();
  void runEditPerfCheck(const QString& path);
  void onRebuilt(BuildPtr r);
  void syncMeshes();
  void updateStage(bool toModel = false);
  void updateUndo();
  void showProperties(const QString& id);
  void askAiToRepair(const QString& id);
  void beginEditSession();
  void showEditTarget(const cad::json& feature, bool sketch, int pick = -1);
  void acceptEdit();
  void cancelEdit();
  void finishEditUi();
  // The extrude depth arrow while an extrude is open; setDepth changes its depth (or its parameter).
  void updateDepthHandle();
  // The part a new feature goes in: the part of the feature named first (a picked face's owner,
  // the sketch), else the selected part row, else a selected feature's part, else the last one's.
  std::string targetPart(const QStringList& hints) const;
  // Edit Part in context (SolidWorks): new sketches and features go into this part; the others
  // are faded but can still be picked and referenced (Convert Entities, up-to-surface).
  QString activePart_;
  QString instantId_;
  QString instantKeep_;  // after an Instant3D drag: pick that feature's face again once rebuilt
  int instantFace_ = -1;
  QString handleKey_ = "depth";  // the field Instant3D's arrow drags: extrude depth, fillet r, chamfer d, shell thickness
  // Thickness (faces thinner than `minT` red, up to twice it yellow) and Undercut (trapped faces
  // red, along the selected flat face's normal or +Z) analyses; counts for tests.
  void thicknessAnalysis(double minT);
  void undercutAnalysis(cad::Vec3 pull = {0, 0, 0});  // 0: the selected flat face's normal, else +Z
  void showLegend(const QList<QPair<QColor, QString>>& rows);  // empty hides it
  QLabel* legend_ = nullptr;
  double thicknessMin_ = 1;
  cad::json lastAnalysis_;
  void setTexture(const QString& part, const QString& name);  // "" name = none
  void applyTextures();
  // 3D sketch drawn by hand: clicks on the model (or in space) add points; finishing makes the sketch3d.
  void toggleDraw3d();
  void addDraw3dPoint(const P3& p);
  std::vector<P3> draw3d_;
  bool drawing3d_ = false;  // Instant3D: the extrude whose end face is selected (its arrow drags its depth)
  QSet<QString> fadedForContext_;
  void setEditDepth(double depth);
  void setEditRadiusForTest(double value);
  void showDimensions(const QString& id);
  void modifyField(const QString& id, const QString& path, const QPoint& anchor);
  void modify(ModelDimension d, QPoint anchor);
  Dimensions* dimensions_ = nullptr;
  void closeEditForExternal(const QString& reason);
  void refreshEditSelection(BuildPtr build);
  void toggleEditPick(int index);
  void setEditPickDisplay(bool on);
  void setTool(const QString& tool);
  void autosave();
  QString autosavePath() const;
  // Updates: the top-bar pill, and quitting for an update (state kept for the restart).
  void refreshUpdatePill();
  void restartForUpdate();
  void quitForUpdate();

  CommandBar* commands_ = nullptr;
  QAction* fullToolsAct_ = nullptr;
  QWidget *sketchCorner_ = nullptr, *markupRail_ = nullptr, *treeBox_ = nullptr;
  QWidget* corner_ = nullptr;   // confirmation corner: OK / Cancel over the 3D view
  QString lastCommand_;         // Enter repeats it
  int pickJobs_ = 0;            // edge / face picks being resolved on the kernel thread
  QVector<int> queuedPicks_;    // edges / faces selected before Fillet, Chamfer, Shell: added one by one
  AppModel* model_;
  Markup* markup_;
  Viewer* viewer_;
  SketchEditor* sketchEditor_ = nullptr;
  FeatureTree* tree_;
  PropertyPanel* props_;
  EditFeaturePanel* editPanel_ = nullptr;
  QStackedWidget* propertyStack_ = nullptr;
  ParamsPanel* params_;
  ChatPanel* chat_;
  Relay* relay_;
  QSplitter* split_;
  QSplitter* leftSplit_ = nullptr;
  QStackedWidget* stageStack_;
  QWidget* welcome_;
  QWidget* viewArea_;
  QWidget* viewPresets_ = nullptr;
  QWidget* sheetArea_ = nullptr;
  SheetView* sheetView_ = nullptr;
  QLabel* sheetTitle_ = nullptr;
  QMap<QString, QToolButton*> sheetTools_;
  QTabWidget* details_;
  QLabel* docTitle_ = nullptr;
  QLabel* docSub_ = nullptr;
  QLabel* treeCount_;
  QLabel* status_;
  QLabel* hint_;
  QLabel* busy_;
  QWidget* recentBox_ = nullptr;
  QMenu* recentMenu_ = nullptr;
  QAction* undoAct_;
  QAction* redoAct_;
  QAction* xrayAct_;
  QAction* sectionAct_;
  QAction* edgesAct_;
  QAction* detailsAct_;
  QAction* darkAct_;
  QMap<QString, QToolButton*> toolButtons_;
  QMap<QString, QToolButton*> intentButtons_;
  QList<QPair<QPointer<QAbstractButton>, QString>> icons_;  // buttons to re-color on a theme change
  QTimer autosaveTimer_;
  QStringList importWarnings_;
  QSet<QString> aiChanged_;
  struct Flash { QStringList added, modified; BuildPtr before; bool pending = false; } flash_;
  bool dark_ = false;
  Updater* updater_ = nullptr;
  QPushButton* updatePill_ = nullptr;
  bool restartWhenIdle_ = false;  // the user clicked Restart while Claude was working
  QFileSystemWatcher* boardWatch_ = nullptr;  // the boards imports came from (live link)
  QTimer* boardTimer_ = nullptr;             // waits until KiCad has finished saving
  QSet<QString> boardsChanged_, boardsRefreshing_, boardsAgain_;
  void watchBoards();
  void syncStaleBoards();  // after opening: boards that changed since their STEP was made
  QString statusNote_;  // shown before the rebuild's status for a few seconds ("Updated X from KiCad")
  void noteStatus(const QString& note);
  int boardImports_ = 0;          // KiCad boards being exported / checked (screenshot runs wait)
  bool checkingSteps_ = false;   // a STEP file is being tested in the helper (screenshot runs wait)
  bool updating_ = false;         // quitting for an update: no save prompt, keep the autosave

  QString editId_, editGroup_, editToolBefore_;
  // Undo / redo inside the open edit (SolidWorks: Ctrl+Z steps back one change in the PropertyManager).
  std::vector<cad::json> editUndo_, editRedo_;
  bool editUndoing_ = false;
  cad::json featureJson(const QString& id) const;
  bool editStep(bool redo);
  QString editMode_ = "feature";
  cad::json editDocBefore_;
  QByteArray editLeftState_;
  size_t editHistoryStart_ = 0;
  int editCounter_ = 0;
  int pendingEditPick_ = -1;
  bool editDirtyBefore_ = false, editEdgesBefore_ = true, editDetailsBefore_ = false;
  bool closingEdit_ = false;
  bool editSelectionBusy_ = false;
  bool editPrePick_ = true, editFullAfterPick_ = false;
  QVector<int> editSelectionIds_;
  QString pendingSketchTool_;  // a sketch tool clicked with no sketch open: used once the sketch starts
  QString planePick_;  // "sketch" or the feature command (extrude, revolve, ...) waiting for a plane / sketch
  QString pendingFeature_;  // that command, run on the new sketch when it is closed
  bool facePending_ = false;  // a face sketch is asking the kernel for its plane
  QStringList demoProblems_;  // test steps that could not be done as a person would (no such button, ...)
  BuildPtr editPreDisplay_;
  cad::Shape editPreShape_;
  QString editPreDisplayId_;
  cad::json editPerfReport_;
  bool demoOpsDone_ = false;  // CAD_MARKUP_DEMO_OPS applied
  cad::json editTestReport_;
  bool hasSavedGeometry_ = false;
  // Dragging a part with the mouse (shown, not saved).
  void partDragged(const QString& part, const P3& grab, const P3& rayPoint, const P3& rayDir, bool finished);
  void runPartDrag();
  struct PhysicsSession;
  std::shared_ptr<PhysicsSession> physics_;
  struct DynamicSession;
  std::shared_ptr<DynamicSession> dynamic_;
  void beginDynamic();
  void closeDynamic();
  void replayDynamic(int index);
  void partMaterial(const QString& part);
  void beginPhysics(const QString& part);
  void endPhysics();
  bool dragPlate(const QString& id, const P3& grab, const P3& point, const P3& dir, bool finished);
  void advancePhysics(const std::map<std::string, cad::Frame>& frames);
  void showDragFrames(const std::map<std::string, cad::Frame>& frames, bool remember);
  void solvePhysicsStep();
  void animatePhysics();
  void paintPhysics();
  bool physicsMoving() const;
  void displayPhysics(bool immediate = true);
  void setPhysicsDrag(cad::DragRequest& request) const;
  void physicsDemo(const QString& command);
  cad::json physicsState() const;
  std::shared_ptr<cad::Document> dragDoc_;
  quint64 dragDocVersion_ = ~0ull;
  bool dragBusy_ = false, dragActive_ = false;
  gp_Pnt dragGrab0_;      // the point grabbed, where the part was when the drag began
  cad::Frame dragPress_;  // and that part's datum then
  std::optional<cad::DragRequest> dragPending_;
  QHash<QString, cad::Frame> dragFrames_;  // where a drag left each part it moved
  QString dragNote_;
  std::vector<double> dragStepMs_;  // scripted drag timings for --shot
  void highlightParts(const QStringList& parts);  // with everything in them
  void insertComponent(const QString& path = {});  // Assembly > Insert Component
  void showIsolation(const QStringList& parts);  // the tree and its Exit isolation button
  QPushButton* exitIsolate_ = nullptr;
};
