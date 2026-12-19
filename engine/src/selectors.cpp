#include "selectors.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <sstream>

namespace cad {
namespace {

const double kParallel = 1 - 1e-6;  // |cos| above this counts as parallel
const double kAtTol = 1e-4;         // mm: how close to the extreme counts as "at"
const double kRadiusTol = 1e-6;

// "+z" / "-x" / "z" -> unit vector ("z" means "+z").
Vec3 parseDir(const json& j, const std::string& key, bool needSign) {
  std::string s = j.is_string() ? j.get<std::string>() : "";
  double sign = 1;
  if (!s.empty() && (s[0] == '+' || s[0] == '-')) {
    sign = s[0] == '-' ? -1 : 1;
    s = s.substr(1);
  }
  if (s == "x") return {sign, 0, 0};
  if (s == "y") return {0, sign, 0};
  if (s == "z") return {0, 0, sign};
  throw FeatureError("selector \"" + key + "\" must be " +
                     (needSign ? "\"+x\", \"-z\", ..." : "\"x\", \"y\" or \"z\"") + " (got " + j.dump() + ")");
}

std::string fmt(double v) {
  std::ostringstream ss;
  ss.precision(4);
  ss << v;
  return ss.str();
}

const char* faceKindName(SurfaceKind k) {
  switch (k) {
    case SurfaceKind::Plane: return "plane";
    case SurfaceKind::Cylinder: return "cylinder";
    case SurfaceKind::Cone: return "cone";
    case SurfaceKind::Sphere: return "sphere";
    case SurfaceKind::Torus: return "torus";
    default: return "other";
  }
}
const char* edgeKindName(CurveKind k) {
  switch (k) {
    case CurveKind::Line: return "line";
    case CurveKind::Circle: return "circle";
    default: return "other";
  }
}

void checkKeys(const json& sel, const std::set<std::string>& allowed, const char* what) {
  for (auto it = sel.begin(); it != sel.end(); ++it) {
    if (!allowed.count(it.key())) {
      std::string list;
      for (const auto& a : allowed) list += (list.empty() ? "" : ", ") + a;
      throw FeatureError(std::string(what) + " selector has an unknown key \"" + it.key() + "\"",
                         "use only: " + list);
    }
  }
}

std::string featureId(const json& sel) {
  if (!sel["feature"].is_string()) throw FeatureError("selector \"feature\" must be a feature id string");
  return sel["feature"].get<std::string>();
}

template <class C>
std::string join(const C& items, const std::string& sep) {
  std::string s;
  for (const auto& i : items) s += (s.empty() ? "" : sep) + i;
  return s;
}

// Short description of what exists, for "matched nothing" errors.
std::string faceSummary(const std::vector<FaceInfo>& faces, const std::vector<std::string>& owner) {
  std::map<std::string, int> kinds, owners;
  std::set<std::string> radii;
  for (size_t i = 0; i < faces.size(); ++i) {
    std::string k = faceKindName(faces[i].kind);
    if (faces[i].kind == SurfaceKind::Plane) {
      const Vec3& n = faces[i].normal;
      const char* axes[] = {"x", "y", "z"};
      double c[] = {n.x, n.y, n.z};
      for (int a = 0; a < 3; ++a) {
        if (std::fabs(c[a]) > kParallel) k += std::string(" ") + (c[a] > 0 ? "+" : "-") + axes[a];
      }
    }
    if (faces[i].kind == SurfaceKind::Cylinder) radii.insert(fmt(faces[i].radius));
    ++kinds[k];
    if (i < owner.size()) ++owners[owner[i]];
  }
  std::vector<std::string> parts;
  for (auto& [k, n] : kinds) parts.push_back(std::to_string(n) + "x " + k);
  if (!radii.empty()) parts.push_back("cylinder radii " + join(radii, " "));
  std::vector<std::string> by;
  for (auto& [k, n] : owners) by.push_back(k + " (" + std::to_string(n) + ")");
  parts.push_back("made by " + join(by, ", "));
  return std::to_string(faces.size()) + " faces: " + join(parts, "; ");
}

std::string edgeSummary(const std::vector<EdgeInfo>& edges) {
  std::map<std::string, int> kinds;
  std::set<std::string> radii;
  int n = 0;
  for (const auto& e : edges) {
    if (e.seam) continue;
    ++n;
    std::string k = edgeKindName(e.kind);
    if (e.kind == CurveKind::Line) {
      if (std::fabs(e.dir.x) > kParallel) k += " parallel x";
      else if (std::fabs(e.dir.y) > kParallel) k += " parallel y";
      else if (std::fabs(e.dir.z) > kParallel) k += " parallel z";
    }
    if (e.kind == CurveKind::Circle) radii.insert(fmt(e.radius));
    ++kinds[k];
  }
  std::vector<std::string> parts;
  for (auto& [k, c] : kinds) parts.push_back(std::to_string(c) + "x " + k);
  if (!radii.empty()) parts.push_back("circle radii " + join(radii, " "));
  return std::to_string(n) + " edges: " + join(parts, "; ");
}

void keepAt(std::vector<int>& picked, const json& at, const std::function<Vec3(int)>& pointOf) {
  if (picked.empty()) return;
  Vec3 d = parseDir(at, "at", true);
  double best = -1e300;
  for (int i : picked) best = std::max(best, dot(pointOf(i), d));
  std::vector<int> out;
  for (int i : picked) {
    if (dot(pointOf(i), d) >= best - kAtTol) out.push_back(i);
  }
  picked = out;
}

void keepIds(std::vector<int>& picked, const json& ids, size_t count) {
  if (!ids.is_array()) throw FeatureError("selector \"ids\" must be an array of numbers");
  std::set<int> want;
  for (const auto& v : ids) {
    if (!v.is_number_integer() || v.get<int>() < 0 || v.get<int>() >= int(count)) {
      throw FeatureError("selector id " + v.dump() + " does not exist (there are " + std::to_string(count) + ")");
    }
    want.insert(v.get<int>());
  }
  std::vector<int> out;
  for (int i : picked) {
    if (want.count(i)) out.push_back(i);
  }
  picked = out;
}

std::vector<int> selectFacesImpl(Kernel&, const State&, const json&, const Params&, bool,
                                 std::vector<std::string>*, json&, const std::string&);
std::vector<int> selectEdgesImpl(Kernel&, const State&, const json&, const Params&, bool,
                                 std::vector<std::string>*, json&, const std::string&);

std::string pointText(Vec3 p) {
  return "[" + fmt(p.x) + ", " + fmt(p.y) + ", " + fmt(p.z) + "]";
}

json roundedPoint(Vec3 p) {
  auto round = [](double v) { return std::round(v * 1000) / 1000; };
  return {round(p.x), round(p.y), round(p.z)};
}

// A selector's feature has no faces left: deleted, suppressed, or rolled back. Say so, as SolidWorks
// does, instead of quietly picking nothing.
[[noreturn]] void missingReference(const std::string& feature, const char* kind) {
  throw FeatureError("missing reference: the " + std::string(kind) + " was on \"" + feature +
                         "\", which has no faces now (deleted, suppressed, or after the rollback bar)",
                     std::string("pick the ") + kind + " again, or restore \"" + feature + "\"");
}

void keepNear(std::vector<int>& picked, const json& sel, const Params& params,
              const std::function<double(int, Vec3)>& distance,
              const std::function<Vec3(int)>& pointOf,
              const std::function<const std::array<Vec3, 2>&(int)>& boundsOf, const char* kind,
              bool allowEmpty, std::vector<std::string>* warnings, json& fixedRoot, const std::string& path) {
  const json& points = sel["near"];
  if (!points.is_array() || points.empty()) {
    throw FeatureError("selector \"near\" must be a non-empty array of [x, y, z] points");
  }
  double tol = sel.contains("tol") ? evalValue(sel["tol"], params, "selector tol") : 0.5;
  if (tol < 0) throw FeatureError("selector \"tol\" must be >= 0");
  std::set<int> nearestAll;
  for (size_t pi = 0; pi < points.size(); ++pi) {
    const json& p = points[pi];
    if (!p.is_array() || p.size() != 3) throw FeatureError("selector \"near\" points must be [x, y, z]");
    Vec3 point{evalValue(p[0], params, "selector near"), evalValue(p[1], params, "selector near"),
               evalValue(p[2], params, "selector near")};
    int nearest = -1, tied = -1;
    double best = 1e300;
    for (int pass = 0; pass < 2; ++pass) {
      nearest = -1;
      tied = -1;
      best = 1e300;
      for (int i : picked) {
        if (pass == 0) {
          const auto& b = boundsOf(i);
          if (point.x < b[0].x - tol || point.x > b[1].x + tol ||
              point.y < b[0].y - tol || point.y > b[1].y + tol ||
              point.z < b[0].z - tol || point.z > b[1].z + tol) continue;
        }
        double d = distance(i, point);
        if (d < best - 1e-6) {
          best = d;
          nearest = i;
          tied = -1;
        } else if (std::fabs(d - best) <= 1e-6 && i != nearest) {
          tied = i;
        }
      }
      if (nearest >= 0 && best <= tol) break;
      if (picked.empty()) break;
    }
    if (nearest < 0) {
      if (!allowEmpty)
        throw FeatureError(std::string("missing reference: no ") + kind + " near " + pointText(point) + " any more",
                           std::string("pick the ") + kind + " again (the feature it was on changed or is gone)");
      continue;
    }
    if (best > tol) {
      if (allowEmpty) {
        if (warnings) warnings->push_back("exclude point " + pointText(point) + " no longer matches " +
                                          std::string(std::string(kind) == "face" ? "a face" : "an edge") +
                                          " (nearest " + fmt(best) + " mm); it was ignored");
        continue;
      }
      Vec3 midpoint = pointOf(nearest);
      FeatureError error("near point " + pointText(point) + ": nearest " + kind + " is " + fmt(best) +
                             " mm away (tol " + fmt(tol) + ")",
                         "nearest " + std::string(kind) + " is now " + kind + " " + std::to_string(nearest) +
                             " at " + pointText(midpoint) + ": use it?");
      json fixed = sel;
      fixed["near"][pi] = roundedPoint(midpoint);
      fixedRoot[json::json_pointer(path)] = fixed;
      error.fix = {{"value", fixedRoot}};
      throw error;
    }
    if (tied >= 0 && warnings) {
      warnings->push_back("near point " + pointText(point) + ": " + kind + " " + std::to_string(nearest) +
                          " and " + std::to_string(tied) + " are tied within 1e-6 mm; using lower index " +
                          std::to_string(nearest));
    }
    nearestAll.insert(nearest);
  }
  picked = {nearestAll.begin(), nearestAll.end()};
}

std::vector<int> selectFacesImpl(Kernel& k, const State& st, const json& sel, const Params& params,
                                 bool allowEmpty, std::vector<std::string>* warnings,
                                 json& fixedRoot, const std::string& path) {
  if (sel.is_array()) {
    std::set<int> all;
    for (size_t i = 0; i < sel.size(); ++i) {
      for (int f : selectFacesImpl(k, st, sel[i], params, allowEmpty, warnings, fixedRoot,
                                   path + "/" + std::to_string(i)))
        all.insert(f);
    }
    return {all.begin(), all.end()};
  }
  if (!sel.is_object()) throw FeatureError("a face selector must be an object like {\"normal\": \"+z\"}");
  checkKeys(sel, {"feature", "component", "type", "normal", "axis", "radius", "at", "all", "ids", "near", "tol", "exclude"}, "face");
  if (sel.contains("tol") && !sel.contains("near")) throw FeatureError("selector \"tol\" requires \"near\"");

  const auto& faces = k.faces(st.body);
  std::vector<int> picked;
  for (int i = 0; i < int(faces.size()); ++i) picked.push_back(i);
  auto filter = [&](auto keep) {
    std::vector<int> out;
    for (int i : picked) {
      if (keep(faces[i], i)) out.push_back(i);
    }
    picked = out;
  };
  if (sel.contains("feature")) {
    std::string id = featureId(sel);
    filter([&](const FaceInfo&, int i) { return size_t(i) < st.faceOwner.size() && st.faceOwner[i] == id; });
    if (picked.empty() && !allowEmpty) missingReference(id, "face");
  }
  // An imported component (a STEP assembly's, e.g. a KiCad footprint): "J1" matches "J1 · <part>".
  if (sel.contains("component")) {
    if (!sel["component"].is_string()) throw FeatureError("\"component\" must be a name like \"J1\"");
    const std::string c = sel["component"].get<std::string>();
    filter([&](const FaceInfo&, int i) {
      if (size_t(i) >= st.faceLook.size() || !st.faceLook[i]) return false;
      const std::string& n = st.faceLook[i]->component;
      return n == c || n.rfind(c + " \xC2\xB7 ", 0) == 0;
    });
    if (picked.empty() && !allowEmpty) {
      std::set<std::string> names;
      for (const auto& l : st.faceLook)
        if (l && !l->component.empty()) names.insert(l->component.substr(0, l->component.find(" \xC2\xB7 ")));
      std::vector<std::string> list(names.begin(), names.end());
      if (list.size() > 60) { list.resize(60); list.push_back("..."); }
      throw FeatureError("no component \"" + c + "\"",
                         list.empty() ? "this model has no imported components (only STEP assemblies have them)"
                                      : "components: " + join(list, ", "));
    }
  }
  if (sel.contains("type")) {
    std::string t = sel["type"].is_string() ? sel["type"].get<std::string>() : "";
    if (t != "plane" && t != "cylinder" && t != "cone" && t != "sphere" && t != "torus") {
      throw FeatureError("face \"type\" must be plane, cylinder, cone, sphere or torus (got " + sel["type"].dump() + ")");
    }
    filter([&](const FaceInfo& f, int) { return t == faceKindName(f.kind); });
  }
  if (sel.contains("normal")) {
    Vec3 d = parseDir(sel["normal"], "normal", true);
    filter([&](const FaceInfo& f, int) { return f.kind == SurfaceKind::Plane && dot(f.normal, d) > kParallel; });
  }
  if (sel.contains("axis")) {
    Vec3 d = parseDir(sel["axis"], "axis", false);
    filter([&](const FaceInfo& f, int) {
      return (f.kind == SurfaceKind::Cylinder || f.kind == SurfaceKind::Cone || f.kind == SurfaceKind::Torus) &&
             std::fabs(dot(f.axis, d)) > kParallel;
    });
  }
  if (sel.contains("radius")) {
    double r = evalValue(sel["radius"], params, "selector radius");
    filter([&](const FaceInfo& f, int) {
      return f.kind != SurfaceKind::Plane && f.kind != SurfaceKind::Other && std::fabs(f.radius - r) < kRadiusTol;
    });
  }
  if (sel.contains("ids")) keepIds(picked, sel["ids"], faces.size());
  if (sel.contains("near")) {
    keepNear(picked, sel, params, [&](int i, Vec3 p) { return k.distanceToFace(st.body, i, p); },
             [&](int i) { return faces[i].centroid; }, [&](int i) -> const std::array<Vec3, 2>& { return faces[i].bounds; },
             "face", allowEmpty, warnings, fixedRoot, path);
  }
  if (sel.contains("at")) keepAt(picked, sel["at"], [&](int i) { return faces[i].centroid; });
  if (sel.contains("exclude")) {
    std::vector<int> excluded = selectFacesImpl(k, st, sel["exclude"], params, true, warnings, fixedRoot, path + "/exclude");
    std::set<int> remove(excluded.begin(), excluded.end());
    size_t before = picked.size(), removed = 0;
    std::vector<int> out;
    for (int i : picked) {
      if (remove.count(i)) ++removed;
      else out.push_back(i);
    }
    picked = out;
    if (removed == 0 && warnings) warnings->push_back("face exclude " + sel["exclude"].dump() + " removed nothing");
    if (!allowEmpty && before > 0 && picked.empty()) throw FeatureError("face selector " + sel.dump() + ": nothing left after exclude");
  }

  if (picked.empty() && !allowEmpty) {
    throw FeatureError("face selector " + sel.dump() + " matched no faces",
                       "available: " + faceSummary(faces, st.faceOwner));
  }
  return picked;
}

std::vector<int> selectEdgesImpl(Kernel& k, const State& st, const json& sel, const Params& params,
                                 bool allowEmpty, std::vector<std::string>* warnings,
                                 json& fixedRoot, const std::string& path) {
  if (sel.is_array()) {
    std::set<int> all;
    for (size_t i = 0; i < sel.size(); ++i) {
      for (int e : selectEdgesImpl(k, st, sel[i], params, allowEmpty, warnings, fixedRoot,
                                   path + "/" + std::to_string(i)))
        all.insert(e);
    }
    return {all.begin(), all.end()};
  }
  if (!sel.is_object()) throw FeatureError("an edge selector must be an object like {\"at\": \"+z\"}");
  checkKeys(sel, {"feature", "meets", "on", "type", "parallel", "axis", "radius", "at", "all", "ids", "near", "tol", "exclude"}, "edge");
  if (sel.contains("meets") && !sel.contains("feature"))
    throw FeatureError("selector \"meets\" requires \"feature\"", "{\"feature\": \"boss\", \"meets\": \"base\"}: the edges where boss meets base");
  if (sel.contains("tol") && !sel.contains("near")) throw FeatureError("selector \"tol\" requires \"near\"");

  const auto& edges = k.edges(st.body);
  std::vector<int> picked;
  for (int i = 0; i < int(edges.size()); ++i) {
    if (!edges[i].seam || sel.contains("ids")) picked.push_back(i);
  }
  auto filter = [&](auto keep) {
    std::vector<int> out;
    for (int i : picked) {
      if (keep(edges[i])) out.push_back(i);
    }
    picked = out;
  };
  if (sel.contains("feature")) {
    std::string id = featureId(sel);
    filter([&](const EdgeInfo& e) {
      for (int f : e.faces) {
        if (f >= 0 && size_t(f) < st.faceOwner.size() && st.faceOwner[f] == id) return true;
      }
      return false;
    });
    if (picked.empty() && !allowEmpty) missingReference(id, "edge");
    // "meets": only the edges where this feature's faces meet another feature's faces (a feature
    // id, a list of them, or "other": any face this feature did not make), e.g. a boss's base edges.
    if (sel.contains("meets")) {
      std::set<std::string> others;
      const json& m = sel["meets"];
      for (const json& v : m.is_array() ? m : json::array({m})) {
        if (!v.is_string()) throw FeatureError("selector \"meets\" must be a feature id, a list of them, or \"other\"");
        others.insert(v.get<std::string>());
      }
      const bool anyOther = others.count("other") > 0;
      auto owner = [&](int f) { return f >= 0 && size_t(f) < st.faceOwner.size() ? st.faceOwner[f] : std::string(); };
      filter([&](const EdgeInfo& e) {
        bool mine = false, theirs = false;
        for (int f : e.faces) {
          const std::string o = owner(f);
          if (o == id) mine = true;
          else if (anyOther || others.count(o)) theirs = true;
        }
        return mine && theirs;
      });
      if (picked.empty() && !allowEmpty)
        throw FeatureError("no edge of " + id + " meets " + m.dump(),
                           "the faces there may belong to a later feature (a fillet or chamfer): name that feature, or use \"other\"");
    }
  }
  // "on": only the edges that border a face the face selector picks, e.g. a slot's corners on
  // the flat flank and not on the round next to it: {"feature": "slot", "on": {"type": "plane", "feature": "body"}}.
  // Unlike a near point it follows the model when it changes.
  if (sel.contains("on")) {
    const std::vector<int> fs = selectFacesImpl(k, st, sel["on"], params, true, warnings, fixedRoot, path + "/on");
    const std::set<int> on(fs.begin(), fs.end());
    filter([&](const EdgeInfo& e) {
      for (int f : e.faces)
        if (on.count(f)) return true;
      return false;
    });
    if (picked.empty() && !allowEmpty)
      throw FeatureError("no edge selected so far borders a face of " + sel["on"].dump(),
                         "check the face selector in \"on\" alone first");
  }
  if (sel.contains("type")) {
    std::string t = sel["type"].is_string() ? sel["type"].get<std::string>() : "";
    if (t != "line" && t != "circle") throw FeatureError("edge \"type\" must be line or circle (got " + sel["type"].dump() + ")");
    filter([&](const EdgeInfo& e) { return t == edgeKindName(e.kind); });
  }
  if (sel.contains("parallel")) {
    Vec3 d = parseDir(sel["parallel"], "parallel", false);
    filter([&](const EdgeInfo& e) { return e.kind == CurveKind::Line && std::fabs(dot(e.dir, d)) > kParallel; });
  }
  if (sel.contains("axis")) {
    Vec3 d = parseDir(sel["axis"], "axis", false);
    filter([&](const EdgeInfo& e) { return e.kind == CurveKind::Circle && std::fabs(dot(e.dir, d)) > kParallel; });
  }
  if (sel.contains("radius")) {
    double r = evalValue(sel["radius"], params, "selector radius");
    filter([&](const EdgeInfo& e) { return e.kind == CurveKind::Circle && std::fabs(e.radius - r) < kRadiusTol; });
  }
  if (sel.contains("ids")) keepIds(picked, sel["ids"], edges.size());
  if (sel.contains("near")) {
    keepNear(picked, sel, params, [&](int i, Vec3 p) { return k.distanceToEdge(st.body, i, p); },
             [&](int i) { return edges[i].mid; }, [&](int i) -> const std::array<Vec3, 2>& { return edges[i].bounds; },
             "edge", allowEmpty, warnings, fixedRoot, path);
  }
  if (sel.contains("at")) keepAt(picked, sel["at"], [&](int i) { return edges[i].mid; });
  if (sel.contains("exclude")) {
    std::vector<int> excluded = selectEdgesImpl(k, st, sel["exclude"], params, true, warnings, fixedRoot, path + "/exclude");
    std::set<int> remove(excluded.begin(), excluded.end());
    size_t before = picked.size(), removed = 0;
    std::vector<int> out;
    for (int i : picked) {
      if (remove.count(i)) ++removed;
      else out.push_back(i);
    }
    picked = out;
    if (removed == 0 && warnings) warnings->push_back("edge exclude " + sel["exclude"].dump() + " removed nothing");
    if (!allowEmpty && before > 0 && picked.empty()) throw FeatureError("edge selector " + sel.dump() + ": nothing left after exclude");
  }

  if (picked.empty() && !allowEmpty) {
    throw FeatureError("edge selector " + sel.dump() + " matched no edges", "available: " + edgeSummary(edges));
  }
  return picked;
}

}  // namespace

std::vector<int> selectFaces(Kernel& k, const State& st, const json& sel, const Params& params,
                             std::vector<std::string>* warnings) {
  if (!st.body) throw FeatureError("there is no body yet to pick faces from");
  json fixedRoot = sel;
  return selectFacesImpl(k, st, sel, params, false, warnings, fixedRoot, "");
}

std::vector<int> selectEdges(Kernel& k, const State& st, const json& sel, const Params& params,
                             std::vector<std::string>* warnings) {
  if (!st.body) throw FeatureError("there is no body yet to pick edges from");
  json fixedRoot = sel;
  return selectEdgesImpl(k, st, sel, params, false, warnings, fixedRoot, "");
}

namespace {

bool matchesOne(Kernel& k, const State& st, const json& sel, int index, bool face, const Params& params) {
  json fixed = sel;
  std::vector<int> picked = face ? selectFacesImpl(k, st, sel, params, true, nullptr, fixed, "")
                                 : selectEdgesImpl(k, st, sel, params, true, nullptr, fixed, "");
  return std::find(picked.begin(), picked.end(), index) != picked.end();
}

bool nearPointMatches(Kernel& k, const State& st, const json& point, int index, bool face, const Params& params,
                      const json& tol = json()) {
  json sel = {{"near", json::array({point})}};
  if (!tol.is_null()) sel["tol"] = tol;
  return matchesOne(k, st, sel, index, face, params);
}

bool nearOnly(const json& sel) {
  if (!sel.is_object() || !sel.contains("near")) return false;
  for (auto it = sel.begin(); it != sel.end(); ++it)
    if (it.key() != "near" && it.key() != "tol") return false;
  return true;
}

void appendPoint(json& near, const json& point) {
  if (!near.contains("near") || !near["near"].is_array()) near["near"] = json::array();
  if (std::find(near["near"].begin(), near["near"].end(), point) == near["near"].end()) near["near"].push_back(point);
}

void appendUnionPoint(json& rules, const json& point) {
  for (auto& rule : rules) {
    if (nearOnly(rule)) {
      appendPoint(rule, point);
      return;
    }
  }
  rules.push_back({{"near", json::array({point})}});
}

void appendExcludePoint(json& rule, const json& point) {
  if (!rule.contains("exclude") || rule["exclude"].is_null()) {
    rule["exclude"] = {{"near", json::array({point})}};
    return;
  }
  json& exclude = rule["exclude"];
  if (nearOnly(exclude)) {
    appendPoint(exclude, point);
    return;
  }
  if (exclude.is_array()) {
    for (auto& part : exclude) {
      if (nearOnly(part)) {
        appendPoint(part, point);
        return;
      }
    }
    exclude.push_back({{"near", json::array({point})}});
    return;
  }
  json old = exclude;
  exclude = json::array({old, {{"near", json::array({point})}}});
}

// Removes near points that resolve to the picked item from an exclude selector. Returns
// true when the whole exclude is empty and can be dropped.
bool stripExcludedPoints(json& sel, Kernel& k, const State& st, int index, bool face,
                         const Params& params, bool& changed) {
  if (sel.is_array()) {
    for (size_t i = 0; i < sel.size();) {
      if (stripExcludedPoints(sel[i], k, st, index, face, params, changed)) sel.erase(i);
      else ++i;
    }
    return sel.empty();
  }
  if (!sel.is_object()) return false;
  if (sel.contains("near") && sel["near"].is_array()) {
    json keep = json::array();
    for (const auto& point : sel["near"]) {
      if (nearPointMatches(k, st, point, index, face, params, sel.value("tol", json()))) changed = true;
      else keep.push_back(point);
    }
    if (keep.empty()) {
      sel.erase("near");
      sel.erase("tol");
    } else {
      sel["near"] = keep;
    }
  }
  if (sel.contains("exclude") && stripExcludedPoints(sel["exclude"], k, st, index, face, params, changed)) {
    sel.erase("exclude");
  }
  return sel.empty();
}

bool stripNearFromRule(json& rule, Kernel& k, const State& st, int index, bool face, const Params& params) {
  if (!rule.is_object() || !rule.contains("near") || !rule["near"].is_array()) return false;
  bool changed = false;
  json keep = json::array();
  for (const auto& point : rule["near"]) {
    if (nearPointMatches(k, st, point, index, face, params, rule.value("tol", json()))) changed = true;
    else keep.push_back(point);
  }
  if (!changed) return false;
  if (keep.empty()) {
    rule.erase("near");
    rule.erase("tol");
  } else {
    rule["near"] = keep;
  }
  return true;
}

json togglePicked(Kernel& k, const json& selector, const State& st, int index, bool add, bool face,
                  const Params& params) {
  if (index < 0 || (face && index >= int(k.faces(st.body).size())) ||
      (!face && index >= int(k.edges(st.body).size())))
    throw FeatureError(std::string(face ? "face" : "edge") + " index out of range");
  Vec3 pickedPoint = face ? k.faces(st.body)[index].centroid : k.edges(st.body)[index].mid;
  json point = roundedPoint(pickedPoint);
  json rules = selector.is_array() ? selector : selector.is_null() ? json::array() : json::array({selector});

  if (add) {
    for (auto& rule : rules) {
      if (!rule.is_object() || !rule.contains("exclude")) continue;
      bool changed = false;
      if (stripExcludedPoints(rule["exclude"], k, st, index, face, params, changed)) rule.erase("exclude");
    }
    json fixed = rules;
    std::vector<int> selected = face ? selectFacesImpl(k, st, rules, params, true, nullptr, fixed, "")
                                     : selectEdgesImpl(k, st, rules, params, true, nullptr, fixed, "");
    if (std::find(selected.begin(), selected.end(), index) == selected.end()) appendUnionPoint(rules, point);
    return rules;
  }

  std::vector<bool> matched;
  matched.reserve(rules.size());
  for (const auto& rule : rules) {
    json fixed = rule;
    std::vector<int> picked = face ? selectFacesImpl(k, st, rule, params, true, nullptr, fixed, "")
                                   : selectEdgesImpl(k, st, rule, params, true, nullptr, fixed, "");
    matched.push_back(std::find(picked.begin(), picked.end(), index) != picked.end());
  }
  for (size_t i = 0; i < rules.size(); ++i) {
    auto& rule = rules[i];
    if (!matched[i]) continue;
    const bool nearChanged = stripNearFromRule(rule, k, st, index, face, params);
    bool stillMatches = !rule.empty();
    if (nearChanged && rule.contains("near")) {
      stillMatches = false;
      for (const auto& p : rule["near"]) {
        if (nearPointMatches(k, st, p, index, face, params, rule.value("tol", json()))) {
          stillMatches = true;
          break;
        }
      }
    }
    if (stillMatches) appendExcludePoint(rule, point);
  }
  for (size_t i = 0; i < rules.size();) {
    if (rules[i].is_object() && rules[i].empty()) rules.erase(i);
    else ++i;
  }
  json fixed = rules;
  std::vector<int> remaining = face ? selectFacesImpl(k, st, rules, params, true, nullptr, fixed, "")
                                    : selectEdgesImpl(k, st, rules, params, true, nullptr, fixed, "");
  if (remaining.empty()) return json::array();
  return rules;
}

}  // namespace

json toggleEdge(Kernel& k, const json& selector, const State& before, int edge, bool add, const Params& params) {
  return togglePicked(k, selector, before, edge, add, false, params);
}

json toggleFace(Kernel& k, const json& selector, const State& before, int face, bool add, const Params& params) {
  return togglePicked(k, selector, before, face, add, true, params);
}

}  // namespace cad
