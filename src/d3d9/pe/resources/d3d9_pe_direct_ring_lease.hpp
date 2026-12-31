// SPDX-License-Identifier: LGPL-2.1-or-later
// @formal-binding: domain=pe tla=formal/tla/pe/PeDynamicMirrorAndCoalesce.tla
// @formal-binding: domain=resources lean=Dxmt9Semantics.SubresourceLockFsmSemantics
#pragma once

#include "dxmt9/device_c.h"
#include "pe/resources/d3d9_pe_buffer_hazard.hpp"
#include "wire/d3d9_formal_fsm.hpp"
#include "wire/d3d9_shared_ring_abi.hpp"
#include "wire/generated/d3d9_lock_flags_tables.generated.hpp"

#include <array>
#include <concepts>
#include <cstdint>
#include <span>

namespace dxmt9::d3d9::pe {

struct DirectRingClockSnapshot {
  std::uint64_t producerSeq = 0u;
  std::uint64_t completedProducerSeq = 0u;
  bool openChunkReferencesBuffer = true;
  bool lastCommitUsedSharedRing = false;
};

// Pure Lean FSM model binding (`R-VERIF-22.7`) over `stepPeDirectRingLease`.
// Missing any effect handler fails `EffectHandlerFor` at compile time, and
// adding a new enumerator to `PeDirectRingLeaseEffectTag` fails `-Werror=switch`.
struct PeDirectRingLeaseModel {
  using State = dxmt9::d3d9::generated::PeDirectRingLeaseState;
  using Event = dxmt9::d3d9::generated::PeDirectRingLeaseEvent;
  using EventTag = dxmt9::d3d9::generated::PeDirectRingLeaseEventTag;
  using Effect = dxmt9::d3d9::generated::PeDirectRingLeaseEffect;
  using EffectTag = dxmt9::d3d9::generated::PeDirectRingLeaseEffectTag;
  using StepResult = dxmt9::d3d9::generated::PeDirectRingLeaseStepResult;

  template <typename Ops>
  static constexpr bool Handles =
      requires(Ops& ops, std::uint32_t slabIndex, dxmt9::formal::ProducerSeq stampSeq) {
        { ops.onNone() } noexcept -> std::same_as<bool>;
        { ops.onRejectConfigure() } noexcept -> std::same_as<bool>;
        { ops.onApplyConfigure() } noexcept -> std::same_as<bool>;
        { ops.onStampRejected() } noexcept -> std::same_as<bool>;
        { ops.onWriteSlabStamp(slabIndex, stampSeq) } noexcept -> std::same_as<bool>;
        { ops.onRejectSlabSwitch() } noexcept -> std::same_as<bool>;
        { ops.onRejectInvalidEvent() } noexcept -> std::same_as<bool>;
      };

  [[nodiscard]] [[gnu::always_inline]] static inline constexpr StepResult step(
      const State& state, const Event& event) noexcept {
    return dxmt9::d3d9::generated::stepPeDirectRingLease(state, event);
  }

  template <typename Ops>
    requires Handles<Ops>
  [[gnu::always_inline]] static inline constexpr bool dispatchEffect(const Effect& effect,
                                                                     Ops& ops) noexcept {
    switch (effect.tag) {
      case EffectTag::None:
        return ops.onNone();
      case EffectTag::RejectConfigure:
        return ops.onRejectConfigure();
      case EffectTag::ApplyConfigure:
        return ops.onApplyConfigure();
      case EffectTag::StampRejected:
        return ops.onStampRejected();
      case EffectTag::WriteSlabStamp:
        return ops.onWriteSlabStamp(effect.slabIndex, dxmt9::formal::ProducerSeq{effect.stampSeq});
      case EffectTag::RejectSlabSwitch:
        return ops.onRejectSlabSwitch();
      case EffectTag::RejectInvalidEvent:
        return ops.onRejectInvalidEvent();
    }
    __builtin_unreachable();
  }
};

struct PeDirectRingSlabStorageOps {
  std::array<void*, D9C_BUFFER_DIRECT_RING_MAX_SLABS> slabPtrs{};
  std::array<std::uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS> slabLastProducerSeq{};
  const D9CBufferDirectRingDesc* pendingConfigureDesc = nullptr;

