// Drawings (SolidWorks): a sheet with the standard views of the model (front, top, right,
// isometric) from hidden-line projection, overall dimensions, a title block, and PDF / DXF export.
#pragma once

#include <QDialog>
#include <QList>
#include <QPointF>
#include <QPointer>
#include <QString>

#include "appmodel.h"

// The sheet as primitives in mm (A3 landscape, y down), so the screen, PDF and DXF all draw the same.
struct SheetItem {
  enum Kind { Visible, Hidden, Dim, Frame, Text } kind = Visible;
  QList<QPointF> points;  // a polyline (Text: its anchor)
  QString text;
  double size = 3.5;  // text height
};

struct SheetData {
  double width = 420, height = 297;
  double scale = 1;  // sheet mm per model mm
  QList<SheetItem> items;
};

// Builds the sheet from the four projected views (front, top, right, iso) of a model.
SheetData makeSheet(const cad::View2D views[4], const QString& title, const QString& material, double massG, bool hidden);
// With more views: views[4] a section through the middle (sectionView, front to back at model
// y = sectionAt), and a detail view of the busiest spot of the front view at twice the scale.
struct DrawingOptions {
  bool hidden = true, section = false, detail = false;
  double sectionAt = 0;
};
SheetData makeSheet(const cad::View2D views[6], const QString& title, const QString& material, double massG, const DrawingOptions& options);

class DrawingSheetView : public QWidget {
public:
  explicit DrawingSheetView(QWidget* parent = nullptr) : QWidget(parent) {}
  void setSheet(const SheetData& s) { sheet_ = s; update(); }
  const SheetData& sheet() const { return sheet_; }

protected:
  void paintEvent(QPaintEvent*) override;

private:
  SheetData sheet_;
};

void paintSheet(class QPainter& p, const SheetData& s, double pxPerMm);
QString writePdf(const SheetData& s, const QString& path);  // "" or the error
QString writeDxf(const SheetData& s, const QString& path);

class DrawingDialog : public QDialog {
public:
  DrawingDialog(AppModel* model, const QString& title, QWidget* parent);
  // Builds the views on the kernel thread; done() runs on the UI thread when the sheet is ready.
  void rebuild(std::function<void()> done = {});
  const SheetData& sheet() const { return view_->sheet(); }

private:
  AppModel* model_;
  QString title_;
  DrawingSheetView* view_;
  bool hidden_ = true;

public:
  DrawingOptions options_;  // section / detail (set before rebuild())
};
