#include "features.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>

#include "expr.h"
#include "selectors.h"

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
    if (s == "XY" || s == "top") f = makeFrame({0, 0, 0}, {0, 0, 1}, {1, 0, 0});
    else if (s == "XZ" || s == "front") f = makeFrame({0, 0, 0}, {0, -1, 0}, {1, 0, 0});
    else if (s == "YZ" || s == "right") f = makeFrame({0, 0, 0}, {1, 0, 0}, {0, 1, 0});
    else throw FeatureError("unknown plane \"" + s + "\"", "use XY/top, XZ/front, YZ/right, {\"face\": selector} or {origin, normal, xdir}");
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

Loop polygon(const json& e, const Params& p, const std::string& where) {
  const json& pts = need(e, "points", where);
  if (!pts.is_array() || pts.size() < 3) throw FeatureError(where + ": \"points\" needs at least 3 points");
  LoopBuilder b(vec2(pts[0], p, where + " point"));
  for (size_t i = 1; i < pts.size(); ++i) b.line(vec2(pts[i], p, where + " point"));
  b.line(vec2(pts[0], p, where + " point"));
  return b.close(where);
}

// {"type": "path", "start": [x, y], "segments": [{"line": [x, y]}, {"arc": {"through": [x, y], "to": [x, y]}}]}
Loop path(const json& e, const Params& p, const std::string& where) {
  LoopBuilder b(vec2(need(e, "start", where), p, where + " start"));
  const json& segs = need(e, "segments", where);
  if (!segs.is_array() || segs.empty()) throw FeatureError(where + ": \"segments\" must be a non-empty array");
  for (size_t i = 0; i < segs.size(); ++i) {
    const json& s = segs[i];
    std::string w = where + " segment " + std::to_string(i + 1);
    if (s.contains("line")) {
      b.line(vec2(s["line"], p, w));
    } else if (s.contains("arc")) {
      const json& a = s["arc"];
      b.arc(vec2(need(a, "through", w), p, w + " through"), vec2(need(a, "to", w), p, w + " to"));
    } else {
      throw FeatureError(w + " must be {\"line\": [x, y]} or {\"arc\": {\"through\": [x, y], \"to\": [x, y]}}");
    }
  }
  return b.close(where);
}

// ---- body operations ---------------------------------------------------------------

void requireValid(Kernel& k, const Shape& s, const std::string& what) {
  if (!k.isValid(s)) throw FeatureError(what + " produced an invalid solid");
}

void adopt(State& st, const OpResult& r, const std::string& id) {
  std::vector<std::string> owner(r.faceSource.size());
  for (size_t i = 0; i < r.faceSource.size(); ++i) {
    int src = r.faceSource[i];
    owner[i] = (src >= 0 && size_t(src) < st.faceOwner.size()) ? st.faceOwner[src] : id;
  }
  st.body = r.shape;
  st.faceOwner = std::move(owner);
}

