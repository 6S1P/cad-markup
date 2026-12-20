// Flex test: pushes parameters to their ends, rebuilds, and reports what breaks: features that
// fail, and parts that start to overlap. Shows whether a model is robust to its own parameters.
#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "engine.h"

namespace cad {

struct FlexOverlap {
  std::string a, b;  // part ids
  double volume = 0;  // mm³ shared by the two placed parts
};

struct FlexCase {
  std::string parameter;
  double value = 0;
  std::vector<FeatureStatus> failed;  // features that fail here (and not at the nominal values)
  std::vector<FlexOverlap> overlaps;  // overlaps that are new or bigger than at the nominal values
  std::string error;                  // the document itself fails (e.g. a parameter expression)
  json checks = json::array();
  bool ok() const { return failed.empty() && overlaps.empty() && error.empty(); }
};

struct FlexReport {
  json checks = json::array();
  std::vector<FeatureStatus> nominalFailed;  // already failing before any flexing
  std::vector<FlexOverlap> nominalOverlaps;  // parts that overlap at the nominal values
  std::vector<FlexCase> cases;               // two per parameter: its low end, then its high end
  bool ok() const;
};

// Measure declared constraints on the actual rebuilt body.
json designChecks(Kernel& kernel, const Document& doc, const RebuildResult& result);

// Ranges: driver or part.driver -> {low, high}. Empty uses design metadata.
// Overlaps are checked between every two placed parts whose boxes meet (skeleton excluded).
FlexReport flexTest(Kernel& kernel, const Document& doc, std::map<std::string, std::pair<double, double>> ranges = {});

// Overlap volume of each two placed parts (mm³, only those above 0.001).
std::vector<FlexOverlap> partOverlaps(Kernel& kernel, const RebuildResult& result);

// The report as JSON: {"ok", "nominal_failed", "nominal_overlaps", "cases": [{"parameter",
// "value", "ok", "failed"?, "overlaps"?, "error"?}]}.
json flexJson(const FlexReport& report);

}  // namespace cad
