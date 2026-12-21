#include "docops.h"

#include <set>
#include "expr.h"
#include <regex>

namespace cad {
namespace {

json& features(json& root) {
  if (!root.contains("features") || !root["features"].is_array()) root["features"] = json::array();
  return root["features"];
}

int indexOf(json& root, const std::string& id) {
  json& f = features(root);
  for (size_t i = 0; i < f.size(); ++i) {
    if (f[i].value("id", "") == id) return int(i);
  }
  return -1;
}

int requireIndex(json& root, const std::string& id) {
  int i = indexOf(root, id);
  if (i < 0) throw DocError("no feature \"" + id + "\"");
  return i;
}

std::string nameOf(const json& f) {
  std::string n = f.value("name", "");
  return n.empty() ? f.value("id", "?") : n;
}

std::string show(const json& v) {
  if (v.is_null()) return "(none)";
  if (v.is_string()) return v.get<std::string>();
  return v.dump();
}

std::vector<std::string> splitPath(const std::string& path) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : path) {
    if (c == '.') { out.push_back(cur); cur.clear(); }
    else cur += c;
  }
  out.push_back(cur);
  for (const auto& s : out) {
    if (s.empty()) throw DocError("bad path \"" + path + "\"");
  }
  return out;
}

bool isIndex(const std::string& s) {
  return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}

// The parent node of the path's last segment (created on the way if `create`).
json* parentOf(json& node, const std::vector<std::string>& parts, bool create) {
  json* cur = &node;
  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    const std::string& p = parts[i];
    if (cur->is_array()) {
      if (!isIndex(p) || std::stoul(p) >= cur->size()) return nullptr;
      cur = &(*cur)[std::stoul(p)];
    } else if (cur->is_object()) {
      if (!cur->contains(p)) {
        if (!create) return nullptr;
        (*cur)[p] = json::object();
      }
      cur = &(*cur)[p];
    } else {
      return nullptr;
    }
  }
  return cur;
}

json getAt(json& node, const std::vector<std::string>& parts) {
  json* parent = parentOf(node, parts, false);
  if (!parent) return nullptr;
  const std::string& last = parts.back();
  if (parent->is_array()) return isIndex(last) && std::stoul(last) < parent->size() ? (*parent)[std::stoul(last)] : json();
  if (parent->is_object() && parent->contains(last)) return (*parent)[last];
  return nullptr;
}

void setAt(json& node, const std::vector<std::string>& parts, const json& value, const std::string& path) {
  json* parent = parentOf(node, parts, true);
  if (!parent) throw DocError("path \"" + path + "\" does not exist");
  const std::string& last = parts.back();
  if (parent->is_array()) {
    if (!isIndex(last) || std::stoul(last) >= parent->size()) throw DocError("path \"" + path + "\" does not exist");
    if (value.is_null()) parent->erase(std::stoul(last));
    else (*parent)[std::stoul(last)] = value;
  } else if (parent->is_object()) {
    if (value.is_null()) parent->erase(last);
    else (*parent)[last] = value;
  } else {
    throw DocError("path \"" + path + "\" does not exist");
  }
}

std::string freshId(json& root, const std::string& type) {
  std::set<std::string> used;
  for (const auto& f : features(root)) used.insert(f.value("id", ""));
  std::string base = type.empty() ? "f" : type;
  for (int n = 1;; ++n) {
    std::string id = base + std::to_string(n);
    if (!used.count(id)) return id;
  }
}

json afterOf(json& root, int index) {
  if (index <= 0) return nullptr;
  return features(root)[index - 1].value("id", "");
}

int insertPos(json& root, const json& op) {
  if (!op.contains("after")) return int(features(root).size());
  if (op["after"].is_null()) return 0;
  return requireIndex(root, op["after"].get<std::string>()) + 1;
}

