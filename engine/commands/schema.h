// Kinex (D3 Engine) — minimal JSON-schema validator for command parameters.
// Supported keywords: type (string or array of names: object, array, string,
// number, integer, boolean, null), enum, minimum, maximum, exclusiveMinimum,
// exclusiveMaximum, minLength, maxLength, items, minItems, maxItems,
// properties, required, additionalProperties (bool or schema).
// Everything else (description, default, x-units, ...) is ignored.
// An integral float (3.0) is accepted as "integer".
#pragma once

#include <string>

#include <nlohmann/json.hpp>

namespace d3 {

// Returns true if value matches schema; otherwise error = "<path>: <reason>".
bool validate_schema(const nlohmann::json& schema, const nlohmann::json& value, std::string& error,
                     const std::string& path = "params");

}  // namespace d3
