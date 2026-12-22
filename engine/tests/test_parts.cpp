// Assemblies: several parts in one document, each with its own features, then placed.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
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

namespace {
std::string skeletonDoc(double pcb) {
  return std::string(R"({"version": 1, "units": "mm", "parameters": {"pcb_w": )") + std::to_string(pcb) + R"(, "gap": 1},
  "parts": [{"id": "skel", "name": "Skeleton", "skeleton": true}, {"id": "case", "name": "Case"},
            {"id": "lid", "name": "Lid", "at": [0, 0, 20]}],
  "features": [
    {"id": "pcb", "type": "sketch", "part": "skel", "plane": "XY", "entities": [{"type": "rectangle", "width": "pcb_w", "height": 20}]},
    {"id": "wall", "type": "sketch", "part": "skel", "plane": "XY", "entities": [{"type": "rectangle", "width": "pcb_w + 2 * gap", "height": 22}]},
    {"id": "c1", "type": "extrude", "part": "case", "sketch": "wall", "depth": 10},
    {"id": "c2", "type": "extrude", "part": "case", "sketch": "pcb", "depth": 5, "op": "cut", "direction": "normal"},
    {"id": "l1", "type": "extrude", "part": "lid", "sketch": "wall", "depth": 2}]})";
}
}  // namespace

TEST_CASE("skeleton: parts build on its sketches; one change updates every part") {
  Engine e(kernel());
  auto r = e.rebuild(parseDocument(skeletonDoc(30)));
  REQUIRE(r.ok());
  REQUIRE(r.parts.size() == 3);
  CHECK(r.parts[0].skeleton);
  CHECK(r.parts[0].faceCount == 0);
  CHECK(r.parts[2].volume == doctest::Approx(32 * 22 * 2).epsilon(1e-6));
  r = e.rebuild(parseDocument(skeletonDoc(40)));
  REQUIRE(r.ok());
  CHECK(r.parts[1].volume == doctest::Approx(42 * 22 * 10 - 40 * 20 * 5).epsilon(1e-6));
  CHECK(r.parts[2].volume == doctest::Approx(42 * 22 * 2).epsilon(1e-6));
  CHECK(r.reused == 0);
  // The same document again: everything is reused.
  r = e.rebuild(parseDocument(skeletonDoc(40)));
  CHECK(r.rebuilt == 0);
}

TEST_CASE("skeleton: errors") {
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "s", "skeleton": true}, {"id": "a"}], "features": [
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "circle", "r": 5}]},
    {"id": "b1", "type": "extrude", "sketch": "s1", "depth": 1}]})"),
                       doctest::Contains("give this feature \"part\""), ParseError);
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "s", "skeleton": true}, {"id": "t", "skeleton": true}], "features": []})"),
                       doctest::Contains("both a skeleton"), ParseError);
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "s", "skeleton": true}, {"id": "a"}, {"id": "b"}], "features": [
    {"id": "s1", "type": "sketch", "part": "a", "plane": "XY", "entities": [{"type": "circle", "r": 5}]},
    {"id": "b1", "type": "extrude", "part": "b", "sketch": "s1", "depth": 1}]})"),
                       doctest::Contains("or of the skeleton \"s\""), ParseError);
}

