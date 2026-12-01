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
  data.erase("name");  // renaming a feature does not change its geometry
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

  State st;
  std::string key = hashKey("cadengine v1");
  std::map<std::string, Step> next;
  bool pastRollback = false;

  for (const Feature& f : doc.features) {
    FeatureStatus fs;
    fs.id = f.id;
    fs.type = f.type;
    fs.name = f.name;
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
    if (f.id == doc.rollback) pastRollback = true;
  }

  cache_ = std::move(next);  // keep only what the latest rebuild used
  res.body = st.body;
  res.faceOwner = st.faceOwner;
  res.ms = msSince(t0);
  return res;
}

}  // namespace cad
