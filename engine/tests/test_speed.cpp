// Time limits: catch a change that makes rebuilds much slower. The limits are several times
// what a laptop needs (2026-12-06), so a slow CI machine passes but a real slowdown does not.
#include <doctest/doctest.h>

#include <cstdio>
#include <memory>
#include <string>

#include "engine.h"
#include "kernel.h"
#include "model.h"

using namespace cad;

namespace {

Kernel& kernel() {
  static std::unique_ptr<Kernel> k = makeOcctKernel();
  return *k;
}

std::string example(const char* name) { return std::string(CADENGINE_EXAMPLES_DIR) + "/" + name + ".cad.json"; }

}  // namespace

TEST_CASE("speed: each example builds from scratch quickly") {
  for (const char* name : {"box_and_lid", "bracket", "enclosure", "flange", "knob"}) {
    CAPTURE(name);
    Engine e(kernel());
    auto r = e.rebuild(loadDocument(example(name)));
    REQUIRE(r.ok());
    MESSAGE(std::string(name) << ": " << r.ms << " ms");
    CHECK(r.ms < 1500);  // laptop: under 100 ms
  }
}

TEST_CASE("speed: a big model, unchanged and with only its last feature changed") {
  const std::string path = std::string(CADENGINE_APP_TESTS_DIR) + "/edit_feature_large.cad.json";
  Engine e(kernel());
  Document doc = loadDocument(path);  // a 42 x 42 grid of blocks, then a fillet
  auto cold = e.rebuild(doc);
  REQUIRE(cold.ok());

  auto same = e.rebuild(doc);
  CHECK(same.rebuilt == 0);
  CHECK(same.ms < 100);  // laptop: about 1 ms

  doc.parameters["outer_radius"] = 0.3;  // only the fillet uses it
  auto edited = e.rebuild(doc);
  REQUIRE(edited.ok());
  CHECK(edited.rebuilt == 1);
  MESSAGE("cold " << cold.ms << " ms, unchanged " << same.ms << " ms, last feature " << edited.ms << " ms");
  CHECK(cold.ms < 20000);    // laptop: about 4 s
  CHECK(edited.ms < 15000);  // laptop: about 3 s (the fillet; the grid is reused)
}