TEST_CASE("scoped parameters: each part has its own, next to the shared ones") {
  const char* text = R"({"version": 1, "units": "mm", "parameters": {"case_w": 40, "gap": "case_w / 4"},
  "parts": [{"id": "case", "name": "Case", "parameters": {"t": 10}},
            {"id": "bezel", "name": "Bezel", "parameters": {"t": 2, "inner": "case_w - 2 * t"}, "at": [0, 0, "t * 10"]},
            {"id": "spare", "name": "Spare"}],
  "features": [
    {"id": "s1", "type": "sketch", "part": "case", "plane": "XY", "entities": [{"type": "rectangle", "width": "case_w", "height": "case_w"}]},
    {"id": "e1", "type": "extrude", "part": "case", "sketch": "s1", "depth": "t"},
    {"id": "s2", "type": "sketch", "part": "bezel", "plane": "XY", "entities": [{"type": "rectangle", "width": "inner", "height": "inner"}]},
    {"id": "e2", "type": "extrude", "part": "bezel", "sketch": "s2", "depth": "t"},
    {"id": "s3", "type": "sketch", "part": "spare", "plane": "XY", "entities": [{"type": "circle", "r": 1}]},
    {"id": "e3", "type": "extrude", "part": "spare", "sketch": "s3", "depth": 1}]})";
  Document doc = parseDocument(text);
  Engine e(kernel());
  auto r = e.rebuild(doc);
  REQUIRE(r.ok());
  CHECK(r.parts[0].volume == doctest::Approx(40 * 40 * 10).epsilon(1e-6));
  CHECK(r.parts[1].volume == doctest::Approx(36 * 36 * 2).epsilon(1e-6));
  CHECK(r.paramsFor("bezel").at("inner") == doctest::Approx(36));
  CHECK(r.paramsFor("spare").count("t") == 0);
  auto users = parameterUsers(doc);
  CHECK(users["case_w"] == std::set<std::string>{"case", "bezel"});
  CHECK(users["gap"].empty());
  // A shared name cannot also be a part's.
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parameters": {"t": 1}, "parts": [{"id": "a", "parameters": {"t": 2}}], "features": []})"),
                       doctest::Contains("also a shared parameter"), ParseError);
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "a", "parameters": {"t": "nope"}}], "features": []})"),
                       doctest::Contains("part \"a\""), ParseError);
}

TEST_CASE("sub-assemblies: a part sits in another and moves with it") {
  const char* text = R"({"version": 1, "units": "mm", "parameters": {"lift": 50},
  "parts": [{"id": "case", "name": "Case"},
            {"id": "display", "name": "Display module", "at": [0, 0, "lift"], "rotate": {"axis": "z", "angle": 90}},
            {"id": "window", "name": "Window", "in": "display"},
            {"id": "bezel", "name": "Bezel", "in": "display", "at": [10, 0, 2]}],
  "features": [
    {"id": "s1", "type": "sketch", "part": "case", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 40}]},
    {"id": "e1", "type": "extrude", "part": "case", "sketch": "s1", "depth": 5},
    {"id": "s2", "type": "sketch", "part": "window", "plane": "XY", "entities": [{"type": "rectangle", "width": 30, "height": 20}]},
    {"id": "e2", "type": "extrude", "part": "window", "sketch": "s2", "depth": 1},
    {"id": "s3", "type": "sketch", "part": "bezel", "plane": "XY", "entities": [{"type": "rectangle", "width": 4, "height": 4}]},
    {"id": "e3", "type": "extrude", "part": "bezel", "sketch": "s3", "depth": 1}]})";
  Engine e(kernel());
  auto r = e.rebuild(parseDocument(text));
  REQUIRE(r.ok());
  REQUIRE(r.parts.size() == 4);
  CHECK(r.parts[1].faceCount == 0);  // the group has no solid of its own
  CHECK(r.parts[2].in == "display");
  // Window: turned with the display (20 wide in x, 30 in y), lifted to z = 50.
  const auto& faces = kernel().faces(r.body);
  std::array<Vec3, 2> w = kernel().faceBounds(r.body, [&] {
    std::vector<int> ids;
    for (int i = r.parts[2].faceStart; i < r.parts[2].faceStart + r.parts[2].faceCount; ++i) ids.push_back(i);
    return ids;
  }());
  CHECK(w[1].x - w[0].x == doctest::Approx(20).epsilon(1e-6));
  CHECK(w[0].z == doctest::Approx(50).epsilon(1e-6));
  // Bezel: its own move (10, 0, 2) happens in the display's coordinates, so it ends up at y = 10.
  std::vector<int> ids;
  for (int i = r.parts[3].faceStart; i < r.parts[3].faceStart + r.parts[3].faceCount; ++i) ids.push_back(i);
  std::array<Vec3, 2> b = kernel().faceBounds(r.body, ids);
  CHECK((b[0].y + b[1].y) / 2 == doctest::Approx(10).epsilon(1e-6));
  CHECK((b[0].x + b[1].x) / 2 == doctest::Approx(0).epsilon(1e-6));
  CHECK(b[0].z == doctest::Approx(52).epsilon(1e-6));
  (void)faces;
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "a", "in": "b"}, {"id": "b", "in": "a"}], "features": []})"),
                       doctest::Contains("inside itself"), ParseError);
  CHECK_THROWS_WITH_AS(parseDocument(R"({"version": 1, "parts": [{"id": "a", "in": "zz"}], "features": []})"),
                       doctest::Contains("not in \"parts\""), ParseError);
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