// Joins (add/new) or subtracts (cut) a tool solid. Returns a warning.
std::string applyOp(Kernel& k, State& st, const Shape& tool, const std::string& op, const std::string& id) {
  if (op == "new" || (op == "add" && !st.body)) {
    if (st.body) {
      throw FeatureError("the model already has a body", "use \"op\": \"add\" to join it, or \"cut\" to remove material");
    }
    requireValid(k, tool, "this feature");
    st.body = tool;
    st.faceOwner.assign(k.faces(tool).size(), id);
    int n = k.solidCount(tool);
    return n > 1 ? "this makes " + std::to_string(n) + " separate bodies" : "";
  }
  if (op == "add") {
    int before = k.solidCount(st.body);
    OpResult r = k.boolean(st.body, tool, Kernel::Bool::Fuse);
    requireValid(k, r.shape, "the add");
    adopt(st, r, id);
    int after = k.solidCount(st.body);
    return after > before ? "the added material does not touch the body, so it is a separate body" : "";
  }
  if (op == "cut") {
    if (!st.body) throw FeatureError("there is nothing to cut yet", "use \"op\": \"new\" for the first solid");
    double before = k.volume(st.body);
    OpResult r = k.boolean(st.body, tool, Kernel::Bool::Cut);
    if (k.solidCount(r.shape) == 0) throw FeatureError("the cut removes the whole body");
    requireValid(k, r.shape, "the cut");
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
  return *it->second;
}

// Tries `attempt(value)`; on failure, bisects for the largest value that works.
template <class Fn>
OpResult withBisect(Kernel& k, double value, const char* noun, const char* letter, size_t count, Fn&& attempt) {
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
  double lo = 0, hi = value;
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
  const json& ents = need(f.data, "entities", "sketch");
  if (!ents.is_array() || ents.empty()) throw FeatureError("sketch \"entities\" must be a non-empty array");
  for (size_t i = 0; i < ents.size(); ++i) {
    const json& e = ents[i];
    std::string type = str(e, "type", "");
    std::string where = "entity " + std::to_string(i + 1) + " (" + type + ")";
    if (type == "rectangle") sk->profile.loops.push_back(rectangle(e, p, where));
    else if (type == "circle") sk->profile.loops.push_back(circle(e, p, where));
    else if (type == "polygon") sk->profile.loops.push_back(polygon(e, p, where));
    else if (type == "path") sk->profile.loops.push_back(path(e, p, where));
    else throw FeatureError("entity " + std::to_string(i + 1) + " has unknown type \"" + type + "\"",
                            "use rectangle, circle, polygon or path");
  }
  sk->region = k.region(sk->profile);
  st.sketches[f.id] = sk;
  return "";
}

std::string extrude(Kernel& k, const Feature& f, const Params& p, State& st) {
  const SketchData& sk = sketchOf(f.data, st, "extrude");
  std::string op = str(f.data, "op", st.body ? "add" : "new");
  bool through = f.data.value("through_all", false);
  std::string dir = str(f.data, "direction", op == "cut" ? (through ? "both" : "reverse") : "normal");
  double depth = through ? throughLength(k, st, sk.region) : num(f.data, "depth", p, "extrude");
  if (depth <= 0) throw FeatureError("extrude depth must be > 0 (got " + fmt(depth) + ")");
  Vec3 n = sk.profile.frame.normal;
  Shape tool;
  if (dir == "normal") tool = k.prism(sk.region, n * depth);
  else if (dir == "reverse") tool = k.prism(sk.region, n * -depth);
  else if (dir == "both") {
    double total = through ? 2 * depth : depth;  // "both" with a depth is symmetric (mid-plane)
    tool = k.prism(k.translate(sk.region, n * (-total / 2)), n * total);
  } else {
    throw FeatureError("unknown direction \"" + dir + "\"", "use normal, reverse or both");
  }
  return applyOp(k, st, tool, op, f.id);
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

std::string filletOrChamfer(Kernel& k, const Feature& f, const Params& p, State& st, bool isFillet) {
  const char* noun = isFillet ? "fillet" : "chamfer";
  const char* letter = isFillet ? "r" : "d";
  std::vector<int> edges = selectEdges(k, st, need(f.data, "edges", noun), p);
  double v = num(f.data, letter, p, noun);
  if (v <= 0) throw FeatureError(std::string(noun) + " " + letter + " must be > 0");
  OpResult r = withBisect(k, v, noun, letter, edges.size(), [&](double x) {
    return isFillet ? k.fillet(st.body, edges, x) : k.chamfer(st.body, edges, x);
  });
  adopt(st, r, f.id);
  return "";
}

std::string shell(Kernel& k, const Feature& f, const Params& p, State& st) {
  std::vector<int> faces = selectFaces(k, st, need(f.data, "faces", "shell"), p);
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
  adopt(st, r, f.id);
  return "";
}

// A solid from a STEP file: the start of a design made elsewhere, edited further here.
std::string importStep(Kernel& k, const Feature& f, const Params& p, State& st) {
  std::string file = str(f.data, "file", "");
  if (file.empty()) throw FeatureError("import needs \"file\" (a .step / .stp path)");
  std::string ext = file.size() > 4 ? file.substr(file.find_last_of('.') + 1) : "";
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  if (ext != "step" && ext != "stp") {
    throw FeatureError("import reads STEP files (.step / .stp), not ." + ext,
                       "meshes (STL, OBJ) can be marked up but not edited: add them as a reference mesh");
  }
  Shape s;
  try {
    s = k.readStep(file);
  } catch (const KernelError& e) {
    throw FeatureError(e.what(), "check that the file exists and is a valid STEP file");
  }
  if (f.data.contains("at")) s = k.translate(s, vec3(f.data["at"], p, "import \"at\""));
  if (k.solidCount(s) == 0) throw FeatureError("the STEP file has no solids (only surfaces or wires)");
  return applyOp(k, st, s, str(f.data, "op", st.body ? "add" : "new"), f.id);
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
  std::vector<Shape> drills;
  for (const auto& pt : pts) {
    Vec3 base = fr.toWorld(vec2(pt, p, "hole point"));
    drills.push_back(k.cylinder(base, fr.normal * -1, d / 2, depth));  // into the material
  }
  return applyOp(k, st, k.compound(drills), "cut", f.id);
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
  if (f.type == "fillet") {
    if (!st.body) throw FeatureError("there is no body to fillet yet");
    return filletOrChamfer(k, f, p, st, true);
  }
  if (f.type == "chamfer") {
    if (!st.body) throw FeatureError("there is no body to chamfer yet");
    return filletOrChamfer(k, f, p, st, false);
  }
  if (f.type == "shell") return shell(k, f, p, st);
  if (f.type == "hole") return hole(k, f, p, st);
  if (f.type == "import") return importStep(k, f, p, st);
  throw FeatureError("unknown feature type \"" + f.type + "\"");
}

}  // namespace cad
