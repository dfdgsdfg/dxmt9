// Host coverage for the pure part of the PE texture level-surface memo
// (`src/d3d9/pe/d3d9_pe_level_surface_cache.hpp`). The COM wrappers that use it
// live in `d3d9_pe_device_child_surface.cpp`, which is PE-only (HDC/HBITMAP,
// IDirect3D*9), so only this policy core is host-testable; the wrapper wiring
// is compile-checked by the two PE cross lanes.

#include "pe/resources/d3d9_pe_level_surface_cache.hpp"
#include "pe/resources/d3d9_pe_subresource_lock.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << "\n";
    ++failures;
  }
}

struct FakeEntry {
  int handle = 0;
};

using Cache = dxmt9::d3d9::pe::LevelSurfaceCache<FakeEntry>;

void testEmptyLookupsMiss() {
  Cache cache;
  check(cache.find(0u) == nullptr, "empty cache misses index 0");
  check(cache.find(7u) == nullptr, "empty cache misses a high index");
  check(cache.resolvedCount() == 0u, "empty cache resolved count is zero");
}

void testStoreThenFind() {
  Cache cache;
  const auto* stored = cache.store(3u, FakeEntry{42});
  check(stored != nullptr, "store returns the memoized entry");
  check(stored->handle == 42, "stored entry keeps its payload");
  const auto* found = cache.find(3u);
  check(found == stored, "find returns the same storage as store");
  check(cache.resolvedCount() == 1u, "one resolved entry after one store");
  // Sparse fill: storing index 3 must not fabricate entries 0..2.
  check(cache.find(0u) == nullptr, "index below a stored slot stays unresolved");
  check(cache.find(2u) == nullptr, "gap slot stays unresolved");
}

void testStoreDoesNotOverwrite() {
  Cache cache;
  const auto* first = cache.store(1u, FakeEntry{10});
  const auto* second = cache.store(1u, FakeEntry{20});
  check(first == second, "re-store returns the already-stored entry");
  check(second->handle == 10, "re-store does not overwrite the first entry");
  check(cache.resolvedCount() == 1u, "re-store does not double-count");
}

void testUncacheableIndexRefused() {
  Cache cache;
  check(!Cache::cacheable(Cache::kMaxCachedIndex), "the bound itself is not cacheable");
  check(Cache::cacheable(Cache::kMaxCachedIndex - 1u), "one below the bound is cacheable");
  check(cache.store(Cache::kMaxCachedIndex, FakeEntry{1}) == nullptr,
        "store refuses an index at the bound");
  check(cache.find(Cache::kMaxCachedIndex) == nullptr, "find refuses an index at the bound");
  check(cache.store(0xffffffffu, FakeEntry{1}) == nullptr, "store refuses a bogus index");
  check(cache.resolvedCount() == 0u, "refused stores resolve nothing");
}

void testReleaseAllVisitsEveryResolvedEntryOnce() {
  Cache cache;
  cache.store(0u, FakeEntry{100});
  cache.store(5u, FakeEntry{105});
  cache.store(2u, FakeEntry{102});
  check(cache.resolvedCount() == 3u, "three resolved entries");

  std::vector<int> released;
  cache.releaseAll([&](FakeEntry& entry) { released.push_back(entry.handle); });
  check(released.size() == 3u, "releaseAll visits every resolved entry once");
  bool sawAll = released.size() == 3u;
  for (int wanted : {100, 102, 105}) {
    bool found = false;
    for (int got : released) {
      found = found || got == wanted;
    }
    sawAll = sawAll && found;
  }
  check(sawAll, "releaseAll visits exactly the stored entries");
  check(cache.resolvedCount() == 0u, "releaseAll empties the cache");
  check(cache.find(0u) == nullptr, "releaseAll drops resolved slots");

  // The container destructor path calls releaseAll unconditionally; a second
  // call (or a call on an untouched cache) must not double-release.
  released.clear();
  cache.releaseAll([&](FakeEntry& entry) { released.push_back(entry.handle); });
  check(released.empty(), "releaseAll is idempotent");
}

void testReuseAfterRelease() {
  Cache cache;
  cache.store(4u, FakeEntry{7});
  cache.releaseAll([](FakeEntry&) {});
  const auto* again = cache.store(4u, FakeEntry{9});
  check(again != nullptr && again->handle == 9, "the cache is reusable after releaseAll");
  check(cache.resolvedCount() == 1u, "resolved count restarts after release");
}

struct FakeContainer;

struct FakeSubresource {
  FakeContainer* owner = nullptr;
  std::uint32_t level = 0u;
  int privateTag = 0;

  std::uint32_t addRef() noexcept;
  std::uint32_t release() noexcept;
};

struct FakeContainer {
  std::uint32_t refs = 1u;
  int destroyedChildren = 0;
  dxmt9::d3d9::pe::ContainerSubresourceTable<FakeSubresource, 4u> table{};

