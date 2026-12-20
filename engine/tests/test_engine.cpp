// Geometry tests: the rebuild engine on the OpenCascade kernel.
#include <doctest/doctest.h>

#include <cmath>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>

#include "engine.h"
#include "selectors.h"
#include "kernel.h"
#include "model.h"

using namespace cad;

namespace {

const double kPi = 3.14159265358979323846;

Kernel& kernel() {
  static std::unique_ptr<Kernel> k = makeOcctKernel();
  return *k;
}

// Builds a document from parameters + a features array (JSON text).
Document doc(const std::string& features, const std::string& params = "{}", const std::string& extra = "") {
  return parseDocument("{\"version\": 1, \"units\": \"mm\", \"parameters\": " + params + extra +
                       ", \"features\": " + features + "}");
}

const FeatureStatus& status(const RebuildResult& r, const std::string& id) {
  for (const auto& f : r.features) {
    if (f.id == id) return f;
  }
  FAIL("no feature " << id);
  static FeatureStatus none;
  return none;
}

bool selectsEdge(Kernel& k, const State& st, const json& selector, int edge) {
  auto picked = selectEdges(k, st, selector, {});
  return std::find(picked.begin(), picked.end(), edge) != picked.end();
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

RebuildResult build(Engine& e, const Document& d, bool expectOk = true) {
  RebuildResult r = e.rebuild(d);
  INFO(report(r));
  if (expectOk) {
    CHECK(r.ok());
    REQUIRE(r.body);
    CHECK(kernel().isValid(r.body));
  }
  return r;
}

const char* kBox = R"(
  {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": "w", "height": "h"}]},
  {"id": "base", "type": "extrude", "sketch": "s1", "depth": "t"})";
const char* kBoxParams = R"({"w": 40, "h": 30, "t": 10})";

}  // namespace

TEST_CASE("box: rectangle + extrude") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + "]", kBoxParams));
  CHECK(kernel().volume(r.body) == doctest::Approx(12000));
  CHECK(kernel().faces(r.body).size() == 6);
  CHECK(kernel().edges(r.body).size() == 12);
  auto b = kernel().bounds(r.body);
  CHECK(b[0].x == doctest::Approx(-20).epsilon(1e-6));
  CHECK(b[1].z == doctest::Approx(10).epsilon(1e-6));
  for (const auto& o : r.faceOwner) CHECK(o == "base");
}

TEST_CASE("through-all cut hole, and face ownership after the cut") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [5, 0], "r": 5}]},
    {"id": "cut1", "type": "extrude", "sketch": "s2", "through_all": true, "op": "cut"}])",
                        kBoxParams));
  CHECK(kernel().volume(r.body) == doctest::Approx(12000 - kPi * 25 * 10));
  const auto& faces = kernel().faces(r.body);
  REQUIRE(faces.size() == r.faceOwner.size());
  int cylinders = 0;
  for (size_t i = 0; i < faces.size(); ++i) {
    if (faces[i].kind == SurfaceKind::Cylinder) {
      ++cylinders;
      CHECK(r.faceOwner[i] == "cut1");
    } else {
      CHECK(r.faceOwner[i] == "base");
    }
  }
  CHECK(cylinders >= 1);
}

TEST_CASE("fillet adds faces owned by the fillet") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + R"(,
    {"id": "round", "type": "fillet", "edges": {"feature": "base", "at": "+z"}, "r": 2}])",
                        kBoxParams));
  const auto& faces = kernel().faces(r.body);
  CHECK(faces.size() == 10);
  int filletFaces = 0;
  for (size_t i = 0; i < faces.size(); ++i) {
    if (r.faceOwner[i] == "round") {
      ++filletFaces;
      CHECK(faces[i].kind == SurfaceKind::Cylinder);
    }
  }
  CHECK(filletFaces == 4);
  // 4 edges of 40/30 length lose (4 - pi) * r^2 of cross-section each
  CHECK(kernel().volume(r.body) == doctest::Approx(12000 - (4 - kPi) * (2 * 40 + 2 * 30)).epsilon(1e-3));
}

TEST_CASE("chamfer") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + R"(,
    {"id": "ch", "type": "chamfer", "edges": {"parallel": "z"}, "d": 1}])",
                        kBoxParams));
  CHECK(kernel().faces(r.body).size() == 10);
  CHECK(kernel().volume(r.body) == doctest::Approx(12000 - 4 * 0.5 * 10));
}

TEST_CASE("changing a parameter only rebuilds from the first feature using it") {
  Engine e(kernel());
  std::string features = std::string("[") + kBox + R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "d": "hole_d"}]},
    {"id": "cut1", "type": "extrude", "sketch": "s2", "through_all": true, "op": "cut"}])";
  auto r1 = build(e, doc(features, R"({"w": 40, "h": 30, "t": 10, "hole_d": 6})"));
  CHECK(r1.rebuilt == 4);
  CHECK(r1.reused == 0);

  auto r2 = build(e, doc(features, R"({"w": 40, "h": 30, "t": 10, "hole_d": 8})"));
  CHECK(r2.reused == 2);
  CHECK(r2.rebuilt == 2);
  CHECK(status(r2, "base").cached);
  CHECK_FALSE(status(r2, "cut1").cached);
  CHECK(kernel().volume(r2.body) == doctest::Approx(12000 - kPi * 16 * 10));

  auto r3 = build(e, doc(features, R"({"w": 40, "h": 30, "t": 10, "hole_d": 8})"));
  CHECK(r3.reused == 4);
  CHECK(r3.rebuilt == 0);

  auto r4 = build(e, doc(features, R"({"w": 50, "h": 30, "t": 10, "hole_d": 8})"));
  CHECK(r4.rebuilt == 4);
}

TEST_CASE("a failing fillet reports a suggestion; later features still run") {
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 10},
    {"id": "big", "type": "fillet", "edges": {"at": "+z"}, "r": 12},
    {"id": "h1", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[0, 0]], "size": "M3", "through": true},
    {"id": "after", "type": "fillet", "edges": {"feature": "big"}, "r": 1}])"),
                 false);
  INFO(report(r));
  const auto& big = status(r, "big");
  CHECK(big.status == "error");
  CHECK(big.message.find("fillet r=12 failed") != std::string::npos);
  CHECK(big.suggestion.find("largest radius that works on these edges is about") != std::string::npos);
  double suggested = std::stod(big.suggestion.substr(big.suggestion.find("about ") + 6));
  CHECK(suggested > 0);
  CHECK(suggested < 12);
  CHECK(big.fix["path"] == "r");
  CHECK(big.fix["value"].get<double>() == doctest::Approx(suggested));
  CHECK(status(r, "h1").status == "ok");
  CHECK(status(r, "after").status == "error");
  CHECK(status(r, "after").message.find("depends on big, which failed") != std::string::npos);
  REQUIRE(r.body);
  CHECK(kernel().isValid(r.body));
  CHECK(kernel().volume(r.body) == doctest::Approx(4000 - kPi * 1.7 * 1.7 * 10));

  // The suggested radius really works.
  Engine e2(kernel());
  build(e2, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 10},
    {"id": "big", "type": "fillet", "edges": {"at": "+z"}, "r": )" + std::to_string(suggested) + "}]"));
}

TEST_CASE("sketch corner rounds: polygon and path corners, lines and arcs") {
  // A rounded polygon is the same as a rectangle with corner radius.
  Engine e(kernel());
  auto poly = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "polygon", "points": [[0, 0], [20, 0], [20, 10], [0, 10]], "r": 2}]},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 1}])"));
  CHECK(kernel().volume(poly.body) == doctest::Approx(200 - (4 - kPi) * 4).epsilon(1e-9));

  // Path: "r" on a segment rounds its end corner; on the last one, the corner at the start.
  Engine e2(kernel());
  auto path = build(e2, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "path", "start": [0, 0], "segments": [
      {"line": [20, 0], "r": 2}, {"line": [20, 10]}, {"line": [0, 10]}, {"line": [0, 0], "r": 3}]}]},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 1}])"));
  CHECK(kernel().volume(path.body) == doctest::Approx(200 - (1 - kPi / 4) * (4 + 9)).epsilon(1e-9));

  // A line meeting an arc: a half disc (r 10) with both corners rounded (r 2). The round's center
  // is 2 from the diameter and 8 from the disc's center, so it touches the arc at radius 10.
  Engine e3(kernel());
  auto half = build(e3, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "path", "start": [-10, 0], "segments": [
      {"line": [10, 0], "r": 2}, {"arc": {"through": [0, 10], "to": [-10, 0]}, "r": 2}]}]},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 1}])"));
  // Each corner loses: the disc's sector from the corner to the arc tangent point (angle t), minus
  // the polygon origin - line tangent point - round center - arc tangent point (area cx * r / 2),
  // minus the round's own sector between its two tangent points (angle 90 deg + t).
  const double r = 2, cx = std::sqrt(64.0 - r * r), t = std::atan2(r, cx);
  const double corner = 50 * t - 0.5 * cx * r - 0.5 * r * r * (kPi / 2 + t);
  CHECK(kernel().volume(half.body) == doctest::Approx(kPi * 50 - 2 * corner).epsilon(1e-6));

  // A radius that doesn't fit says so.
  Engine e4(kernel());
  auto big = build(e4, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "polygon", "points": [[0, 0], [20, 0], [20, 10], [0, 10]], "r": 6}]},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 1}])"),
                   false);
  CHECK(status(big, "s1").message.find("overlap") != std::string::npos);
}

TEST_CASE("a failed boolean leaves the kernel usable for the features after it") {
  // The caps' outer arcs lie on the bore's cylinder, so their union fails (BOPAlgo builder).
  // With parallel booleans that failure corrupted OCCT's state: the next cut through the lug
  // crashed the engine ("stack smashing detected") or hung.
  auto features = [](bool caps) {
    std::string s = R"([
    {"id": "s_lug", "type": "sketch", "plane": {"origin": [0, -8, 0], "normal": [0, -1, 0], "xdir": [1, 0, 0]},
     "entities": [{"type": "path", "start": [-15, 14], "segments": [{"arc": {"through": [-21, 8], "to": [-15, 2]}},
                  {"line": [0, -12]}, {"line": [0, 14]}, {"line": [-15, 14]}]}]},
    {"id": "lug", "type": "extrude", "sketch": "s_lug", "depth": 19, "reverse": true},
    {"id": "s_tube", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "r": 11}]},
    {"id": "tube", "type": "extrude", "sketch": "s_tube", "depth": 20},
    {"id": "s_bore", "type": "sketch", "plane": {"origin": [0, 0, 20], "normal": [0, 0, 1], "xdir": [1, 0, 0]},
     "entities": [{"type": "circle", "r": 10}]},
    {"id": "bore", "type": "extrude", "sketch": "s_bore", "depth": 18, "op": "cut", "reverse": true},)";
    if (caps) s += R"(
    {"id": "s_cap", "type": "sketch", "plane": {"origin": [0, 0, 5], "normal": [0, 0, 1], "xdir": [1, 0, 0]}, "entities": [
     {"type": "path", "start": [-7.141, 7], "segments": [{"line": [4.5826, 7]},
      {"arc": {"through": [7.322, 6.183], "to": [9.1652, 4]}}, {"arc": {"through": [0, 10], "to": [-7.141, 7]}}]},
     {"type": "path", "start": [-9.165, -4], "segments": [{"line": [4.899, -4]},
      {"arc": {"through": [8.772, -2.162], "to": [9.798, 2]}}, {"arc": {"through": [0, -10], "to": [-9.165, -4]}}]}]},
    {"id": "cap", "type": "extrude", "sketch": "s_cap", "depth": 2},)";
    return s + R"(
    {"id": "s_pin", "type": "sketch", "plane": {"origin": [-15, -15, 8], "normal": [0, 1, 0], "xdir": [1, 0, 0]},
     "entities": [{"type": "circle", "r": 4}]},
    {"id": "pin", "type": "extrude", "sketch": "s_pin", "depth": 30, "op": "cut"}])";
  };
  Engine e(kernel());
  auto r = build(e, doc(features(true)), false);
  INFO(report(r));
  CHECK(status(r, "cap").status == "error");
  CHECK(status(r, "pin").status == "ok");
  REQUIRE(r.body);
  CHECK(kernel().isValid(r.body));

  Engine e2(kernel());
  auto without = build(e2, doc(features(false)));
  CHECK(kernel().volume(r.body) == doctest::Approx(kernel().volume(without.body)));
}

