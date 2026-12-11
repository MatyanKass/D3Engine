#include <doctest/doctest.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "commands/schema.h"

using d3::Author;
using d3::CommandDesc;
using d3::Context;
using d3::Journal;
using d3::Registry;
using d3::Result;
using nlohmann::json;

namespace {

CommandDesc ping_command(std::string name) {
  CommandDesc d;
  d.name = std::move(name);
  d.group = d.name.substr(0, d.name.find('.'));
  d.doc = "Test command.";
  d.params_schema = json{{"type", "object"}, {"properties", json::object()}};
  d.result_schema = json{{"type", "object"}};
  d.run = [](Context&, const json&) { return Result::success(json{{"pong", true}}); };
  return d;
}

// A command that writes an int "register" and touches a fake entity id.
CommandDesc set_value_command(int& reg) {
  CommandDesc d;
  d.name = "test.set_value";
  d.group = "test";
  d.doc = "Set the test register.";
  d.params_schema = json::parse(R"({
    "type": "object",
    "properties": { "value": {"type": "integer"}, "entity": {"type": "integer", "minimum": 1} },
    "required": ["value"],
    "additionalProperties": false
  })");
  d.result_schema = json{{"type", "object"}};
  d.effects = {"scene.write"};
  d.undoable = true;
  d.run = [&reg](Context& ctx, const json& p) {
    ctx.undo_data = json{{"old", reg}};
    reg = p.at("value").get<int>();
    if (p.contains("entity")) ctx.touch(p.at("entity").get<d3::EntityId>());
    return Result::success(json{{"value", reg}});
  };
  d.undo = [&reg](Context&, const json& undo_data) {
    reg = undo_data.at("old").get<int>();
    return Result::success({});
  };
  return d;
}

struct Fixture {
  Registry reg;
  Journal journal{reg};
  Context ctx;
  Fixture() {
    ctx.registry = &reg;
    ctx.journal = &journal;
    journal.bind(ctx);
  }
};

}  // namespace

TEST_CASE("unknown_command_error") {
  Fixture f;
  REQUIRE(f.reg.add(ping_command("scene.ping")));
  Result r = f.reg.call(f.ctx, "nope.cmd", json::object(), Author::Agent);
  CHECK_FALSE(r.ok);
  CHECK(r.error_code == "UnknownCommand");
  CHECK(r.error_text.find("nope.cmd") != std::string::npos);

  r = f.reg.call(f.ctx, "scene.pign", json::object(), Author::Agent);
  CHECK(r.error_code == "UnknownCommand");
  CHECK(r.error_text.find("scene.ping") != std::string::npos);  // "did you mean"

  CHECK_FALSE(f.reg.add(ping_command("scene.ping")));  // duplicate rejected
  CHECK(f.reg.call(f.ctx, "scene.ping", json::object(), Author::Human).ok);
  CHECK(f.reg.call(f.ctx, "scene.ping", nullptr, Author::Human).ok);  // null params == {}
}

