// Document operations and the undo stack: the base every edit (user or AI) goes through.
#include <doctest/doctest.h>

#include "docops.h"

using namespace cad;

namespace {
json sample() {
  return json::parse(R"({"version": 1, "units": "mm", "parameters": {"w": 40},
    "features": [
      {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": "w", "height": 30}]},
      {"id": "base", "type": "extrude", "sketch": "s1", "depth": 10},
      {"id": "round", "type": "fillet", "edges": {"feature": "base", "at": "+z"}, "r": 2}]})");
}
std::vector<std::string> ids(const json& doc) {
  std::vector<std::string> out;
  for (const auto& f : doc["features"]) out.push_back(f["id"]);
  return out;
}
}  // namespace

TEST_CASE("set, nested set, remove a key") {
  json doc = sample();
  auto a = applyOps(doc, {{{"op", "set"}, {"id", "round"}, {"path", "r"}, {"value", 3}},
                          {{"op", "set"}, {"id", "s1"}, {"path", "entities.0.height"}, {"value", 25}},
                          {{"op", "set"}, {"id", "base"}, {"path", "name"}, {"value", "Base plate"}}});
  CHECK(doc["features"][2]["r"] == 3);
  CHECK(doc["features"][0]["entities"][0]["height"] == 25);
  CHECK(a.lines[0] == "round r 2 → 3");
  CHECK(a.lines[2] == "Renamed base → Base plate");
  applyOps(doc, a.inverse);
  CHECK(doc == sample());
}

TEST_CASE("insert, delete, move and their inverses") {
  json doc = sample();
  auto a = applyOps(doc, {{{"op", "insert"}, {"after", "base"}, {"feature", {{"type", "chamfer"}, {"edges", {{"parallel", "z"}}}, {"d", 1}}}}});
  CHECK(ids(doc) == std::vector<std::string>{"s1", "base", "chamfer1", "round"});
  CHECK(a.ids[0] == "chamfer1");
  applyOps(doc, a.inverse);
  CHECK(doc == sample());

  auto d = applyOps(doc, {{{"op", "delete"}, {"id", "round"}}});
  CHECK(ids(doc).size() == 2);
  applyOps(doc, d.inverse);
  CHECK(doc == sample());

  applyOps(doc, {{{"op", "insert"}, {"feature", {{"id", "ch"}, {"type", "chamfer"}, {"edges", {{"parallel", "z"}}}, {"d", 1}}}}});
  json before = doc;
  auto m = applyOps(doc, {{{"op", "move"}, {"id", "ch"}, {"after", "base"}}});
  CHECK(ids(doc) == std::vector<std::string>{"s1", "base", "ch", "round"});
  applyOps(doc, m.inverse);
  CHECK(doc == before);
}

TEST_CASE("bad results are rejected and leave the document unchanged") {
  json doc = sample();
  // moving the extrude before its sketch breaks the reference order
  CHECK_THROWS_WITH_AS(applyOps(doc, {{{"op", "move"}, {"id", "base"}, {"after", nullptr}}}),
                       doctest::Contains("would break the model"), DocError);
  CHECK_THROWS_AS(applyOps(doc, {{{"op", "delete"}, {"id", "s1"}}}), DocError);  // base refers to it
  CHECK_THROWS_AS(applyOps(doc, {{{"op", "set"}, {"id", "nope"}, {"path", "r"}, {"value", 1}}}), DocError);
  CHECK_THROWS_AS(applyOps(doc, {{{"op", "set"}, {"id", "base"}, {"path", "id"}, {"value", "x"}}}), DocError);
  // all or nothing: the first op is fine, the second is not
  CHECK_THROWS_AS(applyOps(doc, {{{"op", "set"}, {"id", "round"}, {"path", "r"}, {"value", 5}}, {{"op", "frob"}}}), DocError);
  CHECK(doc == sample());
}

TEST_CASE("parameters and rollback") {
  json doc = sample();
  auto a = applyOps(doc, {{{"op", "param"}, {"name", "w"}, {"value", 60}}, {{"op", "param"}, {"name", "t"}, {"value", "w/10"}},
                          {{"op", "rollback"}, {"id", "base"}}});
  CHECK(doc["parameters"]["w"] == 60);
  CHECK(doc["rollback"] == "base");
  CHECK(a.lines[0] == "Parameter w 40 → 60");
  applyOps(doc, a.inverse);
  CHECK(doc == sample());
  CHECK_THROWS_AS(applyOps(doc, {{{"op", "param"}, {"name", "x"}, {"value", "x + 1"}}}), DocError);  // cycle
}

