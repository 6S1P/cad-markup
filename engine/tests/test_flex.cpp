// Flex test: parameters pushed to their ends; new failures and new overlaps are reported.
#include <doctest/doctest.h>

#include <memory>

#include "flex.h"
#include "docops.h"
#include <fstream>

using namespace cad;

namespace {
Kernel& kernel() {
  static std::unique_ptr<Kernel> k = makeOcctKernel();
  return *k;
}
const char* kDoc = R"({"version": 1, "units": "mm", "parameters": {"w": 20, "r": 1, "label": "w / 2"},
  "parts": [{"id": "a", "name": "A"}, {"id": "b", "name": "B", "at": [16, 0, 0]}],
  "features": [
    {"id": "s1", "name": "A outline", "type": "sketch", "part": "a", "plane": "XY", "entities": [{"type": "rectangle", "width": "w", "height": 20}]},
    {"id": "e1", "name": "A", "type": "extrude", "part": "a", "sketch": "s1", "depth": 3},
    {"id": "f1", "name": "A top round", "type": "fillet", "part": "a", "edges": {"feature": "e1", "at": "+z"}, "r": "r"},
    {"id": "s2", "name": "B outline", "type": "sketch", "part": "b", "plane": "XY", "entities": [{"type": "rectangle", "width": 10, "height": 20}]},
    {"id": "e2", "name": "B", "type": "extrude", "part": "b", "sketch": "s2", "depth": 3}]})";
}  // namespace

TEST_CASE("flex: a wider part runs into its neighbour") {
  FlexReport r = flexTest(kernel(), parseDocument(kDoc), {{"w", {16, 24}}});
  REQUIRE(r.cases.size() == 2);
  CHECK(r.nominalFailed.empty());
  CHECK(r.nominalOverlaps.empty());
  CHECK(r.cases[0].ok());
  REQUIRE(r.cases[1].overlaps.size() == 1);
  CHECK(r.cases[1].overlaps[0].a == "a");
  CHECK(r.cases[1].overlaps[0].b == "b");
  // 1 x 20 x 3 mm, less what the r 1 fillet on its top edge rounds away
  CHECK(r.cases[1].overlaps[0].volume > 50);
  CHECK(r.cases[1].overlaps[0].volume < 60);
  CHECK(!r.ok());
}

TEST_CASE("flex: a fillet too big for its part fails at the high end") {
  FlexReport r = flexTest(kernel(), parseDocument(kDoc), {{"r", {0.5, 5}}});
  REQUIRE(r.cases.size() == 2);
  CHECK(r.cases[0].ok());
  REQUIRE(r.cases[1].failed.size() == 1);
  CHECK(r.cases[1].failed[0].id == "f1");
  CHECK(flexJson(r)["cases"][1]["failed"][0]["id"] == "f1");
}

TEST_CASE("flex: default ranges are the plain-number parameters, ±20 %") {
  FlexReport r = flexTest(kernel(), parseDocument(kDoc));
  REQUIRE(r.cases.size() == 4);  // w and r; "label" is an expression
  CHECK(r.cases[0].parameter == "r");
  CHECK(r.cases[0].value == doctest::Approx(0.8));
  CHECK(r.cases[3].value == doctest::Approx(24));
  CHECK_THROWS_AS(flexTest(kernel(), parseDocument(kDoc), {{"nope", {1, 2}}}), ParseError);
}

TEST_CASE("flex respects fixed hardware and local drivers, measuring actual hole axes") {
  auto d = parseDocument(R"({
    "parameters":{"hardware":4,"width":60},
    "parts":[{"id":"mount","parameters":{"pitch":24}}],
    "design":{"parameters":{"hardware":{"fixed":true},"width":{"range":[50,70]}},
      "checks":[{"feature":"holes","measure":"pitch","equals":24},
                {"feature":"holes","measure":"center_x","equals":0}]},
    "features":[{"id":"s","type":"sketch","plane":"XY","entities":[{"type":"rectangle","width":"width","height":40}]},
      {"id":"base","type":"extrude","sketch":"s","depth":4},
      {"id":"holes","type":"hole","plane":"XY","offset":4,"points":[["-pitch/2",0],["pitch/2",0]],"d":"hardware","through":true}]
  })");
  auto r = flexTest(kernel(),d);
  CAPTURE(flexJson(r).dump());
  REQUIRE(r.cases.size()==4);
  REQUIRE(r.checks.size()==2);
  CHECK(r.checks[0]["ok"]==true);
  CHECK(r.checks[1]["ok"]==true);
  CHECK_FALSE(r.cases[0].ok());
  CHECK(r.cases[2].ok());
  CHECK(r.cases[3].value==70);
  CHECK_FALSE(r.ok());
}

