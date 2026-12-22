#include "relay.h"
#include "mainwindow.h"
#include "stepcheck.h"
#include "flex.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUuid>

using cad::json;
namespace {
QString str(const std::string& t) { return QString::fromStdString(t); }
using Stamps = QMap<QString,QByteArray>;
struct Inputs {
  QString failure;
  Stamps stamps;
  QStringList steps;
  json doc;
};

// Snapshot the entire set of linked inputs, including nested references.
json collect(const QString& path, Inputs& in, int depth=0) {
  if (depth>8) throw std::runtime_error("Reference depth exceeds eight");
  if (in.stamps.contains(path)) return {};
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) throw std::runtime_error("Missing input: "+path.toStdString());
  auto bytes=f.readAll();
  if (f.error()!=QFileDevice::NoError) throw std::runtime_error("Read error: "+path.toStdString());
  in.stamps[path]=QCryptographicHash::hash(bytes,QCryptographicHash::Sha256);
  if (!path.endsWith(".cad.json",Qt::CaseInsensitive)) {
    if (path.endsWith(".step",Qt::CaseInsensitive) || path.endsWith(".stp",Qt::CaseInsensitive)) in.steps<<path;
    return {};
  }
  auto doc=json::parse(bytes.toStdString());
  cad::migrateDocument(doc);
  cad::parseDocument(doc.dump());
  const auto dir=QFileInfo(path).absoluteDir();
  for (const auto& feat:doc.at("features"))
    if (feat.value("type","")=="import" && !feat.value("suppressed",false))
      collect(QDir::cleanPath(dir.absoluteFilePath(str(feat.at("file").get<std::string>()))),in,depth+1);
  return doc;
}
Inputs inspect(const QString& path,const QString& base) {
  Inputs in;
  try {
    in.doc=collect(path,in);
    if (!base.isEmpty() && base.endsWith(".cad.json",Qt::CaseInsensitive)) {
      Inputs old;
      collect(base,old);
      for(auto it=old.stamps.cbegin();it!=old.stamps.cend();++it) {
        if(in.stamps.contains(it.key()) && in.stamps.value(it.key())!=it.value())
          throw std::runtime_error("A shared input changed during preparation. Stage again.");
        in.stamps.insert(it.key(),it.value());
      }
    }
  } catch (const std::exception& e) { in.failure=QString::fromUtf8(e.what()); }
  return in;
}
QString problem(const BuildResult& b) {
  if (!b.error.isEmpty()) return b.error;
  for (auto& f:b.features) if(f.status=="error") return str(f.id+": "+f.message);
  for (auto& p:b.parts) if(!p.error.empty()) return str(p.id+": "+p.error);
  for (auto& m:b.mates) if(!m.ok) return str(m.part+": "+m.message);
  for (auto& c:b.designChecks) if(!c.value("ok",false)) return str(c.dump()).left(400);
  return b.body ? QString() : QString("No solid");
}
}

struct Relay::Revision {
  QString job=QUuid::createUuid().toString(QUuid::WithoutBraces);
  QString sid, thread, base, path, state="preparing", reason;
  quint64 version=0;
  bool automatic=false;
  int done=0,total=0,checks=0;
  QMetaObject::Connection progress;
  Inputs inputs;
  QPromise<json> result;
  std::shared_ptr<AppModel> candidate;
  std::vector<std::map<std::string,cad::Frame>> frames;
  json report() const {
    return {{"job",job.toStdString()},{"state",state.toStdString()},{"file",path.toStdString()},
            {"progress",{done,total}},{"checks",state=="checking"?0:checks},{"poses",state=="checking"?0:frames.size()},{"reason",reason.toStdString()}};
  }
};

