#include "mainwindow.h"
#include "panels.h"
#include "viewer.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {
// Use only the local installation or an explicit local override. Never accept
// a program, path, profile or command-line flag from the CAD file or relay.
QString studioExecutable() {
  const auto custom=qEnvironmentVariable("CAD_MARKUP_BAMBU_STUDIO");
  if (!custom.isEmpty()) {
    QFileInfo exe(custom);
    return exe.isAbsolute() && exe.isFile() && exe.isExecutable() ? exe.absoluteFilePath() : QString();
  }
#ifdef Q_OS_WIN
  for (const auto& root : {qEnvironmentVariable("ProgramFiles"), qEnvironmentVariable("ProgramW6432"),
                           qEnvironmentVariable("LOCALAPPDATA")+"/Programs"}) {
    if (root.isEmpty()) continue;
    QFileInfo exe(QDir(root),"Bambu Studio/bambu-studio.exe");
    if (exe.isFile()) return exe.absoluteFilePath();
  }
#endif
  return QStandardPaths::findExecutable("bambu-studio");
}
}

QFuture<MainWindow::BambuResult> MainWindow::openInBambu(const QString& part) {
  auto fail=[this](QString text) {
    noteStatus(text);
    return QtFuture::makeReadyValueFuture(BambuResult{false,text});
  };
  const auto build=model_->last();
  if (!build || model_->busy() || build->version!=model_->version())
    return fail("Wait for the current model to finish rebuilding.");
  if (!build->ok() || !build->body)
    return fail("Resolve the rebuild errors before opening a part in Bambu Studio.");
  if (!editId_.isEmpty() || !pendingFeature_.isEmpty())
    return fail("Finish the current feature edit first.");

  auto shape=build->body;
  QString name=QFileInfo(model_->path()).completeBaseName();
  name.remove(QRegularExpression(R"(\.cad$)",QRegularExpression::CaseInsensitiveOption));
  if (name.isEmpty()) name="Part";
  if (!build->parts.empty()) {
    QString id=part;
    if (id.isEmpty()) {
      QSet<QString> ids;
      auto addFeature=[&](const QString& feature) {
        if (auto* f=build->status(feature.toStdString())) ids.insert(QString::fromStdString(f->part));
      };
      for (const auto& p:tree_->selectedParts()) ids.insert(p);
      for (const auto& f:tree_->selectedIds()) addFeature(f);
      for (const auto& pick:viewer_->picks()) {
        if (pick.kind=="body") ids.insert(pick.feature);
        else if (pick.kind=="face") {
          for (const auto& p:build->parts)
            if (pick.index>=p.faceStart && pick.index<p.faceStart+p.faceCount) ids.insert(QString::fromStdString(p.id));
        } else if (pick.kind=="edge") addFeature(pick.feature);
        else return fail("Select one solid CAD part to open in Bambu Studio.");
      }
      if (ids.size()!=1 || ids.contains(QString()))
        return fail("Select exactly one assembly part or specify its part ID for Bambu Studio.");
      id=*ids.cbegin();
    }
    const cad::PartResult* target=nullptr;
    for (const auto& p:build->parts) if (p.id==id.toStdString()) target=&p;
    if (!target || !target->body || target->skeleton || !target->error.empty())
      return fail("No usable solid for part "+id+". Check the part ID and rebuild.");
    // Export in part coordinates, independent of assembly placement or animation.
    shape=target->body;
    name=QString::fromStdString(target->name);
    if (name.isEmpty()) name=id;
    if (name!=id) name+=" - "+id;
    if (!target->rev.empty()) name+=" rev"+QString::fromStdString(target->rev)+(target->modified?"-modified":"");
  } else if (!part.isEmpty()) {
    return fail("This is a standalone model. Omit the assembly part ID.");
  }
  const QString program=studioExecutable();
  if (program.isEmpty()) return fail("Bambu Studio was not found. Install it or set CAD_MARKUP_BAMBU_STUDIO to its executable.");

  // Studio may read the file after the launching process exits. Give each
  // handoff its own folder and retain successful snapshots in the OS temp area.
  auto folder=std::make_shared<QTemporaryDir>(QDir::tempPath()+"/CADMarkup-Bambu-XXXXXX");
  if (!folder->isValid()) return fail("Unable to create a temporary Bambu Studio folder.");
  name.replace(QRegularExpression("[^a-zA-Z0-9 _.-]+"),"_");
  name=name.simplified().left(90);
  const auto path=folder->filePath("Markup - "+name+".stl");
  noteStatus("Preparing "+name+" for Bambu Studio…");
  return model_->onKernel<QString>([shape,path,folder](cad::Kernel& kernel,BuildPtr) -> QString {
    try {
      if (kernel.solidCount(shape)!=1 || !kernel.isValid(shape))
        return "Bambu Studio needs one valid solid. Check the selected part.";
      kernel.writeStl(shape,path.toStdString(),0.05);
      if (QFileInfo(path).size()<=84) return "No printable triangles were generated.";
      return {};
    } catch (const std::exception& e) {return QString::fromUtf8(e.what());}
  }).then(this,[this,program,folder,path,name,version=build->version](QString error) {
    if (model_->version()!=version) error="The model changed. Open the updated part in Bambu Studio again.";
    if (error.isEmpty() && !QProcess::startDetached(program,{QDir::toNativeSeparators(path)},QFileInfo(program).absolutePath()))
      error="Could not start Bambu Studio. Check its installation.";
    if (error.isEmpty()) folder->setAutoRemove(false);
    BambuResult result{error.isEmpty(),error.isEmpty() ? "Sent "+name+" to Bambu Studio for manual slicing." : error};
    noteStatus(result.message);
    return result;
  });
}
