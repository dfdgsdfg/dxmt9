#pragma once
// @formal-binding: domain=pass_lowering lean=Dxmt9Semantics.TbdrPassKernelSemantics tla=formal/tla/direct_wire/TbdrDeferredHazardAndAlias.tla

#include "generated/dxmt9_tbdr_pass_tables.generated.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace dxmt9::direct_wire {

// Cross-frame transient surface ledger (TLA+: Metal4ArchiveAndCrossFrameElision).
//
// Zero-allocation open-addressed table (hot encode-thread DOD) tracking
// per-owning-texture aspect history (0=color, 1=depth, 2=stencil) across
// Present boundaries. An aspect becomes eligible for Present-boundary
// MTLStoreActionDontCare elision ONLY after it has been observed full-cleared
// before any load/sample/copy/readback for >= kMinConsecutiveFrames consecutive
// frames without EVER being read before clear.
//
// Fail-safe invariant:
// - If an aspect is EVER read/loaded/sampled/copied/presented before being
//   full-cleared within a frame, `everReadBeforeClear` becomes permanently true
//   and `consecutiveClearFirstFrames` resets to 0.
// - If a tracked aspect is not touched at all during a frame, its consecutive
//   streak resets to 0 so static/cached textures never become falsely eligible.
class CrossFrameTransientLedger {
public:
  static constexpr std::uint8_t kMinConsecutiveFrames = 3u;
  static constexpr std::size_t kMaxTrackedEntries = 1024u;
  static constexpr std::size_t kTableCapacity = 2048u;  // power-of-2, max 50% load factor

  struct AspectState {
    std::uint8_t consecutiveClearFirstFrames = 0u;
    bool touchedThisFrame = false;
    bool everReadBeforeClear = false;
  };

  struct SurfaceEntry {
    std::uint64_t owningId = 0u;  // 0 = empty slot
    std::array<AspectState, 3> aspect{};
  };

  void noteFullClear(std::uint64_t owningId, std::uint8_t aspectMask) noexcept {
    if (owningId == 0u || (aspectMask & 0x7u) == 0u) return;
    SurfaceEntry* entry = findOrInsert(owningId);
    if (!entry) return;
    for (std::uint8_t a = 0u; a < 3u; ++a) {
      if ((aspectMask & (1u << a)) == 0u) continue;
      auto& st = entry->aspect[a];
      const auto next = generated::crossFrameNoteFullClearFlat(
          st.consecutiveClearFirstFrames, st.everReadBeforeClear);
      st = {next.consecutiveClearFirstFrames, next.touchedThisFrame, next.everReadBeforeClear};
    }
  }

  void noteReadOrLoad(std::uint64_t owningId, std::uint8_t aspectMask) noexcept {
    if (owningId == 0u || (aspectMask & 0x7u) == 0u) return;
    SurfaceEntry* entry = findOrInsert(owningId);
    if (!entry) return;
    for (std::uint8_t a = 0u; a < 3u; ++a) {
      if ((aspectMask & (1u << a)) == 0u) continue;
      auto& st = entry->aspect[a];
      const auto next = generated::crossFrameNoteReadOrLoadFlat(
          st.consecutiveClearFirstFrames, st.touchedThisFrame, st.everReadBeforeClear);
      st = {next.consecutiveClearFirstFrames, next.touchedThisFrame, next.everReadBeforeClear};
    }
  }

  void noteReadOrLoadIfTracked(std::uint64_t owningId, std::uint8_t aspectMask) noexcept {
    if (owningId == 0u || (aspectMask & 0x7u) == 0u || count_ == 0u) return;
    SurfaceEntry* entry = findSlot(owningId);
    if (!entry) return;
    for (std::uint8_t a = 0u; a < 3u; ++a) {
      if ((aspectMask & (1u << a)) == 0u) continue;
      auto& st = entry->aspect[a];
      const auto next = generated::crossFrameNoteReadOrLoadFlat(
          st.consecutiveClearFirstFrames, st.touchedThisFrame, st.everReadBeforeClear);
      st = {next.consecutiveClearFirstFrames, next.touchedThisFrame, next.everReadBeforeClear};
    }
  }

  // Unconditionally pin an aspect against cross-frame store elision (used when
  // a pass both clears/attaches and samples the same owning texture, or when a
  // feedback loop is detected).
  void noteFeedbackOrHazardRead(std::uint64_t owningId, std::uint8_t aspectMask) noexcept {
    if (owningId == 0u || (aspectMask & 0x7u) == 0u) return;
    SurfaceEntry* entry = findOrInsert(owningId);
    if (!entry) return;
    for (std::uint8_t a = 0u; a < 3u; ++a) {
      if ((aspectMask & (1u << a)) == 0u) continue;
      auto& st = entry->aspect[a];
      const auto next = generated::crossFrameNoteFeedbackOrHazardFlat();
      st = {next.consecutiveClearFirstFrames, next.touchedThisFrame, next.everReadBeforeClear};
    }
  }

