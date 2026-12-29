#include "pe/lifetime/d3d9_pe_com_cache.hpp"
#include "pe/lifetime/d3d9_pe_cached_com_lifetime.hpp"
#include "pe/lifetime/d3d9_pe_dual_com_lifetime.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"
#include "wire/d3d9_vertex_decl_codec.hpp"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};
void check(bool condition, std::string_view message) {
  if (!condition) throw TestFailure(std::string(message));
}

struct FakeCom {
  unsigned refs = 1u;
  unsigned AddRef() noexcept { return ++refs; }
  unsigned Release() noexcept { return --refs; }
};

template <typename T>
struct FailingAllocator {
  using value_type = T;
  bool* fail = nullptr;

  FailingAllocator() = default;
  explicit FailingAllocator(bool* value) : fail(value) {}
  template <typename U>
  FailingAllocator(const FailingAllocator<U>& other) : fail(other.fail) {}

  T* allocate(std::size_t count) {
    if (fail && *fail) throw std::bad_alloc();
    return std::allocator<T>{}.allocate(count);
  }
  void deallocate(T* value, std::size_t count) noexcept {
    std::allocator<T>{}.deallocate(value, count);
  }
  template <typename U>
  bool operator==(const FailingAllocator<U>& other) const noexcept {
    return fail == other.fail;
  }
};

using CacheValue = std::pair<const unsigned, FakeCom*>;
using Cache = std::unordered_map<unsigned, FakeCom*, std::hash<unsigned>, std::equal_to<unsigned>,
                                 FailingAllocator<CacheValue>>;

using dxmt9::d3d9::pe::CachedComAction;
using dxmt9::d3d9::pe::CachedComLifetime;
using dxmt9::d3d9::pe::CachedComTransition;
using dxmt9::d3d9::pe::DualComAction;
using dxmt9::d3d9::pe::DualComLifetime;
using dxmt9::d3d9::pe::kCachedComCacheCredit;
using dxmt9::d3d9::pe::kCachedComExternalMask;
using dxmt9::d3d9::pe::kDualComRefMax;
using dxmt9::d3d9::pe::planCachedComTransition;
using dxmt9::d3d9::pe::planDualComTransition;

struct PrivateFakeCom {
  CachedComLifetime lifetime{};
  std::uint32_t cacheAcquires = 0u;
  std::uint32_t cacheReleases = 0u;
  bool destroyed = false;

  unsigned AddRef() noexcept {
    return lifetime.transition(CachedComAction::AcquireExternal).externalRefs;
  }
  unsigned Release() noexcept {
    const auto transition = lifetime.transition(CachedComAction::ReleaseExternal);
    destroyed = destroyed || transition.destroy;
    return transition.externalRefs;
  }
};

struct PrivateCacheCredit {
  template <typename Interface>
  static void acquire(Interface* object) noexcept {
    const auto transition = object->lifetime.transition(CachedComAction::AcquireCache);
    if (transition.valid) ++object->cacheAcquires;
  }

  template <typename Interface>
  static void release(Interface* object) noexcept {
    const auto transition = object->lifetime.transition(CachedComAction::ReleaseCache);
    if (transition.valid) ++object->cacheReleases;
    object->destroyed = object->destroyed || transition.destroy;
  }
};

using PrivateCacheValue = std::pair<const unsigned, PrivateFakeCom*>;
using PrivateCache =
    std::unordered_map<unsigned, PrivateFakeCom*, std::hash<unsigned>, std::equal_to<unsigned>,
                       FailingAllocator<PrivateCacheValue>>;

void testCanonicalDuplicateOwnership() {
  bool fail = false;
  Cache cache(0u, std::hash<unsigned>{}, std::equal_to<unsigned>{},
              FailingAllocator<CacheValue>(&fail));
  FakeCom first;
  FakeCom* canonical = nullptr;
  check(D3D9PeCanonicalizeComCacheInsertion(cache, 3u, &first, &canonical) ==
                D3D9PeComCacheInsertStatus::Inserted &&
            canonical == &first && first.refs == 2u,
        "first insertion leaves one caller and one cache reference");

  FakeCom loser;
  canonical = nullptr;
  check(D3D9PeCanonicalizeComCacheInsertion(cache, 3u, &loser, &canonical) ==
                D3D9PeComCacheInsertStatus::Existing &&
            canonical == &first && loser.refs == 0u && first.refs == 3u,
        "duplicate insertion destroys the loser and returns canonical ref");
  canonical->Release();
  cache.begin()->second->Release();
  cache.clear();
  first.Release();
  check(first.refs == 0u, "canonical caller/cache ownership balances once");
}

