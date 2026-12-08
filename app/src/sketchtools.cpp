#include "sketchtools.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sketchtools {
namespace {

constexpr double kEps = 1e-7;

double dot(QPointF a, QPointF b) { return a.x() * b.x() + a.y() * b.y(); }
double cross(QPointF a, QPointF b) { return a.x() * b.y() - a.y() * b.x(); }
double length(QPointF a) { return std::hypot(a.x(), a.y()); }
QPointF unit(QPointF a) {
  const double n = length(a);
  return n > 1e-12 ? a / n : QPointF();
}
json pt(QPointF p) { return json::array({p.x(), p.y()}); }

QPointF reflect(QPointF p, QPointF a, QPointF b) {
  const QPointF d = unit(b - a);
  const QPointF q = p - a;
  return a + d * (2 * dot(q, d)) - q;
}

// Circle through three points; false when they are in a line.
bool circleThrough(QPointF a, QPointF m, QPointF b, QPointF& c, double& r) {
  const double d = 2 * (a.x() * (m.y() - b.y()) + m.x() * (b.y() - a.y()) + b.x() * (a.y() - m.y()));
  if (std::abs(d) < 1e-12) return false;
  const double aa = dot(a, a), mm = dot(m, m), bb = dot(b, b);
  c = QPointF((aa * (m.y() - b.y()) + mm * (b.y() - a.y()) + bb * (a.y() - m.y())) / d,
              (aa * (b.x() - m.x()) + mm * (a.x() - b.x()) + bb * (m.x() - a.x())) / d);
  r = length(a - c);
  return true;
}

double positive(double angle) {
  while (angle < 0) angle += 2 * M_PI;
  while (angle >= 2 * M_PI) angle -= 2 * M_PI;
  return angle;
}

// A piece of sketch outline that other geometry can cross: a segment, a circle, or an arc.
struct Curve {
  bool round = false;
  QPointF a, b;                 // segment
  QPointF c;                    // circle / arc
  double r = 0, start = 0, span = 2 * M_PI;  // arc from `start`, counter-clockwise `span` (negative: clockwise)
};

bool onArc(const Curve& k, QPointF p) {
  if (std::abs(k.span) >= 2 * M_PI - 1e-9) return true;
  const double angle = positive(std::atan2(p.y() - k.c.y(), p.x() - k.c.x()) - k.start);
  return k.span >= 0 ? angle <= k.span + 1e-9 : positive(-angle) <= -k.span + 1e-9 || angle < 1e-9;
}

Curve arcCurve(QPointF a, QPointF through, QPointF b) {
  Curve k;
  double r = 0;
  QPointF c;
  if (!circleThrough(a, through, b, c, r)) {
    k.a = a;
    k.b = b;
    return k;
  }
  k.round = true;
  k.c = c;
  k.r = r;
  k.start = std::atan2(a.y() - c.y(), a.x() - c.x());
  double span = positive(std::atan2(b.y() - c.y(), b.x() - c.x()) - k.start);
  const double mid = positive(std::atan2(through.y() - c.y(), through.x() - c.x()) - k.start);
  if (mid > span) span -= 2 * M_PI;
  k.span = span;
  return k;
}

// A contour: line, polygon or path, as corner nodes. Segment j runs from node j to node j+1
// (wrapping when closed); an arc segment keeps its through point on the node it arrives at.
struct Node {
  QPointF p;
  bool arc = false;  // the segment arriving here is an arc
  QPointF through;
};
struct Chain {
  std::vector<Node> nodes;
  bool closed = false;
  int segments() const { return closed ? int(nodes.size()) : int(nodes.size()) - 1; }
  const Node& from(int j) const { return nodes[size_t(j)]; }
  const Node& to(int j) const { return nodes[size_t((j + 1) % int(nodes.size()))]; }
};

std::optional<Chain> chainOf(const json& e, const Eval& eval) {
  const std::string type = e.value("type", "");
  Chain c;
  if (type == "line") {
    c.nodes = {{eval.point(e["a"])}, {eval.point(e["b"])}};
  } else if (type == "polygon") {
    for (const json& p : e.value("points", json::array())) c.nodes.push_back({eval.point(p)});
    c.closed = true;
  } else if (type == "path") {
    c.nodes.push_back({eval.point(e["start"])});
    for (const json& s : e.value("segments", json::array())) {
      if (s.contains("line")) c.nodes.push_back({eval.point(s["line"])});
      else c.nodes.push_back({eval.point(s["arc"]["to"]), true, eval.point(s["arc"]["through"])});
    }
    c.closed = !e.value("open", false);
    if (c.closed && c.nodes.size() > 1 && length(c.nodes.back().p - c.nodes.front().p) < 1e-6) {
      c.nodes.front().arc = c.nodes.back().arc;  // the closing segment arrives at the start
      c.nodes.front().through = c.nodes.back().through;
      c.nodes.pop_back();
    }
  } else {
    return std::nullopt;
  }
  if (c.nodes.size() < 2) return std::nullopt;
  return c;
}

// Back to JSON, keeping the entity's other keys (construction, ...). An open two-node line
// stays a "line" when it was one.
json fromChain(const Chain& c, const json& like) {
  json out = like;
  for (const char* key : {"a", "b", "points", "start", "segments", "open", "id"}) out.erase(key);
  const bool wasLine = like.value("type", "") == "line";
  bool straight = true;
  for (size_t i = 1; i < c.nodes.size(); ++i) straight = straight && !c.nodes[i].arc;
  if (wasLine && !c.closed && c.nodes.size() == 2 && straight) {
    out["a"] = pt(c.nodes[0].p);
    out["b"] = pt(c.nodes[1].p);
  } else {
    out["type"] = "path";
    out["start"] = pt(c.nodes[0].p);
    json segments = json::array();
    const int n = c.segments();
    for (int j = 0; j < n; ++j) {
      const Node& end = c.to(j);
      const QPointF p = (c.closed && j == n - 1) ? c.nodes[0].p : end.p;
      if (end.arc) segments.push_back({{"arc", {{"through", pt(end.through)}, {"to", pt(p)}}}});
      else segments.push_back({{"line", pt(p)}});
    }
    out["segments"] = segments;
    if (!c.closed) out["open"] = true;
    if (wasLine) out["construction"] = like.value("construction", true);
  }
  out["free"] = true;
  return out;
}

// Which node a point field names ("a", "points.2", "start", "segments.1.line", ...).
int nodeOf(const json& e, const Chain& c, const std::string& field) {
  const std::string type = e.value("type", "");
  if (type == "line") return field == "a" ? 0 : field == "b" ? 1 : -1;
  if (type == "polygon" && field.rfind("points.", 0) == 0) return std::stoi(field.substr(7));
  if (type == "path") {
    if (field == "start") return 0;
    if (field.rfind("segments.", 0) == 0 && field.size() > 9) {
      const int k = std::stoi(field.substr(9));
      if (field.find(".through") != std::string::npos) return -1;
      const int node = k + 1;
      return c.closed && node >= int(c.nodes.size()) ? 0 : node;
    }
  }
  return -1;
}

// Every curve of the sketch except entity `skip`'s (when it is not a contour, all of it).
std::vector<Curve> curves(const json& entities, const Eval& eval, int skip = -1) {
  std::vector<Curve> out;
  for (int i = 0; i < int(entities.size()); ++i) {
    if (i == skip) continue;
    const json& e = entities[size_t(i)];
    const std::string type = e.value("type", "");
    try {
      if (type == "circle") {
        Curve k;
        k.round = true;
        k.c = e.contains("center") ? eval.point(e["center"]) : QPointF();
        k.r = e.contains("d") ? eval.number(e, "d") / 2 : eval.number(e, "r");
        out.push_back(k);
      } else if (type == "rectangle") {
        const double w = eval.number(e, "width"), h = eval.number(e, "height");
        QPointF c;
        if (e.contains("center")) c = eval.point(e["center"]);
        else if (e.contains("corner")) c = eval.point(e["corner"]) + QPointF(w / 2, h / 2);
        const QPointF p[4] = {c + QPointF(-w / 2, -h / 2), c + QPointF(w / 2, -h / 2), c + QPointF(w / 2, h / 2),
                              c + QPointF(-w / 2, h / 2)};
        for (int s = 0; s < 4; ++s) {
          Curve k;
          k.a = p[s];
          k.b = p[(s + 1) % 4];
          out.push_back(k);
        }
      } else if (auto chain = chainOf(e, eval)) {
        for (int j = 0; j < chain->segments(); ++j) {
          const Node& end = chain->to(j);
          if (end.arc) out.push_back(arcCurve(chain->from(j).p, end.through, end.p));
          else {
            Curve k;
            k.a = chain->from(j).p;
            k.b = end.p;
            out.push_back(k);
          }
        }
      }
    } catch (const std::exception&) {
    }
  }
  return out;
}

// Where the line through a-b (parameter t: 0 at a, 1 at b) crosses a curve.
void crossings(QPointF a, QPointF b, const Curve& k, std::vector<double>& out) {
  const QPointF d = b - a;
  if (!k.round) {
    const QPointF e = k.b - k.a;
    const double den = cross(d, e);
    if (std::abs(den) < 1e-12) return;
    const double t = cross(k.a - a, e) / den, u = cross(k.a - a, d) / den;
    if (u >= -1e-9 && u <= 1 + 1e-9) out.push_back(t);
    return;
  }
  const QPointF f = a - k.c;
  const double A = dot(d, d), B = 2 * dot(f, d), C = dot(f, f) - k.r * k.r;
  const double disc = B * B - 4 * A * C;
  if (A < 1e-12 || disc < 0) return;
  for (double sign : {-1.0, 1.0}) {
    const double t = (-B + sign * std::sqrt(disc)) / (2 * A);
    if (onArc(k, a + d * t)) out.push_back(t);
  }
}

}  // namespace

