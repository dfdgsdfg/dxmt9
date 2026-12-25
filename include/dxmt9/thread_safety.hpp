#pragma once

#include <mutex>

#if defined(__clang__) && !defined(SWIG)
#define DXMT9_THREAD_ATTRIBUTE(attribute) __attribute__((attribute))
#else
#define DXMT9_THREAD_ATTRIBUTE(attribute)
#endif

#define DXMT9_GUARDED_BY(mutex) DXMT9_THREAD_ATTRIBUTE(guarded_by(mutex))
#define DXMT9_REQUIRES(...) DXMT9_THREAD_ATTRIBUTE(requires_capability(__VA_ARGS__))
#define DXMT9_REQUIRES_SHARED(...) DXMT9_THREAD_ATTRIBUTE(requires_shared_capability(__VA_ARGS__))
#define DXMT9_ACQUIRED_AFTER(...) DXMT9_THREAD_ATTRIBUTE(acquired_after(__VA_ARGS__))
#define DXMT9_ACQUIRED_BEFORE(...) DXMT9_THREAD_ATTRIBUTE(acquired_before(__VA_ARGS__))

#if defined(__clang__) && __has_cpp_attribute(clang::nonblocking)
#define DXMT9_NONBLOCKING [[clang::nonblocking]]
#else
#define DXMT9_NONBLOCKING
#endif

namespace dxmt9 {

class DXMT9_THREAD_ATTRIBUTE(scoped_lockable) ScopedUniqueLock {
public:
  explicit ScopedUniqueLock(std::mutex& mutex) DXMT9_THREAD_ATTRIBUTE(acquire_capability(mutex))
      : lock_(mutex) {}
  ~ScopedUniqueLock() DXMT9_THREAD_ATTRIBUTE(release_capability()) = default;

  ScopedUniqueLock(const ScopedUniqueLock&) = delete;
  ScopedUniqueLock& operator=(const ScopedUniqueLock&) = delete;

  std::unique_lock<std::mutex>& native() noexcept { return lock_; }

private:
  std::unique_lock<std::mutex> lock_;
};

}  // namespace dxmt9
