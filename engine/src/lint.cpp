#include "lint.h"

#include <algorithm>
#include <functional>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>

#include "expr.h"
#include "sketchanalysis.h"
#include <regex>

namespace cad {
namespace {

bool cosmetic(const std::string& type) { return type == "fillet" || type == "chamfer"; }

// Features that add or remove material (a fillet before one of these is rounded again by it, or lost).
// Holes are left out: drilling through a rounded body is normal practice.
bool solidStep(const std::string& type) {
  return type == "extrude" || type == "revolve" || type == "linear_pattern" ||
         type == "circular_pattern" || type == "mirror" || type == "sweep" || type == "loft" ||
         type == "base_flange" || type == "edge_flange" || type == "structural_member" || type == "thicken" ||
         type == "knit" || type == "trim";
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
    for (auto it = v.begin(); it != v.end(); ++it) {
      // Selector pick points and raw indices say where something is, not how big: not dimensions.
      if (it.key() == "near" || it.key() == "ids" || it.key() == "tol") continue;
      collectNumbers(it.value(), it.key(), out);
    }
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

// A size that may have to fit a size in another part: a circle's diameter or a rectangle's
// side, in a sketch that a cut (a hole, pocket) or an add (a boss, pin, rib) uses.
struct Size {
  const Feature* feature;  // the cut / add / hole
  std::string part, kind;  // kind: "diameter" or "side"
  double value;
  std::set<std::string> names;  // parameters it is written with ({} = a typed number)
  std::string text;             // as written
};

bool sizeOf(const json& v, const std::map<std::string, double>& params, double scale, double& value, std::set<std::string>& names, std::string& text) {
  try {
    if (v.is_number()) {
      value = v.get<double>() * scale;
      text = number(v.get<double>());
      return true;
    }
    if (!v.is_string()) return false;
    text = v.get<std::string>();
    for (const auto& n : exprNames(text)) names.insert(n);
    value = evalExpr(text, [&](const std::string& n) {
      auto it = params.find(n);
      if (it == params.end()) throw std::runtime_error("unknown");
      return it->second;
    }) * scale;
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

// Holes and pockets in one part against bosses and pins in another: nearly the same size, but
// not written with a shared parameter, so changing one leaves the other behind.
void lintMatingValues(const Document& doc, const std::string& skeleton,
                      const std::function<std::string(const Feature&)>& partOf, std::vector<LintIssue>& issues) {
  std::map<std::string, double> params;
  try {
    params = resolveParameters(doc.parameters);
  } catch (const std::exception&) {
    return;
  }
  std::map<std::string, const Feature*> sketches;
  for (const Feature& f : doc.features)
    if (f.type == "sketch" && !f.suppressed) sketches[f.id] = &f;
  std::vector<Size> holes, bosses;
  for (const Feature& f : doc.features) {
    if (f.suppressed) continue;
    const std::string part = partOf(f);
    if (part == skeleton) continue;
    auto add = [&](const json& v, const std::string& kind, double scale, bool hole) {
      Size s{&f, part, kind, 0, {}, {}};
      if (sizeOf(v, params, scale, s.value, s.names, s.text) && s.value > 0) (hole ? holes : bosses).push_back(s);
    };
    if (f.type == "hole") {
      if (f.data.contains("d")) add(f.data["d"], "diameter", 1, true);
      continue;
    }
    if (f.type != "extrude" && f.type != "revolve") continue;
    auto sk = sketches.find(f.data.value("sketch", std::string()));
    if (sk == sketches.end()) continue;
    const bool cut = f.data.value("op", std::string()) == "cut";
    for (const auto& e : sk->second->data.value("entities", json::array())) {
      const std::string type = e.value("type", std::string());
      if (type == "circle") {
        if (e.contains("d")) add(e["d"], "diameter", 1, cut);
        else if (e.contains("r")) add(e["r"], "diameter", 2, cut);
      } else if (type == "rectangle") {
        for (const char* k : {"width", "height"})
          if (e.contains(k)) add(e[k], "side", 1, cut);
      }
    }
  }
  std::set<std::string> reported;
  for (const Size& h : holes) {
    if (reported.count(h.feature->id)) continue;
    const Size* best = nullptr;
    for (const Size& b : bosses) {
      if (b.part == h.part || b.kind != h.kind) continue;
      const double gap = std::abs(h.value - b.value);
      if (gap > 0.6 || gap > 0.15 * std::max(h.value, b.value)) continue;
      bool linked = false;
      for (const auto& n : h.names) linked = linked || b.names.count(n);
      if (linked) continue;
      if (h.names.empty() && b.names.empty() && h.value == b.value) continue;  // value-in-parts says it
      if (!best || gap < std::abs(h.value - best->value)) best = &b;
    }
    if (!best) continue;
    reported.insert(h.feature->id);
    const std::string what = h.kind == "diameter" ? "Ø" : "";
    issues.push_back({h.feature->id, "mating-value",
                      h.feature->id + " (" + what + h.text + " in " + h.part + ") and " + best->feature->id + " (" + what +
                          best->text + " in " + best->part +
                          ") look like they fit together, but their sizes aren't linked; write both from one parameter "
                          "(the fit as another: \"pin_d\" and \"pin_d + clearance\")"});
  }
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
  std::map<std::string, Params> scope;
  try {
    scope[""] = resolveParameters(doc.parameters);
    for (const auto& part : doc.parts)
      scope[part.id] = resolvePartParameters(doc.parameters, part.parameters, part.id);
  } catch (const std::exception& e) {
    issues.push_back({"", "expression", e.what(), "error"});
  }
  static const std::regex generic(R"((sketch|extrude|boss|cut|fillet|hole|pattern|chamfer|feature|revolve)[ _-]*[0-9]+)",std::regex::icase);
  std::map<std::string,std::vector<std::string>> holeGroups;
  std::map<double, std::vector<const Feature*>> uses;                // typed value -> features
  for (const Feature& f : doc.features) {
    if (f.suppressed || f.type == "import") continue;
    const std::string part = partOf(f);
    if (!f.data.contains("name") || f.name == f.id)
      issues.push_back({f.id, "unnamed", f.id + " has no name; name it for what it is (\"Boss ears\", \"PCB pocket\")"});
    else if (f.name.empty() || std::regex_match(f.name,generic))
      issues.push_back({f.id,"generic-name",f.name+" — name the function, e.g. Motor mounting holes"});
    std::function<bool(const json&)> fragile = [&](const json& v) {
      if (v.contains("ids") || v.contains("near")) return true;
      return v.is_structured() && std::any_of(v.begin(),v.end(),fragile);
    };
    if (fragile(f.data)) issues.push_back({f.id,"fragile-reference",f.name+" uses an index or fixed location. Check it after resizing and preserve deliberate picks.","warning"});
    if (f.type=="hole") {
      json spec = f.data;
      for (const auto* key : {"points","id","name","folder"}) spec.erase(key);
      holeGroups[part+spec.dump()].push_back(f.id);
    }
    if (f.type=="sketch" && scope.count(part)) {
      const auto entities = f.data.value("entities",json::array());
      if (entities.size()>24) issues.push_back({f.id,"complex-sketch",f.name+" has many entities. Consider separating independently edited profiles."});
      try {
        const auto def = analyzeSketchDefinition(entities,f.data.value("relations",json::array()),scope.at(part));
        if (def.conflicting) issues.push_back({f.id,"conflict",f.name+" has conflicting constraints. Inspect sketch relations.","warning"});
        else if (def.degreesOfFreedom) issues.push_back({f.id,"underdefined",f.name+" has "+std::to_string(def.degreesOfFreedom)+" degrees of freedom. Constrain only unintended motion.","warning"});
      } catch (const std::exception& e) { issues.push_back({f.id,"sketch",e.what(),"error"}); }
    }
    if (solidStep(f.type) && !cosmeticSoFar[part].empty()) {
      const Feature* c = cosmeticSoFar[part].back();
      issues.push_back({f.id, "fillet-mid-tree",
                        f.id + " (" + f.type + ") comes after the " + c->type + " " + c->id +
                            ". If cosmetic, consider moving it after structural features"});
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
                              ". Prefer stable datum geometry when feasible.","warning"});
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
                            "). Check whether these dimensions should stay matched"});
    } else if (features.size() >= 3) {
      issues.push_back({features[0]->id, "repeated-value",
                        "the value " + number(value) + " is typed in " + std::to_string(features.size()) + " features (" + list(ids) +
                            "). Share a parameter only if the dimensions must track one another"});
    }
  }
  for (const auto& group : holeGroups) if (group.second.size()>=3)
    issues.push_back({group.second.front(),"pattern","Similar holes "+list(group.second)+". Consider a pattern if spacing repeats."});
  lintMatingValues(doc, skeleton, partOf, issues);
  return issues;
}

}  // namespace cad
