#pragma once

// @formal-binding: domain=rings lean=Dxmt9Rings.CommandRing tla=formal/tla/rings/DenseResourceIdAndSpscQueue.tla

#include "dxmt9/thread_safety.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <unordered_map>
#include <vector>

namespace dxmt9::d3d9 {

// Device-local dense, generation-tagged slot table for Unix wrapper objects
// (D9CShader, D9CVertexDecl, D9CQuery).
//
// Reads (`findLockFree`) are O(1), wait-free/lock-free array lookups into
// pointer-stable fixed pages. Mutations (`insert`, `erase`) serialize under a
// writer mutex and publish with release semantics so readers never observe
// torn state or ABA-recycled identities (modeled in
// formal/tla/DenseResourceIdAndSpscQueue.tla).
template <typename T>
class DenseDeviceSlotTable {
public:
  static constexpr std::size_t kPageShift = 8u;
  static constexpr std::size_t kPageSize = std::size_t{1u} << kPageShift;  // 256
  static constexpr std::size_t kPageMask = kPageSize - 1u;
  static constexpr std::size_t kMaxPages = 1024u;  // 262,144 concurrent slots
  static constexpr std::uint32_t kMaxGeneration = 0x7fffffffu;

  DenseDeviceSlotTable() = default;
  DenseDeviceSlotTable(const DenseDeviceSlotTable&) = delete;
  DenseDeviceSlotTable& operator=(const DenseDeviceSlotTable&) = delete;

  ~DenseDeviceSlotTable() {
    for (auto& pagePtr : pages_) {
      delete pagePtr.load(std::memory_order_relaxed);
    }
  }

  // Allocates a dense 1-based slot and returns packed `(generation << 32) | (slotIndex + 1)`.
  // Returns 0 on failure (null object or table exhausted).
  std::uint64_t insert(T* object) noexcept {
    if (!object) return 0u;
    std::lock_guard lock(writeMutex_);
    std::uint32_t slotIndex = 0u;
    if (!freeSlots_.empty()) {
      slotIndex = freeSlots_.back();
      freeSlots_.pop_back();
    } else {
      if (nextSlot_ >= kMaxPages * kPageSize) {
        return 0u;
      }
      slotIndex = nextSlot_++;
    }

    const std::size_t pageIdx = static_cast<std::size_t>(slotIndex) >> kPageShift;
    SlotPage* page = pages_[pageIdx].load(std::memory_order_relaxed);
    if (!page) {
      page = new (std::nothrow) SlotPage();
      if (!page) {
        return 0u;
      }
      pages_[pageIdx].store(page, std::memory_order_release);
    }

    auto& slot = page->slots[slotIndex & kPageMask];
    const std::uint64_t curTag = slot.tag.load(std::memory_order_relaxed);
    const std::uint32_t gen = static_cast<std::uint32_t>(curTag >> 1u);
    if ((curTag & 1ull) != 0u || gen == 0u || gen >= kMaxGeneration) {
      return 0u;
    }

    // Release store on ptr synchronizes-with findLockFree()'s acquire load so a
    // concurrent reader observing a reused slot's new ptr is guaranteed under
    // C++11/RC11 to observe the prior erase()'s invalidated tag on re-check.
    slot.ptr.store(object, std::memory_order_release);
    slot.tag.store((static_cast<std::uint64_t>(gen) << 1u) | 1ull, std::memory_order_release);
    return packId(slotIndex, gen);
  }

