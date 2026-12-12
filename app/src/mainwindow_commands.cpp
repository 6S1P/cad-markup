// MainWindow: the command bar, running commands, inserting features, sketch start, shortcuts
// and configurations.
#include "mainwindow.h"

#include <QColorDialog>
#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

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
#include "viewer.h"

using cad::json;

QWidget* MainWindow::buildCommandBar() {
  commands_ = new CommandBar(this);
  using C = CommandBar::Command;
  const QString F = "Features", S = "Sketch", E = "Evaluate", M = "Markup";
  commands_->addCommand(F, C{"extrude", "extrude", "Extruded\nBoss/Base", "Extrude a sketch into a solid (select the sketch first)"});
  commands_->addCommand(F, C{"revolve", "revolve", "Revolved\nBoss/Base", "Revolve a sketch around an axis"});
  commands_->addCommand(F, C{"sweep", "sweep", "Swept\nBoss/Base", "Sweep a profile sketch along a path sketch (select both, profile first)"});
  commands_->addCommand(F, C{"loft", "loft", "Lofted\nBoss/Base", "Loft through profile sketches (select them in order)"});
  commands_->addSeparator(F);
  commands_->addCommand(F, C{"extrude-cut", "extrudeCut", "Extruded\nCut", "Cut material with an extruded sketch"});
  commands_->addCommand(F, C{"revolve-cut", "revolveCut", "Revolved\nCut", "Cut material by revolving a sketch"});
  commands_->addCommand(F, C{"hole", "hole", "Hole", "Holes through or into a face"});
  commands_->addSeparator(F);
  commands_->addCommand(F, C{"fillet", "fillet", "Fillet", "Round edges (select edges first, or pick them after)"});
  commands_->addCommand(F, C{"chamfer", "chamfer", "Chamfer", "Bevel edges"});
  commands_->addCommand(F, C{"shell", "shell", "Shell", "Hollow the part, removing the faces you pick"});
  commands_->addCommand(F, C{"rib", "rib", "Rib", "A wall from an open sketch line to the body (select the sketch)"});
  commands_->addCommand(F, C{"wrap", "wrap", "Wrap", "Emboss or deboss a sketch onto a cylinder (select the sketch, pick the cylinder)"});
  commands_->addCommand(F, C{"thicken", "thicken", "Thicken", "Grow the selected faces outward (surfacing)"});
  commands_->addCommand(F, C{"base-flange", "sheetmetal", "Base\nFlange", "Sheet metal: a plate from the selected sketch"});
  commands_->addCommand(F, C{"edge-flange", "sheetmetal", "Edge\nFlange", "Sheet metal: bend a flange up along the selected edge"});
  commands_->addCommand(F, C{"flat-pattern", "sheetmetal", "Flat\nPattern", "Sheet metal: unfold the part into its flat blank (K-factor bend allowance)"});
  commands_->addCommand(F, C{"knit", "thicken", "Knit\nSurface", "Surfacing: sew the selected sketches' regions (surface patches) into a closed solid"});
  commands_->addCommand(F, C{"trim", "extrudeCut", "Trim", "Surfacing: cut the body with a plane, keeping one side"});
  commands_->addCommand(F, C{"structural-member", "structural", "Structural\nMember", "Weldments: square tube along the lines of the selected sketch"});
  commands_->addCommand(F, C{"cavity", "cavity", "Mold\nCavity", "Mold tools: core and cavity blocks around the part"});
  commands_->addMenu(F, C{"mate-menu", "mate", "Mate", "Assembly mates: pick a face on the part to move, then a face on the part to mate it to"},
                     {C{"mate", "mate", "Mate (coincident / concentric)", "Flat faces: coincident; round faces: concentric"},
                      C{"mate-distance", "mate", "Distance", "The flat faces parallel, 5 mm apart (edit the distance in the part's mates)"},
                      C{"mate-angle", "mate", "Angle", "Turn the part so the flat faces are 90 degrees apart (edit the angle in the part's mates)"},
                      C{"mate-parallel", "mate", "Parallel", "Turn the part so the flat faces face the same way"},
                      C{"mate-perpendicular", "mate", "Perpendicular", "Turn the part so the flat faces are square to each other"}});
  commands_->addCommand(F, C{"move-part", "explode", "Move with\nTriad", "Assembly: arrows on the selected part; drag one to move the part along it, Ctrl + drag to turn it"});
  commands_->addCommand(F, C{"motion", "circularPattern", "Motion\nStudy", "Assembly: a motor turns the selected part about its round face's axis; stops at the first collision"});
  commands_->addCommand(F, C{"display-states", "configurations", "Display\nStates", "Save and switch named sets of hidden / see-through parts"});
  commands_->addCommand(F, C{"explode", "explode", "Exploded\nView", "Move the parts apart to see how they go together (click again to collapse)"});
  commands_->addCommand(F, C{"draft", "draft", "Draft", "Lean faces from a neutral plane, for molding (pick the side faces)"});
  commands_->addSeparator(F);
  commands_->addCommand(F, C{"linear-pattern", "linearPattern", "Linear\nPattern", "Repeat features in a row"});
  commands_->addCommand(F, C{"circular-pattern", "circularPattern", "Circular\nPattern", "Repeat features around an axis"});
  commands_->addCommand(F, C{"mirror", "mirror", "Mirror", "Mirror features about a plane"});
  commands_->addSeparator(F);
  commands_->addMenu(F, C{"ref-geometry", "refGeometry", "Reference\nGeometry", "Planes and axes to build from"},
                     {C{"ref-plane", "plane", "Plane", "Offset from a plane (select one in the tree first), at an angle, or through 3 points"},
                      C{"ref-axis", "axis", "Axis", "Through the origin, two points, a straight edge or a cylinder's axis"},
                      C{"ref-midplane", "plane", "Mid Plane", "Halfway between two parallel faces (pick both first)"},
                      C{"ref-csys", "axis", "Coordinate System", "An origin with its own X, Y, Z (planes and axes to build from)"},
                      C{"ref-point", "point", "Point", "A point (the center of a picked face), usable as Up To Vertex"}});

  commands_->addCommand(S, C{"sketch", "sketch", "Sketch",
                             "New sketch on a plane or the selected flat face; edit the selected sketch; or close the open one"});
  commands_->addCommand(S, C{"sk-dimension", "dimension", "Smart\nDimension", "Dimension a line, circle, distance or angle"});
  commands_->addCommand(S, C{"sketch3d-draw", "sketch", "3D\nSketch", "Draw a 3D sketch by hand: click points on the model or in space; click again to finish"});
  commands_->addSeparator(S);
  commands_->addCommand(S, C{"sk-line", "line", "Line", "Chain of lines: click the start again to close a profile (L)"});
  commands_->addCommand(S, C{"sk-centerline", "centerline", "Centerline", "Reference line: guides relations and mirrors, not part of the profile"});
  commands_->addMenu(S, C{"sk-rectangles", "rectangle", "Rectangle", "Rectangles"},
                     {C{"sk-rectangle", "rectangle", "Corner Rectangle", "Two opposite corners"},
                      C{"sk-center-rectangle", "rectangle", "Center Rectangle", "Center, then a corner"}});
  commands_->addCommand(S, C{"sk-circle", "circle", "Circle", "Center and radius"});
  commands_->addMenu(S, C{"sk-arcs", "arc", "Arc", "Arcs"},
                     {C{"sk-arc", "arc", "3 Point Arc", "Start, end, then a point on the arc"},
                      C{"sk-tangent-arc", "arc", "Tangent Arc", "From the end of a line, along it"}});
  commands_->addCommand(S, C{"sk-slot", "slot", "Slot", "Two arc centers, then the width"});
  commands_->addCommand(S, C{"sk-polygon", "polygon", "Polygon", "Center, then a corner (keys 3-9: sides)"});
  commands_->addCommand(S, C{"sk-point", "point", "Point", "A reference point"});
  commands_->addSeparator(S);
  commands_->addCommand(S, C{"sk-trim", "trim", "Trim\nEntities", "Click the piece to remove"});
  commands_->addCommand(S, C{"sk-extend", "extend", "Extend\nEntities", "Extend a line to the next crossing"});
  commands_->addCommand(S, C{"sk-convert", "offset", "Convert\nEntities", "Model edges onto the sketch: click a face (its loops) or an edge"});
  commands_->addCommand(S, C{"sk-offset", "offset", "Offset\nEntities", "A copy at a distance: a sketch entity, or a model face / edge"});
  commands_->addCommand(S, C{"sk-mirror", "mirrorEntities", "Mirror\nEntities", "Mirror about a centerline"});
  commands_->addMenu(S, C{"sk-corners", "sketchFillet", "Sketch\nFillet", "Corners"},
                     {C{"sk-sketch-fillet", "sketchFillet", "Sketch Fillet", "Round a corner"},
                      C{"sk-sketch-chamfer", "sketchFillet", "Sketch Chamfer", "Cut a corner straight"}});
  commands_->addCommand(S, C{"sk-construction", "centerline", "For\nConstruction", "The selected entity becomes reference geometry, or back"});
  commands_->addSeparator(S);
  commands_->addMenu(S, C{"sk-relations", "relations", "Add\nRelation", "Constrain sketch geometry"},
                     {C{"sk-add-relation", "relations", "Add Relation", "Select entities or points (Ctrl-click for more): the relations that fit show next to them"},
                      C{"sk-parallel", "relations", "Parallel", "Reference line, then the line to move"},
                      C{"sk-perpendicular", "relations", "Perpendicular", "Reference line, then the line to move"},
                      C{"sk-collinear", "relations", "Collinear", "Reference line, then the line to move"},
                      C{"sk-tangent", "relations", "Tangent / touch", "Two lines, circles, or a line and a circle"},
                      C{"sk-equal", "relations", "Equal", "Reference, then the entity to change"},
                      C{"sk-symmetric", "relations", "Symmetric", "Source, target, then a guide line"}});
  commands_->addCommand(S, C{"exit-sketch", "exitSketch", "Exit\nSketch", "Close the sketch, keeping it (Enter)"});

  commands_->addCommand(E, C{"measure", "measure", "Measure", "Measure distances on the model (M)"});
  commands_->addCommand(E, C{"section", "section", "Section\nView", "Cut the view open"});
  commands_->addCommand(E, C{"xray", "xray", "X-ray", "See through the model"});
  commands_->addSeparator(E);
  commands_->addCommand(E, C{"appearance", "appearance", "Appearance", "Color the selected features (or the faces' features, or the part)"});
  commands_->addMenu(E, C{"texture", "appearance", "Texture", "A texture on the selected part (or the whole model)"},
                     {C{"texture-brushed", "appearance", "Brushed metal", ""}, C{"texture-wood", "appearance", "Wood", ""},
                      C{"texture-carbon", "appearance", "Carbon fiber", ""}, C{"texture-checker", "appearance", "Checker", ""},
                      C{"texture-none", "appearance", "No texture", ""}});
  commands_->addCommand(E, C{"pack-and-go", "packandgo", "Pack\nand Go", "Copy the model and every file it references (STEP, KiCad, STL, images) into one folder"});
  commands_->addCommand(E, C{"drawing", "drawing", "Make\nDrawing", "A drawing sheet: front, top, right and isometric views with dimensions; export PDF or DXF"});
  commands_->addCommand(E, C{"customize-keys", "keyboard", "Customize\nKeys", "Give any command a keyboard shortcut"});
  commands_->addCommand(E, C{"configurations", "configurations", "Configurations", "Named variants of the part: parameter values and suppressed features (a design table)"});
  commands_->addCommand(E, C{"equations", "equations", "Equations", "Parameters and equations: names, expressions (w/2 + 3), values, where each is used"});
  commands_->addCommand(E, C{"mass-properties", "mass", "Mass\nProperties", "Material, mass, center of gravity and moments of inertia"});
  commands_->addCommand(E, C{"draft-analysis", "draft", "Draft\nAnalysis", "Color faces by draft along the pull direction (a selected flat face, else Top)"});
  commands_->addCommand(E, C{"thickness-analysis", "shell", "Thickness\nAnalysis", "Color faces by wall thickness: red under 1 mm, yellow under 2 mm (click again to turn off)"});
  commands_->addCommand(E, C{"undercut-analysis", "draft", "Undercut\nAnalysis", "Color the faces a mold could not pull out along the selected flat face's normal (else Top) red"});
  commands_->addCommand(E, C{"interference", "interference", "Interference\nDetection", "Parts that overlap, and the clearance between the others"});
  commands_->addCommand(E, C{"whats-wrong", "error", "What's\nWrong", "Every rebuild error and warning, and how to fix it"});
  commands_->addCommand(E, C{"check", "lint", "Check\nModel", "Modeling-practice hints: unnamed features, fillets mid-tree, sizes that should match"});
  commands_->addCommand(E, C{"flex", "flex", "Flex\nTest", "Push every parameter ±20 % and report what breaks or collides"});

  commands_->addCommand(M, C{"pin", "pin", "Pin", "Pin a note on the model (P)"});
  commands_->addCommand(M, C{"pen", "pen", "Draw", "Draw on the model (D)"});
  commands_->addCommand(M, C{"arrow", "arrow", "Arrow", "Point at something (A)"});
  commands_->addCommand(M, C{"erase", "erase", "Erase", "Erase a mark (E)"});
  commands_->addCommand(M, C{"clear-marks", "trash", "Clear\nMarks", "Remove all marks"});
  commands_->setCurrentTab(F);
  connect(commands_, &CommandBar::triggered, this, &MainWindow::runCommand);
  return commands_;
}