TEST_CASE("shell: a shell that changes nothing is an error, not a silent no-op") {
  // An eye lug (arc into a tangent line). OCCT 7.9 "shells" it with the top face removed by
  // returning the solid unchanged.
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s_lug", "type": "sketch", "plane": {"origin": [0, -8, 0], "normal": [0, -1, 0], "xdir": [1, 0, 0]},
     "entities": [{"type": "path", "start": [-15, 6], "segments": [{"arc": {"through": [-21, 0], "to": [-19.577, -3.879]}},
                  {"line": [0, -26.979]}, {"line": [0, 6]}, {"line": [-15, 6]}]}]},
    {"id": "lug", "type": "extrude", "sketch": "s_lug", "depth": 19, "reverse": true},
    {"id": "sh", "type": "shell", "faces": {"normal": "+z", "at": "+z"}, "thickness": 1}])"),
                 false);
  INFO(report(r));
  const auto& sh = status(r, "sh");
  if (sh.status == "ok") {
    // A future OCCT may really shell it: then the volume must have changed.
    Engine e2(kernel());
    auto solid = build(e2, doc(R"([
      {"id": "s_lug", "type": "sketch", "plane": {"origin": [0, -8, 0], "normal": [0, -1, 0], "xdir": [1, 0, 0]},
       "entities": [{"type": "path", "start": [-15, 6], "segments": [{"arc": {"through": [-21, 0], "to": [-19.577, -3.879]}},
                    {"line": [0, -26.979]}, {"line": [0, 6]}, {"line": [-15, 6]}]}]},
      {"id": "lug", "type": "extrude", "sketch": "s_lug", "depth": 19, "reverse": true}])"));
    CHECK(kernel().volume(r.body) < kernel().volume(solid.body) - 1);
  } else {
    CHECK(sh.message.find("changed nothing") != std::string::npos);
  }
}

TEST_CASE("shell: open top box") {
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 30}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 20},
    {"id": "sh", "type": "shell", "faces": {"normal": "+z"}, "thickness": 2}])"));
  CHECK(kernel().volume(r.body) == doctest::Approx(40 * 30 * 20 - 36 * 26 * 18));
  // Outside faces keep their owner; the new inside faces belong to the shell.
  const auto& faces = kernel().faces(r.body);
  int base = 0, sh = 0;
  for (size_t i = 0; i < faces.size(); ++i) (r.faceOwner[i] == "base" ? base : sh)++;
  CHECK(base == 5);
  CHECK(sh == 6);  // 5 inner walls + the rim
}

TEST_CASE("pre-feature states are retained only for picking features") {
  Engine e(kernel());
  auto r = e.rebuild(doc(std::string("[") + kBox + R"(,
    {"id": "round", "type": "fillet", "edges": {"parallel": "z"}, "r": 1},
    {"id": "bevel", "type": "chamfer", "edges": {"parallel": "z"}, "d": 1},
    {"id": "hollow", "type": "shell", "faces": {"normal": "+z"}, "thickness": 1}])",
                         kBoxParams));
  INFO(report(r));
  CHECK(r.before.size() == 3);
  CHECK(r.before.count("round") == 1);
  CHECK(r.before.count("bevel") == 1);
  CHECK(r.before.count("hollow") == 1);
  CHECK(r.before.count("s1") == 0);
  CHECK(r.before.count("base") == 0);
}

TEST_CASE("revolve: washer") {
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XZ", "entities": [{"type": "rectangle", "corner": [10, 0], "width": 10, "height": 5}]},
    {"id": "rev", "type": "revolve", "sketch": "s1", "axis": "y"}])"));
  CHECK(kernel().volume(r.body) == doctest::Approx(kPi * (400 - 100) * 5));
  auto b = kernel().bounds(r.body);
  CHECK(b[1].z == doctest::Approx(5).epsilon(1e-6));  // front plane: sketch y = world Z

  Engine e2(kernel());
  auto half = build(e2, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XZ", "entities": [{"type": "rectangle", "corner": [10, 0], "width": 10, "height": 5}]},
    {"id": "rev", "type": "revolve", "sketch": "s1", "axis": "y", "angle": 90}])"));
  CHECK(kernel().volume(half.body) == doctest::Approx(kPi * (400 - 100) * 5 / 4));
}

TEST_CASE("M3 clearance hole through a plate, on its top face") {
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}]},
    {"id": "plate", "type": "extrude", "sketch": "s1", "depth": 5},
    {"id": "h", "type": "hole", "plane": {"face": {"feature": "plate", "normal": "+z"}},
     "points": [[0, 0], [6, 6]], "size": "M3", "through": true},
    {"id": "tap", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[-6, -6]], "size": "M3", "kind": "tap", "depth": 3}])"));
  double clear = kPi * 1.7 * 1.7 * 5;
  double tap = kPi * 1.25 * 1.25 * 3;
  CHECK(kernel().volume(r.body) == doctest::Approx(2000 - 2 * clear - tap));
}

TEST_CASE("sketch on the top face + boss") {
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 10},
    {"id": "s2", "type": "sketch", "plane": {"face": {"feature": "base", "normal": "+z"}},
     "entities": [{"type": "circle", "center": [0, 0], "r": 3}]},
    {"id": "boss", "type": "extrude", "sketch": "s2", "depth": 5}])"));
  CHECK(kernel().volume(r.body) == doctest::Approx(4000 + kPi * 9 * 5));
  auto b = kernel().bounds(r.body);
  CHECK(b[1].z == doctest::Approx(15).epsilon(1e-6));
  CHECK(kernel().solidCount(r.body) == 1);
  // The boss top is owned by the boss; fillet its rim by rule.
  Engine e2(kernel());
  auto r2 = build(e2, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 10},
    {"id": "s2", "type": "sketch", "plane": {"face": {"feature": "base", "normal": "+z"}},
     "entities": [{"type": "circle", "center": [0, 0], "r": 3}]},
    {"id": "boss", "type": "extrude", "sketch": "s2", "depth": 5},
    {"id": "rim", "type": "fillet", "edges": {"feature": "boss", "type": "circle", "at": "+z"}, "r": 1}])"));
  CHECK(kernel().volume(r2.body) < kernel().volume(r.body));
}

TEST_CASE("STEP export and re-import keep the volume") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "r": 4}]},
    {"id": "cut1", "type": "extrude", "sketch": "s2", "through_all": true, "op": "cut"},
    {"id": "round", "type": "fillet", "edges": {"parallel": "z", "type": "line"}, "r": 3}])",
                        kBoxParams));
  auto path = (std::filesystem::temp_directory_path() / "cadengine_test_roundtrip.step").string();
  kernel().writeStep(r.body, path, "roundtrip");
  Shape back = kernel().readStep(path);
  CHECK(kernel().volume(back) == doctest::Approx(kernel().volume(r.body)).epsilon(1e-6));
  std::ifstream in(path);
  std::stringstream ss;
  ss << in.rdbuf();
  in.close();
  CHECK(ss.str().find("MILLI") != std::string::npos);
  CHECK(ss.str().find("'roundtrip'") != std::string::npos);
  std::filesystem::remove(path);

  auto stl = (std::filesystem::temp_directory_path() / "cadengine_test.stl").string();
  kernel().writeStl(r.body, stl, 0.05);
  CHECK(std::filesystem::file_size(stl) > 84);
  std::filesystem::remove(stl);
}

TEST_CASE("rollback and suppress") {
  Engine e(kernel());
  std::string features = std::string("[") + kBox + R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "r": 5}]},
    {"id": "cut1", "type": "extrude", "sketch": "s2", "through_all": true, "op": "cut"}])";
  auto r = build(e, doc(features, kBoxParams, R"(, "rollback": "base")"));
  CHECK(kernel().volume(r.body) == doctest::Approx(12000));
  CHECK(status(r, "s2").status == "skipped");
  CHECK(status(r, "cut1").status == "skipped");

  std::string suppressed = std::string("[") + kBox + R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "r": 5}], "suppressed": true},
    {"id": "cut1", "type": "extrude", "sketch": "s2", "through_all": true, "op": "cut"}])";
  auto r2 = e.rebuild(doc(suppressed, kBoxParams));
  CHECK(status(r2, "s2").status == "skipped");
  CHECK(status(r2, "cut1").status == "error");
  CHECK(status(r2, "cut1").message.find("suppressed") != std::string::npos);
  CHECK(kernel().volume(r2.body) == doctest::Approx(12000));
}

TEST_CASE("clear errors") {
  Engine e(kernel());
  auto r = e.rebuild(doc(std::string("[") + kBox + R"(,
    {"id": "f1", "type": "fillet", "edges": {"type": "circle"}, "r": 1},
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 4, "height": 4, "r": 3}]},
    {"id": "s3", "type": "sketch", "plane": "XY", "entities": [{"type": "path", "start": [0, 0], "segments": [{"line": [5, 0]}, {"line": [5, 5]}]}]},
    {"id": "away", "type": "extrude", "sketch": "s1", "depth": 5, "op": "cut"},
    {"id": "h", "type": "hole", "plane": "XY", "points": [[0, 0]], "size": "M7", "depth": 3}])",
                         kBoxParams));
  INFO(report(r));
  CHECK(status(r, "f1").status == "error");
  CHECK(status(r, "f1").message.find("matched no edges") != std::string::npos);
  CHECK(status(r, "f1").suggestion.find("12 edges") != std::string::npos);
  CHECK(status(r, "s2").suggestion.find("between 0 and 2") != std::string::npos);
  CHECK(status(r, "s3").message.find("does not end where it starts") != std::string::npos);
  CHECK(status(r, "away").status == "ok");
  CHECK(status(r, "away").warning.find("removes nothing") != std::string::npos);
  CHECK(status(r, "h").suggestion.find("M3") != std::string::npos);
  CHECK(kernel().volume(r.body) == doctest::Approx(12000));
}

TEST_CASE("sketch loops: nesting makes holes, rounded rectangles, paths with arcs") {
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [
      {"type": "rectangle", "width": 40, "height": 40, "r": 5},
      {"type": "circle", "r": 10},
      {"type": "circle", "r": 4}]},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 2}])"));
  double plate = 40 * 40 - (4 - kPi) * 25;
  double ring = kPi * 100;   // hole
  double island = kPi * 16;  // solid again inside the hole
  CHECK(kernel().volume(r.body) == doctest::Approx((plate - ring + island) * 2));
  CHECK(kernel().solidCount(r.body) == 2);

  Engine e2(kernel());
  auto d = build(e2, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [
      {"type": "path", "start": [-10, 0], "segments": [{"line": [10, 0]}, {"arc": {"through": [0, 10], "to": [-10, 0]}}]}]},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 1, "direction": "both"}])"));
  CHECK(kernel().volume(d.body) == doctest::Approx(kPi * 100 / 2));
  auto b = kernel().bounds(d.body);
  CHECK(b[0].z == doctest::Approx(-0.5).epsilon(1e-6));
}

TEST_CASE("sketch while drawing: empty, points and open contours shape nothing") {
  Engine e(kernel());
  // A new sketch starts empty: it builds (so the editor gets its plane) but has no profile.
  auto r = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XZ", "entities": []},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 2}])"), false);
  CHECK(status(r, "s1").status == "ok");
  CHECK(r.sketchFrames.count("s1") == 1);
  CHECK(status(r, "e1").status == "error");
  CHECK(status(r, "e1").message.find("no closed profile") != std::string::npos);
  // Points, centerlines and an open chain of lines sit next to a closed profile.
  Engine e2(kernel());
  auto d = build(e2, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [
      {"type": "point", "at": [3, 3]},
      {"type": "line", "a": [-20, 0], "b": [20, 0]},
      {"type": "path", "open": true, "start": [0, 0], "segments": [{"line": [5, 0]}, {"line": [5, 5]}]},
      {"type": "path", "start": [0, 0], "segments": [{"line": [10, 0]}, {"line": [10, 10]}, {"line": [0, 10]}, {"line": [0, 0]}]}]},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 1}])"));
  CHECK(kernel().volume(d.body) == doctest::Approx(100));
}

