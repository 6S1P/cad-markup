#include "mainwindow.h"
#include "viewer.h"
#include "plateassembly.h"
#include "transient.h"
#include <QSlider>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <cmath>

using cad::json;
using namespace cad::fea;
namespace {
constexpr auto carbon = "Carbon fiber (quasi-isotropic)";
constexpr double springRate = 20;  // N/mm at the pointer
QString number(double v) {
  return QString::number(v, 'f', v < 10 ? 2 : 1);
}

Point project(const Plane& plane, const P3& p) {
  return plane.project({p[0], p[1], p[2]});
}

bool usable(const Field& field) {
  return field.converged && !field.strain.empty() && *std::max_element(field.strain.begin(), field.strain.end()) <= 0.05;
}

using Poses = std::map<std::string, cad::Frame>;

Poses between(const Poses& start, const Poses& end, double t) {
  if (t >= 1) return end;
  Poses poses = start;
  for (const auto& [id, b] : end) {
    const auto& a = start.at(id);
    auto& f = poses.at(id);
    f.origin = a.origin * (1-t) + b.origin * t;
    f.xdir = cad::normalized(a.xdir * (1-t) + b.xdir * t);
    f.normal = cad::normalized(cad::cross(f.xdir, a.ydir * (1-t) + b.ydir * t));
    f.ydir = cad::cross(f.normal, f.xdir);
  }
  return poses;
}

struct Sample {
  Poses poses;
  Field field;
};

struct Solve {
  Poses frames;
  std::vector<Grip> grips;
  std::shared_ptr<Sample> last;
  double fraction = 0, increment = 1, maxIncrement = 1, peak = 0;
  double friction = 0, limit = 0;
  bool reset = false;
};

struct InitialPlate {
  Study study;
  Field field;
};
}  // namespace

void MainWindow::partMaterial(const QString& part) {
  json parts = model_->doc().value("parts", json::array());
  for (auto& p : parts)
    if (p.value("id", "") == part.toStdString()) {
      QDialog dialog(this);
      dialog.setWindowTitle("Part material · " + part);
      auto* form = new QFormLayout(&dialog);
      auto* name = new QComboBox;
      name->addItem("Use document material", QString());
      for (const auto& m : cad::materials()) name->addItem(QString::fromUtf8(m.name), QString::fromUtf8(m.name));
      const auto old = QString::fromStdString(p.value("material", ""));
      if (!old.isEmpty() && name->findData(old) < 0) name->addItem(old, old);
      name->setCurrentIndex(std::max(0, name->findData(old)));
      auto* density = new QLabel;
      auto* young = new QDoubleSpinBox;
      young->setRange(0, 10000000);
      young->setSuffix(" MPa");
      young->setSpecialValueText("Unspecified");
      auto* poisson = new QDoubleSpinBox;
      poisson->setRange(-0.99, 0.499);
      poisson->setDecimals(3);
      poisson->setSingleStep(0.01);
      form->addRow("Material", name);
      form->addRow("Density", density);
      form->addRow("Young’s modulus", young);
      form->addRow("Poisson’s ratio", poisson);
      form->addRow(new QLabel("Carbon defaults are estimates for in-plane loading.\nEnter measured values for your laminate."));
      auto update = [&] {
        const QString chosen = name->currentData().toString();
        const bool preset = chosen == carbon;
        const double rho = cad::densityOf(chosen.toStdString());
        density->setText(rho ? number(rho) + " g/cm³" : "—");
        young->setEnabled(!chosen.isEmpty());
        poisson->setEnabled(!chosen.isEmpty());
        const json e = chosen == old && p.contains("elastic") && p["elastic"].is_object() ? p["elastic"] : json::object();
        young->setValue(e.value("youngMPa", preset ? 50000. : 0.));
        poisson->setValue(e.value("poisson", 0.3));
      };
      connect(name, &QComboBox::currentIndexChanged, &dialog, update);
      update();
      auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
      connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
      connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
      form->addRow(buttons);
      const auto version = model_->version();
      if (!dialog.exec()) return;
      if (model_->version() != version) {
        noteStatus("The assembly changed. Reopen Material.");
        return;
      }
      auto value = name->currentData().toString().toStdString();
      if (value.empty())
        p.erase("material");
      else
        p["material"] = value;
      if (young->value() && !value.empty())
        p["elastic"] = {{"youngMPa", young->value()}, {"poisson", poisson->value()}};
      else
        p.erase("elastic");
      auto error = edit({{{"op", "parts"}, {"value", parts}}}, "Material · " + part);
      if (!error.isEmpty()) noteStatus(error);
      return;
    }
}

struct MainWindow::PhysicsSession {
  QString id, material, issue;
  double young = 0, poisson = 0, peak = 0;
  Study study;
  std::map<std::string, cad::Frame> poses;
  Field field;
  std::vector<Grip> grips;
  // Only converged final positions enter poses and field. Render samples
  // can lag them by one interval and never feed the next contact solve.
  std::shared_ptr<Solve> work;
  std::optional<std::vector<Grip>> pendingGrip;
  std::shared_ptr<Sample> from, target, shown;
  std::set<std::string> moving;
  QTimer* timer = nullptr;
  QElapsedTimer interval, blend;
  int duration = 48;
  json metrics;
  int active = -1;
  Point start;
  QFrame* panel = nullptr;
  QLabel *summary = nullptr, *legend = nullptr, *midpoint = nullptr, *maximum = nullptr, *message = nullptr;
  QComboBox *mode = nullptr, *quantity = nullptr;
  QCheckBox *hold = nullptr, *sync = nullptr;
  QPushButton *release = nullptr, *focus = nullptr, *latch = nullptr, *reset = nullptr;
  QDoubleSpinBox *limit = nullptr, *friction = nullptr;
  bool ready() const { return panel != nullptr; }
  Plane plane() const { return placed(study.local, poses.at(study.part)); }

