// Assemblies: several parts in one document, each with its own features, then placed.
#include <doctest/doctest.h>

#include <memory>

#include "engine.h"
#include "kernel.h"
#include "model.h"

using namespace cad;

namespace {

Kernel& kernel() {
  static std::unique_ptr<Kernel> k = makeOcctKernel();
  return *k;
}

const char* kTwoParts = R"({"version": 1, "units": "mm", "parameters": {"gap": 30},
  "parts": [{"id": "base", "name": "Base"}, {"id": "lid", "name": "Lid", "at": [0, 0, "gap"], "rotate": {"axis": "z", "angle": 90}}],
  "features": [
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 20}]},
    {"id": "b1", "type": "extrude", "sketch": "s1", "depth": 10},
    {"id": "s2", "type": "sketch", "part": "lid", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 20}]},
    {"id": "l1", "type": "extrude", "part": "lid", "sketch": "s2", "depth": 2},
    {"id": "h1", "type": "hole", "part": "lid", "plane": {"face": {"normal": "+z"}}, "points": [[0, 0]], "d": 4, "through": true},
    {"id": "f1", "type": "fillet", "edges": {"feature": "b1", "parallel": "z"}, "r": 2}]})";

}  // namespace

TEST_CASE("two parts: each builds on its own, the lid is moved and turned") {
  Engine e(kernel());
  auto r = e.rebuild(parseDocument(kTwoParts));
  REQUIRE(r.ok());
  REQUIRE(r.body);
  REQUIRE(r.parts.size() == 2);
  CHECK(r.parts[0].id == "base");
  CHECK(r.parts[1].name == "Lid");
  CHECK(r.parts[1].volume == doctest::Approx(40 * 20 * 2 - 3.14159265 * 4 * 2).epsilon(1e-4));
  // The lid's selectors ("+z" face for the hole) only saw the lid, not the taller base.
  for (const auto& f : r.features) CHECK(f.part == (f.id[0] == 's' && f.id == "s2" ? "lid" : f.id == "l1" || f.id == "h1" ? "lid" : "base"));
  // Face owners line up with the compound's faces, part by part.
  const auto& faces = kernel().faces(r.body);
  REQUIRE(faces.size() == r.faceOwner.size());
  CHECK(r.parts[1].faceStart == r.parts[0].faceCount);
  for (int i = r.parts[1].faceStart; i < r.parts[1].faceStart + r.parts[1].faceCount; ++i) {
    CHECK((r.faceOwner[i] == "l1" || r.faceOwner[i] == "h1"));
    CHECK(faces[i].centroid.z >= 29.9);  // placed at z = gap
  }
  // Turned 90 degrees: the lid is 20 wide in x and 40 in y.
  auto b = kernel().bounds(r.body);
  CHECK(b[1].z == doctest::Approx(32).epsilon(1e-6));
  CHECK(b[0].y == doctest::Approx(-20).epsilon(1e-6));
  // Each part reports its own placed box (the app adds them up instead of measuring the whole).
  CHECK(r.parts[1].bounds[0].z == doctest::Approx(30).epsilon(1e-6));
  CHECK(r.parts[1].bounds[1].y == doctest::Approx(20).epsilon(1e-6));
  CHECK(r.parts[0].bounds[1].z == doctest::Approx(10).epsilon(1e-6));
}

TEST_CASE("parts: a document without parts is unchanged; features default to the first part") {
  Engine e(kernel());
  auto r = e.rebuild(parseDocument(R"({"version": 1, "units": "mm", "features": [
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "r": 5}]},
    {"id": "b1", "type": "extrude", "sketch": "s1", "depth": 10}]})"));
  REQUIRE(r.ok());
  CHECK(r.parts.empty());
  CHECK(r.features[1].part.empty());
}

TEST_CASE("parts: errors") {
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "features": [
    {"id": "s1", "type": "sketch", "part": "lid", "plane": "XY", "entities": []}]})"),
                       doctest::Contains("not in \"parts\""), ParseError);
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "a"}, {"id": "b"}], "features": [
    {"id": "s1", "type": "sketch", "part": "a", "plane": "XY", "entities": [{"type": "circle", "r": 5}]},
    {"id": "b1", "type": "extrude", "part": "b", "sketch": "s1", "depth": 1}]})"),
                       doctest::Contains("features only build on features of their own part"), ParseError);
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "a"}, {"id": "a"}], "features": []})"),
                       doctest::Contains("used twice"), ParseError);
  // A bad placement is reported on the part, the rest still builds.
  Engine e(kernel());
  auto r = e.rebuild(parseDocument(R"({"version": 1, "parts": [{"id": "a", "at": [1, 2]}], "features": [
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "r": 5}]},
    {"id": "b1", "type": "extrude", "sketch": "s1", "depth": 1}]})"));
  REQUIRE(r.parts.size() == 1);
  CHECK(r.parts[0].error.find("[x, y, z]") != std::string::npos);
  CHECK(r.body);
}

TEST_CASE("parts: moving a part reuses every cached feature step") {
  Engine e(kernel());
  e.rebuild(parseDocument(kTwoParts));
  std::string moved = kTwoParts;
  moved.replace(moved.find("\"gap\": 30"), 9, "\"gap\": 50");
  auto r = e.rebuild(parseDocument(moved));
  REQUIRE(r.ok());
  CHECK(r.rebuilt == 0);
  CHECK(kernel().bounds(r.body)[1].z == doctest::Approx(52).epsilon(1e-6));
}

