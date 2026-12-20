// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <cstdint>

namespace dxmt9::test {
// A grouped registration and an immediate cut have different return contracts.
// Observe only the resulting draw decision for either form of registration.
template <typename Budget>
void registerGroup(Budget& budget, std::uint32_t epoch) {
  if constexpr (requires { budget.onQualifiedEnd(true, epoch); }) {
    (void)budget.onQualifiedEnd(true, epoch);
  } else {
    [epoch]<typename Mode>(Budget& b, bool (Budget::*admit)(Mode, bool, std::uint32_t) noexcept) {
      (void)(b.*admit)(Mode::Grouped, true, epoch);
    }(budget, &Budget::onQualifiedEnd);
  }
}
}  // namespace dxmt9::test