  bool solve(const std::vector<Grip>& targets, bool initialize = false) {
    try {
      auto stops = study.stops(poses);
      auto next = initialize ? study.plate->bend({}, stops)
                             : study.plate->bend(targets, stops, &field, friction->value(), &stops);
      if (!usable(next)) {
        issue = next.converged ? "Beyond small strain · last valid pose" : "Contact unresolved · last valid pose";
        return false;
      }
      field = std::move(next);
      grips = targets;
      issue.clear();
      return true;
    } catch (const std::exception& e) {
      issue = QString::fromUtf8(e.what());
      return false;
    }
  }
};

void MainWindow::beginPhysics(const QString& part) {
  auto b = model_->last();
  if (!b || model_->busy() || b->version != model_->version() || dragBusy_) {
    noteStatus("Wait for the assembly to settle before starting Live FEA.");
    return;
  }
  if (part.isEmpty() || b->parts.size() < 2) {
    noteStatus("Select one plate in the assembly tree.");
    return;
  }
  auto s = std::make_shared<PhysicsSession>();
  s->id = part;
  const auto doc = model_->doc();
  for (const auto& p : doc.value("parts", json::array()))
    if (p.value("id", "") == part.toStdString()) {
      s->material = QString::fromStdString(p.value("material", ""));
      if (p.contains("elastic") && p["elastic"].is_object()) {
        const auto& e = p["elastic"];
        if (e.contains("youngMPa") && e["youngMPa"].is_number()) s->young = e["youngMPa"];
        if (e.contains("poisson") && e["poisson"].is_number())
          s->poisson = e["poisson"];
        else
          s->young = 0;
      }
    }
  if (s->material.isEmpty() || !(s->young > 0)) {
    noteStatus("Right-click " + part + " → Material… and set its elastic properties first.");
    return;
  }
  endPhysics();
  physics_ = s;
  setTool("select");
  viewer_->clearPicks();
  noteStatus("Meshing " + part + " for in-plane FEA…");
  const auto version = b->version;
  model_
      ->onKernel<std::shared_ptr<InitialPlate>>([doc, part, E = s->young, nu = s->poisson](cad::Kernel& k, BuildPtr r) {
        auto start = [&](double pitch) {
          auto study = prepare(k, r->parts, doc, part.toStdString(), E, nu, pitch);
          auto field = study.plate->bend({}, study.stops(study.rest));
          return std::make_shared<InitialPlate>(InitialPlate{std::move(study), std::move(field)});
        };
        auto initial = start(0);
        // A coarse rim can pick opposing normals inside a narrow stop.
        // Retry once on the worker, retaining the same supports and stops.
        if (!initial->field.converged) {
          try {
            auto finer = start(0.8 * initial->study.plate->section().pitch);
            if (usable(finer->field) && finer->field.contacts) return finer;
          } catch (const std::invalid_argument&) {
            // Refinement may exceed the mesh budget. Keep manual stop selection.
          }
        }
        return initial;
      })
      .then(this,
            [this, s, version](std::shared_ptr<InitialPlate> initial) {
              if (physics_ != s) return;
              if (model_->version() != version) {
                endPhysics();
                return;
              }
              s->study = std::move(initial->study);
              s->field = std::move(initial->field);
              s->poses = s->study.rest;
              for (auto it = dragFrames_.cbegin(); it != dragFrames_.cend(); ++it) s->poses[it.key().toStdString()] = it.value();
              auto* panel = s->panel = new QFrame(viewer_);
              panel->setObjectName("platePreview");
              panel->setStyleSheet(
                  "#platePreview{background:#182532;border:1px solid #536877;border-radius:7px;}"
                  "QLabel,QCheckBox{color:#f4f8ff;background:transparent;font-size:12px;}"
                  "QComboBox,QPushButton{background:#2b4054;color:white;border:1px solid #506477;"
                  "border-radius:4px;padding:4px;font-size:12px;} QPushButton:hover{background:#415f79;}");
              auto* layout = new QVBoxLayout(panel);
              layout->setSpacing(6);
              auto row = [&](QWidget* a, QWidget* b) {
                auto* line = new QHBoxLayout;
                line->addWidget(a, 1);
                line->addWidget(b);
                layout->addLayout(line);
              };
              auto* close = new QPushButton("Exit");
              row(new QLabel("<b>Nonlinear FEA</b> · estimate"), close);
              connect(close, &QPushButton::clicked, this, &MainWindow::endPhysics);
              auto* info = new QLabel(s->id + "  ·  " + number(s->study.local.thickness) + " mm\n" + s->material);
              info->setTextFormat(Qt::PlainText);
              info->setToolTip(QString("E %1 MPa · ν %2\n%3 elements · %4 mm mesh\nStop allowance %5 mm")
                                   .arg(s->young)
                                   .arg(s->poisson)
                                   .arg(s->study.plate->section().triangles.size())
                                   .arg(number(s->study.plate->section().pitch))
                                   .arg(number(0.3 * s->study.plate->section().pitch)));
              layout->addWidget(info);
              s->timer = new QTimer(panel);
              s->timer->setTimerType(Qt::PreciseTimer);
              s->timer->setInterval(16);
              connect(s->timer, &QTimer::timeout, panel, [this, s] {
                if (physics_ == s) paintPhysics();
              });
              s->mode = new QComboBox;
              s->mode->addItems({"Position", "Spring drag"});
              s->mode->setToolTip("Position prescribes the grab point. Spring uses 20 N/mm and limits the drive at contact.");
              s->focus = new QPushButton("Face on");
              row(s->mode, s->focus);
              s->friction = new QDoubleSpinBox;
              s->friction->setRange(0, 2);
              s->friction->setSingleStep(0.05);
              s->friction->setToolTip("Sliding friction coefficient between plate and stops. Zero is frictionless. "
                                      "Applies on the next motion. Reset to repeat the path.");
              row(new QLabel("Friction μ"), s->friction);
              s->limit = new QDoubleSpinBox;
              s->limit->setRange(1, 100000);
              s->limit->setDecimals(0);
              s->limit->setValue(100);
              s->limit->setPrefix("Stop limit   ");
              s->limit->setSuffix(" N");
              s->limit->setToolTip("Preview limit on total normal reaction during spring-driven assembly motion.");
              s->limit->hide();
              layout->addWidget(s->limit);
              connect(s->mode, &QComboBox::currentIndexChanged, panel, [this, s](int index) {
                if (physics_ != s) return;
                s->limit->setVisible(index == 1);
                displayPhysics();
              });
              connect(s->focus, &QPushButton::clicked, viewer_, &Viewer::focusPlate);
              s->quantity = new QComboBox;
              s->quantity->addItems({"von Mises stress", "Principal strain |max|", "Displacement"});
              auto* stops = new QPushButton("Stops");
              auto* menu = new QMenu(stops);
              stops->setMenu(menu);
              row(s->quantity, stops);
              for (auto& stop : s->study.obstacles) {
                auto* a = menu->addAction(QString::fromStdString(stop.id));
                a->setCheckable(true);
                a->setChecked(stop.enabled);
                connect(a, &QAction::toggled, panel, [this, &stop, a, s](bool enabled) {
                  if (physics_ != s) return;
                  if (s->work || dragBusy_) {
                    QSignalBlocker block(a);
                    a->setChecked(!enabled);
                    return;
                  }
                  stop.enabled = enabled;
                  if (!s->solve(s->grips)) {
                    QSignalBlocker block(a);
                    a->setChecked(stop.enabled = !enabled);
                  }
                  displayPhysics();
                });
              }
              stops->setEnabled(!menu->isEmpty());
              connect(s->quantity, &QComboBox::currentIndexChanged, panel, [this] { displayPhysics(); });
              auto* bar = new QFrame;
              bar->setFixedHeight(9);
              bar->setStyleSheet(
                  "background:qlineargradient(x1:0,y1:0,x2:1,y2:0,stop:0 #1a4df2,stop:0.25 #00d6ff,"
                  "stop:0.5 #17d473,stop:0.75 #ffd91a,stop:1 #ff261a);border-radius:3px;");
              layout->addWidget(bar);
              auto* ticks = new QHBoxLayout;
              ticks->setSpacing(0);
              ticks->addWidget(new QLabel("0"), 1);
              ticks->addWidget(s->midpoint = new QLabel, 1);
              ticks->addWidget(s->maximum = new QLabel, 1);
              s->midpoint->setAlignment(Qt::AlignCenter);
              s->maximum->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
              layout->addLayout(ticks);
              layout->addWidget(s->legend = new QLabel);
              layout->addWidget(s->summary = new QLabel);
              s->hold = new QCheckBox("Hold on release");
              s->release = new QPushButton("Release all");
              row(s->hold, s->release);
              s->latch = new QPushButton("Assume latched");
              s->latch->setCheckable(true);
              s->latch->setToolTip(
                  "Optional ideal catch at this pose. Blocks assembly dragging until all contacts clear. "
                  "This does not establish physical retention.");
              s->latch->setStyleSheet("QPushButton:checked{background:#9d521d;}");
              s->reset = new QPushButton("Reset");
              row(s->latch, s->reset);
              connect(s->latch, &QPushButton::clicked, panel, [this, s](bool active) {
                if (physics_ != s) return;
                if (active) s->hold->setChecked(true);
                displayPhysics();
              });
              connect(s->reset, &QPushButton::clicked, panel, [this, s] {
                if (physics_ != s) return;
                // Invalidate any in-flight result before queuing a fresh preload.
                // onKernel serializes access to the plate's sparse factorization.
                dragPending_.reset();
                dragDoc_.reset();
                dragActive_ = false;
                s->active = -1;
                s->pendingGrip.reset();
                s->timer->stop();
                s->work = std::make_shared<Solve>();
                s->work->reset = true;
                solvePhysicsStep();
              });
              if (!s->study.linkedHinges.empty()) {
                s->sync = new QCheckBox(QString("Match %1 hinge turns").arg(s->study.linkedHinges.size()));
                s->sync->setChecked(true);
                s->sync->setToolTip("Prefer the same rotation for hinges connected by copies of the same link.");
                layout->addWidget(s->sync);
              }
              connect(s->release, &QPushButton::clicked, panel, [this, s] {
                if (physics_ != s) return;
                s->active = -1;
                if (s->work && s->work->reset) return;
                s->pendingGrip.emplace();
                if (!dragBusy_) solvePhysicsStep();
              });
              s->message = new QLabel;
              s->message->setStyleSheet("color:#ffcf85");
              s->message->setWordWrap(true);
              s->message->setFixedWidth(211);
              layout->addWidget(s->message);
              panel->move(12, 12);
              const bool loaded = dragFrames_.isEmpty() ? usable(s->field) : s->solve({}, true);
              if (!loaded) {
                // Let the user remove interfering geometry even when the initial set fails.
                for (auto& stop : s->study.obstacles) stop.enabled = false;
                for (auto* action : menu->actions()) {
                  QSignalBlocker block(action);
                  action->setChecked(false);
                }
                s->field = s->study.plate->load({});
                s->issue = "Initial interference · choose Stops";
              }
              displayPhysics();
              panel->show();
              panel->raise();
              noteStatus("Drag the colored plate or an assembly arm. Orange outlines show the active stops.");
            })
      .onFailed(this,
                [this, s](const std::exception& ex) {
                  if (physics_ == s) {
                    endPhysics();
                    noteStatus("Live FEA · " + QString::fromUtf8(ex.what()));
                  }
                })
      .onFailed(this, [this, s] {
        if (physics_ == s) {
          endPhysics();
          noteStatus("Could not prepare this plate.");
        }
      });
}

