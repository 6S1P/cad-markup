// Motion sweep: see poses.h.
#include "poses.h"

#include <cmath>

namespace cad {

namespace {
double r(double v, double scale) { return std::round(v * scale) / scale + 0.0; }  // + 0.0: no -0
}  // namespace

PoseSweep sweepPoses(Engine& engine, Document doc, const std::string& parameter, double from, double to, int steps) {
  if (!doc.parameters.is_object() || !doc.parameters.contains(parameter))
    throw ParseError("no parameter \"" + parameter + "\" to drive (a shared parameter, in \"parameters\")");
  if (steps < 1) throw ParseError("a motion needs at least 1 step");
  PoseSweep sweep;
  sweep.parameter = parameter;
  engine.setFramesOnly(true);  // only the frames are kept: skip moving solids and the freedom analysis
  struct Restore {
    Engine& e;
    ~Restore() { e.setFramesOnly(false); }
  } restore{engine};
  for (int i = 0; i <= steps; ++i) {
    PoseSample s;
    s.value = from + (to - from) * i / steps;
    doc.parameters[parameter] = s.value;
    try {
      RebuildResult res = engine.rebuild(doc);
      for (const PartResult& p : res.parts) {
        s.frames[p.id] = p.frame;
        if (!p.error.empty() && s.error.empty()) s.error = p.error;
      }
      for (const MateStatus& m : res.mates)
        if (!m.ok && s.error.empty()) s.error = m.part + " mate " + std::to_string(m.index) + ": " + m.message;
      for (const FeatureStatus& f : res.features)
        if (f.status == "error" && s.error.empty()) s.error = f.id + ": " + f.message;
    } catch (const std::exception& e) {
      s.error = e.what();
    }
    s.ok = s.error.empty();
    sweep.samples.push_back(std::move(s));
  }
  return sweep;
}

json frameJson(const Frame& f) {
  // Positions to 1 µm; directions to 1e-6 (a 300 mm arm then lands within 0.3 µm).
  return json::array({r(f.origin.x, 1e3), r(f.origin.y, 1e3), r(f.origin.z, 1e3),
                      r(f.xdir.x, 1e6), r(f.xdir.y, 1e6), r(f.xdir.z, 1e6),
                      r(f.ydir.x, 1e6), r(f.ydir.y, 1e6), r(f.ydir.z, 1e6),
                      r(f.normal.x, 1e6), r(f.normal.y, 1e6), r(f.normal.z, 1e6)});
}

json posesJson(const PoseSweep& sweep) {
  json values = json::array(), ok = json::array(), errors = json::object(), frames = json::object();
  for (size_t i = 0; i < sweep.samples.size(); ++i) {
    const PoseSample& s = sweep.samples[i];
    values.push_back(s.value);
    ok.push_back(s.ok);
    if (!s.ok) errors[std::to_string(i)] = s.error;
    for (const auto& [id, f] : s.frames) {
      if (!frames.contains(id)) frames[id] = json::array();
      frames[id].push_back(frameJson(f));
    }
  }
  json j = {{"parameter", sweep.parameter}, {"values", values}, {"ok", ok}, {"frames", frames}};
  if (!errors.empty()) j["errors"] = errors;
  return j;
}

}  // namespace cad