  std::uint32_t addRef() noexcept { return ++refs; }
  std::uint32_t release() noexcept {
    const auto r = --refs;
    if (r == 0u) {
      table.destroyAll([this](FakeSubresource* child) noexcept {
        ++destroyedChildren;
        delete child;
      });
    }
    return r;
  }

  FakeSubresource* getLevel(std::uint32_t level) noexcept {
    auto* child = table.getOrCreate(
        level, [this, level]() noexcept { return new FakeSubresource{this, level, 0}; },
        [](FakeSubresource* p) noexcept { delete p; });
    if (child) child->addRef();
    return child;
  }
};

std::uint32_t FakeSubresource::addRef() noexcept {
  return owner->addRef();
}
std::uint32_t FakeSubresource::release() noexcept {
  return owner->release();
}

void testContainerSubresourceTableCanonicalIdentityAndDelegatedRefcount() {
  FakeContainer container;
  int createCalls = 0;
  auto* first = container.table.getOrCreate(
      0u,
      [&]() noexcept {
        ++createCalls;
        return new FakeSubresource{&container, 0u, 77};
      },
      [](FakeSubresource* p) noexcept { delete p; });
  check(first != nullptr && createCalls == 1, "first inline getOrCreate constructs once");
  first->addRef();
  check(container.refs == 2u, "subresource addRef delegates to container");

  auto* second = container.getLevel(0u);
  check(second == first, "repeated getLevel returns identical canonical pointer");
  check(second->privateTag == 77, "canonical pointer preserves subresource private state");
  check(container.refs == 3u, "repeated getLevel increments container refcount");

  // Releasing both subresource refs while container still holds ref=1 must NOT
  // destroy the canonical subresource (D3D9 subresource lifetime contract).
  check(first->release() == 2u, "first subresource release drops container ref to 2");
  check(second->release() == 1u, "second subresource release drops container ref to 1");
  check(container.destroyedChildren == 0, "subresource survives while container is alive");
  check(first->addRef() == 2u, "re-acquiring live subresource delegates cleanly");
  check(first->release() == 1u, "releasing re-acquired ref restores container ref to 1");

  // Overflow index (>= InlineSlots = 4) also preserves canonical identity.
  auto* ov1 = container.getLevel(10u);
  auto* ov2 = container.getLevel(10u);
  check(ov1 != nullptr && ov1 == ov2, "overflow slot preserves canonical pointer identity");
  check(container.refs == 3u, "overflow getLevel delegates AddRef to container");
  check(ov1->release() == 2u, "overflow release 1");
  check(ov2->release() == 1u, "overflow release 2");

  // Failed creation must not poison the slot.
  int failedAttempts = 0;
  auto* missing = container.table.getOrCreate(
      2u,
      [&]() noexcept -> FakeSubresource* {
        ++failedAttempts;
        return nullptr;
      },
      [](FakeSubresource* p) noexcept { delete p; });
  check(missing == nullptr && failedAttempts == 1, "failed creation returns nullptr");
  auto* recovered = container.getLevel(2u);
  check(recovered != nullptr, "slot remains creatable after failed attempt");
  check(recovered->release() == 1u, "release recovered subresource");

  // Final container release destroys every canonical subresource exactly once.
  check(container.release() == 0u, "final container release reaches zero");
  check(container.destroyedChildren == 3, "all three canonical subresources destroyed once");
  container.table.destroyAll([&](FakeSubresource*) noexcept { ++container.destroyedChildren; });
  check(container.destroyedChildren == 3, "destroyAll is idempotent");
}

void testInitialManagedTextureLock() {
  using namespace dxmt9::api_constants;
  dxmt9::d3d9::pe::PeSubresourceLockTable<2u> table;
  const auto* level = table.slot(0u);
  constexpr auto read = kD3DLOCK_READONLY;
  constexpr auto managed = kD3DPOOL_MANAGED;
  check(level->initialLockFlags(read, managed, true, true) == 0u,
        "Gothic 3 can initialize a fresh managed mip through a full READONLY lock");
  check(level->initialLockFlags(read, managed, true, false) == read,
        "normal profiles preserve READONLY");
  check(level->initialLockFlags(read, managed, false, true) == read,
        "partial reads retain their original intent");
  for (auto pool : {kD3DPOOL_DEFAULT, kD3DPOOL_SYSTEMMEM, kD3DPOOL_SCRATCH}) {
    check(level->initialLockFlags(read, pool, true, true) == read,
          "other resource pools preserve READONLY");
  }
  for (auto flags : {0u, kD3DLOCK_NOSYSLOCK, read | kD3DLOCK_NOSYSLOCK}) {
    check(level->initialLockFlags(flags, managed, true, true) == flags,
          "unrelated lock combinations remain unchanged");
  }
  table.markWritten(0u);
  check(level->initialLockFlags(read, managed, true, true) == read,
        "repeated reads of initialized levels stay read-only");
  check(table.slot(1u)->initialLockFlags(read, managed, true, true) == 0u,
        "an unwritten sibling mip still needs initialization");
}

