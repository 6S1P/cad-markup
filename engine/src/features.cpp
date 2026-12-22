#include "features.h"
#include "referencecache.h"
#include <mutex>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <sstream>

#include "engine.h"
#include "expr.h"
#include "selectors.h"
#include "sketchrelations.h"

// need() returns a reference into the feature JSON, not into its temporary message
// argument; GCC 13+ cannot tell and warns.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 13
#pragma GCC diagnostic ignored "-Wdangling-reference"
#endif

namespace cad {
namespace {

const double kPi = 3.14159265358979323846;

std::string fmt(double v) {
  std::ostringstream ss;
  ss.precision(4);
  ss << v;
  return ss.str();
}

// ---- values ----------------------------------------------------------------------

const json& need(const json& obj, const std::string& key, const std::string& where) {
  if (!obj.is_object() || !obj.contains(key)) throw FeatureError(where + " needs \"" + key + "\"");
  return obj[key];
}

double num(const json& obj, const std::string& key, const Params& p, const std::string& where) {
  return evalValue(need(obj, key, where), p, where + " \"" + key + "\"");
}

double numOr(const json& obj, const std::string& key, double fallback, const Params& p, const std::string& where) {
  if (!obj.contains(key)) return fallback;
  return evalValue(obj[key], p, where + " \"" + key + "\"");
}

Vec2 vec2(const json& v, const Params& p, const std::string& what) {
  if (!v.is_array() || v.size() != 2) throw FeatureError(what + " must be [x, y]");
  return {evalValue(v[0], p, what), evalValue(v[1], p, what)};
}

Vec3 vec3(const json& v, const Params& p, const std::string& what) {
  if (!v.is_array() || v.size() != 3) throw FeatureError(what + " must be [x, y, z]");
  return {evalValue(v[0], p, what), evalValue(v[1], p, what), evalValue(v[2], p, what)};
}

std::string str(const json& obj, const std::string& key, const std::string& fallback) {
  if (!obj.contains(key)) return fallback;
  if (!obj[key].is_string()) throw FeatureError("\"" + key + "\" must be a string");
  return obj[key].get<std::string>();
}

// ---- planes ----------------------------------------------------------------------

Frame makeFrame(Vec3 origin, Vec3 normal, Vec3 xdir) {
  Frame f;
  f.origin = origin;
  f.normal = normalized(normal);
  // Make xdir perpendicular to the normal; pick a stable default if it is missing or bad.
  Vec3 x = xdir - f.normal * dot(xdir, f.normal);
  if (dot(x, x) < 1e-12) {
    x = std::fabs(f.normal.z) > 0.999 ? Vec3{1, 0, 0} : cross(Vec3{0, 0, 1}, f.normal);
  }
  f.xdir = normalized(x);
  f.ydir = cross(f.normal, f.xdir);
  return f;
}

// Default x direction on a face: world X for horizontal faces, otherwise horizontal and
// to the right when looking at the face (matches front = XZ and right = YZ).
Vec3 defaultXdir(Vec3 n) {
  if (std::fabs(n.z) > 0.999) return {1, 0, 0};
  return normalized(cross(Vec3{0, 0, 1}, n));
}

Frame resolvePlane(Kernel& k, const json& spec, const json& owner, const Params& p, const State& st) {
  Frame f;
  if (spec.is_string()) {
    std::string s = spec.get<std::string>();
    auto ref = st.planes.find(s);
    if (ref != st.planes.end()) f = ref->second;
    else if (s == "XY" || s == "top") f = makeFrame({0, 0, 0}, {0, 0, 1}, {1, 0, 0});
    else if (s == "XZ" || s == "front") f = makeFrame({0, 0, 0}, {0, -1, 0}, {1, 0, 0});
    else if (s == "YZ" || s == "right") f = makeFrame({0, 0, 0}, {1, 0, 0}, {0, 1, 0});
    else throw FeatureError("unknown plane \"" + s + "\"", "use XY/top, XZ/front, YZ/right, the id of a plane feature, {\"face\": selector} or {origin, normal, xdir}");
  } else if (spec.is_object() && spec.contains("face")) {
    std::vector<int> picked = selectFaces(k, st, spec["face"], p);
    const auto& faces = k.faces(st.body);
    if (picked.size() != 1) {
      throw FeatureError("the plane's face selector matched " + std::to_string(picked.size()) + " faces; it must match exactly one",
                         "add \"at\" or \"normal\" to the selector to narrow it down");
    }
    const FaceInfo& face = faces[picked[0]];
    if (face.kind != SurfaceKind::Plane) {
      throw FeatureError("the selected face is not flat, so it cannot hold a sketch", "pick a planar face");
    }
    // Origin = world origin projected onto the face's plane, so sketch coordinates stay
    // the same when the face grows or shrinks.
    Vec3 n = face.normal;
    Vec3 origin = n * dot(face.centroid, n);
    Vec3 x = spec.contains("xdir") ? vec3(spec["xdir"], p, "plane xdir") : defaultXdir(n);
    f = makeFrame(origin, n, x);
  } else if (spec.is_object() && spec.contains("normal")) {
    Vec3 n = vec3(spec["normal"], p, "plane normal");
    if (dot(n, n) < 1e-12) throw FeatureError("plane normal must not be [0, 0, 0]");
    Vec3 o = spec.contains("origin") ? vec3(spec["origin"], p, "plane origin") : Vec3{};
    Vec3 x = spec.contains("xdir") ? vec3(spec["xdir"], p, "plane xdir") : defaultXdir(normalized(n));
    f = makeFrame(o, n, x);
  } else {
    throw FeatureError("\"plane\" must be \"XY\", \"XZ\", \"YZ\" (or top/front/right), {\"face\": selector} or {origin, normal, xdir}");
  }
  double offset = numOr(owner, "offset", 0, p, "plane");
  if (spec.is_object()) offset += numOr(spec, "offset", 0, p, "plane");
  f.origin = f.origin + f.normal * offset;
  return f;
}

// ---- sketch entities ---------------------------------------------------------------

class LoopBuilder {
public:
  explicit LoopBuilder(Vec2 start) : start_(start), cur_(start) {}
  void line(Vec2 to) {
    if (std::hypot(to.x - cur_.x, to.y - cur_.y) < 1e-9) return;
    Segment s;
    s.a = cur_;
    s.b = to;
    loop_.segments.push_back(s);
    cur_ = to;
  }
  void arc(Vec2 through, Vec2 to) {
    Segment s;
    s.kind = Segment::Kind::Arc;
    s.a = cur_;
    s.mid = through;
    s.b = to;
    loop_.segments.push_back(s);
    cur_ = to;
  }
  size_t size() const { return loop_.segments.size(); }
  Loop open() const { return loop_; }  // an open contour, as drawn
  Loop close(const std::string& what) {
    double gap = std::hypot(cur_.x - start_.x, cur_.y - start_.y);
    if (gap > 1e-6) {
      throw FeatureError(what + " does not end where it starts (gap " + fmt(gap) + " mm)",
                         "end it with {\"line\": [" + fmt(start_.x) + ", " + fmt(start_.y) + "]}");
    }
    if (!loop_.segments.empty()) loop_.segments.back().b = start_;  // exact closure
    return loop_;
  }

private:
  Vec2 start_, cur_;
  Loop loop_;
};

Loop rectangle(const json& e, const Params& p, const std::string& where) {
  double w = num(e, "width", p, where), h = num(e, "height", p, where);
  if (w <= 0 || h <= 0) throw FeatureError(where + ": width and height must be > 0");
  Vec2 c{0, 0};
  if (e.contains("corner")) {
    Vec2 k = vec2(e["corner"], p, where + " corner");
    c = {k.x + w / 2, k.y + h / 2};
  } else if (e.contains("center")) {
    c = vec2(e["center"], p, where + " center");
  }
  double r = numOr(e, "r", 0, p, where);
  double rmax = std::min(w, h) / 2;
  if (r < 0 || r > rmax + 1e-9) {
    throw FeatureError(where + ": corner radius r=" + fmt(r) + " does not fit", "use r between 0 and " + fmt(rmax));
  }
  double x0 = c.x - w / 2, x1 = c.x + w / 2, y0 = c.y - h / 2, y1 = c.y + h / 2;
  if (r < 1e-9) {
    LoopBuilder b({x0, y0});
    b.line({x1, y0});
    b.line({x1, y1});
    b.line({x0, y1});
    b.line({x0, y0});
    return b.close(where);
  }
  double s = r * std::sqrt(0.5);
  LoopBuilder b({x0 + r, y0});
  b.line({x1 - r, y0});
  b.arc({x1 - r + s, y0 + r - s}, {x1, y0 + r});
  b.line({x1, y1 - r});
  b.arc({x1 - r + s, y1 - r + s}, {x1 - r, y1});
  b.line({x0 + r, y1});
  b.arc({x0 + r - s, y1 - r + s}, {x0, y1 - r});
  b.line({x0, y0 + r});
  b.arc({x0 + r - s, y0 + r - s}, {x0 + r, y0});
  return b.close(where);
}

Loop circle(const json& e, const Params& p, const std::string& where) {
  Loop l;
  l.circle = true;
  l.center = e.contains("center") ? vec2(e["center"], p, where + " center") : Vec2{0, 0};
  if (e.contains("r")) l.radius = num(e, "r", p, where);
  else if (e.contains("d")) l.radius = num(e, "d", p, where) / 2;
  else throw FeatureError(where + " needs \"r\" or \"d\"");
  if (l.radius <= 0) throw FeatureError(where + ": radius must be > 0");
  return l;
}

// ---- sketch corner rounds (SolidWorks' sketch fillet) ----------------------------------------
// A round of radius r at the corner between two segments (lines or arcs): its center is where the
// two curves offset by r cross; of those crossings, the one whose tangent points lie on both
// segments and nearest the corner wins. The segments are trimmed to the tangent points.
namespace corner {
Vec2 add(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
Vec2 sub(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
Vec2 mul(Vec2 a, double s) { return {a.x * s, a.y * s}; }
double dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
double cross(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
double len(Vec2 a) { return std::hypot(a.x, a.y); }
Vec2 unit(Vec2 a) { const double l = len(a); return {a.x / l, a.y / l}; }
const double kTwoPi = 2 * 3.14159265358979323846;
double wrap(double t) {  // into [0, 2 pi)
  t = std::fmod(t, kTwoPi);
  return t < 0 ? t + kTwoPi : t;
}

struct Curve {
  bool arc = false;
  Vec2 a, b;                 // line: start and end
  Vec2 c;                    // arc: center
  double R = 0, t0 = 0, sweep = 0;  // arc: radius, start angle, signed sweep (> 0 counterclockwise)
};

Curve of(const Segment& s, const std::string& where) {
  Curve c;
  c.a = s.a;
  c.b = s.b;
  if (s.kind != Segment::Kind::Arc) return c;
  c.arc = true;
  const double ax = s.a.x, ay = s.a.y, bx = s.mid.x, by = s.mid.y, cx = s.b.x, cy = s.b.y;
  const double d = 2 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
  if (std::abs(d) < 1e-12) throw FeatureError(where + ": an arc's three points are in a line");
  const double a2 = ax * ax + ay * ay, b2 = bx * bx + by * by, c2 = cx * cx + cy * cy;
  c.c = {(a2 * (by - cy) + b2 * (cy - ay) + c2 * (ay - by)) / d, (a2 * (cx - bx) + b2 * (ax - cx) + c2 * (bx - ax)) / d};
  c.R = len(sub(s.a, c.c));
  c.t0 = std::atan2(s.a.y - c.c.y, s.a.x - c.c.x);
  const double t1 = std::atan2(s.b.y - c.c.y, s.b.x - c.c.x);
  const bool ccw = cross(sub(s.mid, s.a), sub(s.b, s.mid)) > 0;
  c.sweep = ccw ? wrap(t1 - c.t0) : -wrap(c.t0 - t1);
  return c;
}

Vec2 at(const Curve& c, double u) {
  if (!c.arc) return add(c.a, mul(sub(c.b, c.a), u));
  const double t = c.t0 + u * c.sweep;
  return {c.c.x + c.R * std::cos(t), c.c.y + c.R * std::sin(t)};
}

// The point of the (whole, unbounded) line or circle nearest q, and where it is along the segment
// (0 = start, 1 = end; outside [0, 1] = beyond the segment).
Vec2 foot(const Curve& c, Vec2 q, double& u) {
  if (!c.arc) {
    const Vec2 d = sub(c.b, c.a);
    u = dot(sub(q, c.a), d) / dot(d, d);
    return at(c, u);
  }
  const double t = std::atan2(q.y - c.c.y, q.x - c.c.x) - c.t0;
  u = c.sweep > 0 ? wrap(t) / c.sweep : wrap(-t) / -c.sweep;
  if (u > 1 + 1e-9) {  // past the end: measure from the start the other way if that is nearer
    const double back = (kTwoPi - u * std::abs(c.sweep)) / std::abs(c.sweep);
    if (back < u - 1) u = -back;
  }
  return add(c.c, mul(unit(sub(q, c.c)), c.R));
}

Segment piece(const Curve& c, double u0, double u1) {
  Segment s;
  s.a = at(c, u0);
  s.b = at(c, u1);
  if (c.arc) {
    s.kind = Segment::Kind::Arc;
    s.mid = at(c, (u0 + u1) / 2);
  }
  return s;
}

// Centers of circles of radius r touching both curves.
std::vector<Vec2> centers(const Curve& p, const Curve& q, double r) {
  struct Off {
    bool circle;
    Vec2 o, d;  // line: a point and the direction; circle: o = center
    double R;
  };
  auto offsets = [r](const Curve& c) {
    std::vector<Off> v;
    if (!c.arc) {
      const Vec2 d = unit(sub(c.b, c.a)), n{-d.y, d.x};
      for (double s : {1.0, -1.0}) v.push_back({false, add(c.a, mul(n, s * r)), d, 0});
    } else {
      for (double s : {1.0, -1.0})
        if (c.R + s * r > 1e-9) v.push_back({true, c.c, {}, c.R + s * r});
    }
    return v;
  };
  std::vector<Vec2> out;
  auto lineCircle = [&out](const Off& l, const Off& c) {
    const Vec2 f = sub(l.o, c.o);
    const double b = dot(f, l.d), disc = b * b - (dot(f, f) - c.R * c.R);
    if (disc < -1e-9) return;
    const double s = std::sqrt(std::max(0.0, disc));
    for (double t : {-b + s, -b - s}) out.push_back(add(l.o, mul(l.d, t)));
  };
  for (const Off& a : offsets(p))
    for (const Off& b : offsets(q)) {
      if (!a.circle && !b.circle) {
        const double det = cross(a.d, b.d);
        if (std::abs(det) < 1e-12) continue;
        out.push_back(add(a.o, mul(a.d, cross(sub(b.o, a.o), b.d) / det)));
      } else if (!a.circle) {
        lineCircle(a, b);
      } else if (!b.circle) {
        lineCircle(b, a);
      } else {
        const double d = len(sub(b.o, a.o));
        if (d < 1e-12) continue;
        const double x = (a.R * a.R - b.R * b.R + d * d) / (2 * d), h2 = a.R * a.R - x * x;
        if (h2 < -1e-9) continue;
        const Vec2 e = unit(sub(b.o, a.o)), n{-e.y, e.x}, base = add(a.o, mul(e, x));
        const double h = std::sqrt(std::max(0.0, h2));
        out.push_back(add(base, mul(n, h)));
        out.push_back(add(base, mul(n, -h)));
      }
    }
  return out;
}

// radii[i] rounds the corner at the end of segment i (between it and the next one).
Loop round(const Loop& in, const std::vector<double>& radii, const std::string& where) {
  const size_t n = in.segments.size();
  if (std::none_of(radii.begin(), radii.end(), [](double r) { return r > 0; })) return in;
  std::vector<Curve> cs;
  for (const Segment& s : in.segments) cs.push_back(of(s, where));
  std::vector<double> u0(n, 0), u1(n, 1);
  std::vector<std::optional<Segment>> arcs(n);
  for (size_t i = 0; i < n; ++i) {
    const double r = radii[i];
    if (r <= 0) continue;
    const size_t j = (i + 1) % n;
    const Vec2 v = in.segments[i].b;
    double best = std::numeric_limits<double>::infinity(), bi = 0, bj = 0;
    Vec2 bc, bt1, bt2;
    for (const Vec2& c : centers(cs[i], cs[j], r)) {
      double a, b;
      const Vec2 t1 = foot(cs[i], c, a), t2 = foot(cs[j], c, b);
      const double tol = 1e-6 * std::max(1.0, r);
      if (std::abs(len(sub(c, t1)) - r) > tol || std::abs(len(sub(c, t2)) - r) > tol) continue;
      if (a < -1e-9 || a > 1 + 1e-9 || b < -1e-9 || b > 1 + 1e-9) continue;
      const double score = len(sub(t1, v)) + len(sub(t2, v));
      if (score < 1e-9 || score >= best) continue;
      best = score;
      bi = a;
      bj = b;
      bc = c;
      bt1 = t1;
      bt2 = t2;
    }
    if (best == std::numeric_limits<double>::infinity()) {
      throw FeatureError(where + ": a corner radius of " + fmt(r) + " does not fit at the corner (" + fmt(v.x) + ", " + fmt(v.y) + ")",
                         "use a smaller \"r\" (or check that the two segments really meet at an angle there)");
    }
    u1[i] = bi;
    u0[j] = bj;
    const Vec2 m = sub(mul(add(bt1, bt2), 0.5), bc);
    if (len(m) < 1e-9) throw FeatureError(where + ": the corner at (" + fmt(v.x) + ", " + fmt(v.y) + ") is not a corner (the segments are tangent)");
    Segment s;
    s.kind = Segment::Kind::Arc;
    s.a = bt1;
    s.b = bt2;
    s.mid = add(bc, mul(unit(m), r));
    arcs[i] = s;
  }
  Loop out = in;
  out.segments.clear();
  for (size_t i = 0; i < n; ++i) {
    if (u1[i] - u0[i] < -1e-9) {
      throw FeatureError(where + ": the corner radii at both ends of segment " + std::to_string(i + 1) + " overlap",
                         "use smaller radii there");
    }
    if (u1[i] - u0[i] > 1e-9) out.segments.push_back(piece(cs[i], u0[i], u1[i]));
    if (arcs[i]) out.segments.push_back(*arcs[i]);
  }
  for (size_t i = 0; i < out.segments.size(); ++i)  // exact joins
    out.segments[i].a = out.segments[(i + out.segments.size() - 1) % out.segments.size()].b;
  return out;
}
}  // namespace corner

// {"type": "polygon", "points": [[x, y], ...], "r": 2}: "r" rounds every corner.
Loop polygon(const json& e, const Params& p, const std::string& where) {
  const json& pts = need(e, "points", where);
  if (!pts.is_array() || pts.size() < 3) throw FeatureError(where + ": \"points\" needs at least 3 points");
  LoopBuilder b(vec2(pts[0], p, where + " point"));
  for (size_t i = 1; i < pts.size(); ++i) b.line(vec2(pts[i], p, where + " point"));
  b.line(vec2(pts[0], p, where + " point"));
  Loop loop = b.close(where);
  const double r = numOr(e, "r", 0, p, where);
  if (r < 0) throw FeatureError(where + ": corner radius r must be >= 0");
  return corner::round(loop, std::vector<double>(loop.segments.size(), r), where);
}

// {"type": "path", "start": [x, y], "segments": [{"line": [x, y]}, {"arc": {"through": [x, y], "to": [x, y]}}]}
// A segment's "r" rounds the corner at its end: {"line": [x, y], "r": 2} (the last segment's, the
// corner at the start).
Loop path(const json& e, const Params& p, const std::string& where) {
  LoopBuilder b(vec2(need(e, "start", where), p, where + " start"));
  const json& segs = need(e, "segments", where);
  if (!segs.is_array() || segs.empty()) throw FeatureError(where + ": \"segments\" must be a non-empty array");
  std::vector<double> radii;
  for (size_t i = 0; i < segs.size(); ++i) {
    const json& s = segs[i];
    std::string w = where + " segment " + std::to_string(i + 1);
    const size_t before = b.size();
    if (s.contains("line")) {
      b.line(vec2(s["line"], p, w));
    } else if (s.contains("arc")) {
      const json& a = s["arc"];
      b.arc(vec2(need(a, "through", w), p, w + " through"), vec2(need(a, "to", w), p, w + " to"));
    } else {
      throw FeatureError(w + " must be {\"line\": [x, y]} or {\"arc\": {\"through\": [x, y], \"to\": [x, y]}}");
    }
    const double r = numOr(s, "r", 0, p, w);
    if (r < 0) throw FeatureError(w + ": corner radius r must be >= 0");
    if (b.size() > before) radii.push_back(r);
    else if (r > 0 && !radii.empty()) radii.back() = r;  // a zero-length line: its corner is the previous one's
  }
  Loop loop = b.close(where);
  radii.resize(loop.segments.size(), 0);
  return corner::round(loop, radii, where);
}

// ---- body operations ---------------------------------------------------------------

void requireValid(Kernel& k, const Shape& s, const std::string& what) {
  if (!k.isValid(s)) throw FeatureError(what + " produced an invalid solid");
}

// After an add / cut: checks now (checkEach) or leaves it to the engine's final check.
void checkLater(Kernel& k, State& st, const Shape& s, const std::string& what) {
  if (st.checkEach) requireValid(k, s, what);
  else st.unchecked = true;
}

void adopt(State& st, const OpResult& r, const std::string& id) {
  std::vector<std::string> owner(r.faceSource.size());
  std::vector<FaceLookPtr> look(r.faceSource.size());
  for (size_t i = 0; i < r.faceSource.size(); ++i) {
    int src = r.faceSource[i];
    owner[i] = (src >= 0 && size_t(src) < st.faceOwner.size()) ? st.faceOwner[src] : id;
    if (src >= 0 && size_t(src) < st.faceLook.size()) look[i] = st.faceLook[src];
  }
  st.body = r.shape;
  st.faceOwner = std::move(owner);
  st.faceLook = std::move(look);
}

// Joins (add/new) or subtracts (cut) a tool solid. Returns a warning.
std::string applyOp(Kernel& k, State& st, const Shape& tool, const std::string& op, const std::string& id,
                    const std::vector<FaceLookPtr>& toolLooks = {}) {
  st.tools[id].push_back({tool, op == "cut" ? "cut" : "add"});
  if (op == "new" || (op == "add" && !st.body)) {
    if (st.body) {
      throw FeatureError("the model already has a body", "use \"op\": \"add\" to join it, or \"cut\" to remove material");
    }
    // A first solid from a sketch is valid by construction, and checking a big import is slow;
    // only a rebuild after a failed final check (checkEach) looks at it.
    if (st.checkEach) requireValid(k, tool, "this feature");
    st.body = tool;
    st.faceOwner.assign(k.faces(tool).size(), id);
    st.faceLook = toolLooks;
    st.faceLook.resize(st.faceOwner.size());
    int n = k.solidCount(tool);
    return n > 1 ? "this makes " + std::to_string(n) + " separate bodies" : "";
  }
  if (op == "add") {
    int before = k.solidCount(st.body);
    OpResult r = k.boolean(st.body, tool, Kernel::Bool::Fuse);
    checkLater(k, st, r.shape, "the add");
    adopt(st, r, id);
    int after = k.solidCount(st.body);
    return after > before ? "the added material does not touch the body, so it is a separate body" : "";
  }
  if (op == "cut") {
    if (!st.body) throw FeatureError("there is nothing to cut yet", "use \"op\": \"new\" for the first solid");
    double before = k.volume(st.body);
    OpResult r = k.boolean(st.body, tool, Kernel::Bool::Cut);
    if (k.solidCount(r.shape) == 0) throw FeatureError("the cut removes the whole body");
    checkLater(k, st, r.shape, "the cut");
    double after = k.volume(r.shape);
    adopt(st, r, id);
    if (std::fabs(before - after) <= 1e-9 * std::max(1.0, before)) {
      return "the cut removes nothing; check the sketch plane and direction (try \"direction\": \"both\")";
    }
    return "";
  }
  throw FeatureError("unknown op \"" + op + "\"", "use new, add or cut");
}

// Length that surely goes through the whole body from anywhere near it.
double throughLength(Kernel& k, const State& st, const Shape& extra) {
  std::array<Vec3, 2> b{};
  bool any = false;
  for (const Shape& s : {st.body, extra}) {
    if (!s) continue;
    auto bb = k.bounds(s);
    if (!any) b = bb;
    b[0] = {std::min(b[0].x, bb[0].x), std::min(b[0].y, bb[0].y), std::min(b[0].z, bb[0].z)};
    b[1] = {std::max(b[1].x, bb[1].x), std::max(b[1].y, bb[1].y), std::max(b[1].z, bb[1].z)};
    any = true;
  }
  Vec3 d = b[1] - b[0];
  return 2 * std::sqrt(dot(d, d)) + 10;
}

const SketchData& sketchOf(const json& f, const State& st, const std::string& where) {
  std::string id = str(f, "sketch", "");
  if (id.empty()) throw FeatureError(where + " needs \"sketch\": the id of a sketch feature");
  auto it = st.sketches.find(id);
  if (it == st.sketches.end()) throw FeatureError("\"" + id + "\" is not a sketch");
  if (!it->second->region)
    throw FeatureError("sketch \"" + id + "\" has no closed profile",
                       "draw a closed shape: a rectangle, circle, polygon, slot, or lines that end where they started");
  return *it->second;
}

// Tries `attempt(value)`; on failure, bisects for the largest value that works.
template <class Fn>
OpResult withBisect(Kernel& k, double valueIn, const char* noun, const char* letter, size_t count, Fn&& attempt) {
  // Every double here is volatile: on MinGW a double kept in a register across a caught OCCT
  // exception came back as garbage ("largest radius that works is about 1.3e-311 mm").
  const volatile double value = valueIn;
  auto works = [&](double v, OpResult* out, std::string* why) {
    try {
      OpResult r = attempt(v);
      if (!k.isValid(r.shape)) {
        if (why) *why = "the result is not a valid solid";
        return false;
      }
      if (out) *out = r;
      return true;
    } catch (const KernelError& e) {
      if (why) *why = e.what();
      return false;
    }
  };
  OpResult r;
  std::string why;
  if (works(value, &r, &why)) return r;
  volatile double lo = 0, hi = value;
  for (int i = 0; i < 6; ++i) {
    double mid = (lo + hi) / 2;
    if (works(mid, nullptr, nullptr)) lo = mid;
    else hi = mid;
  }
  std::string msg = std::string(noun) + " " + letter + "=" + fmt(value) + " failed on " + std::to_string(count) +
                    (count == 1 ? " edge" : " edges");
  if (why != std::string(noun) + " failed") msg += " (" + why + ")";  // skip the uninformative default
  if (lo > 0) {
    double shown = std::floor(lo * 10) / 10;
    if (shown <= 0) shown = lo;
    FeatureError err(msg, std::string("largest ") + (letter[0] == 'r' ? "radius" : "distance") +
                              " that works on these edges is about " + fmt(shown) + " mm");
    err.fix = {{"path", letter}, {"value", shown}};
    throw err;
  }
  throw FeatureError(msg, std::string("it fails even when tiny: check which edges are selected (smooth or seam edges cannot be ") +
                              noun + "ed)");
}

// ---- features ----------------------------------------------------------------------

std::string sketch(Kernel& k, const Feature& f, const Params& p, State& st) {
  auto sk = std::make_shared<SketchData>();
  sk->profile.frame = resolvePlane(k, need(f.data, "plane", "sketch"), f.data, p, st);
  json ents = need(f.data, "entities", "sketch");
  // An empty sketch is valid while it is being drawn: it has a plane but no profile yet.
  if (!ents.is_array()) throw FeatureError("sketch \"entities\" must be an array");
  const std::string warning = applySketchRelations(ents, f.data.value("relations", json()), p);
  for (size_t i = 0; i < ents.size(); ++i) {
    const json& e = ents[i];
    std::string type = str(e, "type", "");
    std::string where = "entity " + std::to_string(i + 1) + " (" + type + ")";
    // Reference geometry (centerlines, points, construction entities) and open contours shape
    // nothing; they guide relations and dimensions.
    if (type == "path" && e.value("open", false) && !e.value("construction", false)) {  // a sweep path
      LoopBuilder b(vec2(need(e, "start", where), p, where + " start"));
      for (const json& s : need(e, "segments", where)) {
        if (s.contains("line")) b.line(vec2(s["line"], p, where));
        else if (s.contains("arc")) b.arc(vec2(need(s["arc"], "through", where), p, where), vec2(need(s["arc"], "to", where), p, where));
      }
      sk->paths.push_back(b.open());
    } else if (type == "line" && !e.value("construction", false)) {  // a plain line can be a path too
      LoopBuilder b(vec2(need(e, "a", where), p, where));
      b.line(vec2(need(e, "b", where), p, where));
      sk->paths.push_back(b.open());
    }
    if (type == "line" || type == "point" || e.value("construction", false) || e.value("open", false)) continue;
    if (type == "rectangle") sk->profile.loops.push_back(rectangle(e, p, where));
    else if (type == "circle") sk->profile.loops.push_back(circle(e, p, where));
    else if (type == "polygon") sk->profile.loops.push_back(polygon(e, p, where));
    else if (type == "path") sk->profile.loops.push_back(path(e, p, where));
    else throw FeatureError("entity " + std::to_string(i + 1) + " has unknown type \"" + type + "\"",
                            "use rectangle, circle, polygon, path, point or a construction line");
  }
  if (!sk->profile.loops.empty()) sk->region = k.region(sk->profile);
  st.sketches[f.id] = sk;
  return warning;
}

std::string extrude(Kernel& k, const Feature& f, const Params& p, State& st) {
  const SketchData& sk = sketchOf(f.data, st, "extrude");
  std::string op = str(f.data, "op", st.body ? "add" : "new");
  bool through = f.data.value("through_all", false);
  std::string dir = str(f.data, "direction", op == "cut" ? (through ? "both" : "reverse") : "normal");
  Vec3 n = sk.profile.frame.normal;
  // End conditions (SolidWorks): blind (depth), up_to_vertex ("vertex": [x, y, z]),
  // up_to_surface / offset_from_surface ("face": a face selector parallel to the sketch, "offset").
  const std::string end = str(f.data, "end", "blind");
  double depth = 0;
  if (!through && (end == "up_to_vertex" || end == "up_to_surface" || end == "offset_from_surface" || end == "up_to_next")) {
    double s = 0;  // signed distance from the sketch plane along its normal
    if (end == "up_to_next") {
      // The nearest flat face of the body, parallel to the sketch and in front of it, that the
      // profile's outline overlaps (seen along the normal).
      if (!st.body) throw FeatureError("up to next needs a body to reach");
      const double sign = dir == "reverse" ? -1 : 1;
      const Frame& fr = sk.profile.frame;
      auto box2 = [&](const std::array<Vec3, 2>& b) {
        std::array<double, 4> r{1e300, 1e300, -1e300, -1e300};
        for (int i = 0; i < 8; ++i) {
          const Vec3 c{(i & 1) ? b[1].x : b[0].x, (i & 2) ? b[1].y : b[0].y, (i & 4) ? b[1].z : b[0].z};
          const Vec2 q = fr.toLocal(c);
          r = {std::min(r[0], q.x), std::min(r[1], q.y), std::max(r[2], q.x), std::max(r[3], q.y)};
        }
        return r;
      };
      const auto pb = box2(k.bounds(sk.region));
      double best = 1e300;
      const auto& fs = k.faces(st.body);
      for (size_t i = 0; i < fs.size(); ++i) {
        if (fs[i].kind != SurfaceKind::Plane || std::abs(std::abs(dot(fs[i].normal, n)) - 1) > 1e-6) continue;
        const double d = sign * dot(fs[i].centroid - fr.origin, n);
        if (d <= 1e-6 || d >= best) continue;
        const auto fb = box2(fs[i].bounds);
        if (fb[0] < pb[2] - 1e-6 && fb[2] > pb[0] + 1e-6 && fb[1] < pb[3] - 1e-6 && fb[3] > pb[1] + 1e-6) best = d;
      }
      if (best >= 1e300) throw FeatureError("up to next: nothing of the body is in front of the sketch", "flip the direction or use blind");
      s = sign * best;
    } else if (end == "up_to_vertex") {
      const json& v = need(f.data, "vertex", "extrude up to vertex");
      Vec3 at;
      if (v.is_string() && st.axes.count(v.get<std::string>())) at = st.axes.at(v.get<std::string>()).point;  // a reference point
      else {
        if (!v.is_array() || v.size() != 3) throw FeatureError("\"vertex\" must be [x, y, z] or a reference point id");
        at = {evalValue(v[0], p, "vertex"), evalValue(v[1], p, "vertex"), evalValue(v[2], p, "vertex")};
      }
      s = dot(at - sk.profile.frame.origin, n);
    } else {
      if (!st.body) throw FeatureError("up to surface needs a body to reach");
      std::vector<std::string> warnings;
      const std::vector<int> faces = selectFaces(k, st, need(f.data, "face", "extrude up to surface"), p, &warnings);
      if (faces.empty()) throw FeatureError("up to surface: the face was not found");
      const FaceInfo& fi = k.faces(st.body)[size_t(faces.front())];
      if (fi.kind != SurfaceKind::Plane || std::abs(std::abs(dot(fi.normal, n)) - 1) > 1e-6)
        throw FeatureError("up to surface: the face must be flat and parallel to the sketch");
      s = dot(fi.centroid - sk.profile.frame.origin, n);
      const double offset = end == "offset_from_surface" ? numOr(f.data, "offset", 0, p, "extrude offset") : 0;
      s += s >= 0 ? -offset : offset;  // stop short of the face by the offset
    }
    if (std::abs(s) < 1e-9) throw FeatureError("the end is on the sketch plane: nothing to extrude");
    dir = s > 0 ? "normal" : "reverse";
    depth = std::abs(s);
  } else {
    depth = through ? throughLength(k, st, sk.region) : num(f.data, "depth", p, "extrude");
  }
  if (depth <= 0) throw FeatureError("extrude depth must be > 0 (got " + fmt(depth) + ")");
  Shape region = sk.region;
  if (f.data.contains("thin")) {  // thin feature: a wall this thick around the profile
    const double t = num(f.data, "thin", p, "extrude thin");
    if (t <= 0) throw FeatureError("thin thickness must be > 0");
    region = k.thinRegion(region, t);
  }
  const double draft = numOr(f.data, "draft", 0, p, "extrude draft");
  const double depth2 = f.data.contains("depth2") ? num(f.data, "depth2", p, "extrude direction 2") : 0;
  if (depth2 < 0) throw FeatureError("direction 2 depth must be >= 0");
  Shape tool;
  if ((dir == "normal" || dir == "reverse") && depth2 > 0) {  // direction 2: the other way too
    const Vec3 along = dir == "normal" ? n : n * -1.0;
    tool = k.prism(k.translate(region, along * -depth2), along * (depth + depth2));
  } else if (dir == "normal") tool = draft != 0 ? k.draftPrism(region, n * depth, draft) : k.prism(region, n * depth);
  else if (dir == "reverse") tool = draft != 0 ? k.draftPrism(region, n * -depth, draft) : k.prism(region, n * -depth);
  else if (dir == "both") {
    double total = through ? 2 * depth : depth;  // "both" with a depth is symmetric (mid-plane)
    tool = k.prism(k.translate(region, n * (-total / 2)), n * total);
  } else {
    throw FeatureError("unknown direction \"" + dir + "\"", "use normal, reverse or both");
  }
  return applyOp(k, st, tool, op, f.id);
}

// {"type": "sweep", "sketch": profile, "path": a sketch with an open contour (or a line), "op"}
// {"type": "sketch3d", "points": [[x, y, z], ...], "corner_r": mm}: a 3D sketch (SolidWorks), a
// polyline through space with optionally rounded corners, used as a sweep path.
std::string sketch3d(Kernel& k, const Feature& f, const Params& p, State& st) {
  const json& pts = need(f.data, "points", "3D sketch");
  if (!pts.is_array() || pts.size() < 2) throw FeatureError("a 3D sketch needs \"points\": two or more [x, y, z]");
  std::vector<Vec3> points;
  for (const json& q : pts) points.push_back(vec3(q, p, "3D sketch point"));
  auto sk = std::make_shared<SketchData>();
  sk->wire3d = k.polyline3d(points, numOr(f.data, "corner_r", 0, p, "3D sketch"));
  st.sketches[f.id] = sk;
  return "";
}

std::string sweep(Kernel& k, const Feature& f, const Params& p, State& st) {
  const SketchData& sk = sketchOf(f.data, st, "sweep");
  const std::string pathId = str(f.data, "path", "");
  const auto it = st.sketches.find(pathId);
  if (pathId.empty() || it == st.sketches.end()) throw FeatureError("sweep needs \"path\": the id of a sketch drawn before it");
  if (it->second->paths.empty() && !it->second->wire3d) throw FeatureError("the path sketch needs an open contour (a chain of lines or arcs)");
  const Shape spine = it->second->wire3d ? it->second->wire3d : k.spine(it->second->paths.front(), it->second->profile.frame);
  const double twist = numOr(f.data, "twist", 0, p, "sweep twist"), endScale = numOr(f.data, "end_scale", 1, p, "sweep end scale");
  if (endScale <= 0) throw FeatureError("sweep end_scale must be > 0");
  const Shape tool = twist != 0 || endScale != 1 ? k.sweepTwist(sk.region, spine, twist, endScale) : k.sweep(sk.region, spine);
  return applyOp(k, st, tool, str(f.data, "op", st.body ? "add" : "new"), f.id);
}

// {"type": "loft", "sketches": [profile ids in order, 2 or more], "op"}
std::string loft(Kernel& k, const Feature& f, const Params& p, State& st) {
  (void)p;
  const json& ids = need(f.data, "sketches", "loft");
  if (!ids.is_array() || ids.size() < 2) throw FeatureError("loft needs \"sketches\": two or more profile sketch ids, in order");
  std::vector<Shape> regions;
  for (const json& id : ids) {
    const auto it = st.sketches.find(id.is_string() ? id.get<std::string>() : "");
    if (it == st.sketches.end() || !it->second->region) throw FeatureError("loft: " + id.dump() + " is not a sketch with a closed profile before the loft");
    regions.push_back(it->second->region);
  }
  return applyOp(k, st, k.loft(regions), str(f.data, "op", st.body ? "add" : "new"), f.id);
}

std::string revolve(Kernel& k, const Feature& f, const Params& p, State& st) {
  const SketchData& sk = sketchOf(f.data, st, "revolve");
  const Frame& fr = sk.profile.frame;
  const json& axis = need(f.data, "axis", "revolve");
  Vec2 pt{0, 0}, dir{0, 0};
  if (axis.is_string() && axis.get<std::string>() == "x") dir = {1, 0};
  else if (axis.is_string() && axis.get<std::string>() == "y") dir = {0, 1};
  else if (axis.is_object()) {
    pt = vec2(need(axis, "point", "revolve axis"), p, "revolve axis point");
    dir = vec2(need(axis, "dir", "revolve axis"), p, "revolve axis dir");
  } else {
    throw FeatureError("revolve \"axis\" must be \"x\", \"y\" or {\"point\": [x, y], \"dir\": [dx, dy]} (sketch coordinates)");
  }
  Vec3 worldDir = fr.xdir * dir.x + fr.ydir * dir.y;
  if (dot(worldDir, worldDir) < 1e-12) throw FeatureError("revolve axis direction must not be [0, 0]");
  double angle = numOr(f.data, "angle", 360, p, "revolve");
  if (angle == 0 || std::fabs(angle) > 360) throw FeatureError("revolve angle must be between 0 and 360 degrees");
  Shape tool = k.revolve(sk.region, fr.toWorld(pt), worldDir, angle);
  return applyOp(k, st, tool, str(f.data, "op", st.body ? "add" : "new"), f.id);
}

std::string selectorWarnings(const std::vector<std::string>& warnings) {
  std::string out;
  for (const auto& warning : warnings) out += (out.empty() ? "" : "; ") + warning;
  return out;
}

// SolidWorks' full round fillet: {"type": "fillet", "full_round": <face selector>} replaces each
// picked flat face (say a tab's end) with a half-round as wide as the face, between the two
// parallel side faces next to it. A fillet of exactly half the width fails in OpenCascade, so
// this cuts the two corners away with a tool whose arc is tangent to both sides.
std::string fullRound(Kernel& k, const Feature& f, const Params& p, State& st) {
  std::vector<std::string> warnings;
  std::vector<int> centers;
  try {
    centers = selectFaces(k, st, f.data["full_round"], p, &warnings);
  } catch (FeatureError& e) {
    if (e.fix.is_object() && e.fix.contains("value")) e.fix["path"] = "full_round";
    throw;
  }
  // Each face's geometry is read up front: the cuts renumber the faces.
  struct Round { Vec3 o, m, n, t; double r, len; };
  std::vector<Round> rounds;
  const std::vector<FaceInfo> faces = k.faces(st.body);
  const std::vector<EdgeInfo>& edges = k.edges(st.body);
  for (int c : centers) {
    const FaceInfo& C = faces[size_t(c)];
    const std::string where = "full_round face at " + fmt(C.centroid.x) + ", " + fmt(C.centroid.y) + ", " + fmt(C.centroid.z);
    if (C.kind != SurfaceKind::Plane) throw FeatureError(where + " is not flat", "pick the flat face the round replaces (a tab's end)");
    const Vec3 n = C.normal;
    std::set<int> next;
    for (const EdgeInfo& e : edges)
      if (std::find(e.faces.begin(), e.faces.end(), c) != e.faces.end())
        for (int g : e.faces)
          if (g != c) next.insert(g);
    // The two side faces: flat, at right angles to the face, facing away from each other; of
    // several such pairs (a rectangular face has two), the closest: a round goes the narrow way.
    int s1 = -1, s2 = -1;
    double best = 1e300;
    for (int a : next)
      for (int b : next) {
        const FaceInfo &A = faces[size_t(a)], &B = faces[size_t(b)];
        if (A.kind != SurfaceKind::Plane || B.kind != SurfaceKind::Plane || std::abs(dot(A.normal, n)) > 1e-6 ||
            dot(A.normal, B.normal) > -1 + 1e-9)
          continue;
        const double gap = dot(A.centroid - B.centroid, A.normal);
        if (gap > 1e-6 && gap < best) {
          best = gap;
          s1 = a;
          s2 = b;
        }
      }
    if (s1 < 0)
      throw FeatureError(where + " has no two parallel side faces next to it",
                         "a full round goes between two parallel flat faces (a tab's sides); use a fillet with r instead");
    const Vec3 m = faces[size_t(s1)].normal;
    const double w = dot(faces[size_t(s1)].centroid - faces[size_t(s2)].centroid, m);
    const double r = w / 2;
    const Vec3 t = normalized(cross(n, m));
    // Along the round it runs as far as both side faces go (as in SolidWorks, it carries on past
    // the face until it runs out of the sides or into another face), from bounding box corners.
    auto span = [&](const std::array<Vec3, 2>& b) {
      double lo = 1e300, hi = -1e300;
      for (int i = 0; i < 8; ++i) {
        const Vec3 q{(i & 1 ? b[1] : b[0]).x, (i & 2 ? b[1] : b[0]).y, (i & 4 ? b[1] : b[0]).z};
        lo = std::min(lo, dot(q, t));
        hi = std::max(hi, dot(q, t));
      }
      return std::pair<double, double>(lo, hi);
    };
    const auto sc = span(C.bounds), sa = span(faces[size_t(s1)].bounds), sb = span(faces[size_t(s2)].bounds);
    const double t0 = std::min(sc.first, std::max(sa.first, sb.first));
    const double t1 = std::max(sc.second, std::min(sa.second, sb.second));
    const double e = std::min(0.1, 0.05 * r);  // overshoot into the air around the face
    Vec3 o = C.centroid - m * (dot(C.centroid - faces[size_t(s1)].centroid, m) + r);  // middle line
    o = o + t * (t0 - e - dot(o, t));
    rounds.push_back({o, m, n, t, r, t1 - t0 + 2 * e});
  }
  for (const Round& rd : rounds) {
    const double r = rd.r, e = std::min(0.1, 0.05 * r);
    Profile pr;
    pr.frame.origin = rd.o;
    pr.frame.xdir = rd.m;
    pr.frame.ydir = rd.n * -1.0;  // into the part
    pr.frame.normal = rd.t;
    // The two corners, joined by a sliver above the face: everything outside the half circle.
    Loop l;
    const Vec2 q[6] = {{-r - e, -e}, {r + e, -e}, {r + e, r}, {r, r}, {-r, r}, {-r - e, r}};
    for (int i = 0; i < 6; ++i) {
      if (i == 3) l.segments.push_back({Segment::Kind::Arc, q[3], q[4], {0, 0}});
      else l.segments.push_back({Segment::Kind::Line, q[i], q[(i + 1) % 6], {}});
    }
    pr.loops.push_back(l);
    const Shape tool = k.prism(k.region(pr), rd.t * rd.len);
    const double before = k.volume(st.body);
    OpResult res;
    try {
      res = k.boolean(st.body, tool, Kernel::Bool::Cut);
    } catch (const KernelError& err) {
      throw FeatureError(std::string("full round r=") + fmt(r) + " failed (" + err.what() + ")");
    }
    requireValid(k, res.shape, "the full round");
    if (k.volume(res.shape) >= before - 1e-9) throw FeatureError("full round r=" + fmt(r) + " removed nothing");
    adopt(st, res, f.id);
  }
  return selectorWarnings(warnings);
}

std::string filletOrChamfer(Kernel& k, const Feature& f, const Params& p, State& st, bool isFillet) {
  const char* noun = isFillet ? "fillet" : "chamfer";
  const char* letter = isFillet ? "r" : "d";
  std::vector<std::string> warnings;
  std::vector<int> edges;
  try {
    if (f.data.contains("edges") && !f.data["edges"].is_null()) edges = selectEdges(k, st, f.data["edges"], p, &warnings);
  } catch (FeatureError& e) {
    if (e.fix.is_object() && e.fix.contains("value")) e.fix["path"] = "edges";
    throw;
  }
  // Face fillet / chamfer: every edge around the picked faces, as SolidWorks does for a face.
  if (f.data.contains("faces") && !f.data["faces"].is_null()) {
    const std::vector<int> faces = selectFaces(k, st, f.data["faces"], p, &warnings);
    const std::vector<EdgeInfo>& all = k.edges(st.body);
    for (int i = 0; i < int(all.size()); ++i) {
      if (all[size_t(i)].seam) continue;
      for (int face : all[size_t(i)].faces)
        if (std::find(faces.begin(), faces.end(), face) != faces.end() && std::find(edges.begin(), edges.end(), i) == edges.end()) {
          edges.push_back(i);
          break;
        }
    }
  }
  if (edges.empty()) throw FeatureError(std::string(noun) + " needs \"edges\" or \"faces\"");
  double v = num(f.data, letter, p, noun);
  if (v <= 0) throw FeatureError(std::string(noun) + " " + letter + " must be > 0");
  // r2: variable radius (r at each edge's start, r2 at its end); d2: distance-distance chamfer.
  const char* second = isFillet ? "r2" : "d2";
  const bool hasSecond = f.data.contains(second) && !f.data[second].is_null();
  const double v2 = hasSecond ? num(f.data, second, p, noun) : 0;
  if (hasSecond && v2 <= 0) throw FeatureError(std::string(noun) + " " + second + " must be > 0");
  OpResult r = withBisect(k, v, noun, letter, edges.size(), [&](double x) {
    const double y = v2 > 0 ? v2 * x / v : 0;  // shrink both together when the first is too big
    if (isFillet) return y > 0 ? k.filletVariable(st.body, edges, x, y) : k.fillet(st.body, edges, x);
    return y > 0 ? k.chamferTwo(st.body, edges, x, y) : k.chamfer(st.body, edges, x);
  });
  adopt(st, r, f.id);
  return selectorWarnings(warnings);
}

// {"type": "rib", "sketch": a sketch with an open line or chain, "thickness", "flip"}: a wall t thick,
// centered on the sketch plane, filling from the line toward the body until it meets it (core:
// the fill is clipped to the body's bounding box, which is right for gussets in a corner).
std::string rib(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.body) throw FeatureError("rib needs a body before it");
  const auto found = st.sketches.find(str(f.data, "sketch", ""));
  if (found == st.sketches.end()) throw FeatureError("rib needs \"sketch\": the id of a sketch drawn before it");
  const SketchData& sk = *found->second;
  if (sk.paths.empty()) throw FeatureError("the rib sketch needs an open line or chain of lines");
  const double t = num(f.data, "thickness", p, "rib");
  if (t <= 0) throw FeatureError("rib thickness must be > 0");
  const Frame& fr = sk.profile.frame;
  std::vector<Vec2> pts;
  for (const Segment& s : sk.paths.front().segments) {
    if (pts.empty()) pts.push_back(s.a);
    if (s.kind == Segment::Kind::Arc) pts.push_back(s.mid);
    pts.push_back(s.b);
  }
  const Vec2 a = pts.front(), b = pts.back();
  const double len = std::hypot(b.x - a.x, b.y - a.y);
  if (len < 1e-9) throw FeatureError("the rib line has no length");
  const Vec2 d{(b.x - a.x) / len, (b.y - a.y) / len};
  const auto box = k.bounds(st.body);
  const Vec3 mid{(box[0].x + box[1].x) / 2, (box[0].y + box[1].y) / 2, (box[0].z + box[1].z) / 2};
  const Vec3 span{box[1].x - box[0].x, box[1].y - box[0].y, box[1].z - box[0].z};
  const double L = 2 * std::sqrt(span.x * span.x + span.y * span.y + span.z * span.z) + 10;
  (void)mid;
  // The rib fills toward the body on the side that closes off (adds less); "flip" takes the other.
  auto fill = [&](double side) {
  const Vec2 n{-d.y * side, d.x * side};
  std::vector<Vec2> poly{{a.x - d.x * L, a.y - d.y * L}};
  poly.insert(poly.end(), pts.begin(), pts.end());
  poly.push_back({b.x + d.x * L, b.y + d.y * L});
  poly.push_back({b.x + d.x * L + n.x * L, b.y + d.y * L + n.y * L});
  poly.push_back({a.x - d.x * L + n.x * L, a.y - d.y * L + n.y * L});
  Loop loop;
  for (size_t i = 0; i < poly.size(); ++i) loop.segments.push_back({Segment::Kind::Line, poly[i], poly[(i + 1) % poly.size()], {}});
  Profile prof{fr, {loop}};
  prof.frame.origin = fr.origin + fr.normal * (-t / 2);
  const Shape slab = k.prism(k.region(prof), fr.normal * t);
  // Clip to the bounding box: slab minus (slab minus box).
  Profile rect;
  rect.frame.origin = {0, 0, box[0].z - 1e-6};
  Loop r;
  const Vec2 q[4] = {{box[0].x, box[0].y}, {box[1].x, box[0].y}, {box[1].x, box[1].y}, {box[0].x, box[1].y}};
  for (int i = 0; i < 4; ++i) r.segments.push_back({Segment::Kind::Line, q[i], q[(i + 1) % 4], {}});
  rect.loops.push_back(r);
  const Shape boxShape = k.prism(k.region(rect), Vec3{0, 0, span.z + 2e-6});
  const Shape outside = k.boolean(slab, boxShape, Kernel::Bool::Cut).shape;
  return k.solidCount(outside) ? k.boolean(slab, outside, Kernel::Bool::Cut).shape : slab;
  };
  const double base = k.volume(st.body);
  auto added = [&](const Shape& tool) { return k.volume(k.boolean(st.body, tool, Kernel::Bool::Fuse).shape) - base; };
  const Shape left = fill(1), right = fill(-1);
  const bool leftSmaller = added(left) <= added(right);
  const Shape tool = leftSmaller != f.data.value("flip", false) ? left : right;
  return applyOp(k, st, tool, "add", f.id);
}

namespace {
// A box from three edge vectors at o (u and v at right angles; w any direction).
Shape block(Kernel& k, Vec3 o, Vec3 u, Vec3 v, Vec3 w) {
  Profile pr;
  pr.frame.origin = o;
  pr.frame.xdir = normalized(u);
  pr.frame.ydir = normalized(v);
  pr.frame.normal = cross(pr.frame.xdir, pr.frame.ydir);
  const double a = std::sqrt(dot(u, u)), b = std::sqrt(dot(v, v));
  Loop l;
  const Vec2 q[4] = {{0, 0}, {a, 0}, {a, b}, {0, b}};
  for (int i = 0; i < 4; ++i) l.segments.push_back({Segment::Kind::Line, q[i], q[(i + 1) % 4], {}});
  pr.loops.push_back(l);
  return k.prism(k.region(pr), w);
}
Vec3 anyPerpendicular(Vec3 d) {
  const Vec3 a = std::abs(d.z) < 0.9 ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
  return normalized(cross(d, a));
}
}  // namespace

// {"type": "thicken", "faces": selector, "thickness": t, "flip": bool, "op": "add" | "cut"}: surfacing
// Thicken: the faces grown t mm along their outward normals (inward with flip).
std::string thicken(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.body) throw FeatureError("thicken needs a body before it");
  std::vector<std::string> warnings;
  const std::vector<int> faces = selectFaces(k, st, need(f.data, "faces", "thicken"), p, &warnings);
  if (faces.empty()) throw FeatureError("thicken needs faces");
  const double t = num(f.data, "thickness", p, "thicken");
  if (t <= 0) throw FeatureError("thicken thickness must be > 0");
  const bool flip = f.data.value("flip", false);
  const Shape tool = k.thicken(st.body, faces, flip ? -t : t);
  const std::string w = applyOp(k, st, tool, str(f.data, "op", flip ? "cut" : "add"), f.id);
  const std::string sw = selectorWarnings(warnings);
  return w.empty() ? sw : w;
}

// {"type": "cavity", "margin": mm, "shrink": %}: mold tools: a block around the part with the
// part (grown by the shrinkage) taken out, split at "parting_z" into core and cavity halves.
std::string cavity(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.body) throw FeatureError("cavity needs a part before it");
  const double margin = numOr(f.data, "margin", 10, p, "cavity"), shrink = numOr(f.data, "shrink", 0, p, "cavity");
  if (margin <= 0) throw FeatureError("cavity margin must be > 0");
  const auto box = k.bounds(st.body);
  const Vec3 lo = box[0] - Vec3{margin, margin, margin}, hi = box[1] + Vec3{margin, margin, margin};
  const Vec3 c = (box[0] + box[1]) * 0.5;
  const Shape part = k.scale(st.body, c, 1 + shrink / 100);  // a copy (also when there is no shrinkage)
  // Core and cavity: the block split at the parting plane through the part's middle, each half
  // with the part taken out (a part wholly inside one solid is not a cut OCCT can make).
  const double split = numOr(f.data, "parting_z", c.z, p, "cavity");
  if (split <= box[0].z || split >= box[1].z) throw FeatureError("cavity parting_z must cross the part");
  const Shape lower = block(k, lo, {hi.x - lo.x, 0, 0}, {0, hi.y - lo.y, 0}, {0, 0, split - lo.z});
  const Shape upper = block(k, Vec3{lo.x, lo.y, split}, {hi.x - lo.x, 0, 0}, {0, hi.y - lo.y, 0}, {0, 0, hi.z - split});
  OpResult r;
  r.shape = k.compound({k.boolean(lower, part, Kernel::Bool::Cut).shape, k.boolean(upper, part, Kernel::Bool::Cut).shape});
  st.body = r.shape;
  st.faceOwner.assign(k.faces(st.body).size(), f.id);
  st.faceLook.assign(st.faceOwner.size(), nullptr);
  return "";
}

// {"type": "base_flange", "sketch", "thickness", "bend_radius"}: sheet metal: the sketch made into
// a plate thickness mm thick; later flanges bend with bend_radius.
std::string baseFlange(Kernel& k, const Feature& f, const Params& p, State& st) {
  const SketchData& sk = sketchOf(f.data, st, "base flange");
  const double t = num(f.data, "thickness", p, "base flange");
  if (t <= 0) throw FeatureError("sheet thickness must be > 0");
  const Shape tool = k.prism(sk.region, sk.profile.frame.normal * t);
  auto sheet = std::make_shared<State::Sheet>();
  sheet->region = sk.region;
  sheet->normal = sk.profile.frame.normal;
  sheet->t = t;
  st.sheet = sheet;
  return applyOp(k, st, tool, st.body ? "add" : "new", f.id);
}

// {"type": "edge_flange", "edge": a straight edge on the sheet's face, "length", "thickness",
//  "radius"}: a flange bent up 90 degrees along the edge; the bend is rounded with radius (inner)
//  and radius + thickness (outer) when they fit.
std::string edgeFlange(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.body) throw FeatureError("edge flange needs a sheet metal body");
  std::vector<std::string> warnings;
  const std::vector<int> edges = selectEdges(k, st, f.data.contains("edge") ? f.data["edge"] : need(f.data, "edges", "edge flange"), p, &warnings);
  if (edges.size() != 1) throw FeatureError("edge flange needs one straight edge");
  const EdgeInfo& e = k.edges(st.body).at(size_t(edges.front()));
  if (e.kind != CurveKind::Line || e.faces.size() != 2) throw FeatureError("edge flange needs a straight edge between two flat faces");
  const auto& fs = k.faces(st.body);
  const FaceInfo& f0 = fs.at(size_t(e.faces[0]));
  const FaceInfo& f1 = fs.at(size_t(e.faces[1]));
  if (f0.kind != SurfaceKind::Plane || f1.kind != SurfaceKind::Plane) throw FeatureError("edge flange needs a straight edge between two flat faces");
  // The thin face is the sheet's edge (side); the other is its top.
  const bool firstIsSide = f0.area < f1.area;
  const Vec3 n = firstIsSide ? f1.normal : f0.normal, s = firstIsSide ? f0.normal : f1.normal;
  const double t = num(f.data, "thickness", p, "edge flange"), L = num(f.data, "length", p, "edge flange");
  if (t <= 0 || L <= 0) throw FeatureError("edge flange length and thickness must be > 0");
  const Vec3 d = normalized(e.dir);
  const Vec3 a = e.mid - d * (e.length / 2);
  // The plate: along the edge, from the sheet's underside up to the flange length, t thick outward.
  const Shape plate = block(k, a - n * t, d * e.length, n * (L + t), s * t);
  const std::string w = applyOp(k, st, plate, "add", f.id);
  const double r = numOr(f.data, "radius", 0, p, "edge flange");
  if (st.sheet) {  // remembered for the flat pattern
    auto sheet = std::make_shared<State::Sheet>(*st.sheet);
    sheet->flanges.push_back({a, d, e.length, n, s, L, t, std::max(0.0, r)});
    st.sheet = sheet;
  }
  if (r > 0) {  // round the bend: inner edge on the original edge, outer one on the outside corner
    auto nearest = [&](Vec3 at) {
      int best = -1;
      double bd = 1e9;
      const auto& es = k.edges(st.body);
      for (size_t i = 0; i < es.size(); ++i) {
        if (es[i].kind != CurveKind::Line) continue;
        const Vec3 q = es[i].mid - at;
        const double dd = dot(q, q);
        if (dd < bd) { bd = dd; best = int(i); }
      }
      return bd < 1e-6 ? best : -1;
    };
    try {
      const int inner = nearest(e.mid);
      if (inner >= 0) adopt(st, k.fillet(st.body, {inner}, r), f.id);
      const int outer = nearest(e.mid - n * t + s * t);
      if (outer >= 0) adopt(st, k.fillet(st.body, {outer}, r + t), f.id);
    } catch (const KernelError&) {
      return "the bend radius does not fit; the bend is sharp";
    }
  }
  return w;
}

// {"type": "structural_member", "sketch": lines, "size": outer mm, "wall": mm, "corners": "miter" |
// "overlap"}: weldments: a square tube along every line of the sketch, mitered where two meet.
std::string structuralMember(Kernel& k, const Feature& f, const Params& p, State& st) {
  const auto found = st.sketches.find(str(f.data, "sketch", ""));
  if (found == st.sketches.end()) throw FeatureError("structural member needs \"sketch\": the id of a sketch of lines drawn before it");
  const SketchData& sk = *found->second;
  if (sk.paths.empty()) throw FeatureError("structural member needs lines in its sketch");
  const double w = num(f.data, "size", p, "structural member"), wall = numOr(f.data, "wall", 0, p, "structural member");
  if (w <= 0 || wall < 0 || 2 * wall >= w) throw FeatureError("structural member: size must be > 0 and wall under half of it");
  // Every straight piece; where exactly two pieces meet at an angle the corner is mitered: each tube
  // runs on past the corner and is cut on the plane halfway between the two (corners: "overlap" skips it).
  struct Piece { Vec3 a, b; };
  std::vector<Piece> pieces;
  for (const Loop& path : sk.paths)
    for (const Segment& sg : path.segments) {
      const Vec3 a = sk.profile.frame.toWorld(sg.a), b = sk.profile.frame.toWorld(sg.b);
      if (dot(b - a, b - a) >= 1e-12) pieces.push_back({a, b});
    }
  const bool miter = str(f.data, "corners", "miter") == "miter";
  const auto box = [&] {
    std::array<Vec3, 2> bb{pieces.front().a, pieces.front().a};
    for (const Piece& q : pieces)
      for (Vec3 v : {q.a, q.b}) {
        bb[0] = {std::min(bb[0].x, v.x), std::min(bb[0].y, v.y), std::min(bb[0].z, v.z)};
        bb[1] = {std::max(bb[1].x, v.x), std::max(bb[1].y, v.y), std::max(bb[1].z, v.z)};
      }
    return bb;
  }();
  const double big = 4 * (std::sqrt(dot(box[1] - box[0], box[1] - box[0])) + 2 * w);
  auto ends = [&](size_t i, int end) { return end ? pieces[i].b : pieces[i].a; };
  // For each piece end: the cut plane's normal (pointing to what is cut away), if mitered.
  std::vector<std::array<Vec3, 2>> cutNormal(pieces.size(), {Vec3{}, Vec3{}});
  if (miter)
    for (size_t i = 0; i < pieces.size(); ++i)
      for (int ei = 0; ei < 2; ++ei) {
        const Vec3 at = ends(i, ei);
        int count = 0;
        Vec3 other;
        for (size_t j = 0; j < pieces.size(); ++j)
          for (int ej = 0; ej < 2; ++ej) {
            if (j == i && ej == ei) continue;
            const Vec3 q = ends(j, ej) - at;
            if (dot(q, q) < 1e-10) { ++count; other = normalized(ej ? pieces[j].b - pieces[j].a : pieces[j].a - pieces[j].b); }
          }
        if (count != 1) continue;
        const Vec3 out = normalized(ei ? pieces[i].b - pieces[i].a : pieces[i].a - pieces[i].b);
        const Vec3 m = out - other;  // other points into the corner along its piece
        if (dot(m, m) < 1e-10 || dot(out, other) > 1 - 1e-9) continue;  // straight on, or doubled back
        cutNormal[i][size_t(ei)] = normalized(m);
      }
  std::vector<Shape> tubes;
  for (size_t i = 0; i < pieces.size(); ++i) {
      Vec3 a = pieces[i].a, b = pieces[i].b;
      const Vec3 d = normalized(b - a);
      if (dot(cutNormal[i][0], cutNormal[i][0]) > 0) a = a - d * (2 * w);
      if (dot(cutNormal[i][1], cutNormal[i][1]) > 0) b = b + d * (2 * w);
      const Vec3 dv = b - a;
      const Vec3 u = anyPerpendicular(d), v = cross(d, u);
      Profile pr;
      pr.frame.origin = a;
      pr.frame.xdir = u;
      pr.frame.ydir = v;
      pr.frame.normal = d;
      auto square = [](double h) {
        Loop l;
        const Vec2 q[4] = {{-h, -h}, {h, -h}, {h, h}, {-h, h}};
        for (int i = 0; i < 4; ++i) l.segments.push_back({Segment::Kind::Line, q[i], q[(i + 1) % 4], {}});
        return l;
      };
      pr.loops.push_back(square(w / 2));
      if (wall > 0) pr.loops.push_back(square(w / 2 - wall));
      Shape tube = k.prism(k.region(pr), dv);
      for (int ei = 0; ei < 2; ++ei) {
        const Vec3 m = cutNormal[i][size_t(ei)];
        if (dot(m, m) == 0) continue;
        const Vec3 at = ends(i, ei);
        const Vec3 cu = anyPerpendicular(m), cv = cross(m, cu);
        tube = k.boolean(tube, block(k, at - cu * (big / 2) - cv * (big / 2), cu * big, cv * big, m * big), Kernel::Bool::Cut).shape;
      }
      tubes.push_back(tube);
  }
  if (tubes.empty()) throw FeatureError("structural member needs lines in its sketch");
  std::string warning;
  for (const Shape& tube : tubes) {
    const std::string wn = applyOp(k, st, tube, st.body ? "add" : "new", f.id);
    if (warning.empty()) warning = wn;
  }
  return warning;
}

// {"type": "flat_pattern", "k_factor": 0.44}: sheet metal unfolded. Each edge flange lies flat
// beyond its edge: the sheet ends r short of the edge, the bend adds its allowance
// BA = pi/2 (r + K t) and the flange the rest of its length (L - r). The body becomes the flat blank
// (later cuts are not carried over).
std::string flatPattern(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.sheet) throw FeatureError("flat pattern needs a sheet metal part (a base flange) before it");
  const double K = numOr(f.data, "k_factor", 0.44, p, "flat pattern");
  if (K < 0 || K > 1) throw FeatureError("K-factor must be between 0 and 1");
  const State::Sheet& sh = *st.sheet;
  st.body = nullptr;
  st.faceOwner.clear();
  st.faceLook.clear();
  applyOp(k, st, k.prism(sh.region, sh.normal * sh.t), "new", f.id);
  for (const State::Flange& fl : sh.flanges) {
    const double ba = kPi / 2 * (fl.r + K * fl.t);
    const double out = ba + fl.L - fl.r;  // from r short of the edge
    applyOp(k, st, block(k, fl.a - fl.n * fl.t - fl.s * fl.r, fl.d * fl.length, fl.s * (out + 0), fl.n * fl.t), "add", f.id);
  }
  return "";
}

