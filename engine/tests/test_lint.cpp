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