TEST_CASE("reference planes and axes") {
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 10},
    {"id": "Plane1", "type": "plane", "plane": "XY", "offset": 15},
    {"id": "s2", "type": "sketch", "plane": "Plane1", "entities": [{"type": "circle", "r": 2}]},
    {"id": "post", "type": "extrude", "sketch": "s2", "depth": 5, "direction": "reverse"},
    {"id": "Axis1", "type": "axis", "points": [[5, 5, 0], [5, 5, 1]]},
    {"id": "Plane2", "type": "plane", "plane": "YZ", "axis": "z", "angle": 90},
    {"id": "tilted", "type": "plane", "points": [[0, 0, 0], [1, 0, 0], [0, 1, 1]]}])"));
  CHECK(status(r, "post").status == "ok");
  CHECK(r.sketchFrames.at("Plane1").origin.z == doctest::Approx(15));
  auto b = kernel().bounds(r.body);
  CHECK(b[1].z == doctest::Approx(15).epsilon(1e-6));
  CHECK(kernel().volume(r.body) == doctest::Approx(4000 + kPi * 4 * 5).epsilon(1e-6));
  CHECK(r.refAxes.at("Axis1").first.x == doctest::Approx(5));
  CHECK(std::abs(r.sketchFrames.at("Plane2").normal.y) == doctest::Approx(1));  // YZ turned 90° about z
  CHECK(std::abs(r.sketchFrames.at("tilted").normal.z) == doctest::Approx(std::sqrt(0.5)));
  // A circular pattern about a reference axis.
  Engine e2(kernel());
  auto pat = build(e2, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [10, 0], "r": 1}]},
    {"id": "pin", "type": "extrude", "sketch": "s1", "depth": 2},
    {"id": "Axis1", "type": "axis", "axis": "z"},
    {"id": "ring", "type": "circular_pattern", "features": ["pin"], "axis": "Axis1", "count": 4}])"));
  CHECK(status(pat, "ring").status == "ok");
  CHECK(kernel().solidCount(pat.body) == 4);
  // A plane that is not an earlier feature is refused when the document is read.
  Engine e3(kernel());
  CHECK_THROWS(build(e3, doc(R"([{"id": "s1", "type": "sketch", "plane": "Nope", "entities": []}])"), false));
}

TEST_CASE("hole with a counterbore") {
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 10},
    {"id": "h", "type": "hole", "plane": {"face": {"feature": "base", "normal": "+z"}}, "points": [[0, 0]],
     "d": 4, "through": true, "cbore_d": 8, "cbore_depth": 3}])"));
  CHECK(status(r, "h").status == "ok");
  CHECK(kernel().volume(r.body) == doctest::Approx(4000 - kPi * 4 * 7 - kPi * 16 * 3).epsilon(1e-6));
}

TEST_CASE("mesh has per-face ranges") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "r": 5}]},
    {"id": "cut1", "type": "extrude", "sketch": "s2", "through_all": true, "op": "cut"}])",
                        kBoxParams));
  Mesh m = kernel().mesh(r.body, 0.05);
  CHECK(m.faceRanges.size() == kernel().faces(r.body).size());
  CHECK(m.positions.size() == m.normals.size());
  CHECK(m.indices.size() % 3 == 0);
  size_t total = 0;
  for (auto& fr : m.faceRanges) {
    CHECK(fr[1] > 0);
    total += fr[1];
  }
  CHECK(total == m.indices.size());
  for (auto i : m.indices) CHECK(i < m.positions.size() / 3);
  // Top face normals point up.
  const auto& faces = kernel().faces(r.body);
  for (size_t f = 0; f < faces.size(); ++f) {
    if (faces[f].kind != SurfaceKind::Plane || faces[f].normal.z < 0.9) continue;
    uint32_t idx = m.indices[m.faceRanges[f][0]];
    CHECK(m.normals[idx * 3 + 2] > 0.9f);
    // Triangle winding agrees with the normal.
    uint32_t a = m.indices[m.faceRanges[f][0]], b = m.indices[m.faceRanges[f][0] + 1], c = m.indices[m.faceRanges[f][0] + 2];
    auto P = [&](uint32_t i) { return Vec3{m.positions[i * 3], m.positions[i * 3 + 1], m.positions[i * 3 + 2]}; };
    CHECK(cross(P(b) - P(a), P(c) - P(a)).z > 0);
  }
}

TEST_CASE("examples build cleanly") {
  for (const char* name : {"bracket", "knob", "enclosure", "flange", "box_and_lid"}) {
    CAPTURE(name);
    Engine e(kernel());
    auto r = build(e, loadDocument(std::string(CADENGINE_EXAMPLES_DIR) + "/" + name + ".cad.json"));
    for (const auto& f : r.features) CHECK(f.warning.empty());
  }
}

TEST_CASE("renaming a feature reuses the cache") {
  Engine e(kernel());
  build(e, doc(std::string("[") + kBox + "]", kBoxParams));
  std::string renamed = std::string("[") + kBox + "]";
  renamed.replace(renamed.find("\"id\": \"base\""), 12, "\"id\": \"base\", \"name\": \"Plate\"");
  auto r = build(e, doc(renamed, kBoxParams));
  CHECK(r.reused == 2);
  CHECK(status(r, "base").name == "Plate");
}

TEST_CASE("STEP import keeps the file's colors and component names") {
  // tests/fixtures/colored_assembly.step (made by make_colored_assembly.cpp): a board assembly with
  // a red chip used twice (U1, U2), a blue resistor R1 with a green top face, and an uncolored J1.
  const std::string file = std::string(CADENGINE_TEST_DATA_DIR) + "/colored_assembly.step";
  std::vector<FaceLookPtr> looks;
  Shape s = kernel().readStep(file, &looks);
  REQUIRE(looks.size() == kernel().faces(s).size());
  CHECK(looks.size() == 24);
  std::map<std::string, int> perComponent;
  int red = 0, blue = 0, green = 0, plain = 0;
  for (const auto& l : looks) {
    REQUIRE(l);
    ++perComponent[l->component];
    if (!l->colored) ++plain;
    else if (l->r > 0.5f && l->g < 0.2f && l->b < 0.2f) ++red;
    else if (l->b > 0.5f && l->r < 0.2f && l->g < 0.2f) ++blue;
    else if (l->g > 0.5f && l->r < 0.2f && l->b < 0.2f) ++green;
  }
  CHECK(perComponent["U1 \xC2\xB7 QFN-16"] == 6);
  CHECK(perComponent["U2 \xC2\xB7 QFN-16"] == 6);
  CHECK(perComponent["R1 \xC2\xB7 R_0402"] == 6);
  CHECK(perComponent["J1 \xC2\xB7 PinHeader"] == 6);
  CHECK(red == 12);
  CHECK(blue == 5);
  CHECK(green == 1);
  CHECK(plain == 6);
  // Without `looks` it is the same shape.
  CHECK(kernel().faces(kernel().readStep(file)).size() == 24);
}

TEST_CASE("import: colors and names stay on the faces through later features") {
  std::string file = std::string(CADENGINE_TEST_DATA_DIR) + "/colored_assembly.step";
  for (char& c : file) if (c == '\\') c = '/';
  Engine e(kernel());
  // A hole through U1 (at x 0..3): its faces keep U1's look, the hole's own faces have none.
  auto r = build(e, doc(R"([{"id": "board", "type": "import", "file": ")" + file + R"("},
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [1.5, 1.5], "r": 0.5}]},
    {"id": "cut1", "type": "extrude", "sketch": "s1", "through_all": true, "op": "cut"}])"));
  CHECK(status(r, "cut1").status == "ok");
  // An assembly is many bodies by nature: importing one is not worth a warning.
  CHECK(status(r, "board").warning.empty());
  REQUIRE(r.faceLook.size() == r.faceOwner.size());
  int u1 = 0, bare = 0;
  for (size_t i = 0; i < r.faceLook.size(); ++i) {
    if (r.faceLook[i] && r.faceLook[i]->component == "U1 \xC2\xB7 QFN-16") ++u1;
    if (!r.faceLook[i]) {
      ++bare;
      CHECK(r.faceOwner[i] == "cut1");
    }
  }
  CHECK(u1 == 6);
  CHECK(bare >= 1);

  // Selecting a component's faces, and where it is.
  State st;
  st.body = r.body;
  st.faceOwner = r.faceOwner;
  st.faceLook = r.faceLook;
  auto j1 = selectFaces(kernel(), st, json::parse(R"({"component": "J1"})"), {});
  CHECK(j1.size() == 6);
  auto box = kernel().faceBounds(r.body, j1);
  CHECK(box[0].x == doctest::Approx(30).epsilon(1e-6));  // J1 was placed at x = 30, a 2 x 2 x 4 box
  CHECK(box[1].z == doctest::Approx(4).epsilon(1e-6));
  CHECK(selectFaces(kernel(), st, json::parse(R"({"component": "U2", "normal": "+z"})"), {}).size() == 1);
  try {
    selectFaces(kernel(), st, json::parse(R"({"component": "Q9"})"), {});
    FAIL("no error");
  } catch (const FeatureError& e) {
    CHECK(std::string(e.suggestion).find("J1") != std::string::npos);
  }
}

TEST_CASE("STEP import: a solid with a void (BREP_WITH_VOIDS) loads as its outer shell") {
  // OCCT 7.9 can crash on such solids (seen in the ESP32-S3-MINI-1 model), so the reader drops
  // the void: the cavity is inside the solid and can't be seen from outside.
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + "]", kBoxParams));
  Shape cavity = kernel().cylinder({0, 0, 3}, {0, 0, 1}, 2, 4);  // fully inside the box
  Shape hollow = kernel().boolean(r.body, cavity, Kernel::Bool::Cut).shape;
  REQUIRE(kernel().volume(hollow) < kernel().volume(r.body));
  auto path = (std::filesystem::temp_directory_path() / "cadengine_test_voids.step").string();
  kernel().writeStep(hollow, path, "hollow");
  {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    CHECK(ss.str().find("BREP_WITH_VOIDS") != std::string::npos);
  }
  Shape back = kernel().readStep(path);
  CHECK(kernel().solidCount(back) == 1);
  CHECK(kernel().isValid(back));
  CHECK(kernel().volume(back) == doctest::Approx(kernel().volume(r.body)).epsilon(1e-6));
  std::filesystem::remove(path);
}

TEST_CASE("import: a STEP file is the base body, and later features build on it") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + "]", kBoxParams));
  auto path = (std::filesystem::temp_directory_path() / "cadengine_test_import.step").string();
  kernel().writeStep(r.body, path, "imported");
  std::string file = path;
  for (char& c : file) if (c == '\\') c = '/';  // JSON-safe path
  Engine e2(kernel());
  auto r2 = build(e2, doc(R"([{"id": "base", "type": "import", "file": ")" + file + R"("},
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "r": 4}]},
    {"id": "cut1", "type": "extrude", "sketch": "s2", "through_all": true, "op": "cut"}])"));
  CHECK(status(r2, "base").status == "ok");
  CHECK(status(r2, "cut1").status == "ok");
  CHECK(kernel().volume(r2.body) == doctest::Approx(kernel().volume(r.body) - kPi * 16 * 10).epsilon(1e-3));
  // The same file again: reused. The file changed on disk (a new export from KiCad): rebuilt.
  const std::string importDoc = R"([{"id": "base", "type": "import", "file": ")" + file + R"("}])";
  auto again = build(e2, doc(importDoc));
  CHECK(again.rebuilt == 0);
  auto big = build(e, doc(std::string("[") + kBox + "]", R"({"w": 80, "h": 40, "t": 10})"));
  kernel().writeStep(big.body, path, "imported");
  std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(5));
  auto changed = build(e2, doc(importDoc));
  CHECK(changed.rebuilt == 1);
  CHECK(kernel().volume(changed.body) == doctest::Approx(kernel().volume(big.body)).epsilon(1e-6));
  auto r3 = build(e2, doc(R"([{"id": "m", "type": "import", "file": "C:/nope/part.stl"}])"), false);
  CHECK(status(r3, "m").status == "error");
  CHECK(status(r3, "m").suggestion.find("reference mesh") != std::string::npos);
  std::filesystem::remove(path);
}

TEST_CASE("selectors: near picks exact edges and faces, with a useful tolerance error") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + "]", R"({"w": 60, "h": 40, "t": 10})"));
  State st;
  st.body = r.body;
  st.faceOwner = r.faceOwner;

  auto edge = selectEdges(kernel(), st, json::parse(R"({"near": [[0, 20, 10]]})"), {});
  REQUIRE(edge.size() == 1);
  CHECK(kernel().edges(st.body)[edge[0]].mid.x == doctest::Approx(0));
  CHECK(kernel().edges(st.body)[edge[0]].mid.y == doctest::Approx(20));
  CHECK(kernel().edges(st.body)[edge[0]].mid.z == doctest::Approx(10));

  auto face = selectFaces(kernel(), st, json::parse(R"({"near": [[0, 0, 10]]})"), {});
  REQUIRE(face.size() == 1);
  CHECK(kernel().faces(st.body)[face[0]].normal.z == doctest::Approx(1));

  try {
    selectEdges(kernel(), st, json::parse(R"({"near": [[0, 20, 10.2]], "tol": 0.1})"), {});
    FAIL("no tolerance error");
  } catch (const FeatureError& e) {
    CHECK(std::string(e.what()).find("near point [0, 20, 10.2]") != std::string::npos);
    CHECK(std::string(e.what()).find("0.2 mm away (tol 0.1)") != std::string::npos);
    CHECK(std::string(e.suggestion).find("nearest edge is now edge") != std::string::npos);
    CHECK(e.fix["value"]["near"][0][2].get<double>() == doctest::Approx(10));
  }

  auto failing = e.rebuild(doc(std::string("[") + kBox + R"(,
    {"id": "round", "type": "fillet", "edges": {"near": [[0, 20, 10.2]], "tol": 0.1}, "r": 1}])",
                               R"({"w": 60, "h": 40, "t": 10})"));
  CHECK(status(failing, "round").fix["path"] == "edges");
  CHECK(status(failing, "round").fix["value"]["near"][0][2].get<double>() == doctest::Approx(10));
}