// {"type": "knit", "sketches": [ids], "tolerance": mm, "op"}: surfacing Knit: the flat regions of
// the sketches, taken as surface patches, sewn into a closed solid.
std::string knit(Kernel& k, const Feature& f, const Params& p, State& st) {
  const json& ids = need(f.data, "sketches", "knit");
  if (!ids.is_array() || ids.empty()) throw FeatureError("knit needs \"sketches\": the surface patches (sketch regions) to sew");
  std::vector<Shape> patches;
  for (const json& id : ids) {
    const auto it = st.sketches.find(id.is_string() ? id.get<std::string>() : "");
    if (it == st.sketches.end() || !it->second->region) throw FeatureError("knit: " + id.dump() + " is not a sketch with a closed region before the knit");
    patches.push_back(it->second->region);
  }
  const Shape solid = k.knit(k.compound(patches), numOr(f.data, "tolerance", 0.01, p, "knit"));
  return applyOp(k, st, solid, str(f.data, "op", st.body ? "add" : "new"), f.id);
}

// {"type": "trim", "plane": a plane (as a sketch's), "offset", "flip": bool}: surfacing Trim / Cut
// With Surface: everything on the plane normal's side is cut away (the other side with flip).
std::string trim(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.body) throw FeatureError("trim needs a body before it");
  Frame fr = resolvePlane(k, need(f.data, "plane", "trim"), f.data, p, st);
  const Vec3 m = f.data.value("flip", false) ? fr.normal * -1.0 : fr.normal;
  const auto bb = k.bounds(st.body);
  const double big = 4 * std::sqrt(dot(bb[1] - bb[0], bb[1] - bb[0])) + 10;
  const Vec3 c = (bb[0] + bb[1]) * 0.5;
  const Vec3 at = c - m * dot(c - fr.origin, m);  // the body's middle, on the plane
  const Vec3 u = anyPerpendicular(m), v = cross(m, u);
  return applyOp(k, st, block(k, at - u * (big / 2) - v * (big / 2), u * big, v * big, m * big), "cut", f.id);
}

