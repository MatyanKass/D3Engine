// JavaScript in a running world: determinism over 10,000 steps, and parity with
// Luau (the same scene logic in both languages ends in the same bits).
#include <doctest/doctest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>

#include <nlohmann/json.hpp>

#include "core/hash.h"
#include "runtime/world.h"

namespace fs = std::filesystem;
using namespace d3;

namespace {

const fs::path kTemplate = fs::path(KINEX_SOURCE_DIR) / "templates" / "2d-empty";

std::uint64_t world_state_hash(World& w) {
  std::uint64_t h = w.physics().state_hash();
  for (const auto& [id, e] : w.scene().entities()) {
    h = hash64_append(h, &id, sizeof id);
    if (e.transform) {
      const float t[4] = {e.transform->pos.x, e.transform->pos.y, e.transform->rot, e.transform->scale.x};
      h = hash64_append(h, t, sizeof t);
    }
    if (e.sprite) {
      const float c[4] = {e.sprite->tint.x, e.sprite->tint.y, e.sprite->tint.z, e.sprite->tint.w};
      h = hash64_append(h, c, sizeof c);
    }
  }
  const std::size_t journal = w.context().journal->entries().size();
  return hash64_append(h, &journal, sizeof journal);
}

// A copy of the template with the given script file per entity id (and extra files).
struct ProjectCopy {
  fs::path dir;
  ProjectCopy(const std::map<std::string, std::string>& files, const std::map<int, std::string>& scripts) {
    static int n = 0;
    dir = fs::temp_directory_path() /
          ("kinex_jsrt_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
           std::to_string(++n));
    fs::copy(kTemplate, dir, fs::copy_options::recursive);
    for (const auto& [rel, text] : files) std::ofstream(dir / rel, std::ios::binary) << text;
    for (const auto& [id, file] : scripts) {
      const fs::path p = dir / "scenes" / "main" / "entities" / (std::to_string(id) + ".json");
      std::ifstream in(p);
      nlohmann::json j = nlohmann::json::parse(in);
      in.close();
      j["components"]["Script"] = {{"file", file}};
      std::ofstream(p) << j.dump(2);
    }
  }
  ~ProjectCopy() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

// The same chaos logic as test_runtime.cpp's Luau load, without math.random (the two
// languages have different random streams) — everything else must agree bit for bit.
constexpr const char* kChaosLuau = R"(
local t, n = 0, 0
script.Touched:Connect(function(otherId, isSensor)
	kinex.scene.set({ id = script.Id, components = { Sprite = { tint = { 0.2, (otherId % 5) / 5, 0.9, 1 } } } })
end)
kinex.Heartbeat:Connect(function(dt)
	t += dt
	n += 1
	if n % 37 == 0 then
		local x = math.sin(t * 1.7) * 1.5 + math.atan2(math.cos(t), 2) * 0.25
		kinex.physics.apply_impulse({ id = script.Id, impulse = { x, 2 + math.cos(t) + math.exp(-t) } })
	end
	if n % 101 == 0 then
		kinex.scene.set({ id = script.Id, components = { Sprite = { tint = { (n % 7) / 7, 0.5, math.sqrt(n % 11) / 4, 1 } } } })
	end
end)
)";
constexpr const char* kChaosJs = R"(
let t = 0, n = 0;
script.Touched.connect((otherId, isSensor) => {
  kinex.scene.set({ id: script.Id, components: { Sprite: { tint: [0.2, (otherId % 5) / 5, 0.9, 1] } } });
});
kinex.Heartbeat.connect((dt) => {
  t += dt;
  n += 1;
  if (n % 37 === 0) {
    const x = Math.sin(t * 1.7) * 1.5 + Math.atan2(Math.cos(t), 2) * 0.25;
    kinex.physics.apply_impulse({ id: script.Id, impulse: [x, 2 + Math.cos(t) + Math.exp(-t)] });
  }
  if (n % 101 === 0) {
    kinex.scene.set({ id: script.Id, components: { Sprite: { tint: [(n % 7) / 7, 0.5, Math.sqrt(n % 11) / 4, 1] } } });
  }
});
)";

std::uint64_t run_world(const fs::path& dir, int steps, std::size_t scripts, std::uint64_t* mid = nullptr) {
  World w;
  std::string err;
  REQUIRE_MESSAGE(w.open(dir, err), err);
  REQUIRE(w.scripts().script_count() == scripts);
  for (int i = 0; i < steps; ++i) {
    w.step();
    if (mid && i == steps / 2 - 1) *mid = world_state_hash(w);
  }
  CHECK_MESSAGE(w.scripts().errors().empty(), (w.scripts().errors().empty() ? "" : w.scripts().errors().back().text()));
  CHECK(w.steps() == static_cast<std::uint64_t>(steps));
  return world_state_hash(w);
}

}  // namespace

