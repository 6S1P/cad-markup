#include "dimensions.h"
#include "viewer.h"
#include "panels.h"
#include "expr.h"
#include "sketchrelations.h"
#include <QScreen>
#include <QStringListModel>
#include "sketcheditor.h"
#include "theme.h"
#include <QPainter>
#include <QMouseEvent>
#include <QToolTip>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QComboBox>
#include <QCompleter>
#include <QVBoxLayout>
#include <QLabel>
#include <QRegularExpression>
#include <QFileInfo>
#include <QPushButton>
#include <cmath>

using cad::json;
using cad::Vec3;
using cad::Frame;

json dimensionField(const json& feature, const QString& path) {
  const json* p = &feature;
  for (auto s : path.split('.')) {
    if (p->is_object() && p->contains(s.toStdString())) p = &p->at(s.toStdString());
    else if (p->is_array() && s.toUInt()<p->size()) p = &p->at(s.toUInt());
    else return nullptr;
  }
  return *p;
}

QString dimensionUnit(QString path) {
  const auto key = path.section('.',-1);
  if (key.startsWith("count") || key=="end_scale" || key=="k_factor") return {};
  if (key=="shrink") return "%";
  if (key == "angle" || key == "draft" || key == "twist") return "°";
  return "mm";
}

QString qualifiedDriver(const json& doc, const QString& feature, const QString& name) {
  if (!doc.contains("parts") || doc["parts"].empty()) return name;
  for (const auto& f : doc["features"]) if (f.value("id","")==feature.toStdString()) {
    const auto id = f.value("part",doc["parts"][0].value("id",""));
    for (const auto& p : doc["parts"])
      if (p.value("id","")==id && p.contains("parameters") && p["parameters"].contains(name.toStdString()))
        return QString::fromStdString(id)+"."+name;
  }
  return name;
}

json parameterEdit(const json& doc, const QString& qualified, const json& value) {
  const int dot = qualified.lastIndexOf('.');
  const auto name = qualified.mid(dot+1).toStdString();
  json op = {{"op","param"},{"name",name},{"value",value}};
  if (dot>=0) op["part"]=qualified.left(dot).toStdString();
  else if (doc.contains("configuration") && doc["configuration"].is_string() && doc.contains("configurations")) {
    const auto cfg = doc["configuration"].get<std::string>();
    auto configs = doc["configurations"];
    if (configs.contains(cfg) && configs[cfg].contains("parameters") && configs[cfg]["parameters"].contains(name)) {
      if (value.is_null()) configs[cfg]["parameters"].erase(name);
      else configs[cfg]["parameters"][name] = value;
      return {{"op","meta"},{"key","configurations"},{"value",configs}};
    }
  }
  return op;
}

Dimensions::Dimensions(Viewer* view)
    : QWidget(view->window(), Qt::Tool | Qt::FramelessWindowHint | Qt::WindowTransparentForInput |
                             Qt::WindowDoesNotAcceptFocus), view_(view) {
  setAttribute(Qt::WA_TranslucentBackground);
  setAttribute(Qt::WA_ShowWithoutActivating);
  view->installEventFilter(this);
  view->window()->installEventFilter(this);
  connect(view,&Viewer::viewChanged,this,[this]{ if (isVisible()) update(); });
}

void Dimensions::clear() {
  editing=false;
  feature.clear();
  items.clear();
  hover_=drag_=-1;
  hide();
}

void Dimensions::align() {
  setWindowOpacity(view_->window()->windowOpacity());
  setGeometry(QRect(view_->mapToGlobal(QPoint()),view_->size()));
  setVisible(!items.empty() && view_->isVisible());
  update();
}