json slot(QPointF a, QPointF b, double halfWidth) {
  const QPointF u = unit(b - a), n(-u.y(), u.x());
  const double w = std::abs(halfWidth);
  json out = {{"type", "path"}, {"start", pt(a + n * w)}};
  out["segments"] = json::array({{{"line", pt(b + n * w)}},
                                 {{"arc", {{"through", pt(b + u * w)}, {"to", pt(b - n * w)}}}},
                                 {{"line", pt(a - n * w)}},
                                 {{"arc", {{"through", pt(a - u * w)}, {"to", pt(a + n * w)}}}}});
  return out;
}

json regularPolygon(QPointF center, QPointF vertex, int sides) {
  sides = std::max(3, sides);
  const double r = length(vertex - center), start = std::atan2(vertex.y() - center.y(), vertex.x() - center.x());
  json points = json::array();
  for (int k = 0; k < sides; ++k) {
    const double angle = start + 2 * M_PI * k / sides;
    points.push_back(pt(center + QPointF(std::cos(angle), std::sin(angle)) * r));
  }
  return {{"type", "polygon"}, {"points", points}};
}

std::optional<json> mirrored(const json& e, QPointF a, QPointF b, const Eval& eval) {
  if (length(b - a) < 1e-9) return std::nullopt;
  const std::string type = e.value("type", "");
  json out = e;
  out.erase("id");
  out["free"] = true;
  try {
    if (type == "circle") {
      out["center"] = pt(reflect(e.contains("center") ? eval.point(e["center"]) : QPointF(), a, b));
      if (e.contains("d")) out["d"] = eval.number(e, "d");
      else out["r"] = eval.number(e, "r");
    } else if (type == "rectangle") {
      const double w = eval.number(e, "width"), h = eval.number(e, "height");
      QPointF c;
      if (e.contains("center")) c = eval.point(e["center"]);
      else if (e.contains("corner")) c = eval.point(e["corner"]) + QPointF(w / 2, h / 2);
      // A rectangle stays axis-aligned only when mirrored about a horizontal or vertical line.
      const QPointF d = unit(b - a);
      if (std::abs(d.x()) > 1e-9 && std::abs(d.y()) > 1e-9) {
        json points = json::array();
        const QPointF p[4] = {c + QPointF(-w / 2, -h / 2), c + QPointF(w / 2, -h / 2), c + QPointF(w / 2, h / 2),
                              c + QPointF(-w / 2, h / 2)};
        for (int k = 3; k >= 0; --k) points.push_back(pt(reflect(p[k], a, b)));
        out = {{"type", "polygon"}, {"points", points}, {"free", true}};
        if (e.value("construction", false)) out["construction"] = true;
      } else {
        out.erase("corner");
        out["center"] = pt(reflect(c, a, b));
        out["width"] = w;
        out["height"] = h;
      }
    } else if (type == "point") {
      out["at"] = pt(reflect(eval.point(e["at"]), a, b));
    } else if (auto chain = chainOf(e, eval)) {
      Chain m = *chain;
      for (Node& n : m.nodes) {
        n.p = reflect(n.p, a, b);
        n.through = reflect(n.through, a, b);
      }
      out = fromChain(m, e);
      if (type == "polygon") {  // fromChain made a path; keep a polygon a polygon
        json points = json::array();
        for (const Node& n : m.nodes) points.push_back(pt(n.p));
        out = e;
        out.erase("id");
        out["points"] = points;
        out["free"] = true;
      }
    } else {
      return std::nullopt;
    }
  } catch (const std::exception&) {
    return std::nullopt;
  }
  return out;
}