// {"type": "move_body", "rotate": {"axis": [x, y, z], "angle": degrees, "point": [x, y, z]},
//  "translate": [x, y, z]}: SolidWorks Move/Copy Body (the free triad on a single-part model):
//  the body turned about the point, then moved. Faces keep their features.
std::string moveBody(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.body) throw FeatureError("move body needs a body before it");
  if (f.data.contains("rotate") && !f.data["rotate"].is_null()) {
    const json& r = f.data["rotate"];
    if (!r.is_object()) throw FeatureError("move body \"rotate\" must be {\"axis\", \"angle\", \"point\"}");
    const double angle = numOr(r, "angle", 0, p, "move body angle");
    const Vec3 axis = r.contains("axis") ? vec3(r["axis"], p, "move body axis") : Vec3{0, 0, 1};
    const Vec3 at = r.contains("point") ? vec3(r["point"], p, "move body point") : Vec3{0, 0, 0};
    if (dot(axis, axis) < 1e-12) throw FeatureError("move body axis must not be [0, 0, 0]");
    if (angle != 0) st.body = k.rotate(st.body, at, normalized(axis), angle);
  }
  if (f.data.contains("translate")) {
    const Vec3 by = vec3(f.data["translate"], p, "move body translate");
    if (dot(by, by) > 0) st.body = k.translate(st.body, by);
  }
  return "";
}

