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

template <class Fn>
std::vector<int> unionOf(const json& sel, Fn&& one) {
  std::set<int> all;
  for (const auto& s : sel) {
    for (int i : one(s)) all.insert(i);
  }
  return {all.begin(), all.end()};
}

}  // namespace

std::vector<int> selectFaces(Kernel& k, const State& st, const json& sel, const Params& params) {
  if (!st.body) throw FeatureError("there is no body yet to pick faces from");
  if (sel.is_array()) return unionOf(sel, [&](const json& s) { return selectFaces(k, st, s, params); });
  if (!sel.is_object()) throw FeatureError("a face selector must be an object like {\"normal\": \"+z\"}");
  checkKeys(sel, {"feature", "component", "type", "normal", "axis", "radius", "at", "all", "ids"}, "face");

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
    if (picked.empty()) {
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
  if (sel.contains("at")) keepAt(picked, sel["at"], [&](int i) { return faces[i].centroid; });

  if (picked.empty()) {
    throw FeatureError("face selector " + sel.dump() + " matched no faces",
                       "available: " + faceSummary(faces, st.faceOwner));
  }
  return picked;
}

std::vector<int> selectEdges(Kernel& k, const State& st, const json& sel, const Params& params) {
  if (!st.body) throw FeatureError("there is no body yet to pick edges from");
  if (sel.is_array()) return unionOf(sel, [&](const json& s) { return selectEdges(k, st, s, params); });
  if (!sel.is_object()) throw FeatureError("an edge selector must be an object like {\"at\": \"+z\"}");
  checkKeys(sel, {"feature", "type", "parallel", "axis", "radius", "at", "all", "ids"}, "edge");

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
  if (sel.contains("at")) keepAt(picked, sel["at"], [&](int i) { return edges[i].mid; });

  if (picked.empty()) {
    throw FeatureError("edge selector " + sel.dump() + " matched no edges", "available: " + edgeSummary(edges));
  }
  return picked;
}

}  // namespace cad
