#include <doctest/doctest.h>
#include <cmath>
#include <fstream>
#include "plateassembly.h"
#include "transient.h"

TEST_CASE("3D transient: transfer impact to a clamped part, rebound and respond to a rigid stop") {
  auto k=cad::makeOcctKernel();
  std::ifstream file(std::string(CADENGINE_APP_TESTS_DIR)+"/impact.cad.json");
  cad::json doc;
  file>>doc;
  cad::Engine engine(*k);
  auto result=engine.rebuild(cad::parseDocument(doc.dump()));
  REQUIRE(result.ok());
  const auto cfg=doc["design"]["fea"];
  auto bodies=cad::fea::inputs(*k,result.parts,doc);
  std::atomic<bool> cancel{false};
  auto run=simulate(bodies,cfg,cancel);
  INFO(run.error);
  REQUIRE(run.error.empty());
  REQUIRE(run.samples.size()==80);
  double peak=0,travel=0;
  for(auto& s:run.samples) {
    for(double v:s.stress.at(1)) peak=std::max(v,peak);
    for(size_t i=0;i<s.points[1].size();++i) {
      auto p=run.bodies[1].rest[i];
      if(p.x<-5.9) CHECK(s.points[1][i].z==p.z);
      travel=std::max(travel,s.points[1][i].z-p.z);
    }
  }
  CHECK(peak>0);
  CHECK(travel>0);
  CHECK(run.samples.back().points[0][0].z < run.bodies[0].rest[0].z);
  bodies.pop_back();
  auto free=simulate(bodies,cfg,cancel);
  REQUIRE(free.error.empty());
  double freeTravel=0;
  for(auto& s:free.samples)
    for(size_t i=0;i<s.points[1].size();++i)
      freeTravel=std::max(freeTravel,s.points[1][i].z-free.bodies[1].rest[i].z);
  CHECK(freeTravel>travel+1e-5);
  auto leaf=bodies.at(1);
  leaf.options["velocity"]={0,0,20};
  auto ring=cfg;
  ring["durationMs"]=2.;
  ring["probe"]={{"part","leaf"},{"at",{6,0,4}},{"axis",{0,0,1}},{"startMs",.1}};
  auto vibration=cad::fea::simulate({leaf},ring,cancel);
  REQUIRE(vibration.error.empty());
  CHECK(vibration.cycles>=2);
  CHECK(vibration.probeHz>0);
  auto half=ring;
  half["maxStepUs"]=vibration.dt*5e5;
  auto fine=cad::fea::simulate({leaf},half,cancel);
  REQUIRE(fine.error.empty());
  CHECK(fine.probeHz==doctest::Approx(vibration.probeHz).epsilon(.02));
  cancel=true;
  CHECK(!simulate(bodies,cfg,cancel).error.empty());
}

using namespace cad::fea;
namespace {
Section strip(int nx = 100, int ny = 10) {
  Section s;
  s.thickness = 2;
  s.pitch = 100. / nx;
  for (int j = 0; j <= ny; ++j)
    for (int i = 0; i <= nx; ++i) {
      int k = int(s.nodes.size());
      s.nodes.push_back({100. * i / nx, 10. * j / ny});
      if (!i) s.fixed.push_back(k);
      if (i && j) {
        s.triangles.push_back({k - nx - 2, k - nx - 1, k});
        s.triangles.push_back({k - nx - 2, k, k - 1});
      }
    }
  return s;
}
}  // namespace

TEST_CASE("plate: uniform axial stress, extension and energy in mm N and MPa") {
  Plate plate(strip(1, 1), 1000, 0);
  Field field = plate.load({{1, {10, 0}}, {3, {10, 0}}});
  CHECK(field.peakStress == doctest::Approx(1));
  CHECK(field.displacement[3].x == doctest::Approx(0.1));
  CHECK(field.energy == doctest::Approx(1));
  CHECK(field.strain[1] == doctest::Approx(0.001));
  CHECK_THROWS(plate.solve({{0, {1, 0}}}, {}));
}