// {"type": "wrap", "sketch": closed profile on a plane parallel to the axis, "face": a cylinder face,
//  "depth", "kind": "emboss" | "deboss", "method": "unroll" | "project"}. Unroll (default) rolls the
// sketch onto the cylinder (distance across the axis becomes arc length); project shoots it straight
// at the near side. Either way it is raised or sunk depth mm.
std::string wrap(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.body) throw FeatureError("wrap needs a body before it");
  const SketchData& sk = sketchOf(f.data, st, "wrap");
  std::vector<std::string> warnings;
  const std::vector<int> faces = selectFaces(k, st, need(f.data, "face", "wrap"), p, &warnings);
  if (faces.empty()) throw FeatureError("wrap needs a cylinder face");
  const FaceInfo& cyl = k.faces(st.body).at(size_t(faces.front()));
  if (cyl.kind != SurfaceKind::Cylinder) throw FeatureError("the wrap face must be a cylinder");
  const double depth = num(f.data, "depth", p, "wrap");
  if (depth <= 0) throw FeatureError("wrap depth must be > 0");
  const bool emboss = str(f.data, "kind", "emboss") != "deboss";
  const Frame& fr = sk.profile.frame;
  const double al = std::sqrt(dot(cyl.axis, cyl.axis));
  const Vec3 axis = cyl.axis * (1 / al);
  const Vec3 v = fr.origin - cyl.center;
  const Vec3 perp = v - axis * dot(v, axis);
  const double dist = std::sqrt(dot(perp, perp));
  if (dist < 1e-9) throw FeatureError("the wrap sketch plane must be off the cylinder's axis (tangent to it, say)");
  const Vec3 dir = perp * (-1 / dist);  // toward the axis
  if (std::abs(dot(fr.normal, dir)) < 0.99) throw FeatureError("the wrap sketch plane must be parallel to the cylinder's axis");
  const double R = cyl.radius, reach = R + depth + 1;
  if (str(f.data, "method", "unroll") != "project") {
    if (!emboss && depth >= R) throw FeatureError("wrap deboss depth must be less than the radius");
    // Faces a little inside the surface so the tool overlaps the body (no coincident faces).
    const double e = std::min(0.05 * R, 0.5);
    const Shape tool = emboss ? k.wrapOnCylinder(sk.profile, cyl.center, axis, dir * -1.0, R, R - e, R + depth)
                              : k.wrapOnCylinder(sk.profile, cyl.center, axis, dir * -1.0, R, R - depth, R + e);
    const std::string w = applyOp(k, st, tool, emboss ? "add" : "cut", f.id);
    return w.empty() ? selectorWarnings(warnings) : w;
  }
  const Shape start = k.translate(sk.region, dir * (dist - reach));
  const Shape prism = k.prism(start, dir * reach);
  const auto box = k.bounds(st.body);
  const Vec3 span = box[1] - box[0];
  const double L = 2 * std::sqrt(dot(span, span)) + 10;
  auto band = [&](double r) { return k.cylinder(cyl.center - axis * L, axis, r, 2 * L); };
  auto inside = [&](const Shape& a, const Shape& b) {  // a within b: a minus (a minus b)
    const Shape out = k.boolean(a, b, Kernel::Bool::Cut).shape;
    return k.solidCount(out) ? k.boolean(a, out, Kernel::Bool::Cut).shape : a;
  };
  const Shape outer = inside(prism, band(emboss ? R + depth : R));
  const Shape tool = k.boolean(outer, band(emboss ? R : R - depth), Kernel::Bool::Cut).shape;
  const std::string w = applyOp(k, st, tool, emboss ? "add" : "cut", f.id);
  return w.empty() ? selectorWarnings(warnings) : w;
}

