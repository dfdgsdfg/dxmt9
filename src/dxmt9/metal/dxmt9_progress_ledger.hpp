// SPDX-License-Identifier: LGPL-2.1-or-later
// @formal-binding: domain=direct_wire lean=Dxmt9Semantics.ProgressLedgerSemantics tla=formal/tla/direct_wire/DirectWireFailStopRecovery.tla
#pragma once

#include "dxmt9/device_c.h"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"

#include <compare>
#include <cstdint>
#include <type_traits>

namespace dxmt9::direct_wire {

// Distinct non-convertible 64-bit clock domains preventing accidental mixing
// of queue FIFO ordinals, chunk sequence IDs, present ordinals, and shared
// command-ring producer sequences. ReplayWaterlineTracker stays independent.
struct FifoOrdinal {
  std::uint64_t value = 0u;
  auto operator<=>(const FifoOrdinal&) const = default;
};

struct ChunkSeqId {
  std::uint64_t value = 0u;
  auto operator<=>(const ChunkSeqId&) const = default;
};

struct PresentOrdinal {
  std::uint64_t value = 0u;
  auto operator<=>(const PresentOrdinal&) const = default;
};

struct ProducerSeq {
  std::uint64_t value = 0u;
  auto operator<=>(const ProducerSeq&) const = default;
};

static_assert(sizeof(FifoOrdinal) == 8u && std::is_trivially_copyable_v<FifoOrdinal>);
static_assert(sizeof(ChunkSeqId) == 8u && std::is_trivially_copyable_v<ChunkSeqId>);
static_assert(sizeof(PresentOrdinal) == 8u && std::is_trivially_copyable_v<PresentOrdinal>);
static_assert(sizeof(ProducerSeq) == 8u && std::is_trivially_copyable_v<ProducerSeq>);

static_assert(!std::is_convertible_v<FifoOrdinal, ChunkSeqId>);
static_assert(!std::is_convertible_v<FifoOrdinal, PresentOrdinal>);
static_assert(!std::is_convertible_v<FifoOrdinal, ProducerSeq>);
static_assert(!std::is_convertible_v<ChunkSeqId, FifoOrdinal>);
static_assert(!std::is_convertible_v<ChunkSeqId, PresentOrdinal>);
static_assert(!std::is_convertible_v<ChunkSeqId, ProducerSeq>);
static_assert(!std::is_convertible_v<PresentOrdinal, FifoOrdinal>);
static_assert(!std::is_convertible_v<PresentOrdinal, ChunkSeqId>);
static_assert(!std::is_convertible_v<PresentOrdinal, ProducerSeq>);
static_assert(!std::is_convertible_v<ProducerSeq, FifoOrdinal>);
static_assert(!std::is_convertible_v<ProducerSeq, ChunkSeqId>);
static_assert(!std::is_convertible_v<ProducerSeq, PresentOrdinal>);

template <typename T>
inline constexpr bool kIsProgressDomainId =
    std::is_same_v<T, FifoOrdinal> || std::is_same_v<T, ChunkSeqId> ||
    std::is_same_v<T, PresentOrdinal> || std::is_same_v<T, ProducerSeq>;

template <typename DomainId>
  requires kIsProgressDomainId<DomainId>
[[nodiscard]] inline constexpr DomainId advanceWatermark(DomainId cur, DomainId target) noexcept {
  return DomainId{generated::advanceWatermarkMonotonic(cur.value, target.value)};
}

struct QueueFailStopRebasePlan {
  ChunkSeqId completedSeq{};
  ChunkSeqId presentCompletedSeq{};
  ChunkSeqId directEncodedSeq{};
  PresentOrdinal completedPresentOrdinal{};
  FifoOrdinal encodedOrdinal{};
  FifoOrdinal nextExecuteOrdinal{};
  FifoOrdinal spscHead{};
  FifoOrdinal spscTail{};
};

[[nodiscard]] inline constexpr QueueFailStopRebasePlan planFailStopRebase(
    ChunkSeqId curCompletedSeq, ChunkSeqId curPresentCompletedSeq, ChunkSeqId curDirectEncodedSeq,
    PresentOrdinal curCompletedPresentOrd, ChunkSeqId lastAdmittedSeq, FifoOrdinal lastAdmittedOrd,
    PresentOrdinal lastPresentOrd) noexcept {
  const auto d = generated::computeQueueFailStopRebase(
      curCompletedSeq.value, curPresentCompletedSeq.value, curDirectEncodedSeq.value,
      curCompletedPresentOrd.value, lastAdmittedSeq.value, lastAdmittedOrd.value,
      lastPresentOrd.value);
  return QueueFailStopRebasePlan{
      .completedSeq = ChunkSeqId{d.newCompletedSeq},
      .presentCompletedSeq = ChunkSeqId{d.newPresentCompletedSeq},
      .directEncodedSeq = ChunkSeqId{d.newDirectEncodedSeq},
      .completedPresentOrdinal = PresentOrdinal{d.newCompletedPresentOrdinal},
      .encodedOrdinal = FifoOrdinal{d.newEncodedOrdinal},
      .nextExecuteOrdinal = FifoOrdinal{d.newNextExecuteOrdinal},
      .spscHead = FifoOrdinal{d.newSpscHead},
      .spscTail = FifoOrdinal{d.newSpscTail},
  };
}

[[nodiscard]] inline constexpr generated::SharedRingRebaseDecision planSharedRingRebase(
    ProducerSeq cmdProducerSeq, PresentOrdinal cmdProducerPresentOrd,
    std::uint64_t uploadProducerCursor, std::uint64_t constProducerCursor) noexcept {
  return generated::computeSharedRingRebase(cmdProducerSeq.value, cmdProducerPresentOrd.value,
                                            uploadProducerCursor, constProducerCursor);
}

inline void publishToSharedProgress(D9CSharedQueueProgress* sp, ChunkSeqId completedSeq,
                                    FifoOrdinal encodedOrd, FifoOrdinal admittedOrd) noexcept {
  if (!sp) return;
  __atomic_store_n(&sp->completedSeqId, completedSeq.value, __ATOMIC_RELEASE);
  __atomic_store_n(&sp->encodedOrdinal, encodedOrd.value, __ATOMIC_RELEASE);
  __atomic_store_n(&sp->lastAdmittedOrdinal, admittedOrd.value, __ATOMIC_RELEASE);
}

inline void rebaseSharedCommandRing(D9CSharedCommandRingHeader* hdr,
                                    const generated::SharedRingRebaseDecision& rebase) noexcept {
  if (!hdr) return;
  for (std::uint32_t i = 0u; i < hdr->slotCount && i < D9C_SHARED_COMMAND_RING_SLOTS; ++i) {
    __atomic_store_n(&hdr->slots[i].state, 0u, __ATOMIC_RELEASE);
  }
  __atomic_store_n(&hdr->consumerSeq, rebase.newConsumerSeq, __ATOMIC_RELEASE);
  __atomic_store_n(&hdr->completedProducerSeq, rebase.newCompletedProducerSeq, __ATOMIC_RELEASE);
  __atomic_store_n(&hdr->requestedFlushProducerSeq, rebase.newRequestedFlushSeq, __ATOMIC_RELEASE);
  __atomic_store_n(&hdr->completedPresentOrdinal, rebase.newCompletedPresentOrdinal,
                   __ATOMIC_RELEASE);
  __atomic_store_n(&hdr->failStop, 0u, __ATOMIC_SEQ_CST);
}

inline void rebaseSharedUploadAndConstRings(
    D9CSharedUploadRingHeader* uploadHdr, D9CSharedConstRingHeader* constHdr,
    const generated::SharedRingRebaseDecision& rebase) noexcept {
  if (uploadHdr) {
    __atomic_store_n(&uploadHdr->consumerCursor, rebase.newUploadConsumerCursor, __ATOMIC_RELEASE);
    __atomic_store_n(&uploadHdr->failStop, 0u, __ATOMIC_SEQ_CST);
  }
  if (constHdr) {
    __atomic_store_n(&constHdr->gpuCompletedCursor, rebase.newConstGpuCompletedCursor,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&constHdr->failStop, 0u, __ATOMIC_SEQ_CST);
  }
}

}  // namespace dxmt9::direct_wire
