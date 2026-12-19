#pragma once
#include "engine.h"
#include "platefea.h"

namespace cad::fea {

Plane placed(const Plane& local, const Frame& pose);
struct Obstacle {
  std::string id;
  bool enabled = false;
  std::vector<std::array<Vec3, 2>> edges;  // section in the rigid body's own frame
};

struct Study {
  std::string part;
  Plane local;
  std::map<std::string, Frame> rest;
  std::vector<Obstacle> obstacles;
  std::vector<std::string> linkedHinges;
  std::unique_ptr<Plate> plate;
  size_t mounts = 0;
  std::vector<Stop> stops(const std::map<std::string, Frame>& poses) const;
};

// Build once on the kernel worker. The live solve no longer needs CAD shapes.
Study prepare(Kernel& kernel, const std::vector<PartResult>& parts, const json& doc, const std::string& id, double young,
              double poisson, double pitch = 0);

}  // namespace cad::fea
