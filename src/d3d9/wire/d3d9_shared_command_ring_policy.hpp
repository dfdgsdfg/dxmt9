#pragma once

// @formal-binding: domain=rings lean=Dxmt9Rings.CommandRing tla=formal/tla/rings/SharedCommandRing.tla

#include "generated/d3d9_chunk_layout_tables.generated.hpp"

#include <cstdint>

namespace dxmt9::d3d9 {

// Shared PE publish eligibility predicate (R-VERIF-10.3 / F3):
// slots are freed upon Unix ingest into private snapshot memory rather than
// waiting for GPU completion, so PE checks only failStop, slotCount >= 2,
// and that the target ring slot state is Free (0).
[[nodiscard]] constexpr bool canPublishSharedCommandSlot(std::uint32_t failStop,
                                                         std::uint32_t slotCount,
                                                         std::uint32_t slotState) noexcept {
  return generated::canPublishSharedCommandSlot(failStop, slotCount, slotState);
}

}  // namespace dxmt9::d3d9