TEST_CASE("selectors: exclude subtracts, warns when redundant, and rejects an empty result") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + "]", R"({"w": 60, "h": 40, "t": 10})"));
  State st;
  st.body = r.body;
  st.faceOwner = r.faceOwner;
  std::vector<std::string> warnings;

  auto top = selectEdges(kernel(), st, json::parse(R"({"feature": "base", "at": "+z"})"), {});
  REQUIRE(top.size() == 4);
  auto three = selectEdges(kernel(), st,
                           json::parse(R"({"feature": "base", "at": "+z", "exclude": {"near": [[0, 20, 10]]}})"),
                           {}, &warnings);
  CHECK(three.size() == 3);
  auto excluded = selectEdges(kernel(), st, json::parse(R"({"near": [[0, 20, 10]]})"), {});
  REQUIRE(excluded.size() == 1);
  CHECK(std::find(three.begin(), three.end(), excluded[0]) == three.end());
  CHECK(warnings.empty());

  auto redundant = selectEdges(kernel(), st,
                               json::parse(R"({"feature": "base", "at": "+z", "exclude": {"parallel": "z"}})"),
                               {}, &warnings);
  CHECK(redundant.size() == 4);
  REQUIRE(warnings.size() == 1);
  CHECK(warnings[0].find("removed nothing") != std::string::npos);
  CHECK_THROWS_WITH_AS(selectEdges(kernel(), st,
                                  json::parse(R"({"at": "+z", "exclude": {"at": "+z"}})"), {}),
                       doctest::Contains("nothing left after exclude"), FeatureError);

  warnings.clear();
  auto faces = selectFaces(kernel(), st,
                           json::parse(R"({"type": "plane", "exclude": {"near": [[0, 0, 10]]}})"), {}, &warnings);
  CHECK(faces.size() == 5);
  CHECK(warnings.empty());
}

TEST_CASE("selectors: near ties are deterministic and warned") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + "]", R"({"w": 60, "h": 40, "t": 10})"));
  State st;
  st.body = r.body;
  st.faceOwner = r.faceOwner;
  std::vector<std::string> warnings;
  auto a = selectEdges(kernel(), st, json::parse(R"({"near": [[0, 0, 10]], "tol": 25})"), {}, &warnings);
  auto b = selectEdges(kernel(), st, json::parse(R"({"near": [[0, 0, 10]], "tol": 25})"), {});
  REQUIRE(a.size() == 1);
  CHECK(a == b);
  REQUIRE(warnings.size() == 1);
  CHECK(warnings[0].find("using lower index") != std::string::npos);
}

TEST_CASE("selectors: canonical near and exclude survive an upstream width change") {
  const json selector = json::parse(R"([
    {"feature": "base", "at": "+z", "exclude": {"near": [[0, -20, 10], [0, 20, 10]]}},
    {"near": [[0, 20, 10]]}
  ])");
  std::vector<Vec3> previous;
  for (int width : {60, 80}) {
    Engine e(kernel());
    json features = json::array();
    for (const auto& f : doc(std::string("[") + kBox + "]", "{}").features) features.push_back(f.data);
    features.push_back({{"id", "round"}, {"type", "fillet"}, {"edges", selector}, {"r", 1}});
    auto r = build(e, doc(features.dump(), R"({"w": )" + std::to_string(width) + R"(, "h": 40, "t": 10})"));
    CHECK(status(r, "round").status == "ok");

    State st;
    st.body = r.body;
    st.faceOwner = r.faceOwner;
    // Resolve on the pre-fillet body, just as the fillet does during rebuild.
    Engine baseEngine(kernel());
    auto base = build(baseEngine, doc(std::string("[") + kBox + "]",
                                      R"({"w": )" + std::to_string(width) + R"(, "h": 40, "t": 10})"));
    st.body = base.body;
    st.faceOwner = base.faceOwner;
    auto picked = selectEdges(kernel(), st, selector, base.parameters);
    REQUIRE(picked.size() == 3);
    std::vector<Vec3> mids;
    for (int i : picked) mids.push_back(kernel().edges(st.body)[i].mid);
    if (width == 60) previous = mids;
    else {
      REQUIRE(mids.size() == previous.size());
      for (size_t i = 0; i < mids.size(); ++i) {
        CHECK(mids[i].y == doctest::Approx(previous[i].y));
        CHECK(mids[i].z == doctest::Approx(previous[i].z));
      }
    }
  }
}

TEST_CASE("selectors: a stale exclude point warns and is ignored without a fix") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + R"(,
    {"id": "round", "type": "fillet", "edges": {"feature": "base", "at": "+z",
      "exclude": {"near": [[0, -25, 10], [0, 20, 10]]}}, "r": 1}])",
                        R"({"w": 60, "h": 50, "t": 10})"));
  const auto& round = status(r, "round");
  CHECK(round.status == "ok");
  CHECK(round.warning.find("exclude point [0, 20, 10] no longer matches an edge") != std::string::npos);
  CHECK(round.warning.find("nearest 5 mm") != std::string::npos);
  CHECK(round.fix.is_null());
  int rounded = 0;
  for (const auto& owner : r.faceOwner) if (owner == "round") ++rounded;
  CHECK(rounded == 3);

  State st;
  st.body = r.before.at("round").body;
  st.faceOwner = r.before.at("round").faceOwner;
  int edge = selectEdges(kernel(), st, json::parse(R"({"near": [[0, 25, 10]]})"), {}).at(0);
  json selector = json::parse(R"({"feature": "base", "at": "+z", "exclude": {"near": [[0, 20, 10]]}})");
  CHECK_NOTHROW(toggleEdge(kernel(), selector, st, edge, false));
}

TEST_CASE("selectors: near stays correct on a hole grid") {
  Engine e(kernel());
  auto r = build(e, doc(R"([
    {"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 70, "height": 70}]},
    {"id": "plate", "type": "extrude", "sketch": "s", "depth": 5},
    {"id": "drill", "type": "hole", "plane": {"face": {"feature": "plate", "normal": "+z"}},
     "points": [[-27.5, -27.5]], "d": 2.4, "through": true},
    {"id": "grid", "type": "linear_pattern", "features": ["drill"], "direction": "x", "count": 12, "spacing": 5,
     "direction2": "y", "count2": 12, "spacing2": 5}])"));
  State st;
  st.body = r.body;
  st.faceOwner = r.faceOwner;
  REQUIRE(kernel().edges(st.body).size() > 400);
  const auto started = std::chrono::steady_clock::now();
  auto picked = selectEdges(kernel(), st, json::parse(R"({"near": [[-26.3, -27.5, 5]]})"), {});
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  std::fprintf(stderr, "near on %zu edges: %.3f ms\n", kernel().edges(st.body).size(), ms);
  REQUIRE(picked.size() == 1);
  const auto& edge = kernel().edges(st.body)[picked[0]];
  CHECK(edge.kind == CurveKind::Circle);
  CHECK(edge.radius == doctest::Approx(1.2));
  CHECK(edge.mid.z == doctest::Approx(5));
}

TEST_CASE("toggleEdge: add, remove, re-add, and preserve geometric rules") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + "]", R"({"w": 60, "h": 40, "t": 10})"));
  State st;
  st.body = r.body;
  st.faceOwner = r.faceOwner;
  int edge = selectEdges(kernel(), st, json::parse(R"({"near": [[0, 20, 10]]})"), {}).at(0);

  json added = toggleEdge(kernel(), json::array(), st, edge, true);
  REQUIRE(added.is_array());
  REQUIRE(added.size() == 1);
  CHECK(added[0]["near"].size() == 1);
  CHECK(selectsEdge(kernel(), st, added, edge));
  json again = toggleEdge(kernel(), added, st, edge, true);
  CHECK(again == added);
  CHECK(toggleEdge(kernel(), again, st, edge, false) == json::array());

  json rule = json::parse(R"({"feature": "base", "at": "+z"})");
  json removed = toggleEdge(kernel(), rule, st, edge, false);
  REQUIRE(removed.is_array());
  REQUIRE(removed.size() == 1);
  CHECK(removed[0]["feature"] == "base");
  CHECK(removed[0]["exclude"]["near"].size() == 1);
  CHECK(selectEdges(kernel(), st, removed, {}).size() == 3);
  CHECK_FALSE(selectsEdge(kernel(), st, removed, edge));
  CHECK(removed.dump().find("\"ids\"") == std::string::npos);

  json restored = toggleEdge(kernel(), removed, st, edge, true);
  REQUIRE(restored.size() == 1);
  CHECK_FALSE(restored[0].contains("exclude"));
  CHECK(selectEdges(kernel(), st, restored, {}).size() == 4);
}

TEST_CASE("toggleEdge: every matching union rule excludes a removed edge") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + "]", R"({"w": 60, "h": 40, "t": 10})"));
  State st;
  st.body = r.body;
  st.faceOwner = r.faceOwner;
  int edge = selectEdges(kernel(), st, json::parse(R"({"near": [[0, 20, 10]]})"), {}).at(0);
  json rules = json::parse(R"([
    {"feature": "base", "at": "+z"},
    {"feature": "base", "at": "+z", "parallel": "x"}
  ])");
  json removed = toggleEdge(kernel(), rules, st, edge, false);
  REQUIRE(removed.size() == 2);
  CHECK(removed[0]["exclude"]["near"].size() == 1);
  CHECK(removed[1]["exclude"]["near"].size() == 1);
  CHECK(selectEdges(kernel(), st, removed, {}).size() == 3);
  CHECK_FALSE(selectsEdge(kernel(), st, removed, edge));
}

TEST_CASE("toggleFace: preserve the shell face rule without ids") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + "]", R"({"w": 60, "h": 40, "t": 10})"));
  State st;
  st.body = r.body;
  st.faceOwner = r.faceOwner;
  int face = selectFaces(kernel(), st, json::parse(R"({"near": [[0, 0, 10]]})"), {}).at(0);
  json removed = toggleFace(kernel(), json::parse(R"({"normal": "+z"})"), st, face, false);
  CHECK(removed == json::array());
  json restored = toggleFace(kernel(), removed, st, face, true);
  CHECK(selectFaces(kernel(), st, restored, {}).size() == 1);
  CHECK(restored.dump().find("\"ids\"") == std::string::npos);
}

TEST_CASE("extrude end conditions: up to vertex / surface, offset, direction 2, draft, thin") {
  Engine e(kernel());
  const std::string boss = R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "b2", "type": "extrude", "sketch": "s2", )";
  // A 40 x 30 x 10 box, then a 10 x 10 boss from z = 0 that must reach z = 25.
  auto v = build(e, doc(std::string("[") + kBox + boss + R"("end": "up_to_vertex", "vertex": [0, 0, 25]}])", kBoxParams));
  CHECK(kernel().bounds(v.body)[1].z == doctest::Approx(25));
  // Up to the box's top face (z = 10), and 3 mm short of it.
  auto s = build(e, doc(std::string("[") + kBox + R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "offset": -20, "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "b2", "type": "extrude", "sketch": "s2", "end": "up_to_surface", "face": {"feature": "base", "normal": "-z"}}])", kBoxParams));
  CHECK(kernel().bounds(s.body)[0].z == doctest::Approx(-20));
  CHECK(kernel().volume(s.body) == doctest::Approx(12000 + 100 * 20));
  auto o = build(e, doc(std::string("[") + kBox + R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "offset": -20, "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "b2", "type": "extrude", "sketch": "s2", "end": "offset_from_surface", "face": {"feature": "base", "normal": "-z"}, "offset": 3}])", kBoxParams));
  CHECK(kernel().volume(o.body) == doctest::Approx(12000 + 100 * 17));
  // Direction 2: 10 up and 4 down from the sketch.
  auto d2 = build(e, doc(R"([{"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "b", "type": "extrude", "sketch": "s1", "depth": 10, "depth2": 4}])"));
  CHECK(kernel().volume(d2.body) == doctest::Approx(1400));
  CHECK(kernel().bounds(d2.body)[0].z == doctest::Approx(-4));
  // Draft: a 10 x 10 profile, 10 deep, sides leaning in 5 degrees: smaller than the plain prism.
  auto dr = build(e, doc(R"([{"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "b", "type": "extrude", "sketch": "s1", "depth": 10, "draft": 5}])"));
  const double top = 10 - 2 * 10 * std::tan(5 * kPi / 180);
  CHECK(kernel().volume(dr.body) == doctest::Approx(10.0 / 3 * (100 + top * top + 10 * top)).epsilon(1e-3));
  // Thin: a 1 mm wall around a 10 x 10 profile, 5 deep.
  auto th = build(e, doc(R"([{"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "b", "type": "extrude", "sketch": "s1", "depth": 5, "thin": 1}])"));
  CHECK(kernel().volume(th.body) == doctest::Approx((100 - 64) * 5).epsilon(1e-3));
}

