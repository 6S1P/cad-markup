#include "sketchanalysis.h"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <functional>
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

struct PathSegment {
  int start = -1, through = -1, end = -1;
  bool arc = false;
};

struct Entity {
  std::string type;
  std::vector<Point> points;
  std::vector<PathSegment> segments;
  double width = 0, height = 0, radius = 0;
};

using Geometry = std::vector<Entity>;

struct Variable {
  int entity = -1, point = -1, axis = 0;
  double value = 0;
};

struct Ref {
  int entity = -1, segment = -1;
};

struct Relation {
  std::string type;
  Ref a, b, guide;
  int touchA = 0, touchB = 0;
  double directionScale = 1;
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
  std::vector<Variable> variables;
  std::vector<Relation> relations;

  int addPoint(int entity, const json& value, const Params& params, Point offset = {}) {
    if (!value.is_array() || value.size() != 2) throw FeatureError("a sketch point must be [x, y]");
    Point p{number(value[0], params) + offset.x, number(value[1], params) + offset.y};
    const int index = int(geometry[size_t(entity)].points.size());
    geometry[size_t(entity)].points.push_back(p);
    for (int axis = 0; axis < 2; ++axis) {
      if (!value[size_t(axis)].is_number()) continue;
      const double coordinate = axis == 0 ? p.x : p.y;
      variables.push_back({entity, index, axis, coordinate});
    }
    return index;
  }

  int addFixedPoint(int entity, Point p) {
    const int index = int(geometry[size_t(entity)].points.size());
    geometry[size_t(entity)].points.push_back(p);
    return index;
  }

