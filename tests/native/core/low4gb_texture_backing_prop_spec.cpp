#include "device_c_common.hpp"
#include "dxmt9/com.hpp"
#include "dxmt9/core.hpp"
#include "dxmt9/core_low4gb_backing.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <unordered_map>
#include <vector>

namespace {

using namespace dxmt9::core;
using namespace dxmt9::d3d9::devicec;

constexpr std::uint8_t kCanaryByte = 0xC7u;
constexpr std::size_t kCanaryTailBytes = 64u;

struct MockBlockRecord {
  std::vector<std::uint8_t> raw;
  std::size_t logicalCapacity = 0u;
  void* ptr = nullptr;
};

struct MockLow4GBArena {
  std::mutex mutex;
  std::uint64_t nextId = 1u;
  std::unordered_map<std::uint64_t, std::unique_ptr<MockBlockRecord>> live;
  std::size_t failAfterAllocations = 0u;  // 0 = unlimited
  std::size_t acquireCount = 0u;
  std::size_t releaseCount = 0u;

  bool acquire(std::size_t bytes, Low4GBBackingBlock& out) noexcept {
    std::lock_guard lock(mutex);
    ++acquireCount;
    if (failAfterAllocations != 0u && acquireCount > failAfterAllocations) {
      return false;
    }
    try {
      auto rec = std::make_unique<MockBlockRecord>();
      // Round up slightly to test larger physical capacity vs logical size.
      const std::size_t cap = std::max<std::size_t>(bytes, 64u);
      rec->raw.assign(cap + kCanaryTailBytes, kCanaryByte);
      rec->logicalCapacity = cap;
      rec->ptr = rec->raw.data();
      const std::uint64_t id = nextId++;
      out.ptr = rec->ptr;
      out.capacity = cap;
      out.opaque0 = id;
      out.opaque1 = cap;
      live.emplace(id, std::move(rec));
      return true;
    } catch (...) {
      return false;
    }
  }

  void release(Low4GBBackingBlock& block) noexcept {
    std::lock_guard lock(mutex);
    ++releaseCount;
    const auto it = live.find(block.opaque0);
    assert(it != live.end());
    const auto& rec = *it->second;
    assert(rec.ptr == block.ptr);
    assert(rec.logicalCapacity == block.capacity);
    for (std::size_t i = rec.logicalCapacity; i < rec.logicalCapacity + kCanaryTailBytes; ++i) {
      assert(rec.raw[i] == kCanaryByte);
    }
    live.erase(it);
    block = {};
  }

  std::size_t liveBytes() {
    std::lock_guard lock(mutex);
    std::size_t sum = 0u;
    for (const auto& [_, rec] : live)
      sum += rec->logicalCapacity;
    return sum;
  }