TEST_CASE("schema_rejects_wrong_type") {
  Fixture f;
  int calls = 0;
  CommandDesc d;
  d.name = "test.make";
  d.group = "test";
  d.doc = "x";
  d.params_schema = json::parse(R"({
    "type": "object",
    "properties": {
      "name":  {"type": "string", "minLength": 1, "maxLength": 8},
      "count": {"type": "integer", "minimum": 0, "maximum": 10},
      "size":  {"type": "number", "exclusiveMinimum": 0},
      "kind":  {"enum": ["box", "circle"]},
      "pos":   {"type": "array", "items": {"type": "number"}, "minItems": 2, "maxItems": 2},
      "opts":  {"type": "object", "properties": {"on": {"type": "boolean"}}, "required": ["on"]}
    },
    "required": ["name"],
    "additionalProperties": false
  })");
  d.run = [&calls](Context&, const json&) {
    ++calls;
    return Result::success({});
  };
  REQUIRE(f.reg.add(d));

  auto call = [&](const char* text) { return f.reg.call(f.ctx, "test.make", json::parse(text), Author::Agent); };
  struct Bad { const char* params; const char* mentions; };
  const Bad bad[] = {
      {R"({"name": 5})", "params.name"},
      {R"({})", "name"},
      {R"({"name": ""})", "params.name"},
      {R"({"name": "toolongname"})", "params.name"},
      {R"({"name": "a", "count": 11})", "params.count"},
      {R"({"name": "a", "count": -1})", "params.count"},
      {R"({"name": "a", "count": 1.5})", "params.count"},
      {R"({"name": "a", "count": "3"})", "params.count"},
      {R"({"name": "a", "size": 0})", "params.size"},
      {R"({"name": "a", "kind": "cone"})", "params.kind"},
      {R"({"name": "a", "pos": [1]})", "params.pos"},
      {R"({"name": "a", "pos": [1, "x"]})", "params.pos[1]"},
      {R"({"name": "a", "opts": {}})", "params.opts"},
      {R"({"name": "a", "opts": {"on": 1}})", "params.opts.on"},
      {R"({"name": "a", "extra": 1})", "extra"},
      {R"([1, 2])", "params"},
  };
  for (const Bad& b : bad) {
    CAPTURE(b.params);
    const Result r = call(b.params);
    CHECK_FALSE(r.ok);
    CHECK(r.error_code == "InvalidParams");
    CHECK(r.error_text.find(b.mentions) != std::string::npos);
  }
  CHECK(calls == 0);
  CHECK(call(R"({"name": "a", "count": 3, "size": 0.5, "kind": "box", "pos": [1, 2.5], "opts": {"on": true}})").ok);
  CHECK(call(R"({"name": "a", "count": 3.0})").ok);  // integral float counts as integer
  CHECK(calls == 2);
}

TEST_CASE("undo_restores_state") {
  Fixture f;
  int reg = 0;
  REQUIRE(f.reg.add(set_value_command(reg)));
  CHECK_FALSE(f.journal.can_undo());

  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 1}}, Author::Human).ok);
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 2}}, Author::Agent).ok);
  CHECK(reg == 2);

  CHECK(f.journal.undo().ok);
  CHECK(reg == 1);
  CHECK(f.journal.undo().ok);
  CHECK(reg == 0);
  const Result none = f.journal.undo();
  CHECK_FALSE(none.ok);
  CHECK(none.error_code == "NothingToUndo");

  CHECK(f.journal.redo().ok);
  CHECK(reg == 1);
  // A new command drops the redo branch.
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 5}}, Author::Human).ok);
  CHECK_FALSE(f.journal.can_redo());
  CHECK(f.journal.undo().ok);
  CHECK(reg == 1);

  // Failed calls are journaled but never undone.
  CHECK_FALSE(f.reg.call(f.ctx, "test.set_value", json{{"value", "x"}}, Author::Agent).ok);
  CHECK(f.journal.entries().back().ok == false);
  CHECK(f.journal.undo().ok);
  CHECK(reg == 0);

  // The same flow through the built-in journal commands.
  d3::register_journal_commands(f.reg);
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 9}}, Author::Agent).ok);
  CHECK(f.reg.call(f.ctx, "journal.undo", json::object(), Author::Agent).ok);
  CHECK(reg == 0);
  CHECK(f.reg.call(f.ctx, "journal.redo", json::object(), Author::Agent).ok);
  CHECK(reg == 9);
}

