#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/device_c.h"
#include "wire/d3d9_shared_upload_ring.hpp"
#include "provider/wire/device_c_chunk_validate.hpp"
#include "provider/wire/device_c_common.hpp"
#include "provider/ingress/device_c_direct_queue.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "resources/policy/dxmt9_buffer_upload_types.hpp"
#include "resources/policy/dxmt9_managed_mutation_lease.hpp"
#include "resources/policy/dxmt9_replay_waterline.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <vector>

namespace {

using namespace dxmt9::d3d9;
using namespace dxmt9::resources;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: packed_ring_trim_upload_cursor_prop_spec: %s\n", msg);
    std::abort();
  }
}

constexpr std::uint32_t kOpMov = 1u;
constexpr std::uint32_t kOpDcl = 31u;
constexpr std::uint32_t kOpEnd = 0x0000FFFFu;
constexpr std::uint32_t kRegInput = 1u;
constexpr std::uint32_t kRegColorOut = 8u;
constexpr std::uint32_t kRegOut = 6u;

std::uint32_t inst(std::uint32_t op, std::uint32_t len) {
  return (op & 0xFFFFu) | ((len & 0xFu) << 24u);
}

std::uint32_t regDst(std::uint32_t regType, std::uint32_t regNum, std::uint32_t mask = 0xFu) {
  return (1u << 31u) | (regNum & 0x7FFu) | ((mask & 0xFu) << 16u) | ((regType & 0x7u) << 28u) |
         (((regType >> 3u) & 0x3u) << 11u);
}

std::uint32_t regSrc(std::uint32_t regType, std::uint32_t regNum, std::uint32_t swiz = 0xE4u) {
  return (1u << 31u) | (regNum & 0x7FFu) | ((swiz & 0xFFu) << 16u) | ((regType & 0x7u) << 28u) |
         (((regType >> 3u) & 0x3u) << 11u);
}

struct WireBuilder {
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<D9CCommandChunkWireHandleEntry> handles;
  std::vector<std::byte> payload;

  unsigned addHandle(const D9CWireObjectIdentity& id) {
    handles.push_back({id.kind, id.generation, id.objectId});
    return static_cast<unsigned>(handles.size() - 1u);
  }

  void addRecord(unsigned type, const std::vector<std::byte>& bytes) {
    payload.resize((payload.size() + 3u) & ~std::size_t{3u});
    const unsigned first =
        records.empty() ? 0u : records.back().firstHandle + records.back().handleCount;
    records.push_back({type, 0u, static_cast<unsigned>(payload.size()),
                       static_cast<unsigned>(bytes.size()), first,
                       static_cast<unsigned>(handles.size()) - first, 0u, 0u});
    payload.insert(payload.end(), bytes.begin(), bytes.end());
  }

  std::vector<std::byte> finalize() const {
    const D9CCommandChunkWireHeader h{
        D9C_COMMAND_CHUNK_VERSION,
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHeader)),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireRecordHeader)),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHandleEntry)),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHeader)),
        static_cast<std::uint32_t>(records.size()),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHeader) +
                                   records.size() * sizeof(D9CCommandChunkWireRecordHeader)),
        static_cast<std::uint32_t>(handles.size()),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHeader) +
                                   records.size() * sizeof(D9CCommandChunkWireRecordHeader) +
                                   handles.size() * sizeof(D9CCommandChunkWireHandleEntry)),
        static_cast<std::uint32_t>(payload.size()),
        0u,
        0u,
    };
    std::vector<std::byte> out;
    auto pushRaw = [&](const void* p, std::size_t n) {
      const auto old = out.size();
      out.resize(old + n);
      std::memcpy(out.data() + old, p, n);
    };
    pushRaw(&h, sizeof(h));
    if (!records.empty()) {
      pushRaw(records.data(), records.size() * sizeof(D9CCommandChunkWireRecordHeader));
    }
    if (!handles.empty()) {
      pushRaw(handles.data(), handles.size() * sizeof(D9CCommandChunkWireHandleEntry));
    }
    if (!payload.empty()) {
      pushRaw(payload.data(), payload.size());
    }
    return out;
  }
};

struct SectionSpec {
  std::uint16_t kind;
  std::uint16_t elemSize;
  std::uint32_t count;
  std::vector<std::byte> bytes;
};

template <typename T>
SectionSpec makeSec(std::uint16_t kind, const T& val) {
  SectionSpec s{kind, static_cast<std::uint16_t>(sizeof(T)), 1u, std::vector<std::byte>(sizeof(T))};
  std::memcpy(s.bytes.data(), &val, sizeof(T));
  return s;
}

template <typename T>
SectionSpec makeArraySec(std::uint16_t kind, std::span<const T> vals) {
  SectionSpec s{kind, static_cast<std::uint16_t>(sizeof(T)),
                static_cast<std::uint32_t>(vals.size()),
                std::vector<std::byte>(vals.size() * sizeof(T))};
  std::memcpy(s.bytes.data(), vals.data(), vals.size() * sizeof(T));
  return s;
}

std::vector<std::byte> packDrawRecord(D9CCommandChunkWireDrawHeader hdr,
                                      std::vector<SectionSpec> sections) {
  std::sort(sections.begin(), sections.end(),
            [](const SectionSpec& a, const SectionSpec& b) { return a.kind < b.kind; });
  hdr.sectionCount = static_cast<std::uint32_t>(sections.size());
  hdr.sectionTableOffset = sizeof(hdr);
  hdr.sectionPayloadOffset =
      sizeof(hdr) + hdr.sectionCount * sizeof(D9CCommandChunkWireSectionDesc);
  std::vector<std::byte> out(hdr.sectionPayloadOffset);
  std::memcpy(out.data(), &hdr, sizeof(hdr));
  for (std::size_t i = 0u; i < sections.size(); ++i) {
    const auto& s = sections[i];
    out.resize((out.size() + 3u) & ~std::size_t{3u});
    const D9CCommandChunkWireSectionDesc desc{s.kind, s.elemSize, s.count,
                                              static_cast<std::uint32_t>(out.size()),
                                              static_cast<std::uint32_t>(s.bytes.size())};
    std::memcpy(out.data() + sizeof(hdr) + i * sizeof(desc), &desc, sizeof(desc));
    out.insert(out.end(), s.bytes.begin(), s.bytes.end());
  }
  return out;
}

