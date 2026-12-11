// Luau VM: sandbox, registry-generated API, events. See luau_vm.h.
#include "script/luau_vm.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

#include <lua.h>
#include <luacode.h>
#include <lualib.h>
#include <nlohmann/json.hpp>

#include "commands/registry.h"
#include "commands/schema.h"
#include "core/detmath.h"
#include "core/hash.h"
#include "core/log.h"
#include "core/paths.h"
#include "scene/serialize_json.h"

namespace d3 {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

// Signal objects (Roblox-like :Connect / :Disconnect). _fire calls every handler
// in its own pcall and returns the error messages (or nil).
constexpr const char* kPrelude = R"LUA(
local Signal = {}
Signal.__index = Signal
local function new()
  return setmetatable({_h = {}}, Signal)
end
function Signal:Connect(fn)
  if type(fn) ~= "function" then error("Connect expects a function", 2) end
  table.insert(self._h, fn)
  local h = self._h
  return { Disconnect = function()
    local i = table.find(h, fn)
    if i then table.remove(h, i) end
  end }
end
local function fire(sig, ...)
  local errs = nil
  for _, f in table.clone(sig._h) do
    local ok, e = pcall(f, ...)
    if not ok then
      errs = errs or {}
      table.insert(errs, tostring(e))
    end
  end
  return errs
end
Signal.__metatable = "locked"  -- getmetatable() cannot reach the shared methods
table.freeze(Signal)            -- and no script can rewire another script's signals
return new, fire
)LUA";

constexpr int kMaxDepth = 64;
// What one table passed to a command may weigh (script_common.h).
constexpr std::size_t kMaxJsonNodes = kMaxScriptJsonNodes;
constexpr std::size_t kMaxJsonBytes = kMaxScriptJsonBytes;
constexpr std::size_t kMaxErrorBytes = ScriptErrorLog::kMaxErrorBytes;

struct JsonBudget {
  std::size_t nodes = kMaxJsonNodes;
  std::size_t bytes = kMaxJsonBytes;
};

}  // namespace

struct LuauVM::Impl {
  LuauVM* vm = nullptr;
  Context* ctx = nullptr;
  fs::path root;
  int api_ref = 0, signal_new_ref = 0, signal_fire_ref = 0, modules_ref = 0;
  bool deadline_active = false;
  bool tripped = false;
  std::chrono::steady_clock::time_point deadline{};
  unsigned ticks = 0;
  // Heap accounting for the allocator (cap on what scripts can take).
  std::size_t mem_used = 0;
  std::size_t mem_limit = LuauVM::kDefaultMemoryLimit;
  std::set<std::string> allowed_effects = default_script_effects();
  // Required module files (project-relative name -> content hash when loaded).
  std::map<std::string, std::uint64_t> module_hashes;
  // Outer limit for a whole batch of steps (LuauVM::set_deadline).
  bool hard_deadline_active = false;
  std::chrono::steady_clock::time_point hard_deadline{};
  std::uint64_t budget_trips = 0;

  void arm(double ms) {
    deadline_active = true;
    tripped = false;
    deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(static_cast<long long>(ms * 1000.0));
    if (hard_deadline_active && hard_deadline < deadline) deadline = hard_deadline;
  }
  void disarm() {
    deadline_active = false;
    tripped = false;
  }
};

namespace {

LuauVM::Impl* impl_of(lua_State* L) { return static_cast<LuauVM::Impl*>(lua_callbacks(L)->userdata); }

// Capped allocator: growing past mem_limit fails, which Luau raises as a
// "not enough memory" error in the script instead of exhausting the machine.
void* capped_alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
  auto* im = static_cast<LuauVM::Impl*>(ud);
  const std::size_t old = ptr ? osize : 0;
  if (nsize == 0) {
    std::free(ptr);
    im->mem_used -= old;
    return nullptr;
  }
  if (nsize > old && (nsize - old > im->mem_limit || im->mem_used + (nsize - old) > im->mem_limit)) return nullptr;
  void* p = std::realloc(ptr, nsize);
  if (!p) return nullptr;
  im->mem_used = im->mem_used - old + nsize;
  return p;
}

