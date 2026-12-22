// The rebuild engine: .cad.json document -> solid body, with per-step caching.
#pragma once

#include <algorithm>
#include <atomic>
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
  bool skeleton = false;  // the skeleton part: sketches only, no solid
  std::string in;     // the part it sits in ("" = top level)
  std::array<Vec3, 2> bounds{};  // of the placed part
  std::string instanceOf;  // the part it is a copy of ("" = its own features)
  std::string error;  // bad placement
  // Changes exactly when the placed part's shape changes (its features or its placement). A
  // part whose key is unchanged comes out as the very same shape, so a viewer can keep it.
  std::string key;
  // Changes exactly when the part's geometry changes (not when it is only moved): what a
  // released revision remembers.
  std::string geometryKey;
  std::string rev;        // its revision label ("" = never released)
  bool modified = false;  // its geometry changed since that revision was released
  Shape shape;            // the placed part
  Shape body;         // the part's own solid, before placement (null when it has none)
  // The part's own datum (origin, X, Y, Z = normal) where it ended up: placement, then mates.
  Frame frame;
  bool fixed = false;  // anchored: mates move other parts, never this one
  int dof = -1;        // degrees of freedom the mates leave free (-1: not moved by mates)
  std::string motion;  // what is still free: "fully defined", "turns about [0, 0, 1]", ...
};

// One listed mate after the solve.
struct MateStatus {
  std::string part;  // the part that lists it
  int index = 0;     // 1-based, in that part's "mates"
  std::string type;
  bool ok = true;
  std::string message;
};

// A part's placement, from its own level up through its parents: rotate about the origin, then move.
struct PlaceStep {
  Vec3 axis{0, 0, 1};
  double angle = 0;
  Vec3 at{0, 0, 0};
};
struct RebuildResult;
std::vector<PlaceStep> placementChain(const Document& doc, const RebuildResult& res, const Part& p);
Frame placeFrame(const std::vector<PlaceStep>& steps);

struct RebuildResult;

// Dragging a part with the mouse (SolidWorks: drag a component): the parts move only as their
// mates let them. A part without mates that nothing is mated to moves freely; a fixed part, or
// one its mates fully define, stays. `start`: where parts are now when that is not where the last
// rebuild put them (an earlier drag), by id. `grab`: the point of `part` under the mouse (where
// it is now); it is pulled onto the ray from the eye through the mouse.
struct DragRequest {
  std::string part;
  std::map<std::string, Frame> start;
  Vec3 grab, rayPoint, rayDir;
  // Optional branch preference for parallel, repeated linkages near a toggle.
  std::vector<std::string> synchronizedTurns;
};
struct DragResult {
  std::map<std::string, Frame> frames;  // every part the drag moves (its datum, where it now is)
  std::string mover;                    // the part (or sub-assembly) that took the drag ("" = none)
  std::string why;                      // why nothing moves: fixed, fully defined
};

// Release: every part whose geometry is new or changed since its revision gets the next
// revision (A, B, ... Z, AA) and remembers its geometry key; the others keep theirs. Returns the
// new "parts" list; `changes` gets one line per bumped part ("Bezel: C → D").
json releaseParts(const json& parts, const RebuildResult& result, std::vector<std::string>* changes = nullptr);
std::string nextRevision(const std::string& rev);

struct RebuildResult {
  Shape body;                          // null if no feature made a solid
  std::vector<std::string> faceOwner;  // feature id per face of `body`
  std::vector<FaceLookPtr> faceLook;   // per face of `body`: color / component name, or null
  std::vector<FeatureStatus> features;
  std::vector<PartResult> parts;       // one per part (empty when the document has no parts)
  std::vector<MateStatus> mates;       // every listed mate, after the solve
  std::map<std::string, State> before;  // pre-feature bodies for fillet/chamfer/shell picking
  std::map<std::string, Frame> sketchFrames;  // evaluated planes: sketches and reference planes
  std::map<std::string, std::pair<Vec3, Vec3>> refAxes;  // reference axes: point, direction
  std::map<std::string, double> parameters;  // the shared (document) parameters
  std::map<std::string, std::map<std::string, double>> partParameters;  // parts with their own: shared + own
  // What a part's features see (the shared parameters for a part without its own).
  const std::map<std::string, double>& paramsFor(const std::string& part) const {
    auto it = partParameters.find(part);
    return it == partParameters.end() ? parameters : it->second;
  }
  int rebuilt = 0, reused = 0;
  double mateMs = 0;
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
  // One step of a mouse drag on the parts of `last` (a rebuild of `doc`); see DragRequest.
  DragResult dragParts(const Document& doc, const RebuildResult& last, const DragRequest& req);
  // Rebuild progress and cancel (SolidWorks' rebuild bar; Esc stops it). progress(done, total)
  // runs after each feature (on the building thread); once *cancel is true the features not yet
  // built fail with "rebuild cancelled" and are not cached, so the next rebuild does them.
  void setProgress(std::function<void(int, int)> progress, const std::atomic<bool>* cancel) {
    progress_ = std::move(progress);
    cancel_ = cancel;
  }
  // Builds independent parts at the same time on up to `threads` threads, each with its own
  // kernel from `makeKernel` (the calling thread uses this engine's kernel). Off by default.
  void setParallel(std::function<std::unique_ptr<Kernel>()> makeKernel, int threads) {
    makeKernel_ = std::move(makeKernel);
    threads_ = std::max(1, threads);
  }
  // Frames only: mates move each part's frame but not its solid, and free degrees of freedom are
  // not worked out. For motion sweeps (poses.h), where only where the parts go matters.
  void setFramesOnly(bool on) { framesOnly_ = on; }

private:
  bool framesOnly_ = false;
  std::function<void(int, int)> progress_;
  const std::atomic<bool>* cancel_ = nullptr;
  std::atomic<int> done_{0};
  int total_ = 0;
  void applyMates(const Document& doc, RebuildResult& res, std::map<std::string, State>& states, std::vector<Shape>& bodies,
                  const DragRequest* drag = nullptr, DragResult* dragOut = nullptr);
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
