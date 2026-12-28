#pragma once

// Pure, OS-free flat open-addressed pointer hash table for D3D8 wrapper identity caching.
// Replaces per-object D3D9 ComPrivateData mutex + heap-allocated entries with a single
// device-owned table (`inner9* -> Wrapper*`) using tombstone-preserving probe chains.
//
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.WrapperCacheSemantics tla=formal/tla/d3d8/D3d8WrapperCacheLifetime.tla

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <new>
#include <vector>

namespace dxmt9::d3d8 {

class D3D8WrapperCache final {
public:
  D3D8WrapperCache() = default;
  ~D3D8WrapperCache() = default;

  D3D8WrapperCache(const D3D8WrapperCache&) = delete;
  D3D8WrapperCache& operator=(const D3D8WrapperCache&) = delete;

  std::mutex& mutex() noexcept { return mutex_; }

  [[nodiscard]] void* findLocked(const void* key) const noexcept {
    if (!key || slots_.empty()) return nullptr;
    const std::size_t mask = slots_.size() - 1u;
    std::size_t idx = ptrHash(key) & mask;
    for (;;) {
      const Slot& s = slots_[idx];
      if (s.state == SlotState::Empty) return nullptr;
      if (s.state == SlotState::Occupied && s.key == key) return s.value;
      idx = (idx + 1u) & mask;
    }
  }

  [[nodiscard]] bool insertLocked(const void* key, void* value) noexcept {
    if (!key || !value) return false;
    if (slots_.empty() || (occupied_ + tombstones_ + 1u) * 4u >= slots_.size() * 3u) {
      const std::size_t targetCap = slots_.empty() ? 64u
                                                   : (occupied_ * 4u >= slots_.size()
                                                          ? slots_.size() * 2u
                                                          : slots_.size());
      if (!rehashLocked(targetCap)) return false;
    }
    const std::size_t mask = slots_.size() - 1u;
    std::size_t idx = ptrHash(key) & mask;
    std::size_t firstTombstone = slots_.size();
    for (;;) {
      Slot& s = slots_[idx];
      if (s.state == SlotState::Empty) {
        if (firstTombstone < slots_.size()) {
          Slot& ts = slots_[firstTombstone];
          ts = Slot{.key = key, .value = value, .state = SlotState::Occupied};
          --tombstones_;
        } else {
          s = Slot{.key = key, .value = value, .state = SlotState::Occupied};
        }
        ++occupied_;
        return true;
      }
      if (s.state == SlotState::Occupied) {
        if (s.key == key) {
          s.value = value;
          return true;
        }
      } else if (firstTombstone == slots_.size()) {
        firstTombstone = idx;
      }
      idx = (idx + 1u) & mask;
    }
  }

  bool eraseLocked(const void* key) noexcept {
    if (!key || slots_.empty()) return false;
    const std::size_t mask = slots_.size() - 1u;
    std::size_t idx = ptrHash(key) & mask;
    for (;;) {
      Slot& s = slots_[idx];
      if (s.state == SlotState::Empty) return false;
      if (s.state == SlotState::Occupied && s.key == key) {
        s = Slot{.key = nullptr, .value = nullptr, .state = SlotState::Tombstone};
        --occupied_;
        ++tombstones_;
        return true;
      }
      idx = (idx + 1u) & mask;
    }
  }

  [[nodiscard]] std::size_t sizeLocked() const noexcept { return occupied_; }
  [[nodiscard]] std::size_t capacityLocked() const noexcept { return slots_.size(); }

private:
  enum class SlotState : std::uint8_t {
    Empty = 0u,
    Occupied = 1u,
    Tombstone = 2u,
  };

  struct Slot {
    const void* key = nullptr;
    void* value = nullptr;
    SlotState state = SlotState::Empty;
  };

  [[nodiscard]] static std::size_t ptrHash(const void* p) noexcept {
    std::uintptr_t v = reinterpret_cast<std::uintptr_t>(p) >> 4u;
    v ^= v >> 16u;
    v *= static_cast<std::uintptr_t>(0x9E3779B1u);
    v ^= v >> 15u;
    return static_cast<std::size_t>(v);
  }

  [[nodiscard]] bool rehashLocked(std::size_t newCap) noexcept {
    std::vector<Slot> next;
    try {
      next.resize(newCap);
    } catch (const std::bad_alloc&) {
      return false;
    } catch (...) {
      return false;
    }
    const std::size_t mask = newCap - 1u;
    for (const Slot& s : slots_) {
      if (s.state != SlotState::Occupied) continue;
      std::size_t idx = ptrHash(s.key) & mask;
      while (next[idx].state == SlotState::Occupied) {
        idx = (idx + 1u) & mask;
      }
      next[idx] = s;
    }
    slots_.swap(next);
    tombstones_ = 0u;
    return true;
  }

  std::mutex mutex_{};
  std::vector<Slot> slots_{};
  std::size_t occupied_ = 0u;
  std::size_t tombstones_ = 0u;
};

}  // namespace dxmt9::d3d8
