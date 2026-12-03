#include "commands/journal.h"

#include <algorithm>
#include <exception>

namespace d3 {

using nlohmann::json;

json to_json_entry(const JournalEntry& e) {
  json j{{"seq", e.seq},         {"action", e.action},         {"command", e.command},
         {"author", author_name(e.author)}, {"session", e.session}, {"params", e.params},
         {"ok", e.ok},           {"result", e.result},         {"touched", e.touched},
         {"undoable", e.undoable}, {"undone", e.undone}};
  if (e.target) j["target"] = e.target;
  return j;
}

Journal::Journal(Registry& registry) : registry_(registry) {}

void Journal::bind(Context& ctx) { bound_ = &ctx; }

std::uint64_t Journal::record(JournalEntry e) {
  e.seq = entries_.size() + 1;
  const bool undoable = e.action == "call" && e.ok && e.undoable;
  entries_.push_back(std::move(e));
  if (undoable) {
    undo_stack_.push_back(entries_.size() - 1);
    redo_stack_.clear();
  }
  return entries_.back().seq;
}

namespace {

Result run_guarded(const Handler& h, Context& ctx, const json& p, const std::string& name) {
  try {
    return h(ctx, p);
  } catch (const std::exception& ex) {
    return Result::failure("InternalError", name + ": " + ex.what());
  } catch (...) {
    return Result::failure("InternalError", name + ": unknown exception");
  }
}

void merge_touched(std::vector<EntityId>& into, const std::vector<EntityId>& from) {
  for (EntityId id : from)
    if (std::find(into.begin(), into.end(), id) == into.end()) into.push_back(id);
}

}  // namespace

Result Journal::undo() {
  if (!bound_) return Result::failure("NotBound", "journal has no bound context");
  return undo(*bound_);
}

Result Journal::redo() {
  if (!bound_) return Result::failure("NotBound", "journal has no bound context");
  return redo(*bound_);
}

Result Journal::undo(Context& ctx) {
  if (undo_stack_.empty()) return Result::failure("NothingToUndo", "nothing to undo");
  const std::size_t idx = undo_stack_.back();
  const JournalEntry& target = entries_[idx];
  const CommandDesc* desc = registry_.find(target.command);
  if (!desc || !desc->undo)
    return Result::failure("NotUndoable", "command '" + target.command + "' is no longer undoable");

  ctx.undo_data = nullptr;
  ctx.redo_data = nullptr;
  ctx.touched.clear();
  Result r = run_guarded(desc->undo, ctx, target.undo_data, target.command + " (undo)");
  if (!r.ok) return r;

  undo_stack_.pop_back();
  redo_stack_.push_back(idx);
  entries_[idx].undone = true;

  JournalEntry e;
  e.action = "undo";
  e.target = entries_[idx].seq;
  e.command = entries_[idx].command;
  e.author = ctx.author;
  e.session = ctx.session;
  e.ok = true;
  e.touched = entries_[idx].touched;
  merge_touched(e.touched, ctx.touched);
  sync_runtime(ctx, e.touched);
  record(std::move(e));
  return Result::success(json{{"undone", entries_[idx].seq}, {"command", entries_[idx].command}});
}

Result Journal::redo(Context& ctx) {
  if (redo_stack_.empty()) return Result::failure("NothingToRedo", "nothing to redo");
  const std::size_t idx = redo_stack_.back();
  const CommandDesc* desc = registry_.find(entries_[idx].command);
  if (!desc) return Result::failure("NotUndoable", "command '" + entries_[idx].command + "' is gone");

  const json old_undo = entries_[idx].undo_data;
  ctx.undo_data = nullptr;
  ctx.redo_data = &old_undo;
  ctx.touched.clear();
  Result r = run_guarded(desc->run, ctx, entries_[idx].params, entries_[idx].command + " (redo)");
  ctx.redo_data = nullptr;
  if (!r.ok) return r;

  redo_stack_.pop_back();
  undo_stack_.push_back(idx);
  entries_[idx].undone = false;
  entries_[idx].undo_data = ctx.undo_data;
  merge_touched(entries_[idx].touched, ctx.touched);
  sync_runtime(ctx, entries_[idx].touched);

  JournalEntry e;
  e.action = "redo";
  e.target = entries_[idx].seq;
  e.command = entries_[idx].command;
  e.author = ctx.author;
  e.session = ctx.session;
  e.params = entries_[idx].params;
  e.ok = true;
  e.result = r.value;
  e.touched = entries_[idx].touched;
  entries_.push_back(std::move(e));  // not via record(): must not clear the redo stack
  entries_.back().seq = entries_.size();
  return Result::success(json{{"redone", entries_[idx].seq}, {"command", entries_[idx].command}});
}

std::vector<JournalEntry> Journal::why(EntityId id) const {
  std::vector<JournalEntry> out;
  for (const auto& e : entries_)
    if (std::find(e.touched.begin(), e.touched.end(), id) != e.touched.end()) out.push_back(e);
  return out;
}

void Journal::clear_history() {
  undo_stack_.clear();
  redo_stack_.clear();
}

}  // namespace d3