TEST_CASE("plate: finite rotations retract a bending tip and release restores the free shape") {
  Plate p(strip(40, 4), 50000, 0.3);
  const int end = p.nearest({100, 5});
  Field state;
  for (int i = 1; i <= 10; ++i) {
    state = p.bend({{end, {0, -2. * i}, 200.}}, {}, i == 1 ? nullptr : &state);
    REQUIRE(state.converged);
  }
  CHECK(state.displacement[end].x < -1.);
  CHECK(state.displacement[end].y < -15.);
  CHECK(state.energy > 0);
  auto free = p.bend({}, {}, &state);
  REQUIRE(free.converged);
  CHECK(free.maxMove < 1e-4);

  CHECK(free.energy < 1e-6);
}

TEST_CASE("plate: finite rotation sliding follows the stop and releases at its edge") {
  Plate p(strip(40, 4), 50000, 0.3);
  auto box = [](double dx) {
    Point v[] = {{97 + dx, 9}, {102 + dx, 9}, {102 + dx, 14}, {97 + dx, 14}};
    Stop stop;
    for (int i = 0; i < 4; ++i) stop.edges.push_back({v[i], v[(i + 1) % 4]});
    return std::vector<Stop>{stop};
  };
  auto original = box(0);
  auto preload = p.bend({}, original);
  REQUIRE(preload.converged);
  REQUIRE(preload.contactForce > 0);
  for (double dx : {-0.1, 0.1}) {
    auto slide = p.bend({}, box(dx), &preload, 0.15, &original);
    REQUIRE(slide.converged);
    REQUIRE(!slide.reactions.empty());
    for (const auto& c : slide.reactions) {
      CHECK(c.force > 0);
      CHECK(c.friction * dx > 0);
      CHECK(std::abs(c.friction) <= 0.15 * c.force + 1e-6);
    }
  }
  auto clear = p.bend({}, box(4), &preload, 0.15, &original);
  REQUIRE(clear.converged);
  CHECK(clear.contacts == 0);
  CHECK(clear.energy < 1e-6);
}

TEST_CASE("plate: in-plane cantilever approaches beam theory on refinement") {
  double previous = 100;
  for (int ny : {4, 12}) {
    Plate plate(strip(10 * ny, ny), 50000, 0.3);
    const int end = plate.nearest({100, 5});
    const auto field = plate.load({{end, {0, 10}}});
    const double beam = 10 * std::pow(100., 3) / (3 * 50000 * (2 * std::pow(10., 3) / 12));
    double error = std::abs(field.displacement[end].y / beam - 1);
    CHECK(error < previous);
    previous = error;
    const auto prescribed = plate.solve({{end, field.displacement[end]}}, {});
    CHECK(prescribed.reaction == doctest::Approx(10));
    const auto soft = plate.solve({{end, field.displacement[end], 2}}, {});
    CHECK(soft.reaction > 0);
    CHECK(soft.reaction < prescribed.reaction);
  }
  CHECK(previous < 0.06);
}

TEST_CASE("plate: frictionless stop releases without tensile contact or residual deflection") {
  Plate p(strip(), 50000, 0.3);
  Stop wall;
  Point corners[] = {{99.5, 9.8}, {101, 9.8}, {101, 12}, {99.5, 12}};
  for (int i = 0; i < 4; ++i) wall.edges.push_back({corners[i], corners[(i + 1) % 4]});
  auto pressed = p.solve({}, {wall});
  CHECK(pressed.converged);
  CHECK(pressed.contacts == 1);
  CHECK(pressed.contactForce > 0);
  CHECK(pressed.displacement.back().y == doctest::Approx(-0.2));
  auto released = p.solve({}, {}, &pressed);
  CHECK(released.contactForce == 0);
  CHECK(released.maxMove == 0);
  CHECK(released.peakStress == 0);
}

TEST_CASE("plate: a returning tip cannot spring through a thin stop or into its bore") {
  Plate plate(strip(), 50000, 0.3);
  int tip = plate.nearest({100, 10});
  const auto deflected = plate.solve({{tip, {0, -1}}}, {});
  Stop stop;
  auto rectangle = [&](double x, double y, double w, double h) {
    Point v[] = {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}};
    for (int j = 0; j < 4; ++j) stop.edges.push_back({v[j], v[(j + 1) % 4]});
  };
  SUBCASE("both ends of the step lie outside") {
    rectangle(99.5, 9.4, 1, 0.2);
  }
  SUBCASE("the free tip lies in a hole") {
    rectangle(99.5, 9.4, 1, 1);
    rectangle(99.7, 9.7, 0.6, 0.6);
    CHECK(plate.solve({}, {stop}).contacts == 0);
  }
  auto field = plate.solve({}, {stop}, &deflected);
  for (int i = 0; i < 3; ++i) {
    REQUIRE(field.converged);
    CHECK(field.contactForce > 0);
    CHECK(field.displacement[tip].y == doctest::Approx(-0.6));
    field = plate.solve({}, {stop}, &field);
  }
  CHECK(plate.solve({{tip, {0, -1}}}, {stop}, &field).contacts == 0);
}

