#include <doctest/doctest.h>

#include "sketchanalysis.h"

using namespace cad;

namespace {

json line(const char* id = "") {
  json out = {{"type", "line"}, {"a", {0, 0}}, {"b", {10, 0}}};
  if (*id) out["id"] = id;
  return out;
}

json fixedLine() {
  return {{"type", "line"}, {"a", {"0", "0"}}, {"b", {"10", "0"}}};
}

}  // namespace

TEST_CASE("sketch definition: numeric coordinates are free and expressions are fixed") {
  SketchDefinition result = analyzeSketchDefinition(json::array({line()}), json(), {});
  CHECK(result.degreesOfFreedom == 4);
  CHECK(result.entities[0].underdefined);
  CHECK(!result.fullyDefined());

  result = analyzeSketchDefinition(json::array({fixedLine()}), json(), {});
  CHECK(result.degreesOfFreedom == 0);
  CHECK(!result.entities[0].underdefined);
  CHECK(result.fullyDefined());
}

TEST_CASE("sketch definition: native rectangle and circle dimensions are driving") {
  json rectangle = {{"type", "rectangle"}, {"width", 20}, {"height", 10}};
  SketchDefinition result = analyzeSketchDefinition(json::array({rectangle}), json(), {});
  CHECK(result.degreesOfFreedom == 0);
  CHECK(result.entities[0].segments == std::vector<bool>{false, false, false, false});

  rectangle["center"] = {5, 8};
  result = analyzeSketchDefinition(json::array({rectangle}), json(), {});
  CHECK(result.degreesOfFreedom == 2);
  CHECK(result.entities[0].segments == std::vector<bool>{true, true, true, true});

  json circle = {{"type", "circle"}, {"center", {5, 8}}, {"d", 12}};
  result = analyzeSketchDefinition(json::array({circle}), json(), {});
  CHECK(result.degreesOfFreedom == 2);
  CHECK(result.entities[0].underdefined);
}

TEST_CASE("sketch definition: relations remove their geometric freedoms") {
  json entities = json::array({line("horizontal"), {{"type", "line"}, {"id", "other"}, {"a", {0, 5}}, {"b", {0, 15}}}});
  json relations = json::array({{{"type", "parallel"}, {"a", {{"entity", "horizontal"}}}, {"b", {{"entity", "other"}}}}});
  SketchDefinition result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 7);

  relations[0]["type"] = "collinear";
  result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 6);

  relations[0]["type"] = "equal";
  result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 7);
}

TEST_CASE("sketch definition: touching lines share two endpoint freedoms") {
  json entities = json::array({line(), {{"type", "line"}, {"a", {10, 0}}, {"b", {10, 10}}}});
  json relations = json::array({{{"type", "touch"}, {"a", 0}, {"b", 1}}});
  const SketchDefinition result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 6);
  CHECK(!result.conflicting);
}

TEST_CASE("sketch definition: tangent line and circle remove one freedom") {
  json entities = json::array({line(), {{"type", "circle"}, {"center", {5, 3}}, {"r", 3}}});
  json relations = json::array({{{"type", "tangent"}, {"a", 0}, {"b", 1}}});
  const SketchDefinition result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 5);
  CHECK(!result.conflicting);
}

TEST_CASE("sketch definition: fixed reference geometry can fully define a symmetric line") {
  json entities = json::array({fixedLine(), line(), fixedLine()});
  entities[1]["a"] = {0, 0};
  entities[1]["b"] = {-10, 0};
  entities[2]["a"] = {"0", "-10"};
  entities[2]["b"] = {"0", "10"};
  json relations = json::array({{{"type", "symmetric"}, {"a", 0}, {"b", 1}, {"guide", 2}}});
  const SketchDefinition result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 0);
  CHECK(result.fullyDefined());
}

TEST_CASE("sketch definition: path segments report their own mobility") {
  json path = {{"type", "path"}, {"start", {"0", "0"}},
               {"segments", json::array({{{"line", {10, 0}}}, {{"line", {10, 10}}}})}};
  const SketchDefinition result = analyzeSketchDefinition(json::array({path}), json(), {});
  CHECK(result.degreesOfFreedom == 4);
  REQUIRE(result.entities[0].segments.size() == 2);
  CHECK(result.entities[0].segments[0]);
  CHECK(result.entities[0].segments[1]);
}

TEST_CASE("sketch definition: inconsistent driving dimensions are conflicts") {
  json entities = json::array({{{"type", "circle"}, {"r", 2}}, {{"type", "circle"}, {"r", 3}}});
  json relations = json::array({{{"type", "equal"}, {"a", 0}, {"b", 1}}});
  const SketchDefinition result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 0);
  CHECK(result.conflicting);
  CHECK(result.entities[0].conflicting);
  CHECK(result.entities[1].conflicting);
  CHECK(!result.fullyDefined());
}
