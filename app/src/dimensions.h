#pragma once

#include "appmodel.h"
#include <QWidget>
#include <QHash>
#include <functional>

class Viewer;

// A displayed value always points to its original document field, even if
// selected through a consuming solid or another part in the assembly.
struct ModelDimension {
  QString id, path, label, unit = "mm";
  cad::json value;
  double evaluated = 0;
  cad::Vec3 a, b;
  QRectF hit;
  bool leader = false, reference = false;
};

class Dimensions : public QWidget {
public:
  explicit Dimensions(Viewer* view);
  QString feature;
  bool editing=false;
  QVector<ModelDimension> items;
  std::function<void(ModelDimension,QPoint)> modify;
  void refresh(const cad::json& doc, BuildPtr build);
  void clear();
  void draw(QPainter& painter);
protected:
  bool eventFilter(QObject*, QEvent*) override;
  void paintEvent(QPaintEvent*) override;
private:
  void align();
  Viewer* view_;
  QHash<QString,QPointF> offsets_;
  int hover_ = -1, drag_ = -1;
  QPointF press_;
};

cad::json dimensionField(const cad::json& feature, const QString& path);
cad::json parameterEdit(const cad::json& doc, const QString& qualified, const cad::json& value);
QString qualifiedDriver(const cad::json& doc, const QString& feature, const QString& name);
QString dimensionUnit(QString path);
void modifyDimension(QWidget* parent, QPoint anchor, AppModel* model, Viewer* viewer, ModelDimension d,
                     std::function<QString(const cad::json&)> commit);