void interrupt_cb(lua_State* L, int gc) {
  if (gc >= 0) return;
  LuauVM::Impl* im = impl_of(L);
  if (!im || !im->deadline_active) return;
  // Once tripped, every safepoint raises, so pcall inside a loop cannot swallow it forever.
  if (!im->tripped) {
    if ((++im->ticks & 255u) != 0) return;
    if (std::chrono::steady_clock::now() <= im->deadline) return;
    im->tripped = true;
    ++im->budget_trips;
  }
  luaL_errorL(L, "script exceeded the time budget");
}

// ---- Lua <-> JSON ----------------------------------------------------------

bool to_json(lua_State* L, int idx, json& out, std::string& err, int depth, JsonBudget& budget) {
  if (depth > kMaxDepth) {
    err = "table nesting too deep (or cyclic)";
    return false;
  }
  auto too_big = [&err] {
    err = "table is too large for a command (limit " + std::to_string(kMaxJsonNodes) + " values, " +
          std::to_string(kMaxJsonBytes >> 20) + " MB of text)";
    return false;
  };
  if (budget.nodes == 0) return too_big();
  --budget.nodes;
  idx = lua_absindex(L, idx);
  switch (lua_type(L, idx)) {
    case LUA_TNIL: out = nullptr; return true;
    case LUA_TBOOLEAN: out = lua_toboolean(L, idx) != 0; return true;
    case LUA_TNUMBER: {
      const double d = lua_tonumber(L, idx);
      if (std::isfinite(d) && std::floor(d) == d && std::fabs(d) < 9007199254740992.0)
        out = static_cast<std::int64_t>(d);
      else
        out = d;
      return true;
    }
    case LUA_TSTRING: {
      size_t n = 0;
      const char* s = lua_tolstring(L, idx, &n);
      if (n > budget.bytes) return too_big();
      budget.bytes -= n;
      out = std::string(s, n);
      return true;
    }
    case LUA_TTABLE: {
      const int n = lua_objlen(L, idx);
      // Array if the keys are exactly 1..n.
      bool is_array = n > 0;
      if (is_array) {
        int count = 0;
        lua_pushnil(L);
        while (lua_next(L, idx) != 0) {
          ++count;
          if (lua_type(L, -2) != LUA_TNUMBER) is_array = false;
          lua_pop(L, 1);
          if (static_cast<std::size_t>(count) > budget.nodes) {  // checked before anything is copied
            lua_pop(L, 1);
            return too_big();
          }
        }
        if (count != n) is_array = false;
      }
      if (is_array) {
        out = json::array();
        for (int i = 1; i <= n; ++i) {
          lua_rawgeti(L, idx, i);
          json v;
          const bool ok = to_json(L, -1, v, err, depth + 1, budget);
          lua_pop(L, 1);
          if (!ok) return false;
          out.push_back(std::move(v));
        }
        return true;
      }
      out = json::object();
      lua_pushnil(L);
      while (lua_next(L, idx) != 0) {
        std::string key;
        if (lua_type(L, -2) == LUA_TSTRING) {
          size_t kn = 0;
          const char* ks = lua_tolstring(L, -2, &kn);
          if (kn > budget.bytes) {
            lua_pop(L, 2);
            return too_big();
          }
          budget.bytes -= kn;
          key.assign(ks, kn);
        } else if (lua_type(L, -2) == LUA_TNUMBER) {
          json k;
          JsonBudget kb;
          to_json(L, -2, k, err, depth + 1, kb);
          key = k.dump();
        } else {
          lua_pop(L, 2);
          err = "table keys must be strings or numbers";
          return false;
        }
        json v;
        if (!to_json(L, -1, v, err, depth + 1, budget)) {
          lua_pop(L, 2);
          return false;
        }
        out[key] = std::move(v);
        lua_pop(L, 1);
      }
      return true;
    }
    default:
      err = std::string("cannot pass a ") + luaL_typename(L, idx) + " to a command";
      return false;
  }
}

