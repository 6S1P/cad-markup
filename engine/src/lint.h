// Read-only document checks. Heuristics are suggestions or warnings.
#pragma once

#include <string>
#include <vector>

#include "model.h"

namespace cad {

struct LintIssue {
  std::string feature;  // the feature it is about ("" = the document)
  std::string rule;     // unnamed, fillet-mid-tree, cosmetic-reference, repeated-value, value-in-parts, mating-value
  std::string message;
  std::string severity = "suggestion";  // one line: what and how to fix it
};

std::vector<LintIssue> lintDocument(const Document& doc);

}  // namespace cad