TEST_CASE("plate: crossing a ramp releases stored energy when the stop clears") {
  Plate p(strip(), 50000, 0.3);
  auto field = p.load({});
  auto bent = field;
  double nonlinearPeak = 0;
  double peak = 0;
  // A sloping leading face followed by a vertical edge. Advance across the
  // free tip, then take the stop completely past it.
  for (int i = 0; i <= 32; ++i) {
    const double x = 97 + i * 0.1;
    Point v[] = {{x, 9.5}, {x + 3, 10.5}, {x + 3, 13}, {x, 13}};
    Stop stop;
    for (int j = 0; j < 4; ++j) stop.edges.push_back({v[j], v[(j + 1) % 4]});
    auto next = p.solve({}, {stop}, &field);
    REQUIRE(next.converged);
    bent = p.bend({}, {stop}, &bent);
    REQUIRE(bent.converged);
    nonlinearPeak = std::max(nonlinearPeak, bent.energy);
    peak = std::max(peak, next.energy);
    field = std::move(next);
  }
  CHECK(peak > 0);
  CHECK(field.energy == 0);
  CHECK(field.maxMove == 0);
  CHECK(nonlinearPeak > 0);
  CHECK(bent.energy < 1e-6);
  CHECK(bent.contacts == 0);
}

TEST_CASE("plate: contact on a tongue loads its entire supporting ring") {
  const auto doc = cad::json::parse(R"({
    "version":1, "units":"mm",
    "parts":[{"id":"carrier"}],
    "features":[
      {"id":"annulus","type":"sketch","plane":"XY","entities":[
        {"type":"circle","center":[0,0],"d":80},{"type":"circle","center":[0,0],"d":68}]},
      {"id":"ring","type":"extrude","sketch":"annulus","depth":2},
      {"id":"tongue","type":"sketch","plane":"XY","entities":[
        {"type":"rectangle","center":[-15,0],"width":44,"height":6}]},
      {"id":"leaf","type":"extrude","sketch":"tongue","depth":2,"op":"add"}
    ]})");
  auto k = cad::makeOcctKernel();
  cad::Engine engine(*k);
  auto built = engine.rebuild(cad::parseDocument(doc.dump()));
  REQUIRE(built.ok());
  auto mesh = k->mesh(built.parts.at(0).body, 0.05);
  // Keep the sketch axes even if tessellation makes the Y span slightly larger.
  Plane xy{{{0, 0, 1}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, 2};
  auto section = discretize(mesh, xy, {{0, 37}, {0, -37}}, 0.7);
  Plate plate(section, 50000, 0.3);
  Stop wall;
  Point corners[] = {{5, 2.5}, {10, 2.5}, {10, 6}, {5, 6}};
  for (int i = 0; i < 4; ++i) wall.edges.push_back({corners[i], corners[(i + 1) % 4]});
  auto field = plate.solve({}, {wall});
  CHECK((section.nodes[plate.nearest({7, 3})] - Point{7, 3}).norm2() < 1);
  REQUIRE(field.converged);
  REQUIRE(field.contactForce > 0);
  int rim = plate.nearest({-32, 18});
  CHECK(field.displacement[rim].norm2() > 1e-8);
  CHECK(field.stress[rim] > 0);
  for (int i : section.fixed) CHECK(field.displacement[i].norm2() == 0);
  // An isolated cantilever with the same tip gap would be stiffer.
  section.fixed.push_back(plate.nearest({-34, -2}));
  section.fixed.push_back(plate.nearest({-34, 2}));
  auto rigidRoot = Plate(section, 50000, 0.3).solve({}, {wall});
  REQUIRE(rigidRoot.converged);
  CHECK(rigidRoot.contactForce > field.contactForce);
}