void testActualAllocatorFailureBalancesCandidate() {
  bool fail = true;
  Cache cache(0u, std::hash<unsigned>{}, std::equal_to<unsigned>{},
              FailingAllocator<CacheValue>(&fail));
  FakeCom candidate;
  FakeCom* canonical = reinterpret_cast<FakeCom*>(0x1u);
  check(D3D9PeCanonicalizeComCacheInsertion(cache, 7u, &candidate, &canonical) ==
                D3D9PeComCacheInsertStatus::OutOfMemory &&
            canonical == nullptr && candidate.refs == 0u && cache.empty(),
        "real unordered_map allocation failure consumes both candidate refs");
}

void testPrivateCacheCreditCanonicalOwnership() {
  bool fail = false;
  PrivateCache cache(0u, std::hash<unsigned>{}, std::equal_to<unsigned>{},
                     FailingAllocator<PrivateCacheValue>(&fail));
  PrivateFakeCom first;
  PrivateFakeCom* canonical = nullptr;
  check(D3D9PeCanonicalizeComCacheInsertion<PrivateCacheCredit>(cache, 3u, &first, &canonical) ==
                D3D9PeComCacheInsertStatus::Inserted &&
            canonical == &first && first.cacheAcquires == 1u && first.cacheReleases == 0u &&
            first.lifetime.packed() == (1u | kCachedComCacheCredit),
        "private cache credit inserts with public one plus cache one");

  PrivateFakeCom loser;
  canonical = nullptr;
  check(D3D9PeCanonicalizeComCacheInsertion<PrivateCacheCredit>(cache, 3u, &loser, &canonical) ==
                D3D9PeComCacheInsertStatus::Existing &&
            canonical == &first && loser.cacheAcquires == 1u && loser.cacheReleases == 1u &&
            loser.destroyed && loser.lifetime.packed() == 0u &&
            first.lifetime.packed() == (2u | kCachedComCacheCredit),
        "private duplicate releases loser cache credit before public ref");

  canonical->Release();
  PrivateCacheCredit::release(cache.begin()->second);
  check(first.lifetime.packed() == 1u && first.cacheReleases == 1u,
        "private canonical caller/cache ownership separates cleanly");
  first.Release();
  cache.clear();
  check(first.destroyed && first.lifetime.packed() == 0u,
        "private canonical object reaches terminal state once");
}

void testPrivateCacheCreditAllocatorFailure() {
  bool fail = true;
  PrivateCache cache(0u, std::hash<unsigned>{}, std::equal_to<unsigned>{},
                     FailingAllocator<PrivateCacheValue>(&fail));
  PrivateFakeCom candidate;
  PrivateFakeCom* canonical = reinterpret_cast<PrivateFakeCom*>(0x1u);
  check(
      D3D9PeCanonicalizeComCacheInsertion<PrivateCacheCredit>(cache, 7u, &candidate, &canonical) ==
              D3D9PeComCacheInsertStatus::OutOfMemory &&
          canonical == nullptr && candidate.cacheAcquires == 1u && candidate.cacheReleases == 1u &&
          candidate.destroyed && candidate.lifetime.packed() == 0u && cache.empty(),
      "private allocator failure releases cache then public ownership");
}

void checkTransitionShape(std::uint32_t packed, CachedComAction action,
                          const CachedComTransition& transition) {
  check(transition.externalRefs == (transition.next & kCachedComExternalMask),
        "transition exposes the next public external count");
  if (transition.valid) {
    const bool idempotentZeroCachedRelease =
        action == CachedComAction::ReleaseExternal && packed == kCachedComCacheCredit;
    check(transition.next != packed || action == CachedComAction::AcquireExternal ||
              idempotentZeroCachedRelease,
          "valid transition changes the packed lifetime state (except idempotent 0-release)");
    check(!(transition.acquireParents && transition.releaseParents),
          "one transition cannot acquire and release parent holds");
  } else {
    check(transition.next == packed && !transition.destroy && !transition.acquireParents &&
              !transition.releaseParents,
          "invalid transition is side-effect free");
  }
}

