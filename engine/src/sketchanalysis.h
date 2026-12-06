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

}  // namespace cad
