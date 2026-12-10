#pragma once

#include "util/log/log.hpp"

#include <atomic>
#include <cstdint>
#include <source_location>

namespace dxmt9::direct_wire {
// Called only by a failed invariant/allocation/adapter check. The source line
// identifies the exact failed predicate without formatting on successful draws.
inline bool logDirectWireFailure(std::uint64_t seq,
                                 std::source_location where = std::source_location::current()) {
  static std::atomic<unsigned> budget{64};
  auto remaining = budget.load(std::memory_order_relaxed);
  while (remaining &&
         !budget.compare_exchange_weak(remaining, remaining - 1, std::memory_order_relaxed)) {
  }
  if (!remaining) return false;
  util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
             "backend failed seq=%llu reason=%s:%u %s (record/opcode in encode failure)",
             static_cast<unsigned long long>(seq), where.file_name(), where.line(),
             where.function_name());
  return false;
}
}  // namespace dxmt9::direct_wire
