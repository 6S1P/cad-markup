// Model lint: hints about fragile modeling, read from the document alone.
#include <doctest/doctest.h>

#include <string>

#include "lint.h"
#include "model.h"

using namespace cad;

namespace {
int count(const std::vector<LintIssue>& issues, const std::string& rule, const std::string& feature = "") {
  int n = 0;
  for (const auto& i : issues) n += i.rule == rule && (feature.empty() || i.feature == feature);
  return n;
}
}  // namespace

TEST_CASE("lint: a clean model has no issues") {
  auto issues = lintDocument(parseDocument(R"({"version": 1, "parameters": {"w": 40, "h": 10},
    "features": [
      {"id": "s1", "name": "Base sketch", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": "w", "height": "w"}]},
      {"id": "b1", "name": "Base", "type": "extrude", "sketch": "s1", "depth": "h"},
      {"id": "f1", "name": "Round edges", "type": "fillet", "edges": {"feature": "b1", "parallel": "z"}, "r": 2}]})"));
  CHECK(issues.empty());
}

TEST_CASE("lint: selector pick points are not repeated dimensions") {
  // 4.5 appears in three fillets, but only as "near" pick points: where an edge is, not a size.
  auto issues = lintDocument(parseDocument(R"({"version": 1, "parameters": {"w": 40, "h": 10},
    "features": [
      {"id": "s1", "name": "Base sketch", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": "w", "height": "w"}]},
      {"id": "b1", "name": "Base", "type": "extrude", "sketch": "s1", "depth": "h"},
      {"id": "f1", "name": "Round 1", "type": "fillet", "edges": {"near": [[20, 4.5, 10]]}, "r": 1},
      {"id": "f2", "name": "Round 2", "type": "fillet", "edges": {"near": [[-20, 4.5, 10]]}, "r": 1},
      {"id": "f3", "name": "Round 3", "type": "fillet", "edges": {"feature": "b1", "exclude": {"near": [[4.5, 20, 10]]}}, "r": 1}]})"));
  CHECK(count(issues, "repeated-value") == 0);
}

TEST_CASE("lint: unnamed features, fillets mid-tree, sketches on fillets") {
  auto issues = lintDocument(parseDocument(R"({"version": 1, "features": [
      {"id": "s1", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 30}]},
      {"id": "b1", "name": "Base", "type": "extrude", "sketch": "s1", "depth": 10},
      {"id": "f1", "name": "Round", "type": "fillet", "edges": {"feature": "b1", "parallel": "z"}, "r": 3},
      {"id": "s2", "name": "On the fillet", "type": "sketch", "plane": {"face": {"feature": "f1"}}, "entities": [{"type": "circle", "r": 1.5}]},
      {"id": "b2", "name": "Boss", "type": "extrude", "sketch": "s2", "depth": 5, "op": "add"}]})"));
  CHECK(count(issues, "unnamed", "s1") == 1);
  CHECK(count(issues, "unnamed") == 1);
  CHECK(count(issues, "fillet-mid-tree", "b2") == 1);
  CHECK(count(issues, "cosmetic-reference", "s2") == 1);
}

TEST_CASE("lint: the same value typed in several features or parts") {
  auto issues = lintDocument(parseDocument(R"({"version": 1,
    "parts": [{"id": "case", "name": "Case"}, {"id": "lid", "name": "Lid"}],
    "features": [
      {"id": "s1", "name": "Case outline", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 44, "height": 34}]},
      {"id": "b1", "name": "Case", "type": "extrude", "sketch": "s1", "depth": 12},
      {"id": "h1", "name": "Screws", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[18, 13], [-18, 13]], "d": 2.5, "depth": 6},
      {"id": "h2", "name": "More screws", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[18, -13], [-18, -13]], "d": 2.5, "depth": 6},
      {"id": "h3", "name": "Last screw", "type": "hole", "plane": {"face": {"normal": "+z"}}, "points": [[0, 0]], "d": 2.5, "depth": 4},
      {"id": "s2", "name": "Lid outline", "part": "lid", "type": "sketch", "plane": "XY", "entities": [{"type": "rectangle", "width": 44, "height": 34}]},
      {"id": "l1", "name": "Lid", "part": "lid", "type": "extrude", "sketch": "s2", "depth": 2}]})"));
  // 44 and 34 are in both parts; 2.5 is typed in three holes of one part.
  int inParts = 0, repeated = 0;
  for (const auto& i : issues) {
    if (i.rule == "value-in-parts") {
      ++inParts;
      CHECK((i.message.find("44") != std::string::npos || i.message.find("34") != std::string::npos));
    }
    if (i.rule == "repeated-value") {
      ++repeated;
      CHECK(i.message.find("2.5") != std::string::npos);
    }
  }
  CHECK(inParts == 2);
  CHECK(repeated == 1);  // 18 and 13 are in two holes only; 6 in two
}

