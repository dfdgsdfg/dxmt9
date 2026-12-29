// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics tla=formal/tla/pe/PeStBindingEpochPin.tla
//
// F-REC-1.8 unit + wraparound + concurrency stress specification for
// `PeStBindingPinCache` and `DualComLifetime` borrowed-slot ownership.

#include "pe/lifetime/d3d9_pe_st_binding_pin.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <thread>

namespace {

using dxmt9::d3d9::pe::PeHotChildHeader;
using dxmt9::d3d9::pe::PeStBindingPinCache;
using dxmt9::d3d9::pe::PeStBindingPinKind;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::abort();
  }
}

struct FakeChild {
  PeHotChildHeader hdr{};
  std::atomic<std::uint32_t> destroyCount{0u};
  PeStBindingPinKind kind = PeStBindingPinKind::Texture;

  explicit FakeChild(PeStBindingPinKind k = PeStBindingPinKind::Texture,
                     std::uint32_t initialPublic = 1u) noexcept
      : hdr{dxmt9::d3d9::pe::DualComLifetime(initialPublic, 0u),
            0u,
            static_cast<std::uint8_t>(k),
            0u,
            nullptr,
            {}},
        kind(k) {}

  void releasePrivate(bool expectZeroStamp = false) noexcept {
    if (expectZeroStamp) {
      check(hdr.stPinEpoch == 0u, "stPinEpoch must be cleared strictly before releasePrivate");
    }
    if (hdr.lifetime.releasePrivate()) {
      destroyCount.fetch_add(1u, std::memory_order_relaxed);
    }
  }
};

void testWarmHitMissUnbindAndColdOverwrite() {
  PeStBindingPinCache cache{};
  FakeChild a(PeStBindingPinKind::Texture);
  FakeChild b(PeStBindingPinKind::VertexBuffer);
  FakeChild c(PeStBindingPinKind::Texture);

  FakeChild* texSlot = nullptr;
  auto markLive = [&](auto&& touch) noexcept {
    if (cache.isTextureBorrowed(0u) && texSlot) touch(&texSlot->hdr);
  };
  auto releasePin = [&](PeStBindingPinKind, void* p, PeHotChildHeader* h) noexcept {
    auto* child = static_cast<FakeChild*>(p);
    check(h->stPinEpoch == 0u, "pin release observed non-zero stPinEpoch");
    child->releasePrivate(true);
  };

  // Cold miss pins `a` with exactly 1 private ref.
  check(cache.pinIfNeeded(a.kind, &a, &a.hdr, markLive, releasePin), "pin a succeeds");
  check(a.hdr.lifetime.privateRefs() == 1u, "pin miss acquires 1 private ref");
  check(a.hdr.stPinEpoch == cache.currentEpoch(), "pin miss stamps current epoch");
  texSlot = &a;
  cache.borrowedTextureMask |= 1u;

  // Warm hit does not add a second private ref.
  check(cache.pinIfNeeded(a.kind, &a, &a.hdr, markLive, releasePin), "warm re-pin a");
  check(a.hdr.lifetime.privateRefs() == 1u, "warm hit acquires 0 extra private refs");
  check(cache.size() == 1u, "warm hit keeps 1 cache entry");

  // Borrowed null unbind drops only slot pointer + borrowed bit (pin stays alive).
  check(cache.takeTextureBorrowed(0u), "takeTextureBorrowed reports true");
  texSlot = nullptr;
  check(a.hdr.lifetime.privateRefs() == 1u, "borrowed unbind keeps pin ref");

  // Cold direct overwrite installs `c` with 1 direct ref, then borrowed overwrite
  // with `b` releases `c`'s direct ref without double-releasing `a`.
  c.hdr.acquirePrivate();
  texSlot = &c;
  check(!cache.isTextureBorrowed(0u), "direct-owned slot is not borrowed");
  check(cache.pinIfNeeded(b.kind, &b, &b.hdr, markLive, releasePin), "pin b succeeds");
  const bool prevBorrowed = cache.isTextureBorrowed(0u);
  cache.borrowedTextureMask |= 1u;
  FakeChild* prev = texSlot;
  texSlot = &b;
  if (!prevBorrowed && prev) prev->releasePrivate(false);
  check(c.hdr.lifetime.privateRefs() == 0u, "direct-owned c released on overwrite");
  check(b.hdr.lifetime.privateRefs() == 1u, "b holds 1 pin ref");
  check(a.hdr.lifetime.privateRefs() == 1u, "a still holds 1 warm pin ref");

  // Clear borrowed slot and drain all pins.
  (void)cache.takeTextureBorrowed(0u);
  texSlot = nullptr;
  cache.drainAll(releasePin);
  check(cache.empty(), "cache empty after drainAll");
  check(a.hdr.stPinEpoch == 0u && a.hdr.lifetime.privateRefs() == 0u, "a drained cleanly");
  check(b.hdr.stPinEpoch == 0u && b.hdr.lifetime.privateRefs() == 0u, "b drained cleanly");
}