TEST_CASE("plate: CAD preparation respects bores, rigid transforms and depth") {
  const auto doc = cad::json::parse(R"({
    "version":1, "units":"mm",
    "parts":[{"id":"plate"},{"id":"pin","at":[39,8,0]},{"id":"above","at":[0,0,3]}],
    "features":[
      {"id":"s","type":"sketch","plane":"XY","entities":[
        {"type":"rectangle","width":80,"height":10},{"type":"circle","center":[0,0],"d":4}]},
      {"id":"body","type":"extrude","sketch":"s","depth":2},
      {"id":"t","part":"pin","type":"sketch","plane":"XY","entities":[{"type":"circle","center":[0,0],"d":4}]},
      {"id":"post","part":"pin","type":"extrude","sketch":"t","depth":2},
      {"id":"u","part":"above","type":"sketch","plane":"XY","entities":[{"type":"circle","center":[0,0],"d":6}]},
      {"id":"cover","part":"above","type":"extrude","sketch":"u","depth":2}
    ]})");
  auto k = cad::makeOcctKernel();
  cad::Engine engine(*k);
  auto built = engine.rebuild(cad::parseDocument(doc.dump()));
  REQUIRE(built.ok());
  auto s = prepare(*k, built.parts, doc, "plate", 50000, 0.3, 0.5);
  REQUIRE(s.obstacles.size() == 1);
  CHECK(s.obstacles.front().id == "pin");
  CHECK(s.plate->section().nodes[s.plate->nearest({0, 0})].norm2() > 3);
  auto poses = s.rest;
  auto free = s.plate->solve({}, s.stops(poses));
  CHECK(free.contacts == 0);
  poses["pin"].origin.y = 6.7;
  auto pressed = s.plate->solve({}, s.stops(poses), &free);
  REQUIRE(pressed.converged);
  CHECK(pressed.contactForce > 0);
  for (auto& [id, f] : poses) f.origin = f.origin + cad::Vec3{30, 40, 50};
  auto moved = s.plate->solve({}, s.stops(poses), &free);
  CHECK(moved.maxMove == doctest::Approx(pressed.maxMove));
  poses["pin"].origin.z += 1;
  CHECK_THROWS(s.stops(poses));
}

TEST_CASE("plate: sliding latch unloads beyond a ramp and catches on the flat return face") {
  const auto file = std::string(CADENGINE_EXAMPLES_DIR) + "/ramp_latch.cad.json";
  const auto doc = cad::loadDocument(file);
  cad::json data;
  std::ifstream(file) >> data;
  auto k = cad::makeOcctKernel();
  cad::Engine engine(*k);
  auto built = engine.rebuild(doc);
  REQUIRE(built.ok());
  auto s = prepare(*k, built.parts, data, "leaf", 50000, 0.3);
  cad::DragRequest pull;
  pull.part = "slider";
  pull.rayDir = {0, 0, 1};
  pull.start = s.rest;
  auto field = s.plate->load({});
  std::vector<Grip> grips;
  auto drag = [&](double x) {
    pull.grab = pull.start.at("slider").origin;
    pull.rayPoint = {x, 0, 0};
    auto motion = engine.dragParts(doc, built, pull);
    for (auto& [id, pose] : motion.frames) pull.start[id] = pose;
    REQUIRE(pull.start.at("leaf").origin.x == doctest::Approx(x).epsilon(1e-5));
    field = s.plate->solve(grips, s.stops(pull.start), &field);
    REQUIRE(field.converged);
  };
  double peak = 0;
  for (int i = 1; i <= 92; ++i) {
    drag(0.25 * i);
    peak = std::max(peak, field.maxMove);
  }
  CHECK(peak > 1);
  CHECK(field.maxMove == 0);
  CHECK(field.contactForce == 0);
  // A square shoulder resists withdrawal. Deflect the tip clear and repeat.
  for (int i = 1; i <= 15 && field.contactForce < 100; ++i) drag(23 - 0.25 * i);
  CHECK(field.contactForce > 100);
  grips.push_back({s.plate->nearest({46, 0}), {0, -5}, 20});
  for (int i = 0; i <= 50; ++i) {
    drag(19 - i * 0.25);
    CHECK(field.contactForce == 0);
  }
}