void push_json(lua_State* L, const json& j, int depth = 0) {
  lua_checkstack(L, 4);
  if (depth > kMaxDepth) {
    lua_pushnil(L);
    return;
  }
  switch (j.type()) {
    case json::value_t::null: lua_pushnil(L); break;
    case json::value_t::boolean: lua_pushboolean(L, j.get<bool>()); break;
    case json::value_t::number_integer:
    case json::value_t::number_unsigned:
    case json::value_t::number_float: lua_pushnumber(L, j.get<double>()); break;
    case json::value_t::string: {
      const auto& s = j.get_ref<const std::string&>();
      lua_pushlstring(L, s.data(), s.size());
      break;
    }
    case json::value_t::array: {
      lua_createtable(L, static_cast<int>(j.size()), 0);
      int i = 1;
      for (const auto& v : j) {
        push_json(L, v, depth + 1);
        lua_rawseti(L, -2, i++);
      }
      break;
    }
    case json::value_t::object: {
      lua_createtable(L, 0, static_cast<int>(j.size()));
      for (const auto& [k, v] : j.items()) {
        push_json(L, v, depth + 1);
        lua_setfield(L, -2, k.c_str());
      }
      break;
    }
    default: lua_pushnil(L); break;
  }
}

// ---- API functions -----------------------------------------------------------

int do_call(lua_State* L, const std::string& name, int params_idx) {
  LuauVM::Impl* im = impl_of(L);
  std::string err;
  json params = json::object();
  if (!lua_isnoneornil(L, params_idx)) {
    if (!lua_istable(L, params_idx)) luaL_errorL(L, "kinex.call(%s): params must be a table", name.c_str());
    JsonBudget budget;
    if (!to_json(L, params_idx, params, err, 0, budget)) luaL_errorL(L, "kinex.call(%s): %s", name.c_str(), err.c_str());
  }
  if (!im->ctx || !im->ctx->registry) luaL_errorL(L, "NoSession: scripts are not bound to an engine session");
  const Result r = script_call(*im->ctx, name, params, im->allowed_effects);
  if (!r.ok) {
    const std::string msg = r.error_code + ": " + r.error_text;
    luaL_errorL(L, "%s", msg.c_str());
  }
  push_json(L, r.value);
  return 1;
}

int l_call(lua_State* L) {
  const std::string name = luaL_checkstring(L, 1);
  return do_call(L, name, 2);
}

int l_call_named(lua_State* L) {
  const std::string name = lua_tostring(L, lua_upvalueindex(1));
  return do_call(L, name, 1);
}

int l_commands(lua_State* L) {
  LuauVM::Impl* im = impl_of(L);
  lua_newtable(L);
  if (!im->ctx || !im->ctx->registry) return 1;
  int i = 1;
  for (const CommandDesc* c : im->ctx->registry->list()) {
    lua_pushstring(L, c->name.c_str());
    lua_rawseti(L, -2, i++);
  }
  return 1;
}

int l_print(lua_State* L) {
  const int n = lua_gettop(L);
  std::string line;
  for (int i = 1; i <= n; ++i) {
    size_t len = 0;
    const char* s = luaL_tolstring(L, i, &len);
    if (i > 1) line += '\t';
    if (line.size() <= kMaxPrintBytes) line.append(s, std::min<size_t>(len, kMaxPrintBytes + 1 - line.size()));
    lua_pop(L, 1);
  }
  Log::info("[script] {}", line);
  return 0;
}

