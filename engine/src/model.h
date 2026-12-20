// The .cad.json document: parameters + an ordered feature tree. See engine/README.md.
#pragma once

#include <map>
#include <set>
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
  std::string part;      // the part it belongs to ("" = the first part)
  json data;             // the feature object as written
};

// One part of an assembly: its features build their own solid, which is then placed.
struct Part {
  std::string id, name;
  json placement = json::object();  // {"at": [x, y, z], "rotate": {"axis": "z", "angle": 90}}
  // The skeleton: sketches only (key interfaces and envelope), no solid. Any part may build on
  // its sketches; parts reference the skeleton, never each other.
  bool skeleton = false;
  // The part's own parameters (name -> number or expression). Its features and placement see
  // them next to the document's shared parameters; a name may not be both.
  json parameters = json::object();
  // Sub-assemblies: the id of the part this one sits in ("" = the top level). A part is placed in
  // its parent's coordinates, so moving the parent moves everything in it. A parent may have no
  // features of its own (a pure group, like "Display module").
  std::string in;
  // Revision label ("C") and the part's geometry key when that revision was released.
  std::string rev, revKey;
  // Instancing: the id of the part this one is a copy of. It has no features of its own; its
  // solid is that part's, built once, with its own placement.
  std::string instanceOf;
};

struct Document {
  int version = 1;
  std::string units = "mm";
  json parameters = json::object();  // name -> number or expression string
  std::vector<Part> parts;           // empty = a single part
  std::vector<Feature> features;
  json design = json::object();  // optional presentation, flex ranges and functional checks
  std::string rollback;              // rebuild stops after this feature id ("" = all)
  // The folder the document is in ("" = unknown, e.g. not saved yet). Relative "file" paths
  // of imports are read from there, so a folder of models that reference each other can move.
  // Not stored in the file: loadDocument() sets it, the app sets it from the open file's path.
  std::string baseDir;
};

// The .cad.json format version this engine writes. The app updates often, so files from
// older versions must keep opening: when the format changes, bump this and add a step to
// migrateDocument() that upgrades the previous version.
constexpr int kDocumentVersion = 1;

// Upgrades an older document in place to kDocumentVersion (true if it changed). Throws
// ParseError for a file from a newer app, with a hint to update.
bool migrateDocument(json& root);

// Feature types this engine version can rebuild.
const std::vector<std::string>& knownFeatureTypes();

// Parses and checks a document: version, units, unique ids, known types, and that
// every feature only refers to features before it. Throws ParseError.
Document parseDocument(const std::string& text);
Document loadDocument(const std::string& path);

// Evaluates all parameters (they may refer to each other). Throws ParseError on
// unknown names, cycles or bad expressions.
std::map<std::string, double> resolveParameters(const json& parameters);

// The parameters a part's features see: the shared ones plus the part's own. Throws ParseError.
std::map<std::string, double> resolvePartParameters(const json& shared, const json& own, const std::string& partId);

// For each shared parameter, the parts that use it (in features, placement or their own
// parameters, directly or through other shared parameters). Empty when there are no parts.
std::map<std::string, std::set<std::string>> parameterUsers(const Document& doc);

// Ids of earlier features a feature refers to (sketch, selector "feature" fields).
std::vector<std::string> featureRefs(const json& data);

}  // namespace cad