struct MainWindow::DynamicSession {
  std::atomic<bool> cancel{false};
  QFrame* panel=nullptr;
  QTimer* timer=nullptr;
  QSlider* slider=nullptr;
  QLabel* readout=nullptr;
  QPushButton* play=nullptr;
  std::shared_ptr<Replay> replay;
  json excitation;
  double scale=0.001;
};

void MainWindow::beginDynamic() {
  auto b=model_->last();
  if(!b || model_->busy() || !b->ok() || b->version!=model_->version() || motionTimer_ || dragBusy_ || !dragFrames_.isEmpty()) {
    noteStatus("Start from a rebuilt assembly at its saved pose.");
    return;
  }
  auto doc=model_->doc();
  if(dynamic_) {
    if(!dynamic_->excitation.is_object()) return;
    doc["design"]["fea"]=dynamic_->excitation;
    closeDynamic();
  }
  auto s=dynamic_=std::make_shared<DynamicSession>();
  setTool("select");
  viewer_->clearPicks();
  auto* panel=s->panel=new QFrame(viewer_);
  panel->setObjectName("transient");
  panel->setStyleSheet("#transient{background:#182532;border-radius:8px;border:1px solid #506477}"
      "QLabel{color:#f4f8ff;font-size:12px} QPushButton{background:#2b4054;color:white;border-radius:4px;padding:5px}");
  auto* layout=new QVBoxLayout(panel);
  auto* header=new QHBoxLayout;
  header->addWidget(new QLabel("<b>3D impact</b> · experimental"),1);
  auto* close=new QPushButton("Exit");
  header->addWidget(close);
  layout->addLayout(header);
  connect(close,&QPushButton::clicked,this,&MainWindow::endPhysics);
  s->readout=new QLabel("Meshing flexible bodies…");
  s->readout->setWordWrap(true);
  s->readout->setFixedWidth(238);
  s->readout->setTextFormat(Qt::PlainText);
  layout->addWidget(s->readout);
  panel->move(12,12);
  panel->show();
  panel->raise();
  panel->adjustSize();
  auto version=model_->version();
  model_->onKernel<std::vector<Input3>>([doc](cad::Kernel& k,BuildPtr build){
    return inputs(k,build->parts,doc);
  }).then(this,[this,s,doc](std::vector<Input3> bodies){
    if(dynamic_==s) s->readout->setText("Solving contact and deformation…");
    auto cfg=doc.at("design").at("fea");
    return QtConcurrent::run([s,cfg,bodies=std::move(bodies)](){
      return std::make_shared<Replay>(simulate(bodies,cfg,s->cancel));
    });
  }).unwrap().then(this,[this,s,version](std::shared_ptr<Replay> replay){
    if(dynamic_!=s || version!=model_->version()) return;
    if(!replay->error.empty()) {
      s->readout->setText(QString::fromStdString(replay->error));
      s->panel->adjustSize();
      return;
    }
    s->replay=replay;
    for(auto& sample:replay->samples) s->scale=std::max(s->scale,sample.peakMPa);
    auto* layout=s->panel->layout();
    auto* ramp=new QFrame;
    ramp->setFixedHeight(6);
    ramp->setStyleSheet("background:qlineargradient(x1:0,y1:0,x2:1,y2:0,stop:0 #1a4df2,stop:0.25 #00d6ff,stop:0.5 #40d94d,stop:0.75 #ffb833,stop:1 #f21414)");
    layout->addWidget(ramp);
    layout->addWidget(new QLabel(QString("0 to %1 MPa · square-root scale").arg(s->scale,0,'g',4)));
    if(s->replay->probeHz>0)
      layout->addWidget(new QLabel(QString("Probe ≈ %1 Hz · %2 cycles").arg(replay->probeHz,0,'f',1).arg(replay->cycles)));
    s->slider=new QSlider(Qt::Horizontal);
    s->slider->setRange(0,int(replay->samples.size())-1);
    layout->addWidget(s->slider);
    s->play=new QPushButton("Pause");
    layout->addWidget(s->play);
    auto* drag=new QDoubleSpinBox;
    drag->setRange(.001,100);
    drag->setDecimals(3);
    drag->setValue(.1);
    drag->setPrefix("Pull   ");
    drag->setSuffix(" N/mm");
    drag->setToolTip("Drag a colored body to apply a temporary force pulse from rest. Release to calculate a new replay.");
    layout->addWidget(drag);
    connect(viewer_,&Viewer::partDragged,s->panel,[this,s,drag](const QString& id,const P3& grab,const P3& ray,const P3& direction,bool finished){
      if(dynamic_!=s) return;
      size_t part=0;
      while(part<s->replay->bodies.size() && s->replay->bodies[part].id!=id.toStdString()) ++part;
      if(part==s->replay->bodies.size()) return;
      s->timer->stop();
      s->play->setText("Play");
      cad::Vec3 g{grab[0],grab[1],grab[2]},o{ray[0],ray[1],ray[2]},d{direction[0],direction[1],direction[2]};
      auto force=(o+d*(cad::dot(g-o,d)/cad::dot(d,d))-g)*drag->value();
      auto magnitude=std::sqrt(cad::dot(force,force));
      noteStatus(QString("Pull %1 · %2 N · release for a new pulse from rest").arg(id,number(magnitude)));
      if(!finished || magnitude<1e-7) return;
      const auto& pts=s->replay->samples[s->slider->value()].points[part];
      size_t nearest=0;
      for(size_t i=1;i<pts.size();++i)
        if(cad::dot(pts[i]-g,pts[i]-g)<cad::dot(pts[nearest]-g,pts[nearest]-g)) nearest=i;
      auto p=s->replay->bodies[part].rest[nearest];
      auto cfg=model_->doc().at("design").at("fea");
      double h=cfg.at("pitch").get<double>()*.51;
      for(auto& b:cfg["bodies"]) {
        b.erase("velocity"); b.erase("forceN"); b.erase("loadBox"); b.erase("pulseMs");
        if(b.at("part")!=id.toStdString()) continue;
        b["forceN"]={force.x,force.y,force.z};
        b["pulseMs"]=cfg.at("durationMs").get<double>()*.15;
        b["loadBox"]={{p.x-h,p.y-h,p.z-h},{p.x+h,p.y+h,p.z+h}};
      }
      s->excitation=std::move(cfg);
      QTimer::singleShot(0,this,[this,s]{if(dynamic_==s) beginDynamic();});
    });
    s->timer=new QTimer(s->panel);
    connect(s->slider,&QSlider::valueChanged,s->panel,[this,s](int i){if(dynamic_==s) replayDynamic(i);});
    connect(s->slider,&QSlider::sliderPressed,s->panel,[s]{s->timer->stop();s->play->setText("Play");});
    connect(s->timer,&QTimer::timeout,s->panel,[s]{
      if(s->slider->value()==s->slider->maximum()) {s->timer->stop();s->play->setText("Replay");}
      else s->slider->setValue(s->slider->value()+1);
    });
    connect(s->play,&QPushButton::clicked,s->panel,[s]{
      if(s->timer->isActive()) {s->timer->stop();s->play->setText("Play");return;}
      if(s->slider->value()==s->slider->maximum()) s->slider->setValue(0);
      s->timer->start(33); s->play->setText("Pause");
    });
    replayDynamic(0);
    s->timer->start(33);
  }).onFailed(this,[this,s](const std::exception& e){
    if(dynamic_==s) {
      s->readout->setText(QString::fromUtf8(e.what()));
      s->panel->adjustSize();
    }
  });
}