void MainWindow::runCommand(const QString& id) {
  static const QSet<QString> featureCommands = {"extrude", "extrude-cut", "revolve", "revolve-cut", "hole", "fillet",
                                                 "sweep", "loft", "draft", "rib", "wrap", "thicken", "cavity", "base-flange", "edge-flange", "flat-pattern", "knit", "trim", "structural-member", "chamfer", "shell", "linear-pattern", "circular-pattern", "mirror",
                                                 "ref-plane", "ref-axis", "ref-midplane", "ref-csys", "ref-point"};
  if (featureCommands.contains(id)) {
    lastCommand_ = id;
    insertFeature(id);
    return;
  }
  if (id.startsWith("sk-")) {
    const QString tool = id.mid(3);
    if (editId_.isEmpty() || editMode_ != "sketch") {
      if (tool == "construction") { noteStatus("Open a sketch first: click Sketch, or select one and click Sketch"); return; }
      // As in SolidWorks: a sketch tool with no sketch open starts one (on the selected face or
      // sketch, else the plane you pick) with that tool ready.
      runCommand("sketch");
      if (editId_.isEmpty() || editMode_ != "sketch") { pendingSketchTool_ = tool; return; }
    }
    if (tool == "construction") { sketchEditor_->toggleConstruction(); return; }
    lastCommand_ = id;
    sketchEditor_->setTool(tool);
    return;
  }
  if (id == "sketch" || id == "exit-sketch") {
    pendingSketchTool_.clear();
    if (!editId_.isEmpty() && editMode_ == "sketch") { acceptEdit(); return; }
    if (id == "exit-sketch") return;
    for (const QString& sel : tree_->selectedIds())
      for (const auto& f : model_->doc().value("features", json::array())) {
        if (QString::fromStdString(f.value("id", "")) != sel) continue;
        if (f.value("type", "") == "sketch") { openSketchEditor(sel); return; }
        if (f.value("type", "") == "plane") { newSketch(sel.toStdString()); return; }
        if (f.contains("sketch") && f["sketch"].is_string()) { openSketchEditor(QString::fromStdString(f["sketch"].get<std::string>())); return; }
      }
    // As in SolidWorks: a flat face selected first is the sketch plane; else pick a plane.
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face" && p.index >= 0) { sketchOnFace(p.index); return; }
    showPlaneMenu();
    return;
  }
  if (id == "measure" || id == "pin" || id == "pen" || id == "arrow" || id == "erase") { setTool(id); return; }
  if (id == "clear-marks") { markup_->clear(); return; }
  if (id == "section") { sectionAct_->trigger(); return; }
  if (id == "xray") { xrayAct_->trigger(); return; }
  if (id == "check") { showLint(); return; }
  if (id == "whats-wrong") { showWhatsWrong(); return; }
  if (id == "mate") { addMate({}); return; }
  if (id.startsWith("mate-")) { addMate(id.mid(5)); return; }
  if (id == "move-part") { toggleTriad(selectedPart()); return; }
  if (id == "motion") { runMotion(selectedPart(), true); return; }
  if (id == "display-states") { displayStatesMenu(); return; }
  if (id == "thickness-analysis") {  // asks for the limit (the hook passes it instead)
    if (!(viewer_->faceColorCount() && lastAnalysis_.value("kind", "") == "thickness")) {
      bool ok = false;
      const double t = QInputDialog::getDouble(this, "Thickness Analysis", "Flag walls thinner than (mm); twice that shows yellow:", thicknessMin_, 0.01, 1000, 2, &ok);
      if (!ok) return;
      thicknessMin_ = t;
    }
    thicknessAnalysis(thicknessMin_);
    return;
  }
  if (id == "undercut-analysis") {  // pull along the selected flat face's normal, else ask
    bool face = false;
    for (const Pick& p : viewer_->picks()) face = face || (p.kind == "face" && p.index >= 0);
    if (!face && !(viewer_->faceColorCount() && lastAnalysis_.value("kind", "") == "undercut")) {
      bool ok = false;
      const QStringList dirs = {"+Z (up)", "-Z (down)", "+X", "-X", "+Y", "-Y"};
      const QString d = QInputDialog::getItem(this, "Undercut Analysis", "Pull the part out of the mold along (or select a flat face first):", dirs, 0, false, &ok);
      if (!ok) return;
      const int i = int(dirs.indexOf(d)), ax = i / 2 == 0 ? 2 : i / 2 == 1 ? 0 : 1;
      cad::Vec3 pull{0, 0, 0};
      (ax == 0 ? pull.x : ax == 1 ? pull.y : pull.z) = i % 2 ? -1 : 1;
      undercutAnalysis(pull);
      return;
    }
    undercutAnalysis();
    return;
  }
  if (id.startsWith("texture-")) { setTexture(selectedPart(), id.mid(8) == "none" ? QString() : id.mid(8)); return; }
  if (id == "sketch3d-draw") { toggleDraw3d(); return; }
  if (id == "interference") { checkInterference(true); return; }
  if (id == "mass-properties") { massProperties(true); return; }
  if (id == "configurations") { showConfigurations(); return; }
  if (id == "drawing") {
    if (!model_->last() || !model_->last()->body) { noteStatus("Drawing: build a solid first"); return; }
    const QString title = model_->path().isEmpty() ? "Part" : QFileInfo(model_->path()).completeBaseName().remove(".cad");
    (new DrawingDialog(model_, title, this))->show();
    return;
  }
  if (id == "customize-keys") { showCustomizeShortcuts(); return; }
  if (id == "pack-and-go") {
    const QStringList refs = fileReferences();
    const QString dir = QFileDialog::getExistingDirectory(this, QString("Pack and Go: copy the model and %1 referenced file(s) to").arg(refs.size()));
    if (dir.isEmpty()) return;
    const QString err = packAndGo(dir);
    if (err.isEmpty()) noteStatus(QString("Packed the model and %1 file(s) into %2").arg(refs.size()).arg(QDir::toNativeSeparators(dir)));
    else QMessageBox::warning(this, "Pack and Go", err);
    return;
  }
  if (id == "appearance") {
    const QColor c = QColorDialog::getColor(QColor(180, 182, 190), this, "Appearance");
    if (c.isValid()) setAppearance(c);
    return;
  }
  if (id == "equations") {  // the Parameters tab is the equations manager: names, expressions, values
    detailsAct_->setChecked(true);
    details_->setVisible(true);
    details_->setCurrentWidget(params_);
    return;
  }
  if (id == "draft-analysis") { toggleDraftAnalysis(); return; }
  if (id == "explode") { toggleExplode(); return; }
  if (id == "flex") { runFlexTest(); return; }
}