TEST_CASE("lint: a hole and the pin that goes in it, sized separately") {
  const char* text = R"({"version": 1, "parameters": {"pin_d": 3, "clearance": 0.2},
    "parts": [{"id": "case", "name": "Case"}, {"id": "lid", "name": "Lid"}],
    "features": [
      {"id": "s1", "name": "Case sketch", "type": "sketch", "part": "case", "plane": "XY", "entities": [{"type": "rectangle", "width": 40, "height": 40}]},
      {"id": "b1", "name": "Case", "type": "extrude", "part": "case", "sketch": "s1", "depth": 10},
      {"id": "s2", "name": "Pin hole sketch", "type": "sketch", "part": "case", "plane": "XY", "entities": [{"type": "circle", "d": 3.2}]},
      {"id": "h1", "name": "Pin hole", "type": "extrude", "part": "case", "sketch": "s2", "depth": 5, "op": "cut"},
      {"id": "s3", "name": "Lid sketch", "type": "sketch", "part": "lid", "plane": "XY", "entities": [{"type": "rectangle", "width": 30, "height": 30}]},
      {"id": "b2", "name": "Lid", "type": "extrude", "part": "lid", "sketch": "s3", "depth": 2},
      {"id": "s4", "name": "Pin sketch", "type": "sketch", "part": "lid", "plane": "XY", "entities": [{"type": "circle", "r": "pin_d / 2"}]},
      {"id": "p1", "name": "Pin", "type": "extrude", "part": "lid", "sketch": "s4", "depth": 4, "op": "add"}]})";
  auto issues = lintDocument(parseDocument(text));
  CHECK(count(issues, "mating-value", "h1") == 1);
  CHECK(count(issues, "mating-value") == 1);
  // Written from the same parameter: linked, no hint.
  std::string linked = text;
  linked.replace(linked.find("\"d\": 3.2"), 8, "\"d\": \"pin_d + clearance\"");
  CHECK(count(lintDocument(parseDocument(linked)), "mating-value") == 0);
  // Far apart sizes don't match up.
  std::string apart = text;
  apart.replace(apart.find("\"d\": 3.2"), 8, "\"d\": 8.0");
  CHECK(count(lintDocument(parseDocument(apart)), "mating-value") == 0);
}

TEST_CASE("lint separates uncertain intent from definite expression errors") {
  auto doc=parseDocument(R"({"features":[
    {"id":"s","type":"sketch","name":"Sketch1","plane":"XY","entities":[{"type":"circle","center":[1,2],"r":4,"free":["center"]}]},
    {"id":"e","type":"extrude","sketch":"s","name":"Boss","depth":5},
    {"id":"f","type":"fillet","name":"Finish","edges":{"ids":[0]},"r":1}]})");
  auto hints=lintDocument(doc);
  CHECK(count(hints,"generic-name","s")==1);
  CHECK(count(hints,"underdefined","s")==1);
  CHECK(count(hints,"fragile-reference","f")==1);
  for (const auto& h : hints) CHECK(h.severity!="error");
  doc.parameters={{"w","w+1"}};
  auto bad=lintDocument(doc);
  REQUIRE(!bad.empty());
  CHECK(bad.front().severity=="error");
}
