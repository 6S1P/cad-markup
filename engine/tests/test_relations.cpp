#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>

#include "engine.h"
#include "sketchanalysis.h"
#include "sketchrelations.h"

using namespace cad;

namespace {

void near(const json& value, double x, double y) {
  REQUIRE(value.is_array());
  REQUIRE(value.size() == 2);
  CHECK(value[0].get<double>() == doctest::Approx(x));
  CHECK(value[1].get<double>() == doctest::Approx(y));
}

// A dimensioned line and a line drawn by hand (free: the relations may move it).
json lines() {
  return json::array({
      {{"type", "line"}, {"a", {0, 0}}, {"b", {10, 0}}},
      {{"type", "line"}, {"a", {0, 5}}, {"b", {0, 10}}, {"free", true}}
  });
}

}  // namespace

TEST_CASE("sketch relations: parallel, perpendicular and collinear") {
  for (const std::string type : {"parallel", "perpendicular", "collinear"}) {
    json entities = lines();
    applySketchRelations(entities, json::array({{{"type", type}, {"a", 0}, {"b", 1}}}), {});
    const double ax = type == "perpendicular" ? 0 : -2.5;
    const double bx = type == "perpendicular" ? 0 : 2.5;
    const double ay = type == "collinear" ? 0 : type == "parallel" ? 7.5 : 5;
    const double by = type == "collinear" ? 0 : type == "parallel" ? 7.5 : 10;
    near(entities[1]["a"], ax, ay);
    near(entities[1]["b"], bx, by);
  }
}

TEST_CASE("sketch relations: equal lines and circles") {
  json entities = lines();
  entities[1] = {{"type", "line"}, {"a", {0, 0}}, {"b", {5, 0}}, {"free", true}};
  applySketchRelations(entities, json::array({{{"type", "equal"}, {"a", 0}, {"b", 1}}}), {});
  near(entities[1]["a"], -2.5, 0);
  near(entities[1]["b"], 7.5, 0);

  entities = json::array({
      {{"type", "circle"}, {"center", {0, 0}}, {"r", 4}},
      {{"type", "circle"}, {"center", {10, 0}}, {"d", 3}, {"free", {"d"}}}
  });
  applySketchRelations(entities, json::array({{{"type", "equal"}, {"a", 0}, {"b", 1}}}), {});
  CHECK(entities[1]["d"].get<double>() == doctest::Approx(8));
}

TEST_CASE("sketch relations: touch moves a circle onto a line") {
  json entities = json::array({
      {{"type", "line"}, {"a", {-10, 0}}, {"b", {10, 0}}},
      {{"type", "circle"}, {"center", {2, 10}}, {"r", 3}, {"free", {"center"}}}
  });
  applySketchRelations(entities, json::array({{{"type", "tangent"}, {"a", 0}, {"b", 1}}}), {});
  near(entities[1]["center"], 2, 3);
}

TEST_CASE("sketch relations: symmetry about a guide line") {
  json entities = json::array({
      {{"type", "circle"}, {"center", {10, 5}}, {"r", 2}},
      {{"type", "circle"}, {"center", {0, 0}}, {"r", 1}, {"free", true}},
      {{"type", "line"}, {"a", {0, -10}}, {"b", {0, 10}}, {"construction", true}}
  });
  applySketchRelations(entities, json::array({{{"type", "symmetric"}, {"a", 0}, {"b", 1}, {"guide", 2}}}), {});
  near(entities[1]["center"], -10, 5);
  CHECK(entities[1]["r"].get<double>() == doctest::Approx(2));
}

TEST_CASE("sketch relations: numbers are dimensions, so a relation that needs them moved is a conflict") {
  json entities = lines();
  entities[1].erase("free");  // both lines dimensioned, not parallel
  const json before = entities;
  const std::string warning = applySketchRelations(entities, json::array({{{"type", "parallel"}, {"a", 0}, {"b", 1}}}), {});
  CHECK(warning.find("parallel") != std::string::npos);
  CHECK(entities == before);  // nothing moves

  // Numbers that already satisfy it are fine.
  entities[1] = {{"type", "line"}, {"a", {0, 5}}, {"b", {10, 5}}};
  CHECK(applySketchRelations(entities, json::array({{{"type", "parallel"}, {"a", 0}, {"b", 1}}}), {}).empty());
}