  // Erases a live slot, monotonically advancing generation to prevent ABA.
  bool erase(std::uint64_t id, const T* expected) noexcept {
    if (id == 0u || !expected) return false;
    const std::uint32_t slotId = static_cast<std::uint32_t>(id & 0xffffffffu);
    const std::uint32_t gen = static_cast<std::uint32_t>(id >> 32u);
    if (slotId == 0u || gen == 0u) return false;
    const std::uint32_t slotIndex = slotId - 1u;
    const std::size_t pageIdx = static_cast<std::size_t>(slotIndex) >> kPageShift;
    if (pageIdx >= kMaxPages) return false;

    std::lock_guard lock(writeMutex_);
    SlotPage* page = pages_[pageIdx].load(std::memory_order_relaxed);
    if (!page) return false;

    auto& slot = page->slots[slotIndex & kPageMask];
    const std::uint64_t expectedTag = (static_cast<std::uint64_t>(gen) << 1u) | 1ull;
    if (slot.tag.load(std::memory_order_relaxed) != expectedTag ||
        slot.ptr.load(std::memory_order_relaxed) != expected) {
      return false;
    }

    const bool retire = (gen >= kMaxGeneration);
    const std::uint32_t nextGen = retire ? kMaxGeneration : (gen + 1u);
    // Clear occupied bit and advance generation BEFORE clearing ptr.
    // The seq_cst fence prevents ARM64 STLR+STR reordering of ptr=nullptr ahead
    // of tag=nextGen, and the release store on ptr pairs with findLockFree().
    slot.tag.store(static_cast<std::uint64_t>(nextGen) << 1u, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    slot.ptr.store(nullptr, std::memory_order_release);
    if (!retire) {
      freeSlots_.push_back(slotIndex);
    }
    return true;
  }

  template <typename Fn>
  void forEachLocked(Fn&& fn) noexcept {
    std::lock_guard lock(writeMutex_);
    for (std::uint32_t slotIndex = 0u; slotIndex < nextSlot_; ++slotIndex) {
      const std::size_t pageIdx = static_cast<std::size_t>(slotIndex) >> kPageShift;
      if (pageIdx >= kMaxPages) break;
      SlotPage* page = pages_[pageIdx].load(std::memory_order_relaxed);
      if (!page) continue;
      auto& slot = page->slots[slotIndex & kPageMask];
      if ((slot.tag.load(std::memory_order_acquire) & 1ull) == 0u) continue;
      if (T* object = slot.ptr.load(std::memory_order_acquire); object != nullptr) {
        fn(object);
      }
    }
  }

  // Lock-free O(1) lookup with generation verification.
  T* findLockFree(std::uint64_t id) const noexcept DXMT9_NONBLOCKING {
    if (id == 0u) return nullptr;
    const std::uint32_t slotId = static_cast<std::uint32_t>(id & 0xffffffffu);
    const std::uint32_t gen = static_cast<std::uint32_t>(id >> 32u);
    if (slotId == 0u || gen == 0u) return nullptr;
    const std::uint32_t slotIndex = slotId - 1u;
    const std::size_t pageIdx = static_cast<std::size_t>(slotIndex) >> kPageShift;
    if (pageIdx >= kMaxPages) return nullptr;

    const SlotPage* page = pages_[pageIdx].load(std::memory_order_acquire);
    if (!page) return nullptr;

    const auto& slot = page->slots[slotIndex & kPageMask];
    const std::uint64_t expectedTag = (static_cast<std::uint64_t>(gen) << 1u) | 1ull;
    if (slot.tag.load(std::memory_order_acquire) != expectedTag) {
      return nullptr;
    }
    // Acquire load on ptr pairs with insert()/erase() release stores and orders
    // the ptr read strictly before the trailing tag re-check under RC11 & ARM64.
    T* result = slot.ptr.load(std::memory_order_acquire);
    if (slot.tag.load(std::memory_order_acquire) != expectedTag) {
      return nullptr;
    }
    return result;
  }

  static constexpr std::uint64_t packId(std::uint32_t slotIndex,
                                        std::uint32_t generation) noexcept {
    return (static_cast<std::uint64_t>(generation) << 32u) |
           (static_cast<std::uint64_t>(slotIndex) + 1u);
  }

private:
  struct Slot {
    // (generation << 1) | occupiedBit. Generation starts at 1.
    std::atomic<std::uint64_t> tag{std::uint64_t{1u} << 1u};
    std::atomic<T*> ptr{nullptr};
  };

  struct SlotPage {
    std::array<Slot, kPageSize> slots{};
  };

  std::array<std::atomic<SlotPage*>, kMaxPages> pages_{};
  std::mutex writeMutex_;
  std::uint32_t nextSlot_ DXMT9_GUARDED_BY(writeMutex_) = 0u;
  std::vector<std::uint32_t> freeSlots_ DXMT9_GUARDED_BY(writeMutex_);
};

// Lock-free-read paged metadata table indexed by dense 1-based core::Handle::value.
// Stores 32-bit trivial metadata (e.g., core::IndexType, texture LOD) in a single
// atomic uint64_t `(1ull << 32) | uint32_t(value)`. Falls back to a mutex-guarded
// map only if handle values ever exceed kInlineCapacity (~1M handles).
template <typename ValueT>
class DenseHandleMetadataTable {
public:
  static_assert(sizeof(ValueT) <= sizeof(std::uint32_t));
  static constexpr std::size_t kPageShift = 9u;
  static constexpr std::size_t kPageSize = std::size_t{1u} << kPageShift;  // 512
  static constexpr std::size_t kPageMask = kPageSize - 1u;
  static constexpr std::size_t kMaxPages = 2048u;
  static constexpr std::uint64_t kInlineCapacity =
      static_cast<std::uint64_t>(kMaxPages) * kPageSize;  // 1,048,576