void MainWindow::replayDynamic(int index) {
  auto& s=*dynamic_;
  auto& frame=s.replay->samples.at(index);
  s.readout->setText(QString("%1 flexible bodies  ·  %2 ms\n%3 MPa peak  ·  %4 mm motion\n%5 contact samples · slow replay")
      .arg(s.replay->bodies.size()).arg(frame.ms,0,'f',5).arg(frame.peakMPa,0,'g',4).arg(frame.maxMove,0,'g',4).arg(frame.contacts));
  s.panel->adjustSize();
  viewer_->showTransient(*s.replay,size_t(index),s.scale);
}

void MainWindow::closeDynamic() {
  auto s=std::move(dynamic_);
  s->cancel=true;
  if(s->timer) s->timer->stop();
  s->panel->hide();
  s->panel->deleteLater();
  viewer_->clearTransient();
}

void MainWindow::endPhysics() {
  if(dynamic_) closeDynamic();
  if (!physics_) return;
  if (physics_->timer) physics_->timer->stop();
  if (physics_->work) dragBusy_ = false;
  if (!physics_->moving.empty()) {
    Poses final;
    for (auto& id : physics_->moving) final[id] = physics_->poses.at(id);
    showDragFrames(final, false);
  }
  if (auto* panel = physics_->panel) {
    panel->hide();
    panel->deleteLater();
  }
  viewer_->clearPlate();
  physics_.reset();
  dragPending_.reset();
  dragDoc_.reset();
  dragActive_ = false;
  noteStatus("Live FEA closed");
}