TEST_CASE("revisions: release bumps only parts whose geometry changed") {
  CHECK(nextRevision("") == "A");
  CHECK(nextRevision("C") == "D");
  CHECK(nextRevision("Z") == "AA");
  CHECK(nextRevision("AZ") == "BA");
  json doc = json::parse(kTwoParts);
  Engine e(kernel());
  auto r = e.rebuild(parseDocument(doc.dump()));
  std::vector<std::string> changes;
  doc["parts"] = releaseParts(doc["parts"], r, &changes);
  CHECK(doc["parts"][0]["rev"] == "A");
  CHECK(doc["parts"][1]["rev"] == "A");
  CHECK(changes.size() == 2);
  r = e.rebuild(parseDocument(doc.dump()));
  CHECK(r.parts[0].rev == "A");
  CHECK(!r.parts[0].modified);
  // Moving the lid is not a new revision; changing the base is.
  doc["parts"][1]["at"] = json::array({0, 0, 99});
  doc["features"][1]["depth"] = 12;
  r = e.rebuild(parseDocument(doc.dump()));
  CHECK(r.parts[0].modified);
  CHECK(!r.parts[1].modified);
  changes.clear();
  doc["parts"] = releaseParts(doc["parts"], r, &changes);
  CHECK(doc["parts"][0]["rev"] == "B");
  CHECK(doc["parts"][1]["rev"] == "A");
  REQUIRE(changes.size() == 1);
  CHECK(changes[0] == "Base: A → B");
  r = e.rebuild(parseDocument(doc.dump()));
  CHECK(!r.parts[0].modified);
}

TEST_CASE("reference import: a part of another .cad.json, rebuilt when its source changes") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "cadengine_ref_test";
  fs::create_directories(dir);
  const std::string source = (dir / "display.cad.json").generic_string();
  auto writeSource = [&](int windowW) {
    std::ofstream(source) << R"({"version": 1, "parts": [{"id": "frame", "name": "Frame"}, {"id": "window", "name": "Window", "at": [0, 0, 50]}],
      "features": [
        {"id": "s1", "type": "sketch", "part": "frame", "plane": "XY", "entities": [{"type": "circle", "r": 5}]},
        {"id": "e1", "type": "extrude", "part": "frame", "sketch": "s1", "depth": 1},
        {"id": "s2", "type": "sketch", "part": "window", "plane": "XY", "entities": [{"type": "rectangle", "width": )"
                          << windowW << R"(, "height": 10}]},
        {"id": "e2", "type": "extrude", "part": "window", "sketch": "s2", "depth": 2}]})";
  };
  writeSource(20);
  const std::string text = std::string(R"({"version": 1, "features": [
    {"id": "w", "type": "import", "file": ")") + source + R"(", "source_part": "window", "at": [0, 0, 5]},
    {"id": "h", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[0, 0]], "d": 2, "through": true}]})";
  Engine e(kernel());
  auto r = e.rebuild(parseDocument(text));
  REQUIRE(r.ok());
  CHECK(kernel().volume(r.body) == doctest::Approx(20 * 10 * 2 - 3.14159265 * 2).epsilon(1e-4));
  auto b = kernel().bounds(r.body);
  CHECK(b[0].z == doctest::Approx(5).epsilon(1e-6));  // the part's own body, not its placement in the source
  // Unchanged source: reused. Edited source: rebuilt.
  r = e.rebuild(parseDocument(text));
  CHECK(r.rebuilt == 0);
  writeSource(30);
  r = e.rebuild(parseDocument(text));
  CHECK(r.rebuilt == 2);
  CHECK(kernel().volume(r.body) == doctest::Approx(30 * 10 * 2 - 3.14159265 * 2).epsilon(1e-4));
  // Which part, and errors in the source.
  auto bad = e.rebuild(parseDocument(std::string(R"({"version": 1, "features": [{"id": "w", "type": "import", "file": ")") + source + R"("}]})"));
  CHECK(bad.features[0].message.find("source_part") != std::string::npos);
  fs::remove_all(dir);
}

