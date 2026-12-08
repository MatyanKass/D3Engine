// Kinex (D3 Engine) — command journal: who did what (human / agent / script /
// file), linear undo/redo, and why(entity) = the chain of commands that touched it.
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "commands/registry.h"
#include "core/ids.h"

namespace d3 {

struct JournalEntry {
  std::uint64_t seq = 0;      // 1-based, increasing, never reused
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
  // Entries kept by default; older ones are dropped (and leave the undo/redo stacks).
  static constexpr std::size_t kDefaultCapacity = 10000;

  explicit Journal(Registry& registry);

  // Context used by undo(Author)/redo(Author) (the handlers run against it).
  void bind(Context& ctx);

  // Called by Registry::call. Assigns seq (never reused, also after trimming).
  // Any successful call clears the redo stack, undoable or not; an undoable one
  // lands on the undo stack. Calls by Author::Script are only logged (for why()):
  // scripts run every frame and must not become what a human/agent undo reverts,
  // nor wipe the redo stack while the game plays.
  std::uint64_t record(JournalEntry e);

  // Oldest first. seq is contiguous: entries()[i].seq == entries().front().seq + i.
  const std::deque<JournalEntry>& entries() const { return entries_; }

  std::size_t capacity() const { return capacity_; }
  void set_capacity(std::size_t n);  // at least 1; trims at once

  // error_code "NothingToUndo"/"NothingToRedo" / "NotBound" / handler error.
  // `author` is who asked for the undo/redo; it is recorded in the journal.
  Result undo(Author author = Author::Human);
  Result redo(Author author = Author::Human);
  Result undo(Context& ctx, Author author);
  Result redo(Context& ctx, Author author);
  // Undo the newest still-applied command issued by `of` (spec 4.11: "roll back what the
  // agent did"), skipping newer commands of others. If a newer command of someone else
  // touched the same entities, nothing is changed and the error is "Conflict", naming it.
  Result undo_of(Context& ctx, Author author, Author of);
  bool can_undo() const { return !undo_stack_.empty(); }
  bool can_redo() const { return !redo_stack_.empty(); }

  // Every kept entry (calls, undos, redos) that touched `id`, oldest first.
  std::vector<JournalEntry> why(EntityId id) const;

  // Drop undo/redo history but keep the log (e.g. after project.open).
  void clear_history();
  // seq of the newest entry (0 if none yet). With drop_history_after: forget the undo/redo
  // of everything recorded later (the log itself stays), e.g. edits of a playtest that was reset.
  std::uint64_t last_seq() const { return next_seq_ - 1; }
  std::size_t drop_history_after(std::uint64_t seq);

 private:
  JournalEntry* by_seq(std::uint64_t seq);
  Result undo_at(Context& ctx, Author author, std::size_t stack_index);
  std::uint64_t push(JournalEntry e);
  void trim();

  Registry& registry_;
  Context* bound_ = nullptr;
  std::size_t capacity_ = kDefaultCapacity;
  std::uint64_t next_seq_ = 1;
  std::deque<JournalEntry> entries_;
  std::vector<std::uint64_t> undo_stack_;  // seq of "call" entries still kept
  std::vector<std::uint64_t> redo_stack_;
};

}  // namespace d3
