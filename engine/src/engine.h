// The rebuild engine: .cad.json document -> solid body, with per-step caching.
#pragma once

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <set>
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
  std::array<Vec3, 2> bounds{};  // of the placed part
  std::string instanceOf;  // the part it is a copy of ("" = its own features)
  std::string error;  // bad placement
  // Changes exactly when the placed part's shape changes (its features or its placement). A
  // part whose key is unchanged comes out as the very same shape, so a viewer can keep it.
  std::string key;
};

struct RebuildResult {
  Shape body;                          // null if no feature made a solid
  std::vector<std::string> faceOwner;  // feature id per face of `body`
  std::vector<FaceLookPtr> faceLook;   // per face of `body`: color / component name, or null
  std::vector<FeatureStatus> features;
  std::vector<PartResult> parts;       // one per part (empty when the document has no parts)
  std::map<std::string, State> before;  // pre-feature bodies for fillet/chamfer/shell picking
  std::map<std::string, Frame> sketchFrames;  // evaluated planes for the graphical sketch editor
  std::map<std::string, double> parameters;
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
  void clearCache() {
    cache_.clear();
    placed_.clear();
    checked_.clear();
    checkEach_.clear();
  }
  Kernel& kernel() { return kernel_; }
  // Builds independent parts at the same time on up to `threads` threads, each with its own
  // kernel from `makeKernel` (the calling thread uses this engine's kernel). Off by default.
  void setParallel(std::function<std::unique_ptr<Kernel>()> makeKernel, int threads) {
    makeKernel_ = std::move(makeKernel);
    threads_ = std::max(1, threads);
  }

private:
  struct Step {
    State state;  // state after this feature
    FeatureStatus status;
  };
  struct Placed {
    std::string key;  // the part's last step key + its evaluated placement
    Shape shape;
    double volume = 0;
    std::array<Vec3, 2> bounds{};
  };
  Kernel& kernel_;
  std::function<std::unique_ptr<Kernel>()> makeKernel_;
  int threads_ = 1;
  std::vector<std::unique_ptr<Kernel>> pool_;  // kernels of the other threads, kept between rebuilds
  std::map<std::string, Step> cache_;  // key = hash of everything this step depends on
  std::map<std::string, Placed> placed_;  // part id -> its placed shape from the last rebuild
  std::set<std::string> checked_;    // last-step keys of part bodies that passed the geometry check
  std::set<std::string> checkEach_;  // parts whose final check failed: every step is checked
};

}  // namespace cad
