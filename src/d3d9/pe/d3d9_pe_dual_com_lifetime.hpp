#pragma once

// @formal-binding: domain=pe lean=Dxmt9Semantics.ComOwnershipVramSemantics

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

class DualComLifetime final {
public:
  constexpr explicit DualComLifetime(std::uint32_t initialPublic = 1u,
                                     std::uint32_t initialPrivate = 0u) noexcept
      : state_(packDualComState(initialPublic, initialPrivate)) {}

  DualComTransition transition(DualComAction action) noexcept {
    auto packed = state_.load(std::memory_order_acquire);
    for (;;) {
      const auto planned =
          planDualComTransition(unpackDualPublic(packed), unpackDualPrivate(packed), action);
      if (!planned.valid) std::abort();
      const auto nextPacked = packDualComState(planned.nextPublic, planned.nextPrivate);
      if (state_.compare_exchange_weak(packed, nextPacked, std::memory_order_acq_rel,
                                       std::memory_order_acquire)) {
        return planned;
      }
    }
  }

  // Hot-path non-destroying private release: succeeds iff decrementing
  // privateRefs does not reach terminal (0, 0). Returns false only when this
  // private ref is the final owner (publicRefs == 0 && privateRefs == 1),
  // leaving state intact so the caller can invoke the cold concrete destructor.
  bool tryReleasePrivateNonTerminal() noexcept {
    auto packed = state_.load(std::memory_order_acquire);
    for (;;) {
      const auto planned = planDualComTransition(unpackDualPublic(packed),
                                                 unpackDualPrivate(packed),
                                                 DualComAction::ReleasePrivate);
      if (!planned.valid) std::abort();
      if (planned.destroy) return false;
      const auto nextPacked = packDualComState(planned.nextPublic, planned.nextPrivate);
      if (state_.compare_exchange_weak(packed, nextPacked, std::memory_order_acq_rel,
                                       std::memory_order_acquire)) {
        return true;
      }
    }
  }

  std::uint32_t publicRefs() const noexcept {
    return unpackDualPublic(state_.load(std::memory_order_acquire));
  }
  std::uint32_t privateRefs() const noexcept {
    return unpackDualPrivate(state_.load(std::memory_order_acquire));
  }
  std::uint64_t packed() const noexcept { return state_.load(std::memory_order_acquire); }

private:
  std::atomic<std::uint64_t> state_{packDualComState(1u, 0u)};
};

}  // namespace dxmt9::d3d9::pe
