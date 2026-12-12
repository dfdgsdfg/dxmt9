#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace dxmt9::util {

using u64 = std::uint64_t;

u64 fnv1a64(const void* data, std::size_t size);
u64 fnv1a64(std::string_view text);
inline u64 fnv1a64(std::span<const std::byte> bytes) {
  return fnv1a64(bytes.data(), bytes.size());
}

}  // namespace dxmt9::util
