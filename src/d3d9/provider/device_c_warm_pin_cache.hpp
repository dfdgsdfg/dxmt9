#pragma once

#include "../wire/device_c_chunk_schema.hpp"
#include "../dxmt9/metal/dxmt9_direct_wire_storage.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace dxmt9::d3d9 {

// Unix-side DirectWire warm pin cache. Keeps 1 retained COM/wrapper reference
// per recently seen {kind, generation, objectId} across chunks on the fast
// direct ingress path so repeated chunks reuse cached raw wrapper pointers
// without re-acquiring WireObjectRegistry's mutex or bouncing AddRef/Release.
//
// Invariants (verified in specs/verification/tla/DirectWireWarmPinCache.tla):
// 1. An entry with `activeCaptures > 0` or `lastUsedSeqId > completedSeqId`
//    is NEVER evicted or swept.
// 2. Evicted/swept/drained object Release() callbacks are invoked strictly AFTER
//    releasing `mutex_` so lock ordering cannot invert with wrapper teardown.
// 3. `drainAll()` runs only after the GPU queue has drained idle (Reset / ~D9CDevice).
class DirectWireWarmPinCache {
public:
  static constexpr std::size_t kCapacity = 4096u;
  static constexpr std::size_t kMaxProbes = 4u;
  static_assert((kCapacity & (kCapacity - 1u)) == 0u);

  struct Stats {
    std::uint64_t hits = 0u;
    std::uint64_t misses = 0u;
    std::uint64_t evictions = 0u;
    std::size_t liveEntries = 0u;
  };

  ~DirectWireWarmPinCache() { drainAll(); }

  void lookupAndBeginCapture(
      std::span<const D9CCommandChunkWireHandleEntry> wireHandles, std::vector<void*>& outObjects,
      std::vector<std::uint8_t>& outWarmHit, std::vector<std::uint32_t>& outTouchedSlots,
      std::vector<std::size_t>& outUniqueMissIndices, std::vector<std::size_t>& outMissGroupIndex,
      std::vector<D9CCommandChunkWireHandleEntry>& outUniqueMissEntries) noexcept {
    const std::size_t count = wireHandles.size();
    outObjects.assign(count, nullptr);
    outWarmHit.assign(count, 0u);
    outMissGroupIndex.assign(count, static_cast<std::size_t>(-1));
    outUniqueMissIndices.clear();
    outUniqueMissEntries.clear();
    if (count == 0u) return;

    std::lock_guard lock(mutex_);
    const std::uint64_t gen = ++captureGen_;
    for (std::size_t i = 0u; i < count; ++i) {
      const auto& h = wireHandles[i];
      std::uint32_t hitSlot = 0u;
      if (findLocked(h.kind, h.generation, h.objectId, hitSlot)) {
        auto& e = entries_[hitSlot];
        if (e.lastTouchedCaptureGen != gen) {
          e.lastTouchedCaptureGen = gen;
          ++e.activeCaptures;
          e.idlePresents = 0u;
          outTouchedSlots.push_back(hitSlot);
        }
        outObjects[i] = e.object;
        outWarmHit[i] = 1u;
        ++hits_;
        continue;
      }
      ++misses_;
      std::size_t existingGroup = static_cast<std::size_t>(-1);
      for (std::size_t m = 0u; m < outUniqueMissEntries.size(); ++m) {
        const auto& u = outUniqueMissEntries[m];
        if (u.kind == h.kind && u.generation == h.generation && u.objectId == h.objectId) {
          existingGroup = m;
          break;
        }
      }
      if (existingGroup == static_cast<std::size_t>(-1)) {
        existingGroup = outUniqueMissEntries.size();
        outUniqueMissIndices.push_back(i);
        outUniqueMissEntries.push_back(h);
      }
      outMissGroupIndex[i] = existingGroup;
    }
  }

  using ThunkFn = direct_wire::DirectWireOwner::Release (*)(std::uint32_t) noexcept;

