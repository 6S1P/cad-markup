// cadengine CLI: rebuild a .cad.json model, print a JSON report, optionally export.
//   cadengine model.cad.json [--step out.step] [--stl out.stl] [--mesh out.json] [--step-cache dir]
// Exit code: 0 = all features ok, 1 = some feature failed, 2 = the file could not be used.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#include "engine.h"
#include "flex.h"
#include "kernel.h"
#include "lint.h"
#include "model.h"

using namespace cad;

namespace {

int usage() {
  std::cerr << "usage: cadengine model.cad.json [--step out.step] [--stl out.stl] [--mesh out.json] [--step-cache dir] [--flex] [--flex-range name=low:high]...\n";
  return 2;
}

double msSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

double round3(double v) { return std::round(v * 1000) / 1000 + 0.0; }  // + 0.0 turns -0 into 0

std::string stem(const std::string& path) {
  std::string base = path.substr(path.find_last_of("/\\") + 1);
  for (const char* ext : {".cad.json", ".json"}) {
    std::string e = ext;
    if (base.size() > e.size() && base.compare(base.size() - e.size(), e.size(), e) == 0) {
      return base.substr(0, base.size() - e.size());
    }
  }
  return base;
}

// Mesh for viewers: per-face index ranges plus the feature that owns each face, so a
// click on a triangle maps to a face and then to the feature to edit.
json meshJson(const Mesh& m, const std::vector<std::string>& owner, const std::vector<FaceLookPtr>& looks) {
  json j;
  j["positions"] = m.positions;
  j["normals"] = m.normals;
  j["indices"] = m.indices;
  json faces = json::array();
  for (size_t i = 0; i < m.faceRanges.size(); ++i) {
    json face = {{"start", m.faceRanges[i][0]}, {"count", m.faceRanges[i][1]}, {"feature", i < owner.size() ? owner[i] : ""}};
    const FaceLook* look = i < looks.size() ? looks[i].get() : nullptr;
    if (look && look->colored) face["color"] = {look->r, look->g, look->b};
    if (look && !look->component.empty()) face["component"] = look->component;
    faces.push_back(face);
  }
  j["faces"] = faces;
  return j;
}

}  // namespace