// A new feature, filled from the selection, opened for editing (OK keeps it, Cancel removes it).
void MainWindow::insertFeature(const QString& command) {
  struct Kind { const char* type; const char* op; const char* name; };
  static const QMap<QString, Kind> kinds = {
    {"extrude", {"extrude", "", "Boss-Extrude"}}, {"extrude-cut", {"extrude", "cut", "Cut-Extrude"}},
    {"revolve", {"revolve", "", "Revolve"}}, {"revolve-cut", {"revolve", "cut", "Cut-Revolve"}},
    {"thicken", {"thicken", "", "Thicken"}}, {"cavity", {"cavity", "", "Cavity"}}, {"base-flange", {"base_flange", "", "Base-Flange"}},
    {"edge-flange", {"edge_flange", "", "Edge-Flange"}}, {"structural-member", {"structural_member", "", "Structural Member"}},
    {"flat-pattern", {"flat_pattern", "", "Flat-Pattern"}}, {"knit", {"knit", "", "Surface-Knit"}}, {"trim", {"trim", "", "Surface-Trim"}},
    {"draft", {"draft", "", "Draft"}}, {"rib", {"rib", "", "Rib"}}, {"wrap", {"wrap", "", "Wrap"}}, {"sweep", {"sweep", "", "Sweep"}}, {"loft", {"loft", "", "Loft"}},
    {"hole", {"hole", "", "Hole"}}, {"fillet", {"fillet", "", "Fillet"}}, {"chamfer", {"chamfer", "", "Chamfer"}},
    {"shell", {"shell", "", "Shell"}}, {"linear-pattern", {"linear_pattern", "", "LPattern"}},
    {"circular-pattern", {"circular_pattern", "", "CirPattern"}}, {"mirror", {"mirror", "", "Mirror"}},
    {"ref-plane", {"plane", "", "Plane"}}, {"ref-axis", {"axis", "", "Axis"}}, {"ref-midplane", {"plane", "mid", "Plane"}},
    {"ref-csys", {"coordinate_system", "", "Coordinate System"}}, {"ref-point", {"point", "", "Point"}}};
  const Kind kind = kinds.value(command);
  if (!kind.type) return;
  if (propertyStack_->currentWidget() == prompt_) closePrompt();  // another command replaces the prompt
  // In a sketch, Extrude / Revolve use that sketch (and close it), as in SolidWorks.
  QString sketchId = !editId_.isEmpty() && editMode_ == "sketch" ? editId_ : QString();
  if (!editId_.isEmpty()) acceptEdit();
  const json& doc = model_->doc();
  const json features = doc.value("features", json::array());
  auto featureOf = [&](const QString& id) -> json {
    for (const auto& f : features)
      if (QString::fromStdString(f.value("id", "")) == id) return f;
    return json();
  };
  // Edges (fillet, chamfer) or faces (shell) selected on the model before the command.
  const QString pickKind = command == "fillet" || command == "chamfer" ? "edge" : command == "shell" || command == "draft" ? "face" : QString();
  QVector<int> picks;
  if (!pickKind.isEmpty())
    for (const Pick& p : viewer_->picks())
      if (p.kind == pickKind && p.index >= 0) picks << p.index;
  const QStringList selected = forcedSelection_.isEmpty() ? tree_->selectedIds() : forcedSelection_;
  if (!forcedSelection_.isEmpty()) tree_->selectIds(forcedSelection_);
  QStringList solidSources;  // features a pattern or mirror repeats
  QStringList selectedSketches;  // sweep (profile, path) and loft (profiles in order)
  if (!sketchId.isEmpty()) selectedSketches << sketchId;
  for (const QString& id : selected) {
    const json f = featureOf(id);
    if (f.is_null()) continue;
    if (f.value("type", "") == "sketch" && !selectedSketches.contains(id)) selectedSketches << id;
    if (sketchId.isEmpty() && f.value("type", "") == "sketch") sketchId = id;
    if (f.value("type", "") != "sketch") solidSources << id;
  }
  const std::string type = kind.type;
  json f = {{"type", type}};
  std::string part;
  if (type == "extrude" || type == "revolve") {
    if (sketchId.isEmpty()) {
      const bool cut = std::string(kind.op) == "cut";
      promptSelection(command, QString(kind.name).replace('-', ' '),
                      QString("Pick the sketch to %1. You can also select it in the tree or on the model before clicking the command.")
                          .arg(type == "extrude" ? (cut ? "cut with" : "extrude") : (cut ? "revolve as a cut" : "revolve")),
                      {{"Sketch", sketchChoices()}});
      return;
    }
    f["sketch"] = sketchId.toStdString();
    part = featureOf(sketchId).value("part", std::string());
    if (type == "extrude") f["depth"] = std::string(kind.op) == "cut" ? 5 : 10;
    else {
      f["axis"] = "y";
      // A centerline in the sketch is the axis, as in SolidWorks.
      for (const json& e : featureOf(sketchId).value("entities", json::array()))
        if (e.value("type", "") == "line" && e["a"].is_array() && e["b"].is_array() && e["a"][0].is_number() && e["a"][1].is_number() &&
            e["b"][0].is_number() && e["b"][1].is_number()) {
          const double ax = e["a"][0].get<double>(), ay = e["a"][1].get<double>();
          f["axis"] = {{"point", {ax, ay}}, {"dir", {e["b"][0].get<double>() - ax, e["b"][1].get<double>() - ay}}};
          break;
        }
      f["angle"] = 360;
    }
    if (std::string(kind.op) == "cut") f["op"] = "cut";
  } else if (type == "sweep" || type == "loft") {
    if (selectedSketches.size() < 2) {
      if (type == "sweep") {
        const auto sketches = sketchChoices();
        promptSelection(command, "Sweep",
                        "Pick the profile (the closed shape that is swept) and the path (the open line or curve it follows). "
                        "They must be two different sketches.",
                        {{"Profile (closed shape)", sketches, false, 0}, {"Path (line or curve)", sketches}}, 2);
      } else {
        promptSelection(command, "Loft",
                        "Check two or more profile sketches. The loft goes through them in the order you check them.",
                        {{"Profiles", sketchChoices(), true}}, 2);
      }
      return;
    }
    part = featureOf(selectedSketches[0]).value("part", std::string());
    if (type == "sweep") {
      f["sketch"] = selectedSketches[0].toStdString();
      f["path"] = selectedSketches[1].toStdString();
    } else {
      json ids = json::array();
      for (const QString& id : selectedSketches) ids.push_back(id.toStdString());
      f["sketches"] = ids;
    }
  } else if (type == "fillet") {
    f["r"] = 1;
  } else if (type == "chamfer") {
    f["d"] = 1;
  } else if (type == "plane" && std::string(kind.op) == "mid") {
    QList<int> faces;
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face" && p.index >= 0) faces << p.index;
    if (faces.size() != 2) {
      promptInfo("Mid Plane", "Ctrl-click two parallel faces on the model, then click Mid Plane again. The plane goes halfway between them.");
      return;
    }
    f["midplane"] = json::array({{{"ids", {faces[0]}}}, {{"ids", {faces[1]}}}});
  } else if (type == "plane") {
    // Offset from the plane selected in the tree (a reference plane or a sketch's plane).
    json base = "XY";
    for (const QString& id : selected) {
      const json g = featureOf(id);
      if (g.value("type", "") == "plane") { base = id.toStdString(); break; }
      if (g.value("type", "") == "sketch" && g.contains("plane")) { base = g["plane"]; break; }
    }
    f["plane"] = base;
    f["offset"] = 10;
  } else if (type == "axis") {
    f["axis"] = "z";
  } else if (type == "coordinate_system") {
    f["origin"] = json::array({0, 0, 0});
    f["x"] = json::array({1, 0, 0});
    f["z"] = json::array({0, 0, 1});
  } else if (type == "point") {
    int face = -1;
    for (const Pick& p : viewer_->picks())
      if (p.kind == "face" && p.index >= 0) { face = p.index; break; }
    if (face >= 0) f["face"] = {{"ids", {face}}};
    else f["at"] = json::array({0, 0, 0});
  } else if (type == "thicken") {
    f["faces"] = json::array();
    f["thickness"] = 2;
  } else if (type == "flat_pattern") {
    f["k_factor"] = 0.44;
    bool sheet = false;  // only a sheet metal part unfolds: say so instead of adding a broken feature
    for (const auto& g : model_->doc().value("features", json::array()))
      sheet = sheet || (g.value("type", "") == "base_flange" && (f.value("part", "").empty() || g.value("part", "") == f.value("part", "")));
    if (!sheet) {
      promptInfo("Flat Pattern", "Flat Pattern unfolds sheet metal. Make the part with Base Flange (and Edge Flange) first, then click Flat Pattern.");
      return;
    }
  } else if (type == "trim") {
    f["plane"] = "XY";
    f["offset"] = 0;
  } else if (type == "knit") {
    json ids = json::array();
    for (const QString& id : selected)
      if (featureOf(id).value("type", "") == "sketch") ids.push_back(id.toStdString());
    if (ids.size() < 2) {
      promptSelection(command, "Knit Surface",
                      "Check the sketches to knit. Each sketch's closed regions become surface patches; together they must close a solid.",
                      {{"Sketches", sketchChoices(), true}}, 2);
      return;
    }
    f["sketches"] = ids;
    f["tolerance"] = 0.01;
  } else if (type == "cavity") {
    f["margin"] = 10;
    f["shrink"] = 0.5;
  } else if (type == "edge_flange") {
    f["edges"] = json::array();
    f["length"] = 10;
    f["thickness"] = 1;
    f["radius"] = 1;
    for (const auto& g : model_->doc().value("features", json::array()))  // the sheet's own thickness
      if (g.value("type", "") == "base_flange" && g.contains("thickness")) f["thickness"] = g["thickness"];
  } else if (type == "base_flange" || type == "structural_member" || type == "rib" || type == "wrap") {
    if (sketchId.isEmpty()) {
      const QString need = type == "base_flange" ? "Pick the sketch with the sheet's outline (a closed shape)."
                         : type == "structural_member" ? "Pick the layout sketch: its lines become square tubes."
                         : type == "rib" ? "Pick the rib sketch: an open line from wall to wall, on a plane through the part."
                                         : "Pick the sketch to wrap onto a cylinder. After that, choose the cylinder face.";
      promptSelection(command, kind.name, need, {{"Sketch", sketchChoices()}});
      return;
    }
    f["sketch"] = sketchId.toStdString();
    part = featureOf(sketchId).value("part", std::string());
    if (type == "rib") f["thickness"] = 2;
    else if (type == "base_flange") { f["thickness"] = 1; f["bend_radius"] = 1; }
    else if (type == "structural_member") { f["size"] = 20; f["wall"] = 2; }
    else {
      f["depth"] = 1;
      f["kind"] = "emboss";
      f["face"] = {{"type", "cylinder"}};
    }
  } else if (type == "draft") {
    f["faces"] = json::array();
    f["neutral"] = {{"normal", "-z"}};
    f["angle"] = 1;
  } else if (type == "shell") {
    f["thickness"] = 1;
  } else if (type == "hole") {
    f["plane"] = "XY";
    f["points"] = json::array({json::array({0, 0})});
    f["d"] = 3;
    f["through"] = true;
  } else {
    if (solidSources.isEmpty()) {
      const bool mirror = type == "mirror";
      promptSelection(command, mirror ? "Mirror" : type == "linear_pattern" ? "Linear Pattern" : "Circular Pattern",
                      QString("Check the features to %1. Holes, cuts and bosses all work; fillets and chamfers are added after the pattern.")
                          .arg(mirror ? "mirror" : "repeat"),
                      {{mirror ? "Features to mirror" : "Features to repeat", solidChoices(), true}});
      return;
    }
    json ids = json::array();
    for (const QString& id : solidSources) ids.push_back(id.toStdString());
    f["features"] = ids;
    if (type == "linear_pattern") {
      f["direction"] = "x";
      f["count"] = 3;
      f["spacing"] = 10;
    } else if (type == "circular_pattern") {
      f["axis"] = "z";
      f["count"] = 4;
    } else {
      f["plane"] = "YZ";
    }
  }
  {
    QStringList hints;
    if (!sketchId.isEmpty()) hints << sketchId;
    for (const Pick& p : viewer_->picks())
      if ((p.kind == "face" || p.kind == "edge") && !p.feature.isEmpty()) hints << p.feature;
    hints << solidSources;
    if (part.empty()) part = targetPart(hints);
  }
  if (!part.empty()) f["part"] = part;
  // SolidWorks-style names (Boss-Extrude1, Fillet2, ...) and a fresh id.
  int number = 1;
  QSet<QString> ids, names;
  for (const auto& g : features) {
    ids << QString::fromStdString(g.value("id", ""));
    names << QString::fromStdString(g.value("name", ""));
  }
  while (names.contains(QString("%1%2").arg(kind.name).arg(number))) ++number;
  const QString name = QString("%1%2").arg(kind.name).arg(number);
  QString id = QString::fromStdString(type) + QString::number(number);
  for (int k = number; ids.contains(id); ++k) id = QString::fromStdString(type) + QString::number(k + 1);
  f["id"] = id.toStdString();
  f["name"] = name.toStdString();
  json op = {{"op", "insert"}, {"feature", f}};
  if (doc.contains("rollback") && doc["rollback"].is_string()) op["after"] = doc["rollback"];
  editId_ = id;
  beginEditSession();
  const QString error = edit({op}, "Insert " + name, editGroup_);
  if (!error.isEmpty()) {
    editId_.clear();
    editGroup_.clear();
    noteStatus(error);
    return;
  }
  queuedPicks_ = picks.mid(1);
  showEditTarget(f, false, picks.value(0, -1));
}