  void load(const json& entities, const Params& params) {
    if (!entities.is_array()) throw FeatureError("sketch \"entities\" must be an array");
    geometry.resize(entities.size());
    for (int i = 0; i < int(entities.size()); ++i) {
      const json& source = entities[size_t(i)];
      Entity& out = geometry[size_t(i)];
      out.type = source.value("type", "");
      if (out.type == "line") {
        addPoint(i, source.at("a"), params);
        addPoint(i, source.at("b"), params);
      } else if (out.type == "circle") {
        if (source.contains("center")) addPoint(i, source["center"], params);
        else addFixedPoint(i, {});
        out.radius = source.contains("d") ? number(source.at("d"), params) / 2 : number(source.at("r"), params);
      } else if (out.type == "rectangle") {
        out.width = number(source.at("width"), params);
        out.height = number(source.at("height"), params);
        if (source.contains("center")) addPoint(i, source["center"], params);
        else if (source.contains("corner")) addPoint(i, source["corner"], params, {out.width / 2, out.height / 2});
        else addFixedPoint(i, {});
        out.segments.resize(4);
      } else if (out.type == "polygon") {
        for (const json& point : source.at("points")) addPoint(i, point, params);
      } else if (out.type == "path") {
        int start = addPoint(i, source.at("start"), params);
        for (const json& segment : source.at("segments")) {
          if (segment.contains("line")) {
            const int end = addPoint(i, segment["line"], params);
            out.segments.push_back({start, -1, end, false});
            start = end;
          } else {
            const int through = addPoint(i, segment.at("arc").at("through"), params);
            const int end = addPoint(i, segment.at("arc").at("to"), params);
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
  const Entity& e = geometry[size_t(ref.entity)];
  if (e.type == "line") return Line{e.points[0], e.points[1]};
  if (e.type == "rectangle") {
    if (ref.segment < 0 || ref.segment > 3) throw FeatureError("a rectangle relation must select a side from 0 to 3");
    const Point c = e.points[0];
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
  const Entity& e = geometry[size_t(ref.entity)];
  if (e.type != "circle") return std::nullopt;
  return e;
}

Point reflect(Point p, Point a, Point b) {
  const Point d = unit(b - a);
  const Point q = p - a;
  return a + d * (2 * dot(q, d)) - q;
}

std::vector<Relation> prepareRelations(const json& source, const json& entities, const Geometry& geometry) {
  if (source.is_null()) return {};
  if (!source.is_array()) throw FeatureError("sketch \"relations\" must be an array");
  std::vector<Relation> out;
  for (const json& item : source) {
    Relation relation;
    relation.type = item.value("type", "");
    relation.a = ref(item.at("a"), entities);
    relation.b = ref(item.at("b"), entities);
    if (relation.type == "symmetric") relation.guide = ref(item.at("guide"), entities);
    const auto a = line(geometry, relation.a), b = line(geometry, relation.b);
    if (a && b && (relation.type == "parallel" || relation.type == "perpendicular" || relation.type == "collinear"))
      relation.directionScale = std::max(1e-9, length(a->b - a->a) * length(b->b - b->a));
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
    const Point da = a->b - a->a, db = b->b - b->a;
    rows.push_back((type == "parallel" ? cross(da, db) : dot(da, db)) / relation.directionScale);
    return rows;
  }
  if (type == "collinear") {
    if (!a || !b) throw FeatureError("collinear needs two lines");
    const Point direction = unit(a->b - a->a);
    append(rows, {cross(a->b - a->a, b->b - b->a) / relation.directionScale, cross(direction, b->a - a->a)});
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
      mirrorPoint(0);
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

Eigen::VectorXd residuals(const Eigen::VectorXd& values, const Model& model, std::vector<ConstraintGroup>* groups = nullptr) {
  Geometry geometry = model.geometry;
  for (size_t i = 0; i < model.variables.size(); ++i) {
    const Variable& variable = model.variables[i];
    Point& point = geometry[size_t(variable.entity)].points[size_t(variable.point)];
    if (variable.axis == 0) point.x = values[Eigen::Index(i)];
    else point.y = values[Eigen::Index(i)];
  }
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
  model.relations = prepareRelations(relations, entities, model.geometry);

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
  if (baseResidual.size() == 0) {
    out.degreesOfFreedom = n;
    for (const Variable& variable : model.variables) out.entities[size_t(variable.entity)].underdefined = true;
  } else {
    Eigen::MatrixXd jacobian(baseResidual.size(), n);
    for (int column = 0; column < n; ++column) {
      const double step = 1e-5 * std::max(1.0, std::abs(initial[column]));
      Eigen::VectorXd plus = initial, minus = initial;
      plus[column] += step;
      minus[column] -= step;
      jacobian.col(column) = (residuals(plus, model) - residuals(minus, model)) / (2 * step);
    }
    const Eigen::JacobiSVD<Eigen::MatrixXd> svd(jacobian, Eigen::ComputeFullU | Eigen::ComputeFullV);
    const auto singular = svd.singularValues();
    const double largest = singular.size() ? singular[0] : 0;
    const double tolerance = 1e-9 * std::max(1.0, largest);
    int rank = 0;
    for (int i = 0; i < singular.size(); ++i) {
      if (singular[i] > tolerance) ++rank;
    }
    out.degreesOfFreedom = n - rank;
    const Eigen::MatrixXd nullspace = svd.matrixV().rightCols(n - rank);
    std::vector<std::vector<bool>> pointMobility(model.geometry.size());
    for (size_t i = 0; i < model.geometry.size(); ++i) pointMobility[i].resize(model.geometry[i].points.size());
    for (int variableIndex = 0; variableIndex < n; ++variableIndex) {
      const bool moving = nullspace.row(variableIndex).norm() > 1e-7;
      const Variable& variable = model.variables[size_t(variableIndex)];
      pointMobility[size_t(variable.entity)][size_t(variable.point)] = pointMobility[size_t(variable.entity)][size_t(variable.point)] || moving;
    }
    for (size_t i = 0; i < model.geometry.size(); ++i) {
      Entity& entity = model.geometry[i];
      SketchEntityDefinition& definition = out.entities[i];
      definition.underdefined = std::find(pointMobility[i].begin(), pointMobility[i].end(), true) != pointMobility[i].end();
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
  }
  if (baseResidual.size() == 0) {
    for (size_t i = 0; i < model.geometry.size(); ++i) {
      const Entity& entity = model.geometry[i];
      if (entity.type == "path") {
        out.entities[i].segments.assign(entity.segments.size(), out.entities[i].underdefined);
      } else if (entity.type == "rectangle") {
        out.entities[i].segments.assign(4, out.entities[i].underdefined);
      }
    }
  }
  return out;
}

}  // namespace cad
