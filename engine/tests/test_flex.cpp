// Flex test: parameters pushed to their ends; new failures and new overlaps are reported.
#include <doctest/doctest.h>

#include <memory>

#include "flex.h"

using namespace cad;

namespace {
Kernel& kernel() {
  static std::unique_ptr<Kernel> k = makeOcctKernel();
  return *k;
}
const char* kDoc = R"({"version": 1, "units": "mm", "parameters": {"w": 20, "r": 1, "label": "w / 2"},
  "parts": [{"id": "a", "name": "A"}, {"id": "b", "name": "B", "at": [16, 0, 0]}],
  "features": [
    {"id": "s1", "name": "A outline", "type": "sketch", "part": "a", "plane": "XY", "entities": [{"type": "rectangle", "width": "w", "height": 20}]},
    {"id": "e1", "name": "A", "type": "extrude", "part": "a", "sketch": "s1", "depth": 3},
    {"id": "f1", "name": "A top round", "type": "fillet", "part": "a", "edges": {"feature": "e1", "at": "+z"}, "r": "r"},
    {"id": "s2", "name": "B outline", "type": "sketch", "part": "b", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 20}]},
    {"id": "e2", "name": "B", "type": "extrude", "part": "b", "sketch": "s2", "depth": 3}]})";
}  // namespace

TEST_CASE("flex: a wider part runs into its neighbour") {
  FlexReport r = flexTest(kernel(), parseDocument(kDoc), {{"w", {16, 24}}});
  REQUIRE(r.cases.size() == 2);
  CHECK(r.nominalFailed.empty());
  CHECK(r.nominalOverlaps.empty());
  CHECK(r.cases[0].ok());
  REQUIRE(r.cases[1].overlaps.size() == 1);
  CHECK(r.cases[1].overlaps[0].a == "a");
  CHECK(r.cases[1].overlaps[0].b == "b");
  // 1 x 20 x 3 mm, less what the r 1 fillet on its top edge rounds away
  CHECK(r.cases[1].overlaps[0].volume > 50);
  CHECK(r.cases[1].overlaps[0].volume < 60);
  CHECK(!r.ok());
}

TEST_CASE("flex: a fillet too big for its part fails at the high end") {
  FlexReport r = flexTest(kernel(), parseDocument(kDoc), {{"r", {0.5, 5}}});
  REQUIRE(r.cases.size() == 2);
  CHECK(r.cases[0].ok());
  REQUIRE(r.cases[1].failed.size() == 1);
  CHECK(r.cases[1].failed[0].id == "f1");
  CHECK(flexJson(r)["cases"][1]["failed"][0]["id"] == "f1");
}

TEST_CASE("flex: default ranges are the plain-number parameters, ±20 %") {
  FlexReport r = flexTest(kernel(), parseDocument(kDoc));
  REQUIRE(r.cases.size() == 4);  // w and r; "label" is an expression
  CHECK(r.cases[0].parameter == "r");
  CHECK(r.cases[0].value == doctest::Approx(0.8));
  CHECK(r.cases[3].value == doctest::Approx(24));
  CHECK_THROWS_AS(flexTest(kernel(), parseDocument(kDoc), {{"nope", {1, 2}}}), ParseError);
}
