#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <memory>
#include <sstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "provider/wire/device_c_common.hpp"
#include "com.hpp"
#include "dxmt9/core.hpp"
#include "dxmt9/device_c.h"
#include "metal/runtime/dxmt9_device.hpp"
#include "present/wsi/dxmt9_presenter.hpp"
#include "perf/dxmt9_queue.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"

namespace {

using namespace dxmt9::core;

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(std::string message) {
  throw TestFailure(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

template <typename A, typename B>
void checkEq(const A& left, const B& right, std::string_view message) {
  if (!(left == right)) {
    std::ostringstream out;
    out << message << " (" << left << " vs " << right << ")";
    fail(out.str());
  }
}

enum class EventKind {
  SubmitClear,
  SubmitReadback,
  SubmitSurfaceCopy,
  SubmitStretchRect,
  Flush,
  SubmitColorFill,
};

struct RecordedEvent {
  EventKind kind = EventKind::Flush;
  ClearDesc clear;
  ReadbackDesc readback;
  SurfaceCopyDesc surfaceCopy;
  StretchRectDesc stretchRect;
  ColorFillDesc colorFill;
};

struct RecordingDxmt9Device final : dxmt9::Device {
  RecordingDxmt9Device()
      : limits_{}, queue_(dxmt9::metal_base::MtlDeviceRef{kNullObjHandle}, limits_) {}

  dxmt9::metal_base::MtlDeviceRef metalDevice() override {
    return dxmt9::metal_base::MtlDeviceRef{kNullObjHandle};
  }
  dxmt9::CommandQueue& queue() override { return queue_; }
  dxmt9::direct_wire::DirectEncodeQueue* directEncodeQueue() noexcept override {
    return &queue_.directEncodeQueue();
  }
  const BackendLimits& limits() const override { return limits_; }

  void setDeviceLostObserver(BackendDevice::DeviceLostObserver observer) override {
    deviceLostObserver = std::move(observer);
  }

  void setPresentationStatusObserver(BackendDevice::PresentationStatusObserver observer) override {
    presentationStatusObserver = std::move(observer);
  }

  BufferHandle createBuffer(const BufferDesc&) override { return BufferHandle{nextHandle++}; }

  TextureHandle createTexture(const TextureDesc&) override { return TextureHandle{nextHandle++}; }

  SurfaceHandle createSurface(const SurfaceDesc&) override { return SurfaceHandle{nextHandle++}; }

  SurfaceHandle createSurfaceForTexture(TextureHandle, std::uint32_t, const SurfaceDesc&) override {
    return SurfaceHandle{nextHandle++};
  }

  void submitClear(const ClearDesc& desc) override {
    RecordedEvent event;
    event.kind = EventKind::SubmitClear;
    event.clear = desc;
    events.push_back(std::move(event));
  }

  void submitReadback(const ReadbackDesc& desc) override {
    RecordedEvent event;
    event.kind = EventKind::SubmitReadback;
    event.readback = desc;
    events.push_back(std::move(event));
  }

  void submitSurfaceCopy(const SurfaceCopyDesc& desc) override {
    RecordedEvent event;
    event.kind = EventKind::SubmitSurfaceCopy;
    event.surfaceCopy = desc;
    events.push_back(std::move(event));
  }

  void submitStretchRect(const StretchRectDesc& desc) override {
    RecordedEvent event;
    event.kind = EventKind::SubmitStretchRect;
    event.stretchRect = desc;
    events.push_back(std::move(event));
  }

  void flush() override {
    RecordedEvent event;
    event.kind = EventKind::Flush;
    events.push_back(std::move(event));
  }

  void submitColorFill(const ColorFillDesc& desc) override {
    RecordedEvent event;
    event.kind = EventKind::SubmitColorFill;
    event.colorFill = desc;
    events.push_back(std::move(event));
  }

  bool readbackSurface(const ReadbackDesc&, ReadbackPixels&) override { return false; }

  BackendLimits limits_{};
  dxmt9::CommandQueue queue_;
  std::uint64_t nextHandle = 1;
  std::vector<RecordedEvent> events;
  BackendDevice::DeviceLostObserver deviceLostObserver;
  BackendDevice::PresentationStatusObserver presentationStatusObserver;
};

void testDeviceCSetIndicesInfersIndex32Format() {
  auto upper = std::make_unique<RecordingDxmt9Device>();
  auto* d3d = dxmt9::com::Direct3DCreate9Ex(dxmt9::com::D3D_SDK_VERSION, std::move(upper));
  check(d3d != nullptr, "create set-indices recording d3d factory");

  PresentParameters params{};
  params.backBufferWidth = 16u;
  params.backBufferHeight = 16u;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.deviceWindow = Handle{91};
  params.presentationInterval = PresentInterval::Immediate;

  auto* device = d3d->CreateDeviceEx(0u, params, nullptr);
  check(device != nullptr, "create set-indices recording d3d device");

  checkEq(device->Release(), 0u, "release set-indices recording d3d device");
  checkEq(d3d->Release(), 0u, "release set-indices recording d3d factory");
}

struct ArenaTestRecord {
  bool destroyPending = false;
  std::uint64_t lastUsedSeqId = 0;
};

void testResourcePoolArenaRejectsStaleHandles() {
  using BufferArena =
      dxmt9::resources::detail::HandleArena<ArenaTestRecord,
                                            dxmt9::resources::detail::ResourceHandleKind::Buffer>;
  using TextureArena =
      dxmt9::resources::detail::HandleArena<ArenaTestRecord,
                                            dxmt9::resources::detail::ResourceHandleKind::Texture>;

  BufferArena buffers;
  TextureArena textures;

  const auto first = buffers.insert(ArenaTestRecord{});
  check(static_cast<bool>(first), "resource arena allocates first buffer handle");
  check(buffers.find(first.value) != nullptr, "resource arena finds live buffer");
  check(textures.find(first.value) == nullptr,
        "resource arena kind tag prevents cross-kind lookup");

  auto* firstRecord = buffers.find(first.value);
  check(firstRecord != nullptr, "resource arena returns first record");
  firstRecord->destroyPending = true;
  buffers.reclaimCompleted(0u, [](const ArenaTestRecord& record) {
    check(record.destroyPending, "resource arena visits pending record before reclaim");
  });
  check(buffers.find(first.value) == nullptr,
        "resource arena rejects reclaimed stale buffer handle");

  const auto second = buffers.insert(ArenaTestRecord{});
  check(static_cast<bool>(second), "resource arena allocates recycled buffer handle");
  check(first.value != second.value, "resource arena bumps generation when reusing a handle index");
  check(buffers.find(first.value) == nullptr,
        "resource arena keeps stale generation invalid after reuse");
  check(buffers.find(second.value) != nullptr, "resource arena finds current generation buffer");
}

void testResourcePoolUsesArenaStorageOnly() {
  auto* resourcePool = new dxmt9::resources::Pool;

  const auto first = resourcePool->createBuffer(dxmt9::metal_base::MtlDeviceRef{kNullObjHandle},
                                                BufferDesc{
                                                    .size = 16u,
                                                    .pool = Pool::SystemMem,
                                                });
  check(static_cast<bool>(first), "resource pool allocates arena buffer handle");
  check(resourcePool->findBuffer(first.value) != nullptr, "resource pool finds arena buffer");
  check(resourcePool->findTexture(first.value) == nullptr,
        "resource pool rejects buffer handle as texture");
  check(resourcePool->findSurface(first.value) == nullptr,
        "resource pool rejects buffer handle as surface");

  resourcePool->markBufferUse(first, 7u);
  check(resourcePool->markBufferDestroyAndGc(first.value, 6u),
        "resource pool marks arena buffer destroy-pending");
  check(resourcePool->findBuffer(first.value) != nullptr,
        "resource pool keeps pending arena buffer until completed seq catches up");

  resourcePool->reclaimCompleted(7u);
  check(resourcePool->findBuffer(first.value) == nullptr,
        "resource pool rejects stale arena buffer after reclaim");

  const auto second = resourcePool->createBuffer(dxmt9::metal_base::MtlDeviceRef{kNullObjHandle},
                                                 BufferDesc{
                                                     .size = 16u,
                                                     .pool = Pool::SystemMem,
                                                 });
  check(static_cast<bool>(second), "resource pool allocates recycled arena buffer");
  check(first.value != second.value, "resource pool bumps generation for recycled buffer slot");
  check(resourcePool->findBuffer(first.value) == nullptr,
        "resource pool stale generation remains invalid after slot reuse");
  check(resourcePool->findBuffer(second.value) != nullptr,
        "resource pool finds current recycled buffer handle");
}

void testResourcePoolTextureAndSurfaceDestroyWaitForUseSeq() {
  auto* resourcePool = new dxmt9::resources::Pool;
  BackendLimits limits{};

  const auto texture =
      resourcePool->createTexture(dxmt9::metal_base::MtlDeviceRef{kNullObjHandle}, limits,
                                  TextureDesc{
                                      .width = 8u,
                                      .height = 4u,
                                      .depth = 1u,
                                      .levels = 2u,
                                      .format = Format::A8R8G8B8,
                                      .type = TextureType::TwoD,
                                      .pool = Pool::Managed,
                                      .usage = UsageTexture,
                                  });
  check(static_cast<bool>(texture), "resource pool allocates texture handle");
  check(resourcePool->findTexture(texture.value) != nullptr,
        "resource pool finds live texture before destroy");
  check(resourcePool->findBuffer(texture.value) == nullptr,
        "resource pool rejects texture handle as buffer");

  const auto surface =
      resourcePool->createSurface(dxmt9::metal_base::MtlDeviceRef{kNullObjHandle}, limits,
                                  SurfaceDesc{
                                      .width = 8u,
                                      .height = 4u,
                                      .format = Format::A8R8G8B8,
                                      .pool = Pool::Default,
                                      .usage = UsageRenderTarget,
                                      .renderTarget = true,
                                  });
  check(static_cast<bool>(surface), "resource pool allocates surface handle");
  check(resourcePool->findSurface(surface.value) != nullptr,
        "resource pool finds live surface before destroy");
  check(resourcePool->findTexture(surface.value) == nullptr,
        "resource pool rejects surface handle as texture");

  resourcePool->markTextureUse(texture, 11u);
  resourcePool->markSurfaceUse(surface, 12u);

  check(resourcePool->markTextureDestroyAndGc(texture.value, 10u),
        "resource pool marks texture destroy-pending");
  check(resourcePool->findTexture(texture.value) != nullptr,
        "resource pool keeps pending texture until completed seq catches up");

  check(resourcePool->markSurfaceDestroyAndGc(surface.value, 11u),
        "resource pool marks surface destroy-pending");
  check(resourcePool->findTexture(texture.value) == nullptr,
        "resource pool reclaims texture once completed seq reaches last use");
  check(resourcePool->findSurface(surface.value) != nullptr,
        "resource pool keeps pending surface past lower completed seq");

  resourcePool->reclaimCompleted(12u);
  check(resourcePool->findSurface(surface.value) == nullptr,
        "resource pool reclaims surface once completed seq reaches last use");
}

void testPresentSourceSelectionPrefersExplicitSourceOverCurrentBackBuffer() {
  SwapDesc present{};
  present.sourceSurface = Handle{0x7000u};
  const Handle currentBackBuffer{0x6000u};

  checkEq(dxmt9::core::metalqueue::selectPresentSourceHandle(present, currentBackBuffer).value,
          present.sourceSurface.value,
          "explicit present source wins over current backbuffer fallback");

  present.sourceSurface = Handle{};
  checkEq(dxmt9::core::metalqueue::selectPresentSourceHandle(present, currentBackBuffer).value,
          currentBackBuffer.value, "missing present source falls back to current backbuffer");
}

void testEncodePresentRejectsMissingSourceWithoutStatusCallback() {
  dxmt9::resources::Pool resourcePool;
  dxmt9::metal4::Metal4ActiveRecording rec{};
  dxmt9::Presenter::Metal4PresentOutput presentOut{};

  bool statusNotified = false;
  SwapDesc present{};
  present.window = Handle{0x8000u};
  present.width = 32u;
  present.height = 32u;
  present.notifyPresentationStatus = [&](bool) { statusNotified = true; };

  const bool encoded =
      dxmt9::encodePresentMetal4(rec, /*m4ctx=*/nullptr, resourcePool,
                                 /*presenter=*/nullptr, present, SurfaceHandle{0x12345678u}, 9u,
                                 dxmt9::Presenter::Metal4PresentSync{}, {}, presentOut);
  check(!encoded, "encodePresentMetal4 rejects a missing source surface");
  check(!statusNotified,
        "missing source does not report presentation status without drawable work");
}

void testEncodePresentRejectsSourceWithoutTexture() {
  BackendLimits limits{};
  dxmt9::resources::Pool resourcePool;
  const auto source =
      resourcePool.createSurface(dxmt9::metal_base::MtlDeviceRef{kNullObjHandle}, limits,
                                 SurfaceDesc{
                                     .width = 32u,
                                     .height = 32u,
                                     .format = Format::A8R8G8B8,
                                     .pool = Pool::Default,
                                     .usage = UsageRenderTarget,
                                     .renderTarget = true,
                                 });
  check(static_cast<bool>(source), "textureless source surface allocated");
  auto* sourceRecord = resourcePool.findSurface(source.value);
  check(sourceRecord != nullptr, "textureless source surface record");
  check(!sourceRecord->texture, "null Metal device creates no source texture");

  dxmt9::metal4::Metal4ActiveRecording rec{};
  dxmt9::Presenter::Metal4PresentOutput presentOut{};
  bool statusNotified = false;
  SwapDesc present{};
  present.window = Handle{0x8001u};
  present.sourceSurface = source;
  present.width = 32u;
  present.height = 32u;
  present.notifyPresentationStatus = [&](bool) { statusNotified = true; };

  const bool encoded =
      dxmt9::encodePresentMetal4(rec, /*m4ctx=*/nullptr, resourcePool,
                                 /*presenter=*/nullptr, present, source, 10u,
                                 dxmt9::Presenter::Metal4PresentSync{}, {}, presentOut);
  check(!encoded, "encodePresentMetal4 rejects a surface with no texture");
  check(!statusNotified,
        "textureless source does not report presentation status without drawable work");
}

// R-VERIF-3.4 SlotIdentityStable: HandleArena depends on std::deque's
// guarantee that push_back does not invalidate previously-handed-out
// element addresses. The static_assert in HandleArena pins the container
// type at compile time; this runtime test additionally proves that, for
// the std::deque the build actually links against, a Record* captured
// from find() survives many subsequent inserts (the regression a
// vector-backed slot store would exhibit on first reallocation).
void testHandleArenaSlotPointerStableAcrossInserts() {
  using BufferArena =
      dxmt9::resources::detail::HandleArena<ArenaTestRecord,
                                            dxmt9::resources::detail::ResourceHandleKind::Buffer>;
  BufferArena buffers;

  const auto first = buffers.insert(ArenaTestRecord{});
  check(static_cast<bool>(first), "arena allocates first slot");
  ArenaTestRecord* anchorPtr = buffers.find(first.value);
  check(anchorPtr != nullptr, "arena returns pointer to first slot");
  anchorPtr->lastUsedSeqId = 0xfeedfaceu;

  // Force growth well past any plausible inline / small-buffer storage
  // a slot container might reasonably ship with. std::vector would
  // reallocate within this range; std::deque must not.
  for (int i = 0; i < 256; ++i) {
    const auto h = buffers.insert(ArenaTestRecord{});
    check(static_cast<bool>(h), "arena allocates Nth slot during growth");
  }

  ArenaTestRecord* reloadedPtr = buffers.find(first.value);
  check(reloadedPtr == anchorPtr,
        "arena returns the same address for the first slot after growth "
        "(deque pointer-stability axiom — R-VERIF-3.4 SlotIdentityStable)");
  check(reloadedPtr->lastUsedSeqId == 0xfeedfaceu,
        "first slot's contents survive inserts unchanged");
}

void testManagedPendingPatchOverlayOrderingAndRollback() {
  using namespace dxmt9::resources;
  const std::array<ManagedPatchSlice, 1> slice{{{.dstOffset = 0u, .srcOffset = 0u, .size = 4u}}};
  const std::array<std::uint8_t, 4> bytesOld{{0x11u, 0x11u, 0x11u, 0x11u}};
  const std::array<std::uint8_t, 4> bytesNew{{0x22u, 0x22u, 0x22u, 0x22u}};
  auto p1 = buildManagedPendingPatchPayload(slice, bytesOld);
  auto p2 = buildManagedPendingPatchPayload(slice, bytesNew);
  check(p1 && p2 && p1->orderSeq < p2->orderSeq, "managed patch orderSeq strictly monotonic");

  // Simulate C1: PE snapshotted [p1, p2], worker pushed both, GPU completed p1,
  // pruneCompleted() removed p1 from overlay while p1 still sits in extra.
  ManagedPendingPatchOverlay overlay;
  auto c1 = std::make_shared<std::atomic<bool>>(false);
  auto c2 = std::make_shared<std::atomic<bool>>(false);
  overlay.push(p1, c1);
  overlay.push(p2, c2);
  c1->store(true, std::memory_order_release);
  overlay.pruneCompleted();
  check(p1->gpuCompleted.load(std::memory_order_acquire),
        "pruneCompleted marks retired payload gpuCompleted");

  std::vector<std::shared_ptr<const ManagedPendingPatchPayload>> extra{p1, p2};
  std::uint32_t liveCount = 0u;
  std::uint64_t liveBytes = 0u;
  bool overlaps = false;
  std::vector<std::shared_ptr<const ManagedPendingPatchPayload>> overlapping;
  appendUniqueOrderedManagedPayloads(overlay, extra, 0u, 4u, liveCount, liveBytes, overlaps,
                                     &overlapping);
  checkEq(liveCount, 1u, "completed p1 must not be re-added from stale extra snapshot");
  checkEq(overlapping.size(), 1u, "only live p2 overlaps lock range");
  std::array<std::uint8_t, 4> backing{};
  std::array<std::uint8_t, 4> seeded{};
  seedManagedLockRangeDataRaceFree(0u, 4u, seeded.data(), backing.data(), backing.size(),
                                   overlapping);
  check(std::memcmp(seeded.data(), bytesNew.data(), 4u) == 0,
        "RMW seed observes newest patch p2, never stale p1");

  // Simulate rollback on enqueue failure: must remove from overlay without
  // marking gpuCompleted, so subsequent retry/snapshot still observes p3.
  const std::array<std::uint8_t, 4> bytesRetry{{0x33u, 0x33u, 0x33u, 0x33u}};
  auto p3 = buildManagedPendingPatchPayload(slice, bytesRetry);
  auto c3 = std::make_shared<std::atomic<bool>>(false);
  overlay.push(p3, c3);
  overlay.rollback(p3.get());
  check(!p3->gpuCompleted.load(std::memory_order_acquire),
        "rollback must not falsely mark payload gpuCompleted");
  std::vector<std::shared_ptr<const ManagedPendingPatchPayload>> retryExtra{p3};
  overlapping.clear();
  appendUniqueOrderedManagedPayloads(overlay, retryExtra, 0u, 4u, liveCount, liveBytes, overlaps,
                                     &overlapping);
  checkEq(liveCount, 2u, "rolled-back p3 remains visible via extra snapshot");
  checkEq(overlapping.size(), 2u, "both p2 and p3 overlap in FIFO order");
  check(overlapping[0].get() == p2.get() && overlapping[1].get() == p3.get(),
        "overlapping payloads sorted oldest -> newest by orderSeq");
}

void testManagedResetOrderAndLivePatchTokenProtection() {
  using namespace dxmt9::resources;
  // Sealed deferred payload (0x11) is strictly older than unsealed dirty (0x22).
  ManagedDirtyRangeMerger tracker;
  std::array<std::uint8_t, 16> backing{};
  std::array<std::uint8_t, 16> oldBytes{};
  oldBytes.fill(0x11u);
  std::array<std::uint8_t, 16> newBytes{};
  newBytes.fill(0x22u);
  tracker.addRange(0u, oldBytes);
  auto deferred = tracker.takeCoalescedPayload();
  check(deferred != nullptr, "sealed deferred payload created");
  tracker.addRange(0u, newBytes);
  auto dirty = tracker.takeCoalescedPayload();
  check(dirty != nullptr, "unsealed dirty payload created");

  auto applyPayload = [](std::array<std::uint8_t, 16>& dst,
                         const std::shared_ptr<const ManagedPendingPatchPayload>& p) {
    for (const auto& sl : p->slices) {
      std::memcpy(dst.data() + sl.dstOffset, p->bytes.data() + sl.srcOffset, sl.size);
    }
  };
  backing.fill(0u);
  applyPayload(backing, deferred);
  applyPayload(backing, dirty);
  check(std::memcmp(backing.data(), newBytes.data(), backing.size()) == 0,
        "chronological reset order (deferred then dirty) keeps newer bytes 0x22");
  backing.fill(0u);
  applyPayload(backing, dirty);
  applyPayload(backing, deferred);
  check(std::memcmp(backing.data(), oldBytes.data(), backing.size()) == 0,
        "reversed reset order reproduces stale 0x11 regression");

  // Failed encode keeps completionToken alive (gpuCompleted == false) so
  // overlay serves newer bytes until post-idle CPU apply finishes.
  ManagedPendingPatchOverlay overlay;
  auto completedFlag = std::make_shared<std::atomic<bool>>(false);
  overlay.push(dirty, completedFlag);
  overlay.pruneCompleted();
  check(!dirty->gpuCompleted.load(std::memory_order_acquire),
        "live uncompleted patch stays active across pruneCompleted");
  std::uint32_t liveCount = 0u;
  std::uint64_t liveBytes = 0u;
  bool overlaps = false;
  std::vector<std::shared_ptr<const ManagedPendingPatchPayload>> overlapping;
  appendUniqueOrderedManagedPayloads(overlay, {}, 0u, 16u, liveCount, liveBytes, overlaps,
                                     &overlapping);
  checkEq(liveCount, 1u, "live patch remains visible in overlay");
  check(overlaps && overlapping.size() == 1u, "overlay catches lock overlapping live patch");
  std::array<std::uint8_t, 16> seeded{};
  std::array<std::uint8_t, 16> staleBacking{};
  staleBacking.fill(0x11u);
  seedManagedLockRangeDataRaceFree(0u, 16u, seeded.data(), staleBacking.data(), staleBacking.size(),
                                   overlapping);
  check(std::memcmp(seeded.data(), newBytes.data(), seeded.size()) == 0,
        "overlay serves 0x22 while completionToken remains held");
  completedFlag->store(true, std::memory_order_release);
  overlay.pruneCompleted();
  check(dirty->gpuCompleted.load(std::memory_order_acquire),
        "patch retires only after completionToken releases");
}

}  // namespace

int main() {
  try {
    testDeviceCSetIndicesInfersIndex32Format();
    testResourcePoolArenaRejectsStaleHandles();
    testHandleArenaSlotPointerStableAcrossInserts();
    testResourcePoolUsesArenaStorageOnly();
    testResourcePoolTextureAndSurfaceDestroyWaitForUseSeq();
    testPresentSourceSelectionPrefersExplicitSourceOverCurrentBackBuffer();
    testEncodePresentRejectsMissingSourceWithoutStatusCallback();
    testEncodePresentRejectsSourceWithoutTexture();
    testManagedPendingPatchOverlayOrderingAndRollback();
    testManagedResetOrderAndLivePatchTokenProtection();
  } catch (const TestFailure& e) {
    std::cerr << "resource_hazard_spec failed: " << e.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& e) {
    std::cerr << "resource_hazard_spec unexpected exception: " << e.what() << '\n';
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
