// Model lint: flags modeling practice that makes a model fragile or hard to change. Read only
// from the document (no rebuild); every issue is a hint, never an error.
#pragma once

#include <string>
#include <vector>

#include "model.h"

namespace cad {

struct LintIssue {
  std::string feature;  // the feature it is about ("" = the document)
  std::string rule;     // unnamed, fillet-mid-tree, cosmetic-reference, repeated-value, value-in-parts, mating-value
  std::string message;  // one line: what and how to fix it
};

std::vector<LintIssue> lintDocument(const Document& doc);

}  // namespace cad