TEST_CASE("sweep and loft") {
  Engine e(kernel());
  // A circle r = 1 swept along a 10 mm line straight up (a path sketch on XZ).
  auto s = build(e, doc(R"([{"id": "p", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 1}]},
    {"id": "path", "type": "sketch", "plane": "XZ", "entities": [{"type": "line", "a": [0, 0], "b": [0, 10]}]},
    {"id": "sw", "type": "sweep", "sketch": "p", "path": "path"}])"));
  CHECK(kernel().volume(s.body) == doctest::Approx(kPi * 10).epsilon(1e-3));
  // Loft: a 10 x 10 square up to a 6 x 6 square 10 mm higher (a frustum).
  auto l = build(e, doc(R"([{"id": "a", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "b", "type": "sketch", "plane": "XY", "offset": 10, "entities": [{"type": "rectangle", "width": 6, "height": 6}]},
    {"id": "lf", "type": "loft", "sketches": ["a", "b"]}])"));
  CHECK(kernel().volume(l.body) == doctest::Approx(10.0 / 3 * (100 + 36 + 60)).epsilon(1e-3));
}

TEST_CASE("fillet: variable radius and face fillet; chamfer: distance-distance") {
  Engine e(kernel());
  auto boxWith = [&](const std::string& f) { return build(e, doc(std::string("[") + kBox + ",\n" + f + "]", kBoxParams)); };
  // Distance-distance: 1 x 2 off each of the four 10 mm vertical edges.
  CHECK(kernel().volume(boxWith(R"({"id": "c", "type": "chamfer", "edges": {"parallel": "z"}, "d": 1, "d2": 2})").body) ==
        doctest::Approx(12000 - 4 * 10 * 1.0 * 2 / 2));
  // Variable: r 1 -> 2 along the vertical edges, so between a plain r 1 and a plain r 2.
  const double v1 = kernel().volume(boxWith(R"({"id": "f", "type": "fillet", "edges": {"parallel": "z"}, "r": 1})").body);
  const double v2 = kernel().volume(boxWith(R"({"id": "f", "type": "fillet", "edges": {"parallel": "z"}, "r": 2})").body);
  const double vv = kernel().volume(boxWith(R"({"id": "f", "type": "fillet", "edges": {"parallel": "z"}, "r": 1, "r2": 2})").body);
  CHECK(vv < v1 - 1);
  CHECK(vv > v2 + 1);
  // Face fillet: every edge around the top face (140 mm of edge, r 1).
  auto top = boxWith(R"({"id": "f", "type": "fillet", "faces": {"normal": "+z"}, "r": 1})");
  CHECK(kernel().volume(top.body) == doctest::Approx(12000 - 140 * (1 - kPi / 4)).epsilon(1e-4));
}

TEST_CASE("draft: side faces lean, the neutral face keeps its size") {
  Engine e(kernel());
  // A 10 x 10 x 10 block; its four sides drafted 5 degrees from the bottom face: a frustum.
  auto r = build(e, doc(R"([{"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "b", "type": "extrude", "sketch": "s1", "depth": 10},
    {"id": "d", "type": "draft", "faces": [{"normal": "+x"}, {"normal": "-x"}, {"normal": "+y"}, {"normal": "-y"}], "neutral": {"normal": "-z"}, "angle": 5}])"));
  const double top = 10 - 2 * 10 * std::tan(5 * kPi / 180);
  CHECK(kernel().volume(r.body) == doctest::Approx(10.0 / 3 * (100 + top * top + 10 * top)).epsilon(1e-3));
}

TEST_CASE("rib: a gusset in the corner of an L") {
  Engine e(kernel());
  // Base 40 x 20 x 5 and a wall 5 x 20 x 40 at x = 0..5; a rib line on the mid plane (XZ) from the
  // wall at z = 30 to the base at x = 35 fills the triangle (5,5)-(5,30)-(35,5), 4 mm thick.
  const std::string L = R"([{"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "corner": [0, -10], "width": 40, "height": 20}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 5},
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "corner": [0, -10], "width": 5, "height": 20}]},
    {"id": "wall", "type": "extrude", "sketch": "s2", "depth": 40})";
  const double before = kernel().volume(build(e, doc(L + "]")).body);
  auto r = build(e, doc(L + R"(,
    {"id": "rs", "type": "sketch", "plane": "XZ", "entities": [{"type": "line", "a": [5, 30], "b": [35, 5]}]},
    {"id": "rib", "type": "rib", "sketch": "rs", "thickness": 4}])"));
  CHECK(kernel().volume(r.body) - before == doctest::Approx(0.5 * 25 * 30 * 4).epsilon(1e-6));
}

TEST_CASE("wrap: emboss and deboss a sketch on a cylinder") {
  Engine e(kernel());
  // A cylinder r 10 along z, 30 tall; a 4 x 4 square on the plane x = 10 (tangent), raised / sunk 1 mm.
  const std::string c = R"([{"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 10}]},
    {"id": "body", "type": "extrude", "sketch": "s1", "depth": 30},
    {"id": "s2", "type": "sketch", "plane": "YZ", "offset": 10, "entities": [{"type": "rectangle", "center": [0, 15], "width": 4, "height": 4}]},
    {"id": "w", "type": "wrap", "sketch": "s2", "face": {"type": "cylinder"}, "depth": 1, "kind": ")";
  const double base = kPi * 100 * 30;
  const double up = kernel().volume(build(e, doc(c + R"(emboss"}])")).body) - base;
  const double down = base - kernel().volume(build(e, doc(c + R"(deboss"}])")).body);
  // About the square's area times the depth (the face is curved, so a little off).
  CHECK(up == doctest::Approx(16).epsilon(0.05));
  CHECK(down == doctest::Approx(16).epsilon(0.05));
}

TEST_CASE("missing references: a pick whose face is gone says so") {
  Engine e(kernel());
  const std::string d = std::string("[") + kBox + R"(,
    {"id": "s2", "type": "sketch", "plane": "XY", "offset": 10, "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "boss", "type": "extrude", "sketch": "s2", "depth": 5, "op": "cut"},
    {"id": "f", "type": "fillet", "edges": {"near": [[-5, 0, 30]]}, "r": 1},
    {"id": "g", "type": "fillet", "edges": {"feature": "s2"}, "r": 1}])";
  auto r = build(e, doc(d, kBoxParams), false);
  INFO(report(r));
  CHECK(r.features.at(4).message.find("mm away") != std::string::npos);  // moved: nearest is far
  CHECK(r.features.at(5).message.find("missing reference") != std::string::npos);  // a feature with no faces
}

TEST_CASE("dragging a part: it moves only as its mates let it") {
  Engine e(kernel());
  // The plate's bottom on the box's top and its pin in the box's hole at (5, 5): it can only turn
  // about the hole. The plate is 10 x 10, centered on its pin.
  auto make = [&](const std::string& mates) {
    return parseDocument(R"({"version": 1, "units": "mm", "parameters": {}, "parts": [
      {"id": "box", "name": "Box"},
      {"id": "plate", "name": "Plate", "at": [50, 30, 7], "mates": )" + mates + R"(}],
      "features": [
      {"id": "s1", "type": "sketch", "part": "box", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}, {"type": "circle", "center": [5, 5], "r": 2}]},
      {"id": "b", "type": "extrude", "part": "box", "sketch": "s1", "depth": 10},
      {"id": "s2", "type": "sketch", "part": "plate", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
      {"id": "p", "type": "extrude", "part": "plate", "sketch": "s2", "depth": 4},
      {"id": "s3", "type": "sketch", "part": "plate", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 2}]},
      {"id": "pin", "type": "extrude", "part": "plate", "sketch": "s3", "depth": 6, "direction": "reverse"}]})");
  };
  const std::string hinge = R"([{"type": "coincident", "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}},
                      {"type": "concentric", "face": {"feature": "pin", "type": "cylinder"}, "to": {"part": "box", "face": {"type": "cylinder"}}}])";
  Document d = make(hinge);
  RebuildResult r = build(e, d);
  REQUIRE(r.parts.at(1).error.empty());
  // Grab the plate's corner (10, 10, 14) and pull it to above (0, 10): a quarter turn about the hole.
  DragRequest q{"plate", {}, {10, 10, 14}, {0, 10, 0}, {0, 0, 1}};
  DragResult g = e.dragParts(d, r, q);
  CHECK(g.mover == "plate");
  REQUIRE(g.frames.count("plate"));
  const Frame f = g.frames["plate"];
  CHECK(f.origin.x == doctest::Approx(5).epsilon(1e-4));
  CHECK(f.origin.y == doctest::Approx(5).epsilon(1e-4));
  CHECK(f.origin.z == doctest::Approx(10).epsilon(1e-4));
  CHECK(f.xdir.y == doctest::Approx(1).epsilon(1e-4));  // turned 90 degrees
  CHECK(f.normal.z == doctest::Approx(1).epsilon(1e-4));
  CHECK(g.frames.count("box") == 0);  // the box is fixed
  // The box has a part mated to it: dragging it moves nothing.
  DragResult b = e.dragParts(d, r, DragRequest{"box", {}, {0, 0, 10}, {30, 0, 0}, {0, 0, 1}});
  CHECK(b.frames.empty());
  CHECK(b.why.find("fixed") != std::string::npos);
  // Fully defined (its +x side also parallel to the box's +x side): it stays.
  Document dd = make(R"([{"type": "coincident", "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}},
                      {"type": "concentric", "face": {"feature": "pin", "type": "cylinder"}, "to": {"part": "box", "face": {"type": "cylinder"}}},
                      {"type": "parallel", "face": {"feature": "p", "normal": "+x"}, "to": {"part": "box", "face": {"normal": "+x"}}}])");
  RebuildResult rd = build(e, dd);
  DragResult s = e.dragParts(dd, rd, q);
  CHECK(s.frames.empty());
  CHECK(s.why.find("fully defined") != std::string::npos);
  // The same with the parallel mate suppressed: it turns again.
  Document su = make(R"([{"type": "coincident", "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}},
                      {"type": "concentric", "face": {"feature": "pin", "type": "cylinder"}, "to": {"part": "box", "face": {"type": "cylinder"}}},
                      {"type": "parallel", "suppressed": true, "face": {"feature": "p", "normal": "+x"}, "to": {"part": "box", "face": {"normal": "+x"}}}])");
  RebuildResult rs = build(e, su);
  CHECK(rs.mates.size() == 3);
  CHECK(rs.parts.at(1).dof == 1);
  DragResult t = e.dragParts(su, rs, q);
  REQUIRE(t.frames.count("plate"));
  CHECK(t.frames["plate"].xdir.y == doctest::Approx(1).epsilon(1e-4));
  // No mates, nothing mated to it: it follows the mouse, without turning.
  Document fr = make("[]");
  RebuildResult rf = build(e, fr);
  const Vec3 at = rf.parts.at(1).frame.origin;
  DragResult m = e.dragParts(fr, rf, DragRequest{"plate", {}, at, {at.x + 20, at.y, 0}, {0, 0, 1}});
  REQUIRE(m.frames.count("plate"));
  CHECK(m.frames["plate"].origin.x == doctest::Approx(at.x + 20).epsilon(1e-4));
  CHECK(m.frames["plate"].xdir.x == doctest::Approx(1).epsilon(1e-6));
}

