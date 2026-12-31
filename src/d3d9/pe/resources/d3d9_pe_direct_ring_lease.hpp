// SPDX-License-Identifier: LGPL-2.1-or-later
// @formal-binding: domain=pe tla=formal/tla/pe/PeDynamicMirrorAndCoalesce.tla
// @formal-binding: domain=resources lean=Dxmt9Semantics.SubresourceLockFsmSemantics
#pragma once

#include "dxmt9/device_c.h"
#include "pe/resources/d3d9_pe_buffer_hazard.hpp"
#include "wire/d3d9_shared_ring_abi.hpp"
#include "wire/generated/d3d9_lock_flags_tables.generated.hpp"

#include <array>
#include <cstdint>
#include <span>

namespace dxmt9::d3d9::pe {

struct DirectRingClockSnapshot {
  std::uint64_t producerSeq = 0u;
  std::uint64_t completedProducerSeq = 0u;
  bool openChunkReferencesBuffer = true;
  bool lastCommitUsedSharedRing = false;
};

struct PeDirectRingSlabLease {
  bool probed = false;
  bool enabled = false;
  bool active = false;
  std::uint32_t priorWritableLocks = 0u;
  std::uint32_t slabCount = 0u;
  std::uint32_t slabSize = 0u;
  std::uint32_t activeSlab = 0u;
  std::uint64_t activeSlabSwitchSeq = 0u;
  std::array<void*, D9C_BUFFER_DIRECT_RING_MAX_SLABS> slabPtrs{};
  std::array<std::uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS> slabLastProducerSeq{};

  void noteWritableLock() noexcept {
    if (priorWritableLocks < dxmt9::d3d9::generated::kPeDirectRingWarmupWrites) {
      ++priorWritableLocks;
    }
  }

  [[nodiscard]] [[gnu::always_inline]] inline bool canUseSlab(
      std::uint32_t slabIndex, std::uint32_t minSize) const noexcept {
    return slabIndex < slabCount && slabPtrs[slabIndex] != nullptr && slabSize >= minSize;
  }

  [[nodiscard]] [[gnu::always_inline]] inline void* slabBase(
      std::uint32_t slabIndex) const noexcept {
    return slabIndex < slabCount ? slabPtrs[slabIndex] : nullptr;
  }

  [[nodiscard]] [[gnu::always_inline]] inline bool canUseActiveSlab(
      std::uint32_t minSize) const noexcept {
    return active && canUseSlab(activeSlab, minSize);
  }

  [[nodiscard]] [[gnu::always_inline]] inline void* activeSlabBase() const noexcept {
    return slabBase(activeSlab);
  }

  [[nodiscard]] [[gnu::always_inline]] inline bool canReadActiveRange(
      std::uint32_t offset, std::uint32_t size) const noexcept {
    return active && activeSlab < slabCount && slabPtrs[activeSlab] != nullptr &&
           offset <= slabSize && size <= slabSize - offset;
  }

  bool configureFromDesc(const D9CBufferDirectRingDesc& ringDesc, std::uint32_t minSize) noexcept {
    if (ringDesc.slabSize < minSize ||
        !dxmt9::d3d9::directRingSlabsFitClient(ringDesc.slabAddrs, ringDesc.slabCount,
                                               ringDesc.slabSize)) {
      return false;
    }
    slabPtrs.fill(nullptr);
    for (std::uint32_t i = 0u; i < ringDesc.slabCount; ++i) {
      slabPtrs[i] = reinterpret_cast<void*>(static_cast<std::uintptr_t>(ringDesc.slabAddrs[i]));
    }
    enabled = true;
    active = true;
    slabCount = ringDesc.slabCount;
    slabSize = ringDesc.slabSize;
    activeSlab = ringDesc.activeSlab < ringDesc.slabCount ? ringDesc.activeSlab : 0u;
    activeSlabSwitchSeq = 0u;
    slabLastProducerSeq.fill(0u);
    return true;
  }

  bool stampOutgoingSlab(const DirectRingClockSnapshot& clock) noexcept {
    if (!active || activeSlab >= slabCount) {
      return false;
    }
    const bool pendingInOpenChunk =
        clock.openChunkReferencesBuffer || activeSlabSwitchSeq > clock.producerSeq;
    auto& slotSeq = slabLastProducerSeq[activeSlab];
    slotSeq = dxmt9::d3d9::generated::directRingOutgoingSlabStampSeq(
        slotSeq, clock.producerSeq, pendingInOpenChunk, clock.lastCommitUsedSharedRing);
    return true;
  }

  [[nodiscard]] std::uint32_t selectRetiredSlab(
      const DirectRingClockSnapshot& clock) const noexcept {
    return chooseRetiredSlab({slabLastProducerSeq.data(), slabCount}, activeSlab, active,
                             clock.completedProducerSeq);
  }

  void commitSlabSwitch(std::uint32_t newSlab, std::uint64_t switchChunkSeq) noexcept {
    activeSlab = newSlab;
    activeSlabSwitchSeq = switchChunkSeq;
    active = true;
  }

  void exitToFallback(bool stampedOutgoing) noexcept {
    if (active && !stampedOutgoing) {
      enabled = false;
    }
    active = false;
  }
};

}  // namespace dxmt9::d3d9::pe
