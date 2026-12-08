// Geometric relations between sketch entities. References are {"entity": stable id, "segment": index};
// segment selects a rectangle side or path segment and is omitted for whole lines and circles.
#pragma once

#include "features.h"

namespace cad {

// Solves the relations (see solveSketch in sketchanalysis.h): free values move, numbers stay.
// Returns a warning ("" when every relation holds); throws FeatureError for a broken relation
// (a missing entity, a type that does not fit).
std::string applySketchRelations(json& entities, const json& relations, const Params& params);

}  // namespace cad