std::optional<json> offset(const json& e, double distance, const Eval& eval, QString* why) {
  const std::string type = e.value("type", "");
  json out = e;
  out.erase("id");
  out.erase("free");
  try {
    if (type == "circle") {
      const double r = (e.contains("d") ? eval.number(e, "d") / 2 : eval.number(e, "r")) + distance;
      if (r <= 1e-6) { if (why) *why = "The offset circle would have no size"; return std::nullopt; }
      out.erase("d");
      out["r"] = r;
      if (e.contains("center")) out["center"] = pt(eval.point(e["center"]));
    } else if (type == "rectangle") {
      const double w = eval.number(e, "width") + 2 * distance, h = eval.number(e, "height") + 2 * distance;
      if (w <= 1e-6 || h <= 1e-6) { if (why) *why = "The offset rectangle would have no size"; return std::nullopt; }
      QPointF c;
      if (e.contains("center")) c = eval.point(e["center"]);
      else if (e.contains("corner")) c = eval.point(e["corner"]) + QPointF(eval.number(e, "width") / 2, eval.number(e, "height") / 2);
      out.erase("corner");
      out["center"] = pt(c);
      out["width"] = w;
      out["height"] = h;
      if (e.contains("r")) {
        const double r = eval.number(e, "r") + distance;
        if (r > 1e-6) out["r"] = r;
        else out.erase("r");
      }
    } else if (auto chain = chainOf(e, eval)) {
      for (size_t i = 0; i < chain->nodes.size(); ++i)
        if (chain->nodes[i].arc) { if (why) *why = "Offset works on straight contours, circles and rectangles"; return std::nullopt; }
      Chain c = *chain;
      // Closed: outward (a counter-clockwise loop's outside is on the right). Open: to the left.
      double sign = 1;
      if (c.closed) {
        double area = 0;
        for (int j = 0; j < c.segments(); ++j) area += cross(c.from(j).p, c.to(j).p);
        sign = area > 0 ? -1 : 1;
      }
      const int n = c.segments();
      auto shifted = [&](int j, QPointF& a, QPointF& b) {
        const QPointF d = unit(c.to(j).p - c.from(j).p), left(-d.y(), d.x());
        a = c.from(j).p + left * (sign * distance);
        b = c.to(j).p + left * (sign * distance);
      };
      std::vector<Node> nodes(c.nodes.size());
      for (int i = 0; i < int(c.nodes.size()); ++i) {
        const int before = c.closed ? (i - 1 + n) % n : i - 1, after = i < n ? i : -1;
        QPointF a1, b1, a2, b2;
        if (before >= 0) shifted(before, a1, b1);
        if (after >= 0) shifted(after, a2, b2);
        if (before < 0) nodes[size_t(i)].p = a2;
        else if (after < 0) nodes[size_t(i)].p = b1;
        else {
          const QPointF d1 = b1 - a1, d2 = b2 - a2;
          const double den = cross(d1, d2);
          nodes[size_t(i)].p = std::abs(den) < 1e-12 ? b1 : a1 + d1 * (cross(a2 - a1, d2) / den);
        }
      }
      c.nodes = nodes;
      if (type == "polygon") {
        json points = json::array();
        for (const Node& node : c.nodes) points.push_back(pt(node.p));
        out["points"] = points;
      } else {
        out = fromChain(c, e);
        out.erase("free");
      }
    } else {
      if (why) *why = "Select a line, circle, rectangle, polygon or contour to offset";
      return std::nullopt;
    }
  } catch (const std::exception& error) {
    if (why) *why = error.what();
    return std::nullopt;
  }
  out["free"] = true;
  return out;
}