// Applies one op; fills its inverse, line and touched id.
void applyOne(json& root, const json& op, json& inverse, std::string& line, std::string& id) {
  if (!op.is_object() || !op.contains("op")) throw DocError("an operation needs \"op\"");
  std::string kind = op["op"].get<std::string>();
  if (kind == "set") {
    id = op.at("id").get<std::string>();
    std::string path = op.at("path").get<std::string>();
    if (path == "id") throw DocError("feature ids are permanent and cannot be changed");
    json& f = features(root)[requireIndex(root, id)];
    auto parts = splitPath(path);
    json old = getAt(f, parts);
    json value = op.contains("value") ? op["value"] : json();
    setAt(f, parts, value, path);
    inverse = {{"op", "set"}, {"id", id}, {"path", path}, {"value", old}};
    if (path == "name") line = "Renamed " + show(old.is_null() ? json(id) : old) + " → " + show(value);
    else if (path == "suppressed") line = (value == true ? "Suppressed " : "Unsuppressed ") + nameOf(f);
    else line = nameOf(f) + " " + path + " " + show(old) + " → " + show(value);
  } else if (kind == "insert") {
    json feat = op.at("feature");
    if (!feat.is_object()) throw DocError("insert needs a feature object");
    if (!feat.contains("id") || feat["id"].get<std::string>().empty()) feat["id"] = freshId(root, feat.value("type", ""));
    id = feat["id"].get<std::string>();
    if (indexOf(root, id) >= 0) throw DocError("feature id \"" + id + "\" is already used");
    int pos = insertPos(root, op);
    json& fs = features(root);
    fs.insert(fs.begin() + pos, feat);
    inverse = {{"op", "delete"}, {"id", id}};
    line = "Added " + nameOf(feat) + " (" + feat.value("type", "?") + ")";
  } else if (kind == "delete") {
    id = op.at("id").get<std::string>();
    int i = requireIndex(root, id);
    json& fs = features(root);
    json old = fs[i];
    inverse = {{"op", "insert"}, {"feature", old}, {"after", afterOf(root, i)}};
    fs.erase(fs.begin() + i);
    if (root.value("rollback", "") == id) root.erase("rollback");
    line = "Deleted " + nameOf(old);
  } else if (kind == "move") {
    id = op.at("id").get<std::string>();
    int i = requireIndex(root, id);
    json& fs = features(root);
    json feat = fs[i];
    inverse = {{"op", "move"}, {"id", id}, {"after", afterOf(root, i)}};
    fs.erase(fs.begin() + i);
    fs.insert(fs.begin() + insertPos(root, op), feat);
    line = "Moved " + nameOf(feat);
  } else if (kind == "param") {
    std::string name = op.at("name").get<std::string>();
    const std::string part = op.value("part", "");
    json* owner = &root;
    if (!part.empty()) {  // a part's own parameter
      owner = nullptr;
      if (root.contains("parts") && root["parts"].is_array())
        for (auto& p : root["parts"])
          if (p.value("id", "") == part) owner = &p;
      if (!owner) throw DocError("no part \"" + part + "\"");
    }
    if (!owner->contains("parameters") || !(*owner)["parameters"].is_object()) (*owner)["parameters"] = json::object();
    json& ps = (*owner)["parameters"];
    json old = ps.contains(name) ? ps[name] : json();
    json value = op.contains("value") ? op["value"] : json();
    if (value.is_null()) ps.erase(name);
    else ps[name] = value;
    if (ps.empty() && !part.empty()) owner->erase("parameters");
    inverse = {{"op", "param"}, {"name", name}, {"value", old}};
    if (!part.empty()) inverse["part"] = part;
    line = "Parameter " + (part.empty() ? "" : part + ".") + name + " " + show(old) + " → " + show(value);
  } else if (kind == "rollback") {
    json old = root.contains("rollback") ? root["rollback"] : json();
    json value = op.contains("id") ? op["id"] : json();
    if (value.is_null() || value == "") root.erase("rollback");
    else { requireIndex(root, value.get<std::string>()); root["rollback"] = value; }
    inverse = {{"op", "rollback"}, {"id", old}};
    line = value.is_null() ? "Rollback cleared" : "Rolled back to " + nameOf(features(root)[requireIndex(root, value.get<std::string>())]);
    id = value.is_null() ? "" : value.get<std::string>();
  } else if (kind == "meshes" || kind == "sheets" || kind == "parts") {
    // Reference meshes (STL) shown next to the model for markup, and Sketchbook sheets (2D
    // sketches in mm, design intent for Claude). The engine ignores both.
    json old = root.contains(kind) ? root[kind] : json();
    json value = op.contains("value") ? op["value"] : json();
    if (!value.is_null() && !value.is_array()) throw DocError("\"" + kind + "\" must be a list");
    if (value.is_null() || value.empty()) root.erase(kind);
    else root[kind] = value;
    inverse = {{"op", kind}, {"value", old}};
    size_t before = old.is_array() ? old.size() : 0, after = value.is_array() ? value.size() : 0;
    std::string what = kind == "meshes" ? "reference mesh" : kind == "sheets" ? "sketch sheet" : "part";
    line = after > before ? "Added a " + what : after < before ? "Removed a " + what
         : kind == "meshes" ? "Changed reference meshes" : kind == "sheets" ? "Edited a sketch sheet" : "Moved or renamed a part";
  } else if (kind == "meta") {
    // Document-level settings the rebuild ignores: material, appearance (colors), configurations,
    // display states, tree folders.
    static const std::set<std::string> keys = {"material", "appearance", "configurations", "configuration", "display_states", "folders", "design"};
    const std::string key = op.value("key", "");
    if (!keys.count(key)) throw DocError("meta: \"key\" must be one of material, appearance, configurations, configuration, display_states, folders, design");
    json old = root.contains(key) ? root[key] : json();
    json value = op.contains("value") ? op["value"] : json();
    if (value.is_null()) root.erase(key);
    else root[key] = value;
    inverse = {{"op", "meta"}, {"key", key}, {"value", old}};
    line = "Changed " + key;
  } else {
    throw DocError("unknown op \"" + kind + "\" (use set, insert, delete, move, param, rollback, meshes, sheets, parts, meta)");
  }
}

}  // namespace

