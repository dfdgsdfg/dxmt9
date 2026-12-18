#pragma once

// Flat open-addressed DOD + direct-mapped L0 caches for the hot encode thread.
// Eliminates per-entry heap node allocations and pointer chasing of
// `std::unordered_map` on `localSamplerCache_`, `localDepthStencilCache_`,
// and `shaderUsageCache_`.

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

namespace dxmt9::direct_wire {

inline std::uint64_t mixCacheHash64(std::uint64_t x) noexcept {
  x ^= x >> 33u;
  x *= 0xff51afd7ed558ccdull;
  x ^= x >> 33u;
  x *= 0xc4ceb9fe1a85ec53ull;
  x ^= x >> 33u;
  return x ? x : 1ull;
}

// Flat open-addressed hash cache with a direct-mapped L0 tag/index filter.
// Supports move-only values (`metal_base::SharedObjC<...>`) with zero per-entry heap nodes.
template <typename Key, typename Value, typename HashFn, std::size_t L0Slots = 16u>
class FlatOpenHashCache {
  static_assert((L0Slots & (L0Slots - 1u)) == 0u && L0Slots > 0u, "L0Slots must be a power of 2");

public:
  FlatOpenHashCache() = default;

  void reserve(std::size_t expectedEntries) {
    std::size_t cap = 64u;
    const std::size_t need = expectedEntries + (expectedEntries / 2u) + 8u;
    while (cap < need)
      cap <<= 1u;
    if (cap > slots_.size()) {
      rehash(cap);
    }
  }

  std::size_t size() const noexcept { return count_; }
  std::size_t capacity() const noexcept { return slots_.size(); }

  void clear() noexcept {
    for (auto& s : slots_) {
      if (s.hash != 0u) {
        s.hash = 0u;
        s.key = Key{};
        s.value = Value{};
      }
    }
    count_ = 0u;
    invalidateL0();
  }

  Value* find(const Key& key) noexcept {
    if (count_ == 0u || slots_.empty()) return nullptr;
    const std::uint64_t h = computeHash(key);
    auto& l0 = l0_[static_cast<std::size_t>(h) & (L0Slots - 1u)];
    if (l0.hash == h && l0.slotIdx < slots_.size()) {
      auto& s = slots_[l0.slotIdx];
      if (s.hash == h && s.key == key) {
        return &s.value;
      }
    }
    const std::size_t mask = slots_.size() - 1u;
    std::size_t idx = static_cast<std::size_t>(h) & mask;
    for (std::size_t probes = 0u; probes < slots_.size(); ++probes) {
      auto& s = slots_[idx];
      if (s.hash == 0u) return nullptr;
      if (s.hash == h && s.key == key) {
        l0.hash = h;
        l0.slotIdx = static_cast<std::uint32_t>(idx);
        return &s.value;
      }
      idx = (idx + 1u) & mask;
    }
    return nullptr;
  }

  Value* emplace(const Key& key, Value&& value) {
    if (slots_.empty()) {
      rehash(64u);
    } else if ((count_ + 1u) * 10u >= slots_.size() * 7u) {
      rehash(slots_.size() << 1u);
    }
    const std::uint64_t h = computeHash(key);
    const std::size_t mask = slots_.size() - 1u;
    std::size_t idx = static_cast<std::size_t>(h) & mask;
    for (;;) {
      auto& s = slots_[idx];
      if (s.hash == 0u) {
        s.hash = h;
        s.key = key;
        s.value = std::move(value);
        ++count_;
        auto& l0 = l0_[static_cast<std::size_t>(h) & (L0Slots - 1u)];
        l0.hash = h;
        l0.slotIdx = static_cast<std::uint32_t>(idx);
        return &s.value;
      }
      if (s.hash == h && s.key == key) {
        auto& l0 = l0_[static_cast<std::size_t>(h) & (L0Slots - 1u)];
        l0.hash = h;
        l0.slotIdx = static_cast<std::uint32_t>(idx);
        return &s.value;
      }
      idx = (idx + 1u) & mask;
    }
  }

private:
  struct Slot {
    std::uint64_t hash = 0u;  // 0 = empty
    Key key{};
    Value value{};
  };
  struct L0Entry {
    std::uint64_t hash = 0u;
    std::uint32_t slotIdx = 0u;
  };

  static std::uint64_t computeHash(const Key& key) noexcept {
    const std::uint64_t raw = static_cast<std::uint64_t>(HashFn{}(key));
    return raw ? raw : 1ull;
  }

  void invalidateL0() noexcept {
    for (auto& e : l0_) {
      e.hash = 0u;
      e.slotIdx = 0u;
    }
  }

  void rehash(std::size_t newCap) {
    std::vector<Slot> next(newCap);
    const std::size_t mask = newCap - 1u;
    for (auto& old : slots_) {
      if (old.hash == 0u) continue;
      std::size_t idx = static_cast<std::size_t>(old.hash) & mask;
      while (next[idx].hash != 0u) {
        idx = (idx + 1u) & mask;
      }
      next[idx] = std::move(old);
    }
    slots_.swap(next);
    invalidateL0();
  }

