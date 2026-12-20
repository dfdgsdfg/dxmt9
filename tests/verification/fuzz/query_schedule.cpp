// SPDX-License-Identifier: LGPL-2.1-or-later
#include "query_lifecycle_abi.h"
#include "query_schedule_helper.hpp"

#include <array>
#include <cstring>

extern "C" int dxmt9_ephyra_query_schedule(const uint32_t* actions, size_t count, uint32_t grouped,
                                           uint32_t control, uint32_t* events, size_t words) {
  using namespace dxmt9::test;
  static_assert(sizeof(QueryEvent) == 13 * sizeof(uint32_t));
  std::array<QueryEvent, 64> log{};
  if (!actions || !events || !count || count > log.size() || words != 13 * count || grouped > 1 ||
      control > static_cast<uint32_t>(Control::SplitInside))
    return 1;
  if (!schedule({actions, count}, grouped, static_cast<Control>(control), {log.data(), count}))
    return 1;
  std::memcpy(events, log.data(), count * sizeof(QueryEvent));
  return 0;
}
