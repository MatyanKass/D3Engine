// JavaScript VM on QuickJS-ng: sandbox, registry-generated API, events. See js_vm.h.
#include "script/js_vm.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

#include <nlohmann/json.hpp>
#include <quickjs.h>

#include "commands/registry.h"
#include "core/detmath.h"
#include "core/hash.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/rng.h"

namespace d3 {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr const char* kPrelude =
#include "script/js_prelude.inc"
    ;
constexpr const char* kPreludeName = "<kinex>";
constexpr int kMaxJsonDepth = 64;
constexpr int kMaxJobsPerDrain = 1 << 20;
// Jobs of stopped (or unloaded) scripts that one drain still runs. QuickJS has no way
// to cancel queued jobs, and a job chain can survive the interrupt checks (they fall
// on the same call every time), so such chains are throttled instead: a few hundred
// tiny jobs per event, and the interrupt check fails for them whenever it runs.
constexpr int kMaxStoppedJobsPerDrain = 256;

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

std::string ext_of(const std::string& file) {
  const auto dot = file.find_last_of('.');
  const auto slash = file.find_last_of("/\\");
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
  std::string e = file.substr(dot);
  for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return e;
}

// ---- deterministic Math ---------------------------------------------------------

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
double det_log1p(double x) {
  if (std::isnan(x) || x == -1.0 || x < -1.0) return x == -1.0 ? -INFINITY : (std::isnan(x) ? x : NAN);
  const double u = 1.0 + x;
  if (u == 1.0) return x;  // tiny x
  return detmath::log(u) * (x / (u - 1.0));  // corrects the rounding of 1 + x
}
double det_expm1(double x) {
  if (std::isnan(x)) return x;
  if (x > 709.0) return INFINITY;
  if (x < -40.0) return -1.0;
  const double u = detmath::exp(x);
  if (u == 1.0) return x;
  const double um1 = u - 1.0;
  if (um1 == -1.0) return -1.0;
  return um1 * x / detmath::log(u);  // Kahan's trick
}
double det_asinh(double x) {
  if (std::isnan(x) || std::isinf(x) || x == 0.0) return x;
  const double a = std::fabs(x);
  const double r = a > 1e8 ? detmath::log(a) + 0.69314718055994530942 : det_log1p(a + a * a / (1.0 + std::sqrt(1.0 + a * a)));
  return x < 0 ? -r : r;
}
double det_acosh(double x) {
  if (std::isnan(x) || x < 1.0) return NAN;
  if (std::isinf(x)) return x;
  if (x > 1e8) return detmath::log(x) + 0.69314718055994530942;
  const double t = x - 1.0;
  return det_log1p(t + std::sqrt(2.0 * t + t * t));
}
double det_atanh(double x) {
  if (std::isnan(x) || std::fabs(x) > 1.0) return NAN;
  if (x == 1.0) return INFINITY;
  if (x == -1.0) return -INFINITY;
  if (x == 0.0) return x;
  return 0.5 * det_log1p(2.0 * x / (1.0 - x));
}
double det_cbrt(double x) {
  if (std::isnan(x) || std::isinf(x) || x == 0.0) return x;
  const double a = std::fabs(x);
  double y = detmath::pow(a, 1.0 / 3.0);
  y = y - (y * y * y - a) / (3.0 * y * y);  // one Newton step
  return x < 0 ? -y : y;
}
double det_log2(double x) { return detmath::log2(x); }

template <double (*F)(double)>
JSValue js_math1(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  double x = NAN;
  if (argc > 0 && JS_ToFloat64(c, &x, argv[0])) return JS_EXCEPTION;
  return JS_NewFloat64(c, F(x));
}
template <double (*F)(double, double)>
JSValue js_math2(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  double x = NAN, y = NAN;
  if (argc > 0 && JS_ToFloat64(c, &x, argv[0])) return JS_EXCEPTION;
  if (argc > 1 && JS_ToFloat64(c, &y, argv[1])) return JS_EXCEPTION;
  return JS_NewFloat64(c, F(x, y));
}

std::string to_string(JSContext* c, JSValueConst v) {
  size_t n = 0;
  const char* s = JS_ToCStringLen(c, &n, v);
  if (!s) {
    JS_FreeValue(c, JS_GetException(c));
    return "";
  }
  std::string out(s, n);
  JS_FreeCString(c, s);
  return out;
}

std::string prop_string(JSContext* c, JSValueConst obj, const char* name) {
  JSValue v = JS_GetPropertyStr(c, obj, name);
  std::string out = JS_IsUndefined(v) || JS_IsNull(v) ? "" : to_string(c, v);
  JS_FreeValue(c, v);
  return out;
}

// "    at fn (file:line:col)" / "    at file:line:col" -> the first frame outside the prelude.
bool first_script_frame(const std::string& stack, std::string& file, int& line) {
  std::istringstream in(stack);
  std::string l;
  while (std::getline(in, l)) {
    const auto at = l.find("at ");
    if (at == std::string::npos) continue;
    std::string loc = l.substr(at + 3);
    if (!loc.empty() && loc.back() == ')') {
      const auto open = loc.rfind('(');
      if (open == std::string::npos) continue;
      loc = loc.substr(open + 1, loc.size() - open - 2);
    }
    const auto c2 = loc.rfind(':');
    if (c2 == std::string::npos) continue;
    const auto c1 = loc.rfind(':', c2 - 1);
    if (c1 == std::string::npos || c1 == 0) continue;
    const std::string f = loc.substr(0, c1), ln = loc.substr(c1 + 1, c2 - c1 - 1);
    if (f == kPreludeName || f == "<native>" || ln.empty() || ln.size() > 9 ||
        !std::all_of(ln.begin(), ln.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
      continue;
    file = f;
    line = std::stoi(ln);
    return true;
  }
  return false;
}

}  // namespace

bool is_js_script_file(const std::string& file) {
  const std::string e = ext_of(file);
  return e == ".js" || e == ".mjs" || e == ".cjs";
}

// ---- VM state ----------------------------------------------------------------------

struct JsVM::Script {
  EntityId entity = kNoEntity;
  std::string name, file;
  JSContext* jc = nullptr;
  JSValue fire = JS_UNDEFINED;
  std::vector<std::pair<std::string, JSValue>> signals;
  // Its promise jobs ran past the time budget: it gets no more events and its
  // pending jobs are cut at the next interrupt check, until it is reloaded.
  bool stopped = false;
};

struct JsVM::Impl {
  JsVM* vm = nullptr;
  Context* ctx = nullptr;
  fs::path root;
  JSRuntime* rt = nullptr;
  std::set<std::string> allowed_effects = default_script_effects();
  std::map<std::string, std::uint64_t> module_hashes;
  Rng rng{1};
  double sim_time = 0.0;  // seconds
  // Time limits (as LuauVM).
  bool deadline_active = false, tripped = false;
  bool outer_limit = false;  // this call's deadline is the outer one (set_deadline_in_ms), not its own budget
  std::chrono::steady_clock::time_point deadline{};
  bool hard_deadline_active = false;
  std::chrono::steady_clock::time_point hard_deadline{};
  std::uint64_t budget_trips = 0;
  // Rejected promises nobody handled yet (reported after the jobs drain).
  struct Rejection {
    Script* script;
    JSContext* jc;
    JSValue promise, reason;
  };
  std::vector<Rejection> rejections;
  // Stands in for the script of a realm whose script was unloaded.
  Script unloaded;

  void arm(double ms) {
    deadline_active = true;
    tripped = false;
    deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(static_cast<long long>(ms * 1000.0));
    outer_limit = hard_deadline_active && hard_deadline < deadline;
    if (outer_limit) deadline = hard_deadline;
    JS_UpdateStackTop(rt);  // the native stack limit counts from this entry point
  }
  void disarm() {
    deadline_active = false;
    tripped = false;
  }
  bool past_deadline() {
    if (!deadline_active) return false;
    if (tripped) return true;
    if (std::chrono::steady_clock::now() <= deadline) return false;
    tripped = true;
    ++budget_trips;
    return true;
  }

  // "file:line: message" (or just the message) for a thrown value.
  std::string describe(JSContext* jc, JSValueConst exc) {
    std::string msg, file, stack;
    int line = 0;
    if (JS_IsError(exc)) {
      const std::string name = prop_string(jc, exc, "name");
      const std::string message = prop_string(jc, exc, "message");
      msg = name.empty() || name == "Error" ? message : name + ": " + message;
      stack = prop_string(jc, exc, "stack");
    } else {
      msg = to_string(jc, exc);
    }
    if (JS_IsUncatchableError(exc) && tripped) msg = "script exceeded the time budget";
    if (first_script_frame(stack, file, line)) return file + ":" + std::to_string(line) + ": " + msg;
    return msg;
  }

  void report(Script* s, const std::string& raw_in) {
    const std::string raw = raw_in.substr(0, ScriptErrorLog::kMaxErrorBytes + 600);
    ScriptError e;
    if (s) {
      e.entity = s->entity;
      e.entity_name = s->name;
      e.file = s->file;
    }
    if (!split_file_line(raw, e.file, e.line, e.message)) e.message = raw;
    if (raw_in.size() > raw.size()) e.message += " ...[truncated]";
    vm->errlog_->add(std::move(e));
  }

  void report_exception(Script* s, JSContext* jc) {
    JSValue exc = JS_GetException(jc);
    report(s, describe(jc, exc));
    JS_FreeValue(jc, exc);
  }

  // Runs queued promise jobs until none are left or the time limit is hit, then
  // reports the rejections nobody handled.
  void drain(Script* caller) {
    Script* last = caller;
    int stopped_jobs = 0;
    for (int n = 0; JS_IsJobPending(rt); ++n) {
      if (stopped_jobs >= kMaxStoppedJobsPerDrain) break;
      if (n >= kMaxJobsPerDrain || past_deadline()) {
        if (!last || !last->stopped)
          report(last, "promise jobs exceeded the time budget: the script is stopped until it is reloaded");
        if (last) last->stopped = true;
        break;
      }
      JSContext* jc = nullptr;
      const int rc = JS_ExecutePendingJob(rt, &jc);
      auto* s = jc ? static_cast<Script*>(JS_GetContextOpaque(jc)) : nullptr;
      if (s && s->stopped) {
        ++stopped_jobs;
        if (rc < 0) JS_FreeValue(jc, JS_GetException(jc));
        continue;
      }
      if (s) last = s;
      if (rc < 0 && jc) report_exception(s, jc);
    }
    std::vector<Rejection> pending;
    pending.swap(rejections);
    for (Rejection& r : pending) {
      report(r.script, describe(r.jc, r.reason));
      JS_FreeValue(r.jc, r.promise);
      JS_FreeValue(r.jc, r.reason);
      JS_FreeContext(r.jc);
    }
  }
};

namespace {

JsVM::Impl* impl_of(JSContext* jc) { return static_cast<JsVM::Impl*>(JS_GetRuntimeOpaque(JS_GetRuntime(jc))); }
JsVM::Script* script_of(JSContext* jc) { return static_cast<JsVM::Script*>(JS_GetContextOpaque(jc)); }

int interrupt_cb(JSContext* jc, void* opaque) {
  auto* im = static_cast<JsVM::Impl*>(opaque);
  if (const JsVM::Script* s = script_of(jc); s && s->stopped) return 1;
  return im && im->past_deadline() ? 1 : 0;
}

void rejection_cb(JSContext* jc, JSValueConst promise, JSValueConst reason, bool is_handled, void*) {
  JsVM::Impl* im = impl_of(jc);
  if (!im) return;
  if (is_handled) {
    for (auto it = im->rejections.begin(); it != im->rejections.end(); ++it) {
      if (JS_VALUE_GET_PTR(it->promise) != JS_VALUE_GET_PTR(promise)) continue;
      JS_FreeValue(it->jc, it->promise);
      JS_FreeValue(it->jc, it->reason);
      JS_FreeContext(it->jc);
      im->rejections.erase(it);
      return;
    }
    return;
  }
  if (const JsVM::Script* s = script_of(jc); s && s->stopped) return;
  if (im->rejections.size() >= 256) return;
  im->rejections.push_back({script_of(jc), JS_DupContext(jc), JS_DupValue(jc, promise), JS_DupValue(jc, reason)});
}

JSValue throw_code(JSContext* jc, const std::string& code, const std::string& text) {
  JSValue err = JS_NewError(jc);
  const std::string msg = code + ": " + text;
  JS_DefinePropertyValueStr(jc, err, "message", JS_NewStringLen(jc, msg.data(), msg.size()),
                            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
  JS_DefinePropertyValueStr(jc, err, "code", JS_NewStringLen(jc, code.data(), code.size()),
                            JS_PROP_WRITABLE | JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE);
  return JS_Throw(jc, err);
}

// N.call(name, paramsJsonText) -> result JSON text; throws Error{code} on failure.
JSValue n_call(JSContext* jc, JSValueConst, int argc, JSValueConst* argv) {
  JsVM::Impl* im = impl_of(jc);
  if (argc < 2) return JS_ThrowTypeError(jc, "kinex.call: missing arguments");
  const std::string name = to_string(jc, argv[0]);
  size_t n = 0;
  const char* text = JS_ToCStringLen(jc, &n, argv[1]);
  if (!text) return JS_EXCEPTION;
  if (n > kMaxScriptJsonBytes) {
    JS_FreeCString(jc, text);
    return JS_ThrowRangeError(jc, "kinex.call(%s): params are too large for a command (limit %u MB of text)",
                              name.c_str(), static_cast<unsigned>(kMaxScriptJsonBytes >> 20));
  }
  // Parse with limits: node count and depth, as the Luau converter.
  std::size_t nodes = 0;
  std::string limit_err;
  json params;
  try {
    params = json::parse(text, text + n, [&](int depth, json::parse_event_t ev, json&) {
      if (ev == json::parse_event_t::value || ev == json::parse_event_t::object_start ||
          ev == json::parse_event_t::array_start) {
        if (++nodes > kMaxScriptJsonNodes) {
          limit_err = "params are too large for a command (limit " + std::to_string(kMaxScriptJsonNodes) + " values)";
          throw std::runtime_error(limit_err);
        }
      }
      if (depth > kMaxJsonDepth) {
        limit_err = "params nesting too deep";
        throw std::runtime_error(limit_err);
      }
      return true;
    });
  } catch (const std::exception& e) {
    JS_FreeCString(jc, text);
    const std::string m = limit_err.empty() ? std::string(e.what()) : limit_err;
    return JS_ThrowTypeError(jc, "kinex.call(%s): %s", name.c_str(), m.c_str());
  }
  JS_FreeCString(jc, text);
  if (!im->ctx || !im->ctx->registry) return throw_code(jc, "NoSession", "scripts are not bound to an engine session");
  const Result r = script_call(*im->ctx, name, params, im->allowed_effects);
  if (!r.ok) return throw_code(jc, r.error_code, r.error_text);
  const std::string out = r.value.dump(-1, ' ', false, json::error_handler_t::replace);
  return JS_NewStringLen(jc, out.data(), out.size());
}

JSValue n_commands(JSContext* jc, JSValueConst, int, JSValueConst*) {
  JsVM::Impl* im = impl_of(jc);
  JSValue arr = JS_NewArray(jc);
  if (!im->ctx || !im->ctx->registry) return arr;
  std::uint32_t i = 0;
  for (const CommandDesc* c : im->ctx->registry->list())
    JS_SetPropertyUint32(jc, arr, i++, JS_NewStringLen(jc, c->name.data(), c->name.size()));
  return arr;
}

JSValue n_events(JSContext* jc, JSValueConst, int, JSValueConst*) {
  JSValue arr = JS_NewArray(jc);
  std::uint32_t i = 0;
  for (const ScriptEventDesc& d : script_events()) {
    JSValue pair = JS_NewArray(jc);
    JS_SetPropertyUint32(jc, pair, 0, JS_NewStringLen(jc, d.name.data(), d.name.size()));
    JS_SetPropertyUint32(jc, pair, 1, JS_NewInt32(jc, d.scope == ScriptEventDesc::Scope::Global ? 0 : 1));
    JS_SetPropertyUint32(jc, arr, i++, pair);
  }
  return arr;
}

JSValue n_print(JSContext* jc, JSValueConst, int argc, JSValueConst* argv) {
  int level = 0;
  if (argc < 2 || JS_ToInt32(jc, &level, argv[0])) return JS_UNDEFINED;
  std::string line = to_string(jc, argv[1]);
  if (line.size() > kMaxPrintBytes) line.resize(kMaxPrintBytes);
  if (level >= 2) Log::error("[script] {}", line);
  else if (level == 1) Log::warn("[script] {}", line);
  else Log::info("[script] {}", line);
  return JS_UNDEFINED;
}

JSValue n_now(JSContext* jc, JSValueConst, int, JSValueConst*) {
  // Whole microseconds, so the value is the same however the seconds were summed.
  return JS_NewFloat64(jc, std::floor(impl_of(jc)->sim_time * 1e6 + 0.5) / 1e3);
}

JSValue n_random(JSContext* jc, JSValueConst, int, JSValueConst*) {
  return JS_NewFloat64(jc, impl_of(jc)->rng.next_double());
}

// Project-relative module key for `spec` required/imported from the file `from`.
bool resolve_module(JsVM::Impl* im, const std::string& from, const std::string& spec, bool esm, std::string& key,
                    std::string& err) {
  if (im->root.empty()) {
    err = "modules are disabled (no project folder)";
    return false;
  }
  if (spec.empty() || spec.size() > 1024) {
    err = "bad module name";
    return false;
  }
  std::string path = spec;
  if (spec.rfind("./", 0) == 0 || spec.rfind("../", 0) == 0) {
    const auto slash = from.find_last_of('/');
    path = (slash == std::string::npos ? std::string() : from.substr(0, slash + 1)) + spec;
  }
  std::string e = ext_of(path);
  if (e.empty()) {
    path += esm ? ".mjs" : ".js";
    e = ext_of(path);
    // "./util" from an ES module may also be util.js.
    fs::path probe;
    std::string perr;
    std::error_code ec;
    if (esm && resolve_inside(im->root, path, probe, perr) && !fs::exists(probe, ec)) {
      path.resize(path.size() - 4);
      path += ".js";
      e = ".js";
    }
  }
  if (e != ".js" && e != ".mjs" && e != ".cjs") {
    err = "only .js/.mjs/.cjs files can be loaded as modules";
    return false;
  }
  fs::path full;
  if (!resolve_inside(im->root, path, full, err)) return false;
  key = rel_name(im->root, full);
  return true;
}

bool read_module(JsVM::Impl* im, const std::string& key, std::string& src, std::string& err) {
  fs::path full;
  if (!resolve_inside(im->root, key, full, err)) return false;
  if (!read_file(full, src)) {
    err = "cannot read " + key;
    return false;
  }
  im->module_hashes[key] = hash64(src);
  return true;
}

JSValue n_resolve(JSContext* jc, JSValueConst, int argc, JSValueConst* argv) {
  if (argc < 2) return JS_ThrowTypeError(jc, "require: missing argument");
  std::string key, err;
  if (!resolve_module(impl_of(jc), to_string(jc, argv[0]), to_string(jc, argv[1]), false, key, err))
    return JS_ThrowReferenceError(jc, "require: %s", err.c_str());
  return JS_NewStringLen(jc, key.data(), key.size());
}

JSValue n_compile(JSContext* jc, JSValueConst, int argc, JSValueConst* argv) {
  if (argc < 1) return JS_ThrowTypeError(jc, "require: missing argument");
  const std::string key = to_string(jc, argv[0]);
  std::string src, err;
  if (!read_module(impl_of(jc), key, src, err)) return JS_ThrowReferenceError(jc, "require: %s", err.c_str());
  // Same first line as the file: line numbers in errors stay right.
  const std::string wrapped = "(function (exports, require, module, __filename, __dirname) {" + src + "\n})";
  return JS_Eval(jc, wrapped.c_str(), wrapped.size(), key.c_str(), JS_EVAL_TYPE_GLOBAL);
}

char* module_normalize(JSContext* jc, const char* base, const char* name, void*) {
  std::string key, err;
  if (!resolve_module(impl_of(jc), base ? base : "", name ? name : "", true, key, err)) {
    JS_ThrowReferenceError(jc, "import '%s': %s", name ? name : "", err.c_str());
    return nullptr;
  }
  char* out = static_cast<char*>(js_malloc(jc, key.size() + 1));
  if (!out) return nullptr;
  std::memcpy(out, key.c_str(), key.size() + 1);
  return out;
}

JSModuleDef* module_loader(JSContext* jc, const char* name, void*) {
  std::string src, err;
  if (!read_module(impl_of(jc), name, src, err)) {
    JS_ThrowReferenceError(jc, "import: %s", err.c_str());
    return nullptr;
  }
  JSValue m = JS_Eval(jc, src.c_str(), src.size(), name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
  if (JS_IsException(m)) return nullptr;
  auto* def = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(m));
  JS_FreeValue(jc, m);
  return def;
}

void set_fn(JSContext* jc, JSValueConst obj, const char* name, JSCFunction* fn, int len) {
  JS_SetPropertyStr(jc, obj, name, JS_NewCFunction(jc, fn, name, len));
}

}  // namespace

// ---- JsVM -----------------------------------------------------------------------

JsVM::JsVM() : impl_(std::make_unique<Impl>()) {
  impl_->vm = this;
  impl_->unloaded.stopped = true;
  impl_->unloaded.name = "unloaded script";
  impl_->rt = JS_NewRuntime();
  JS_SetRuntimeOpaque(impl_->rt, impl_.get());
  JS_SetMemoryLimit(impl_->rt, kDefaultMemoryLimit);
  JS_SetMaxStackSize(impl_->rt, kMaxStackBytes);
  JS_SetInterruptHandler(impl_->rt, interrupt_cb, impl_.get());
  JS_SetHostPromiseRejectionTracker(impl_->rt, rejection_cb, nullptr);
  JS_SetModuleLoaderFunc(impl_->rt, module_normalize, module_loader, nullptr);
  JS_SetCanBlock(impl_->rt, false);
}

JsVM::~JsVM() {
  for (auto& s : scripts_) {
    for (auto& [name, v] : s->signals) JS_FreeValue(s->jc, v);
    JS_FreeValue(s->jc, s->fire);
    JS_FreeContext(s->jc);
  }
  scripts_.clear();
  for (auto& r : impl_->rejections) {
    JS_FreeValue(r.jc, r.promise);
    JS_FreeValue(r.jc, r.reason);
    JS_FreeContext(r.jc);
  }
  impl_->rejections.clear();
  JS_RunGC(impl_->rt);
  JS_FreeRuntime(impl_->rt);
}

void JsVM::bind(Context* ctx, fs::path project_root) {
  impl_->ctx = ctx;
  impl_->root = std::move(project_root);
}

void JsVM::set_memory_limit_bytes(std::size_t bytes) { JS_SetMemoryLimit(impl_->rt, bytes); }

std::size_t JsVM::memory_used_bytes() const {
  JSMemoryUsage u{};
  JS_ComputeMemoryUsage(impl_->rt, &u);
  return static_cast<std::size_t>(u.malloc_size);
}

void JsVM::set_allowed_effects(std::set<std::string> effects) { impl_->allowed_effects = std::move(effects); }
void JsVM::seed_random(std::uint64_t seed) { impl_->rng = Rng(seed); }
void JsVM::set_sim_time(double seconds) { impl_->sim_time = seconds; }
double JsVM::sim_time() const { return impl_->sim_time; }
std::uint64_t JsVM::budget_trips() const { return impl_->budget_trips; }

void JsVM::set_deadline_in_ms(double ms) {
  if (ms < 0.0) {
    impl_->hard_deadline_active = false;
    return;
  }
  impl_->hard_deadline_active = true;
  impl_->hard_deadline =
      std::chrono::steady_clock::now() + std::chrono::microseconds(static_cast<long long>(ms * 1000.0));
}

bool JsVM::run_chunk(Script& s, const std::string& chunk_name, const std::string& source) {
  JSRuntime* rt = impl_->rt;
  JSContext* jc = JS_NewContextRaw(rt);
  if (!jc) {
    impl_->report(&s, "cannot create a JavaScript realm (out of memory)");
    return false;
  }
  s.jc = jc;
  JS_SetContextOpaque(jc, &s);
  // Intrinsics: everything ES2023 except WeakRef/FinalizationRegistry (GC timing).
  if (JS_AddIntrinsicBaseObjects(jc) || JS_AddIntrinsicDate(jc) || JS_AddIntrinsicEval(jc) ||
      JS_AddIntrinsicRegExp(jc) || JS_AddIntrinsicJSON(jc) || JS_AddIntrinsicProxy(jc) ||
      JS_AddIntrinsicMapSet(jc) || JS_AddIntrinsicTypedArrays(jc) || JS_AddIntrinsicPromise(jc) ||
      JS_AddIntrinsicBigInt(jc)) {
    impl_->report_exception(&s, jc);
    return false;
  }

  impl_->arm(budget_ms_);
  bool ok = true;
  {
    // Natives for the prelude.
    JSValue N = JS_NewObject(jc);
    set_fn(jc, N, "call", n_call, 2);
    set_fn(jc, N, "commands", n_commands, 0);
    set_fn(jc, N, "events", n_events, 0);
    set_fn(jc, N, "print", n_print, 2);
    set_fn(jc, N, "now", n_now, 0);
    set_fn(jc, N, "resolve", n_resolve, 2);
    set_fn(jc, N, "compile", n_compile, 1);
    JSValue M = JS_NewObject(jc);
    set_fn(jc, M, "random", n_random, 0);
    set_fn(jc, M, "sin", js_math1<detmath::sin>, 1);
    set_fn(jc, M, "cos", js_math1<detmath::cos>, 1);
    set_fn(jc, M, "tan", js_math1<detmath::tan>, 1);
    set_fn(jc, M, "asin", js_math1<detmath::asin>, 1);
    set_fn(jc, M, "acos", js_math1<detmath::acos>, 1);
    set_fn(jc, M, "atan", js_math1<detmath::atan>, 1);
    set_fn(jc, M, "atan2", js_math2<detmath::atan2>, 2);
    set_fn(jc, M, "exp", js_math1<detmath::exp>, 1);
    set_fn(jc, M, "log", js_math1<detmath::log>, 1);
    set_fn(jc, M, "log2", js_math1<det_log2>, 1);
    set_fn(jc, M, "log10", js_math1<detmath::log10>, 1);
    set_fn(jc, M, "pow", js_math2<detmath::pow>, 2);
    set_fn(jc, M, "sqrt", js_math1<detmath::sqrt>, 1);
    set_fn(jc, M, "sinh", js_math1<det_sinh>, 1);
    set_fn(jc, M, "cosh", js_math1<det_cosh>, 1);
    set_fn(jc, M, "tanh", js_math1<det_tanh>, 1);
    set_fn(jc, M, "asinh", js_math1<det_asinh>, 1);
    set_fn(jc, M, "acosh", js_math1<det_acosh>, 1);
    set_fn(jc, M, "atanh", js_math1<det_atanh>, 1);
    set_fn(jc, M, "expm1", js_math1<det_expm1>, 1);
    set_fn(jc, M, "log1p", js_math1<det_log1p>, 1);
    set_fn(jc, M, "cbrt", js_math1<det_cbrt>, 1);
    JS_SetPropertyStr(jc, N, "math", M);
    JSValue info = JS_NewObject(jc);
    JS_SetPropertyStr(jc, info, "id", JS_NewFloat64(jc, static_cast<double>(s.entity)));
    JS_SetPropertyStr(jc, info, "name", JS_NewStringLen(jc, s.name.data(), s.name.size()));
    JS_SetPropertyStr(jc, info, "file", JS_NewStringLen(jc, s.file.data(), s.file.size()));

    JSValue setup = JS_Eval(jc, kPrelude, std::strlen(kPrelude), kPreludeName, JS_EVAL_TYPE_GLOBAL);
    JSValue res = JS_EXCEPTION;
    if (!JS_IsException(setup)) {
      JSValueConst args[2] = {N, info};
      res = JS_Call(jc, setup, JS_UNDEFINED, 2, args);
    }
    JS_FreeValue(jc, setup);
    JS_FreeValue(jc, N);
    JS_FreeValue(jc, info);
    if (JS_IsException(res)) {
      impl_->report_exception(&s, jc);
      ok = false;
    } else {
      s.fire = JS_GetPropertyStr(jc, res, "fire");
      JSValue sigs = JS_GetPropertyStr(jc, res, "signals");
      for (const ScriptEventDesc& d : script_events())
        s.signals.emplace_back(d.name, JS_GetPropertyStr(jc, sigs, d.name.c_str()));
      JS_FreeValue(jc, sigs);
    }
    JS_FreeValue(jc, res);
  }

  if (ok) {
    const bool module = ext_of(chunk_name) == ".mjs";
    JSValue r = JS_Eval(jc, source.c_str(), source.size(), chunk_name.c_str(),
                        module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) {
      impl_->report_exception(&s, jc);
      ok = false;
    } else {
      impl_->drain(&s);
      if (module && JS_PromiseState(jc, r) == JS_PROMISE_REJECTED) ok = false;  // reported by drain()
    }
    JS_FreeValue(jc, r);
  }
  impl_->disarm();
  return ok;
}

bool JsVM::load_script(EntityId entity, const std::string& entity_name, const std::string& file) {
  auto s = std::make_unique<Script>();
  s->entity = entity;
  s->name = entity_name;
  s->file = file;
  fs::path full;
  std::string err;
  if (impl_->root.empty() || !resolve_inside(impl_->root, file, full, err)) {
    impl_->report(s.get(), err.empty() ? "no project folder" : err);
    return false;
  }
  std::string src;
  if (!read_file(full, src)) {
    impl_->report(s.get(), "cannot read script file");
    return false;
  }
  const std::string chunk = rel_name(impl_->root, full);
  s->file = chunk;
  const bool ok = run_chunk(*s, chunk, src);
  if (!s->jc) return false;
  add_instance(std::move(s));  // handlers connected before an error still count
  return ok;
}

bool JsVM::run_string(EntityId entity, const std::string& entity_name, const std::string& chunk_name,
                      const std::string& source) {
  auto s = std::make_unique<Script>();
  s->entity = entity;
  s->name = entity_name;
  s->file = chunk_name;
  const bool ok = run_chunk(*s, chunk_name, source);
  if (!s->jc) return false;
  add_instance(std::move(s));
  return ok;
}

void JsVM::add_instance(std::unique_ptr<Script> s) {
  auto at = std::upper_bound(scripts_.begin(), scripts_.end(), s->entity,
                             [](EntityId id, const std::unique_ptr<Script>& x) { return id < x->entity; });
  scripts_.insert(at, std::move(s));
}

std::size_t JsVM::unload_script(EntityId entity) {
  std::size_t removed = 0;
  for (auto it = scripts_.begin(); it != scripts_.end();) {
    if ((*it)->entity != entity) {
      ++it;
      continue;
    }
    Script& s = **it;
    for (auto& [name, v] : s.signals) JS_FreeValue(s.jc, v);
    JS_FreeValue(s.jc, s.fire);
    // Rejections still queued for this script would point at it.
    for (auto r = impl_->rejections.begin(); r != impl_->rejections.end();) {
      if (r->script != &s) {
        ++r;
        continue;
      }
      JS_FreeValue(r->jc, r->promise);
      JS_FreeValue(r->jc, r->reason);
      JS_FreeContext(r->jc);
      r = impl_->rejections.erase(r);
    }
    JS_SetContextOpaque(s.jc, &impl_->unloaded);  // jobs still queued for this realm are throttled, not reported
    JS_FreeContext(s.jc);
    it = scripts_.erase(it);
    ++removed;
  }
  if (removed) JS_RunGC(impl_->rt);
  return removed;
}

bool JsVM::has_script(EntityId entity) const {
  return std::any_of(scripts_.begin(), scripts_.end(), [&](const auto& s) { return s->entity == entity; });
}

bool JsVM::modules_changed() const {
  for (const auto& [key, hash] : impl_->module_hashes) {
    fs::path full;
    std::string err, src;
    if (!resolve_inside(impl_->root, key, full, err) || !read_file(full, src) || hash64(src) != hash) return true;
  }
  return false;
}

// Modules live in each script's realm; reloading the scripts drops them.
void JsVM::clear_modules() { impl_->module_hashes.clear(); }

void JsVM::fire(Script& s, const ScriptEvent& ev) {
  JSValue sig = JS_UNDEFINED;
  for (auto& [name, v] : s.signals)
    if (name == ev.name) sig = v;
  if (JS_IsUndefined(sig) || JS_IsUndefined(s.fire) || s.stopped) return;
  JSContext* jc = s.jc;
  impl_->arm(budget_ms_);
  const std::string text = ev.args.is_array() ? ev.args.dump(-1, ' ', false, json::error_handler_t::replace) : "[]";
  JSValue args = JS_ParseJSON(jc, text.c_str(), text.size(), "<event>");
  if (JS_IsException(args)) {
    impl_->report_exception(&s, jc);
    impl_->disarm();
    return;
  }
  JSValueConst argv[2] = {sig, args};
  JSValue errs = JS_Call(jc, s.fire, JS_UNDEFINED, 2, argv);
  JS_FreeValue(jc, args);
  if (JS_IsException(errs)) {
    impl_->report_exception(&s, jc);
  } else {
    int64_t n = 0;
    JS_GetLength(jc, errs, &n);
    for (int64_t i = 0; i < n && i < 1024; ++i) {
      JSValue e = JS_GetPropertyUint32(jc, errs, static_cast<std::uint32_t>(i));
      impl_->report(&s, impl_->describe(jc, e));
      JS_FreeValue(jc, e);
    }
  }
  JS_FreeValue(jc, errs);
  impl_->drain(&s);
  if (impl_->tripped && !impl_->outer_limit && !s.stopped) {
    // Cut off by the clock: it would cost the whole budget again on every event.
    s.stopped = true;
    impl_->report(&s, "the script is stopped until it is reloaded (it ran past the time budget)");
  }
  impl_->disarm();
}

void JsVM::emit_for(EntityId entity, const ScriptEvent& ev) {
  const ScriptEventDesc* d = find_script_event(ev.name);
  if (!d) return;
  if (d->scope == ScriptEventDesc::Scope::Entity && ev.target != entity) return;
  auto first = std::lower_bound(scripts_.begin(), scripts_.end(), entity,
                                [](const std::unique_ptr<Script>& s, EntityId id) { return s->entity < id; });
  for (std::size_t i = static_cast<std::size_t>(first - scripts_.begin());
       i < scripts_.size() && scripts_[i]->entity == entity; ++i)
    fire(*scripts_[i], ev);
}

void JsVM::emit(const ScriptEvent& ev) {
  const ScriptEventDesc* d = find_script_event(ev.name);
  if (!d) return;
  if (d->scope == ScriptEventDesc::Scope::Entity) {
    emit_for(ev.target, ev);
    return;
  }
  for (std::size_t i = 0; i < scripts_.size(); ++i) fire(*scripts_[i], ev);
}

std::vector<EntityId> JsVM::entities() const {
  std::vector<EntityId> out;
  for (const auto& s : scripts_)
    if (out.empty() || out.back() != s->entity) out.push_back(s->entity);
  return out;
}

void JsVM::heartbeat(double dt) {
  impl_->sim_time += dt;
  emit(ScriptEvent{"Heartbeat", kNoEntity, json::array({dt})});
}

void JsVM::touched(EntityId a, EntityId b, bool sensor) {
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
