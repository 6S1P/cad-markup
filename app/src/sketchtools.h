// Sketch tools that rewrite entities, as in SolidWorks: Trim, Extend, Offset, Mirror, Sketch
// Fillet, and the shapes the drawing tools make (slot, polygon). Pure functions on sketch JSON;
// they work on evaluated numbers, so the geometry they return is plain numbers.
#pragma once

#include <QPointF>
#include <QString>
#include <functional>
#include <optional>
#include <vector>

#include "sketchanalysis.h"

namespace sketchtools {

using cad::json;
// The value of a point ([x, y], numbers or expressions) and of a number field, in mm.
using PointOf = std::function<QPointF(const json&)>;
using NumberOf = std::function<double(const json& entity, const char* key)>;

struct Eval {
  PointOf point;
  NumberOf number;
};

// Straight slot between two arc centers, `halfWidth` to each side: a closed path.
json slot(QPointF a, QPointF b, double halfWidth);
// Regular polygon with `sides` corners, one of them at `vertex`.
json regularPolygon(QPointF center, QPointF vertex, int sides);

// A copy of `entity` mirrored about the line a-b.
std::optional<json> mirrored(const json& entity, QPointF a, QPointF b, const Eval& eval);
// `entity` moved `distance` outward (closed shapes) or to the left (lines), as a new entity.
std::optional<json> offset(const json& entity, double distance, const Eval& eval, QString* why = nullptr);
// Removes the piece of entity `index` (a line, or a straight segment of a polygon or path)
// under `at`, between the nearest crossings with the rest of the sketch. Returns what replaces
// the entity (0, 1 or 2 entities).
std::optional<std::vector<json>> trim(const json& entities, int index, QPointF at, const Eval& eval, QString* why = nullptr);
// Moves the end of a line (or open contour) nearest `at` to the next crossing ahead of it.
std::optional<json> extend(const json& entities, int index, QPointF at, const Eval& eval, QString* why = nullptr);
// Rounds the corner `field` ("a", "points.2", "start", "segments.1.line", ...) of a polygon or
// path with radius `r`: the corner becomes a tangent arc.
std::optional<json> fillet(const json& entity, const std::string& field, double r, const Eval& eval, QString* why = nullptr);
// Tangent Arc: an open path arc from p0 leaving along unit tangent t, ending at p1 (none if straight).
std::optional<json> tangentArc(QPointF p0, QPointF t, QPointF p1);
// Sketch Chamfer: the corner cut straight, d along each side.
std::optional<json> chamfer(const json& entity, const std::string& field, double d, const Eval& eval, QString* why = nullptr);

}  // namespace sketchtools