TEST_CASE("why_lists_authors") {
  Fixture f;
  int reg = 0;
  REQUIRE(f.reg.add(set_value_command(reg)));
  d3::register_journal_commands(f.reg);
  f.ctx.session = "s1";
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 1}, {"entity", 7}}, Author::Human).ok);
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 2}, {"entity", 8}}, Author::Human).ok);
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 3}, {"entity", 7}}, Author::Agent).ok);
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 4}, {"entity", 7}}, Author::Script).ok);
  f.ctx.author = Author::Human;  // stale; the explicit author below is what gets recorded
  REQUIRE(f.journal.undo(Author::File).ok);  // skips the script call: undoes the agent's

  const auto chain = f.journal.why(7);
  REQUIRE(chain.size() == 4);
  CHECK(chain[0].author == Author::Human);
  CHECK(chain[1].author == Author::Agent);
  CHECK(chain[1].undone);
  CHECK(chain[2].author == Author::Script);
  CHECK_FALSE(chain[2].undone);
  CHECK_FALSE(chain[2].undoable);
  CHECK(chain[3].action == "undo");
  CHECK(chain[3].author == Author::File);
  CHECK(chain[0].session == "s1");
  CHECK(f.journal.why(8).size() == 1);
  CHECK(f.journal.why(99).empty());

  const Result r = f.reg.call(f.ctx, "journal.why", json{{"entity", 7}}, Author::Agent);
  REQUIRE(r.ok);
  const std::string text = r.value.at("text").get<std::string>();
  CHECK(text.find("human") != std::string::npos);
  CHECK(text.find("agent") != std::string::npos);
  CHECK(text.find("script") != std::string::npos);
  CHECK(r.value.at("chain").size() == 4);
  // Read-only/journal commands are not journaled themselves.
  CHECK(f.journal.entries().size() == 5);
}

TEST_CASE("manifest_is_stable_sorted") {
  const char* names[] = {"scene.zeta", "audio.play", "scene.alpha", "project.save", "journal.x"};
  Registry a, b;
  for (const char* n : names) REQUIRE(a.add(ping_command(n)));
  for (auto it = std::rbegin(names); it != std::rend(names); ++it) REQUIRE(b.add(ping_command(*it)));
  const json ma = a.manifest();
  CHECK(ma.dump(2) == b.manifest().dump(2));
  const auto& cmds = ma.at("commands");
  REQUIRE(cmds.size() == 5);
  for (size_t i = 1; i < cmds.size(); ++i)
    CHECK(cmds[i - 1].at("name").get<std::string>() < cmds[i].at("name").get<std::string>());
  for (const auto& c : cmds) {
    CHECK(c.contains("group"));
    CHECK(c.contains("doc"));
    CHECK(c.contains("params"));
    CHECK(c.contains("result"));
    CHECK(c.contains("effects"));
    CHECK(c.contains("undoable"));
  }
  CHECK(ma.at("engine") == "Kinex");
}

TEST_CASE("manifest_matches_checked_in_file") {
  Registry reg;
  d3::register_builtin_commands(reg);
  std::ifstream in(std::string(KINEX_SOURCE_DIR) + "/manifest.json", std::ios::binary);
  REQUIRE_MESSAGE(in.good(), "manifest.json missing: run `kinex --dump-manifest > manifest.json`");
  std::stringstream ss;
  ss << in.rdbuf();
  std::string file = ss.str();
  file.erase(std::remove(file.begin(), file.end(), '\r'), file.end());
  CHECK_MESSAGE(file == reg.manifest().dump(2) + "\n",
                "manifest.json is out of date: run `kinex --dump-manifest > manifest.json`");
}

TEST_CASE("every_builtin_command_has_doc_and_object_schema") {
  Registry reg;
  d3::register_builtin_commands(reg);
  const json manifest = reg.manifest();
  for (const auto& c : manifest.at("commands")) {
    CAPTURE(c.at("name").get<std::string>());
    CHECK_FALSE(c.at("doc").get<std::string>().empty());
    CHECK(c.at("params").at("type") == "object");
    if (c.at("undoable").get<bool>()) CHECK_FALSE(c.at("effects").empty());
  }
}