TEST_CASE("nested references invalidate both the rebuild cache and the local solid cache") {
  namespace fs = std::filesystem;
  auto dir=fs::temp_directory_path()/"cadengine_ref_nested_cache";
  fs::create_directories(dir);
  auto k=cad::makeOcctKernel();
  k->setStepCache((dir/"cache").generic_string());
  auto plate=[&](int depth) {
    std::ofstream(dir/"part.cad.json") << R"({"version":1,"features":[
      {"id":"s","type":"sketch","plane":"XY","entities":[{"type":"rectangle","width":3,"height":4}]},
      {"id":"e","type":"extrude","sketch":"s","depth":)" << depth << "}]}";
  };
  plate(2);
  std::ofstream(dir/"sub.cad.json") << R"({"version":1,"features":[{"id":"a","type":"import","file":"part.cad.json"}]})";
  std::ofstream(dir/"root.cad.json") << R"({"version":1,"features":[{"id":"b","type":"import","file":"sub.cad.json"}]})";
  auto d=loadDocument((dir/"root.cad.json").generic_string());
  Engine e(*k);
  auto a=e.rebuild(d);
  REQUIRE(a.ok());
  CHECK(k->volume(a.body)==doctest::Approx(24));
  CHECK(e.rebuild(d).reused==1);
  REQUIRE(fs::exists(dir/"cache"));
  Engine warm(*k);
  auto cached=warm.rebuild(d);
  REQUIRE(cached.ok());
  CHECK(cached.faceOwner==a.faceOwner);
  CHECK(k->volume(cached.body)==doctest::Approx(24));
  plate(4);
  auto b=e.rebuild(d);
  REQUIRE(b.ok());
  CHECK(b.reused==0);
  CHECK(k->volume(b.body)==doctest::Approx(48));
}

TEST_CASE("reference import: relative to its document, stopped early, mirrored") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "cadengine_ref_mirror_test";
  fs::create_directories(dir / "sub");
  // The source: a 20 x 10 x 4 block from x = 5 to 25, then a 2 mm hole (the "last detail").
  std::ofstream(dir / "arm.cad.json") << R"({"version": 1, "features": [
    {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "corner": [5, 0], "width": 20, "height": 10}]},
    {"id": "e1", "type": "extrude", "sketch": "s1", "depth": 4},
    {"id": "h1", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[15, 5]], "d": 2, "through": true}]})";
  // The importing model sits in the same folder and names the source without a folder.
  std::ofstream(dir / "left.cad.json") << R"({"version": 1, "features": [
    {"id": "w", "type": "import", "file": "arm.cad.json", "source_rollback": "e1", "mirror": "YZ"}]})";
  Engine e(kernel());
  auto r = e.rebuild(loadDocument((dir / "left.cad.json").string()));
  INFO(r.features[0].message);
  REQUIRE(r.ok());
  CHECK(kernel().volume(r.body) == doctest::Approx(20 * 10 * 4).epsilon(1e-9));  // stopped before the hole
  auto b = kernel().bounds(r.body);
  CHECK(b[0].x == doctest::Approx(-25).epsilon(1e-9));  // mirrored across YZ
  CHECK(b[1].x == doctest::Approx(-5).epsilon(1e-9));

  // A relative path is not read from the process's folder: the same text without a base dir fails.
  const fs::path before = fs::current_path();
  fs::current_path(dir / "sub");
  Document noBase = parseDocument(R"({"version": 1, "features": [{"id": "w", "type": "import", "file": "arm.cad.json"}]})");
  auto missing = e.rebuild(noBase);
  CHECK(!missing.ok());
  noBase.baseDir = dir.string();
  auto found = e.rebuild(noBase);
  CHECK(found.ok());
  fs::current_path(before);

  // A feature the source doesn't have is a clear error.
  Document wrong = parseDocument(R"({"version": 1, "features": [{"id": "w", "type": "import", "file": "arm.cad.json", "source_rollback": "nope"}]})");
  wrong.baseDir = dir.string();
  auto bad = e.rebuild(wrong);
  CHECK(bad.features[0].message.find("no feature \"nope\"") != std::string::npos);
  CHECK(bad.features[0].suggestion.find("e1") != std::string::npos);
  fs::remove_all(dir);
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