std::optional<std::vector<json>> trim(const json& entities, int index, QPointF at, const Eval& eval, QString* why) {
  if (index < 0 || index >= int(entities.size())) return std::nullopt;
  const json& e = entities[size_t(index)];
  std::optional<Chain> chain;
  try {
    chain = chainOf(e, eval);
  } catch (const std::exception&) {
  }
  if (!chain) {
    if (e.value("type", "") == "circle" || e.value("type", "") == "point") return std::vector<json>{};  // whole entity
    if (why) *why = "Trim works on lines, polygons and contours";
    return std::nullopt;
  }
  Chain& c = *chain;
  // The segment under the cursor.
  int seg = -1;
  double best = std::numeric_limits<double>::max(), tc = 0;
  for (int j = 0; j < c.segments(); ++j) {
    if (c.to(j).arc) continue;
    const QPointF a = c.from(j).p, d = c.to(j).p - a;
    const double l2 = dot(d, d);
    const double t = l2 > 1e-12 ? std::clamp(dot(at - a, d) / l2, 0.0, 1.0) : 0;
    const double dist = length(at - (a + d * t));
    if (dist < best) { best = dist; seg = j; tc = t; }
  }
  if (seg < 0) { if (why) *why = "Trim works on straight segments"; return std::nullopt; }
  const QPointF A = c.from(seg).p, B = c.to(seg).p;
  std::vector<double> ts;
  for (const Curve& k : curves(entities, eval, index)) crossings(A, B, k, ts);
  // The entity's own other segments (not the two that share this one's ends).
  for (int j = 0; j < c.segments(); ++j) {
    if (j == seg) continue;
    const bool neighbour = j == seg - 1 || j == seg + 1 || (c.closed && (j == (seg + 1) % c.segments() || seg == (j + 1) % c.segments()));
    if (neighbour) continue;
    Curve k = c.to(j).arc ? arcCurve(c.from(j).p, c.to(j).through, c.to(j).p) : Curve{};
    if (!c.to(j).arc) { k.a = c.from(j).p; k.b = c.to(j).p; }
    crossings(A, B, k, ts);
  }
  double t0 = 0, t1 = 1;
  for (double t : ts) {
    if (t > kEps && t < tc - kEps) t0 = std::max(t0, t);
    if (t < 1 - kEps && t > tc + kEps) t1 = std::min(t1, t);
  }
  const QPointF p0 = A + (B - A) * t0, p1 = A + (B - A) * t1;
  std::vector<json> out;
  const int n = c.segments();
  if (c.closed) {
    Chain open;
    open.nodes.push_back({t1 < 1 - kEps ? p1 : B});
    if (t1 < 1 - kEps) open.nodes.push_back({B});
    for (int k = 1; k < n; ++k) open.nodes.push_back(c.to((seg + k) % n));
    if (t0 > kEps) open.nodes.push_back({p0});
    if (open.nodes.size() >= 2) out.push_back(fromChain(open, e));
    return out;
  }
  Chain first, second;
  for (int k = 0; k <= seg; ++k) first.nodes.push_back(c.nodes[size_t(k)]);
  if (t0 > kEps) first.nodes.push_back({p0});
  if (t1 < 1 - kEps) second.nodes.push_back({p1});
  for (int k = seg + 1; k < int(c.nodes.size()); ++k) second.nodes.push_back(c.nodes[size_t(k)]);
  if (!second.nodes.empty()) second.nodes.front().arc = false;
  if (first.nodes.size() >= 2) out.push_back(fromChain(first, e));
  if (second.nodes.size() >= 2) out.push_back(fromChain(second, e));
  return out;
}