bool read_file(const fs::path& p, std::string& out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

std::string rel_name(const fs::path& root, const fs::path& p) {
  std::error_code ec;
  fs::path r = fs::relative(p, root, ec);
  const std::u8string s = (ec || r.empty() ? p : r).generic_u8string();
  return std::string(s.begin(), s.end());
}

// Compiles and loads source as a function on top of T (env = T's globals).
bool load_chunk(lua_State* T, const std::string& chunk, const std::string& source, std::string& err) {
  lua_CompileOptions opts{};
  opts.optimizationLevel = 1;
  opts.debugLevel = 1;
  // `math` is not treated as the built-in library: no fastcalls and no compile-time
  // folding of math.sin & co, so the deterministic functions installed below are
  // the ones that run (install_deterministic_math).
  static const char* const kMutableGlobals[] = {"math", nullptr};
  opts.mutableGlobals = kMutableGlobals;
  size_t size = 0;
  char* bc = luau_compile(source.data(), source.size(), &opts, &size);
  if (!bc) {
    err = "compiler failed";
    return false;
  }
  const std::string name = "@" + chunk;
  const int rc = luau_load(T, name.c_str(), bc, size, 0);
  std::free(bc);
  if (rc != 0) {
    err = lua_tostring(T, -1) ? lua_tostring(T, -1) : "load failed";
    lua_pop(T, 1);
    return false;
  }
  return true;
}

void set_kinex_env(lua_State* L, LuauVM::Impl* im, lua_State* T, bool with_events) {
  // kinex = setmetatable({Heartbeat = Signal, <other Global events>}, {__index = api}); in T's globals.
  lua_newtable(T);
  if (with_events) {
    for (const ScriptEventDesc& ev : script_events()) {
      if (ev.scope != ScriptEventDesc::Scope::Global) continue;
      lua_getref(T, im->signal_new_ref);
      lua_call(T, 0, 1);
      lua_setfield(T, -2, ev.name.c_str());
    }
  }
  lua_newtable(T);
  lua_getref(T, im->api_ref);
  lua_setfield(T, -2, "__index");
  lua_setreadonly(T, -1, true);
  lua_setmetatable(T, -2);
  lua_setfield(T, LUA_GLOBALSINDEX, "kinex");
  (void)L;
}

int l_require(lua_State* L) {
  LuauVM::Impl* im = impl_of(L);
  std::string path = luaL_checkstring(L, 1);
  if (im->root.empty()) luaL_errorL(L, "require is disabled (no project folder)");
  if (fs::path(path).extension().empty()) path += ".luau";
  if (fs::path(path).extension() != ".luau" && fs::path(path).extension() != ".lua")
    luaL_errorL(L, "require: only .luau/.lua files can be required");
  fs::path full;
  std::string err;
  if (!resolve_inside(im->root, path, full, err)) {
    const std::string msg = "require: " + err;
    luaL_errorL(L, "%s", msg.c_str());
  }
  const std::string key = rel_name(im->root, full);
  lua_getref(L, im->modules_ref);
  lua_getfield(L, -1, key.c_str());
  if (!lua_isnil(L, -1)) {
    if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) luaL_errorL(L, "require: cyclic require of %s", key.c_str());
    lua_remove(L, -2);
    return 1;
  }
  lua_pop(L, 1);
  lua_pushboolean(L, 0);  // loading marker
  lua_setfield(L, -2, key.c_str());
  const int modules_top = lua_gettop(L);  // modules table
  auto fail = [&](const std::string& msg) {
    lua_pushnil(L);  // forget the loading marker so a later require can retry
    lua_setfield(L, modules_top, key.c_str());
    luaL_errorL(L, "%s", msg.c_str());
  };
  std::string src;
  if (!read_file(full, src)) fail("require: cannot read " + key);
  im->module_hashes[key] = hash64(src);
  // The module's globals must come from the VM's shared environment, not from the script
  // that happened to require it first (it would see that script's `script`, and every
  // later requirer would share it): make its thread from the main state.
  lua_State* main = lua_mainthread(L);
  lua_State* T = lua_newthread(main);
  lua_xmove(main, L, 1);  // keep the thread alive on our stack
  luaL_sandboxthread(T);
  set_kinex_env(L, im, T, false);
  if (!load_chunk(T, key, src, err)) fail(err);
  lua_xmove(T, L, 1);  // function -> L
  if (lua_pcall(L, 0, 1, 0) != 0) {
    std::string msg = lua_tostring(L, -1) ? lua_tostring(L, -1) : "error in required module";
    lua_pop(L, 1);
    fail(msg);
  }
  // stack: modules, thread, result
  lua_pushvalue(L, -1);
  lua_setfield(L, modules_top, key.c_str());
  return 1;
}

// ---- deterministic math ------------------------------------------------------
// The system libm differs between platforms (Windows, Android); these replace
// the transcendental functions of `math` with d3::detmath (same bits everywhere).

