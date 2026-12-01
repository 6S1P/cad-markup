// Sketchbook sheets: blank 2D drawings in mm where the user sketches an idea for a new
// part (lines, rectangles, circles, arcs, dimensions, text). They live in the document
// ("sheets", like reference meshes; the engine ignores them) and go to Claude as design
// intent: the entities as text plus an image. The editor is sketchbook.h.
//
// A sheet: {"id", "name", "entities": [...]}, coordinates in mm, y up:
//   {"type": "line",   "a": [x, y], "b": [x, y]}
//   {"type": "rect",   "a": [x, y], "b": [x, y]}            opposite corners
//   {"type": "circle", "center": [x, y], "r": r}
//   {"type": "arc",    "center": [x, y], "r": r, "start": deg, "end": deg}   counter-clockwise
//   {"type": "dim",    "a": [x, y], "b": [x, y], "offset": mm, "text"?: "45"} a length; text = the value meant
//   {"type": "text",   "at": [x, y], "text": "...", "size": mm}
#pragma once

#include <QPointF>
#include <QRectF>
#include <QString>
#include <nlohmann/json.hpp>

namespace sheet {

using json = nlohmann::ordered_json;  // the same as cad::json

QPointF pt(const json& v);           // [x, y] -> point (0, 0 if missing)
json pt(QPointF p);                  // point -> [x, y], rounded to 0.01 mm
QString num(double v);               // 12.5, 40, -3.25 (no trailing zeros)
QRectF bounds(const json& sheet);    // of all entities (empty rect if none)
QString describe(const json& sheet, int number);  // the text Claude gets
QString summary(const json& sheet);  // "5 entities" / "empty"
int count(const json& sheet);
json make(const QString& id, const QString& name);
QString nextId(const json& sheets);  // "sheet1", "sheet2", ... not yet used

}  // namespace sheet