std::optional<json> extend(const json& entities, int index, QPointF at, const Eval& eval, QString* why) {
  if (index < 0 || index >= int(entities.size())) return std::nullopt;
  const json& e = entities[size_t(index)];
  std::optional<Chain> chain;
  try {
    chain = chainOf(e, eval);
  } catch (const std::exception&) {
  }
  if (!chain || chain->closed) { if (why) *why = "Extend works on lines and open contours"; return std::nullopt; }
  Chain c = *chain;
  const int last = c.segments() - 1;
  // The end nearest the cursor, and the segment it ends.
  const bool atStart = length(at - c.nodes.front().p) < length(at - c.nodes.back().p);
  const int seg = atStart ? 0 : last;
  if (c.to(seg).arc) { if (why) *why = "Extend works on straight ends"; return std::nullopt; }
  const QPointF from = atStart ? c.to(seg).p : c.from(seg).p, end = atStart ? c.from(seg).p : c.to(seg).p;
  std::vector<double> ts;
  for (const Curve& k : curves(entities, eval, index)) crossings(from, end, k, ts);
  double best = std::numeric_limits<double>::max();
  for (double t : ts)
    if (t > 1 + kEps) best = std::min(best, t);
  if (best == std::numeric_limits<double>::max()) { if (why) *why = "Nothing to extend to in that direction"; return std::nullopt; }
  const QPointF p = from + (end - from) * best;
  if (atStart) c.nodes.front().p = p;
  else c.nodes.back().p = p;
  return fromChain(c, e);
}

