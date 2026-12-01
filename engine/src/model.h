// The .cad.json document: parameters + an ordered feature tree. See engine/README.md.
#pragma once

#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace cad {

using json = nlohmann::ordered_json;

class ParseError : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

struct Feature {
  std::string id;        // permanent, never renumbered ("f1", "boss-1", ...)
  std::string type;      // sketch, extrude, revolve, fillet, chamfer, shell, hole
  std::string name;      // human name shown in the tree
  bool suppressed = false;
  json data;             // the feature object as written
};

struct Document {
  int version = 1;
  std::string units = "mm";
  json parameters = json::object();  // name -> number or expression string
  std::vector<Feature> features;
  std::string rollback;              // rebuild stops after this feature id ("" = all)
};

// Feature types this engine version can rebuild.
const std::vector<std::string>& knownFeatureTypes();

// Parses and checks a document: version, units, unique ids, known types, and that
// every feature only refers to features before it. Throws ParseError.
Document parseDocument(const std::string& text);
Document loadDocument(const std::string& path);

// Evaluates all parameters (they may refer to each other). Throws ParseError on
// unknown names, cycles or bad expressions.
std::map<std::string, double> resolveParameters(const json& parameters);

// Ids of earlier features a feature refers to (sketch, selector "feature" fields).
std::vector<std::string> featureRefs(const json& data);

}  // namespace cad