TEST_CASE("js_scripted_world_determinism_10k_steps") {
  // The template's box runs box.js; box 2 and the ball run a JS load that also uses
  // Math.random and Date.now. Two runs from the same files end in the same bits.
  const std::string chaos = std::string(kChaosJs) + R"(
kinex.Heartbeat.connect(() => {
  if (n % 53 === 0)
    kinex.physics.apply_impulse({ id: script.Id, impulse: [Math.random() - 0.5, (Date.now() % 1000) / 1000] });
});
)";
  ProjectCopy p({{"scripts/chaos.js", chaos}}, {{3, "scripts/box.js"}, {4, "scripts/chaos.js"}, {5, "scripts/chaos.js"}});
  std::uint64_t mid_a = 0, mid_b = 0;
  const std::uint64_t a = run_world(p.dir, 10000, 3, &mid_a);
  const std::uint64_t b = run_world(p.dir, 10000, 3, &mid_b);
  std::fprintf(stderr, "js_scripted_world_determinism_10k_steps = 0x%016llx\n", static_cast<unsigned long long>(a));
  CHECK(mid_a == mid_b);
  CHECK(a == b);
  CHECK(a != mid_a);
}

TEST_CASE("js_and_luau_parity_on_the_same_scene_logic") {
  // Same logic in Luau, in JS, and mixed (box in JS, chaos in Luau): identical worlds.
  ProjectCopy luau({{"scripts/chaos.luau", kChaosLuau}}, {{4, "scripts/chaos.luau"}, {5, "scripts/chaos.luau"}});
  ProjectCopy js({{"scripts/chaos.js", kChaosJs}}, {{3, "scripts/box.js"}, {4, "scripts/chaos.js"}, {5, "scripts/chaos.js"}});
  ProjectCopy mixed({{"scripts/chaos.luau", kChaosLuau}, {"scripts/chaos.js", kChaosJs}},
                    {{3, "scripts/box.js"}, {4, "scripts/chaos.luau"}, {5, "scripts/chaos.js"}});
  std::uint64_t mid_l = 0, mid_j = 0, mid_m = 0;
  const std::uint64_t l = run_world(luau.dir, 10000, 3, &mid_l);
  const std::uint64_t j = run_world(js.dir, 10000, 3, &mid_j);
  const std::uint64_t m = run_world(mixed.dir, 10000, 3, &mid_m);
  std::fprintf(stderr, "js_and_luau_parity = 0x%016llx\n", static_cast<unsigned long long>(l));
  CHECK(mid_l == mid_j);
  CHECK(l == j);
  CHECK(mid_l == mid_m);
  CHECK(l == m);
}

TEST_CASE("template_box_js_behaves_like_box_luau") {
  ProjectCopy p({}, {{3, "scripts/box.js"}});
  World w;
  std::string err;
  REQUIRE_MESSAGE(w.open(p.dir, err), err);
  CHECK(w.scripts().script_count() == 1);
  CHECK(w.scripts().js().script_count() == 1);
  for (int i = 0; i < 120; ++i) w.step();
  CHECK(w.scripts().errors().empty());
  CHECK(w.scene().find(3)->sprite->tint.y < 0.3f);
  bool by_script = false;
  for (const auto& e : w.context().journal->entries())
    if (e.command == "physics.apply_impulse" && e.author == Author::Script && e.ok) by_script = true;
  CHECK(by_script);
}

TEST_CASE("js_script_reloads_when_its_file_changes") {
  ProjectCopy p({{"scripts/name.js", "kinex.scene.set({id: script.Id, name: 'v1'});"}}, {{4, "scripts/name.js"}});
  World w;
  std::string err;
  REQUIRE_MESSAGE(w.open(p.dir, err), err);
  CHECK(w.scene().find(4)->name == "v1");
  std::ofstream(p.dir / "scripts" / "name.js", std::ios::binary) << "kinex.scene.set({id: script.Id, name: 'v2'});";
  for (int i = 0; i < 30; ++i) w.step();  // World re-syncs scripts every 30 steps
  CHECK(w.scene().find(4)->name == "v2");
  // Switching the component from .js to .luau moves the script to the other VM.
  std::ofstream(p.dir / "scripts" / "name.luau", std::ios::binary) << "kinex.scene.set({id = script.Id, name = 'luau'})";
  w.scene().find(4)->script->file = "scripts/name.luau";
  for (int i = 0; i < 30; ++i) w.step();
  CHECK(w.scene().find(4)->name == "luau");
  CHECK(w.scripts().js().script_count() == 0);
  CHECK(w.scripts().luau().script_count() == 2);  // + the template box.luau
}