void Dimensions::refresh(const json& doc, BuildPtr build) {
  items.clear();
  hover_=drag_=-1;
  if (feature.isEmpty() || !build) { hide(); return; }
  if (build->version==0 && build->features.empty()) { hide(); return; }
  const auto target = feature.toStdString();
  auto find = [&](const std::string& id) -> const json* {
    for (const auto& f : doc.at("features")) if (f.value("id","")==id) return &f;
    return nullptr;
  };
  const auto* ft = find(target);
  const auto* status = build->status(target);
  if (!ft || !status || status->status=="skipped") { clear(); return; }
  Frame placement;
  for (const auto& p : build->parts) if (p.id==status->part) placement=p.frame;
  auto placed = [&](Vec3 a){return placement.toWorld({a.x,a.y})+placement.normal*a.z;};
  const auto& f=*ft;
  const std::string type=f.value("type","");
  auto add = [&](const json& owner,QString path,QString label,Vec3 a,Vec3 b,bool leader=false) {
    ModelDimension d;
    d.value=dimensionField(owner,path);
    if (!d.value.is_number() && !d.value.is_string()) return;
    const auto id=owner.value("id","");
    try { d.evaluated=cad::evalValue(d.value,build->paramsOf(id),path.toStdString()); }
    catch (...) { return; }
    d.id=QString::fromStdString(id);
    d.path=path;
    d.label=label;
    d.unit=dimensionUnit(path);
    d.a=a; d.b=b; d.leader=leader;
    items.push_back(d);
  };
  const auto& params=build->paramsOf(target);
  auto number = [&](const json& v) { return cad::evalValue(v,params,"dimension"); };
  Vec3 anchor = (build->bbox[0]+build->bbox[1])*0.5;
  const auto hit=build->anchors.find(target);
  if (hit!=build->anchors.end()) anchor=hit->second;
  try {
    const auto profile=type=="sketch" ? target : f.value("sketch","");
    auto frame=build->sketchFrames.find(profile);
    const auto* sk=profile.empty() ? nullptr : find(profile);
    if (sk && frame!=build->sketchFrames.end()) {
      const auto& fr=frame->second;
      auto pt=[&](double x,double y){return placed(fr.toWorld({x,y}));};
      Vec3 start=fr.origin;
      auto entities=sk->at("entities");
      cad::applySketchRelations(entities,sk->value("relations",json()),build->paramsOf(profile));
      auto eval=[&](const json& v){return cad::evalValue(v,build->paramsOf(profile),"sketch");};
      int i=0;
      for (const auto& e : entities) {
        const QString base=QString("entities.%1.").arg(i++);
        if (e.value("construction",false)) continue;
        const auto c=e.contains("corner") ? e["corner"] : e.value("center",json::array({0,0}));
        double x=eval(c.at(0)),y=eval(c.at(1));
        if (e.value("type","")=="rectangle") {
          const double w=eval(e.at("width")),h=eval(e.at("height"));
          if (!e.contains("corner")) { x-=w/2; y-=h/2; }
          start=fr.toWorld({x+w,y});
          add(*sk,base+"width","Width",pt(x,y),pt(x+w,y));
          add(*sk,base+"height","Height",pt(x+w,y),pt(x+w,y+h));
          add(*sk,base+"r","R",pt(x,y),pt(x,y),true);
        } else if (e.value("type","")=="circle") {
          const bool dia=e.contains("d");
          const double r=dia ? eval(e["d"])/2 : eval(e.at("r"));
          start=fr.toWorld({x+r,y});
          add(*sk,base+(dia?"d":"r"),dia?"Ø":"R",pt(dia?x-r:x,y),pt(x+r,y));
        }
      }
      int j=0;
      for (const auto& rel : sk->value("relations",json::array())) {
        const QString path=QString("relations.%1.value").arg(j++);
        add(*sk,path,QString::fromStdString(rel.value("type","")),placed(start),placed(start),true);
        if (!items.empty() && items.back().path==path && rel.value("type","")=="angle") items.back().unit="°";
      }
      if (type=="extrude" && f.contains("depth") && !f.value("through_all",false) && f.value("end","blind")=="blind") {
        const double d=number(f["depth"]);
        const auto dir=f.value("direction",f.value("op","")=="cut"?"reverse":"normal");
        if (dir=="both") start=start-fr.normal*(d/2);
        add(f,"depth","Depth",placed(start),placed(start+fr.normal*(dir=="reverse"?-d:d)));
      }
    }
    if (type=="hole" && build->sketchFrames.count(target)) {
      const auto& fr=build->sketchFrames.at(target);
      int i=0;
      for (const auto& p : f.at("points")) {
        const double x=number(p.at(0)),y=number(p.at(1));
        const Vec3 top=fr.toWorld({x,y});
        const QString base=QString("points.%1.").arg(i++);
        add(f,base+"0","X",placed(fr.toWorld({0,y})),placed(top));
        add(f,base+"1","Y",placed(fr.toWorld({x,0})),placed(top));
        if (i==1) {
          anchor=placed(top);
          if (f.contains("depth") && !f.value("through",false))
            add(f,"depth","Depth",anchor,placed(top-fr.normal*number(f["depth"])));
          if (f.contains("size") && !f.contains("d")) {
            ModelDimension spec;
            spec.reference=true; spec.label=showValue(f["size"])+" "+QString::fromStdString(f.value("kind","clearance"));
            spec.a=spec.b=anchor; spec.leader=true;
            items.push_back(spec);
          }
        }
      }
    }
    if (type=="structural_member") add(f,"size","Section",anchor,anchor,true);
    if (type=="wrap") add(f,"depth","Depth",anchor,anchor,true);
    for (auto key : {"radius","wall","r","r2","d","d2","thickness","angle","draft","thin","depth2","spacing","spacing2","extent",
                     "extent2","count","count2","cbore_depth","cbore_d","bend_radius","length","twist"}) {
      const QString label=QString(key)=="r"?"R":QString(key)=="d" && type=="hole"?"Ø":QString(key).replace('_',' ');
      add(f,key,label,anchor,anchor,true);
    }
  } catch (const std::exception&) { /* incomplete profiles remain editable in Edit Feature */ }
  align();
}

