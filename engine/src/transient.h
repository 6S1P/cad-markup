#pragma once
#include "engine.h"
#include <atomic>

namespace cad::fea {
// Small-strain, transient 3D study in assembly coordinates. Only explicitly
// named parts participate. Never mutate the document or its CAD shapes.
struct Surface3 {
  std::string id;
  std::vector<std::array<int,3>> triangles;
  std::vector<Vec3> rest;
};
struct Sample3 {
  double ms=0, peakMPa=0, maxMove=0;
  int contacts=0;
  std::vector<std::vector<Vec3>> points;
  std::vector<std::vector<double>> stress;
};
struct Replay {
  std::vector<Surface3> bodies;
  std::vector<Sample3> samples;
  double dt=0;
  int steps=0;
  double probeHz=0;
  int cycles=0;
  std::string error;
};
struct Input3 {
  std::string id;
  Mesh mesh;
  json options;
  bool rigid=false;
};
Replay simulate(const std::vector<Input3>& bodies, const json& settings, const std::atomic<bool>& cancel);
std::vector<Input3> inputs(Kernel& kernel, const std::vector<PartResult>& parts, const json& doc);
}
