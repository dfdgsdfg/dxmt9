#pragma once

// @formal-binding: domain=rings lean=Dxmt9Rings.CommandRing tla=formal/tla/rings/SharedCommandRingDoorbell.tla

#include "metal_base/generated/dxmt9_policy_tables.generated.hpp"

#include <cstdint>

namespace dxmt9::direct_wire {

inline constexpr std::uint32_t kDeferredCbMaxChunks = 64u;
inline constexpr std::uint32_t kDeferredCbMaxPasses = 64u;
inline constexpr std::uint32_t kDeferredCbEarlyKickPasses = 12u;
inline constexpr std::uint32_t kDeferredCbMaxInPassQueries = 256u;
inline constexpr std::uint32_t kDeferredCbOrphanTimeoutMs = 3u;
inline constexpr std::uint32_t kDeferredCbClosedPassTimeoutMs = 16u;
inline constexpr std::uint32_t kDeferredCbOpenPassTimeoutMs = 48u;

enum class DeferredCbPostChunkAction : std::uint8_t {
  KeepOpen = 0u,
  FlushQueryCap = 1u,
  FlushEarlyKick = 2u,
};

[[nodiscard]] constexpr std::uint32_t deferredCbWaitTimeoutMs(bool hasDeferredChunk,
                                                              bool hasOpenRenderPass) noexcept {
  return convert::generated::deferredCbWaitTimeoutMs(hasDeferredChunk, hasOpenRenderPass);
}

[[nodiscard]] constexpr DeferredCbPostChunkAction classifyDeferredCbPostChunkAction(
    bool passOpen, std::uint32_t passesInOpenCb, std::uint32_t inPassQueriesInOpenCb,
    bool hasNextWireChunkReady, bool hasInFlightGpuPresents) noexcept {
  return static_cast<DeferredCbPostChunkAction>(
      convert::generated::classifyDeferredCbPostChunkActionCode(
          passOpen, passesInOpenCb, inPassQueriesInOpenCb, hasNextWireChunkReady,
          hasInFlightGpuPresents));
}

}  // namespace dxmt9::direct_wire
