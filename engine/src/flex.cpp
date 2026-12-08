#include "flex.h"

#include <algorithm>
#include <cmath>
#include <set>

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
  return out;
}

}  // namespace

bool FlexReport::ok() const {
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
  report.nominalFailed = failedOf(nominal);
  report.nominalOverlaps = partOverlaps(kernel, nominal);
  std::set<std::string> failedBefore;
  for (const auto& f : report.nominalFailed) failedBefore.insert(f.id);

  if (ranges.empty()) {
    for (auto it = doc.parameters.begin(); it != doc.parameters.end(); ++it) {
      if (!it.value().is_number()) continue;
      const double v = it.value().get<double>();
      if (v == 0) continue;
      ranges[it.key()] = {v * 0.8, v * 1.2};
    }
  }
  for (const auto& [name, range] : ranges) {
    if (!doc.parameters.contains(name)) throw ParseError("flex: there is no parameter \"" + name + "\"");
    for (double value : {range.first, range.second}) {
      FlexCase c;
      c.parameter = name;
      c.value = value;
      Document flexed = doc;
      flexed.parameters[name] = value;
      try {
        const RebuildResult r = engine.rebuild(flexed);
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
    if (!c.error.empty()) j["error"] = c.error;
    cases.push_back(j);
  }
  return {{"ok", r.ok()}, {"nominal_failed", features(r.nominalFailed)}, {"nominal_overlaps", overlaps(r.nominalOverlaps)},
          {"cases", cases}};
}

}  // namespace cad
