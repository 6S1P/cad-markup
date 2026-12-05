// Selectors: pick faces and edges by rules ("the top edges of the boss"), never by
// fragile indices. Kernel-neutral: they only look at FaceInfo / EdgeInfo and face owners.
//
// A selector is a JSON object; all its keys must match (AND). An array of selectors is a
// union (OR). Keys:
//   feature: "id"        faces made by that feature / edges touching such a face
//   type:    "plane" | "cylinder" | "cone" | "sphere" | "torus"   (faces)
//            "line" | "circle"                                    (edges)
//   normal:  "+z", "-x", ...   planar faces facing that way
//   parallel:"x" | "y" | "z"   straight edges along that axis
//   axis:    "x" | "y" | "z"   circle edges / cylinder faces around that axis
//   radius:  number            circle edges / cylinder faces with that radius
//   at:      "+z", "-x", ...   keep only the extreme ones along that direction
//                              (applied last, among what the other keys left)
//   near:    [[x,y,z], ...]    closest item to each point (exact distance)
//   tol:     number            maximum near distance in mm (default 0.5)
//   exclude: selector          subtract another selector (applied last)
//   all:     true              everything
//   ids:     [0, 3]            raw indices (allowed, but they change when the model does)
#pragma once

#include <string>
#include <vector>

#include "features.h"

namespace cad {

std::vector<int> selectFaces(Kernel& k, const State& s, const json& selector, const Params& params,
                             std::vector<std::string>* warnings = nullptr);
std::vector<int> selectEdges(Kernel& k, const State& s, const json& selector, const Params& params,
                             std::vector<std::string>* warnings = nullptr);

// Toggles a picked item without replacing the existing rules with fragile indices. `before`
// is the state immediately before the fillet/chamfer/shell, including its face owners.
json toggleEdge(Kernel& k, const json& selector, const State& before, int edge, bool add,
                const Params& params = {});
json toggleFace(Kernel& k, const json& selector, const State& before, int face, bool add,
                const Params& params = {});

}  // namespace cad
