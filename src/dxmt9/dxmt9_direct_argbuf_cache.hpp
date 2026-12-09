#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dxmt9::direct_wire {

// Fixed-capacity per-command-buffer Argument Buffer descriptor table cache.
// Callers MUST invoke clear() on every CB boundary (commit, reset, abandon) so
// cached buffer slices from a previous CB epoch are never rebound (see
// specs/verification/tla/DirectMetalArgbufCache.tla :: NoCrossCbArgbufReuse).
class DirectArgbufTableCache {
public:
  static constexpr std::size_t kCapacity = 16u;
  static constexpr std::size_t kMaxSlots = 36u;

  struct Entry {
    std::uint64_t hash = 0u;
    std::uint32_t slotCount = 0u;
    std::uint64_t bufferHandle = 0u;
    std::uint64_t bufferOffset = 0u;
    std::array<std::uint64_t, kMaxSlots> slots{};
    bool valid = false;
  };

  static std::uint64_t computeHash(const std::uint64_t* slots,
                                   std::uint32_t slotCount) noexcept {
    std::uint64_t h = 14695981039346656037ull ^ slotCount;
    for (std::uint32_t i = 0u; i < slotCount; ++i) {
      h ^= slots[i];
      h *= 1099511628211ull;
    }
    return h;
  }

  void clear() noexcept {
    for (auto& e : entries_) {
      e.valid = false;
    }
    nextEvict_ = 0u;
  }

  bool lookup(const std::uint64_t* slots,
              std::uint32_t slotCount,
              std::uint64_t hash,
              std::uint64_t& outBufferHandle,
              std::uint64_t& outBufferOffset) const noexcept {
    if (!slots || slotCount == 0u || slotCount > kMaxSlots) {
      return false;
    }
    const std::size_t byteCount =
        static_cast<std::size_t>(slotCount) * sizeof(std::uint64_t);
    for (const auto& e : entries_) {
      if (!e.valid || e.hash != hash || e.slotCount != slotCount) {
        continue;
      }
      if (std::memcmp(e.slots.data(), slots, byteCount) == 0) {
        outBufferHandle = e.bufferHandle;
        outBufferOffset = e.bufferOffset;
        return true;
      }
    }
    return false;
  }

  void insert(const std::uint64_t* slots,
              std::uint32_t slotCount,
              std::uint64_t hash,
              std::uint64_t bufferHandle,
              std::uint64_t bufferOffset) noexcept {
    if (!slots || slotCount == 0u || slotCount > kMaxSlots ||
        bufferHandle == 0u) {
      return;
    }
    const std::size_t byteCount =
        static_cast<std::size_t>(slotCount) * sizeof(std::uint64_t);
    for (auto& e : entries_) {
      if (!e.valid) {
        e.hash = hash;
        e.slotCount = slotCount;
        e.bufferHandle = bufferHandle;
        e.bufferOffset = bufferOffset;
        std::memcpy(e.slots.data(), slots, byteCount);
        e.valid = true;
        return;
      }
    }
    auto& e = entries_[nextEvict_];
    nextEvict_ = (nextEvict_ + 1u) % kCapacity;
    e.hash = hash;
    e.slotCount = slotCount;
    e.bufferHandle = bufferHandle;
    e.bufferOffset = bufferOffset;
    std::memcpy(e.slots.data(), slots, byteCount);
    e.valid = true;
  }

private:
  std::array<Entry, kCapacity> entries_{};
  std::size_t nextEvict_ = 0u;
};

} // namespace dxmt9::direct_wire