void testCachedLifetimeReducerSmallDomain() {
  constexpr CachedComAction actions[] = {
      CachedComAction::AcquireExternal,
      CachedComAction::ReleaseExternal,
      CachedComAction::AcquireCache,
      CachedComAction::ReleaseCache,
  };
  for (std::uint32_t external = 0u; external < 8u; ++external) {
    for (const bool cached : {false, true}) {
      const auto packed = external | (cached ? kCachedComCacheCredit : 0u);
      for (const auto action : actions) {
        const auto transition = planCachedComTransition(packed, action);
        checkTransitionShape(packed, action, transition);
        const bool expected = [&] {
          switch (action) {
            case CachedComAction::AcquireExternal:
              return packed != 0u;
            case CachedComAction::ReleaseExternal:
              return external != 0u || cached;
            case CachedComAction::AcquireCache:
              return packed != 0u && !cached;
            case CachedComAction::ReleaseCache:
              return cached;
          }
          return false;
        }();
        check(transition.valid == expected,
              "small-domain action validity follows terminal/cache state");
        if (!transition.valid) continue;
        switch (action) {
          case CachedComAction::AcquireExternal:
            check(transition.externalRefs == external + 1u &&
                      transition.acquireParents == (external == 0u) && !transition.destroy &&
                      !transition.releaseParents,
                  "external acquire updates parent hold only on 0-to-1");
            break;
          case CachedComAction::ReleaseExternal:
            if (external == 0u) {
              check(transition.next == packed && transition.externalRefs == 0u &&
                        !transition.releaseParents && !transition.destroy,
                    "cached 0-external release is an idempotent no-op returning 0");
            } else {
              check(transition.externalRefs == external - 1u &&
                        transition.releaseParents == (external == 1u) &&
                        transition.destroy == (external == 1u && !cached),
                    "external release updates parent hold only on 1-to-0");
            }
            break;
          case CachedComAction::AcquireCache:
            check(transition.next == (packed | kCachedComCacheCredit) &&
                      !transition.acquireParents && !transition.releaseParents &&
                      !transition.destroy,
                  "first cache acquire consumes only one private credit");
            break;
          case CachedComAction::ReleaseCache:
            check(transition.next == external && !transition.acquireParents &&
                      !transition.releaseParents && transition.destroy == (external == 0u),
                  "cache release drops only the private credit");
            break;
        }
      }
    }
  }
}

void testCachedLifetimeExtremaAndTerminalRules() {
  const auto maxExternal = kCachedComExternalMask;
  check(!planCachedComTransition(maxExternal, CachedComAction::AcquireExternal).valid,
        "public reference overflow is rejected");
  check(!planCachedComTransition(maxExternal | kCachedComCacheCredit,
                                 CachedComAction::AcquireExternal)
             .valid,
        "cached public reference overflow is rejected");
  check(!planCachedComTransition(0u, CachedComAction::AcquireExternal).valid,
        "dead object cannot be resurrected");
  check(!planCachedComTransition(0u, CachedComAction::ReleaseExternal).valid,
        "dead object cannot release an external reference");
  check(!planCachedComTransition(0u, CachedComAction::ReleaseCache).valid,
        "dead object cannot release a duplicate cache credit");
  const auto cachedZeroRelease =
      planCachedComTransition(kCachedComCacheCredit, CachedComAction::ReleaseExternal);
  check(cachedZeroRelease.valid && cachedZeroRelease.next == kCachedComCacheCredit &&
            cachedZeroRelease.externalRefs == 0u && !cachedZeroRelease.releaseParents &&
            !cachedZeroRelease.destroy,
        "cache-only implicit object treats extra Release at 0 as idempotent no-op");
  check(!planCachedComTransition(kCachedComCacheCredit, CachedComAction::AcquireCache).valid,
        "duplicate cache acquisition is rejected");

  const auto lastExternal = planCachedComTransition(1u, CachedComAction::ReleaseExternal);
  check(lastExternal.valid && lastExternal.next == 0u && lastExternal.externalRefs == 0u &&
            lastExternal.destroy,
        "uncached final external release reaches terminal state");
  const auto lastCachedExternal =
      planCachedComTransition(1u | kCachedComCacheCredit, CachedComAction::ReleaseExternal);
  check(lastCachedExternal.valid && lastCachedExternal.next == kCachedComCacheCredit &&
            lastCachedExternal.releaseParents && !lastCachedExternal.destroy,
        "cache credit keeps the object alive after final external release");
  const auto cacheOnlyReacquire =
      planCachedComTransition(kCachedComCacheCredit, CachedComAction::AcquireExternal);
  check(cacheOnlyReacquire.valid && cacheOnlyReacquire.externalRefs == 1u &&
            cacheOnlyReacquire.next == kCachedComCacheCredit + 1u &&
            cacheOnlyReacquire.acquireParents,
        "live cache permits a guarded external reacquire");

  const auto invalidAction = planCachedComTransition(1u, static_cast<CachedComAction>(0xffu));
  check(!invalidAction.valid, "unknown action is rejected");
}

