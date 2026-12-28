#pragma once

// @formal-binding: domain=pe lean=Dxmt9Semantics.ComOwnershipVramSemantics tla=formal/tla/pe/ComContainerLifetime.tla
// @formal-binding: domain=pe lean=Dxmt9Semantics.ComOwnershipVramSemantics tla=formal/tla/pe/DualComIndicatorSum.tla

#include "dxmt9/assert.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace dxmt9::d3d9::pe {

// Dual public/private COM lifetime state packed into 64 bits:
//   - low 32 bits:  public COM refcount visible through AddRef/Release
//   - high 32 bits: private internal allocation refs (parent caches, backbuffer
//                   container pins, device bound slots)
//
// Invariants (proved in Dxmt9Semantics.ComOwnershipVramSemantics):
//   1. (0, 0) is strictly terminal and cannot be resurrected.
//   2. Physical destruction occurs iff both publicRefs == 0 and privateRefs == 0.
//   3. Private acquire/release never perturb publicRefs or parent COM holds,
//      preventing Device <-> Child reference cycles.
//   4. Parent COM holds fire strictly on public 0->1 and 1->0 edges.
//   5. ReleasePublic when publicRefs == 0 and privateRefs > 0 is an idempotent
//      no-op returning 0 (Wine dlls/d3d9/tests/device.c implicit COM contract).
enum class DualComAction : std::uint8_t {
  AcquirePublic = 0u,
  ReleasePublic = 1u,
  AcquirePrivate = 2u,
  ReleasePrivate = 3u,
};

struct DualComTransition {
  std::uint32_t nextPublic = 0u;
  std::uint32_t nextPrivate = 0u;
  bool acquireParents = false;
  bool releaseParents = false;
  bool destroy = false;
  bool valid = false;
};

inline constexpr std::uint32_t kDualComRefMax = 0xFFFFFFFFu;
inline constexpr std::uint32_t kDualComPrivateRefMax = 0xFFFFFFFEu;

[[nodiscard]] inline constexpr std::uint64_t packDualComState(std::uint32_t publicRefs,
                                                              std::uint32_t privateRefs) noexcept {
  return (static_cast<std::uint64_t>(privateRefs) << 32u) | static_cast<std::uint64_t>(publicRefs);
}

[[nodiscard]] inline constexpr std::uint32_t unpackDualPublic(std::uint64_t packed) noexcept {
  return static_cast<std::uint32_t>(packed & 0xFFFFFFFFull);
}

[[nodiscard]] inline constexpr std::uint32_t unpackDualPrivate(std::uint64_t packed) noexcept {
  return static_cast<std::uint32_t>(packed >> 32u);
}

[[nodiscard]] inline constexpr DualComTransition planDualComTransition(
    std::uint32_t publicRefs, std::uint32_t privateRefs, DualComAction action) noexcept {
  DualComTransition result{
      .nextPublic = publicRefs,
      .nextPrivate = privateRefs,
  };
  switch (action) {
    case DualComAction::AcquirePublic:
      if ((publicRefs == 0u && privateRefs == 0u) || publicRefs == kDualComRefMax) {
        return result;
      }
      result.nextPublic = publicRefs + 1u;
      result.acquireParents = publicRefs == 0u;
      result.valid = true;
      return result;
    case DualComAction::ReleasePublic:
      if (publicRefs == 0u && privateRefs == 0u) {
        return result;
      }
      if (publicRefs == 0u) {
        result.valid = true;
        return result;
      }
      result.nextPublic = publicRefs - 1u;
      result.releaseParents = publicRefs == 1u;
      result.destroy = result.nextPublic == 0u && privateRefs == 0u;
      result.valid = true;
      return result;
    case DualComAction::AcquirePrivate:
      if ((publicRefs == 0u && privateRefs == 0u) || privateRefs == kDualComRefMax) {
        return result;
      }
      result.nextPrivate = privateRefs + 1u;
      result.valid = true;
      return result;
    case DualComAction::ReleasePrivate:
      if (privateRefs == 0u) {
        return result;
      }
      result.nextPrivate = privateRefs - 1u;
      result.destroy = publicRefs == 0u && result.nextPrivate == 0u;
      result.valid = true;
      return result;
  }
  return result;
}

