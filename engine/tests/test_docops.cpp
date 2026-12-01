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
