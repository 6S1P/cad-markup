// Assembly mates, solved together as in SolidWorks.
//
// Every part has its own datum: an origin, the planes XY / XZ / YZ and the axes x / y / z where its
// features were built, carried along by its placement (at / rotate). The world datum ("part":
// "world") never moves. A part is fixed where at / rotate put it unless it has mates (or says
// "fixed": false); a part with mates moves until all mates of the assembly hold at once, by the
// smallest motion from where it was placed, so what mates leave free stays where it was put.
// After the solve each mated part reports its free degrees of freedom and, for one, the motion
// ("turns about [0, 0, 1]"). Mates that cannot all hold are reported on the parts and nothing
// moves.
//
// "mates": [{"type": "coincident" | "distance" | "concentric" | "parallel" | "perpendicular" |
//            "angle" | "lock" | "limit_distance" | "limit_angle" | "hinge",
//            "face": what on this part, "to": {"part": id | "world", "face": what},
//            "distance", "angle", "min", "max", "align": "aligned" | "anti_aligned",
//            "suppressed": true (kept, not solved: a driving mate switched off to drag the part)}]
// what: a face selector (a flat face is a plane, a round one its axis), {"edge": selector} (a
// straight edge or a circle's axis), or a datum: "origin", "XY", "XZ", "YZ", "x", "y", "z".
// hinge: {"type": "hinge", "face": round face, "to": {...round face}, "planes": {"face", "to"}?,
// "limits": {"face", "to", "min", "max"}?}: concentric, plus coincident planes, plus an angle limit.

#include <Eigen/SparseCholesky>
#include <Eigen/Eigenvalues>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <set>

#include "engine.h"
#include "features.h"
#include "selectors.h"