  void insertMissesAndBeginCapture(std::span<const D9CCommandChunkWireHandleEntry> wireHandles,
                                   const std::vector<std::size_t>& uniqueMissIndices,
                                   const std::vector<void*>& resolvedUniqueObjects, ThunkFn thunkFn,
                                   std::uint64_t completedSeqId, std::vector<void*>& outObjects,
                                   std::vector<std::uint8_t>& outWarmHit,
                                   std::vector<std::uint32_t>& outTouchedSlots,
                                   const std::vector<std::size_t>& missGroupIndex,
                                   std::vector<std::uint8_t>& outAttachFallbackOwner) noexcept {
    const std::size_t total = wireHandles.size();
    const std::size_t uniqueCount = uniqueMissIndices.size();
    outAttachFallbackOwner.assign(total, 0u);
    if (uniqueCount == 0u) return;

    struct PendingRelease {
      void* object = nullptr;
      direct_wire::DirectWireOwner::Release release = nullptr;
    };
    std::vector<PendingRelease> toRelease;
    std::vector<std::uint8_t> groupCached(uniqueCount, 0u);
    {
      std::lock_guard lock(mutex_);
      for (std::size_t m = 0u; m < uniqueCount; ++m) {
        const auto& h = wireHandles[uniqueMissIndices[m]];
        void* obj = resolvedUniqueObjects[m];
        const auto relFn = thunkFn(h.kind);
        if (!obj || !relFn) continue;

        std::uint32_t slot = 0u;
        if (findLocked(h.kind, h.generation, h.objectId, slot)) {
          auto& e = entries_[slot];
          ++e.activeCaptures;
          e.idlePresents = 0u;
          outTouchedSlots.push_back(slot);
          toRelease.push_back({obj, relFn});
          groupCached[m] = 1u;
          continue;
        }

        const std::size_t base = hashKey(h.kind, h.generation, h.objectId);
        std::size_t emptySlot = kCapacity;
        std::size_t evictSlot = kCapacity;
        std::uint64_t oldestSeq = std::numeric_limits<std::uint64_t>::max();
        for (std::size_t p = 0u; p < kMaxProbes; ++p) {
          const std::size_t idx = (base + p) & (kCapacity - 1u);
          const auto& e = entries_[idx];
          if (!e.occupied) {
            emptySlot = idx;
            break;
          }
          if (e.activeCaptures == 0u && e.lastUsedSeqId <= completedSeqId &&
              e.lastUsedSeqId < oldestSeq) {
            oldestSeq = e.lastUsedSeqId;
            evictSlot = idx;
          }
        }
        const std::size_t chosen = emptySlot < kCapacity ? emptySlot : evictSlot;
        if (chosen < kCapacity) {
          auto& dst = entries_[chosen];
          if (dst.occupied) {
            toRelease.push_back({dst.object, dst.release});
            ++evictions_;
            --liveEntries_;
          }
          dst.objectId = h.objectId;
          dst.object = obj;
          dst.release = relFn;
          dst.lastUsedSeqId = 0u;
          dst.lastTouchedCaptureGen = 0u;
          dst.kind = h.kind;
          dst.generation = h.generation;
          dst.activeCaptures = 1u;
          dst.idlePresents = 0u;
          dst.occupied = true;
          ++liveEntries_;
          outTouchedSlots.push_back(static_cast<std::uint32_t>(chosen));
          groupCached[m] = 1u;
        } else {
          // Probe bucket saturated with active/in-flight handles: transfer the
          // single retained reference for this unique handle to the first
          // occurrence's DirectWireOwner.
          outAttachFallbackOwner[uniqueMissIndices[m]] = 1u;
        }
      }
    }

    for (const auto& pr : toRelease) {
      if (pr.object && pr.release) pr.release(pr.object);
    }

    for (std::size_t i = 0u; i < total; ++i) {
      const std::size_t group = missGroupIndex[i];
      if (group == static_cast<std::size_t>(-1)) continue;
      outObjects[i] = resolvedUniqueObjects[group];
      outWarmHit[i] = groupCached[group];
    }
  }