void MainWindow::setPhysicsDrag(cad::DragRequest& request) const {
  if (physics_->sync && physics_->sync->isChecked()) request.synchronizedTurns = physics_->study.linkedHinges;
}

void MainWindow::displayPhysics(bool immediate) {
  if (!physics_ || !physics_->ready()) return;
  auto& s = *physics_;
  const auto& f = s.field;
  s.peak = std::max(s.peak, f.peakStress);
  const int q = s.quantity->currentIndex();
  const double strain = 100 * *std::max_element(f.strain.begin(), f.strain.end());
  const double current = q == 0 ? f.peakStress : q == 1 ? strain : f.maxMove;
  const double scale = q == 0 ? std::max(10., s.peak) : std::max(0.01, current);
  auto unit = q == 0 ? " MPa" : q == 1 ? " %" : " mm";
  s.midpoint->setText(number(scale * (q == 0 ? 0.25 : 0.5)));
  s.maximum->setText(number(scale) + unit);
  s.legend->setText(QString("Now %1%2  ·  %3").arg(number(current), unit, q == 0 ? "Square-root scale" : "Linear scale"));
  s.summary->setText(QString("Peak %1 MPa  ·  %2 mm\nGrip %3 N  ·  Stop %4 N\n%5  ·  %6 held")
                         .arg(number(s.peak), number(f.maxMove), number(f.reaction), number(f.contactForce),
                              s.study.mounts ? QString("%1 mount picks").arg(s.study.mounts) : QString("End clamp"),
                              QString::number(s.grips.size())));
  QStringList stopNames, loads;
  for (const auto& stop : s.study.obstacles)
    if (stop.enabled) stopNames << QString::fromStdString(stop.id);
  std::vector<double> reactions(stopNames.size());
  for (const auto& c : f.reactions) reactions.at(c.stop) += c.force;
  for (int i = 0; i < stopNames.size(); ++i)
    if (reactions[i] > 0) loads << QString("%1   %2 N").arg(stopNames[i], number(reactions[i]));
  s.summary->setToolTip(loads.join('\n'));
  if (!f.contacts) s.latch->setChecked(false);
  s.latch->setEnabled(f.contacts > 0);
  s.message->setText(!s.issue.isEmpty()     ? s.issue
                     : s.latch->isChecked() ? "Assumed latch · clear all contacts"
                     : strain > 1           ? "Large strain · qualitative only"
                     : f.contacts           ? "In contact"
                                            : "Drag the plate or an arm");
  s.release->setEnabled(!s.grips.empty());
  s.panel->adjustSize();
  if (!immediate) return;
  s.timer->stop();
  if (s.target && !s.moving.empty()) {
    Poses frames;
    for (const auto& id : s.moving) frames[id] = s.poses.at(id);
    showDragFrames(frames,false);
  }
  s.shown = std::make_shared<Sample>(Sample{s.poses,s.field});
  s.from.reset();
  s.target.reset();
  std::vector<int> markers;
  for (auto g : s.grips) markers.push_back(g.node);
  viewer_->showPlate(s.id, s.plane(), s.study.plate->section(), f, s.study.stops(s.poses), markers, q, scale);
}