std::optional<json> tangentArc(QPointF p0, QPointF t, QPointF p1) {
  const QPointF nrm(-t.y(), t.x()), d = p1 - p0;
  const double side = dot(d, nrm);
  if (std::abs(side) < 1e-9 * std::max(1.0, length(d))) return std::nullopt;
  const double s = dot(d, d) / (2 * side);
  const QPointF c = p0 + nrm * s;
  const double a0 = std::atan2((p0 - c).y(), (p0 - c).x()), a1 = std::atan2((p1 - c).y(), (p1 - c).x());
  const QPointF r0 = p0 - c;
  const bool ccw = r0.x() * t.y() - r0.y() * t.x() > 0;  // which way the tangent turns about the center
  double sweep = a1 - a0;
  if (ccw) { while (sweep <= 0) sweep += 2 * M_PI; } else { while (sweep >= 0) sweep -= 2 * M_PI; }
  const double r = std::abs(s), am = a0 + sweep / 2;
  const QPointF mid = c + QPointF(std::cos(am), std::sin(am)) * r;
  return json{{"type", "path"}, {"open", true}, {"start", {p0.x(), p0.y()}},
              {"segments", json::array({{{"arc", {{"through", {mid.x(), mid.y()}}, {"to", {p1.x(), p1.y()}}}}}})}};
}