static QString fieldKey(const ModelDimension& d) { return d.id+"/"+d.path; }

void Dimensions::draw(QPainter& p) {
  p.setRenderHint(QPainter::Antialiasing);
  QFont font=p.font(); font.setPixelSize(13); font.setWeight(QFont::DemiBold); p.setFont(font);
  auto screen=[&](Vec3 v){return view_->toScreenPublic({v.x,v.y,v.z});};
  QVector<QRectF> occupied;
  for (int i=0;i<items.size();++i) {
    auto& d=items[i];
    const QPointF a=screen(d.a),b=screen(d.b),mid=(a+b)/2;
    QLineF line(a,b);
    const bool leader=d.leader || line.length()<12;
    const QPointF axis=leader ? QPointF(1,0) : (b-a)/line.length();
    QPointF normal(-axis.y(),axis.x());
    if (QPointF::dotProduct(normal,mid-QPointF(rect().center()))<0) normal=-normal;
    const bool link=d.value.is_string();
    const QColor ink=i==hover_?QColor("#a8440d"):d.reference?QColor("#53585e"):link?QColor("#144ca4"):QColor("#182b37");
    const QString value=QString::number(d.evaluated,'f',3).remove(QRegularExpression("0+$")).remove(QRegularExpression("[.]$"));
    const QString text=d.reference?d.label:(link?"Σ ":"")+(leader || d.label=="R" || d.label=="Ø"?d.label+" ":"")+value+(d.unit=="°"?"°":"");
    QRectF box(0,0,p.fontMetrics().horizontalAdvance(text)+18,24);
    const QPointF offset=offsets_.value(fieldKey(d));
    // Keep witness lines on screen when the part already fills the viewport.
    double gap=36;
    for (const auto pt : {a,b}) {
      if (normal.x()>0) gap=std::min(gap,(width()-6-pt.x())/normal.x());
      if (normal.x()<0) gap=std::min(gap,(6-pt.x())/normal.x());
      if (normal.y()>0) gap=std::min(gap,(height()-6-pt.y())/normal.y());
      if (normal.y()<0) gap=std::min(gap,(6-pt.y())/normal.y());
    }
    const QPointF ideal=mid+(leader?QPointF(80,-46):normal*std::max(8.,gap))+offset;
    for (int step=0;step<30;++step) {
      QPointF center=ideal+QPointF(0,((step+1)/2)*(step%2?-28:28));
      center.setX(qBound(box.width()/2+3,center.x(),qMax(box.width()/2+3,width()-box.width()/2-3)));
      center.setY(qBound(15.,center.y(),qMax(15.,height()-15.)));
      box.moveCenter(center);
      if (std::none_of(occupied.begin(),occupied.end(),[&](const auto& r){return box.intersects(r);})) break;
    }
    occupied.push_back(box);
    d.hit=box;
    auto arrow=[&](QPointF point,QPointF dir) {
      QPointF perp(-dir.y(),dir.x());
      p.setBrush(p.pen().color());
      p.drawPolygon(QPolygonF{point,point+dir*8+perp*2.5,point+dir*8-perp*2.5});
    };
    for (bool halo : {true,false}) {
      p.setPen(QPen(halo?QColor(255,255,255,190):ink,halo?3.3:1.15));
      if (leader) {
        p.drawLine(a,box.center());
        QLineF l(a,box.center());
        if (l.length()>1) arrow(a,(box.center()-a)/l.length());
      } else {
        const QPointF shift=normal*QPointF::dotProduct(normal,box.center()-mid);
        p.drawLine(a,a+shift); p.drawLine(b,b+shift);
        p.drawLine(a+shift,b+shift);
        p.drawLine(mid+shift,box.center());
        arrow(a+shift,axis); arrow(b+shift,-axis);
      }
    }
    p.setBrush(i==hover_?QColor("#fff1df"):QColor(252,253,255,247));
    p.drawRoundedRect(box,4,4);
    p.drawText(box,Qt::AlignCenter,text);
  }
}