double det_sinh(double x) {
  if (std::fabs(x) < 0.125) {  // series: exp(x) - exp(-x) would cancel
    const double z = x * x;
    return x * (1.0 + z / 6.0 * (1.0 + z / 20.0 * (1.0 + z / 42.0 * (1.0 + z / 72.0))));
  }
  return 0.5 * detmath::exp(x) - 0.5 * detmath::exp(-x);
}
double det_cosh(double x) { return 0.5 * detmath::exp(x) + 0.5 * detmath::exp(-x); }
double det_tanh(double x) {
  if (std::isnan(x)) return x;
  if (std::fabs(x) > 20.0) return x > 0 ? 1.0 : -1.0;
  return det_sinh(x) / det_cosh(x);
}

template <double (*F)(double)>
int l_math1(lua_State* L) {
  lua_pushnumber(L, F(luaL_checknumber(L, 1)));
  return 1;
}
template <double (*F)(double, double)>
int l_math2(lua_State* L) {
  lua_pushnumber(L, F(luaL_checknumber(L, 1), luaL_checknumber(L, 2)));
  return 1;
}
int l_math_log(lua_State* L) {  // math.log(x [, base])
  const double x = luaL_checknumber(L, 1);
  double r = 0.0;
  if (lua_isnoneornil(L, 2)) {
    r = detmath::log(x);
  } else {
    const double base = luaL_checknumber(L, 2);
    if (base == 2.0) r = detmath::log2(x);
    else if (base == 10.0) r = detmath::log10(x);
    else r = detmath::log(x) / detmath::log(base);
  }
  lua_pushnumber(L, r);
  return 1;
}

void install_deterministic_math(lua_State* L) {
  lua_getglobal(L, "math");
  if (!lua_istable(L, -1)) {
    lua_pop(L, 1);
    return;
  }
  const struct {
    const char* name;
    lua_CFunction fn;
  } fns[] = {{"sin", l_math1<detmath::sin>},     {"cos", l_math1<detmath::cos>},   {"tan", l_math1<detmath::tan>},
             {"asin", l_math1<detmath::asin>},   {"acos", l_math1<detmath::acos>}, {"atan", l_math1<detmath::atan>},
             {"atan2", l_math2<detmath::atan2>}, {"exp", l_math1<detmath::exp>},   {"log10", l_math1<detmath::log10>},
             {"pow", l_math2<detmath::pow>},     {"sqrt", l_math1<detmath::sqrt>}, {"sinh", l_math1<det_sinh>},
             {"cosh", l_math1<det_cosh>},        {"tanh", l_math1<det_tanh>},      {"log", l_math_log}};
  for (const auto& f : fns) {
    lua_pushcfunction(L, f.fn, f.name);
    lua_setfield(L, -2, f.name);
  }
  lua_pop(L, 1);
}

}  // namespace

LuauVM::LuauVM() : impl_(std::make_unique<Impl>()) {
  impl_->vm = this;
  L_ = lua_newstate(capped_alloc, impl_.get());
  lua_callbacks(L_)->userdata = impl_.get();
  lua_callbacks(L_)->interrupt = interrupt_cb;
  luaL_openlibs(L_);
  install_deterministic_math(L_);
  seed_random(1);  // luaopen_math seeds from time(), clock() and an address: not deterministic
  // Remove everything that reaches outside the sandbox or breaks it.
  for (const char* g : {"os", "io", "debug", "getfenv", "setfenv", "loadstring", "dofile", "load", "loadfile",
                        "require", "collectgarbage", "newproxy"}) {
    lua_pushnil(L_);
    lua_setglobal(L_, g);
  }
  lua_pushcfunction(L_, l_print, "print");
  lua_setglobal(L_, "print");
  lua_pushcfunction(L_, l_require, "require");
  lua_setglobal(L_, "require");

  std::string err;
  if (!load_chunk(L_, "kinex/prelude", kPrelude, err)) {
    Log::error("luau prelude: {}", err);
  } else if (lua_pcall(L_, 0, 2, 0) != 0) {
    Log::error("luau prelude: {}", lua_tostring(L_, -1));
    lua_pop(L_, 1);
  } else {
    impl_->signal_fire_ref = lua_ref(L_, -1);
    impl_->signal_new_ref = lua_ref(L_, -2);
    lua_pop(L_, 2);
  }
  lua_newtable(L_);
  impl_->modules_ref = lua_ref(L_, -1);
  lua_pop(L_, 1);
  lua_newtable(L_);  // empty api until bind()
  impl_->api_ref = lua_ref(L_, -1);
  lua_pop(L_, 1);
  luaL_sandbox(L_);
}