  [[nodiscard]] [[gnu::always_inline]] inline constexpr bool onNone() noexcept { return true; }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr bool onRejectConfigure() noexcept {
    pendingConfigureDesc = nullptr;
    return false;
  }
  [[nodiscard]] [[gnu::always_inline]] inline bool onApplyConfigure() noexcept {
    if (!pendingConfigureDesc) {
      return false;
    }
    const auto& ringDesc = *pendingConfigureDesc;
    pendingConfigureDesc = nullptr;
    slabPtrs.fill(nullptr);
    for (std::uint32_t i = 0u; i < ringDesc.slabCount && i < slabPtrs.size(); ++i) {
      slabPtrs[i] =
          reinterpret_cast<void*>(static_cast<std::uintptr_t>(ringDesc.slabAddrs[i]));
    }
    slabLastProducerSeq.fill(0u);
    return true;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr bool onStampRejected() noexcept {
    return false;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr bool onWriteSlabStamp(
      std::uint32_t slabIndex, dxmt9::formal::ProducerSeq stampSeq) noexcept {
    if (slabIndex >= slabLastProducerSeq.size()) {
      return false;
    }
    slabLastProducerSeq[slabIndex] = stampSeq.raw();
    return true;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr bool onRejectSlabSwitch() noexcept {
    return false;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr bool onRejectInvalidEvent() noexcept {
    return false;
  }
};

static_assert(dxmt9::formal::EffectHandlerFor<PeDirectRingSlabStorageOps, PeDirectRingLeaseModel>);

class PeDirectRingSlabLease {
public:
  using Event = PeDirectRingLeaseModel::Event;
  using EventTag = PeDirectRingLeaseModel::EventTag;

  [[nodiscard]] [[gnu::always_inline]] inline constexpr bool isProbed() const noexcept {
    return fsm_.state().probed;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr bool isEnabled() const noexcept {
    return fsm_.state().enabled;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr bool isActive() const noexcept {
    return fsm_.state().active;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr std::uint32_t priorWritableLocks()
      const noexcept {
    return fsm_.state().priorWritableLocks;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr std::uint32_t slabCount() const noexcept {
    return fsm_.state().slabCount;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr std::uint32_t slabSize() const noexcept {
    return fsm_.state().slabSize;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr std::uint32_t activeSlab() const noexcept {
    return fsm_.state().activeSlab;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr std::uint64_t activeSlabSwitchSeq()
      const noexcept {
    return fsm_.state().activeSlabSwitchSeq;
  }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr const std::array<
      std::uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS>&
  slabLastProducerSeq() const noexcept {
    return fsm_.ops().slabLastProducerSeq;
  }

  [[gnu::always_inline]] inline constexpr void markProbed() noexcept {
    (void)fsm_.dispatch(Event{.tag = EventTag::MarkProbed});
  }

  [[gnu::always_inline]] inline constexpr void noteWritableLock() noexcept {
    (void)fsm_.dispatch(Event{.tag = EventTag::NoteWritableLock});
  }

  [[nodiscard]] [[gnu::always_inline]] inline bool canUseSlab(
      std::uint32_t slabIndex, std::uint32_t minSize) const noexcept {
    const auto& st = fsm_.state();
    return slabIndex < st.slabCount && fsm_.ops().slabPtrs[slabIndex] != nullptr &&
           st.slabSize >= minSize;
  }

  [[nodiscard]] [[gnu::always_inline]] inline void* slabBase(
      std::uint32_t slabIndex) const noexcept {
    return slabIndex < fsm_.state().slabCount ? fsm_.ops().slabPtrs[slabIndex] : nullptr;
  }

  [[nodiscard]] [[gnu::always_inline]] inline bool canUseActiveSlab(
      std::uint32_t minSize) const noexcept {
    const auto& st = fsm_.state();
    return st.active && canUseSlab(st.activeSlab, minSize);
  }

  [[nodiscard]] [[gnu::always_inline]] inline void* activeSlabBase() const noexcept {
    return slabBase(fsm_.state().activeSlab);
  }

  [[nodiscard]] [[gnu::always_inline]] inline bool canReadActiveRange(
      std::uint32_t offset, std::uint32_t size) const noexcept {
    const auto& st = fsm_.state();
    return st.active && st.activeSlab < st.slabCount &&
           fsm_.ops().slabPtrs[st.activeSlab] != nullptr && offset <= st.slabSize &&
           size <= st.slabSize - offset;
  }

  bool configureFromDesc(const D9CBufferDirectRingDesc& ringDesc, std::uint32_t minSize) noexcept {
    const bool slabsValid = dxmt9::d3d9::directRingSlabsFitClient(
        ringDesc.slabAddrs, ringDesc.slabCount, ringDesc.slabSize);
    fsm_.ops().pendingConfigureDesc = &ringDesc;
    struct PendingGuard {
      const D9CBufferDirectRingDesc*& ptr;
      ~PendingGuard() noexcept { ptr = nullptr; }
    } clearGuard{fsm_.ops().pendingConfigureDesc};
    return fsm_.dispatch(Event{
        .tag = EventTag::Configure,
        .slabCount = ringDesc.slabCount,
        .slabSize = ringDesc.slabSize,
        .requestedActiveSlab = ringDesc.activeSlab,
        .minSize = minSize,
        .slabsValid = slabsValid,
    });
  }

  bool stampOutgoingSlab(const DirectRingClockSnapshot& clock) noexcept {
    const auto& st = fsm_.state();
    const std::uint64_t prevSlotSeq = st.activeSlab < fsm_.ops().slabLastProducerSeq.size()
                                          ? fsm_.ops().slabLastProducerSeq[st.activeSlab]
                                          : 0u;
    return fsm_.dispatch(Event{
        .tag = EventTag::StampOutgoing,
        .prevSlotSeq = prevSlotSeq,
        .producerSeq = clock.producerSeq,
        .openChunkReferencesBuffer = clock.openChunkReferencesBuffer,
        .lastCommitUsedSharedRing = clock.lastCommitUsedSharedRing,
    });
  }

  [[nodiscard]] std::uint32_t selectRetiredSlab(
      const DirectRingClockSnapshot& clock) const noexcept {
    const auto& st = fsm_.state();
    return chooseRetiredSlab({fsm_.ops().slabLastProducerSeq.data(), st.slabCount}, st.activeSlab,
                             st.active, clock.completedProducerSeq);
  }

  [[nodiscard]] bool commitSlabSwitch(std::uint32_t newSlab,
                                      std::uint64_t switchChunkSeq) noexcept {
    return fsm_.dispatch(Event{
        .tag = EventTag::CommitSlabSwitch,
        .newSlab = newSlab,
        .switchChunkSeq = switchChunkSeq,
    });
  }

  void exitToFallback(bool stampedOutgoing) noexcept {
    (void)fsm_.dispatch(Event{
        .tag = EventTag::ExitToFallback,
        .stampedOutgoing = stampedOutgoing,
    });
  }

private:
  dxmt9::formal::FormalFsm<PeDirectRingLeaseModel, PeDirectRingSlabStorageOps> fsm_{};
};

}  // namespace dxmt9::d3d9::pe
