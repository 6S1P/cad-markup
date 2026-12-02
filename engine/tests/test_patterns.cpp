// Linear / circular patterns and mirror: they repeat the solids earlier features added or cut.
#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <sstream>

#include "engine.h"
#include "kernel.h"
#include "model.h"

using namespace cad;

namespace {

const double kPi = 3.14159265358979323846;

Kernel& kernel() {
  static std::unique_ptr<Kernel> k = makeOcctKernel();
  return *k;
}

// A 60 x 40 x 5 plate centred on the origin, plus the given features.
Document plate(const std::string& more) {
  return parseDocument(R"({"version": 1, "units": "mm", "parameters": {"n": 4, "pitch": 12}, "features": [
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 60, "height": 40}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 5},
    {"id": "h1", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[-20, -10]], "d": 4, "through": true})" +
                       more + "]}");
}

std::string report(const RebuildResult& r) {
  std::ostringstream ss;
  for (const auto& f : r.features) {
    ss << f.id << ": " << f.status;
    if (!f.message.empty()) ss << " - " << f.message;
    if (!f.suggestion.empty()) ss << " [" << f.suggestion << "]";
    if (!f.warning.empty()) ss << " (warning: " << f.warning << ")";
    ss << "\n";
  }
  return ss.str();
}

const FeatureStatus& status(const RebuildResult& r, const std::string& id) {
  for (const auto& f : r.features)
    if (f.id == id) return f;
  static FeatureStatus none;
  return none;
}

int countCylinders(const RebuildResult& r, const std::string& owner) {
  int n = 0;
  const auto& faces = kernel().faces(r.body);
  for (size_t i = 0; i < faces.size(); ++i) n += faces[i].kind == SurfaceKind::Cylinder && r.faceOwner[i] == owner;
  return n;
}

const double kPlate = 60 * 40 * 5;
const double kHole = kPi * 4 * 5;  // r = 2, 5 deep

}  // namespace

