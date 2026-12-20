#include "model.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include "expr.h"

namespace cad {

const std::vector<std::string>& knownFeatureTypes() {
  static const std::vector<std::string> types = {"sketch", "extrude", "revolve", "fillet",
                                                 "chamfer", "shell", "hole", "import",
                                                 "linear_pattern", "circular_pattern", "mirror", "plane", "axis",
                                                 "sweep", "loft", "draft", "rib", "wrap", "coordinate_system", "point", "sketch3d", "thicken", "cavity", "base_flange", "edge_flange", "structural_member", "flat_pattern", "knit", "trim", "move_body"};
  return types;
}

namespace {

// "sketch": "s1", "feature": "base" (in selectors) and "features": ["h1", "boss"] (patterns).
bool addRef(const std::string& key, const json& v, std::vector<std::string>& out) {
  if ((key == "sketch" || key == "feature") && v.is_string()) {
    out.push_back(v.get<std::string>());
    return true;
  }
  // A reference plane or axis by id ("plane": "Plane1", "axis": "Axis1"); the built-in ones
  // (XY / top, "x", "-z", ...) are not features.
  if ((key == "plane" || key == "axis") && v.is_string()) {
    static const std::set<std::string> builtin = {"XY", "XZ", "YZ", "top", "front", "right", "x", "y", "z",
                                                  "+x", "+y", "+z", "-x", "-y", "-z"};
    if (!builtin.count(v.get<std::string>())) out.push_back(v.get<std::string>());
    return true;
  }
  if (key == "path" && v.is_string()) {  // a sweep's path sketch
    out.push_back(v.get<std::string>());
    return true;
  }
  if ((key == "features" || key == "sketches") && (v.is_string() || (v.is_array() && !v.empty() && v[0].is_string()))) {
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
  if (root.contains("design")) {
    doc.design = root["design"];
    if (!doc.design.is_object()) throw ParseError("design must be an object");
    if (doc.design.contains("parameters")) {
      const auto& settings = doc.design["parameters"];
      if (!settings.is_object()) throw ParseError("design.parameters must be an object");
      for (const auto& p : settings) {
        if (!p.is_object() || !p.value("show", json(true)).is_boolean() ||
            !p.value("fixed", json(false)).is_boolean() || !p.value("integer", json(false)).is_boolean() ||
            !p.value("label", json("")).is_string() || !p.value("unit", json("")).is_string())
          throw ParseError("invalid design parameter metadata");
        if (p.contains("range")) {
          const auto& r = p["range"];
          if (!r.is_array() || r.size()!=2 || !r[0].is_number() || !r[1].is_number() || r[0]>r[1])
            throw ParseError("design range needs [low, high]");
        }
      }
    }
    if (doc.design.contains("checks") && !doc.design["checks"].is_array())
      throw ParseError("design.checks must be an array");
  }
  // Configurations (SolidWorks; a design table is the same data as rows): named sets of
  // parameter values and suppressed features; "configuration" picks the active one.
  json config;
  if (root.contains("configuration") && root["configuration"].is_string() && !root["configuration"].get<std::string>().empty()) {
    const std::string name = root["configuration"];
    if (!root.contains("configurations") || !root["configurations"].is_object() || !root["configurations"].contains(name))
      throw ParseError("configuration \"" + name + "\" is not in \"configurations\"");
    config = root["configurations"][name];
    if (!config.is_object()) throw ParseError("configuration \"" + name + "\" must be an object");
    if (config.contains("parameters")) {
      if (!config["parameters"].is_object()) throw ParseError("configuration \"" + name + "\": \"parameters\" must be an object");
      if (!doc.parameters.is_object()) doc.parameters = json::object();
      for (auto it = config["parameters"].begin(); it != config["parameters"].end(); ++it) doc.parameters[it.key()] = it.value();
    }
  }
  auto inList = [&config](const char* key, const std::string& id) {
    if (!config.is_object() || !config.contains(key) || !config[key].is_array()) return false;
    for (const auto& x : config[key]) if (x.is_string() && x.get<std::string>() == id) return true;
    return false;
  };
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
      for (const char* k : {"at", "rotate", "mates", "fixed"})
        if (p.contains(k)) part.placement[k] = p[k];
      if (p.contains("in")) {
        if (!p["in"].is_string()) throw ParseError("part \"" + part.id + "\": \"in\" must be a part id");
        part.in = p["in"].get<std::string>();
      }
      if (p.contains("parameters")) {
        if (!p["parameters"].is_object()) throw ParseError("part \"" + part.id + "\": \"parameters\" must be an object");
        part.parameters = p["parameters"];
      }
      part.rev = p.value("rev", std::string());
      part.revKey = p.value("rev_key", std::string());
      part.instanceOf = p.value("instance_of", std::string());
      doc.parts.push_back(std::move(part));
    }
  }
  // Sub-assemblies: every "in" names a part, and no part ends up inside itself.
  for (const Part& p : doc.parts) {
    if (p.in.empty()) continue;
    if (!partIds.count(p.in)) throw ParseError("part \"" + p.id + "\" is in \"" + p.in + "\", which is not in \"parts\"");
    std::set<std::string> chain = {p.id};
    for (std::string at = p.in; !at.empty();) {
      if (chain.count(at)) throw ParseError("part \"" + p.id + "\" ends up inside itself (through \"in\")");
      chain.insert(at);
      std::string next;
      for (const Part& q : doc.parts)
        if (q.id == at) next = q.in;
      at = next;
    }
  }
  std::set<std::string> instances;
  for (const Part& p : doc.parts) {
    if (p.instanceOf.empty()) continue;
    instances.insert(p.id);
    if (!partIds.count(p.instanceOf)) throw ParseError("part \"" + p.id + "\" is an instance of \"" + p.instanceOf + "\", which is not in \"parts\"");
    for (const Part& q : doc.parts)
      if (q.id == p.instanceOf && !q.instanceOf.empty())
        throw ParseError("part \"" + p.id + "\": make it an instance of \"" + q.instanceOf + "\" itself (instances of instances are not allowed)");
  }
  if (!doc.parts.empty() && instances.count(doc.parts[0].id))
    throw ParseError("the first part can't be an instance (features without \"part\" belong to it)");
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
    if (inList("suppressed", feat.id)) feat.suppressed = true;
    if (inList("unsuppressed", feat.id)) feat.suppressed = false;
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
    if (instances.count(myPart))
      throw ParseError(where + ": part \"" + myPart + "\" is an instance and has no features of its own; change the part it copies");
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
  for (const Part& p : doc.parts)
    if (!p.parameters.empty()) resolvePartParameters(doc.parameters, p.parameters, p.id);
  return doc;
}

std::map<std::string, double> resolvePartParameters(const json& shared, const json& own, const std::string& partId) {
  json all = shared.is_object() ? shared : json::object();
  for (auto it = own.begin(); it != own.end(); ++it) {
    if (all.contains(it.key()))
      throw ParseError("part \"" + partId + "\": parameter \"" + it.key() + "\" is also a shared parameter; rename one");
    all[it.key()] = it.value();
  }
  try {
    return resolveParameters(all);
  } catch (const ParseError& e) {
    throw ParseError("part \"" + partId + "\": " + e.what());
  }
}

namespace {
void namesIn(const json& v, std::set<std::string>& out) {
  if (v.is_string()) {
    for (const auto& n : exprNames(v.get<std::string>())) out.insert(n);
  } else if (v.is_structured()) {
    for (const auto& e : v) namesIn(e, out);
  }
}
}  // namespace

std::map<std::string, std::set<std::string>> parameterUsers(const Document& doc) {
  std::map<std::string, std::set<std::string>> users;
  if (doc.parts.empty()) return users;
  // Shared parameters each shared parameter depends on (itself included).
  std::map<std::string, std::set<std::string>> closure;
  std::function<const std::set<std::string>&(const std::string&)> deps = [&](const std::string& name) -> const std::set<std::string>& {
    auto done = closure.find(name);
    if (done != closure.end()) return done->second;
    std::set<std::string>& out = closure[name];
    out.insert(name);
    std::set<std::string> direct;
    if (doc.parameters.contains(name)) namesIn(doc.parameters[name], direct);
    for (const auto& n : direct)
      if (doc.parameters.contains(n) && !out.count(n))
        for (const auto& d : deps(n)) out.insert(d);
    return out;
  };
  std::map<std::string, std::set<std::string>> names;  // part -> names it uses
  for (const Part& p : doc.parts) {
    namesIn(p.placement, names[p.id]);
    namesIn(p.parameters, names[p.id]);
  }
  for (const Feature& f : doc.features) namesIn(f.data, names[f.part.empty() ? doc.parts[0].id : f.part]);
  for (const auto& [part, used] : names)
    for (const auto& n : used)
      if (doc.parameters.contains(n))
        for (const auto& d : deps(n)) users[d].insert(part);
  for (auto it = doc.parameters.begin(); it != doc.parameters.end(); ++it) users[it.key()];  // unused ones too
  return users;
}

Document loadDocument(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw ParseError("cannot open " + path);
  std::stringstream ss;
  ss << in.rdbuf();
  Document doc = parseDocument(ss.str());
  doc.baseDir = std::filesystem::absolute(std::filesystem::path(path)).parent_path().string();
  return doc;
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