TEST_CASE("journal_is_capped_and_keeps_undo_consistent") {
  Fixture f;
  int reg = 0;
  REQUIRE(f.reg.add(set_value_command(reg)));
  CHECK(f.journal.capacity() == Journal::kDefaultCapacity);
  f.journal.set_capacity(4);
  for (int i = 1; i <= 10; ++i) REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", i}, {"entity", 7}}, Author::Human).ok);
  REQUIRE(f.journal.entries().size() == 4);
  CHECK(f.journal.entries().front().seq == 7);  // seq is never reused
  CHECK(f.journal.entries().back().seq == 10);
  CHECK(f.journal.why(7).size() == 4);

  // Undo/redo entries count against the cap too; dropped calls leave the stacks.
  REQUIRE(f.journal.undo().ok);  // undoes #10 -> log 8,9,10,11
  CHECK(reg == 9);
  REQUIRE(f.journal.redo().ok);  // log 9,10,11,12
  CHECK(reg == 10);
  CHECK(f.journal.entries().back().action == "redo");
  CHECK(f.journal.entries().back().target == 10);
  int undone = 0;
  while (f.journal.undo().ok) ++undone;  // each undo pushes an entry and drops the oldest call
  CHECK(undone >= 1);
  CHECK(undone <= 2);
  CHECK(f.journal.entries().size() == 4);
  CHECK(f.journal.undo().error_code == "NothingToUndo");
  while (f.journal.redo().ok) {}
  CHECK(f.journal.redo().error_code == "NothingToRedo");
  CHECK(f.journal.entries().size() == 4);
}

TEST_CASE("script_calls_are_logged_but_not_undoable") {
  Fixture f;
  int reg = 0;
  REQUIRE(f.reg.add(set_value_command(reg)));
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 1}}, Author::Human).ok);
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 2}}, Author::Agent).ok);
  REQUIRE(f.journal.undo().ok);
  CHECK(f.journal.can_redo());
  for (int i = 0; i < 5; ++i)
    REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 100 + i}, {"entity", 3}}, Author::Script).ok);
  CHECK(f.journal.why(3).size() == 5);  // still explained by why()
  CHECK(f.journal.can_redo());          // a script frame does not wipe redo
  REQUIRE(f.journal.undo().ok);         // reverts the human call, not a script frame
  CHECK(reg == 0);
  CHECK_FALSE(f.journal.can_undo());
}

TEST_CASE("any_successful_effect_command_clears_redo") {
  Fixture f;
  int reg = 0;
  REQUIRE(f.reg.add(set_value_command(reg)));
  CommandDesc poke = ping_command("test.poke");
  poke.effects = {"physics.write"};  // has effects, not undoable (like physics.apply_impulse)
  REQUIRE(f.reg.add(poke));
  REQUIRE(f.reg.add(ping_command("test.look")));  // read-only

  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 1}}, Author::Human).ok);
  REQUIRE(f.journal.undo().ok);
  REQUIRE(f.reg.call(f.ctx, "test.look", json::object(), Author::Human).ok);
  CHECK(f.journal.can_redo());  // read-only: not journaled
  CHECK_FALSE(f.reg.call(f.ctx, "test.set_value", json{{"value", "x"}}, Author::Human).ok);
  CHECK(f.journal.can_redo());  // failed: nothing changed
  REQUIRE(f.reg.call(f.ctx, "test.poke", json::object(), Author::Human).ok);
  CHECK_FALSE(f.journal.can_redo());
  CHECK(f.journal.redo().error_code == "NothingToRedo");
}

