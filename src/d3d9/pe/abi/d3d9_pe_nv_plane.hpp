#pragma once

// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics tla=formal/tla/pe/PeNonVolatilePlaneBoundary.tla
//
// F-REC-1.7: Unified Non-Volatile Fast Plane (`PeNonVolatilePlane`) separating
// Plane 1 (`.textnv`, effect <= RingPayload, zero atomics/fences/host escapes)
// from Plane 2 (`.text`, SyncWrite | HostEscape: release fences, slab switch
// commits, chunk flushes, capacity retry, COM refcount swaps, cold fallbacks).

#include "pe/abi/d3d9_pe_volatile_section.hpp"

#include <cstdint>
#include <type_traits>

#if defined(__clang__) || defined(__GNUC__)
#define DXMT9_PE_SYNC_COLD_ATTR __attribute__((noinline, cold))
#define DXMT9_PE_NV_NOINLINE_ATTR __attribute__((noinline))
#else
#define DXMT9_PE_SYNC_COLD_ATTR
#define DXMT9_PE_NV_NOINLINE_ATTR
#endif

#define DXMT9_PE_NV_PLANE_BEGIN DXMT9_PE_EFFECT_RING_PAYLOAD_BEGIN
#define DXMT9_PE_NV_PLANE_END DXMT9_PE_EFFECT_RING_PAYLOAD_END

namespace dxmt9::d3d9::pe {

enum class PeNvVerdict : std::uint8_t {
  CommittedLocal = 0,
  NeedsCommit = 1,
  NeedsFallback = 2,
};

template <typename CommitIntent, typename FallbackReason>
struct PeNvOutcome {
  static_assert(std::is_trivially_copyable_v<CommitIntent>,
                "PeNvOutcome CommitIntent must be trivially copyable POD");
  static_assert(std::is_trivially_copyable_v<FallbackReason>,
                "PeNvOutcome FallbackReason must be trivially copyable POD");

  PeNvVerdict verdict = PeNvVerdict::NeedsFallback;
  CommitIntent commit{};
  FallbackReason fallback{};

  [[nodiscard]] static constexpr PeNvOutcome committedLocal() noexcept {
    PeNvOutcome out{};
    out.verdict = PeNvVerdict::CommittedLocal;
    return out;
  }

  [[nodiscard]] static constexpr PeNvOutcome needsCommit(CommitIntent intent) noexcept {
    PeNvOutcome out{};
    out.verdict = PeNvVerdict::NeedsCommit;
    out.commit = intent;
    return out;
  }

  [[nodiscard]] static constexpr PeNvOutcome needsFallback(FallbackReason reason) noexcept {
    PeNvOutcome out{};
    out.verdict = PeNvVerdict::NeedsFallback;
    out.fallback = reason;
    return out;
  }

  [[nodiscard]] constexpr bool isCommittedLocal() const noexcept {
    return verdict == PeNvVerdict::CommittedLocal;
  }
  [[nodiscard]] constexpr bool isNeedsCommit() const noexcept {
    return verdict == PeNvVerdict::NeedsCommit;
  }
  [[nodiscard]] constexpr bool isNeedsFallback() const noexcept {
    return verdict == PeNvVerdict::NeedsFallback;
  }
};

// --- Domain 1: Buffer Lock / Unlock ---

enum class PeNvBufferLockFallback : std::uint8_t {
  None = 0,
  InvalidArgs = 1,
  NestedLock = 2,
  NeedsProbeOrSlowPath = 3,
  NoRetiredSlab = 4,
};

struct PeNvBufferLockCommitIntent {
  std::uint32_t targetSlab = 0u;
  bool requiresSlabSwitch = false;
};

using PeNvBufferLockOutcome = PeNvOutcome<PeNvBufferLockCommitIntent, PeNvBufferLockFallback>;

enum class PeNvBufferUnlockFallback : std::uint8_t {
  None = 0,
  HasNestedLocks = 1,
  NonDirectMode = 2,
};

struct PeNvBufferUnlockCommitIntent {
  std::uint32_t switchSlab = 0u;
  bool requiresReleaseFence = false;
  bool requiresSlabSwitchCommit = false;
};

using PeNvBufferUnlockOutcome = PeNvOutcome<PeNvBufferUnlockCommitIntent, PeNvBufferUnlockFallback>;

// --- Domain 2: Semantic Batch Append ---

enum class PeNvSemanticAppendFallback : std::uint8_t {
  None = 0,
  PreFlushRequired = 1,
  CapacityExhausted = 2,
  RebaseFailed = 3,
  SettlementFailed = 4,
};

struct PeNvSemanticAppendCommitIntent {
  std::uint32_t appendedRecords = 0u;
  std::uint32_t appendedBytes = 0u;
  bool requiresFlushAfter = false;
  bool requiresCapacityRetry = false;
};

using PeNvSemanticAppendOutcome =
    PeNvOutcome<PeNvSemanticAppendCommitIntent, PeNvSemanticAppendFallback>;

// --- Domain 3: DrawUP ---

enum class PeNvDrawUpFallback : std::uint8_t {
  None = 0,
  InvalidArgs = 1,
  HasPendingQueryOrConst = 2,
  HasSwvpOverride = 3,
  NeedsSyncCommitOrFallback = 4,
};

struct PeNvDrawUpCommitIntent {
  std::uint32_t payloadBytes = 0u;
  bool requiresReleasePublish = false;
  bool requiresFlushAfter = false;
};

using PeNvDrawUpOutcome = PeNvOutcome<PeNvDrawUpCommitIntent, PeNvDrawUpFallback>;

// --- Domain 4: StateBlock Apply ---

enum class PeNvStateBlockApplyFallback : std::uint8_t {
  None = 0,
  Multithreaded = 1,
  UnsupportedCategory = 2,
};

struct PeNvStateBlockApplyCommitIntent {
  std::uint32_t comSlotMask = 0u;
  bool hasComRefSwaps = false;
};

using PeNvStateBlockApplyOutcome =
    PeNvOutcome<PeNvStateBlockApplyCommitIntent, PeNvStateBlockApplyFallback>;

// --- Domain 5: Texture2D Subresource Lock ---

enum class PeNvTextureLockFallback : std::uint8_t {
  None = 0,
  InvalidArgs = 1,
  NeedsBridgeLock = 2,
};

struct PeNvTextureLockCommitIntent {
  std::uint32_t effectiveFlags = 0u;
  std::uint32_t rowPitch = 0u;
  std::uint32_t byteSize = 0u;
  std::uint32_t width = 0u;
  std::uint32_t height = 0u;
  bool needsX8AlphaFill = false;
};

using PeNvTextureLockOutcome = PeNvOutcome<PeNvTextureLockCommitIntent, PeNvTextureLockFallback>;

// --- Domain 6: In-Chunk Draw Fast Plane (F-REC-1.9) ---

enum class PeNvDrawFastFallback : std::uint8_t {
  None = 0,
  UnavailableOrFaults = 1,
  PendingQueryOrUpload = 2,
  EmptyChunkNeedsSlotAttach = 3,
  PrefixCheckRequired = 4,
  UmaCursorRefreshNeeded = 5,
  WideConstSplit = 6,
  CapacityPreFlush = 7,
  AdmissionFailedOrCapacity = 8,
  SettlementPoison = 9,
};

struct PeNvDrawFastCommitIntent {
  std::uint64_t publishedUmaCursor = 0u;
  bool requiresUmaProducerPublish = false;
};

using PeNvDrawFastOutcome = PeNvOutcome<PeNvDrawFastCommitIntent, PeNvDrawFastFallback>;

}  // namespace dxmt9::d3d9::pe
