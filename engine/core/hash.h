// Kinex (D3 Engine) — stable 64-bit hash (FNV-1a). Used for state hashes in
// determinism tests; not cryptographic.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace d3 {

std::uint64_t hash64(const void* data, std::size_t size);
// Continue hashing: hash64_append(hash64(a, na), b, nb) == hash64(a ++ b).
std::uint64_t hash64_append(std::uint64_t h, const void* data, std::size_t size);
inline std::uint64_t hash64(std::string_view s) { return hash64(s.data(), s.size()); }

}  // namespace d3
