#include <algorithm>
#include <format>
#include <string>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"

namespace d3 {

using nlohmann::json;

namespace {

Result need_journal(Context& ctx) {
  return ctx.journal ? Result::success() : Result::failure("NoJournal", "this session has no journal");
}

}  // namespace

void register_journal_commands(Registry& reg) {
  reg.add(CommandDesc{
      "journal.read", "journal",
      "Read the command journal (newest last): who (human/agent/script/file) ran what, with params and results.",
      json::parse(R"({"type":"object","properties":{
        "limit":{"type":"integer","minimum":1,"maximum":1000,"description":"max entries, newest kept; default 50"},
        "entity":{"type":"integer","minimum":1,"description":"only entries that touched this entity"}},
        "additionalProperties":false})"),
      json::parse(R"({"type":"object","properties":{"entries":{"type":"array"}}})"),
      {}, false,
      [](Context& ctx, const json& p) {
        if (Result r = need_journal(ctx); !r.ok) return r;
        const std::size_t limit = p.value("limit", 50u);
        std::vector<JournalEntry> src;
        if (p.contains("entity")) {
          src = ctx.journal->why(p["entity"].get<EntityId>());
        } else {
          const auto& all = ctx.journal->entries();
          src.assign(all.end() - static_cast<std::ptrdiff_t>(std::min(limit, all.size())), all.end());
        }
        const std::size_t from = src.size() > limit ? src.size() - limit : 0;
        json out = json::array();
        for (std::size_t i = from; i < src.size(); ++i) out.push_back(to_json_entry(src[i]));
        return Result::success(json{{"entries", std::move(out)}});
      },
      nullptr});

  reg.add(CommandDesc{
      "journal.undo", "journal", "Undo the last undoable command of a human or agent (script calls are never on the undo stack). "
      "Recorded with your author. `of`: undo the newest command of that author only, skipping newer ones of "
      "others; fails with Conflict (changing nothing) if someone else changed the same entities later.",
      json::parse(R"J({"type":"object","properties":{"of":{"enum":["human","agent","file"],
        "description":"whose newest command to undo; absent = the newest of anyone"}},"additionalProperties":false})J"),
      json::parse(R"({"type":"object","properties":{"undone":{"type":"integer"},"command":{"type":"string"}}})"),
      {"journal.write"}, false,
      [](Context& ctx, const json& p) {
        if (Result r = need_journal(ctx); !r.ok) return r;
        if (!p.contains("of")) return ctx.journal->undo(ctx, ctx.author);
        Author of = Author::Agent;
        parse_author(p["of"].get<std::string>(), of);
        return ctx.journal->undo_of(ctx, ctx.author, of);
      },
      nullptr});

  reg.add(CommandDesc{
      "journal.redo", "journal", "Redo the last undone command.",
      json::parse(R"({"type":"object","properties":{},"additionalProperties":false})"),
      json::parse(R"({"type":"object","properties":{"redone":{"type":"integer"},"command":{"type":"string"}}})"),
      {"journal.write"}, false,
      [](Context& ctx, const json&) {
        if (Result r = need_journal(ctx); !r.ok) return r;
        return ctx.journal->redo(ctx, ctx.author);
      },
      nullptr});

  reg.add(CommandDesc{
      "journal.why", "journal",
      "Explain how an entity got its current state: the chain of commands that touched it, with authors.",
      json::parse(R"({"type":"object","properties":{"entity":{"type":"integer","minimum":1}},
        "required":["entity"],"additionalProperties":false})"),
      json::parse(R"({"type":"object","properties":{"entity":{"type":"integer"},"chain":{"type":"array"},
        "text":{"type":"string"}}})"),
      {}, false,
      [](Context& ctx, const json& p) {
        if (Result r = need_journal(ctx); !r.ok) return r;
        const EntityId id = p["entity"].get<EntityId>();
        const auto chain = ctx.journal->why(id);
        json arr = json::array();
        std::string text;
        if (chain.empty()) text = std::format("No journaled command touched entity {}.\n", id);
        for (const auto& e : chain) {
          arr.push_back(to_json_entry(e));
          text += std::format("#{} {} {} {} by {} (session {}){}{}\n", e.seq, e.action, e.command,
                              e.action == "call" ? e.params.dump() : std::format("of #{}", e.target),
                              author_name(e.author), e.session, e.ok ? "" : " FAILED",
                              e.undone ? " [undone]" : "");
        }
        return Result::success(json{{"entity", id}, {"chain", std::move(arr)}, {"text", std::move(text)}});
      },
      nullptr});
}

}  // namespace d3