TEST_CASE("history: undo, redo, grouping, single-line revert") {
  History h(sample());
  h.apply({{{"op", "set"}, {"id", "round"}, {"path", "r"}, {"value", 3}}}, "Edit round");
  CHECK(h.doc()["features"][2]["r"] == 3);
  h.undo();
  CHECK(h.doc() == sample());
  h.redo();
  CHECK(h.doc()["features"][2]["r"] == 3);

  // one AI turn = one undo step, however many edits it makes
  h.apply({{{"op", "param"}, {"name", "w"}, {"value", 50}}}, "AI: wider", "turn-1");
  h.apply({{{"op", "set"}, {"id", "base"}, {"path", "depth"}, {"value", 12}}}, "AI: wider", "turn-1");
  CHECK(h.size() == 2);
  CHECK(h.nextUndo()->lines.size() == 2);
  h.closeGroup();
  h.apply({{{"op", "set"}, {"id", "base"}, {"path", "depth"}, {"value", 14}}}, "AI: deeper", "turn-1");
  CHECK(h.size() == 3);
  h.undo();
  CHECK(h.doc()["features"][1]["depth"] == 12);

  // undo only the "w" line of the AI change, keep the depth
  Change turn = *h.nextUndo();
  h.revertOne(turn, 0);
  CHECK(h.doc()["parameters"]["w"] == 40);
  CHECK(h.doc()["features"][1]["depth"] == 12);
  h.undo();  // the revert itself is undoable
  CHECK(h.doc()["parameters"]["w"] == 50);

  h.undo();
  h.undo();
  CHECK(h.doc() == sample());
  CHECK_FALSE(h.canUndo());
  // a new change clears redo
  h.apply({{{"op", "set"}, {"id", "round"}, {"path", "r"}, {"value", 1}}}, "Edit");
  CHECK_FALSE(h.canRedo());
}

TEST_CASE("history: an edge selector set undoes and redoes exactly") {
  History h(sample());
  json original = h.doc()["features"][2]["edges"];
  json edited = json::parse(R"([
    {"feature": "base", "at": "+z", "exclude": {"near": [[0, -15, 10]]}},
    {"near": [[0, 15, 10]]}
  ])");
  h.apply({{{"op", "set"}, {"id", "round"}, {"path", "edges"}, {"value", edited}}}, "Edit round", "edit:round:1");
  CHECK(h.doc()["features"][2]["edges"] == edited);
  h.closeGroup();
  h.undo();
  CHECK(h.doc() == sample());
  CHECK(h.doc()["features"][2]["edges"] == original);
  h.redo();
  CHECK(h.doc()["features"][2]["edges"] == edited);
  h.discardLast();
  CHECK(h.doc() == sample());
  CHECK_FALSE(h.canRedo());
  CHECK_FALSE(h.canUndo());
}

TEST_CASE("meshes: add, change, remove reference meshes, each undoable") {
  json doc = sample();
  json one = json::array({{{"id", "m1"}, {"name", "Housing"}, {"file", "housing.stl"}}});
  json two = one;
  two.push_back({{"id", "m2"}, {"name", "Lid"}, {"file", "lid.stl"}});

  auto a = applyOps(doc, {{{"op", "meshes"}, {"value", one}}});
  CHECK(doc["meshes"] == one);
  CHECK(a.lines[0] == "Added a reference mesh");
  auto b = applyOps(doc, {{{"op", "meshes"}, {"value", two}}});
  CHECK(doc["meshes"].size() == 2);
  auto c = applyOps(doc, {{{"op", "meshes"}, {"value", json::array({two[1]})}}});
  CHECK(c.lines[0] == "Removed a reference mesh");
  auto d = applyOps(doc, {{{"op", "meshes"}, {"value", json::array({{{"id", "m2"}, {"name", "Cover"}, {"file", "lid.stl"}}})}}});
  CHECK(d.lines[0] == "Changed reference meshes");
  auto e = applyOps(doc, {{{"op", "meshes"}, {"value", nullptr}}});
  CHECK_FALSE(doc.contains("meshes"));  // none: the key goes away, not an empty list

  // Undo in reverse order gets back to the start, features untouched throughout.
  for (auto* x : {&e, &d, &c, &b, &a}) applyOps(doc, x->inverse);
  CHECK(doc == sample());
}

TEST_CASE("meshes: an empty list removes the key; a non-list is refused and changes nothing") {
  json doc = sample();
  applyOps(doc, {{{"op", "meshes"}, {"value", json::array({{{"id", "m1"}, {"file", "a.stl"}}})}}});
  applyOps(doc, {{{"op", "meshes"}, {"value", json::array()}}});
  CHECK_FALSE(doc.contains("meshes"));
  json before = doc;
  CHECK_THROWS_AS(applyOps(doc, {{{"op", "meshes"}, {"value", "a.stl"}}}), DocError);
  CHECK(doc == before);
  // All or nothing: a good meshes op followed by a bad op leaves no meshes behind.
  CHECK_THROWS(applyOps(doc, {{{"op", "meshes"}, {"value", json::array({{{"id", "m1"}}})}}, {{"op", "nope"}}}));
  CHECK(doc == before);
}

TEST_CASE("sheets: Sketchbook sheets are stored like meshes, undoable, ignored by features") {
  json doc = sample();
  json one = json::array({{{"id", "sheet1"}, {"name", "Idea"}, {"entities", json::array()}}});
  auto a = applyOps(doc, {{{"op", "sheets"}, {"value", one}}});
  CHECK(a.lines[0] == "Added a sketch sheet");
  json edited = one;
  edited[0]["entities"].push_back({{"type", "line"}, {"a", {0, 0}}, {"b", {10, 0}}});
  auto b = applyOps(doc, {{{"op", "sheets"}, {"value", edited}}});
  CHECK(b.lines[0] == "Edited a sketch sheet");
  CHECK(doc["sheets"][0]["entities"].size() == 1);
  CHECK(doc["features"].size() == 3);
  CHECK_THROWS_AS(applyOps(doc, {{{"op", "sheets"}, {"value", 5}}}), DocError);
  applyOps(doc, b.inverse);
  applyOps(doc, a.inverse);
  CHECK(doc == sample());
}

