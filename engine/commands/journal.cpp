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

JournalEntry* Journal::by_seq(std::uint64_t seq) {
  if (entries_.empty() || seq < entries_.front().seq) return nullptr;
  const std::uint64_t i = seq - entries_.front().seq;
  return i < entries_.size() ? &entries_[static_cast<std::size_t>(i)] : nullptr;
}

void Journal::trim() {
  while (entries_.size() > capacity_) {
    const JournalEntry& old = entries_.front();
    if (old.action == "call" && old.undoable) {  // only these can sit on a stack
      std::erase(undo_stack_, old.seq);
      std::erase(redo_stack_, old.seq);
    }
    entries_.pop_front();
  }
}

void Journal::set_capacity(std::size_t n) {
  capacity_ = std::max<std::size_t>(n, 1);
  trim();
}

std::uint64_t Journal::push(JournalEntry e) {
  const std::uint64_t seq = next_seq_++;
  e.seq = seq;
  entries_.push_back(std::move(e));
  trim();
  return seq;
}

std::uint64_t Journal::record(JournalEntry e) {
  const bool script = e.author == Author::Script;
  if (script) e.undoable = false;  // logged only, see journal.h
  const bool changes_history = e.action == "call" && e.ok && !script;
  const bool undoable = changes_history && e.undoable;
  const std::uint64_t seq = push(std::move(e));
  if (changes_history) redo_stack_.clear();
  if (undoable) undo_stack_.push_back(seq);
  return seq;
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

Result Journal::undo(Author author) {
  if (!bound_) return Result::failure("NotBound", "journal has no bound context");
  return undo(*bound_, author);
}

Result Journal::redo(Author author) {
  if (!bound_) return Result::failure("NotBound", "journal has no bound context");
  return redo(*bound_, author);
}

Result Journal::undo(Context& ctx, Author author) {
  if (undo_stack_.empty()) return Result::failure("NothingToUndo", "nothing to undo");
  return undo_at(ctx, author, undo_stack_.size() - 1);
}

Result Journal::undo_of(Context& ctx, Author author, Author of) {
  for (std::size_t i = undo_stack_.size(); i-- > 0;) {
    const JournalEntry* mine = by_seq(undo_stack_[i]);
    if (!mine || mine->author != of) continue;
    // Anything newer by someone else on the same entities would be silently overwritten.
    for (std::size_t k = i + 1; k < undo_stack_.size(); ++k) {
      const JournalEntry* later = by_seq(undo_stack_[k]);
      if (!later || later->author == of) continue;
      for (EntityId id : later->touched)
        if (std::find(mine->touched.begin(), mine->touched.end(), id) != mine->touched.end())
          return Result::failure("Conflict",
                                 "'" + mine->command + "' (#" + std::to_string(mine->seq) + ") by " + author_name(of) +
                                     " cannot be undone alone: entity " + std::to_string(id) + " was changed later by " +
                                     author_name(later->author) + " with '" + later->command + "' (#" +
                                     std::to_string(later->seq) + "); undo that first or use a plain undo");
    }
    return undo_at(ctx, author, i);
  }
  return Result::failure("NothingToUndo", std::string("nothing by ") + author_name(of) + " to undo");
}

Result Journal::undo_at(Context& ctx, Author author, std::size_t stack_index) {
  const std::uint64_t seq = undo_stack_[stack_index];
  JournalEntry* target = by_seq(seq);
  if (!target) {  // cannot happen: trim() keeps the stacks inside the log
    undo_stack_.erase(undo_stack_.begin() + static_cast<std::ptrdiff_t>(stack_index));
    return Result::failure("NothingToUndo", "nothing to undo");
  }
  const std::string command = target->command;
  const CommandDesc* desc = registry_.find(command);
  if (!desc || !desc->undo)
    return Result::failure("NotUndoable", "command '" + command + "' is no longer undoable");

  ctx.author = author;
  ctx.undo_data = nullptr;
  ctx.redo_data = nullptr;
  ctx.touched.clear();
  const json undo_data = target->undo_data;  // the handler must not see journal storage
  Result r = run_guarded(desc->undo, ctx, undo_data, command + " (undo)");
  if (!r.ok) return r;

  undo_stack_.erase(undo_stack_.begin() + static_cast<std::ptrdiff_t>(stack_index));
  redo_stack_.push_back(seq);
  target->undone = true;

  JournalEntry e;
  e.action = "undo";
  e.target = seq;
  e.command = command;
  e.author = author;
  e.session = ctx.session;
  e.ok = true;
  e.touched = target->touched;
  merge_touched(e.touched, ctx.touched);
  sync_runtime(ctx, e.touched);
  push(std::move(e));  // may drop `target`
  return Result::success(json{{"undone", seq}, {"command", command}});
}

Result Journal::redo(Context& ctx, Author author) {
  if (redo_stack_.empty()) return Result::failure("NothingToRedo", "nothing to redo");
  const std::uint64_t seq = redo_stack_.back();
  JournalEntry* target = by_seq(seq);
  if (!target) {
    redo_stack_.pop_back();
    return Result::failure("NothingToRedo", "nothing to redo");
  }
  const std::string command = target->command;
  const CommandDesc* desc = registry_.find(command);
  if (!desc) return Result::failure("NotUndoable", "command '" + command + "' is gone");

  const json old_undo = target->undo_data;
  const json params = target->params;
  ctx.author = author;
  ctx.undo_data = nullptr;
  ctx.redo_data = &old_undo;
  ctx.touched.clear();
  Result r = run_guarded(desc->run, ctx, params, command + " (redo)");
  ctx.redo_data = nullptr;
  if (!r.ok) return r;

  redo_stack_.pop_back();
  undo_stack_.push_back(seq);
  target->undone = false;
  target->undo_data = ctx.undo_data;
  merge_touched(target->touched, ctx.touched);
  sync_runtime(ctx, target->touched);

  JournalEntry e;
  e.action = "redo";
  e.target = seq;
  e.command = command;
  e.author = author;
  e.session = ctx.session;
  e.params = params;
  e.ok = true;
  e.result = r.value;
  e.touched = target->touched;
  push(std::move(e));  // not record(): a redo must not clear the redo stack
  return Result::success(json{{"redone", seq}, {"command", command}});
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

std::size_t Journal::drop_history_after(std::uint64_t seq) {
  const auto later = [seq](std::uint64_t s) { return s > seq; };
  const std::size_t dropped = static_cast<std::size_t>(std::count_if(undo_stack_.begin(), undo_stack_.end(), later));
  std::erase_if(undo_stack_, later);
  std::erase_if(redo_stack_, later);
  return dropped;
}

}  // namespace d3