  DenseHandleMetadataTable() = default;
  DenseHandleMetadataTable(const DenseHandleMetadataTable&) = delete;
  DenseHandleMetadataTable& operator=(const DenseHandleMetadataTable&) = delete;

  ~DenseHandleMetadataTable() {
    for (auto& p : pages_) {
      delete p.load(std::memory_order_relaxed);
    }
  }

  void set(std::uint64_t handleValue, ValueT value) noexcept {
    if (handleValue == 0u) return;
    if (handleValue < kInlineCapacity) {
      const std::size_t pageIdx = static_cast<std::size_t>(handleValue >> kPageShift);
      Page* page = pages_[pageIdx].load(std::memory_order_acquire);
      if (!page) {
        std::lock_guard lock(fallbackMutex_);
        page = pages_[pageIdx].load(std::memory_order_relaxed);
        if (!page) {
          page = new (std::nothrow) Page();
          if (!page) return;
          pages_[pageIdx].store(page, std::memory_order_release);
        }
      }
      const std::uint64_t packed = (std::uint64_t{1u} << 32u) | static_cast<std::uint32_t>(value);
      page->entries[static_cast<std::size_t>(handleValue) & kPageMask].store(
          packed, std::memory_order_release);
      return;
    }
    std::lock_guard lock(fallbackMutex_);
    overflow_[handleValue] = value;
  }

  void erase(std::uint64_t handleValue) noexcept {
    if (handleValue == 0u) return;
    if (handleValue < kInlineCapacity) {
      const std::size_t pageIdx = static_cast<std::size_t>(handleValue >> kPageShift);
      Page* page = pages_[pageIdx].load(std::memory_order_acquire);
      if (page) {
        page->entries[static_cast<std::size_t>(handleValue) & kPageMask].store(
            0u, std::memory_order_release);
      }
      return;
    }
    std::lock_guard lock(fallbackMutex_);
    overflow_.erase(handleValue);
  }

  bool findLockFree(std::uint64_t handleValue, ValueT& out) const noexcept {
    if (handleValue == 0u) return false;
    if (handleValue < kInlineCapacity) {
      const std::size_t pageIdx = static_cast<std::size_t>(handleValue >> kPageShift);
      const Page* page = pages_[pageIdx].load(std::memory_order_acquire);
      if (!page) return false;
      const std::uint64_t packed =
          page->entries[static_cast<std::size_t>(handleValue) & kPageMask].load(
              std::memory_order_acquire);
      if ((packed >> 32u) == 0u) return false;
      out = static_cast<ValueT>(static_cast<std::uint32_t>(packed & 0xffffffffu));
      return true;
    }
    std::lock_guard lock(fallbackMutex_);
    const auto it = overflow_.find(handleValue);
    if (it == overflow_.end()) return false;
    out = it->second;
    return true;
  }

private:
  struct Page {
    std::array<std::atomic<std::uint64_t>, kPageSize> entries{};
  };

  std::array<std::atomic<Page*>, kMaxPages> pages_{};
  mutable std::mutex fallbackMutex_;
  std::unordered_map<std::uint64_t, ValueT> overflow_ DXMT9_GUARDED_BY(fallbackMutex_);
};

}  // namespace dxmt9::d3d9