namespace cad {

namespace {

constexpr double kPi = 3.14159265358979323846;

Vec3 rotateVec(Vec3 v, Vec3 axis, double deg) {
  const double len = std::sqrt(dot(axis, axis));
  if (len < 1e-15 || deg == 0) return v;
  const Vec3 k = axis * (1 / len);
  const double a = deg * kPi / 180, c = std::cos(a), s = std::sin(a);
  return v * c + cross(k, v) * s + k * (dot(k, v) * (1 - c));
}

// A rotation vector (radians, its length the angle) applied to v.
Vec3 rotateBy(Vec3 v, Vec3 w) {
  const double a = std::sqrt(dot(w, w));
  return a < 1e-15 ? v + cross(w, v) : rotateVec(v, w, a * 180 / kPi);
}

struct Ent {
  enum Kind { Point, Plane, Axis } kind = Point;
  Vec3 p, d;  // a point (on the plane / axis) and the normal / axis direction
};

// A round face's or circle's axis has no preferred sense: point it the way of its largest
// component, so signed angles about it read the same every rebuild ("y" for a vertical pin).
Vec3 canonicalAxis(Vec3 d) {
  const double ax = std::abs(d.x), ay = std::abs(d.y), az = std::abs(d.z);
  const double big = ax >= ay && ax >= az ? d.x : ay >= az ? d.y : d.z;
  return big < 0 ? d * -1 : d;
}

struct Mover {
  std::string id;
  Vec3 pivot;
};

struct Mate {
  std::string label;  // "plate mate 2 (coincident)"
  std::string part;   // the part that lists it
  int index = 0;
  std::string type;
  std::string a, b;   // the parts the two sides are on ("world" for the world datum)
  std::vector<int> chainA, chainB;  // movers carrying each side, inner to outer
  Ent ea, eb;         // as placed, before the solve
  double value = 0, lo = 0, hi = 0;
  double sigma = 1;   // directions: +1 aligned, -1 opposed
  double side = 1;    // distance: which side of b's plane a starts on
  std::vector<Vec3> lockPoints;
  bool about = false;  // angles: measured signed about this axis of b's part
  Ent ax;
};

// d · e with the sign of "opposed" folded in: 0 when a's direction is sigma times b's.
void dirResidual(Vec3 a, Vec3 b, double sigma, double L, std::vector<double>& r) {
  const Vec3 e = a - b * sigma;
  r.push_back(e.x * L);
  r.push_back(e.y * L);
  r.push_back(e.z * L);
}

void perp(Vec3 v, Vec3 axis, std::vector<double>& r) {
  const Vec3 e = v - axis * dot(v, axis);
  r.push_back(e.x);
  r.push_back(e.y);
  r.push_back(e.z);
}

// Symmetric eigen decomposition (Jacobi) for reporting degrees of freedom.
void jacobiEigen(std::vector<double> A, size_t n, std::vector<double>& values, std::vector<double>& vectors) {
  vectors.assign(n * n, 0);
  for (size_t i = 0; i < n; ++i) vectors[i * n + i] = 1;
  for (int sweep = 0; sweep < 60; ++sweep) {
    double off = 0;
    for (size_t i = 0; i < n; ++i)
      for (size_t j = i + 1; j < n; ++j) off += A[i * n + j] * A[i * n + j];
    if (off < 1e-30) break;
    for (size_t p = 0; p < n; ++p)
      for (size_t q = p + 1; q < n; ++q) {
        const double apq = A[p * n + q];
        if (std::abs(apq) < 1e-300) continue;
        const double theta = (A[q * n + q] - A[p * n + p]) / (2 * apq);
        const double t = (theta >= 0 ? 1 : -1) / (std::abs(theta) + std::sqrt(theta * theta + 1));
        const double c = 1 / std::sqrt(t * t + 1), s = t * c;
        for (size_t k = 0; k < n; ++k) {
          const double akp = A[k * n + p], akq = A[k * n + q];
          A[k * n + p] = c * akp - s * akq;
          A[k * n + q] = s * akp + c * akq;
        }
        for (size_t k = 0; k < n; ++k) {
          const double apk = A[p * n + k], aqk = A[q * n + k];
          A[p * n + k] = c * apk - s * aqk;
          A[q * n + k] = s * apk + c * aqk;
        }
        for (size_t k = 0; k < n; ++k) {
          const double vkp = vectors[k * n + p], vkq = vectors[k * n + q];
          vectors[k * n + p] = c * vkp - s * vkq;
          vectors[k * n + q] = s * vkp + c * vkq;
        }
      }
  }
  values.resize(n);
  for (size_t i = 0; i < n; ++i) values[i] = A[i * n + i];
}

std::string vecText(Vec3 v) {
  auto r = [](double x) {
    const double y = std::round(x * 1000) / 1000;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%g", y == 0 ? 0.0 : y);
    return std::string(buf);
  };
  return "[" + r(v.x) + ", " + r(v.y) + ", " + r(v.z) + "]";
}

}  // namespace

std::vector<PlaceStep> placementChain(const Document& doc, const RebuildResult& res, const Part& p) {
  std::vector<PlaceStep> steps;
  for (const Part* level = &p; level;) {
    const Params& pp = res.paramsFor(level->id);
    PlaceStep step;
    if (level->placement.contains("rotate")) {
      const json& r = level->placement["rotate"];
      if (!r.is_object()) throw FeatureError("\"rotate\" must be {\"axis\": \"z\", \"angle\": degrees}");
      if (r.contains("axis")) {
        const json& a = r["axis"];
        if (a == "x") step.axis = {1, 0, 0};
        else if (a == "y") step.axis = {0, 1, 0};
        else if (a == "z") step.axis = {0, 0, 1};
        else if (a.is_array() && a.size() == 3)
          step.axis = {evalValue(a[0], pp, "axis"), evalValue(a[1], pp, "axis"), evalValue(a[2], pp, "axis")};
        else throw FeatureError("rotate \"axis\" must be \"x\", \"y\", \"z\" or [x, y, z]");
      }
      step.angle = r.contains("angle") ? evalValue(r["angle"], pp, "rotate angle") : 0;
    }
    if (level->placement.contains("at")) {
      const json& a = level->placement["at"];
      if (!a.is_array() || a.size() != 3) throw FeatureError("\"at\" must be [x, y, z]");
      step.at = {evalValue(a[0], pp, "at"), evalValue(a[1], pp, "at"), evalValue(a[2], pp, "at")};
    }
    if (step.angle != 0 || dot(step.at, step.at) > 0) steps.push_back(step);
    const Part* parent = nullptr;
    for (const Part& q : doc.parts)
      if (q.id == level->in) parent = &q;
    level = parent;
  }
  return steps;
}

Frame placeFrame(const std::vector<PlaceStep>& steps) {
  Frame f;
  for (const PlaceStep& s : steps) {
    f.origin = rotateVec(f.origin, s.axis, s.angle) + s.at;
    f.xdir = rotateVec(f.xdir, s.axis, s.angle);
    f.ydir = rotateVec(f.ydir, s.axis, s.angle);
    f.normal = rotateVec(f.normal, s.axis, s.angle);
  }
  return f;
}

DragResult Engine::dragParts(const Document& doc, const RebuildResult& last, const DragRequest& req) {
  RebuildResult res;
  res.parts = last.parts;
  res.parameters = last.parameters;
  res.partParameters = last.partParameters;
  std::map<std::string, State> states;  // each part's face owners: its slice of the build's faces
  for (const PartResult& pr : res.parts)
    if (pr.faceStart >= 0 && size_t(pr.faceStart + pr.faceCount) <= last.faceOwner.size())
      states[pr.id].faceOwner.assign(last.faceOwner.begin() + pr.faceStart, last.faceOwner.begin() + pr.faceStart + pr.faceCount);
  std::vector<Shape> bodies;
  DragResult out;
  applyMates(doc, res, states, bodies, &req, &out);
  return out;
}

void Engine::applyMates(const Document& doc, RebuildResult& res, std::map<std::string, State>& states, std::vector<Shape>& bodies,
                        const DragRequest* drag, DragResult* dragOut) {
  res.mates.clear();
  size_t bodyIndex = 0;
  std::map<std::string, size_t> bodyOf;
  for (const PartResult& pr : res.parts)
    if (pr.shape) bodyOf[pr.id] = bodyIndex++;
  std::map<std::string, PartResult*> result;
  for (PartResult& pr : res.parts) result[pr.id] = &pr;
  std::map<std::string, const Part*> partOf;
  for (const Part& p : doc.parts) partOf[p.id] = &p;

  // Datums where each part was placed (a drag: where the last solve, or the drag so far, put them).
  for (const Part& p : doc.parts) {
    if (drag) break;
    try {
      result[p.id]->frame = placeFrame(placementChain(doc, res, p));
    } catch (const std::exception&) {
    }
  }
  if (drag)
    for (const auto& [id, f] : drag->start)
      if (result.count(id)) result[id]->frame = f;
  auto hasMates = [](const Part& p) { return p.placement.contains("mates") && p.placement["mates"].is_array() && !p.placement["mates"].empty(); };
  bool any = false;
  for (const Part& p : doc.parts) any = any || hasMates(p);
  // Fixed / free: explicit "fixed", else free exactly when it has mates. A part in a
  // sub-assembly without mates of its own moves with its parent (no unknowns of its own).
  std::vector<Mover> movers;
  std::map<std::string, int> moverOf;
  for (const Part& p : doc.parts) {
    const bool explicitFixed = p.placement.contains("fixed") && p.placement["fixed"].is_boolean();
    const bool fixed = explicitFixed ? p.placement["fixed"].get<bool>() : !hasMates(p);
    result[p.id]->fixed = fixed && p.in.empty();
    if (!fixed && (p.in.empty() || hasMates(p) || explicitFixed)) {
      moverOf[p.id] = int(movers.size());
      movers.push_back({p.id, {}});
    }
  }
  if (!any && !drag) return;
  // Each part's chain of movers: its own, then its parents' (a sub-assembly moves as one).
  auto chainOf = [&](const std::string& id) {
    std::vector<int> chain;
    for (const Part* q = partOf.count(id) ? partOf[id] : nullptr; q; q = q->in.empty() ? nullptr : partOf[q->in]) {
      auto m = moverOf.find(q->id);
      if (m != moverOf.end()) chain.push_back(m->second);
      if (!partOf.count(q->in)) break;
    }
    return chain;
  };
  // A drag moves the dragged part's movers and every mover mated to them, the rest stay put.
  auto matedParts = [&](const Part& p, const json& m, std::string& a, std::string& b) {
    if (!m.is_object() || !m.contains("to") || !m["to"].is_object() || m.value("suppressed", false)) return false;
    a = m.value("of", p.id);
    b = m["to"].value("part", "");
    return true;
  };
  if (drag) {
    if (!partOf.count(drag->part)) { dragOut->why = "no part " + drag->part; return; }
    std::vector<int> c = chainOf(drag->part);
    if (c.empty()) {  // no mover: the top of its sub-assembly moves freely, unless it is held
      const Part* top = partOf[drag->part];
      while (!top->in.empty() && partOf.count(top->in)) top = partOf[top->in];
      auto inside = [&](const std::string& id) {
        for (const Part* q = partOf.count(id) ? partOf[id] : nullptr; q; q = !q->in.empty() && partOf.count(q->in) ? partOf[q->in] : nullptr)
          if (q == top) return true;
        return false;
      };
      bool held = top->placement.contains("fixed") && top->placement["fixed"].is_boolean() && top->placement["fixed"].get<bool>();
      for (const Part& p : doc.parts) {
        if (held || !hasMates(p) || inside(p.id)) continue;
        for (const json& m : p.placement["mates"]) {
          std::string a, b;
          if (matedParts(p, m, a, b) && inside(b)) held = true;
        }
      }
      const std::string name = top->name.empty() ? top->id : top->name;
      if (held) { dragOut->why = name + " is fixed: other parts are mated to it"; return; }
      moverOf[top->id] = int(movers.size());
      movers.push_back({top->id, {}});
      c = chainOf(drag->part);
    }
    dragOut->mover = movers[size_t(c.front())].id;
    // A part its mates fully define (the last solve found no motion left) cannot move, and
    // neither can what is only mated through it: those stay out of the solve.
    auto stuck = [&](int i) { return result[movers[size_t(i)].id]->dof == 0; };
    bool any = false;
    for (int i : c) any = any || !stuck(i);
    if (!any) {
      const Part* me = partOf[drag->part];
      dragOut->why = (me->name.empty() ? me->id : me->name) + " is fully defined by its mates";
      dragOut->mover.clear();
      return;
    }
    std::set<int> keep;
    for (int i : c)
      if (!stuck(i)) keep.insert(i);
    for (bool grew = true; grew;) {
      grew = false;
      for (const Part& p : doc.parts) {
        if (!hasMates(p)) continue;
        for (const json& m : p.placement["mates"]) {
          std::string a, b;
          if (!matedParts(p, m, a, b)) continue;
          std::vector<int> both = partOf.count(a) ? chainOf(a) : std::vector<int>{};
          if (b != "world" && partOf.count(b))
            for (int i : chainOf(b)) both.push_back(i);
          bool touches = false;
          for (int i : both) touches = touches || keep.count(i);
          if (touches)
            for (int i : both)
              if (!stuck(i)) grew = keep.insert(i).second || grew;
        }
      }
    }
    std::vector<Mover> kept;
    std::map<std::string, int> keptOf;
    for (size_t i = 0; i < movers.size(); ++i)
      if (keep.count(int(i))) {
        keptOf[movers[i].id] = int(kept.size());
        kept.push_back(movers[i]);
      }
    movers = std::move(kept);
    moverOf = std::move(keptOf);
  }
  // Pivots: the middle of everything a mover carries.
  double size = 10;
  for (Mover& m : movers) {
    Vec3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
    for (const PartResult& pr : res.parts) {
      if (!pr.shape) continue;
      const std::vector<int> c = chainOf(pr.id);
      if (std::find(c.begin(), c.end(), moverOf[m.id]) == c.end()) continue;
      lo = {std::min(lo.x, pr.bounds[0].x), std::min(lo.y, pr.bounds[0].y), std::min(lo.z, pr.bounds[0].z)};
      hi = {std::max(hi.x, pr.bounds[1].x), std::max(hi.y, pr.bounds[1].y), std::max(hi.z, pr.bounds[1].z)};
    }
    m.pivot = lo.x <= hi.x ? (lo + hi) * 0.5 : result[m.id]->frame.origin;
    if (lo.x <= hi.x) size = std::max(size, std::sqrt(dot(hi - lo, hi - lo)));
  }
  // Directions weigh like positions this many mm away (residuals); and in "the smallest motion" a
  // turn of one radian counts like a move of Lp mm: heavy, so what the mates leave free keeps the
  // orientation it was placed in.
  const double L = std::max(10.0, size / 2), Lp = 100 * L;
  if (drag)  // the dragged mover turns about the point under the mouse
    for (Mover& m : movers)
      if (m.id == dragOut->mover) m.pivot = drag->grab;

  // ---- the mates, with their two sides as placed ----
  auto entity = [&](const std::string& partId, const json& spec, const Params& params) -> Ent {
    const Frame f = partId == "world" ? Frame{} : result.at(partId)->frame;
    if (spec.is_string()) {
      const std::string s = spec.get<std::string>();
      if (s == "origin") return {Ent::Point, f.origin, {}};
      if (s == "XY" || s == "top") return {Ent::Plane, f.origin, f.normal};
      if (s == "XZ" || s == "front") return {Ent::Plane, f.origin, f.ydir * -1};
      if (s == "YZ" || s == "right") return {Ent::Plane, f.origin, f.xdir};
      if (s == "x") return {Ent::Axis, f.origin, f.xdir};
      if (s == "y") return {Ent::Axis, f.origin, f.ydir};
      if (s == "z") return {Ent::Axis, f.origin, f.normal};
      throw FeatureError("mate: unknown datum \"" + s + "\"", "use origin, XY, XZ, YZ, x, y or z, or a face selector");
    }
    if (partId == "world") throw FeatureError("the world has only datums: origin, XY, XZ, YZ, x, y, z");
    PartResult* pr = result.at(partId);
    if (!pr->body) throw FeatureError("mate: part \"" + partId + "\" has no solid: mate one of its parts (\"of\") or a datum");
    // Faces and edges are picked in the part's own coordinates (as built, like its features), so
    // a mate's references do not change when the part moves; then carried to where it was placed.
    auto P = [&](Vec3 q) { return f.origin + f.xdir * q.x + f.ydir * q.y + f.normal * q.z; };
    auto D = [&](Vec3 q) { return f.xdir * q.x + f.ydir * q.y + f.normal * q.z; };
    State st;
    st.body = pr->body;
    st.faceOwner = states[partId].faceOwner;
    if (spec.is_object() && spec.contains("edge")) {
      const std::vector<int> edges = selectEdges(kernel_, st, spec["edge"], params, nullptr);
      const EdgeInfo& e = kernel_.edges(pr->body).at(size_t(edges.front()));
      if (e.kind == CurveKind::Line) return {Ent::Axis, P(e.mid), D(normalized(e.dir))};
      if (e.kind == CurveKind::Circle) return {Ent::Axis, P(e.center), D(canonicalAxis(normalized(e.dir)))};
      throw FeatureError("mate: the edge is neither straight nor a circle");
    }
    const std::vector<int> faces = selectFaces(kernel_, st, spec, params, nullptr);
    const FaceInfo& fi = kernel_.faces(pr->body).at(size_t(faces.front()));
    if (fi.kind == SurfaceKind::Plane) return {Ent::Plane, P(fi.centroid), D(fi.normal)};
    if (fi.kind == SurfaceKind::Cylinder || fi.kind == SurfaceKind::Cone) return {Ent::Axis, P(fi.center), D(canonicalAxis(normalized(fi.axis)))};
    throw FeatureError("mate: pick a flat or round face (or an edge or datum)");
  };
  std::vector<Mate> mates;
  std::map<std::string, std::string> partError;
  for (const Part& p : doc.parts) {
    if (!hasMates(p)) continue;
    const Params& params = res.paramsFor(p.id);
    int index = 0;
    for (const json& m : p.placement["mates"]) {
      ++index;
      const std::string type = m.value("type", "coincident");
      const std::string label = p.id + " mate " + std::to_string(index) + " (" + type + ")";
      if (m.is_object() && m.value("suppressed", false)) {  // kept in the file, not solved
        if (!drag) res.mates.push_back({p.id, index, type, true, "suppressed"});
        continue;
      }
      try {
        if (!m.contains("face") || !m.contains("to") || !m["to"].is_object())
          throw FeatureError("a mate needs \"face\" and \"to\": {\"part\", \"face\"}");
        const std::string mine = m.value("of", p.id), other = m["to"].value("part", "");
        if (other != "world" && !result.count(other)) throw FeatureError("no part \"" + other + "\" to mate to");
        if (!result.count(mine)) throw FeatureError("no part \"" + mine + "\"");
        if (other == mine) throw FeatureError("a part cannot mate to itself");
        if (drag && chainOf(mine).empty() && (other == "world" || chainOf(other).empty())) continue;  // neither side moves
        auto make = [&](const std::string& t, const json& fa, const json& fb) {
          Mate x;
          x.label = label;
          x.part = p.id;
          x.index = index;
          x.type = t;
          x.a = mine;
          x.b = other;
          x.chainA = chainOf(mine);
          if (other != "world") x.chainB = chainOf(other);
          x.ea = entity(mine, fa, params);
          x.eb = entity(other, fb, params);
          return x;
        };
        auto setAlign = [&](Mate& x, bool tieAligned) {
          const std::string al = m.value("align", "");
          const double c = dot(x.ea.d, x.eb.d);
          if (al == "aligned") x.sigma = 1;
          else if (al == "anti_aligned" || al == "anti") x.sigma = -1;
          else if (!al.empty()) throw FeatureError("\"align\" must be aligned or anti_aligned");
          else x.sigma = std::abs(c) < 1e-9 ? (tieAligned ? 1 : -1) : (c > 0 ? 1 : -1);
        };
        if (type == "hinge") {
          Mate axis = make("concentric", m["face"], m["to"]["face"]);
          if (axis.ea.kind != Ent::Axis || axis.eb.kind != Ent::Axis) throw FeatureError("a hinge turns about two round faces (or axes)");
          setAlign(axis, true);
          mates.push_back(axis);
          if (m.contains("planes")) {
            const json& pl = m["planes"];
            Mate c = make("coincident", pl.at("face"), pl.at("to"));
            c.sigma = dot(c.ea.d, c.eb.d) >= 0 ? 1 : -1;
            c.side = 1;
            mates.push_back(c);
          }
          if (m.contains("limits")) {
            const json& li = m["limits"];
            Mate l = make("limit_angle", li.at("face"), li.at("to"));
            l.lo = evalValue(li.value("min", json(0)), params, "hinge min");
            l.hi = evalValue(li.value("max", json(180)), params, "hinge max");
            l.about = true;  // signed, about the hinge's axis
            l.ax = axis.eb;
            mates.push_back(l);
          }
          continue;
        }
        Mate x = make(type, m["face"], m["to"]["face"]);
        const Ent::Kind ka = x.ea.kind, kb = x.eb.kind;
        if (type == "coincident" || type == "concentric") {
          if (type == "concentric" && (ka != Ent::Axis || kb != Ent::Axis)) throw FeatureError("concentric mates join two round faces or axes");
          if (ka == kb && ka != Ent::Point) setAlign(x, ka == Ent::Axis);
        } else if (type == "distance") {
          if (ka == Ent::Plane && kb == Ent::Plane) setAlign(x, false);
          x.value = evalValue(m.value("distance", json(0)), params, "mate distance");
          if (x.value < 0) throw FeatureError("mate distance must be >= 0");
          x.side = m.value("flip", false) ? -1 : 1;  // along the plane's normal, or behind it
        } else if (type == "parallel" || type == "perpendicular" || type == "angle") {
          if (ka == Ent::Point || kb == Ent::Point) throw FeatureError(type + " mates join planes or axes");
          if (type == "parallel") setAlign(x, true);
          x.value = type == "parallel" ? 0 : type == "perpendicular" ? 90 : evalValue(m.value("angle", json(90)), params, "mate angle");
          if (m.contains("about") && type != "parallel") {
            x.ax = entity(other, m["about"], params);
            if (x.ax.kind != Ent::Axis) throw FeatureError("\"about\" must be an axis of the other part (a round face, an edge, or x / y / z)");
            x.about = true;
            if (x.value < -360 || x.value > 360) throw FeatureError("mate angle must be -360 to 360 degrees");
          } else if (x.value < 0 || x.value > 180) {
            throw FeatureError("mate angle must be 0 to 180 degrees (or give \"about\": an axis, for a signed angle)");
          }
        } else if (type == "limit_angle" || type == "limit_distance") {
          if (type == "limit_angle" && (ka == Ent::Point || kb == Ent::Point)) throw FeatureError("angle limits join planes or axes");
          x.lo = evalValue(m.value("min", json(0)), params, type + " min");
          x.hi = evalValue(m.value("max", json(type == "limit_angle" ? 180 : 1e9)), params, type + " max");
          if (type == "limit_angle" && m.contains("about")) {
            x.ax = entity(other, m["about"], params);
            if (x.ax.kind != Ent::Axis) throw FeatureError("\"about\" must be an axis of the other part");
            x.about = true;
          }
          if (x.lo > x.hi) throw FeatureError(type + ": min is more than max");
          if (type == "limit_distance") x.side = m.value("flip", false) ? -1 : 1;
        } else if (type == "lock") {
          const Vec3 o = x.ea.p;
          x.lockPoints = {o, o + Vec3{L, 0, 0}, o + Vec3{0, L, 0}};
        } else {
          throw FeatureError("mate type must be coincident, distance, concentric, parallel, perpendicular, angle, lock, "
                             "limit_distance, limit_angle or hinge (got \"" + type + "\")");
        }
        mates.push_back(x);
      } catch (const std::exception& e) {
        partError[p.id] = label + ": " + e.what();
        res.mates.push_back({p.id, index, type, false, e.what()});
      }
    }
  }

  // ---- residuals ----
  const size_t n = movers.size() * 6;
  struct Pose {
    Vec3 w, t;
  };
  auto pose = [&](const std::vector<double>& x, size_t j) {
    return Pose{Vec3{x[j], x[j + 1], x[j + 2]} * (1 / Lp), Vec3{x[j + 3], x[j + 4], x[j + 5]}};
  };
  auto poses = [&](const std::vector<double>& x) {
    std::vector<Pose> out(movers.size());
    for (size_t i = 0; i < movers.size(); ++i) out[i] = pose(x, 6 * i);
    return out;
  };
  auto movePoint = [&](Vec3 p, const std::vector<int>& chain, const std::vector<Pose>& ps) {
    for (int i : chain) p = rotateBy(p - movers[size_t(i)].pivot, ps[size_t(i)].w) + movers[size_t(i)].pivot + ps[size_t(i)].t;
    return p;
  };
  auto moveDir = [&](Vec3 d, const std::vector<int>& chain, const std::vector<Pose>& ps) {
    for (int i : chain) d = rotateBy(d, ps[size_t(i)].w);
    return d;
  };
  std::map<std::string, std::vector<int>> chains;
  auto chainFor = [&](const std::string& id) -> const std::vector<int>& {
    auto it = chains.find(id);
    if (it == chains.end()) it = chains.emplace(id, id == "world" ? std::vector<int>{} : chainOf(id)).first;
    return it->second;
  };
  auto place = [&](const Ent& e, const std::vector<int>& c, const std::vector<Pose>& ps) {
    return Ent{e.kind, movePoint(e.p, c, ps), e.kind == Ent::Point ? Vec3{} : moveDir(e.d, c, ps)};
  };
  auto angleOf = [](Vec3 a, Vec3 b) { return std::acos(std::max(-1.0, std::min(1.0, dot(a, b)))) * 180 / kPi; };
  auto mateResidual = [&](const Mate& m, const std::vector<Pose>& ps, std::vector<double>& r) {
    if (m.type == "lock") {
      for (const Vec3& q : m.lockPoints) {
        const Vec3 e = movePoint(q, m.chainA, ps) - movePoint(q, m.chainB, ps);
        r.push_back(e.x);
        r.push_back(e.y);
        r.push_back(e.z);
      }
      return;
    }
    const Ent A = place(m.ea, m.chainA, ps), B = place(m.eb, m.chainB, ps);
    if (m.type == "parallel") return dirResidual(A.d, B.d, m.sigma, L, r);
    const bool angular = m.type == "perpendicular" || m.type == "angle" || m.type == "limit_angle";
    if (angular && m.about) {
      // Signed, about the axis: from b's direction to a's, both seen along the axis.
      const Ent X = place(m.ax, m.chainB, ps);
      const double v = std::atan2(dot(cross(B.d, A.d), X.d), dot(B.d, A.d)) * 180 / kPi;
      auto wrap = [](double d) { return std::remainder(d, 360.0); };
      double e = 0;
      if (m.type == "limit_angle") e = wrap(v - m.hi) > 0 ? wrap(v - m.hi) : wrap(v - m.lo) < 0 ? wrap(v - m.lo) : 0;
      else e = wrap(v - m.value);
      r.push_back(e * kPi / 180 * L);
      return;
    }
    if ((m.type == "angle") && (m.value < 1e-9 || m.value > 180 - 1e-9))
      return dirResidual(A.d, B.d, m.value < 90 ? 1 : -1, L, r);  // 0 / 180: parallel, which keeps its pull
    if (m.type == "perpendicular" || m.type == "angle") {
      r.push_back((dot(A.d, B.d) - std::cos(m.value * kPi / 180)) * L);
      return;
    }
    if (m.type == "limit_angle") {
      const double v = angleOf(A.d, B.d);
      r.push_back((v > m.hi ? v - m.hi : v < m.lo ? v - m.lo : 0) * kPi / 180 * L);
      return;
    }
    const bool dist = m.type == "distance" || m.type == "limit_distance";
    auto offset = [&](double v) {  // a signed distance against the target
      if (m.type == "limit_distance") {
        r.push_back(v > m.hi ? v - m.hi : v < m.lo ? v - m.lo : 0);
      } else {
        r.push_back(v - (dist ? m.value : 0));
      }
    };
    const Ent::Kind ka = A.kind, kb = B.kind;
    if (ka == Ent::Plane && kb == Ent::Plane) {
      if (m.type != "limit_distance") dirResidual(A.d, B.d, m.sigma, L, r);
      offset(dot(A.p - B.p, B.d) * (dist ? m.side : 1));
    } else if (ka == Ent::Axis && kb == Ent::Axis) {
      if (m.type != "limit_distance") dirResidual(A.d, B.d, m.sigma, L, r);
      if (dist) {
        const Vec3 v = A.p - B.p;
        const Vec3 e = v - B.d * dot(v, B.d);
        offset(std::sqrt(dot(e, e)));
      } else {
        perp(A.p - B.p, B.d, r);
      }
    } else if (ka == Ent::Point && kb == Ent::Point) {
      if (dist) {
        offset(std::sqrt(dot(A.p - B.p, A.p - B.p)));
      } else {
        const Vec3 e = A.p - B.p;
        r.push_back(e.x);
        r.push_back(e.y);
        r.push_back(e.z);
      }
    } else if (ka == Ent::Plane || kb == Ent::Plane) {
      const Ent& pl = ka == Ent::Plane ? A : B;
      const Ent& o = ka == Ent::Plane ? B : A;
      if (o.kind == Ent::Axis) r.push_back(dot(o.d, pl.d) * L);  // the axis lies in (or along) the plane
      offset(dot(o.p - pl.p, pl.d) * (dist ? m.side : 1));
    } else {  // a point and an axis
      const Ent& ax = ka == Ent::Axis ? A : B;
      const Ent& pt = ka == Ent::Axis ? B : A;
      if (dist) {
        const Vec3 v = pt.p - ax.p;
        const Vec3 e = v - ax.d * dot(v, ax.d);
        offset(std::sqrt(dot(e, e)));
      } else {
        perp(pt.p - ax.p, ax.d, r);
      }
    }
  };
  // A drag: the grabbed point is pulled (lightly, so the mates win) onto the mouse's ray.
  bool pull = drag != nullptr;
  const double pullWeight = 0.05;
  std::vector<std::vector<int>> turns;
  if (drag) for (const auto& id : drag->synchronizedTurns)
    if (partOf.count(id) && !chainFor(id).empty()) turns.push_back(chainFor(id));
  auto pullResidual = [&](const std::vector<Pose>& ps, std::vector<double>& r) {
    const Vec3 v = movePoint(drag->grab, chainFor(drag->part), ps) - drag->rayPoint;
    const Vec3 e = v - drag->rayDir * dot(v, drag->rayDir);
    r.push_back(e.x * pullWeight);
    r.push_back(e.y * pullWeight);
    r.push_back(e.z * pullWeight);
    // Repeated links can take opposite branches at dead center. Prefer the
    // same incremental rotation during the mouse pull, then project onto the
    // actual mates alone. Comparing world basis vectors also handles parents.
    for (size_t i = 1; i < turns.size(); ++i) {
      for (Vec3 axis : {Vec3{1,0,0}, Vec3{0,1,0}, Vec3{0,0,1}}) {
        const Vec3 d = (moveDir(axis, turns[i], ps) - moveDir(axis, turns[0], ps)) * (L * pullWeight);
        r.insert(r.end(), {d.x, d.y, d.z});
      }
    }
  };
  auto residuals = [&](const std::vector<double>& x, std::vector<double>& r, std::vector<size_t>* starts = nullptr) {
    r.clear();
    const std::vector<Pose> ps = poses(x);
    for (const Mate& m : mates) {
      if (starts) starts->push_back(r.size());
      mateResidual(m, ps, r);
    }
    if (starts) starts->push_back(r.size());
    if (pull) pullResidual(ps, r);
  };
  auto norm2 = [](const std::vector<double>& v) {
    double s = 0;
    for (double e : v) s += e * e;
    return s;
  };

  // ---- Levenberg-Marquardt from where the parts were placed: the smallest motion that works ----
  // Each column affects only mates on the mover or its descendants. Include both
  // sides, counting a common ancestor just once. The mouse target is the last block.
  std::vector<std::vector<size_t>> affected(movers.size());
  auto addSide = [&](const std::vector<int>& chain, size_t i) {
    for (int mover : chain) {
      auto& rows = affected[size_t(mover)];
      if (rows.empty() || rows.back() != i) rows.push_back(i);
    }
  };
  for (size_t i = 0; i < mates.size(); ++i) {
    addSide(mates[i].chainA, i);
    addSide(mates[i].chainB, i);
  }
  if (drag) addSide(chainFor(drag->part), mates.size());
  for (const auto& chain : turns) addSide(chain, mates.size());

  using Sparse = Eigen::SparseMatrix<double>;
  auto jacobian = [&](const std::vector<double>& at, const std::vector<double>& r0,
                      const std::vector<size_t>& starts, bool omitLimits = false) {
    Sparse J(r0.size(), n);
    J.reserve(12 * r0.size());  // typically two moving parts per mate, six variables each
    std::vector<double> xp = at, rp;
    auto ps = poses(at);
    for (size_t j = 0; j < n; ++j) {
      const size_t mover = j / 6;
      const double h = 1e-5;
      xp[j] += h;
      ps[mover] = pose(xp, 6 * mover);
      J.startVec(j);
      for (size_t i : affected[mover]) {
        rp.clear();
        if (i == mates.size()) {
          if (!pull) continue;
          pullResidual(ps, rp);
        } else {
          if (omitLimits && (mates[i].type == "limit_angle" || mates[i].type == "limit_distance")) continue;
          mateResidual(mates[i], ps, rp);
        }
        for (size_t k = 0; k < rp.size(); ++k) {
          const size_t row = starts[i] + k;
          J.insertBack(row, j) = (rp[k] - r0[row]) / h;
        }
      }
      xp[j] = at[j];
      ps[mover] = pose(at, 6 * mover);
    }
    J.finalize();
    return J;
  };
  auto solve = [&](std::vector<double>& x) {
    std::vector<double> r;
    std::vector<size_t> starts;
    residuals(x, r, &starts);
    double cost = norm2(r), lambda = 1e-3;
    Eigen::SimplicialLDLT<Sparse> solver;
    for (int iter = 0; iter < (drag ? 60 : 200) && cost > 1e-20 && n > 0; ++iter) {
      const Sparse J = jacobian(x, r, starts);
      const Sparse A = J.transpose() * J;
      const Eigen::VectorXd g = J.transpose() * Eigen::Map<const Eigen::VectorXd>(r.data(), r.size());
      // Keep explicit zeros in J so the pattern stays fixed even when a limit engages.
      if (iter == 0) solver.analyzePattern(A);
      bool improved = false;
      for (int tries = 0; tries < 30; ++tries) {
        solver.setShift(lambda);
        solver.factorize(A);
        if (solver.info() != Eigen::Success) {
          lambda *= 10;
          continue;
        }
        const Eigen::VectorXd step = solver.solve(-g);
        std::vector<double> xn(n), rn;
        for (size_t a = 0; a < n; ++a) xn[a] = x[a] + step[a];
        residuals(xn, rn);
        const double cn = norm2(rn);
        if (cn < cost) {
          const double moved = step.squaredNorm();
          x = xn;
          r = rn;
          cost = cn;
          lambda = std::max(1e-12, lambda / 3);
          improved = true;
          if (moved < 1e-26) iter = 1000;
          break;
        }
        lambda *= 4;
      }
      if (!improved) break;
    }
    return cost;
  };
  std::vector<double> x(n, 0), r;
  double cost = solve(x);
  if (drag) {
    pull = false;
    solve(x);  // then the mates exactly, by the smallest motion from there
    const std::vector<Pose> ps = poses(x);
    for (const PartResult& pr : res.parts) {
      const std::vector<int>& c = chainFor(pr.id);
      if (c.empty()) continue;
      Frame f = pr.frame;
      f.origin = movePoint(f.origin, c, ps);
      f.xdir = moveDir(f.xdir, c, ps);
      f.ydir = moveDir(f.ydir, c, ps);
      f.normal = moveDir(f.normal, c, ps);
      const Vec3 d = f.origin - pr.frame.origin, dx = f.xdir - pr.frame.xdir, dn = f.normal - pr.frame.normal;
      if (dot(d, d) + dot(dx, dx) * L * L + dot(dn, dn) * L * L > 1e-12) dragOut->frames[pr.id] = f;  // only what moved
    }
    return;
  }
  // Stuck (a mate that starts exactly where it cannot tell which way to go, like an angle mate
  // between faces that face each other): start again from small nudges, keep the best.
  unsigned seed = 12345;
  auto rnd = [&]() {
    seed = seed * 1103515245u + 12345u;
    return double((seed >> 8) & 0xffff) / 65535.0 - 0.5;
  };
  for (int attempt = 0; attempt < 8 && cost > 1e-12 && n > 0; ++attempt) {
    std::vector<double> y(n);
    for (size_t k = 0; k < n; ++k) y[k] = rnd() * (k % 6 < 3 ? 0.2 * Lp : 0.2 * L) * (attempt + 1);
    const double c = solve(y);
    if (c < cost) {
      cost = c;
      x = y;
    }
  }

  // ---- what holds, and what is still free ----
  std::vector<size_t> starts;
  residuals(x, r, &starts);
  std::vector<std::string> broken;
  for (size_t i = 0; i < mates.size(); ++i) {
    double s = 0;
    for (size_t k = starts[i]; k < starts[i + 1]; ++k) s += r[k] * r[k];
    const bool ok = std::sqrt(s) < 1e-5;
    if (!ok) broken.push_back(mates[i].label);
    // One status per listed mate (a hinge's parts share its index).
    bool seen = false;
    for (MateStatus& ms : res.mates)
      if (ms.part == mates[i].part && ms.index == mates[i].index) {
        seen = true;
        ms.ok = ms.ok && ok;
      }
    if (!seen) res.mates.push_back({mates[i].part, mates[i].index, mates[i].type, ok, ok ? "" : "does not hold"});
  }
  if (!broken.empty()) {
    std::string list;
    for (size_t i = 0; i < broken.size() && i < 4; ++i) list += (i ? ", " : "") + broken[i];
    if (broken.size() > 4) list += ", ...";
    for (const Mate& m : mates)
      if (std::find(broken.begin(), broken.end(), m.label) != broken.end() && !partError.count(m.part))
        partError[m.part] = "mates conflict (over-defined), nothing moved: " + list + " cannot all hold";
    x.assign(n, 0);
  }
  for (const auto& [id, err] : partError)
    if (result.count(id)) result[id]->error = "part " + id + " " + err;

  // Free degrees of freedom: the null space of the mates' Jacobian at the solution.
  if (!broken.empty()) {
    for (const Mate& m : mates) {
      if (std::find(broken.begin(), broken.end(), m.label) == broken.end()) continue;
      for (const std::string& side : {m.a, m.b})
        for (int i : chainFor(side)) {
          result[movers[size_t(i)].id]->dof = 0;
          result[movers[size_t(i)].id]->motion = "over-defined: its mates conflict";
        }
    }
  } else if (n > 0 && !framesOnly_) {
    // Limits never take a degree of freedom away (the part can still move off the stop).
    const Sparse J = jacobian(x, r, starts, true);
    const Eigen::MatrixXd normal(J.transpose() * J);
    // One column per free direction. Avoid up to 60 dense Jacobi sweeps
    // over all moving parts just to label the tree after each rebuild.
    Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> spectrum(normal);
    if (spectrum.info() != Eigen::Success) throw std::runtime_error("Cannot determine assembly degrees of freedom");
    const auto& values = spectrum.eigenvalues();
    const auto& vectors = spectrum.eigenvectors();
    const double top = std::max(1., values.maxCoeff());
    std::vector<size_t> nulls;
    for (size_t k = 0; k < n; ++k)
      if (values[k] < 1e-9 * top) nulls.push_back(k);
    for (size_t mi = 0; mi < movers.size(); ++mi) {
      // Rank of this mover's six rows of the null space.
      std::vector<double> G(36, 0);
      for (int a = 0; a < 6; ++a)
        for (int b = 0; b < 6; ++b)
          for (size_t k : nulls) G[size_t(a * 6 + b)] += vectors(6 * mi + a, k) * vectors(6 * mi + b, k);
      std::vector<double> gv, gvec;
      jacobiEigen(G, 6, gv, gvec);
      int dof = 0;
      size_t best = 0;
      for (size_t k = 0; k < 6; ++k) {
        if (gv[k] > 1e-6) ++dof;
        if (gv[k] > gv[best]) best = k;
      }
      PartResult* pr = result[movers[mi].id];
      pr->dof = dof;
      if (dof == 0) {
        pr->motion = "fully defined";
      } else if (dof == 6) {
        pr->motion = "free (no mate holds it)";
      } else if (dof == 1) {
        const Vec3 w{gvec[0 * 6 + best], gvec[1 * 6 + best], gvec[2 * 6 + best]};
        const Vec3 t{gvec[3 * 6 + best], gvec[4 * 6 + best], gvec[5 * 6 + best]};
        if (dot(w, w) > 1e-6 * (dot(w, w) + dot(t, t))) pr->motion = "turns about " + vecText(normalized(w));
        else pr->motion = "slides along " + vecText(normalized(t));
      } else {
        pr->motion = std::to_string(dof) + " degrees of freedom left";
      }
    }
  }

  // ---- move the parts ----
  const std::vector<Pose> ps = poses(x);
  for (PartResult& pr : res.parts) {
    const std::vector<int>& c = chainFor(pr.id);
    if (c.empty()) continue;
    bool moves = false;
    for (int i : c) moves = moves || dot(ps[size_t(i)].w, ps[size_t(i)].w) > 0 || dot(ps[size_t(i)].t, ps[size_t(i)].t) > 0;
    if (!moves) continue;
    for (int i : c) {
      if (framesOnly_) break;
      const Pose& q = ps[size_t(i)];
      const double a = std::sqrt(dot(q.w, q.w));
      if (pr.shape && a > 1e-15) pr.shape = kernel_.rotate(pr.shape, movers[size_t(i)].pivot, q.w, a * 180 / kPi);
      if (pr.shape && dot(q.t, q.t) > 0) pr.shape = kernel_.translate(pr.shape, q.t);
    }
    pr.frame.origin = movePoint(pr.frame.origin, c, ps);
    pr.frame.xdir = moveDir(pr.frame.xdir, c, ps);
    pr.frame.ydir = moveDir(pr.frame.ydir, c, ps);
    pr.frame.normal = moveDir(pr.frame.normal, c, ps);
    if (pr.shape && !framesOnly_) {
      pr.bounds = kernel_.bounds(pr.shape);
      bodies[bodyOf[pr.id]] = pr.shape;
    }
  }
}

}  // namespace cad
