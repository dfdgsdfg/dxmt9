#pragma once

// Metal-free present pacing boundary constants and ordinal math shared by
// PE (`src/d3d9/pe/d3d9_pe_device_recorder.cpp`) and Unix presenter policy
// (`src/dxmt9/present/dxmt9_present_policy.hpp`).

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace dxmt9::present {

inline constexpr std::size_t kCommandChunkCount = 32u;
inline constexpr std::size_t kMaxQueuedChunks = kCommandChunkCount - 1u;
inline constexpr std::uint32_t kPeFastPathMaxLatencyClamp = 2u;

[[nodiscard]] inline constexpr std::uint64_t presentOrdinalBoundaryTarget(
    std::uint64_t presentOrdinal, std::uint32_t maxFrameLatency,
    std::uint32_t maxClamp = static_cast<std::uint32_t>(kMaxQueuedChunks)) noexcept {
  if (presentOrdinal == 0u) {
    return 0u;
  }
  const std::uint64_t latency =
      std::clamp<std::uint64_t>(maxFrameLatency, 1u, std::max<std::uint32_t>(1u, maxClamp));
  if (presentOrdinal <= latency) {
    return 0u;
  }
  return presentOrdinal - latency;
}

}  // namespace dxmt9::present
