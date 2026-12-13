#pragma once

#include "dxmt9/core.hpp"

#include <cstdint>
#include <memory>

namespace dxmt9::direct_wire {

struct DirectBufferUploadCopy {
  std::shared_ptr<void> backingOwner;
  std::uint8_t* dst = nullptr;
  std::uint32_t srcOffset = 0u;
  std::uint32_t size = 0u;
};

struct DirectBufferUploadOverride {
  core::Handle buffer{};
  std::uint64_t backingIdentity = 0u;
  std::uint64_t gpuAddress = 0u;
  std::uint64_t contentsAddress = 0u;
  std::uint64_t offset = 0u;
  std::uint64_t dstOffset = 0u;
  std::uint64_t size = 0u;
  std::shared_ptr<void> sharedResidency;
  bool zeroCopyRing = false;
  bool isSliceOverride = false;
  bool isDiscard = false;
};

}  // namespace dxmt9::direct_wire
