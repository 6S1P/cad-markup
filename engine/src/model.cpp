#include "model.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include "expr.h"

namespace cad {

const std::vector<std::string>& knownFeatureTypes() {
  static const std::vector<std::string> types = {"sketch", "extrude", "revolve", "fillet",
                                                 "chamfer", "shell", "hole", "import",
                                                 "linear_pattern", "circular_pattern", "mirror"};
  return types;
}

namespace {

// "sketch": "s1", "feature": "base" (in selectors) and "features": ["h1", "boss"] (patterns).
bool addRef(const std::string& key, const json& v, std::vector<std::string>& out) {
  if ((key == "sketch" || key == "feature") && v.is_string()) {
    out.push_back(v.get<std::string>());
    return true;
  }
  if (key == "features" && (v.is_string() || (v.is_array() && !v.empty() && v[0].is_string()))) {
    if (v.is_string()) out.push_back(v.get<std::string>());
    else
      for (const auto& e : v)
        if (e.is_string()) out.push_back(e.get<std::string>());
    return true;
  }
  return false;
}

void collectRefs(const json& v, const std::string& key, std::vector<std::string>& out) {
  if (v.is_object()) {
    for (auto it = v.begin(); it != v.end(); ++it) {
      if (!addRef(it.key(), it.value(), out)) collectRefs(it.value(), it.key(), out);
    }
  } else if (v.is_array()) {
    for (const auto& e : v) collectRefs(e, key, out);
  }
}

}  // namespace

std::vector<std::string> featureRefs(const json& data) {
  std::vector<std::string> out;
  for (auto it = data.begin(); it != data.end(); ++it) {
    if (it.key() == "id" || it.key() == "type" || it.key() == "name") continue;
    if (!addRef(it.key(), it.value(), out)) collectRefs(it.value(), it.key(), out);
  }
  return out;
}

Document parseDocument(const std::string& text) {
  json root;
  try {
    root = json::parse(text);
  } catch (const json::parse_error& e) {
    throw ParseError(std::string("not valid JSON: ") + e.what());
  }
  if (!root.is_object()) throw ParseError("the file must be a JSON object");

  Document doc;
  doc.version = root.value("version", 1);
  if (doc.version != 1) {
    throw ParseError("file version " + std::to_string(doc.version) +
                     " is newer than this engine supports (1); update the app");
  }
  doc.units = root.value("units", std::string("mm"));
  if (doc.units != "mm") throw ParseError("units must be \"mm\" (got \"" + doc.units + "\")");
  if (root.contains("parameters")) {
    if (!root["parameters"].is_object()) throw ParseError("\"parameters\" must be an object");
    doc.parameters = root["parameters"];
  }
  doc.rollback = root.value("rollback", std::string());

  if (!root.contains("features") || !root["features"].is_array()) {
    throw ParseError("\"features\" must be an array");
  }
  const auto& types = knownFeatureTypes();
  std::set<std::string> seen;
  size_t index = 0;
  for (const auto& f : root["features"]) {
    std::string where = "features[" + std::to_string(index++) + "]";
    if (!f.is_object()) throw ParseError(where + " must be an object");
    Feature feat;
    feat.id = f.value("id", std::string());
    if (feat.id.empty()) throw ParseError(where + " has no \"id\"");
    where += " (" + feat.id + ")";
    if (seen.count(feat.id)) throw ParseError(where + ": id is used twice");
    feat.type = f.value("type", std::string());
    if (std::find(types.begin(), types.end(), feat.type) == types.end()) {
      throw ParseError(where + ": unknown type \"" + feat.type + "\"");
    }
    feat.name = f.value("name", feat.id);
    feat.suppressed = f.value("suppressed", false);
    for (const auto& ref : featureRefs(f)) {
      if (!seen.count(ref)) {
        throw ParseError(where + " refers to \"" + ref +
                         "\", which is not an earlier feature");
      }
    }
    feat.data = f;
    seen.insert(feat.id);
    doc.features.push_back(std::move(feat));
  }
  if (!doc.rollback.empty() && !seen.count(doc.rollback)) {
    throw ParseError("rollback refers to unknown feature \"" + doc.rollback + "\"");
  }
  resolveParameters(doc.parameters);  // fail early on bad parameters
  return doc;
}

Document loadDocument(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw ParseError("cannot open " + path);
  std::stringstream ss;
  ss << in.rdbuf();
  return parseDocument(ss.str());
}

std::map<std::string, double> resolveParameters(const json& parameters) {
  std::map<std::string, double> values;
  std::set<std::string> busy;
  std::function<double(const std::string&)> get = [&](const std::string& name) -> double {
    auto done = values.find(name);
    if (done != values.end()) return done->second;
    if (!parameters.contains(name)) throw ParseError("unknown parameter \"" + name + "\"");
    if (busy.count(name)) throw ParseError("parameter \"" + name + "\" depends on itself");
    busy.insert(name);
    const json& v = parameters[name];
    double result;
    if (v.is_number()) {
      result = v.get<double>();
    } else if (v.is_string()) {
      try {
        result = evalExpr(v.get<std::string>(), [&](const std::string& n) { return get(n); });
      } catch (const ExprError& e) {
        throw ParseError("parameter \"" + name + "\": " + e.what());
      }
    } else {
      throw ParseError("parameter \"" + name + "\" must be a number or an expression string");
    }
    busy.erase(name);
    values[name] = result;
    return result;
  };
  for (auto it = parameters.begin(); it != parameters.end(); ++it) get(it.key());
  return values;
}

}  // namespace cad
