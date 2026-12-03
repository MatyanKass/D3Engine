// Kinex (D3 Engine) — command journal: who did what (human / agent / script /
// file), linear undo/redo, and why(entity) = the chain of commands that touched it.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "commands/registry.h"
#include "core/ids.h"

namespace d3 {

struct JournalEntry {
  std::uint64_t seq = 0;      // 1-based, increasing
  std::string action;         // "call" | "undo" | "redo"
  std::uint64_t target = 0;   // for undo/redo: seq of the call it reverted/replayed
  std::string command;
  Author author = Author::Human;
  std::string session;
  nlohmann::json params;
  bool ok = false;
  nlohmann::json result;      // value, or {error_code, error_text}
  nlohmann::json undo_data;
  std::vector<EntityId> touched;
  bool undoable = false;
  bool undone = false;        // current state of a "call" entry
};

nlohmann::json to_json_entry(const JournalEntry& e);

class Journal {
 public:
  explicit Journal(Registry& registry);

  // Context used by the argument-less undo()/redo(); its `author` is recorded.
  void bind(Context& ctx);

  // Called by Registry::call. Assigns seq. A new undoable call clears redo.
  std::uint64_t record(JournalEntry e);

  const std::vector<JournalEntry>& entries() const { return entries_; }

  Result undo();  // error_code "NothingToUndo" / "NotBound" / handler error
  Result redo();  // error_code "NothingToRedo" / "NotBound" / handler error
  Result undo(Context& ctx);
  Result redo(Context& ctx);
  bool can_undo() const { return !undo_stack_.empty(); }
  bool can_redo() const { return !redo_stack_.empty(); }

  // Every entry (calls, undos, redos) that touched `id`, oldest first.
  std::vector<JournalEntry> why(EntityId id) const;

  // Drop undo/redo history but keep the log (e.g. after project.open).
  void clear_history();

 private:
  Registry& registry_;
  Context* bound_ = nullptr;
  std::vector<JournalEntry> entries_;
  std::vector<std::size_t> undo_stack_;  // indices into entries_
  std::vector<std::size_t> redo_stack_;
};

}  // namespace d3