  std::vector<Slot> slots_{};
  std::array<L0Entry, L0Slots> l0_{};
  std::size_t count_ = 0u;
};

// SoA flat open-addressed cache for uint64_t keys -> large Value structs (e.g. CachedShaderUsage).
// Keeps 8-byte keys tightly packed in `keys_[]` (16 keys per Apple Silicon 128B cache line)
// so probing never pulls large `Value` structs into L1 cache until an exact key hit.
template <typename Value, std::size_t L0Slots = 64u>
class SoaFlatL0Cache {
  static_assert((L0Slots & (L0Slots - 1u)) == 0u && L0Slots > 0u, "L0Slots must be a power of 2");

public:
  SoaFlatL0Cache() = default;

  void reserve(std::size_t expectedEntries) {
    std::size_t cap = 128u;
    const std::size_t need = expectedEntries + (expectedEntries / 2u) + 8u;
    while (cap < need)
      cap <<= 1u;
    if (cap > keys_.size()) {
      rehash(cap);
    }
  }

  std::size_t size() const noexcept { return count_; }
  std::size_t capacity() const noexcept { return keys_.size(); }
  std::uint32_t generation() const noexcept { return generation_; }

  void clear() noexcept {
    std::fill(keys_.begin(), keys_.end(), 0ull);
    count_ = 0u;
    ++generation_;
    invalidateL0();
  }

  const Value* find(std::uint64_t key) noexcept {
    if (count_ == 0u || keys_.empty()) return nullptr;
    const std::uint64_t nk = normKey(key);
    const std::uint64_t h = mixCacheHash64(nk);
    auto& l0 = l0_[static_cast<std::size_t>(h) & (L0Slots - 1u)];
    if (l0.key == nk && l0.slotIdx < keys_.size() && keys_[l0.slotIdx] == nk) {
      return &values_[l0.slotIdx];
    }
    const std::size_t mask = keys_.size() - 1u;
    std::size_t idx = static_cast<std::size_t>(h) & mask;
    for (std::size_t probes = 0u; probes < keys_.size(); ++probes) {
      const std::uint64_t k = keys_[idx];
      if (k == 0u) return nullptr;
      if (k == nk) {
        l0.key = nk;
        l0.slotIdx = static_cast<std::uint32_t>(idx);
        return &values_[idx];
      }
      idx = (idx + 1u) & mask;
    }
    return nullptr;
  }

  const Value& emplace(std::uint64_t key, Value value) {
    if (keys_.empty()) {
      rehash(256u);
    } else if ((count_ + 1u) * 10u >= keys_.size() * 7u) {
      rehash(keys_.size() << 1u);
    }
    const std::uint64_t nk = normKey(key);
    const std::uint64_t h = mixCacheHash64(nk);
    const std::size_t mask = keys_.size() - 1u;
    std::size_t idx = static_cast<std::size_t>(h) & mask;
    for (;;) {
      const std::uint64_t k = keys_[idx];
      if (k == 0u) {
        keys_[idx] = nk;
        values_[idx] = std::move(value);
        ++count_;
        auto& l0 = l0_[static_cast<std::size_t>(h) & (L0Slots - 1u)];
        l0.key = nk;
        l0.slotIdx = static_cast<std::uint32_t>(idx);
        return values_[idx];
      }
      if (k == nk) {
        values_[idx] = std::move(value);
        auto& l0 = l0_[static_cast<std::size_t>(h) & (L0Slots - 1u)];
        l0.key = nk;
        l0.slotIdx = static_cast<std::uint32_t>(idx);
        return values_[idx];
      }
      idx = (idx + 1u) & mask;
    }
  }

private:
  struct L0Entry {
    std::uint64_t key = 0u;
    std::uint32_t slotIdx = 0u;
  };

  static constexpr std::uint64_t normKey(std::uint64_t key) noexcept {
    return key == 0u ? 0xffffffffffffffffull : key;
  }

  void invalidateL0() noexcept {
    for (auto& e : l0_) {
      e.key = 0u;
      e.slotIdx = 0u;
    }
  }

  void rehash(std::size_t newCap) {
    std::vector<std::uint64_t> nextKeys(newCap, 0ull);
    std::vector<Value> nextVals(newCap);
    const std::size_t mask = newCap - 1u;
    for (std::size_t i = 0u; i < keys_.size(); ++i) {
      const std::uint64_t nk = keys_[i];
      if (nk == 0u) continue;
      std::size_t idx = static_cast<std::size_t>(mixCacheHash64(nk)) & mask;
      while (nextKeys[idx] != 0u) {
        idx = (idx + 1u) & mask;
      }
      nextKeys[idx] = nk;
      nextVals[idx] = std::move(values_[i]);
    }
    keys_.swap(nextKeys);
    values_.swap(nextVals);
    ++generation_;
    invalidateL0();
  }

