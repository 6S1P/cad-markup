// MainWindow: assemblies: parts, triad moves, mates, motion, exploded views, display states,
// appearances and textures.
#include "mainwindow.h"

#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSlider>

#include <gp_Ax1.hxx>
#include <gp_Quaternion.hxx>
#include <gp_Trsf.hxx>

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
#include "kicad.h"
#include "lint.h"
#include "markup.h"
#include "model.h"
#include "panels.h"
#include "relay.h"
#include "selectors.h"
#include "sheet.h"
#include "sketchbook.h"
#include "sketcheditor.h"
#include "theme.h"
#include "updater.h"
#include "viewer.h"

using cad::json;

// Check Model: the lint hints, each a click away from its feature.
void MainWindow::toggleExplode() {
  const BuildPtr b = model_->last();
  if (!exploded_ && (!b || b->parts.size() < 2)) { noteStatus("Exploded view needs an assembly: two or more parts"); return; }
  exploded_ = !exploded_;
  QHash<QString, cad::Vec3> offsets;
  if (exploded_) {
    cad::Vec3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
    for (const auto& pr : b->parts) {
      if (!pr.shape) continue;
      lo = {std::min(lo.x, pr.bounds[0].x), std::min(lo.y, pr.bounds[0].y), std::min(lo.z, pr.bounds[0].z)};
      hi = {std::max(hi.x, pr.bounds[1].x), std::max(hi.y, pr.bounds[1].y), std::max(hi.z, pr.bounds[1].z)};
    }
    const cad::Vec3 mid = (lo + hi) * 0.5;
    const double size = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, 1.0});
    std::map<std::string, json> own;
    for (const auto& p : model_->doc().value("parts", json::array())) own[p.value("id", "")] = p.value("explode", json());
    int n = 0;
    for (const auto& pr : b->parts) {
      if (!pr.shape || pr.skeleton) continue;
      const json& e = own[pr.id];
      cad::Vec3 v{0, 0, 0};
      if (e.is_array() && e.size() == 3 && e[0].is_number()) v = {e[0].get<double>(), e[1].get<double>(), e[2].get<double>()};
      else {
        const cad::Vec3 c = (pr.bounds[0] + pr.bounds[1]) * 0.5;
        v = c - mid;
        const double len = std::sqrt(cad::dot(v, v));
        v = len > 1e-6 * size ? v * (0.6 * size / len) : cad::Vec3{0, 0, 0.6 * size * (n % 2 ? -1 : 1)};
      }
      ++n;
      offsets[QString::fromStdString(pr.id)] = v;
    }
  }
  viewer_->setExplode(offsets);
  if (exploded_) viewer_->fit();
  noteStatus(exploded_ ? "Exploded view: click Exploded View again to collapse" : "Collapsed");
}

void MainWindow::applyAppearances() {
  QHash<QString, QColor> features, parts;
  const json a = model_->doc().value("appearance", json::object());
  auto read = [](const json& m, QHash<QString, QColor>& out) {
    if (!m.is_object()) return;
    for (auto it = m.begin(); it != m.end(); ++it)
      if (it.value().is_string()) out[QString::fromStdString(it.key())] = QColor(QString::fromStdString(it.value().get<std::string>()));
  };
  if (a.is_object()) {
    read(a.value("features", json::object()), features);
    read(a.value("parts", json::object()), parts);
  }
  viewer_->setAppearances(features, parts);
}

void MainWindow::setAppearance(const QColor& c) {
  QStringList ids;
  for (const Pick& p : viewer_->picks())
    if (!p.feature.isEmpty() && !ids.contains(p.feature)) ids << p.feature;
  if (ids.isEmpty()) ids = tree_->selectedIds();
  json a = model_->doc().value("appearance", json::object());
  if (!a.is_object()) a = json::object();
  if (ids.isEmpty()) {
    const json parts = model_->doc().value("parts", json::array());
    const QString part = !activePart_.isEmpty() ? activePart_ : parts.size() == 1 ? QString::fromStdString(parts[0].value("id", "")) : QString();
    if (part.isEmpty()) { noteStatus("Appearance: select features or faces first"); return; }
    a["parts"][part.toStdString()] = c.name().toStdString();
  } else {
    for (const QString& id : ids) a["features"][id.toStdString()] = c.name().toStdString();
  }
  edit({{{"op", "meta"}, {"key", "appearance"}, {"value", a}}}, "Appearance " + c.name());
}

void MainWindow::setTexture(const QString& part, const QString& name) {
  json a = model_->doc().value("appearance", json::object());
  if (!a.is_object()) a = json::object();
  if (!a.contains("textures") || !a["textures"].is_object()) a["textures"] = json::object();
  const std::string key = part.toStdString();  // "" = the whole model (a single part)
  if (name.isEmpty()) a["textures"].erase(key);
  else a["textures"][key] = name.toStdString();
  const QString err = edit({{{"op", "meta"}, {"key", "appearance"}, {"value", a}}}, "Texture " + (name.isEmpty() ? QString("off") : name));
  if (!err.isEmpty()) noteStatus(err);
  applyTextures();
}

void MainWindow::applyTextures() {
  QHash<QString, QString> t;
  const json a = model_->doc().value("appearance", json::object());
  const bool parts = model_->doc().contains("parts") && model_->doc()["parts"].is_array() && !model_->doc()["parts"].empty();
  if (a.is_object() && a.contains("textures") && a["textures"].is_object())
    for (auto it = a["textures"].begin(); it != a["textures"].end(); ++it)
      if (it.value().is_string()) {
        const QString key = QString::fromStdString(it.key());
        if (key.isEmpty() && parts)  // the whole model: every part
          for (const auto& p : model_->doc()["parts"]) t[QString::fromStdString(p.value("id", ""))] = QString::fromStdString(it.value().get<std::string>());
        else t[key] = QString::fromStdString(it.value().get<std::string>());
      }
  viewer_->setTextures(t);
}