std::vector<json> renameParameter(const json& root, const std::string& part, const std::string& from, const std::string& to) {
  static const std::regex identifier("[a-zA-Z_][a-zA-Z_0-9]*");
  if (!std::regex_match(to,identifier) || !std::regex_match(from,identifier) || to=="pi")
    throw DocError("Choose a parameter identifier using letters, digits and underscores");
  if (from==to) return {};
  const auto doc=parseDocument(root.dump());
  auto shared=root.value("parameters",json::object());
  auto parts=root.value("parts",json::array());
  const auto first=parts.empty() ? "" : parts[0].value("id","");
  if (shared.contains(to)) throw DocError("Parameter name already in use");
  const std::regex token("\\b"+from+"\\b");
  // Names are tokens only inside expressions. Never rewrite feature IDs,
  // hardware descriptions, geometry selectors' owner IDs or source paths.
  static const std::set<std::string> literal={"id","name","type","op","kind","file","source","source_part","source_rollback","part",
    "sketch","sketches","path","features","feature","meets","folder","component","entity","free","size","material",
    "direction","direction2","axis","plane","vertex","guide","point","parallel","normal","in","instance_of","measure","end","method","about","align","rev","rev_key"};
  std::function<void(json&,std::string)> rewrite=[&](json& v,std::string key) {
    if (v.is_object()) {
      for (auto it=v.begin();it!=v.end();++it) rewrite(it.value(),it.key());
    } else if (v.is_array()) {
      if (key!="free" && key!="features" && key!="sketches" && key!="meets")
        for (auto& element : v) rewrite(element,"");
    } else if (v.is_string() && !literal.count(key)) {
      const auto text=v.get<std::string>();
      auto names=exprNames(text);
      if (std::find(names.begin(),names.end(),from)!=names.end()) v=std::regex_replace(text,token,to);
    }
  };
  auto update=[&](json& ps,bool rename) {
    json next=json::object();
    for (auto it=ps.begin();it!=ps.end();++it) {
      auto v=it.value();
      rewrite(v,"");
      next[rename && it.key()==from?to:it.key()]=v;
    }
    ps=next;
  };
  std::vector<json> ops;
  bool found=false;
  if (part.empty() && shared.contains(from)) {
    found=true;
    auto ps=shared;
    update(ps,true);
    for (auto it=ps.begin();it!=ps.end();++it) if (!shared.contains(it.key()) || shared[it.key()]!=it.value())
      ops.push_back({{"op","param"},{"name",it.key()},{"value",it.value()}});
    ops.push_back({{"op","param"},{"name",from},{"value",nullptr}});
  }
  for (auto& p : parts) {
    if (!part.empty() && p.value("id","")!=part) continue;
    if (p.contains("parameters")) {
      auto& ps=p["parameters"];
      if (ps.contains(to)) throw DocError("Parameter name already in use in a part");
      if (!part.empty()) found=ps.contains(from);
      update(ps,!part.empty());
    }
    for (const auto* k : {"at","rotate","mates"}) if (p.contains(k)) rewrite(p[k],k);
  }
  if (!found) throw DocError("Unknown parameter");
  if (parts!=root.value("parts",json::array())) ops.push_back({{"op","parts"},{"value",parts}});
  for (const auto& f : doc.features) {
    if (!part.empty() && (f.part.empty()?first:f.part)!=part) continue;
    for (auto it=f.data.begin();it!=f.data.end();++it) {
      json value=it.value();
      rewrite(value,it.key()=="size" && f.type=="structural_member" ? "" : it.key());
      if (value!=it.value()) ops.push_back({{"op","set"},{"id",f.id},{"path",it.key()},{"value",value}});
    }
  }
  if (root.contains("configurations")) {
    auto configs=root["configurations"];
    for (auto& c : configs) if (c.contains("parameters")) {
      if (c["parameters"].contains(to)) throw DocError("Name used by a configuration");
      if (part.empty()) update(c["parameters"],true);
    }
    if (configs!=root["configurations"]) ops.push_back({{"op","meta"},{"key","configurations"},{"value",configs}});
  }
  auto design=doc.design;
  const auto prefix=part.empty()?"":part+".";
  if (design.contains("parameters") && design["parameters"].contains(prefix+from)) {
    auto& meta=design["parameters"];
    if (meta.contains(prefix+to)) throw DocError("Name already used in design settings");
    const auto old=meta[prefix+from];
    meta.erase(prefix+from);
    meta[prefix+to]=old;
  }
  if (design.contains("checks")) for (auto& check : design["checks"]) {
    if (!check.is_object()) continue;
    for (const auto& f : doc.features) if (check.value("feature","")==f.id &&
        (part.empty() || (f.part.empty()?first:f.part)==part)) rewrite(check,"");
  }
  if (design!=doc.design) ops.push_back({{"op","meta"},{"key","design"},{"value",design}});
  return ops;
}

