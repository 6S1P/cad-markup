#include "sketchanalysis.h"

#include <Eigen/Dense>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <map>
#include <optional>

namespace cad {
namespace {

struct Point {
  double x = 0, y = 0;
};

Point operator+(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }
Point operator-(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
Point operator*(Point a, double s) { return {a.x * s, a.y * s}; }
double dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
double cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }
double length(Point a) { return std::hypot(a.x, a.y); }
Point unit(Point a) {
  const double n = length(a);
  return n > 1e-9 ? a * (1 / n) : Point{};
}
Point normal(Point a) { return {-a.y, a.x}; }
// The angle from direction a to direction b, in (-pi, pi].
double angleBetween(Point a, Point b) { return std::atan2(cross(a, b), dot(a, b)); }
double wrapAngle(double angle) { return std::remainder(angle, 2 * M_PI); }

struct PathSegment {
  int start = -1, through = -1, end = -1;
  bool arc = false;
};

struct Entity {
  std::string type;
  std::vector<Point> points;
  std::vector<PathSegment> segments;
  double width = 0, height = 0, radius = 0;
  bool corner = false;  // rectangle: points[0] is the lower-left corner, not the center
};

using Geometry = std::vector<Entity>;

// The rectangle's center, for rectangles given by center or by corner.
Point center(const Entity& e) {
  return e.corner ? e.points[0] + Point{e.width / 2, e.height / 2} : e.points[0];
}

// One value the analysis may move: a point coordinate (x or y) or a size.
struct Variable {
  enum class Kind { X, Y, Width, Height, Radius } kind = Kind::X;
  int entity = -1, point = -1;
  double value = 0;
  // Where it is in the entity's JSON, to write a solved value back: the field ("a",
  // "points.2", "segments.0.arc.to", "width", "d"), the point component (0 = x, 1 = y, -1 =
  // a size) and the factor from the stored number to the value (0.5 for a diameter).
  std::string field;
  int component = -1;
  double scale = 1;
};

// A plain number is a dimension: it was typed on purpose (by the user or Claude), so it stays
// fixed. Only values the editor marked "free" (sketched by hand, never given a value) can move:
// "free": true frees every plain-number value of the entity, or "free": ["a", "width",
// "points.2", "segments.0.line", ...] frees the listed ones. Expressions are never free.
bool isFree(const json& entity, const std::string& field) {
  const auto it = entity.find("free");
  if (it == entity.end()) return false;
  if (it->is_boolean()) return it->get<bool>();
  if (!it->is_array()) return false;
  for (const json& item : *it)
    if (item.is_string() && item.get<std::string>() == field) return true;
  return false;
}

struct Ref {
  int entity = -1, segment = -1;
  std::string point;    // a point of the entity by its field ("a", "center", "points.2"), or ""
  int pointIndex = -1;  // that point in Entity::points
};

struct Relation {
  std::string type;
  Ref a, b, guide;
  int touchA = 0, touchB = 0;
  double value = 0;  // length, distance (mm) or angle (radians) of a dimension
  double side = 1;   // distance to a line: which side, as drawn
  // parallel / perpendicular / collinear: the angle from a to b to aim for (the nearest one
  // allowed, from the sketch as drawn), so the solver turns b the short way.
  double targetAngle = 0;
};

struct ConstraintGroup {
  int first = 0, count = 0;
  std::vector<int> entities;
};

double number(const json& value, const Params& params) {
  return evalValue(value, params, "sketch definition");
}

struct Model {
  Geometry geometry;
  std::vector<std::map<std::string, int>> pointFields;  // per entity: field -> point index
  std::vector<Variable> variables;
  std::vector<Relation> relations;

  // `field` names the value inside its entity ("a", "center", "points.2", "segments.0.line",
  // "segments.1.arc.to"), as listed in the entity's "free" mark.
  int addPoint(int entity, const json& source, const json& value, const std::string& field, const Params& params) {
    if (!value.is_array() || value.size() != 2) throw FeatureError("a sketch point must be [x, y]");
    Point p{number(value[0], params), number(value[1], params)};
    const int index = int(geometry[size_t(entity)].points.size());
    geometry[size_t(entity)].points.push_back(p);
    pointFields[size_t(entity)][field] = index;
    if (isFree(source, field)) {
      if (value[0].is_number()) variables.push_back({Variable::Kind::X, entity, index, p.x, field, 0, 1});
      if (value[1].is_number()) variables.push_back({Variable::Kind::Y, entity, index, p.y, field, 1, 1});
    }
    return index;
  }

  int addFixedPoint(int entity, Point p, const std::string& field) {
    const int index = int(geometry[size_t(entity)].points.size());
    pointFields[size_t(entity)][field] = index;
    geometry[size_t(entity)].points.push_back(p);
    return index;
  }