void testEndEpochWarmEvictionAndBorrowedProtection() {
  PeStBindingPinCache cache{};
  FakeChild borrowed(PeStBindingPinKind::Texture);
  FakeChild cold(PeStBindingPinKind::VertexShader);
  FakeChild* liveSlot = &borrowed;

  auto markLive = [&](auto&& touch) noexcept {
    if (cache.isTextureBorrowed(0u) && liveSlot) touch(&liveSlot->hdr);
  };
  std::uint32_t releaseCalls = 0u;
  auto releasePin = [&](PeStBindingPinKind, void* p, PeHotChildHeader* h) noexcept {
    ++releaseCalls;
    check(h->stPinEpoch == 0u, "endEpoch must clear stPinEpoch before releasePrivate");
    static_cast<FakeChild*>(p)->releasePrivate(true);
  };

  check(cache.pinIfNeeded(borrowed.kind, &borrowed, &borrowed.hdr, markLive, releasePin),
        "pin borrowed");
  cache.borrowedTextureMask |= 1u;
  check(cache.pinIfNeeded(cold.kind, &cold, &cold.hdr, markLive, releasePin), "pin cold");

  // End epoch 1: both were touched in epoch 1 (age 0 <= 1) -> both survive.
  cache.endEpoch(markLive, releasePin);
  check(releaseCalls == 0u && cache.size() == 2u, "epoch 1 close keeps both warm pins");

  // End epoch 2: `cold` is age 1 <= 1 (survives), `borrowed` is refreshed to 2.
  cache.endEpoch(markLive, releasePin);
  check(releaseCalls == 0u && cache.size() == 2u, "epoch 2 close keeps age-1 pin");

  // End epoch 3: `cold` is age 2 > 1 -> evicted; `borrowed` stays pinned!
  cache.endEpoch(markLive, releasePin);
  check(releaseCalls == 1u && cache.size() == 1u, "epoch 3 close evicts only cold pin");
  check(cold.hdr.stPinEpoch == 0u && cold.hdr.lifetime.privateRefs() == 0u,
        "cold pin zeroed and released");
  check(borrowed.hdr.stPinEpoch != 0u && borrowed.hdr.lifetime.privateRefs() == 1u,
        "borrowed pin protected across endEpoch");

  // Unbound eviction also keeps live borrowed pin and shrinks cleanly.
  FakeChild extra(PeStBindingPinKind::PixelShader);
  check(cache.pinIfNeeded(extra.kind, &extra, &extra.hdr, markLive, releasePin), "pin extra");
  cache.evictUnbound(markLive, releasePin);
  check(cache.size() == 1u, "evictUnbound leaves only live borrowed pin");
  check(extra.hdr.stPinEpoch == 0u && extra.hdr.lifetime.privateRefs() == 0u,
        "extra evicted by evictUnbound");
  check(borrowed.hdr.stPinEpoch != 0u && borrowed.hdr.lifetime.privateRefs() == 1u,
        "borrowed pin survives evictUnbound");

  (void)cache.takeTextureBorrowed(0u);
  liveSlot = nullptr;
  cache.drainAll(releasePin);
  check(borrowed.hdr.lifetime.privateRefs() == 0u, "borrowed drained cleanly");
}

