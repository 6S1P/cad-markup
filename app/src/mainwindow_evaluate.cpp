// MainWindow: Evaluate tab: section view, draft / thickness / undercut analysis, mass properties,
// interference, What's wrong, lint and the flex test.
#include "mainwindow.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <cmath>
#include <functional>
#include <set>

#include "chatpanel.h"
#include "commandbar.h"
#include "docops.h"
#include "drawing.h"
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
#include "theme.h"
#include "updater.h"
#include "viewer.h"

using cad::json;

void MainWindow::applySection() {
  if (!secRef_) return;
  QString ref = secRef_->currentData().toString();
  if (ref == "face") {
    for (const Pick& p : viewer_->picks())  // a face selected now replaces the one in use
      if (p.kind == "face" && p.index >= 0) { secFace_ = p.index; break; }
  }
  if (!viewer_->setSectionPlane(ref, secFace_, secOffset_->value(), secRotX_->value(), secRotY_->value(), secFlip_->isChecked())) {
    noteStatus("Select a flat face for the section, then choose Selected face");
    secRef_->setCurrentIndex(0);
    viewer_->setSectionPlane("front", -1, secOffset_->value(), secRotX_->value(), secRotY_->value(), secFlip_->isChecked());
  }
  updateDepthHandle();
  updateSectionProps();
}

void MainWindow::updateSectionProps() {
  if (!secProps_ || !sectionAct_ || !sectionAct_->isChecked()) return;
  const auto sp = viewer_->sectionPlane();
  if (sp[3] == 0 && sp[4] == 0 && sp[5] == 0) return;
  const cad::Vec3 o{sp[0], sp[1], sp[2]}, n{sp[3], sp[4], sp[5]};
  model_->onKernel<json>([o, n](cad::Kernel& k, BuildPtr r) -> json {
    if (!r || !r->body) return json();
    try {
      const cad::MassProps m = k.sectionProps(r->body, o, n);
      return {{"area", m.area}, {"centroid", {m.centroid.x, m.centroid.y, m.centroid.z}}};
    } catch (const std::exception&) {
      return json();
    }
  }).then(this, [this](const json& j) {
    lastSectionProps_ = j;
    if (j.is_null()) { secProps_->clear(); return; }
    auto n = [](double v) { return QString::number(std::abs(v) < 5e-4 ? 0.0 : v, 'f', 2); };
    const double a = j["area"].get<double>();
    secProps_->setText(a <= 0 ? "Section: the plane misses the part"
                              : QString("Section area %1 mm²\nCenter %2, %3, %4").arg(n(a), n(j["centroid"][0].get<double>()), n(j["centroid"][1].get<double>()), n(j["centroid"][2].get<double>())));
    placeCorner();
  });
}

void MainWindow::toggleDraftAnalysis() {
  if (viewer_->draftAnalysis()) {
    viewer_->setDraftAnalysis(false);
    noteStatus("Draft analysis off");
    return;
  }
  // Pull direction: the selected flat face's normal, else +Z (Top).
  P3 pull{0, 0, 1};
  const BuildPtr b = model_->last();
  for (const Pick& p : viewer_->picks())
    if (p.kind == "face" && p.index >= 0 && b && b->body) {
      const auto& fs = model_->onKernel<cad::Vec3>([i = p.index](cad::Kernel& k, BuildPtr r) {
        const auto& all = k.faces(r->body);
        return i < int(all.size()) && all[i].kind == cad::SurfaceKind::Plane ? all[i].normal : cad::Vec3{};
      }).result();
      if (fs.x != 0 || fs.y != 0 || fs.z != 0) pull = {fs.x, fs.y, fs.z};
      break;
    }
  viewer_->setDraftAnalysis(true, pull, 1);
  const auto c = viewer_->draftCounts();
  noteStatus(QString("Draft analysis (pull %1, %2, %3; min 1°): %4 positive (green), %5 negative (red), %6 need draft (yellow). Click again to turn off")
                 .arg(pull[0]).arg(pull[1]).arg(pull[2]).arg(c[0]).arg(c[1]).arg(c[2]));
}