  std::vector<std::uint64_t> keys_{};
  std::vector<Value> values_{};
  std::array<L0Entry, L0Slots> l0_{};
  std::size_t count_ = 0u;
  std::uint32_t generation_ = 0u;
};

struct U64MixHash {
  std::size_t operator()(std::uint64_t k) const noexcept {
    return static_cast<std::size_t>(mixCacheHash64(k));
  }
};

// Pointer-stable direct-mapped L0 + flat fallback cache for small dense shader handles.
// Avoids hash mixing and std::vector probing on the common < L0Slots shader working set.
template <typename Value, std::size_t L0Slots = 64u>
class DirectShaderHandleCache {
  static_assert((L0Slots & (L0Slots - 1u)) == 0u && L0Slots > 0u, "L0Slots must be a power of 2");

public:
  DirectShaderHandleCache() = default;

  void clear() noexcept {
    l0_.fill(L0Entry{});
    fallback_.clear();
    storage_.clear();
  }

  Value* find(std::uint64_t key) noexcept {
    if (key == 0u) return nullptr;
    auto& l0 = l0_[static_cast<std::size_t>(key) & (L0Slots - 1u)];
    if (l0.key == key) [[likely]] {
      return l0.value;
    }
    if (auto** hit = fallback_.find(key); hit != nullptr) {
      l0 = {.key = key, .value = *hit};
      return *hit;
    }
    return nullptr;
  }

  Value* emplace(std::uint64_t key, Value&& val) {
    if (auto* existing = find(key)) return existing;
    Value& inserted = storage_.emplace_back(std::move(val));
    fallback_.emplace(key, &inserted);
    auto& l0 = l0_[static_cast<std::size_t>(key) & (L0Slots - 1u)];
    l0 = {.key = key, .value = &inserted};
    return &inserted;
  }

private:
  struct L0Entry {
    std::uint64_t key = 0u;
    Value* value = nullptr;
  };

  std::array<L0Entry, L0Slots> l0_{};
  FlatOpenHashCache<std::uint64_t, Value*, U64MixHash, 16u> fallback_{};
  std::deque<Value> storage_{};
};

// Flat open-addressed hash set with zero per-entry heap nodes.
// Replaces `std::unordered_set` on hot encode/prefetch paths.
template <typename Key, typename HashFn = U64MixHash>
class FlatOpenHashSet {
public:
  FlatOpenHashSet() = default;

  void reserve(std::size_t expectedEntries) {
    std::size_t cap = 64u;
    const std::size_t need = expectedEntries + (expectedEntries / 2u) + 8u;
    while (cap < need)
      cap <<= 1u;
    if (cap > slots_.size()) {
      rehash(cap);
    }
  }

  std::size_t size() const noexcept { return count_; }
  std::size_t capacity() const noexcept { return slots_.size(); }

  void clear() noexcept {
    for (auto& s : slots_) {
      if (s.hash != 0u) {
        s.hash = 0u;
        s.key = Key{};
      }
    }
    count_ = 0u;
  }

  bool contains(const Key& key) const noexcept {
    if (count_ == 0u || slots_.empty()) return false;
    const std::uint64_t h = computeHash(key);
    const std::size_t mask = slots_.size() - 1u;
    std::size_t idx = static_cast<std::size_t>(h) & mask;
    for (std::size_t probes = 0u; probes < slots_.size(); ++probes) {
      const auto& s = slots_[idx];
      if (s.hash == 0u) return false;
      if (s.hash == h && s.key == key) return true;
      idx = (idx + 1u) & mask;
    }
    return false;
  }

  // Returns true if inserted (was not already present).
  bool insert(const Key& key) {
    if (slots_.empty()) {
      rehash(64u);
    } else if ((count_ + 1u) * 10u >= slots_.size() * 7u) {
      rehash(slots_.size() << 1u);
    }
    const std::uint64_t h = computeHash(key);
    const std::size_t mask = slots_.size() - 1u;
    std::size_t idx = static_cast<std::size_t>(h) & mask;
    for (;;) {
      auto& s = slots_[idx];
      if (s.hash == 0u) {
        s.hash = h;
        s.key = key;
        ++count_;
        return true;
      }
      if (s.hash == h && s.key == key) {
        return false;
      }
      idx = (idx + 1u) & mask;
    }
  }

private:
  struct Slot {
    std::uint64_t hash = 0u;  // 0 = empty
    Key key{};
  };

  static std::uint64_t computeHash(const Key& key) noexcept {
    const std::uint64_t raw = static_cast<std::uint64_t>(HashFn{}(key));
    return raw ? raw : 1ull;
  }

  void rehash(std::size_t newCap) {
    std::vector<Slot> next(newCap);
    const std::size_t mask = newCap - 1u;
    for (auto& old : slots_) {
      if (old.hash == 0u) continue;
      std::size_t idx = static_cast<std::size_t>(old.hash) & mask;
      while (next[idx].hash != 0u) {
        idx = (idx + 1u) & mask;
      }
      next[idx] = std::move(old);
    }
    slots_.swap(next);
  }

  std::vector<Slot> slots_{};
  std::size_t count_ = 0u;
};

}  // namespace dxmt9::direct_wire
