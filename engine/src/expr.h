// Small arithmetic expression evaluator for parameter values ("w/2 + wall").
#pragma once

#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cad {

class ExprError : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

// Looks up a name (a parameter). Throws ExprError if unknown.
using NameLookup = std::function<double(const std::string&)>;

// Evaluates numbers, names, + - * / ^, parentheses, unary minus, `pi`, and the
// functions sqrt abs min max sin cos tan (angles in degrees).
double evalExpr(const std::string& text, const NameLookup& lookup);

// Names an expression refers to (excluding functions and `pi`), in order of appearance.
std::vector<std::string> exprNames(const std::string& text);

}  // namespace cad