void testCachedLifetimeReleaseOrders() {
  CachedComLifetime first;
  const auto cache = first.transition(CachedComAction::AcquireCache);
  check(!cache.acquireParents && !cache.releaseParents &&
            first.packed() == (1u | kCachedComCacheCredit),
        "cache acquisition records one private credit without parent effects");
  const auto external = first.transition(CachedComAction::ReleaseExternal);
  check(external.externalRefs == 0u && !external.destroy && external.releaseParents &&
            first.packed() == kCachedComCacheCredit,
        "last external release leaves a cache-only object alive");
  const auto destroy = first.transition(CachedComAction::ReleaseCache);
  check(!destroy.releaseParents && destroy.destroy && first.packed() == 0u,
        "cache eviction destroys after the external count is empty");

  CachedComLifetime second;
  second.transition(CachedComAction::AcquireCache);
  const auto evict = second.transition(CachedComAction::ReleaseCache);
  check(!evict.releaseParents && !evict.destroy && second.packed() == 1u,
        "cache eviction preserves a live external caller");
  const auto final = second.transition(CachedComAction::ReleaseExternal);
  check(final.destroy && second.packed() == 0u,
        "last external release destroys after cache eviction");

  CachedComLifetime third;
  third.transition(CachedComAction::AcquireCache);
  third.transition(CachedComAction::AcquireExternal);
  third.transition(CachedComAction::ReleaseExternal);
  third.transition(CachedComAction::ReleaseExternal);
  const auto finalCached = third.transition(CachedComAction::ReleaseCache);
  check(finalCached.destroy && third.packed() == 0u,
        "extra external acquire/release does not duplicate cache ownership");
}

// R-CORE-4.9.1: real recursive fake ownership using the production reducer.
// ASan can detect an accidental access after child/parent deletion here.
struct NodeReceipt {
  bool alive = true;
  unsigned destroyed = 0u;
};

struct LifetimeNode {
  CachedComLifetime lifetime{};
  NodeReceipt* receipt;
  LifetimeNode* device = nullptr;
  LifetimeNode* container = nullptr;
  LifetimeNode* child = nullptr;
  bool strongCache = false;

  LifetimeNode(NodeReceipt& value, LifetimeNode* d = nullptr, LifetimeNode* c = nullptr)
      : receipt(&value), device(d), container(c) {
    if (device) device->AddRef();
    if (container) container->AddRef();
  }
  ~LifetimeNode() noexcept(false) {
    check(!device || device->receipt->alive, "device survives child destructor");
    check(!container || container->receipt->alive, "container survives child destructor");
    clearCache();
    check(receipt->alive && receipt->destroyed == 0u,
          "wrapper is physically destroyed exactly once");
    receipt->alive = false;
    ++receipt->destroyed;
  }
  unsigned AddRef() {
    auto* const d = device;
    auto* const c = container;
    const auto step = lifetime.transition(CachedComAction::AcquireExternal);
    if (step.acquireParents) {
      if (d) d->AddRef();
      if (c) c->AddRef();
    }
    return step.externalRefs;
  }
  unsigned Release() {
    auto* const d = device;
    auto* const c = container;
    const auto step = lifetime.transition(CachedComAction::ReleaseExternal);
    if (step.destroy) delete this;
    if (step.releaseParents) {
      if (c) c->Release();
      if (d) d->Release();
    }
    return step.externalRefs;
  }
  void releaseCache() {
    const auto step = lifetime.transition(CachedComAction::ReleaseCache);
    if (step.destroy) delete this;
  }
  void setCache(LifetimeNode* value, bool strong = false) {
    check(child == nullptr, "one canonical child per bounded parent");
    child = value;
    strongCache = strong;
    if (strong)
      child->AddRef();
    else
      child->lifetime.transition(CachedComAction::AcquireCache);
  }
  void clearCache() {
    auto* const saved = child;
    const bool strong = strongCache;
    child = nullptr;  // Detach before a callback can reentrantly delete this.
    if (saved) {
      if (strong)
        saved->Release();
      else
        saved->releaseCache();
    }
  }
};

