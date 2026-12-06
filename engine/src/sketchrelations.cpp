#include "sketchrelations.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>

namespace cad {
namespace {

struct P {
  double x = 0, y = 0;
};

P add(P a, P b) { return {a.x + b.x, a.y + b.y}; }
P sub(P a, P b) { return {a.x - b.x, a.y - b.y}; }
P mul(P a, double s) { return {a.x * s, a.y * s}; }
double dot(P a, P b) { return a.x * b.x + a.y * b.y; }
double length(P a) { return std::hypot(a.x, a.y); }
P unit(P a) {
  const double n = length(a);
  if (n < 1e-9) throw FeatureError("a sketch relation uses a zero-length line");
  return mul(a, 1 / n);
}
P normal(P a) { return {-a.y, a.x}; }
P midpoint(P a, P b) { return mul(add(a, b), 0.5); }

P point(const json& value, const Params& params) {
  if (!value.is_array() || value.size() != 2) throw FeatureError("a sketch point must be [x, y]");
  return {evalValue(value[0], params, "sketch point"), evalValue(value[1], params, "sketch point")};
}

json pointJson(P p) { return json::array({p.x, p.y}); }

double number(const json& entity, const char* key, const Params& params) {
  if (!entity.contains(key)) throw FeatureError(std::string("sketch entity needs \"") + key + "\"");
  return evalValue(entity[key], params, std::string("sketch ") + key);
}

struct Ref {
  int entity = -1;
  int segment = -1;
};

Ref ref(const json& value, const json& entities) {
  int entity = -1;
  int segment = -1;
  if (value.is_number_integer()) {
    entity = value.get<int>();
  } else if (value.is_object() && value.contains("entity")) {
    segment = value.value("segment", -1);
    if (value["entity"].is_number_integer()) {
      entity = value["entity"].get<int>();
    } else if (value["entity"].is_string()) {
      const std::string id = value["entity"].get<std::string>();
      for (size_t i = 0; i < entities.size(); ++i)
        if (entities[i].value("id", "") == id) { entity = int(i); break; }
    } else {
      throw FeatureError("a sketch relation reference needs a stable entity id");
    }
  } else {
    throw FeatureError("a sketch relation reference needs a stable entity id");
  }
  return {entity, segment};
}

struct Line {
  P a, b;
  bool writable = false;
  std::function<void(P, P)> set;
};

P pathPoint(const json& path, size_t index, const Params& params) {
  if (index == 0) return point(path["start"], params);
  const json& segment = path["segments"].at(index - 1);
  if (segment.contains("line")) return point(segment["line"], params);
  return point(segment["arc"]["to"], params);
}

void setPathPoint(json& path, size_t index, P p) {
  if (index == 0) {
    path["start"] = pointJson(p);
    return;
  }
  json& segment = path["segments"].at(index - 1);
  if (segment.contains("line")) segment["line"] = pointJson(p);
  else segment["arc"]["to"] = pointJson(p);
}

std::optional<Line> line(json& entities, Ref r, const Params& params) {
  if (r.entity < 0 || size_t(r.entity) >= entities.size()) throw FeatureError("a sketch relation refers to a missing entity");
  json& e = entities[size_t(r.entity)];
  const std::string type = e.value("type", "");
  if (type == "line") {
    Line out{point(e["a"], params), point(e["b"], params), true, {}};
    out.set = [&e](P a, P b) { e["a"] = pointJson(a); e["b"] = pointJson(b); };
    return out;
  }
  if (type == "path") {
    if (r.segment < 0 || size_t(r.segment) >= e["segments"].size() || !e["segments"][size_t(r.segment)].contains("line"))
      throw FeatureError("a path relation must select a straight segment");
    const size_t i = size_t(r.segment);
    Line out{pathPoint(e, i, params), pathPoint(e, i + 1, params), true, {}};
    out.set = [&e, i](P a, P b) {
      setPathPoint(e, i, a);
      setPathPoint(e, i + 1, b);
    };
    return out;
  }
  if (type == "rectangle") {
    if (r.segment < 0 || r.segment > 3) throw FeatureError("a rectangle relation must select a side from 0 to 3");
    const double w = number(e, "width", params), h = number(e, "height", params);
    P c{0, 0};
    if (e.contains("center")) c = point(e["center"], params);
    else if (e.contains("corner")) {
      P k = point(e["corner"], params);
      c = {k.x + w / 2, k.y + h / 2};
    }
    const P p[4] = {{c.x - w / 2, c.y - h / 2}, {c.x + w / 2, c.y - h / 2},
                    {c.x + w / 2, c.y + h / 2}, {c.x - w / 2, c.y + h / 2}};
    return Line{p[size_t(r.segment)], p[(size_t(r.segment) + 1) % 4], false, {}};
  }
  return std::nullopt;
}

struct Circle {
  P center;
  double radius = 0;
  json* entity = nullptr;
};

std::optional<Circle> circle(json& entities, Ref r, const Params& params) {
  if (r.entity < 0 || size_t(r.entity) >= entities.size()) throw FeatureError("a sketch relation refers to a missing entity");
  json& e = entities[size_t(r.entity)];
  if (e.value("type", "") != "circle") return std::nullopt;
  P c = e.contains("center") ? point(e["center"], params) : P{};
  const double radius = e.contains("d") ? number(e, "d", params) / 2 : number(e, "r", params);
  return Circle{c, radius, &e};
}

void setRadius(json& e, double radius) {
  if (e.contains("d")) e["d"] = radius * 2;
  else e["r"] = radius;
}

void requireWritable(const std::optional<Line>& target) {
  if (!target || !target->writable)
    throw FeatureError("the second entity in this relation must be a line or a straight path segment");
}

P reflect(P p, P a, P b) {
  const P d = unit(sub(b, a));
  const P q = sub(p, a);
  return add(a, sub(mul(d, 2 * dot(q, d)), q));
}

void mirrorEntity(json& target, const json& source, P a, P b, const Params& params) {
  const std::string type = source.value("type", "");
  if (target.value("type", "") != type) throw FeatureError("symmetric entities must have the same type");
  if (type == "line") {
    target["a"] = pointJson(reflect(point(source["a"], params), a, b));
    target["b"] = pointJson(reflect(point(source["b"], params), a, b));
  } else if (type == "circle") {
    P c = source.contains("center") ? point(source["center"], params) : P{};
    target["center"] = pointJson(reflect(c, a, b));
    setRadius(target, source.contains("d") ? number(source, "d", params) / 2 : number(source, "r", params));
  } else if (type == "rectangle") {
    const double w = number(source, "width", params), h = number(source, "height", params);
    P c{0, 0};
    if (source.contains("center")) c = point(source["center"], params);
    else if (source.contains("corner")) {
      P k = point(source["corner"], params);
      c = {k.x + w / 2, k.y + h / 2};
    }
    const P d = unit(sub(b, a));
    if (std::abs(d.x) > 1e-9 && std::abs(d.y) > 1e-9)
      throw FeatureError("rectangle symmetry needs a horizontal or vertical guide line");
    target.erase("corner");
    target["center"] = pointJson(reflect(c, a, b));
    target["width"] = w;
    target["height"] = h;
  } else if (type == "polygon") {
    target["points"] = json::array();
    for (const json& p : source["points"]) target["points"].push_back(pointJson(reflect(point(p, params), a, b)));
  } else if (type == "path") {
    target["start"] = pointJson(reflect(point(source["start"], params), a, b));
    target["segments"] = source["segments"];
    for (json& segment : target["segments"]) {
      if (segment.contains("line")) segment["line"] = pointJson(reflect(point(segment["line"], params), a, b));
      else {
        segment["arc"]["through"] = pointJson(reflect(point(segment["arc"]["through"], params), a, b));
        segment["arc"]["to"] = pointJson(reflect(point(segment["arc"]["to"], params), a, b));
      }
    }
  } else {
    throw FeatureError("symmetry supports lines, circles, rectangles, polygons and paths");
  }
}

void applyOne(json& entities, const json& relation, const Params& params) {
  const std::string type = relation.value("type", "");
  const Ref ar = ref(relation.at("a"), entities), br = ref(relation.at("b"), entities);
  if (ar.entity < 0 || size_t(ar.entity) >= entities.size() || br.entity < 0 || size_t(br.entity) >= entities.size())
    throw FeatureError("a sketch relation refers to a missing entity");
  if (type == "symmetric") {
    auto guide = line(entities, ref(relation.at("guide"), entities), params);
    if (!guide) throw FeatureError("symmetry needs a guide line");
    mirrorEntity(entities[size_t(br.entity)], entities[size_t(ar.entity)], guide->a, guide->b, params);
    return;
  }
  auto a = line(entities, ar, params), b = line(entities, br, params);
  if (type == "parallel" || type == "perpendicular" || type == "collinear") {
    if (!a) throw FeatureError(type + " needs two lines");
    requireWritable(b);
    P d = unit(sub(a->b, a->a));
    if (type == "perpendicular") d = normal(d);
    const double len = length(sub(b->b, b->a));
    P mid = midpoint(b->a, b->b);
    if (type == "collinear") {
      const P along = unit(sub(a->b, a->a));
      mid = add(a->a, mul(along, dot(sub(mid, a->a), along)));
    }
    b->set(sub(mid, mul(d, len / 2)), add(mid, mul(d, len / 2)));
    return;
  }
  if (type == "equal") {
    if (a && b) {
      requireWritable(b);
      const P d = unit(sub(b->b, b->a));
      const P mid = midpoint(b->a, b->b);
      const double len = length(sub(a->b, a->a));
      b->set(sub(mid, mul(d, len / 2)), add(mid, mul(d, len / 2)));
      return;
    }
    auto ca = circle(entities, ar, params), cb = circle(entities, br, params);
    if (!ca || !cb) throw FeatureError("equal needs two lines or two circles");
    setRadius(*cb->entity, ca->radius);
    return;
  }
  if (type == "touch" || type == "tangent") {
    auto ca = circle(entities, ar, params), cb = circle(entities, br, params);
    if (a && cb) {
      const P d = unit(sub(a->b, a->a));
      const P n = normal(d);
      const P projection = add(a->a, mul(d, dot(sub(cb->center, a->a), d)));
      const double side = dot(sub(cb->center, projection), n) < 0 ? -1 : 1;
      cb->entity->operator[]("center") = pointJson(add(projection, mul(n, side * cb->radius)));
      return;
    }
    if (ca && b) {
      requireWritable(b);
      const P d = unit(sub(b->b, b->a));
      const P n = normal(d);
      const P mid = midpoint(b->a, b->b);
      const double side = dot(sub(mid, ca->center), n) < 0 ? -1 : 1;
      const P target = add(ca->center, mul(n, side * ca->radius));
      const P moved = add(target, mul(d, dot(sub(mid, target), d)));
      const double len = length(sub(b->b, b->a));
      b->set(sub(moved, mul(d, len / 2)), add(moved, mul(d, len / 2)));
      return;
    }
    if (ca && cb) {
      const P delta = sub(cb->center, ca->center);
      const double distance = length(delta);
      if (distance < 1e-9) throw FeatureError("concentric circles cannot be tangent");
      const double target = distance < std::abs(ca->radius - cb->radius) ? std::abs(ca->radius - cb->radius) : ca->radius + cb->radius;
      cb->entity->operator[]("center") = pointJson(add(ca->center, mul(delta, target / distance)));
      return;
    }
    if (a && b) {
      requireWritable(b);
      const P ends[2] = {a->a, a->b};
      P move{};
      double bestDistance = 1e300;
      for (P from : {b->a, b->b}) {
        for (P to : ends) {
          const double d = length(sub(to, from));
          if (d < bestDistance) { bestDistance = d; move = sub(to, from); }
        }
      }
      b->set(add(b->a, move), add(b->b, move));
      return;
    }
    throw FeatureError("touch needs two lines, two circles, or a line and a circle");
  }
  throw FeatureError("unknown sketch relation \"" + type + "\"");
}

}  // namespace

void applySketchRelations(json& entities, const json& relations, const Params& params) {
  if (relations.is_null()) return;
  if (!relations.is_array()) throw FeatureError("sketch \"relations\" must be an array");
  for (int pass = 0; pass < 4; ++pass)
    for (const json& relation : relations) applyOne(entities, relation, params);
}

}  // namespace cad