// ---------------------------------------------------------------------------
// 1. Pure Property Tests for Priorities 1A, 1B, 2, 3A
// ---------------------------------------------------------------------------
void testPureProperties() {
  // Priority 1A: computePackedDirectRingLayout
  {
    const auto p512 = computePackedDirectRingLayout(512u, 16u);
    require(p512.packed, "512 B x 16 must pack into single page");
    require(p512.subStride == 512u, "512 B subStride must be 512");
    require(p512.totalBackingBytes == 16384u, "512 B x 16 = 8 KiB -> 16 KiB single page");

    const auto p300 = computePackedDirectRingLayout(300u, 16u);
    require(p300.packed && p300.subStride == 512u && p300.totalBackingBytes == 16384u,
            "300 B aligns subStride to 256 B -> 512 B");

    const auto p4096 = computePackedDirectRingLayout(4096u, 16u);
    require(p4096.packed && p4096.subStride == 4096u && p4096.totalBackingBytes == 65536u,
            "4096 B x 16 packs into single 64 KiB backing");

    const auto p4097 = computePackedDirectRingLayout(4097u, 16u);
    require(p4097.packed && p4097.subStride == 4352u && p4097.totalBackingBytes == 81920u,
            "4097 B x 16 packs with 256 B strides and page-rounded storage");
    const auto p512Max = computePackedDirectRingLayout(512u, kDirectRingMaxSlabs);
    require(
        p512Max.packed && p512Max.subStride == 512u &&
            p512Max.totalBackingBytes == ((512u * kDirectRingMaxSlabs + 16383u) / 16384u) * 16384u,
        "512 B x kDirectRingMaxSlabs packs into aligned backing");
    const auto pTiny = computePackedDirectRingLayout(1u, 2u);
    require(pTiny.packed && pTiny.subStride == 256u && pTiny.totalBackingBytes == 16384u,
            "two tiny logical slots share a page");
    require(computePackedDirectRingLayout(16384u, kDirectRingMaxSlabs).packed &&
                !computePackedDirectRingLayout(16385u, kDirectRingMaxSlabs).packed,
            "a logical slot can occupy at most one page in a packed mapping");
    require(!computePackedDirectRingLayout(512u, 1u).packed &&
                !computePackedDirectRingLayout(512u, kDirectRingMaxSlabs + 1u).packed,
            "logical slot count respects the bridge bounds");

    const auto pZero = computePackedDirectRingLayout(0u, 16u);
    require(!pZero.packed, "0 B must not pack");
  }

  // Priority 1B: computeRenameRingTrimCount
  {
    std::array<RenameSlotMeta, 8> slots{};
    for (std::size_t i = 0; i < slots.size(); ++i) {
      slots[i] = RenameSlotMeta{.lastUsedSeqId = 10u + i, .replayResident = false};
    }
    require(computeRenameRingTrimCount(slots, 0u, /*directRingSlabCount=*/16u, 1000u) == 0u,
            "direct-ring buffers must never be TTL trimmed");
    require(computeRenameRingTrimCount(slots, 0u, 0u, 200u) == 0u,
            "unexpired trailing slots must not trim");
    require(computeRenameRingTrimCount(slots, 0u, 0u, 500u) == 4u,
            "all 4 trailing expired slots past minKeep=4 must trim");
    require(computeRenameRingTrimCount(slots, /*activeIndex=*/6u, 0u, 500u) == 1u,
            "trim must stop at activeIndex=6 (only slot 7 trimmed)");
    slots[5].replayResident = true;
    require(computeRenameRingTrimCount(slots, 0u, 0u, 500u) == 2u,
            "trim must stop at replayResident slot 5 (only slots 6,7 trimmed)");
  }

  // Priority 3A: shouldUseManagedPartialGpuPatch & bounded in-flight overlay policy
  {
    require(!shouldUseManagedPartialGpuPatch(65536u, 1024u, false), "idle active must not patch");
    require(shouldUseManagedPartialGpuPatch(65536u, 8192u, true), "64 KiB / 8 == 8 KiB eligible");
    require(!shouldUseManagedPartialGpuPatch(65536u, 8193u, true), "> 1/8 ineligible");
    require(!shouldUseManagedPartialGpuPatch(65535u, 64u, true), "< 64 KiB ineligible");
    require(!shouldUseManagedPartialGpuPatch(131072u, 0u, true), "0-byte lock ineligible");

    require(
        planManagedUmaLockAction(131072u, 64u, /*readOnly=*/true, /*activeBusy=*/true,
                                 /*pendingPatchCount=*/2u, /*pendingPatchBytes=*/128u,
                                 /*lockOverlapsPending=*/false) == ManagedUmaLockAction::DirectMap,
        "disjoint READONLY must map directly without drain");
    require(planManagedUmaLockAction(131072u, 64u, /*readOnly=*/true, /*activeBusy=*/true,
                                     /*pendingPatchCount=*/2u, /*pendingPatchBytes=*/128u,
                                     /*lockOverlapsPending=*/true) ==
                ManagedUmaLockAction::DrainAndRetry,
            "overlapping READONLY must drain");
    require(planManagedUmaLockAction(131072u, 64u, /*readOnly=*/false, /*activeBusy=*/false,
                                     /*pendingPatchCount=*/1u, /*pendingPatchBytes=*/64u,
                                     /*lockOverlapsPending=*/true) ==
                ManagedUmaLockAction::PartialPatch,
            "chained small writable lock must stay on PartialPatch without drain");
    require(planManagedUmaLockAction(131072u, 64u, /*readOnly=*/false, /*activeBusy=*/true,
                                     /*pendingPatchCount=*/kManagedPartialPatchOverlayMaxEntries,
                                     /*pendingPatchBytes=*/64u, /*lockOverlapsPending=*/false) ==
                ManagedUmaLockAction::DrainAndRetry,
            "overlay entry cap must force DrainAndRetry");
    require(planManagedUmaLockAction(131072u, 64u, /*readOnly=*/false, /*activeBusy=*/true,
                                     /*pendingPatchCount=*/1u,
                                     /*pendingPatchBytes=*/kManagedPartialPatchOverlayMaxBytes,
                                     /*lockOverlapsPending=*/false) ==
                ManagedUmaLockAction::DrainAndRetry,
            "overlay byte cap must force DrainAndRetry");

    // Poisoned-backing data-race-freedom test: bytes covered by active GPU
    // patches are poisoned with 0xDE in `backing`; seeding must never leak 0xDE
    // and must match ground truth across overlapping + disjoint + dirty spans.
    std::array<std::uint8_t, 256u> backing{};
    std::array<std::uint8_t, 256u> truth{};
    for (std::size_t i = 0u; i < backing.size(); ++i) {
      backing[i] = static_cast<std::uint8_t>(0x10u + (i & 0x3Fu));
      truth[i] = backing[i];
    }
    const std::array<std::uint8_t, 32u> p1Bytes = []() {
      std::array<std::uint8_t, 32u> a{};
      a.fill(0xA1u);
      return a;
    }();
    const std::array<std::uint8_t, 16u> p2Bytes = []() {
      std::array<std::uint8_t, 16u> a{};
      a.fill(0xB2u);
      return a;
    }();
    const std::array<ManagedPatchSlice, 1u> s1{
        {ManagedPatchSlice{.dstOffset = 16u, .srcOffset = 0u, .size = 32u}}};
    const std::array<ManagedPatchSlice, 1u> s2{
        {ManagedPatchSlice{.dstOffset = 24u, .srcOffset = 0u, .size = 16u}}};
    auto payload1 = buildManagedPendingPatchPayload(s1, p1Bytes);
    auto payload2 = buildManagedPendingPatchPayload(s2, p2Bytes);
    require(payload1 != nullptr && payload2 != nullptr, "build pending payloads");
    std::memcpy(truth.data() + 16u, p1Bytes.data(), p1Bytes.size());
    std::memcpy(truth.data() + 24u, p2Bytes.data(), p2Bytes.size());
    // Poison every in-flight destination byte in `backing` with 0xDE.
    std::memset(backing.data() + 16u, 0xDE, 32u);

    ManagedPendingPatchOverlay overlay{};
    auto done1 = std::make_shared<std::atomic<bool>>(false);
    auto done2 = std::make_shared<std::atomic<bool>>(false);
    overlay.push(payload1, done1);
    overlay.push(payload2, done2);
    require(overlay.pendingCount() == 2u && overlay.pendingBytes() == 48u, "overlay accounting");
    require(!overlay.overlaps(100u, 32u) && overlay.overlaps(40u, 16u), "overlay overlap");

    ManagedDirtyRangeMerger dirty{};
    const std::array<std::uint8_t, 8u> dBytes{
        {0xC3u, 0xC3u, 0xC3u, 0xC3u, 0xC3u, 0xC3u, 0xC3u, 0xC3u}};
    dirty.addRange(30u, dBytes, nullptr, 0u);
    std::memcpy(truth.data() + 30u, dBytes.data(), dBytes.size());

    std::vector<std::shared_ptr<const ManagedPendingPatchPayload>> ovList;
    overlay.snapshotOverlapping(8u, 56u, ovList);
    require(ovList.size() == 2u, "snapshot must preserve both overlapping payloads");
    std::array<std::uint8_t, 56u> seeded{};
    seeded.fill(0xFEu);
    seedManagedLockRangeDataRaceFree(8u, 56u, seeded.data(), backing.data(), backing.size(), ovList,
                                     &dirty);
    require(std::memcmp(seeded.data(), truth.data() + 8u, seeded.size()) == 0,
            "poisoned-backing data-race-free seeding must match ground truth bit-for-bit");

    done1->store(true, std::memory_order_release);
    overlay.pruneCompleted();
    require(overlay.pendingCount() == 1u && overlay.pendingBytes() == 16u,
            "pruneCompleted must drop finished patch entries");

    // Priority 3B: SharedCommandRing-ordered MANAGED patch predicates & dedup merge.
    require(canDeferManagedLockRingIngest(true, true, true, true, false, true, 131072u, 96u),
            "writable small partial MANAGED lock can defer ring ingest");
    require(!canDeferManagedLockRingIngest(false, true, true, true, false, true, 131072u, 96u),
            "allowDirect=false cannot defer ring ingest");
    require(!canDeferManagedLockRingIngest(true, false, true, true, false, true, 131072u, 96u),
            "non-MANAGED cannot defer ring ingest");
    require(!canDeferManagedLockRingIngest(true, true, false, true, false, true, 131072u, 96u),
            "shared buffer cannot defer ring ingest");
    require(!canDeferManagedLockRingIngest(true, true, true, false, false, true, 131072u, 96u),
            "cpu-storage buffer cannot defer ring ingest");
    require(!canDeferManagedLockRingIngest(true, true, true, true, true, true, 131072u, 96u),
            "READONLY lock cannot defer ring ingest");
    require(!canDeferManagedLockRingIngest(true, true, true, true, false, false, 131072u, 96u),
            "drawTimeUpload buffer cannot defer ring ingest");
    require(!canDeferManagedLockRingIngest(true, true, true, true, false, true, 131072u, 0u),
            "0-byte lock cannot defer ring ingest");
    require(!canDeferManagedLockRingIngest(true, true, true, true, false, true, 131072u, 32768u),
            ">1/8 partial lock cannot defer ring ingest");
    require(!canDeferManagedLockRingIngest(true, true, true, true, false, true, 32768u, 64u),
            "<64 KiB buffer cannot defer ring ingest");

    require(shouldFlushOrderedManagedPatchBeforeSlot(0u, 1u), "after=0 flushes before slot=1");
    require(!shouldFlushOrderedManagedPatchBeforeSlot(1u, 1u), "after=1 waits past slot=1");
    require(!shouldFlushOrderedManagedPatchBeforeSlot(2u, 1u), "after=2 waits past slot=1");
    require(shouldFlushOrderedManagedPatchBeforeSlot(1u, 2u), "after=1 flushes before slot=2");

    // Deduplicate identical shared_ptr between live overlay and extra ordered queue
    // and preserve strict FIFO order [overlay..., unique extra...].
    const std::array<std::uint8_t, 16u> p3Bytes = []() {
      std::array<std::uint8_t, 16u> a{};
      a.fill(0xD4u);
      return a;
    }();
    const std::array<ManagedPatchSlice, 1u> s3{
        {ManagedPatchSlice{.dstOffset = 20u, .srcOffset = 0u, .size = 16u}}};
    auto payload3 = buildManagedPendingPatchPayload(s3, p3Bytes);
    require(payload3 != nullptr, "build payload3");
    const std::array<std::shared_ptr<const ManagedPendingPatchPayload>, 3u> extraOrdered{
        {payload2, payload3, payload3}};
    std::uint32_t dedupCount = 0u;
    std::uint64_t dedupBytes = 0u;
    bool dedupOverlaps = false;
    std::vector<std::shared_ptr<const ManagedPendingPatchPayload>> merged;
    appendUniqueOrderedManagedPayloads(overlay, extraOrdered, 16u, 32u, dedupCount, dedupBytes,
                                       dedupOverlaps, &merged);
    require(dedupCount == 2u && dedupBytes == 32u && dedupOverlaps && merged.size() == 2u &&
                merged[0].get() == payload2.get() && merged[1].get() == payload3.get(),
            "dedup merge must count payload2+payload3 once each in FIFO order");

    // Zero-copy single-span and multi-span takeCoalescedPayload() checks.
    ManagedDirtyRangeMerger emptyMerger{};
    require(emptyMerger.takeCoalescedPayload() == nullptr,
            "empty merger takeCoalescedPayload must return nullptr");

    ManagedDirtyRangeMerger singleMerger{};
    const std::array<std::uint8_t, 48u> singleBytes = []() {
      std::array<std::uint8_t, 48u> a{};
      for (std::size_t i = 0u; i < a.size(); ++i)
        a[i] = static_cast<std::uint8_t>(0x30u + i);
      return a;
    }();
    singleMerger.addRange(128u, singleBytes, nullptr, 0u);
    require(singleMerger.spanCount() == 1u, "singleMerger must hold one span");
    const std::uint8_t* origSinglePtr = singleMerger.spans()[0].data.data();
    auto singlePayload = singleMerger.takeCoalescedPayload();
    require(singleMerger.empty(), "takeCoalescedPayload must clear singleMerger");
    require(
        singlePayload != nullptr && singlePayload->slices.size() == 1u &&
            singlePayload->slices[0].dstOffset == 128u &&
            singlePayload->slices[0].srcOffset == 0u &&
            singlePayload->slices[0].size == singleBytes.size() &&
            singlePayload->minOffset == 128u &&
            singlePayload->maxEnd == 128u + singleBytes.size() &&
            singlePayload->totalSliceBytes == singleBytes.size() &&
            singlePayload->bytes.size() == singleBytes.size() &&
            singlePayload->bytes.data() == origSinglePtr &&
            std::memcmp(singlePayload->bytes.data(), singleBytes.data(), singleBytes.size()) == 0,
        "single-span takeCoalescedPayload must move backing buffer with zero copy");

    ManagedDirtyRangeMerger multiA{};
    ManagedDirtyRangeMerger multiB{};
    const std::array<std::uint8_t, 20u> spanA = []() {
      std::array<std::uint8_t, 20u> a{};
      a.fill(0x5Au);
      return a;
    }();
    const std::array<std::uint8_t, 12u> spanB = []() {
      std::array<std::uint8_t, 12u> a{};
      a.fill(0x7Bu);
      return a;
    }();
    multiA.addRange(32u, spanA, nullptr, 0u);
    multiA.addRange(256u, spanB, nullptr, 0u);
    multiB.addRange(32u, spanA, nullptr, 0u);
    multiB.addRange(256u, spanB, nullptr, 0u);
    require(multiA.spanCount() == 2u && multiB.spanCount() == 2u,
            "non-adjacent spans with null backing must stay separate");
    std::vector<ManagedPatchSlice> refSlices;
    std::vector<std::uint8_t> refBytes;
    multiA.takeCoalesced(refSlices, refBytes);
    auto refPayload = buildManagedPendingPatchPayload(refSlices, refBytes);
    auto packedPayload = multiB.takeCoalescedPayload();
    require(multiB.empty() && refPayload != nullptr && packedPayload != nullptr &&
                packedPayload->minOffset == refPayload->minOffset &&
                packedPayload->maxEnd == refPayload->maxEnd &&
                packedPayload->totalSliceBytes == refPayload->totalSliceBytes &&
                packedPayload->bytes == refPayload->bytes &&
                packedPayload->slices.size() == refPayload->slices.size(),
            "multi-span takeCoalescedPayload must match reference payload");
    for (std::size_t i = 0u; i < refPayload->slices.size(); ++i) {
      require(packedPayload->slices[i].dstOffset == refPayload->slices[i].dstOffset &&
                  packedPayload->slices[i].srcOffset == refPayload->slices[i].srcOffset &&
                  packedPayload->slices[i].size == refPayload->slices[i].size,
              "multi-span takeCoalescedPayload slice metadata must match reference");
    }
  }

  // Priority 2: SharedUploadRingAllocator (cached consumer + monotonic 64-bit wrap)
  {
    SharedUploadRingAllocator alloc{};
    alloc.capacity = 65536u;
    std::uint64_t remoteCons = 0u;
    int remoteReads = 0;
    auto readCons = [&]() -> std::uint64_t {
      ++remoteReads;
      return remoteCons;
    };

    // Allocate 16 x 4096 B -> fills capacity cleanly with ZERO remote reads after init!
    for (int i = 0; i < 16; ++i) {
      const auto r = alloc.tryAllocateCached(4096u, readCons);
      require(r.ok, "initial fill allocation must succeed");
      require(r.physOffset == static_cast<std::uint32_t>(i * 4096), "sequential physOffset");
      require(r.nextCursor == static_cast<std::uint64_t>((i + 1) * 4096),
              "monotonic producerCursor");
    }
    require(remoteReads == 0, "cached consumer must avoid remote loads while space remains");

    // Ring full: triggers remote read, still full -> fails.
    auto fullRes = alloc.tryAllocateCached(4096u, readCons);
    require(!fullRes.ok && remoteReads == 1, "full ring refreshes remote consumer once and fails");

    // Advance consumer by 8192 B, allocate 4096 B -> wraps to physOffset 0 with monotonic cursor!
    remoteCons = 8192u;
    auto wrapRes = alloc.tryAllocateCached(4096u, readCons);
    require(wrapRes.ok && wrapRes.physOffset == 0u && wrapRes.nextCursor == 65536u + 4096u,
            "wrap allocation must keep 64-bit cursor strictly monotonic");

    // Tail wrap-skip: advance cursor to capacity + 64000 (1536 B left at tail), request 4096 B.
    remoteCons = 65536u + 8192u;
    alloc.writeCursor = 65536u + 64000u;
    auto skipRes = alloc.tryAllocateCached(4096u, readCons);
    require(skipRes.ok && skipRes.physOffset == 0u && skipRes.nextCursor == 131072u + 4096u,
            "tail wrap-skip must jump to next epoch offset 0 cleanly");
  }

  // Priority 2: SharedUploadRingConsumerTracker (strict monotonic release)
  {
    D9CSharedUploadRingHeader hdr{};
    hdr.capacity = 65536u;
    hdr.consumerCursor = 0u;
    SharedUploadRingConsumerTracker tracker;

    // 1. Non-deferred alone advances immediately.
    tracker.completeNonDeferredUpload(1024u, &hdr);
    require(hdr.consumerCursor == 1024u, "non-deferred alone must advance consumerCursor");

    // 2. Deferred zero-copy [1024..2048) starts, followed by non-deferred [2048..4096).
    tracker.noteDeferredUpload(2048u);
    tracker.completeNonDeferredUpload(4096u, &hdr);
    require(hdr.consumerCursor == 1024u,
            "non-deferred MUST NOT overtake in-flight deferred zero-copy upload!");

    // 3. Second deferred [4096..6144) starts; first deferred completes -> advances to 2048!
    tracker.noteDeferredUpload(6144u);
    tracker.completeDeferredUpload(2048u, &hdr);
    require(
        hdr.consumerCursor == 2048u,
        "completing first deferred upload advances to its cursor while second is still in flight");

    // 4. Another non-deferred [6144..8192) completes while [4096..6144) is still in flight.
    tracker.completeNonDeferredUpload(8192u, &hdr);
    require(hdr.consumerCursor == 2048u, "non-deferred still parked behind 6144");

    // 5. Second deferred completes -> releases parked non-deferred all the way to 8192!
    tracker.completeDeferredUpload(6144u, &hdr);
    require(hdr.consumerCursor == 8192u,
            "draining last deferred upload must flush parked non-deferred cursor");
  }

  // Zero-shared_ptr static contract + ReplayWaterlineTracker (monotonic out-of-order waterline)
  {
    static_assert(std::is_trivially_destructible_v<dxmt9::core::ChunkBufferBindingSnapshot>,
                  "ChunkBufferBindingSnapshot must carry zero std::shared_ptr overhead");
    static_assert(std::is_trivially_destructible_v<dxmt9::direct_wire::DirectBufferUploadCopy>,
                  "DirectBufferUploadCopy must carry zero std::shared_ptr overhead");
    static_assert(std::is_trivially_destructible_v<dxmt9::direct_wire::DirectBufferUploadOverride>,
                  "DirectBufferUploadOverride must carry zero std::shared_ptr overhead");

    ReplayWaterlineTracker tracker;
    require(tracker.completedWaterline() == 0u, "initial replay waterline must be 0");
    auto makeGuard = [&]() { return ReplayTokenGuard(&tracker, tracker.beginToken()); };

    // In-order + out-of-order retirement (matches ReplayWaterlineAndNoSharedPtr.tla):
    {
      auto t1 = makeGuard();
      auto t2 = makeGuard();
      auto t3 = makeGuard();
      require(t1.token() == 1u && t2.token() == 2u && t3.token() == 3u, "monotonic replay tokens");
      // Retire token 2 before token 1 -> waterline MUST stay 0!
      t2.release();
      require(tracker.completedWaterline() == 0u,
              "out-of-order release of token 2 must not overtake live token 1");
      // Move-construct t1 into t1Moved -> still live!
      ReplayTokenGuard t1Moved(std::move(t1));
      // Intentionally inspect moved-from ReplayTokenGuard to verify ownership transfer.
      require(!static_cast<bool>(t1) &&  // NOLINT(bugprone-use-after-move)
                  t1Moved.token() == 1u,
              "move transfers ownership cleanly");
      require(tracker.completedWaterline() == 0u, "moving live token 1 must not advance waterline");
      // Release token 1 -> contiguous retired prefix [1, 2] advances waterline to 2!
      t1Moved.release();
      require(tracker.completedWaterline() == 2u,
              "retiring token 1 must coalesce already-retired token 2 to waterline 2");
      // Scope exit releases token 3 -> waterline advances to 3!
    }
    require(tracker.completedWaterline() == 3u,
            "RAII destruction of token 3 advances waterline to 3");

    // Overflow beyond 64-bit sliding bitmask: hold token 4, retire 5..80, then release 4.
    {
      auto blocker = makeGuard();
      require(blocker.token() == 4u, "blocker token is 4");
      for (int i = 0; i < 76; ++i) {
        auto g = makeGuard();
        g.release();
      }
      require(tracker.completedWaterline() == 3u,
              "waterline must remain pinned at 3 while blocker token 4 is live (76 retired ahead)");
      blocker.release();
      require(tracker.completedWaterline() == 80u,
              "releasing blocker token 4 must drain both 64-bit bitmask and overflow vector to 80");
    }
  }
  std::printf("  [PASS] pure properties (packed layout, TTL trim, monotonic cursor, tracker, "
              "partial patch, replay waterline)\n");
}