  void finishCapture(std::span<const std::uint32_t> touchedSlots, std::uint64_t admittedSeq,
                     bool accepted) noexcept {
    if (touchedSlots.empty()) return;
    std::lock_guard lock(mutex_);
    for (const std::uint32_t slot : touchedSlots) {
      if (slot >= kCapacity) continue;
      auto& e = entries_[slot];
      if (!e.occupied || e.activeCaptures == 0u) continue;
      --e.activeCaptures;
      if (accepted && admittedSeq > e.lastUsedSeqId) {
        e.lastUsedSeqId = admittedSeq;
      }
    }
  }

  void sweepIdle(std::uint64_t completedSeqId, std::uint8_t maxIdlePresents = 2u) noexcept {
    struct PendingRelease {
      void* object = nullptr;
      direct_wire::DirectWireOwner::Release release = nullptr;
    };
    std::vector<PendingRelease> toRelease;
    {
      std::lock_guard lock(mutex_);
      for (auto& e : entries_) {
        if (!e.occupied || e.activeCaptures != 0u || e.lastUsedSeqId > completedSeqId) {
          continue;
        }
        if (e.idlePresents < 255u) {
          ++e.idlePresents;
        }
        if (e.idlePresents >= maxIdlePresents) {
          toRelease.push_back({e.object, e.release});
          e = {};
          --liveEntries_;
          ++evictions_;
        }
      }
    }
    for (const auto& pr : toRelease) {
      if (pr.object && pr.release) pr.release(pr.object);
    }
  }

  void drainAll() noexcept {
    struct PendingRelease {
      void* object = nullptr;
      direct_wire::DirectWireOwner::Release release = nullptr;
    };
    std::vector<PendingRelease> toRelease;
    {
      std::lock_guard lock(mutex_);
      for (auto& e : entries_) {
        if (!e.occupied) continue;
        toRelease.push_back({e.object, e.release});
        e = {};
      }
      liveEntries_ = 0u;
    }
    for (const auto& pr : toRelease) {
      if (pr.object && pr.release) pr.release(pr.object);
    }
  }

  Stats stats() const noexcept {
    std::lock_guard lock(mutex_);
    return {
        .hits = hits_,
        .misses = misses_,
        .evictions = evictions_,
        .liveEntries = liveEntries_,
    };
  }

private:
  struct Entry {
    std::uint64_t objectId = 0u;
    void* object = nullptr;
    direct_wire::DirectWireOwner::Release release = nullptr;
    std::uint64_t lastUsedSeqId = 0u;
    std::uint64_t lastTouchedCaptureGen = 0u;
    std::uint32_t kind = 0u;
    std::uint32_t generation = 0u;
    std::uint32_t activeCaptures = 0u;
    std::uint8_t idlePresents = 0u;
    bool occupied = false;
  };

  static constexpr std::size_t hashKey(std::uint32_t kind, std::uint32_t generation,
                                       std::uint64_t objectId) noexcept {
    std::uint64_t x = objectId ^ (static_cast<std::uint64_t>(kind) << 40u) ^
                      static_cast<std::uint64_t>(generation);
    x ^= x >> 30u;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27u;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31u;
    return static_cast<std::size_t>(x) & (kCapacity - 1u);
  }

  bool findLocked(std::uint32_t kind, std::uint32_t generation, std::uint64_t objectId,
                  std::uint32_t& outSlot) const noexcept {
    const std::size_t base = hashKey(kind, generation, objectId);
    for (std::size_t p = 0u; p < kMaxProbes; ++p) {
      const std::size_t idx = (base + p) & (kCapacity - 1u);
      const auto& e = entries_[idx];
      if (e.occupied && e.kind == kind && e.generation == generation && e.objectId == objectId) {
        outSlot = static_cast<std::uint32_t>(idx);
        return true;
      }
    }
    return false;
  }

  mutable std::mutex mutex_{};
  std::array<Entry, kCapacity> entries_{};
  std::uint64_t captureGen_ = 0u;
  std::uint64_t hits_ = 0u;
  std::uint64_t misses_ = 0u;
  std::uint64_t evictions_ = 0u;
  std::size_t liveEntries_ = 0u;
};

}  // namespace dxmt9::d3d9