void MainWindow::showPlaneMenu() {
  auto* menu = new QMenu(this);
  menu->setAttribute(Qt::WA_DeleteOnClose);
  menu->addSection("Sketch on");
  for (const auto& [label, plane] : {std::pair<const char*, const char*>{"Front Plane", "XZ"}, {"Top Plane", "XY"}, {"Right Plane", "YZ"}}) {
    const std::string p = plane;
    menu->addAction(theme::icon("plane"), label, this, [this, p]() { newSketch(p); });
  }
  for (const auto& f : model_->doc().value("features", json::array()))
    if (f.value("type", "") == "plane" && !f.value("suppressed", false)) {
      const std::string id = f.value("id", "");
      menu->addAction(theme::icon("plane"), QString::fromStdString(f.value("name", id)), this, [this, id]() { newSketch(id); });
    }
  menu->addSeparator();
  menu->addAction("Or select a flat face, then click Sketch")->setEnabled(false);
  menu->popup(QCursor::pos());
}

// The picked face's plane, as a rule that survives rebuilds: the face made by that feature,
// flat, nearest its center.
void MainWindow::sketchOnFace(int face) {
  if (model_->busy()) { noteStatus("Wait for the rebuild, then click Sketch again"); return; }
  model_->onKernel<json>([face](cad::Kernel& k, BuildPtr b) -> json {
    if (!b || !b->body) return {{"error", "There is no solid to sketch on"}};
    const auto& faces = k.faces(b->body);
    if (face < 0 || face >= int(faces.size())) return {{"error", "That face is gone"}};
    const cad::FaceInfo& info = faces[size_t(face)];
    if (info.kind != cad::SurfaceKind::Plane) return {{"error", "Sketch on a flat face (or pick a plane)"}};
    json sel = {{"type", "plane"}, {"near", json::array({json::array({info.centroid.x, info.centroid.y, info.centroid.z})})}};
    if (face < int(b->faceOwner.size()) && !b->faceOwner[size_t(face)].empty()) sel["feature"] = b->faceOwner[size_t(face)];
    return {{"plane", {{"face", sel}}}};
  }).then(this, [this](const json& result) {
    if (result.contains("error")) { noteStatus(QString::fromStdString(result["error"].get<std::string>())); return; }
    newSketch(result["plane"]);
  });
}