void MainWindow::toggleDraw3d() {
  if (drawing3d_) {  // finish: the points become a 3D sketch
    drawing3d_ = false;
    viewer_->setPointPickMode(false);
    if (draw3d_.size() < 2) { draw3d_.clear(); noteStatus("3D sketch: needs two or more points; nothing made"); return; }
    json pts = json::array();
    for (const P3& p : draw3d_) pts.push_back({p[0], p[1], p[2]});
    draw3d_.clear();
    QSet<QString> ids;
    for (const auto& g : model_->doc().value("features", json::array())) ids.insert(QString::fromStdString(g.value("id", "")));
    int n = 1;
    while (ids.contains(QString("sketch3d%1").arg(n))) ++n;
    json f = {{"id", QString("sketch3d%1").arg(n).toStdString()}, {"type", "sketch3d"}, {"name", QString("3DSketch%1").arg(n).toStdString()}, {"points", pts}};
    const std::string part = targetPart({});
    if (!part.empty()) f["part"] = part;
    const json features = model_->doc().value("features", json::array());
    json op = {{"op", "insert"}, {"feature", f}};
    if (!features.empty()) op["after"] = features.back().value("id", "");
    const QString err = edit({op}, "3D sketch");
    noteStatus(err.isEmpty() ? QString("3D sketch made from %1 points (use it as a sweep path)").arg(pts.size()) : err);
    return;
  }
  drawing3d_ = true;
  draw3d_.clear();
  viewer_->setPointPickMode(true);
  noteStatus("3D sketch: click points on the model (or in space, on the view plane through the last point); click 3D Sketch again to finish");
}

void MainWindow::addDraw3dPoint(const P3& p) {
  if (!drawing3d_) return;
  draw3d_.push_back(p);
  viewer_->setPolylinePreview(draw3d_);
  noteStatus(QString("3D sketch: point %1 at (%2, %3, %4); click 3D Sketch again to finish").arg(draw3d_.size()).arg(p[0]).arg(p[1]).arg(p[2]));
}

QString MainWindow::selectedPart() const {
  const BuildPtr b = model_->last();
  if (!b) return {};
  for (const Pick& p : viewer_->picks()) {
    if (p.kind == "body" && !p.feature.isEmpty()) return p.feature;
    if (p.kind == "face" && p.index >= 0)
      for (const auto& pr : b->parts)
        if (p.index >= pr.faceStart && p.index < pr.faceStart + pr.faceCount) return QString::fromStdString(pr.id);
  }
  for (const QString& id : tree_->selectedIds()) {
    for (const auto& pr : b->parts)
      if (pr.id == id.toStdString()) return id;
    for (const auto& f : model_->doc().value("features", json::array()))
      if (f.value("id", "") == id.toStdString() && f.contains("part")) return QString::fromStdString(f["part"].get<std::string>());
  }
  return {};
}

void MainWindow::toggleTriad(const QString& part) {
  if (!viewer_->triadPart().isEmpty() && (part.isEmpty() || part == viewer_->triadPart())) {
    viewer_->clearTriad();
    noteStatus("Move with Triad off");
    return;
  }
  const BuildPtr b = model_->last();
  if (b && b->parts.empty() && b->body) {  // a single-part model: the triad moves the whole body (Move Body)
    const cad::Vec3 c = (b->bbox[0] + b->bbox[1]) * 0.5, span = b->bbox[1] - b->bbox[0];
    viewer_->setTriad("#body", {c.x, c.y, c.z}, std::max(5.0, 0.4 * std::max({span.x, span.y, span.z})));
    noteStatus("Drag an arrow tip to move the body along it; Ctrl + drag to turn it (a Move Body feature). Click Move with Triad again to finish");
    return;
  }
  const cad::PartResult* pr = nullptr;
  if (b)
    for (const auto& q : b->parts)
      if (q.id == part.toStdString() && q.shape) pr = &q;
  if (!pr) { promptInfo("Move with Triad", "Click a face of the part you want to move, then click Move with Triad again."); return; }
  const cad::Vec3 c = (pr->bounds[0] + pr->bounds[1]) * 0.5, span = pr->bounds[1] - pr->bounds[0];
  viewer_->setTriad(part, {c.x, c.y, c.z}, std::max(5.0, 0.4 * std::max({span.x, span.y, span.z})));
  noteStatus("Drag an arrow tip to move " + part + " along it; Ctrl + drag to turn it. Click Move with Triad again to finish");
}

