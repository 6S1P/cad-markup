#include "engine.h"

#include <chrono>
#include <cstdio>
#include <set>

#include "expr.h"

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
std::string stepKey(const std::string& prev, const Feature& f, const Params& params) {
  json data = f.data;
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

RebuildResult Engine::rebuild(const Document& doc) {
  auto t0 = std::chrono::steady_clock::now();
  RebuildResult res;
  res.parameters = resolveParameters(doc.parameters);

  // Each part builds its own solid from its own features, with its own cache chain.
  const std::string firstPart = doc.parts.empty() ? "" : doc.parts[0].id;
  std::map<std::string, State> states;
  std::map<std::string, std::string> keys;
  std::map<std::string, Step> next;
  bool pastRollback = false;

  for (const Feature& f : doc.features) {
    const std::string partId = f.part.empty() ? firstPart : f.part;
    State& st = states[partId];
    std::string& key = keys[partId];
    if (key.empty()) {
      st.checkEach = checkEach_.count(partId) > 0;
      key = hashKey("cadengine v1 part " + partId + (st.checkEach ? " check each step" : ""));
    }
    if (f.type == "fillet" || f.type == "chamfer" || f.type == "shell") res.before.emplace(f.id, st);
    FeatureStatus fs;
    fs.id = f.id;
    fs.type = f.type;
    fs.name = f.name;
    fs.part = partId;
    if (pastRollback || f.suppressed) {
      fs.status = "skipped";
      fs.message = pastRollback ? "after the rollback point" : "suppressed";
      st.suppressed.insert(f.id);
      key = hashKey(key + "\nskip " + f.id);
      res.features.push_back(fs);
      if (f.id == doc.rollback) pastRollback = true;
      continue;
    }

    key = stepKey(key, f, res.parameters);
    auto hit = cache_.find(key);
    if (hit != cache_.end()) {
      st = hit->second.state;
      fs = hit->second.status;
      fs.name = f.name;  // the name is not part of the key
      fs.cached = true;
      fs.part = partId;
      fs.ms = 0;
      ++res.reused;
      next[key] = hit->second;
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
        fs.warning = runFeature(kernel_, f, res.parameters, work);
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
      ++res.rebuilt;
      next[key] = Step{st, fs};
    }
    res.features.push_back(fs);
    if (f.type == "sketch") {
      auto sketch = st.sketches.find(f.id);
      if (sketch != st.sketches.end()) res.sketchFrames[f.id] = sketch->second->profile.frame;
    }
    if (f.id == doc.rollback) pastRollback = true;
  }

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
      const State& st = states[p.id];
      if (st.body) {
        Vec3 axis{0, 0, 1}, at{0, 0, 0};
        double angle = 0;
        try {
          if (p.placement.contains("rotate")) {
            const json& r = p.placement["rotate"];
            if (!r.is_object()) throw FeatureError("\"rotate\" must be {\"axis\": \"z\", \"angle\": degrees}");
            if (r.contains("axis")) {
              const json& a = r["axis"];
              if (a == "x") axis = {1, 0, 0};
              else if (a == "y") axis = {0, 1, 0};
              else if (a == "z") axis = {0, 0, 1};
              else if (a.is_array() && a.size() == 3)
                axis = {evalValue(a[0], res.parameters, "axis"), evalValue(a[1], res.parameters, "axis"), evalValue(a[2], res.parameters, "axis")};
              else throw FeatureError("rotate \"axis\" must be \"x\", \"y\", \"z\" or [x, y, z]");
            }
            angle = r.contains("angle") ? evalValue(r["angle"], res.parameters, "rotate angle") : 0;
          }
          if (p.placement.contains("at")) {
            const json& a = p.placement["at"];
            if (!a.is_array() || a.size() != 3) throw FeatureError("\"at\" must be [x, y, z]");
            at = {evalValue(a[0], res.parameters, "at"), evalValue(a[1], res.parameters, "at"), evalValue(a[2], res.parameters, "at")};
          }
        } catch (const std::exception& e) {
          pr.error = std::string("part ") + p.id + ": " + e.what();
          angle = 0;  // a bad placement leaves the part where it was built
          at = {0, 0, 0};
          axis = {0, 0, 1};
        }
        char placement[200];
        std::snprintf(placement, sizeof placement, "\nplace %.17g %.17g %.17g %.17g %.17g %.17g %.17g", axis.x, axis.y, axis.z,
                      angle, at.x, at.y, at.z);
        const std::string key = hashKey(keys[p.id] + placement);
        Placed placed;
        auto old = placed_.find(p.id);
        if (old != placed_.end() && old->second.key == key) {
          placed = old->second;
        } else {
          placed.key = key;
          placed.shape = (angle == 0 && dot(at, at) == 0) ? st.body : kernel_.place(st.body, axis, angle, at);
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
