#include "sketchrelations.h"

#include "sketchanalysis.h"

namespace cad {

std::string applySketchRelations(json& entities, const json& relations, const Params& params) {
  if (relations.is_null()) return "";
  if (!relations.is_array()) throw FeatureError("sketch \"relations\" must be an array");
  return solveSketch(entities, relations, params).message;
}

}  // namespace cad