bool MainWindow::dragPlate(const QString& id, const P3& grab, const P3& point, const P3& dir, bool finished) {
  auto& s = *physics_;
  if (!s.ready()) return true;
  if (s.work && s.work->reset) return true;
  if (id != s.id) return false;
  if (dragBusy_ && (!s.work || !s.work->frames.empty())) return true;
  auto plane = s.plane();
  cad::Vec3 o{point[0], point[1], point[2]}, d{dir[0], dir[1], dir[2]}, g{grab[0], grab[1], grab[2]};
  const double angle = cad::dot(d, plane.frame.normal);
  if (std::abs(angle) < 0.05) {
    s.active = -1;
    return true;
  }
  if (s.active < 0) {
    s.active = s.study.plate->nearest(project(plane, grab), &s.field);
    for (auto grip : s.grips) {
      const auto& section = s.study.plate->section();
      auto at = section.nodes[grip.node] + s.field.displacement[grip.node];
      if ((at - project(plane, grab)).norm2() < 9 * section.pitch * section.pitch) s.active = grip.node;
    }
    s.start = s.field.displacement[s.active];
  }
  const auto delta = plane.project(o + d * (cad::dot(g - o, plane.frame.normal) / angle)) - plane.project(g);
  auto targets = s.grips;
  targets.erase(std::remove_if(targets.begin(), targets.end(), [&](Grip a) { return a.node == s.active; }), targets.end());
  if (!finished || s.hold->isChecked()) {
    targets.push_back({s.active, s.start + delta, s.mode->currentIndex() ? springRate : 0});
  }
  s.pendingGrip = std::move(targets);
  if (finished) s.active = -1;
  if (!dragBusy_) solvePhysicsStep();
  return true;
}

bool MainWindow::physicsMoving() const {
  return physics_ && physics_->ready() && (physics_->work || physics_->timer->isActive());
}

void MainWindow::animatePhysics() {
  auto& s = *physics_;
  // Retarget from what was actually drawn. If input outruns the display,
  // skip the old target instead of accumulating a playback queue.
  s.from = s.shown;
  s.target = s.work->last;
  const auto elapsed = s.interval.isValid() ? s.interval.elapsed() : 0;
  if (elapsed > 0 && elapsed < 400)
    s.duration = std::clamp(int((s.duration + 2 * elapsed) / 3), 32, 120);
  // A changing contact patch often needs more solver iterations.
  if (s.target->field.contacts > 4) s.duration = std::max(s.duration,80);
  s.interval.start();
  s.blend.start();
  if (!s.timer->isActive()) s.timer->start();
}

void MainWindow::paintPhysics() {
  auto& s = *physics_;
  if (!s.target) return;
  // Keep some of the solved interval in reserve while the next contact
  // increment is pending. Slow down approaching the target, never extrapolate
  // past a stop. Finish exactly at the solved state on release.
  const double phase = double(s.blend.elapsed()) / s.duration;
  const double t = (s.work || dragBusy_) && phase > 0.5 ? 1. - 0.25 / phase : std::min(1.,phase);
  if (t >= 1) {
    s.timer->stop();
    s.shown = std::move(s.target);
    s.from.reset();
  } else {
    const auto& a = *s.from;
    const auto& b = *s.target;
    s.shown = std::make_shared<Sample>(a);
    s.shown->poses = between(a.poses, b.poses, t);
    auto& f = s.shown->field;
    f.maxMove += (b.field.maxMove - f.maxMove) * t;
    for (size_t i = 0; i < f.displacement.size(); ++i) {
      f.displacement[i] = a.field.displacement[i] * (1-t) + b.field.displacement[i] * t;
      f.stress[i] += (b.field.stress[i] - f.stress[i]) * t;
      f.strain[i] += (b.field.strain[i] - f.strain[i]) * t;
    }
  }
  const auto& poses = s.shown->poses;
  Poses moving;
  for (const auto& id : s.moving) moving[id] = poses.at(id);
  if (!moving.empty()) showDragFrames(moving,false);
  const int q = s.quantity->currentIndex();
  const auto& field = s.shown->field;
  const double scale = q == 0 ? std::max(10., s.peak) : std::max(0.01, q == 1 ?
      100 * *std::max_element(field.strain.begin(), field.strain.end()) : field.maxMove);
  std::vector<int> markers;
  for (auto g : s.grips) markers.push_back(g.node);
  viewer_->showPlate(s.id, placed(s.study.local,poses.at(s.study.part)), s.study.plate->section(), field,
                     s.study.stops(poses), markers, q, scale);
}

