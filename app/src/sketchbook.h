// The Sketchbook editor: one sheet (sheet.h) on a mm grid. Tools: select, line, rect,
// circle, arc, dim, text. Points snap to entity ends/centers, then to the grid (Shift: no
// snap). Wheel zooms at the cursor, middle/right drag pans, Esc cancels, Delete removes the
// selected entity, double-click a dimension or note to type its text.
// Every finished entity is emitted as a whole new sheet; the window turns that into a
// document edit, so it saves with the file and Ctrl+Z undoes it.
#pragma once

#include <QImage>
#include <QVector>
#include <QWidget>

#include "sheet.h"

class SheetView : public QWidget {
  Q_OBJECT
public:
  explicit SheetView(QWidget* parent = nullptr);
  void setSheet(const sheet::json& s);  // keeps zoom and pan when it's the same sheet
  QString sheetId() const { return QString::fromStdString(sheet_.value("id", "")); }
  const sheet::json& current() const { return sheet_; }
  void setTool(const QString& tool);
  QString tool() const { return tool_; }
  QString hint() const;
  void fit();
  QPointF toScreen(QPointF mm) const;
  QPointF toMm(QPointF px) const;
  // An image of the sheet for Claude (light, grid, dimensions), framed on its entities.
  static QImage render(const sheet::json& s, QSize size);

signals:
  void edited(const QString& sheetJson, const QString& label);
  void toolChanged(const QString& tool);
  void hintChanged(const QString& hint);

protected:
  void paintEvent(QPaintEvent*) override;
  void mousePressEvent(QMouseEvent*) override;
  void mouseMoveEvent(QMouseEvent*) override;
  void mouseReleaseEvent(QMouseEvent*) override;
  void mouseDoubleClickEvent(QMouseEvent*) override;
  void wheelEvent(QWheelEvent*) override;
  void keyPressEvent(QKeyEvent*) override;
  void resizeEvent(QResizeEvent*) override;

private:
  int needed() const;  // points this tool needs
  QPointF snap(QPointF px, bool free) const;
  void addPoint(QPointF mm);
  void commit(sheet::json e, const QString& label);
  int entityAt(QPointF px) const;
  void editText(int index);

  sheet::json sheet_ = sheet::json::object();
  QString tool_ = "line";
  double scale_ = 4;     // px per mm
  QPointF center_{0, 0};  // mm at the widget center
  QVector<QPointF> pts_;  // the entity being drawn (mm)
  QPointF hover_;
  bool hasHover_ = false;
  int selected_ = -1;
  bool panning_ = false;
  QPoint panFrom_, pressAt_;
  bool fitted_ = false;
};