// The part's placement moved by the drag: "at" for a move; for a turn about the triad's center, the
// new rotation is the turn after the old one (one axis-angle) and "at" turns about the center too.
void MainWindow::moveWithTriad(const QString& part, int axis, double amount, bool rotate) {
  if (std::abs(amount) < 1e-9) return;
  if (part == "#body") {  // a single body: the last feature becomes / stays a Move Body holding the total
    const BuildPtr b = model_->last();
    if (!b) return;
    const cad::Vec3 center = (b->bbox[0] + b->bbox[1]) * 0.5;
    const json features = model_->doc().value("features", json::array());
    json last = features.empty() ? json() : features.back();
    const bool reuse = last.is_object() && last.value("type", "") == "move_body";
    gp_Trsf old;
    if (reuse) {
      try {
        const auto& params = b->paramsOf(last.value("id", ""));
        if (last.contains("rotate") && last["rotate"].is_object()) {
          const json& r = last["rotate"];
          const json ax = r.value("axis", json::array({0, 0, 1})), pt = r.value("point", json::array({0, 0, 0}));
          gp_Trsf rt;
          rt.SetRotation(gp_Ax1(gp_Pnt(cad::evalValue(pt[0], params, "point"), cad::evalValue(pt[1], params, "point"), cad::evalValue(pt[2], params, "point")),
                                gp_Dir(cad::evalValue(ax[0], params, "axis"), cad::evalValue(ax[1], params, "axis"), cad::evalValue(ax[2], params, "axis"))),
                         cad::evalValue(r.value("angle", json(0)), params, "angle") * M_PI / 180);
          old = rt;
        }
        if (last.contains("translate") && last["translate"].is_array()) {
          const json& t = last["translate"];
          gp_Trsf tt;
          tt.SetTranslation(gp_Vec(cad::evalValue(t[0], params, "translate"), cad::evalValue(t[1], params, "translate"), cad::evalValue(t[2], params, "translate")));
          old = tt * old;
        }
      } catch (const std::exception&) {
      }
    }
    // The body shown now already has `old` applied: its center is where the turn happens.
    const gp_Dir d(axis == 0, axis == 1, axis == 2);
    gp_Trsf step;
    if (rotate) step.SetRotation(gp_Ax1(gp_Pnt(center.x, center.y, center.z), d), amount * M_PI / 180);
    else step.SetTranslation(gp_Vec(d) * amount);
    const gp_Trsf total = step * old;
    const gp_Quaternion q = total.GetRotation();
    gp_Vec ax;
    double angle = 0;
    q.GetVectorAndAngle(ax, angle);
    const gp_XYZ t = total.TranslationPart();
    auto r4 = [](double v) { return std::round(v * 1e4) / 1e4; };
    json f = reuse ? last : json{{"type", "move_body"}};
    f.erase("rotate");
    if (std::abs(angle) > 1e-9)
      f["rotate"] = {{"axis", json::array({r4(ax.X()), r4(ax.Y()), r4(ax.Z())})}, {"angle", r4(angle * 180 / M_PI)}, {"point", json::array({0, 0, 0})}};
    f["translate"] = json::array({r4(t.X()), r4(t.Y()), r4(t.Z())});
    QString err;
    if (reuse) err = edit({{{"op", "set"}, {"id", f.value("id", "")}, {"path", "rotate"}, {"value", f.value("rotate", json())}},
                           {{"op", "set"}, {"id", f.value("id", "")}, {"path", "translate"}, {"value", f["translate"]}}}, "Move Body");
    else {
      QSet<QString> ids;
      for (const auto& g : features) ids.insert(QString::fromStdString(g.value("id", "")));
      int n = 1;
      while (ids.contains(QString("move_body%1").arg(n))) ++n;
      f["id"] = QString("move_body%1").arg(n).toStdString();
      f["name"] = QString("Body-Move%1").arg(n).toStdString();
      json op = {{"op", "insert"}, {"feature", f}};
      if (!features.empty()) op["after"] = features.back().value("id", "");
      err = edit({op}, "Move Body");
    }
    if (!err.isEmpty()) { noteStatus(err); return; }
    if (!rotate) {
      cad::Vec3 c = center;
      (axis == 0 ? c.x : axis == 1 ? c.y : c.z) += amount;
      const cad::Vec3 span = b->bbox[1] - b->bbox[0];
      viewer_->setTriad("#body", {c.x, c.y, c.z}, std::max(5.0, 0.4 * std::max({span.x, span.y, span.z})));
    }
    noteStatus(QString(rotate ? "Turned the body %1° about %2" : "Moved the body %1 mm along %2").arg(amount).arg(QString("XYZ")[axis]));
    return;
  }
  json parts = model_->doc().value("parts", json::array());
  const BuildPtr b = model_->last();
  cad::Vec3 center{};
  if (b)
    for (const auto& q : b->parts)
      if (q.id == part.toStdString()) center = (q.bounds[0] + q.bounds[1]) * 0.5;
  const gp_Dir d(axis == 0, axis == 1, axis == 2);
  for (auto& p : parts) {
    if (p.value("id", "") != part.toStdString()) continue;
    // "at" may hold expressions ("h + lift"): a move keeps them ("(h + lift) + 5"); a turn needs
    // their values.
    json atJson = p.contains("at") && p["at"].is_array() && p["at"].size() == 3 ? p["at"] : json::array({0, 0, 0});
    gp_XYZ at(0, 0, 0);
    try {
      std::map<std::string, double> params = b ? b->params : std::map<std::string, double>();
      if (b && b->partParams.count(part.toStdString())) params = b->partParams.at(part.toStdString());
      at = gp_XYZ(cad::evalValue(atJson[0], params, "at"), cad::evalValue(atJson[1], params, "at"), cad::evalValue(atJson[2], params, "at"));
    } catch (const std::exception&) {
    }
    if (!rotate) {
      json& c = atJson[size_t(axis)];
      if (c.is_number()) c = std::round((c.get<double>() + amount) * 1e4) / 1e4;
      else c = "(" + c.get<std::string>() + ") " + (amount < 0 ? "- " : "+ ") + QString::number(std::abs(amount)).toStdString();
      p["at"] = atJson;
      continue;
    } else {
      gp_Quaternion old;
      if (p.contains("rotate") && p["rotate"].is_object()) {
        const json& r = p["rotate"];
        gp_Vec ax(0, 0, 1);
        if (r.value("axis", json("z")) == "x") ax = gp_Vec(1, 0, 0);
        else if (r.value("axis", json("z")) == "y") ax = gp_Vec(0, 1, 0);
        else if (r.contains("axis") && r["axis"].is_array() && r["axis"].size() == 3 && r["axis"][0].is_number())
          ax = gp_Vec(r["axis"][0].get<double>(), r["axis"][1].get<double>(), r["axis"][2].get<double>());
        if (r.value("angle", json(0)).is_number() && ax.Magnitude() > 1e-12) old.SetVectorAndAngle(ax, r["angle"].get<double>() * M_PI / 180);
      }
      gp_Quaternion turn(gp_Vec(d), amount * M_PI / 180);
      gp_Quaternion total = turn * old;
      gp_Vec ax;
      double angle = 0;
      total.GetVectorAndAngle(ax, angle);
      auto r3 = [](double v) { return std::round(v * 1e6) / 1e6; };
      if (std::abs(angle) < 1e-9) p.erase("rotate");
      else p["rotate"] = {{"axis", json::array({r3(ax.X()), r3(ax.Y()), r3(ax.Z())})}, {"angle", r3(angle * 180 / M_PI)}};
      const gp_XYZ c(center.x, center.y, center.z);
      gp_Trsf t;
      t.SetRotation(gp_Ax1(gp_Pnt(c), d), amount * M_PI / 180);
      gp_XYZ rel = at - c;
      t.Transforms(rel);
      at = rel + c;
    }
    auto r4 = [](double v) { return std::round(v * 1e4) / 1e4; };
    p["at"] = json::array({r4(at.X()), r4(at.Y()), r4(at.Z())});
  }
  const QString err = edit({{{"op", "parts"}, {"value", parts}}}, (rotate ? "Turn " : "Move ") + part);
  if (!err.isEmpty()) { noteStatus(err); return; }
  if (!rotate && viewer_->triadPart() == part) {  // the triad follows the part
    cad::Vec3 c = center, span{};
    (axis == 0 ? c.x : axis == 1 ? c.y : c.z) += amount;
    for (const auto& q : b->parts)
      if (q.id == part.toStdString()) span = q.bounds[1] - q.bounds[0];
    viewer_->setTriad(part, {c.x, c.y, c.z}, std::max(5.0, 0.4 * std::max({span.x, span.y, span.z})));
  }
  noteStatus(QString(rotate ? "Turned %1 %2° about %3" : "Moved %1 %2 mm along %3").arg(part).arg(amount).arg(QString("XYZ")[axis]) +
             (model_->doc().value("parts", json::array()).dump().find("\"mates\"") != std::string::npos ? " (its mates still hold it where they say)" : ""));
}