void MainWindow::advancePhysics(const Poses& frames) {
  auto& s = *physics_;
  if (!s.ready() || s.latch->isChecked()) {
    noteStatus("Assumed latch · drag both hooks clear or turn off the catch.");
    if (dragPending_) runPartDrag();
    return;
  }
  auto w = std::make_shared<Solve>();
  w->frames = frames;
  w->grips = s.grips;
  w->limit = s.mode->currentIndex() ? s.limit->value() : 0;
  try {
    auto end = s.poses;
    for (auto& [id, f] : frames) end.at(id) = f;
    auto first = s.study.stops(s.poses), last = s.study.stops(end);
    double travel = 0;
    for (size_t i = 0; i < first.size(); ++i)
      for (size_t j = 0; j < first[i].edges.size(); ++j)
        travel = std::max(travel, (first[i].edges[j][0] - last[i].edges[j][0]).norm2());
    const double pitch = s.study.plate->section().pitch;
    const int steps = std::max(1, int(std::ceil(std::sqrt(travel) / pitch)));
    if (steps > 180) throw std::invalid_argument("Move more slowly near stops.");
    w->maxIncrement = w->increment = 1. / steps;
  } catch (const std::exception& e) {
    s.issue = QString::fromUtf8(e.what());
    displayPhysics();
    if (dragPending_) runPartDrag();
    return;
  }
  for (const auto& [id,f] : frames) s.moving.insert(id);
  s.work = w;
  solvePhysicsStep();
}

// The GUI owns the study controls. A worker sees immutable inputs for one
// increment and exclusive access to the plate solver on the kernel queue.
// Reset, Exit and rebuild invalidate the job identity before any late return.
void MainWindow::solvePhysicsStep() {
  const auto s = physics_;
  if (!s->work) {
    s->work = std::make_shared<Solve>();
    s->work->grips = std::move(*s->pendingGrip);
    s->pendingGrip.reset();
  }
  dragBusy_ = true;
  auto w = s->work;
  if (!w->last) {
    w->last = std::make_shared<Sample>(Sample{s->poses, s->field});
    w->friction = s->friction->value();
  }
  const double fraction = w->fraction + w->increment >= 1.-1e-9 ? 1. : w->fraction + w->increment;
  auto sample = std::make_shared<Sample>();
  auto finish = [this,s,w,sample,fraction](QString error) {
    if (physics_ != s || s->work != w) return;
    // Retry a difficult contact with smaller increments. Never bypass a
    // strain rejection or spring limit by silently accepting a partial step.
    if (!sample->field.converged && !w->frames.empty() && w->increment > w->maxIncrement/8) {
      w->increment *= 0.5;
      solvePhysicsStep();
      return;
    }
    if (error.isEmpty()) {
      w->increment = std::min(w->maxIncrement, w->increment * 1.5);
      w->fraction = fraction;
      w->peak = std::max(w->peak, sample->field.peakStress);
      w->last = sample;
      if (!w->reset) animatePhysics();
      if (fraction < 1.-1e-9) {
        solvePhysicsStep();
        return;
      }
      s->poses = sample->poses;
      s->field = sample->field;
      s->grips = w->grips;
      if (w->reset) {
        s->peak = 0;
        s->moving.clear();
        s->latch->setChecked(false);
        dragFrames_.clear();
        viewer_->clearPartMotion(false);
      }
      for (const auto& [id,f] : w->frames) dragFrames_[QString::fromStdString(id)] = f;
      if (!w->frames.empty()) viewer_->clearPartMotion(true);
      s->peak = std::max(s->peak, w->peak);
    } else {
      // A rejected trial must leave the whole assembly at the last valid pose.
      Poses restore;
      for (auto& id : s->moving) restore[id] = s->poses.at(id);
      if (!restore.empty()) showDragFrames(restore,false);
    }
    s->issue = error;
    s->work.reset();
    dragBusy_ = false;
    displayPhysics(w->reset || !error.isEmpty());
    if (s->pendingGrip) solvePhysicsStep();
    else if (dragPending_) runPartDrag();
  };
  try {
    if (w->frames.empty()) sample->poses = w->reset ? s->study.rest : s->poses;
    else {
      auto end = s->poses;
      for (const auto& [id,f] : w->frames) end[id] = f;
      sample->poses = between(s->poses, end, fraction);
    }
    auto first = s->study.stops(w->last->poses);
    auto stops = s->study.stops(sample->poses);
    model_->onKernel<QString>([s,w,sample,first = std::move(first),stops = std::move(stops)](cad::Kernel&, BuildPtr) {
      try {
        auto& field = sample->field;
        field = w->reset ? s->study.plate->bend({}, stops)
                         : s->study.plate->bend(w->grips, stops, &w->last->field, w->friction, &first);
        if (!field.converged) return QString("Contact unresolved · last valid pose");
        if (!usable(field)) return QString("Beyond small strain · last valid pose");
        if (w->limit && field.contactForce > w->limit && field.energy > w->last->field.energy + 1e-5)
          return QString("Stop limit · squeeze to clear");
        return QString{};
      } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
      }
    }).then(this,finish);
  } catch (const std::exception& e) {
    finish(QString::fromUtf8(e.what()));
  }
}

json MainWindow::physicsState() const {
  if(dynamic_) {
    if(!dynamic_->replay) return {{"status",dynamic_->readout->text().toStdString()}};
    const auto& r=*dynamic_->replay;
    return {{"bodies",r.bodies.size()},{"samples",r.samples.size()},{"stepSeconds",r.dt},{"peakMPa",dynamic_->scale},
            {"probeHz",r.probeHz},{"cycles",r.cycles},{"index",dynamic_->slider->value()}};
  }
  if (!physics_ || !physics_->ready()) return nullptr;
  auto& s = *physics_;
  json stops = json::array();
  for (auto& ob : s.study.obstacles)
    if (ob.enabled) stops.push_back(ob.id);
  json reactions = json::object();
  for (const auto& c : s.field.reactions) {
    auto id = stops.at(c.stop).get<std::string>();
    reactions[id] = reactions.value(id, 0.) + c.force;
  }
  return {{"timing",s.metrics}, {"friction", s.friction->value()}, {"reactionsN", reactions}, {"energyNmm", s.field.energy},
          {"part", s.id.toStdString()},      {"peakMPa", s.peak},
          {"stressMPa", s.field.peakStress}, {"assumedLatch", s.latch->isChecked()},
          {"moveMM", s.field.maxMove},       {"contactN", s.field.contactForce},
          {"gripN", s.field.reaction},       {"contacts", s.field.contacts},
          {"held", s.grips.size()},          {"spring", s.mode->currentIndex() == 1},
          {"mounts", s.study.mounts},        {"stops", stops},
          {"issue", s.issue.toStdString()}};
}