// {"type": "draft", "faces": faces to lean, "neutral": the face that keeps its size (its normal is the
//  pull direction), "angle": degrees}
std::string draft(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.body) throw FeatureError("draft needs a body before it");
  std::vector<std::string> warnings;
  std::vector<int> faces = selectFaces(k, st, need(f.data, "faces", "draft"), p, &warnings);
  const std::vector<int> neutral = selectFaces(k, st, need(f.data, "neutral", "draft"), p, &warnings);
  if (neutral.empty()) throw FeatureError("draft needs a neutral face");
  faces.erase(std::remove(faces.begin(), faces.end(), neutral.front()), faces.end());  // picked as both
  if (faces.empty()) throw FeatureError("draft needs faces to draft: pick the side faces");
  const FaceInfo& n = k.faces(st.body).at(size_t(neutral.front()));
  if (n.kind != SurfaceKind::Plane) throw FeatureError("the draft's neutral face must be flat");
  const double angle = num(f.data, "angle", p, "draft");
  if (std::abs(angle) >= 89) throw FeatureError("draft angle must be under 89 degrees");
  OpResult r;
  try {
    // Pull away from the neutral face into the part, so the part tapers; "reverse" flares it.
    const double s = f.data.value("reverse", false) ? 1 : -1;
    r = k.draft(st.body, faces, Vec3{n.normal.x * s, n.normal.y * s, n.normal.z * s}, n.centroid, angle);
  } catch (const KernelError& e) {
    throw FeatureError(std::string("draft failed (") + e.what() + ")", "pick side faces that meet the neutral face, or use a smaller angle");
  }
  requireValid(k, r.shape, "the draft");
  adopt(st, r, f.id);
  return selectorWarnings(warnings);
}