// Motion Study (a rotary motor): the part turns about the axis of its biggest round face (else its
// own z axis through its middle) in 10 degree steps; the turn stops at the first step where it hits
// another part.
void MainWindow::runMotion(const QString& part, bool animate) {
  const BuildPtr b = model_->last();
  if (!b || b->parts.size() < 2 || part.isEmpty()) {
    promptInfo("Motion Study", b && b->parts.size() >= 2 ? "Click a round face of the part the motor should turn, then click Motion Study again."
                                                          : "Motion Study needs an assembly: at least two parts.");
    return;
  }
  if (motionTimer_) { motionTimer_->stop(); motionTimer_->deleteLater(); motionTimer_ = nullptr; viewer_->clearPartMotion(); }
  lastMotion_ = json();
  const std::string id = part.toStdString();
  const int forced = motionAxis_;
  model_->onKernel<json>([id, forced](cad::Kernel& k, BuildPtr r) -> json {
    const cad::PartResult* me = nullptr;
    for (const auto& q : r->parts)
      if (q.id == id && q.shape) me = &q;
    if (!me) return {{"error", "no solid"}};
    cad::Vec3 center = (me->bounds[0] + me->bounds[1]) * 0.5, axis{0, 0, 1};
    double best = 0;
    const auto& faces = k.faces(r->body);
    for (int i = me->faceStart; i < me->faceStart + me->faceCount && i < int(faces.size()); ++i)
      if (faces[size_t(i)].kind == cad::SurfaceKind::Cylinder && faces[size_t(i)].area > best) {
        best = faces[size_t(i)].area;
        center = faces[size_t(i)].center;
        axis = cad::normalized(faces[size_t(i)].axis);
      }
    if (forced >= 0) {  // the axis the user picked, through the part's middle
      center = (me->bounds[0] + me->bounds[1]) * 0.5;
      axis = {double(forced == 0), double(forced == 1), double(forced == 2)};
    }
    // Touching parts at the start (mated) do not count: only a new overlap is a collision.
    std::vector<std::pair<std::string, double>> others;
    for (const auto& q : r->parts)
      if (q.id != id && q.shape && !q.skeleton) others.push_back({q.id, k.minDistance(me->shape, q.shape)});
    int frames = 0;
    json hit;
    for (int step = 1; step <= 36; ++step) {
      const cad::Shape turned = k.rotate(me->shape, center, axis, step * 10.0);
      for (const auto& o : others) {
        const cad::PartResult* q = nullptr;
        for (const auto& c : r->parts)
          if (c.id == o.first) q = &c;
        if (o.second > 1e-6 && k.minDistance(turned, q->shape) < 1e-6) hit = {{"part", o.first}, {"angle", step * 10}};
      }
      if (!hit.is_null()) break;
      frames = step;
    }
    return {{"part", id}, {"frames", frames}, {"collision", hit}, {"center", {center.x, center.y, center.z}}, {"axis", {axis.x, axis.y, axis.z}}};
  }).then(this, [this, part, animate](const json& got) {
    lastMotion_ = got;
    if (got.contains("error")) { noteStatus("Motion Study: " + QString::fromStdString(got["error"].get<std::string>())); return; }
    const int frames = got["frames"].get<int>();
    const json& c = got["center"];
    const json& a = got["axis"];
    const gp_Ax1 ax(gp_Pnt(c[0].get<double>(), c[1].get<double>(), c[2].get<double>()), gp_Dir(a[0].get<double>(), a[1].get<double>(), a[2].get<double>()));
    const QString result = got["collision"].is_null() ? QString("%1 turns all the way round freely").arg(part)
                                                      : QString("%1 hits %2 at %3°").arg(part, QString::fromStdString(got["collision"]["part"].get<std::string>())).arg(got["collision"]["angle"].get<int>());
    noteStatus("Motion Study: " + result);
    if (animate) showMotionBar(part, ax, frames * 10, result);
    if (!animate || frames == 0) return;
    // Play it: 2 degrees a frame up to the last free step, then back to rest.
    motionTimer_ = new QTimer(this);
    auto step = std::make_shared<int>(0);
    connect(motionTimer_, &QTimer::timeout, this, [this, part, ax, frames, step]() {
      if (++*step > frames * 5) {
        motionTimer_->stop();
        motionTimer_->deleteLater();
        motionTimer_ = nullptr;
        viewer_->clearPartMotion();
        return;
      }
      gp_Trsf t;
      t.SetRotation(ax, *step * 2 * M_PI / 180);
      viewer_->setPartMotion(part, t);
    });
    motionTimer_->start(30);
  });
}