void MainWindow::physicsDemo(const QString& command) {
  QElapsedTimer wait;
  wait.start();
  if(dynamic_) {
    if(command=="exit") {endPhysics(); return;}
    while(dynamic_ && !dynamic_->replay && wait.elapsed()<20000) QApplication::processEvents(QEventLoop::AllEvents,20);
    if(dynamic_ && dynamic_->slider && command.startsWith("frame:")) {
      dynamic_->timer->stop();
      dynamic_->play->setText("Play");
      dynamic_->slider->setValue(command.mid(6).toInt());
    }
    return;
  }
  while (physics_ && !physics_->ready() && wait.elapsed() < 30000) QApplication::processEvents(QEventLoop::AllEvents, 20);
  if (!physics_ || !physics_->ready()) return;
  auto& s = *physics_;
  if (command.startsWith("friction:")) s.friction->setValue(command.mid(9).toDouble());
  if (command == "hold") s.hold->setChecked(true);
  if (command == "release") s.release->click();
  if (command == "latch") s.latch->click();
  if (command == "reset") s.reset->click();
  if (command == "spring") s.mode->setCurrentIndex(1);
  if (command == "focus") s.focus->click();
  if (command == "exit") {
    endPhysics();
    return;
  }
  if (command.startsWith("turn:")) {
    // Replay a circular cursor path in the plate plane via the ordinary
    // mate and FEA queues. Count rendered pose changes, not timer callbacks.
    const auto args = command.mid(5).split(',');
    if (args.size() != 4) return;
    const auto part = args[0].toStdString(), pivot = args[1].toStdString();
    if (!s.poses.count(part) || !s.poses.count(pivot)) return;
    const auto axis = s.plane().frame.normal, center = s.poses.at(pivot).origin;
    auto origin = s.poses.at(part).origin;
    for (const auto& pr : model_->last()->parts)
      if (pr.id == part) {
        const auto p = (pr.bounds[0]+pr.bounds[1])*0.5;
        origin = s.poses.at(part).toWorld(pr.frame.toLocal(p)) +
                 s.poses.at(part).normal * cad::dot(p - pr.frame.origin,pr.frame.normal);
      }
    const auto d = origin - center;
    const int steps = std::clamp(args[3].toInt(),1,720);
    struct Monitor : QObject {
      QElapsedTimer clock;
      std::vector<double> times;
      std::shared_ptr<PhysicsSession> study;
      std::shared_ptr<Sample> last;
      bool eventFilter(QObject*, QEvent* e) override {
        if (e->type() == QEvent::Paint && last != study->shown) {
          times.push_back(clock.nsecsElapsed()/1e6);
          last = study->shown;
        }
        return false;
      }
    } monitor;
    monitor.study = physics_;
    monitor.last = s.shown;
    monitor.clock.start();
    viewer_->installEventFilter(&monitor);
    QTimer heartbeat;
    heartbeat.setTimerType(Qt::PreciseTimer);
    double previous=0, worst=0;
    connect(&heartbeat,&QTimer::timeout,&monitor,[&] {
      const double now = monitor.clock.nsecsElapsed()/1e6;
      worst = std::max(worst, now-previous);
      previous = now;
    });
    heartbeat.start(16);
    for (int i=1; i<=steps && physics_ == monitor.study; ++i) {
      const double angle = args[2].toDouble()*M_PI/180*i/steps;
      auto p = center + d*std::cos(angle) + cad::cross(axis,d)*std::sin(angle)
               + axis*(cad::dot(axis,d)*(1-std::cos(angle)));
      partDragged(args[0], {origin.x,origin.y,origin.z}, {p.x,p.y,p.z}, {axis.x,axis.y,axis.z}, i==steps);
      while ((dragBusy_ || dragPending_) && monitor.clock.elapsed() < 120000)
        QApplication::processEvents(QEventLoop::AllEvents, 10);
      if (dragBusy_ || !s.issue.isEmpty()) break;
    }
    while (physicsMoving() && monitor.clock.elapsed() < 120000) QApplication::processEvents(QEventLoop::AllEvents,10);
    QApplication::processEvents();
    viewer_->removeEventFilter(&monitor);
    s.metrics = {{"paintMs",monitor.times},{"elapsedMs",monitor.clock.elapsed()},{"longestTickMs",worst}};
  }
  if (command.startsWith("grip:")) {
    auto coords = command.mid(5).split(',');
    if (coords.size() != 4) return;
    const auto plane = s.plane();
    Point p{coords[0].toDouble(), coords[1].toDouble()};
    auto a = plane.lift(p), b = plane.lift(p + Point{coords[2].toDouble(), coords[3].toDouble()});
    auto send = [&](QEvent::Type type, cad::Vec3 v) {
      auto at = viewer_->toScreenPublic({v.x, v.y, v.z});
      QMouseEvent event(type, at, viewer_->mapToGlobal(at), Qt::LeftButton,
                        type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(viewer_, &event);
    };
    send(QEvent::MouseButtonPress, a);
    send(QEvent::MouseMove, b);
    send(QEvent::MouseButtonRelease, b);
  }
  while ((physicsMoving() || dragBusy_) && wait.elapsed() < 30000) QApplication::processEvents(QEventLoop::AllEvents, 20);
}
