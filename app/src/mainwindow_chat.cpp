// MainWindow: what the chat and the AI relay use: AI change display, repair requests, the
// selection as context, and screenshots.
#include "mainwindow.h"

#include <QPainter>

#include <cmath>
#include <functional>
#include <set>

#include "chatpanel.h"
#include "docops.h"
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
#include "updater.h"
#include "viewer.h"

using cad::json;

void MainWindow::showAiChange(const cad::Change& change, BuildPtr before) {
  aiChanged_.clear();
  QStringList added, modified;
  bool removed = false;
  for (size_t i = 0; i < change.ops.size(); ++i) {
    QString id = QString::fromStdString(change.ids[i]);
    std::string op = change.ops[i].value("op", "");
    if (!id.isEmpty()) aiChanged_.insert(id);
    if (op == "insert") added << id;
    else if (op == "delete") removed = true;
    else if (!id.isEmpty()) modified << id;
  }
  flash_ = {added, modified, before, true};
  if (removed) flash_.before = before;
  tree_->refresh(model_->doc(), model_->last(), aiChanged_);
}

void MainWindow::askAiToRepair(const QString& id) {
  if (id.isEmpty()) return;
  json feature;
  for (const auto& f : model_->doc().value("features", json::array()))
    if (f.value("id", "") == id.toStdString()) { feature = f; break; }
  if (feature.is_null()) return;
  QString error;
  if (BuildPtr build = model_->last()) {
    if (const cad::FeatureStatus* status = build->status(id.toStdString())) {
      error = QString::fromStdString(!status->message.empty() ? status->message : status->warning);
      if (!status->suggestion.empty()) error += "\nEngine suggestion: " + QString::fromStdString(status->suggestion);
    }
    if (error.isEmpty() && !build->error.isEmpty()) error = build->error;
  }
  if (error.isEmpty()) error = "The current preview does not build the user's intended geometry.";
  const QString prompt = QString(
      "Repair %1 while preserving my design intent. My requested feature JSON is:\n%2\n\nCurrent build error:\n%3\n\n"
      "Keep every user-entered value unchanged unless the requested geometry is impossible. Fix surrounding dependencies and broken references "
      "instead of reverting my change. Preserve permanent feature/entity IDs, global datum planes, and geometric selectors; never silently rebind "
      "a reference to unrelated geometry. Explain each repair. If the geometry is impossible, explain why and propose alternatives before changing "
      "any requested value.")
      .arg(ownerLabel(id), QString::fromStdString(feature.dump(2)), error);
  chat_->sendText(prompt);
  noteStatus("Asked AI to repair " + ownerLabel(id));
}

QString MainWindow::selectionContext() const {
  QStringList parts;
  BuildPtr b = model_->last();
  for (const Pick& p : viewer_->picks()) {
    if (p.kind == "mesh") { parts << ownerLabel(p.feature); continue; }
    if (p.kind == "body") {  // the whole body: an assembly part, or the one solid
      QString name;
      for (const auto& pt : model_->doc().value("parts", json::array()))
        if (QString::fromStdString(pt.value("id", "")) == p.feature) name = QString::fromStdString(pt.value("name", pt.value("id", "")));
      parts << (p.feature.isEmpty() ? QString("the whole body") : QString("the whole body of part \"%1\" [%2]").arg(name, p.feature));
      continue;
    }
    QString d = QString("%1 %2").arg(p.kind).arg(p.index);
    if (b && b->body && p.kind == "face") {
      const auto& fi = model_->kernelUnsafe().faces(b->body);  // caches are filled on the worker; read-only here
      if (p.index < int(fi.size())) {
        const cad::FaceInfo& f = fi[p.index];
        if (f.kind == cad::SurfaceKind::Plane) d += QString(" (plane, normal %1 %2 %3)").arg(f.normal.x, 0, 'g', 3).arg(f.normal.y, 0, 'g', 3).arg(f.normal.z, 0, 'g', 3);
        else if (f.radius > 0) d += QString(" (round, r %1)").arg(f.radius, 0, 'g', 4);
      }
    }
    if (!p.feature.isEmpty()) d += " of " + ownerLabel(p.feature);
    parts << d;
  }
  if (parts.isEmpty()) {
    for (const QString& id : tree_->selectedIds()) parts << ownerLabel(id);
  }
  return parts.join("; ");
}

json MainWindow::selectionJson() const {
  json out = json::array();
  for (const Pick& p : viewer_->picks()) out.push_back({{"kind", p.kind.toStdString()}, {"index", p.index}, {"feature", p.feature.toStdString()}});
  if (out.empty()) for (const QString& id : tree_->selectedIds()) out.push_back({{"kind", "feature"}, {"feature", id.toStdString()}});
  return out;
}

QImage MainWindow::screenshot() {
  QImage shot = grab().toImage();
  QRect r(viewer_->mapTo(this, QPoint(0, 0)), viewer_->size());
  QImage view = viewer_->grabView(int(r.width() * devicePixelRatioF()), int(r.height() * devicePixelRatioF()));
  if (!view.isNull()) {
    QPainter p(&shot);
    p.drawImage(QRectF(r.topLeft(), QSizeF(r.size())), view);
  }
  return shot;
}

QImage MainWindow::viewShot() {
  if (stageStack_->currentWidget() != viewArea_) return {};
  // Big enough to read, small enough to send: at most 1400 px wide.
  double scale = std::min(1.0, 1400.0 / std::max(1, viewer_->width()));
  return viewer_->grabView(int(viewer_->width() * scale), int(viewer_->height() * scale));
}