std::string shell(Kernel& k, const Feature& f, const Params& p, State& st) {
  std::vector<std::string> warnings;
  std::vector<int> faces;
  try {
    faces = selectFaces(k, st, need(f.data, "faces", "shell"), p, &warnings);
  } catch (FeatureError& e) {
    if (e.fix.is_object() && e.fix.contains("value")) e.fix["path"] = "faces";
    throw;
  }
  double t = num(f.data, "thickness", p, "shell");
  if (t <= 0) throw FeatureError("shell thickness must be > 0");
  OpResult r;
  try {
    r = k.shell(st.body, faces, t);
  } catch (const KernelError& e) {
    throw FeatureError(std::string("shell thickness=") + fmt(t) + " failed (" + e.what() + ")",
                       "try a thinner wall (it must be thinner than half the narrowest part and smaller than the "
                       "smallest inside fillet), or remove different faces");
  }
  requireValid(k, r.shape, "the shell");
  // OCCT sometimes "succeeds" without hollowing anything (seen with faces that meet tangentially):
  // that is a failure, not a feature that silently does nothing.
  const double before = k.volume(st.body), after = k.volume(r.shape);
  if (std::abs(before - after) <= 1e-6 * std::max(1.0, before)) {
    throw FeatureError("shell thickness=" + fmt(t) + " changed nothing (OpenCascade returned the solid unchanged)",
                       "remove different faces, or model the walls directly (a cut that leaves walls of this thickness)");
  }
  adopt(st, r, f.id);
  return selectorWarnings(warnings);
}

// A part of another .cad.json, by reference: rebuilt from its source each time the source
// changes, read only here. {"type": "import", "file": "display.cad.json", "source_part": "window"}
// "source_rollback": "f3" takes the source as it is after feature f3 (a variant without its
// last details); "mirror": a plane (like a sketch plane) takes its mirror image. Together they
// are SolidWorks' derived mirrored part: the left-hand part stays linked to the right-hand one.
thread_local int referenceDepth=0;
Shape resolveSource(Kernel& k, const Feature& f, const std::string& file, std::vector<FaceLookPtr>& looks) {
  auto& depth=referenceDepth;
  if (depth >= 8) throw FeatureError("referenced models nest too deep (a model that references itself?)");
  Document src;
  try {
    src = loadDocument(file);
  } catch (const ParseError& e) {
    throw FeatureError(std::string("the referenced model cannot be read: ") + e.what(), "check the path and fix it at its source");
  }
  if (f.data.contains("source_rollback")) {
    const std::string until = str(f.data, "source_rollback", "");
    bool found = false;
    std::string ids;
    for (const auto& sf : src.features) {
      found = found || sf.id == until;
      ids += (ids.empty() ? "" : ", ") + sf.id;
    }
    if (!found) throw FeatureError("the referenced model has no feature \"" + until + "\" for \"source_rollback\"", "use one of " + ids);
    src.rollback = until;
  }
  ++depth;
  RebuildResult r;
  try {
    Engine engine(k);
    r = engine.rebuild(src);
  } catch (...) {
    --depth;
    throw;
  }
  --depth;
  for (const auto& fs : r.features)
    if (fs.status == "error")
      throw FeatureError("the referenced model has an error in " + fs.id + ": " + fs.message, "fix it at its source, " + file);
  const std::string want = str(f.data, "source_part", "");
  Shape s;
  if (src.parts.empty()) {
    if (!want.empty()) throw FeatureError("the referenced model has no parts; leave out \"source_part\"");
    s = r.body;
    looks = r.faceLook;
  } else {
    std::string names;
    for (const auto& pr : r.parts) {
      names += (names.empty() ? "" : ", ") + pr.id;
      if (pr.id != want) continue;
      s = pr.body;
      looks.assign(r.faceLook.begin() + pr.faceStart, r.faceLook.begin() + pr.faceStart + pr.faceCount);
    }
    if (want.empty()) throw FeatureError("the referenced model is an assembly: say which part with \"source_part\" (one of " + names + ")");
    if (!s) throw FeatureError("the referenced model has no part \"" + want + "\" with a solid (its parts: " + names + ")");
  }
  if (!s) throw FeatureError("the referenced model has no solid");
  return s;
}

std::string importModel(Kernel& k, const Feature& f, const Params& p, State& st, const std::string& file) {
  Shape s;
  std::vector<FaceLookPtr> looks;
  if (referenceDepth) s=resolveSource(k,f,file,looks);
  else {
    // Each worker reads its own shape. Never share mutable topology caches
    // across workers or hold nested locks while resolving subassemblies.
    const auto key=referenceKey(f);
    static std::mutex locks[64];
    std::lock_guard<std::mutex> lock(locks[std::hash<std::string>{}(key)%64]);
    s=readReferenceCache(k,key,looks);
    if(!s) {
      looks.clear();
      s=resolveSource(k,f,file,looks);
      if(key==referenceKey(f)) writeReferenceCache(k,key,s,looks);
    }
  }
  if (f.data.contains("mirror")) {
    const json& spec = f.data["mirror"];
    if (spec.is_object() && spec.contains("face")) throw FeatureError("an import mirrors across a plane, not a face", "give \"mirror\" as \"XY\" or {origin, normal}");
    const Frame fr = resolvePlane(k, spec, json::object(), p, st);
    s = k.mirror(s, fr.origin, fr.normal);
  }
  if (f.data.contains("at")) s = k.translate(s, vec3(f.data["at"], p, "import \"at\""));
  return applyOp(k, st, s, str(f.data, "op", st.body ? "add" : "new"), f.id, looks);
}

// A solid from a STEP file: the start of a design made elsewhere, edited further here.
std::string importStep(Kernel& k, const Feature& f, const Params& p, State& st) {
  std::string file = str(f.data, "file", "");
  if (file.empty()) throw FeatureError("import needs \"file\" (a .step / .stp path, or a .cad.json to reference)");
  if (file.size() > 9 && file.compare(file.size() - 9, 9, ".cad.json") == 0) return importModel(k, f, p, st, file);
  std::string ext = file.size() > 4 ? file.substr(file.find_last_of('.') + 1) : "";
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  if (ext != "step" && ext != "stp") {
    throw FeatureError("import reads STEP files (.step / .stp), not ." + ext,
                       "meshes (STL, OBJ) can be marked up but not edited: add them as a reference mesh");
  }
  Shape s;
  std::vector<FaceLookPtr> looks;  // colors and component names (kept when the import starts the body)
  try {
    s = k.readStep(file, &looks);
  } catch (const KernelError& e) {
    throw FeatureError(e.what(), "check that the file exists and is a valid STEP file");
  }
  if (f.data.contains("at")) s = k.translate(s, vec3(f.data["at"], p, "import \"at\""));
  if (k.solidCount(s) == 0) throw FeatureError("the STEP file has no solids (only surfaces or wires)");
  const std::string op = str(f.data, "op", st.body ? "add" : "new");
  std::string warning = applyOp(k, st, s, op, f.id, looks);
  // An imported assembly (a KiCad board, a bought part) is many bodies by nature: saying so on
  // every import is noise, so only an import joined onto an existing body keeps the warning.
  if (op == "new" || (op == "add" && warning.rfind("this makes ", 0) == 0)) warning.clear();
  return warning;
}