void testReentrantSurfaceSwapchainCacheComposition() {
  // Exhaust all six caller-release orders for implicit and additional chains.
  // Each operation includes recursive cache eviction and parent Release calls,
  // not a separate test-only counter adjustment after the operation.
  constexpr unsigned orders[][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2},
                                    {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
  for (const bool implicit : {false, true}) {
    for (const auto& order : orders) {
      NodeReceipt receipts[3]{};
      LifetimeNode* nodes[3]{};
      nodes[0] = new LifetimeNode(receipts[0]);
      nodes[1] = new LifetimeNode(receipts[1], nodes[0]);
      nodes[2] = new LifetimeNode(receipts[2], nodes[0], nodes[1]);
      if (implicit) nodes[0]->setCache(nodes[1]);
      nodes[1]->setCache(nodes[2]);
      for (const auto index : order)
        nodes[index]->Release();
      for (const auto& receipt : receipts)
        check(!receipt.alive && receipt.destroyed == 1u,
              "all release orders retire device, swapchain and surface once");
    }
  }

  NodeReceipt receipts[3]{};
  auto* device = new LifetimeNode(receipts[0]);
  auto* swapchain = new LifetimeNode(receipts[1], device);
  auto* surface = new LifetimeNode(receipts[2], device, swapchain);
  device->setCache(swapchain);
  swapchain->setCache(surface);
  surface->Release();
  swapchain->Release();
  check(device->lifetime.packed() == 1u, "cache-only children do not retain device");
  // The live root and unmodified caches dominate this simulated getter.
  surface->AddRef();
  check(device->lifetime.packed() == 3u,
        "cache-only surface reacquires both device and container parent holds");
  device->clearCache();  // Reset evicts cache, but external surface stays valid.
  check(receipts[1].alive && receipts[2].alive, "external child survives eviction");
  surface->Release();
  check(!receipts[1].alive && !receipts[2].alive,
        "last surface release recursively deletes its additional-style parent");
  device->Release();
  check(!receipts[0].alive, "device retires after remaining caller releases");
}

void testStrongCacheParentCycleCounterexample() {
  NodeReceipt receipts[3]{};
  auto* device = new LifetimeNode(receipts[0]);
  auto* swapchain = new LifetimeNode(receipts[1], device);
  auto* surface = new LifetimeNode(receipts[2], device, swapchain);
  device->setCache(swapchain, true);
  swapchain->setCache(surface, true);
  surface->Release();
  swapchain->Release();
  check(device->Release() == 2u, "public cache mutant reproduces final Release 2");
  for (const auto& receipt : receipts)
    check(receipt.alive && receipt.destroyed == 0u, "strong cache graph is cyclic");
  // Test-only cleanup of the intentional mutant, not a production workaround.
  device->clearCache();
  swapchain->clearCache();
  for (const auto& receipt : receipts)
    check(!receipt.alive && receipt.destroyed == 1u, "mutant test does not leak");
}

void testDualComLifetimeAndSwapchainBackbufferPinning() {
  // Terminal (0, 0) rejects every action.
  for (const auto act : {DualComAction::AcquirePublic, DualComAction::ReleasePublic,
                         DualComAction::AcquirePrivate, DualComAction::ReleasePrivate}) {
    check(!planDualComTransition(0u, 0u, act).valid, "dual (0,0) is strictly terminal");
  }
  // Overflow guards.
  check(!planDualComTransition(kDualComRefMax, 0u, DualComAction::AcquirePublic).valid,
        "dual public overflow rejected");
  check(!planDualComTransition(1u, kDualComRefMax, DualComAction::AcquirePrivate).valid,
        "dual private overflow rejected");
  // Idempotent 0-release while private ref is live.
  const auto zeroRel = planDualComTransition(0u, 2u, DualComAction::ReleasePublic);
  check(zeroRel.valid && zeroRel.nextPublic == 0u && zeroRel.nextPrivate == 2u &&
            !zeroRel.releaseParents && !zeroRel.destroy,
        "dual ReleasePublic at (0, priv>0) is an idempotent no-op");

  // Simulate additional-swapchain-first:
  // swapchain starts (pub=1, priv=0); backbuffer pins swapchain privately (priv=1)
  // without changing swapchain's public refcount.
  DualComLifetime swapchain;
  check(swapchain.publicRefs() == 1u && swapchain.privateRefs() == 0u,
        "swapchain starts with (1, 0)");
  const auto pin = swapchain.transition(DualComAction::AcquirePrivate);
  check(pin.valid && pin.nextPublic == 1u && pin.nextPrivate == 1u && !pin.acquireParents,
        "backbuffer private pin does not perturb swapchain public refcount");
  // Caller drops swapchain first: public hits 0 (releases device), but object survives.
  const auto scDrop = swapchain.transition(DualComAction::ReleasePublic);
  check(scDrop.valid && scDrop.nextPublic == 0u && scDrop.nextPrivate == 1u &&
            scDrop.releaseParents && !scDrop.destroy,
        "swapchain survives caller Release while backbuffer holds private pin");
  // Backbuffer::GetContainer resurrects swapchain public 0->1 then releases 1->0.
  const auto getCont = swapchain.transition(DualComAction::AcquirePublic);
  check(getCont.valid && getCont.nextPublic == 1u && getCont.acquireParents,
        "GetContainer reacquires swapchain public 0->1 and device ref");
  const auto relCont = swapchain.transition(DualComAction::ReleasePublic);
  check(relCont.valid && relCont.nextPublic == 0u && relCont.releaseParents && !relCont.destroy,
        "GetContainer release drops device ref and keeps swapchain pinned");
  // Backbuffer final release drops private pin -> swapchain destroys cleanly.
  const auto unpin = swapchain.transition(DualComAction::ReleasePrivate);
  check(unpin.valid && unpin.nextPublic == 0u && unpin.nextPrivate == 0u && unpin.destroy &&
            !unpin.releaseParents,
        "final private unpin destroys swapchain once without extra device release");
}

void testDualSlotBindingAcyclicityFvfCacheAndVdeclNonUaf() {
  struct DualFakeDevice {
    std::uint32_t refs = 1u;
    std::uint32_t defaultPoolRefs = 0u;
    bool destroyed = false;
    void AddRef() noexcept { ++refs; }
    std::uint32_t Release() noexcept {
      --refs;
      if (refs == 0u) destroyed = true;
      return refs;
    }
  };
  struct DualFakeChild {
    DualComLifetime lifetime{};
    DualFakeDevice* device = nullptr;
    bool tracksDefaultPool = false;
    bool* destroyedFlag = nullptr;

    DualFakeChild(DualFakeDevice* dev, bool defaultPool, bool* destroyed)
        : device(dev), tracksDefaultPool(defaultPool), destroyedFlag(destroyed) {
      if (device) {
        device->AddRef();
        if (tracksDefaultPool) ++device->defaultPoolRefs;
      }
    }
    ~DualFakeChild() {
      if (destroyedFlag) *destroyedFlag = true;
    }
    std::uint32_t AddRef() noexcept {
      auto* const dev = device;
      const bool pd = tracksDefaultPool;
      const auto step = lifetime.transition(DualComAction::AcquirePublic);
      if (step.acquireParents && dev) {
        dev->AddRef();
        if (pd) ++dev->defaultPoolRefs;
      }
      return step.nextPublic;
    }
    std::uint32_t Release() noexcept {
      auto* const dev = device;
      const bool pd = tracksDefaultPool;
      const auto step = lifetime.transition(DualComAction::ReleasePublic);
      if (step.destroy) delete this;
      if (step.releaseParents && dev) {
        if (pd && dev->defaultPoolRefs > 0u) --dev->defaultPoolRefs;
        dev->Release();
      }
      return step.nextPublic;
    }
    void acquirePrivate() noexcept { (void)lifetime.transition(DualComAction::AcquirePrivate); }
    void releasePrivate() noexcept {
      if (lifetime.transition(DualComAction::ReleasePrivate).destroy) delete this;
    }
  };

  // 1. Device-bound POOL_DEFAULT child acyclicity & vdecl non-UAF:
  DualFakeDevice dev;
  bool childDestroyed = false;
  auto* child = new DualFakeChild(&dev, /*defaultPool=*/true, &childDestroyed);
  check(dev.refs == 2u && dev.defaultPoolRefs == 1u, "created child holds device + defaultPool");
  // Bind to device slot (private ref): public refcount stays 1.
  child->acquirePrivate();
  check(child->lifetime.publicRefs() == 1u && child->lifetime.privateRefs() == 1u,
        "slot binding does not inflate child public refcount");
  // User releases child while still bound: child survives (no UAF), device & defaultPool drop!
  check(child->Release() == 0u, "user Release reaches 0 while slot holds private ref");
  check(!childDestroyed && dev.refs == 1u && dev.defaultPoolRefs == 0u,
        "bound child survives user Release without leaking device or blocking Reset");
  // Fast non-terminal check must return false when (pub=0, priv=1) so cold destructor runs.
  check(!child->lifetime.tryReleasePrivateNonTerminal(),
        "tryReleasePrivateNonTerminal returns false for terminal (0,1)");
  // GetVertexDeclaration / GetTexture resurrects public 0->1 then releases 1->0 cleanly.
  check(child->AddRef() == 1u && dev.refs == 2u && dev.defaultPoolRefs == 1u,
        "getter reacquires public 0->1 and parent holds");
  check(child->Release() == 0u && dev.refs == 1u && dev.defaultPoolRefs == 0u,
        "getter release restores (0,1) and drops parent holds");
  // Final device Release reaches 0 (no cycle!), then destructor unbinds slot and destroys child.
  check(dev.Release() == 0u && dev.destroyed, "device reaches 0 with child still bound");
  child->releasePrivate();
  check(childDestroyed, "device destructor unbind physically destroys child");

  // 2. fvfDeclCache_ private-only entry retains zero device refs:
  DualFakeDevice dev2;
  bool fvfDestroyed = false;
  auto* fvfDecl = new DualFakeChild(&dev2, /*defaultPool=*/false, &fvfDestroyed);
  fvfDecl->acquirePrivate();  // fvfDeclCache_
  fvfDecl->Release();         // drop initial public ref -> (0, 1)
  fvfDecl->acquirePrivate();  // vdecl_ bound slot -> (0, 2)
  check(!fvfDestroyed && dev2.refs == 1u, "fvfDeclCache_ + vdecl_ retain zero device refs");
  // Non-terminal private release succeeds inline for (0, 2) -> (0, 1).
  check(fvfDecl->lifetime.tryReleasePrivateNonTerminal() && fvfDecl->lifetime.privateRefs() == 1u &&
            !fvfDestroyed,
        "tryReleasePrivateNonTerminal succeeds inline when priv > 1");
  check(dev2.Release() == 0u && dev2.destroyed, "device reaches 0 with populated fvfDeclCache_");
  fvfDecl->releasePrivate();
  check(fvfDestroyed, "teardown frees cached FVF declaration cleanly");
}

void testDualComIndicatorSumMultithreadedStress() {
  struct StressState {
    DualComLifetime lifetime{1u, 0u};
    std::atomic<std::int64_t> parentHolds{1};
    std::atomic<std::uint32_t> destroyCount{0u};
    std::atomic<bool> stop{false};
  };

  StressState st;
  // Hold a guard private ref so threads can race 0<->1 public edges and
  // concurrent private acquire/release without hitting terminal 0 mid-test.
  st.lifetime.acquirePrivate();

  auto parentAcq = [&]() noexcept { st.parentHolds.fetch_add(1, std::memory_order_acq_rel); };
  auto parentRel = [&]() noexcept { st.parentHolds.fetch_sub(1, std::memory_order_acq_rel); };
  auto destroyFn = [&]() noexcept { st.destroyCount.fetch_add(1u, std::memory_order_acq_rel); };

  std::vector<std::thread> threads;
  // 2 threads racing acquirePublicWithParents / releasePublicWithParents (0<->1 and >=1).
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&]() {
      for (int i = 0; i < 10000; ++i) {
        st.lifetime.acquirePublicWithParents(parentAcq);
        st.lifetime.acquirePublicWithParents(parentAcq);
        st.lifetime.releasePublicWithParents(parentRel, destroyFn);
        st.lifetime.releasePublicWithParents(parentRel, destroyFn);
      }
    });
  }
  // 2 threads racing acquirePrivate / tryReleasePrivateNonTerminal / releasePrivate.
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&]() {
      for (int i = 0; i < 20000; ++i) {
        st.lifetime.acquirePrivate();
        if ((i & 1) == 0) {
          if (!st.lifetime.tryReleasePrivateNonTerminal()) {
            check(false, "unexpected terminal while guard private ref is held");
          }
        } else {
          if (st.lifetime.releasePrivate()) {
            check(false, "unexpected destroy while guard private ref is held");
          }
        }
      }
    });
  }
  for (auto& th : threads)
    th.join();

  check(st.destroyCount.load() == 0u, "zero premature destroys under stress");
  check(st.lifetime.publicRefs() == 1u, "publicRefs conserved under stress");
  check(st.lifetime.privateRefs() == 1u, "privateRefs conserved under stress");
  check(st.parentHolds.load() == 1, "parent holds conserved under stress");

  st.lifetime.releasePublicWithParents(parentRel, destroyFn);
  check(st.parentHolds.load() == 0, "parent hold dropped on 1->0");
  check(st.destroyCount.load() == 0u, "guard private ref prevents destroy on 1->0");
  check(!st.lifetime.tryReleasePrivateNonTerminal(), "terminal (0,1) blocks non-terminal drop");
  check(st.lifetime.releasePrivate(), "final private release triggers destroy exactly once");
  destroyFn();
  check(st.destroyCount.load() == 1u, "exactly one destroy");
}