TEST_CASE("dragging a child through a stop moves the connected assembly and can reverse") {
  Engine e(kernel());
  // The slider translates along X. The stop has zero derivative until it engages.
  // Both sides of the internal mate share the slider, so its columns occur just once.
  const auto d = parseDocument(R"({"version":1,"units":"mm","parameters":{},"parts":[
    {"id":"slider","mates":[
      {"type":"coincident","face":"XY","to":{"part":"world","face":"XY"}},
      {"type":"coincident","face":"XZ","to":{"part":"world","face":"XZ"}},
      {"type":"limit_distance","face":"YZ","min":-10,"max":10,"to":{"part":"world","face":"YZ"}},
      {"type":"parallel","of":"grip","face":"x","to":{"part":"end","face":"x"}}]},
    {"id":"grip","in":"slider","at":[2,0,0]},
    {"id":"end","in":"slider","at":[-2,0,0]},
    {"id":"linked","mates":[{"type":"lock","face":"origin","to":{"part":"end","face":"origin"}}]},
    {"id":"unrelated","fixed":false}],
    "features":[
      {"id":"s","type":"sketch","part":"grip","plane":"XY","entities":[{"type":"circle","r":1}]},
      {"id":"pad","type":"extrude","part":"grip","sketch":"s","depth":1}]})");
  const auto r = build(e, d);
  REQUIRE(r.parts.front().dof == 1);
  DragRequest q{"grip", {}, {2, 0, 0}, {22, 1, 0}, {0, 0, 1}};
  for (double expected : {10., -4.}) {
    const auto moved = e.dragParts(d, r, q);
    REQUIRE(moved.frames.size() == 4);
    CHECK(moved.frames.count("unrelated") == 0);
    CHECK(moved.frames.at("slider").origin.x == doctest::Approx(expected).epsilon(1e-5));
    CHECK(moved.frames.at("linked").origin.x == doctest::Approx(expected).epsilon(1e-5));
    CHECK(moved.frames.at("end").origin.x == doctest::Approx(expected - 2).epsilon(1e-5));
    CHECK(moved.frames.at("grip").origin.x == doctest::Approx(expected + 2).epsilon(1e-5));
    CHECK(std::abs(moved.frames.at("grip").origin.y) < 1e-6);
    q.start = moved.frames;
    q.grab = q.start.at("grip").origin;
    q.rayPoint = {-2, 0, 0};
  }
}

TEST_CASE("assembly mates: coincident, distance, concentric") {
  Engine e(kernel());
  // A 20 x 20 x 10 box and a 10 x 10 x 4 plate with a pin, built off to the side.
  auto build2 = [&](const std::string& mates) {
    return build(e, parseDocument(R"({"version": 1, "units": "mm", "parameters": {}, "parts": [
      {"id": "box", "name": "Box"},
      {"id": "plate", "name": "Plate", "at": [50, 30, 7], "mates": )" + mates + R"(}],
      "features": [
      {"id": "s1", "type": "sketch", "part": "box", "plane": "XY", "entities": [{"type": "rectangle", "width": 20, "height": 20}, {"type": "circle", "center": [5, 5], "r": 2}]},
      {"id": "b", "type": "extrude", "part": "box", "sketch": "s1", "depth": 10},
      {"id": "s2", "type": "sketch", "part": "plate", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
      {"id": "p", "type": "extrude", "part": "plate", "sketch": "s2", "depth": 4},
      {"id": "s3", "type": "sketch", "part": "plate", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 2}]},
      {"id": "pin", "type": "extrude", "part": "plate", "sketch": "s3", "depth": 6, "direction": "reverse"}]})"));
  };
  auto plate = [](const RebuildResult& r) { return r.parts.at(1); };
  // The plate's bottom on the box's top.
  auto c = build2(R"([{"type": "coincident", "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}}])");
  CHECK(plate(c).error.empty());
  CHECK(plate(c).bounds[0].z == doctest::Approx(4));  // pin goes 6 below the plate's bottom at z 10
  // 3 mm above it.
  auto d = build2(R"([{"type": "distance", "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}, "distance": 3}])");
  CHECK(plate(d).bounds[0].z == doctest::Approx(7));
  // And the pin in the hole: x, y follow the hole's axis (5, 5).
  auto k = build2(R"([{"type": "coincident", "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}},
                      {"type": "concentric", "face": {"feature": "pin", "type": "cylinder"}, "to": {"part": "box", "face": {"type": "cylinder"}}}])");
  CHECK(plate(k).error.empty());
  CHECK((plate(k).bounds[0].x + plate(k).bounds[1].x) / 2 == doctest::Approx(5));
  CHECK((plate(k).bounds[0].y + plate(k).bounds[1].y) / 2 == doctest::Approx(5));
  // Angle mates turn the part. A face of the plate with this area and this normal z, or false.
  auto hasFace = [&](const RebuildResult& r, double area, double nz) {
    for (const FaceInfo& f : kernel().faces(plate(r).shape))
      if (f.kind == SurfaceKind::Plane && std::abs(f.area - area) < 0.01 && std::abs(f.normal.z - nz) < 1e-6) return true;
    return false;
  };
  // Parallel: the plate's +x side (10 x 4) turns to face up, like the box's top.
  auto pa = build2(R"([{"type": "parallel", "face": {"feature": "p", "normal": "+x"}, "to": {"part": "box", "face": {"normal": "+z"}}}])");
  CHECK(plate(pa).error.empty());
  CHECK(hasFace(pa, 40, 1));
  // Angle 120: the plate's bottom (100 less the pin) leans so its normal is 120 degrees from up.
  auto an = build2(R"([{"type": "angle", "angle": 120, "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}}])");
  CHECK(plate(an).error.empty());
  CHECK(hasFace(an, 100 - 4 * 3.14159265358979, -0.5));
  // Mates are solved together and pick faces as the part was built: the bottom perpendicular to
  // the top, and the +x side down on the top (consistent: the plate stands on its side).
  auto pc = build2(R"([{"type": "perpendicular", "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}},
                       {"type": "coincident", "face": {"feature": "p", "normal": "+x"}, "to": {"part": "box", "face": {"normal": "+z"}}}])");
  CHECK(plate(pc).error.empty());
  CHECK(plate(pc).bounds[0].z == doctest::Approx(10));
  CHECK(hasFace(pc, 40, -1));
  // The same face both perpendicular and coincident to the top cannot hold: reported, nothing moves.
  auto bad = build2(R"([{"type": "perpendicular", "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}},
                        {"type": "coincident", "face": {"feature": "p", "normal": "-z"}, "to": {"part": "box", "face": {"normal": "+z"}}}])");
  CHECK(plate(bad).error.find("over-defined") != std::string::npos);
  CHECK(plate(bad).bounds[0].z == doctest::Approx(1));  // where "at" put it (7, less the 6 mm pin)
}

TEST_CASE("sub-assembly mates: the group moves as one; its parts' own mates still apply") {
  Engine e(kernel());
  // A base box; a group "arm" holding two 4 mm cubes, built 30 mm up. The group mates through
  // cube a: a's bottom on the base's top; cube b follows. Then b's own mate (flexible) slides it 5 up.
  auto r = build(e, parseDocument(R"({"version": 1, "units": "mm", "parameters": {}, "parts": [
    {"id": "base", "name": "Base"},
    {"id": "arm", "name": "Arm", "mates": [{"type": "coincident", "of": "a", "face": {"normal": "-z"}, "to": {"part": "base", "face": {"normal": "+z"}}}]},
    {"id": "a", "name": "A", "in": "arm", "at": [0, 0, 30]},
    {"id": "b", "name": "B", "in": "arm", "at": [10, 0, 30],
     "mates": [{"type": "distance", "face": {"normal": "-z"}, "to": {"part": "base", "face": {"normal": "+z"}}, "distance": 5}]}],
    "features": [
    {"id": "s0", "type": "sketch", "part": "base", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 20}]},
    {"id": "e0", "type": "extrude", "part": "base", "sketch": "s0", "depth": 10},
    {"id": "s1", "type": "sketch", "part": "a", "plane": "XY", "entities": [{"type": "rectangle", "width": 4, "height": 4}]},
    {"id": "e1", "type": "extrude", "part": "a", "sketch": "s1", "depth": 4},
    {"id": "s2", "type": "sketch", "part": "b", "plane": "XY", "entities": [{"type": "rectangle", "width": 4, "height": 4}]},
    {"id": "e2", "type": "extrude", "part": "b", "sketch": "s2", "depth": 4}]})"));
  auto part = [&](const std::string& id) { for (const auto& p : r.parts) if (p.id == id) return p; return PartResult(); };
  CHECK(part("arm").error.empty());
  CHECK(part("a").bounds[0].z == doctest::Approx(10));  // on the base
  CHECK(part("b").bounds[0].z == doctest::Approx(15));  // followed the group to 10, then its own mate: 5 above
}

TEST_CASE("reference geometry: mid plane, normal to edge, coordinate system, point") {
  Engine e(kernel());
  auto r = build(e, doc(std::string("[") + kBox + R"(,
    {"id": "mid", "type": "plane", "midplane": [{"normal": "+z"}, {"normal": "-z"}]},
    {"id": "nt", "type": "plane", "normal_to": {"parallel": "x", "near": [[0, -15, 10]]}},
    {"id": "cs", "type": "coordinate_system", "origin": [1, 2, 3], "x": [0, 1, 0], "z": [0, 0, 1]},
    {"id": "pt", "type": "point", "face": {"normal": "+z"}},
    {"id": "s2", "type": "sketch", "plane": "mid", "entities": [{"type": "rectangle", "width": 4, "height": 4}]},
    {"id": "e2", "type": "extrude", "sketch": "s2", "end": "up_to_vertex", "vertex": "pt", "op": "add"}])", kBoxParams));
  CHECK(r.sketchFrames.at("mid").origin.z == doctest::Approx(5));
  CHECK(std::abs(r.sketchFrames.at("nt").normal.x) == doctest::Approx(1));
  CHECK(r.sketchFrames.at("cs").xdir.y == doctest::Approx(1));
  CHECK(r.refAxes.at("cs/y").second.x == doctest::Approx(-1));
  CHECK(r.refAxes.at("pt").first.z == doctest::Approx(10));
}

TEST_CASE("3D sketch: a bent path in space for a sweep") {
  Engine e(kernel());
  // A circle r 1 swept along 10 up, then 10 along x, then 10 along y (corners rounded r 3).
  auto r = build(e, doc(R"([{"id": "p", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 1}]},
    {"id": "path", "type": "sketch3d", "points": [[0, 0, 0], [0, 0, 10], [10, 0, 10], [10, 10, 10]], "corner_r": 3},
    {"id": "sw", "type": "sweep", "sketch": "p", "path": "path"}])"));
  // Length: 3 legs of 10 minus 2 x 3 per corner, plus two quarter arcs of r 3.
  const double len = 30 - 4 * 3 + 2 * (kPi / 2 * 3);
  CHECK(kernel().volume(r.body) == doctest::Approx(kPi * len).epsilon(0.01));
}

TEST_CASE("mass properties of a box") {
  Engine e(kernel());
  auto r = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "center": [5, 10], "width": 10, "height": 20}]},
    {"id": "x", "type": "extrude", "sketch": "s", "depth": 30}])"));
  const MassProps m = kernel().massProps(r.body);
  CHECK(m.volume == doctest::Approx(6000));
  CHECK(m.area == doctest::Approx(2 * (200 + 300 + 600)));
  CHECK(m.centroid.x == doctest::Approx(5));
  CHECK(m.centroid.y == doctest::Approx(10));
  CHECK(m.centroid.z == doctest::Approx(15));
  // Ixx per unit density = V (b² + c²) / 12 with b 20, c 30.
  CHECK(m.inertia[0] == doctest::Approx(6000 * (400 + 900) / 12.0));
  CHECK(m.principal[0] == doctest::Approx(6000 * (100 + 400) / 12.0));
  CHECK(densityOf("Aluminum 6061") == doctest::Approx(2.70));
}

TEST_CASE("section properties: the area of a cut") {
  Engine e(kernel());
  auto r = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 20}]},
    {"id": "x", "type": "extrude", "sketch": "s", "depth": 30}])"));
  const MassProps m = kernel().sectionProps(r.body, {0, 0, 12}, {0, 0, 1});
  CHECK(m.area == doctest::Approx(200));
  CHECK(m.centroid.z == doctest::Approx(12));
  CHECK(kernel().sectionProps(r.body, {0, 0, 50}, {0, 0, 1}).area == doctest::Approx(0));
}

TEST_CASE("configurations: the active one sets parameters and suppression") {
  Engine e(kernel());
  auto make = [](const std::string& active) {
    return R"({"version": 1, "units": "mm", "parameters": {"w": 10},
      "configurations": {"Long": {"parameters": {"w": 30}}, "Plain": {"suppressed": ["hole"]}},
      "configuration": ")" + active + R"(",
      "features": [{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": "w", "height": 10}]},
        {"id": "x", "type": "extrude", "sketch": "s", "depth": 10},
        {"id": "hs", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 2}]},
        {"id": "hole", "type": "extrude", "sketch": "hs", "op": "cut", "through_all": true}]})";
  };
  auto vol = [&](const std::string& a) { auto r = build(e, parseDocument(make(a))); return kernel().volume(r.body); };
  const double hole = kPi * 4 * 10;
  CHECK(vol("") == doctest::Approx(1000 - hole));
  CHECK(vol("Long") == doctest::Approx(3000 - hole));
  CHECK(vol("Plain") == doctest::Approx(1000));
  CHECK_THROWS_AS(parseDocument(make("Nope")), ParseError);
}

