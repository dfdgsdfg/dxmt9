#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace dxmt9::direct_wire {

// Cross-frame transient surface ledger (TLA+: Metal4ArchiveAndCrossFrameElision).
//
// Tracks per-owning-texture aspect history (0=color, 1=depth, 2=stencil) across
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

  struct AspectState {
    std::uint8_t consecutiveClearFirstFrames = 0u;
    bool touchedThisFrame = false;
    bool everReadBeforeClear = false;
  };

  struct SurfaceEntry {
    std::array<AspectState, 3> aspect{};
  };

  void noteFullClear(std::uint64_t owningId, std::uint8_t aspectMask) noexcept {
    if (owningId == 0u || (aspectMask & 0x7u) == 0u) return;
    SurfaceEntry* entry = findOrInsert(owningId);
    if (!entry) return;
    for (std::uint8_t a = 0u; a < 3u; ++a) {
      if ((aspectMask & (1u << a)) == 0u) continue;
      auto& st = entry->aspect[a];
      if (!st.touchedThisFrame) {
        st.touchedThisFrame = true;
      }
    }
  }

  void noteReadOrLoad(std::uint64_t owningId, std::uint8_t aspectMask) noexcept {
    if (owningId == 0u || (aspectMask & 0x7u) == 0u) return;
    SurfaceEntry* entry = findOrInsert(owningId);
    if (!entry) return;
    for (std::uint8_t a = 0u; a < 3u; ++a) {
      if ((aspectMask & (1u << a)) == 0u) continue;
      auto& st = entry->aspect[a];
      if (!st.touchedThisFrame) {
        st.touchedThisFrame = true;
        st.everReadBeforeClear = true;
        st.consecutiveClearFirstFrames = 0u;
      }
    }
  }

  void noteReadOrLoadIfTracked(std::uint64_t owningId, std::uint8_t aspectMask) noexcept {
    if (owningId == 0u || (aspectMask & 0x7u) == 0u || entries_.empty()) return;
    const auto it = entries_.find(owningId);
    if (it == entries_.end()) return;
    for (std::uint8_t a = 0u; a < 3u; ++a) {
      if ((aspectMask & (1u << a)) == 0u) continue;
      auto& st = it->second.aspect[a];
      if (!st.touchedThisFrame) {
        st.touchedThisFrame = true;
        st.everReadBeforeClear = true;
        st.consecutiveClearFirstFrames = 0u;
      }
    }
  }

  void advanceFrame() noexcept {
    for (auto& [_, entry] : entries_) {
      for (std::uint8_t a = 0u; a < 3u; ++a) {
        auto& st = entry.aspect[a];
        if (st.touchedThisFrame) {
          if (!st.everReadBeforeClear && st.consecutiveClearFirstFrames < 255u) {
            ++st.consecutiveClearFirstFrames;
          }
          st.touchedThisFrame = false;
        } else {
          // Untouched across an entire frame: reset streak so cached/static
          // textures that are updated intermittently never elide stores.
          st.consecutiveClearFirstFrames = 0u;
        }
      }
    }
  }

  std::uint8_t eligibleDiscardMask(std::uint64_t owningId, bool allowColor,
                                   bool allowDepthStencil) const noexcept {
    if (owningId == 0u || entries_.empty()) return 0u;
    const auto it = entries_.find(owningId);
    if (it == entries_.end()) return 0u;
    std::uint8_t mask = 0u;
    if (allowColor) {
      const auto& c = it->second.aspect[0];
      if (!c.everReadBeforeClear && c.consecutiveClearFirstFrames >= kMinConsecutiveFrames) {
        mask |= 1u;
      }
    }
    if (allowDepthStencil) {
      const auto& d = it->second.aspect[1];
      if (!d.everReadBeforeClear && d.consecutiveClearFirstFrames >= kMinConsecutiveFrames) {
        mask |= 2u;
      }
      const auto& s = it->second.aspect[2];
      if (!s.everReadBeforeClear && s.consecutiveClearFirstFrames >= kMinConsecutiveFrames) {
        mask |= 4u;
      }
    }
    return mask;
  }

  bool isPinnedReadBeforeClear(std::uint64_t owningId, std::uint8_t aspectIdx) const noexcept {
    if (aspectIdx >= 3u) return true;
    const auto it = entries_.find(owningId);
    return it != entries_.end() && it->second.aspect[aspectIdx].everReadBeforeClear;
  }

  std::uint8_t streakFor(std::uint64_t owningId, std::uint8_t aspectIdx) const noexcept {
    if (aspectIdx >= 3u) return 0u;
    const auto it = entries_.find(owningId);
    return it == entries_.end() ? 0u : it->second.aspect[aspectIdx].consecutiveClearFirstFrames;
  }

  std::size_t trackedCount() const noexcept { return entries_.size(); }
  void reset() noexcept { entries_.clear(); }

private:
  SurfaceEntry* findOrInsert(std::uint64_t owningId) noexcept {
    const auto it = entries_.find(owningId);
    if (it != entries_.end()) return &it->second;
    if (entries_.size() >= kMaxTrackedEntries) return nullptr;
    return &entries_.emplace(owningId, SurfaceEntry{}).first->second;
  }

  std::unordered_map<std::uint64_t, SurfaceEntry> entries_;
};

}  // namespace dxmt9::direct_wire
