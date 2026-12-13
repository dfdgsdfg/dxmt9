#pragma once

#include "config/config.hpp"

namespace dxmt9::query {
inline bool metalOcclusionEnabled() noexcept {
  static const bool enabled = util::getenvFlagDefault("DXMT9_METAL_OCCLUSION", true);
  return enabled;
}

// One cached decision for the public fence and its initializer authority.
// An explicit zero retains the synchronous diagnostic/reference path.
inline bool asynchronousFencesEnabled() noexcept {
  static const bool enabled = util::getenvFlagDefault("DXMT9_ASYNC_QUERY_FENCES", true);
  return enabled;
}
// Requires the successful-initializer tracker, not the signal-only reference.
// Experimental until observer-OFF wild qualification; never bypass S_OK.
inline bool coveredPendingEnabled() noexcept {
  static const bool enabled = util::getenvFlag("DXMT9_QUERY_COVERED_PENDING");
  return enabled && asynchronousFencesEnabled();
}
}  // namespace dxmt9::query
