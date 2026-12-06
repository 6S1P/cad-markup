#include <doctest/doctest.h>

#include "sketchanalysis.h"

using namespace cad;

namespace {

// A line sketched by hand and never given a value: every coordinate is free.
json line(const char* id = "") {
  json out = {{"type", "line"}, {"a", {0, 0}}, {"b", {10, 0}}, {"free", true}};
  if (*id) out["id"] = id;
  return out;
}

// A line whose coordinates were typed on purpose: plain numbers are dimensions.
json fixedLine() {
  return {{"type", "line"}, {"a", {0, 0}}, {"b", {10, 0}}};
}

}  // namespace

TEST_CASE("sketch definition: plain numbers are fixed, only free-marked values move") {
  SketchDefinition result = analyzeSketchDefinition(json::array({fixedLine()}), json(), {});
  CHECK(result.degreesOfFreedom == 0);
  CHECK(!result.entities[0].underdefined);
  CHECK(result.fullyDefined());

  result = analyzeSketchDefinition(json::array({line()}), json(), {});
  CHECK(result.degreesOfFreedom == 4);
  CHECK(result.entities[0].underdefined);
  CHECK(!result.fullyDefined());

  json partly = fixedLine();
  partly["free"] = {"b"};
  result = analyzeSketchDefinition(json::array({partly}), json(), {});
  CHECK(result.degreesOfFreedom == 2);
}

TEST_CASE("sketch definition: expressions stay fixed even when marked free") {
  json entity = {{"type", "line"}, {"a", {"0", "0"}}, {"b", {"w", 0}}, {"free", true}};
  const SketchDefinition result = analyzeSketchDefinition(json::array({entity}), json(), {{"w", 10.0}});
  CHECK(result.degreesOfFreedom == 1);  // only b.y is a plain number
}

TEST_CASE("sketch definition: rectangle and circle sizes and positions") {
  json rectangle = {{"type", "rectangle"}, {"center", {5, 8}}, {"width", 20}, {"height", 10}};
  SketchDefinition result = analyzeSketchDefinition(json::array({rectangle}), json(), {});
  CHECK(result.degreesOfFreedom == 0);
  CHECK(result.entities[0].segments == std::vector<bool>{false, false, false, false});

  rectangle["free"] = {"center"};
  result = analyzeSketchDefinition(json::array({rectangle}), json(), {});
  CHECK(result.degreesOfFreedom == 2);
  CHECK(result.entities[0].segments == std::vector<bool>{true, true, true, true});

  rectangle["free"] = true;
  result = analyzeSketchDefinition(json::array({rectangle}), json(), {});
  CHECK(result.degreesOfFreedom == 4);

  json cornered = {{"type", "rectangle"}, {"corner", {0, 0}}, {"width", 20}, {"height", 10}, {"free", {"width"}}};
  result = analyzeSketchDefinition(json::array({cornered}), json(), {});
  CHECK(result.degreesOfFreedom == 1);

  json circle = {{"type", "circle"}, {"center", {5, 8}}, {"d", 12}};
  result = analyzeSketchDefinition(json::array({circle}), json(), {});
  CHECK(result.degreesOfFreedom == 0);
  circle["free"] = true;
  result = analyzeSketchDefinition(json::array({circle}), json(), {});
  CHECK(result.degreesOfFreedom == 3);
  CHECK(result.entities[0].underdefined);
}

TEST_CASE("sketch definition: relations remove their geometric freedoms") {
  json entities = json::array({line("horizontal"), {{"type", "line"}, {"id", "other"}, {"a", {0, 5}}, {"b", {0, 15}}, {"free", true}}});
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
  json entities = json::array({line(), {{"type", "line"}, {"a", {10, 0}}, {"b", {10, 10}}, {"free", true}}});
  json relations = json::array({{{"type", "touch"}, {"a", 0}, {"b", 1}}});
  const SketchDefinition result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 6);
  CHECK(!result.conflicting);
}

TEST_CASE("sketch definition: tangent line and free circle position remove one freedom") {
  json entities = json::array({line(), {{"type", "circle"}, {"center", {5, 3}}, {"r", 3}, {"free", {"center"}}}});
  json relations = json::array({{{"type", "tangent"}, {"a", 0}, {"b", 1}}});
  const SketchDefinition result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 5);
  CHECK(!result.conflicting);
}

TEST_CASE("sketch definition: fixed reference geometry can fully define a symmetric line") {
  json entities = json::array({fixedLine(), line(), fixedLine()});
  entities[1]["a"] = {0, 0};
  entities[1]["b"] = {-10, 0};
  entities[2]["a"] = {0, -10};
  entities[2]["b"] = {0, 10};
  json relations = json::array({{{"type", "symmetric"}, {"a", 0}, {"b", 1}, {"guide", 2}}});
  const SketchDefinition result = analyzeSketchDefinition(entities, relations, {});
  CHECK(result.degreesOfFreedom == 0);
  CHECK(result.fullyDefined());
}

TEST_CASE("sketch definition: path segments report their own mobility") {
  json path = {{"type", "path"}, {"start", {0, 0}},
               {"segments", json::array({{{"line", {10, 0}}}, {{"line", {10, 10}}}, {{"line", {0, 0}}}})},
               {"free", {"segments.1.line"}}};
  const SketchDefinition result = analyzeSketchDefinition(json::array({path}), json(), {});
  CHECK(result.degreesOfFreedom == 2);
  REQUIRE(result.entities[0].segments.size() == 3);
  CHECK(!result.entities[0].segments[0]);
  CHECK(result.entities[0].segments[1]);
  CHECK(result.entities[0].segments[2]);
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

TEST_CASE("sketch relations: horizontal, vertical and coincident (automatic relations)") {
  json a = line("h"), b = {{"type", "line"}, {"id", "v"}, {"a", {10, 0}}, {"b", {10, 8}}, {"free", true}};
  json relations = json::array({{{"type", "horizontal"}, {"a", {{"entity", "h"}}}},
                                {{"type", "vertical"}, {"a", {{"entity", "v"}}}},
                                {{"type", "coincident"}, {"a", {{"entity", "v"}, {"point", "a"}}}, {"b", {{"entity", "h"}, {"point", "b"}}}}});
  const SketchDefinition result = analyzeSketchDefinition(json::array({a, b}), relations, {});
  CHECK(!result.conflicting);
  CHECK(result.degreesOfFreedom == 8 - 1 - 1 - 2);
  // Dragging keeps them: move the shared corner, the horizontal stays level.
  json entities = json::array({a, b});
  SketchDrag drag{1, "a", 12, 3};
  const SketchSolve s = solveSketch(entities, relations, {}, &drag);
  CHECK(s.solved);
  CHECK(entities[0]["a"][1].get<double>() == doctest::Approx(entities[0]["b"][1].get<double>()));
  CHECK(entities[1]["a"][0].get<double>() == doctest::Approx(entities[1]["b"][0].get<double>()));
  CHECK(entities[1]["a"][0].get<double>() == doctest::Approx(entities[0]["b"][0].get<double>()));
}
