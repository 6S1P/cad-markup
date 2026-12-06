// The rebuild engine: .cad.json document -> solid body, with per-step caching.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "features.h"
#include "kernel.h"
#include "model.h"

namespace cad {

struct FeatureStatus {
  std::string id, type, name;
  std::string status;      // "ok", "error" or "skipped"
  std::string message;     // error text, or why it was skipped
  std::string suggestion;  // how to fix an error
  json fix;                // the same fix as an edit, when the engine can tell: {"path", "value"}
  std::string warning;     // ok, but probably not what was meant
  bool cached = false;     // result reused from the previous rebuild
  double ms = 0;           // time spent on this feature in this rebuild
  std::string part;        // the part it belongs to (its id; "" when the document has no parts)
};

// One placed part of the result. Its faces are body faces [faceStart, faceStart + faceCount).
struct PartResult {
  std::string id, name;
  int faceStart = 0, faceCount = 0;
  double volume = 0;
  bool skeleton = false;  // the skeleton part: sketches only, no solid
  std::string in;     // the part it sits in ("" = top level)
  std::string error;  // bad placement
  Shape shape;  // the placed part (null for a part without a solid)
};

struct RebuildResult {
  Shape body;                          // null if no feature made a solid
  std::vector<std::string> faceOwner;  // feature id per face of `body`
  std::vector<FaceLookPtr> faceLook;   // per face of `body`: color / component name, or null
  std::vector<FeatureStatus> features;
  std::vector<PartResult> parts;       // one per part (empty when the document has no parts)
  std::map<std::string, State> before;  // pre-feature bodies for fillet/chamfer/shell picking
  std::map<std::string, Frame> sketchFrames;  // evaluated planes for the graphical sketch editor
  std::map<std::string, double> parameters;  // the shared (document) parameters
  std::map<std::string, std::map<std::string, double>> partParameters;  // parts with their own: shared + own
  // What a part's features see (the shared parameters for a part without its own).
  const std::map<std::string, double>& paramsFor(const std::string& part) const {
    auto it = partParameters.find(part);
    return it == partParameters.end() ? parameters : it->second;
  }
  int rebuilt = 0, reused = 0;
  double ms = 0;
  bool ok() const;  // no feature failed
};

class Engine {
public:
  explicit Engine(Kernel& kernel) : kernel_(kernel) {}

  // Rebuilds the document. Steps whose inputs did not change since the last call are
  // reused. Throws ParseError for bad parameters; feature failures are reported per
  // feature instead.
  RebuildResult rebuild(const Document& doc);
  void clearCache() { cache_.clear(); }
  Kernel& kernel() { return kernel_; }

private:
  struct Step {
    State state;  // state after this feature
    FeatureStatus status;
  };
  Kernel& kernel_;
  std::map<std::string, Step> cache_;  // key = hash of everything this step depends on
};

}  // namespace cad
