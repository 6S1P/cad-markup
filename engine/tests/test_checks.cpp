// Geometry checks: one check per changed part, and the right feature blamed when it fails.
#include <doctest/doctest.h>

#include <cmath>
#include <functional>
#include <memory>

#include "engine.h"
#include "kernel.h"
#include "model.h"

using namespace cad;

namespace {

Kernel& occt() {
  static std::unique_ptr<Kernel> k = makeOcctKernel();
  return *k;
}

// The real kernel, but counting geometry checks and able to call chosen shapes invalid.
struct CheckingKernel : Kernel {
  Kernel& k = occt();
  int checks = 0;
  std::function<bool(const Shape&)> invalid = [](const Shape&) { return false; };

  std::string name() const override { return "checking"; }
  Shape region(const Profile& p) override { return k.region(p); }
  Shape translate(const Shape& s, Vec3 by) override { return k.translate(s, by); }
  Shape rotate(const Shape& s, Vec3 o, Vec3 a, double d) override { return k.rotate(s, o, a, d); }
  Shape place(const Shape& s, Vec3 a, double d, Vec3 by) override { return k.place(s, a, d, by); }
  Shape mirror(const Shape& s, Vec3 p, Vec3 n) override { return k.mirror(s, p, n); }
  Shape prism(const Shape& r, Vec3 v) override { return k.prism(r, v); }
  Shape revolve(const Shape& r, Vec3 o, Vec3 a, double d) override { return k.revolve(r, o, a, d); }
  Shape cylinder(Vec3 b, Vec3 d, double r, double h) override { return k.cylinder(b, d, r, h); }
  Shape compound(const std::vector<Shape>& p) override { return k.compound(p); }
  OpResult boolean(const Shape& b, const Shape& t, Bool op) override { return k.boolean(b, t, op); }
  OpResult fillet(const Shape& b, const std::vector<int>& e, double r) override { return k.fillet(b, e, r); }
  OpResult chamfer(const Shape& b, const std::vector<int>& e, double d) override { return k.chamfer(b, e, d); }
  OpResult shell(const Shape& b, const std::vector<int>& f, double t) override { return k.shell(b, f, t); }
  const std::vector<FaceInfo>& faces(const Shape& s) override { return k.faces(s); }
  const std::vector<EdgeInfo>& edges(const Shape& s) override { return k.edges(s); }
  double distanceToFace(const Shape& s, int f, Vec3 p) override { return k.distanceToFace(s, f, p); }
  double distanceToEdge(const Shape& s, int e, Vec3 p) override { return k.distanceToEdge(s, e, p); }
  int solidCount(const Shape& s) override { return k.solidCount(s); }
  double volume(const Shape& s) override { return k.volume(s); }
  std::array<Vec3, 2> bounds(const Shape& s) override { return k.bounds(s); }
  std::array<Vec3, 2> faceBounds(const Shape& s, const std::vector<int>& f) override { return k.faceBounds(s, f); }
  bool isValid(const Shape& s) override {
    ++checks;
    return !invalid(s) && k.isValid(s);
  }
  Mesh mesh(const Shape& s, double t) override { return k.mesh(s, t); }
  void writeStep(const Shape& s, const std::string& p, const std::string& n) override { k.writeStep(s, p, n); }
  void writeStl(const Shape& s, const std::string& p, double t) override { k.writeStl(s, p, t); }
  Shape readStep(const std::string& p, std::vector<FaceLookPtr>* l) override { return k.readStep(p, l); }
};

// A 20 x 20 x 10 block with three holes cut one after another (each removes a known volume).
const char* kBlock = R"({"version": 1, "units": "mm", "parameters": {"d3": 4}, "features": [
  {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}]},
  {"id": "b1", "type": "extrude", "sketch": "s1", "depth": 10},
  {"id": "h1", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[-5, -5]], "d": 2, "through": true},
  {"id": "h2", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[5, 5]], "d": 3, "through": true},
  {"id": "h3", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[5, -5]], "d": "d3", "through": true}]})";

double holeVolume(double d) { return M_PI * d * d / 4 * 10; }

}  // namespace

TEST_CASE("checks: one geometry check per changed part, none when nothing changed") {
  CheckingKernel k;
  Engine e(k);
  auto r = e.rebuild(parseDocument(kBlock));
  REQUIRE(r.ok());
  CHECK(k.checks == 1);  // three cuts, one check of the final body

  k.checks = 0;
  e.rebuild(parseDocument(kBlock));
  CHECK(k.checks == 0);  // unchanged: already checked

  k.checks = 0;
  std::string edited = kBlock;
  edited.replace(edited.find("\"d3\": 4"), 7, "\"d3\": 5");
  r = e.rebuild(parseDocument(edited));
  REQUIRE(r.ok());
  CHECK(k.checks == 1);
}

TEST_CASE("checks: a failed final check blames the feature that made the bad solid") {
  CheckingKernel k;
  // h2 "makes a bad solid": any body with h2's hole in it (at x = y = 5) is invalid, as a
  // broken solid stays broken through the steps after it.
  k.invalid = [&](const Shape& s) {
    for (const auto& f : k.faces(s))
      if (std::fabs(f.centroid.x - 5) < 1e-6 && std::fabs(f.centroid.y - 5) < 1e-6) return true;
    return false;
  };
  Engine e(k);
  auto r = e.rebuild(parseDocument(kBlock));
  REQUIRE(r.features.size() == 5);
  CHECK(r.features[2].status == "ok");
  CHECK(r.features[3].status == "error");
  CHECK(r.features[3].message.find("invalid solid") != std::string::npos);
  CHECK(r.features[4].status == "ok");  // h3 cuts the body from before h2
  CHECK(k.volume(r.body) == doctest::Approx(20 * 20 * 10 - holeVolume(2) - holeVolume(4)).epsilon(1e-6));

  // The same document again: still the same error, without building twice.
  auto again = e.rebuild(parseDocument(kBlock));
  CHECK(again.features[3].status == "error");
  CHECK(again.rebuilt == 0);

  // Fixed (h2 no longer makes a bad solid): back to normal.
  k.invalid = [](const Shape&) { return false; };
  std::string fixed = kBlock;
  fixed.replace(fixed.find("\"d\": 3"), 6, "\"d\": 2.5");
  auto ok = e.rebuild(parseDocument(fixed));
  CHECK(ok.ok());
  // Steps are checked one by one only while the part is broken: the next rebuild goes back to
  // one final check, and after that none.
  k.checks = 0;
  CHECK(e.rebuild(parseDocument(fixed)).ok());
  CHECK(e.rebuild(parseDocument(fixed)).ok());
  CHECK(k.checks == 1);
}