void LuauVM::seed_random(std::uint64_t seed) {
  lua_getglobal(L_, "math");
  if (lua_istable(L_, -1)) {
    lua_getfield(L_, -1, "randomseed");
    lua_pushinteger(L_, static_cast<int>(seed % 2147483647u));
    if (lua_pcall(L_, 1, 0, 0) != 0) {
      Log::error("luau: math.randomseed failed: {}", lua_tostring(L_, -1) ? lua_tostring(L_, -1) : "?");
      lua_pop(L_, 1);
    }
  }
  lua_pop(L_, 1);
}

LuauVM::~LuauVM() {
  if (L_) lua_close(L_);
}

void LuauVM::bind(Context* ctx, fs::path project_root) {
  impl_->ctx = ctx;
  impl_->root = std::move(project_root);
  // Build the API table from the registry: kinex.call, kinex.commands, kinex.<group>.<action>.
  lua_newtable(L_);
  lua_pushcfunction(L_, l_call, "kinex.call");
  lua_setfield(L_, -2, "call");
  lua_pushcfunction(L_, l_commands, "kinex.commands");
  lua_setfield(L_, -2, "commands");
  if (ctx && ctx->registry) {
    for (const CommandDesc* c : ctx->registry->list()) {
      const auto dot = c->name.find('.');
      if (dot == std::string::npos) continue;
      const std::string group = c->name.substr(0, dot), action = c->name.substr(dot + 1);
      if (group == "call" || group == "commands" || group == "Heartbeat" || group == "SoundEnded") continue;
      lua_getfield(L_, -1, group.c_str());
      if (lua_isnil(L_, -1)) {
        lua_pop(L_, 1);
        lua_newtable(L_);
        lua_pushvalue(L_, -1);
        lua_setfield(L_, -3, group.c_str());
      }
      lua_pushstring(L_, c->name.c_str());
      lua_pushcclosure(L_, l_call_named, c->name.c_str(), 1);
      lua_setfield(L_, -2, action.c_str());
      lua_pop(L_, 1);
    }
  }
  // Freeze the API table and its group tables.
  lua_pushnil(L_);
  while (lua_next(L_, -2) != 0) {
    if (lua_istable(L_, -1)) lua_setreadonly(L_, -1, true);
    lua_pop(L_, 1);
  }
  lua_setreadonly(L_, -1, true);
  lua_unref(L_, impl_->api_ref);
  impl_->api_ref = lua_ref(L_, -1);
  lua_pop(L_, 1);
}

void LuauVM::set_memory_limit_bytes(std::size_t bytes) { impl_->mem_limit = bytes; }
std::size_t LuauVM::memory_used_bytes() const { return impl_->mem_used; }
void LuauVM::set_allowed_effects(std::set<std::string> effects) { impl_->allowed_effects = std::move(effects); }

void LuauVM::report(const ScriptInst* inst, const std::string& raw_in) {
  const std::string raw = raw_in.substr(0, kMaxErrorBytes + 600);
  ScriptError e;
  if (inst) {
    e.entity = inst->entity;
    e.entity_name = inst->name;
    e.file = inst->file;
  }
  if (!split_file_line(raw, e.file, e.line, e.message)) e.message = raw;
  if (raw_in.size() > raw.size()) e.message += " ...[truncated]";
  errlog_->add(std::move(e));
}