void testSubresourceLockTableAndGdiDibLayout() {
  dxmt9::d3d9::pe::PeSubresourceLockTable<4u> table;
  check(table.allowFreshOrDiscardUma(0u, false), "fresh subresource allows non-DISCARD UMA");
  table.markWritten(0u);
  check(!table.allowFreshOrDiscardUma(0u, false), "A2 written subresource rejects non-DISCARD UMA");
  check(table.allowFreshOrDiscardUma(0u, true), "A2 written subresource still allows DISCARD UMA");
  check(table.allowFreshOrDiscardUma(1u, false), "unwritten sibling still allows fresh UMA");
  table.markAllWritten();
  check(!table.allowFreshOrDiscardUma(1u, false),
        "A2 markAllWritten disables fresh UMA on every subresource");
  check(!table.allowFreshOrDiscardUma(4u, false), "out-of-range subresource rejects fresh UMA");

  // A5: shared slot + UMA sync state visible to both container and surface view.
  auto* slot = table.slot(2u);
  auto* sync = &table.umaSync;
  check(slot != nullptr, "slot 2 accessible");
  slot->transitionTo(dxmt9::d3d9::generated::SubresourceLockTag::UmaLocked, 0u, nullptr);
  sync->hasPendingUmaUpload = true;
  sync->lastUmaUploadSeq = 7u;
  check(table.slots[2].isLocked() && table.slots[2].isUmaLocked(),
        "surface lock visible on container");
  int aborted = 0;
  table.abortActiveUmaLocks([&]() noexcept { ++aborted; });
  check(aborted == 1 && !slot->isLocked() && !slot->isUmaLocked(),
        "abort clears shared UMA lock once");
  slot->enterDc();
  check(table.slots[2].isDcActive(), "dcActive shared with container");

  // A4: DIB layout descriptors and unsupported format rejection.
  const auto argb = dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(21u, 16u, 16u);
  check(argb && argb->bitCount == 32u && argb->compression == 0u && argb->rowCopyBytes == 64u &&
            argb->dibPitch == 64u,
        "A8R8G8B8 DIB layout");
  const auto xrgb = dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(22u, 10u, 10u);
  check(xrgb && xrgb->bitCount == 32u && xrgb->compression == 0u && xrgb->dibPitch == 40u,
        "X8R8G8B8 DIB layout");
  const auto rgb24 = dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(20u, 5u, 4u);
  check(rgb24 && rgb24->bitCount == 24u && rgb24->rowCopyBytes == 15u && rgb24->dibPitch == 16u,
        "R8G8B8 odd-width DWORD pitch alignment");
  const auto r5g6b5 = dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(23u, 5u, 2u);
  check(r5g6b5 && r5g6b5->bitCount == 16u && r5g6b5->compression == 3u &&
            r5g6b5->masks[0] == 0xF800u && r5g6b5->masks[1] == 0x07E0u &&
            r5g6b5->masks[2] == 0x001Fu && r5g6b5->rowCopyBytes == 10u && r5g6b5->dibPitch == 12u,
        "R5G6B5 BI_BITFIELDS DIB layout");
  const auto x1r5 = dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(24u, 3u, 3u);
  check(x1r5 && x1r5->bitCount == 16u && x1r5->compression == 0u && x1r5->dibPitch == 8u,
        "X1R5G5B5 DIB layout");
  const auto a1r5 = dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(25u, 3u, 3u);
  check(a1r5 && a1r5->bitCount == 16u && a1r5->compression == 0u && a1r5->dibPitch == 8u,
        "A1R5G5B5 DIB layout");
  check(!dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(32u, 4u, 4u), "A8B8G8R8 rejected");
  check(!dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(33u, 4u, 4u), "X8B8G8R8 rejected");
  check(!dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(0x31545844u, 16u, 16u), "DXT1 rejected");
  check(!dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(75u, 16u, 16u), "D24S8 rejected");
  check(!dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(113u, 16u, 16u), "A16B16G16R16F rejected");
  check(!dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(21u, 0u, 16u), "zero width rejected");
  check(!dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(21u, 16u, 0u), "zero height rejected");
}

}  // namespace

int main() {
  testEmptyLookupsMiss();
  testStoreThenFind();
  testStoreDoesNotOverwrite();
  testUncacheableIndexRefused();
  testReleaseAllVisitsEveryResolvedEntryOnce();
  testReuseAfterRelease();
  testContainerSubresourceTableCanonicalIdentityAndDelegatedRefcount();
  testInitialManagedTextureLock();
  testSubresourceLockTableAndGdiDibLayout();

  if (failures != 0) {
    std::cerr << failures << " level-surface-cache check(s) failed\n";
    return 1;
  }
  std::cout << "pe level surface cache spec ok\n";
  return 0;
}
