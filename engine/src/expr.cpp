#include "expr.h"

#include <cctype>
#include <cmath>
#include <set>

namespace cad {
namespace {

const double kPi = 3.14159265358979323846;
const std::set<std::string> kFunctions = {"sqrt", "abs", "min", "max", "sin", "cos", "tan"};

class Parser {
public:
  Parser(const std::string& s, const NameLookup* lookup) : s_(s), lookup_(lookup) {}

  double parse() {
    double v = sum();
    skip();
    if (i_ != s_.size()) fail("unexpected '" + std::string(1, s_[i_]) + "'");
    return v;
  }

  std::vector<std::string> names;

private:
  const std::string& s_;
  const NameLookup* lookup_;
  size_t i_ = 0;

  [[noreturn]] void fail(const std::string& why) const {
    throw ExprError("bad expression \"" + s_ + "\": " + why);
  }
  void skip() {
    while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
  }
  bool eat(char c) {
    skip();
    if (i_ < s_.size() && s_[i_] == c) { ++i_; return true; }
    return false;
  }
  double sum() {
    double v = product();
    for (;;) {
      if (eat('+')) v += product();
      else if (eat('-')) v -= product();
      else return v;
    }
  }
  double product() {
    double v = power();
    for (;;) {
      if (eat('*')) v *= power();
      else if (eat('/')) {
        double d = power();
        if (d == 0 && lookup_) fail("division by zero");
        v = d == 0 ? 0 : v / d;
      } else return v;
    }
  }
  double power() {
    double b = unary();
    if (eat('^')) return std::pow(b, power());
    return b;
  }
  double unary() {
    if (eat('-')) return -unary();
    if (eat('+')) return unary();
    return atom();
  }
  double atom() {
    skip();
    if (i_ >= s_.size()) fail("ends too early");
    char c = s_[i_];
    if (eat('(')) {
      double v = sum();
      if (!eat(')')) fail("missing ')'");
      return v;
    }
    if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
      size_t used = 0;
      double v = 0;
      try { v = std::stod(s_.substr(i_), &used); } catch (...) { fail("bad number"); }
      i_ += used;
      return v;
    }
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
      size_t start = i_;
      while (i_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[i_])) || s_[i_] == '_')) ++i_;
      std::string name = s_.substr(start, i_ - start);
      if (kFunctions.count(name)) return call(name);
      if (name == "pi") return kPi;
      names.push_back(name);
      return lookup_ ? (*lookup_)(name) : 0.0;
    }
    fail("unexpected '" + std::string(1, c) + "'");
  }
  double call(const std::string& f) {
    if (!eat('(')) fail(f + " needs '('");
    std::vector<double> args{sum()};
    while (eat(',')) args.push_back(sum());
    if (!eat(')')) fail("missing ')' after " + f);
    auto need = [&](size_t n) { if (args.size() != n) fail(f + " takes " + std::to_string(n) + " argument(s)"); };
    const double deg = kPi / 180.0;
    if (f == "sqrt") { need(1); if (args[0] < 0 && lookup_) fail("sqrt of a negative number"); return std::sqrt(std::max(0.0, args[0])); }
    if (f == "abs") { need(1); return std::fabs(args[0]); }
    if (f == "sin") { need(1); return std::sin(args[0] * deg); }
    if (f == "cos") { need(1); return std::cos(args[0] * deg); }
    if (f == "tan") { need(1); return std::tan(args[0] * deg); }
    if (args.empty()) fail(f + " needs arguments");
    double v = args[0];
    for (double a : args) v = (f == "min") ? std::min(v, a) : std::max(v, a);
    return v;
  }
};

}  // namespace

double evalExpr(const std::string& text, const NameLookup& lookup) {
  Parser p(text, &lookup);
  double v = p.parse();
  if (!std::isfinite(v)) throw ExprError("expression \"" + text + "\" is not a finite number");
  return v;
}

std::vector<std::string> exprNames(const std::string& text) {
  Parser p(text, nullptr);
  try { p.parse(); } catch (const ExprError&) {}
  return p.names;
}

}  // namespace cad