TEST_CASE("undo_redo_record_the_calling_author") {
  Fixture f;
  int reg = 0;
  REQUIRE(f.reg.add(set_value_command(reg)));
  d3::register_journal_commands(f.reg);
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 1}}, Author::Agent).ok);
  REQUIRE(f.journal.undo().ok);  // editor button: human by default, whatever ctx.author was
  CHECK(f.journal.entries().back().author == Author::Human);
  REQUIRE(f.journal.redo(Author::File).ok);
  CHECK(f.journal.entries().back().author == Author::File);
  REQUIRE(f.reg.call(f.ctx, "test.set_value", json{{"value", 2}}, Author::Human).ok);
  REQUIRE(f.reg.call(f.ctx, "journal.undo", json::object(), Author::Agent).ok);
  CHECK(f.journal.entries().back().action == "undo");
  CHECK(f.journal.entries().back().author == Author::Agent);
  REQUIRE(f.reg.call(f.ctx, "journal.redo", json::object(), Author::Agent).ok);
  CHECK(f.journal.entries().back().author == Author::Agent);
}

TEST_CASE("schema_integer_must_fit_64_bits") {
  const json s = json::parse(R"({"type":"object","properties":{"id":{"type":"integer","minimum":1}}})");
  std::string err;
  CHECK(d3::validate_schema(s, json{{"id", 7}}, err));
  CHECK(d3::validate_schema(s, json{{"id", 7.0}}, err));
  CHECK(d3::validate_schema(s, json{{"id", 18446744073709551615ull}}, err));
  CHECK_FALSE(d3::validate_schema(s, json{{"id", 1e30}}, err));
  CHECK(err.find("expected integer") != std::string::npos);
  CHECK_FALSE(d3::validate_schema(s, json{{"id", 18446744073709551616.0}}, err));
  CHECK_FALSE(d3::validate_schema(s, json{{"id", 7.5}}, err));
  const json any = json::parse(R"({"type":"integer"})");
  CHECK(d3::validate_schema(any, json(-9223372036854775808.0), err));
  CHECK_FALSE(d3::validate_schema(any, json(-1e19), err));
}

TEST_CASE("schema_unknown_keywords_fail_loudly") {
  std::string err;
  for (const char* text : {R"({"oneOf":[{"type":"string"}]})", R"({"anyOf":[]})", R"({"allOf":[]})", R"({"not":{}})",
                           R"({"type":"string","pattern":"^a"})", R"({"const":1})",
                           R"({"type":"array","uniqueItems":true})", R"({"type":"array","items":[{"type":"number"}]})",
                           R"({"type":"object","properties":{"a":{"type":"array","items":{"const":2}}}})"}) {
    CAPTURE(text);
    const json s = json::parse(text);
    err.clear();
    CHECK_FALSE(d3::schema_supported(s, err));
    CHECK(err.find("unsupported schema keyword") != std::string::npos);
  }
  // Also at validation time, so a schema that never went through Registry::add cannot accept anything.
  CHECK_FALSE(d3::validate_schema(json::parse(R"({"type":"string","pattern":"^a"})"), json("zzz"), err));
  CHECK(err.find("unsupported schema keyword 'pattern'") != std::string::npos);
  // Annotations stay fine.
  const json ok = json::parse(R"({"type":"number","description":"d","title":"t","default":1,"x-units":"m",
                                  "examples":[1],"$comment":"c"})");
  CHECK(d3::schema_supported(ok, err));
  CHECK(d3::validate_schema(ok, json(2.5), err));

  // The registry refuses such a command; every built-in schema is supported.
  Registry reg;
  CommandDesc bad = ping_command("test.bad");
  bad.params_schema = json::parse(R"({"type":"object","properties":{"a":{"oneOf":[{"type":"string"}]}}})");
  CHECK_FALSE(reg.add(bad));
  d3::register_builtin_commands(reg);
  const json manifest = reg.manifest();  // a named copy: the loop must not iterate a destroyed temporary
  for (const auto& c : manifest.at("commands")) {
    CAPTURE(c.at("name").get<std::string>());
    CHECK_MESSAGE(d3::schema_supported(c.at("params"), err), err);
    CHECK_MESSAGE(d3::schema_supported(c.at("result"), err), err);
  }
}
