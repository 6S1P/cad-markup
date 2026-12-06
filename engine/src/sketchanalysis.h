#pragma once

#include "features.h"

namespace cad {

struct SketchEntityDefinition {
  bool underdefined = true;
  bool conflicting = false;
  std::vector<bool> segments;
};

struct SketchDefinition {
  int degreesOfFreedom = 0;
  bool conflicting = false;
  std::vector<SketchEntityDefinition> entities;

  bool fullyDefined() const { return degreesOfFreedom == 0 && !conflicting; }
};

SketchDefinition analyzeSketchDefinition(const json& entities, const json& relations, const Params& params);

// A point being dragged in the editor: entity index, its field ("a", "center", "corner",
// "points.2", "segments.0.line", ...) and where the cursor is (sketch mm).
struct SketchDrag {
  int entity = -1;
  std::string field;
  double x = 0, y = 0;
};

struct SketchSolve {
  bool solved = true;   // every relation holds (false: `message` says which do not)
  bool moved = false;   // free values were (re)computed
  std::string message;  // why not, or why a drag did nothing
};

// The one sketch solver, for rebuilds and dragging: moves the free values of `entities` so
// every relation holds (and a dragged point follows the cursor), as little as possible and
// keeping free lines at their length where it can. Plain numbers are dimensions and never
// move: if relations cannot hold without moving them, nothing moves and solved is false.
SketchSolve solveSketch(json& entities, const json& relations, const Params& params, const SketchDrag* drag = nullptr);

}  // namespace cad
