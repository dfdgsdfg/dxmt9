#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace dxmt9::d3d9::pe {

// Container-owned canonical COM subresource table (D3D9 subresource contract:
// GetSurfaceLevel / GetCubeMapSurface / GetVolumeLevel return one stable COM
// object per (container, subresource) for the container's lifetime and
// delegate AddRef/Release to the container).
//
// Fast path for `index < InlineSlots` is a single acquire load with no lock.
// First-time creation is serialized under `mutex_`. Destruction runs only from
// the container's destructor when its refcount has reached zero.
template <typename Interface, std::size_t InlineSlots = 16u>
class ContainerSubresourceTable {
public:
  ContainerSubresourceTable() noexcept {
    for (auto& slot : inlineSlots_) {
      slot.store(nullptr, std::memory_order_relaxed);
    }
  }

  ContainerSubresourceTable(const ContainerSubresourceTable&) = delete;
  ContainerSubresourceTable& operator=(const ContainerSubresourceTable&) = delete;

  template <typename CreateFn, typename DestroyFn>
  Interface* getOrCreate(std::uint32_t index, CreateFn&& create, DestroyFn&& destroy) noexcept {
    if (index < InlineSlots) {
      if (auto* cached = inlineSlots_[index].load(std::memory_order_acquire)) {
        return cached;
      }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (index < InlineSlots) {
      if (auto* cached = inlineSlots_[index].load(std::memory_order_relaxed)) {
        return cached;
      }
      Interface* created = create();
      if (!created) return nullptr;
      inlineSlots_[index].store(created, std::memory_order_release);
      return created;
    }
    if (const auto it = overflow_.find(index); it != overflow_.end()) {
      return it->second;
    }
    Interface* created = create();
    if (!created) return nullptr;
    try {
      overflow_.emplace(index, created);
      return created;
    } catch (...) {
      destroy(created);
      return nullptr;
    }
  }

  template <typename DestroyFn>
  void destroyAll(DestroyFn&& destroy) noexcept {
    for (auto& slot : inlineSlots_) {
      if (auto* entry = slot.exchange(nullptr, std::memory_order_relaxed)) {
        destroy(entry);
      }
    }
    for (auto& [index, entry] : overflow_) {
      (void)index;
      if (entry) destroy(entry);
    }
    overflow_.clear();
  }

private:
  std::array<std::atomic<Interface*>, InlineSlots> inlineSlots_{};
  std::mutex mutex_{};
  std::unordered_map<std::uint32_t, Interface*> overflow_{};
};

// Per-(container, subresource) memo for resolved level-surface handles.
//
// `dxmt9c_texture_get_surface_level` is not a getter: the unix side allocates a
// fresh `D9CSurface` handle, inserts a fresh wire-registry identity, and — when
// the owning `core::Texture`'s weak per-level cache has expired — builds a new
// backend surface for the subresource. An app that re-fetches a level every
// frame therefore pays that whole round trip per call. The resolved handle is
// otherwise immutable for the owning PE wrapper's lifetime, so the wrapper
// resolves it once and hands out borrowed references.
//
// This class is the pure, allocation-bounded part of that policy: it owns no
// handles and performs no bridge calls. The container does the crossing on a
// miss, stores the result here, and releases every stored entry exactly once
// from its own destructor via `releaseAll`.
template <typename Entry>
class LevelSurfaceCache {
public:
  // Subresource indices at or above this bound are never memoized. D3D9 tops
  // out at 15 mip levels (6 * 15 for a cube), so the bound only exists so a
  // bogus index from the app cannot size the slot vector; such calls fall back
  // to the owning per-call path.
  static constexpr std::uint32_t kMaxCachedIndex = 1024u;

  static constexpr bool cacheable(std::uint32_t index) noexcept { return index < kMaxCachedIndex; }

  // Resolved entry for `index`, or nullptr when the index has not been resolved
  // yet or is outside the cacheable window. Pointer stability across concurrent
  // `store()` calls is guaranteed by `std::deque`.
  const Entry* find(std::uint32_t index) const noexcept {
    if (!cacheable(index)) {
      return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (index >= slots_.size()) {
      return nullptr;
    }
    const auto& slot = slots_[index];
    return slot.resolved ? &slot.entry : nullptr;
  }

  // Memoizes `entry` at `index`. Returns the stored entry, or nullptr when the
  // index is not cacheable or the slot container could not grow — in which case
  // the caller still owns `entry` and must release it itself. An occupied slot
  // is never overwritten: the already-stored entry is returned and the caller
  // must release the duplicate it just resolved.
  const Entry* store(std::uint32_t index, Entry entry) {
    if (!cacheable(index)) {
      return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (index >= slots_.size()) {
      try {
        slots_.resize(static_cast<std::size_t>(index) + 1u);
      } catch (...) {
        return nullptr;
      }
    }
    auto& slot = slots_[index];
    if (slot.resolved) {
      return &slot.entry;
    }
    slot.entry = std::move(entry);
    slot.resolved = true;
    ++resolved_;
    return &slot.entry;
  }

  // Invokes `release(Entry&)` once for every resolved entry, then empties the
  // cache. Safe on an empty cache and safe to call twice.
  template <typename ReleaseFn>
  void releaseAll(ReleaseFn&& release) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& slot : slots_) {
      if (!slot.resolved) {
        continue;
      }
      slot.resolved = false;
      release(slot.entry);
    }
    slots_.clear();
    resolved_ = 0u;
  }

  std::size_t resolvedCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return resolved_;
  }

private:
  struct Slot {
    Entry entry{};
    bool resolved = false;
  };

  mutable std::mutex mutex_{};
  std::deque<Slot> slots_{};
  std::size_t resolved_ = 0u;
};

}  // namespace dxmt9::d3d9::pe