TEST_CASE("parts: add a part, put a feature in it, move it; a part in use can't be removed") {
  json doc = sample();
  json parts = json::array({{{"id", "main"}, {"name", "Main"}}, {{"id", "cap"}, {"name", "Cap"}, {"at", {0, 0, 20}}}});
  auto a = applyOps(doc, {{{"op", "parts"}, {"value", parts}}});
  CHECK(a.lines[0] == "Added a part");
  applyOps(doc, {{{"op", "insert"},
                  {"feature", {{"id", "cs"}, {"type", "sketch"}, {"part", "cap"}, {"plane", "XY"},
                               {"entities", json::array({{{"type", "circle"}, {"r", 5}}})}}}},
                 {{"op", "insert"}, {"feature", {{"id", "cx"}, {"type", "extrude"}, {"part", "cap"}, {"sketch", "cs"}, {"depth", 3}}}}});
  json moved = parts;
  moved[1]["at"] = {0, 0, 40};
  auto c = applyOps(doc, {{{"op", "parts"}, {"value", moved}}});
  CHECK(c.lines[0] == "Moved or renamed a part");
  json before = doc;
  CHECK_THROWS(applyOps(doc, {{{"op", "parts"}, {"value", json::array({parts[0]})}}}));
  CHECK(doc == before);
}

TEST_CASE("a part's own parameter") {
  json doc = sample();
  doc["parts"] = json::array({{{"id", "main"}, {"name", "Main"}}});
  const json before = doc;
  auto a = applyOps(doc, {{{"op", "param"}, {"part", "main"}, {"name", "rib"}, {"value", 3}}});
  CHECK(doc["parts"][0]["parameters"]["rib"] == 3);
  CHECK(a.lines[0] == "Parameter main.rib (none) → 3");
  applyOps(doc, a.inverse);
  CHECK(doc == before);
  CHECK_THROWS_AS(applyOps(doc, {{{"op", "param"}, {"part", "nope"}, {"name", "rib"}, {"value", 3}}}), DocError);
  CHECK_THROWS_AS(applyOps(doc, {{{"op", "param"}, {"part", "main"}, {"name", "w"}, {"value", 3}}}), DocError);  // shared name
}

TEST_CASE("meta: document settings (material, appearance, ...) and their undo") {
  json doc = sample();
  auto a = applyOps(doc, {{{"op", "meta"}, {"key", "material"}, {"value", "Aluminum 6061"}}});
  CHECK(doc["material"] == "Aluminum 6061");
  applyOps(doc, a.inverse);
  CHECK(doc == sample());
  CHECK_THROWS(applyOps(doc, {{{"op", "meta"}, {"key", "features"}, {"value", 1}}}));
}

TEST_CASE("renaming a driver preserves IDs, labels and configuration intent") {
  json d=sample();
  d["parameters"]["wall"]="w/10";
  d["features"][0]["name"]="w";
  d["features"][1]["depth"]="wall + w/2";
  d["configurations"]["Long"]["parameters"]["w"]=80;
  d["design"]["parameters"]["w"]["unit"]="mm";
  History h(d);
  h.apply(renameParameter(d,"","w","width"),"Rename");
  CHECK(h.doc()["features"][0]["name"]=="w");
  CHECK(h.doc()["features"][0]["entities"][0]["width"]=="width");
  CHECK(h.doc()["features"][1]["depth"]=="wall + width/2");
  CHECK(h.doc()["parameters"]["wall"]=="width/10");
  CHECK(h.doc()["configurations"]["Long"]["parameters"]["width"]==80);
  CHECK(h.doc()["design"]["parameters"].contains("width"));
  h.undo();
  CHECK(h.doc()["parameters"]["w"]==40);
  CHECK(h.doc()["parameters"]["wall"]=="w/10");
  CHECK_FALSE(h.doc()["parameters"].contains("width"));
  CHECK(h.doc()["features"]==d["features"]);
  h.redo();
  CHECK(h.doc()["parameters"]["width"]==40);
  CHECK_THROWS_AS(renameParameter(d,"","w","wall"),DocError);
  d["design"]["parameters"]["reserved"]["show"]=false;
  CHECK_THROWS_AS(renameParameter(d,"","w","reserved"),DocError);
  d["features"].push_back({{"id","tube"},{"type","structural_member"},{"size","w / 4"}});
  d["features"].push_back({{"id","holes"},{"type","hole"},{"size","w"}});
  applyOps(d,renameParameter(d,"","w","width"));
  CHECK(d["features"].back()["size"]=="w");
  CHECK(d["features"][d["features"].size()-2]["size"]=="width / 4");
}