void MainWindow::newSketch(const json& plane) {
  if (!editId_.isEmpty()) acceptEdit();
  const json& doc = model_->doc();
  const json features = doc.value("features", json::array());
  int number = 1;
  QSet<QString> ids, names;
  for (const auto& g : features) {
    ids << QString::fromStdString(g.value("id", ""));
    names << QString::fromStdString(g.value("name", ""));
  }
  while (names.contains(QString("Sketch%1").arg(number)) || ids.contains(QString("sketch%1").arg(number))) ++number;
  const QString id = QString("sketch%1").arg(number), name = QString("Sketch%1").arg(number);
  json f = {{"id", id.toStdString()}, {"type", "sketch"}, {"name", name.toStdString()}, {"plane", plane}, {"entities", json::array()}};
  {
    QStringList hints;  // a sketch on a face is in that face's part
    if (plane.is_object() && plane.contains("feature") && plane["feature"].is_string()) hints << QString::fromStdString(plane["feature"].get<std::string>());
    const std::string part = targetPart(hints);
    if (!part.empty()) f["part"] = part;
  }
  json op = {{"op", "insert"}, {"feature", f}};
  if (doc.contains("rollback") && doc["rollback"].is_string()) op["after"] = doc["rollback"];
  editId_ = id;
  beginEditSession();
  const QString error = edit({op}, "Insert " + name, editGroup_);
  if (!error.isEmpty()) {
    editId_.clear();
    editGroup_.clear();
    noteStatus(error);
    return;
  }
  showEditTarget(f, true);
  sketchEditor_->setTool(pendingSketchTool_.isEmpty() ? QString("line") : pendingSketchTool_);
  pendingSketchTool_.clear();
}

