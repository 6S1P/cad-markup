// Motion sweep: drive a hinge angle parameter and record where the parts go.
#include <doctest/doctest.h>

#include <cmath>
#include <memory>

#include "poses.h"

using namespace cad;

namespace {
Kernel& kernel() {
  static std::unique_ptr<Kernel> k = makeOcctKernel();
  return *k;
}
// A lid on a base, its pin in the base's hole, turned by the parameter "a".
const char* kLid = R"({"version": 1, "units": "mm", "parameters": {"a": 0},
  "parts": [{"id": "base", "name": "Base"},
    {"id": "lid", "name": "Lid", "at": [40, 25, 13], "mates": [
      {"type": "concentric", "face": {"feature": "pin", "type": "cylinder"}, "to": {"part": "base", "face": {"type": "cylinder"}}},
      {"type": "coincident", "face": {"feature": "l", "normal": "-z"}, "to": {"part": "base", "face": {"normal": "+z"}}},
      {"type": "angle", "face": "YZ", "to": {"part": "base", "face": "YZ"}, "angle": "a", "about": {"type": "cylinder"}}]}],
  "features": [
    {"id": "s1", "type": "sketch", "part": "base", "plane": "XY", "entities": [{"type": "rectangle", "width": 30, "height": 20}, {"type": "circle", "center": [10, 0], "d": 4}]},
    {"id": "b", "type": "extrude", "part": "base", "sketch": "s1", "depth": 5},
    {"id": "s2", "type": "sketch", "part": "lid", "plane": "XY", "entities": [{"type": "rectangle", "width": 30, "height": 20}]},
    {"id": "l", "type": "extrude", "part": "lid", "sketch": "s2", "depth": 3},
    {"id": "s3", "type": "sketch", "part": "lid", "plane": "XY", "entities": [{"type": "circle", "center": [-10, 0], "d": 4}]},
    {"id": "pin", "type": "extrude", "part": "lid", "sketch": "s3", "depth": 5, "direction": "reverse"}]})";
}  // namespace

TEST_CASE("motion: sweeping a hinge angle turns the lid about the pin, step by step") {
  Engine e(kernel());
  const Document doc = parseDocument(kLid);
  const PoseSweep s = sweepPoses(e, doc, "a", 0, 90, 3);
  CHECK(s.parameter == "a");
  REQUIRE(s.samples.size() == 4);
  for (size_t i = 0; i < s.samples.size(); ++i) {
    const PoseSample& p = s.samples[i];
    INFO("step " << i << ": " << p.error);
    CHECK(p.ok);
    CHECK(p.value == doctest::Approx(30.0 * double(i)));
    // The base never moves.
    CHECK(p.frames.at("base").origin.x == doctest::Approx(0));
    CHECK(p.frames.at("base").xdir.x == doctest::Approx(1));
    // The lid turns by the angle (either sense, the hole's axis has no preferred direction)...
    const Frame& lid = p.frames.at("lid");
    const double turn = std::atan2(lid.xdir.y, lid.xdir.x) * 180 / M_PI;
    CHECK(std::abs(turn) == doctest::Approx(30.0 * double(i)).epsilon(1e-3));
    // ... about the pin, which stays on the hole at (10, 0): the lid's origin is 10 from it.
    CHECK(std::hypot(lid.origin.x - 10, lid.origin.y) == doctest::Approx(10).epsilon(1e-3));
    CHECK(lid.origin.z == doctest::Approx(5).epsilon(1e-3));
  }
  // As JSON: one 12-number frame per part per step.
  const json j = posesJson(s);
  CHECK(j["values"].size() == 4);
  CHECK(j["frames"]["lid"].size() == 4);
  CHECK(j["frames"]["lid"][0].size() == 12);
  CHECK(!j.contains("errors"));
}

TEST_CASE("motion: an unknown parameter is an error") {
  Engine e(kernel());
  CHECK_THROWS_AS(sweepPoses(e, parseDocument(kLid), "nope", 0, 1, 2), ParseError);
  CHECK_THROWS_AS(sweepPoses(e, parseDocument(kLid), "a", 0, 1, 0), ParseError);
}