void Dimensions::paintEvent(QPaintEvent*) { QPainter p(this); draw(p); }

bool Dimensions::eventFilter(QObject* obj,QEvent* ev) {
  if (feature.isEmpty()) return false;
  if (ev->type()==QEvent::Move || ev->type()==QEvent::Resize || ev->type()==QEvent::Show) align();
  if (obj!=view_) return false;
  if (!editing && ev->type()==QEvent::KeyPress && static_cast<QKeyEvent*>(ev)->key()==Qt::Key_Escape) {
    clear(); return true;
  }
  if (ev->type()==QEvent::Hide) hide();
  if (ev->type()!=QEvent::MouseMove && ev->type()!=QEvent::MouseButtonPress &&
      ev->type()!=QEvent::MouseButtonRelease && ev->type()!=QEvent::MouseButtonDblClick) return false;
  auto* m=static_cast<QMouseEvent*>(ev);
  int hit=-1;
  for (int i=0;i<items.size();++i) if (items[i].hit.contains(m->position())) hit=i;
  if (ev->type()==QEvent::MouseMove && drag_>=0) {
    offsets_[fieldKey(items[drag_])]+=m->position()-press_; press_=m->position(); update(); return true;
  }
  if (ev->type()==QEvent::MouseMove && hit!=hover_) {
    hover_=hit; update();
    if (hit>=0) {
      if (!editing) view_->highlightFeatures({feature});
      const auto& d=items[hit];
      QToolTip::showText(m->globalPosition().toPoint(),d.reference?"Hardware size · Edit Feature":d.label+" · "+showValue(d.value)+" · Double-click to modify",view_);
    } else QToolTip::hideText();
  }
  if (m->button()!=Qt::LeftButton) return false;
  if (ev->type()==QEvent::MouseButtonRelease && drag_>=0) { drag_=-1; return true; }
  if (hit<0) {
    if (!editing && ev->type()==QEvent::MouseButtonPress) clear();
    return false;
  }
  if (ev->type()==QEvent::MouseButtonPress) { drag_=hit; press_=m->position(); }
  if (ev->type()==QEvent::MouseButtonDblClick && !items[hit].reference) {
    drag_=-1;
    QToolTip::hideText();
    modify(items[hit],m->globalPosition().toPoint());
  }
  return true;
}

// The spin gesture is local to the floating editor. Never scroll the model
// or turn a formula into a number with a wheel event.
class DimensionInput : public QLineEdit {
  void wheelEvent(QWheelEvent* e) override {
    bool numeric=false;
    const double value=text().toDouble(&numeric);
    if (!numeric || !e->angleDelta().y()) return;
    const double step=e->modifiers()&Qt::ControlModifier ? 10 : e->modifiers()&Qt::AltModifier ? .1 : 1;
    setText(QString::number(value+(e->angleDelta().y()>0?step:-step),'g',12));
    e->accept();
  }
};

