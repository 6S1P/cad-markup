// Expressions, parameters and the .cad.json parser (no geometry).
#include <doctest/doctest.h>

#include <map>
#include <string>

#include "expr.h"
#include "features.h"
#include "model.h"

using namespace cad;

namespace {
double ev(const std::string& s, std::map<std::string, double> names = {}) {
  return evalExpr(s, [&](const std::string& n) {
    auto it = names.find(n);
    if (it == names.end()) throw ExprError("unknown " + n);
    return it->second;
  });
}

std::string parseError(const std::string& text) {
  try {
    parseDocument(text);
  } catch (const ParseError& e) {
    return e.what();
  }
  return "";
}
}  // namespace

TEST_CASE("expressions") {
  CHECK(ev("1 + 2 * 3") == doctest::Approx(7));
  CHECK(ev("(1 + 2) * 3") == doctest::Approx(9));
  CHECK(ev("2 ^ 3 ^ 2") == doctest::Approx(512));  // right-associative
  CHECK(ev("10 / 4") == doctest::Approx(2.5));
  CHECK(ev("1in") == doctest::Approx(25.4));
  CHECK(ev(R"(2" + 3cm)") == doctest::Approx(80.8));
  CHECK(ev("10/2+3") == doctest::Approx(8));
  CHECK(ev("1rad") == doctest::Approx(57.29578));
  CHECK_THROWS(ev("3furlong"));
  CHECK(ev("w/2 + wall", {{"w", 60}, {"wall", 2}}) == doctest::Approx(32));
  CHECK(ev("pi") == doctest::Approx(3.14159265358979));
  CHECK(ev("sqrt(16) + abs(-2)") == doctest::Approx(6));
  CHECK(ev("min(3, 1, 2) + max(3, 9)") == doctest::Approx(10));
  CHECK(ev("sin(30) + cos(60) + tan(45)") == doctest::Approx(2));  // degrees
  CHECK(ev("1.5e1") == doctest::Approx(15));
  CHECK_THROWS_AS(ev("1 +"), ExprError);
  CHECK_THROWS_AS(ev("(1 + 2"), ExprError);
  CHECK_THROWS_AS(ev("1 / 0"), ExprError);
  CHECK_THROWS_AS(ev("nope"), ExprError);
  CHECK_THROWS_AS(ev("sqrt(1, 2)"), ExprError);

  auto names = exprNames("w/2 + sqrt(h) * pi - w");
  REQUIRE(names.size() == 3);
  CHECK(names[0] == "w");
  CHECK(names[1] == "h");
}

TEST_CASE("parameters resolve in any order and catch cycles") {
  auto p = resolveParameters(json::parse(R"({"half": "w/2", "w": 60, "wall": "half/10"})"));
  CHECK(p["half"] == doctest::Approx(30));
  CHECK(p["wall"] == doctest::Approx(3));
  CHECK_THROWS_WITH_AS(resolveParameters(json::parse(R"({"a": "b + 1", "b": "a * 2"})")),
                       doctest::Contains("depends on itself"), ParseError);
  CHECK_THROWS_WITH_AS(resolveParameters(json::parse(R"({"a": "zz + 1"})")),
                       doctest::Contains("unknown parameter \"zz\""), ParseError);
}

TEST_CASE("values: numbers and expressions") {
  Params p{{"w", 10}};
  CHECK(evalValue(json(4), p, "x") == doctest::Approx(4));
  CHECK(evalValue(json("w * 2"), p, "x") == doctest::Approx(20));
  CHECK_THROWS_AS(evalValue(json("q"), p, "x"), FeatureError);
  CHECK_THROWS_AS(evalValue(json::array(), p, "x"), FeatureError);
}

TEST_CASE("hole size tables") {
  CHECK(holeDiameter("M3", "clearance") == doctest::Approx(3.4));
  CHECK(holeDiameter("M3", "tap") == doctest::Approx(2.5));
  CHECK(holeDiameter("M12", "clearance") == doctest::Approx(13.5));
  CHECK(holeDiameter("M2.5", "tap") == doctest::Approx(2.05));
  CHECK_THROWS_WITH_AS(holeDiameter("M7", "clearance"), doctest::Contains("unknown hole size"), FeatureError);
}

TEST_CASE("parser errors") {
  CHECK(parseError(R"({"version": 1, "features": [
      {"id": "a", "type": "sketch", "plane": "XY", "entities": []},
      {"id": "a", "type": "extrude", "sketch": "a", "depth": 1}]})")
            .find("used twice") != std::string::npos);
  CHECK(parseError(R"({"version": 1, "features": [
      {"id": "e", "type": "extrude", "sketch": "later", "depth": 1},
      {"id": "later", "type": "sketch", "plane": "XY", "entities": []}]})")
            .find("not an earlier feature") != std::string::npos);
  CHECK(parseError(R"({"version": 1, "features": [
      {"id": "f", "type": "fillet", "edges": {"feature": "ghost"}, "r": 1}]})")
            .find("\"ghost\"") != std::string::npos);
  CHECK(parseError(R"({"version": 1, "parameters": {"a": "b", "b": "a"}, "features": []})")
            .find("depends on itself") != std::string::npos);
  CHECK(parseError(R"({"version": 2, "features": []})").find("newer") != std::string::npos);
  CHECK(parseError(R"({"version": 1, "units": "inch", "features": []})").find("mm") != std::string::npos);
  CHECK(parseError(R"({"version": 1, "features": [{"id": "x", "type": "warp"}]})").find("unknown type") !=
        std::string::npos);
  CHECK(parseError(R"({"version": 1, "rollback": "nope", "features": []})").find("rollback") != std::string::npos);
  CHECK(parseError("{not json").find("not valid JSON") != std::string::npos);
  CHECK(parseError(R"({"version": 1, "features": []})").empty());
}

TEST_CASE("old files keep opening: migrateDocument") {
  json noVersion = json::parse(R"({"features": []})");
  CHECK(migrateDocument(noVersion) == false);  // a file without a version is version 1
  CHECK(noVersion["version"] == kDocumentVersion);
  json current = json::parse(R"({"version": 1, "features": []})");
  CHECK(migrateDocument(current) == false);
  json newer = json{{"version", kDocumentVersion + 1}, {"features", json::array()}};
  CHECK_THROWS_WITH_AS(migrateDocument(newer), doctest::Contains("update the app"), ParseError);
  json bad = json::parse(R"({"version": 0})");
  CHECK_THROWS_AS(migrateDocument(bad), ParseError);
}