// Two-word 32-bit Indicator-Sum implementation (proved in
// Dxmt9Semantics.ComOwnershipVramSemantics and DualComIndicatorSum.tla):
//
//   totalRefs_ = I(publicRefs_ > 0) + edgeCredit + privateRefs
//
// Eliminates 64-bit std::atomic<uint64_t> / `lock cmpxchg8b` on 32-bit x86 / FEX:
//   - acquirePrivate / releasePrivate touch ONLY `totalRefs_` (single `lock xaddl`).
//   - acquirePublic (>=1) / releasePublic (>=2) touch ONLY `publicRefs_` (32-bit CAS).
//   - Only public 0->1 and 1->0 parent-edge transitions serialize on `parentEdgeLock_`.
class DualComLifetime final {
public:
  constexpr explicit DualComLifetime(std::uint32_t initialPublic = 1u,
                                     std::uint32_t initialPrivate = 0u) noexcept
      : publicRefs_(initialPublic),
        totalRefs_((initialPublic > 0u ? 1u : 0u) + initialPrivate) {}

  void acquirePrivate() noexcept {
    const auto prev = totalRefs_.fetch_add(1u, std::memory_order_acq_rel);
    if (__builtin_expect(prev == 0u || prev == kDualComRefMax, 0)) std::abort();
  }

  [[nodiscard]] bool releasePrivate() noexcept {
    const auto prev = totalRefs_.fetch_sub(1u, std::memory_order_acq_rel);
    if (__builtin_expect(prev == 0u, 0)) std::abort();
    return prev == 1u;
  }

  // Hot-path non-destroying private release: succeeds iff decrementing
  // totalRefs_ does not reach terminal 0. Returns false only when this private
  // ref is the final owner (totalRefs_ == 1), leaving state intact so the
  // caller can invoke the cold concrete destructor.
  [[nodiscard]] bool tryReleasePrivateNonTerminal() noexcept {
    auto total = totalRefs_.load(std::memory_order_acquire);
    for (;;) {
      if (__builtin_expect(total == 0u, 0)) std::abort();
      if (total == 1u) return false;
      if (totalRefs_.compare_exchange_weak(total, total - 1u, std::memory_order_acq_rel,
                                           std::memory_order_acquire)) {
        return true;
      }
    }
  }

  DualComTransition transition(DualComAction action) noexcept {
    lockParentEdge();
    const auto pub = publicRefs_.load(std::memory_order_acquire);
    const auto total = totalRefs_.load(std::memory_order_acquire);
    const auto credit = pub > 0u ? 1u : 0u;
    if (__builtin_expect(total < credit, 0)) {
      unlockParentEdge();
      std::abort();
    }
    const auto priv = total - credit;
    const auto planned = planDualComTransition(pub, priv, action);
    if (__builtin_expect(!planned.valid, 0)) {
      unlockParentEdge();
      std::abort();
    }
    switch (action) {
      case DualComAction::AcquirePublic:
        if (pub == 0u) {
          if (__builtin_expect(total == kDualComRefMax, 0)) {
            unlockParentEdge();
            std::abort();
          }
          totalRefs_.fetch_add(1u, std::memory_order_acq_rel);
        }
        publicRefs_.store(planned.nextPublic, std::memory_order_release);
        break;
      case DualComAction::ReleasePublic:
        if (pub == 1u) {
          publicRefs_.store(0u, std::memory_order_release);
          (void)totalRefs_.fetch_sub(1u, std::memory_order_acq_rel);
        } else if (pub >= 2u) {
          publicRefs_.store(planned.nextPublic, std::memory_order_release);
        }
        break;
      case DualComAction::AcquirePrivate:
        if (__builtin_expect(total == kDualComRefMax, 0)) {
          unlockParentEdge();
          std::abort();
        }
        totalRefs_.fetch_add(1u, std::memory_order_acq_rel);
        break;
      case DualComAction::ReleasePrivate:
        (void)totalRefs_.fetch_sub(1u, std::memory_order_acq_rel);
        break;
    }
    unlockParentEdge();
    return planned;
  }