void testImmutableOncePtrContract() {
  std::atomic<const void*> slot{nullptr};
  static constexpr int kVtableA = 1;
  static constexpr int kVtableB = 2;

  check(dxmt9::d3d9::pe::loadImmutableOncePtr(slot) == nullptr,
        "ImmutableOnce slot starts unpublished (nullptr)");
  dxmt9::d3d9::pe::publishImmutableOncePtr(slot, nullptr);
  check(dxmt9::d3d9::pe::loadImmutableOncePtr(slot) == nullptr,
        "publishing nullptr leaves ImmutableOnce slot unpublished");
  dxmt9::d3d9::pe::publishImmutableOncePtr(slot, &kVtableA);
  check(dxmt9::d3d9::pe::loadImmutableOncePtr(slot) == &kVtableA,
        "first non-null publish becomes visible via relaxed load");
  dxmt9::d3d9::pe::publishImmutableOncePtr(slot, &kVtableB);
  check(dxmt9::d3d9::pe::loadImmutableOncePtr(slot) == &kVtableA,
        "repeated publish is idempotent and does not overwrite");
}

void testDualComPrivateStageAdoptAndDiscard() {
  dxmt9::d3d9::pe::DualComLifetime obj(1u, 0u);
  int parentAcquires = 0;
  int parentReleases = 0;
  int destroys = 0;
  // Stage a private ref for StateBlock apply without touching publicRefs or parent edges.
  obj.acquirePrivate();
  check(obj.publicRefs() == 1u && obj.privateRefs() == 1u,
        "private stage adds private ref without perturbing publicRefs");
  // Public 1->0 releases parent hold while private staged ref keeps object alive.
  obj.releasePublicWithParents([&]() noexcept { ++parentReleases; },
                               [&]() noexcept { ++destroys; });
  check(obj.publicRefs() == 0u && obj.privateRefs() == 1u,
        "staged private ref keeps wrapper alive after public 1->0");
  check(parentReleases == 1 && destroys == 0, "parent released once, no premature destroy");
  // Adopt into live slot (ownership transferred without AddRef/Release), then drop on slot clear.
  check(!obj.tryReleasePrivateNonTerminal(), "final adopted private ref is terminal");
  check(obj.releasePrivate(), "final private release destroys once");
  ++destroys;
  check(destroys == 1 && parentAcquires == 0, "exact conservation on stage/adopt/drop");

  // Stage + discard path restores (pub, priv) identically.
  dxmt9::d3d9::pe::DualComLifetime discardObj(2u, 1u);
  discardObj.acquirePrivate();
  check(discardObj.publicRefs() == 2u && discardObj.privateRefs() == 2u,
        "stage increments privateRefs");
  check(discardObj.tryReleasePrivateNonTerminal(), "discard of staged ref is non-terminal");
  check(discardObj.publicRefs() == 2u && discardObj.privateRefs() == 1u,
        "discard restores exact (pub, priv)");
}