void MainWindow::massProperties(bool showDialog) {
  const BuildPtr b = model_->last();
  if (!b || (!b->body && b->parts.empty())) { noteStatus("Mass properties: build a solid first"); return; }
  // Each part's material, else the document's.
  const json& doc = model_->doc();
  const std::string docMaterial = doc.value("material", "");
  std::map<std::string, std::string> partMaterial;
  for (const auto& p : doc.value("parts", json::array())) partMaterial[p.value("id", "")] = p.value("material", "");
  model_->onKernel<json>([docMaterial, partMaterial](cad::Kernel& k, BuildPtr r) -> json {
    json rows = json::array();
    if (!r) return rows;
    auto row = [&](const std::string& id, const std::string& name, const cad::Shape& s, std::string material) {
      if (!s) return;
      if (material.empty()) material = docMaterial;
      const cad::MassProps m = k.massProps(s);
      const double rho = cad::densityOf(material) / 1000;  // g/mm³
      rows.push_back({{"id", id}, {"name", name}, {"material", material}, {"density", rho * 1000}, {"volume", m.volume}, {"area", m.area},
                      {"mass", rho * m.volume}, {"cog", {m.centroid.x, m.centroid.y, m.centroid.z}},
                      {"inertia", {m.inertia[0] * rho, m.inertia[1] * rho, m.inertia[2] * rho, m.inertia[3] * rho, m.inertia[4] * rho, m.inertia[5] * rho}},
                      {"principal", {m.principal[0] * rho, m.principal[1] * rho, m.principal[2] * rho}}});
    };
    try {
      bool any = false;
      for (const auto& p : r->parts)
        if (!p.skeleton && p.shape) { row(p.id, p.name, p.shape, partMaterial.count(p.id) ? partMaterial.at(p.id) : ""); any = true; }
      if (!any) row("", "Body", r->body, "");
    } catch (const std::exception&) {
    }
    return rows;
  }).then(this, [this, showDialog](const json& rows) {
    // The total: mass-weighted center of gravity (or volume-weighted while there is no material).
    double mass = 0, vol = 0, area = 0;
    std::array<double, 3> cog{0, 0, 0};
    bool haveMass = !rows.empty();
    for (const auto& r : rows) haveMass = haveMass && r.value("mass", 0.0) > 0;
    for (const auto& r : rows) {
      const double w = haveMass ? r.value("mass", 0.0) : r.value("volume", 0.0);
      mass += r.value("mass", 0.0);
      vol += r.value("volume", 0.0);
      area += r.value("area", 0.0);
      for (int i = 0; i < 3; ++i) cog[i] += w * r["cog"][i].get<double>();
    }
    const double wsum = haveMass ? mass : vol;
    if (wsum > 0) for (double& c : cog) c /= wsum;
    lastMass_ = {{"rows", rows}, {"mass", mass}, {"volume", vol}, {"area", area}, {"cog", {cog[0], cog[1], cog[2]}}, {"hasMaterial", haveMass}};
    auto n = [](double v, int d = 2) { return QString::number(std::abs(v) < 5e-7 ? 0.0 : v, 'f', d); };
    noteStatus(haveMass ? QString("Mass %1 g · volume %2 mm³").arg(n(mass), n(vol)) : QString("Volume %1 mm³ · set a material for the mass").arg(n(vol)));
    if (!showDialog) return;
    auto* d = new QDialog(this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle("Mass Properties");
    d->resize(680, 420);
    auto* lay = new QVBoxLayout(d);
    auto* top = new QHBoxLayout;
    top->addWidget(new QLabel("Material:", d));
    auto* mat = new QComboBox(d);
    mat->addItem("(none)");
    for (const auto& m : cad::materials()) mat->addItem(QString("%1  (%2 g/cm³)").arg(m.name).arg(m.density), QString(m.name));
    const QString cur = QString::fromStdString(model_->doc().value("material", ""));
    for (int i = 1; i < mat->count(); ++i) if (mat->itemData(i).toString() == cur) mat->setCurrentIndex(i);
    top->addWidget(mat, 1);
    lay->addLayout(top);
    connect(mat, &QComboBox::activated, d, [this, d, mat](int i) {
      const json v = i <= 0 ? json() : json(mat->itemData(i).toString().toStdString());
      edit({{{"op", "meta"}, {"key", "material"}, {"value", v}}}, "Material " + (i <= 0 ? QString("none") : mat->itemData(i).toString()));
      d->close();
      QTimer::singleShot(300, this, [this] { massProperties(true); });  // after the rebuild
    });
    auto* summary = new QLabel(d);
    summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QString s = haveMass ? QString("<b>Mass</b> %1 g<br>").arg(n(mass)) : QString("<b>Mass</b>: choose a material<br>");
    s += QString("<b>Volume</b> %1 mm³ &nbsp; <b>Surface area</b> %2 mm²<br>").arg(n(vol), n(area));
    s += QString("<b>Center of %1</b> X %2 &nbsp; Y %3 &nbsp; Z %4 mm").arg(haveMass ? "gravity" : "volume", n(cog[0]), n(cog[1]), n(cog[2]));
    if (rows.size() == 1 && haveMass) {
      const auto& I = rows[0]["inertia"];
      const auto& P = rows[0]["principal"];
      s += QString("<br><b>Moments of inertia</b> at the center of gravity (g·mm²):<br>Ixx %1 &nbsp; Iyy %2 &nbsp; Izz %3<br>Ixy %4 &nbsp; Ixz %5 &nbsp; Iyz %6<br><b>Principal</b> %7 &nbsp; %8 &nbsp; %9")
               .arg(n(I[0].get<double>(), 1), n(I[1].get<double>(), 1), n(I[2].get<double>(), 1), n(I[3].get<double>(), 1), n(I[4].get<double>(), 1), n(I[5].get<double>(), 1))
               .arg(n(P[0].get<double>(), 1), n(P[1].get<double>(), 1), n(P[2].get<double>(), 1));
    }
    summary->setText(s);
    lay->addWidget(summary);
    if (rows.size() > 1) {
      auto* list = new QTreeWidget(d);
      list->setHeaderLabels({"Part", "Material", "Mass (g)", "Volume (mm³)", "Center of gravity (mm)"});
      list->setRootIsDecorated(false);
      for (const auto& r : rows) {
        auto* it = new QTreeWidgetItem(list);
        it->setText(0, QString::fromStdString(r.value("name", "")));
        it->setText(1, QString::fromStdString(r.value("material", "")));
        it->setText(2, r.value("mass", 0.0) > 0 ? n(r["mass"].get<double>()) : "-");
        it->setText(3, n(r.value("volume", 0.0)));
        it->setText(4, QString("%1, %2, %3").arg(n(r["cog"][0].get<double>()), n(r["cog"][1].get<double>()), n(r["cog"][2].get<double>())));
      }
      for (int c = 0; c < 5; ++c) list->resizeColumnToContents(c);
      lay->addWidget(list, 1);
      lay->addWidget(new QLabel("A part's own \"material\" wins over the document's.", d));
    } else {
      lay->addStretch(1);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, d);
    connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
    lay->addWidget(buttons);
    d->show();
  });
}

void MainWindow::checkInterference(bool showDialog) {
  const BuildPtr b = model_->last();
  if (!b || b->parts.size() < 2) { noteStatus("Interference detection needs an assembly: two or more parts"); return; }
  noteStatus("Checking interference…");
  model_->onKernel<json>([](cad::Kernel& k, BuildPtr r) -> json {
    json out = json::array();
    if (!r) return out;
    cad::RebuildResult view;
    view.parts = r->parts;
    std::map<std::pair<std::string, std::string>, double> overlap;
    for (const auto& o : cad::partOverlaps(k, view)) overlap[{o.a, o.b}] = o.volume;
    for (size_t i = 0; i < r->parts.size(); ++i)
      for (size_t j = i + 1; j < r->parts.size(); ++j) {
        const auto& a = r->parts[i];
        const auto& c = r->parts[j];
        if (!a.shape || !c.shape || a.skeleton || c.skeleton) continue;
        json row = {{"a", a.id}, {"b", c.id}, {"aName", a.name}, {"bName", c.name}};
        const auto it = overlap.find({a.id, c.id});
        row["overlap"] = it == overlap.end() ? 0.0 : it->second;
        try { row["clearance"] = it == overlap.end() ? k.minDistance(a.shape, c.shape) : 0.0; } catch (const std::exception&) { row["clearance"] = json(); }
        out.push_back(row);
      }
    return out;
  }).then(this, [this, showDialog](const json& rows) {
    lastInterference_ = rows;
    int clashes = 0;
    for (const auto& r : rows) clashes += r.value("overlap", 0.0) > 0;
    noteStatus(clashes ? QString("Interference: %1 pair(s) of parts overlap").arg(clashes) : "No interference: no parts overlap");
    if (!showDialog) return;
    auto* d = new QDialog(this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle("Interference Detection");
    d->resize(560, 300);
    auto* lay = new QVBoxLayout(d);
    lay->addWidget(new QLabel(clashes ? QString("%1 interference(s). Red rows overlap; the rest show their clearance.").arg(clashes)
                                      : "No interferences. Clearance between each two parts:", d));
    auto* list = new QTreeWidget(d);
    list->setHeaderLabels({"Part", "Part", "Overlap (mm³)", "Clearance (mm)"});
    list->setRootIsDecorated(false);
    for (const auto& r : rows) {
      auto* it = new QTreeWidgetItem(list);
      it->setText(0, QString::fromStdString(r.value("aName", "")));
      it->setText(1, QString::fromStdString(r.value("bName", "")));
      const double o = r.value("overlap", 0.0);
      it->setText(2, o > 0 ? QString::number(o, 'f', 3) : "-");
      it->setText(3, r["clearance"].is_number() ? QString::number(r["clearance"].get<double>(), 'f', 3) : "-");
      if (o > 0) for (int c = 0; c < 4; ++c) it->setForeground(c, theme::t().danger);
    }
    for (int c = 0; c < 4; ++c) list->resizeColumnToContents(c);
    lay->addWidget(list, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, d);
    connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
    lay->addWidget(buttons);
    d->show();
  });
}

void MainWindow::thicknessAnalysis(double minT) {
  if (viewer_->faceColorCount() && lastAnalysis_.value("kind", "") == "thickness") {
    viewer_->setFaceColors({});
    lastAnalysis_ = json();
    showLegend({});
    noteStatus("Thickness analysis off");
    return;
  }
  lastAnalysis_ = json();
  model_->onKernel<std::vector<double>>([](cad::Kernel& k, BuildPtr r) {
    return r && r->body ? k.faceThickness(r->body) : std::vector<double>();
  }).then(this, [this, minT](const std::vector<double>& t) {
    QHash<int, QColor> colors;
    int thin = 0, close = 0, ok = 0;
    double least = 1e300;
    for (size_t i = 0; i < t.size(); ++i) {
      if (t[i] < 0) continue;
      least = std::min(least, t[i]);
      if (t[i] < minT) { colors[int(i)] = QColor(225, 70, 60); ++thin; }
      else if (t[i] < 2 * minT) { colors[int(i)] = QColor(245, 205, 60); ++close; }
      else { colors[int(i)] = QColor(80, 180, 105); ++ok; }
    }
    viewer_->setFaceColors(colors);
    showLegend({{QColor(225, 70, 60), QString("under %1 mm (%2 faces)").arg(minT).arg(thin)},
                {QColor(245, 205, 60), QString("%1 to %2 mm (%3)").arg(minT).arg(2 * minT).arg(close)},
                {QColor(80, 180, 105), QString("%1 mm or more (%2)").arg(2 * minT).arg(ok)}});
    lastAnalysis_ = {{"kind", "thickness"}, {"thin", thin}, {"near", close}, {"ok", ok}, {"min", least < 1e300 ? least : 0}};
    noteStatus(QString("Thickness analysis: %1 faces under %2 mm (red), %3 under %4 mm (yellow), %5 thicker; thinnest %6 mm. Click again to turn off")
                   .arg(thin).arg(minT).arg(close).arg(2 * minT).arg(ok).arg(least < 1e300 ? least : 0, 0, 'f', 2));
  });
}

void MainWindow::undercutAnalysis(cad::Vec3 given) {
  if (viewer_->faceColorCount() && lastAnalysis_.value("kind", "") == "undercut") {
    viewer_->setFaceColors({});
    lastAnalysis_ = json();
    showLegend({});
    noteStatus("Undercut analysis off");
    return;
  }
  lastAnalysis_ = json();
  int face = -1;
  for (const Pick& p : viewer_->picks())
    if (p.kind == "face" && p.index >= 0) { face = p.index; break; }
  model_->onKernel<std::pair<cad::Vec3, std::vector<int>>>([face, given](cad::Kernel& k, BuildPtr r) {
    cad::Vec3 pull{0, 0, 1};
    if (!r || !r->body) return std::make_pair(pull, std::vector<int>());
    const auto& all = k.faces(r->body);
    if (dot(given, given) > 0) pull = given;
    else if (face >= 0 && face < int(all.size()) && all[size_t(face)].kind == cad::SurfaceKind::Plane) pull = all[size_t(face)].normal;
    return std::make_pair(pull, k.undercutFaces(r->body, pull));
  }).then(this, [this](const std::pair<cad::Vec3, std::vector<int>>& got) {
    QHash<int, QColor> colors;
    int trapped = 0;
    for (size_t i = 0; i < got.second.size(); ++i)
      if (got.second[i]) { colors[int(i)] = QColor(225, 70, 60); ++trapped; }
    viewer_->setFaceColors(colors);
    showLegend({{QColor(225, 70, 60), QString("trapped: %1 faces").arg(trapped)},
                {QColor(160, 160, 165), QString("pulls out along (%1, %2, %3)").arg(got.first.x).arg(got.first.y).arg(got.first.z)}});
    lastAnalysis_ = {{"kind", "undercut"}, {"trapped", trapped}, {"pull", {got.first.x, got.first.y, got.first.z}}};
    noteStatus(QString("Undercut analysis (pull %1, %2, %3): %4 faces trapped (red)%5")
                   .arg(got.first.x).arg(got.first.y).arg(got.first.z).arg(trapped).arg(trapped ? "" : ": none, the part pulls out cleanly"));
  });
}

void MainWindow::showLegend(const QList<QPair<QColor, QString>>& rows) {
  if (!legend_) {
    legend_ = new QLabel(viewer_);
    legend_->setAttribute(Qt::WA_TransparentForMouseEvents);
    legend_->setStyleSheet("background: rgba(255,255,255,220); border: 1px solid #ccc; border-radius: 4px; padding: 6px; color: #222;");
  }
  if (rows.isEmpty()) { legend_->hide(); return; }
  QString html;
  for (const auto& r : rows)
    html += QString("<div><span style='color:%1; font-size:14px'>&#9632;</span> %2</div>").arg(r.first.name(), r.second.toHtmlEscaped());
  legend_->setText(html);
  legend_->adjustSize();
  legend_->move(12, 12);
  legend_->show();
  legend_->raise();
}

json MainWindow::whatsWrongItems() const {
  json items = json::array();
  const BuildPtr r = model_->last();
  if (!r) return items;
  if (!r->error.isEmpty()) items.push_back({{"kind", "error"}, {"feature", ""}, {"name", "Document"}, {"message", r->error.toStdString()}, {"fix", ""}});
  std::map<std::string, std::string> names;
  for (const auto& f : model_->doc().value("features", json::array())) names[f.value("id", "")] = f.value("name", f.value("id", ""));
  for (const auto& pr : r->parts)
    if (!pr.error.empty()) items.push_back({{"kind", "error"}, {"feature", ""}, {"name", pr.name.empty() ? pr.id : pr.name}, {"message", pr.error}, {"fix", "fix or remove the part's placement / mates"}});
  for (const auto& s : r->features) {
    const bool error = s.status == "error";
    if (!error && s.warning.empty()) continue;
    items.push_back({{"kind", error ? "error" : "warning"}, {"feature", s.id}, {"name", names.count(s.id) && !names[s.id].empty() ? names[s.id] : s.id},
                     {"message", error ? s.message : s.warning}, {"fix", error ? s.suggestion : ""}});
  }
  return items;
}

void MainWindow::showWhatsWrong() {
  const json items = whatsWrongItems();
  auto* d = new QDialog(this);
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle("What's Wrong");
  d->resize(720, 360);
  auto* lay = new QVBoxLayout(d);
  lay->addWidget(new QLabel(items.empty() ? "No rebuild errors or warnings." : "Double-click a row to edit that feature.", d));
  auto* list = new QTreeWidget(d);
  list->setHeaderLabels({"Type", "Feature", "Description", "How to fix"});
  list->setRootIsDecorated(false);
  list->setWordWrap(true);
  for (const auto& i : items) {
    auto* it = new QTreeWidgetItem(list);
    const bool error = i.value("kind", "") == "error";
    it->setText(0, error ? "Error" : "Warning");
    it->setIcon(0, theme::icon(error ? "error" : "warning", error ? theme::t().danger : QColor("#e0a800")));
    it->setText(1, QString::fromStdString(i.value("name", "")));
    it->setText(2, QString::fromStdString(i.value("message", "")));
    it->setText(3, QString::fromStdString(i.value("fix", "")));
    it->setToolTip(2, it->text(2));
    it->setData(0, Qt::UserRole, QString::fromStdString(i.value("feature", "")));
  }
  list->setColumnWidth(0, 80);
  list->setColumnWidth(1, 120);
  list->setColumnWidth(2, 300);
  connect(list, &QTreeWidget::itemDoubleClicked, this, [this, d](QTreeWidgetItem* it) {
    const QString id = it->data(0, Qt::UserRole).toString();
    if (id.isEmpty()) return;
    tree_->selectIds({id});
    openEditFeature(id);
    d->close();
  });
  lay->addWidget(list, 1);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, d);
  connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
  lay->addWidget(buttons);
  d->show();
}

void MainWindow::showLint() {
  std::vector<cad::LintIssue> issues;
  try {
    issues = cad::lintDocument(cad::parseDocument(model_->doc().dump()));
  } catch (const std::exception& e) {
    QMessageBox::warning(this, "Check model", e.what());
    return;
  }
  QDialog d(this);
  d.setWindowTitle("Check model");
  d.resize(620, 380);
  auto* lay = new QVBoxLayout(&d);
  auto* head = new QLabel(issues.empty() ? "No issues: the model follows good modeling practice."
                                         : QString("%1 hint(s). Double-click one to select its feature.").arg(issues.size()), &d);
  lay->addWidget(head);
  auto* list = new QListWidget(&d);
  list->setWordWrap(true);
  for (const auto& i : issues) {
    auto* it = new QListWidgetItem(QString::fromStdString("[" + i.rule + "] " + i.message), list);
    it->setData(Qt::UserRole, QString::fromStdString(i.feature));
  }
  connect(list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* it) {
    const QString id = it->data(Qt::UserRole).toString();
    if (!id.isEmpty()) tree_->selectIds({id});
  });
  lay->addWidget(list, 1);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &d);
  connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
  lay->addWidget(buttons);
  d.exec();
}

