// Geometric relations between sketch entities. References are {"entity": stable id, "segment": index};
// segment selects a rectangle side or path segment and is omitted for whole lines and circles.
#pragma once

#include "features.h"

namespace cad {

void applySketchRelations(json& entities, const json& relations, const Params& params);

}  // namespace cad
