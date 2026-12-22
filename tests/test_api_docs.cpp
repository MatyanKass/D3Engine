// The generated script API docs and TypeScript declarations are checked in;
// these tests fail when they are out of date (regenerate with the commands in
// the messages) and check that the output covers every command and event.
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "script/api_docs.h"
#include "script/script_common.h"

namespace fs = std::filesystem;
using namespace d3;

namespace {

const fs::path kRoot = fs::path(KINEX_SOURCE_DIR);

std::string read_text(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  std::string s = ss.str();
  s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());  // a CRLF checkout is fine
  return s;
}

}  // namespace

TEST_CASE("kinex_dts_matches_checked_in_files") {
  Registry reg;
  register_builtin_commands(reg);
  const std::string dts = generate_dts(reg);
  for (const fs::path& p : {kRoot / "kinex.d.ts", kRoot / "templates" / "2d-empty" / "kinex.d.ts"}) {
    CAPTURE(p.string());
    REQUIRE_MESSAGE(fs::exists(p), "missing: run `kinex --dump-dts > " << p.string() << "`");
    CHECK_MESSAGE(read_text(p) == dts, "out of date: run `kinex --dump-dts > " << p.string() << "`");
  }
}

TEST_CASE("api_docs_match_checked_in_files") {
  Registry reg;
  register_builtin_commands(reg);
  const auto files = generate_api_docs(reg);
  const fs::path dir = kRoot / "docs" / "api";
  for (const auto& [name, text] : files) {
    CAPTURE(name);
    REQUIRE_MESSAGE(fs::exists(dir / name), "missing: run `kinex --dump-docs docs/api`");
    CHECK_MESSAGE(read_text(dir / name) == text, "out of date: run `kinex --dump-docs docs/api`");
  }
  // No page of a command group that no longer exists.
  for (const auto& entry : fs::directory_iterator(dir)) {
    const std::string name = entry.path().filename().string();
    CAPTURE(name);
    if (entry.path().extension() == ".md") CHECK_MESSAGE(files.count(name) == 1, "stale page: delete docs/api/" << name);
  }
}

TEST_CASE("generated_docs_cover_every_command_and_event") {
  Registry reg;
  register_builtin_commands(reg);
  const std::string dts = generate_dts(reg);
  const auto files = generate_api_docs(reg);
  for (const CommandDesc* c : reg.list()) {
    CAPTURE(c->name);
    const auto dot = c->name.find('.');
    const std::string g = c->name.substr(0, dot), action = c->name.substr(dot + 1);
    CHECK(dts.find("\"" + c->name + "\": { params:") != std::string::npos);
    CHECK(dts.find("    " + action + "(params") != std::string::npos);
    REQUIRE(files.count(g + ".md"));
    const std::string& page = files.at(g + ".md");
    CHECK(page.find("## `" + c->name + "`") != std::string::npos);
    CHECK(page.find("kinex." + g + "." + action + "(") != std::string::npos);  // JS and Luau examples
    CHECK(page.find("local r = kinex." + g + "." + action + "(") != std::string::npos);
  }
  for (const ScriptEventDesc& d : script_events()) {
    CAPTURE(d.name);
    CHECK(dts.find(" " + d.name + ": KinexSignal<") != std::string::npos);
    CHECK(files.at("events.md").find("## `" + d.name + "`") != std::string::npos);
  }
  // Units and ranges reach the types (JSDoc) and the reference tables.
  CHECK(dts.find("Units: N*s.") != std::string::npos);
  CHECK(files.at("physics.md").find("| `impulse` | number[2] | N*s |") != std::string::npos);
  // project.* is marked as not callable from scripts.
  CHECK(dts.find("@deprecated Not callable from scripts") != std::string::npos);
  // Output is deterministic.
  CHECK(generate_dts(reg) == dts);
}