// Flex Test: every plain parameter to ±20 %, on the build thread; the report in a dialog.
void MainWindow::runFlexTest() {
  noteStatus("Flex test: rebuilding at each parameter's ends…");
  const std::string text = model_->doc().dump();
  model_->onKernel<QString>([text](cad::Kernel& k, BuildPtr) -> QString {
    try {
      cad::Document doc = cad::parseDocument(text);
      const cad::json report = cad::flexJson(cad::flexTest(k, doc, {}));
      QStringList lines;
      lines << (report.value("ok", false) ? "Every parameter can move ±20 % without breaking the model."
                                          : "Some parameter ends break the model:");
      for (const auto& c : report.value("cases", cad::json::array())) {
        if (c.value("ok", true)) continue;
        QString line = QString::fromStdString(c.value("parameter", "")) + " = " + QString::number(c.value("value", 0.0));
        if (c.contains("failed")) line += " · fails: " + QString::fromStdString(c["failed"].dump());
        if (c.contains("overlaps")) line += " · overlaps: " + QString::fromStdString(c["overlaps"].dump());
        lines << line;
      }
      return lines.join("\n");
    } catch (const std::exception& e) {
      return QString("Flex test failed: ") + e.what();
    }
  }).then(this, [this](const QString& result) {
    noteStatus("Flex test done");
    QMessageBox::information(this, "Flex test", result);
  });
}