int main(int argc, char** argv) {
  std::string input, stepOut, stlOut, meshOut, stepCache, threadsArg;
  bool flex = false;
  std::map<std::string, std::pair<double, double>> flexRanges;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto value = [&](std::string& out) {
      if (i + 1 >= argc) return false;
      out = argv[++i];
      return true;
    };
    if (a == "--step") { if (!value(stepOut)) return usage(); }
    else if (a == "--stl") { if (!value(stlOut)) return usage(); }
    else if (a == "--mesh") { if (!value(meshOut)) return usage(); }
    else if (a == "--flex") flex = true;
    else if (a == "--flex-range") {
      std::string r;
      if (!value(r)) return usage();
      const size_t eq = r.find('='), colon = r.find(':', eq == std::string::npos ? 0 : eq);
      if (eq == std::string::npos || colon == std::string::npos) return usage();
      try {
        flexRanges[r.substr(0, eq)] = {std::stod(r.substr(eq + 1, colon - eq - 1)), std::stod(r.substr(colon + 1))};
      } catch (const std::exception&) {
        return usage();
      }
      flex = true;
    }
    else if (a == "--step-cache") { if (!value(stepCache)) return usage(); }
    else if (a == "--threads") { if (!value(threadsArg)) return usage(); }
    else if (a == "-h" || a == "--help") { usage(); return 0; }
    else if (!a.empty() && a[0] == '-') return usage();
    else if (input.empty()) input = a;
    else return usage();
  }
  if (input.empty()) return usage();

  json report;
  auto t0 = std::chrono::steady_clock::now();
  try {
    Document doc = loadDocument(input);
    double parseMs = msSince(t0);
    auto kernel = makeOcctKernel();
    kernel->setStepCache(stepCache);
    Engine engine(*kernel);
    // Parts build in parallel (default: up to 4 threads; --threads 1 builds them one by one).
    const int threads = threadsArg.empty() ? std::min(4, std::max(1, int(std::thread::hardware_concurrency()))) : std::max(1, std::atoi(threadsArg.c_str()));
    engine.setParallel([stepCache] { auto k = makeOcctKernel(); k->setStepCache(stepCache); return k; }, threads);
    RebuildResult res = engine.rebuild(doc);

    report["ok"] = res.ok();
    report["kernel"] = kernel->name();
    json feats = json::array();
    for (const auto& f : res.features) {
      json j = {{"id", f.id}, {"type", f.type}, {"name", f.name}, {"status", f.status}};
      if (!f.message.empty()) j["message"] = f.message;
      if (!f.suggestion.empty()) j["suggestion"] = f.suggestion;
      if (!f.warning.empty()) j["warning"] = f.warning;
      j["ms"] = round3(f.ms);
      feats.push_back(j);
    }
    report["features"] = feats;
    report["parameters"] = res.parameters;
    json lint = json::array();
    for (const auto& i : lintDocument(doc)) lint.push_back({{"feature", i.feature}, {"severity", i.severity}, {"rule", i.rule}, {"message", i.message}});
    if (!lint.empty()) report["lint"] = lint;
    if (!res.parts.empty()) {
      json parts = json::array();
      for (const auto& p : res.parts) {
        json j = {{"id", p.id}, {"name", p.name}, {"volume", round3(p.volume)}, {"faces", p.faceCount}};
        if (p.skeleton) j["skeleton"] = true;
        if (!p.in.empty()) j["in"] = p.in;
        if (!p.rev.empty()) j["rev"] = p.rev;
        if (p.modified) j["modified"] = true;
        if (!p.instanceOf.empty()) j["instance_of"] = p.instanceOf;
        if (!p.error.empty()) j["error"] = p.error;
        if (p.fixed) j["fixed"] = true;
        if (p.dof >= 0) {
          j["dof"] = p.dof;
          j["motion"] = p.motion;
        }
        // Where the part's own datum ended up (placement, then mates), so scripts can check motion.
        auto v3 = [](const Vec3& v) { return json::array({round3(v.x), round3(v.y), round3(v.z)}); };
        j["frame"] = {{"origin", v3(p.frame.origin)}, {"x", v3(p.frame.xdir)}, {"y", v3(p.frame.ydir)}, {"z", v3(p.frame.normal)}};
        parts.push_back(j);
      }
      report["parts"] = parts;
      if (!res.mates.empty()) {
        json mates = json::array();
        for (const auto& m : res.mates) {
          json j = {{"part", m.part}, {"index", m.index}, {"type", m.type}, {"ok", m.ok}};
          if (!m.message.empty()) j["message"] = m.message;
          mates.push_back(j);
        }
        report["mates"] = mates;
      }
    }
    if (res.body) {
      auto b = kernel->bounds(res.body);
      report["volume"] = round3(kernel->volume(res.body));
      report["bbox"] = {{"min", {round3(b[0].x), round3(b[0].y), round3(b[0].z)}},
                        {"max", {round3(b[1].x), round3(b[1].y), round3(b[1].z)}}};
      report["faces"] = kernel->faces(res.body).size();
      report["solids"] = kernel->solidCount(res.body);
      report["valid"] = kernel->isValid(res.body);
    } else {
      report["volume"] = 0;
      report["faces"] = 0;
    }
    report["cache"] = {{"rebuilt", res.rebuilt}, {"reused", res.reused}};
    if (flex) report["flex"] = flexJson(flexTest(*kernel, doc, flexRanges));

    auto t1 = std::chrono::steady_clock::now();
    json outputs = json::object();
    if (!stepOut.empty() || !stlOut.empty() || !meshOut.empty()) {
      if (!res.body) throw KernelError("nothing to export: the model has no solid");
      if (!stepOut.empty()) { kernel->writeStep(res.body, stepOut, stem(input)); outputs["step"] = stepOut; }
      if (!stlOut.empty()) { kernel->writeStl(res.body, stlOut, 0.05); outputs["stl"] = stlOut; }
      if (!meshOut.empty()) {
        std::ofstream out(meshOut, std::ios::binary);
        if (!out) throw KernelError("cannot write " + meshOut);
        out << meshJson(kernel->mesh(res.body, 0.05), res.faceOwner, res.faceLook).dump();
        outputs["mesh"] = meshOut;
      }
    }
    report["outputs"] = outputs;
    report["timings"] = {{"parse_ms", round3(parseMs)}, {"rebuild_ms", round3(res.ms)}, {"mates_ms", round3(res.mateMs)},
                         {"export_ms", round3(msSince(t1))}, {"total_ms", round3(msSince(t0))}};
    std::cout << report.dump(2) << "\n";
    return res.ok() ? 0 : 1;
  } catch (const std::exception& e) {
    json err = {{"ok", false}, {"error", e.what()}};
    std::cout << err.dump(2) << "\n";
    return 2;
  }
}
