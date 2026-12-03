#include "commands/schema.h"

#include <cmath>
#include <string_view>

namespace d3 {
namespace {

using nlohmann::json;

const char* type_name(const json& v) {
  switch (v.type()) {
    case json::value_t::null: return "null";
    case json::value_t::boolean: return "boolean";
    case json::value_t::number_integer:
    case json::value_t::number_unsigned: return "integer";
    case json::value_t::number_float: return "number";
    case json::value_t::string: return "string";
    case json::value_t::array: return "array";
    case json::value_t::object: return "object";
    default: return "unknown";
  }
}

bool is_integral(const json& v) {
  if (v.is_number_integer()) return true;
  if (!v.is_number_float()) return false;
  const double d = v.get<double>();
  return std::isfinite(d) && std::floor(d) == d;
}

bool matches_type(std::string_view t, const json& v) {
  if (t == "object") return v.is_object();
  if (t == "array") return v.is_array();
  if (t == "string") return v.is_string();
  if (t == "number") return v.is_number();
  if (t == "integer") return is_integral(v);
  if (t == "boolean") return v.is_boolean();
  if (t == "null") return v.is_null();
  return false;
}

bool fail(std::string& error, const std::string& path, const std::string& why) {
  error = path + ": " + why;
  return false;
}

std::string num(double d) {
  json j = d;
  return j.dump();
}

}  // namespace

bool validate_schema(const json& schema, const json& value, std::string& error, const std::string& path) {
  if (!schema.is_object()) return true;  // empty/absent schema accepts anything

  if (auto it = schema.find("type"); it != schema.end()) {
    bool ok = false;
    std::string expected;
    if (it->is_string()) {
      expected = it->get<std::string>();
      ok = matches_type(expected, value);
    } else if (it->is_array()) {
      for (const auto& t : *it) {
        if (!t.is_string()) continue;
        if (!expected.empty()) expected += " or ";
        expected += t.get<std::string>();
        ok = ok || matches_type(t.get<std::string>(), value);
      }
    } else {
      ok = true;
    }
    if (!ok) return fail(error, path, "expected " + expected + ", got " + type_name(value));
  }

  if (auto it = schema.find("enum"); it != schema.end() && it->is_array()) {
    bool found = false;
    for (const auto& e : *it) found = found || (e == value);
    if (!found) return fail(error, path, "must be one of " + it->dump() + ", got " + value.dump());
  }

  if (value.is_number()) {
    const double d = value.get<double>();
    if (auto it = schema.find("minimum"); it != schema.end() && it->is_number() && d < it->get<double>())
      return fail(error, path, "must be >= " + num(it->get<double>()) + ", got " + value.dump());
    if (auto it = schema.find("maximum"); it != schema.end() && it->is_number() && d > it->get<double>())
      return fail(error, path, "must be <= " + num(it->get<double>()) + ", got " + value.dump());
    if (auto it = schema.find("exclusiveMinimum"); it != schema.end() && it->is_number() && d <= it->get<double>())
      return fail(error, path, "must be > " + num(it->get<double>()) + ", got " + value.dump());
    if (auto it = schema.find("exclusiveMaximum"); it != schema.end() && it->is_number() && d >= it->get<double>())
      return fail(error, path, "must be < " + num(it->get<double>()) + ", got " + value.dump());
  }

  if (value.is_string()) {
    // Length in bytes of UTF-8 text (v0; good enough for limits).
    const auto len = value.get_ref<const std::string&>().size();
    if (auto it = schema.find("minLength"); it != schema.end() && it->is_number_integer() &&
                                            len < it->get<std::size_t>())
      return fail(error, path, "must be at least " + it->dump() + " characters");
    if (auto it = schema.find("maxLength"); it != schema.end() && it->is_number_integer() &&
                                            len > it->get<std::size_t>())
      return fail(error, path, "must be at most " + it->dump() + " characters");
  }

  if (value.is_array()) {
    if (auto it = schema.find("minItems"); it != schema.end() && it->is_number_integer() &&
                                           value.size() < it->get<std::size_t>())
      return fail(error, path, "needs at least " + it->dump() + " items, got " + std::to_string(value.size()));
    if (auto it = schema.find("maxItems"); it != schema.end() && it->is_number_integer() &&
                                           value.size() > it->get<std::size_t>())
      return fail(error, path, "allows at most " + it->dump() + " items, got " + std::to_string(value.size()));
    if (auto it = schema.find("items"); it != schema.end() && it->is_object()) {
      for (std::size_t i = 0; i < value.size(); ++i)
        if (!validate_schema(*it, value[i], error, path + "[" + std::to_string(i) + "]")) return false;
    }
  }

  if (value.is_object()) {
    const json* props = nullptr;
    if (auto it = schema.find("properties"); it != schema.end() && it->is_object()) props = &*it;
    if (auto it = schema.find("required"); it != schema.end() && it->is_array()) {
      for (const auto& r : *it)
        if (r.is_string() && !value.contains(r.get<std::string>()))
          return fail(error, path, "missing required field '" + r.get<std::string>() + "'");
    }
    const auto addl = schema.find("additionalProperties");
    for (auto it = value.begin(); it != value.end(); ++it) {
      const std::string child = path + "." + it.key();
      if (props && props->contains(it.key())) {
        if (!validate_schema((*props)[it.key()], it.value(), error, child)) return false;
      } else if (addl != schema.end()) {
        if (addl->is_boolean() && !addl->get<bool>()) {
          std::string known;
          if (props)
            for (auto p = props->begin(); p != props->end(); ++p) known += (known.empty() ? "" : ", ") + p.key();
          return fail(error, child, "unknown field (allowed: " + known + ")");
        }
        if (addl->is_object() && !validate_schema(*addl, it.value(), error, child)) return false;
      }
    }
  }
  return true;
}

}  // namespace d3