std::string hole(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (!st.body) throw FeatureError("there is no body to drill into yet");
  Frame fr = resolvePlane(k, need(f.data, "plane", "hole"), f.data, p, st);
  double d;
  if (f.data.contains("d")) d = num(f.data, "d", p, "hole");
  else if (f.data.contains("size")) d = holeDiameter(str(f.data, "size", ""), str(f.data, "kind", "clearance"));
  else throw FeatureError("hole needs \"size\" (e.g. \"M3\") or \"d\"");
  if (d <= 0) throw FeatureError("hole diameter must be > 0");
  bool through = f.data.value("through", false) || f.data.value("through_all", false);
  double depth = through ? throughLength(k, st, nullptr) : num(f.data, "depth", p, "hole");
  if (depth <= 0) throw FeatureError("hole depth must be > 0");
  const json& pts = need(f.data, "points", "hole");
  if (!pts.is_array() || pts.empty()) throw FeatureError("hole \"points\" must be a non-empty array of [x, y]");
  // Counterbore (Hole Wizard): a wider, shallow bore at the top of each hole.
  const bool cbore = f.data.contains("cbore_d");
  double cboreD = 0, cboreDepth = 0;
  if (cbore) {
    cboreD = num(f.data, "cbore_d", p, "hole");
    cboreDepth = num(f.data, "cbore_depth", p, "hole");
    if (cboreD <= d) throw FeatureError("the counterbore must be wider than the hole", "use cbore_d > " + fmt(d));
    if (cboreDepth <= 0 || cboreDepth >= depth) throw FeatureError("the counterbore depth must be > 0 and less than the hole depth");
  }
  st.drillFrame = fr;
  std::vector<Shape> drills;
  for (const auto& pt : pts) {
    Vec3 base = fr.toWorld(vec2(pt, p, "hole point"));
    drills.push_back(k.cylinder(base, fr.normal * -1, d / 2, depth));  // into the material
    if (cbore) drills.push_back(k.cylinder(base, fr.normal * -1, cboreD / 2, cboreDepth));
  }
  return applyOp(k, st, k.compound(drills), "cut", f.id);
}

// ---- patterns and mirror -----------------------------------------------------------
// They repeat the solids earlier features added or cut (extrude, revolve, hole, import,
// or another pattern / mirror), moved / rotated / mirrored, with the same op.

// "x", "-y", "+z" or [dx, dy, dz] or {"edge": selector} (a straight edge's direction).
Vec3 direction(Kernel& k, const json& v, const Params& p, const State& st, const std::string& what) {
  if (v.is_string()) {
    std::string s = v.get<std::string>();
    double sign = 1;
    if (!s.empty() && (s[0] == '+' || s[0] == '-')) {
      sign = s[0] == '-' ? -1 : 1;
      s = s.substr(1);
    }
    if (s == "x") return {sign, 0, 0};
    if (s == "y") return {0, sign, 0};
    if (s == "z") return {0, 0, sign};
    auto ref = st.axes.find(s);
    if (ref != st.axes.end()) return ref->second.dir * sign;
  } else if (v.is_array()) {
    Vec3 d = vec3(v, p, what);
    if (dot(d, d) < 1e-12) throw FeatureError(what + " must not be [0, 0, 0]");
    return normalized(d);
  } else if (v.is_object() && v.contains("edge")) {
    if (!st.body) throw FeatureError(what + ": there is no body to pick an edge from yet");
    std::vector<int> picked = selectEdges(k, st, v["edge"], p);
    if (picked.empty()) throw FeatureError(what + ": the edge selector matched no edges", "test it with cad_select (kind: edges)");
    const EdgeInfo& e = k.edges(st.body)[picked[0]];
    if (e.kind != CurveKind::Line) throw FeatureError(what + ": the selected edge is not straight", "add \"type\": \"line\" to the selector");
    return normalized(e.dir);
  }
  throw FeatureError(what + " must be \"x\", \"-y\", ..., [dx, dy, dz] or {\"edge\": selector} (got " + v.dump() + ")");
}

struct Axis {
  Vec3 point, dir;
};

// "x" / "y" / "z" (through the origin), {"point": [x, y, z], "dir": ...},
// {"edge": selector} (a circle edge's axis, or a straight edge) or {"face": selector} (a cylinder's axis).
Axis axisOf(Kernel& k, const json& v, const Params& p, const State& st) {
  if (v.is_string() && st.axes.count(v.get<std::string>())) {
    const State::RefAxis& a = st.axes.at(v.get<std::string>());
    return {a.point, a.dir};
  }
  if (v.is_string()) return {{0, 0, 0}, direction(k, v, p, st, "axis")};
  if (v.is_object() && v.contains("dir")) {
    Vec3 pt = v.contains("point") ? vec3(v["point"], p, "axis point") : Vec3{};
    return {pt, direction(k, v["dir"], p, st, "axis dir")};
  }
  if (v.is_object() && (v.contains("edge") || v.contains("face"))) {
    if (!st.body) throw FeatureError("axis: there is no body to pick from yet");
    if (v.contains("edge")) {
      std::vector<int> picked = selectEdges(k, st, v["edge"], p);
      if (picked.empty()) throw FeatureError("the axis edge selector matched no edges", "test it with cad_select (kind: edges)");
      const EdgeInfo& e = k.edges(st.body)[picked[0]];
      if (e.kind == CurveKind::Circle) return {e.center, normalized(e.dir)};
      if (e.kind == CurveKind::Line) return {e.mid, normalized(e.dir)};
      throw FeatureError("the axis edge must be a circle or a straight line");
    }
    std::vector<int> picked = selectFaces(k, st, v["face"], p);
    if (picked.empty()) throw FeatureError("the axis face selector matched no faces", "test it with cad_select (kind: faces)");
    const FaceInfo& fc = k.faces(st.body)[picked[0]];
    if (fc.kind != SurfaceKind::Cylinder && fc.kind != SurfaceKind::Cone) {
      throw FeatureError("the axis face must be a cylinder or cone", "add \"type\": \"cylinder\" to the selector");
    }
    return {fc.center, normalized(fc.axis)};
  }
  throw FeatureError("\"axis\" must be \"x\", \"y\", \"z\", {\"point\": [x, y, z], \"dir\": \"z\"}, {\"edge\": selector} or {\"face\": selector} (got " +
                     v.dump() + ")");
}

// The features a pattern or mirror repeats: "features": ["id", ...] (or one id), or
// "faces": selector (the features that made those faces).
std::vector<std::string> sources(Kernel& k, const Feature& f, const Params& p, const State& st, const std::string& noun) {
  std::vector<std::string> ids;
  if (f.data.contains("features")) {
    const json& v = f.data["features"];
    if (v.is_string()) ids.push_back(v.get<std::string>());
    else if (v.is_array())
      for (const auto& e : v) {
        if (!e.is_string()) throw FeatureError(noun + " \"features\" must be a list of feature ids");
        ids.push_back(e.get<std::string>());
      }
    else throw FeatureError(noun + " \"features\" must be a list of feature ids");
  } else if (f.data.contains("faces")) {
    if (!st.body) throw FeatureError("there is no body to pick faces from yet");
    for (int i : selectFaces(k, st, f.data["faces"], p)) {
      const std::string& o = st.faceOwner[i];
      if (std::find(ids.begin(), ids.end(), o) == ids.end()) ids.push_back(o);
    }
    if (ids.empty()) throw FeatureError(noun + ": the faces selector matched no faces", "test it with cad_select (kind: faces)");
  } else {
    throw FeatureError(noun + " needs \"features\": [ids of the features to repeat] (or \"faces\": selector)");
  }
  if (ids.empty()) throw FeatureError(noun + " \"features\" is empty");
  std::string usable;
  for (const auto& [id, tools] : st.tools) usable += (usable.empty() ? "" : ", ") + id;
  for (const auto& id : ids) {
    if (st.tools.count(id)) continue;
    if (st.sketches.count(id)) {
      throw FeatureError(noun + " repeats solids, and \"" + id + "\" is a sketch", "repeat the extrude or revolve that uses the sketch");
    }
    if (id == f.id) throw FeatureError(noun + " cannot repeat itself");
    throw FeatureError(noun + ": \"" + id + "\" does not add or cut a solid before this feature (fillets, chamfers and shells cannot be repeated)",
                       usable.empty() ? "add an extrude, revolve or hole first"
                                      : "repeat one of: " + usable + "; to round the copies, add a fillet after the " + noun +
                                            " with {\"feature\": \"" + f.id + "\"} in its edge selector");
  }
  return ids;
}

// Adds / cuts every copy (one boolean per op), and records all instances (originals
// included) as this feature's tools, so a mirror of a pattern repeats the whole set.
std::string applyCopies(Kernel& k, State& st, const std::vector<std::string>& ids, const std::string& self,
                        const std::vector<std::function<Shape(const Shape&)>>& moves) {
  std::vector<Shape> adds, cuts;
  std::vector<State::Tool> all;
  for (const auto& id : ids)
    for (const State::Tool& t : st.tools.at(id)) {
      all.push_back(t);
      for (const auto& mv : moves) {
        Shape s = mv(t.shape);
        (t.op == "cut" ? cuts : adds).push_back(s);
        all.push_back({s, t.op});
      }
    }
  std::string warning;
  if (!adds.empty()) warning = applyOp(k, st, k.compound(adds), "add", self);
  if (!cuts.empty()) {
    std::string w = applyOp(k, st, k.compound(cuts), "cut", self);
    if (warning.empty()) warning = w;
  }
  st.tools[self] = all;
  return warning;
}

int countOf(const json& data, const std::string& key, const Params& p, const std::string& noun) {
  double c = num(data, key, p, noun);
  if (c < 2 || std::fabs(c - std::round(c)) > 1e-9) {
    throw FeatureError(noun + " " + key + " must be a whole number >= 2 (it counts the original too; got " + fmt(c) + ")");
  }
  if (c > 500) throw FeatureError(noun + " " + key + " is " + fmt(c) + "; at most 500 copies", "use fewer copies");
  return int(std::round(c));
}

// {"type": "linear_pattern", "features": ["h1"], "direction": "x", "count": 4, "spacing": 10,
//  "direction2": "y", "count2": 3, "spacing2": 8}   ("extent" instead of "spacing": first to last)
std::string linearPattern(Kernel& k, const Feature& f, const Params& p, State& st) {
  const std::string noun = "linear_pattern";
  std::vector<std::string> ids = sources(k, f, p, st, noun);
  struct Dir {
    Vec3 step;
    int count;
  };
  std::vector<Dir> dirs;
  for (std::string sfx : {"", "2"}) {
    if (!sfx.empty() && !f.data.contains("direction2")) break;
    Vec3 d = direction(k, need(f.data, "direction" + sfx, noun), p, st, noun + " direction" + sfx);
    int count = countOf(f.data, "count" + sfx, p, noun);
    double spacing;
    if (f.data.contains("spacing" + sfx)) spacing = num(f.data, "spacing" + sfx, p, noun);
    else if (f.data.contains("extent" + sfx)) spacing = num(f.data, "extent" + sfx, p, noun) / (count - 1);
    else throw FeatureError(noun + " needs \"spacing" + sfx + "\" (between neighbours) or \"extent" + sfx + "\" (first to last), in mm");
    if (std::fabs(spacing) < 1e-6) throw FeatureError(noun + " spacing" + sfx + " must not be 0");
    dirs.push_back({d * spacing, count});
  }
  std::vector<std::function<Shape(const Shape&)>> moves;
  int c2 = dirs.size() > 1 ? dirs[1].count : 1;
  for (int i = 0; i < dirs[0].count; ++i)
    for (int j = 0; j < c2; ++j) {
      if (i == 0 && j == 0) continue;
      Vec3 by = dirs[0].step * i + (dirs.size() > 1 ? dirs[1].step * j : Vec3{});
      moves.push_back([&k, by](const Shape& s) { return k.translate(s, by); });
    }
  return applyCopies(k, st, ids, f.id, moves);
}

// {"type": "circular_pattern", "features": ["boss"], "axis": "z", "count": 6, "angle": 360}
// angle = total sweep; 360 spreads the copies evenly around, less puts the last one at "angle".
std::string circularPattern(Kernel& k, const Feature& f, const Params& p, State& st) {
  const std::string noun = "circular_pattern";
  std::vector<std::string> ids = sources(k, f, p, st, noun);
  Axis ax = axisOf(k, need(f.data, "axis", noun), p, st);
  int count = countOf(f.data, "count", p, noun);
  double angle = numOr(f.data, "angle", 360, p, noun);
  if (angle == 0 || std::fabs(angle) > 360) throw FeatureError(noun + " angle must be between 0 and 360 degrees (got " + fmt(angle) + ")");
  double step = std::fabs(std::fabs(angle) - 360) < 1e-9 ? angle / count : angle / (count - 1);
  std::vector<std::function<Shape(const Shape&)>> moves;
  for (int i = 1; i < count; ++i) {
    double a = step * i;
    moves.push_back([&k, ax, a](const Shape& s) { return k.rotate(s, ax.point, ax.dir, a); });
  }
  return applyCopies(k, st, ids, f.id, moves);
}

