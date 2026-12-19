#include <functional>
#include "engine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include "expr.h"
#include "selectors.h"

namespace cad {
namespace {

// FNV-1a: a small, stable 64-bit hash (std::hash is allowed to differ between runs).
std::string hashKey(const std::string& text) {
  uint64_t h = 1469598103934665603ull;
  for (unsigned char c : text) {
    h ^= c;
    h *= 1099511628211ull;
  }
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
  return buf;
}

// Names of parameters used anywhere in a feature (any string may be an expression).
void collectParams(const json& v, const Params& params, std::set<std::string>& out) {
  if (v.is_string()) {
    for (const auto& n : exprNames(v.get<std::string>())) {
      if (params.count(n)) out.insert(n);
    }
  } else if (v.is_structured()) {
    for (const auto& e : v) collectParams(e, params, out);
  }
}

// Cache key: the previous step's key + this feature as written + the values of the
// parameters it uses. Changing one parameter changes the key of the first feature using
// it, and through the chain every feature after it.
// An imported file is part of the key, so changing it on disk rebuilds the import here: a
// referenced model (.cad.json, small) by its content; a STEP or other file (often tens of MB)
// by its size and modification time, which costs nothing to read.
std::string sourceStamp(const json& data) {
  const std::string file = data.value("file", std::string());
  if (file.empty()) return "";
  if (file.size() >= 9 && file.compare(file.size() - 9, 9, ".cad.json") == 0) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return "missing";
    std::stringstream ss;
    ss << in.rdbuf();
    return hashKey(ss.str());
  }
  std::error_code ec;
  const auto size = std::filesystem::file_size(file, ec);
  if (ec) return "missing";
  const auto time = std::filesystem::last_write_time(file, ec);
  if (ec) return "missing";
  return std::to_string(size) + " " + std::to_string(time.time_since_epoch().count());
}

std::string stepKey(const std::string& prev, const Feature& f, const Params& params) {
  json data = f.data;
  if (f.type == "import") data["source content"] = sourceStamp(f.data);
  data.erase("name");    // renaming a feature does not change its geometry
  data.erase("folder");  // nor does putting it in a tree folder (display only)
  std::string text = prev + "\n" + data.dump();
  std::set<std::string> used;
  collectParams(f.data, params, used);
  char buf[64];
  for (const auto& n : used) {
    std::snprintf(buf, sizeof buf, "%.17g", params.at(n));
    text += "\n" + n + "=" + buf;
  }
  return hashKey(text);
}

double msSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace

bool RebuildResult::ok() const {
  for (const auto& f : features) {
    if (f.status == "error") return false;
  }
  return true;
}

RebuildResult Engine::rebuild(const Document& in) {
  // Relative import paths are relative to the document's folder, not to wherever the process
  // runs: resolve them on a copy, which then builds like any other document.
  if (!in.baseDir.empty()) {
    Document resolved = in;
    resolved.baseDir.clear();
    for (Feature& f : resolved.features) {
      if (f.type != "import" || !f.data.contains("file") || !f.data["file"].is_string()) continue;
      const std::filesystem::path file(f.data["file"].get<std::string>());
      if (!file.empty() && file.is_relative())
        f.data["file"] = (std::filesystem::path(in.baseDir) / file).lexically_normal().generic_string();
    }
    return rebuild(resolved);
  }
  const Document& doc = in;
  auto t0 = std::chrono::steady_clock::now();
  done_ = 0;
  total_ = int(doc.features.size());
  RebuildResult res;
  res.parameters = resolveParameters(doc.parameters);
  for (const Part& p : doc.parts)
    if (!p.parameters.empty()) res.partParameters[p.id] = resolvePartParameters(doc.parameters, p.parameters, p.id);

  // Each part builds its own solid from its own features, with its own cache chain. Parts don't
  // depend on each other, so with setParallel they build at the same time, one kernel each.
  const std::string firstPart = doc.parts.empty() ? "" : doc.parts[0].id;
  std::map<std::string, State> states;
  std::map<std::string, std::string> keys;
  std::vector<std::string> partOrder;                // parts in the order they first appear
  std::map<std::string, std::vector<size_t>> byPart;  // part -> its feature indices, in order
  std::vector<bool> afterRollback(doc.features.size(), false);
  bool pastRollback = false;
  std::string skeleton;  // the skeleton part, whose sketches every part may build on
  for (const Part& p : doc.parts)
    if (p.skeleton) skeleton = p.id;
  std::map<std::string, std::string> partOf;  // feature -> its part
  for (size_t i = 0; i < doc.features.size(); ++i) {
    const Feature& f = doc.features[i];
    const std::string partId = f.part.empty() ? firstPart : f.part;
    if (!byPart.count(partId)) partOrder.push_back(partId);
    byPart[partId].push_back(i);
    partOf[f.id] = partId;
    afterRollback[i] = pastRollback;
    if (f.id == doc.rollback) pastRollback = true;
  }
  for (const auto& id : partOrder) {  // every entry exists before any thread starts
    states[id];
    keys[id];
  }
  std::vector<FeatureStatus> statuses(doc.features.size());

  struct PartOut {
    std::map<std::string, Step> next;
    std::map<std::string, State> before;
    std::map<std::string, Frame> frames;
    std::map<std::string, std::pair<Vec3, Vec3>> axes;
    int rebuilt = 0, reused = 0;
  };
  std::map<std::string, PartOut> outs;
  for (const auto& id : partOrder) outs[id];

  auto buildPart = [&](const std::string& partId, Kernel& kernel) {
    State& st = states.at(partId);
    std::string& key = keys.at(partId);
    PartOut& out = outs.at(partId);
    st.checkEach = checkEach_.count(partId) > 0;
    key = hashKey("cadengine v1 part " + partId + (st.checkEach ? " check each step" : ""));
    for (size_t i : byPart.at(partId)) {
      const Feature& f = doc.features[i];
      if (f.type == "fillet" || f.type == "chamfer" || f.type == "shell") out.before.emplace(f.id, st);
      FeatureStatus& fs = statuses[i];
      fs.id = f.id;
      fs.type = f.type;
      fs.name = f.name;
      fs.part = partId;
      if (afterRollback[i] || f.suppressed) {
        fs.status = "skipped";
        fs.message = afterRollback[i] ? "after the rollback point" : "suppressed";
        st.suppressed.insert(f.id);
        key = hashKey(key + "\nskip " + f.id);
        continue;
      }
      // A skeleton sketch used here joins this part's state; the skeleton's key goes into this
      // step's key, so a skeleton change rebuilds the parts that use it. (The skeleton is built
      // before every other part.)
      std::string skeletonKey;
      if (!skeleton.empty() && partId != skeleton) {
        for (const auto& ref : featureRefs(f.data)) {
          auto owner = partOf.find(ref);
          if (owner == partOf.end() || owner->second != skeleton) continue;
          const State& sk = states.at(skeleton);
          auto sketch = sk.sketches.find(ref);
          if (sketch != sk.sketches.end()) st.sketches[ref] = sketch->second;
          if (sk.failed.count(ref)) st.failed.insert(ref);
          if (sk.suppressed.count(ref)) st.suppressed.insert(ref);
          skeletonKey = keys.at(skeleton);
        }
      }
      key = stepKey(skeletonKey.empty() ? key : key + "\nskeleton " + skeletonKey, f, res.paramsFor(partId));
      auto hit = cache_.find(key);  // read only while parts build
      if (hit != cache_.end()) {
        st = hit->second.state;
        fs = hit->second.status;
        fs.name = f.name;  // the name is not part of the key
        fs.cached = true;
        fs.part = partId;
        fs.ms = 0;
        ++out.reused;
        out.next[key] = hit->second;
      } else if (cancel_ && cancel_->load()) {
        fs.status = "error";
        fs.message = "rebuild cancelled";
        fs.suggestion = "rebuild again";
        fs.part = partId;
        st.failed.insert(f.id);
      } else {
        auto t1 = std::chrono::steady_clock::now();
        State work = st;  // a failed feature must leave the previous body untouched
        try {
          for (const auto& ref : featureRefs(f.data)) {
            if (st.failed.count(ref)) throw FeatureError("depends on " + ref + ", which failed", "fix " + ref + " first");
            if (st.suppressed.count(ref)) {
              throw FeatureError("depends on " + ref + ", which is suppressed", "unsuppress " + ref + " or remove this feature");
            }
          }
          fs.warning = runFeature(kernel, f, res.paramsFor(partId), work);
          fs.status = "ok";
          st = std::move(work);
        } catch (const FeatureError& e) {
          fs.status = "error";
          fs.message = e.what();
          fs.suggestion = e.suggestion;
          fs.fix = e.fix;
        } catch (const KernelError& e) {
          fs.status = "error";
          fs.message = e.what();
        } catch (const std::exception& e) {
          fs.status = "error";
          fs.message = std::string("unexpected error: ") + e.what();
        }
        if (fs.status == "error") st.failed.insert(f.id);
        fs.ms = msSince(t1);
        ++out.rebuilt;
        out.next[key] = Step{st, fs};
      }
      if (progress_) progress_(++done_, total_);
      if (f.type == "sketch") {
        auto sketch = st.sketches.find(f.id);
        if (sketch != st.sketches.end()) out.frames[f.id] = sketch->second->profile.frame;
      }
      if (f.type == "plane" && st.planes.count(f.id)) out.frames[f.id] = st.planes.at(f.id);
      if ((f.type == "axis" || f.type == "point") && st.axes.count(f.id)) out.axes[f.id] = {st.axes.at(f.id).point, st.axes.at(f.id).dir};
      if (f.type == "coordinate_system")
        for (const char* s : {"/x", "/y", "/z"})
          if (st.axes.count(f.id + s)) out.axes[f.id + s] = {st.axes.at(f.id + s).point, st.axes.at(f.id + s).dir};
      if (f.type == "coordinate_system" && st.planes.count(f.id)) out.frames[f.id] = st.planes.at(f.id);
    }
  };

  // Parts are handed out to the threads one at a time, biggest first (by feature count, a
  // fair guess at the time it takes); the calling thread works too, on the engine's own kernel.
  std::vector<std::string> queue;
  if (byPart.count(skeleton)) buildPart(skeleton, kernel_);  // the others build on its sketches
  for (const auto& id : partOrder)
    if (id != skeleton) queue.push_back(id);
  const int threads = std::min<int>(threads_, int(queue.size()));
  if (threads <= 1 || !makeKernel_) {
    for (const auto& id : queue) buildPart(id, kernel_);
  } else {
    std::stable_sort(queue.begin(), queue.end(),
                     [&](const std::string& x, const std::string& y) { return byPart.at(x).size() > byPart.at(y).size(); });
    while (int(pool_.size()) < threads - 1) pool_.push_back(makeKernel_());
    std::atomic<size_t> nextPart{0};
    auto worker = [&](Kernel& kernel) {
      if (&kernel != &kernel_) kernel.prepareThread();
      for (size_t i; (i = nextPart++) < queue.size();) buildPart(queue[i], kernel);
    };
    std::vector<std::future<void>> running;
    for (int t = 0; t + 1 < threads; ++t) running.push_back(std::async(std::launch::async, worker, std::ref(*pool_[size_t(t)])));
    std::exception_ptr failure;
    try {
      worker(kernel_);
    } catch (...) {
      failure = std::current_exception();
    }
    for (auto& r : running) {
      try {
        r.get();
      } catch (...) {
        if (!failure) failure = std::current_exception();
      }
    }
    if (failure) std::rethrow_exception(failure);
  }

  std::map<std::string, Step> next;
  for (auto& [id, out] : outs) {
    next.insert(out.next.begin(), out.next.end());
    res.before.insert(out.before.begin(), out.before.end());
    res.sketchFrames.insert(out.frames.begin(), out.frames.end());
    res.refAxes.insert(out.axes.begin(), out.axes.end());
    res.rebuilt += out.rebuilt;
    res.reused += out.reused;
  }
  res.features = std::move(statuses);

  cache_ = std::move(next);  // keep only what the latest rebuild used

  // One geometry check per part whose body changed since it last passed (adds and cuts leave
  // it to here). If it fails, that part is built again checking every step, so the feature
  // that broke it gets the error, as if each step had been checked.
  std::set<std::string> checkedNow;
  bool again = false;
  for (const auto& [partId, st] : states) {
    const std::string& key = keys[partId];
    if (st.checkEach) {
      if (st.failed.empty()) checkEach_.erase(partId);  // fixed: back to one check per part
      continue;
    }
    if (!st.body || !st.unchecked) continue;
    if (checked_.count(key) || kernel_.isValid(st.body)) {
      checkedNow.insert(key);
    } else {
      checkEach_.insert(partId);
      again = true;
    }
  }
  checked_ = std::move(checkedNow);
  if (again) return rebuild(doc);
  // Instances share their source's built solid (and through place(), its display mesh).
  for (const Part& p : doc.parts) {
    if (p.instanceOf.empty()) continue;
    states[p.id] = states[p.instanceOf];
    keys[p.id] = hashKey(keys[p.instanceOf] + "\ninstance");
  }
  if (doc.parts.empty()) {
    res.body = states[""].body;
    res.faceOwner = states[""].faceOwner;
    res.faceLook = states[""].faceLook;
    res.faceLook.resize(res.faceOwner.size());
  } else {
    // Place each part (rotate about its own origin, then move) and put them side by side. A
    // part whose features and placement are unchanged reuses last rebuild's placed shape, so
    // it is the very same shape (a viewer keeps its display) and nothing is recomputed.
    std::vector<Shape> bodies;
    std::map<std::string, Placed> placedNow;
    for (const Part& p : doc.parts) {
      PartResult pr;
      pr.id = p.id;
      pr.name = p.name;
      pr.faceStart = int(res.faceOwner.size());
      pr.skeleton = p.skeleton;
      pr.in = p.in;
      pr.instanceOf = p.instanceOf;
      const State& st = states[p.id];
      pr.body = st.body;
      if (st.body) {
        // The part's own placement, then each parent's, up to the top level.
        struct Step {
          Vec3 axis{0, 0, 1};
          double angle = 0;
          Vec3 at{0, 0, 0};
        };
        std::vector<Step> steps;
        try {
          for (const Part* level = &p; level;) {
            const Params& pp = res.paramsFor(level->id);
            Step step;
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
        } catch (const std::exception& e) {
          pr.error = std::string("part ") + p.id + ": " + e.what();
          steps.clear();  // a bad placement leaves the part where it was built
        }
        std::string placement;
        for (const Step& s : steps) {
          char buf[200];
          std::snprintf(buf, sizeof buf, "\nplace %.17g %.17g %.17g %.17g %.17g %.17g %.17g", s.axis.x, s.axis.y, s.axis.z,
                        s.angle, s.at.x, s.at.y, s.at.z);
          placement += buf;
        }
        const std::string key = hashKey(keys[p.id] + placement);
        Placed placed;
        auto old = placed_.find(p.id);
        if (old != placed_.end() && old->second.key == key) {
          placed = old->second;
        } else {
          placed.key = key;
          placed.shape = st.body;
          for (const Step& s : steps) placed.shape = kernel_.place(placed.shape, s.axis, s.angle, s.at);
          placed.volume = kernel_.volume(placed.shape);
          placed.bounds = kernel_.bounds(placed.shape);
        }
        placedNow[p.id] = placed;
        bodies.push_back(placed.shape);
        res.faceOwner.insert(res.faceOwner.end(), st.faceOwner.begin(), st.faceOwner.end());
        res.faceLook.insert(res.faceLook.end(), st.faceLook.begin(), st.faceLook.end());
        res.faceLook.resize(res.faceOwner.size());
        pr.volume = placed.volume;
        pr.bounds = placed.bounds;
        pr.key = key;
        pr.shape = placed.shape;
      }
      if (st.body) {
        pr.geometryKey = keys[p.id];
        pr.rev = p.rev;
        pr.modified = !p.rev.empty() && p.revKey != pr.geometryKey;
      }
      pr.faceCount = int(res.faceOwner.size()) - pr.faceStart;
      res.parts.push_back(pr);
    }
    placed_ = std::move(placedNow);
    applyMates(doc, res, states, bodies);
    if (bodies.size() == 1) res.body = bodies[0];
    else if (!bodies.empty()) res.body = kernel_.compound(bodies);
  }
  res.ms = msSince(t0);
  return res;
}

// Assembly mates (SolidWorks), on the part that moves:
//   "mates": [{"type": "coincident" | "distance" | "concentric" | "angle" | "parallel" | "perpendicular",
//              "face": selector on this part, "to": {"part": id, "face": selector}, "distance": mm,
//              "angle": degrees}]
// The part slides so its face lies on the other part's face (coincident), distance away from it
// along that face's normal (distance), or so the two cylinders share an axis (concentric); angle
// mates turn it (about its face's center) until the two flat faces' normals are angle degrees apart
// (parallel = 0, perpendicular = 90). Mates are applied in order, parts in document order. A
// sub-assembly moves as one: every part in it follows.
void Engine::applyMates(const Document& doc, RebuildResult& res, std::map<std::string, State>& states, std::vector<Shape>& bodies) {
  size_t bodyIndex = 0;
  std::map<std::string, size_t> bodyOf;
  for (const PartResult& pr : res.parts)
    if (pr.shape) bodyOf[pr.id] = bodyIndex++;
  auto partResult = [&](const std::string& id) -> PartResult* {
    for (PartResult& pr : res.parts)
      if (pr.id == id) return &pr;
    return nullptr;
  };
  auto faceOf = [&](const std::string& partId, const json& sel, const Params& params) -> FaceInfo {
    PartResult* pr = partResult(partId);
    if (!pr || !pr->shape) throw FeatureError("mate: part \"" + partId + "\" has no solid");
    State st;
    st.body = pr->shape;
    st.faceOwner = states[partId].faceOwner;
    const std::vector<int> faces = selectFaces(kernel_, st, sel, params, nullptr);
    if (faces.empty()) throw FeatureError("mate: no face on \"" + partId + "\" matches " + sel.dump());
    return kernel_.faces(pr->shape).at(size_t(faces.front()));
  };
  for (const Part& p : doc.parts) {
    if (!p.placement.contains("mates") || !p.placement["mates"].is_array()) continue;
    PartResult* me = partResult(p.id);
    if (!me) continue;
    const Params& params = res.paramsFor(p.id);
    // The part and everything inside it (a sub-assembly moves as one).
    std::set<std::string> inside{p.id};
    for (bool grew = true; grew;) {
      grew = false;
      for (const Part& q : doc.parts)
        if (!q.in.empty() && inside.count(q.in) && inside.insert(q.id).second) grew = true;
    }
    try {
      for (const json& m : p.placement["mates"]) {
        const std::string type = m.value("type", "coincident");
        if (!m.contains("face") || !m.contains("to") || !m["to"].is_object()) throw FeatureError("a mate needs \"face\" and \"to\": {\"part\", \"face\"}");
        const std::string other = m["to"].value("part", "");
        if (other == p.id) throw FeatureError("a part cannot mate to itself");
        // A sub-assembly (no solid of its own) mates through one of its parts: "of": part id.
        const std::string mine = m.value("of", p.id);
        const FaceInfo a = faceOf(mine, m["face"], params), b = faceOf(other, m["to"]["face"], params);
        std::set<std::string> moving = inside;
        moving.insert(mine);
        auto apply = [&](const std::function<Shape(const Shape&)>& f) {
          for (const std::string& id : moving) {
            PartResult* c = partResult(id);
            if (!c || !c->shape) continue;
            c->shape = f(c->shape);
            c->bounds = kernel_.bounds(c->shape);
            bodies[bodyOf[id]] = c->shape;
          }
        };
        if (type == "angle" || type == "parallel" || type == "perpendicular") {
          if (a.kind != SurfaceKind::Plane || b.kind != SurfaceKind::Plane) throw FeatureError(type + " mates join two flat faces");
          const double want = type == "parallel" ? 0 : type == "perpendicular" ? 90 : evalValue(m.value("angle", json(90)), params, "mate angle");
          if (want < 0 || want > 180) throw FeatureError("mate angle must be 0 to 180 degrees");
          const double c = std::max(-1.0, std::min(1.0, dot(a.normal, b.normal)));
          const double now = std::acos(c) * 180 / 3.14159265358979323846;
          Vec3 axis = cross(a.normal, b.normal);
          if (dot(axis, axis) < 1e-12) {  // parallel now: turn about any line in the face
            if (std::abs(now - want) < 1e-9) continue;
            axis = std::abs(a.normal.z) < 0.9 ? cross(a.normal, Vec3{0, 0, 1}) : cross(a.normal, Vec3{1, 0, 0});
          }
          axis = normalized(axis);
          const double turn = now - want;  // turning about a x b brings a toward b
          if (std::abs(turn) < 1e-9) continue;
          apply([&](const Shape& s) { return kernel_.rotate(s, a.centroid, axis, turn); });
          continue;
        }
        Vec3 delta{0, 0, 0};
        if (type == "coincident" || type == "distance") {
          if (a.kind != SurfaceKind::Plane || b.kind != SurfaceKind::Plane) throw FeatureError(type + " mates join two flat faces");
          if (std::abs(dot(a.normal, b.normal)) < 0.999) throw FeatureError("the faces are not parallel: add a parallel or angle mate before this one");
          const double d = type == "distance" ? evalValue(m.value("distance", json(0)), params, "mate distance") : 0;
          const double s = dot(a.centroid - b.centroid, b.normal);
          delta = b.normal * (d - s);
        } else if (type == "concentric") {
          auto round = [](SurfaceKind k) { return k == SurfaceKind::Cylinder || k == SurfaceKind::Cone; };
          if (!round(a.kind) || !round(b.kind)) throw FeatureError("concentric mates join two round faces");
          if (std::abs(dot(a.axis, b.axis)) < 0.999) throw FeatureError("the axes are not parallel: add an angle mate between two flat faces first");
          const Vec3 v = b.center - a.center;
          delta = v - b.axis * dot(v, b.axis);
        } else {
          throw FeatureError("mate type must be coincident, distance, concentric, angle, parallel or perpendicular (got \"" + type + "\")");
        }
        if (dot(delta, delta) < 1e-18) continue;
        apply([&](const Shape& s) { return kernel_.translate(s, delta); });
      }
    } catch (const std::exception& e) {
      me->error = std::string("part ") + p.id + " mates: " + e.what();
    }
  }
}

std::string nextRevision(const std::string& rev) {
  if (rev.empty()) return "A";
  std::string next = rev;
  for (int i = int(next.size()) - 1; i >= 0; --i) {
    if (next[size_t(i)] < 'Z') {
      ++next[size_t(i)];
      return next;
    }
    next[size_t(i)] = 'A';
  }
  return "A" + next;  // Z -> AA, ZZ -> AAA
}

json releaseParts(const json& parts, const RebuildResult& result, std::vector<std::string>* changes) {
  json out = parts.is_array() ? parts : json::array();
  for (auto& p : out) {
    const std::string id = p.value("id", "");
    for (const PartResult& pr : result.parts) {
      if (pr.id != id || pr.geometryKey.empty()) continue;
      const std::string rev = p.value("rev", std::string());
      if (!rev.empty() && p.value("rev_key", std::string()) == pr.geometryKey) continue;  // unchanged
      const std::string next = nextRevision(rev);
      p["rev"] = next;
      p["rev_key"] = pr.geometryKey;
      if (changes) changes->push_back(p.value("name", id) + ": " + (rev.empty() ? "new" : rev) + " → " + next);
    }
  }
  return out;
}

}  // namespace cad