  std::size_t liveCount() {
    std::lock_guard lock(mutex);
    return live.size();
  }
};

MockLow4GBArena* g_arena = nullptr;

bool mockAcquire(std::size_t bytes, Low4GBBackingBlock& out) noexcept {
  return g_arena ? g_arena->acquire(bytes, out) : false;
}

void mockRelease(Low4GBBackingBlock& block) noexcept {
  if (g_arena) g_arena->release(block);
}

struct ScopedMockLow4GBOps {
  Low4GBBackingOps prev{};
  MockLow4GBArena arena;
  explicit ScopedMockLow4GBOps(std::size_t failAfter = 0u) {
    arena.failAfterAllocations = failAfter;
    prev = getLow4GBBackingOps();
    g_arena = &arena;
    setLow4GBBackingOps({&mockAcquire, &mockRelease});
  }
  ~ScopedMockLow4GBOps() {
    setLow4GBBackingOps(prev);
    g_arena = nullptr;
    assert(arena.liveCount() == 0u);
  }
};

void testLevelByteStorageStatefulProperty() {
  ScopedMockLow4GBOps scope;
  Low4GBBackingBudget budget;
  constexpr std::size_t kBudgetCap = 32768u;
  constexpr std::size_t kSlots = 16u;

  struct Slot {
    LevelByteStorage sut;
    std::vector<std::uint8_t> ref;
    bool locked = false;
    bool lockWasLow4GB = false;
    std::uint8_t* lockedPtr = nullptr;
    std::size_t lockedCap = 0u;
  };
  std::vector<Slot> slots(kSlots);
  std::mt19937_64 rng(0x4c34474200001234ull);

  auto verifyAll = [&]() {
    std::size_t expectedBudget = 0u;
    for (const auto& slot : slots) {
      assert(slot.sut.size() == slot.ref.size());
      if (!slot.ref.empty()) {
        assert(std::memcmp(slot.sut.data(), slot.ref.data(), slot.ref.size()) == 0);
      }
      if (slot.sut.isLow4GBPromoted()) {
        assert(slot.sut.backingCapacity() >= slot.sut.size());
        expectedBudget += slot.sut.backingCapacity();
      }
      if (slot.locked) {
        assert(slot.sut.isLow4GBPromoted() == slot.lockWasLow4GB);
        assert(slot.sut.data() == slot.lockedPtr);
        assert(slot.sut.backingCapacity() == slot.lockedCap);
      }
    }
    assert(budget.usedBytes() == expectedBudget);
    assert(budget.usedBytes() <= kBudgetCap);
    assert(scope.arena.liveBytes() == expectedBudget);
  };

  for (std::size_t step = 0u; step < 6000u; ++step) {
    const std::size_t idx = static_cast<std::size_t>(rng() % kSlots);
    Slot& slot = slots[idx];
    const unsigned op = static_cast<unsigned>(rng() % 8u);
    switch (op) {
      case 0: {  // Initialize / resize
        if (slot.locked) break;
        const std::size_t sz = static_cast<std::size_t>((rng() % 128u + 1u) * 32u);
        const std::uint8_t fill = static_cast<std::uint8_t>(rng() & 0xffu);
        slot.sut.resize(sz, fill);
        slot.ref.resize(sz, fill);
        break;
      }
      case 1: {  // Assign (DISCARD-like reset)
        if (slot.locked) break;
        const std::size_t sz = static_cast<std::size_t>((rng() % 128u + 1u) * 32u);
        const std::uint8_t fill = static_cast<std::uint8_t>(rng() & 0xffu);
        slot.sut.assign(sz, fill);
        slot.ref.assign(sz, fill);
        break;
      }
      case 2: {  // Promote (lazy low-4GB promotion outside lock)
        if (slot.locked || slot.sut.empty()) break;
        const std::size_t minCap = slot.sut.size() + static_cast<std::size_t>((rng() % 4u) * 256u);
        const bool preserve = (rng() % 3u) != 0u;
        const bool wasPromoted = slot.sut.isLow4GBPromoted();
        const std::size_t prevCap = slot.sut.backingCapacity();
        const bool ok = slot.sut.tryPromoteToLow4GB(minCap, preserve, kBudgetCap, &budget);
        if (ok) {
          assert(slot.sut.isLow4GBPromoted());
          assert(slot.sut.backingCapacity() >= minCap);
          if (!preserve && !(wasPromoted && prevCap >= minCap)) {
            slot.ref.assign(slot.ref.size(), 0u);
          }
        }
        break;
      }
      case 3: {  // Lock
        if (slot.locked || slot.sut.empty()) break;
        slot.locked = true;
        slot.lockWasLow4GB = slot.sut.isLow4GBPromoted();
        slot.lockedPtr = slot.sut.data();
        slot.lockedCap = slot.sut.backingCapacity();
        break;
      }
      case 4: {  // Write while locked
        if (!slot.locked || slot.sut.empty()) break;
        const std::size_t off = static_cast<std::size_t>(rng() % slot.sut.size());
        const std::size_t len = std::min<std::size_t>(slot.sut.size() - off,
                                                      static_cast<std::size_t>(1u + (rng() % 64u)));
        const std::uint8_t v = static_cast<std::uint8_t>(rng() & 0xffu);
        std::memset(slot.sut.data() + off, v, len);
        std::memset(slot.ref.data() + off, v, len);
        break;
      }
      case 5: {  // Unlock
        slot.locked = false;
        slot.lockedPtr = nullptr;
        break;
      }
      case 6: {  // CopyFrom another unlocked slot
        const std::size_t srcIdx = static_cast<std::size_t>(rng() % kSlots);
        if (srcIdx == idx || slot.locked || slots[srcIdx].locked) break;
        slot.sut.copyFrom(slots[srcIdx].sut.constSpan());
        slot.ref = slots[srcIdx].ref;
        break;
      }
      case 7: {  // Destroy + replace slot
        if (slot.locked) slot.locked = false;
        slot.sut = LevelByteStorage{};
        slot.ref.clear();
        break;
      }
    }
    verifyAll();
  }

  slots.clear();
  assert(budget.usedBytes() == 0u);
  assert(scope.arena.liveCount() == 0u);
}

void testCoreTextureAndSurfaceIntegration() {
  ScopedMockLow4GBOps scope;
  Low4GBBackingBudget budget;
  constexpr std::size_t kBudgetCap = 256u * 1024u;

  auto* d3d = dxmt9::com::Direct3DCreate9(dxmt9::com::D3D_SDK_VERSION);
  assert(d3d != nullptr);
  PresentParameters params{};
  params.backBufferWidth = 64;
  params.backBufferHeight = 64;
  params.windowed = true;
  auto* comDevice = d3d->CreateDevice(0, params);
  assert(comDevice != nullptr);
  auto& coreDev = comDevice->coreDevice();

  // 1) SFIV BC3 tiny-mip headroom + byte preservation on non-discard promote.
  TextureDesc bc3Desc{};
  bc3Desc.type = TextureType::TwoD;
  bc3Desc.width = 256;
  bc3Desc.height = 256;
  bc3Desc.levels = 9;
  bc3Desc.format = Format::DXT5;
  bc3Desc.pool = Pool::Managed;
  auto tex = coreDev.createTexture(bc3Desc);
  assert(tex != nullptr);

  // Fill tiny mip level 8 (1x1 BC3) via heap lock first.
  auto tinyMip = tex->mipLevelForSubresource(8u);
  assert(tinyMip == 8u);
  auto preLock = tex->lockRect(8u, nullptr, 0u);
  assert(preLock.data != nullptr && preLock.pitch >= 16u);
  static_cast<std::uint8_t*>(preLock.data)[0] = 0x5au;
  static_cast<std::uint8_t*>(preLock.data)[7] = 0xa5u;
  tex->unlockRect(8u);

  // Refusal while locked vs promotion with SFIV overrun headroom.
  auto midLock = tex->lockRect(8u, nullptr, 0u);
  assert(midLock.data != nullptr);
  assert(!tex->tryPromoteLevelToLow4GB(8u, 16384u, true, kBudgetCap, &budget));
  tex->unlockRect(8u);

  const std::size_t minFloor =
      computeShadowBytesUpperBound(preLock.pitch, 1u, formatBlockHeight(Format::DXT5));
  assert(tex->tryPromoteLevelToLow4GB(8u, minFloor, true, kBudgetCap, &budget));
  assert(tex->isLevelLow4GBPromoted(8u));
  const auto bytes = tex->levelBytes(8u);
  assert(bytes.size() == 16u);
  assert(bytes[0] == 0x5au && bytes[7] == 0xa5u);

  // 2) CopyFrom preserves Low4GB promotion when destination capacity fits.
  auto texCopy = coreDev.createTexture(bc3Desc);
  assert(texCopy != nullptr);
  assert(texCopy->tryPromoteLevelToLow4GB(8u, minFloor, false, kBudgetCap, &budget));
  texCopy->copyFrom(*tex);
  assert(texCopy->isLevelLow4GBPromoted(8u));
  assert(texCopy->levelBytes(8u)[0] == 0x5au);
  assert(texCopy->levelBytes(8u)[7] == 0xa5u);

  // 3) Standalone device surface promotion + fillColor.
  SurfaceDesc surfDesc{};
  surfDesc.width = 32;
  surfDesc.height = 32;
  surfDesc.format = Format::A8R8G8B8;
  surfDesc.pool = Pool::SystemMem;
  auto surf = coreDev.createSurface(surfDesc);
  assert(surf != nullptr);
  assert(!surf->isStandaloneLow4GBPromoted());
  assert(surf->tryPromoteStandaloneToLow4GB(4096u, true, kBudgetCap, &budget));
  assert(surf->isStandaloneLow4GBPromoted());
  surf->fillColor(nullptr, ColorRGBA{0.0f, 1.0f, 0.0f, 1.0f});
  auto sl = surf->lockRect(nullptr, 0u);
  assert(sl.data != nullptr && sl.pitch == 128u);
  assert(static_cast<const std::uint8_t*>(sl.data)[1] == 0xffu);
  surf->unlockRect();

  // 4) Compressed multi-slice volume still requires shadow even under 32-bit ptr.
  assert(textureLockRequiresPointerShadow(true, true, true, true, 4u, 4u));
  assert(!textureLockRequiresPointerShadow(true, true, false, true, 1u, 1u));
  assert(!textureLockRequiresPointerShadow(true, true, true, false, 4u, 4u));

  surf.reset();
  texCopy.reset();
  tex.reset();
  comDevice->Release();
  d3d->Release();
  assert(budget.usedBytes() == 0u);
  assert(scope.arena.liveCount() == 0u);
}

void testAllocatorFailureAndZeroBudgetFallback() {
  {
    // Pre-acquire budget rejection must never call ops.acquire when full.
    ScopedMockLow4GBOps scope;
    Low4GBBackingBudget budget;
    LevelByteStorage full, blocked;
    full.resize(128u, 0x33u);
    blocked.resize(128u, 0x44u);
    assert(full.tryPromoteToLow4GB(128u, true, 128u, &budget));
    assert(budget.usedBytes() == full.backingCapacity());
    const std::size_t beforeAcquire = scope.arena.acquireCount;
    assert(!blocked.tryPromoteToLow4GB(128u, true, 128u, &budget));
    assert(scope.arena.acquireCount == beforeAcquire);
    assert(!blocked.isLow4GBPromoted());
    assert(blocked[0] == 0x44u);
  }
  ScopedMockLow4GBOps scope(/*failAfter=*/1u);
  Low4GBBackingBudget budget;
  LevelByteStorage a, b;
  a.resize(256u, 0x11u);
  b.resize(256u, 0x22u);
  assert(a.tryPromoteToLow4GB(256u, true, 1024u, &budget));
  assert(a.isLow4GBPromoted());
  assert(a[0] == 0x11u);
  // 2nd acquire fails -> stays safely on heap without corrupting bytes or budget.
  assert(!b.tryPromoteToLow4GB(256u, true, 1024u, &budget));
  assert(!b.isLow4GBPromoted());
  assert(b[0] == 0x22u);
  assert(budget.usedBytes() == a.backingCapacity());
}

}  // namespace

int main() {
  testLevelByteStorageStatefulProperty();
  testCoreTextureAndSurfaceIntegration();
  testAllocatorFailureAndZeroBudgetFallback();
  std::printf("low4gb_texture_backing_prop_spec: all checks passed\n");
  return 0;
}