void modifyDimension(QWidget* parent, QPoint anchor, AppModel* model, Viewer* viewer, ModelDimension d,
                     std::function<QString(const json&)> commit) {
  if (d.reference || !model->last()) return;
  const json doc=model->doc();
  const auto version=model->version();
  cad::Document parsed;
  try { parsed=cad::parseDocument(doc.dump()); }
  catch (const std::exception& e) { QToolTip::showText(anchor,QString::fromUtf8(e.what()),parent); return; }
  const bool parameter=d.id.isEmpty();
  const QString part=parameter ? d.path.left(qMax(0,d.path.lastIndexOf('.'))) :
    QString::fromStdString(model->last()->status(d.id.toStdString())?model->last()->status(d.id.toStdString())->part:"");
  json scope=parsed.parameters;
  for (const auto& p : parsed.parts) if (p.id==part.toStdString()) scope.update(p.parameters);
  const QString raw=showValue(d.value);
  const bool linked=d.value.is_string();
  const bool direct=linked && scope.contains(raw.toStdString()) && scope[raw.toStdString()].is_number();
  const auto names=linked ? cad::exprNames(raw.toStdString()) : std::vector<std::string>{};
  auto qualified=[&](const QString& n) {
    return !part.isEmpty() && !parsed.parameters.contains(n.toStdString()) ? part+"."+n : n;
  };
  QDialog dialog(parent,Qt::Dialog|Qt::FramelessWindowHint);
  dialog.setObjectName("modifyDimension");
  if (viewer->window()->windowOpacity()==0) { dialog.setAttribute(Qt::WA_ShowWithoutActivating); dialog.setWindowOpacity(0); }
  dialog.setStyleSheet(theme::css("QDialog#modifyDimension { background: {panel}; border: 1px solid {line}; }"
      "QLineEdit#modifyValue { border: 1px solid {accent}; font-weight: 600; }"
      "QPushButton#applyDimension { color: {accentInk}; background: {accent}; }"));
  auto* lay=new QVBoxLayout(&dialog);
  lay->setContentsMargins(14,12,14,12);
  lay->setSpacing(7);
  auto* title=new QLabel("Modify  ·  "+d.label);
  auto titleFont=title->font();
  titleFont.setWeight(QFont::DemiBold);
  title->setFont(titleFont);
  title->setWordWrap(true);
  title->setTextFormat(Qt::PlainText);
  lay->addWidget(title);
  auto* context=new QLabel;
  context->setTextFormat(Qt::PlainText);
  context->setWordWrap(true);
  lay->addWidget(context);
  auto* mode=new QComboBox;
  mode->setObjectName("dimensionMode");
  if (linked) {
    for (const auto& n : names) {
      const QString key=QString::fromStdString(n);
      if (scope.contains(n) && scope[n].is_number() && mode->findData(key)<0)
        mode->addItem("Edit driver  ·  "+qualified(key),key);
    }
    mode->addItem("Edit equation",QString());
    mode->addItem("Make independent",QString("#"));
    if (!direct) mode->setCurrentIndex(mode->count()-2);
  }
  auto* cue=new QLabel("▾",mode);
  cue->setAttribute(Qt::WA_TransparentForMouseEvents);
  auto* modeLayout=new QHBoxLayout(mode);
  modeLayout->setContentsMargins(0,0,9,0);
  modeLayout->addStretch();
  modeLayout->addWidget(cue);
  mode->setVisible(linked);
  lay->addWidget(mode);
  auto* input=new DimensionInput;
  input->setObjectName("modifyValue");
  auto* complete=new QCompleter(&dialog);
  QStringList suggestions;
  for (auto it=scope.begin(); it!=scope.end(); ++it) suggestions<<"="+QString::fromStdString(it.key());
  complete->setModel(new QStringListModel(suggestions,complete));
  complete->setCaseSensitivity(Qt::CaseInsensitive);
  input->setCompleter(complete);
  lay->addWidget(input);
  auto* hint=new QLabel;
  hint->setTextFormat(Qt::PlainText);
  hint->setWordWrap(true);
  lay->addWidget(hint);
  auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
  auto* ok=buttons->button(QDialogButtonBox::Ok);
  ok->setObjectName("applyDimension");
  ok->setDefault(true);
  lay->addWidget(buttons);
  dialog.setFixedWidth(316);
  auto driver=[&](){return mode->currentData().toString();};
  auto reset=[&] {
    const auto n=driver();
    const bool driving=!n.isEmpty() && n!="#";
    QStringList uses;
    if (driving) {
      const auto key=n.toStdString();
      for (const auto& f : parsed.features) {
        const auto pid=f.part.empty() && !parsed.parts.empty()?"":f.part;
        if (!parsed.parameters.contains(key) && (pid.empty() && !parsed.parts.empty()?parsed.parts.front().id:pid)!=part.toStdString()) continue;
        std::function<bool(const json&)> references=[&](const json& v) {
          if (v.is_string()) {
            auto refs=cad::exprNames(v.get<std::string>());
            return std::find(refs.begin(),refs.end(),key)!=refs.end();
          }
          return v.is_structured() && std::any_of(v.begin(),v.end(),references);
        };
        if (references(f.data)) uses<<QString::fromStdString(f.name);
      }
    }
    QStringList refs;
    const auto build=model->last();
    const auto& params=build->partParams.count(part.toStdString())?build->partParams.at(part.toStdString()):build->params;
    for (const auto& name : names) if (scope.contains(name)) {
      QString line=qualified(QString::fromStdString(name));
      if (params.count(name)) line+=" = "+QString::number(params.at(name),'g',9);
      if (!refs.contains(line)) refs<<line;
    }
    context->setText((linked?raw+"  =  ":"")+QString::number(d.evaluated,'g',10)+" "+d.unit+
                     (refs.isEmpty() || direct ? QString() : "\n"+refs.join("   ·   "))+
                     (uses.empty()?QString():"\nUsed by "+uses.mid(0,4).join(", ")+(uses.size()>4?" …":"")));
    ok->setText(n=="#"?"Unlink":"OK");
    input->setText(driving ? showValue(scope[n.toStdString()]) : n=="#" ? QString::number(d.evaluated,'g',15) : linked?"="+raw:raw);
    input->selectAll();
    input->setFocus();
  };
  QTimer pending;
  pending.setSingleShot(true);
  pending.setInterval(260);
  json operation;
  int generation=0;
  const auto original=viewer->displayedResult();
  bool preview=false;
  auto position=[&] {
    dialog.adjustSize();
    QRect area=parent->screen()->availableGeometry();
    auto* window=viewer->window();
    const auto client=area.intersected(QRect(window->mapToGlobal(QPoint()),window->size())).adjusted(8,8,-8,-8);
    if (client.width()>=dialog.width() && client.height()>=dialog.height()) area=client;
    const int y=anchor.y()+dialog.height()+12<=area.bottom()?anchor.y()+12:anchor.y()-dialog.height()-12;
    dialog.move(qBound(area.left(),anchor.x()+12,qMax(area.left(),area.right()-dialog.width())),
                qBound(area.top(),y,qMax(area.top(),area.bottom()-dialog.height())));
  };
  auto validate=[&] {
    ++generation;
    pending.stop();
    ok->setEnabled(false);
    operation=nullptr;
    QString text=input->text().trimmed();
    const auto n=driver();
    const bool driving=!n.isEmpty() && n!="#";
    if (preview && original && version==model->version()) { QSignalBlocker block(viewer); viewer->showResult(original); preview=false; }
    if (text.startsWith('=')) text=text.mid(1).trimmed();
    if (n!="#" && text==(driving ? showValue(scope[n.toStdString()]) : raw)) { ok->setEnabled(true); hint->setText(n.isEmpty() && linked?"Edit the formula or choose a driver above.":"Enter a value or =equation"); position(); return; }
    try {
      if (text.isEmpty()) throw cad::ParseError("Enter a value or equation");
      const auto units=QRegularExpression(R"(^([+-]?[0-9]*[.]?[0-9]+) *(mm|cm|in|deg|°)$)").match(text);
      if (units.hasMatch()) {
        const QString u=units.captured(2);
        if ((!driving || direct) && ((u=="deg" || u=="°") != (d.unit=="°") || (!parameter && d.unit.isEmpty())))
          throw cad::ParseError("Check the units");
        text=QString::number(units.captured(1).toDouble()*(u=="in"?25.4:u=="cm"?10:1),'g',15);
      }
      bool numeric=false;
      double number=text.toDouble(&numeric);
      if (linked && n.isEmpty() && numeric) throw cad::ParseError("Choose Make independent to replace this equation.");
      if (n=="#" && !numeric) throw cad::ParseError("Enter an independent number.");
      const json value=numeric ? json(number) : json(text.toStdString());
      const QString target=driving?qualified(n):d.path;
      json op=(driving || parameter)?parameterEdit(doc,target,value):
          json{{"op","set"},{"id",d.id.toStdString()},{"path",d.path.toStdString()},{"value",value}};
      if (!driving && !parameter && d.path.startsWith("entities.")) {
        const int index=d.path.section('.',1,1).toInt();
        for (const auto& f : doc.at("features")) if (f.at("id")==d.id.toStdString()) {
          auto entity=f.at("entities").at(index);
          if (!entity.contains("free")) break;
          const auto key=d.path.section('.',2).toStdString();
          if (!entity.contains(key)) break;
          entity[key]=value;
          SketchEditor::constrainField(entity,key);
          op["path"]="entities."+std::to_string(index);
          op["value"]=entity;
          break;
        }
      }
      json next=doc;
      cad::applyOps(next,{op});
      const auto changed=cad::parseDocument(next.dump());
      auto params=cad::resolveParameters(changed.parameters);
      for (const auto& p : changed.parts)
        if (p.id==part.toStdString()) params=cad::resolvePartParameters(changed.parameters,p.parameters,p.id);
      number=cad::evalValue(driving?d.value:value,params,"dimension");
      if (!std::isfinite(number)) throw cad::ParseError("Invalid value");
      if (!parameter && d.path.startsWith("entities.") &&
          QStringList{"width","height","r","d"}.contains(d.path.section('.',-1)) && number<=0)
        throw cad::ParseError("Sketch size must be positive.");
      if (!parameter && d.path.section('.',-1).startsWith("count") && (number<2 || number!=std::round(number)))
        throw cad::ParseError("Pattern count must be a whole number of at least 2.");
      hint->setText(n=="#"?"This removes the link on this dimension.":"= "+QString::number(number,'g',12)+" "+d.unit);
      ok->setEnabled(true);
      if (next!=doc) { operation=op; pending.start(); }
    } catch (const std::exception& e) { hint->setText(QString::fromUtf8(e.what())); }
    position();
  };
  QObject::connect(input,&QLineEdit::textChanged,&dialog,validate);
  QObject::connect(mode,&QComboBox::currentIndexChanged,&dialog,[&]{reset();validate();});
  QObject::connect(model,&AppModel::docChanged,&dialog,&QDialog::reject);
  QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
  QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
  // Preview a copy on the kernel thread. Never touch document, undo, autosave
  // or the shared engine cache while a number is being typed.
  QObject::connect(&pending,&QTimer::timeout,&dialog,[&] {
    if (!original || viewer->sketchMode() || !operation.is_object() || original->version!=version) return;
    json next=doc;
    cad::applyOps(next,{operation});
    const auto folder=QFileInfo(model->path()).absolutePath().toStdString();
    model->onKernel<BuildPtr>([next,folder](cad::Kernel& k,BuildPtr)->BuildPtr {
      try {
        auto document=cad::parseDocument(next.dump());
        document.baseDir=folder;
        auto result=cad::Engine(k).rebuild(document);
        if (!result.ok() || !result.body) return {};
        auto b=std::make_shared<BuildResult>();
        b->body=result.body;
        b->faceOwner=result.faceOwner; b->faceLook=result.faceLook;
        b->parts=result.parts; b->features=result.features;
        b->bbox=k.bounds(b->body);
        b->faceCount=int(k.faces(b->body).size()); k.edges(b->body);
        return b;
      } catch (...) { return {}; }
    }).then(&dialog,[&,ticket=generation](BuildPtr b){
      if (ticket!=generation || version!=model->version()) return;
      if (b) { QSignalBlocker block(viewer); viewer->showResult(b); preview=true; }
      else hint->setText("Preview unavailable. Check the rebuild after applying.");
    });
  });
  reset();
  validate();
  position();
  const bool accepted=dialog.exec()==QDialog::Accepted;
  if (preview && version==model->version()) { QSignalBlocker block(viewer); viewer->showResult(original); }
  if (accepted && operation.is_object() && version==model->version()) commit(operation);
}