void testVertexHalfToFloatExhaustive() {
  auto refHalfToFloat = [](std::uint16_t value) noexcept -> float {
    const std::uint32_t sign = value & 0x8000u;
    const std::uint32_t exp = (value >> 10u) & 0x1fu;
    const std::uint32_t mant = value & 0x3ffu;
    float result = 0.0f;
    if (exp == 0u) {
      result = std::ldexp(static_cast<float>(mant), -24);
    } else if (exp == 0x1fu) {
      result = mant == 0u ? std::numeric_limits<float>::infinity()
                          : std::numeric_limits<float>::quiet_NaN();
    } else {
      result = std::ldexp(static_cast<float>(1024u + mant), static_cast<int>(exp) - 25);
    }
    return sign ? -result : result;
  };
  for (std::uint32_t i = 0u; i <= 0xffffu; ++i) {
    const auto h = static_cast<std::uint16_t>(i);
    const float got = dxmt9::d3d9::vertexHalfToFloat(h);
    const float expected = refHalfToFloat(h);
    std::uint32_t gotBits = 0u;
    std::uint32_t expBits = 0u;
    std::memcpy(&gotBits, &got, sizeof(gotBits));
    std::memcpy(&expBits, &expected, sizeof(expBits));
    if (std::isnan(expected)) {
      check(std::isnan(got) && ((gotBits & 0x80000000u) == (expBits & 0x80000000u)),
            "vertexHalfToFloat NaN sign and class match reference");
    } else {
      check(gotBits == expBits, "vertexHalfToFloat bit-exact match against std::ldexp");
    }
  }
}
}  // namespace

int main() {
  try {
    testCanonicalDuplicateOwnership();
    testActualAllocatorFailureBalancesCandidate();
    testPrivateCacheCreditCanonicalOwnership();
    testPrivateCacheCreditAllocatorFailure();
    testCachedLifetimeReducerSmallDomain();
    testCachedLifetimeExtremaAndTerminalRules();
    testCachedLifetimeReleaseOrders();
    testReentrantSurfaceSwapchainCacheComposition();
    testStrongCacheParentCycleCounterexample();
    testDualComLifetimeAndSwapchainBackbufferPinning();
    testDualSlotBindingAcyclicityFvfCacheAndVdeclNonUaf();
    testDualComIndicatorSumMultithreadedStress();
    testImmutableOncePtrContract();
    testDualComPrivateStageAdoptAndDiscard();
    testVertexHalfToFloatExhaustive();
  } catch (const TestFailure& failure) {
    std::cerr << "pe_com_cache_spec failed: " << failure.what() << '\n';
    return EXIT_FAILURE;
  }
  std::cout << "pe_com_cache_spec passed\n";
  return EXIT_SUCCESS;
}