  double addSize(int entity, const json& source, const std::string& field, Variable::Kind kind, double scale, const Params& params) {
    const json& value = source.at(field);
    const double size = number(value, params) * scale;
    if (value.is_number() && isFree(source, field)) variables.push_back({kind, entity, -1, size, field, -1, scale});
    return size;
  }

  void load(const json& entities, const Params& params) {
    if (!entities.is_array()) throw FeatureError("sketch \"entities\" must be an array");
    geometry.resize(entities.size());
    pointFields.resize(entities.size());
    for (int i = 0; i < int(entities.size()); ++i) {
      const json& source = entities[size_t(i)];
      Entity& out = geometry[size_t(i)];
      out.type = source.value("type", "");
      if (out.type == "line") {
        addPoint(i, source, source.at("a"), "a", params);
        addPoint(i, source, source.at("b"), "b", params);
      } else if (out.type == "circle") {
        if (source.contains("center")) addPoint(i, source, source["center"], "center", params);
        else addFixedPoint(i, {}, "center");
        out.radius = source.contains("d") ? addSize(i, source, "d", Variable::Kind::Radius, 0.5, params)
                                          : addSize(i, source, "r", Variable::Kind::Radius, 1, params);
      } else if (out.type == "rectangle") {
        out.width = addSize(i, source, "width", Variable::Kind::Width, 1, params);
        out.height = addSize(i, source, "height", Variable::Kind::Height, 1, params);
        if (source.contains("center")) {
          addPoint(i, source, source["center"], "center", params);
        } else if (source.contains("corner")) {
          addPoint(i, source, source["corner"], "corner", params);
          out.corner = true;
        } else {
          addFixedPoint(i, {}, "center");
        }
        out.segments.resize(4);
      } else if (out.type == "point") {
        addPoint(i, source, source.at("at"), "at", params);
      } else if (out.type == "polygon") {
        const json& points = source.at("points");
        for (size_t k = 0; k < points.size(); ++k) addPoint(i, source, points[k], "points." + std::to_string(k), params);
      } else if (out.type == "path") {
        int start = addPoint(i, source, source.at("start"), "start", params);
        const json& segments = source.at("segments");
        for (size_t k = 0; k < segments.size(); ++k) {
          const json& segment = segments[k];
          const std::string prefix = "segments." + std::to_string(k);
          if (segment.contains("line")) {
            const int end = addPoint(i, source, segment["line"], prefix + ".line", params);
            out.segments.push_back({start, -1, end, false});
            start = end;
          } else {
            const int through = addPoint(i, source, segment.at("arc").at("through"), prefix + ".arc.through", params);
            const int end = addPoint(i, source, segment.at("arc").at("to"), prefix + ".arc.to", params);
            out.segments.push_back({start, through, end, true});
            start = end;
          }
        }
      } else {
        throw FeatureError("unknown sketch entity \"" + out.type + "\"");
      }
    }
  }
};

Ref ref(const json& value, const json& entities) {
  Ref out;
  if (value.is_number_integer()) {
    out.entity = value.get<int>();
  } else if (value.is_object() && value.contains("entity")) {
    out.segment = value.value("segment", -1);
    out.point = value.value("point", "");
    if (value["entity"].is_number_integer()) {
      out.entity = value["entity"].get<int>();
    } else if (value["entity"].is_string()) {
      const std::string id = value["entity"].get<std::string>();
      for (size_t i = 0; i < entities.size(); ++i) {
        if (entities[i].value("id", "") == id) {
          out.entity = int(i);
          break;
        }
      }
    } else {
      throw FeatureError("a sketch relation reference needs a stable entity id");
    }
  } else {
    throw FeatureError("a sketch relation reference needs a stable entity id");
  }
  if (out.entity < 0 || size_t(out.entity) >= entities.size()) throw FeatureError("a sketch relation refers to a missing entity");
  return out;
}

struct Line {
  Point a, b;
};

std::optional<Line> line(const Geometry& geometry, Ref ref) {
  if (!ref.point.empty()) return std::nullopt;  // a point of the entity, not the entity
  const Entity& e = geometry[size_t(ref.entity)];
  if (e.type == "line") return Line{e.points[0], e.points[1]};
  if (e.type == "rectangle") {
    if (ref.segment < 0 || ref.segment > 3) throw FeatureError("a rectangle relation must select a side from 0 to 3");
    const Point c = center(e);
    const Point p[4] = {{c.x - e.width / 2, c.y - e.height / 2}, {c.x + e.width / 2, c.y - e.height / 2},
                        {c.x + e.width / 2, c.y + e.height / 2}, {c.x - e.width / 2, c.y + e.height / 2}};
    return Line{p[size_t(ref.segment)], p[size_t((ref.segment + 1) % 4)]};
  }
  if (e.type == "path") {
    if (ref.segment < 0 || size_t(ref.segment) >= e.segments.size()) throw FeatureError("a path relation refers to a missing segment");
    const PathSegment& segment = e.segments[size_t(ref.segment)];
    if (segment.arc) throw FeatureError("a path relation must select a straight segment");
    return Line{e.points[size_t(segment.start)], e.points[size_t(segment.end)]};
  }
  return std::nullopt;
}

std::optional<Entity> circle(const Geometry& geometry, Ref ref) {
  if (!ref.point.empty()) return std::nullopt;
  const Entity& e = geometry[size_t(ref.entity)];
  if (e.type != "circle") return std::nullopt;
  return e;
}

// A point a dimension measures from: a named point of an entity, or a circle's center.
std::optional<Point> pointOf(const Geometry& geometry, Ref ref) {
  const Entity& e = geometry[size_t(ref.entity)];
  if (ref.pointIndex >= 0) return e.points[size_t(ref.pointIndex)];
  if (e.type == "circle") return e.points[0];
  return std::nullopt;
}

Point reflect(Point p, Point a, Point b) {
  const Point d = unit(b - a);
  const Point q = p - a;
  return a + d * (2 * dot(q, d)) - q;
}

bool isDimension(const std::string& type) { return type == "length" || type == "distance" || type == "angle"; }

std::vector<Relation> prepareRelations(const json& source, const json& entities, const Model& model, const Params& params) {
  const Geometry& geometry = model.geometry;
  if (source.is_null()) return {};
  if (!source.is_array()) throw FeatureError("sketch \"relations\" must be an array");
  std::vector<Relation> out;
  for (const json& item : source) {
    Relation relation;
    relation.type = item.value("type", "");
    relation.a = ref(item.at("a"), entities);
    const bool single = relation.type == "length" || relation.type == "horizontal" || relation.type == "vertical";
    relation.b = single && !item.contains("b") ? relation.a : ref(item.at("b"), entities);
    if (relation.type == "symmetric") relation.guide = ref(item.at("guide"), entities);
    for (Ref* r : {&relation.a, &relation.b}) {
      if (r->point.empty()) continue;
      const auto& fields = model.pointFields[size_t(r->entity)];
      const auto it = fields.find(r->point);
      if (it == fields.end()) throw FeatureError("a sketch dimension refers to a missing point \"" + r->point + "\"");
      r->pointIndex = it->second;
    }
    if (isDimension(relation.type)) {
      if (!item.contains("value")) throw FeatureError("a " + relation.type + " dimension needs a \"value\"");
      relation.value = evalValue(item["value"], params, "sketch " + relation.type);
      if (relation.type == "angle") relation.value *= M_PI / 180;
      else if (relation.value < 0) throw FeatureError("a sketch " + relation.type + " must not be negative");
    }
    const auto a = line(geometry, relation.a), b = line(geometry, relation.b);
    if (relation.type == "distance") {  // which side of a line the other entity is on, as drawn
      const auto pa = pointOf(geometry, relation.a), pb = pointOf(geometry, relation.b);
      double c = 0;
      if (pa && b) c = cross(b->b - b->a, *pa - b->a);
      else if (a && pb) c = cross(a->b - a->a, *pb - a->a);
      else if (a && b) c = cross(a->b - a->a, (b->a + b->b) * 0.5 - a->a);
      relation.side = c < 0 ? -1 : 1;
    }
    if (relation.type == "angle" && a && b) {  // the nearest of the four ways two lines make that angle
      const double angle = angleBetween(a->b - a->a, b->b - b->a);
      double best = 1e300;
      for (double candidate : {relation.value, -relation.value, M_PI - relation.value, relation.value - M_PI}) {
        const double off = std::abs(wrapAngle(angle - candidate));
        if (off < best) { best = off; relation.targetAngle = candidate; }
      }
    }
    if (a && b && (relation.type == "parallel" || relation.type == "perpendicular" || relation.type == "collinear")) {
      const double angle = angleBetween(a->b - a->a, b->b - b->a);
      const double offset = relation.type == "perpendicular" ? M_PI / 2 : 0;
      const double k = (angle - offset) / M_PI;  // a tie (exactly between) keeps b's direction
      relation.targetAngle = offset + M_PI * (k > 0 ? std::ceil(k - 0.5) : std::floor(k + 0.5));
    }
    if ((relation.type == "touch" || relation.type == "tangent")) {
      if (a && b) {
        double best = 1e300;
        const Point ends[2] = {a->a, a->b};
        const Point moved[2] = {b->a, b->b};
        for (int bi = 0; bi < 2; ++bi) {
          for (int ai = 0; ai < 2; ++ai) {
            const double distance = length(moved[bi] - ends[ai]);
            if (distance < best) {
              best = distance;
              relation.touchA = ai;
              relation.touchB = bi;
            }
          }
        }
      }
    }
    out.push_back(std::move(relation));
  }
  return out;
}

void append(std::vector<double>& rows, std::initializer_list<double> values) {
  rows.insert(rows.end(), values.begin(), values.end());
}

std::vector<double> relationRows(const Relation& relation, const Geometry& geometry) {
  std::vector<double> rows;
  const auto a = line(geometry, relation.a), b = line(geometry, relation.b);
  const auto ca = circle(geometry, relation.a), cb = circle(geometry, relation.b);
  const std::string& type = relation.type;
  if (type == "parallel" || type == "perpendicular") {
    if (!a || !b) throw FeatureError(type + " needs two lines");
    // An angle (not a cross product): turning a line always changes it, shrinking never does.
    rows.push_back(wrapAngle(angleBetween(a->b - a->a, b->b - b->a) - relation.targetAngle));
    return rows;
  }
  if (type == "collinear") {
    if (!a || !b) throw FeatureError("collinear needs two lines");
    const Point direction = unit(a->b - a->a);
    append(rows, {wrapAngle(angleBetween(a->b - a->a, b->b - b->a) - relation.targetAngle), cross(direction, b->a - a->a)});
    return rows;
  }
  if (type == "horizontal" || type == "vertical") {  // a line, or two points (level / plumb)
    const auto pa = pointOf(geometry, relation.a), pb = pointOf(geometry, relation.b);
    Point d;
    if (a && relation.a.entity == relation.b.entity && relation.a.segment == relation.b.segment) d = a->b - a->a;
    else if (pa && pb) d = *pb - *pa;
    else throw FeatureError(type + " needs a line or two points");
    rows.push_back(type == "horizontal" ? d.y : d.x);
    return rows;
  }
  if (type == "coincident") {  // two points in the same place, or a point on a line / circle
    const bool namedA = relation.a.pointIndex >= 0, namedB = relation.b.pointIndex >= 0;
    const auto pa = pointOf(geometry, relation.a), pb = pointOf(geometry, relation.b);
    // A named point and a whole line or circle (a circle alone counts as its edge here).
    if (namedA != namedB) {
      const Point p = namedA ? *pa : *pb;
      const Ref other = namedA ? relation.b : relation.a;
      if (const auto l = line(geometry, other)) {
        rows.push_back(cross(unit(l->b - l->a), p - l->a));
        return rows;
      }
      if (const auto c = circle(geometry, other)) {
        rows.push_back(length(p - c->points[0]) - c->radius);
        return rows;
      }
    }
    if (!pa || !pb) throw FeatureError("coincident needs two points, or a point and a line or circle");
    append(rows, {pb->x - pa->x, pb->y - pa->y});
    return rows;
  }
  if (type == "midpoint") {  // a point at the middle of a line
    const auto pa = pointOf(geometry, relation.a), pb = pointOf(geometry, relation.b);
    const auto l = pa ? line(geometry, relation.b) : line(geometry, relation.a);
    const auto p = pa ? pa : pb;
    if (!p || !l) throw FeatureError("midpoint needs a point and a line");
    const Point m = (l->a + l->b) * 0.5;
    append(rows, {p->x - m.x, p->y - m.y});
    return rows;
  }
  if (type == "concentric") {  // two circles (or a circle and a point) on one center
    const auto ca = circle(geometry, relation.a), cb = circle(geometry, relation.b);
    const auto pa = ca ? std::optional<Point>(ca->points[0]) : pointOf(geometry, relation.a);
    const auto pb = cb ? std::optional<Point>(cb->points[0]) : pointOf(geometry, relation.b);
    if (!pa || !pb || (!ca && !cb)) throw FeatureError("concentric needs two circles, or a circle and a point");
    append(rows, {pb->x - pa->x, pb->y - pa->y});
    return rows;
  }
  if (type == "length") {
    if (!a) throw FeatureError("a length dimension needs a line or a straight segment");
    rows.push_back(length(a->b - a->a) - relation.value);
    return rows;
  }
  if (type == "distance") {
    const auto pa = pointOf(geometry, relation.a), pb = pointOf(geometry, relation.b);
    if (pa && pb) rows.push_back(length(*pb - *pa) - relation.value);
    else if (pa && b) rows.push_back(relation.side * cross(unit(b->b - b->a), *pa - b->a) - relation.value);
    else if (a && pb) rows.push_back(relation.side * cross(unit(a->b - a->a), *pb - a->a) - relation.value);
    else if (a && b) rows.push_back(relation.side * cross(unit(a->b - a->a), (b->a + b->b) * 0.5 - a->a) - relation.value);
    else throw FeatureError("a distance needs two points, a point and a line, or two lines (a circle counts as its center)");
    return rows;
  }
  if (type == "angle") {
    if (!a || !b) throw FeatureError("an angle needs two lines");
    rows.push_back(wrapAngle(angleBetween(a->b - a->a, b->b - b->a) - relation.targetAngle));
    return rows;
  }
  if (type == "equal") {
    if (a && b) rows.push_back(length(b->b - b->a) - length(a->b - a->a));
    else if (ca && cb) rows.push_back(cb->radius - ca->radius);
    else throw FeatureError("equal needs two lines or two circles");
    return rows;
  }
  if (type == "touch" || type == "tangent") {
    if (a && b) {
      const Point ends[2] = {a->a, a->b};
      const Point moved[2] = {b->a, b->b};
      const Point delta = moved[relation.touchB] - ends[relation.touchA];
      append(rows, {delta.x, delta.y});
      return rows;
    }
    if (a && cb) {
      const Point d = unit(a->b - a->a), n = normal(d);
      const Point projection = a->a + d * dot(cb->points[0] - a->a, d);
      const double side = dot(cb->points[0] - projection, n) < 0 ? -1 : 1;
      rows.push_back(dot(cb->points[0] - projection, n) - side * cb->radius);
      return rows;
    }
    if (ca && b) {
      const Point d = unit(b->b - b->a), n = normal(d);
      const Point projection = b->a + d * dot(ca->points[0] - b->a, d);
      const double side = dot(ca->points[0] - projection, n) < 0 ? -1 : 1;
      rows.push_back(dot(ca->points[0] - projection, n) - side * ca->radius);
      return rows;
    }
    if (ca && cb) {
      const double distance = length(cb->points[0] - ca->points[0]);
      const double target = distance < std::abs(ca->radius - cb->radius) ? std::abs(ca->radius - cb->radius)
                                                                       : ca->radius + cb->radius;
      rows.push_back(distance - target);
      return rows;
    }
    throw FeatureError("touch needs two lines, two circles, or a line and a circle");
  }
  if (type == "symmetric") {
    const auto guide = line(geometry, relation.guide);
    if (!guide) throw FeatureError("symmetry needs a guide line");
    const Entity& source = geometry[size_t(relation.a.entity)];
    const Entity& target = geometry[size_t(relation.b.entity)];
    if (source.type != target.type) throw FeatureError("symmetric entities must have the same type");
    auto mirrorPoint = [&](int index) {
      const Point delta = target.points[size_t(index)] - reflect(source.points[size_t(index)], guide->a, guide->b);
      append(rows, {delta.x, delta.y});
    };
    if (source.type == "line") {
      mirrorPoint(0);
      mirrorPoint(1);
    } else if (source.type == "circle") {
      mirrorPoint(0);
      rows.push_back(target.radius - source.radius);
    } else if (source.type == "rectangle") {
      const Point delta = center(target) - reflect(center(source), guide->a, guide->b);
      append(rows, {delta.x, delta.y});
      append(rows, {target.width - source.width, target.height - source.height});
    } else if (source.type == "polygon" || source.type == "path") {
      if (source.points.size() != target.points.size()) throw FeatureError("symmetric entities must have matching geometry");
      for (int i = 0; i < int(source.points.size()); ++i) mirrorPoint(i);
    } else {
      throw FeatureError("symmetry supports lines, circles, rectangles, polygons and paths");
    }
    return rows;
  }
  throw FeatureError("unknown sketch relation \"" + type + "\"");
}

// The geometry with the variables set to `values`.
Geometry withValues(const Eigen::VectorXd& values, const Model& model) {
  Geometry geometry = model.geometry;
  for (size_t i = 0; i < model.variables.size(); ++i) {
    const Variable& variable = model.variables[i];
    Entity& entity = geometry[size_t(variable.entity)];
    const double value = values[Eigen::Index(i)];
    switch (variable.kind) {
      case Variable::Kind::X: entity.points[size_t(variable.point)].x = value; break;
      case Variable::Kind::Y: entity.points[size_t(variable.point)].y = value; break;
      case Variable::Kind::Width: entity.width = value; break;
      case Variable::Kind::Height: entity.height = value; break;
      case Variable::Kind::Radius: entity.radius = value; break;
    }
  }
  return geometry;
}

Eigen::VectorXd residuals(const Eigen::VectorXd& values, const Model& model, std::vector<ConstraintGroup>* groups = nullptr) {
  const Geometry geometry = withValues(values, model);
  std::vector<double> rows;
  for (const Relation& relation : model.relations) {
    const int first = int(rows.size());
    const std::vector<double> added = relationRows(relation, geometry);
    rows.insert(rows.end(), added.begin(), added.end());
    if (groups) {
      std::vector<int> entities{relation.a.entity, relation.b.entity};
      if (relation.type == "symmetric") entities.push_back(relation.guide.entity);
      groups->push_back({first, int(added.size()), std::move(entities)});
    }
  }
  Eigen::VectorXd out(Eigen::Index(rows.size()));
  for (size_t i = 0; i < rows.size(); ++i) out[Eigen::Index(i)] = rows[i];
  return out;
}

}  // namespace

SketchDefinition analyzeSketchDefinition(const json& entities, const json& relations, const Params& params) {
  Model model;
  model.load(entities, params);
  model.relations = prepareRelations(relations, entities, model, params);

  SketchDefinition out;
  out.entities.resize(model.geometry.size());
  for (SketchEntityDefinition& entity : out.entities) entity.underdefined = false;
  const int n = int(model.variables.size());
  Eigen::VectorXd initial(n);
  for (int i = 0; i < n; ++i) initial[i] = model.variables[size_t(i)].value;

  std::vector<ConstraintGroup> groups;
  const Eigen::VectorXd baseResidual = residuals(initial, model, &groups);
  for (const ConstraintGroup& group : groups) {
    bool conflict = false;
    for (int i = 0; i < group.count; ++i) conflict = conflict || std::abs(baseResidual[group.first + i]) > 1e-4;
    if (!conflict) continue;
    out.conflicting = true;
    for (int entity : group.entities) out.entities[size_t(entity)].conflicting = true;
  }

  if (n == 0) {
    for (size_t i = 0; i < model.geometry.size(); ++i) {
      const Entity& entity = model.geometry[i];
      if (entity.type == "path") out.entities[i].segments.assign(entity.segments.size(), false);
      else if (entity.type == "rectangle") out.entities[i].segments.assign(4, false);
    }
    return out;
  }
  // The directions the free values can move in while every relation still holds. With no
  // relations, every free value moves on its own.
  Eigen::MatrixXd nullspace = Eigen::MatrixXd::Identity(n, n);
  if (baseResidual.size() > 0) {
    Eigen::MatrixXd jacobian(baseResidual.size(), n);
    for (int column = 0; column < n; ++column) {
      const double step = 1e-5 * std::max(1.0, std::abs(initial[column]));
      Eigen::VectorXd plus = initial, minus = initial;
      plus[column] += step;
      minus[column] -= step;
      jacobian.col(column) = (residuals(plus, model) - residuals(minus, model)) / (2 * step);
    }
    const Eigen::JacobiSVD<Eigen::MatrixXd> svd(jacobian, Eigen::ComputeFullV);
    const auto singular = svd.singularValues();
    const double largest = singular.size() ? singular[0] : 0;
    const double tolerance = 1e-9 * std::max(1.0, largest);
    int rank = 0;
    for (int i = 0; i < singular.size(); ++i) {
      if (singular[i] > tolerance) ++rank;
    }
    nullspace = svd.matrixV().rightCols(n - rank);
  }
  out.degreesOfFreedom = int(nullspace.cols());

  std::vector<std::vector<bool>> pointMobility(model.geometry.size());
  std::vector<bool> sizeMobility(model.geometry.size(), false);  // width, height or radius can move
  for (size_t i = 0; i < model.geometry.size(); ++i) pointMobility[i].resize(model.geometry[i].points.size());
  for (int variableIndex = 0; variableIndex < n; ++variableIndex) {
    if (nullspace.row(variableIndex).norm() <= 1e-7) continue;
    const Variable& variable = model.variables[size_t(variableIndex)];
    if (variable.point >= 0) pointMobility[size_t(variable.entity)][size_t(variable.point)] = true;
    else sizeMobility[size_t(variable.entity)] = true;
  }
  for (size_t i = 0; i < model.geometry.size(); ++i) {
    const Entity& entity = model.geometry[i];
    SketchEntityDefinition& definition = out.entities[i];
    definition.underdefined = sizeMobility[i] ||
                              std::find(pointMobility[i].begin(), pointMobility[i].end(), true) != pointMobility[i].end();
    if (entity.type == "path") {
      for (const PathSegment& segment : entity.segments) {
        const bool moving = pointMobility[i][size_t(segment.start)] || pointMobility[i][size_t(segment.end)] ||
                            (segment.through >= 0 && pointMobility[i][size_t(segment.through)]);
        definition.segments.push_back(moving);
      }
    } else if (entity.type == "rectangle") {
      definition.segments.assign(4, definition.underdefined);
    }
  }
  return out;
}

namespace {

// Numerical Jacobian of f at x (central differences).
template <class F>
Eigen::MatrixXd jacobianOf(const F& f, const Eigen::VectorXd& x, Eigen::Index rows) {
  Eigen::MatrixXd j(rows, x.size());
  for (Eigen::Index c = 0; c < x.size(); ++c) {
    const double step = 1e-6 * std::max(1.0, std::abs(x[c]));
    Eigen::VectorXd plus = x, minus = x;
    plus[c] += step;
    minus[c] -= step;
    j.col(c) = (f(plus) - f(minus)) / (2 * step);
  }
  return j;
}

// Gauss-Newton with a halving line search: least-squares steps (minimum norm where the rows
// leave freedom). Returns the best x found.
template <class F>
Eigen::VectorXd gaussNewton(const F& f, Eigen::VectorXd x, int iterations, double tolerance) {
  Eigen::VectorXd fx = f(x);
  for (int it = 0; it < iterations && fx.norm() > tolerance; ++it) {
    const Eigen::MatrixXd j = jacobianOf(f, x, fx.size());
    const Eigen::VectorXd dx = j.jacobiSvd(Eigen::ComputeThinU | Eigen::ComputeThinV).solve(-fx);
    double t = 1;
    bool better = false;
    while (t > 1e-6) {
      const Eigen::VectorXd next = x + t * dx;
      const Eigen::VectorXd fn = f(next);
      if (fn.norm() < fx.norm()) {
        x = next;
        fx = fn;
        better = true;
        break;
      }
      t /= 2;
    }
    if (!better || t * dx.norm() < 1e-13) break;
  }
  return x;
}

// The JSON value a variable lives in ("points.2" -> entity["points"][2]).
json& locate(json& entity, const std::string& field) {
  json* at = &entity;
  size_t start = 0;
  while (start <= field.size()) {
    const size_t dot = field.find('.', start);
    const std::string part = field.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
    if (!part.empty() && std::isdigit(static_cast<unsigned char>(part[0]))) at = &(*at)[size_t(std::stoul(part))];
    else at = &(*at)[part];
    if (dot == std::string::npos) break;
    start = dot + 1;
  }
  return *at;
}

double tidy(double v) {
  const double r = std::round(v * 1e9) / 1e9;  // 4.999999999999 -> 5
  return r == 0 ? 0.0 : r;
}

}  // namespace

double measureSketch(const json& entities, json dimension, const Params& params) {
  Model model;
  model.load(entities, params);
  const std::string type = dimension.value("type", "");
  if (!isDimension(type)) throw FeatureError("only length, distance and angle dimensions can be measured");
  dimension["value"] = 0;
  const Relation relation = prepareRelations(json::array({dimension}), entities, model, params)[0];
  if (type == "angle") {
    const auto a = line(model.geometry, relation.a), b = line(model.geometry, relation.b);
    if (!a || !b) throw FeatureError("an angle needs two lines");
    const double angle = std::abs(angleBetween(a->b - a->a, b->b - b->a));
    return std::min(angle, M_PI - angle) * 180 / M_PI;
  }
  return std::abs(relationRows(relation, model.geometry)[0]);
}

SketchSolve solveSketch(json& entities, const json& relations, const Params& params, const SketchDrag* drag) {
  Model model;
  model.load(entities, params);
  model.relations = prepareRelations(relations, entities, model, params);
  SketchSolve out;
  const int n = int(model.variables.size());
  Eigen::VectorXd x0(n);
  for (int i = 0; i < n; ++i) x0[i] = model.variables[size_t(i)].value;

  // The dragged point's variables (a point with no free coordinate does not move).
  int dragX = -1, dragY = -1;
  if (drag) {
    for (int i = 0; i < n; ++i) {
      const Variable& v = model.variables[size_t(i)];
      if (v.entity != drag->entity || v.field != drag->field) continue;
      if (v.component == 0) dragX = i;
      if (v.component == 1) dragY = i;
    }
    if (dragX < 0 && dragY < 0) {
      out.message = "this point is fixed by its numbers; change its dimension instead";
      return out;
    }
  }
  if (model.relations.empty() && !drag) return out;

  // Free straight edges keep their length where they can: without this, the closest solution
  // can shrink a line to a point to make it parallel.
  struct Edge {
    int entity, a, b;
    double length;
  };
  std::vector<Edge> edges;
  std::vector<std::vector<bool>> moves(model.geometry.size());
  for (size_t e = 0; e < model.geometry.size(); ++e) moves[e].assign(model.geometry[e].points.size(), false);
  for (const Variable& v : model.variables)
    if (v.point >= 0) moves[size_t(v.entity)][size_t(v.point)] = true;
  for (int e = 0; e < int(model.geometry.size()); ++e) {
    const Entity& entity = model.geometry[size_t(e)];
    auto add = [&](int a, int b) {
      if (moves[size_t(e)][size_t(a)] || moves[size_t(e)][size_t(b)])
        edges.push_back({e, a, b, length(entity.points[size_t(b)] - entity.points[size_t(a)])});
    };
    if (entity.type == "line") add(0, 1);
    else if (entity.type == "polygon")
      for (int k = 0; k < int(entity.points.size()); ++k) add(k, (k + 1) % int(entity.points.size()));
    else if (entity.type == "path")
      for (const PathSegment& s : entity.segments)
        if (!s.arc) add(s.start, s.end);
  }

  // 1. Relations (strong), the drag (medium), lengths and staying put (weak).
  auto weighted = [&](const Eigen::VectorXd& x) {
    const Eigen::VectorXd r = residuals(x, model);
    const Geometry g = withValues(x, model);
    Eigen::VectorXd f(r.size() + Eigen::Index(edges.size()) + n + 2);
    f.head(r.size()) = 100 * r;
    Eigen::Index row = r.size();
    for (const Edge& edge : edges) {
      const Entity& entity = g[size_t(edge.entity)];
      f[row++] = length(entity.points[size_t(edge.b)] - entity.points[size_t(edge.a)]) - edge.length;
    }
    for (int i = 0; i < n; ++i) f[row++] = (i == dragX || i == dragY) ? 0 : 0.1 * (x[i] - x0[i]);
    f[row++] = dragX >= 0 ? 10 * (x[dragX] - drag->x) : 0;
    f[row++] = dragY >= 0 ? 10 * (x[dragY] - drag->y) : 0;
    return f;
  };
  Eigen::VectorXd x = n > 0 ? gaussNewton(weighted, x0, 100, 1e-12) : x0;
  // 2. The relations and the drag exactly where they can both hold, moving as little as
  //    possible from there; 3. then the relations alone, exactly.
  //    Without a drag, free lengths are kept exactly where the relations allow.
  if (n > 0) {
    auto second = [&](const Eigen::VectorXd& v) {
      const Eigen::VectorXd r = residuals(v, model);
      const Geometry g = withValues(v, model);
      const Eigen::Index extra = drag ? 2 : Eigen::Index(edges.size());
      Eigen::VectorXd f(r.size() + extra);
      f.head(r.size()) = 1e6 * r;
      if (drag) {
        f[r.size()] = dragX >= 0 ? v[dragX] - drag->x : 0;
        f[r.size() + 1] = dragY >= 0 ? v[dragY] - drag->y : 0;
      } else {
        for (size_t k = 0; k < edges.size(); ++k) {
          const Entity& entity = g[size_t(edges[k].entity)];
          f[r.size() + Eigen::Index(k)] = length(entity.points[size_t(edges[k].b)] - entity.points[size_t(edges[k].a)]) - edges[k].length;
        }
      }
      return f;
    };
    x = gaussNewton(second, x, 50, 1e-11);
  }
  auto exact = [&](const Eigen::VectorXd& v) { return residuals(v, model); };
  if (n > 0 && model.relations.size()) x = gaussNewton(exact, x, 50, 1e-11);

  std::vector<ConstraintGroup> groups;
  const Eigen::VectorXd r = residuals(x, model, &groups);
  for (const ConstraintGroup& group : groups) {
    bool broken = false;
    for (int i = 0; i < group.count; ++i) broken = broken || std::abs(r[group.first + i]) > 1e-6;
    if (!broken) continue;
    const Relation& relation = model.relations[size_t(&group - groups.data())];
    auto name = [&](int e) {
      const std::string id = entities[size_t(e)].value("id", "");
      return id.empty() ? "entity " + std::to_string(e + 1) : id;
    };
    out.message += (out.message.empty() ? "" : ", ") + relation.type + " (" + name(relation.a.entity) + ", " +
                   name(relation.b.entity) + ")";
  }
  if (!out.message.empty()) {
    out.message = "these sketch relations do not hold and the numbers they would move are dimensions: " + out.message +
                  ". Mark values free, change a dimension, or remove a relation.";
    out.solved = false;
    return out;  // nothing moves: the numbers as written
  }
  for (int i = 0; i < n; ++i) {
    const Variable& v = model.variables[size_t(i)];
    json& value = locate(entities[size_t(v.entity)], v.field);
    if (v.component >= 0) value[size_t(v.component)] = tidy(x[i]);
    else value = tidy(x[i] / v.scale);
  }
  out.solved = true;
  out.moved = n > 0;
  return out;
}

}  // namespace cad