TEST_CASE("rebuild progress and cancel") {
  Engine e(kernel());
  std::atomic<bool> cancel{true};
  int calls = 0, lastTotal = 0;
  e.setProgress([&](int done, int total) { ++calls; lastTotal = total; (void)done; }, &cancel);
  const Document d = doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "x", "type": "extrude", "sketch": "s", "depth": 10}])");
  auto r = e.rebuild(d);
  CHECK(!r.ok());
  CHECK(r.features[0].message == "rebuild cancelled");
  CHECK(calls == 2);
  CHECK(lastTotal == 2);
  cancel = false;  // the cancelled features were not cached: they build now
  r = build(e, d);
  CHECK(kernel().volume(r.body) == doctest::Approx(1000));
  e.setProgress(nullptr, nullptr);
}

TEST_CASE("drawing views: hidden-line projection") {
  Engine e(kernel());
  auto r = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 20}]},
    {"id": "x", "type": "extrude", "sketch": "s", "depth": 10},
    {"id": "hs", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 4}]},
    {"id": "hole", "type": "extrude", "sketch": "hs", "op": "cut", "through_all": true}])"));
  // Top view: the 40 x 20 outline and the hole's circle, nothing hidden that is not also visible.
  const View2D top = kernel().project(r.body, {0, 0, 1}, {1, 0, 0}, true);
  CHECK(top.box[2] - top.box[0] == doctest::Approx(40));
  CHECK(top.box[3] - top.box[1] == doctest::Approx(20));
  // Front view (looking along +y): 40 wide, 10 high; the hole shows as two hidden lines.
  const View2D front = kernel().project(r.body, {0, -1, 0}, {1, 0, 0}, true);
  CHECK(front.box[2] - front.box[0] == doctest::Approx(40));
  CHECK(front.box[3] - front.box[1] == doctest::Approx(10));
  CHECK(front.hidden.size() >= 2);
}

TEST_CASE("sheet metal, weldments, mold, thicken") {
  Engine e(kernel());
  // Base flange 40 x 20 x 2, then a 10 mm flange up along its +x edge.
  auto r = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "center": [20, 10], "width": 40, "height": 20}]},
    {"id": "bf", "type": "base_flange", "sketch": "s", "thickness": 2},
    {"id": "ef", "type": "edge_flange", "edge": {"near": [[40, 10, 2]]}, "thickness": 2, "length": 10}])"));
  CHECK(kernel().volume(r.body) == doctest::Approx(40 * 20 * 2 + 2 * 20 * 12));
  auto b = kernel().bounds(r.body);
  CHECK(b[1].x == doctest::Approx(42));
  CHECK(b[1].z == doctest::Approx(12));
  // With a bend radius the volume changes but stays one solid.
  auto rr = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "center": [20, 10], "width": 40, "height": 20}]},
    {"id": "bf", "type": "base_flange", "sketch": "s", "thickness": 2},
    {"id": "ef", "type": "edge_flange", "edge": {"near": [[40, 10, 2]]}, "thickness": 2, "length": 10, "radius": 1}])"));
  CHECK(kernel().solidCount(rr.body) == 1);
  // Structural member: a 20 x 20 x 2 tube along a 100 mm line.
  auto w = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "path", "open": true, "start": [0, 0], "segments": [{"line": [100, 0]}]}]},
    {"id": "m", "type": "structural_member", "sketch": "s", "size": 20, "wall": 2}])"));
  CHECK(kernel().volume(w.body) == doctest::Approx(100 * (400 - 256)));
  // Mold cavity: a 10 mm cube in a block with 5 mm margin.
  auto c = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "x", "type": "extrude", "sketch": "s", "depth": 10},
    {"id": "cv", "type": "cavity", "margin": 5}])"));
  CHECK(kernel().volume(c.body) == doctest::Approx(20 * 20 * 20 - 1000));
  CHECK(kernel().solidCount(c.body) == 2);
  // Thicken the top face of a cube by 3.
  auto t = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "x", "type": "extrude", "sketch": "s", "depth": 10},
    {"id": "th", "type": "thicken", "faces": {"near": [[0, 0, 10]]}, "thickness": 3}])"));
  CHECK(kernel().volume(t.body) == doctest::Approx(1300));
}

TEST_CASE("later items: flat pattern, miters, knit, trim, up to next, twisted sweep, unrolled wrap") {
  Engine e(kernel());
  // Flat pattern: 40 x 20 x 2 base, a 10 mm flange on the +x edge, sharp bend, K = 0.5:
  // the blank runs 10 + pi/2 * 0.5 * 2 past the edge.
  auto fp = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "center": [20, 10], "width": 40, "height": 20}]},
    {"id": "bf", "type": "base_flange", "sketch": "s", "thickness": 2},
    {"id": "ef", "type": "edge_flange", "edge": {"near": [[40, 10, 2]]}, "thickness": 2, "length": 10},
    {"id": "fp", "type": "flat_pattern", "k_factor": 0.5}])"));
  const double ext = 10 + kPi / 2;
  CHECK(kernel().bounds(fp.body)[1].x == doctest::Approx(40 + ext));
  CHECK(kernel().bounds(fp.body)[1].z == doctest::Approx(2));
  CHECK(kernel().volume(fp.body) == doctest::Approx(2 * 20 * (40 + ext)));
  // With a 1 mm bend radius the blank is 2r shorter plus the bigger allowance.
  auto fr = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "center": [20, 10], "width": 40, "height": 20}]},
    {"id": "bf", "type": "base_flange", "sketch": "s", "thickness": 2},
    {"id": "ef", "type": "edge_flange", "edge": {"near": [[40, 10, 2]]}, "thickness": 2, "length": 10, "radius": 1},
    {"id": "fp", "type": "flat_pattern", "k_factor": 0.5}])"));
  CHECK(kernel().bounds(fr.body)[1].x == doctest::Approx(40 + 10 - 2 + kPi / 2 * 2));
  // Mitered weldment: an L of two 100 mm lines, 20 mm solid bar: each bar is mitered at 45 degrees,
  // so together they fill exactly the outer L (no overlap, no gap).
  auto mw = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "path", "open": true, "start": [0, 0], "segments": [{"line": [100, 0]}, {"line": [100, 100]}]}]},
    {"id": "m", "type": "structural_member", "sketch": "s", "size": 20}])"));
  CHECK(kernel().volume(mw.body) == doctest::Approx(20 * (100 * 20 + 100 * 20)).epsilon(1e-4));
  CHECK(kernel().bounds(mw.body)[1].x == doctest::Approx(110));
  CHECK(kernel().bounds(mw.body)[0].y == doctest::Approx(-10));
  // Knit: six 10 x 10 patches sewn into a cube.
  auto kn = build(e, doc(R"([{"id": "a", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "b", "type": "sketch", "plane": "XY", "offset": 10, "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "c", "type": "sketch", "plane": "YZ", "offset": 5, "entities": [{"type": "rectangle", "center": [0, 5], "width": 10, "height": 10}]},
    {"id": "d", "type": "sketch", "plane": "YZ", "offset": -5, "entities": [{"type": "rectangle", "center": [0, 5], "width": 10, "height": 10}]},
    {"id": "f", "type": "sketch", "plane": "XZ", "offset": 5, "entities": [{"type": "rectangle", "center": [0, 5], "width": 10, "height": 10}]},
    {"id": "g", "type": "sketch", "plane": "XZ", "offset": -5, "entities": [{"type": "rectangle", "center": [0, 5], "width": 10, "height": 10}]},
    {"id": "k", "type": "knit", "sketches": ["a", "b", "c", "d", "f", "g"]}])"));
  CHECK(kernel().volume(kn.body) == doctest::Approx(1000).epsilon(1e-6));
  // Trim: a 10 mm cube cut at z = 4.
  auto tr = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "x", "type": "extrude", "sketch": "s", "depth": 10},
    {"id": "t", "type": "trim", "plane": "XY", "offset": 4}])"));
  CHECK(kernel().volume(tr.body) == doctest::Approx(400));
  // Up To Next: a boss from z = 0 up to the underside of a plate floating at z = 20..25.
  auto un = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "offset": 20, "entities": [{"type": "rectangle", "width": 30, "height": 30}]},
    {"id": "plate", "type": "extrude", "sketch": "s", "depth": 5},
    {"id": "s2", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 4, "height": 4}]},
    {"id": "boss", "type": "extrude", "sketch": "s2", "end": "up_to_next"}])"));
  CHECK(kernel().volume(un.body) == doctest::Approx(30 * 30 * 5 + 16 * 20));
  // Twisted sweep: a 4 x 2 rectangle along 20 mm, turning 90 degrees: same volume, twisted.
  auto tw = build(e, doc(R"([{"id": "p", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 4, "height": 2}]},
    {"id": "path", "type": "sketch", "plane": "XZ", "entities": [{"type": "line", "a": [0, 0], "b": [0, 20]}]},
    {"id": "sw", "type": "sweep", "sketch": "p", "path": "path", "twist": 90}])"));
  CHECK(kernel().volume(tw.body) == doctest::Approx(8 * 20).epsilon(0.02));
  const auto tb = kernel().bounds(tw.body);
  CHECK(tb[1].y - tb[0].y > 3.5);  // turned: the 2 mm side swings round to 4 mm
  // Unrolled wrap: a 4 x 4 square on the tangent plane, rolled onto r 10: its sides cover 4 mm of arc.
  const std::string c = R"([{"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 10}]},
    {"id": "body", "type": "extrude", "sketch": "s1", "depth": 30},
    {"id": "s2", "type": "sketch", "plane": "YZ", "offset": 10, "entities": [{"type": "rectangle", "center": [0, 15], "width": 4, "height": 4}]},
    {"id": "w", "type": "wrap", "sketch": "s2", "face": {"type": "cylinder"}, "depth": 1, "kind": ")";
  const double base = kPi * 100 * 30;
  // Emboss: the ring sector 0.4 rad wide between r 10 and 11, 4 tall.
  CHECK(kernel().volume(build(e, doc(c + R"(emboss"}])")).body) - base == doctest::Approx(4 * 0.2 * (121 - 100)).epsilon(1e-3));
  CHECK(base - kernel().volume(build(e, doc(c + R"(deboss"}])")).body) == doctest::Approx(4 * 0.2 * (100 - 81)).epsilon(1e-3));
  // A long strip wraps most of the way round (a projection could not).
  auto lw = build(e, doc(R"([{"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 10}]},
    {"id": "body", "type": "extrude", "sketch": "s1", "depth": 30},
    {"id": "s2", "type": "sketch", "plane": "YZ", "offset": 10, "entities": [{"type": "rectangle", "center": [0, 15], "width": 50, "height": 4}]},
    {"id": "w", "type": "wrap", "sketch": "s2", "face": {"type": "cylinder"}, "depth": 1, "kind": "emboss"}])"));
  CHECK(kernel().volume(lw.body) - base == doctest::Approx(4 * 2.5 * (121 - 100)).epsilon(1e-3));
}

TEST_CASE("drawing section view: the far half, with the cut outline") {
  Engine e(kernel());
  // A 40 x 20 x 10 block with a 4 mm hole through it, cut on y = 0 and seen from the front.
  auto r = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 20}]},
    {"id": "x", "type": "extrude", "sketch": "s", "depth": 10},
    {"id": "hs", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "center": [0, 0], "r": 4}]},
    {"id": "hole", "type": "extrude", "sketch": "hs", "op": "cut", "through_all": true}])"));
  const View2D v = kernel().sectionView(r.body, {0, 0, 0}, {0, -1, 0}, {1, 0, 0}, false);
  CHECK(v.box[2] - v.box[0] == doctest::Approx(40));
  CHECK(v.box[3] - v.box[1] == doctest::Approx(10));
  // The cut face is two 16 x 10 rectangles (the hole splits it): 8 straight edges, x from -20 to 20.
  CHECK(v.cut.size() == 8);
  double lo = 1e9, hi = -1e9;
  for (const auto& l : v.cut)
    for (const auto& p : l) { lo = std::min(lo, p[0]); hi = std::max(hi, p[0]); }
  CHECK(lo == doctest::Approx(-20));
  CHECK(hi == doctest::Approx(20));
}

