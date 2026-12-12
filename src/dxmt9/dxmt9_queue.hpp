#pragma once

#include "dxmt9/core.hpp"

#include <cstdint>
#include <string>

namespace dxmt9::core::metalqueue {

using u32 = std::uint32_t;
using u64 = std::uint64_t;

inline Handle selectPresentSourceHandle(const SwapDesc& desc, Handle current) noexcept {
  return desc.sourceSurface ? desc.sourceSurface : current;
}

bool queueTraceEnabled();
u64 queueTraceFromSeq();
void emitQueueTraceLine(const std::string& line);
void emitTextureTraceLine(const std::string& line);

}  // namespace dxmt9::core::metalqueue
