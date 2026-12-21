#include "plateassembly.h"
#include <cmath>

namespace cad::fea {
namespace {
Vec3 orient(const Frame& f, Vec3 v) {
  return f.xdir * v.x + f.ydir * v.y + f.normal * v.z;
}
Vec3 localPoint(const Frame& f, Vec3 v) {
  Vec3 d = v - f.origin;
  return {dot(d, f.xdir), dot(d, f.ydir), dot(d, f.normal)};
}
}  // namespace

Plane placed(const Plane& local, const Frame& pose) {
  const auto& f = local.frame;
  return {{pose.origin + orient(pose, f.origin), orient(pose, f.xdir), orient(pose, f.ydir), orient(pose, f.normal)},
          local.thickness};
}

Study prepare(Kernel& kernel, const std::vector<PartResult>& parts, const json& doc, const std::string& id, double young,
              double poisson, double pitch) {
  Study study;
  study.part = id;
  Shape body;
  for (const auto& part : parts) {
    study.rest[part.id] = part.frame;
    if (part.id == id) body = part.body;
  }
  if (!body) throw std::invalid_argument("Select a solid part in an assembly");
  const auto mesh = kernel.mesh(body, 0.08);
  study.local = platePlane(mesh);
  const auto plane = placed(study.local, study.rest.at(id));
  // Prefer the actual attachment points. A concentric mate's picked point
  // identifies the rim of the bore in the part's local coordinates.
  std::vector<Point> mounts;
  std::map<std::string, std::vector<std::string>> links;
  for (const auto& p : doc.at("parts")) {
    if (!p.contains("mates")) continue;
    bool attached = false;
    std::string hinge;
    for (const auto& m : p.at("mates")) {
      if (m.value("suppressed", false) || !m.contains("to")) continue;
      const auto& to = m.at("to");
      auto type = m.value("type", "");
      if (type == "concentric" && !m.contains("of")) {
        if (to.value("part", "") == id)
          attached = true;
        else
          hinge = to.value("part", "");
      }
      if (type != "concentric" && type != "hinge" && type != "lock") continue;
      const json* side = nullptr;
      if (to.value("part", "") == id) side = &to;
      if (m.value("of", p.value("id", "")) == id) side = &m;
      if (!side || !side->contains("face")) continue;
      const auto& f = side->at("face");
      if (!f.contains("near")) continue;
      for (const auto& xyz : f.at("near"))
        if (xyz.is_array() && xyz.size() == 3 && xyz[0].is_number() && xyz[1].is_number() && xyz[2].is_number())
          mounts.push_back(study.local.project({xyz[0], xyz[1], xyz[2]}));
    }
    if (attached && !hinge.empty() && study.rest.count(hinge)) links[p.value("instance_of", p.value("id", ""))].push_back(hinge);
  }
  for (const auto& [_, group] : links)
    if (group.size() >= 2 && group.size() > study.linkedHinges.size()) study.linkedHinges = group;
  study.mounts = mounts.size();
  auto section = discretize(mesh, study.local, mounts, pitch);
  study.plate = std::make_unique<Plate>(std::move(section), young, poisson);
  // Only rigid solids crossing the mid-plane can be in-plane stops. Their
  // sections remain valid under translations and rotations in that plane.
  for (const auto& part : parts) {
    if (part.id == id || !part.shape) continue;
    const Vec3 center = (part.bounds[0] + part.bounds[1]) * 0.5;
    Vec3 n = plane.frame.normal;
    double half = dot(part.bounds[1] - part.bounds[0], Vec3{std::abs(n.x), std::abs(n.y), std::abs(n.z)}) * 0.5;
    if (std::abs(dot(center - plane.frame.origin, n)) >= half - 1e-5) continue;
    Stop cut = slice(kernel.mesh(part.shape, 0.08), plane);
    if (cut.edges.empty()) continue;
    Obstacle ob;
    ob.id = part.id;
    ob.enabled = part.fixed;
    for (const auto& p : doc.at("parts"))
      if (p.value("id", "") == part.id && p.contains("mates"))
        for (const auto& m : p.at("mates"))
          if (m.value("type", "") == "lock" && !m.value("suppressed", false) && m.contains("to")) {
            const auto base = m["to"].value("part", "");
            for (const auto& other : parts)
              if (other.id == base && other.fixed) ob.enabled = true;
          }
    for (auto [a, b] : cut.edges)
      ob.edges.push_back({localPoint(part.frame, plane.lift(a)), localPoint(part.frame, plane.lift(b))});
    study.obstacles.push_back(std::move(ob));
  }
  return study;
}

std::vector<Stop> Study::stops(const std::map<std::string, Frame>& poses) const {
  auto frame = [&](const std::string& key) -> const Frame& {
    auto it = poses.find(key);
    return it == poses.end() ? rest.at(key) : it->second;
  };
  auto plane = placed(local, frame(part));
  std::vector<Stop> out;
  for (const auto& ob : obstacles) {
    if (!ob.enabled) continue;
    const auto& f = frame(ob.id);
    auto world = [&](Vec3 p) { return f.origin + orient(f, p); };
    Stop stop;
    // The rasterized rim can protrude slightly into a close sliding fit.
    // This is a preview tolerance, not a physical gap in the CAD model.
    stop.clearance = 0.3 * plate->section().pitch;
    for (auto [a, b] : ob.edges) {
      Vec3 p = world(a), q = world(b);
      if (std::max(std::abs(dot(p - plane.frame.origin, plane.frame.normal)),
                   std::abs(dot(q - plane.frame.origin, plane.frame.normal))) > 0.01)
        throw std::invalid_argument("Contact left the plate plane. Reset or use in-plane motion.");
      stop.edges.push_back({plane.project(p), plane.project(q)});
    }
    out.push_back(std::move(stop));
  }
  return out;
}
}  // namespace cad::fea
