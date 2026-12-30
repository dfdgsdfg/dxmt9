#pragma once

// @formal-binding: domain=rings lean=Dxmt9Rings.CommandRing tla=formal/tla/rings/SharedCommandRingDoorbell.tla

#include "metal_base/generated/dxmt9_policy_tables.generated.hpp"

#include <cstdint>

namespace dxmt9::direct_wire {

[[nodiscard]] constexpr std::uint32_t stepSpinMissStreak(std::uint32_t missStreak,
                                                         bool hit) noexcept {
  return convert::generated::stepSpinMissStreak(missStreak, hit);
}

[[nodiscard]] constexpr std::uint32_t sharedRingSpinWindowUs(std::uint32_t missStreak) noexcept {
  return convert::generated::sharedRingSpinWindowUs(missStreak);
}

}  // namespace dxmt9::direct_wire