void testEpochWraparoundIsomorphism() {
  constexpr std::uint32_t kMax = PeStBindingPinCache::kMaxEpoch;
  PeStBindingPinCache wrapped(PeStBindingPinCache::EpochForTesting{kMax - 1u});
  FakeChild older(PeStBindingPinKind::IndexBuffer);
  FakeChild newer(PeStBindingPinKind::VertexDecl);
  FakeChild fresh(PeStBindingPinKind::Texture);

  auto markNone = [](auto&&) noexcept {};
  auto releasePin = [](PeStBindingPinKind, void* p, PeHotChildHeader* h) noexcept {
    check(h->stPinEpoch == 0u, "wrap release saw non-zero stPinEpoch");
    static_cast<FakeChild*>(p)->releasePrivate(true);
  };

  // Pin `older` at kMax - 1.
  check(wrapped.pinIfNeeded(older.kind, &older, &older.hdr, markNone, releasePin), "pin older");
  wrapped.endEpoch(markNone, releasePin);  // closes kMax - 1 -> currentEpoch becomes kMax.
  check(wrapped.currentEpoch() == kMax, "advanced to kMaxEpoch");

  // Pin `newer` at kMax.
  check(wrapped.pinIfNeeded(newer.kind, &newer, &newer.hdr, markNone, releasePin), "pin newer");
  wrapped.endEpoch(markNone, releasePin);  // closes kMax: remaps kMax->2, kMax-1->1, next=3.
  check(wrapped.currentEpoch() == 3u, "wrap resets currentEpoch to 3");
  check(older.hdr.stPinEpoch == 1u, "kMax - 1 remapped to 1");
  check(newer.hdr.stPinEpoch == 2u, "kMax remapped to 2");

  // Pin `fresh` at 3, then close epoch 3:
  //   older (1): 3 - 1 = 2 > 1 -> EVICTED
  //   newer (2): 3 - 2 = 1 <= 1 -> SURVIVES
  //   fresh (3): 3 - 3 = 0 <= 1 -> SURVIVES
  check(wrapped.pinIfNeeded(fresh.kind, &fresh, &fresh.hdr, markNone, releasePin), "pin fresh");
  wrapped.endEpoch(markNone, releasePin);
  check(older.hdr.stPinEpoch == 0u && older.hdr.lifetime.privateRefs() == 0u,
        "older evicted identically after wrap");
  check(newer.hdr.stPinEpoch == 2u && newer.hdr.lifetime.privateRefs() == 1u,
        "newer survives epoch 3 identically after wrap");
  check(fresh.hdr.stPinEpoch == 3u && fresh.hdr.lifetime.privateRefs() == 1u,
        "fresh survives epoch 3");

  // Close epoch 4: newer (2) evicted, fresh (3) survives.
  wrapped.endEpoch(markNone, releasePin);
  check(newer.hdr.stPinEpoch == 0u && newer.hdr.lifetime.privateRefs() == 0u,
        "newer evicted at epoch 4");
  check(fresh.hdr.lifetime.privateRefs() == 1u, "fresh survives epoch 4");

  wrapped.drainAll(releasePin);
  check(fresh.hdr.lifetime.privateRefs() == 0u, "fresh drained");
}

