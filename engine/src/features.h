// Feature implementations (sketch, extrude, revolve, fillet, chamfer, shell, hole) and
// the state they pass along the feature tree. Used by engine.cpp.
#pragma once

#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "kernel.h"
#include "model.h"

namespace cad {

using Params = std::map<std::string, double>;

// A feature failed. `suggestion` tells the user (or the AI) how to fix it.
class FeatureError : public std::runtime_error {
public:
  explicit FeatureError(const std::string& message, std::string suggestion = "")
      : std::runtime_error(message), suggestion(std::move(suggestion)) {}
  std::string suggestion;
  json fix;  // optional machine-applicable fix: {"path": "r", "value": 2.9} on this feature
};

struct SketchData {
  Profile profile;
  Shape region;
  std::vector<Loop> paths;  // open contours (sweep paths), in sketch coordinates
  Shape wire3d;             // a 3D sketch: its polyline (world coordinates), else null
};

// Everything one step hands to the next. Geometry handles are shared; face metadata is copied.
struct State {
  Frame drillFrame;  // placement of the latest hole, for dimension annotations
  Shape body;                          // null until the first solid exists
  std::vector<std::string> faceOwner;  // feature id per face of `body`
  std::vector<FaceLookPtr> faceLook;   // per face of `body`: color / component from an import (or null)
  std::map<std::string, std::shared_ptr<const SketchData>> sketches;
  // Reference geometry by feature id: planes (sketch planes, mirror planes) and axes.
  struct RefAxis {
    Vec3 point, dir;
  };
  std::map<std::string, Frame> planes;
  std::map<std::string, RefAxis> axes;
  std::set<std::string> failed;        // features that failed
  std::set<std::string> suppressed;    // features that were skipped on purpose
  // The solids each feature added or cut, so patterns and mirrors can repeat them.
  struct Tool {
    Shape shape;
    std::string op;  // "add" or "cut"
  };
  std::map<std::string, std::vector<Tool>> tools;
  // Sheet metal: the base flange and every edge flange, so a flat pattern can unfold them.
  struct Flange {
    Vec3 a, d;          // the edge's start (on the sheet's top face) and direction
    double length = 0;  // along the edge
    Vec3 n, s;          // the sheet's top normal, and outward across the edge
    double L = 0, t = 0, r = 0;  // flange length, thickness, inner bend radius
  };
  struct Sheet {
    Shape region;  // the base flange's sketch region
    Vec3 normal;   // its extrude direction
    double t = 0;
    std::vector<Flange> flanges;
  };
  std::shared_ptr<const Sheet> sheet;
  // Geometry checks: a full check after every add / cut is slow on big bodies, so by default
  // an add / cut only marks the body unchecked and the engine checks each part's final body
  // once. `checkEach` (set after that final check failed) checks every step, to name the culprit.
  bool checkEach = false;
  bool unchecked = false;
};

// Runs one feature, updating `state`. Returns a warning ("" if none). Throws
// FeatureError / KernelError on failure; `state` may then be partly changed, so the
// caller passes a copy.
std::string runFeature(Kernel& k, const Feature& f, const Params& params, State& state);

// Number or expression -> value. `what` names the field in error messages.
double evalValue(const json& v, const Params& params, const std::string& what);

// "M3" -> clearance or tap drill diameter (ISO 273 normal / ISO coarse tap drills).
double holeDiameter(const std::string& size, const std::string& kind);

}  // namespace cad