// S: the commands for what you are doing, at the cursor.
void MainWindow::showShortcutBox() {
  const QString tab = !editId_.isEmpty() && editMode_ == "sketch" ? "Sketch" : commands_->currentTab() == "Markup" ? "Markup" : "Features";
  auto* box = new QFrame(this, Qt::Popup);
  box->setAttribute(Qt::WA_DeleteOnClose);
  box->setObjectName("shortcutBox");
  box->setStyleSheet(theme::css("#shortcutBox { background: {panel}; border: 1px solid {line}; border-radius: 6px; }"
                                "#shortcutBox QToolButton { border: none; border-radius: 4px; padding: 4px; }"
                                "#shortcutBox QToolButton:hover { background: {text10}; }"));
  auto* grid = new QGridLayout(box);
  grid->setContentsMargins(4, 4, 4, 4);
  grid->setSpacing(2);
  int i = 0;
  for (const CommandBar::Command& c : commands_->commands(tab)) {
    auto* b = new QToolButton(box);
    b->setIcon(theme::icon(c.icon));
    b->setIconSize(QSize(22, 22));
    b->setToolTip(QString(c.text).replace('\n', ' '));
    const QString id = c.id;
    connect(b, &QToolButton::clicked, this, [this, box, id]() { box->close(); runCommand(id); });
    grid->addWidget(b, i / 6, i % 6);
    ++i;
  }
  box->adjustSize();
  box->move(QCursor::pos() - QPoint(box->width() / 2, box->height() / 2));
  box->show();
}

