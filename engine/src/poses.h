// Motion sweep: drive one parameter (a hinge or fold angle) from one value to another, solve the
// mates at each step, and record where every part goes. A viewer then plays the motion back by
// blending the recorded part frames, without a solver of its own. Parts whose features do not use
// the parameter come from the engine's cache, so each step costs about one mate solve.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "engine.h"

namespace cad {

struct PoseSample {
  double value = 0;
  bool ok = true;     // every feature and mate holds at this value
  std::string error;  // why not, when !ok
  std::map<std::string, Frame> frames;  // part id -> its datum, in world coordinates
};

struct PoseSweep {
  std::string parameter;
  std::vector<PoseSample> samples;  // from `from` to `to`, steps + 1 of them
};

// Throws ParseError if the document has no shared parameter by that name, or steps < 1.
PoseSweep sweepPoses(Engine& engine, Document doc, const std::string& parameter, double from, double to, int steps);

// A frame as 12 numbers: origin, x, y, z (the part's own axes in world coordinates).
json frameJson(const Frame& f);

// {"parameter", "values": [...], "ok": [...], "errors"?: {index: message},
//  "frames": {part id: [[12 numbers] per sample]}}
json posesJson(const PoseSweep& sweep);

}  // namespace cad