void MainWindow::showMotionBar(const QString& part, const gp_Ax1& ax, int maxDeg, const QString& result) {
  if (motionBar_) motionBar_->deleteLater();
  motionBar_ = new QFrame(viewer_);
  motionBar_->setObjectName("motionBar");
  motionBar_->setStyleSheet("#motionBar { background: rgba(255,255,255,235); border: 1px solid #ccc; border-radius: 6px; } QLabel { color: #222; }");
  auto* lay = new QHBoxLayout(motionBar_);
  lay->setContentsMargins(10, 6, 10, 6);
  auto* label = new QLabel("Motion: " + result, motionBar_);
  auto* axis = new QComboBox(motionBar_);
  axis->addItems({"Axis: auto", "Axis: X", "Axis: Y", "Axis: Z"});
  axis->setCurrentIndex(motionAxis_ + 1);
  auto* slider = new QSlider(Qt::Horizontal, motionBar_);
  slider->setRange(0, std::max(0, maxDeg));
  slider->setMinimumWidth(180);
  auto* deg = new QLabel("0°", motionBar_);
  deg->setMinimumWidth(36);
  auto* play = new QPushButton("Play", motionBar_);
  auto* close = new QPushButton("Close", motionBar_);
  lay->addWidget(label);
  lay->addWidget(axis);
  lay->addWidget(slider, 1);
  lay->addWidget(deg);
  lay->addWidget(play);
  lay->addWidget(close);
  connect(slider, &QSlider::valueChanged, this, [this, part, ax, deg](int v) {
    if (motionTimer_) { motionTimer_->stop(); motionTimer_->deleteLater(); motionTimer_ = nullptr; }
    deg->setText(QString("%1°").arg(v));
    gp_Trsf t;
    t.SetRotation(ax, v * M_PI / 180);
    viewer_->setPartMotion(part, t);
  });
  connect(play, &QPushButton::clicked, this, [this, part] { runMotion(part, true); });
  connect(axis, &QComboBox::currentIndexChanged, this, [this, part](int i) {
    motionAxis_ = i - 1;
    runMotion(part, true);
  });
  connect(close, &QPushButton::clicked, this, [this] {
    if (motionTimer_) { motionTimer_->stop(); motionTimer_->deleteLater(); motionTimer_ = nullptr; }
    viewer_->clearPartMotion();
    motionBar_->deleteLater();
    motionBar_ = nullptr;
  });
  motionBar_->adjustSize();
  motionBar_->move(std::max(8, (viewer_->width() - motionBar_->width()) / 2), viewer_->height() - motionBar_->height() - 40);
  motionBar_->show();
  motionBar_->raise();
}

void MainWindow::saveDisplayState(const QString& name) {
  if (name.isEmpty()) return;
  json states = model_->doc().value("display_states", json::object());
  if (!states.is_object()) states = json::object();
  json hidden = json::array(), see = json::array();
  for (const QString& id : viewer_->hiddenParts()) hidden.push_back(id.toStdString());
  for (const QString& id : viewer_->transparentParts()) see.push_back(id.toStdString());
  states[name.toStdString()] = {{"hidden", hidden}, {"transparent", see}, {"exploded", exploded_}};
  const QString err = edit({{{"op", "meta"}, {"key", "display_states"}, {"value", states}}}, "Save display state " + name);
  if (err.isEmpty()) { displayState_ = name; noteStatus("Saved display state \"" + name + "\""); }
}

