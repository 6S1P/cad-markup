#include <functional>
#include "engine.h"
#include "referencecache.h"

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
std::string stampTree(const json& data, int depth, std::map<std::string,std::string>& stamps) {
  const std::string file = data.value("file", std::string());
  if (file.empty()) return "";
  if (stamps.count(file)) return stamps.at(file);
  stamps[file]="cycle";
  if (file.size() >= 9 && file.compare(file.size() - 9, 9, ".cad.json") == 0) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return "missing";
    std::stringstream ss;
    ss << in.rdbuf();
    const auto contents = ss.str();
    auto stamp = hashKey(contents);
    if (depth >= 8) return stamp;
    // A nested edit can change a referenced assembly without touching its root.
    auto src = json::parse(contents, nullptr, false);
    if (src.is_object() && src.contains("features") && src["features"].is_array()) {
      for (const auto& f : src["features"]) {
        if (!f.is_object() || !f.contains("file") || !f["file"].is_string()) continue;
        const auto child = std::filesystem::path(file).parent_path() / f["file"].get<std::string>();
        stamp += "\n" + stampTree({{"file", child.lexically_normal().generic_string()}}, depth + 1,stamps);
      }
    }
    return stamps[file]=hashKey(stamp);
  }
  std::error_code ec;
  const auto size = std::filesystem::file_size(file, ec);
  if (ec) return "missing";
  const auto time = std::filesystem::last_write_time(file, ec);
  if (ec) return "missing";
  return stamps[file]=std::to_string(size) + " " + std::to_string(time.time_since_epoch().count());
}

std::string sourceStamp(const json& data) {
  std::map<std::string,std::string> stamps;
  return stampTree(data,0,stamps);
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

std::string referenceKey(const Feature& f) {
  return hashKey(json::array({f.data.at("file"),sourceStamp(f.data),f.data.value("source_part",""),
                              f.data.value("source_rollback","")}).dump());
}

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
      if (f.type == "hole" && fs.status == "ok") out.frames[f.id] = st.drillFrame;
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
        std::vector<PlaceStep> steps;
        try {
          steps = placementChain(doc, res, p);
        } catch (const std::exception& e) {
          pr.error = std::string("part ") + p.id + ": " + e.what();
          steps.clear();  // a bad placement leaves the part where it was built
        }
        std::string placement;
        for (const PlaceStep& s : steps) {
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
          for (const PlaceStep& s : steps) placed.shape = kernel_.place(placed.shape, s.axis, s.angle, s.at);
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
    const auto mateStart = std::chrono::steady_clock::now();
    applyMates(doc, res, states, bodies);
    res.mateMs = msSince(mateStart);
    if (bodies.size() == 1) res.body = bodies[0];
    else if (!bodies.empty()) res.body = kernel_.compound(bodies);
  }
  res.ms = msSince(t0);
  return res;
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