bool LuauVM::run_chunk(ScriptInst& inst, const std::string& chunk_name, const std::string& source) {
  lua_State* T = lua_newthread(L_);  // on L_'s stack
  luaL_sandboxthread(T);
  // script = {Id, Name, File, Touched}
  lua_newtable(T);
  lua_pushnumber(T, static_cast<double>(inst.entity));
  lua_setfield(T, -2, "Id");
  lua_pushstring(T, inst.name.c_str());
  lua_setfield(T, -2, "Name");
  lua_pushstring(T, inst.file.c_str());
  lua_setfield(T, -2, "File");
  for (const ScriptEventDesc& ev : script_events()) {  // Entity events: script.<Name>
    if (ev.scope != ScriptEventDesc::Scope::Entity) continue;
    lua_getref(T, impl_->signal_new_ref);
    lua_call(T, 0, 1);
    inst.signals.emplace_back(ev.name, lua_ref(T, -1));
    lua_setfield(T, -2, ev.name.c_str());
  }
  lua_setreadonly(T, -1, true);
  lua_setfield(T, LUA_GLOBALSINDEX, "script");
  set_kinex_env(L_, impl_.get(), T, true);
  lua_getfield(T, LUA_GLOBALSINDEX, "kinex");
  for (const ScriptEventDesc& ev : script_events()) {  // Global events: kinex.<Name>
    if (ev.scope != ScriptEventDesc::Scope::Global) continue;
    lua_rawgetfield(T, -1, ev.name.c_str());
    inst.signals.emplace_back(ev.name, lua_ref(T, -1));
    lua_pop(T, 1);
  }
  lua_pop(T, 1);
  lua_pushvalue(T, LUA_GLOBALSINDEX);
  inst.env_ref = lua_ref(T, -1);
  lua_pop(T, 1);

  std::string err;
  bool ok = load_chunk(T, chunk_name, source, err);
  if (!ok) {
    report(&inst, err);
  } else {
    impl_->arm(budget_ms_);
    if (lua_pcall(T, 0, 0, 0) != 0) {
      report(&inst, lua_tostring(T, -1) ? lua_tostring(T, -1) : "error");
      lua_pop(T, 1);
      ok = false;
    }
    impl_->disarm();
  }
  lua_pop(L_, 1);  // thread (kept alive by the env/handler refs)
  return ok;
}

bool LuauVM::load_script(EntityId entity, const std::string& entity_name, const std::string& file) {
  ScriptInst inst;
  inst.entity = entity;
  inst.name = entity_name;
  inst.file = file;
  fs::path full;
  std::string err;
  if (impl_->root.empty() || !resolve_inside(impl_->root, file, full, err)) {
    report(&inst, err.empty() ? "no project folder" : err);
    return false;
  }
  std::string src;
  if (!read_file(full, src)) {
    report(&inst, "cannot read script file");
    return false;
  }
  const std::string chunk = rel_name(impl_->root, full);
  inst.file = chunk;
  const bool ok = run_chunk(inst, chunk, src);
  add_instance(std::move(inst));  // handlers connected before an error still count
  return ok;
}

bool LuauVM::run_string(EntityId entity, const std::string& entity_name, const std::string& chunk_name,
                        const std::string& source) {
  ScriptInst inst;
  inst.entity = entity;
  inst.name = entity_name;
  inst.file = chunk_name;
  const bool ok = run_chunk(inst, chunk_name, source);
  add_instance(std::move(inst));
  return ok;
}

void LuauVM::add_instance(ScriptInst inst) {
  // Entity id order (stable for several scripts of one entity), whatever the load order.
  auto at = std::upper_bound(scripts_.begin(), scripts_.end(), inst.entity,
                             [](EntityId id, const ScriptInst& s) { return id < s.entity; });
  scripts_.insert(at, std::move(inst));
}

std::size_t LuauVM::unload_script(EntityId entity) {
  std::size_t removed = 0;
  for (auto it = scripts_.begin(); it != scripts_.end();) {
    if (it->entity != entity) {
      ++it;
      continue;
    }
    // Dropping the references lets the GC collect the script's environment and handlers.
    if (it->env_ref) lua_unref(L_, it->env_ref);
    for (const auto& sig : it->signals) lua_unref(L_, sig.second);
    it = scripts_.erase(it);
    ++removed;
  }
  return removed;
}

bool LuauVM::has_script(EntityId entity) const {
  return std::any_of(scripts_.begin(), scripts_.end(), [&](const ScriptInst& s) { return s.entity == entity; });
}

