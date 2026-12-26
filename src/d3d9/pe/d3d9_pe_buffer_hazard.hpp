#pragma once

#include "wire/d3d9_lock_flags.hpp"
#include "wire/generated/d3d9_chunk_layout_tables.generated.hpp"

#include <cstdint>
#include <span>

namespace dxmt9::d3d9::pe {

// A staged generation has no active direct slot. Even then each retired
// direct mapping must pass its own GPU completion fence before being reused.
[[nodiscard]] constexpr std::uint32_t chooseRetiredSlab(std::span<const std::uint64_t> lastUse,
                                                        std::uint32_t active, bool direct,
                                                        std::uint64_t completed) noexcept {
  const auto count = static_cast<std::uint32_t>(lastUse.size());
  if (active >= count) return count;
  for (std::uint32_t step = 1u; step <= count; ++step) {
    const auto slot = (active + step) % count;
    if (generated::isDirectRingRetiredSlab(active, slot, direct, lastUse[slot], completed)) {
      return slot;
    }
  }
  return count;
}

inline bool bufferLockRequiresHazardFlush(std::uint32_t flags) noexcept {
  // Single source of truth for D3DLOCK_* precedence: READONLY and NOOVERWRITE
  // dominate DISCARD (so DISCARD | NOOVERWRITE never forces a hazard flush),
  // whereas effective DISCARD and plain writable locks seal prior chunks.
  return dxmt9::d3d9::d3d9BufferLockRequiresHazardFlush(flags);
}

template <typename Result, typename Seal>
Result sealBufferGenerationBeforeLock(bool recorderAvailable, std::uint32_t flags,
                                      Result noSealResult, Seal seal) {
  if (!recorderAvailable || !bufferLockRequiresHazardFlush(flags)) {
    return noSealResult;
  }
  return seal();
}

}  // namespace dxmt9::d3d9::pe