TEST_CASE("parts: a part's key changes exactly when its placed shape does") {
  Engine e(kernel());
  auto first = e.rebuild(parseDocument(kTwoParts));
  REQUIRE(first.parts.size() == 2);
  CHECK(!first.parts[0].key.empty());
  CHECK(first.parts[0].key != first.parts[1].key);

  // Nothing changed: both parts come back with the same keys (a viewer keeps both).
  auto same = e.rebuild(parseDocument(kTwoParts));
  CHECK(same.parts[0].key == first.parts[0].key);
  CHECK(same.parts[1].key == first.parts[1].key);

  // Moving the lid changes only the lid.
  std::string moved = kTwoParts;
  moved.replace(moved.find("\"gap\": 30"), 9, "\"gap\": 50");
  auto afterMove = e.rebuild(parseDocument(moved));
  CHECK(afterMove.parts[0].key == first.parts[0].key);
  CHECK(afterMove.parts[1].key != first.parts[1].key);

  // Editing a base feature changes only the base.
  std::string edited = moved;
  edited.replace(edited.find("\"depth\": 10"), 11, "\"depth\": 12");
  auto afterEdit = e.rebuild(parseDocument(edited));
  REQUIRE(afterEdit.ok());
  CHECK(afterEdit.parts[0].key != afterMove.parts[0].key);
  CHECK(afterEdit.parts[1].key == afterMove.parts[1].key);
  CHECK(afterEdit.parts[0].volume > afterMove.parts[0].volume);
  CHECK(afterEdit.parts[1].volume == doctest::Approx(afterMove.parts[1].volume));
}

TEST_CASE("parallel parts: the same result as one after the other") {
  Engine serial(kernel());
  auto a = serial.rebuild(parseDocument(kTwoParts));
  auto other = makeOcctKernel();
  Engine parallel(*other);
  parallel.setParallel([] { return makeOcctKernel(); }, 4);
  auto b = parallel.rebuild(parseDocument(kTwoParts));
  REQUIRE(b.ok());
  REQUIRE(a.features.size() == b.features.size());
  for (size_t i = 0; i < a.features.size(); ++i) {
    CHECK(a.features[i].id == b.features[i].id);  // statuses stay in document order
    CHECK(a.features[i].status == b.features[i].status);
  }
  REQUIRE(b.parts.size() == 2);
  for (size_t i = 0; i < 2; ++i) CHECK(a.parts[i].volume == doctest::Approx(b.parts[i].volume).epsilon(1e-9));
  CHECK(a.faceOwner == b.faceOwner);
  CHECK(b.rebuilt == int(b.features.size()));
  auto c = parallel.rebuild(parseDocument(kTwoParts));
  CHECK(c.reused == int(c.features.size()));
}

TEST_CASE("instances: one part built once, placed several times") {
  const char* text = R"({"version": 1, "units": "mm",
  "parts": [{"id": "plate", "name": "Plate"}, {"id": "screw", "name": "Screw 1", "at": [10, 0, 5]},
            {"id": "screw_2", "name": "Screw 2", "instance_of": "screw", "at": [-10, 0, 5]},
            {"id": "screw_3", "name": "Screw 3", "instance_of": "screw", "at": [0, 10, 5], "rotate": {"axis": "x", "angle": 180}}],
  "features": [
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 40}]},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 5},
    {"id": "s2", "type": "sketch", "part": "screw", "plane": "XY", "entities": [{"type": "circle", "r": 1.5}]},
    {"id": "e2", "type": "extrude", "part": "screw", "sketch": "s2", "depth": 8}]})";
  Engine e(kernel());
  auto r = e.rebuild(parseDocument(text));
  REQUIRE(r.ok());
  REQUIRE(r.parts.size() == 4);
  CHECK(r.rebuilt == 4);  // the screw's features ran once
  CHECK(r.parts[2].instanceOf == "screw");
  CHECK(r.parts[2].volume == doctest::Approx(r.parts[1].volume).epsilon(1e-9));
  CHECK(r.parts[3].faceCount == r.parts[1].faceCount);
  CHECK(r.faceOwner[size_t(r.parts[2].faceStart)] == "e2");  // its faces come from the screw's features
  std::vector<int> ids;
  for (int i = r.parts[3].faceStart; i < r.parts[3].faceStart + r.parts[3].faceCount; ++i) ids.push_back(i);
  auto b = kernel().faceBounds(r.body, ids);
  CHECK(b[0].z == doctest::Approx(-3).epsilon(1e-6));  // turned over, then lifted to z = 5
  CHECK((b[0].y + b[1].y) / 2 == doctest::Approx(10).epsilon(1e-6));
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "a"}, {"id": "b", "instance_of": "a"}], "features": [
    {"id": "s", "type": "sketch", "part": "b", "plane": "XY", "entities": []}]})"),
                       doctest::Contains("is an instance"), ParseError);
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "a"}, {"id": "b", "instance_of": "a"}, {"id": "c", "instance_of": "b"}], "features": []})"),
                       doctest::Contains("instances of instances"), ParseError);
}