// {"type": "mirror", "features": ["boss"], "plane": "YZ"}  (keeps the originals)
// plane: "XY" / "XZ" / "YZ" (through the origin), {"face": selector} (a flat face),
// {"origin": [x, y, z], "normal": [nx, ny, nz]}; "offset" moves it along its normal.
Vec3 rotated(Vec3 v, Vec3 axis, double angle) {
  const Vec3 a = normalized(axis);
  return v * std::cos(angle) + cross(a, v) * std::sin(angle) + a * (dot(a, v) * (1 - std::cos(angle)));
}

// Reference plane (SolidWorks: Reference Geometry > Plane):
//   {"type": "plane", "plane": "XY" | "Plane1" | {"face": selector} | {origin, normal}, "offset": 5}
//   {"type": "plane", "plane": "XY", "axis": "x", "angle": 30}   turned about an axis (default: its x direction)
//   {"type": "plane", "points": [[x, y, z], [x, y, z], [x, y, z]]}   through three points
std::string refPlane(Kernel& k, const Feature& f, const Params& p, State& st) {
  Frame fr;
  if (f.data.contains("points")) {
    const json& pts = f.data["points"];
    if (!pts.is_array() || pts.size() != 3) throw FeatureError("plane \"points\" needs three points");
    const Vec3 a = vec3(pts[0], p, "plane point"), b = vec3(pts[1], p, "plane point"), c = vec3(pts[2], p, "plane point");
    const Vec3 n = cross(b - a, c - a);
    if (dot(n, n) < 1e-12) throw FeatureError("the three plane points are in a line");
    fr = makeFrame(a, n, b - a);
    fr.origin = fr.origin + fr.normal * numOr(f.data, "offset", 0, p, "plane");
  } else if (f.data.contains("midplane")) {
    // Mid Plane (SolidWorks): halfway between two parallel flat faces.
    const json& two = f.data["midplane"];
    if (!two.is_array() || two.size() != 2) throw FeatureError("\"midplane\" needs two face selectors");
    if (!st.body) throw FeatureError("a mid plane needs a body with the two faces");
    std::vector<std::string> warnings;
    const auto fa = selectFaces(k, st, two[0], p, &warnings), fb = selectFaces(k, st, two[1], p, &warnings);
    if (fa.empty() || fb.empty()) throw FeatureError("mid plane: a face selector matched nothing");
    const FaceInfo& a = k.faces(st.body).at(size_t(fa.front()));
    const FaceInfo& b = k.faces(st.body).at(size_t(fb.front()));
    if (a.kind != SurfaceKind::Plane || b.kind != SurfaceKind::Plane || std::abs(dot(a.normal, b.normal)) < 0.999)
      throw FeatureError("a mid plane needs two parallel flat faces");
    const double gap = dot(b.centroid - a.centroid, a.normal);
    const Vec3 x = std::abs(a.normal.z) < 0.9 ? normalized(cross(Vec3{0, 0, 1}, a.normal)) : Vec3{1, 0, 0};
    fr = makeFrame(a.centroid + a.normal * (gap / 2), a.normal, x);
  } else if (f.data.contains("normal_to")) {
    // Normal to Curve (SolidWorks): through the middle of an edge, square to it.
    if (!st.body) throw FeatureError("a plane normal to an edge needs a body");
    std::vector<std::string> warnings;
    const auto es = selectEdges(k, st, f.data["normal_to"], p, &warnings);
    if (es.empty()) throw FeatureError("normal_to: the edge selector matched nothing");
    const EdgeInfo& e = k.edges(st.body).at(size_t(es.front()));
    Vec3 t;
    if (e.kind == CurveKind::Line) t = e.dir;
    else if (e.kind == CurveKind::Circle) t = cross(e.dir, e.mid - e.center);
    else throw FeatureError("normal_to works on straight or round edges");
    if (dot(t, t) < 1e-12) throw FeatureError("normal_to: the edge has no direction");
    t = normalized(t);
    const Vec3 x = std::abs(t.z) < 0.9 ? normalized(cross(Vec3{0, 0, 1}, t)) : Vec3{1, 0, 0};
    fr = makeFrame(e.mid, t, x);
  } else {
    fr = resolvePlane(k, need(f.data, "plane", "plane"), f.data, p, st);
    if (f.data.contains("angle")) {
      const double angle = num(f.data, "angle", p, "plane") * M_PI / 180;
      const Axis ax = f.data.contains("axis") ? axisOf(k, f.data["axis"], p, st) : Axis{fr.origin, fr.xdir};
      fr = makeFrame(ax.point + rotated(fr.origin - ax.point, ax.dir, angle), rotated(fr.normal, ax.dir, angle),
                     rotated(fr.xdir, ax.dir, angle));
    }
  }
  st.planes[f.id] = fr;
  return "";
}

// Coordinate system: {"type": "coordinate_system", "origin": [x, y, z], "x": [..], "z": [..]}. Its
// planes are "<id>" (XY), "<id>/xz", "<id>/yz"; its axes "<id>/x", "<id>/y", "<id>/z".
std::string coordinateSystem(Kernel& k, const Feature& f, const Params& p, State& st) {
  (void)k;
  const Vec3 o = f.data.contains("origin") ? vec3(f.data["origin"], p, "origin") : Vec3{0, 0, 0};
  Vec3 x = f.data.contains("x") ? vec3(f.data["x"], p, "x") : Vec3{1, 0, 0};
  Vec3 z = f.data.contains("z") ? vec3(f.data["z"], p, "z") : Vec3{0, 0, 1};
  if (dot(x, x) < 1e-12 || dot(z, z) < 1e-12) throw FeatureError("coordinate system x and z must not be zero");
  z = normalized(z);
  x = x - z * dot(x, z);
  if (dot(x, x) < 1e-12) throw FeatureError("coordinate system x and z must not be parallel");
  x = normalized(x);
  const Vec3 y = cross(z, x);
  st.planes[f.id] = makeFrame(o, z, x);
  st.planes[f.id + "/xz"] = makeFrame(o, y * -1, x);
  st.planes[f.id + "/yz"] = makeFrame(o, x, y);
  st.axes[f.id + "/x"] = {o, x};
  st.axes[f.id + "/y"] = {o, y};
  st.axes[f.id + "/z"] = {o, z};
  return "";
}

// Reference point: {"type": "point", "at": [x, y, z]} or {"type": "point", "edge": selector}
// (the edge's middle) or {"face": selector} (the face's center). Use it as an extrude's "vertex".
std::string refPoint(Kernel& k, const Feature& f, const Params& p, State& st) {
  Vec3 at;
  std::vector<std::string> warnings;
  if (f.data.contains("at")) at = vec3(f.data["at"], p, "point");
  else if (f.data.contains("edge") || f.data.contains("face")) {
    if (!st.body) throw FeatureError("a point on an edge or face needs a body");
    if (f.data.contains("edge")) {
      const auto es = selectEdges(k, st, f.data["edge"], p, &warnings);
      if (es.empty()) throw FeatureError("point: the edge selector matched nothing");
      at = k.edges(st.body).at(size_t(es.front())).mid;
    } else {
      const auto fs = selectFaces(k, st, f.data["face"], p, &warnings);
      if (fs.empty()) throw FeatureError("point: the face selector matched nothing");
      at = k.faces(st.body).at(size_t(fs.front())).centroid;
    }
  } else throw FeatureError("a point needs \"at\", \"edge\" or \"face\"");
  st.axes[f.id] = {at, {0, 0, 0}};  // a point: an axis with no direction
  return selectorWarnings(warnings);
}

// Reference axis: {"type": "axis", "axis": "z" | {"point", "dir"} | {"edge": selector} | {"face": selector}}
// (a straight edge, or a cylinder's or circle's axis), or {"type": "axis", "points": [[..], [..]]}.
std::string refAxis(Kernel& k, const Feature& f, const Params& p, State& st) {
  State::RefAxis out;
  if (f.data.contains("points")) {
    const json& pts = f.data["points"];
    if (!pts.is_array() || pts.size() != 2) throw FeatureError("axis \"points\" needs two points");
    out.point = vec3(pts[0], p, "axis point");
    const Vec3 d = vec3(pts[1], p, "axis point") - out.point;
    if (dot(d, d) < 1e-12) throw FeatureError("the two axis points are the same");
    out.dir = normalized(d);
  } else {
    const Axis a = axisOf(k, need(f.data, "axis", "axis"), p, st);
    out = {a.point, a.dir};
  }
  st.axes[f.id] = out;
  return "";
}

std::string mirror(Kernel& k, const Feature& f, const Params& p, State& st) {
  const std::string noun = "mirror";
  std::vector<std::string> ids = sources(k, f, p, st, noun);
  const json& spec = need(f.data, "plane", noun);
  Vec3 point, n;
  if (spec.is_object() && spec.contains("face")) {
    if (!st.body) throw FeatureError("there is no body to pick a mirror face from yet");
    std::vector<int> picked = selectFaces(k, st, spec["face"], p);
    if (picked.size() != 1) {
      throw FeatureError("the mirror plane's face selector matched " + std::to_string(picked.size()) + " faces; it must match exactly one",
                         "add \"at\" or \"normal\" to the selector to narrow it down");
    }
    const FaceInfo& fc = k.faces(st.body)[picked[0]];
    if (fc.kind != SurfaceKind::Plane) throw FeatureError("the mirror face is not flat", "pick a planar face");
    point = fc.centroid;
    n = fc.normal;
    point = point + n * numOr(f.data, "offset", 0, p, noun) + n * numOr(spec, "offset", 0, p, noun);
  } else {
    Frame fr = resolvePlane(k, spec, f.data, p, st);
    point = fr.origin;
    n = fr.normal;
  }
  std::vector<std::function<Shape(const Shape&)>> moves = {[&k, point, n](const Shape& s) { return k.mirror(s, point, n); }};
  return applyCopies(k, st, ids, f.id, moves);
}

}  // namespace

double evalValue(const json& v, const Params& params, const std::string& what) {
  if (v.is_number()) return v.get<double>();
  if (v.is_string()) {
    try {
      return evalExpr(v.get<std::string>(), [&](const std::string& n) {
        auto it = params.find(n);
        if (it == params.end()) throw ExprError("unknown parameter \"" + n + "\"");
        return it->second;
      });
    } catch (const ExprError& e) {
      throw FeatureError(what + ": " + e.what());
    }
  }
  throw FeatureError(what + " must be a number or an expression string (got " + v.dump() + ")");
}

double holeDiameter(const std::string& size, const std::string& kind) {
  struct Row { const char* size; double clearance, tap; };
  // ISO 273 normal clearance; tap drills for ISO coarse threads.
  static const Row rows[] = {{"M2", 2.4, 1.6},  {"M2.5", 2.9, 2.05}, {"M3", 3.4, 2.5},  {"M4", 4.5, 3.3},
                             {"M5", 5.5, 4.2},  {"M6", 6.6, 5.0},    {"M8", 9.0, 6.8},  {"M10", 11.0, 8.5},
                             {"M12", 13.5, 10.2}};
  if (kind != "clearance" && kind != "tap") {
    throw FeatureError("hole \"kind\" must be \"clearance\" or \"tap\" (got \"" + kind + "\")");
  }
  std::string list;
  for (const Row& r : rows) {
    if (size == r.size) return kind == "tap" ? r.tap : r.clearance;
    list += (list.empty() ? "" : ", ") + std::string(r.size);
  }
  throw FeatureError("unknown hole size \"" + size + "\"", "use one of " + list + ", or give \"d\" in mm");
}

std::string runFeature(Kernel& k, const Feature& f, const Params& p, State& st) {
  if (f.type == "sketch") return sketch(k, f, p, st);
  if (f.type == "extrude") return extrude(k, f, p, st);
  if (f.type == "revolve") return revolve(k, f, p, st);
  if (f.type == "sweep") return sweep(k, f, p, st);
  if (f.type == "sketch3d") return sketch3d(k, f, p, st);
  if (f.type == "thicken") return thicken(k, f, p, st);
  if (f.type == "cavity") return cavity(k, f, p, st);
  if (f.type == "base_flange") return baseFlange(k, f, p, st);
  if (f.type == "edge_flange") return edgeFlange(k, f, p, st);
  if (f.type == "structural_member") return structuralMember(k, f, p, st);
  if (f.type == "draft") return draft(k, f, p, st);
  if (f.type == "rib") return rib(k, f, p, st);
  if (f.type == "coordinate_system") return coordinateSystem(k, f, p, st);
  if (f.type == "point") return refPoint(k, f, p, st);
  if (f.type == "wrap") return wrap(k, f, p, st);
  if (f.type == "flat_pattern") return flatPattern(k, f, p, st);
  if (f.type == "knit") return knit(k, f, p, st);
  if (f.type == "trim") return trim(k, f, p, st);
  if (f.type == "move_body") return moveBody(k, f, p, st);
  if (f.type == "loft") return loft(k, f, p, st);
  if (f.type == "fillet") {
    if (!st.body) throw FeatureError("there is no body to fillet yet");
    if (f.data.contains("full_round")) return fullRound(k, f, p, st);
    return filletOrChamfer(k, f, p, st, true);
  }
  if (f.type == "chamfer") {
    if (!st.body) throw FeatureError("there is no body to chamfer yet");
    return filletOrChamfer(k, f, p, st, false);
  }
  if (f.type == "shell") return shell(k, f, p, st);
  if (f.type == "hole") return hole(k, f, p, st);
  if (f.type == "import") return importStep(k, f, p, st);
  if (f.type == "linear_pattern") return linearPattern(k, f, p, st);
  if (f.type == "circular_pattern") return circularPattern(k, f, p, st);
  if (f.type == "mirror") return mirror(k, f, p, st);
  if (f.type == "plane") return refPlane(k, f, p, st);
  if (f.type == "axis") return refAxis(k, f, p, st);
  throw FeatureError("unknown feature type \"" + f.type + "\"");
}

}  // namespace cad