TEST_CASE("thickness and undercut analysis") {
  Engine e(kernel());
  // Two 40 x 40 x 5 plates joined by a 10 x 10 post: z 0..5, post 5..10, plate 10..15.
  auto r = build(e, doc(R"([{"id": "a", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 40}]},
    {"id": "base", "type": "extrude", "sketch": "a", "depth": 5},
    {"id": "b", "type": "sketch", "plane": "XY", "offset": 5, "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "post", "type": "extrude", "sketch": "b", "depth": 5},
    {"id": "c", "type": "sketch", "plane": "XY", "offset": 10, "entities": [{"type": "rectangle", "width": 40, "height": 40}]},
    {"id": "top", "type": "extrude", "sketch": "c", "depth": 5}])"));
  const auto& faces = kernel().faces(r.body);
  const std::vector<double> t = kernel().faceThickness(r.body);
  REQUIRE(t.size() == faces.size());
  for (size_t i = 0; i < faces.size(); ++i)
    if (faces[i].kind == SurfaceKind::Plane && std::abs(faces[i].normal.z) > 0.9 && faces[i].area > 1000 && faces[i].area < 1599)
      CHECK(t[i] == doctest::Approx(5));  // the plates' inner (ring) faces: one plate thick
  // Pulled along z, the plates' inner faces (base top, plate underside) are trapped.
  const std::vector<int> u = kernel().undercutFaces(r.body, {0, 0, 1});
  int trapped = 0;
  for (size_t i = 0; i < u.size(); ++i)
    if (u[i]) {
      ++trapped;
      CHECK(std::abs(faces[i].centroid.z - (faces[i].normal.z > 0 ? 5 : 10)) < 1e-6);
    }
  CHECK(trapped == 2);
}

TEST_CASE("move body: turn about a point, then move") {
  Engine e(kernel());
  // A 10 x 20 x 5 block (x -5..5, y -10..10) turned 90 degrees about z through the origin
  // (now 20 wide in x), then moved 100 along x.
  auto r = build(e, doc(R"([{"id": "s", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 20}]},
    {"id": "x", "type": "extrude", "sketch": "s", "depth": 5},
    {"id": "m", "type": "move_body", "rotate": {"axis": [0, 0, 1], "angle": 90, "point": [0, 0, 0]}, "translate": [100, 0, 0]}])"));
  const auto b = kernel().bounds(r.body);
  CHECK(b[0].x == doctest::Approx(90));
  CHECK(b[1].x == doctest::Approx(110));
  CHECK(b[1].y == doctest::Approx(5));
  CHECK(r.faceOwner.size() == 6);
}

TEST_CASE("full round fillet: a half-round exactly as wide as the face") {
  // A 4 mm tab, 30 long and 20 high, on a plate. A fillet of r=2 on both top edges fails in
  // OpenCascade; full_round replaces the top face with the half-round.
  const char* base = R"([
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 60, "height": 40}]},
    {"id": "base", "type": "extrude", "sketch": "s1", "depth": 5},
    {"id": "s2", "type": "sketch", "plane": "XZ", "entities": [{"type": "polygon", "points": [[-10, 5], [20, 5], [20, 25], [-10, 25]]}]},
    {"id": "tab", "type": "extrude", "sketch": "s2", "depth": 4, "midplane": true},
    {"id": "fr", "type": "fillet", "full_round": {"normal": "+z", "at": "+z"}})";
  Engine e(kernel());
  auto r = build(e, doc((std::string(base) + "]").c_str()));
  INFO(report(r));
  // The two corners the round takes away: (w·r − π r²/2) across, 30 long.
  CHECK(kernel().volume(r.body) == doctest::Approx(60 * 40 * 5 + 30 * 20 * 4 - (4 * 2 - M_PI * 2 * 2 / 2) * 30).epsilon(1e-6));
  CHECK(kernel().bounds(r.body)[1].z == doctest::Approx(25));

  SUBCASE("meets: the edges where the tab meets the plate, then a round there") {
    Engine e2(kernel());
    auto r2 = build(e2, doc((std::string(base) + R"(,
      {"id": "fb", "type": "fillet", "edges": {"feature": "tab", "meets": "base"}, "r": 1}])").c_str()));
    INFO(report(r2));
    CHECK(kernel().volume(r2.body) > kernel().volume(r.body) + 14);  // R1 around the 68 mm base
    CHECK(kernel().volume(r2.body) < kernel().volume(r.body) + 16);
  }
  SUBCASE("meets needs feature, and says when nothing meets") {
    Engine e3(kernel());
    auto r3 = build(e3, doc((std::string(base) + R"(,
      {"id": "f1", "type": "fillet", "edges": {"meets": "base"}, "r": 1}])").c_str()), false);
    CHECK(status(r3, "f1").message.find("requires \"feature\"") != std::string::npos);
    Engine e4(kernel());
    auto r4 = build(e4, doc((std::string(base) + R"(,
      {"id": "f2", "type": "fillet", "edges": {"feature": "tab", "meets": "s1"}, "r": 1}])").c_str()), false);
    CHECK(status(r4, "f2").message.find("no edge of tab meets") != std::string::npos);
  }
  SUBCASE("on: the edges bordering the faces a face selector picks (the tab's end corners)") {
    Engine e5(kernel());
    auto r5 = build(e5, doc((std::string(base) + R"(,
      {"id": "c1", "type": "chamfer", "edges": {"feature": "tab", "on": {"normal": "+x"}, "parallel": "z"}, "d": 0.5}])").c_str()));
    INFO(report(r5));
    // Two vertical corners at x = 20, 18 long (z 5 to where the round starts at 23); the chamfer
    // carries on round the end of the round, which they run into tangentially.
    const double cut = kernel().volume(r.body) - kernel().volume(r5.body);
    CHECK(cut > 2 * 0.5 * 0.5 / 2 * 18);
    CHECK(cut < 2 * 0.5 * 0.5 / 2 * (18 + M_PI * 2));
    Engine e6(kernel());
    auto r6 = build(e6, doc((std::string(base) + R"(,
      {"id": "c2", "type": "chamfer", "edges": {"feature": "tab", "parallel": "z", "on": {"normal": "-z"}}, "d": 0.5}])").c_str()), false);
    CHECK(status(r6, "c2").message.find("borders a face of") != std::string::npos);
  }
}

// Two plates hinged on a pin: the base lies on the XY plane with a hole; the lid has a pin.
static const char* kHinge = R"({"version": 1, "units": "mm", "parameters": {}, "parts": [
    {"id": "base", "name": "Base"},
    {"id": "lid", "name": "Lid", "at": [40, 25, 13], "rotate": {"axis": "z", "angle": 30}, "mates": %MATES%}],
    "features": [
    {"id": "s1", "type": "sketch", "part": "base", "plane": "XY", "entities": [{"type": "rectangle", "width": 30, "height": 20}, {"type": "circle", "center": [10, 0], "d": 4}]},
    {"id": "b", "type": "extrude", "part": "base", "sketch": "s1", "depth": 5},
    {"id": "s2", "type": "sketch", "part": "lid", "plane": "XY", "entities": [{"type": "rectangle", "width": 30, "height": 20}]},
    {"id": "l", "type": "extrude", "part": "lid", "sketch": "s2", "depth": 3},
    {"id": "s3", "type": "sketch", "part": "lid", "plane": "XY", "entities": [{"type": "circle", "center": [-10, 0], "d": 4}]},
    {"id": "pin", "type": "extrude", "part": "lid", "sketch": "s3", "depth": 5, "direction": "reverse"}]})";

static RebuildResult hinge(Engine& e, const std::string& mates) {
  std::string d = kHinge;
  d.replace(d.find("%MATES%"), 7, mates);
  return build(e, parseDocument(d));
}

TEST_CASE("mate solver: a hinge leaves one turn; limits stop it; degrees of freedom are reported") {
  Engine e(kernel());
  const std::string pinIn = R"({"type": "concentric", "face": {"feature": "pin", "type": "cylinder"}, "to": {"part": "base", "face": {"type": "cylinder"}}})";
  const std::string onTop = R"({"type": "coincident", "face": {"feature": "l", "normal": "-z"}, "to": {"part": "base", "face": {"normal": "+z"}}})";
  auto r = hinge(e, "[" + pinIn + ", " + onTop + "]");
  INFO(report(r));
  const PartResult& lid = r.parts.at(1);
  CHECK(lid.error.empty());
  CHECK(r.parts.at(0).fixed);
  CHECK(lid.dof == 1);
  CHECK(lid.motion.find("turns about") != std::string::npos);
  CHECK(lid.bounds[0].z == doctest::Approx(0));  // the pin reaches 5 below the lid's bottom at z 5
  // The pin is on the hole's axis: the lid's datum origin is 10 from it, still turned 30 degrees.
  CHECK(std::hypot(lid.frame.origin.x - 10 - 10 * std::cos(M_PI / 6), lid.frame.origin.y - 10 * std::sin(M_PI / 6)) < 1e-3);

  SUBCASE("the same as one hinge mate, with an angle limit that pushes the lid back to 0..10 degrees") {
    Engine e2(kernel());
    auto h = hinge(e2, R"([{"type": "hinge", "face": {"feature": "pin", "type": "cylinder"}, "to": {"part": "base", "face": {"type": "cylinder"}},
      "planes": {"face": {"feature": "l", "normal": "-z"}, "to": {"normal": "+z"}},
      "limits": {"face": "XZ", "to": "XZ", "min": 0, "max": 10}}])");
    INFO(report(h));
    const PartResult& l2 = h.parts.at(1);
    CHECK(l2.error.empty());
    CHECK(l2.dof == 1);
    const double turn = std::atan2(l2.frame.xdir.y, l2.frame.xdir.x) * 180 / M_PI;
    CHECK(turn == doctest::Approx(10).epsilon(1e-4));  // 30 was past the limit: stopped at 10
  }
  SUBCASE("a picked face (near) is in the part's own coordinates: found wherever the part sits") {
    Engine e4(kernel());
    auto n = hinge(e4, "[" + pinIn + R"(, {"type": "coincident", "face": {"near": [[5, 0, 0]]}, "to": {"part": "base", "face": {"normal": "+z"}}}])");
    INFO(report(n));
    CHECK(n.parts.at(1).error.empty());
    CHECK(n.parts.at(1).bounds[0].z == doctest::Approx(0));
  }
  SUBCASE("datums: the lid's own planes on the world's, fully defined") {
    Engine e3(kernel());
    auto d = hinge(e3, R"([{"type": "coincident", "face": "origin", "to": {"part": "world", "face": "origin"}},
      {"type": "coincident", "face": "XY", "to": {"part": "world", "face": "XY"}},
      {"type": "coincident", "face": "XZ", "to": {"part": "world", "face": "XZ"}}])");
    INFO(report(d));
    const PartResult& l3 = d.parts.at(1);
    CHECK(l3.error.empty());
    CHECK(l3.dof == 0);
    CHECK(l3.motion == "fully defined");
    CHECK(std::abs(l3.frame.origin.x) < 1e-6);
    CHECK(l3.frame.xdir.x == doctest::Approx(1));
  }
}

TEST_CASE("mate solver: a chain solves in any order, and a lock carries a part along") {
  Engine e(kernel());
  // c mates to b, b mates to the fixed a: listed before b's mates, solved together anyway.
  auto r = build(e, parseDocument(R"({"version": 1, "units": "mm", "parameters": {}, "parts": [
    {"id": "a", "name": "A"},
    {"id": "c", "name": "C", "at": [0, 0, 50], "mates": [{"type": "coincident", "face": {"normal": "-z"}, "to": {"part": "b", "face": {"normal": "+z"}}}]},
    {"id": "b", "name": "B", "at": [0, 0, 20], "mates": [{"type": "distance", "face": {"normal": "-z"}, "to": {"part": "a", "face": {"normal": "+z"}}, "distance": 2}]},
    {"id": "d", "name": "D", "at": [30, 0, 40], "mates": [{"type": "lock", "face": "origin", "to": {"part": "b", "face": "origin"}}]}],
    "features": [
    {"id": "s1", "type": "sketch", "part": "a", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "e1", "type": "extrude", "part": "a", "sketch": "s1", "depth": 10},
    {"id": "s2", "type": "sketch", "part": "b", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "e2", "type": "extrude", "part": "b", "sketch": "s2", "depth": 10},
    {"id": "s3", "type": "sketch", "part": "c", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 10}]},
    {"id": "e3", "type": "extrude", "part": "c", "sketch": "s3", "depth": 10},
    {"id": "s4", "type": "sketch", "part": "d", "plane": "XY", "entities": [{"type": "rectangle", "width": 4, "height": 4}]},
    {"id": "e4", "type": "extrude", "part": "d", "sketch": "s4", "depth": 4}]})"));
  INFO(report(r));
  auto part = [&](const std::string& id) { for (const auto& p : r.parts) if (p.id == id) return p; return PartResult(); };
  CHECK(part("b").bounds[0].z == doctest::Approx(12));
  CHECK(part("c").bounds[0].z == doctest::Approx(22));
  CHECK(part("d").bounds[0].z == doctest::Approx(32));  // locked to b: b moved down 8, so did d
  CHECK(r.mates.size() == 3);
  for (const auto& m : r.mates) CHECK(m.ok);
}