TEST_CASE("sketch relations: a free line turns instead of shrinking to a point") {
  json entities = lines();
  entities[0]["free"] = true;  // both free
  applySketchRelations(entities, json::array({{{"type", "parallel"}, {"a", 0}, {"b", 1}}}), {});
  for (int i = 0; i < 2; ++i) {
    const double dx = entities[i]["b"][0].get<double>() - entities[i]["a"][0].get<double>();
    const double dy = entities[i]["b"][1].get<double>() - entities[i]["a"][1].get<double>();
    CHECK(std::hypot(dx, dy) == doctest::Approx(i == 0 ? 10 : 5).epsilon(0.02));
  }
  const double cross = (entities[0]["b"][0].get<double>() - entities[0]["a"][0].get<double>()) *
                           (entities[1]["b"][1].get<double>() - entities[1]["a"][1].get<double>()) -
                       (entities[0]["b"][1].get<double>() - entities[0]["a"][1].get<double>()) *
                           (entities[1]["b"][0].get<double>() - entities[1]["a"][0].get<double>());
  CHECK(std::abs(cross) < 1e-6);
}

TEST_CASE("sketch drag: the dragged point follows, relations still hold, numbers stay") {
  // A dimensioned base line and a free line touching its end and kept perpendicular.
  json entities = json::array({
      {{"type", "line"}, {"id", "base"}, {"a", {0, 0}}, {"b", {10, 0}}},
      {{"type", "line"}, {"id", "post"}, {"a", {10, 0}}, {"b", {10, 5}}, {"free", true}}});
  const json relations = json::array({{{"type", "perpendicular"}, {"a", {{"entity", "base"}}}, {"b", {{"entity", "post"}}}},
                                      {{"type", "touch"}, {"a", {{"entity", "base"}}}, {"b", {{"entity", "post"}}}}});
  SketchDrag drag{1, "b", 12, 9};
  SketchSolve s = solveSketch(entities, relations, {}, &drag);
  CHECK(s.solved);
  near(entities[1]["a"], 10, 0);   // still on the base line's end
  near(entities[1]["b"], 10, 9);   // follows the cursor up, but stays perpendicular
  near(entities[0]["b"], 10, 0);   // the dimensioned line did not move

  // Dragging a dimensioned point does nothing and says why.
  drag = {0, "b", 20, 20};
  s = solveSketch(entities, relations, {}, &drag);
  CHECK(!s.message.empty());
  near(entities[0]["b"], 10, 0);
}

TEST_CASE("sketch relations: stable entity ids survive reordering") {
  json entities = lines();
  entities[0]["id"] = "horizontal";
  entities[1]["id"] = "upright";
  const json relation = json::array({{{"type", "parallel"},
                                      {"a", {{"entity", "horizontal"}}},
                                      {"b", {{"entity", "upright"}}}}});
  std::swap(entities[0], entities[1]);
  applySketchRelations(entities, relation, {});
  REQUIRE(entities[0]["id"] == "upright");
  near(entities[0]["a"], -2.5, 7.5);
  near(entities[0]["b"], 2.5, 7.5);
}

TEST_CASE("sketch relations: unresolved stable entity ids are errors") {
  json entities = lines();
  const json relation = json::array({{{"type", "parallel"}, {"a", 0}, {"b", {{"entity", "deleted"}}}}});
  CHECK_THROWS_WITH(applySketchRelations(entities, relation, {}), "a sketch relation refers to a missing entity");
}

TEST_CASE("sketch relations: symmetry rejects missing entities") {
  json entities = lines();
  const json relation = json::array({{{"type", "symmetric"}, {"a", 0}, {"b", 9}, {"guide", 1}}});
  CHECK_THROWS_WITH(applySketchRelations(entities, relation, {}), "a sketch relation refers to a missing entity");
}

TEST_CASE("construction lines do not make profile loops and sketch frames are exposed") {
  auto kernel = makeOcctKernel();
  Engine engine(*kernel);
  Document document = parseDocument(R"({
    "version": 1,
    "features": [
      {"id": "s", "type": "sketch", "plane": "XZ", "entities": [
        {"type": "rectangle", "width": 20, "height": 10},
        {"type": "line", "a": [-20, 0], "b": [20, 0], "construction": true}
      ]},
      {"id": "base", "type": "extrude", "sketch": "s", "depth": 2}
    ]
  })");
  RebuildResult result = engine.rebuild(document);
  CHECK(result.ok());
  REQUIRE(result.sketchFrames.count("s") == 1);
  CHECK(result.sketchFrames["s"].normal.y == doctest::Approx(-1));
  CHECK(kernel->volume(result.body) == doctest::Approx(400));
}