// Space: the standard views.
void MainWindow::showViewMenu() {
  QMenu m(this);
  for (auto [label, name, key] : std::initializer_list<std::tuple<const char*, const char*, const char*>>{
           {"Front", "front", "Ctrl+1"}, {"Back", "back", "Ctrl+2"}, {"Left", "left", "Ctrl+3"}, {"Right", "right", "Ctrl+4"},
           {"Top", "top", "Ctrl+5"}, {"Bottom", "bottom", "Ctrl+6"}, {"Isometric", "iso", "Ctrl+7"}, {"Normal To", "normal", "Ctrl+8"}}) {
    const QString n = name;
    QAction* a = m.addAction(QString("%1\t%2").arg(label, key), this, [this, n]() { viewer_->setView(n); });
    a->setIcon(theme::icon("view"));
  }
  m.addSeparator();
  m.addAction("Zoom to fit\tF", this, [this]() { viewer_->fit(); });
  m.exec(QCursor::pos());
}

void MainWindow::escapeStep() {
  if (model_->busy() && stopRebuild_->isVisible()) { stopRebuild_->click(); return; }
  if (viewer_->draftAnalysis()) { toggleDraftAnalysis(); return; }
  if (exploded_) { toggleExplode(); return; }
  if (!activePart_.isEmpty()) { partAction(activePart_, "editpart"); return; }
  if (isolated_) { partAction("", "showall"); noteStatus("Showing all parts"); return; }
}

void MainWindow::placeCorner() {
  if (sectionPanel_ && sectionPanel_->isVisible()) {
    sectionPanel_->adjustSize();
    const QRect v = viewer_->geometry();
    sectionPanel_->move(v.left() + 12, v.top() + 12);
    sectionPanel_->raise();
  }
  if (!corner_ || !corner_->isVisible()) return;
  corner_->adjustSize();
  const QRect r = viewer_->geometry();
  corner_->move(r.right() - corner_->width() - 12, r.top() + 12);
  corner_->raise();
}

void MainWindow::applyCustomShortcuts() {
  QSettings s;
  s.beginGroup("shortcuts");
  const QStringList ids = s.childKeys();
  QSet<QString> seen;
  for (const QString& id : ids) {
    const QKeySequence key(s.value(id).toString());
    if (key.isEmpty()) continue;
    seen.insert(id);
    QAction* a = customKeys_.value(id);
    if (!a) {
      a = new QAction(this);
      a->setShortcutContext(Qt::WindowShortcut);
      connect(a, &QAction::triggered, this, [this, id]() { runCommand(id); });
      addAction(a);
      customKeys_[id] = a;
    }
    a->setShortcut(key);
  }
  s.endGroup();
  for (auto it = customKeys_.begin(); it != customKeys_.end();) {
    if (!seen.contains(it.key())) { removeAction(it.value()); it.value()->deleteLater(); it = customKeys_.erase(it); }
    else ++it;
  }
}

void MainWindow::setCustomShortcut(const QString& commandId, const QKeySequence& key) {
  QSettings s;
  s.beginGroup("shortcuts");
  if (!key.isEmpty())  // one command per key: the key leaves any other command
    for (const QString& other : s.childKeys())
      if (other != commandId && QKeySequence(s.value(other).toString()) == key) s.remove(other);
  if (key.isEmpty()) s.remove(commandId);
  else s.setValue(commandId, key.toString());
  s.endGroup();
  applyCustomShortcuts();
}

void MainWindow::showCustomizeShortcuts() {
  auto* d = new QDialog(this);
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle("Customize keyboard shortcuts");
  d->resize(560, 520);
  auto* lay = new QVBoxLayout(d);
  auto* search = new QLineEdit(d);
  search->setPlaceholderText("Search commands");
  search->setClearButtonEnabled(true);
  lay->addWidget(search);
  auto* table = new QTableWidget(d);
  table->setColumnCount(3);
  table->setHorizontalHeaderLabels({"Tab", "Command", "Shortcut"});
  table->verticalHeader()->hide();
  table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  QSettings s;
  for (const QString& tab : {QString("Features"), QString("Sketch"), QString("Evaluate"), QString("Markup")})
    for (const auto& c : commands_->commands(tab)) {
      const int r = table->rowCount();
      table->insertRow(r);
      table->setItem(r, 0, new QTableWidgetItem(tab));
      auto* name = new QTableWidgetItem(theme::icon(c.icon), QString(c.text).replace('\n', ' '));
      name->setToolTip(c.tip);
      name->setData(Qt::UserRole, c.id);
      table->setItem(r, 1, name);
      auto* edit = new QKeySequenceEdit(QKeySequence(s.value("shortcuts/" + c.id).toString()), table);
      edit->setMaximumSequenceLength(1);
      edit->setClearButtonEnabled(true);
      const QString id = c.id;
      connect(edit, &QKeySequenceEdit::editingFinished, this, [this, edit, id]() { setCustomShortcut(id, edit->keySequence()); });
      table->setCellWidget(r, 2, edit);
    }
  table->resizeColumnToContents(0);
  connect(search, &QLineEdit::textChanged, table, [table](const QString& t) {
    for (int r = 0; r < table->rowCount(); ++r) table->setRowHidden(r, !table->item(r, 1)->text().contains(t, Qt::CaseInsensitive));
  });
  lay->addWidget(table, 1);
  lay->addWidget(new QLabel("Click a Shortcut cell and press the keys. A key already used by another command moves to this one.", d));
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, d);
  connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
  lay->addWidget(buttons);
  d->show();
}

