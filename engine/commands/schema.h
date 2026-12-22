// Kinex (D3 Engine) — minimal JSON-schema validator for command parameters.
// Supported keywords: type (string or array of names: object, array, string,
// number, integer, boolean, null), enum, minimum, maximum, exclusiveMinimum,
// exclusiveMaximum, minLength, maxLength, items, minItems, maxItems,
// properties, required, additionalProperties (bool or schema).
// Annotations are skipped: description, title, default, examples, deprecated,
// readOnly, writeOnly, $schema, $id, $comment and any "x-..." (x-units).
// Any other keyword (oneOf, anyOf, allOf, not, pattern, const, uniqueItems,
// tuple "items", ...) fails validation with "unsupported schema keyword": a
// silently ignored constraint would accept everything.
// An integral float (3.0) is accepted as "integer" if it fits int64/uint64.
#pragma once

#include <string>

#include <nlohmann/json.hpp>

namespace d3 {

// Returns true if value matches schema; otherwise error = "<path>: <reason>".
bool validate_schema(const nlohmann::json& schema, const nlohmann::json& value, std::string& error,
                     const std::string& path = "params");

// True if the schema (recursively) uses only the keywords above; Registry::add
// refuses commands whose schemas do not.
bool schema_supported(const nlohmann::json& schema, std::string& error, const std::string& path = "schema");

}  // namespace d3
