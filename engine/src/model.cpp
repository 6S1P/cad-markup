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

bool migrateDocument(json& root) {
  if (!root.is_object()) return false;
  int v = root.value("version", 1);
  if (v > kDocumentVersion) {
    throw ParseError("this file was made by a newer CAD Markup (file version " + std::to_string(v) +
                     ", this app reads up to " + std::to_string(kDocumentVersion) + "); update the app (Help > Check for updates)");
  }
  if (v < 1) throw ParseError("file version " + std::to_string(v) + " is not valid");
  // One step per format change, oldest first, so any old file is brought up to date:
  //   if (v == 1) { ...rename / restructure keys... ; v = 2; }
  bool changed = v != kDocumentVersion;
  root["version"] = v;
  return changed;
}

Document parseDocument(const std::string& text) {
  json root;
  try {
    root = json::parse(text);
  } catch (const json::parse_error& e) {
    throw ParseError(std::string("not valid JSON: ") + e.what());
  }
  if (!root.is_object()) throw ParseError("the file must be a JSON object");

  migrateDocument(root);
  Document doc;
  doc.version = root.value("version", kDocumentVersion);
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
  std::set<std::string> partIds;
  std::string skeletonId;
  if (root.contains("parts")) {
    if (!root["parts"].is_array()) throw ParseError("\"parts\" must be a list");
    for (const auto& p : root["parts"]) {
      if (!p.is_object() || p.value("id", std::string()).empty()) throw ParseError("every part needs an \"id\"");
      Part part;
      part.id = p["id"].get<std::string>();
      if (partIds.count(part.id)) throw ParseError("part id \"" + part.id + "\" is used twice");
      partIds.insert(part.id);
      part.name = p.value("name", part.id);
      part.skeleton = p.value("skeleton", false);
      if (part.skeleton && !skeletonId.empty())
        throw ParseError("parts \"" + skeletonId + "\" and \"" + part.id + "\" are both a skeleton; keep one");
      if (part.skeleton) skeletonId = part.id;
      for (const char* k : {"at", "rotate"})
        if (p.contains(k)) part.placement[k] = p[k];
      doc.parts.push_back(std::move(part));
    }
  }
  const auto& types = knownFeatureTypes();
  std::set<std::string> seen;
  std::map<std::string, std::string> partOf;  // feature id -> its part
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
    feat.part = f.value("part", std::string());
    if (!feat.part.empty() && !partIds.count(feat.part)) {
      throw ParseError(where + ": part \"" + feat.part + "\" is not in \"parts\"" +
                       (doc.parts.empty() ? " (add {\"id\": \"" + feat.part + "\", \"name\": ...} to \"parts\")" : ""));
    }
    const std::string myPart = feat.part.empty() && !doc.parts.empty() ? doc.parts[0].id : feat.part;
    if (!skeletonId.empty() && myPart == skeletonId && feat.type != "sketch") {
      throw ParseError(where + ": part \"" + myPart + "\" is the skeleton, which holds sketches only" +
                       (feat.part.empty() ? "; give this feature \"part\": the part it builds" : "; build solids in a part"));
    }
    for (const auto& ref : featureRefs(f)) {
      if (!seen.count(ref)) {
        throw ParseError(where + " refers to \"" + ref +
                         "\", which is not an earlier feature");
      }
      if (partOf[ref] != myPart && partOf[ref] != skeletonId) {
        throw ParseError(where + " (part \"" + myPart + "\") refers to \"" + ref + "\" in part \"" + partOf[ref] +
                         "\"; features only build on features of their own part" +
                         (skeletonId.empty() ? std::string(" (shared geometry goes in a skeleton part: {\"skeleton\": true})")
                                             : " or of the skeleton \"" + skeletonId + "\" (move shared geometry there)"));
      }
    }
    feat.data = f;
    seen.insert(feat.id);
    partOf[feat.id] = myPart;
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