void MainWindow::showConfigurations() {
  auto* d = new QDialog(this);
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle("Configurations (design table)");
  d->resize(640, 360);
  auto* lay = new QVBoxLayout(d);
  auto* top = new QHBoxLayout;
  top->addWidget(new QLabel("Active:", d));
  auto* active = new QComboBox(d);
  top->addWidget(active, 1);
  lay->addLayout(top);
  lay->addWidget(new QLabel("Each row is a configuration. An empty cell keeps the default value; Suppressed lists feature ids (comma separated).", d));
  auto* table = new QTableWidget(d);
  lay->addWidget(table, 1);
  auto* buttons = new QHBoxLayout;
  auto* add = new QPushButton("Add configuration", d);
  auto* del = new QPushButton("Delete", d);
  buttons->addWidget(add);
  buttons->addWidget(del);
  buttons->addStretch();
  auto* close = new QPushButton("Close", d);
  buttons->addWidget(close);
  lay->addLayout(buttons);
  connect(close, &QPushButton::clicked, d, &QDialog::close);
  auto refreshing = std::make_shared<bool>(false);
  auto fill = [this, table, active, refreshing]() {
    *refreshing = true;
    const json& doc = model_->doc();
    const json cfgs = doc.value("configurations", json::object());
    QStringList params;
    const json defaults = doc.value("parameters", json::object());
    for (auto it = defaults.begin(); it != defaults.end(); ++it) params << QString::fromStdString(it.key());
    QStringList cols = params;
    cols << "Suppressed";
    table->clear();
    table->setColumnCount(cols.size());
    table->setHorizontalHeaderLabels(cols);
    table->setRowCount(int(cfgs.size()));
    QStringList names;
    int row = 0;
    for (auto it = cfgs.begin(); it != cfgs.end(); ++it, ++row) {
      names << QString::fromStdString(it.key());
      table->setVerticalHeaderItem(row, new QTableWidgetItem(QString::fromStdString(it.key())));
      const json ps = it.value().value("parameters", json::object());
      for (int c = 0; c < params.size(); ++c) {
        const std::string k = params[c].toStdString();
        table->setItem(row, c, new QTableWidgetItem(ps.contains(k) ? showValue(ps[k]) : QString()));
      }
      QStringList sup;
      for (const auto& s : it.value().value("suppressed", json::array())) if (s.is_string()) sup << QString::fromStdString(s.get<std::string>());
      table->setItem(row, int(params.size()), new QTableWidgetItem(sup.join(", ")));
    }
    table->resizeColumnsToContents();
    active->clear();
    active->addItem("Default");
    active->addItems(names);
    const QString cur = QString::fromStdString(doc.value("configuration", ""));
    active->setCurrentIndex(std::max(0, active->findText(cur)));
    *refreshing = false;
  };
  fill();
  connect(model_, &AppModel::docChanged, d, [fill](const QString&) { fill(); });
  connect(active, &QComboBox::activated, d, [this, active](int i) {
    edit({{{"op", "meta"}, {"key", "configuration"}, {"value", i <= 0 ? json() : json(active->itemText(i).toStdString())}}},
         i <= 0 ? QString("Default configuration") : "Configuration " + active->itemText(i));
  });
  connect(table, &QTableWidget::cellChanged, d, [this, table, refreshing](int row, int col) {
    if (*refreshing || !table->verticalHeaderItem(row)) return;
    json cfgs = model_->doc().value("configurations", json::object());
    const std::string name = table->verticalHeaderItem(row)->text().toStdString();
    json& c = cfgs[name];
    if (!c.is_object()) c = json::object();
    const QString text = table->item(row, col) ? table->item(row, col)->text().trimmed() : QString();
    if (col == table->columnCount() - 1) {
      json list = json::array();
      for (const QString& s : text.split(',', Qt::SkipEmptyParts)) list.push_back(s.trimmed().toStdString());
      if (list.empty()) c.erase("suppressed");
      else c["suppressed"] = list;
    } else {
      const std::string p = table->horizontalHeaderItem(col)->text().toStdString();
      if (!c.contains("parameters") || !c["parameters"].is_object()) c["parameters"] = json::object();
      if (text.isEmpty()) c["parameters"].erase(p);
      else c["parameters"][p] = parseTyped(text);
      if (c["parameters"].empty()) c.erase("parameters");
    }
    edit({{{"op", "meta"}, {"key", "configurations"}, {"value", cfgs}}}, "Edit configuration " + QString::fromStdString(name));
  });
  connect(add, &QPushButton::clicked, d, [this, d]() {
    bool ok = false;
    const QString name = QInputDialog::getText(d, "New configuration", "Name:", QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    json cfgs = model_->doc().value("configurations", json::object());
    if (cfgs.contains(name.toStdString())) return;
    cfgs[name.toStdString()] = json::object();
    edit({{{"op", "meta"}, {"key", "configurations"}, {"value", cfgs}}}, "Add configuration " + name);
  });
  connect(del, &QPushButton::clicked, d, [this, table]() {
    const int row = table->currentRow();
    if (row < 0 || !table->verticalHeaderItem(row)) return;
    const std::string name = table->verticalHeaderItem(row)->text().toStdString();
    json cfgs = model_->doc().value("configurations", json::object());
    cfgs.erase(name);
    std::vector<json> ops{{{"op", "meta"}, {"key", "configurations"}, {"value", cfgs.empty() ? json() : cfgs}}};
    if (model_->doc().value("configuration", "") == name) ops.insert(ops.begin(), json{{"op", "meta"}, {"key", "configuration"}, {"value", nullptr}});
    edit(ops, "Delete configuration " + QString::fromStdString(name));
  });
  d->show();
}

// ── Selection prompt ──────────────────────────────────────────────────────────────

void MainWindow::promptSelection(const QString& command, const QString& title, const QString& text,
                                 const QList<SelectionPrompt::Slot>& fields, int minimum) {
  if (!editId_.isEmpty()) return;  // a feature is being edited: its PropertyManager stays
  if (propertyStack_->currentWidget() != prompt_) promptDetailsBefore_ = details_->isVisible();
  prompt_->show(command, title, text, fields, minimum);
  detailsAct_->setChecked(true);
  details_->setCurrentWidget(propertyStack_);
  details_->tabBar()->hide();
  if (QWidget* treeBox = leftSplit_->widget(0)) treeBox->hide();
  propertyStack_->setCurrentWidget(prompt_);
  noteStatus(title + ": " + text);
}

void MainWindow::promptInfo(const QString& title, const QString& text) { promptSelection({}, title, text, {}); }

void MainWindow::closePrompt() {
  if (propertyStack_->currentWidget() != prompt_) return;
  propertyStack_->setCurrentWidget(props_);
  details_->tabBar()->show();
  if (QWidget* treeBox = leftSplit_->widget(0)) treeBox->show();
  detailsAct_->setChecked(promptDetailsBefore_);
}

QList<SelectionPrompt::Choice> MainWindow::sketchChoices() const {
  QList<SelectionPrompt::Choice> out;
  for (const auto& f : model_->doc().value("features", json::array()))
    if (f.value("type", "") == "sketch")
      out.push_back({QString::fromStdString(f.value("id", "")), QString::fromStdString(f.value("name", f.value("id", "")))});
  return out;
}

QList<SelectionPrompt::Choice> MainWindow::solidChoices() const {
  static const QSet<std::string> notSolid = {"sketch", "plane", "axis", "point", "coordinate_system"};
  QList<SelectionPrompt::Choice> out;
  for (const auto& f : model_->doc().value("features", json::array()))
    if (!notSolid.contains(f.value("type", "")))
      out.push_back({QString::fromStdString(f.value("id", "")),
                     QString::fromStdString(f.value("name", f.value("id", ""))) + "  (" + QString::fromStdString(f.value("type", "")) + ")"});
  return out;
}
