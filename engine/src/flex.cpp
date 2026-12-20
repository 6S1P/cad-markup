#include "flex.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <cmath>
#include "features.h"

namespace cad {
namespace {

bool boxesMeet(const std::array<Vec3, 2>& a, const std::array<Vec3, 2>& b) {
  const double e = 1e-6;
  return a[0].x <= b[1].x + e && b[0].x <= a[1].x + e && a[0].y <= b[1].y + e && b[0].y <= a[1].y + e &&
         a[0].z <= b[1].z + e && b[0].z <= a[1].z + e;
}

std::vector<FeatureStatus> failedOf(const RebuildResult& r) {
  std::vector<FeatureStatus> out;
  for (const auto& f : r.features)
    if (f.status == "error") out.push_back(f);
  for (const auto& p : r.parts) if (!p.error.empty()) {
    FeatureStatus error;
    error.id = p.id;
    error.name = p.name;
    error.status = "error";
    error.message = p.error;
    out.push_back(error);
  }
  return out;
}

bool passed(const json& checks) {
  for (const auto& c : checks) if (!c.at("ok").get<bool>()) return false;
  return true;
}

}  // namespace

json designChecks(Kernel& k, const Document& doc, const RebuildResult& r) {
  json results = json::array();
  for (const auto& check : doc.design.value("checks", json::array())) {
    json result = {{"ok", false}};
    try {
      const std::string id = check.at("feature"), metric = check.at("measure");
      result["feature"] = id;
      result["measure"] = metric;
      result["name"] = check.value("name", metric);
      const auto status = std::find_if(r.features.begin(), r.features.end(), [&](const auto& f){return f.id == id;});
      if (status == r.features.end() || status->status != "ok") throw ParseError("feature unavailable");
      const auto& params = r.paramsFor(status->part);
      Shape shape = r.body;
      int start = 0;
      for (const auto& p : r.parts) if (p.id == status->part) {
        shape = p.shape;
        start = p.faceStart;
      }
      if (!shape) throw ParseError("no body");
      double value = 0;
      if (metric == "solids") value = k.solidCount(shape);
      else if (metric == "volume") value = k.volume(shape);
      else if (metric == "width" || metric == "height" || metric == "depth") {
        const auto bounds = k.bounds(shape);
        const auto d = bounds[1] - bounds[0];
        value = metric == "width" ? d.x : metric == "height" ? d.z : d.y;
      } else {
        std::vector<FaceInfo> cylinders;
        const auto& faces = k.faces(shape);
        for (size_t i = 0; i < faces.size(); ++i)
          if (faces[i].kind == SurfaceKind::Cylinder && r.faceOwner.at(start+i) == id)
            cylinders.push_back(faces[i]);
        if (cylinders.empty()) throw ParseError("no surviving cylindrical faces");
        if (metric == "cylinders") value = double(cylinders.size());
        else if (metric == "diameter") {
          value = 2*cylinders.front().radius;
          for (const auto& f : cylinders)
            if (std::abs(2*f.radius-value)>1e-6) throw ParseError("ambiguous diameters");
        } else if (metric == "pitch" && cylinders.size()==2) {
          const auto& a = cylinders[0];
          if (std::abs(dot(a.axis,cylinders[1].axis)) < 0.999999) throw ParseError("axes not parallel");
          Vec3 d = cross(a.axis, a.center-cylinders[1].center);
          value = std::sqrt(dot(d,d));
        } else if (metric=="center_x" || metric=="center_y") {
          for (const auto& f : cylinders) {
            if (std::abs(f.axis.z)<0.999999) throw ParseError("requires Z-aligned cylinders");
            value += (metric=="center_x" ? f.center.x : f.center.y) / cylinders.size();
          }
        } else throw ParseError("unsupported measure or ambiguous geometry");
      }
      result["actual"] = value;
      const double tol = evalValue(check.value("tolerance",json(0.001)),params,"tolerance");
      if (tol < 0) throw ParseError("negative tolerance");
      bool ok = true, tested = false;
      for (std::string key : {"equals","min","max"}) if (check.contains(key)) {
        double target = evalValue(check[key],params,key);
        result[key] = target;
        tested = true;
        if ((key!="max" && value < target-tol) || (key!="min" && value > target+tol)) ok = false;
      }
      if (!tested) throw ParseError("declare equals, min or max");
      result["ok"] = ok;
    } catch (const std::exception& e) { result["error"] = e.what(); }
    results.push_back(result);
  }
  return results;
}

bool FlexReport::ok() const {
  if (!nominalFailed.empty() || !passed(checks)) return false;
  for (const auto& c : cases)
    if (!c.ok()) return false;
  return true;
}

std::vector<FlexOverlap> partOverlaps(Kernel& kernel, const RebuildResult& result) {
  std::vector<FlexOverlap> out;
  for (size_t i = 0; i < result.parts.size(); ++i) {
    const PartResult& a = result.parts[i];
    if (!a.shape || a.skeleton) continue;
    for (size_t j = i + 1; j < result.parts.size(); ++j) {
      const PartResult& b = result.parts[j];
      if (!b.shape || b.skeleton || !boxesMeet(kernel.bounds(a.shape), kernel.bounds(b.shape))) continue;
      double shared = 0;
      try {
        shared = a.volume - kernel.volume(kernel.boolean(a.shape, b.shape, Kernel::Bool::Cut).shape);
      } catch (const std::exception&) {
        continue;  // the kernel cannot tell: not reported
      }
      if (shared > 1e-3) out.push_back({a.id, b.id, shared});
    }
  }
  return out;
}

FlexReport flexTest(Kernel& kernel, const Document& doc, std::map<std::string, std::pair<double, double>> ranges) {
  FlexReport report;
  Engine engine(kernel);  // one engine: steps a parameter does not touch are reused
  const RebuildResult nominal = engine.rebuild(doc);
  report.checks = designChecks(kernel,doc,nominal);
  report.nominalFailed = failedOf(nominal);
  report.nominalOverlaps = partOverlaps(kernel, nominal);
  std::set<std::string> failedBefore;
  for (const auto& f : report.nominalFailed) failedBefore.insert(f.id);

  const json settings = doc.design.value("parameters", json::object());
  std::map<std::string,std::pair<int,std::string>> drivers;
  std::set<std::string> counts;
  for (const auto& f : doc.features)
    for (const char* key : {"count","count2"}) if (f.data.contains(key) && f.data[key].is_string()) {
      const std::string n = f.data[key];
      const std::string part = f.part.empty() && !doc.parts.empty() ? doc.parts.front().id : f.part;
      counts.insert(doc.parameters.contains(n) ? n : part+"."+n);
    }
  const auto patternCounts=counts;
  const bool automatic = ranges.empty();
  auto collect = [&](const json& params, int part) {
    for (auto it=params.begin(); it!=params.end(); ++it) {
      if (!it.value().is_number()) continue;
      const std::string name = part<0 ? it.key() : doc.parts[part].id+"."+it.key();
      drivers[name] = {part,it.key()};
      const auto info = settings.value(name,json::object());
      if (info.value("integer",false)) counts.insert(name);
      if (!automatic || info.value("fixed",false)) continue;
      const double v = it.value().get<double>();
      if (info.contains("range")) ranges[name] = {info["range"][0],info["range"][1]};
      else if (patternCounts.count(name)) ranges[name] = {std::max(2.,v-1),v+1};
      else if (counts.count(name)) ranges[name] = {v-1,v+1};
      else if (v!=0) ranges[name] = {v-std::abs(v)*0.2,v+std::abs(v)*0.2};
    }
  };
  collect(doc.parameters,-1);
  for (int i=0;i<int(doc.parts.size());++i) collect(doc.parts[i].parameters,i);
  for (const auto& [name, range] : ranges) {
    if (!drivers.count(name)) throw ParseError("flex: no independent numeric parameter "+name);
    if (range.first>range.second || !std::isfinite(range.first) || !std::isfinite(range.second))
      throw ParseError("flex: invalid range for "+name);
    const auto& [index,key] = drivers.at(name);
    for (double value : {range.first, range.second}) {
      FlexCase c;
      c.parameter = name;
      c.value = value;
      Document flexed = doc;
      if (counts.count(name) && std::round(value)!=value) throw ParseError("flex: integer required for "+name);
      (index<0 ? flexed.parameters : flexed.parts[index].parameters)[key] = value;
      try {
        const RebuildResult r = engine.rebuild(flexed);
        c.checks = designChecks(kernel,flexed,r);
        if (!passed(c.checks)) c.error = "functional check failed";
        if (r.body && !kernel.isValid(r.body)) c.error = "invalid solid";
        for (const auto& f : failedOf(r))
          if (!failedBefore.count(f.id)) c.failed.push_back(f);
        for (const auto& o : partOverlaps(kernel, r)) {
          double before = 0;
          for (const auto& n : report.nominalOverlaps)
            if (n.a == o.a && n.b == o.b) before = n.volume;
          if (o.volume > before * 1.01 + 1e-3) c.overlaps.push_back(o);
        }
      } catch (const std::exception& e) {
        c.error = e.what();
      }
      report.cases.push_back(std::move(c));
    }
  }
  return report;
}

json flexJson(const FlexReport& r) {
  auto features = [](const std::vector<FeatureStatus>& list) {
    json out = json::array();
    for (const auto& f : list) out.push_back({{"id", f.id}, {"name", f.name}, {"message", f.message}});
    return out;
  };
  auto overlaps = [](const std::vector<FlexOverlap>& list) {
    json out = json::array();
    for (const auto& o : list) out.push_back({{"a", o.a}, {"b", o.b}, {"volume", std::round(o.volume * 1000) / 1000}});
    return out;
  };
  json cases = json::array();
  for (const auto& c : r.cases) {
    json j = {{"parameter", c.parameter}, {"value", std::round(c.value * 1e6) / 1e6}, {"ok", c.ok()}};
    if (!c.failed.empty()) j["failed"] = features(c.failed);
    if (!c.overlaps.empty()) j["overlaps"] = overlaps(c.overlaps);
    if (!c.checks.empty()) j["checks"] = c.checks;
    if (!c.error.empty()) j["error"] = c.error;
    cases.push_back(j);
  }
  return {{"ok", r.ok()}, {"checks",r.checks}, {"nominal_failed", features(r.nominalFailed)}, {"nominal_overlaps", overlaps(r.nominalOverlaps)},
          {"cases", cases}};
}

}  // namespace cad