void MainWindow::applyDisplayState(const QString& name) {
  const json states = model_->doc().value("display_states", json::object());
  if (!states.is_object() || !states.contains(name.toStdString())) { noteStatus("No display state \"" + name + "\""); return; }
  const json& s = states[name.toStdString()];
  viewer_->showAllParts();
  for (const auto& id : s.value("hidden", json::array()))
    if (id.is_string()) viewer_->setPartHidden(QString::fromStdString(id.get<std::string>()), true);
  for (const auto& id : s.value("transparent", json::array()))
    if (id.is_string()) viewer_->setPartTransparent(QString::fromStdString(id.get<std::string>()), true);
  if (s.value("exploded", false) != exploded_) toggleExplode();
  displayState_ = name;
  noteStatus("Display state \"" + name + "\"");
}

void MainWindow::displayStatesMenu() {
  QMenu menu(this);
  const json states = model_->doc().value("display_states", json::object());
  if (states.is_object())
    for (auto it = states.begin(); it != states.end(); ++it) {
      const QString name = QString::fromStdString(it.key());
      QAction* a = menu.addAction(name, this, [this, name]() { applyDisplayState(name); });
      a->setCheckable(true);
      a->setChecked(name == displayState_);
    }
  if (!menu.isEmpty()) menu.addSeparator();
  menu.addAction("Save the current view as a display state...", this, [this]() {
    bool ok = false;
    const QString name = QInputDialog::getText(this, "Display state", "Name (hidden and see-through parts, exploded or not):", QLineEdit::Normal,
                                               QString("Display State %1").arg(model_->doc().value("display_states", json::object()).size() + 1), &ok);
    if (ok) saveDisplayState(name.trimmed());
  });
  menu.exec(QCursor::pos());
}

void MainWindow::addMate(const QString& typeIn) {
  const json& doc = model_->doc();
  if (!doc.contains("parts") || !doc["parts"].is_array() || doc["parts"].size() < 2) { noteStatus("Mate needs an assembly: two or more parts"); return; }
  QList<Pick> faces;
  for (const Pick& p : viewer_->picks())
    if (p.kind == "face" && p.index >= 0) faces << p;
  if (faces.size() != 2) {
    promptInfo("Mate", "Click a face on the part to move, then Ctrl-click a face on the part to mate it to, then click Mate again. "
                       "Flat faces: coincident (or distance / angle); round faces: concentric.");
    return;
  }
  const BuildPtr b = model_->last();
  if (!b) return;
  auto partOfFace = [&](int face) -> std::string {
    for (const auto& pr : b->parts)
      if (face >= pr.faceStart && face < pr.faceStart + pr.faceCount) return pr.id;
    return {};
  };
  const std::string moving = partOfFace(faces[0].index), fixed = partOfFace(faces[1].index);
  if (moving.empty() || fixed.empty() || moving == fixed) { noteStatus("Mate: the two faces must be on two different parts"); return; }
  const int fa = faces[0].index, fb = faces[1].index;
  const QString type = typeIn;
  model_->onKernel<json>([fa, fb](cad::Kernel& k, BuildPtr r) -> json {
    if (!r || !r->body) return {};
    const auto& all = k.faces(r->body);
    if (fa >= int(all.size()) || fb >= int(all.size())) return {};
    auto sel = [&](int f) {
      const cad::FaceInfo& i = all[size_t(f)];
      // The center of a ring-shaped face is off the face: allow up to the face size.
      const cad::Vec3 span = i.bounds[1] - i.bounds[0];
      json s = {{"near", json::array({json::array({i.centroid.x, i.centroid.y, i.centroid.z})})},
                {"tol", std::max(0.5, std::sqrt(cad::dot(span, span)))}};
      if (f < int(r->faceOwner.size())) s["feature"] = r->faceOwner[size_t(f)];
      return s;
    };
    const bool round = all[size_t(fa)].kind == cad::SurfaceKind::Cylinder && all[size_t(fb)].kind == cad::SurfaceKind::Cylinder;
    return {{"a", sel(fa)}, {"b", sel(fb)}, {"round", round}};
  }).then(this, [this, moving, fixed, type](const json& got) {
    if (got.is_null()) return;
    json parts = model_->doc()["parts"];
    for (auto& p : parts) {
      if (p.value("id", "") != moving) continue;
      if (!p.contains("mates") || !p["mates"].is_array()) p["mates"] = json::array();
      const std::string t = !type.isEmpty() ? type.toStdString() : got.value("round", false) ? "concentric" : "coincident";
      json mate = {{"type", t}, {"face", got["a"]}, {"to", {{"part", fixed}, {"face", got["b"]}}}};
      if (t == "distance") mate["distance"] = 5;
      if (t == "angle") mate["angle"] = 90;
      p["mates"].push_back(mate);
    }
    const QString err = edit({{{"op", "parts"}, {"value", parts}}}, "Mate " + QString::fromStdString(moving) + " to " + QString::fromStdString(fixed));
    if (err.isEmpty()) noteStatus("Mated " + QString::fromStdString(moving) + " to " + QString::fromStdString(fixed) + " (edit or remove it in the part's mates)");
  });
}

// ── Assemblies ────────────────────────────────────────────────────────────────────