void testCapacityOverflowAutoEvictsUnbound() {
  PeStBindingPinCache cache{};
  std::deque<FakeChild> children;
  for (std::size_t i = 0; i < PeStBindingPinCache::kMaxPins + 16u; ++i) {
    children.emplace_back(PeStBindingPinKind::Texture);
  }
  FakeChild* liveSlot = &children[0];
  auto markLive = [&](auto&& touch) noexcept {
    if (cache.isTextureBorrowed(0u) && liveSlot) touch(&liveSlot->hdr);
  };
  auto releasePin = [](PeStBindingPinKind, void* p, PeHotChildHeader* h) noexcept {
    check(h->stPinEpoch == 0u, "overflow evict cleared stamp before release");
    static_cast<FakeChild*>(p)->releasePrivate(true);
  };

  for (std::size_t i = 0; i < children.size(); ++i) {
    check(cache.pinIfNeeded(children[i].kind, &children[i], &children[i].hdr, markLive, releasePin),
          "pin under capacity stress succeeds");
    if (i == 0u) {
      cache.borrowedTextureMask |= 1u;
    }
  }
  // At kMaxPins, evictUnbound shrank the cache to 1 (children[0]), then the
  // final 16 items were pinned -> 17 total.
  check(cache.size() == 17u, "overflow auto-eviction keeps borrowed + post-evict entries");
  check(children[0].hdr.stPinEpoch != 0u && children[0].hdr.lifetime.privateRefs() == 1u,
        "borrowed child 0 survived overflow eviction");

  (void)cache.takeTextureBorrowed(0u);
  liveSlot = nullptr;
  cache.drainAll(releasePin);
  for (const auto& ch : children) {
    check(ch.hdr.stPinEpoch == 0u && ch.hdr.lifetime.privateRefs() == 0u,
          "all stress children released with zero leak");
  }
}

void testConcurrentPublicLifecycleAndStPinCache() {
  constexpr int kIterations = 2000;
  for (int iter = 0; iter < kIterations; ++iter) {
    FakeChild child(PeStBindingPinKind::Texture, 1u);
    PeStBindingPinCache cache{};
    std::atomic<bool> start{false};
    auto markNone = [](auto&&) noexcept {};
    auto releasePin = [](PeStBindingPinKind, void* p, PeHotChildHeader* h) noexcept {
      check(h->stPinEpoch == 0u, "concurrent drain cleared stamp before release");
      static_cast<FakeChild*>(p)->releasePrivate(true);
    };

    // Pin while public ref is 1 so external thread can safely drop 1->0 concurrently.
    check(cache.pinIfNeeded(child.kind, &child, &child.hdr, markNone, releasePin), "initial pin");

    std::thread external([&]() noexcept {
      while (!start.load(std::memory_order_acquire)) {
      }
      child.hdr.acquirePublicWithParents([]() noexcept {});
      (void)child.hdr.releasePublicWithParents(
          []() noexcept {},
          [&]() noexcept { child.destroyCount.fetch_add(1u, std::memory_order_relaxed); });
      (void)child.hdr.releasePublicWithParents(
          []() noexcept {},
          [&]() noexcept { child.destroyCount.fetch_add(1u, std::memory_order_relaxed); });
    });

    start.store(true, std::memory_order_release);
    cache.endEpoch(markNone, releasePin);
    cache.endEpoch(markNone, releasePin);
    cache.drainAll(releasePin);
    external.join();

    check(child.destroyCount.load(std::memory_order_relaxed) == 1u,
          "concurrent public release + ST pin eviction destroys exactly once");
    check(child.hdr.lifetime.publicRefs() == 0u && child.hdr.lifetime.privateRefs() == 0u,
          "terminal (0,0) reached cleanly");
  }
}

}  // namespace

int main() {
  testWarmHitMissUnbindAndColdOverwrite();
  testEndEpochWarmEvictionAndBorrowedProtection();
  testEpochWraparoundIsomorphism();
  testCapacityOverflowAutoEvictsUnbound();
  testConcurrentPublicLifecycleAndStPinCache();
  std::puts("dxmt9-pe-st-binding-pin-spec: PASS");
  return 0;
}
