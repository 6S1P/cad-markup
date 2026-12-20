// Edits to a .cad.json document, and the undo/redo history built on them.
//
// Every change, by the user or the AI, is a list of small operations ("set f3.r = 3",
// "insert a feature after f5", "delete f7"). Each one knows how to undo itself, so the
// app has one undo stack for everything and can undo a single line of an AI change.
//
// Operations (JSON objects):
//   {"op": "set", "id": "f3", "path": "r", "value": 3}        path may be nested: "entities.0.width"
//                                                             value null removes the key
//   {"op": "insert", "feature": {...}, "after": "f5"}          after null = first, missing = last;
//                                                             a missing feature id gets a new one
//   {"op": "delete", "id": "f7"}
//   {"op": "move", "id": "f7", "after": "f2"}                  after null = first
//   {"op": "param", "name": "w", "value": 60}                 value null deletes the parameter
//   {"op": "rollback", "id": "f4"}                             id null = no rollback
//   {"op": "meshes", "value": [{"id", "name", "file"}]}       reference meshes (null = none)
//   {"op": "sheets", "value": [{"id", "name", "entities"}]}  Sketchbook sheets (null = none)
//   {"op": "parts", "value": [{"id", "name", "at", "rotate"}]}  assembly parts (null = one part)
#pragma once

#include <stdexcept>
#include <string>
#include <vector>

#include "model.h"

namespace cad {

class DocError : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

struct Applied {
  std::vector<json> inverse;       // ops that undo this, in the order to apply them
  std::vector<std::string> lines;  // one readable line per op ("round r 2 → 3")
  std::vector<std::string> ids;    // feature ids each op touched ("" for parameters)
};

// Applies ops to the document root. All or nothing: on any error (bad op, or a result
// the parser rejects, e.g. a reference to a later feature) `root` is left unchanged.
Applied applyOps(json& root, const std::vector<json>& ops);

// Build an atomic, undoable rename. A local driver is scoped to its own part.
std::vector<json> renameParameter(const json& root, const std::string& part, const std::string& from, const std::string& to);

// An empty document.
json newDocument();

// One entry of the undo stack.
struct Change {
  std::string label;   // "Edit round", "AI: make the wall 3 mm"
  std::string group;   // changes with the same non-empty group merge (one AI turn)
  std::vector<json> ops, inverse;
  std::vector<std::string> lines, ids;
};

class History {
public:
  explicit History(json doc = newDocument()) : doc_(std::move(doc)) {}

  const json& doc() const { return doc_; }
  // Replaces the document (open file) and clears the history.
  void reset(json doc);

  // Applies ops as one undo step (merged into the previous step if `group` matches it).
  const Change& apply(const std::vector<json>& ops, const std::string& label, const std::string& group = "");
  bool canUndo() const { return !undo_.empty(); }
  bool canRedo() const { return !redo_.empty(); }
  const Change* nextUndo() const { return undo_.empty() ? nullptr : &undo_.back(); }
  const Change* nextRedo() const { return redo_.empty() ? nullptr : &redo_.back(); }
  void undo();
  void redo();
  // Cancels the latest change without leaving a redo entry (for a live-preview session).
  void discardLast();
  // Undoes one op of an earlier change (a line of an AI change card) as a new undo step.
  const Change& revertOne(const Change& change, size_t opIndex);
  // Ends the current group, so the next change with the same group starts a new step.
  void closeGroup() { lastGroupOpen_ = false; }
  size_t size() const { return undo_.size(); }
  const std::vector<Change>& steps() const { return undo_; }

private:
  json doc_;
  std::vector<Change> undo_, redo_;
  bool lastGroupOpen_ = false;
};

}  // namespace cad