  void advanceFrame() noexcept {
    if (count_ == 0u) return;
    for (std::size_t idx = 0u; idx < count_; ++idx) {
      auto& entry = table_[occupiedSlots_[idx]];
      for (std::uint8_t a = 0u; a < 3u; ++a) {
        auto& st = entry.aspect[a];
        const auto next = generated::crossFrameAdvanceFrameFlat(
            st.consecutiveClearFirstFrames, st.touchedThisFrame, st.everReadBeforeClear);
        st = {next.consecutiveClearFirstFrames, next.touchedThisFrame, next.everReadBeforeClear};
      }
    }
  }

  std::uint8_t eligibleDiscardMask(std::uint64_t owningId, bool allowColor,
                                   bool allowDepthStencil) const noexcept {
    if (owningId == 0u || count_ == 0u) return 0u;
    const SurfaceEntry* entry = findSlot(owningId);
    if (!entry) return 0u;
    return generated::crossFrameEligibleDiscardMask(
        allowColor, allowDepthStencil,
        generated::crossFrameAspectEligibleDiscard(entry->aspect[0].consecutiveClearFirstFrames,
                                                   entry->aspect[0].everReadBeforeClear),
        generated::crossFrameAspectEligibleDiscard(entry->aspect[1].consecutiveClearFirstFrames,
                                                   entry->aspect[1].everReadBeforeClear),
        generated::crossFrameAspectEligibleDiscard(entry->aspect[2].consecutiveClearFirstFrames,
                                                   entry->aspect[2].everReadBeforeClear));
  }

  bool isPinnedReadBeforeClear(std::uint64_t owningId, std::uint8_t aspectIdx) const noexcept {
    if (aspectIdx >= 3u) return true;
    const SurfaceEntry* entry = findSlot(owningId);
    return entry != nullptr && entry->aspect[aspectIdx].everReadBeforeClear;
  }

  std::uint8_t streakFor(std::uint64_t owningId, std::uint8_t aspectIdx) const noexcept {
    if (aspectIdx >= 3u) return 0u;
    const SurfaceEntry* entry = findSlot(owningId);
    return entry == nullptr ? 0u : entry->aspect[aspectIdx].consecutiveClearFirstFrames;
  }

  std::size_t trackedCount() const noexcept { return count_; }
  void reset() noexcept {
    for (std::size_t idx = 0u; idx < count_; ++idx) {
      table_[occupiedSlots_[idx]] = SurfaceEntry{};
    }
    count_ = 0u;
  }

private:
  static constexpr std::size_t kTableMask = kTableCapacity - 1u;

  static std::size_t hashId(std::uint64_t owningId) noexcept {
    owningId ^= owningId >> 33u;
    owningId *= 0xff51afd7ed558ccdull;
    owningId ^= owningId >> 33u;
    return static_cast<std::size_t>(owningId) & kTableMask;
  }

  SurfaceEntry* findSlot(std::uint64_t owningId) noexcept {
    if (owningId == 0u || count_ == 0u) return nullptr;
    std::size_t slot = hashId(owningId);
    for (std::size_t probes = 0u; probes < kTableCapacity; ++probes) {
      const std::uint64_t key = table_[slot].owningId;
      if (key == owningId) return &table_[slot];
      if (key == 0u) return nullptr;
      slot = (slot + 1u) & kTableMask;
    }
    return nullptr;
  }

  const SurfaceEntry* findSlot(std::uint64_t owningId) const noexcept {
    if (owningId == 0u || count_ == 0u) return nullptr;
    std::size_t slot = hashId(owningId);
    for (std::size_t probes = 0u; probes < kTableCapacity; ++probes) {
      const std::uint64_t key = table_[slot].owningId;
      if (key == owningId) return &table_[slot];
      if (key == 0u) return nullptr;
      slot = (slot + 1u) & kTableMask;
    }
    return nullptr;
  }

  SurfaceEntry* findOrInsert(std::uint64_t owningId) noexcept {
    std::size_t slot = hashId(owningId);
    for (std::size_t probes = 0u; probes < kTableCapacity; ++probes) {
      const std::uint64_t key = table_[slot].owningId;
      if (key == owningId) return &table_[slot];
      if (key == 0u) {
        if (count_ >= kMaxTrackedEntries) return nullptr;
        table_[slot] = SurfaceEntry{};
        table_[slot].owningId = owningId;
        occupiedSlots_[count_++] = static_cast<std::uint16_t>(slot);
        return &table_[slot];
      }
      slot = (slot + 1u) & kTableMask;
    }
    return nullptr;
  }

  std::array<SurfaceEntry, kTableCapacity> table_{};
  std::array<std::uint16_t, kMaxTrackedEntries> occupiedSlots_{};
  std::size_t count_ = 0u;
};

}  // namespace dxmt9::direct_wire
