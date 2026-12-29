#pragma once

#include <cstdint>

namespace dxmt9::d3d9::pe {

inline constexpr std::uint32_t kCommandPrefixRecords = 512u;

// CommandStreamRefinement.Prefix. The sleeping and empty observations are
// hints. Only the existing ring handshake owns wakeup, and only GPU completion
// retires the buffers referenced by these records. Keep prefix cuts gated on
// no in-flight GPU present (submittedPresentOrdinal <= completedPresentOrdinal)
// so PE-bound frames do not lose chunk-level TBDR lookahead or inflate
// D3DLOCK_DISCARD copy traffic while the GPU is already busy.
[[nodiscard]] constexpr bool shouldPublishCommandPrefix(
    bool firstWriter, std::uint32_t records, bool grouped, bool sleeping, bool failed,
    std::uint64_t producer, std::uint64_t consumer, std::uint64_t submittedPresentOrdinal = 0u,
    std::uint64_t completedPresentOrdinal = 0u) noexcept {
  return firstWriter && records == kCommandPrefixRecords && !grouped && sleeping && !failed &&
         producer == consumer && submittedPresentOrdinal <= completedPresentOrdinal;
}

}  // namespace dxmt9::d3d9::pe