json newDocument() {
  return json{{"version", 1}, {"units", "mm"}, {"parameters", json::object()}, {"features", json::array()}};
}

Applied applyOps(json& root, const std::vector<json>& ops) {
  json work = root;
  Applied out;
  for (size_t i = 0; i < ops.size(); ++i) {
    json inv;
    std::string line, id;
    try {
      applyOne(work, ops[i], inv, line, id);
    } catch (const DocError& e) {
      throw DocError("operation " + std::to_string(i + 1) + ": " + e.what());
    } catch (const json::exception& e) {
      throw DocError("operation " + std::to_string(i + 1) + " is malformed: " + e.what());
    }
    out.inverse.insert(out.inverse.begin(), inv);
    out.lines.push_back(line);
    out.ids.push_back(id);
  }
  try {
    parseDocument(work.dump());  // order, references, ids, parameters
  } catch (const ParseError& e) {
    throw DocError(std::string("the change would break the model: ") + e.what());
  }
  root = std::move(work);
  return out;
}

void History::reset(json doc) {
  doc_ = std::move(doc);
  undo_.clear();
  redo_.clear();
  lastGroupOpen_ = false;
}

const Change& History::apply(const std::vector<json>& ops, const std::string& label, const std::string& group) {
  Applied a = applyOps(doc_, ops);
  redo_.clear();
  if (!group.empty() && lastGroupOpen_ && !undo_.empty() && undo_.back().group == group) {
    Change& c = undo_.back();
    c.ops.insert(c.ops.end(), ops.begin(), ops.end());
    c.inverse.insert(c.inverse.begin(), a.inverse.begin(), a.inverse.end());
    c.lines.insert(c.lines.end(), a.lines.begin(), a.lines.end());
    c.ids.insert(c.ids.end(), a.ids.begin(), a.ids.end());
    return c;
  }
  undo_.push_back(Change{label, group, ops, a.inverse, a.lines, a.ids});
  lastGroupOpen_ = !group.empty();
  return undo_.back();
}

void History::undo() {
  if (undo_.empty()) return;
  Change c = undo_.back();
  Applied a = applyOps(doc_, c.inverse);
  (void)a;
  undo_.pop_back();
  redo_.push_back(std::move(c));
  lastGroupOpen_ = false;
}

void History::redo() {
  if (redo_.empty()) return;
  Change c = redo_.back();
  applyOps(doc_, c.ops);
  redo_.pop_back();
  undo_.push_back(std::move(c));
  lastGroupOpen_ = false;
}

void History::discardLast() {
  if (undo_.empty()) return;
  applyOps(doc_, undo_.back().inverse);
  undo_.pop_back();
  redo_.clear();
  lastGroupOpen_ = false;
}

const Change& History::revertOne(const Change& change, size_t opIndex) {
  if (opIndex >= change.ops.size()) throw DocError("no such line in that change");
  // inverse is stored in reverse order of ops
  json inv = change.inverse[change.inverse.size() - 1 - opIndex];  // copies: apply() may move `change`
  std::string line = change.lines[opIndex];
  lastGroupOpen_ = false;
  return apply({inv}, "Undo: " + line);
}

}  // namespace cad
