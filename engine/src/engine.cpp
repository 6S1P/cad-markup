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
  for (const Part& p : doc.parts)
    if (!p.parameters.empty()) res.partParameters[p.id] = resolvePartParameters(doc.parameters, p.parameters, p.id);

  // Each part builds its own solid from its own features, with its own cache chain.
  const std::string firstPart = doc.parts.empty() ? "" : doc.parts[0].id;
  std::map<std::string, State> states;
  std::map<std::string, std::string> keys;
  std::map<std::string, Step> next;
  bool pastRollback = false;
  std::string skeleton;  // the skeleton part, whose sketches every part may build on
  for (const Part& p : doc.parts)
    if (p.skeleton) skeleton = p.id;
  std::map<std::string, std::string> partOf;

  for (const Feature& f : doc.features) {
    const std::string partId = f.part.empty() ? firstPart : f.part;
    State& st = states[partId];
    std::string& key = keys[partId];
    if (key.empty()) key = hashKey("cadengine v1 part " + partId);
    partOf[f.id] = partId;
    // A skeleton sketch used here joins this part's state; its part key goes into this step's
    // key, so a skeleton change rebuilds the parts that use it.
    std::string skeletonKey;
    if (!skeleton.empty() && partId != skeleton) {
      for (const auto& ref : featureRefs(f.data)) {
        auto owner = partOf.find(ref);
        if (owner == partOf.end() || owner->second != skeleton) continue;
        const State& sk = states[skeleton];
        auto sketch = sk.sketches.find(ref);
        if (sketch != sk.sketches.end()) st.sketches[ref] = sketch->second;
        if (sk.failed.count(ref)) st.failed.insert(ref);
        if (sk.suppressed.count(ref)) st.suppressed.insert(ref);
        skeletonKey = keys[skeleton];
      }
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

    key = stepKey(skeletonKey.empty() ? key : key + "\nskeleton " + skeletonKey, f, res.paramsFor(partId));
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
        fs.warning = runFeature(kernel_, f, res.paramsFor(partId), work);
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
  if (doc.parts.empty()) {
    res.body = states[""].body;
    res.faceOwner = states[""].faceOwner;
    res.faceLook = states[""].faceLook;
    res.faceLook.resize(res.faceOwner.size());
  } else {
    // Place each part (rotate about its own origin, then move) and put them side by side.
    std::vector<Shape> bodies;
    for (const Part& p : doc.parts) {
      PartResult pr;
      pr.id = p.id;
      pr.name = p.name;
      pr.faceStart = int(res.faceOwner.size());
      pr.skeleton = p.skeleton;
      pr.in = p.in;
      const State& st = states[p.id];
      if (st.body) {
        Shape s = st.body;
        try {
          // The part's own placement, then each parent's, up to the top level.
          for (const Part* level = &p; level;) {
            const Params& pp = res.paramsFor(level->id);
            if (level->placement.contains("rotate")) {
              const json& r = level->placement["rotate"];
              if (!r.is_object()) throw FeatureError("\"rotate\" must be {\"axis\": \"z\", \"angle\": degrees}");
              Vec3 axis{0, 0, 1};
              if (r.contains("axis")) {
                const json& a = r["axis"];
                if (a == "x") axis = {1, 0, 0};
                else if (a == "y") axis = {0, 1, 0};
                else if (a == "z") axis = {0, 0, 1};
                else if (a.is_array() && a.size() == 3)
                  axis = {evalValue(a[0], pp, "axis"), evalValue(a[1], pp, "axis"), evalValue(a[2], pp, "axis")};
                else throw FeatureError("rotate \"axis\" must be \"x\", \"y\", \"z\" or [x, y, z]");
              }
              double angle = r.contains("angle") ? evalValue(r["angle"], pp, "rotate angle") : 0;
              if (angle != 0) s = kernel_.rotate(s, {0, 0, 0}, axis, angle);
            }
            if (level->placement.contains("at")) {
              const json& a = level->placement["at"];
              if (!a.is_array() || a.size() != 3) throw FeatureError("\"at\" must be [x, y, z]");
              Vec3 at{evalValue(a[0], pp, "at"), evalValue(a[1], pp, "at"), evalValue(a[2], pp, "at")};
              if (dot(at, at) > 0) s = kernel_.translate(s, at);
            }

            const Part* parent = nullptr;
            for (const Part& q : doc.parts)
              if (q.id == level->in) parent = &q;
            level = parent;
          }
        } catch (const std::exception& e) {
          pr.error = std::string("part ") + p.id + ": " + e.what();
        }
        bodies.push_back(s);
        res.faceOwner.insert(res.faceOwner.end(), st.faceOwner.begin(), st.faceOwner.end());
        res.faceLook.insert(res.faceLook.end(), st.faceLook.begin(), st.faceLook.end());
        res.faceLook.resize(res.faceOwner.size());
        pr.volume = kernel_.volume(s);
        pr.shape = s;
      }
      pr.faceCount = int(res.faceOwner.size()) - pr.faceStart;
      res.parts.push_back(pr);
    }
    if (bodies.size() == 1) res.body = bodies[0];
    else if (!bodies.empty()) res.body = kernel_.compound(bodies);
  }
  res.ms = msSince(t0);
  return res;
}

}  // namespace cad