json Relay::publishRevision() {
  auto& r=*revision_;
  if (r.state=="published") return done(str(r.report().dump()));
  if (r.state!="ready" && r.state!="held") return done("Revision is "+r.state,true);
  auto* model=win_->model();
  r.reason=win_->switchBlocker();
  if (model->version()!=r.version || model->path()!=r.base) r.reason="Original model changed. Stage again.";
  if (r.reason.isEmpty()) {
    const auto now=inspect(r.path,r.base);
    if (!now.failure.isEmpty() || now.stamps!=r.inputs.stamps) r.reason="Linked inputs changed. Stage again.";
  }
  if (!r.reason.isEmpty()) {
    r.state="held";
    win_->noteStatus("Revision held · "+r.reason);
    return done(str(r.report().dump()),true);
  }
  r.state="published";
  lastEditPart_.clear();
  lastEditReport_.clear();
  win_->adoptRevision(*r.candidate);
  win_->studyFrames_=r.frames;
  emit editorChanged(r.sid,r.thread);
  return done(str(r.report().dump()));
}

QFuture<json> Relay::revisionTool(const QString& sid,const QString& name,const json& args) {
  auto reply=[this](QString msg,bool error=false){return QtFuture::makeReadyValueFuture(done(msg,error));};
  auto* model=win_->model();
  if (name=="cad_status") {
    const auto b=model->last();
    const bool current=b && b->version==model->version();
    json status={{"file",model->path().toStdString()},{"version",model->version()},{"dirty",model->dirty()},
                 {"busy",model->busy()},{"ready",current && problem(*b).isEmpty()},
                 {"blocker",win_->switchBlocker().toStdString()}};
    if(current) {
      status["faces"]=b->faceCount;
      status["error"]=problem(*b).toStdString();
      status["reused"]=b->reused;
      status["ms"]=b->ms;
    }
    if(revision_) status["stage"]=revision_->report();
    const auto fea=win_->physicsState();
    if(fea.is_object()) status["fea"]=fea;
    return reply(str(status.dump()));
  }
  if(name!="cad_stage") {
    if(!revision_ || sid!=revision_->sid || str(args.value("job",""))!=revision_->job) return reply("Unknown job for this session",true);
    if(name=="cad_publish") return QtFuture::makeReadyValueFuture(publishRevision());
    if(revision_->result.future().isFinished()) return reply(str(revision_->report().dump()),revision_->state=="failed" || revision_->state=="held");
    return revision_->result.future();
  }
  if(revision_ && !revision_->result.future().isFinished()) return reply("Another revision is building",true);
  if(model->version()!=args.at("version").get<quint64>() || model->path()!=str(args.at("base").get<std::string>()))
    return reply("The base changed. Check cad_status.",true);
  const auto path=QFileInfo(str(args.at("path").get<std::string>())).absoluteFilePath();
  if(!path.endsWith(".cad.json",Qt::CaseInsensitive)) return reply("Stage an assembly .cad.json file",true);
  const auto automatic=args.value("publish",true);
  const auto thread=str(args.value("threadId",""));
  auto r=std::make_shared<Revision>();
  r->sid=sid; r->base=model->path(); r->version=model->version(); r->path=path;
  r->automatic=automatic; r->thread=thread;
  if(revision_ && revision_->candidate) r->candidate=revision_->candidate;
  else r->candidate=std::make_shared<AppModel>();
  revision_=r;
  r->result.start();
  auto finish=[this,r](QString error) {
    disconnect(r->progress);
    r->reason=error;
    r->state=error.isEmpty() ? "ready" : "failed";
    if(!error.isEmpty()) win_->noteStatus("Revision failed · "+error.left(180));
    else win_->noteStatus("Revision checked · "+QFileInfo(r->path).fileName());
    r->result.addResult(error.isEmpty() && r->automatic ? publishRevision() : done(str(r->report().dump()),!error.isEmpty()));
    r->result.finish();
  };
  win_->noteStatus("Preparing "+QFileInfo(path).fileName());
  QtConcurrent::run(inspect,path,r->base).then(this,[this,r,finish](Inputs in) {
    try {
      if(!in.failure.isEmpty()) return finish(in.failure);
      for(const auto& f:in.steps) {
        auto err=stepcheck::check(f);
        if(!err.isEmpty()) return finish(err);
      }
      r->inputs=std::move(in);
      r->state="building";
      auto* candidate=r->candidate.get();
      r->progress=connect(candidate,&AppModel::progress,this,[this,weak=std::weak_ptr<Revision>(r)](int n,int total){
        auto job=weak.lock();
        if(!job || job!=revision_ || job->state!="building") return;
        job->done=n; job->total=total;
        win_->noteStatus(QString("Building %1 · %2/%3").arg(QFileInfo(job->path).fileName()).arg(n).arg(total));
      });
      candidate->load(r->inputs.doc,r->path);
      candidate->built().then(this,[this,r,finish](BuildPtr b){
        auto err=problem(*b);
        if(!err.isEmpty()) return finish(err);
        r->state="checking";
        win_->noteStatus("Checking "+QFileInfo(r->path).fileName());
        r->candidate->onKernel<QString>([r](cad::Kernel& k,BuildPtr build) {
          try {
            if(!k.isValid(build->body)) return QString("Invalid assembly geometry");
            auto d=cad::parseDocument(r->inputs.doc.dump());
            d.baseDir=QFileInfo(r->path).absolutePath().toStdString();
            auto study=d.design.value("validation",json::object());
            auto pairs=study.value("clearances",json::array());
            auto sweep=study.value("sweep",json::object());
            if(!pairs.is_array() || !sweep.is_object()) return QString("Invalid validation settings");
            int checks=int(build->designChecks.size());
            auto check=[&](const auto& parts) {
              for(const auto& pair:pairs) {
                auto shape=[&](const char* key) {
                  auto id=pair.at(key).template get<std::string>();
                  for(const auto& p:parts) if(p.id==id && p.shape) return p.shape;
                  throw std::invalid_argument("Missing clearance part "+id);
                };
                auto minimum=pair.at("min").template get<double>();
                if(!(minimum>0) || !(k.minDistance(shape("a"),shape("b"))>=minimum))
                  throw std::invalid_argument("Clearance failed "+pair.dump());
                ++checks;
              }
            };
            check(build->parts);
            decltype(r->frames) frames;
            if(!sweep.empty()) {
              const auto param=sweep.at("parameter").get<std::string>();
              int count=sweep.at("samples").get<int>();
              if(count<2 || count>1000 || !d.parameters.contains(param) || !d.parameters.at(param).is_number())
                return QString("Invalid sweep parameter or sample count");
              double from=sweep.at("from"),to=sweep.at("to");
              cad::Engine engine(k);
              for(int i=0;i<count;++i) {
                d.parameters[param]=from+(to-from)*i/(count-1);
                auto pose=engine.rebuild(d);
                if(!pose.ok() || !pose.body) return QString("Fold rebuild failed at sample %1").arg(i);
                for(auto& m:pose.mates) if(!m.ok) return str(m.message);
                for(auto& c:cad::designChecks(k,d,pose)) if(!c.value("ok",false)) return str(c.dump());
                check(pose.parts);
                auto& frame=frames.emplace_back();
                for(auto& p:pose.parts) {
                  if(!p.error.empty()) return str(p.error);
                  for(auto& base:build->parts) if(base.id==p.id && base.geometryKey!=p.geometryKey)
                    return QString("Motion replay requires rigid parts");
                  frame[p.id]=p.frame;
                }
                ++checks;
              }
            }
            r->checks=checks;
            r->frames=std::move(frames);
            return QString();
          } catch(const std::exception& e) {return QString::fromUtf8(e.what());}
        }).then(this,finish);
      });
    } catch(const std::exception& e) {finish(QString::fromUtf8(e.what()));}
  });
  return reply(str(r->report().dump()));
}
