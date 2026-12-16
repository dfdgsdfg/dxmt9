#pragma once

#include <cstdint>

namespace dxmt9::d3d9::pe {

inline constexpr std::uint32_t kCommandPrefixRecords = 512u;

// CommandStreamRefinement.Prefix. The sleeping and empty observations are
// hints. Only the existing ring handshake owns wakeup, and only GPU completion
// retires the buffers referenced by these records.
[[nodiscard]] constexpr bool shouldPublishCommandPrefix(bool firstWriter, std::uint32_t records,
                                                        bool grouped, bool sleeping, bool failed,
                                                        std::uint64_t producer,
                                                        std::uint64_t consumer) noexcept {
  return firstWriter && records == kCommandPrefixRecords && !grouped && sleeping && !failed &&
         producer == consumer;
}

}  // namespace dxmt9::d3d9::pe
