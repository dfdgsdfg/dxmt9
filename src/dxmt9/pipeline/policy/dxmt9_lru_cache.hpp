#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dxmt9::pipeline {

// Pure C++ O(1) LRU cache with entry-count and optional byte-budget eviction.
// Evicted values are returned via `evictedOut` so callers holding a mutex can
// drop ObjC / Metal handles strictly after releasing the lock.
template <typename Key, typename Value, typename Hash = std::hash<Key>>
class LruMap {
public:
  struct Entry {
    Key key;
    Value value;
    std::size_t bytes = 0u;
  };

  explicit LruMap(std::size_t maxEntries, std::size_t maxBytes = 0u) noexcept
      : maxEntries_(maxEntries), maxBytes_(maxBytes) {}

  Value* find(const Key& key) noexcept {
    auto it = index_.find(key);
    if (it == index_.end()) {
      return nullptr;
    }
    if (it->second != lruList_.begin()) {
      lruList_.splice(lruList_.begin(), lruList_, it->second);
    }
    return &it->second->value;
  }

  void insertOrAssign(const Key& key, Value value, std::size_t entryBytes = 0u,
                      std::vector<Value>* evictedOut = nullptr) {
    if (maxEntries_ == 0u) {
      if (evictedOut) evictedOut->push_back(std::move(value));
      return;
    }
    if (auto it = index_.find(key); it != index_.end()) {
      currentBytes_ -= it->second->bytes;
      if (evictedOut) {
        evictedOut->push_back(std::move(it->second->value));
      }
      it->second->value = std::move(value);
      it->second->bytes = entryBytes;
      currentBytes_ += entryBytes;
      if (it->second != lruList_.begin()) {
        lruList_.splice(lruList_.begin(), lruList_, it->second);
      }
      evictOverflow(evictedOut);
      return;
    }
    lruList_.emplace_front(Entry{key, std::move(value), entryBytes});
    index_.emplace(lruList_.front().key, lruList_.begin());
    currentBytes_ += entryBytes;
    evictOverflow(evictedOut);
  }

  void setCapacity(std::size_t maxEntries, std::size_t maxBytes = 0u,
                   std::vector<Value>* evictedOut = nullptr) {
    maxEntries_ = maxEntries;
    maxBytes_ = maxBytes;
    evictOverflow(evictedOut);
  }

  void clear(std::vector<Value>* evictedOut = nullptr) {
    if (evictedOut) {
      evictedOut->reserve(evictedOut->size() + lruList_.size());
      for (auto& entry : lruList_) {
        evictedOut->push_back(std::move(entry.value));
      }
    }
    index_.clear();
    lruList_.clear();
    currentBytes_ = 0u;
  }

  std::size_t size() const noexcept { return lruList_.size(); }
  std::size_t bytes() const noexcept { return currentBytes_; }
  std::uint64_t evictions() const noexcept { return evictions_; }
  std::size_t maxEntries() const noexcept { return maxEntries_; }
  std::size_t maxBytes() const noexcept { return maxBytes_; }

private:
  void evictOverflow(std::vector<Value>* evictedOut) {
    while (!lruList_.empty() &&
           (lruList_.size() > maxEntries_ ||
            (maxBytes_ > 0u && currentBytes_ > maxBytes_ && lruList_.size() > 1u))) {
      auto& back = lruList_.back();
      currentBytes_ -= back.bytes;
      index_.erase(back.key);
      if (evictedOut) {
        evictedOut->push_back(std::move(back.value));
      }
      lruList_.pop_back();
      ++evictions_;
    }
  }

  using ListType = std::list<Entry>;
  using ListIter = typename ListType::iterator;

  std::size_t maxEntries_ = 0u;
  std::size_t maxBytes_ = 0u;
  std::size_t currentBytes_ = 0u;
  std::uint64_t evictions_ = 0u;
  ListType lruList_{};
  std::unordered_map<Key, ListIter, Hash> index_{};
};

}  // namespace dxmt9::pipeline