  // Serializes public 0->1 parent acquisition against concurrent 1->0 parent
  // release while keeping >=1 -> >=2 increments completely lock-free on a
  // single 32-bit word (`publicRefs_`).
  template <typename AcquireParentsFn>
  std::uint32_t acquirePublicWithParents(AcquireParentsFn&& acquireParents) noexcept {
    auto pub = publicRefs_.load(std::memory_order_acquire);
    for (;;) {
      if (__builtin_expect(pub == 0u || pub == kDualComRefMax, 0)) {
        return acquirePublicSlowEdge(std::forward<AcquireParentsFn>(acquireParents));
      }
      if (publicRefs_.compare_exchange_weak(pub, pub + 1u, std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {
        return pub + 1u;
      }
    }
  }

  // Serializes public 1->0 parent release against concurrent 0->1 parent
  // acquisition while keeping >=2 -> >=1 decrements completely lock-free on a
  // single 32-bit word (`publicRefs_`).
  template <typename ReleaseParentsFn, typename DestroyFn>
  std::uint32_t releasePublicWithParents(ReleaseParentsFn&& releaseParents,
                                         DestroyFn&& destroy) noexcept {
    auto pub = publicRefs_.load(std::memory_order_acquire);
    for (;;) {
      if (__builtin_expect(pub <= 1u, 0)) {
        return releasePublicSlowEdge(std::forward<ReleaseParentsFn>(releaseParents),
                                     std::forward<DestroyFn>(destroy));
      }
      if (publicRefs_.compare_exchange_weak(pub, pub - 1u, std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {
        return pub - 1u;
      }
    }
  }

  std::uint32_t publicRefs() const noexcept { return publicRefs_.load(std::memory_order_acquire); }
  std::uint32_t privateRefs() const noexcept {
    const auto pub = publicRefs_.load(std::memory_order_acquire);
    const auto total = totalRefs_.load(std::memory_order_acquire);
    const auto credit = pub > 0u ? 1u : 0u;
    return total >= credit ? total - credit : 0u;
  }
  std::uint64_t packed() const noexcept {
    const auto pub = publicRefs_.load(std::memory_order_acquire);
    const auto total = totalRefs_.load(std::memory_order_acquire);
    const auto credit = pub > 0u ? 1u : 0u;
    return packDualComState(pub, total >= credit ? total - credit : 0u);
  }

private:
  template <typename AcquireParentsFn>
  [[gnu::cold]] [[gnu::noinline]] std::uint32_t acquirePublicSlowEdge(
      AcquireParentsFn&& acquireParents) noexcept {
    lockParentEdge();
    auto pub = publicRefs_.load(std::memory_order_acquire);
    for (;;) {
      if (pub == kDualComRefMax) {
        unlockParentEdge();
        std::abort();
      }
      if (pub > 0u) {
        if (publicRefs_.compare_exchange_weak(pub, pub + 1u, std::memory_order_acq_rel,
                                              std::memory_order_acquire)) {
          unlockParentEdge();
          return pub + 1u;
        }
        continue;
      }
      auto total = totalRefs_.load(std::memory_order_acquire);
      for (;;) {
        if (__builtin_expect(total == 0u || total == kDualComRefMax, 0)) {
          unlockParentEdge();
          std::abort();
        }
        if (totalRefs_.compare_exchange_weak(total, total + 1u, std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
          break;
        }
      }
      acquireParents();
      publicRefs_.store(1u, std::memory_order_release);
      unlockParentEdge();
      return 1u;
    }
  }

  template <typename ReleaseParentsFn, typename DestroyFn>
  [[gnu::cold]] [[gnu::noinline]] std::uint32_t releasePublicSlowEdge(
      ReleaseParentsFn&& releaseParents, DestroyFn&& destroy) noexcept {
    lockParentEdge();
    auto pub = publicRefs_.load(std::memory_order_acquire);
    for (;;) {
      if (pub == 0u) {
        const auto total = totalRefs_.load(std::memory_order_acquire);
        unlockParentEdge();
        if (__builtin_expect(total == 0u, 0)) {
          std::abort();
        }
        return 0u;
      }
      if (pub >= 2u) {
        if (publicRefs_.compare_exchange_weak(pub, pub - 1u, std::memory_order_acq_rel,
                                              std::memory_order_acquire)) {
          unlockParentEdge();
          return pub - 1u;
        }
        continue;
      }
      // pub == 1: atomically zero publicRefs_ while holding the collective
      // indicator credit in totalRefs_.
      if (!publicRefs_.compare_exchange_weak(pub, 0u, std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
        continue;
      }
      std::uint32_t expectedOne = 1u;
      if (totalRefs_.compare_exchange_strong(expectedOne, 0u, std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
        unlockParentEdge();
        destroy();
        releaseParents();
        return 0u;
      }
      releaseParents();
      const auto prevTotal = totalRefs_.fetch_sub(1u, std::memory_order_acq_rel);
      unlockParentEdge();
      if (prevTotal == 1u) {
        destroy();
      }
      return 0u;
    }
  }

  void lockParentEdge() noexcept {
    while (parentEdgeLock_.exchange(1u, std::memory_order_acquire) != 0u) {
      while (parentEdgeLock_.load(std::memory_order_relaxed) != 0u) {
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__arm64ec__) || defined(_M_ARM64EC)
        asm volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
        __builtin_ia32_pause();
#endif
      }
    }
  }
  void unlockParentEdge() noexcept { parentEdgeLock_.store(0u, std::memory_order_release); }

  std::atomic<std::uint32_t> publicRefs_{1u};
  std::atomic<std::uint32_t> totalRefs_{1u};
  std::atomic<std::uint8_t> parentEdgeLock_{0u};
};

}  // namespace dxmt9::d3d9::pe
