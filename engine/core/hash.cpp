#include "core/hash.h"

namespace d3 {

std::uint64_t hash64_append(std::uint64_t h, const void* data, std::size_t size) {
  const auto* p = static_cast<const unsigned char*>(data);
  for (std::size_t i = 0; i < size; ++i) {
    h ^= p[i];
    h *= 0x100000001b3ull;
  }
  return h;
}

std::uint64_t hash64(const void* data, std::size_t size) {
  return hash64_append(0xcbf29ce484222325ull, data, size);
}

}  // namespace d3