// ---------------------------------------------------------------------------
// 2. Live Apple Silicon Metal 4 GPU Oracle: Priority 1A, 1B, 3A
// ---------------------------------------------------------------------------
void testLiveMetal4Oracles() {
  D9CFactory* fac = dxmt9c_factory_create();
  require(fac != nullptr, "factory created");
  D9CPresentParams pp{};
  pp.backBufferWidth = 16u;
  pp.backBufferHeight = 16u;
  pp.backBufferFormat = 21u;  // A8R8G8B8
  pp.backBufferCount = 1u;
  pp.swapEffect = 1u;
  pp.windowed = 1u;
  D9CDevice* dev = nullptr;
  require(
      dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, 1u, &dev) == 0 && dev != nullptr,
      "device created");
  require(dev->coreDev && dev->coreDev->upperDevice(), "upperDevice available");
  auto* queue = &dev->coreDev->upperDevice()->queue();
  require(queue != nullptr, "Metal CommandQueue available");

  D9CSurface* rt =
      dxmt9c_device_create_render_target(dev, 16u, 16u, 21u, 0u, 0u, 1u, nullptr, nullptr);
  require(rt != nullptr, "RT created");

  struct PosColorVertex {
    float x, y, z, w;
    float r, g, b, a;
  };
  auto makeTri = [](float r, float g, float b, float a) {
    return std::array<PosColorVertex, 3>{{
        {-1.0f, -1.0f, 0.0f, 1.0f, r, g, b, a},
        {-1.0f, 3.0f, 0.0f, 1.0f, r, g, b, a},
        {3.0f, -1.0f, 0.0f, 1.0f, r, g, b, a},
    }};
  };

  const D9CVertexElement elems[3] = {
      {0u, 0u, 3u /*FLOAT4*/, 0u, 0u /*POSITION*/, 0u},
      {0u, 16u, 3u /*FLOAT4*/, 0u, 10u /*COLOR*/, 0u},
      {0xFFu, 0u, 17u /*UNUSED*/, 0u, 0u, 0u},
  };
  D9CVertexDecl* vdecl = dxmt9c_device_create_vertex_declaration(dev, elems, nullptr);
  require(vdecl != nullptr, "vdecl created");

  // vs_3_0: dcl_position v0; dcl_color v1; dcl_position o0; dcl_color o1; mov o0, v0; mov o1, v1; end
  const std::uint32_t vsWords[] = {
      0xFFFE0300u,           inst(kOpDcl, 2u), 0x80000000u /*POSITION*/,
      regDst(kRegInput, 0u), inst(kOpDcl, 2u), 0x8000000Au /*COLOR*/,
      regDst(kRegInput, 1u), inst(kOpDcl, 2u), 0x80000000u /*POSITION*/,
      regDst(kRegOut, 0u),   inst(kOpDcl, 2u), 0x8000000Au /*COLOR*/,
      regDst(kRegOut, 1u),   inst(kOpMov, 2u), regDst(kRegOut, 0u),
      regSrc(kRegInput, 0u), inst(kOpMov, 2u), regDst(kRegOut, 1u),
      regSrc(kRegInput, 1u), kOpEnd,
  };
  D9CShader* vs = dxmt9c_device_create_vertex_shader(dev, vsWords, nullptr);
  require(vs != nullptr, "VS created");

  // ps_3_0: dcl_color v0; mov oC0, v0; end
  const std::uint32_t psWords[] = {
      0xFFFF0300u,      inst(kOpDcl, 2u),         0x8000000Au /*COLOR*/, regDst(kRegInput, 0u),
      inst(kOpMov, 2u), regDst(kRegColorOut, 0u), regSrc(kRegInput, 0u), kOpEnd,
  };
  D9CShader* ps = dxmt9c_device_create_pixel_shader(dev, psWords, nullptr);
  require(ps != nullptr, "PS created");

  D9CWireObjectIdentity rtId{}, vdId{}, vsId{}, psId{};
  require(dxmt9c_surface_get_wire_identity(rt, &rtId) == 0, "rt id");
  require(dxmt9c_vdecl_get_wire_identity(vdecl, &vdId) == 0, "vd id");
  require(dxmt9c_shader_get_wire_identity(vs, &vsId) == 0, "vs id");
  require(dxmt9c_shader_get_wire_identity(ps, &psId) == 0, "ps id");

  auto submitChunk = [&](const WireBuilder& wb, bool drain) {
    const auto blob = wb.finalize();
    const auto valid = validateCommandChunk(blob, {D9C_COMMAND_CHUNK_VERSION,
                                                   static_cast<std::uint32_t>(wb.records.size()),
                                                   static_cast<std::uint32_t>(wb.handles.size()),
                                                   {}});
    require(valid.valid(), "wire chunk must pass validateCommandChunk");
    const auto addr = reinterpret_cast<std::uintptr_t>(blob.data());
    D9CCommandChunk chunk{};
    chunk.version = D9C_COMMAND_CHUNK_VERSION;
    chunk.recordCount = static_cast<std::uint32_t>(wb.records.size());
    chunk.recordBytes = static_cast<std::uint32_t>(blob.size());
    chunk.records = {static_cast<std::uint32_t>(addr), static_cast<std::uint32_t>(addr >> 32u)};
    chunk.handleCount = static_cast<std::uint32_t>(wb.handles.size());
    require(dxmt9c_device_commit_chunk(dev, &chunk) == 0, "commit_chunk must succeed");
    if (drain) {
      require(drainDirectQueue(dev, "packed-ring-oracle"), "drainDirectQueue must succeed");
      dev->coreDev->upperDevice()->flush();
    }
  };

  auto readPixel00 = [&]() -> std::array<std::uint8_t, 4> {
    dxmt9::core::ReadbackPixels px{};
    require(dev->coreDev->upperDevice()->readbackSurface({.source = rt->obj->handle()}, px),
            "readbackSurface must succeed");
    require(px.bytes.size() >= 4u, "readback bytes valid");
    std::array<std::uint8_t, 4> bgra{};
    std::memcpy(bgra.data(), px.bytes.data(), 4u);
    return bgra;
  };

  auto buildDrawForVb = [&](WireBuilder& wb, D9CWireObjectIdentity vbId) {
    const unsigned hRt = wb.addHandle(rtId);
    const unsigned hVb = wb.addHandle(vbId);
    const unsigned hVd = wb.addHandle(vdId);
    const unsigned hVs = wb.addHandle(vsId);
    const unsigned hPs = wb.addHandle(psId);
    const std::array<D9CCommandChunkWireRenderState, 2> rs = {{
        {7u /*ZENABLE*/, 0u},
        {22u /*CULLMODE*/, 1u /*NONE*/},
    }};
    const std::array<D9CCommandChunkWireShaderBinding, 2> sh = {{
        {0u, 1u, hVs, 0u},
        {1u, 1u, hPs, 0u},
    }};
    D9CCommandChunkWireDrawHeader dh{};
    dh.primitiveType = 4u;  // TRIANGLELIST
    dh.primitiveCount = 1u;
    std::vector<SectionSpec> secs;
    secs.push_back(
        makeArraySec<D9CCommandChunkWireRenderState>(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, rs));
    secs.push_back(
        makeSec(D9C_COMMAND_CHUNK_SECTION_STREAM,
                D9CCommandChunkWireStreamBinding{0u, 1u, hVb, 0u, sizeof(PosColorVertex), 1u, 0u}));
    secs.push_back(
        makeArraySec<D9CCommandChunkWireShaderBinding>(D9C_COMMAND_CHUNK_SECTION_SHADER, sh));
    secs.push_back(makeSec(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
                           D9CCommandChunkWireVertexInput{1u, 1u, 0u, hVd}));
    secs.push_back(makeSec(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
                           D9CCommandChunkWireRenderTargetBinding{0u, 1u, hRt, 0u}));
    secs.push_back(
        makeSec(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, D9CViewport{0u, 0u, 16u, 16u, 0.0f, 1.0f}));
    wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, packDrawRecord(dh, std::move(secs)));
  };

  // --- Oracle A: Priority 1A — Single-Page Packed Direct Dynamic VB (512 B x preferred) ---
  const std::uint32_t expectedSlabs = preferredDirectRingSlabs(512u);
  D9CBuffer* packedVb = dxmt9c_device_create_vertex_buffer_shared(
      dev, 512u, 0x208u /*DYNAMIC|WRITEONLY*/, 0u, 0u /*DEFAULT*/, nullptr, nullptr);
  require(packedVb != nullptr, "packed dynamic VB created");
  D9CBufferDirectRingDesc ringDesc{};
  require(dxmt9c_buffer_try_enable_direct_ring(packedVb, &ringDesc) == 0,
          "enable direct ring on 512 B VB must succeed");
  require(ringDesc.slabCount == expectedSlabs && ringDesc.slabSize == 512u,
          "packed direct ring slabCount must match preferredDirectRingSlabs(512)");
  for (std::uint32_t i = 0u; i < expectedSlabs; ++i) {
    require(ringDesc.slabAddrs[i] == ringDesc.slabAddrs[0] + static_cast<std::uint64_t>(i) * 512u,
            "all packed slab addresses must lie contiguously inside ONE 16 KiB page");
  }
  {
    const auto* rec = queue->pool().findBuffer(packedVb->obj->handle().value);
    require(rec != nullptr && rec->directRingPackedPage && rec->renameRing.size() == expectedSlabs,
            "Pool BufferRecord must mark directRingPackedPage=true with preferred entries");
    const auto sharedHandle = rec->renameRing[0].buffer.handle;
    for (std::uint32_t i = 0u; i < expectedSlabs; ++i) {
      require(rec->renameRing[i].buffer.handle == sharedHandle,
              "all packed entries must share ONE MTLBuffer handle");
      require(rec->renameRing[i].subOffset == static_cast<std::uint64_t>(i) * 512u,
              "each packed entry must carry distinct subOffset");
    }
  }
  D9CWireObjectIdentity packedVbId{};
  require(dxmt9c_buffer_get_wire_identity(packedVb, &packedVbId) == 0, "packed vb id");
  const auto redTri = makeTri(1.0f, 0.0f, 0.0f, 1.0f);
  const auto greenTri = makeTri(0.0f, 1.0f, 0.0f, 1.0f);
  std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(ringDesc.slabAddrs[0])),
              redTri.data(), sizeof(redTri));
  std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(ringDesc.slabAddrs[5])),
              greenTri.data(), sizeof(greenTri));
  {
    // Draw from slab 0 (RED) via DIRECT_SLAB_SWITCH.
    D9CBufferRangeUpload range0{};
    range0.objectId = packedVbId.objectId;
    range0.generation = packedVbId.generation;
    range0.dstOffset = 0u;
    range0.srcOffset = 0u;  // slab index 0
    range0.size = 0u;
    range0.flags = D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH;
    auto* ringHdr = dev->sharedUploadRing->header;
    const std::uint64_t curProd = __atomic_load_n(&ringHdr->producerCursor, __ATOMIC_RELAXED);
    D9CCommandRecordCommitSharedUploadRanges rec{
        .rangeCount = 1u, .reserved0 = 0u, .newProducerCursor = curProd};
    std::vector<std::byte> payload(sizeof(rec) + sizeof(range0));
    std::memcpy(payload.data(), &rec, sizeof(rec));
    std::memcpy(payload.data() + sizeof(rec), &range0, sizeof(range0));

    WireBuilder wb;
    wb.addRecord(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, payload);
    buildDrawForVb(wb, packedVbId);
    submitChunk(wb, true);
    const auto bgra = readPixel00();
    require(bgra[0] == 0 && bgra[1] == 0 && bgra[2] == 255 && bgra[3] == 255,
            "Oracle A (slab 0): expected RED pixel from packed subOffset=0");
  }
  {
    // Draw from slab 5 (GREEN) via DIRECT_SLAB_SWITCH.
    D9CBufferRangeUpload range5{};
    range5.objectId = packedVbId.objectId;
    range5.generation = packedVbId.generation;
    range5.dstOffset = 0u;
    range5.srcOffset = 5u;  // slab index 5 -> subOffset 2560
    range5.size = 0u;
    range5.flags = D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH;
    auto* ringHdr = dev->sharedUploadRing->header;
    const std::uint64_t curProd = __atomic_load_n(&ringHdr->producerCursor, __ATOMIC_RELAXED);
    D9CCommandRecordCommitSharedUploadRanges rec{
        .rangeCount = 1u, .reserved0 = 0u, .newProducerCursor = curProd};
    std::vector<std::byte> payload(sizeof(rec) + sizeof(range5));
    std::memcpy(payload.data(), &rec, sizeof(rec));
    std::memcpy(payload.data() + sizeof(rec), &range5, sizeof(range5));

    WireBuilder wb;
    wb.addRecord(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, payload);
    buildDrawForVb(wb, packedVbId);
    submitChunk(wb, true);
    const auto bgra = readPixel00();
    require(bgra[0] == 0 && bgra[1] == 255 && bgra[2] == 0 && bgra[3] == 255,
            "Oracle A (slab 5): expected GREEN pixel from packed subOffset=2560");
  }
  std::printf(
      "  [PASS] Oracle A: single-page packed direct dynamic VB (preferred slabs in 1 MTLBuffer)\n");

  // --- Oracle B: Priority 1B — renameRing TTL Trim & Direct-Ring Exemption ---
  {
    D9CBuffer* growVb = dxmt9c_device_create_vertex_buffer_shared(
        dev, 8192u, 0x208u /*DYNAMIC|WRITEONLY*/, 0u, 0u /*DEFAULT*/, nullptr, nullptr);
    require(growVb != nullptr, "growable dynamic VB created");
    const auto h = growVb->obj->handle();
    // Force 8 distinct renameRing slots by stamping active slot with seqId > completedSeqId.
    const std::uint64_t baseCompleted = queue->completedSeqIdAcquire();
    for (int i = 0; i < 7; ++i) {
      const auto* recBefore = queue->pool().findBuffer(h.value);
      require(recBefore != nullptr, "growVb record exists");
      const auto activeHandle = recBefore->renameRing[recBefore->renameActiveIndex].buffer.handle;
      queue->pool().markBufferSnapshotUse(
          h, dxmt9::core::DrawBufferBindingSnapshot{.metalHandle = activeHandle, .baseOffset = 0u},
          baseCompleted + 10u + static_cast<std::uint64_t>(i));
      void* p = queue->pool().finalizeBufferMap(queue->device(), h, dxmt9::core::UsageDiscard,
                                                baseCompleted);
      require(p != nullptr, "finalizeBufferMap DISCARD must allocate fresh slot");
    }
    // Stamp slot 7 as busy (baseCompleted + 17) while slots 0..6 are idle (<= baseCompleted + 16)
    // so DISCARD rotates activeIndex back to slot 0!
    {
      const auto* recBefore = queue->pool().findBuffer(h.value);
      require(recBefore != nullptr && recBefore->renameRing.size() == 8u, "growVb grew to 8 slots");
      const auto activeHandle = recBefore->renameRing[recBefore->renameActiveIndex].buffer.handle;
      queue->pool().markBufferSnapshotUse(
          h, dxmt9::core::DrawBufferBindingSnapshot{.metalHandle = activeHandle, .baseOffset = 0u},
          baseCompleted + 17u);
    }
    void* p0 = queue->pool().finalizeBufferMap(queue->device(), h, dxmt9::core::UsageDiscard,
                                               baseCompleted + 16u);
    require(p0 != nullptr, "DISCARD rotates back to idle slot 0");
    {
      const auto* rec = queue->pool().findBuffer(h.value);
      require(rec != nullptr && rec->renameRing.size() == 8u && rec->renameActiveIndex == 0u,
              "growVb must have 8 slots with activeIndex=0 before trim");
    }
    // Too early (TTL not elapsed): 0 trimmed.
    const std::uint32_t trimmedEarly = queue->pool().trimIdleRenameRings(baseCompleted + 100u);
    require(trimmedEarly == 0u, "unexpired slots must not trim");
    // After TTL (300 seqs): trailing 4 slots [4..7] trimmed down to kRenameRingKeepMinSlots (4).
    const std::uint32_t trimmed = queue->pool().trimIdleRenameRings(baseCompleted + 500u);
    require(trimmed == 4u, "4 trailing expired slots must be trimmed");
    {
      const auto* rec = queue->pool().findBuffer(h.value);
      require(rec != nullptr && rec->renameRing.size() == kRenameRingKeepMinSlots,
              "growVb must shrink back to 4 slots");
      const auto* packedRec = queue->pool().findBuffer(packedVb->obj->handle().value);
      require(packedRec != nullptr && packedRec->renameRing.size() == expectedSlabs,
              "packed direct-ring VB must remain completely exempt from TTL trim");
    }
    dxmt9c_buffer_release(growVb);
  }
  std::printf("  [PASS] Oracle B: renameRing TTL trim (8 -> 4 slots, direct-ring exempt)\n");

  // --- Oracle C: Priority 3A — Large 128 KiB MANAGED Small Partial Lock GPU Patch + RMW ---
  {
    constexpr std::uint32_t kManagedSize = 128u * 1024u;
    D9CBuffer* managedVb = dxmt9c_device_create_vertex_buffer_shared(
        dev, kManagedSize, 0u, 0u, 1u /*MANAGED*/, nullptr, nullptr);
    require(managedVb != nullptr, "128 KiB MANAGED VB created");
    D9CWireObjectIdentity managedVbId{};
    require(dxmt9c_buffer_get_wire_identity(managedVb, &managedVbId) == 0, "managed vb id");

    // Initial full populate: BLUE triangle at offset 0, sentinel 0x5A everywhere else.
    void* initPtr = nullptr;
    require(
        dxmt9c_buffer_lock(managedVb, 0u, kManagedSize, &initPtr, 0u) == 0 && initPtr != nullptr,
        "initial managed lock");
    std::memset(initPtr, 0x5A, kManagedSize);
    const auto blueTri = makeTri(0.0f, 0.0f, 1.0f, 1.0f);
    std::memcpy(initPtr, blueTri.data(), sizeof(blueTri));
    require(dxmt9c_buffer_unlock(managedVb) == 0, "initial managed unlock");

    // Draw 1 (BLUE) WITHOUT draining — keeps active backing replay-resident / GPU-busy!
    {
      WireBuilder wb;
      buildDrawForVb(wb, managedVbId);
      submitChunk(wb, /*drain=*/false);
    }

    // Small partial writable Lock (96 B <= 128 KiB / 8) while Draw 1 is in-flight!
    void* patchPtr1 = nullptr;
    require(dxmt9c_buffer_lock(managedVb, 0u, sizeof(PosColorVertex) * 3u, &patchPtr1, 0u) == 0 &&
                patchPtr1 != nullptr,
            "partial managed lock 1");
    require(
        managedVb->lockMode == dxmt9::d3d9::generated::ProviderBufferLockMode::ManagedPartialPatch,
        "Oracle C: small lock on busy 128 KiB MANAGED buffer MUST take partial GPU patch path");
    {
      const auto* rec = queue->pool().findBuffer(managedVb->obj->handle().value);
      require(rec != nullptr && rec->renameRing.size() == 1u,
              "Oracle C: partial GPU patch MUST NOT rotate/allocate a second 128 KiB backing");
    }
    // Verify D3D9 Read-Modify-Write: patchPtr1 must contain BLUE (0, 0, 1, 1) from active backing!
    auto* verts1 = static_cast<PosColorVertex*>(patchPtr1);
    require(
        verts1[0].r == 0.0f && verts1[0].g == 0.0f && verts1[0].b == 1.0f && verts1[0].a == 1.0f,
        "Oracle C: partial lock 1 RMW pre-copy must observe BLUE");
    // Modify ONLY R channel -> MAGENTA (1, 0, 1, 1)
    for (int i = 0; i < 3; ++i) {
      verts1[i].r = 1.0f;
    }
    require(dxmt9c_buffer_unlock(managedVb) == 0, "partial managed unlock 1");

    // Draw 2 (MAGENTA) in-flight right after Patch 1!
    {
      WireBuilder wb;
      buildDrawForVb(wb, managedVbId);
      submitChunk(wb, /*drain=*/false);
    }

    // Immediately do a back-to-back overlapping partial Lock BEFORE draining:
    // the bounded in-flight overlay MUST chain on ManagedPartialPatch with ZERO
    // drain (managedBufferBackingInPlace unchanged, renameRing.size() == 1)
    // and still observe MAGENTA (1, 0, 1, 1)!
    const auto statsBeforeChain = dxmt9::perf::readManagedBufferUploadStats();
    void* patchPtr2 = nullptr;
    require(dxmt9c_buffer_lock(managedVb, 0u, sizeof(PosColorVertex) * 3u, &patchPtr2, 0u) == 0 &&
                patchPtr2 != nullptr,
            "partial managed lock 2");
    require(
        managedVb->lockMode == dxmt9::d3d9::generated::ProviderBufferLockMode::ManagedPartialPatch,
        "Oracle C: overlapping lock 2 while Patch 1 is pending MUST chain on ManagedPartialPatch");
    {
      const auto statsAfterChain = dxmt9::perf::readManagedBufferUploadStats();
      require(statsAfterChain[2] == statsBeforeChain[2],
              "Oracle C: chained partial lock 2 must NOT drain to ActiveIdle in-place");
      const auto* rec = queue->pool().findBuffer(managedVb->obj->handle().value);
      require(rec != nullptr && rec->renameRing.size() == 1u,
              "Oracle C: chained partial lock 2 must NOT rotate/allocate a second 128 KiB backing");
    }
    auto* verts2 = static_cast<PosColorVertex*>(patchPtr2);
    require(
        verts2[0].r == 1.0f && verts2[0].g == 0.0f && verts2[0].b == 1.0f && verts2[0].a == 1.0f,
        "Oracle C: lock 2 after pending GPU patch MUST observe MAGENTA (not stale BLUE!)");
    // Modify ONLY G channel -> (1.0, 0.5, 1.0, 1.0)
    for (int i = 0; i < 3; ++i) {
      verts2[i].g = 0.5f;
    }
    require(dxmt9c_buffer_unlock(managedVb) == 0, "partial managed unlock 2");

    // Disjoint writable partial Lock at offset 4096 while patches are still pending:
    // must also chain on ManagedPartialPatch without draining and preserve 0x5A sentinel.
    void* patchPtr3 = nullptr;
    require(dxmt9c_buffer_lock(managedVb, 4096u, 64u, &patchPtr3, 0u) == 0 && patchPtr3 != nullptr,
            "disjoint partial managed lock 3");
    require(
        managedVb->lockMode == dxmt9::d3d9::generated::ProviderBufferLockMode::ManagedPartialPatch,
        "Oracle C: disjoint lock 3 while Patch 1/2 pending must stay on ManagedPartialPatch");
    for (int i = 0; i < 64; ++i) {
      require(static_cast<const std::uint8_t*>(patchPtr3)[i] == 0x5Au,
              "Oracle C: disjoint lock 3 must observe intact 0x5A sentinel");
    }
    require(dxmt9c_buffer_unlock(managedVb) == 0, "disjoint partial managed unlock 3");

    // Draw 3 submits Patch 2 + Patch 3 WITHOUT draining yet.
    {
      WireBuilder wb;
      buildDrawForVb(wb, managedVbId);
      submitChunk(wb, /*drain=*/false);
    }

    // Disjoint READONLY lock at offset 65536 while patches at [0..96)/[4096..4160) are pending:
    // must succeed without draining to ActiveIdle.
    void* roDisjointPtr = nullptr;
    require(dxmt9c_buffer_lock(managedVb, 65536u, 64u, &roDisjointPtr, 0x10u /*READONLY*/) == 0 &&
                roDisjointPtr != nullptr,
            "disjoint read-only sentinel check lock");
    for (int i = 0; i < 64; ++i) {
      require(static_cast<const std::uint8_t*>(roDisjointPtr)[i] == 0x5Au,
              "untouched MANAGED bytes must remain intact (0x5A)");
    }
    require(dxmt9c_buffer_unlock(managedVb) == 0, "disjoint read-only sentinel unlock");

    // Overlapping READONLY lock at offset 0 MUST drain and observe (1.0, 0.5, 1.0, 1.0).
    void* roOverlapPtr = nullptr;
    require(dxmt9c_buffer_lock(managedVb, 0u, sizeof(PosColorVertex) * 3u, &roOverlapPtr,
                               0x10u /*READONLY*/) == 0 &&
                roOverlapPtr != nullptr,
            "overlapping read-only coherence lock");
    const auto* roVerts = static_cast<const PosColorVertex*>(roOverlapPtr);
    require(roVerts[0].r == 1.0f && roVerts[0].g == 0.5f && roVerts[0].b == 1.0f &&
                roVerts[0].a == 1.0f,
            "Oracle C: overlapping READONLY lock must drain and see (1.0, 0.5, 1.0, 1.0)");
    require(dxmt9c_buffer_unlock(managedVb) == 0, "overlapping read-only unlock");

    // Verify GPU readback matches (R=255, G=128, B=255, A=255).
    const auto bgra = readPixel00();
    require(bgra[0] == 255 && std::abs(int(bgra[1]) - 128) <= 1 && bgra[2] == 255 && bgra[3] == 255,
            "Oracle C: GPU readback after chained partial GPU patches must be (R=255, G=128, "
            "B=255, A=255)");

    // Option 3 counter check: a 96-byte partial patch at offset 65536 must
    // charge exactly 96 bytes (not 65632!).
    {
      const bool hadPerf = dxmt9::perf::enabled();
      if (hadPerf) {
        const auto beforeUp = dxmt9::perf::readManagedBufferUploadStats();
        std::array<std::uint8_t, 96u> tailPatch{};
        tailPatch.fill(0x77u);
        require(queue->patchManagedBufferRangeGpu(managedVb->obj->handle(), 65536u, tailPatch),
                "Option 3 tail patch");
        const auto afterUp = dxmt9::perf::readManagedBufferUploadStats();
        require(
            afterUp[1] - beforeUp[1] == 96u,
            "Option 3: managed_buffer_upload_bytes must count slice length (96), not end offset");
        require(queue->drainDirectEncodeQueue(), "drain tail patch");
      }
    }

    dxmt9c_buffer_release(managedVb);
  }
  std::printf("  [PASS] Oracle C: 128 KiB MANAGED small partial-lock GPU patch + RMW coherence\n");

  // --- Oracle C2: SharedCommandRing-ordered MANAGED partial patches (no lock-time ingest wait) ---
  {
    require(dev->sharedCommandRing != nullptr && dev->sharedCommandRing->header != nullptr &&
                dev->sharedCommandRing->data != nullptr,
            "Oracle C2: sharedCommandRing available");
    auto* orderedVb = dxmt9c_device_create_vertex_buffer_shared(dev, 131072u, 0u, 0u,
                                                                1u /*MANAGED*/, nullptr, nullptr);
    require(orderedVb != nullptr, "Oracle C2: create 128 KiB MANAGED VB");
    D9CWireObjectIdentity orderedVbId{};
    require(dxmt9c_buffer_get_wire_identity(orderedVb, &orderedVbId) == 0, "Oracle C2: vb id");
    void* initPtr = nullptr;
    require(dxmt9c_buffer_lock(orderedVb, 0u, 131072u, &initPtr, 0u) == 0 && initPtr != nullptr,
            "Oracle C2: initial full lock");
    std::memset(initPtr, 0x5A, 131072u);
    const auto redTri = makeTri(1.0f, 0.0f, 0.0f, 1.0f);
    std::memcpy(initPtr, redTri.data(), sizeof(redTri));
    require(dxmt9c_buffer_unlock(orderedVb) == 0, "Oracle C2: initial full unlock");
    require(drainDirectQueue(dev, "oracle-c2-init"), "Oracle C2: drain init");

    // Defense-in-depth: forceBusy=true must reject DirectMap even on an idle buffer.
    {
      DirectManagedUmaLockResult fbRes{};
      const bool fbOk = queue->pool().acquireDirectManagedUmaLock(
          queue->device(), orderedVb->obj->handle().value, 0u, 65536u, false,
          queue->completedSeqIdAcquire(), fbRes, /*forceBusy=*/true, {});
      require(!fbOk && fbRes.needsPendingPatchDrain,
              "Oracle C2: forceBusy=true must reject DirectMap and request drain");
    }

    D9CSurface* rt1 =
        dxmt9c_device_create_render_target(dev, 16u, 16u, 21u, 0u, 0u, 1u, nullptr, nullptr);
    D9CSurface* rt2 =
        dxmt9c_device_create_render_target(dev, 16u, 16u, 21u, 0u, 0u, 1u, nullptr, nullptr);
    D9CSurface* rt3 =
        dxmt9c_device_create_render_target(dev, 16u, 16u, 21u, 0u, 0u, 1u, nullptr, nullptr);
    require(rt1 && rt2 && rt3, "Oracle C2: RTs created");
    D9CWireObjectIdentity rt1Id{}, rt2Id{}, rt3Id{};
    require(dxmt9c_surface_get_wire_identity(rt1, &rt1Id) == 0 &&
                dxmt9c_surface_get_wire_identity(rt2, &rt2Id) == 0 &&
                dxmt9c_surface_get_wire_identity(rt3, &rt3Id) == 0,
            "Oracle C2: RT ids");

    auto& cmdRing = *dev->sharedCommandRing;
    auto* cmdHdr = cmdRing.header;
    auto* encQ = dev->coreDev->upperDevice()->directEncodeQueue();
    require(encQ != nullptr, "Oracle C2: encode queue available");
    auto publishDrawToRt = [&](D9CWireObjectIdentity targetId) -> std::uint64_t {
      WireBuilder wb;
      const unsigned hRt = wb.addHandle(targetId);
      const unsigned hVb = wb.addHandle(orderedVbId);
      const unsigned hVd = wb.addHandle(vdId);
      const unsigned hVs = wb.addHandle(vsId);
      const unsigned hPs = wb.addHandle(psId);
      const std::array<D9CCommandChunkWireRenderState, 2> rs = {{
          {7u /*ZENABLE*/, 0u},
          {22u /*CULLMODE*/, 1u /*NONE*/},
      }};
      const std::array<D9CCommandChunkWireShaderBinding, 2> sh = {{
          {0u, 1u, hVs, 0u},
          {1u, 1u, hPs, 0u},
      }};
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      std::vector<SectionSpec> secs;
      secs.push_back(
          makeArraySec<D9CCommandChunkWireRenderState>(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, rs));
      secs.push_back(makeSec(
          D9C_COMMAND_CHUNK_SECTION_STREAM,
          D9CCommandChunkWireStreamBinding{0u, 1u, hVb, 0u, sizeof(PosColorVertex), 1u, 0u}));
      secs.push_back(
          makeArraySec<D9CCommandChunkWireShaderBinding>(D9C_COMMAND_CHUNK_SECTION_SHADER, sh));
      secs.push_back(makeSec(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
                             D9CCommandChunkWireVertexInput{1u, 1u, 0u, hVd}));
      secs.push_back(makeSec(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
                             D9CCommandChunkWireRenderTargetBinding{0u, 1u, hRt, 0u}));
      secs.push_back(
          makeSec(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, D9CViewport{0u, 0u, 16u, 16u, 0.0f, 1.0f}));
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, packDrawRecord(dh, std::move(secs)));
      const auto blob = wb.finalize();
      const std::uint64_t seq = __atomic_load_n(&cmdHdr->producerSeq, __ATOMIC_ACQUIRE) + 1u;
      const std::uint32_t slotIdx = static_cast<std::uint32_t>((seq - 1u) % cmdRing.slotCount);
      std::memcpy(cmdRing.data + static_cast<std::size_t>(slotIdx) * cmdRing.slotCapacity,
                  blob.data(), blob.size());
      auto& meta = cmdHdr->slots[slotIdx];
      meta.byteSize = static_cast<std::uint32_t>(blob.size());
      meta.recordCount = static_cast<std::uint32_t>(wb.records.size());
      meta.handleCount = static_cast<std::uint32_t>(wb.handles.size());
      meta.seqToken = seq;
      meta.flags = 0u;
      meta.producerIdentity = {};
      __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
      __atomic_store_n(&cmdHdr->producerSeq, seq, __ATOMIC_SEQ_CST);
      return seq;
    };
    auto readSurface00 = [&](D9CSurface* s) -> std::array<std::uint8_t, 4> {
      dxmt9::core::ReadbackPixels px{};
      require(dev->coreDev->upperDevice()->readbackSurface({.source = s->obj->handle()}, px),
              "Oracle C2: readbackSurface");
      std::array<std::uint8_t, 4> bgra{};
      std::memcpy(bgra.data(), px.bytes.data(), 4u);
      return bgra;
    };

    const std::uint64_t baseCons = __atomic_load_n(&cmdHdr->consumerSeq, __ATOMIC_ACQUIRE);
    encQ->clearSharedCommandIngestCallback();

    // Chunk 1 expects RED (before Patch 1).
    const std::uint64_t seq1 = publishDrawToRt(rt1Id);

    // Partial Lock+Unlock 1 (MAGENTA) while Chunk 1 is un-ingested: must NOT wait for ingestion.
    void* p1 = nullptr;
    require(dxmt9c_buffer_lock(orderedVb, 0u, sizeof(PosColorVertex) * 3u, &p1, 0u) == 0 &&
                p1 != nullptr,
            "Oracle C2: lock 1");
    require(
        orderedVb->lockMode == dxmt9::d3d9::generated::ProviderBufferLockMode::ManagedPartialPatch,
        "Oracle C2: lock 1 must use ManagedPartialPatch");
    const auto magentaTri = makeTri(1.0f, 0.0f, 1.0f, 1.0f);
    std::memcpy(p1, magentaTri.data(), sizeof(magentaTri));
    require(dxmt9c_buffer_unlock(orderedVb) == 0, "Oracle C2: unlock 1");
    require(__atomic_load_n(&cmdHdr->consumerSeq, __ATOMIC_ACQUIRE) == baseCons,
            "Oracle C2: lock/unlock 1 must NOT ingest Chunk 1");
    require(orderedVb->managedDirtyAfterProducerSeq == seq1,
            "Oracle C2: lock 1 must stamp afterProducerSeq == seq1");

    // Chunk 2 expects MAGENTA (after Patch 1, before Patch 2).
    const std::uint64_t seq2 = publishDrawToRt(rt2Id);

    // Overlapping Lock+Unlock 2 while Chunk 1 & 2 are still un-ingested:
    // must seal Patch 1 at seq1, seed MAGENTA from Patch 1's ordered payload,
    // modify G -> 0.5, and stamp Patch 2 at seq2 with zero ring ingest wait.
    void* p2 = nullptr;
    require(dxmt9c_buffer_lock(orderedVb, 0u, sizeof(PosColorVertex) * 3u, &p2, 0u) == 0 &&
                p2 != nullptr,
            "Oracle C2: lock 2");
    require(
        orderedVb->lockMode == dxmt9::d3d9::generated::ProviderBufferLockMode::ManagedPartialPatch,
        "Oracle C2: lock 2 must use ManagedPartialPatch");
    auto* v2 = static_cast<PosColorVertex*>(p2);
    require(v2[0].r == 1.0f && v2[0].g == 0.0f && v2[0].b == 1.0f && v2[0].a == 1.0f,
            "Oracle C2: lock 2 must RMW-seed MAGENTA from Patch 1 ordered payload");
    for (int i = 0; i < 3; ++i) {
      v2[i].g = 0.5f;
    }
    require(dxmt9c_buffer_unlock(orderedVb) == 0, "Oracle C2: unlock 2");
    require(__atomic_load_n(&cmdHdr->consumerSeq, __ATOMIC_ACQUIRE) == baseCons,
            "Oracle C2: lock/unlock 2 must NOT ingest Chunks 1/2");
    require(orderedVb->managedDirtyAfterProducerSeq == seq2,
            "Oracle C2: lock 2 must stamp afterProducerSeq == seq2");

    // Chunk 3 expects (1.0, 0.5, 1.0, 1.0) (after Patch 2).
    (void)publishDrawToRt(rt3Id);

    // Re-enable worker ingestion and drain all 3 chunks + ordered patches.
    encQ->setSharedCommandIngestCallback(&dxmt9::d3d9::ingestSharedCommandRingFromWorker, dev,
                                         cmdHdr);
    require(dxmt9::d3d9::waitForSharedCommandRingIngested(dev) == 0,
            "Oracle C2: wait for worker ingestion");
    require(drainDirectQueue(dev, "oracle-c2-final"), "Oracle C2: final drain");
    dev->coreDev->upperDevice()->flush();

    const auto c1 = readSurface00(rt1);
    const auto c2 = readSurface00(rt2);
    const auto c3 = readSurface00(rt3);
    require(c1[0] == 0 && c1[1] == 0 && c1[2] == 255 && c1[3] == 255,
            "Oracle C2: rt1 must be RED (Patch 1 must NOT overtake Chunk 1)");
    require(c2[0] == 255 && c2[1] == 0 && c2[2] == 255 && c2[3] == 255,
            "Oracle C2: rt2 must be MAGENTA (Patch 1 before Chunk 2, Patch 2 after Chunk 2)");
    require(c3[0] == 255 && std::abs(int(c3[1]) - 128) <= 1 && c3[2] == 255 && c3[3] == 255,
            "Oracle C2: rt3 must be (255, 128, 255, 255) (Patch 2 before Chunk 3)");

    dxmt9c_surface_release(rt3);
    dxmt9c_surface_release(rt2);
    dxmt9c_surface_release(rt1);
    dxmt9c_buffer_release(orderedVb);
  }
  std::printf(
      "  [PASS] Oracle C2: SharedCommandRing-ordered MANAGED partial patches (no ingest wait)\n");

  // --- Oracle D: Monotonic ReplayWaterline protects live-replay backing & destroy reclaim ---
  {
    D9CBuffer* tempVb = dxmt9c_device_create_vertex_buffer_shared(
        dev, 8192u, 0x208u /*DYNAMIC|WRITEONLY*/, 0u, 0u /*DEFAULT*/, nullptr, nullptr);
    require(tempVb != nullptr, "temp dynamic VB created");
    const auto h = tempVb->obj->handle();

    // 1. Capture binding under an active ReplayTokenGuard (simulating an enqueued chunk).
    auto replayGuard = queue->pool().beginReplayToken();
    const auto snap = queue->pool().captureChunkBufferBinding(h, replayGuard.token());
    require(snap.snapshot.metalHandle != 0u, "captured buffer binding must have valid handle");
    {
      const auto* rec = queue->pool().findBuffer(h.value);
      require(rec != nullptr && rec->lastReplaySeq.load() == replayGuard.token(),
              "Oracle D: capture must stamp BufferRecord::lastReplaySeq");
      require(rec->renameRing[rec->renameActiveIndex].replayResident(
                  queue->pool().replayCompletedWaterline()),
              "Oracle D: active backing must report replayResident while token is live");
    }

    // 2. DISCARD while replay token is live (even with GPU completedSeqId == UINT64_MAX) MUST rotate,
    //    NEVER reuse the replay-resident slot!
    const std::uint64_t completedBefore = queue->completedSeqIdAcquire();
    void* rotatedPtr = queue->pool().finalizeBufferMap(
        queue->device(), h, dxmt9::core::UsageDiscard, completedBefore + 1000u);
    require(rotatedPtr != nullptr, "Oracle D: DISCARD during active replay must succeed");
    {
      const auto* rec = queue->pool().findBuffer(h.value);
      require(rec != nullptr && rec->renameRing.size() == 2u && rec->renameActiveIndex == 1u,
              "Oracle D: DISCARD during live replay token MUST rotate away from slot 0");
    }

    // 3. Destroy buffer while replay token is STILL live: HandleArena MUST defer reclaim!
    dxmt9c_buffer_release(tempVb);
    queue->pool().reclaimCompleted(completedBefore + 1000u);
    require(queue->pool().findBuffer(h.value) != nullptr,
            "Oracle D: destroyed buffer MUST stay alive while ReplayTokenGuard is active");

    // 4. Release replay token -> next reclaimCompleted frees the destroyed record cleanly!
    replayGuard.release();
    queue->pool().reclaimCompleted(completedBefore + 1000u);
    require(queue->pool().findBuffer(h.value) == nullptr,
            "Oracle D: destroyed buffer must be reclaimed once replay waterline passes its token");
  }
  std::printf(
      "  [PASS] Oracle D: monotonic ReplayWaterline (zero shared_ptr) protects rotate + destroy\n");

  dxmt9c_buffer_release(packedVb);
  dxmt9c_shader_release(ps);
  dxmt9c_shader_release(vs);
  dxmt9c_vdecl_release(vdecl);
  dxmt9c_surface_release(rt);
  dxmt9c_device_release(dev);
  dxmt9c_factory_release(fac);
}

}  // namespace

int main() {
  @autoreleasepool {
    testPureProperties();
    testLiveMetal4Oracles();
  }
  std::printf("ALL packed_ring_trim_upload_cursor_prop_spec PASSED\n");
  return 0;
}
