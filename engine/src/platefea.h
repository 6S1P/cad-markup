// In-plane, small-strain plate preview with optional finite rotations.
// Coordinates in mm, forces N, moduli MPa.
// The mesh stays in the part frame. A separate carrier frame supplies rigid motion.
#pragma once
#include "kernel.h"
#include <array>
#include <memory>
#include <vector>

namespace cad::fea {

struct Point {
  double x = 0, y = 0;
  Point operator+(Point b) const { return {x + b.x, y + b.y}; }
  Point operator-(Point b) const { return {x - b.x, y - b.y}; }
  Point operator*(double k) const { return {x * k, y * k}; }
  double dot(Point b) const { return x * b.x + y * b.y; }
  double norm2() const { return dot(*this); }
};

struct Section {
  std::vector<Point> nodes;
  std::vector<std::array<int, 3>> triangles;
  std::vector<int> fixed;
  double thickness = 0;
  double pitch = 0;
};
struct Load {
  int node;
  Point force;
};
struct Grip {
  int node;
  Point displacement;
  double spring = 0;
};  // 0 = prescribed, else N/mm
struct Stop {
  std::vector<std::array<Point, 2>> edges;
  double clearance = 0;  // ignore slight overlaps from the sampled boundary
};
struct Contact {
  int node, stop;
  Point normal;
  double force, friction;
};
struct Field {
  std::vector<Point> displacement;
  std::vector<double> stress, strain;  // averaged plane von Mises (MPa), max abs principal strain
  double peakStress = 0, maxMove = 0, reaction = 0, contactForce = 0, energy = 0;
  int contacts = 0;
  bool converged = true;
  std::vector<Contact> reactions;
};

// Project the CAD mesh along its thinnest local axis. Each mount fixes its nearest
// mesh patch. With no mounts the first end is clamped for a cantilever test.
struct Plane {
  Frame frame;
  double thickness = 0;
  Point project(Vec3 p) const {
    auto q = frame.toLocal(p);
    return {q.x, q.y};
  }
  Vec3 lift(Point p, double z = 0) const { return frame.toWorld({p.x, p.y}) + frame.normal * z; }
};
Plane platePlane(const Mesh& mesh);
Section discretize(const Mesh& mesh, const Plane& plane, const std::vector<Point>& mounts, double pitch = 0);
Stop slice(const Mesh& mesh, const Plane& plane);

class Plate {
 public:
  Plate(Section section, double young, double poisson);
  ~Plate();
  const Section& section() const;
  int nearest(Point p, const Field* deformed = nullptr) const;
  Field load(const std::vector<Load>& loads) const;
  Field solve(const std::vector<Grip>& grips, const std::vector<Stop>& stops, const Field* previous = nullptr);
  // Quasi-static continuation. Supply the preceding stop frames for sliding friction.
  Field bend(const std::vector<Grip>& grips, const std::vector<Stop>& stops, const Field* previous = nullptr,
             double friction = 0, const std::vector<Stop>* priorStops = nullptr);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace cad::fea