std::optional<json> chamfer(const json& e, const std::string& field, double d, const Eval& eval, QString* why) {
  if (d <= 0) { if (why) *why = "The chamfer distance must be > 0"; return std::nullopt; }
  std::optional<Chain> chain;
  try {
    chain = chainOf(e, eval);
  } catch (const std::exception&) {
  }
  if (!chain) { if (why) *why = "Sketch Chamfer cuts a corner of a polygon or contour"; return std::nullopt; }
  Chain c = *chain;
  const int node = nodeOf(e, c, field);
  const int count = int(c.nodes.size());
  if (node < 0 || (!c.closed && (node == 0 || node == count - 1))) {
    if (why) *why = "Pick a corner between two segments";
    return std::nullopt;
  }
  const int prev = (node - 1 + count) % count, next = (node + 1) % count;
  if (c.nodes[size_t(node)].arc || c.nodes[size_t(next)].arc) { if (why) *why = "Both sides of the corner must be straight"; return std::nullopt; }
  const QPointF V = c.nodes[size_t(node)].p, P = c.nodes[size_t(prev)].p, N = c.nodes[size_t(next)].p;
  if (d > length(P - V) + 1e-9 || d > length(N - V) + 1e-9) {
    if (why) *why = QString("Distance too big for this corner (largest %1 mm)").arg(std::min(length(P - V), length(N - V)), 0, 'g', 4);
    return std::nullopt;
  }
  std::vector<Node> nodes;
  for (int i = 0; i < count; ++i) {
    if (i != node) { nodes.push_back(c.nodes[size_t(i)]); continue; }
    nodes.push_back({V + unit(P - V) * d, false, {}});
    nodes.push_back({V + unit(N - V) * d, false, {}});
  }
  c.nodes = nodes;
  json like = e;
  if (e.value("type", "") == "polygon") like["type"] = "path";
  return fromChain(c, like);
}

std::optional<json> fillet(const json& e, const std::string& field, double r, const Eval& eval, QString* why) {
  if (r <= 0) { if (why) *why = "The fillet radius must be > 0"; return std::nullopt; }
  std::optional<Chain> chain;
  try {
    chain = chainOf(e, eval);
  } catch (const std::exception&) {
  }
  if (!chain) { if (why) *why = "Sketch Fillet rounds a corner of a polygon or contour"; return std::nullopt; }
  Chain c = *chain;
  const int node = nodeOf(e, c, field);
  const int count = int(c.nodes.size());
  if (node < 0 || (!c.closed && (node == 0 || node == count - 1))) {
    if (why) *why = "Pick a corner between two segments";
    return std::nullopt;
  }
  const int prev = (node - 1 + count) % count, next = (node + 1) % count;
  if (c.nodes[size_t(node)].arc || c.nodes[size_t(next)].arc) { if (why) *why = "Both sides of the corner must be straight"; return std::nullopt; }
  const QPointF V = c.nodes[size_t(node)].p, P = c.nodes[size_t(prev)].p, N = c.nodes[size_t(next)].p;
  const QPointF u1 = unit(P - V), u2 = unit(N - V);
  const double angle = std::acos(std::clamp(dot(u1, u2), -1.0, 1.0));
  if (angle < 1e-6 || angle > M_PI - 1e-6) { if (why) *why = "The two sides are in a line"; return std::nullopt; }
  const double t = r / std::tan(angle / 2);
  if (t > length(P - V) + 1e-9 || t > length(N - V) + 1e-9) {
    if (why) *why = QString("Radius too big for this corner (largest about %1 mm)")
                        .arg(std::min(length(P - V), length(N - V)) * std::tan(angle / 2), 0, 'g', 4);
    return std::nullopt;
  }
  const QPointF bisector = unit(u1 + u2), center = V + bisector * (r / std::sin(angle / 2));
  const QPointF T1 = V + u1 * t, T2 = V + u2 * t, M = center - bisector * r;
  std::vector<Node> nodes;
  for (int i = 0; i < count; ++i) {
    if (i != node) { nodes.push_back(c.nodes[size_t(i)]); continue; }
    nodes.push_back({T1, false, {}});
    nodes.push_back({T2, true, M});
  }
  c.nodes = nodes;
  json like = e;
  if (e.value("type", "") == "polygon") like["type"] = "path";
  return fromChain(c, like);
}

}  // namespace sketchtools
