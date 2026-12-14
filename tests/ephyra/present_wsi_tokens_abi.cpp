// SPDX-License-Identifier: MIT
#include "present_wsi_tokens_abi.h"

#include "present/dxmt9_present_policy.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>

namespace {

thread_local bool measuring = false;
thread_local uint64_t allocations = 0;

struct AllocMeasureGuard {
  explicit AllocMeasureGuard(bool enable) noexcept {
    allocations = 0;
    measuring = enable;
  }
  ~AllocMeasureGuard() noexcept { measuring = false; }
};

constexpr size_t kNumSlots = 8u;
constexpr uint32_t kMaxStaleHistory = 32u;

struct PresenterSlot {
  bool alive = false;
  uint32_t generation = 1u;
  uint64_t presenterTag = 0u;
  uint64_t activeHandle = 0u;
};

constexpr uint64_t encodePresentId(uint32_t slot, uint32_t generation) noexcept {
  return (static_cast<uint64_t>(generation & 0xffffffu) << 32u) | static_cast<uint64_t>(slot + 1u);
}

}  // namespace

void* operator new(size_t n) {
  if (measuring) ++allocations;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n) {
  return ::operator new(n);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}
void operator delete(void* p, size_t) noexcept {
  std::free(p);
}
void operator delete[](void* p, size_t) noexcept {
  std::free(p);
}

Dxmt9PresentWsiResult dxmt9_ephyra_present_wsi_tokens(const Dxmt9PresentWsiCommand* commands,
                                                      size_t count) {
  Dxmt9PresentWsiResult res{};

  std::array<PresenterSlot, kNumSlots> presenters{};
  std::array<uint64_t, kMaxStaleHistory> staleIds{};
  size_t staleCount = 0u;

  uint64_t nextPresentOrdinal = 0u;
  uint64_t nextPresenterTag = 10u;

  auto fail = [&](uint32_t err, size_t step) {
    res.error = err;
    res.failed_step = static_cast<uint32_t>(step);
    res.warm_heap_allocs = allocations;
    return res;
  };

  auto lookupPresenter = [&](uint64_t presentId) noexcept -> PresenterSlot* {
    if (presentId == 0u) return nullptr;
    const uint32_t slotPlus1 = static_cast<uint32_t>(presentId & 0xffffffffu);
    const uint32_t gen = static_cast<uint32_t>((presentId >> 32u) & 0xffffffu);
    if (slotPlus1 == 0u || slotPlus1 > kNumSlots || gen == 0u) return nullptr;
    auto& slot = presenters[slotPlus1 - 1u];
    if (!slot.alive || slot.generation != gen || slot.activeHandle != presentId) {
      return nullptr;
    }
    return &slot;
  };

  auto pushStale = [&](uint64_t id) noexcept {
    staleIds[staleCount % kMaxStaleHistory] = id;
    if (staleCount < kMaxStaleHistory) ++staleCount;
  };

  AllocMeasureGuard measure(true);

  for (size_t i = 0; i < count; ++i) {
    const auto& cmd = commands[i];
    res.steps += 1u;

    switch (cmd.op) {
      case 0u: {
        // PresentFrameLatency checks
        const uint32_t maxLat =
            std::clamp<uint32_t>(cmd.latency % 8u, 1u, dxmt9::core::kMaxFrameLatency);
        const uint32_t backBuf = std::max<uint32_t>(1u, cmd.backbuffers % 5u);
        const bool vsync = (cmd.flags & 1u) != 0u;
        const bool capEn = (cmd.flags & 2u) != 0u;

        const uint32_t eff = dxmt9::effectivePresentFrameLatency(maxLat, vsync);
        if (!vsync && maxLat == dxmt9::core::kDefaultFrameLatency && eff != 1u) {
          return fail(2u, i);
        }
        const uint32_t resolved = dxmt9::resolvedPresentFrameLatency(maxLat, backBuf, vsync, capEn);
        if (resolved < 1u || resolved > maxLat) return fail(2u, i);
        if (capEn && resolved > dxmt9::backBufferLatencyCap(backBuf)) {
          return fail(2u, i);
        }
        res.policy_checks += 1u;
        break;
      }
      case 1u: {
        // PresentOrdinalBoundary target math
        const uint32_t lat = std::max<uint32_t>(1u, cmd.latency % 6u);
        ++nextPresentOrdinal;
        const uint64_t target = dxmt9::presentOrdinalBoundaryTarget(nextPresentOrdinal, lat);
        const uint64_t expected = nextPresentOrdinal <= lat ? 0u : nextPresentOrdinal - lat;
        if (target != expected) return fail(3u, i);
        res.policy_checks += 1u;
        break;
      }
      case 2u:
      case 3u: {
        // Legacy DrawableToken opcodes retired; treat as no-op for seed stability.
        break;
      }
      case 4u: {
        // WsiPresenterReplacement + PresentIdAba register / replace / unregister
        if (cmd.slot >= kNumSlots) return fail(1u, i);
        auto& p = presenters[cmd.slot];
        const uint32_t sub = cmd.flags % 3u;
        if (sub == 1u) {
          // Register / replace presenter on slot
          if (p.alive) {
            pushStale(p.activeHandle);
            p.alive = false;
            p.generation = (p.generation + 1u) & 0xffffffu;
            if (p.generation == 0u) p.generation = 1u;
          }
          p.alive = true;
          p.presenterTag = ++nextPresenterTag;
          p.activeHandle = encodePresentId(cmd.slot, p.generation);
          auto* found = lookupPresenter(p.activeHandle);
          if (!found || found->presenterTag != p.presenterTag) return fail(5u, i);
          res.presenter_ops += 1u;
        } else if (sub == 2u && p.alive) {
          // Replace atomically: retire old handle and bump generation immediately
          const uint64_t oldHandle = p.activeHandle;
          pushStale(oldHandle);
          p.generation = (p.generation + 1u) & 0xffffffu;
          if (p.generation == 0u) p.generation = 1u;
          p.presenterTag = ++nextPresenterTag;
          p.activeHandle = encodePresentId(cmd.slot, p.generation);
          if (lookupPresenter(oldHandle) != nullptr) return fail(5u, i);
          auto* found = lookupPresenter(p.activeHandle);
          if (!found || found->presenterTag != p.presenterTag) return fail(5u, i);
          res.aba_null_hits += 1u;
          res.presenter_ops += 1u;
        } else if (p.alive) {
          // Unregister
          const uint64_t oldHandle = p.activeHandle;
          pushStale(oldHandle);
          p.alive = false;
          p.activeHandle = 0u;
          p.generation = (p.generation + 1u) & 0xffffffu;
          if (p.generation == 0u) p.generation = 1u;
          if (lookupPresenter(oldHandle) != nullptr) return fail(5u, i);
          res.aba_null_hits += 1u;
          res.presenter_ops += 1u;
        }
        break;
      }
      case 5u: {
        // Verify every stale PresentId resolves nullptr + token reset
        for (size_t s = 0; s < staleCount; ++s) {
          if (lookupPresenter(staleIds[s]) != nullptr) return fail(5u, i);
          res.aba_null_hits += 1u;
        }
        if (cmd.slot < kNumSlots && (cmd.flags & 1u) != 0u) {
          tokenSlots[cmd.slot].reset();
          if (tokenSlots[cmd.slot].occupied()) return fail(4u, i);
        }
        break;
      }
      default:
        return fail(1u, i);
    }
  }

  for (size_t s = 0; s < kNumSlots; ++s) {
    tokenSlots[s].reset();
  }
  res.warm_heap_allocs = allocations;
  return res;
}
