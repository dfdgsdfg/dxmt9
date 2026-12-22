#pragma once

#include "util_buffer.hpp"
#include "util_thread_safety.hpp"

#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <unordered_map>

namespace dxmt9::util::marshal {

template <typename T>
inline T* decodeOpaque(void* opaque) {
  return static_cast<T*>(opaque);
}

template <typename T>
inline T* decodePtr(u64 value) {
  return u64ToPtr<T>(value);
}

template <typename T>
inline u64 encodePtr(T* value) {
  return ptrToU64(value);
}

template <typename T>
inline T* decodeNullablePtr(u64 value) {
  return value == 0 ? nullptr : decodePtr<T>(value);
}

bool hasEncodedBuffer(u64 bufferPtr, u64 bufferCapacity);
char* decodeCharBuffer(u64 bufferPtr, u64 bufferCapacity);
const char* decodeConstCharBuffer(u64 bufferPtr, u64 bufferCapacity);

template <typename CharT>
inline u64 copyStringToEncodedBuffer(std::basic_string_view<CharT> source, u64 bufferPtr,
                                     u64 bufferCapacity) {
  return copyStringToBuffer(source, decodePtr<char>(bufferPtr), bufferCapacity);
}

namespace wow64 {

struct HandleRegistry {
  struct Entry {
    uintptr_t value = 0;
    uint32_t refs = 0;
  };

  std::mutex mutex;
  uint32_t next DXMT9_UTIL_GUARDED_BY(mutex) = 1;
  std::unordered_map<uint32_t, Entry> values DXMT9_UTIL_GUARDED_BY(mutex);
};

inline HandleRegistry& registry() {
  static HandleRegistry value;
  return value;
}

template <typename T>
inline T decodeHandle(uint32_t token) {
  if (!token) {
    return nullptr;
  }
  auto& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  const auto it = reg.values.find(token);
  if (it == reg.values.end()) {
    return nullptr;
  }
  return reinterpret_cast<T>(it->second.value);
}

template <typename T>
inline uint32_t encodeHandle(T value) {
  if (!value) {
    return 0;
  }
  auto& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  uint32_t token = 0u;
  constexpr uint64_t kMaxAttempts = 0x100000000ull;
  for (uint64_t attempt = 0u; attempt < kMaxAttempts; ++attempt) {
    const uint32_t candidate = reg.next++;
    if (candidate != 0u && !reg.values.contains(candidate)) {
      token = candidate;
      break;
    }
  }
  if (!token) {
    std::abort();
  }
  reg.values[token] = HandleRegistry::Entry{reinterpret_cast<uintptr_t>(value), 1u};
  return token;
}

inline bool retainHandle(uint32_t token) {
  if (!token) {
    return false;
  }
  auto& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  const auto it = reg.values.find(token);
  if (it == reg.values.end()) {
    return false;
  }
  if (it->second.refs != UINT32_MAX) {
    ++it->second.refs;
  }
  return true;
}

inline bool releaseHandle(uint32_t token) {
  if (!token) {
    return false;
  }
  auto& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  const auto it = reg.values.find(token);
  if (it == reg.values.end()) {
    return false;
  }
  if (it->second.refs > 1u) {
    --it->second.refs;
  } else {
    reg.values.erase(it);
  }
  return true;
}

inline void eraseHandle(uint32_t token) {
  if (!token) {
    return;
  }
  auto& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  reg.values.erase(token);
}

template <typename T>
inline T decodePtr(uint32_t value) {
  return reinterpret_cast<T>(static_cast<uintptr_t>(value));
}

template <typename T>
inline uint32_t encodePtr(T value) {
  const auto addr = reinterpret_cast<std::uintptr_t>(value);
  if (addr > 0xffffffffull) {
    std::abort();
  }
  return static_cast<uint32_t>(addr);
}

struct LockedRect32 {
  int32_t pitch;
  uint32_t bits;
};

template <typename NativeLockedRect>
inline void storeLockedRect(LockedRect32* out, const NativeLockedRect& native) {
  if (!out) {
    return;
  }
  out->pitch = native.pitch;
  out->bits = encodePtr(native.bits);
}

inline void storeEncodedPointer(uint32_t out, const void* native) {
  if (!out) {
    return;
  }
  *decodePtr<uint32_t*>(out) = encodePtr(native);
}

}  // namespace wow64

}  // namespace dxmt9::util::marshal