TEST_CASE("linear pattern of a hole: count, spacing from a parameter, copies owned by the pattern") {
  Engine e(kernel());
  auto r = e.rebuild(plate(R"(,
    {"id": "p1", "type": "linear_pattern", "features": ["h1"], "direction": "x", "count": "n", "spacing": "pitch"})"));
  INFO(report(r));
  REQUIRE(r.ok());
  CHECK(kernel().volume(r.body) == doctest::Approx(kPlate - 4 * kHole).epsilon(1e-4));
  CHECK(countCylinders(r, "h1") >= 1);
  CHECK(countCylinders(r, "p1") >= 3);
}

TEST_CASE("linear pattern in two directions, with extent") {
  Engine e(kernel());
  auto r = e.rebuild(plate(R"(,
    {"id": "p1", "type": "linear_pattern", "features": "h1", "direction": [1, 0, 0], "count": 3, "extent": 40,
     "direction2": "+y", "count2": 2, "spacing2": 20})"));
  INFO(report(r));
  REQUIRE(r.ok());
  CHECK(kernel().volume(r.body) == doctest::Approx(kPlate - 6 * kHole).epsilon(1e-4));
}

TEST_CASE("circular pattern of a boss around z, and a partial sweep") {
  Engine e(kernel());
  auto boss = std::string(R"(,
    {"id": "s2", "type": "sketch", "plane": {"face": {"normal": "+z"}}, "entities": [{"type": "circle", "center": [10, 0], "r": 2}]},
    {"id": "boss", "type": "extrude", "sketch": "s2", "depth": 3},)");
  auto r = e.rebuild(plate(boss + R"(
    {"id": "c1", "type": "circular_pattern", "features": ["boss"], "axis": "z", "count": 6})"));
  INFO(report(r));
  REQUIRE(r.ok());
  double bossV = kPi * 4 * 3;
  CHECK(kernel().volume(r.body) == doctest::Approx(kPlate - kHole + 6 * bossV).epsilon(1e-4));
  // 90 degrees with 3 copies: at 0, 45 and 90 degrees; the top of the bbox is at y = 12.
  Engine e2(kernel());
  auto r2 = e2.rebuild(plate(boss + R"(
    {"id": "c1", "type": "circular_pattern", "features": ["boss"], "axis": {"point": [0, 0, 0], "dir": "z"}, "count": 3, "angle": 90})"));
  INFO(report(r2));
  REQUIRE(r2.ok());
  CHECK(kernel().volume(r2.body) == doctest::Approx(kPlate - kHole + 3 * bossV).epsilon(1e-4));
}

TEST_CASE("circular pattern axis from a selector: the hole's cylinder") {
  Engine e(kernel());
  auto r = e.rebuild(plate(R"(,
    {"id": "h2", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[0, 0]], "d": 6, "through": true},
    {"id": "h3", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[10, 0]], "d": 2, "through": true},
    {"id": "c1", "type": "circular_pattern", "features": ["h3"], "axis": {"face": {"feature": "h2", "type": "cylinder"}}, "count": 4})"));
  INFO(report(r));
  REQUIRE(r.ok());
  CHECK(kernel().volume(r.body) == doctest::Approx(kPlate - kHole - kPi * 9 * 5 - 4 * kPi * 1 * 5).epsilon(1e-4));
}

TEST_CASE("mirror a hole across YZ, then mirror the pattern across XZ (whole set)") {
  Engine e(kernel());
  auto r = e.rebuild(plate(R"(,
    {"id": "m1", "type": "mirror", "features": ["h1"], "plane": "YZ"},
    {"id": "m2", "type": "mirror", "features": ["m1"], "plane": "XZ"})"));
  INFO(report(r));
  REQUIRE(r.ok());
  CHECK(kernel().volume(r.body) == doctest::Approx(kPlate - 4 * kHole).epsilon(1e-4));
}

TEST_CASE("mirror across a selected face: a boss copied to the bottom") {
  Engine e(kernel());
  auto r = e.rebuild(plate(R"(,
    {"id": "s2", "type": "sketch", "plane": {"face": {"normal": "+z"}}, "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "boss", "type": "extrude", "sketch": "s2", "depth": 4},
    {"id": "m1", "type": "mirror", "features": ["boss"], "plane": {"origin": [0, 0, 2.5], "normal": [0, 0, 1]}})"));
  INFO(report(r));
  REQUIRE(r.ok());
  auto b = kernel().bounds(r.body);
  CHECK(b[0].z == doctest::Approx(-4).epsilon(1e-6));
  CHECK(b[1].z == doctest::Approx(9).epsilon(1e-6));
}

TEST_CASE("patterns pick sources by faces too") {
  Engine e(kernel());
  auto r = e.rebuild(plate(R"(,
    {"id": "p1", "type": "linear_pattern", "faces": {"type": "cylinder"}, "direction": "y", "count": 2, "spacing": 20})"));
  INFO(report(r));
  REQUIRE(r.ok());
  CHECK(kernel().volume(r.body) == doctest::Approx(kPlate - 2 * kHole).epsilon(1e-4));
}

TEST_CASE("pattern errors explain what to do") {
  Engine e(kernel());
  SUBCASE("a fillet cannot be repeated") {
    auto r = e.rebuild(plate(R"(,
      {"id": "f1", "type": "fillet", "edges": {"feature": "base", "parallel": "z"}, "r": 2},
      {"id": "p1", "type": "linear_pattern", "features": ["f1"], "direction": "x", "count": 2, "spacing": 10})"));
    const auto& s = status(r, "p1");
    CHECK(s.status == "error");
    CHECK(s.message.find("does not add or cut a solid") != std::string::npos);
    CHECK(s.suggestion.find("repeat one of") != std::string::npos);
  }
  SUBCASE("a sketch") {
    auto r = e.rebuild(plate(R"(,
      {"id": "p1", "type": "linear_pattern", "features": ["s1"], "direction": "x", "count": 2, "spacing": 10})"));
    CHECK(status(r, "p1").suggestion.find("extrude or revolve") != std::string::npos);
  }
  SUBCASE("count must be >= 2 and whole") {
    auto r = e.rebuild(plate(R"(,
      {"id": "p1", "type": "linear_pattern", "features": ["h1"], "direction": "x", "count": 1, "spacing": 10})"));
    CHECK(status(r, "p1").message.find("whole number >= 2") != std::string::npos);
  }
  SUBCASE("spacing or extent is needed") {
    auto r = e.rebuild(plate(R"(,
      {"id": "p1", "type": "linear_pattern", "features": ["h1"], "direction": "x", "count": 3})"));
    CHECK(status(r, "p1").message.find("\"spacing\"") != std::string::npos);
  }
  SUBCASE("bad direction and axis") {
    auto r = e.rebuild(plate(R"(,
      {"id": "p1", "type": "linear_pattern", "features": ["h1"], "direction": "sideways", "count": 2, "spacing": 5},
      {"id": "c1", "type": "circular_pattern", "features": ["h1"], "axis": 5, "count": 2})"));
    CHECK(status(r, "p1").message.find("direction") != std::string::npos);
    CHECK(status(r, "c1").message.find("\"axis\" must be") != std::string::npos);
  }
  SUBCASE("a pattern of a failed feature says so") {
    auto r = e.rebuild(plate(R"(,
      {"id": "h9", "type": "hole", "plane": "XY", "points": [[0, 0]], "size": "M99", "through": true},
      {"id": "p1", "type": "linear_pattern", "features": ["h9"], "direction": "x", "count": 2, "spacing": 5})"));
    CHECK(status(r, "p1").status == "error");
    CHECK(status(r, "p1").message.find("h9") != std::string::npos);
  }
}

TEST_CASE("pattern copies follow an edit of the source") {
  Engine e(kernel());
  auto r1 = e.rebuild(plate(R"(,
    {"id": "p1", "type": "linear_pattern", "features": ["h1"], "direction": "x", "count": 3, "spacing": 10})"));
  REQUIRE(r1.ok());
  Document d = plate(R"(,
    {"id": "p1", "type": "linear_pattern", "features": ["h1"], "direction": "x", "count": 3, "spacing": 10})");
  for (auto& f : d.features)
    if (f.id == "h1") f.data["d"] = 2;
  auto r2 = e.rebuild(d);
  REQUIRE(r2.ok());
  CHECK(kernel().volume(r2.body) == doctest::Approx(kPlate - 3 * kPi * 1 * 5).epsilon(1e-4));
}
