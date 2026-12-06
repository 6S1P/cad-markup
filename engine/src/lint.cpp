#include "lint.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <set>

namespace cad {
namespace {

bool cosmetic(const std::string& type) { return type == "fillet" || type == "chamfer"; }

// Features that add or remove material (a fillet before one of these is rounded again by it, or lost).
// Holes are left out: drilling through a rounded body is normal practice.
bool solidStep(const std::string& type) {
  return type == "extrude" || type == "revolve" || type == "linear_pattern" ||
         type == "circular_pattern" || type == "mirror";
}

std::string number(double v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%g", v);
  return buf;
}

// Typed numbers in a feature (sizes and positions), skipping 0/1-like values and plain angles.
void collectNumbers(const json& v, const std::string& key, std::set<double>& out) {
  static const std::set<std::string> skip = {"count", "version", "segment", "angle"};
  if (v.is_number() && !v.is_boolean()) {
    const double d = v.get<double>();
    if (std::abs(d) >= 2 && !skip.count(key) && d != 90 && d != 180 && d != 270 && d != 360) out.insert(std::abs(d));
  } else if (v.is_object()) {
    for (auto it = v.begin(); it != v.end(); ++it) collectNumbers(it.value(), it.key(), out);
  } else if (v.is_array()) {
    for (const auto& e : v) collectNumbers(e, key, out);
  }
}

std::string list(const std::vector<std::string>& ids, size_t most = 4) {
  std::string s;
  for (size_t i = 0; i < ids.size() && i < most; ++i) s += (i ? ", " : "") + ids[i];
  if (ids.size() > most) s += ", ...";
  return s;
}

}  // namespace

std::vector<LintIssue> lintDocument(const Document& doc) {
  std::vector<LintIssue> issues;
  std::string skeleton;
  for (const Part& p : doc.parts)
    if (p.skeleton) skeleton = p.id;
  auto partOf = [&](const Feature& f) { return f.part.empty() && !doc.parts.empty() ? doc.parts[0].id : f.part; };
  std::map<std::string, const Feature*> byId;
  for (const Feature& f : doc.features) byId[f.id] = &f;

  std::map<std::string, std::vector<const Feature*>> cosmeticSoFar;  // part -> fillets/chamfers seen
  std::map<double, std::vector<const Feature*>> uses;                // typed value -> features
  for (const Feature& f : doc.features) {
    if (f.suppressed || f.type == "import") continue;
    const std::string part = partOf(f);
    if (!f.data.contains("name") || f.name == f.id)
      issues.push_back({f.id, "unnamed", f.id + " has no name; name it for what it is (\"Boss ears\", \"PCB pocket\")"});
    if (solidStep(f.type) && !cosmeticSoFar[part].empty()) {
      const Feature* c = cosmeticSoFar[part].back();
      issues.push_back({f.id, "fillet-mid-tree",
                        f.id + " (" + f.type + ") comes after the " + c->type + " " + c->id +
                            "; move fillets and chamfers to the end of the part, so solid features don't build on them"});
      cosmeticSoFar[part].clear();  // once per run of cosmetic features
    }
    if (cosmetic(f.type)) cosmeticSoFar[part].push_back(&f);
    if (!cosmetic(f.type)) {
      for (const auto& ref : featureRefs(f.data)) {
        auto r = byId.find(ref);
        if (r == byId.end() || !cosmetic(r->second->type)) continue;
        issues.push_back({f.id, "cosmetic-reference",
                          f.id + " refers to the " + r->second->type + " " + ref +
                              (f.type == "sketch" ? " (sketched on its face)" : "") +
                              "; refer to the main faces (or the skeleton), so it survives changing or removing the " +
                              r->second->type});
      }
    }
    std::set<double> values;
    collectNumbers(f.data, "", values);
    for (double v : values) uses[v].push_back(&f);
  }

  for (const auto& [value, features] : uses) {
    std::set<std::string> parts;
    std::vector<std::string> ids;
    for (const Feature* f : features) {
      ids.push_back(f->id);
      const std::string p = partOf(*f);
      if (p != skeleton) parts.insert(p);
    }
    if (parts.size() >= 2) {
      std::vector<std::string> names(parts.begin(), parts.end());
      issues.push_back({features[0]->id, "value-in-parts",
                        "the value " + number(value) + " is typed in parts " + list(names) + " (" + list(ids) +
                            "); make it a parameter (or a skeleton sketch), so the parts stay matched"});
    } else if (features.size() >= 3) {
      issues.push_back({features[0]->id, "repeated-value",
                        "the value " + number(value) + " is typed in " + std::to_string(features.size()) + " features (" + list(ids) +
                            "); make it a named parameter"});
    }
  }
  return issues;
}

}  // namespace cad