bool LuauVM::modules_changed() const {
  for (const auto& [key, hash] : impl_->module_hashes) {
    fs::path full;
    std::string err, src;
    if (!resolve_inside(impl_->root, key, full, err) || !read_file(full, src) || hash64(src) != hash) return true;
  }
  return false;
}

void LuauVM::clear_modules() {
  lua_unref(L_, impl_->modules_ref);
  lua_newtable(L_);
  impl_->modules_ref = lua_ref(L_, -1);
  lua_pop(L_, 1);
  impl_->module_hashes.clear();
}

std::uint64_t LuauVM::budget_trips() const { return impl_->budget_trips; }

void LuauVM::set_deadline_in_ms(double ms) {
  if (ms < 0.0) {
    impl_->hard_deadline_active = false;
    return;
  }
  impl_->hard_deadline_active = true;
  impl_->hard_deadline =
      std::chrono::steady_clock::now() + std::chrono::microseconds(static_cast<long long>(ms * 1000.0));
}

void LuauVM::fire(const ScriptInst& inst, const ScriptEvent& ev) {
  int signal_ref = 0;
  for (const auto& sig : inst.signals)
    if (sig.first == ev.name) signal_ref = sig.second;
  if (!signal_ref) return;
  lua_getref(L_, impl_->signal_fire_ref);
  lua_getref(L_, signal_ref);
  int nargs = 1;
  if (ev.args.is_array()) {
    for (const json& a : ev.args) {
      push_json(L_, a);
      ++nargs;
    }
  }
  impl_->arm(budget_ms_);
  const int rc = lua_pcall(L_, nargs, 1, 0);
  impl_->disarm();
  if (rc != 0) {
    report(&inst, lua_tostring(L_, -1) ? lua_tostring(L_, -1) : "error");
    lua_pop(L_, 1);
    return;
  }
  if (lua_istable(L_, -1)) {
    const int n = lua_objlen(L_, -1);
    for (int i = 1; i <= n; ++i) {
      lua_rawgeti(L_, -1, i);
      report(&inst, lua_tostring(L_, -1) ? lua_tostring(L_, -1) : "error");
      lua_pop(L_, 1);
    }
  }
  lua_pop(L_, 1);
}

void LuauVM::emit_for(EntityId entity, const ScriptEvent& ev) {
  const ScriptEventDesc* d = find_script_event(ev.name);
  if (!d) return;
  if (d->scope == ScriptEventDesc::Scope::Entity && ev.target != entity) return;
  auto first = std::lower_bound(scripts_.begin(), scripts_.end(), entity,
                                [](const ScriptInst& s, EntityId id) { return s.entity < id; });
  for (std::size_t i = static_cast<std::size_t>(first - scripts_.begin());
       i < scripts_.size() && scripts_[i].entity == entity; ++i)
    fire(scripts_[i], ev);
}

void LuauVM::emit(const ScriptEvent& ev) {
  const ScriptEventDesc* d = find_script_event(ev.name);
  if (!d) return;
  if (d->scope == ScriptEventDesc::Scope::Entity) {
    emit_for(ev.target, ev);
    return;
  }
  for (std::size_t i = 0; i < scripts_.size(); ++i) fire(scripts_[i], ev);
}

std::vector<EntityId> LuauVM::entities() const {
  std::vector<EntityId> out;
  for (const ScriptInst& s : scripts_)
    if (out.empty() || out.back() != s.entity) out.push_back(s.entity);
  return out;
}

void LuauVM::heartbeat(double dt) { emit(ScriptEvent{"Heartbeat", kNoEntity, json::array({dt})}); }

void LuauVM::touched(EntityId a, EntityId b, bool sensor) {
  // The lower id first, as one pass over the scripts in entity order would.
  const ScriptEvent ea{"Touched", a, json::array({static_cast<std::int64_t>(b), sensor})};
  const ScriptEvent eb{"Touched", b, json::array({static_cast<std::int64_t>(a), sensor})};
  if (a <= b) {
    emit(ea);
    if (a != b) emit(eb);
  } else {
    emit(eb);
    emit(ea);
  }
}

}  // namespace d3