void MainWindow::partAction(const QString& id, const QString& action) {
  const json& doc = model_->doc();
  json parts = doc.contains("parts") && doc["parts"].is_array() ? doc["parts"] : json::array();
  auto partOf = [&](const json& f) {
    std::string p = f.value("part", std::string());
    return p.empty() && !parts.empty() ? parts[0].value("id", "") : p;
  };
  auto report = [this](const QString& err) { if (!err.isEmpty()) QMessageBox::warning(this, "Parts", err); };
  if (action == "release") {
    BuildPtr b = model_->last();
    if (!b || model_->busy()) { report("Wait for the rebuild to finish, then release."); return; }
    std::vector<std::string> changes;
    cad::RebuildResult view;
    view.parts = b->parts;
    json next = cad::releaseParts(parts, view, &changes);
    if (changes.empty()) { status_->setText("Release: no part changed since its revision"); return; }
    QStringList lines;
    for (const auto& c : changes) lines << QString::fromStdString(c);
    report(edit({{{"op", "parts"}, {"value", next}}}, "Release: " + lines.join(", ")));
    status_->setText("Released " + lines.join(", "));
    return;
  }
  if (action == "export") {
    BuildPtr b = model_->last();
    const cad::PartResult* part = nullptr;
    if (b)
      for (const auto& pr : b->parts)
        if (pr.id == id.toStdString()) part = &pr;
    if (!part || !part->shape) { report("This part has no solid to export yet."); return; }
    // Exports carry the revision: Bezel_revD.step (a modified part says so: Bezel_revD-modified).
    QString base = QString::fromStdString(part->name.empty() ? part->id : part->name);
    base.replace(QRegularExpression("[^A-Za-z0-9_-]+"), "_");
    if (!part->rev.empty()) base += "_rev" + QString::fromStdString(part->rev) + (part->modified ? "-modified" : "");
    QString path = QFileDialog::getSaveFileName(this, "Export part as STEP", startDir() + "/" + base + ".step", "STEP (*.step *.stp)");
    if (path.isEmpty()) return;
    cad::Shape shape = part->shape;
    model_->onKernel<QString>([path, base, shape](cad::Kernel& k, BuildPtr) -> QString {
      try { k.writeStep(shape, path.toStdString(), base.toStdString()); return {}; }
      catch (const std::exception& e) { return e.what(); }
    }).then(this, [this, path](const QString& err) {
      if (err.isEmpty()) status_->setText("Exported " + QFileInfo(path).fileName());
      else QMessageBox::warning(this, "Export STEP", err);
    });
    return;
  }
  if (action == "open-source") {  // a referenced .cad.json: it is edited at its source
    for (const auto& f : doc["features"])
      if (QString::fromStdString(f.value("id", "")) == id) {
        const QString file = QString::fromStdString(f.value("file", ""));
        if (!QFileInfo::exists(file)) { report("The referenced model is not there: " + QDir::toNativeSeparators(file)); return; }
        if (maybeSave()) openFile(file);
      }
    return;
  }
  // View only (not saved): hide a part, or make it see-through.
  if (action == "editpart") {  // toggles: the same part again (or none) leaves the context
    const bool leave = activePart_ == id || id.isEmpty();
    for (const QString& f : fadedForContext_) viewer_->setPartTransparent(f, false);
    fadedForContext_.clear();
    activePart_ = leave ? QString() : id;
    if (!leave)
      for (const auto& p : parts) {
        const QString other = QString::fromStdString(p.value("id", ""));
        if (other == id || viewer_->transparentParts().contains(other) || viewer_->hiddenParts().contains(other)) continue;
        viewer_->setPartTransparent(other, true);
        fadedForContext_.insert(other);
      }
    tree_->setPartStates(viewer_->hiddenParts(), viewer_->transparentParts());
    noteStatus(leave ? "Back to the assembly" : "Editing part " + id + " in context: new features go into it (right-click > Edit Part again to leave)");
    return;
  }
  if (action == "isolate") {  // SolidWorks Isolate: only this part shown (Show all parts / Exit Isolate brings the rest back)
    for (const auto& p : parts) {
      const QString other = QString::fromStdString(p.value("id", ""));
      viewer_->setPartHidden(other, other != id);
    }
    tree_->setPartStates(viewer_->hiddenParts(), viewer_->transparentParts());
    isolated_ = true;
    noteStatus("Isolated " + id + ": Esc, or right-click > Exit Isolate, brings the others back");
    return;
  }
  if (action == "hide" || action == "show" || action == "transparent" || action == "opaque" || action == "showall") {
    if (action == "showall") { viewer_->showAllParts(); isolated_ = false; }
    else if (action == "hide" || action == "show") viewer_->setPartHidden(id, action == "hide");
    else viewer_->setPartTransparent(id, action == "transparent");
    tree_->setPartStates(viewer_->hiddenParts(), viewer_->transparentParts());
    return;
  }
  if (action == "kicad") {  // the part's (or, without an id, every) KiCad board, exported again
    for (const QString& b : boardSources(id)) refreshBoard(b, "menu");
    return;
  }
  if (action == "select") {
    QStringList ids;
    for (const auto& f : doc["features"]) if (partOf(f) == id.toStdString()) ids << QString::fromStdString(f.value("id", ""));
    showModel();
    tree_->selectIds(ids);
    viewer_->highlightFeatures(ids);
    chat_->selectionChanged();
    return;
  }
  auto newPartId = [&]() {
    for (int i = 1;; ++i) {
      std::string pid = "part" + std::to_string(i);
      bool used = false;
      for (const auto& p : parts) used |= p.value("id", "") == pid;
      if (!used) return pid;
    }
  };
  if (action == "new") {
    if (parts.empty()) parts.push_back({{"id", newPartId()}, {"name", "Part 1"}});
    std::string pid = newPartId();
    parts.push_back({{"id", pid}, {"name", "Part " + std::to_string(parts.size() + 1)}});
    report(edit({{{"op", "parts"}, {"value", parts}}}, "New part"));
    hint_->setText("New part: ask Claude to build it (\"in the new part, make ...\"), or right-click a feature → Move to part");
    return;
  }
  if (action.startsWith("rename:")) {
    for (auto& p : parts) if (p.value("id", "") == id.toStdString()) p["name"] = action.mid(7).toStdString();
    report(edit({{{"op", "parts"}, {"value", parts}}}, "Rename part"));
    return;
  }
  if (action == "delete") {
    QStringList copies;
    for (const auto& p : parts)
      if (p.value("instance_of", "") == id.toStdString()) copies << QString::fromStdString(p.value("name", p.value("id", "")));
    if (!copies.isEmpty()) {
      report("These parts are instances of this one: " + copies.join(", ") + ". Delete them first.");
      return;
    }
    json keep = json::array();
    std::string parentOfDeleted;
    for (const auto& p : parts)
      if (p.value("id", "") == id.toStdString()) parentOfDeleted = p.value("in", "");
    for (const auto& p : parts) {
      if (p.value("id", "") == id.toStdString()) continue;
      json q = p;
      // Parts that sat in the deleted one move up to its parent.
      if (q.value("in", "") == id.toStdString()) {
        if (parentOfDeleted.empty()) q.erase("in");
        else q["in"] = parentOfDeleted;
      }
      keep.push_back(q);
    }
    for (const auto& f : doc["features"])
      if (partOf(f) == id.toStdString()) {
        report("This part still has features. Delete them or move them to another part first.");
        return;
      }
    // Features without "part" belong to the first part; if that one goes, pin them to theirs.
    std::vector<json> ops;
    if (!parts.empty() && parts[0].value("id", "") == id.toStdString() && keep.size() == 1) keep = json(nullptr);
    ops.push_back({{"op", "parts"}, {"value", keep}});
    report(edit(ops, "Delete part"));
    return;
  }
  if (action == "move") {
    json* part = nullptr;
    for (auto& p : parts) if (p.value("id", "") == id.toStdString()) part = &p;
    if (!part) return;
    QDialog d(this);
    d.setWindowTitle("Move or turn " + QString::fromStdString(part->value("name", "")));
    auto* form = new QFormLayout(&d);
    auto num = [&](double v, double lo, double hi, const QString& suffix) {
      auto* s = new QDoubleSpinBox(&d);
      s->setRange(lo, hi);
      s->setDecimals(2);
      s->setSuffix(suffix);
      s->setValue(v);
      return s;
    };
    json at = part->value("at", json::array({0, 0, 0}));
    auto val = [](const json& v) { return v.is_number() ? v.get<double>() : 0.0; };
    QDoubleSpinBox* x = num(val(at[0]), -1e5, 1e5, " mm");
    QDoubleSpinBox* y = num(val(at[1]), -1e5, 1e5, " mm");
    QDoubleSpinBox* z = num(val(at[2]), -1e5, 1e5, " mm");
    json rot = part->value("rotate", json::object());
    auto* axis = new QComboBox(&d);
    axis->addItems({"z", "y", "x"});
    if (rot.contains("axis") && rot["axis"].is_string()) axis->setCurrentText(QString::fromStdString(rot["axis"].get<std::string>()));
    QDoubleSpinBox* angle = num(rot.contains("angle") ? val(rot["angle"]) : 0, -360, 360, "°");
    form->addRow("X", x);
    form->addRow("Y", y);
    form->addRow("Z", z);
    form->addRow("Turn about", axis);
    form->addRow("Angle", angle);
    auto* note = new QLabel("The part turns about its own origin, then moves.", &d);
    note->setObjectName("panelHint");
    form->addRow(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    form->addRow(buttons);
    if (d.exec() != QDialog::Accepted) return;
    if (x->value() == 0 && y->value() == 0 && z->value() == 0) part->erase("at");
    else (*part)["at"] = {x->value(), y->value(), z->value()};
    if (angle->value() == 0) part->erase("rotate");
    else (*part)["rotate"] = {{"axis", axis->currentText().toStdString()}, {"angle", angle->value()}};
    report(edit({{{"op", "parts"}, {"value", parts}}}, "Move part"));
    return;
  }
  if (action == "assign") {
    // The feature goes with everything it is tied to (its sketch, the features built on it).
    std::set<std::string> group = {id.toStdString()};
    for (bool grew = true; grew;) {
      grew = false;
      for (const auto& f : doc["features"]) {
        std::string fid = f.value("id", "");
        for (const auto& ref : cad::featureRefs(f)) {
          if (group.count(fid) && !group.count(ref)) { group.insert(ref); grew = true; }
          if (group.count(ref) && !group.count(fid)) { group.insert(fid); grew = true; }
        }
      }
    }
    QStringList names;
    for (const auto& p : parts) names << QString::fromStdString(p.value("name", p.value("id", "")));
    names << "New part";
    bool ok = false;
    QString pick = QInputDialog::getItem(this, "Move to part",
                                         group.size() > 1 ? QString("Moves %1 features (this one and the ones tied to it) to:").arg(group.size())
                                                          : QString("Move it to:"),
                                         names, 0, false, &ok);
    if (!ok) return;
    std::vector<json> ops;
    std::string target;
    int index = int(names.indexOf(pick));
    if (index == names.size() - 1) {
      if (parts.empty()) parts.push_back({{"id", newPartId()}, {"name", "Part 1"}});
      target = newPartId();
      parts.push_back({{"id", target}, {"name", "Part " + std::to_string(parts.size() + 1)}});
      ops.push_back({{"op", "parts"}, {"value", parts}});
    } else {
      target = parts[index].value("id", "");
    }
    for (const auto& fid : group) ops.push_back({{"op", "set"}, {"id", fid}, {"path", "part"}, {"value", target}});
    report(edit(ops, "Move to part"));
  }
}