TEST_CASE("engineering examples retain feature identity and geometry through manual edits and file round trips") {
  auto check=[](const std::string& model,const json& op,bool pitch=false) {
    CAPTURE(model); CAPTURE(op.dump());
    std::ifstream file(std::string(CADENGINE_EXAMPLES_DIR)+"/"+model+".cad.json");
    json original;
    file>>original;
    History history(original);
    Engine engine(kernel());
    auto measure=[&](const json& root) {
      const auto doc=parseDocument(root.dump());
      const auto result=engine.rebuild(doc);
      REQUIRE(result.ok());
      REQUIRE(result.body);
      REQUIRE(kernel().isValid(result.body));
      for (auto& c : designChecks(kernel(),doc,result)) {
        CAPTURE(c.dump());
        CHECK(c.value("ok",false));
      }
      if (pitch) {
        // Moving two equal holes preserves volume. Measure their final axes.
        const auto checks=designChecks(kernel(),doc,result);
        REQUIRE(checks.at(0).at("measure")=="pitch");
        const double distance=checks.at(0).at("actual");
        CHECK(distance==doctest::Approx(root.at("parameters").at("bolt_pitch").get<double>()));
        return distance;
      }
      return kernel().volume(result.body);
    };
    const double before=measure(original);
    history.apply({op},"Manual change");
    auto edited=history.doc();
    const double after=measure(edited);
    CHECK(std::abs(before-after)>0.001);
    for (size_t i=0;i<original["features"].size();++i) {
      CHECK(original["features"][i]["id"]==edited["features"][i]["id"]);
      CHECK(featureRefs(original["features"][i])==featureRefs(edited["features"][i]));
    }
    history.undo();
    CHECK(history.doc()==original);
    CHECK(measure(history.doc())==doctest::Approx(before));
    history.redo();
    CHECK(history.doc()==edited);
    History reopened(json::parse(history.doc().dump(2)));
    CHECK(reopened.doc()==edited);
    CHECK(measure(reopened.doc())==doctest::Approx(after));
  };
  auto param=[](std::string n,double v){return json{{"op","param"},{"name",n},{"value",v}};};
  check("motor_mount",param("width",102));
  check("motor_mount",param("bolt_pitch",50),true);
  check("motor_mount",param("edge_radius",3));
  check("bearing_housing",param("clearance",5));
  check("bearing_housing",param("count",6));
  check("ribbed_support",{{"op","set"},{"id","gusset"},{"path","suppressed"},{"value",true}});
  check("enclosure",param("wall",2.2));
  check("box_and_lid",param("w",72));
  check("bracket",param("t",6));
  check("bracket",{{"op","set"},{"id","wall"},{"path","depth"},{"value","t+1"}});
  check("bracket",{{"op","set"},{"id","wall"},{"path","depth"},{"value",7}});
}

TEST_CASE("motor pattern stays centered while deliberate interface edits change its pitch") {
  auto doc=loadDocument(std::string(CADENGINE_EXAMPLES_DIR)+"/motor_mount.cad.json");
  auto flex=flexTest(kernel(),doc,{{"bolt_pitch",{40,50}}});
  REQUIRE(flex.ok());
  REQUIRE(flex.cases.size()==2);
  CHECK(flex.cases[0].checks[0]["actual"].get<double>()==doctest::Approx(40));
  CHECK(flex.cases[1].checks[0]["actual"].get<double>()==doctest::Approx(50));
}
