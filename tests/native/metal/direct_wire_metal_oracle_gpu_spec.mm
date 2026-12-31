#include "provider/ingress/device_c_direct_queue.hpp"
// Standalone DirectWire Metal oracle: canonical V2 records, deterministic
// expected pixels and GPU queries. Hashes are diagnostic provenance only.
#import <Metal/Metal.h>
#include <mach/mach.h>

#include "provider/wire/device_c_common.hpp"
#include "provider/wire/device_c_chunk_validate.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "wire/d3d9_shared_ring_abi.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/state/dxmt9_direct_draw_variant.hpp"
#include "metal/tbdr/dxmt9_tbdr_barrier_tracker.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "perf/dxmt9_perf_counters.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace dxmt9::direct_wire {
std::array<std::uint64_t, 2> directWireUniformUploadBytesForTest() noexcept;
std::array<std::uint64_t, 6> directWireCommandStreamStatsForTest() noexcept;
std::array<std::uint64_t, 3> directWireRenderPassAndGpuStatsForTest() noexcept;
bool directWireVerifyDirectPsoKeyParityForTest() noexcept;
}  // namespace dxmt9::direct_wire

namespace {
using namespace dxmt9;
constexpr unsigned kSize = 16;
constexpr unsigned kNull = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
void check(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
D9CWireHandle address(const void* p) {
  const auto value = reinterpret_cast<std::uintptr_t>(p);
  return {static_cast<unsigned>(value), static_cast<unsigned>(value >> 32)};
}
template <typename T>
void append(std::vector<std::byte>& bytes, const T& value) {
  const auto old = bytes.size();
  bytes.resize(old + sizeof(value));
  std::memcpy(bytes.data() + old, &value, sizeof(value));
}
struct Section {
  unsigned short kind;
  unsigned short elementSize;
  unsigned count;
  std::vector<std::byte> bytes;
};
template <typename T>
Section section(unsigned short kind, const T& value) {
  Section result{kind, sizeof(T), 1, {}};
  append(result.bytes, value);
  return result;
}
template <typename T, std::size_t N>
Section arraySection(unsigned short kind, const std::array<T, N>& value) {
  Section result{kind, sizeof(T), N, {}};
  append(result.bytes, value);
  return result;
}
std::vector<std::byte> state(D9CCommandChunkWireDrawHeader header, std::vector<Section> sections) {
  std::sort(sections.begin(), sections.end(),
            [](const Section& a, const Section& b) { return a.kind < b.kind; });
  header.sectionCount = sections.size();
  header.sectionTableOffset = sizeof(header);
  header.sectionPayloadOffset =
      sizeof(header) + sections.size() * sizeof(D9CCommandChunkWireSectionDesc);
  std::vector<std::byte> result(header.sectionPayloadOffset);
  std::memcpy(result.data(), &header, sizeof(header));
  for (std::size_t i = 0; i < sections.size(); ++i) {
    const auto& s = sections[i];
    result.resize((result.size() + 3) & ~std::size_t{3});
    const D9CCommandChunkWireSectionDesc desc{s.kind, s.elementSize, s.count,
                                              static_cast<unsigned>(result.size()),
                                              static_cast<unsigned>(s.bytes.size())};
    std::memcpy(result.data() + sizeof(header) + i * sizeof(desc), &desc, sizeof(desc));
    result.insert(result.end(), s.bytes.begin(), s.bytes.end());
  }
  return result;
}
struct Wire {
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<D9CCommandChunkWireHandleEntry> handles;
  std::vector<std::byte> payload;
  unsigned handle(const D9CWireObjectIdentity& id) {
    handles.push_back({id.kind, id.generation, id.objectId});
    return handles.size() - 1;
  }
  void record(unsigned type, const std::vector<std::byte>& bytes) {
    payload.resize((payload.size() + 3) & ~std::size_t{3});
    const unsigned first =
        records.empty() ? 0 : records.back().firstHandle + records.back().handleCount;
    records.push_back({type, 0, static_cast<unsigned>(payload.size()),
                       static_cast<unsigned>(bytes.size()), first,
                       static_cast<unsigned>(handles.size()) - first, 0, 0});
    payload.insert(payload.end(), bytes.begin(), bytes.end());
  }
  template <typename T>
  void record(unsigned type, const T& value) {
    std::vector<std::byte> bytes;
    append(bytes, value);
    record(type, bytes);
  }
  D9CCommandChunkWireHeader header() const {
    return {2,
            48,
            32,
            16,
            48,
            static_cast<unsigned>(records.size()),
            static_cast<unsigned>(48 + records.size() * sizeof(records[0])),
            static_cast<unsigned>(handles.size()),
            static_cast<unsigned>(48 + records.size() * sizeof(records[0]) +
                                  handles.size() * sizeof(handles[0])),
            static_cast<unsigned>(payload.size()),
            0,
            0};
  }
  std::vector<std::byte> blob() const {
    const auto h = header();
    std::vector<std::byte> bytes;
    append(bytes, h);
    for (const auto& r : records)
      append(bytes, r);
    for (const auto& entry : handles)
      append(bytes, entry);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    return bytes;
  }
};
struct Vertex {
  float x, y, z, rhw;
  unsigned color;
};
struct Fixture {
  D9CFactory* factory = nullptr;
  D9CDevice* device = nullptr;
  D9CSurface* target = nullptr;
  D9CSurface* depth = nullptr;
  D9CBuffer* vb = nullptr;
  D9CBuffer* ib16 = nullptr;
  D9CBuffer* ib32 = nullptr;
  D9CQuery* event = nullptr;
  D9CQuery* occlusion = nullptr;
  explicit Fixture(unsigned depthFormat = 75u) {
    factory = dxmt9c_factory_create();
    check(factory, "factory");
    D9CPresentParams params{};
    params.backBufferWidth = kSize;
    params.backBufferHeight = kSize;
    params.backBufferFormat = 21;
    params.backBufferCount = 1;
    params.swapEffect = 1;
    params.windowed = 1;
    params.presentationInterval = 0x80000000u;
    device = ([&]() -> D9CDevice* {
      D9CDevice* _dev = nullptr;
      return dxmt9c_factory_create_device2(factory, 0, &params, 0, nullptr, 1u, &_dev) == 0
                 ? _dev
                 : nullptr;
    }());
    check(device && device->directWireEnabled, "device lane selected explicitly");
    check(upper() != nullptr, "DirectWire sole architecture");
    target = dxmt9c_device_get_render_target(device, 0, nullptr);
    depth = dxmt9c_device_create_depth_stencil(device, kSize, kSize, depthFormat, 0, 0, 0, nullptr,
                                               nullptr);
    vb = dxmt9c_device_create_vertex_buffer_shared(device, 4 * sizeof(Vertex), 0, 0x44, 0, nullptr,
                                                   nullptr);
    ib16 = dxmt9c_device_create_index_buffer_shared(device, 12, 0, 101, 0, nullptr, nullptr);
    ib32 = dxmt9c_device_create_index_buffer_shared(device, 24, 0, 102, 0, nullptr, nullptr);
    event = dxmt9c_device_create_query(device, 8, nullptr, nullptr);
    occlusion = dxmt9c_device_create_query(device, 9, nullptr, nullptr);
    check(target && depth && vb && ib16 && ib32 && event && occlusion, "fixture resources");
    const std::array<unsigned short, 6> small{0, 1, 2, 2, 1, 3};
    const std::array<unsigned, 6> large{0, 1, 2, 2, 1, 3};
    upload(ib16, small);
    upload(ib32, large);
    upload(vb, vertices(0xff336699));
  }
  static std::array<Vertex, 4> vertices(unsigned color) {
    return {{{-1, -1, .5f, 1, color},
             {33, -1, .5f, 1, color},
             {-1, 33, .5f, 1, color},
             {33, 33, .5f, 1, color}}};
  }
  template <typename T>
  static void upload(D9CBuffer* b, const T& data) {
    void* p = nullptr;
    check(dxmt9c_buffer_lock(b, 0, sizeof(data), &p, 0) == 0 && p, "buffer lock");
    std::memcpy(p, &data, sizeof(data));
    check(dxmt9c_buffer_unlock(b) == 0, "buffer unlock");
  }
  Device* upper() { return device->dev().upperDevice().get(); }
  void commitAsync(const Wire& wire, bool /*segmented*/ = false) {
    const auto bytes = wire.blob();
    const auto valid =
        d3d9::validateCommandChunk(bytes, {D9C_COMMAND_CHUNK_VERSION,
                                           static_cast<unsigned>(wire.records.size()),
                                           static_cast<unsigned>(wire.handles.size()),
                                           {}});
    if (!valid.valid())
      std::fprintf(stderr, "validation=%u record=%u section=%u\n", unsigned(valid.status),
                   valid.failedRecordIndex, valid.failedSectionIndex);
    check(valid.valid(), "V2 admitted input");
    D9CCommandChunk chunk{};
    chunk.version = D9C_COMMAND_CHUNK_VERSION;
    chunk.recordCount = wire.records.size();
    chunk.handleCount = wire.handles.size();
    chunk.recordBytes = bytes.size();
    chunk.records = address(bytes.data());
    const int result = dxmt9c_device_commit_chunk(device, &chunk);
    check(result == 0, "commit canonical input");
  }
  void submit(const Wire& wire, bool segmented = false) {
    commitAsync(wire, segmented);
    check(d3d9::drainDirectQueue(device, "same-input-metal-oracle"), "FIFO drain");
    upper()->flush();
    if (device->directWireEnabled) {
      check(upper()->directEncodeQueue()->progress().completedSeqId > 0,
            "direct GPU completion progress proof");
    }
  }
  std::vector<unsigned char> pixels() {
    core::ReadbackPixels result;
    check(upper()->readbackSurface({.source = target->obj->handle()}, result), "Metal readback");
    check(result.pitch >= kSize * 4 && result.bytes.size() >= result.pitch * kSize,
          "bounded readback");
    std::vector<unsigned char> bytes(kSize * kSize * 4);
    for (unsigned y = 0; y < kSize; ++y)
      std::memcpy(bytes.data() + y * kSize * 4, result.bytes.data() + y * result.pitch, kSize * 4);
    return bytes;
  }
  ~Fixture() {
    dxmt9c_query_release(occlusion);
    dxmt9c_query_release(event);
    dxmt9c_buffer_release(ib32);
    dxmt9c_buffer_release(ib16);
    dxmt9c_buffer_release(vb);
    dxmt9c_surface_release(depth);
    dxmt9c_surface_release(target);
    dxmt9c_device_release(device);
    dxmt9c_factory_release(factory);
  }
};
void bind(Wire& w, Fixture& f) {
  const auto rt = w.handle(f.target->wireIdentity);
  w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rt, 0}),
                          section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                          arraySection(1,
                                       std::array<D9CCommandChunkWireRenderState, 4>{
                                           {{22, 1}, {137, 0}, {7, 0}, {174, 0}}}),
                          section(2, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}),
                          arraySection(13,
                                       std::array<D9CDrawPacketTextureStageState, 4>{
                                           {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
                          arraySection(4,
                                       std::array<D9CCommandChunkWireShaderBinding, 2>{
                                           {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                          section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull})}));
}
void clear(Wire& w, unsigned flags, unsigned color, float z = 1, unsigned stencil = 0,
           bool partial = false) {
  std::vector<std::byte> bytes;
  append(bytes, D9CCommandChunkWireClear{flags, color, z, stencil, partial ? 1u : 0u,
                                         sizeof(D9CCommandChunkWireClear)});
  if (partial) append(bytes, D9CRect{4, 4, 12, 12});
  w.record(20, bytes);
}
void draw(Wire& w, Fixture& f, unsigned opcode = 3, unsigned color = 0xff336699, bool fan = false,
          bool wide = false) {
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = fan ? 6 : 4;
  h.primitiveCount = 1;
  std::vector<Section> sections;
  if (opcode == 1 || opcode == 2) {
    const auto vb = w.handle(f.vb->wireIdentity);
    sections.push_back(
        section(3, D9CCommandChunkWireStreamBinding{0, 1, vb, 0, sizeof(Vertex), 1, 0}));
  } else {
    h.stride = sizeof(Vertex);
    const auto vertices = Fixture::vertices(color);
    sections.push_back(
        arraySection(25, std::array<Vertex, 3>{vertices[0], vertices[1], vertices[2]}));
    // UP data is a byte array, not a vertex-element section.
    sections.back().elementSize = 1;
    sections.back().count = sections.back().bytes.size();
  }
  if (opcode == 2 || opcode == 4) {
    h.numVertices = opcode == 4 ? 3 : 4;
    if (opcode == 2) {
      const auto ib = w.handle((wide ? f.ib32 : f.ib16)->wireIdentity);
      sections.push_back(section(6, D9CCommandChunkWireIndexBinding{1, ib}));
    } else {
      h.indexFormat = wide ? 102 : 101;
      if (wide)
        sections.push_back(arraySection(24, std::array<unsigned, 3>{0, 1, 2}));
      else
        sections.push_back(arraySection(24, std::array<unsigned short, 3>{0, 1, 2}));
      sections.back().elementSize = 1;
      sections.back().count = sections.back().bytes.size();
    }
  }
  w.record(opcode, state(h, std::move(sections)));
}
std::uint64_t hash(std::span<const unsigned char> bytes) {
  std::uint64_t h = 14695981039346656037ull;
  for (auto b : bytes) {
    h ^= b;
    h *= 1099511628211ull;
  }
  return h;
}
unsigned scenarios = 0;
std::vector<unsigned char> verify(const char* name, Fixture& direct, const Wire& wire,
                                  bool segmented = false) {
  direct.submit(wire, segmented);
  const auto pixels = direct.pixels();
  check(pixels.size() == kSize * kSize * 4, "complete active pixel rows");
  ++scenarios;
  std::printf("PASS: %s directHash=%016llx completedSeq=%llu\n", name,
              static_cast<unsigned long long>(hash(pixels)),
              static_cast<unsigned long long>(
                  direct.upper()->directEncodeQueue()->progress().completedSeqId));
  return pixels;
}
void pixel(const std::vector<unsigned char>& bytes, unsigned x, unsigned y, unsigned color) {
  const auto i = (y * kSize + x) * 4;
  const unsigned got = unsigned(bytes[i]) | (unsigned(bytes[i + 1]) << 8) |
                       (unsigned(bytes[i + 2]) << 16) | (unsigned(bytes[i + 3]) << 24);
  if (got != color) {
    std::fprintf(stderr, "pixel(%u,%u) got=0x%08x expected=0x%08x\n", x, y, got, color);
  }
  check(got == color, "deterministic expected BGRA pixel");
}

void packedSlabFanOffsetOracle() {
  Fixture f;
  auto* ib =
      dxmt9c_device_create_index_buffer_shared(f.device, 512u, 0x208u, 101u, 0, nullptr, nullptr);
  check(ib != nullptr, "packed dynamic fan IB");
  D9CBufferDirectRingDesc ring{};
  check(dxmt9c_buffer_try_enable_direct_ring(ib, &ring) == 0 && ring.slabCount >= 3u &&
            ring.slabSize == 512u && ring.slabAddrs[1] - ring.slabAddrs[0] == 512u,
        "packed direct ring exposes adjacent 512-byte slabs");

  auto triangle = Fixture::vertices(0xff336699u);
  triangle[1].x = 17;
  triangle[2].y = 17;
  Fixture::upload(f.vb, triangle);
  const std::array<unsigned short, 4> selectedSlabIndices{3u, 0u, 1u, 2u};
  std::memcpy(reinterpret_cast<void*>(ring.slabAddrs[1]), selectedSlabIndices.data(),
              sizeof(selectedSlabIndices));
  std::array<unsigned short, 256> adjacentSlabIndices{};
  adjacentSlabIndices.fill(3u);
  std::memcpy(reinterpret_cast<void*>(ring.slabAddrs[2]), adjacentSlabIndices.data(),
              sizeof(adjacentSlabIndices));

  Wire w;
  bind(w, f);
  clear(w, 1u, 0xff000000u);
  struct SwitchSlabRecord {
    D9CCommandRecordCommitSharedUploadRanges header{1u, 0u, 0u};
    D9CBufferRangeUpload range{};
  } switchSlab;
  D9CBufferRangeUpload& range = switchSlab.range;
  range.objectId = ib->wireIdentity.objectId;
  range.generation = ib->wireIdentity.generation;
  range.srcOffset = 1u;
  range.flags = D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH;
  w.record(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, switchSlab);

  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = 6u;
  h.primitiveCount = 1u;
  h.startIndex = 1u;
  h.numVertices = 4u;
  const auto vb = w.handle(f.vb->wireIdentity);
  const auto idx = w.handle(ib->wireIdentity);
  w.record(2, state(h, {section(3, D9CCommandChunkWireStreamBinding{0u, 1u, vb, 0u, sizeof(Vertex),
                                                                    1u, 0u}),
                        section(6, D9CCommandChunkWireIndexBinding{1u, idx})}));
  const auto pixels = verify("packed-slab-fan-start-index", f, w);
  pixel(pixels, 2u, 2u, 0xff336699u);
  pixel(pixels, 14u, 14u, 0xff000000u);
  dxmt9c_buffer_release(ib);
}

void directRingMappingOracle() {
  Fixture f;
  auto& queue = f.upper()->queue();
  auto& pool = queue.pool();
  // Exercise both kinds of candidates through the production transaction.
  struct Probe final : resources::DirectRingMapper {
    CommandQueue* queue = nullptr;
    core::BufferHandle buffer{};
    unsigned expectedSize = 0u;
    bool mutate = false;
    bool reached = false;
    bool changed = false;
    bool prepare(std::span<void* const> slots, std::uint32_t size) noexcept override {
      reached = slots.size() == 2u && slots[0] && slots[1] && slots[0] != slots[1] &&
                size == expectedSize;
      if (!mutate || !reached) return false;
      // This call also checks that the mapper does not run under the arena lock.
      const std::uint8_t byte = 0xb7u;
      changed = queue->pool().uploadBufferDataRange(queue->device(), buffer.value, 0u, &byte, 1u,
                                                    queue->completedSeqIdAcquire());
      return true;
    }
  };
  for (unsigned size : {60u, 4097u, 16384u, 16385u}) {
    auto* vb =
        dxmt9c_device_create_vertex_buffer_shared(f.device, size, 0x208, 0x44, 0, nullptr, nullptr);
    check(vb != nullptr, "dynamic mapping candidate");
    const auto handle = vb->obj->handle();
    const auto original = pool.captureChunkBufferBinding(handle).snapshot;
    check(original.valid(), "original before mapping");
    for (const bool mutate : {false, true}) {
      Probe probe;
      probe.queue = &queue;
      probe.buffer = handle;
      probe.expectedSize = size;
      probe.mutate = mutate;
      check(!f.upper()->enableDirectDynamicBufferRing(handle, 2u, probe) && probe.reached &&
                probe.changed == mutate,
            "mapping failure and changed revision reject a private candidate");
      const auto* rec = pool.findBuffer(handle.value);
      check(rec && rec->buffer.handle == original.metalHandle && rec->renameRing.size() == 1u &&
                rec->directRingSlabCount == 0u && !rec->directRingPackedPage,
            "rejected mapping leaves the original backing usable");
    }
    auto guard = pool.beginReplayToken();
    const auto captured = pool.captureChunkBufferBinding(handle, guard.token()).snapshot;
    D9CBufferDirectRingDesc desc{};
    check(dxmt9c_buffer_try_enable_direct_ring(vb, &desc) == 0 &&
              desc.slabCount == resources::preferredDirectRingSlabs(size) &&
              desc.slabSize == size && *reinterpret_cast<std::uint8_t*>(desc.slabAddrs[0]) == 0xb7u,
          "retry uses a fresh plan and preserves the latest write");
    const auto* rec = pool.findBuffer(handle.value);
    const auto oldIndex = size <= 16384u ? desc.slabCount : 0u;
    check(rec && rec->renameRing.size() > oldIndex &&
              rec->renameRing[oldIndex].buffer.handle == captured.metalHandle,
          "outstanding snapshot remains stampable across mapping");
    const auto seq = queue.completedSeqIdAcquire() + 32u;
    pool.markBufferSnapshotUse(handle, captured, seq);
    guard.release();
    check(rec->renameRing[oldIndex].lastUsedSeqId.load() == seq,
          "late stamp protects the captured identity after replay release");
    // The PE owns every direct slot and any captured tail is still GPU-busy.
    // A nil device deterministically fails the fresh DISCARD allocation.
    const auto active = rec->buffer.handle;
    const auto index = rec->renameActiveIndex;
    const auto entries = rec->renameRing.size();
    const auto revision = rec->contentRevision.load();
    check(pool.finalizeBufferMap({}, handle, core::UsageDiscard, seq - 1u) == nullptr &&
              rec->buffer.handle == active && rec->renameActiveIndex == index &&
              rec->renameRing.size() == entries && rec->contentRevision.load() == revision &&
              *static_cast<const std::uint8_t*>(rec->contents) == 0xb7u,
          "failed overflow keeps the current slab and bytes intact");
    dxmt9c_buffer_release(vb);
    pool.reclaimCompleted(seq - 1u);
    check(pool.findBuffer(handle.value) != nullptr, "old GPU use still owns the buffer");
    pool.reclaimCompleted(seq);
    check(pool.findBuffer(handle.value) == nullptr, "last GPU use permits reclamation");
  }
  // Post-warmup upgrade: dynamic buffers rotated by an initial DISCARD (e.g.
  // after PE's 1-shot warmup deferral, possibly heap-backed with renameRing >= 2)
  // must still upgrade to DirectRing while preserving Lock #1 bytes and
  // keeping captured prior rename slots stampable outside the PE prefix.
  for (unsigned size : {4097u, 24576u}) {
    auto* vb =
        dxmt9c_device_create_vertex_buffer_shared(f.device, size, 0x208, 0x44, 0, nullptr, nullptr);
    check(vb != nullptr, "post-warmup dynamic candidate");
    const auto handle = vb->obj->handle();
    auto guard = pool.beginReplayToken();
    const auto captured = pool.captureChunkBufferBinding(handle, guard.token()).snapshot;
    check(captured.valid(), "post-warmup capture slot 0");
    void* mapped = pool.finalizeBufferMap(queue.device(), handle, core::UsageDiscard,
                                          queue.completedSeqIdAcquire());
    check(mapped != nullptr, "post-warmup DISCARD rotation succeeds");
    *static_cast<std::uint8_t*>(mapped) = 0x5au;
    const auto* preRec = pool.findBuffer(handle.value);
    check(preRec && preRec->renameRing.size() >= 2u && preRec->renameActiveIndex >= 1u,
          "post-warmup DISCARD grew renameRing before DirectRing probe");
    D9CBufferDirectRingDesc desc{};
    check(dxmt9c_buffer_try_enable_direct_ring(vb, &desc) == 0 &&
              desc.slabCount == resources::preferredDirectRingSlabs(size) &&
              desc.slabSize == size && *reinterpret_cast<std::uint8_t*>(desc.slabAddrs[0]) == 0x5au,
          "post-warmup upgrade succeeds and preserves Lock #1 bytes in slab 0");
    const auto* rec = pool.findBuffer(handle.value);
    check(rec && rec->renameActiveIndex == 0u && !rec->isHeapBacked &&
              rec->directRingSlabCount == desc.slabCount,
          "post-warmup upgrade resets active index and clears heap-backed flag");
    std::size_t tailIdx = rec->renameRing.size();
    for (std::size_t i = desc.slabCount; i < rec->renameRing.size(); ++i) {
      if (rec->renameRing[i].buffer.handle == captured.metalHandle) {
        tailIdx = i;
        break;
      }
    }
    check(tailIdx < rec->renameRing.size(),
          "captured prior rename slot remains in tail outside PE prefix");
    const auto seq = queue.completedSeqIdAcquire() + 48u;
    pool.markBufferSnapshotUse(handle, captured, seq);
    guard.release();
    check(rec->renameRing[tailIdx].lastUsedSeqId.load() == seq,
          "late stamp protects captured prior rename slot after upgrade");
    dxmt9c_buffer_release(vb);
    pool.reclaimCompleted(seq);
    check(pool.findBuffer(handle.value) == nullptr, "post-warmup upgraded buffer reclaims cleanly");
  }
}

void commandStreamOracle() {
  directRingMappingOracle();
  packedSlabFanOffsetOracle();
  using direct_wire::directWireCommandStreamStatsForTest;
  for (bool wide : {false, true}) {
    Fixture f;
    const auto before = directWireCommandStreamStatsForTest();
    auto* vb = dxmt9c_device_create_vertex_buffer_shared(f.device, 7u * sizeof(Vertex), 0, 0x44, 0,
                                                         nullptr, nullptr);
    check(vb != nullptr, "indexed run VB");
    std::array<Vertex, 7> vertices{};
    vertices.fill({-100, -100, .5f, 1, 0xffff0000u});
    const auto green = Fixture::vertices(0xff00bb11u);
    std::copy_n(green.begin(), 3, vertices.begin() + 4);
    Fixture::upload(vb, vertices);
    if (wide)
      Fixture::upload(f.ib32, std::array<unsigned, 6>{0, 0, 0, 1, 2, 3});
    else
      Fixture::upload(f.ib16, std::array<unsigned short, 6>{0, 0, 0, 1, 2, 3});
    Wire w;
    bind(w, f);
    clear(w, 1, 0xff000000u);
    D9CCommandChunkWireDrawHeader h{};
    h.primitiveType = 4u;
    h.primitiveCount = 1u;
    h.numVertices = 4u;
    const auto v = w.handle(vb->wireIdentity);
    const auto ib = w.handle((wide ? f.ib32 : f.ib16)->wireIdentity);
    w.record(
        2, state(h, {section(3, D9CCommandChunkWireStreamBinding{0, 1, v, 0, sizeof(Vertex), 1, 0}),
                     section(6, D9CCommandChunkWireIndexBinding{1, ib})}));
    h.startIndex = 3u;
    h.baseVertex = 3;
    w.record(2, state(h, {}));
    h.startIndex = 0u;
    h.baseVertex = 0;
    w.record(2, state(h, {}));
    const auto event = w.handle(f.event->wireIdentity);
    w.record(26, D9CCommandChunkWireQueryIssue{event, 1});
    w.record(2, state(h, {}));
    const auto pixels = verify(wide ? "repeated-index32" : "repeated-index16", f, w);
    pixel(pixels, 4, 4, 0xff00bb11u);
    pixel(pixels, 14, 14, 0xff00bb11u);
    const auto after = directWireCommandStreamStatsForTest();
    check(after[0] - before[0] == 4 && after[1] - before[1] == 4, "per-chunk draw totals");
    check(after[2] - before[2] == 2, "exactly two adjacent repeats, EVENT interrupts reuse");
    dxmt9c_buffer_release(vb);
  }

  {
    Fixture f;
    check(f.device->sharedConstRing != nullptr, "GPU-visible UP arena");
    auto& ring = *f.device->sharedConstRing;
    const auto before = directWireCommandStreamStatsForTest();
    std::uint64_t expectedBytes = 0;
    for (unsigned i = 0; i < 4; ++i) {
      const bool indexed = i != 0u;
      const auto color = 0xff334455u + 0x00110101u * i;
      const auto cursor = std::uint64_t{256} * i;
      const auto vertices = Fixture::vertices(color);
      auto* dst = ring.data + cursor;
      const auto count = indexed ? 4u : 3u;
      const auto size = unsigned(sizeof(Vertex)) * count;
      std::memcpy(dst + (indexed ? sizeof(Vertex) : 0), vertices.data(), sizeof(Vertex) * 3u);
      D9CCommandChunkWireDrawHeader h{};
      h.primitiveType = i == 3u ? 6u : 4u;
      h.primitiveCount = 1u;
      h.stride = sizeof(Vertex);
      if (indexed) {
        h.minVertex = 1u;
        h.numVertices = 3u;
        h.indexFormat = i == 2u ? 102u : 101u;
        const std::array<unsigned, 3> large{1, 2, 3};
        const std::array<unsigned short, 3> small{1, 2, 3};
        if (i == 2u)
          std::memcpy(dst + 80, large.data(), sizeof(large));
        else
          std::memcpy(dst + 80, small.data(), sizeof(small));
      }
      const D9CCommandChunkWireUmaUp slice{cursor, size, indexed ? (i == 2u ? 12u : 6u) : 0u};
      expectedBytes += size + slice.indexBytes;
      __atomic_store_n(&ring.header->producerCursor, cursor + 256u, __ATOMIC_RELEASE);
      Wire w;
      bind(w, f);
      clear(w, 1, 0xff000000u);
      w.record(indexed ? 4 : 3, state(h, {section(D9C_COMMAND_CHUNK_SECTION_UMA_UP, slice)}));
      const auto pixels = verify("shared-UP", f, w);
      pixel(pixels, 8, 8, color);
      check(__atomic_load_n(&ring.header->gpuCompletedCursor, __ATOMIC_ACQUIRE) == cursor + 256u,
            "UP completion releases exactly the aligned snapshot");
    }
    const auto after = directWireCommandStreamStatsForTest();
    check(after[3] - before[3] == 4u && after[4] - before[4] == expectedBytes,
          "UP took the shared path for all vertex and index bytes");

    D9CCommandChunkWireDrawHeader h{};
    h.primitiveType = 4u;
    h.primitiveCount = 1u;
    h.stride = sizeof(Vertex);
    const auto valid = [&](unsigned opcode, std::vector<Section> sections) {
      Wire w;
      w.record(opcode, state(h, std::move(sections)));
      const auto blob = w.blob();
      return d3d9::validateCommandChunk(blob, {D9C_COMMAND_CHUNK_VERSION, 1u, 0u, {}}).valid();
    };
    const auto up = [](std::uint64_t cursor, unsigned size, unsigned indices) {
      return section(D9C_COMMAND_CHUNK_SECTION_UMA_UP,
                     D9CCommandChunkWireUmaUp{cursor, size, indices});
    };
    check(valid(3, {up(0, 60, 0)}), "structural validation of shared UP");
    check(!valid(3, {up(1, 60, 0)}) && !valid(3, {up(UINT64_MAX - 255u, 60, 0)}) &&
              !valid(3, {up(0, 59, 0)}) && !valid(3, {up(0, 60, 6)}) &&
              !valid(3, {up(0, 60, 0), up(256, 60, 0)}),
          "reject misaligned, overflowing, incorrect or duplicate UP descriptors");
    check(!valid(3, {{25, 1, 60, std::vector<std::byte>(60)}, up(0, 60, 0)}),
          "reject mixed UP representations");
    h.stride = 0;
    check(!valid(1, {up(0, 60, 0)}), "only an UP draw may reference a transient snapshot");
  }

  {
    Fixture f;
    const auto before = directWireCommandStreamStatsForTest();
    auto* vb =
        dxmt9c_device_create_vertex_buffer_shared(f.device, 60, 0x208, 0x44, 0, nullptr, nullptr);
    auto* ib =
        dxmt9c_device_create_index_buffer_shared(f.device, 6, 0x208, 101, 0, nullptr, nullptr);
    check(vb && ib, "tiny dynamic VB and IB");
    D9CBufferDirectRingDesc vbRing{}, ibRing{};
    check(dxmt9c_buffer_try_enable_direct_ring(vb, &vbRing) == 0 &&
              dxmt9c_buffer_try_enable_direct_ring(ib, &ibRing) == 0 && vbRing.slabCount >= 3 &&
              ibRing.slabCount >= 3,
          "tiny buffers have persistent slots");
    const auto after = directWireCommandStreamStatsForTest();
    check(after[5] - before[5] == 2, "two adaptive allocations");
    for (unsigned slot : {1u, 2u, 1u}) {
      const auto color = slot == 1u ? 0xff4433aau : 0xff118844u;
      const std::array<unsigned short, 3> indices{0, 1, 2};
      std::memcpy(reinterpret_cast<void*>(vbRing.slabAddrs[slot]), Fixture::vertices(color).data(),
                  60);
      std::memcpy(reinterpret_cast<void*>(ibRing.slabAddrs[slot]), indices.data(), 6);
      Wire w;
      bind(w, f);
      clear(w, 1, 0xff010101u);
      struct Upload {
        D9CCommandRecordCommitSharedUploadRanges header{2u, 0u, 0u};
        D9CBufferRangeUpload switches[2]{};
      } upload;
      for (unsigned j = 0; j < 2u; ++j) {
        const auto& id = (j ? ib : vb)->wireIdentity;
        upload.switches[j] = {id.objectId, id.generation,
                              0u,          slot,
                              0u,          D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH,
                              0u};
      }
      w.record(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, upload);
      const auto v = w.handle(vb->wireIdentity), idx = w.handle(ib->wireIdentity);
      D9CCommandChunkWireDrawHeader h{};
      h.primitiveType = 4;
      h.primitiveCount = 1;
      h.numVertices = 3;
      w.record(
          2,
          state(h, {section(3, D9CCommandChunkWireStreamBinding{0, 1, v, 0, sizeof(Vertex), 1, 0}),
                    section(6, D9CCommandChunkWireIndexBinding{1, idx})}));
      pixel(verify("adaptive-rename", f, w), 8, 8, color);
      Wire next;
      clear(next, 1, 0xff010101u);
      const auto nextV = next.handle(vb->wireIdentity), nextI = next.handle(ib->wireIdentity);
      next.record(2, state(h, {section(3, D9CCommandChunkWireStreamBinding{0, 1, nextV, 0,
                                                                           sizeof(Vertex), 1, 0}),
                               section(6, D9CCommandChunkWireIndexBinding{1, nextI})}));
      pixel(verify("persistent-rename", f, next), 8, 8, color);
    }
    dxmt9c_buffer_release(ib);
    dxmt9c_buffer_release(vb);
  }
  check(direct_wire::directWireRenderPassAndGpuStatsForTest()[2] == 0, "no GPU errors");
}

struct QueuedPassGate {
  std::atomic<bool> entered{false};
  std::atomic<bool> go{false};
  std::atomic<bool> timeout{false};

  static bool hold(void* ctx) noexcept {
    auto& gate = *static_cast<QueuedPassGate*>(ctx);
    gate.entered.store(true);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!gate.go.load()) {
      if (std::chrono::steady_clock::now() > until) {
        gate.timeout.store(true);
        break;
      }
      std::this_thread::yield();
    }
    return true;
  }
};

void drawQueuedDepth(Wire& wire, float z, unsigned color) {
  D9CCommandChunkWireDrawHeader header{};
  header.primitiveType = 4u;
  header.primitiveCount = 1u;
  header.stride = sizeof(Vertex);
  const std::array<Vertex, 3> triangle{
      {{-1, -1, z, 1, color}, {33, -1, z, 1, color}, {-1, 33, z, 1, color}}};
  auto vertices = arraySection(25u, triangle);
  vertices.elementSize = 1u;
  vertices.count = vertices.bytes.size();
  wire.record(3u, state(header, {vertices}));
}

enum class QueuedPassSchedule {
  CarryTwo,
  CarryTwoImmediateClear,
  ForcedTwo,
  ConservativeTwo,
  ForcedThree,
  ConservativeThree,
  ForcedThreeFullClear,
  ConservativeThreeFullClear,
  CarryThreeQueryClear,
  ConservativeThreeQueryClear
};

void renderQueuedPassCase(const char* label, QueuedPassSchedule schedule) {
  constexpr unsigned kRed = 0xffff0000u;
  constexpr unsigned kBlue = 0xff0000ffu;
  constexpr unsigned kGreen = 0xff00ff00u;
  constexpr unsigned kWhite = 0xffffffffu;
  Fixture f;
  auto& queue = f.upper()->queue();
  auto& encodeQueue = *f.upper()->directEncodeQueue();
  const bool queryClose = schedule == QueuedPassSchedule::CarryThreeQueryClear ||
                          schedule == QueuedPassSchedule::ConservativeThreeQueryClear;
  const bool threeChunks = queryClose || schedule == QueuedPassSchedule::ForcedThree ||
                           schedule == QueuedPassSchedule::ConservativeThree ||
                           schedule == QueuedPassSchedule::ForcedThreeFullClear ||
                           schedule == QueuedPassSchedule::ConservativeThreeFullClear;
  const bool fullClearAtTailStart = queryClose ||
                                    schedule == QueuedPassSchedule::ForcedThreeFullClear ||
                                    schedule == QueuedPassSchedule::ConservativeThreeFullClear;
  const bool immediateClear = schedule == QueuedPassSchedule::CarryTwoImmediateClear;
  const bool forced = schedule == QueuedPassSchedule::ForcedTwo ||
                      schedule == QueuedPassSchedule::ForcedThree ||
                      schedule == QueuedPassSchedule::ConservativeTwo ||
                      schedule == QueuedPassSchedule::ConservativeThree ||
                      schedule == QueuedPassSchedule::ForcedThreeFullClear ||
                      schedule == QueuedPassSchedule::ConservativeThreeFullClear;
  const bool conservative = schedule == QueuedPassSchedule::ConservativeTwo ||
                            schedule == QueuedPassSchedule::ConservativeThree ||
                            schedule == QueuedPassSchedule::ConservativeThreeFullClear ||
                            schedule == QueuedPassSchedule::ConservativeThreeQueryClear;
  queue.setPassLoweringModeForTest(conservative ? direct_wire::PassLoweringMode::Conservative
                                                : direct_wire::PassLoweringMode::Tbdr);
  queue.resetPassLoweringStatsForTest();
  const auto before = perf::test::snapshotDepthStores();

  Wire first, middle, last;
  bind(first, f);
  const auto ds = first.handle(f.depth->wireIdentity);
  first.record(28, state({}, {arraySection(1,
                                           std::array<D9CCommandChunkWireRenderState, 3>{
                                               {{7u, 1u}, {14u, 1u}, {23u, 2u}}}),
                              section(8, D9CCommandChunkWireDepthStencilBinding{1u, ds})}));
  clear(first, 7u, kGreen, 0.75f);
  first.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174u, 1u}),
                              section(10, D9CRect{0, 0, int(kSize / 2), int(kSize)})}));

  drawQueuedDepth(first, 0.25f, kRed);
  if (threeChunks) drawQueuedDepth(middle, 0.20f, kRed);
  Wire& tail = threeChunks ? last : middle;
  tail.record(28u, state({}, {section(1u, D9CCommandChunkWireRenderState{174u, 0u})}));
  // The middle draw prevents eager discard. The first visibility issue
  // closes the inherited encoder just before a full depth/stencil clear.
  if (queryClose) {
    const auto begin = tail.handle(f.occlusion->wireIdentity);
    tail.record(26u, D9CCommandChunkWireQueryIssue{begin, 2u});
  }
  if (immediateClear || fullClearAtTailStart) clear(tail, 6u, 0u, 1.0f);
  drawQueuedDepth(tail, 0.50f, kBlue);
  if (queryClose) {
    const auto end = tail.handle(f.occlusion->wireIdentity);
    tail.record(26u, D9CCommandChunkWireQueryIssue{end, 1u});
  }
  if (!immediateClear && !fullClearAtTailStart) clear(tail, 6u, 0u, 1.0f);
  drawQueuedDepth(tail, 1.0f, kWhite);  // Strict LESS must reject equality with the clear.

  std::uint64_t firstSeq = 0u;
  auto gate = std::make_shared<QueuedPassGate>();
  direct_wire::DirectTextureUploadTask task;
  task.applyCtx = gate.get();
  task.stateOwner = gate;
  task.applyFn = &QueuedPassGate::hold;
  check(encodeQueue.enqueueTextureUpload(std::move(task), true), "queue pass-test rendezvous");
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  while (!gate->entered.load() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  try {
    check(gate->entered.load(), "worker entered pass-test rendezvous");
    f.commitAsync(first);
    firstSeq = encodeQueue.progress().lastAdmittedSeqId;
    if (threeChunks) f.commitAsync(middle);
    f.commitAsync(threeChunks ? last : middle);
    const auto queued = encodeQueue.progress();
    const auto chunkCount = threeChunks ? 3u : 2u;
    check(firstSeq > 0u && queued.lastAdmittedSeqId == firstSeq + chunkCount - 1u &&
              queued.queuedItems == chunkCount && !queued.failStop,
          "all queued-pass chunks wait behind rendezvous");
    if (forced) {
      encodeQueue.requestFlushThroughSeq(firstSeq + (threeChunks ? 1u : 0u));
      check(encodeQueue.isFlushRequestedForSeq(firstSeq + (threeChunks ? 1u : 0u)),
            "flush is directed to the selected chunk boundary");
    }
  } catch (...) {
    gate->go.store(true);
    throw;
  }
  gate->go.store(true);
  check(encodeQueue.waitDrained() && !gate->timeout.load(), "queued-pass chunks encoded");
  f.upper()->flush();
  check(encodeQueue.progress().completedSeqId >= firstSeq + (threeChunks ? 2u : 1u),
        "queued-pass chunks completed");

  const auto stats = queue.passLoweringStatsForTest();
  const auto after = perf::test::snapshotDepthStores();
  const auto stored = after.store - before.store;
  const auto dontCare = after.dontCare - before.dontCare;
  const bool clearInPass = !conservative && !queryClose && !fullClearAtTailStart;
  const auto expectedPasses =
      fullClearAtTailStart ? 2u : (forced ? (clearInPass ? 2u : 3u) : (clearInPass ? 1u : 2u));
  const auto expectedStores =
      conservative
          ? expectedPasses
          : (fullClearAtTailStart ? 1u : (clearInPass ? expectedPasses : (forced ? 2u : 1u)));
  if (queryClose) {
    unsigned samples = 0u;
    check(dxmt9c_query_get_data_wait_hint(f.occlusion, &samples, sizeof(samples), 1u, nullptr,
                                          nullptr, nullptr) == 0 &&
              samples == kSize * kSize,
          "all blue fragments pass after a full depth clear");
    check(after.querySplits - before.querySplits == 1u,
          "visibility setup closes the carried pass before the clear");
    std::printf("%s querySplits=1 samples=%u depthStore=%llu depthDontCare=%llu\n", label, samples,
                static_cast<unsigned long long>(stored), static_cast<unsigned long long>(dontCare));
  }
  check(stats.openedPasses == expectedPasses, "queued-pass physical pass count");
  check(stored == expectedStores && dontCare == expectedPasses - expectedStores,
        "effective depth actions match the expected pass boundaries");
  check(stats.discardedDepthStores == dontCare,
        immediateClear ? "eager depth discard and immediate clear-close are counted once"
                       : "encoder depth discard hints match effective Metal DontCare actions");
  check(conservative ? stats.conservativeChunks == (threeChunks ? 3u : 2u)
                     : stats.tbdrChunks == (threeChunks ? 3u : 2u),
        "selected pass-lowering policy ran for every chunk");
  check(direct_wire::directWireRenderPassAndGpuStatsForTest()[2] == 0u &&
            !encodeQueue.progress().failStop,
        "queued-pass GPU and queue health");
  const auto pixels = f.pixels();
  check(pixels.size() == 4u * kSize * kSize, "queued depth readback size");
  for (unsigned y = 0; y < kSize; ++y) {
    for (unsigned x = 0; x < kSize; ++x) {
      const unsigned expected =
          !immediateClear && !fullClearAtTailStart && x < kSize / 2u ? kRed : kBlue;
      const auto* pixel = pixels.data() + 4u * (y * kSize + x);
      check(std::memcmp(pixel, &expected, sizeof(expected)) == 0, label);
    }
  }
  std::printf("PASS: %s passes=%llu depthStore=%llu depthDontCare=%llu\n", label,
              static_cast<unsigned long long>(stats.openedPasses),
              static_cast<unsigned long long>(stored), static_cast<unsigned long long>(dontCare));
}

void issueVisibility(Wire& w, D9CQuery* query, unsigned flags) {
  const auto handle = w.handle(query->wireIdentity);
  w.record(26u, D9CCommandChunkWireQueryIssue{handle, flags});
}

unsigned readVisibility(D9CQuery* query) {
  unsigned samples = 0u;
  check(dxmt9c_query_get_data_wait_hint(query, &samples, sizeof(samples), 1u, nullptr, nullptr,
                                        nullptr) == 0,
        "completed visibility result");
  return samples;
}

enum class DepthDrawSchedule { QueryBegin, QuerySrgb, D16Stencil, D24X8QueryStencil };

void physicalPassDepthOracle(bool conservative, DepthDrawSchedule schedule) {
  using Schedule = DepthDrawSchedule;
  const bool query = schedule != Schedule::D16Stencil;
  const bool srgb = schedule == Schedule::QuerySrgb;
  const bool depthOnly =
      schedule == Schedule::D16Stencil || schedule == Schedule::D24X8QueryStencil;
  const bool extraDraw = schedule != Schedule::QueryBegin;
  constexpr unsigned kRed = 0xffff0000u;
  constexpr unsigned kBlue = 0xff0000ffu;
  constexpr unsigned kGreen = 0xff00ff00u;
  Fixture f(schedule == Schedule::D16Stencil ? 80u : depthOnly ? 77u : 75u);
  auto& queue = f.upper()->queue();
  queue.setPassLoweringModeForTest(conservative ? direct_wire::PassLoweringMode::Conservative
                                                : direct_wire::PassLoweringMode::Tbdr);
  queue.resetPassLoweringStatsForTest();
  const auto before = perf::test::snapshotDepthStores();

  Wire w;
  bind(w, f);
  const auto ds = w.handle(f.depth->wireIdentity);
  w.record(28u, state({}, {arraySection(1u,
                                        std::array<D9CCommandChunkWireRenderState, 3>{
                                            {{7u, 1u}, {14u, 1u}, {23u, 2u}}}),
                           section(8u, D9CCommandChunkWireDepthStencilBinding{1u, ds})}));
  clear(w, depthOnly ? 3u : 7u, kGreen, 0.75f);
  w.record(28u, state({}, {section(1u, D9CCommandChunkWireRenderState{174u, 1u}),
                           section(10u, D9CRect{0, 0, int(kSize / 2u), int(kSize)})}));
  drawQueuedDepth(w, 0.25f, kRed);

  // A fresh device has not enabled occlusion queries yet, so this pass has no
  // visibility buffer. BEGIN must take the NeedsPassClose fallback here.
  if (query) issueVisibility(w, f.occlusion, 2u);
  w.record(28u, state({}, {section(1u, D9CCommandChunkWireRenderState{174u, 0u})}));
  auto enable = [&](unsigned rs) {
    w.record(28u, state({}, {section(1u, D9CCommandChunkWireRenderState{rs, 1u})}));
  };
  if (schedule == Schedule::D24X8QueryStencil) enable(core::RS_STENCIL_ENABLE);
  drawQueuedDepth(w, 0.50f, kBlue);
  if (extraDraw) {
    // An sRGB switch requires a physical reload. Enabling a missing
    // stencil aspect must keep depth in the same pass. Both hide green.
    if (srgb) enable(core::RS_SRGB_WRITE_ENABLE);
    if (schedule == Schedule::D16Stencil) enable(core::RS_STENCIL_ENABLE);
    drawQueuedDepth(w, 0.60f, kGreen);
  } else {
    issueVisibility(w, f.occlusion, 1u);
  }
  // A later clear must not discard the depth needed by the blue draw.
  clear(w, 2u, 0u, 1.0f);
  drawQueuedDepth(w, 1.0f, 0xffffffffu);  // Strict LESS rejects equality with the clear.
  if (query && extraDraw) issueVisibility(w, f.occlusion, 1u);
  f.submit(w);
  const auto stats = queue.passLoweringStatsForTest();
  const auto after = perf::test::snapshotDepthStores();
  const auto stored = after.store - before.store;
  const auto dontCare = after.dontCare - before.dontCare;
  const auto pixels = f.pixels();
  check(pixels.size() == 4u * kSize * kSize, "query fallback color readback size");
  unsigned mismatches = 0u;
  for (unsigned y = 0u; y < kSize; ++y) {
    for (unsigned x = 0u; x < kSize; ++x) {
      const unsigned expected = x < kSize / 2u ? kRed : kBlue;
      const auto* pixel = pixels.data() + 4u * (y * kSize + x);
      mismatches += std::memcmp(pixel, &expected, sizeof(expected)) != 0;
    }
  }
  const auto samples = query ? readVisibility(f.occlusion) : 0u;
  const auto* label = srgb         ? "query-srgb"
                      : !depthOnly ? "query-begin-fallback"
                      : query      ? "query-d24x8-stencil"
                                   : "d16-stencil";
  std::printf("%s-%s passes=%llu depthStore=%llu depthDontCare=%llu samples=%u bad=%u/%u\n", label,
              conservative ? "conservative" : "tbdr",
              static_cast<unsigned long long>(stats.openedPasses),
              static_cast<unsigned long long>(stored), static_cast<unsigned long long>(dontCare),
              samples, mismatches, static_cast<unsigned>(kSize * kSize));
  check(mismatches == 0u, "the next physical pass must reload the preceding draw's depth");
  if (query)
    check(samples == (kSize / 2u) * kSize, "the query must retain blue across all pass boundaries");
  const bool clearInPass = !conservative && !(query && extraDraw);
  const auto passes = (clearInPass ? 1u : 2u) + unsigned(query) + unsigned(srgb);
  check(stats.openedPasses == passes && after.querySplits - before.querySplits == unsigned(query),
        "only the first BEGIN, sRGB change and non-in-pass full clear may split these draws");
  const auto expectedStores = (conservative || clearInPass) ? passes : passes - 1u;
  check(stored == expectedStores && dontCare == passes - expectedStores &&
            stats.discardedDepthStores == dontCare,
        "only the depth store immediately before a split clear may be discarded");
  check(conservative ? stats.conservativeChunks == 1u : stats.tbdrChunks == 1u,
        "query fallback ran under the selected pass lowering policy");
  check(direct_wire::directWireRenderPassAndGpuStatsForTest()[2] == 0u,
        "query fallback GPU health");
  ++scenarios;
}

void overlappingVisibilityPassOracle() {
  constexpr unsigned kRed = 0xffff0000u, kGreen = 0xff00ff00u, kBlue = 0xff0000ffu;
  Fixture f;
  auto& queue = f.upper()->queue();
  auto* second = dxmt9c_device_create_query(f.device, 9u, nullptr, nullptr);
  check(second, "second overlapping visibility query");
  // Metal4VisibilityAccumulation. The three intervals have owners A, A+B
  // and B. A has ended before the last encoder attaches the same buffer.
  for (const unsigned width : {kSize / 2u, kSize / 4u}) {
    queue.resetPassLoweringStatsForTest();
    Wire w;
    bind(w, f);
    auto clip = [&](unsigned columns, bool srgb) {
      w.record(28u, state({}, {arraySection(1u,
                                            std::array<D9CCommandChunkWireRenderState, 2>{
                                                {{core::RS_SCISSOR_TEST_ENABLE, 1u},
                                                 {core::RS_SRGB_WRITE_ENABLE, srgb ? 1u : 0u}}}),
                               section(10u, D9CRect{0, 0, int(columns), int(kSize)})}));
    };
    issueVisibility(w, f.occlusion, 2u);
    clip(kSize, false);
    draw(w, f, 3u, kRed);
    issueVisibility(w, second, 2u);
    clip(width, false);
    draw(w, f, 3u, kGreen);
    issueVisibility(w, f.occlusion, 1u);
    clip(width / 2u, true);
    draw(w, f, 3u, kBlue);
    issueVisibility(w, second, 1u);
    f.submit(w);
    const auto stats = queue.passLoweringStatsForTest();
    check(stats.openedPasses == 2u, "sRGB change must split the overlapping queries once");
    const auto a = readVisibility(f.occlusion), b = readVisibility(second);
    const auto pixels = f.pixels();
    for (unsigned y = 0u; y < kSize; ++y)
      for (unsigned x = 0u; x < kSize; ++x)
        pixel(pixels, x, y, x < width / 2u ? kBlue : x < width ? kGreen : kRed);
    std::printf("multi-pass-overlap width=%u passes=2 a=%u b=%u\n", width, a, b);
    check(a == (kSize + width) * kSize && b == (width + width / 2u) * kSize,
          "each retained scope must receive its intervals exactly once");
    ++scenarios;
  }
  dxmt9c_query_release(second);
}

void visibilityBufferRotationOracle() {
  constexpr unsigned kSlots = 512u, kDraws = kSlots + 3u;
  constexpr unsigned kGreen = 0xff00ff00u, kBlue = 0xff0000ffu;
  Fixture f;
  auto& queue = f.upper()->queue();
  auto* inner = dxmt9c_device_create_query(f.device, 9u, nullptr, nullptr);
  check(inner, "inner visibility query for buffer rotation");
  queue.resetPassLoweringStatsForTest();
  const auto before = perf::test::snapshotDepthStores();
  Wire w;
  bind(w, f);
  issueVisibility(w, f.occlusion, 2u);
  // Toggle inner membership so each draw consumes a slot. An sRGB change
  // on each side of rotation reattaches each partially used buffer once.
  for (unsigned i = 0u; i < kDraws; ++i) {
    issueVisibility(w, inner, i % 2u ? 1u : 2u);
    if (i == 2u || i == kSlots + 1u) {
      w.record(28u, state({}, {section(1u, D9CCommandChunkWireRenderState{
                                               core::RS_SRGB_WRITE_ENABLE, i == 2u ? 1u : 0u})}));
    }
    draw(w, f, 3u, i % 2u ? kGreen : kBlue);
  }
  issueVisibility(w, inner, 1u);
  issueVisibility(w, f.occlusion, 1u);
  f.submit(w);
  const auto stats = queue.passLoweringStatsForTest();
  const auto splits = perf::test::snapshotDepthStores().querySplits - before.querySplits;
  const auto total = readVisibility(f.occlusion), latest = readVisibility(inner);
  dxmt9c_query_release(inner);
  std::printf("visibility-rotation draws=%u outer=%u inner=%u passes=%llu querySplits=%llu\n",
              kDraws, total, latest, static_cast<unsigned long long>(stats.openedPasses),
              static_cast<unsigned long long>(splits));
  check(total == kDraws * kSize * kSize && latest == kSize * kSize,
        "rotation retains all outer contributions and only the newest inner generation");
  check(stats.openedPasses == 4u && splits == 1u, "two sRGB changes and one visibility rotation");
  const auto pixels = f.pixels();
  for (unsigned y = 0u; y < kSize; ++y)
    for (unsigned x = 0u; x < kSize; ++x)
      pixel(pixels, x, y, kBlue);
  ++scenarios;
}

// [ephyra-provenance]
// campaign_id: queued-pass-20261216
// seed: tests/verification/fuzz/seeds/queued-pass-20261216.json
// seed_sha256: cef3488c8e6742c51c2020de6255e42203ee0fbe7ea02375804b57050faa2d77
void queuedPassDepthStoreOracle() {
  using Schedule = QueuedPassSchedule;
  renderQueuedPassCase("queued-pass-two-carry", Schedule::CarryTwo);
  renderQueuedPassCase("queued-pass-immediate-clear", Schedule::CarryTwoImmediateClear);
  renderQueuedPassCase("queued-pass-two-forced", Schedule::ForcedTwo);
  renderQueuedPassCase("queued-pass-two-conservative", Schedule::ConservativeTwo);
  renderQueuedPassCase("queued-pass-three-forced", Schedule::ForcedThree);
  renderQueuedPassCase("queued-pass-three-conservative", Schedule::ConservativeThree);
  renderQueuedPassCase("queued-pass-three-full-clear-forced", Schedule::ForcedThreeFullClear);
  renderQueuedPassCase("queued-pass-three-full-clear-conservative",
                       Schedule::ConservativeThreeFullClear);
  renderQueuedPassCase("queued-pass-query-clear-conservative",
                       Schedule::ConservativeThreeQueryClear);
  renderQueuedPassCase("queued-pass-query-clear-tbdr", Schedule::CarryThreeQueryClear);
}
}  // namespace
int main(int argc, char** argv) {
  setenv("DXMT9_PERF_COUNTERS", "1", 1);
  try {
    @autoreleasepool {
      auto metal = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
      if (!metal) return 77;
      std::printf("Metal GPU: %s\n", metal.get().name.UTF8String);
      metal.reset();
      for (const char* name : {"DXMT9_CPU_READY_TAPE", "DXMT9_RENDER_TAPE_CAPTURE",
                               "DXMT9_TRACE_RENDER", "DXMT9_RENDER_PARTITION_MODE"})
        unsetenv(name);
      setenv("DXMT9_OFFLOAD_COMMIT_REPLAY", "0", 1);
      setenv("DXMT9_METAL_OCCLUSION", "1", 1);
      if (argc == 2 && std::strcmp(argv[1], "--command-stream") == 0) {
        commandStreamOracle();
        return 0;
      }
      for (const auto schedule :
           {DepthDrawSchedule::QueryBegin, DepthDrawSchedule::QuerySrgb,
            DepthDrawSchedule::D16Stencil, DepthDrawSchedule::D24X8QueryStencil}) {
        physicalPassDepthOracle(true, schedule);
        physicalPassDepthOracle(false, schedule);
      }
      overlappingVisibilityPassOracle();
      visibilityBufferRotationOracle();
      queuedPassDepthStoreOracle();
      {
        Fixture implicit;
        // No RT/DS/viewport/scissor sections: CreateDevice must supply them.
        const auto render = [&](unsigned color, unsigned clearFlags) {
          Wire w;
          w.record(
              28,
              state({}, {arraySection(
                             1, std::array<D9CCommandChunkWireRenderState, 2>{{{22, 1}, {137, 0}}}),
                         section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull})}));
          clear(w, clearFlags, 0xff102030);
          draw(w, implicit, 3, color);
          implicit.submit(w);
          pixel(implicit.pixels(), 0, 0, color);
          const auto seq = implicit.upper()->directEncodeQueue()->progress().completedSeqId;
          check(implicit.upper()
                        ->pool()
                        ->findSurface(implicit.target->obj->handle().value)
                        ->lastUsedSeqId == seq,
                "implicit RT stamped without wire handle");
        };
        render(0xff336699, 1);
        for (unsigned i = 0; i < 2; ++i) {
          auto* next = dxmt9c_device_create_render_target(implicit.device, kSize, kSize, 21, 0, 0,
                                                          0, nullptr, nullptr);
          check(next, "replacement implicit target");
          direct_wire::DirectEncodeDefaults defaults;
          defaults.renderTarget0 = next->obj->handle();
          defaults.depthStencil = implicit.depth->obj->handle();
          defaults.viewport = {0, 0, kSize, kSize, 0, 1};
          defaults.scissorRect = {0, 0, kSize, kSize};
          implicit.upper()->queue().resetDirectEncodeState(defaults);
          dxmt9c_surface_release(implicit.target);
          implicit.target = next;
          render(i ? 0xff996633 : 0xff669933, 3);
          const auto seq = implicit.upper()->directEncodeQueue()->progress().completedSeqId;
          check(implicit.upper()->pool()->findSurface(defaults.depthStencil.value)->lastUsedSeqId ==
                    seq,
                "implicit DS stamped without wire handle");
        }
        D9CPresentParams params{};
        params.backBufferWidth = kSize;
        params.backBufferHeight = kSize;
        params.backBufferFormat = 21;
        params.backBufferCount = 1;
        params.swapEffect = 1;
        params.windowed = 1;
        params.enableAutoDepthStencil = 1;
        params.autoDepthStencilFormat = 75;
        params.presentationInterval = 0x80000000u;
        for (unsigned ex = 0; ex < 2; ++ex) {
          dxmt9c_surface_release(implicit.target);
          implicit.target = nullptr;
          check((ex ? dxmt9c_device_reset_ex(implicit.device, &params, nullptr)
                    : dxmt9c_device_reset(implicit.device, &params)) == 0,
                "implicit reset");
          implicit.target = dxmt9c_device_get_render_target(implicit.device, 0, nullptr);
          check(implicit.target, "reset backbuffer");
          render(ex ? 0xff996699 : 0xff663399, 3);
          const auto defaults = directEncodeDefaultsFromDevice(implicit.device->dev());
          check(bool(defaults.depthStencil), "reset auto depth stencil");
          check(implicit.upper()->pool()->findSurface(defaults.depthStencil.value)->lastUsedSeqId ==
                    implicit.upper()->directEncodeQueue()->progress().completedSeqId,
                "reset auto depth stencil stamped");
        }
      }
      Fixture direct;
      {
        // GT1 bloom: the full-size depth surface remains bound across smaller
        // color targets. D3D9 requires coverage, not equal dimensions.
        auto* largeDepth = dxmt9c_device_create_depth_stencil(direct.device, kSize * 2, kSize * 2,
                                                              75, 0, 0, 0, nullptr, nullptr);
        check(largeDepth, "larger GT1 depth surface");
        Wire w;
        bind(w, direct);
        const auto ds = w.handle(largeDepth->wireIdentity);
        w.record(28, state({}, {section(8, D9CCommandChunkWireDepthStencilBinding{1, ds}),
                                arraySection(1, std::array<D9CCommandChunkWireRenderState, 2>{
                                                    {{7, 1}, {14, 1}}})}));
        clear(w, 3, 0xff102030, .75f);
        draw(w, direct, 1, 0xff336699, true);
        direct.submit(w);
        pixel(direct.pixels(), 0, 0, 0xff336699);
        dxmt9c_surface_release(largeDepth);
        // Restore the depth binding before subsequent fixtures.
        Wire restore;
        restore.record(28,
                       state({}, {section(8, D9CCommandChunkWireDepthStencilBinding{1, kNull})}));
        direct.submit(restore);
      }
      {
        // Grow a live VS prefix without a constant write, then exercise a
        // dynamically indexed read from the same bank under Metal validation.
        Fixture constantsFixture;
        const std::array<unsigned, 12> vsSmall{0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
                                               0x03000014, 0xc00f0000, 0x90e40000, 0xa0e40000,
                                               0x02000001, 0xd00f0000, 0xa0e40003, 0xffff};
        auto vsLarge = vsSmall;
        vsLarge[10] = 0xa0e4000f;
        const std::array<unsigned, 16> vsIndexed{0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
                                                 0x03000014, 0xc00f0000, 0x90e40000, 0xa0e40000,
                                                 0x0200002e, 0xb0010000, 0xa0000004, 0x03000001,
                                                 0xd00f0000, 0xa0e42000, 0xb0000000, 0xffff};
        const std::array<unsigned, 8> psCode{0xffff0200, 0x0200001f, 0x8000000a, 0x900f0000,
                                             0x02000001, 0x800f0800, 0x90e40000, 0xffff};
        auto* small =
            dxmt9c_device_create_vertex_shader(constantsFixture.device, vsSmall.data(), nullptr);
        auto* large =
            dxmt9c_device_create_vertex_shader(constantsFixture.device, vsLarge.data(), nullptr);
        auto* indexed =
            dxmt9c_device_create_vertex_shader(constantsFixture.device, vsIndexed.data(), nullptr);
        auto* ps =
            dxmt9c_device_create_pixel_shader(constantsFixture.device, psCode.data(), nullptr);
        check(small && large && indexed && ps, "constant-prefix shader variants");
        Wire w;
        bind(w, constantsFixture);
        clear(w, 1, 0xff102030);
        const auto psHandle = w.handle(ps->wireIdentity);
        w.record(28, state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, psHandle, 0}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x002, kNull}),
                                section(1, D9CCommandChunkWireRenderState{174, 1})}));
        std::array<std::array<float, 4>, 16> values{};
        for (unsigned i = 0; i < 4; ++i)
          values[i][i] = 1;
        values[4][0] = 15;
        values[15] = {1, 0, 0, 1};
        std::vector<std::byte> payload;
        append(payload, D9CCommandChunkWireSetConst{0, 16});
        append(payload, values);
        w.record(14, payload);
        const auto emit = [&](D9CShader* vs, unsigned left, unsigned right) {
          const auto handle = w.handle(vs->wireIdentity);
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 1;
          h.stride = 3 * sizeof(float);
          auto vertices =
              arraySection(25, std::array<float, 9>{-1, -1, .5f, 3, -1, .5f, -1, 3, .5f});
          vertices.elementSize = 1;
          vertices.count = vertices.bytes.size();
          w.record(3, state(h, {section(4, D9CCommandChunkWireShaderBinding{0, 1, handle, 0}),
                                section(10, D9CRect{static_cast<int>(left), 0,
                                                    static_cast<int>(right), kSize}),
                                std::move(vertices)}));
        };
        emit(small, 0, 4);
        emit(large, 4, 8);   // No intervening constant write.
        emit(small, 8, 12);  // A -> B -> A must restore the first pipeline.
        emit(indexed, 12, kSize);
        auto& queue = constantsFixture.upper()->queue();
        queue.setPsoMemoEnabledForTest(false);
        const auto baseline = perf::readPsoMemoStats();
        const auto pixels = verify("constant-prefix-growth-and-indexed-read", constantsFixture, w);
        check(perf::readPsoMemoStats() == baseline, "serial PSO lookup bypasses the memo");
        pixel(pixels, 2, 8, 0xff000000);
        pixel(pixels, 6, 8, 0xffff0000);
        pixel(pixels, 10, 8, 0xff000000);
        pixel(pixels, 13, 8, 0xffff0000);
        queue.setPsoMemoEnabledForTest(true);
        check(verify("programmable-pso-memo-a-b-a", constantsFixture, w) == pixels,
              "memo preserves every pixel across pipeline changes");
        const auto first = perf::readPsoMemoStats();
        check(first[0] >= baseline[0] + 4u && first[1] > baseline[1],
              "programmable A-B-A reached the pre-key hit path");
        check(verify("programmable-pso-memo-after-readback", constantsFixture, w) == pixels,
              "readback encoder break still rebinds the memoized pipeline");
        const auto second = perf::readPsoMemoStats();
        check(second[1] > first[1], "memo path executed again after encoder restart");
        for (auto* shader : {small, large, indexed, ps})
          dxmt9c_shader_release(shader);
      }
      {
        // High DEF registers are immutable locals, not host upload bounds.
        // Both stages also read c0; the pixel result depends on all four values.
        Fixture literals;
        const std::array<unsigned, 18> vsCode{
            0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000, 0x05000051, 0xa00f00c8,
            0x3f000000, 0x3f000000, 0x3f000000, 0x3f000000, 0x02000001, 0xc00f0000,
            0x90e40000, 0x03000005, 0xd00f0000, 0xa0e40000, 0xa0e400c8, 0x0000ffff};
        const std::array<unsigned, 19> psCode{
            0xffff0200, 0x0200001f, 0x8000000a, 0x900f0000, 0x05000051, 0xa00f001f, 0x3e800000,
            0x3e800000, 0x3e800000, 0x3e800000, 0x03000002, 0x800f0000, 0x90e40000, 0xa0e40000,
            0x03000002, 0x800f0800, 0x80e40000, 0xa0e4001f, 0xffff};
        auto* vs = dxmt9c_device_create_vertex_shader(literals.device, vsCode.data(), nullptr);
        auto* ps = dxmt9c_device_create_pixel_shader(literals.device, psCode.data(), nullptr);
        check(vs && ps, "high DEF shader variants");
        Wire w;
        bind(w, literals);
        clear(w, 1, 0xff102030);
        const auto vsHandle = w.handle(vs->wireIdentity);
        const auto psHandle = w.handle(ps->wireIdentity);
        w.record(28, state({}, {arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, vsHandle, 0}, {1, 1, psHandle, 0}}}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x002, kNull})}));
        std::vector<std::byte> constants;
        append(constants, D9CCommandChunkWireSetConst{0, 1});
        append(constants, std::array<float, 4>{.5f, .5f, .5f, 1});
        w.record(14, constants);
        constants.clear();
        append(constants, D9CCommandChunkWireSetConst{0, 1});
        append(constants, std::array<float, 4>{.5f, 0, .5f, .25f});
        w.record(17, constants);
        D9CCommandChunkWireDrawHeader h{};
        h.primitiveType = 4;
        h.primitiveCount = 1;
        h.stride = 3 * sizeof(float);
        auto vertices = arraySection(25, std::array<float, 9>{-1, -1, .5f, 3, -1, .5f, -1, 3, .5f});
        vertices.elementSize = 1;
        vertices.count = vertices.bytes.size();
        w.record(3, state(h, {std::move(vertices)}));
        // The public frame snapshot omits uniform bytes; use the narrow native
        // oracle seam rather than changing the frozen diagnostics interface.
        const auto before = direct_wire::directWireUniformUploadBytesForTest();
        const auto pixels = verify("hoisted-def-host-constant-prefix", literals, w);
        const auto after = direct_wire::directWireUniformUploadBytesForTest();
        const auto vsBytes = after[0] - before[0];
        const auto psBytes = after[1] - before[1];
        std::printf("DEF host uploads: VS=%llu PS=%llu bytes\n",
                    static_cast<unsigned long long>(vsBytes),
                    static_cast<unsigned long long>(psBytes));
        check(psBytes > 0 && psBytes <= 64, "PS c31 DEF excluded from host upload");
        check(vsBytes > 0 && vsBytes <= 64, "VS c200 DEF excluded from host upload");
        // Ignore the rasterization boundary affected by the D3D9 half-pixel fixup.
        for (unsigned y = 1; y + 1 < kSize; ++y)
          for (unsigned x = 1; x + 1 < kSize; ++x)
            pixel(pixels, x, y, 0xffff80ff);
        dxmt9c_shader_release(vs);
        dxmt9c_shader_release(ps);
      }
      {
        // Bound stage buffers/textures/samplers survive both program switches
        // and same-shape texture swaps in one encoder. Stripe readback retains
        // every intermediate result rather than observing only the final draw.
        const std::array<unsigned, 19> psCode{
            0xffff0200, 0x0200001f, 0x80000000, 0xb0030000, 0x0200001f, 0x90000000, 0xa00f0800,
            0x03000042, 0x800f0000, 0xb0e40000, 0xa0e40800, 0x03000005, 0x800f0000, 0x80e40000,
            0xa0e40000, 0x02000001, 0x800f0800, 0x80e40000, 0xffff};
        const std::array<unsigned, 11> vsCode{0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
                                              0x02000001, 0xc00f0000, 0x90e40000, 0x02000001,
                                              0xe00f0000, 0xa0e40001, 0xffff};
        // add oPos,v0,c0 (c0 is zero), then preserve constant texcoords.
        const std::vector<unsigned> vsCodeB{0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
                                            0x03000002, 0xc00f0000, 0x90e40000, 0xa0e40000,
                                            0x02000001, 0xe00f0000, 0xa0e40001, 0xffff};
        auto* vsA = dxmt9c_device_create_vertex_shader(direct.device, vsCode.data(), nullptr);
        auto* vsB = dxmt9c_device_create_vertex_shader(direct.device, vsCodeB.data(), nullptr);
        auto* psA = dxmt9c_device_create_pixel_shader(direct.device, psCode.data(), nullptr);
        auto psCodeB = std::vector<unsigned>(psCode.begin(), psCode.end() - 1);
        psCodeB.insert(psCodeB.end(), {0x02000001, 0x800f0800, 0x80e40000, 0xffff});
        auto* psB = dxmt9c_device_create_pixel_shader(direct.device, psCodeB.data(), nullptr);
        check(vsA && vsB && psA && psB, "resource-preserving program variants");
        std::array<D9CTexture*, 2> textures{};
        const std::array<unsigned, 2> colors{0xffff0000, 0xff00ff00};
        for (unsigned i = 0; i < textures.size(); ++i) {
          textures[i] = dxmt9c_device_create_texture_shared(direct.device, 1, 1, 1, 0, 21, 1,
                                                            nullptr, nullptr);
          check(textures[i], "same-shape textures");
          D9CLockedRect lock{};
          check(dxmt9c_texture_lock_rect(textures[i], 0, &lock, nullptr, 0) == 0, "texture lock");
          std::memcpy(lock.bits, &colors[i], 4);
          check(dxmt9c_texture_unlock_rect(textures[i], 0) == 0, "texture unlock");
        }
        Wire w;
        bind(w, direct);
        clear(w, 1, 0xff102030);
        const auto vs = w.handle(vsA->wireIdentity);
        const auto ps = w.handle(psA->wireIdentity);
        const auto tex = w.handle(textures[0]->wireIdentity);
        w.record(28, state({}, {arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, vs, 0}, {1, 1, ps, 0}}}),
                                section(2, D9CCommandChunkWireTextureBinding{0, 1, tex, 0}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                                section(14, D9CDrawPacketSamplerState{0, 1, 3})}));
        std::vector<std::byte> constants;
        append(constants, D9CCommandChunkWireSetConst{0, 2});
        append(constants, std::array<float, 8>{0, 0, 0, 0, .5f, .5f, 0, 1});
        w.record(14, constants);
        constants.clear();
        append(constants, D9CCommandChunkWireSetConst{0, 1});
        append(constants, std::array<float, 4>{1, 1, 1, 1});
        w.record(17, constants);
        struct TexVertex {
          float x, y, z, w;
          unsigned color;
          float u, v;
        };
        const auto emit = [&](Wire& wire) {
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 1;
          h.stride = sizeof(TexVertex);
          auto vertices =
              arraySection(25, std::array<TexVertex, 3>{{{-1, -1, .5f, 1, 0xffffffff, 0, 0},
                                                         {3, -1, .5f, 1, 0xffffffff, 0, 0},
                                                         {-1, 3, .5f, 1, 0xffffffff, 0, 0}}});
          vertices.elementSize = 1;
          vertices.count = vertices.bytes.size();
          wire.record(3, state(h, {vertices}));
        };
        for (unsigned step = 0; step < 4; ++step) {
          if (step == 1) {
            const auto nextVs = w.handle(vsB->wireIdentity);
            const auto nextPs = w.handle(psB->wireIdentity);
            w.record(28, state({}, {arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                        {{0, 1, nextVs, 0}, {1, 1, nextPs, 0}}})}));
          }
          if (step == 2 || step == 3) {
            const auto next = w.handle(textures[step == 2 ? 1 : 0]->wireIdentity);
            w.record(28, state({}, {section(2, D9CCommandChunkWireTextureBinding{0, 1, next, 0})}));
          }
          w.record(
              28,
              state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                         section(10, D9CRect{int(step * 4), 0, int(step * 4 + 4), int(kSize)})}));
          emit(w);
        }
        const auto bytes = verify("program-switch-preserves-resources-texture-A-B-A", direct, w);
        for (unsigned step = 0; step < 4; ++step)
          pixel(bytes, step * 4 + 1, 8, colors[step == 2]);
        // Color -> depth -> color changes the sampled texture ABI while
        // keeping the shader bytecode and all constant banks unchanged.
        auto* depthTexture = dxmt9c_device_create_texture_shared(direct.device, kSize, kSize, 1, 2,
                                                                 0x5a544e49, 0, nullptr, nullptr);
        check(depthTexture, "INTZ shape-transition texture");
        auto* depthSurface = dxmt9c_texture_get_surface_level(depthTexture, 0, nullptr);
        check(depthSurface, "INTZ surface");
        Wire initDepth;
        const auto depthHandle = initDepth.handle(depthSurface->wireIdentity);
        initDepth.record(
            28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 0}),
                           section(8, D9CCommandChunkWireDepthStencilBinding{1, depthHandle})}));
        clear(initDepth, 2, 0, 1.0f);
        initDepth.record(28,
                         state({}, {section(8, D9CCommandChunkWireDepthStencilBinding{1, kNull})}));
        direct.submit(initDepth);
        Wire shapes;
        clear(shapes, 1, 0xff102030);
        shapes.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1})}));
        for (unsigned step = 0; step < 2; ++step) {
          const auto texture = shapes.handle((step ? textures[0] : depthTexture)->wireIdentity);
          shapes.record(
              28,
              state({}, {section(2, D9CCommandChunkWireTextureBinding{0, 1, texture, 0}),
                         section(10, D9CRect{int(step * 8), 0, int(step * 8 + 8), int(kSize)})}));
          emit(shapes);
        }
        const auto shapePixels = verify("programmable-2D-depth-2D-reselection", direct, shapes);
        pixel(shapePixels, 3, 8, 0xffffffff);
        pixel(shapePixels, 12, 8, colors[0]);
        dxmt9c_surface_release(depthSurface);
        dxmt9c_texture_release(depthTexture);
        // Same programmable tail, now with a clip plane. The left half must
        // retain the clear while the right half uses the preserved texture.
        Wire clip;
        clip.record(28,
                    state({}, {arraySection(1,
                                            std::array<D9CCommandChunkWireRenderState, 3>{
                                                {{136, 1}, {152, 1}, {174, 0}}}),
                               section(12, D9CCommandChunkWireClipPlane{0, 0, {1, 0, 0, 0.5f}})}));
        clear(clip, 1, 0xff102030);
        emit(clip);
        const auto clipped = verify("programmable-VS-halfpixel-clip-tail", direct, clip);
        pixel(clipped, 3, 8, 0xff102030);
        pixel(clipped, 12, 8, colors[0]);

        // DF24 + Fetch4 ('GET4' in SAMP_MIPMAP_LOD_BIAS + POINT mag filter):
        // Verify DirectWire sets BOTH fetch4SamplerMask and sampledDepthTextureMask
        // so depth2d<float>::gather executes cleanly with alpha == 0.5 depth
        // rather than falling back to color gather or scalar-depth (alpha=1) widening.
        auto* df24Texture = dxmt9c_device_create_texture_shared(direct.device, 4, 4, 1, 2,
                                                                0x34324644u, 0, nullptr, nullptr);
        check(df24Texture, "DF24 Fetch4 texture");
        auto* df24Surface = dxmt9c_texture_get_surface_level(df24Texture, 0, nullptr);
        check(df24Surface, "DF24 Fetch4 surface");
        Wire initDf24;
        const auto df24SurfH = initDf24.handle(df24Surface->wireIdentity);
        initDf24.record(
            28, state({}, {section(8, D9CCommandChunkWireDepthStencilBinding{1, df24SurfH})}));
        clear(initDf24, 2, 0, 0.5f);
        initDf24.record(28,
                        state({}, {section(8, D9CCommandChunkWireDepthStencilBinding{1, kNull})}));
        direct.submit(initDf24);

        Wire fetch4Draw;
        clear(fetch4Draw, 1, 0xff102030);
        const auto df24TexH = fetch4Draw.handle(df24Texture->wireIdentity);
        fetch4Draw.record(
            28,
            state({}, {section(1, D9CCommandChunkWireRenderState{152, 0}),  // CLIPPLANEENABLE = 0
                       section(2, D9CCommandChunkWireTextureBinding{0, 1, df24TexH, 0}),
                       arraySection(14,
                                    std::array<D9CDrawPacketSamplerState, 2>{
                                        {{0, 5, 1u},              // SAMP_MAG_FILTER = POINT
                                         {0, 8, 0x34544547u}}}),  // SAMP_MIPMAP_LOD_BIAS = 'GET4'
                       section(10, D9CRect{0, 0, int(kSize), int(kSize)})}));
        emit(fetch4Draw);
        const auto fetch4Pixels = verify("df24-fetch4-depth2d-gather", direct, fetch4Draw);
        // Depth 0.5 -> ~0x80 across all 4 gathered channels (specifically alpha ~= 0x80, not 0xff).
        const auto pOff = (8u * kSize + 8u) * 4u;
        for (unsigned ch = 0; ch < 4u; ++ch) {
          check(fetch4Pixels[pOff + ch] >= 126 && fetch4Pixels[pOff + ch] <= 129,
                "DF24 Fetch4 must gather 0.5 depth into all 4 channels including alpha");
        }

        // Programmable PS D3DRS_POINTSPRITEENABLE ([[point_coord]]) + PointList <-> TriangleList
        // topology transition pipeline dirtying. Uses vsA (oT0 = c1 = (0.5, 0.5, 0, 1)) and
        // psPointSprite (dcl t0.xyzw; mov oC0, t0; end) so point sprites output [[point_coord]]
        // (R,G gradient across the 16x16 point) while TriangleList outputs c1 (uniform 0.5,0.5,0,1).
        const std::array<unsigned, 8> psPointSpriteCode{0xffff0200, 0x0200001f, 0x80000000,
                                                        0xb00f0000, 0x02000001, 0x800f0800,
                                                        0xb0e40000, 0xffff};
        auto* psPointSprite =
            dxmt9c_device_create_pixel_shader(direct.device, psPointSpriteCode.data(), nullptr);
        check(psPointSprite, "programmable PS point sprite shader");
        const std::array<D9CVertexElement, 2> xyzDeclElems{{
            {0, 0, 2 /*D3DDECLTYPE_FLOAT3*/, 0, 0 /*POSITION*/, 0},
            {0xff, 0, 17 /*D3DDECLTYPE_UNUSED*/, 0, 0, 0},
        }};
        auto* xyzDecl =
            dxmt9c_device_create_vertex_declaration(direct.device, xyzDeclElems.data(), nullptr);
        check(xyzDecl, "XYZ vertex declaration");

        const auto emitSinglePoint = [&](Wire& wire) {
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 1;  // D3DPT_POINTLIST
          h.primitiveCount = 1;
          h.stride = 3 * sizeof(float);
          auto vertices = arraySection(25, std::array<float, 3>{0.0f, 0.0f, 0.5f});
          vertices.elementSize = 1;
          vertices.count = vertices.bytes.size();
          wire.record(3, state(h, {vertices}));
        };
        const auto emitXyzFullscreenTri = [&](Wire& wire) {
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;  // D3DPT_TRIANGLELIST
          h.primitiveCount = 1;
          h.stride = 3 * sizeof(float);
          auto vertices = arraySection(
              25, std::array<float, 9>{-1.0f, -1.0f, 0.5f, 3.0f, -1.0f, 0.5f, -1.0f, 3.0f, 0.5f});
          vertices.elementSize = 1;
          vertices.count = vertices.bytes.size();
          wire.record(3, state(h, {vertices}));
        };
        const auto checkCornerGradient = [&](const std::vector<unsigned char>& bytes,
                                             const char* label) {
          const unsigned tl = (1u * kSize + 1u) * 4u;
          const unsigned br = (14u * kSize + 14u) * 4u;
          check(bytes[tl + 2] < 40 && bytes[tl + 1] < 40 && bytes[tl + 0] == 0 &&
                    bytes[tl + 3] == 255,
                label);
          check(bytes[br + 2] > 210 && bytes[br + 1] > 210 && bytes[br + 0] == 0 &&
                    bytes[br + 3] == 255,
                label);
        };
        const auto checkFlatHalfOrange = [&](const std::vector<unsigned char>& bytes,
                                             const char* label) {
          for (const auto [px, py] :
               std::array<std::pair<unsigned, unsigned>, 2>{{{1, 1}, {14, 14}}}) {
            const unsigned off = (py * kSize + px) * 4u;
            check(bytes[off + 2] >= 126 && bytes[off + 2] <= 129 && bytes[off + 1] >= 126 &&
                      bytes[off + 1] <= 129 && bytes[off + 0] == 0 && bytes[off + 3] == 255,
                  label);
          }
        };

        Wire pointSpriteDraw;
        clear(pointSpriteDraw, 1, 0xff102030);
        const auto vsAHandle = pointSpriteDraw.handle(vsA->wireIdentity);
        const auto psSpriteHandle = pointSpriteDraw.handle(psPointSprite->wireIdentity);
        const auto xyzDeclHandle = pointSpriteDraw.handle(xyzDecl->wireIdentity);
        const unsigned pointSize16 = std::bit_cast<unsigned>(16.0f);
        pointSpriteDraw.record(
            28, state({}, {arraySection(4,
                                        std::array<D9CCommandChunkWireShaderBinding, 2>{
                                            {{0, 1, vsAHandle, 0}, {1, 1, psSpriteHandle, 0}}}),
                           section(5, D9CCommandChunkWireVertexInput{1, 1, 0, xyzDeclHandle}),
                           arraySection(1, std::array<D9CCommandChunkWireRenderState, 3>{
                                               {{156, 1u},           // RS_POINT_SPRITE_ENABLE
                                                {154, pointSize16},  // RS_POINTSIZE
                                                {174, 0u}}})}));     // RS_SCISSOR_TEST_ENABLE
        emitSinglePoint(pointSpriteDraw);
        const auto spritePixels =
            verify("programmable-ps-point-sprite-point-coord", direct, pointSpriteDraw);
        checkCornerGradient(spritePixels,
                            "programmable PS point sprite must interpolate [[point_coord]]");

        // Switch PointList -> TriangleList with NO render-state or shader change.
        Wire triAfterPoint;
        clear(triAfterPoint, 1, 0xff102030);
        emitXyzFullscreenTri(triAfterPoint);
        const auto triPixels =
            verify("point-sprite-to-triangle-topology-switch", direct, triAfterPoint);
        checkFlatHalfOrange(triPixels,
                            "TriangleList after PointList must restore stage-in texcoord (c1)");

        // Switch TriangleList -> PointList with NO render-state or shader change.
        Wire pointAfterTri;
        clear(pointAfterTri, 1, 0xff102030);
        emitSinglePoint(pointAfterTri);
        const auto spriteAgainPixels =
            verify("triangle-to-point-sprite-topology-switch", direct, pointAfterTri);
        checkCornerGradient(
            spriteAgainPixels,
            "PointList after TriangleList must re-enable [[point_size]] and [[point_coord]]");

        Wire restore;
        restore.record(
            28,
            state({},
                  {arraySection(1,
                                std::array<D9CCommandChunkWireRenderState, 3>{
                                    {{152, 0u}, {156, 0u}, {154, std::bit_cast<unsigned>(1.0f)}}}),
                   arraySection(
                       14, std::array<D9CDrawPacketSamplerState, 2>{{{0, 5, 1u}, {0, 8, 0u}}})}));
        bind(restore, direct);
        direct.submit(restore);
        dxmt9c_vdecl_release(xyzDecl);
        dxmt9c_shader_release(psPointSprite);
        dxmt9c_surface_release(df24Surface);
        dxmt9c_texture_release(df24Texture);

        for (auto* texture : textures)
          dxmt9c_texture_release(texture);
        for (auto* shader : {vsA, vsB, psA, psB})
          dxmt9c_shader_release(shader);
      }
      for (unsigned opcode : {3u, 1u, 2u, 4u}) {
        for (bool fan : {false, true}) {
          Wire b;
          bind(b, direct);
          clear(b, 1, 0xff102030);
          draw(b, direct, opcode, 0xff336699, fan);
          const auto label =
              std::string("draw-") + std::to_string(opcode) + (fan ? "-fan" : "-list");
          const auto bytes = verify(label.c_str(), direct, b, opcode == 4);
          check(bytes[0] == 0x99 && bytes[1] == 0x66 && bytes[2] == 0x33 && bytes[3] == 0xff,
                "known FFP diffuse pixel rejects a vacuous black image");
        }
      }
      {
        // Bounded A/B/A refinement oracle: compare partial-dirty draws in
        // one pass against re-projecting the complete binding state each draw.
        // Each stripe preserves an intermediate observation, not just the tail.
        const std::array<unsigned, 5> code{0xffff0200, 0x02000001, 0x800f0800, 0xa0e40000, 0xffff};
        auto* ps = dxmt9c_device_create_pixel_shader(direct.device, code.data(), nullptr);
        check(ps, "partial-dirty pixel shader");
        std::vector<unsigned char> reference;
        for (bool full : {true, false}) {
          Wire w;
          bind(w, direct);
          clear(w, 1, 0xff102030);
          for (unsigned step = 0; step < 8; ++step) {
            if (full) bind(w, direct);
            // FFP -> PS -> FFP, including constant-only and sampler-only
            // changes while the shader and captured VB remain unchanged.
            const bool programmable = step >= 2 && step < 6;
            if (full || step == 0 || step == 2 || step == 6) {
              const auto shader = programmable ? w.handle(ps->wireIdentity) : kNull;
              w.record(28,
                       state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, shader, 0})}));
            }
            if (full || step == 0 || step == 4 || step == 5)
              w.record(
                  28,
                  state({}, {section(14, D9CDrawPacketSamplerState{0, 5, step == 4 ? 2u : 1u})}));
            std::vector<std::byte> constants;
            append(constants, D9CCommandChunkWireSetConst{0, 1});
            append(constants,
                   step == 3 ? std::array<float, 4>{0, 1, 0, 1} : std::array<float, 4>{1, 0, 0, 1});
            if (full || step == 2 || step == 3 || step == 4) w.record(17, constants);
            w.record(
                28,
                state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                           section(10, D9CRect{int(step * 2), 0, int(step * 2 + 2), int(kSize)})}));
            if (full || step == 0)
              draw(w, direct, 1);
            else {
              D9CCommandChunkWireDrawHeader h{};
              h.primitiveType = 4;
              h.primitiveCount = 1;
              w.record(1, state(h, {}));
            }
          }
          auto bytes = verify(full ? "partial-dirty-reference" : "partial-dirty-cached", direct, w);
          for (unsigned step = 0; step < 8; ++step)
            pixel(bytes, step * 2, 0,
                  step < 2 || step >= 6 ? 0xff336699 : (step == 3 ? 0xff00ff00 : 0xffff0000));
          if (full)
            reference = std::move(bytes);
          else
            check(bytes == reference, "partial-dirty full-state pixel parity");
        }
        dxmt9c_shader_release(ps);
      }
      for (bool wide : {false, true}) {
        Wire b;
        bind(b, direct);
        clear(b, 1, 0);
        draw(b, direct, 2, 0xff336699, false, wide);
        pixel(verify(wide ? "IB32" : "IB16", direct, b), 0, 0, 0xff336699);
      }
      for (unsigned mode = 0; mode < 5; ++mode) {
        Wire b;
        const auto scene = [&](Wire& w, Fixture& f) {
          bind(w, f);
          clear(w, 1, 0xff102030);
          if (mode == 0) clear(w, 1, 0xffabcdef, 1, 0, true);
          if (mode == 1) {
            w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                    section(10, D9CRect{4, 4, 12, 12})}));
            clear(w, 1, 0xffabcdef);
          }
          if (mode >= 2) {
            const auto ds = w.handle(f.depth->wireIdentity);
            w.record(28, state({}, {section(8, D9CCommandChunkWireDepthStencilBinding{1, ds})}));
            clear(w, 7, 0xff102030, .25f, 3);
            if (mode == 2) clear(w, 2, 0, .75f);
            if (mode == 3) clear(w, 4, 0, 1, 7);
            if (mode == 4) clear(w, 1, 0xffabcdef);
            w.record(28, state({}, {arraySection(1, std::array<D9CCommandChunkWireRenderState, 3>{
                                                        {{7, 1}, {14, 0}, {23, 2}}})}));
            draw(w, f);
          }
        };
        scene(b, direct);
        const auto label = "clear-preservation-" + std::to_string(mode);
        const auto pixels = verify(label.c_str(), direct, b);
        if (mode == 1) {
          // A26 (Wine visual.c:1323-1375): D3D9 Clear honors D3DRS_SCISSORTESTENABLE.
          pixel(pixels, 0, 0, 0xff102030);
          pixel(pixels, 8, 8, 0xffabcdef);
        }
        if (mode == 2) pixel(pixels, 8, 8, 0xff336699);
        if (mode == 3) pixel(pixels, 0, 0, 0xff102030);
        if (mode == 4) pixel(pixels, 0, 0, 0xffabcdef);
        if (mode == 0) {
          check(pixels[0] == 0x30 && pixels[1] == 0x20 && pixels[2] == 0x10,
                "partial clear preserves outside");
          const auto center = (8 * kSize + 8) * 4;
          check(pixels[center] == 0xef && pixels[center + 1] == 0xcd && pixels[center + 2] == 0xab,
                "partial clear changes inside");
        }
      }
      for (unsigned mode : {0u, 1u}) {
        Wire b;
        const auto scene = [&](Wire& w, Fixture& f) {
          bind(w, f);
          clear(w, 1, 0xff102030);
          if (mode == 0) {
            w.record(28, state({}, {section(9, D9CViewport{4, 4, 8, 8, 0, 1})}));
            clear(w, 1, 0xffabcdef, 1, 0, true);
          } else {
            w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                    section(10, D9CRect{4, 4, 12, 12})}));
            draw(w, f);
          }
        };
        scene(b, direct);
        const auto bytes = verify(mode ? "scissored-draw" : "viewport-clear", direct, b);
        check(bytes[0] == 0x30, "outside viewport/scissor preserved");
        check(bytes[(8 * kSize + 8) * 4] == (mode ? 0x99 : 0xef), "inside region changed");
      }
      for (unsigned model : {2u, 3u}) {
        // Project-authored mov oC0,c0; standalone SET_PS_CONST_F records
        // deliberately restore A after B across COLOR_FILL pass barriers.
        const std::array<unsigned, 5> code{0xffff0000u | (model << 8), 0x02000001, 0x800f0800,
                                           0xa0e40000, 0xffff};
        auto* psB = dxmt9c_device_create_pixel_shader(direct.device, code.data(), nullptr);
        check(psB, "SM2/3 pixel shader");
        Wire b;
        const auto scene = [&](Wire& w, Fixture& f, D9CShader* ps) {
          bind(w, f);
          const auto shader = w.handle(ps->wireIdentity);
          w.record(28, state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, shader, 0})}));
          clear(w, 1, 0);
          for (unsigned generation : {0u, 1u, 0u}) {
            std::vector<std::byte> constants;
            append(constants, D9CCommandChunkWireSetConst{0, 1});
            append(constants, generation ? std::array<float, 4>{0, 1, 0, 1}
                                         : std::array<float, 4>{1, 0, 0, 1});
            w.record(17, constants);
            const auto rt = w.handle(f.target->wireIdentity);
            w.record(23, D9CCommandChunkWireColorFill{rt, 0xff000000, 1, 0, {15, 15, 16, 16}});
            draw(w, f);
          }
        };
        scene(b, direct, psB);
        const auto bytes = verify(model == 2 ? "SM2-A-B-A-reopen" : "SM3-A-B-A-reopen", direct, b);
        check(bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 255, "PS A restored");
        dxmt9c_shader_release(psB);
      }
      {
        Wire b;
        const auto scene = [&](Wire& w, Fixture& f) {
          bind(w, f);
          clear(w, 1, 0xff102030);
          w.record(28, state({}, {section(9, D9CViewport{4, 4, 8, 8, 0, 1})}));
          clear(w, 1, 0xffabcdef);
        };
        scene(b, direct);
        const auto bytes = verify("viewport-only-clear", direct, b);
        pixel(bytes, 0, 0, 0xff102030);
        pixel(bytes, 8, 8, 0xffabcdef);
      }
      {
        auto* dt = dxmt9c_device_create_render_target(direct.device, kSize, kSize, 21, 0, 0, 0,
                                                      nullptr, nullptr);
        check(dt, "blit intermediate targets");
        Wire b;
        const auto scene = [&](Wire& w, Fixture& f, D9CSurface* temp) {
          bind(w, f);
          clear(w, 1, 0xff102030);
          const auto fill = w.handle(temp->wireIdentity);
          w.record(23, D9CCommandChunkWireColorFill{fill, 0xffabcdef, 0, 0, {}});
          const auto src = w.handle(temp->wireIdentity);
          const auto dst = w.handle(f.target->wireIdentity);
          w.record(22, D9CCommandChunkWireStretchRect{
                           src, dst, 1, 1, 1, 0, {0, 0, 8, 8}, {4, 4, 12, 12}});
        };
        scene(b, direct, dt);
        const auto pixels = verify("color-fill-scaled-stretch", direct, b);
        pixel(pixels, 0, 0, 0xff102030);
        pixel(pixels, 8, 8, 0xffabcdef);
        dxmt9c_surface_release(dt);
      }
      {
        auto* dt = dxmt9c_device_create_texture_shared(direct.device, kSize, kSize, 0, 0x401, 21, 0,
                                                       nullptr, nullptr);
        check(dt, "alias textures");
        auto* ds = dxmt9c_texture_get_surface_level(dt, 0, nullptr);
        check(ds, "mip-zero surface aliases");
        struct TexturedVertex {
          float x, y, z, rhw;
          unsigned color;
          float u, v;
        };
        Wire b;
        const auto scene = [&](Wire& w, Fixture& f, D9CTexture* texture, D9CSurface* alias) {
          bind(w, f);
          const auto rt = w.handle(alias->wireIdentity);
          w.record(28,
                   state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rt, 0})}));
          clear(w, 1, 0xff102030);
          draw(w, f, 3, 0xff102030);
          clear(w, 1, 0xffabcdef, 1, 0, true);
          const auto destination = w.handle(f.target->wireIdentity);
          const auto sample = w.handle(texture->wireIdentity);
          w.record(
              28,
              state({}, {section(2, D9CCommandChunkWireTextureBinding{0, 1, sample, 0}),
                         section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                         section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, destination, 0}),
                         arraySection(13,
                                      std::array<D9CDrawPacketTextureStageState, 4>{
                                          {{0, 1, 2}, {0, 2, 2}, {0, 4, 2}, {0, 5, 2}}}),
                         arraySection(14, std::array<D9CDrawPacketSamplerState, 3>{
                                              {{0, 5, 1}, {0, 6, 1}, {0, 7, 0}}})}));
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 1;
          h.stride = sizeof(TexturedVertex);
          auto vertices =
              arraySection(25, std::array<TexturedVertex, 3>{{{-1, -1, .5f, 1, 0xffffffff, 0, 0},
                                                              {33, -1, .5f, 1, 0xffffffff, 2, 0},
                                                              {-1, 33, .5f, 1, 0xffffffff, 0, 2}}});
          vertices.elementSize = 1;
          vertices.count = vertices.bytes.size();
          w.record(3, state(h, {vertices}));
          const auto mip = w.handle(texture->wireIdentity);
          w.record(30, D9CCommandChunkWireGenerateMipmaps{mip});
        };
        scene(b, direct, dt, ds);
        const auto bytes = verify("alias-RT-to-texture-FFP-mipmaps", direct, b);
        check(bytes[0] != bytes[(8 * kSize + 8) * 4], "sampled nonuniform texture pattern");
        dxmt9c_surface_release(ds);
        dxmt9c_texture_release(dt);
      }
      {
        const auto resources = [](Fixture& f) {
          std::array<D9CTexture*, 2> textures{
              dxmt9c_device_create_texture_shared(f.device, kSize, kSize, 1, 0, 21, 2, nullptr,
                                                  nullptr),
              dxmt9c_device_create_texture_shared(f.device, kSize, kSize, 1, 0, 21, 0, nullptr,
                                                  nullptr)};
          check(textures[0] && textures[1], "update textures");
          D9CLockedRect lock{};
          check(dxmt9c_texture_lock_rect(textures[0], 0, &lock, nullptr, 0) == 0,
                "source texture lock");
          for (unsigned y = 0; y < kSize; ++y)
            for (unsigned x = 0; x < kSize; ++x) {
              const unsigned color = (x < 8) ? 0xff123456 : 0xffabcdef;
              std::memcpy(static_cast<std::byte*>(lock.bits) + y * lock.pitch + x * 4, &color, 4);
            }
          check(dxmt9c_texture_unlock_rect(textures[0], 0) == 0, "source texture unlock");
          return textures;
        };
        const auto d = resources(direct);
        auto* ds = dxmt9c_texture_get_surface_level(d[0], 0, nullptr);
        auto* dd = dxmt9c_texture_get_surface_level(d[1], 0, nullptr);
        check(ds && dd, "update surface levels");
        for (unsigned type : {24u, 25u}) {
          Wire b;
          const auto scene = [&](Wire& w, Fixture& f, const std::array<D9CTexture*, 2>& textures,
                                 D9CSurface* source, D9CSurface* destination) {
            bind(w, f);
            clear(w, 1, 0);
            if (type == 24) {
              const auto src = w.handle(textures[0]->wireIdentity);
              const auto dst = w.handle(textures[1]->wireIdentity);
              w.record(24, D9CCommandChunkWireUpdateTexture{src, dst});
              const auto from = w.handle(destination->wireIdentity);
              const auto to = w.handle(f.target->wireIdentity);
              w.record(22, D9CCommandChunkWireStretchRect{from, to, 0, 0, 1, 0, {}, {}});
            } else {
              const auto src = w.handle(source->wireIdentity);
              const auto dst = w.handle(f.target->wireIdentity);
              w.record(25, D9CCommandChunkWireUpdateSurface{src, dst, 0, 0, {}, {}});
            }
          };
          scene(b, direct, d, ds, dd);
          const auto pixels = verify(type == 24 ? "update-texture" : "update-surface", direct, b);
          pixel(pixels, 2, 8, 0xff123456);
          pixel(pixels, 12, 8, 0xffabcdef);
        }
        for (auto* surface : {ds, dd})
          dxmt9c_surface_release(surface);
        for (auto* texture : d)
          dxmt9c_texture_release(texture);
      }
      // Query scopes use real Metal visibility storage, not a CPU draw count.
      {
        Wire b;
        const auto scene = [&](Wire& w, Fixture& f) {
          bind(w, f);
          clear(w, 1, 0);
          const auto begin = w.handle(f.occlusion->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{begin, 2});
          draw(w, f);
          const auto end = w.handle(f.occlusion->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{end, 1});
          const auto event = w.handle(f.event->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{event, 1});
        };
        scene(b, direct);
        pixel(verify("event-occlusion", direct, b), 8, 8, 0xff336699);
        unsigned event = 0, samples = 0;
        check(dxmt9c_query_get_data_wait_hint(direct.event, &event, sizeof(event), 1, nullptr,
                                              nullptr, nullptr) == 0 &&
                  event == 0,
              "event completion preserves reference output contract");
        check(dxmt9c_query_get_data_wait_hint(direct.occlusion, &samples, sizeof(samples), 1,
                                              nullptr, nullptr, nullptr) == 0 &&
                  samples == kSize * kSize,
              "exact full-screen GPU visibility count");
      }
      // Non-blocking query poll: FLUSH makes forward progress without manual drainDirectQueue,
      // and re-issuing an occlusion query never exposes the prior issue's stale result.
      {
        Fixture asyncFixture;
        Wire fullDraw;
        bind(fullDraw, asyncFixture);
        clear(fullDraw, 1, 0);
        const auto begin1 = fullDraw.handle(asyncFixture.occlusion->wireIdentity);
        fullDraw.record(26, D9CCommandChunkWireQueryIssue{begin1, 2});
        draw(fullDraw, asyncFixture);
        const auto end1 = fullDraw.handle(asyncFixture.occlusion->wireIdentity);
        fullDraw.record(26, D9CCommandChunkWireQueryIssue{end1, 1});
        const auto ev1 = fullDraw.handle(asyncFixture.event->wireIdentity);
        fullDraw.record(26, D9CCommandChunkWireQueryIssue{ev1, 1});
        asyncFixture.commitAsync(fullDraw);

        unsigned samples = 0xdeadbeefu, ev = 0xbaadf00du;
        int hrOcc = 1, hrEv = 1;
        for (unsigned spin = 0; spin < 10000 && (hrOcc == 1 || hrEv == 1); ++spin) {
          if (hrOcc == 1) {
            samples = 0xdeadbeefu;
            hrOcc = dxmt9c_query_get_data_wait_hint(asyncFixture.occlusion, &samples,
                                                    sizeof(samples), 1, nullptr, nullptr, nullptr);
            if (hrOcc == 1) check(samples == 0xdeadbeefu, "async occlusion S_FALSE preserves out");
          }
          if (hrEv == 1) {
            ev = 0xbaadf00du;
            hrEv = dxmt9c_query_get_data_wait_hint(asyncFixture.event, &ev, sizeof(ev), 1, nullptr,
                                                   nullptr, nullptr);
            if (hrEv == 1) check(ev == 0xbaadf00du, "async event S_FALSE preserves out");
          }
          if (hrOcc == 1 || hrEv == 1) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
        }
        check(hrOcc == 0 && samples == kSize * kSize,
              "async FLUSH poll resolves full-screen occlusion without manual drain");
        check(hrEv == 0 && ev == 0xbaadf00du,
              "async FLUSH poll resolves event and preserves caller storage");

        // Re-issue the SAME occlusion query with 0 draws; poll without flush first to ensure
        // pending re-issue does not leak the prior issue's kSize * kSize sample count.
        Wire emptyDraw;
        bind(emptyDraw, asyncFixture);
        clear(emptyDraw, 1, 0);
        const auto begin2 = emptyDraw.handle(asyncFixture.occlusion->wireIdentity);
        emptyDraw.record(26, D9CCommandChunkWireQueryIssue{begin2, 2});
        const auto end2 = emptyDraw.handle(asyncFixture.occlusion->wireIdentity);
        emptyDraw.record(26, D9CCommandChunkWireQueryIssue{end2, 1});
        asyncFixture.commitAsync(emptyDraw);

        unsigned early = 0xdeadbeefu;
        const int hrNoFlush = dxmt9c_query_get_data_wait_hint(
            asyncFixture.occlusion, &early, sizeof(early), 0, nullptr, nullptr, nullptr);
        if (hrNoFlush == 1) {
          check(early == 0xdeadbeefu, "re-issued non-flush S_FALSE preserves caller sentinel");
        } else {
          check(hrNoFlush == 0 && early == 0,
                "re-issued completed poll never leaks prior issue samples");
        }
        unsigned samples2 = 0xdeadbeefu;
        int hrOcc2 = 1;
        for (unsigned spin = 0; spin < 10000 && hrOcc2 == 1; ++spin) {
          samples2 = 0xdeadbeefu;
          hrOcc2 = dxmt9c_query_get_data_wait_hint(asyncFixture.occlusion, &samples2,
                                                   sizeof(samples2), 1, nullptr, nullptr, nullptr);
          if (hrOcc2 == 1) {
            check(samples2 == 0xdeadbeefu, "re-issued FLUSH S_FALSE preserves out");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
        }
        check(hrOcc2 == 0 && samples2 == 0,
              "re-issued empty occlusion query resolves to 0 samples");

        // Shared progress + wait hint contract: pending polls return valid hint,
        // and shared progress reaching target leads to S_OK on re-query.
        uint64_t sharedAddr = 0;
        check(dxmt9c_device_get_shared_progress(asyncFixture.device, &sharedAddr) == 0 &&
                  sharedAddr != 0,
              "device exposes shared progress table address");
        const auto* sharedProgress = reinterpret_cast<const D9CSharedQueueProgress*>(
            static_cast<std::uintptr_t>(sharedAddr));
        Wire hintDraw;
        bind(hintDraw, asyncFixture);
        clear(hintDraw, 1, 0);
        const auto beginHint = hintDraw.handle(asyncFixture.occlusion->wireIdentity);
        hintDraw.record(26, D9CCommandChunkWireQueryIssue{beginHint, 2});
        draw(hintDraw, asyncFixture);
        const auto endHint = hintDraw.handle(asyncFixture.occlusion->wireIdentity);
        hintDraw.record(26, D9CCommandChunkWireQueryIssue{endHint, 1});
        asyncFixture.commitAsync(hintDraw);

        uint64_t waitTarget = 0;
        uint32_t waitKind = 0;
        uint32_t waitEpoch = 0;
        unsigned hintSamples = 0;
        int hrHint = dxmt9c_query_get_data_wait_hint(asyncFixture.occlusion, &hintSamples,
                                                     sizeof(hintSamples), 1, &waitTarget, &waitKind,
                                                     &waitEpoch);
        check(hrHint == 0 || hrHint == 1, "wait_hint returns S_OK or S_FALSE");
        if (hrHint == 1) {
          check(waitKind == 1u || waitKind == 2u, "pending wait_hint sets waitKind");
          check(waitTarget != 0u, "pending wait_hint sets nonzero waitTarget");
          for (unsigned spin = 0; spin < 10000; ++spin) {
            const uint64_t cur =
                waitKind == 1u ? __atomic_load_n(&sharedProgress->encodedOrdinal, __ATOMIC_ACQUIRE)
                               : __atomic_load_n(&sharedProgress->completedSeqId, __ATOMIC_ACQUIRE);
            if (cur >= waitTarget && hrHint == 1) {
              hrHint = dxmt9c_query_get_data_wait_hint(asyncFixture.occlusion, &hintSamples,
                                                       sizeof(hintSamples), 1, &waitTarget,
                                                       &waitKind, &waitEpoch);
              if (hrHint == 0) break;
            }
            if (hrHint == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
        }
        check(hrHint == 0 && hintSamples == kSize * kSize,
              "wait_hint + shared progress resolves exact occlusion sample count");
      }
      {
        // Unused texture slot aliasing active RT must NOT split render pass,
        // while sampling that aliased slot MUST split cleanly.
        Fixture aliasFixture;
        auto* rtTex = dxmt9c_device_create_texture_shared(aliasFixture.device, kSize, kSize, 1,
                                                          0x401, 21, 0, nullptr, nullptr);
        auto* rtDstTex = dxmt9c_device_create_texture_shared(aliasFixture.device, kSize, kSize, 1,
                                                             0x401, 21, 0, nullptr, nullptr);
        auto* texOther = dxmt9c_device_create_texture_shared(aliasFixture.device, 1, 1, 1, 0, 21, 1,
                                                             nullptr, nullptr);
        check(rtTex && rtDstTex && texOther, "sampled-mask hazard test textures");
        auto* rtSurf = dxmt9c_texture_get_surface_level(rtTex, 0, nullptr);
        auto* rtDstSurf = dxmt9c_texture_get_surface_level(rtDstTex, 0, nullptr);
        check(rtSurf && rtDstSurf, "sampled-mask hazard RT surfaces");
        D9CLockedRect lock{};
        check(dxmt9c_texture_lock_rect(texOther, 0, &lock, nullptr, 0) == 0, "other tex lock");
        const unsigned green = 0xff00ff00u;
        std::memcpy(lock.bits, &green, 4);
        check(dxmt9c_texture_unlock_rect(texOther, 0) == 0, "other tex unlock");

        // psS0 samples only s0 (`dcl t0; dcl_2d s0; texld r0, t0, s0; mov oC0, r0`).
        const std::array<unsigned, 15> psS0Code{0xffff0200, 0x0200001f, 0x80000000, 0xb0030000,
                                                0x0200001f, 0x90000000, 0xa00f0800, 0x03000042,
                                                0x800f0000, 0xb0e40000, 0xa0e40800, 0x02000001,
                                                0x800f0800, 0x80e40000, 0xffff};
        // psS0Mrt samples only s0 and writes oC0 + oC1.
        const std::array<unsigned, 18> psS0MrtCode{
            0xffff0200, 0x0200001f, 0x80000000, 0xb0030000, 0x0200001f, 0x90000000,
            0xa00f0800, 0x03000042, 0x800f0000, 0xb0e40000, 0xa0e40800, 0x02000001,
            0x800f0800, 0x80e40000, 0x02000001, 0x800f0801, 0x80e40000, 0xffff};
        // psS3 samples s3 and writes oC0 + oC1 (`dcl t0; dcl_2d s3; texld r0, t0, s3; mov oC0, r0; mov oC1, r0`).
        const std::array<unsigned, 18> psS3Code{
            0xffff0200, 0x0200001f, 0x80000000, 0xb0030000, 0x0200001f, 0x90000000,
            0xa00f0803, 0x03000042, 0x800f0000, 0xb0e40000, 0xa0e40803, 0x02000001,
            0x800f0800, 0x80e40000, 0x02000001, 0x800f0801, 0x80e40000, 0xffff};
        const std::array<unsigned, 11> vsNoTexCode{0xfffe0300, 0x0200001f, 0x80000000, 0x900f0000,
                                                   0x0200001f, 0x80000000, 0xe00f0000, 0x02000001,
                                                   0xe00f0000, 0x90e40000, 0x0000ffff};
        const std::array<unsigned, 21> vsTexS0Code{
            0xfffe0300, 0x0200001f, 0x80000000, 0x900f0000, 0x0200001f, 0x80000005, 0x900f0001,
            0x0200001f, 0x90000000, 0xa00f0800, 0x0200001f, 0x80000000, 0xe00f0000, 0x0300005f,
            0x800f0000, 0x90e40001, 0xa0e40800, 0x02000001, 0xe00f0000, 0x90e40000, 0x0000ffff};
        auto* psS0 =
            dxmt9c_device_create_pixel_shader(aliasFixture.device, psS0Code.data(), nullptr);
        auto* psS0Mrt =
            dxmt9c_device_create_pixel_shader(aliasFixture.device, psS0MrtCode.data(), nullptr);
        auto* psS3 =
            dxmt9c_device_create_pixel_shader(aliasFixture.device, psS3Code.data(), nullptr);
        auto* vsNoTex =
            dxmt9c_device_create_vertex_shader(aliasFixture.device, vsNoTexCode.data(), nullptr);
        auto* vsTexS0 =
            dxmt9c_device_create_vertex_shader(aliasFixture.device, vsTexS0Code.data(), nullptr);
        check(psS0 && psS0Mrt && psS3 && vsNoTex && vsTexS0, "sampled-mask test shaders");

        struct TexVertex {
          float x, y, z, rhw;
          unsigned color;
          float u, v;
        };
        const auto emitQuad = [&](Wire& w, int left, int right) {
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 1;
          h.stride = sizeof(TexVertex);
          auto vertices =
              arraySection(25, std::array<TexVertex, 3>{{{-1, -1, .5f, 1, 0xffffffff, 0, 0},
                                                         {33, -1, .5f, 1, 0xffffffff, 2, 0},
                                                         {-1, 33, .5f, 1, 0xffffffff, 0, 2}}});
          vertices.elementSize = 1;
          vertices.count = vertices.bytes.size();
          w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                  section(10, D9CRect{left, 0, right, int(kSize)})}));
          w.record(3, state(h, {vertices}));
        };

        // Case 1: psS0 + FFP disabled stage 1 + vsNoTex with rtTex in unused s3 and s16 -> NO split (1 pass).
        Wire wNoSplit;
        bind(wNoSplit, aliasFixture);
        const auto rtH = wNoSplit.handle(rtSurf->wireIdentity);
        const auto rtTexH = wNoSplit.handle(rtTex->wireIdentity);
        const auto otherH = wNoSplit.handle(texOther->wireIdentity);
        const auto ps0H = wNoSplit.handle(psS0->wireIdentity);
        const auto vsNoTexH = wNoSplit.handle(vsNoTex->wireIdentity);
        wNoSplit.record(
            28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                           arraySection(
                               2,
                               std::array<D9CCommandChunkWireTextureBinding, 3>{
                                   {{0, 1, otherH, 0}, {3, 1, rtTexH, 0}, {16, 1, rtTexH, 0}}}),
                           section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                           arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                               {{0, 1, vsNoTexH, 0}, {1, 1, ps0H, 0}}})}));
        clear(wNoSplit, 1, 0xff112233);
        emitQuad(wNoSplit, 0, 8);
        // Second draw in same pass with s3 + s16 still bound to rtTex -> must NOT split.
        emitQuad(wNoSplit, 8, int(kSize));
        // FFP draw with stage 1 disabled (ColorOp=Disable, AlphaOp=Disable) -> also must NOT split.
        const auto rtTexH_ffp = wNoSplit.handle(rtTex->wireIdentity);
        wNoSplit.record(
            28, state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, kNull, 0}),
                           section(2, D9CCommandChunkWireTextureBinding{1, 1, rtTexH_ffp, 0}),
                           arraySection(13, std::array<D9CDrawPacketTextureStageState, 4>{
                                                {{0, 1, 2}, {0, 4, 2}, {1, 1, 1}, {1, 4, 1}}})}));
        emitQuad(wNoSplit, 0, 4);
        const auto sBefore = direct_wire::directWireRenderPassAndGpuStatsForTest();
        aliasFixture.submit(wNoSplit);
        const auto sAfter = direct_wire::directWireRenderPassAndGpuStatsForTest();
        const auto noSplitPasses = sAfter[0] - sBefore[0];
        check(noSplitPasses == 1, "unused aliased s3/s16/disabled-FFP draws keep 1 render pass");
        check(sAfter[1] > sBefore[1], "DirectWire GPU CB timing counter recorded samples");
        check(sAfter[2] == sBefore[2], "zero GPU CB errors");

        // Case 2a: MRT writes RT0+RT1, then masks RT0 off (subset 0x2 <= 0x3) and samples
        // s3 == rtTex (PS) -> MUST split cleanly without same-draw RT+texture self-write UB.
        Wire wSplitPs;
        bind(wSplitPs, aliasFixture);
        const auto rtH2 = wSplitPs.handle(rtSurf->wireIdentity);
        const auto rtDstH2 = wSplitPs.handle(rtDstSurf->wireIdentity);
        const auto rtTexH2 = wSplitPs.handle(rtTex->wireIdentity);
        const auto otherH2 = wSplitPs.handle(texOther->wireIdentity);
        const auto ps0MrtH2 = wSplitPs.handle(psS0Mrt->wireIdentity);
        const auto vsNoTexH2 = wSplitPs.handle(vsNoTex->wireIdentity);
        wSplitPs.record(
            28,
            state({},
                  {arraySection(7,
                                std::array<D9CCommandChunkWireRenderTargetBinding, 2>{
                                    {{0, 1, rtH2, 0}, {1, 1, rtDstH2, 0}}}),
                   arraySection(
                       1, std::array<D9CCommandChunkWireRenderState, 2>{{{168, 0xf}, {190, 0xf}}}),
                   arraySection(2,
                                std::array<D9CCommandChunkWireTextureBinding, 3>{
                                    {{0, 1, otherH2, 0}, {3, 1, rtTexH2, 0}, {16, 1, rtTexH2, 0}}}),
                   section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                   arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                       {{0, 1, vsNoTexH2, 0}, {1, 1, ps0MrtH2, 0}}})}));
        clear(wSplitPs, 1, 0xff112233);
        emitQuad(wSplitPs, 0, 8);
        const auto ps3H2 = wSplitPs.handle(psS3->wireIdentity);
        wSplitPs.record(
            28,
            state({}, {arraySection(1, std::array<D9CCommandChunkWireRenderState, 2>{{{168, 0x0},
                                                                                      {190, 0xf}}}),
                       section(4, D9CCommandChunkWireShaderBinding{1, 1, ps3H2, 0})}));
        emitQuad(wSplitPs, 8, 12);
        const auto sBeforeSplitPs = direct_wire::directWireRenderPassAndGpuStatsForTest();
        aliasFixture.submit(wSplitPs);
        const auto sAfterSplitPs = direct_wire::directWireRenderPassAndGpuStatsForTest();
        const auto psSplitPasses = sAfterSplitPs[0] - sBeforeSplitPs[0];
        check(psSplitPasses == 2,
              "sampled aliased s3 triggers RAW hazard split without self-write");

        // Case 2b: Same MRT setup, then masks RT0 off and enables vsTexS0 (samples vertex
        // s16 == rtTex) -> MUST split cleanly without same-draw RT+texture self-write UB.
        Wire wSplitVs;
        bind(wSplitVs, aliasFixture);
        const auto rtH3 = wSplitVs.handle(rtSurf->wireIdentity);
        const auto rtDstH3 = wSplitVs.handle(rtDstSurf->wireIdentity);
        const auto rtTexH3 = wSplitVs.handle(rtTex->wireIdentity);
        const auto otherH3 = wSplitVs.handle(texOther->wireIdentity);
        const auto ps0MrtH3 = wSplitVs.handle(psS0Mrt->wireIdentity);
        const auto vsNoTexH3 = wSplitVs.handle(vsNoTex->wireIdentity);
        wSplitVs.record(
            28,
            state({},
                  {arraySection(7,
                                std::array<D9CCommandChunkWireRenderTargetBinding, 2>{
                                    {{0, 1, rtH3, 0}, {1, 1, rtDstH3, 0}}}),
                   arraySection(
                       1, std::array<D9CCommandChunkWireRenderState, 2>{{{168, 0xf}, {190, 0xf}}}),
                   arraySection(2,
                                std::array<D9CCommandChunkWireTextureBinding, 3>{
                                    {{0, 1, otherH3, 0}, {3, 1, rtTexH3, 0}, {16, 1, rtTexH3, 0}}}),
                   section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                   arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                       {{0, 1, vsNoTexH3, 0}, {1, 1, ps0MrtH3, 0}}})}));
        clear(wSplitVs, 1, 0xff112233);
        emitQuad(wSplitVs, 0, 8);
        const auto vsTexH3 = wSplitVs.handle(vsTexS0->wireIdentity);
        wSplitVs.record(
            28,
            state({}, {arraySection(1, std::array<D9CCommandChunkWireRenderState, 2>{{{168, 0x0},
                                                                                      {190, 0xf}}}),
                       section(4, D9CCommandChunkWireShaderBinding{0, 1, vsTexH3, 0})}));
        emitQuad(wSplitVs, 12, int(kSize));
        const auto sBeforeSplitVs = direct_wire::directWireRenderPassAndGpuStatsForTest();
        aliasFixture.submit(wSplitVs);
        const auto sAfterSplitVs = direct_wire::directWireRenderPassAndGpuStatsForTest();
        const auto vsSplitPasses = sAfterSplitVs[0] - sBeforeSplitVs[0];
        check(vsSplitPasses == 2,
              "sampled aliased vertex s16 triggers RAW hazard split without self-write");

        // Restore target before releasing fixture resources.
        Wire restoreAlias;
        bind(restoreAlias, aliasFixture);
        restoreAlias.record(
            28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{1, 1, kNull, 0}),
                           arraySection(1, std::array<D9CCommandChunkWireRenderState, 2>{
                                               {{168, 0xf}, {190, 0xf}}})}));
        aliasFixture.submit(restoreAlias);
        std::printf("PASS: sampled-texture-hazard-mask noSplitPasses=%llu psSplitPasses=%llu "
                    "vsSplitPasses=%llu gpuSamples=%llu\n",
                    static_cast<unsigned long long>(noSplitPasses),
                    static_cast<unsigned long long>(psSplitPasses),
                    static_cast<unsigned long long>(vsSplitPasses),
                    static_cast<unsigned long long>(sAfter[1] - sBefore[1]));
        ++scenarios;
        dxmt9c_shader_release(psS0);
        dxmt9c_shader_release(psS0Mrt);
        dxmt9c_shader_release(psS3);
        dxmt9c_shader_release(vsNoTex);
        dxmt9c_shader_release(vsTexS0);
        dxmt9c_surface_release(rtSurf);
        dxmt9c_surface_release(rtDstSurf);
        dxmt9c_texture_release(rtTex);
        dxmt9c_texture_release(rtDstTex);
        dxmt9c_texture_release(texOther);
      }
      {
        // WAR hazard test: an async GPU draw reading MANAGED texture `tex` followed
        // immediately by LockRect/UnlockRect overwrite must wait for `tex`'s GPU
        // completion before publishing the new bytes.
        Fixture warFixture;
        auto* tex = dxmt9c_device_create_texture_shared(warFixture.device, 1, 1, 1, 0, 21, 1,
                                                        nullptr, nullptr);
        auto* rtA = dxmt9c_device_create_render_target(warFixture.device, kSize, kSize, 21, 0, 0, 0,
                                                       nullptr, nullptr);
        auto* rtB = dxmt9c_device_create_render_target(warFixture.device, kSize, kSize, 21, 0, 0, 0,
                                                       nullptr, nullptr);
        check(tex && rtA && rtB, "WAR hazard test resources");
        const std::array<unsigned, 15> psTex0{0xffff0200, 0x0200001f, 0x80000000, 0xb0030000,
                                              0x0200001f, 0x90000000, 0xa00f0800, 0x03000042,
                                              0x800f0000, 0xb0e40000, 0xa0e40800, 0x02000001,
                                              0x800f0800, 0x80e40000, 0xffff};
        const std::array<unsigned, 11> vsPass{0xfffe0300, 0x0200001f, 0x80000000, 0x900f0000,
                                              0x0200001f, 0x80000000, 0xe00f0000, 0x02000001,
                                              0xe00f0000, 0x90e40000, 0x0000ffff};
        auto* ps = dxmt9c_device_create_pixel_shader(warFixture.device, psTex0.data(), nullptr);
        auto* vs = dxmt9c_device_create_vertex_shader(warFixture.device, vsPass.data(), nullptr);
        check(ps && vs, "WAR hazard shaders");

        auto writeTex = [&](unsigned color) {
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(tex, 0, &lr, nullptr, 0) == 0 && lr.bits, "WAR tex lock");
          std::memcpy(lr.bits, &color, sizeof(color));
          check(dxmt9c_texture_unlock_rect(tex, 0) == 0, "WAR tex unlock");
        };
        struct TexVertex {
          float x, y, z, rhw;
          unsigned color;
          float u, v;
        };
        auto buildSampleDraw = [&](D9CSurface* rt) {
          Wire w;
          bind(w, warFixture);
          const auto rtH = w.handle(rt->wireIdentity);
          const auto texH = w.handle(tex->wireIdentity);
          const auto vsH = w.handle(vs->wireIdentity);
          const auto psH = w.handle(ps->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                  section(2, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                                  arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                      {{0, 1, vsH, 0}, {1, 1, psH, 0}}})}));
          clear(w, 1, 0xff000000u);
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 1;
          h.stride = sizeof(TexVertex);
          auto vertices =
              arraySection(25, std::array<TexVertex, 3>{{{-1, -1, .5f, 1, 0xffffffff, 0, 0},
                                                         {33, -1, .5f, 1, 0xffffffff, 2, 0},
                                                         {-1, 33, .5f, 1, 0xffffffff, 0, 2}}});
          vertices.elementSize = 1;
          vertices.count = vertices.bytes.size();
          w.record(3, state(h, {vertices}));
          return w;
        };

        writeTex(0xffff0000u);  // RED
        warFixture.commitAsync(buildSampleDraw(rtA));
        // Overwrite immediately without manual drainDirectQueue: unlock must serialize after rtA draw.
        writeTex(0xff00ff00u);  // GREEN
        warFixture.submit(buildSampleDraw(rtB));

        auto verifySurfaceColor = [&](D9CSurface* rt, unsigned expected) {
          core::ReadbackPixels rb;
          check(warFixture.upper()->readbackSurface({.source = rt->obj->handle()}, rb),
                "WAR readback");
          check(rb.bytes.size() >= rb.pitch * kSize, "WAR readback size");
          const auto* p = rb.bytes.data() + 8 * rb.pitch + 8 * 4;
          const unsigned actual = unsigned(p[0]) | (unsigned(p[1]) << 8) | (unsigned(p[2]) << 16) |
                                  (unsigned(p[3]) << 24);
          check(actual == expected, "WAR texture sample preserved per-draw color");
        };
        verifySurfaceColor(rtA, 0xffff0000u);
        verifySurfaceColor(rtB, 0xff00ff00u);
        dxmt9c_shader_release(ps);
        dxmt9c_shader_release(vs);
        dxmt9c_surface_release(rtB);
        dxmt9c_surface_release(rtA);
        dxmt9c_texture_release(tex);
      }
      {
        // Bool constants (vs_2_0 / ps_2_0 `if b0`) travel through
        // DrawVolatile.vsBoolMask / FsVolatile.psBoolMask without forcing
        // full buffer-0 constant uploads.
        Fixture boolFixture;
        // vs_2_0: dcl_position v0; if b0; mov r0, c0; else; mov r0, c1; endif;
        // mov oPos, v0; mov oD0, r0; end
        const std::array<unsigned, 21> vsBoolCode{
            0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000, 0x01000028, 0xe0e40800, 0x02000001,
            0x800f0000, 0xa0e40000, 0x0000002a, 0x02000001, 0x800f0000, 0xa0e40001, 0x0000002b,
            0x02000001, 0xc00f0000, 0x90e40000, 0x02000001, 0xd00f0000, 0x80e40000, 0x0000ffff};
        // ps_2_0: dcl v0; if b0; mov oC0, v0; else; mov oC0, c0; endif; end
        const std::array<unsigned, 15> psBoolCode{0xffff0200, 0x0200001f, 0x80000000, 0x900f0000,
                                                  0x01000028, 0xe0e40800, 0x02000001, 0x800f0800,
                                                  0x90e40000, 0x0000002a, 0x02000001, 0x800f0800,
                                                  0xa0e40000, 0x0000002b, 0x0000ffff};
        auto* vsBool =
            dxmt9c_device_create_vertex_shader(boolFixture.device, vsBoolCode.data(), nullptr);
        auto* psBool =
            dxmt9c_device_create_pixel_shader(boolFixture.device, psBoolCode.data(), nullptr);
        check(vsBool && psBool, "bool-mask test shaders");

        // All 3 draws share one chunk/render-pass so only the volatile bool
        // masks change between draws while buffer-0 floats stay bound once.
        Wire w;
        bind(w, boolFixture);
        clear(w, 1, 0xff102030);
        const auto vsH = w.handle(vsBool->wireIdentity);
        const auto psH = w.handle(psBool->wireIdentity);
        w.record(28, state({}, {arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, vsH, 0}, {1, 1, psH, 0}}}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x002, kNull}),
                                section(1, D9CCommandChunkWireRenderState{174, 1})}));
        std::vector<std::byte> constants;
        append(constants, D9CCommandChunkWireSetConst{0, 2});
        append(constants, std::array<float, 4>{1.0f, 0.0f, 0.0f, 1.0f});
        append(constants, std::array<float, 4>{0.0f, 1.0f, 0.0f, 1.0f});
        w.record(14, constants);
        constants.clear();
        append(constants, D9CCommandChunkWireSetConst{0, 1});
        append(constants, std::array<float, 4>{0.0f, 0.0f, 1.0f, 1.0f});
        w.record(17, constants);

        auto emitStripe = [&](int left, int right, std::optional<unsigned> vsB0,
                              std::optional<unsigned> psB0) {
          if (vsB0) {
            constants.clear();
            append(constants, D9CCommandChunkWireSetConst{0, 1});
            append(constants, *vsB0);
            w.record(16, constants);
          }
          if (psB0) {
            constants.clear();
            append(constants, D9CCommandChunkWireSetConst{0, 1});
            append(constants, *psB0);
            w.record(19, constants);
          }
          w.record(28, state({}, {section(10, D9CRect{left, 0, right, int(kSize)})}));
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 1;
          h.stride = 3 * sizeof(float);
          auto vertices =
              arraySection(25, std::array<float, 9>{-1, -1, .5f, 3, -1, .5f, -1, 3, .5f});
          vertices.elementSize = 1;
          vertices.count = vertices.bytes.size();
          w.record(3, state(h, {std::move(vertices)}));
        };

        // Stripe 1: vsB0=1, psB0=1 -> red; Stripe 2: vsB0=0 -> green; Stripe 3: psB0=0 -> blue.
        emitStripe(0, 4, 1u, 1u);
        emitStripe(4, 8, 0u, std::nullopt);
        emitStripe(8, 12, std::nullopt, 0u);

        const auto before = direct_wire::directWireUniformUploadBytesForTest();
        const auto pixels = verify("bool-mask-oracle", boolFixture, w);
        const auto after = direct_wire::directWireUniformUploadBytesForTest();
        const auto vsBytes = after[0] - before[0];
        const auto psBytes = after[1] - before[1];
        std::printf("PASS: bool-mask-oracle uploads VS=%llu PS=%llu bytes\n",
                    static_cast<unsigned long long>(vsBytes),
                    static_cast<unsigned long long>(psBytes));
        check(vsBytes == 32u, "VS bool shader uploads 32 B float prefix once across toggles");
        check(psBytes == 16u, "PS bool shader uploads 16 B float prefix once across toggles");
        pixel(pixels, 2, 4, 0xffff0000u);
        pixel(pixels, 6, 4, 0xff00ff00u);
        pixel(pixels, 10, 4, 0xff0000ffu);
        dxmt9c_shader_release(vsBool);
        dxmt9c_shader_release(psBool);
      }
      {
        // Dropping the caller's last D9CTexture ref while the chunk is still in
        // flight forces ~D9CTexture -> DeviceImpl::destroyTexture on Metal's
        // completion callback thread; must not deadlock on CommandQueue::mutex_.
        Fixture dropFixture;
        auto* tempTex = dxmt9c_device_create_texture_shared(dropFixture.device, 1, 1, 1, 0, 21, 1,
                                                            nullptr, nullptr);
        check(tempTex, "temp texture for completion release");
        Wire w;
        bind(w, dropFixture);
        const auto texH = w.handle(tempTex->wireIdentity);
        w.record(28, state({}, {section(2, D9CCommandChunkWireTextureBinding{0, 1, texH, 0})}));
        clear(w, 1, 0xff224466);
        const auto bytes = w.blob();
        D9CCommandChunk chunk{};
        chunk.version = D9C_COMMAND_CHUNK_VERSION;
        chunk.recordCount = w.records.size();
        chunk.handleCount = w.handles.size();
        chunk.recordBytes = bytes.size();
        chunk.records = address(bytes.data());
        check(dxmt9c_device_commit_chunk(dropFixture.device, &chunk) == 0,
              "commit temp texture chunk");
        // Drop caller ref before Metal completion retires the chunk handle (returns 1 if still retained by chunk, 0 if already retired).
        check(dxmt9c_texture_release(tempTex) <= 1u, "caller drops tempTex ref");
        check(d3d9::drainDirectQueue(dropFixture.device, "completion-drop-reentrant"),
              "completion callback destroys texture without deadlock");
        dropFixture.upper()->flush();
        ++scenarios;
        std::printf("PASS: completion-drop-last-texture-ref\n");
      }
      {
        // In-pass Metal occlusion coalescing (#1): once occlusion queries are
        // active on a device, sequential BEGIN/END queries inside a pass switch
        // visibility slots without closing the render pass.
        Fixture occFixture;
        auto* q2 = dxmt9c_device_create_query(occFixture.device, 9, nullptr, nullptr);
        check(q2, "second occlusion query");
        auto submitCoalescedQueries = [&](unsigned color1, unsigned color2) {
          Wire w;
          bind(w, occFixture);
          clear(w, 1, 0xff000000u);
          draw(w, occFixture, 3, 0xff112233u);  // Ensure pass is already open before Q1 BEGIN.
          const auto q1BeginH = w.handle(occFixture.occlusion->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{q1BeginH, 2});
          w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                  section(10, D9CRect{0, 0, int(kSize), int(kSize)})}));
          draw(w, occFixture, 3, color1);
          const auto q1EndH = w.handle(occFixture.occlusion->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{q1EndH, 1});
          const auto q2BeginH = w.handle(q2->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{q2BeginH, 2});
          w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                  section(10, D9CRect{0, 0, int(kSize / 2), int(kSize)})}));
          draw(w, occFixture, 3, color2);
          const auto q2EndH = w.handle(q2->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{q2EndH, 1});
          return verify("in-pass-occlusion-coalescing", occFixture, w);
        };
        (void)submitCoalescedQueries(0xff336699u, 0xff44aa55u);
        const auto pixels = submitCoalescedQueries(0xff336699u, 0xff44aa55u);
        unsigned s1 = 0, s2 = 0;
        check(dxmt9c_query_get_data_wait_hint(occFixture.occlusion, &s1, sizeof(s1), 1, nullptr,
                                              nullptr, nullptr) == 0 &&
                  s1 == kSize * kSize,
              "in-pass Q1 visibility sample count");
        check(dxmt9c_query_get_data_wait_hint(q2, &s2, sizeof(s2), 1, nullptr, nullptr, nullptr) ==
                      0 &&
                  s2 == (kSize / 2) * kSize,
              "in-pass Q2 scissored visibility sample count");
        pixel(pixels, 2, 2, 0xff44aa55u);
        pixel(pixels, kSize - 2, 2, 0xff336699u);
        dxmt9c_query_release(q2);
        ++scenarios;
        std::printf("PASS: in-pass-occlusion-coalescing q1=%u q2=%u\n", s1, s2);
      }
      {
        // Batched shared-ring buffer range upload: dxmt9c_device_upload_shared_ring_ranges
        // uploads two disjoint dynamic slices in one call and draws both.
        Fixture batchFixture;
        constexpr unsigned kUsageDynamicWriteOnly =
            0x208u;  // D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY
        auto* batchVb = dxmt9c_device_create_vertex_buffer_shared(
            batchFixture.device, 8 * sizeof(Vertex), kUsageDynamicWriteOnly, 0x44, 0, nullptr,
            nullptr);
        check(batchVb, "create batched dynamic write-only vb");
        D9CWireObjectIdentity wireId{};
        check(dxmt9c_buffer_get_wire_identity(batchVb, &wireId) == 0,
              "query wire identity for batched vb");
        const auto vertsGreen = Fixture::vertices(0xff00ff00u);
        const auto vertsRed = Fixture::vertices(0xffff0000u);
        auto& ring = *batchFixture.device->sharedUploadRing;
        std::memcpy(ring.data, vertsGreen.data(), sizeof(vertsGreen));
        std::memcpy(ring.data + sizeof(vertsGreen), vertsRed.data(), sizeof(vertsRed));
        const uint64_t newCursor = sizeof(vertsGreen) + sizeof(vertsRed);
        __atomic_store_n(&ring.header->producerCursor, newCursor, __ATOMIC_RELEASE);
        const std::array<D9CBufferRangeUpload, 2> ranges{{
            {wireId.objectId, wireId.generation, 0u, 0u, sizeof(vertsGreen),
             D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE, 0u},
            {wireId.objectId, wireId.generation, 4u * sizeof(Vertex), sizeof(vertsGreen),
             sizeof(vertsRed), D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE, 0u},
        }};
        check(dxmt9c_device_upload_shared_ring_ranges(batchFixture.device, ranges.data(),
                                                      static_cast<uint32_t>(ranges.size()),
                                                      newCursor) == 0,
              "dxmt9c_device_upload_shared_ring_ranges succeeds");

        auto* savedVb = batchFixture.vb;
        batchFixture.vb = batchVb;
        Wire w;
        bind(w, batchFixture);
        clear(w, 1, 0);
        D9CCommandChunkWireDrawHeader h{};
        h.primitiveType = 4;
        h.primitiveCount = 1;
        w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                section(10, D9CRect{0, 0, int(kSize / 2), int(kSize)})}));
        const auto vbH1 = w.handle(batchVb->wireIdentity);
        w.record(1, state(h, {section(3, D9CCommandChunkWireStreamBinding{0, 1, vbH1, 0,
                                                                          sizeof(Vertex), 1, 0})}));
        w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                section(10, D9CRect{int(kSize / 2), 0, int(kSize), int(kSize)})}));
        const auto vbH2 = w.handle(batchVb->wireIdentity);
        w.record(
            1, state(h, {section(3, D9CCommandChunkWireStreamBinding{0, 1, vbH2, 4 * sizeof(Vertex),
                                                                     sizeof(Vertex), 1, 0})}));
        const auto pixels = verify("batched-buffer-range-upload", batchFixture, w);
        batchFixture.vb = savedVb;
        pixel(pixels, 2, 2, 0xff00ff00u);
        pixel(pixels, kSize - 2, 2, 0xffff0000u);
        dxmt9c_buffer_release(batchVb);
        ++scenarios;
        std::printf("PASS: batched-buffer-range-upload\n");
      }
      {
        Fixture discardFixture;
        constexpr unsigned kUsageDynamicWriteOnly = 0x208u;
        auto* discardVb = dxmt9c_device_create_vertex_buffer_shared(
            discardFixture.device, 8 * sizeof(Vertex), kUsageDynamicWriteOnly, 0x45, 0, nullptr,
            nullptr);
        check(discardVb, "create dynamic write-only vb for staged discard");
        D9CWireObjectIdentity wireId{};
        check(dxmt9c_buffer_get_wire_identity(discardVb, &wireId) == 0,
              "query wire identity for staged discard vb");

        const auto vertsGreen = Fixture::vertices(0xff00ff00u);
        const auto vertsRed = Fixture::vertices(0xffff0000u);
        auto& ring = *discardFixture.device->sharedUploadRing;
        std::memcpy(ring.data, vertsGreen.data(), sizeof(vertsGreen));
        std::memcpy(ring.data + sizeof(vertsGreen), vertsRed.data(), sizeof(vertsRed));
        const uint64_t cursor1 = sizeof(vertsGreen) + sizeof(vertsRed);
        __atomic_store_n(&ring.header->producerCursor, cursor1, __ATOMIC_RELEASE);
        const std::array<D9CBufferRangeUpload, 2> ranges1{{
            {wireId.objectId, wireId.generation, 0u, 0u, sizeof(vertsGreen),
             D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD, 0u},
            {wireId.objectId, wireId.generation, 4u * sizeof(Vertex), sizeof(vertsGreen),
             sizeof(vertsRed), D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE, 0u},
        }};
        check(dxmt9c_device_upload_shared_ring_ranges(discardFixture.device, ranges1.data(),
                                                      static_cast<uint32_t>(ranges1.size()),
                                                      cursor1) == 0,
              "dxmt9c_device_upload_shared_ring_ranges DISCARD+NOOVERWRITE succeeds");

        auto* savedVb = discardFixture.vb;
        discardFixture.vb = discardVb;
        Wire w1;
        bind(w1, discardFixture);
        clear(w1, 1, 0);
        D9CCommandChunkWireDrawHeader h{};
        h.primitiveType = 4;
        h.primitiveCount = 1;
        w1.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                 section(10, D9CRect{0, 0, int(kSize / 2), int(kSize)})}));
        const auto vb1a = w1.handle(discardVb->wireIdentity);
        w1.record(1, state(h, {section(3, D9CCommandChunkWireStreamBinding{
                                              0, 1, vb1a, 0, sizeof(Vertex), 1, 0})}));
        w1.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                 section(10, D9CRect{int(kSize / 2), 0, int(kSize), int(kSize)})}));
        const auto vb1b = w1.handle(discardVb->wireIdentity);
        w1.record(
            1, state(h, {section(3, D9CCommandChunkWireStreamBinding{0, 1, vb1b, 4 * sizeof(Vertex),
                                                                     sizeof(Vertex), 1, 0})}));
        const auto pixels1 = verify("batched-buffer-range-discard-1", discardFixture, w1);
        pixel(pixels1, 2, 2, 0xff00ff00u);
        pixel(pixels1, kSize - 2, 2, 0xffff0000u);

        // Rotate again via DISCARD flag with blue vertices and verify fresh draw.
        const auto vertsBlue = Fixture::vertices(0xff0000ffu);
        const uint32_t off2 = static_cast<uint32_t>(cursor1);
        std::memcpy(ring.data + off2, vertsBlue.data(), sizeof(vertsBlue));
        const uint64_t cursor2 = cursor1 + sizeof(vertsBlue);
        __atomic_store_n(&ring.header->producerCursor, cursor2, __ATOMIC_RELEASE);
        const std::array<D9CBufferRangeUpload, 1> ranges2{{
            {wireId.objectId, wireId.generation, 0u, off2, sizeof(vertsBlue),
             D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD, 0u},
        }};
        check(dxmt9c_device_upload_shared_ring_ranges(discardFixture.device, ranges2.data(), 1u,
                                                      cursor2) == 0,
              "dxmt9c_device_upload_shared_ring_ranges second DISCARD succeeds");

        Wire w2;
        bind(w2, discardFixture);
        clear(w2, 1, 0);
        const auto vb2 = w2.handle(discardVb->wireIdentity);
        w2.record(1, state(h, {section(3, D9CCommandChunkWireStreamBinding{
                                              0, 1, vb2, 0, sizeof(Vertex), 1, 0})}));
        const auto pixels2 = verify("batched-buffer-range-discard-2", discardFixture, w2);
        pixel(pixels2, kSize / 2, kSize / 2, 0xff0000ffu);

        discardFixture.vb = savedVb;
        dxmt9c_buffer_release(discardVb);
        ++scenarios;
        std::printf("PASS: batched-buffer-range-discard-and-nooverwrite\n");
      }
      {
        // Wave 1 GPU oracle: verify per-pass binding shadows, set*BufferOffset:,
        // UP->VB stream rebind, lock-free PSO/Sampler/DSS caches, and A->B->A
        // transitions both within one render pass and across pass reopens.
        Fixture wave1;
        // 1) Stream VB offset advance + A -> B -> UP -> A within ONE render pass.
        auto* vbTwo = dxmt9c_device_create_vertex_buffer_shared(wave1.device, 8 * sizeof(Vertex), 0,
                                                                0x44, 0, nullptr, nullptr);
        auto* vbRed = dxmt9c_device_create_vertex_buffer_shared(wave1.device, 4 * sizeof(Vertex), 0,
                                                                0x44, 0, nullptr, nullptr);
        check(vbTwo && vbRed, "wave1 vertex buffers");
        std::array<Vertex, 8> twoQuads{};
        const auto qGreen = Fixture::vertices(0xff00ff00u);
        const auto qBlue = Fixture::vertices(0xff0000ffu);
        std::copy_n(qGreen.data(), 4, twoQuads.data());
        std::copy_n(qBlue.data(), 4, twoQuads.data() + 4);
        Fixture::upload(vbTwo, twoQuads);
        Fixture::upload(vbRed, Fixture::vertices(0xffff0000u));

        // Programmable VS (oPos = v0, oD0 = c0 / c1) and PS (oC0 = c0 / v0)
        // for testing constant buffer offset updates & PSO A -> B -> A.
        // VS A: dcl_position v0; mov oPos, v0; mov oD0, c0; end
        const std::array<unsigned, 11> vsConstOut{0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
                                                  0x02000001, 0xc00f0000, 0x90e40000, 0x02000001,
                                                  0xd00f0000, 0xa0e40000, 0x0000ffff};
        // VS B: dcl_position v0; mov oPos, v0; mov oD0, c1; end
        const std::array<unsigned, 11> vsConstC1{0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
                                                 0x02000001, 0xc00f0000, 0x90e40000, 0x02000001,
                                                 0xd00f0000, 0xa0e40001, 0x0000ffff};
        // PS A: mov oC0, c0; end
        const std::array<unsigned, 5> psConstC0{0xffff0200, 0x02000001, 0x800f0800, 0xa0e40000,
                                                0x0000ffff};
        // PS B: dcl v0; mov oC0, v0; end
        const std::array<unsigned, 8> psDiffuseV0{0xffff0200, 0x0200001f, 0x80000000, 0x900f0000,
                                                  0x02000001, 0x800f0800, 0x90e40000, 0x0000ffff};
        auto* vsA = dxmt9c_device_create_vertex_shader(wave1.device, vsConstOut.data(), nullptr);
        auto* vsB = dxmt9c_device_create_vertex_shader(wave1.device, vsConstC1.data(), nullptr);
        auto* psA = dxmt9c_device_create_pixel_shader(wave1.device, psConstC0.data(), nullptr);
        auto* psB = dxmt9c_device_create_pixel_shader(wave1.device, psDiffuseV0.data(), nullptr);
        check(vsA && vsB && psA && psB, "wave1 shaders");

        // Test 1: Same-pass Stream VB offset advance + VB A -> B -> UP -> A + FFP.
        // 5 vertical stripes across x=[0..16]: [0..3], [3..6], [6..9], [9..12], [12..16].
        {
          Wire w;
          bind(w, wave1);
          {
            const auto hIb = w.handle(wave1.ib16->wireIdentity);
            w.record(28, state({}, {section(6, D9CCommandChunkWireIndexBinding{1, hIb})}));
          }
          clear(w, 1, 0xff000000u);
          const auto drawStream = [&](unsigned x0, unsigned x1, D9CBuffer* vbObj, unsigned offset) {
            D9CCommandChunkWireDrawHeader h{};
            h.primitiveType = 4;
            h.primitiveCount = 2;
            h.numVertices = 4;
            w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                    section(10, D9CRect{int(x0), 0, int(x1), int(kSize)})}));
            const auto vbHandle = w.handle(vbObj->wireIdentity);
            w.record(2, state(h, {section(3, D9CCommandChunkWireStreamBinding{
                                                 0, 1, vbHandle, offset, sizeof(Vertex), 1, 0})}));
          };
          drawStream(0, 3, vbTwo, 0u);  // Green (vbTwo @ 0)
          drawStream(3, 6, vbTwo,
                     4u * sizeof(Vertex));  // Blue  (same vbTwo @ offset -> setVertexBufferOffset)
          drawStream(6, 9, vbRed, 0u);      // Red   (vbRed @ 0)
          // UP draw in slot 0 (Cyan) without closing pass:
          w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                  section(10, D9CRect{9, 0, 12, int(kSize)})}));
          draw(w, wave1, 3, 0xff00ffffu);  // Cyan (UP overwrites metal buffer slot 1)
          // Immediately rebind vbTwo @ 0 in same pass (must invalidate slot 0 UP binding):
          drawStream(12, 16, vbTwo, 0u);  // Green
          const auto px = verify("wave1-stream-offset-and-up-rebind", wave1, w);
          pixel(px, 1, 8, 0xff00ff00u);
          pixel(px, 4, 8, 0xff0000ffu);
          pixel(px, 7, 8, 0xffff0000u);
          pixel(px, 10, 8, 0xff00ffffu);
          pixel(px, 14, 8, 0xff00ff00u);
        }

        // Test 2: Same-pass Constant bump offset (setFragmentBufferOffset / setVertexBufferOffset),
        // PSO A -> B -> A, Scissor A -> B -> A, Viewport A -> B -> A,
        // and cross-pass rebind in a second chunk.
        {
          Wire w;
          bind(w, wave1);
          clear(w, 1, 0xff101010u);
          {
            const auto hVsA = w.handle(vsA->wireIdentity);
            const auto hPsA = w.handle(psA->wireIdentity);
            const auto hVb = w.handle(vbTwo->wireIdentity);
            const auto hIb = w.handle(wave1.ib16->wireIdentity);
            w.record(28,
                     state({}, {arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, hVsA, 0}, {1, 1, hPsA, 0}}}),
                                section(3, D9CCommandChunkWireStreamBinding{0, 1, hVb, 0,
                                                                            sizeof(Vertex), 1, 0}),
                                section(6, D9CCommandChunkWireIndexBinding{1, hIb}),
                                section(1, D9CCommandChunkWireRenderState{174, 1})}));
          }
          auto setVsC = [&](unsigned reg, std::array<float, 4> c) {
            std::vector<std::byte> b;
            append(b, D9CCommandChunkWireSetConst{reg, 1});
            append(b, c);
            w.record(14, b);
          };
          auto setPsC = [&](unsigned reg, std::array<float, 4> c) {
            std::vector<std::byte> b;
            append(b, D9CCommandChunkWireSetConst{reg, 1});
            append(b, c);
            w.record(17, b);
          };
          auto drawQuad = [&]() {
            D9CCommandChunkWireDrawHeader h{};
            h.primitiveType = 4;
            h.primitiveCount = 2;
            h.numVertices = 4;
            w.record(2, state(h, {}));
          };
          // Stripe 0 [0..4]: PSO A (PS c0 = Red), Scissor=[0..4]
          setPsC(0, {1, 0, 0, 1});
          w.record(28, state({}, {section(10, D9CRect{0, 0, 4, int(kSize)})}));
          drawQuad();
          // Stripe 1 [4..8]: PSO B (VS c1 -> oD0 = Green, PS B outputs v0), Scissor=[4..8]
          // Also updates VS constant while keeping same bump buffer (setVertexBufferOffset).
          setVsC(1, {0, 1, 0, 1});
          {
            const auto hVsB = w.handle(vsB->wireIdentity);
            const auto hPsB = w.handle(psB->wireIdentity);
            w.record(28, state({}, {arraySection(4,
                                                 std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                     {{0, 1, hVsB, 0}, {1, 1, hPsB, 0}}}),
                                    section(10, D9CRect{4, 0, 8, int(kSize)})}));
          }
          drawQuad();
          // Stripe 2 [8..12]: Back to PSO A (PS c0 = Blue -> setFragmentBufferOffset)
          setPsC(0, {0, 0, 1, 1});
          {
            const auto hVsA2 = w.handle(vsA->wireIdentity);
            const auto hPsA2 = w.handle(psA->wireIdentity);
            w.record(28, state({}, {arraySection(4,
                                                 std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                     {{0, 1, hVsA2, 0}, {1, 1, hPsA2, 0}}}),
                                    section(10, D9CRect{8, 0, 12, int(kSize)})}));
          }
          drawQuad();
          // Stripe 3 [12..14]: Scissor full [0..16], Viewport [12,0,4,16], PS c0 = Yellow.
          setPsC(0, {1, 1, 0, 1});  // Yellow (0xffffff00)
          w.record(28, state({}, {section(9, D9CViewport{12, 0, 4, kSize, 0.0f, 1.0f}),
                                  section(10, D9CRect{0, 0, int(kSize), int(kSize)})}));
          drawQuad();
          // Restore viewport [0,0,16,16] and scissor [14,0,16,16] inside same pass for stripe [14..16] = Magenta.
          setPsC(0, {1, 0, 1, 1});  // Magenta (0xffff00ff)
          w.record(28, state({}, {section(9, D9CViewport{0, 0, kSize, kSize, 0.0f, 1.0f}),
                                  section(10, D9CRect{14, 0, 16, int(kSize)})}));
          drawQuad();
          const auto px = verify("wave1-pso-const-offset-viewport-scissor-ABA", wave1, w);
          pixel(px, 2, 8, 0xffff0000u);
          pixel(px, 6, 8, 0xff00ff00u);
          pixel(px, 10, 8, 0xff0000ffu);
          pixel(px, 13, 8, 0xffffff00u);
          pixel(px, 15, 8, 0xffff00ffu);

          // Cross-pass rebind in a NEW chunk without re-issuing PSO/VB/IB: clear overwrites,
          // then unchanged PS/VS draw must rebind PSO + buffer(0) cleanly in the fresh render pass.
          Wire w2;
          clear(w2, 1, 0xff101010u);
          {
            std::vector<std::byte> b;
            append(b, D9CCommandChunkWireSetConst{0, 1});
            append(b, std::array<float, 4>{0, 1, 1, 1});  // Cyan (0xff00ffff)
            w2.record(17, b);
          }
          w2.record(28, state({}, {section(10, D9CRect{0, 0, int(kSize), int(kSize)})}));
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 2;
          h.numVertices = 4;
          w2.record(2, state(h, {}));
          const auto px2 = verify("wave1-cross-pass-const-rebind", wave1, w2);
          pixel(px2, 8, 8, 0xff00ffffu);
        }

        // Test 2b (Wave 3): Out-of-range dirty VS constant filter + ABA prefix shrink re-upload.
        // 1) Draw stripe [0..5] with vsA (reads c0=Red) and psB (outputs v0).
        // 2) Mutate c100 = Green; draw stripe [5..10] with vsA (still c0=Red) -> skips VS upload, draws Red.
        // 3) Switch to vsC100 (reads c100) for stripe [10..16] -> shrunk valid prefix < 101*16 forces upload -> draws Green.
        {
          const std::array<unsigned, 11> vsConstC100{0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
                                                     0x02000001, 0xc00f0000, 0x90e40000, 0x02000001,
                                                     0xd00f0000, 0xa0e40064, 0x0000ffff};
          auto* vsC100 =
              dxmt9c_device_create_vertex_shader(wave1.device, vsConstC100.data(), nullptr);
          check(vsC100, "wave3 vsConstC100 shader");
          Wire w;
          bind(w, wave1);
          clear(w, 1, 0xff101010u);
          auto setVsC = [&](unsigned reg, std::array<float, 4> c) {
            std::vector<std::byte> b;
            append(b, D9CCommandChunkWireSetConst{reg, 1});
            append(b, c);
            w.record(14, b);
          };
          auto drawQuad = [&]() {
            D9CCommandChunkWireDrawHeader h{};
            h.primitiveType = 4;
            h.primitiveCount = 2;
            h.numVertices = 4;
            w.record(2, state(h, {}));
          };
          setVsC(0, {1, 0, 0, 1});    // c0 = Red
          setVsC(100, {0, 0, 1, 1});  // c100 = Blue initially
          {
            const auto hVsA = w.handle(vsA->wireIdentity);
            const auto hPsB = w.handle(psB->wireIdentity);
            const auto hVb = w.handle(vbTwo->wireIdentity);
            const auto hIb = w.handle(wave1.ib16->wireIdentity);
            w.record(28,
                     state({}, {arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, hVsA, 0}, {1, 1, hPsB, 0}}}),
                                section(3, D9CCommandChunkWireStreamBinding{0, 1, hVb, 0,
                                                                            sizeof(Vertex), 1, 0}),
                                section(6, D9CCommandChunkWireIndexBinding{1, hIb}),
                                section(1, D9CCommandChunkWireRenderState{174, 1}),
                                section(10, D9CRect{0, 0, 5, int(kSize)})}));
          }
          drawQuad();
          // Mutate c100 only (out-of-range for vsA which only reads c0) -> draw vsA on [5..10].
          setVsC(100, {0, 1, 0, 1});  // c100 = Green
          w.record(28, state({}, {section(10, D9CRect{5, 0, 10, int(kSize)})}));
          drawQuad();
          // Now switch to vsC100 (reads c100) on [10..16] -> must re-upload updated c100=Green.
          {
            const auto hVs100 = w.handle(vsC100->wireIdentity);
            w.record(28, state({}, {section(4, D9CCommandChunkWireShaderBinding{0, 1, hVs100, 0}),
                                    section(10, D9CRect{10, 0, int(kSize), int(kSize)})}));
          }
          drawQuad();
          const auto px = verify("wave3-vs-const-out-of-range-aba", wave1, w);
          pixel(px, 2, 8, 0xffff0000u);
          pixel(px, 7, 8, 0xffff0000u);
          pixel(px, 13, 8, 0xff00ff00u);
          dxmt9c_shader_release(vsC100);
        }

        // Test 3: Lock-free Sampler cache & per-pass sampler dedup (WRAP -> CLAMP -> WRAP).
        {
          // Create 2x1 texture: texel 0 = Red (0xffff0000), texel 1 = Green (0xff00ff00).
          auto* tex = dxmt9c_device_create_texture_shared(wave1.device, 2, 1, 1, 0, 21, 1, nullptr,
                                                          nullptr);
          check(tex, "wave1 2x1 sampler test texture");
          D9CLockedRect lock{};
          check(dxmt9c_texture_lock_rect(tex, 0, &lock, nullptr, 0) == 0, "lock 2x1");
          const std::array<unsigned, 2> texels{0xffff0000u, 0xff00ff00u};
          std::memcpy(lock.bits, texels.data(), sizeof(texels));
          check(dxmt9c_texture_unlock_rect(tex, 0) == 0, "unlock 2x1");
          // VS outputs fixed u=1.25, v=0.5 (c0={1.25, 0.5, 0, 0}), PS samples tex0 at v0:
          const std::array<unsigned, 11> vsTex125{0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
                                                  0x02000001, 0xc00f0000, 0x90e40000, 0x02000001,
                                                  0xe00f0000, 0xa0e40000, 0x0000ffff};
          const std::array<unsigned, 15> psSample0Valid{
              0xffff0200, 0x0200001f, 0x80000000, 0xb0030000, 0x0200001f,
              0x90000000, 0xa00f0800, 0x03000042, 0x800f0000, 0xb0e40000,
              0xa0e40800, 0x02000001, 0x800f0800, 0x80e40000, 0x0000ffff};
          auto* vsT = dxmt9c_device_create_vertex_shader(wave1.device, vsTex125.data(), nullptr);
          auto* psT =
              dxmt9c_device_create_pixel_shader(wave1.device, psSample0Valid.data(), nullptr);
          check(vsT && psT, "wave1 sampler shaders");
          Wire w;
          bind(w, wave1);
          clear(w, 1, 0xff000000u);
          const auto hVsT = w.handle(vsT->wireIdentity);
          const auto hPsT = w.handle(psT->wireIdentity);
          const auto hTex = w.handle(tex->wireIdentity);
          const auto hVb = w.handle(vbTwo->wireIdentity);
          const auto hIb = w.handle(wave1.ib16->wireIdentity);
          w.record(28,
                   state({}, {arraySection(4,
                                           std::array<D9CCommandChunkWireShaderBinding, 2>{
                                               {{0, 1, hVsT, 0}, {1, 1, hPsT, 0}}}),
                              section(2, D9CCommandChunkWireTextureBinding{0, 1, hTex, 0}),
                              section(3, D9CCommandChunkWireStreamBinding{0, 1, hVb, 0,
                                                                          sizeof(Vertex), 1, 0}),
                              section(6, D9CCommandChunkWireIndexBinding{1, hIb}),
                              section(1, D9CCommandChunkWireRenderState{174, 1}),
                              arraySection(14, std::array<D9CDrawPacketSamplerState, 2>{
                                                   {{0, 5, 1}, {0, 6, 1}}})}));  // POINT mag/min
          std::vector<std::byte> cb;
          append(cb, D9CCommandChunkWireSetConst{0, 1});
          append(cb, std::array<float, 4>{1.25f, 0.5f, 0.0f, 1.0f});
          w.record(14, cb);
          // 3 stripes: ADDRESSU = WRAP (1 -> frac(1.25)=0.25 -> Red),
          //            CLAMP (3 -> clamp(1.25)=1.0 -> Green),
          //            WRAP (1 -> Red) + repeat draw to hit localSamplerCache_ & dedup!
          const std::array<unsigned, 3> addrU{1u, 3u, 1u};
          for (unsigned s = 0; s < 3; ++s) {
            w.record(28,
                     state({}, {section(14, D9CDrawPacketSamplerState{0, 1, addrU[s]}),
                                section(10, D9CRect{int(s * 5), 0, int(s * 5 + 5), int(kSize)})}));
            D9CCommandChunkWireDrawHeader h{};
            h.primitiveType = 4;
            h.primitiveCount = 2;
            h.numVertices = 4;
            w.record(2, state(h, {}));
          }
          const auto px = verify("wave1-sampler-cache-ABA", wave1, w);
          pixel(px, 2, 8, 0xffff0000u);   // WRAP -> Red
          pixel(px, 7, 8, 0xff00ff00u);   // CLAMP -> Green
          pixel(px, 12, 8, 0xffff0000u);  // WRAP -> Red
          dxmt9c_shader_release(vsT);
          dxmt9c_shader_release(psT);
          dxmt9c_texture_release(tex);
        }

        for (auto* sh : {vsA, vsB, psA, psB})
          dxmt9c_shader_release(sh);
        dxmt9c_buffer_release(vbRed);
        dxmt9c_buffer_release(vbTwo);
      }
      {
        // Wave 4 GPU oracle: eager TBDR depth/stencil store elision (DontCare on
        // full clear ahead, Store preserved across partial clear & chunk end).
        Fixture elision;
        auto drawZ = [&](Wire& w, float z, unsigned color) {
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 1;
          h.stride = sizeof(Vertex);
          const std::array<Vertex, 3> tri{{
              {-1, -1, z, 1, color},
              {33, -1, z, 1, color},
              {-1, 33, z, 1, color},
          }};
          auto sec = arraySection(25, tri);
          sec.elementSize = 1;
          sec.count = sec.bytes.size();
          w.record(3, state(h, {sec}));
        };
        auto setDepthTest = [&](Wire& w) {
          const auto ds = w.handle(elision.depth->wireIdentity);
          w.record(28, state({}, {arraySection(1,
                                               std::array<D9CCommandChunkWireRenderState, 3>{
                                                   {{7, 1}, {14, 1}, {23, 2}}}),
                                  section(8, D9CCommandChunkWireDepthStencilBinding{1, ds})}));
        };

        // 1) Full clear after Draw triggers eager DontCare; second draw at z=0.5
        // must succeed because full clear reset depth back to 1.0.
        {
          Wire w;
          bind(w, elision);
          setDepthTest(w);
          clear(w, 7, 0xff000000u, 1.0f);
          drawZ(w, 0.2f, 0xff00ff00u);
          clear(w, 7, 0xff000000u, 1.0f);
          drawZ(w, 0.5f, 0xff0000ffu);
          const auto px = verify("wave4-eager-ds-store-elision-full-clear", elision, w);
          pixel(px, 8, 8, 0xff0000ffu);
        }

        // 2) Partial clear + chunk end must preserve depth outside partial rect [4..12).
        {
          Wire w1;
          bind(w1, elision);
          setDepthTest(w1);
          clear(w1, 7, 0xff000000u, 1.0f);
          drawZ(w1, 0.2f, 0xff00ff00u);
          clear(w1, 7, 0xff000000u, 1.0f, 0u, /*partial=*/true);
          elision.submit(w1);

          Wire w2;
          bind(w2, elision);
          setDepthTest(w2);
          clear(w2, 1, 0xff000000u, 1.0f);
          drawZ(w2, 0.5f, 0xffff0000u);
          const auto px2 = verify("wave4-eager-ds-store-preserved-partial-and-chunk", elision, w2);
          pixel(px2, 8, 8, 0xffff0000u);
          pixel(px2, 2, 2, 0xff000000u);
        }

        // 3) Hybrid cross-chunk deferral: Draw(DS) ends Chunk1 open (Unknown store),
        //    Chunk2 FullClear elides store (DontCare) and subsequent draw still passes z test.
        {
          Wire w1;
          bind(w1, elision);
          setDepthTest(w1);
          clear(w1, 7, 0xff000000u, 1.0f);
          drawZ(w1, 0.2f, 0xff00ff00u);
          elision.commitAsync(w1);

          Wire w2;
          clear(w2, 7, 0xff000000u, 1.0f);
          drawZ(w2, 0.5f, 0xff334455u);
          const auto px3 = verify("wave-c-hybrid-cross-chunk-full-clear", elision, w2);
          pixel(px3, 8, 8, 0xff334455u);
        }

        // 4) Hybrid cross-chunk deferral with async finishDeferredPass between chunks:
        //    must resolve Unknown -> Store so Chunk2's depth test sees Chunk1's z=0.2.
        {
          Wire w1;
          bind(w1, elision);
          setDepthTest(w1);
          clear(w1, 7, 0xff000000u, 1.0f);
          drawZ(w1, 0.2f, 0xff00ff00u);
          elision.submit(w1);

          Wire w2;
          bind(w2, elision);
          setDepthTest(w2);
          clear(w2, 1, 0xff000000u, 1.0f);
          drawZ(w2, 0.5f, 0xffff0000u);
          const auto px4 = verify("wave-c-hybrid-cross-chunk-store-preserved", elision, w2);
          pixel(px4, 8, 8, 0xff000000u);
        }

        // 5) Wave K GPU oracle: omitting unused DS on color-only clear and
        //    Z/stencil-disabled passes preserves depth buffer and color across splits.
        {
          Wire w1;
          bind(w1, elision);
          setDepthTest(w1);
          clear(w1, 7, 0xff000000u, 1.0f);
          drawZ(w1, 0.25f, 0xff00ff00u);
          elision.submit(w1);

          Wire w2;
          bind(w2, elision);
          clear(w2, 1, 0xff000000u, 1.0f);
          w2.record(28, state({}, {arraySection(1, std::array<D9CCommandChunkWireRenderState, 2>{
                                                       {{7, 0}, {52, 0}}})}));
          drawZ(w2, 0.10f, 0xff445566u);
          setDepthTest(w2);
          drawZ(w2, 0.30f, 0xffff0000u);
          const auto px5 = verify("wave-k-omit-unused-ds-preserves-depth-and-color", elision, w2);
          pixel(px5, 8, 8, 0xff445566u);

          Wire w3;
          bind(w3, elision);
          setDepthTest(w3);
          clear(w3, 1, 0xff000000u, 1.0f);
          drawZ(w3, 0.20f, 0xff22aa44u);
          const auto px6 = verify("wave-k-z0-draw-did-not-overwrite-depth", elision, w3);
          pixel(px6, 8, 8, 0xff22aa44u);
        }
      }
      // Multi-pass RT -> argbuf texture RAW hazard within one CB submission:
      // skipping useResource under MTLResidencySet breaks TBDR RT writeback /
      // hazard tracking on indirectly sampled render targets.
      {
        const std::array<unsigned, 11> vsCode{0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
                                              0x02000001, 0xc00f0000, 0x90e40000, 0x02000001,
                                              0xe00f0000, 0xa0e40001, 0xffff};
        const std::array<unsigned, 19> psCode{
            0xffff0200, 0x0200001f, 0x80000000, 0xb0030000, 0x0200001f, 0x90000000, 0xa00f0800,
            0x03000042, 0x800f0000, 0xb0e40000, 0xa0e40800, 0x03000002, 0x800f0000, 0x80e40000,
            0xa0e40000, 0x02000001, 0x800f0800, 0x80e40000, 0xffff};
        auto* vs = dxmt9c_device_create_vertex_shader(direct.device, vsCode.data(), nullptr);
        auto* ps = dxmt9c_device_create_pixel_shader(direct.device, psCode.data(), nullptr);
        check(vs && ps, "multi-pass RT chain argbuf shaders");
        constexpr unsigned kRtSize = kSize;
        auto* rtA = dxmt9c_device_create_texture_shared(direct.device, kRtSize, kRtSize, 1, 1, 21,
                                                        0, nullptr, nullptr);
        auto* rtB = dxmt9c_device_create_texture_shared(direct.device, kRtSize, kRtSize, 1, 1, 21,
                                                        0, nullptr, nullptr);
        check(rtA && rtB, "multi-pass RT chain textures");
        auto* rtASurf = dxmt9c_texture_get_surface_level(rtA, 0, nullptr);
        auto* rtBSurf = dxmt9c_texture_get_surface_level(rtB, 0, nullptr);
        check(rtASurf && rtBSurf, "multi-pass RT chain surfaces");

        struct TexVertex {
          float x, y, z, rhw;
          unsigned color;
          float u, v;
        };
        const auto emitQuad = [](Wire& wire, unsigned stride,
                                 const std::array<TexVertex, 3>& verts) {
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 1;
          h.stride = stride;
          auto sectionVerts = arraySection(25, verts);
          sectionVerts.elementSize = 1;
          sectionVerts.count = sectionVerts.bytes.size();
          wire.record(3, state(h, {std::move(sectionVerts)}));
        };

        Wire w;
        bind(w, direct);

        // Pass 1: FFP clear + solid draw into rtA (writes 0xff204060).
        const auto rtAH = w.handle(rtASurf->wireIdentity);
        w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtAH, 0}),
                                section(9, D9CViewport{0, 0, kRtSize, kRtSize, 0, 1}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull})}));
        clear(w, 1, 0xff101010u);
        draw(w, direct, 3, 0xff204060u);

        // Setup programmable pipeline + VS c1=(0.5, 0.5, 0, 1) for passes 2 & 3.
        std::vector<std::byte> constants;
        append(constants, D9CCommandChunkWireSetConst{0, 2});
        append(constants, std::array<float, 8>{0, 0, 0, 0, .5f, .5f, 0, 1});
        w.record(14, constants);

        // Pass 2: sample rtA -> write rtB with +64/255 on Red (0xff604060).
        constants.clear();
        append(constants, D9CCommandChunkWireSetConst{0, 1});
        append(constants, std::array<float, 4>{64.0f / 255.0f, 0.0f, 0.0f, 0.0f});
        w.record(17, constants);
        const auto texAH = w.handle(rtA->wireIdentity);
        const auto vsH = w.handle(vs->wireIdentity);
        const auto psH = w.handle(ps->wireIdentity);
        const auto rtBH = w.handle(rtBSurf->wireIdentity);
        w.record(28, state({}, {arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, vsH, 0}, {1, 1, psH, 0}}}),
                                section(2, D9CCommandChunkWireTextureBinding{0, 1, texAH, 0}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                                section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtBH, 0}),
                                section(9, D9CViewport{0, 0, kRtSize, kRtSize, 0, 1}),
                                arraySection(14, std::array<D9CDrawPacketSamplerState, 2>{
                                                     {{0, 5, 1}, {0, 6, 1}}})}));
        clear(w, 1, 0xff000000u);
        emitQuad(w, sizeof(TexVertex),
                 {{{-1, -1, .5f, 1, 0xffffffff, 0, 0},
                   {3, -1, .5f, 1, 0xffffffff, 0, 0},
                   {-1, 3, .5f, 1, 0xffffffff, 0, 0}}});

        // Pass 3: sample rtB -> write direct.target with +64/255 on Green (0xff608060).
        constants.clear();
        append(constants, D9CCommandChunkWireSetConst{0, 1});
        append(constants, std::array<float, 4>{0.0f, 64.0f / 255.0f, 0.0f, 0.0f});
        w.record(17, constants);
        const auto texBH = w.handle(rtB->wireIdentity);
        const auto dstH = w.handle(direct.target->wireIdentity);
        w.record(28, state({}, {section(2, D9CCommandChunkWireTextureBinding{0, 1, texBH, 0}),
                                section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, dstH, 0}),
                                section(9, D9CViewport{0, 0, kSize, kSize, 0, 1})}));
        clear(w, 1, 0xff000000u);
        emitQuad(w, sizeof(TexVertex),
                 {{{-1, -1, .5f, 1, 0xffffffff, 0, 0},
                   {3, -1, .5f, 1, 0xffffffff, 0, 0},
                   {-1, 3, .5f, 1, 0xffffffff, 0, 0}}});

        const auto pixels = verify("multi-pass-rt-chain-argbuf-raw-hazard", direct, w);
        pixel(pixels, kSize / 2, kSize / 2, 0xff608060u);
        dxmt9c_surface_release(rtBSurf);
        dxmt9c_surface_release(rtASurf);
        dxmt9c_texture_release(rtB);
        dxmt9c_texture_release(rtA);
        dxmt9c_shader_release(ps);
        dxmt9c_shader_release(vs);
      }
      // This changes admitted input, not readback bytes: the same comparator
      // must reject the mutated full-screen diffuse draw on two consecutive runs.
      Wire original, mutated;
      bind(original, direct);
      bind(mutated, direct);
      clear(original, 1, 0);
      clear(mutated, 1, 0);
      draw(original, direct, 3, 0xff336699);
      draw(mutated, direct, 3, 0xffaa7722);
      direct.submit(original);
      const auto baseline = direct.pixels();
      for (unsigned repeat = 0; repeat < 2; ++repeat) {
        direct.submit(mutated);
        const auto changed = direct.pixels();
        check(baseline != changed, "negative control comparator detects divergence");
        std::printf("PASS: negative-control-%u baseline=%016llx mutated=%016llx detected=1\n",
                    repeat, static_cast<unsigned long long>(hash(baseline)),
                    static_cast<unsigned long long>(hash(changed)));
      }
      std::printf("PASS: %u standalone DirectWire scenarios\n", scenarios);
      check(direct_wire::directWireVerifyDirectPsoKeyParityForTest(),
            "direct ShaderVariantKey builder matches canonical makeShaderVariantKey");
      std::printf("PASS: wave-i-direct-pso-key-parity\n");
      {
        direct_wire::DirectEncodeState vState;
        vState.bindToCurrentThread();
        vState.vertexShader = {0x111u};
        vState.pixelShader = {0x222u};
        vState.vertexDeclaration = {0x333u};
        vState.nonNullTextureMask = 0x7u;
        vState.textures[0] = {10u};
        vState.textures[1] = {11u};
        vState.textures[2] = {12u};
        vState.textures[16] = {20u};
        vState.samplerStates[1][core::SAMP_MIPMAP_LOD_BIAS] = core::kFourCcGet4;
        vState.samplerStates[1][core::SAMP_MAG_FILTER] = 1u;
        vState.textureStageStates[0][core::TSS_TEXTURE_TRANSFORM_FLAGS] = 0x103u;
        std::array<std::uint8_t, core::kMaxSamplers> shapes{};
        shapes[0] = 1u | 0x20u;
        shapes[1] = 1u | 0x80u;
        shapes[2] = 1u | 0x40u | 0x10u;
        std::array<std::uint8_t, core::kMaxSamplers> supSwz{};
        supSwz[0] = 1u;
        supSwz[1] = 2u;
        supSwz[16] = 3u;
        const auto vsRef = core::ShaderRef::makeBytecode(vState.vertexShader.value, {});
        const auto psRef = core::ShaderRef::makeBytecode(vState.pixelShader.value, {});
        std::array<std::uint32_t, 4> fmts{80u, 0u, 0u, 0u};
        pipeline::DirectShaderVariantKeyInput ki{};
        ki.renderStates = vState.renderStates;
        ki.samplerStates = &vState.samplerStates;
        ki.boundTexShapes = &shapes;
        ki.nonNullTextureMask = vState.nonNullTextureMask;
        ki.vertexShader = vsRef;
        ki.pixelShader = psRef;
        ki.declLayoutHash = 0x444u;
        ki.colorFormats = fmts;
        ki.psUsedSamplerMask = 0x7u;
        const auto base = pipeline::makeDirectShaderVariantKey(ki);
        direct_wire::DirectDrawVariantFacts vf{.state = &vState,
                                               .vertexShader = &vsRef,
                                               .pixelShader = &psRef,
                                               .boundTexShapes = &shapes,
                                               .boundTexSuppressedSwizzle = &supSwz,
                                               .colorFormats = fmts,
                                               .hasDepthOrStencil = true,
                                               .hasProgrammableVertexShader = true,
                                               .hasProgrammablePixelShader = true,
                                               .psUsedSamplerMask = 0x7u};
        const auto rv = direct_wire::resolveDirectDrawVariant(base, vf);
        check((rv.key.fetch4SamplerMask & 0x2u) != 0u &&
                  (rv.key.x8AlphaOneTextureMask & 0x1u) != 0u &&
                  ((rv.key.floatRtOneFillPacked >> 2u) & 0x3ull) == 1ull &&
                  ((rv.key.floatRtOneFillPacked >> 32u) & 0x3ull) == 2ull &&
                  (rv.key.ps1ProjectedDivisorPacked & 0x3u) == 3u,
              "wave3 resolveDirectDrawVariant fetch4/x8/floatRtOneFill/ps1Proj");
        std::printf("PASS: wave3-draw-variant-parity\n");
      }
      {
        // Wave 1 GPU oracle: dynamic texture (UsageDynamic) Draw(RED) -> Lock/Unlock(GREEN)
        // -> Draw(GREEN) without queue drain or waitForTextureGpuIdle must inline-stage
        // onto the Metal command buffer so RT0 reads RED and RT1 reads GREEN.
        Fixture dynFixture;
        auto* dynTex = dxmt9c_device_create_texture_shared(
            dynFixture.device, 1, 1, 1, dxmt9::core::UsageDynamic, 21, 0, nullptr, nullptr);
        auto* rt0 = dxmt9c_device_create_render_target(dynFixture.device, kSize, kSize, 21, 0, 0, 0,
                                                       nullptr, nullptr);
        auto* rt1 = dxmt9c_device_create_render_target(dynFixture.device, kSize, kSize, 21, 0, 0, 0,
                                                       nullptr, nullptr);
        check(dynTex && rt0 && rt1, "Wave1 dynamic inline staging resources");
        const std::array<unsigned, 15> psTex0{0xffff0200, 0x0200001f, 0x80000000, 0xb0030000,
                                              0x0200001f, 0x90000000, 0xa00f0800, 0x03000042,
                                              0x800f0000, 0xb0e40000, 0xa0e40800, 0x02000001,
                                              0x800f0800, 0x80e40000, 0xffff};
        const std::array<unsigned, 11> vsPass{0xfffe0300, 0x0200001f, 0x80000000, 0x900f0000,
                                              0x0200001f, 0x80000000, 0xe00f0000, 0x02000001,
                                              0xe00f0000, 0x90e40000, 0x0000ffff};
        auto* ps = dxmt9c_device_create_pixel_shader(dynFixture.device, psTex0.data(), nullptr);
        auto* vs = dxmt9c_device_create_vertex_shader(dynFixture.device, vsPass.data(), nullptr);
        check(ps && vs, "Wave1 dynamic inline staging shaders");

        auto writeDyn = [&](unsigned color, unsigned flags) {
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(dynTex, 0, &lr, nullptr, flags) == 0 && lr.bits,
                "Wave1 dynamic tex lock");
          std::memcpy(lr.bits, &color, sizeof(color));
          check(dxmt9c_texture_unlock_rect(dynTex, 0) == 0, "Wave1 dynamic tex unlock");
        };
        struct TexVertex {
          float x, y, z, rhw;
          unsigned color;
          float u, v;
        };
        auto buildDraw = [&](D9CSurface* rt) {
          Wire w;
          bind(w, dynFixture);
          const auto rtH = w.handle(rt->wireIdentity);
          const auto texH = w.handle(dynTex->wireIdentity);
          const auto vsH = w.handle(vs->wireIdentity);
          const auto psH = w.handle(ps->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                  section(2, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                                  arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                      {{0, 1, vsH, 0}, {1, 1, psH, 0}}})}));
          clear(w, 1, 0xff000000u);
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4;
          h.primitiveCount = 1;
          h.stride = sizeof(TexVertex);
          auto vertices =
              arraySection(25, std::array<TexVertex, 3>{{{-1, -1, .5f, 1, 0xffffffff, 0, 0},
                                                         {33, -1, .5f, 1, 0xffffffff, 2, 0},
                                                         {-1, 33, .5f, 1, 0xffffffff, 0, 2}}});
          vertices.elementSize = 1;
          vertices.count = vertices.bytes.size();
          w.record(3, state(h, {vertices}));
          return w;
        };

        writeDyn(0xffff0000u, 0x2000u);  // D3DLOCK_DISCARD: RED
        dynFixture.commitAsync(buildDraw(rt0));
        writeDyn(0xff00ff00u, 0x2000u);  // D3DLOCK_DISCARD: GREEN inline into deferred stream
        dynFixture.submit(buildDraw(rt1));

        auto readPixel = [&](D9CSurface* rt, unsigned expected, const char* label) {
          core::ReadbackPixels rb;
          check(dynFixture.upper()->readbackSurface({.source = rt->obj->handle()}, rb), label);
          const auto* p = rb.bytes.data() + 8 * rb.pitch + 8 * 4;
          const unsigned actual = unsigned(p[0]) | (unsigned(p[1]) << 8) | (unsigned(p[2]) << 16) |
                                  (unsigned(p[3]) << 24);
          check(actual == expected, label);
        };
        readPixel(rt0, 0xffff0000u, "Wave1 inline dynamic staging preserves RED for rt0");
        readPixel(rt1, 0xff00ff00u, "Wave1 inline dynamic staging shows GREEN for rt1");

        dxmt9c_shader_release(ps);
        dxmt9c_shader_release(vs);
        dxmt9c_surface_release(rt1);
        dxmt9c_surface_release(rt0);
        dxmt9c_texture_release(dynTex);
        std::printf("PASS: wave1-inline-dynamic-texture-staging\n");
      }
      {
        // Regression test for DirectWire FFP transform-slot indexing:
        // DirectEncodeState::transforms is indexed by raw D3DTRANSFORMSTATETYPE
        // (D3DTS_VIEW=2, D3DTS_PROJECTION=3, D3DTS_TEXTURE0..7=16..23,
        // D3DTS_WORLD..255=256..511), not core::XFORM_* compact slots.
        // Place an FFP XYZ|DIFFUSE triangle at world (100, 200, 300) so it is
        // completely outside clip space unless WORLD (256), VIEW (2), and
        // PROJECTION (3) are all applied.
        Fixture ffpTf;
        struct LitVertex {
          float x, y, z;
          unsigned color;
        };
        auto translationMatrix = [](float tx, float ty, float tz) {
          D9CMatrix m{};
          m.m[0] = 1.0f;
          m.m[5] = 1.0f;
          m.m[10] = 1.0f;
          m.m[15] = 1.0f;
          m.m[12] = tx;
          m.m[13] = ty;
          m.m[14] = tz;
          return m;
        };
        Wire w;
        bind(w, ffpTf);
        clear(w, 1, 0xff000000u);
        const std::array<D9CDrawPacketTransform, 3> transforms{{
            {256u, 0u, translationMatrix(-100.0f, 0.0f, 0.0f)},  // D3DTS_WORLD
            {2u, 0u, translationMatrix(0.0f, -200.0f, 0.0f)},    // D3DTS_VIEW
            {3u, 0u, translationMatrix(0.0f, 0.0f, -299.5f)},    // D3DTS_PROJECTION
        }};
        const std::array<D9CCommandChunkWireRenderState, 4> rs{{
            {137u, 0u},  // D3DRS_LIGHTING = FALSE
            {22u, 1u},   // D3DRS_CULLMODE = D3DCULL_NONE
            {7u, 0u},    // D3DRS_ZENABLE = FALSE
            {27u, 0u},   // D3DRS_ALPHABLENDENABLE = FALSE
        }};
        const std::array<D9CDrawPacketTextureStageState, 2> tss{{
            {0u, 1u, 3u},  // D3DTSS_COLOROP = D3DTOP_SELECTARG2 (DIFFUSE)
            {0u, 4u, 3u},  // D3DTSS_ALPHAOP = D3DTOP_SELECTARG2 (DIFFUSE)
        }};
        w.record(
            28, state({}, {arraySection(1, rs), arraySection(13, tss), arraySection(15, transforms),
                           section(5, D9CCommandChunkWireVertexInput{1, 0, 0x42u, kNull}),
                           arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                               {{0, 1, kNull, 0}, {1, 1, kNull, 0}}})}));
        D9CCommandChunkWireDrawHeader h{};
        h.primitiveType = 4;  // D3DPT_TRIANGLELIST
        h.primitiveCount = 1;
        h.stride = sizeof(LitVertex);
        auto verts = arraySection(25, std::array<LitVertex, 3>{{
                                          {99.0f, 199.0f, 300.0f, 0xff00ff00u},
                                          {103.0f, 199.0f, 300.0f, 0xff00ff00u},
                                          {99.0f, 203.0f, 300.0f, 0xff00ff00u},
                                      }});
        verts.elementSize = 1;
        verts.count = verts.bytes.size();
        w.record(3, state(h, {verts}));
        ffpTf.submit(w);
        core::ReadbackPixels rb;
        check(ffpTf.upper()->readbackSurface({.source = ffpTf.target->obj->handle()}, rb),
              "ffp transformed draw readback");
        const auto* p = rb.bytes.data() + (kSize / 2) * rb.pitch + (kSize / 2) * 4;
        const unsigned actual = unsigned(p[0]) | (unsigned(p[1]) << 8) | (unsigned(p[2]) << 16) |
                                (unsigned(p[3]) << 24);
        check(actual == 0xff00ff00u, "FFP WORLD/VIEW/PROJECTION transforms must move world-space "
                                     "triangle into clip space");
        std::printf("PASS: direct-wire-ffp-world-view-proj-transforms\n");
      }
      {
        // Regression test for multi-slice D3DLOCK_NOOVERWRITE UMA zero-copy with
        // positive BaseVertexIndex when an earlier slice for the same VB starts at
        // dstOffset == 0 (<= s.streams[0].offset).
        Fixture multiSlice;
        constexpr unsigned kUsageDynamicWriteOnly = 0x208u;
        auto* dynVb = dxmt9c_device_create_vertex_buffer_shared(
            multiSlice.device, 16 * sizeof(Vertex), kUsageDynamicWriteOnly, 0x44, 0, nullptr,
            nullptr);
        auto* localIb = dxmt9c_device_create_index_buffer_shared(multiSlice.device, 6, 0, 101, 0,
                                                                 nullptr, nullptr);
        check(dynVb && localIb, "create dynVb and localIb for multi-slice NOOVERWRITE test");
        Fixture::upload(localIb, std::array<unsigned short, 3>{{0, 1, 2}});

        D9CWireObjectIdentity vbId{};
        check(dxmt9c_buffer_get_wire_identity(dynVb, &vbId) == 0, "query dynVb wire identity");

        auto& ring = *multiSlice.device->sharedUploadRing;
        ring.consumerTracker.reset();
        __atomic_store_n(&ring.header->consumerCursor, 0u, __ATOMIC_RELEASE);

        const auto redVerts = Fixture::vertices(0xffff0000u);
        const auto greenVerts = Fixture::vertices(0xff00ff00u);
        const auto blueVerts = Fixture::vertices(0xff0000ffu);
        constexpr std::uint32_t kSliceBytes = 3u * sizeof(Vertex);
        std::memset(ring.data, 0, 2048u + kSliceBytes);
        std::memcpy(ring.data + 0u, redVerts.data(), kSliceBytes);
        std::memcpy(ring.data + 1024u, greenVerts.data(), kSliceBytes);
        std::memcpy(ring.data + 2048u, blueVerts.data(), kSliceBytes);
        const std::uint64_t c0 = kSliceBytes;
        const std::uint64_t c1 = 1024u + kSliceBytes;
        const std::uint64_t c2 = 2048u + kSliceBytes;
        __atomic_store_n(&ring.header->producerCursor, c2, __ATOMIC_RELEASE);

        auto recordUpload = [&](Wire& wire, std::uint32_t dstOff, std::uint32_t srcOff,
                                std::uint32_t flags, std::uint64_t newCursor) {
          struct UploadRec {
            D9CCommandRecordCommitSharedUploadRanges hdr{};
            D9CBufferRangeUpload range{};
          };
          UploadRec rec{};
          rec.hdr.rangeCount = 1u;
          rec.hdr.newProducerCursor = newCursor;
          rec.range.objectId = vbId.objectId;
          rec.range.generation = vbId.generation;
          rec.range.dstOffset = dstOff;
          rec.range.srcOffset = srcOff;
          rec.range.size = kSliceBytes;
          rec.range.flags = flags;
          wire.record(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, rec);
        };

        Wire w;
        bind(w, multiSlice);
        clear(w, 1, 0xff000000u);
        recordUpload(w, 0u, 0u, D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE, c0);
        recordUpload(w, 8u * sizeof(Vertex), 1024u, D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE, c1);

        w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                section(10, D9CRect{0, 0, int(kSize / 2), int(kSize)})}));
        const auto vbH0 = w.handle(dynVb->wireIdentity);
        const auto ibH0 = w.handle(localIb->wireIdentity);
        D9CCommandChunkWireDrawHeader h0{};
        h0.primitiveType = 4;
        h0.primitiveCount = 1;
        h0.baseVertex = 0;
        h0.numVertices = 3;
        w.record(2, state(h0, {section(3, D9CCommandChunkWireStreamBinding{0, 1, vbH0, 0,
                                                                           sizeof(Vertex), 1, 0}),
                               section(6, D9CCommandChunkWireIndexBinding{1, ibH0})}));

        w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                section(10, D9CRect{int(kSize / 2), 0, int(kSize), int(kSize)})}));
        const auto vbH1 = w.handle(dynVb->wireIdentity);
        const auto ibH1 = w.handle(localIb->wireIdentity);
        D9CCommandChunkWireDrawHeader h1{};
        h1.primitiveType = 4;
        h1.primitiveCount = 1;
        h1.baseVertex = 8;
        h1.numVertices = 3;
        w.record(2, state(h1, {section(3, D9CCommandChunkWireStreamBinding{0, 1, vbH1, 0,
                                                                           sizeof(Vertex), 1, 0}),
                               section(6, D9CCommandChunkWireIndexBinding{1, ibH1})}));

        // Trailing DISCARD in the same chunk causes both preceding NOOVERWRITE uploads
        // to use zero-copy ring slice overrides (zcMode == 2).
        recordUpload(w, 0u, 2048u, D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD, c2);

        multiSlice.submit(w);
        const auto pixels = multiSlice.pixels();
        pixel(pixels, 2, kSize / 2, 0xffff0000u);
        pixel(pixels, kSize - 2, kSize / 2, 0xff00ff00u);

        dxmt9c_buffer_release(localIb);
        dxmt9c_buffer_release(dynVb);
        std::printf("PASS: direct-wire-nooverwrite-multislice-basevertex\n");
      }
      {
        // Regression test for FFP texture-stage cascade termination:
        // Stage 1 D3DTSS_COLOROP = D3DTOP_DISABLE must stop stage 2+ even when
        // stage 1 D3DTSS_ALPHAOP is non-disable and stage 2 selects TFACTOR.
        Fixture ffpCascade;
        Wire w;
        bind(w, ffpCascade);
        clear(w, 1, 0xff000000u);
        const std::array<D9CCommandChunkWireRenderState, 1> rs{{
            {60u, 0xffff0000u},  // D3DRS_TEXTUREFACTOR = RED
        }};
        const std::array<D9CDrawPacketTextureStageState, 8> tss{{
            {0u, 1u, 3u},  // stage 0 COLOROP = SELECTARG2 (DIFFUSE)
            {0u, 4u, 3u},  // stage 0 ALPHAOP = SELECTARG2 (DIFFUSE)
            {1u, 1u, 1u},  // stage 1 COLOROP = DISABLE
            {1u, 4u, 2u},  // stage 1 ALPHAOP = SELECTARG1 (must be ignored)
            {2u, 1u, 2u},  // stage 2 COLOROP = SELECTARG1 (must NOT run)
            {2u, 2u, 3u},  // stage 2 COLORARG1 = TFACTOR (RED)
            {2u, 4u, 2u},  // stage 2 ALPHAOP = SELECTARG1
            {2u, 5u, 3u},  // stage 2 ALPHAARG1 = TFACTOR
        }};
        w.record(28, state({}, {arraySection(1, rs), arraySection(13, tss)}));
        draw(w, ffpCascade, 3, 0xff00ff00u);
        ffpCascade.submit(w);
        const auto pixels = ffpCascade.pixels();
        pixel(pixels, kSize / 2, kSize / 2, 0xff00ff00u);
        std::printf("PASS: direct-wire-ffp-stage-disable-cascade\n");
      }
      {
        // GPU oracle for D3DRS_SRGBWRITEENABLE:
        // 1) Mid-pass toggle (0 -> 1 -> 0) within a single chunk splits passes cleanly
        //    and encodes exact IEC 61966-2-1 linear->sRGB on RGB while keeping alpha linear.
        // 2) Coalesced Clear on an sRGB-write pass preserves raw D3DCOLOR bytes (no double-gamma).
        // 3) MSAA 4x render target + sRGB resolve view resolves sRGB-encoded pixels cleanly.
        Fixture srgbFx;
        const std::array<unsigned, 5> psConstCode{0xffff0200u, 0x02000001u, 0x800f0800u,
                                                  0xa0e40000u, 0xffffu};
        auto* psConst =
            dxmt9c_device_create_pixel_shader(srgbFx.device, psConstCode.data(), nullptr);
        check(psConst, "sRGB oracle pixel shader");

        auto checkChannelNear = [](unsigned actual, unsigned expected, unsigned tol,
                                   const char* label) {
          const unsigned diff = actual > expected ? (actual - expected) : (expected - actual);
          if (diff > tol) {
            std::fprintf(stderr, "%s: actual=%u expected=%u tol=%u\n", label, actual, expected,
                         tol);
            check(false, label);
          }
        };
        auto checkBgraNear = [&](const std::vector<unsigned char>& bytes, unsigned x, unsigned y,
                                 unsigned expR, unsigned expG, unsigned expB, unsigned expA,
                                 unsigned tol, const char* label) {
          const unsigned off = (y * kSize + x) * 4u;
          checkChannelNear(bytes[off + 2u], expR, tol, label);
          checkChannelNear(bytes[off + 1u], expG, tol, label);
          checkChannelNear(bytes[off + 0u], expB, tol, label);
          checkChannelNear(bytes[off + 3u], expA, tol, label);
        };

        // Test 1: Mid-pass RS_SRGB_WRITE_ENABLE toggle 0 -> 1 -> 0 with c0 = (0.25, 0.5, 0.75, 0.5)
        {
          Wire w;
          bind(w, srgbFx);
          const auto psH = w.handle(psConst->wireIdentity);
          w.record(28, state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, psH, 0})}));
          std::vector<std::byte> c0;
          append(c0, D9CCommandChunkWireSetConst{0, 1});
          append(c0, std::array<float, 4>{0.25f, 0.50f, 0.75f, 0.50f});
          w.record(17, c0);
          clear(w, 1, 0xff000000u);

          // Left half (x=0..7): SRGBWRITEENABLE = 0 -> linear (64, 128, 191, 128)
          w.record(28, state({}, {arraySection(1,
                                               std::array<D9CCommandChunkWireRenderState, 2>{
                                                   {{174u, 1u}, {194u, 0u}}}),
                                  section(10, D9CRect{0, 0, int(kSize / 2), int(kSize)})}));
          draw(w, srgbFx, 3, 0xffffffffu);

          // Right half (x=8..15): SRGBWRITEENABLE = 1 -> sRGB (137, 188, 225, 128)
          w.record(28,
                   state({}, {arraySection(1,
                                           std::array<D9CCommandChunkWireRenderState, 2>{
                                               {{174u, 1u}, {194u, 1u}}}),
                              section(10, D9CRect{int(kSize / 2), 0, int(kSize), int(kSize)})}));
          draw(w, srgbFx, 3, 0xffffffffu);

          // Bottom-right quarter (x=8..15, y=8..15): toggle back to SRGBWRITEENABLE = 0 -> linear
          w.record(
              28,
              state(
                  {},
                  {arraySection(
                       1, std::array<D9CCommandChunkWireRenderState, 2>{{{174u, 1u}, {194u, 0u}}}),
                   section(10, D9CRect{int(kSize / 2), int(kSize / 2), int(kSize), int(kSize)})}));
          draw(w, srgbFx, 3, 0xffffffffu);

          srgbFx.submit(w);
          const auto px = srgbFx.pixels();
          checkBgraNear(px, 2, 2, 64, 128, 191, 128, 2, "sRGB OFF left half must stay linear");
          checkBgraNear(px, 12, 2, 137, 188, 225, 128, 2,
                        "sRGB ON top-right must encode linear->sRGB with linear alpha");
          checkBgraNear(px, 12, 12, 64, 128, 191, 128, 2,
                        "sRGB OFF toggle-back bottom-right must restore linear output");
          std::printf("PASS: direct-wire-srgb-write-enable-midpass-toggle\n");
        }

        // Test 2: Clear coalesced into an SRGBWRITEENABLE=1 pass preserves raw D3DCOLOR bytes.
        {
          Wire w;
          bind(w, srgbFx);
          const auto psH = w.handle(psConst->wireIdentity);
          w.record(28, state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, psH, 0}),
                                  arraySection(1, std::array<D9CCommandChunkWireRenderState, 2>{
                                                      {{174u, 0u}, {194u, 1u}}})}));
          std::vector<std::byte> c0;
          append(c0, D9CCommandChunkWireSetConst{0, 1});
          append(c0, std::array<float, 4>{0.25f, 0.50f, 0.75f, 0.50f});
          w.record(17, c0);
          clear(w, 1, 0x804080c0u);
          w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174u, 1u}),
                                  section(10, D9CRect{int(kSize / 2), int(kSize / 2), int(kSize),
                                                      int(kSize)})}));
          draw(w, srgbFx, 3, 0xffffffffu);
          srgbFx.submit(w);
          const auto px = srgbFx.pixels();
          checkBgraNear(px, 2, 2, 0x40, 0x80, 0xc0, 0x80, 1,
                        "Clear on sRGB pass must write raw D3DCOLOR without double-gamma");
          checkBgraNear(px, 12, 12, 137, 188, 225, 128, 2,
                        "Draw in sRGB pass after Clear must still encode linear->sRGB");
          std::printf("PASS: direct-wire-srgb-write-enable-clear-raw-d3dcolor\n");
        }

        // Test 3: MSAA 4x RT with SRGBWRITEENABLE=1 + StretchRect resolve.
        {
          auto* msaaRt = dxmt9c_device_create_render_target(srgbFx.device, kSize, kSize, 21, 4, 0,
                                                            0, nullptr, nullptr);
          check(msaaRt, "create MSAA 4x RT for sRGB oracle");
          Wire w;
          bind(w, srgbFx);
          const auto msaaH = w.handle(msaaRt->wireIdentity);
          const auto psH = w.handle(psConst->wireIdentity);
          w.record(28,
                   state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, msaaH, 0}),
                              section(4, D9CCommandChunkWireShaderBinding{1, 1, psH, 0}),
                              arraySection(1, std::array<D9CCommandChunkWireRenderState, 2>{
                                                  {{174u, 0u}, {194u, 1u}}})}));
          std::vector<std::byte> c0;
          append(c0, D9CCommandChunkWireSetConst{0, 1});
          append(c0, std::array<float, 4>{0.25f, 0.50f, 0.75f, 0.50f});
          w.record(17, c0);
          clear(w, 1, 0xff102030u);
          draw(w, srgbFx, 3, 0xffffffffu);
          const auto srcH = w.handle(msaaRt->wireIdentity);
          const auto dstH = w.handle(srgbFx.target->wireIdentity);
          w.record(22, D9CCommandChunkWireStretchRect{srcH, dstH, 0, 0, 1, 0, {}, {}});
          srgbFx.submit(w);
          const auto px = srgbFx.pixels();
          checkBgraNear(px, kSize / 2, kSize / 2, 137, 188, 225, 128, 2,
                        "MSAA 4x sRGB RT resolve must output linear->sRGB encoded pixels");
          dxmt9c_surface_release(msaaRt);
          std::printf("PASS: direct-wire-srgb-write-enable-msaa-4x-resolve\n");
        }

        dxmt9c_shader_release(psConst);
      }
      {
        // GPU oracle for Depth-Stencil StretchRect:
        // 1) D24S8 -> D24S8 hardware blit copy preserves depth values AND clears
        //    undefinedAspectMask depth/stencil bits so the next pass loads the copied depth.
        // 2) D24X8 -> INTZ cross-D3D9-format blit copy (same Metal Depth32Float format).
        auto runDepthStretchOracle = [&](unsigned srcFmt, bool dstIsIntz, const char* label) {
          Fixture depthFx;
          auto* dsSrc = dxmt9c_device_create_depth_stencil(depthFx.device, kSize, kSize, srcFmt, 0,
                                                           0, 0, nullptr, nullptr);
          check(dsSrc, "create source depth surface");
          D9CTexture* intzTex = nullptr;
          D9CSurface* dsDst = nullptr;
          if (dstIsIntz) {
            constexpr unsigned kFmtIntz = 0x5a544e49u;  // 'INTZ'
            intzTex = dxmt9c_device_create_texture_shared(depthFx.device, kSize, kSize, 1, 2u,
                                                          kFmtIntz, 0, nullptr, nullptr);
            check(intzTex, "create INTZ destination texture");
            dsDst = dxmt9c_texture_get_surface_level(intzTex, 0, nullptr);
          } else {
            dsDst = dxmt9c_device_create_depth_stencil(depthFx.device, kSize, kSize, srcFmt, 0, 0,
                                                       0, nullptr, nullptr);
          }
          check(dsDst, "create destination depth surface");

          auto drawUpAtZ = [&](Wire& w, float zVal, unsigned argb) {
            D9CCommandChunkWireDrawHeader h{};
            h.primitiveType = 4;
            h.primitiveCount = 2;
            h.stride = sizeof(Vertex);
            const std::array<Vertex, 6> quad{{
                {-1.0f, -1.0f, zVal, 1.0f, argb},
                {33.0f, -1.0f, zVal, 1.0f, argb},
                {-1.0f, 33.0f, zVal, 1.0f, argb},
                {-1.0f, 33.0f, zVal, 1.0f, argb},
                {33.0f, -1.0f, zVal, 1.0f, argb},
                {33.0f, 33.0f, zVal, 1.0f, argb},
            }};
            auto verts = arraySection(25, quad);
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3, state(h, {verts}));
          };

          Wire w;
          bind(w, depthFx);
          const auto srcBind = w.handle(dsSrc->wireIdentity);
          w.record(28, state({}, {section(8, D9CCommandChunkWireDepthStencilBinding{1, srcBind}),
                                  arraySection(1, std::array<D9CCommandChunkWireRenderState, 4>{
                                                      {{7u, 1u},   // RS_Z_ENABLE = TRUE
                                                       {14u, 1u},  // RS_Z_WRITE_ENABLE = TRUE
                                                       {23u, 8u},  // RS_Z_FUNC = ALWAYS
                                                       {174u, 0u}}})}));
          clear(w, 3u, 0xff000000u, 1.0f, 0u);
          drawUpAtZ(w, 0.25f, 0xff112233u);

          // Copy dsSrc -> dsDst via StretchRect (full surface, non-MSAA).
          const auto srSrc = w.handle(dsSrc->wireIdentity);
          const auto srDst = w.handle(dsDst->wireIdentity);
          w.record(22, D9CCommandChunkWireStretchRect{srSrc, srDst, 0, 0, 1, 0, {}, {}});

          // Bind dsDst WITHOUT clearing depth; clear color only, then depth-test against 0.25.
          const auto dstBind = w.handle(dsDst->wireIdentity);
          w.record(28, state({}, {section(8, D9CCommandChunkWireDepthStencilBinding{1, dstBind}),
                                  arraySection(1, std::array<D9CCommandChunkWireRenderState, 3>{
                                                      {{7u, 1u},   // RS_Z_ENABLE = TRUE
                                                       {14u, 0u},  // RS_Z_WRITE_ENABLE = FALSE
                                                       {23u, 2u}}})}));  // RS_Z_FUNC = LESS
          clear(w, 1u, 0xff000000u);

          // Left half: z = 0.50 -> must FAIL depth test (0.50 < 0.25 is false) -> stays black.
          w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174u, 1u}),
                                  section(10, D9CRect{0, 0, int(kSize / 2), int(kSize)})}));
          drawUpAtZ(w, 0.50f, 0xffff0000u);

          // Right half: z = 0.10 -> must PASS depth test (0.10 < 0.25 is true) -> turns green.
          w.record(28,
                   state({}, {section(1, D9CCommandChunkWireRenderState{174u, 1u}),
                              section(10, D9CRect{int(kSize / 2), 0, int(kSize), int(kSize)})}));
          drawUpAtZ(w, 0.10f, 0xff00ff00u);

          depthFx.submit(w);
          const auto px = depthFx.pixels();
          pixel(px, 2, kSize / 2, 0xff000000u);
          pixel(px, kSize - 2, kSize / 2, 0xff00ff00u);

          dxmt9c_surface_release(dsDst);
          if (intzTex) dxmt9c_texture_release(intzTex);
          dxmt9c_surface_release(dsSrc);
          std::printf("PASS: %s\n", label);
        };

        runDepthStretchOracle(75u /* D3DFMT_D24S8 */, false,
                              "direct-wire-depth-stretch-rect-d24s8-to-d24s8");
        runDepthStretchOracle(83u /* D3DFMT_D24FS8 */, true,
                              "direct-wire-depth-stretch-rect-d24fs8-to-intz");
      }
      {
        // Regression test for sliceOverrideMayAffectConsumed:
        // Programmable VS + non-dirty stream 0 (no SetStreamSource on draw 2)
        // must still re-validate stage-in when an in-stream NOOVERWRITE slice
        // override shifts stream 0 to a 2-byte-unaligned ring offset.
        Fixture sliceProgFx;
        struct ProgVertex {
          float x, y, z, w;
          unsigned color;
        };
        constexpr unsigned kUsageDynamicWriteOnly = 0x208u;
        auto* dynVb = dxmt9c_device_create_vertex_buffer_shared(
            sliceProgFx.device, 16u * sizeof(ProgVertex), kUsageDynamicWriteOnly, 0u, 0u, nullptr,
            nullptr);
        auto* localIb = dxmt9c_device_create_index_buffer_shared(
            sliceProgFx.device, 3u * sizeof(std::uint16_t), 0u, 101u, 0u, nullptr, nullptr);
        check(dynVb && localIb, "create dynamic vb/ib for prog slice override regression");

        void* ibBits = nullptr;
        check(dxmt9c_buffer_lock(localIb, 0, 0, &ibBits, 0) == 0 && ibBits, "lock localIb");
        const std::array<std::uint16_t, 3> idx{{0u, 1u, 2u}};
        std::memcpy(ibBits, idx.data(), sizeof(idx));
        check(dxmt9c_buffer_unlock(localIb) == 0, "unlock localIb");

        const std::array<unsigned, 20> vsPosColor{{
            0xfffe0300u, 0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
            0x0200001fu, 0x8000000au, 0x900f0001u,               // dcl_color0 v1
            0x0200001fu, 0x80000000u, 0xe00f0000u,               // dcl_position o0
            0x0200001fu, 0x8000000au, 0xe00f0001u,               // dcl_color0 o1
            0x02000001u, 0xe00f0000u, 0x90e40000u,               // mov o0, v0
            0x02000001u, 0xe00f0001u, 0x90e40001u,               // mov o1, v1
            0x0000ffffu,
        }};
        const std::array<unsigned, 8> psColor{{
            0xffff0300u,
            0x0200001fu,
            0x8000000au,
            0x900f0000u,  // dcl_color0 v0
            0x02000001u,
            0x800f0800u,
            0x90e40000u,  // mov oC0, v0
            0x0000ffffu,
        }};
        const std::array<D9CVertexElement, 3> declElems{{
            {0, 0, 3 /*D3DDECLTYPE_FLOAT4*/, 0, 0 /*POSITION*/, 0},
            {0, 16, 4 /*D3DDECLTYPE_D3DCOLOR*/, 0, 10 /*COLOR*/, 0},
            {0xff, 0, 17 /*D3DDECLTYPE_UNUSED*/, 0, 0, 0},
        }};
        auto* vs =
            dxmt9c_device_create_vertex_shader(sliceProgFx.device, vsPosColor.data(), nullptr);
        auto* ps = dxmt9c_device_create_pixel_shader(sliceProgFx.device, psColor.data(), nullptr);
        auto* decl =
            dxmt9c_device_create_vertex_declaration(sliceProgFx.device, declElems.data(), nullptr);
        check(vs && ps && decl, "create shaders/decl for prog slice override regression");

        D9CWireObjectIdentity vbId{};
        check(dxmt9c_buffer_get_wire_identity(dynVb, &vbId) == 0, "vb wire id");

        auto makeTri = [](unsigned argb) {
          return std::array<ProgVertex, 3>{{
              {-1.0f, -1.0f, 0.5f, 1.0f, argb},
              {3.0f, -1.0f, 0.5f, 1.0f, argb},
              {-1.0f, 3.0f, 0.5f, 1.0f, argb},
          }};
        };
        const auto redTri = makeTri(0xffff0000u);
        const auto greenTri = makeTri(0xff00ff00u);
        const auto blueTri = makeTri(0xff0000ffu);
        constexpr std::uint32_t kSliceBytes = 3u * sizeof(ProgVertex);
        constexpr std::uint32_t kUnalignedRingOff = 1026u;  // (1026 & 3) == 2

        auto& ring = *sliceProgFx.device->sharedUploadRing;
        std::memset(ring.data, 0, 2048u + kSliceBytes);
        std::memcpy(ring.data + 0u, redTri.data(), kSliceBytes);
        std::memcpy(ring.data + kUnalignedRingOff, greenTri.data(), kSliceBytes);
        std::memcpy(ring.data + 2048u, blueTri.data(), kSliceBytes);
        const std::uint64_t c0 = kSliceBytes;
        const std::uint64_t c1 = kUnalignedRingOff + kSliceBytes;
        const std::uint64_t c2 = 2048u + kSliceBytes;
        __atomic_store_n(&ring.header->producerCursor, c2, __ATOMIC_RELEASE);

        auto recordUpload = [&](Wire& wire, std::uint32_t dstOff, std::uint32_t srcOff,
                                std::uint32_t flags, std::uint64_t newCursor) {
          struct UploadRec {
            D9CCommandRecordCommitSharedUploadRanges hdr{};
            D9CBufferRangeUpload range{};
          };
          UploadRec rec{};
          rec.hdr.rangeCount = 1u;
          rec.hdr.newProducerCursor = newCursor;
          rec.range.objectId = vbId.objectId;
          rec.range.generation = vbId.generation;
          rec.range.dstOffset = dstOff;
          rec.range.srcOffset = srcOff;
          rec.range.size = kSliceBytes;
          rec.range.flags = flags;
          wire.record(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, rec);
        };

        Wire w;
        bind(w, sliceProgFx);
        clear(w, 1, 0xff000000u);
        recordUpload(w, 0u, 0u, D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE, c0);
        recordUpload(w, 8u * sizeof(ProgVertex), kUnalignedRingOff,
                     D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE, c1);

        const auto vsH = w.handle(vs->wireIdentity);
        const auto psH = w.handle(ps->wireIdentity);
        const auto declH = w.handle(decl->wireIdentity);
        const auto vbH = w.handle(dynVb->wireIdentity);
        const auto ibH = w.handle(localIb->wireIdentity);
        w.record(
            28, state({}, {arraySection(4,
                                        std::array<D9CCommandChunkWireShaderBinding, 2>{
                                            {{0, 1, vsH, 0}, {1, 1, psH, 0}}}),
                           section(5, D9CCommandChunkWireVertexInput{1, 1, 0u, declH}),
                           section(3, D9CCommandChunkWireStreamBinding{0, 1, vbH, 0u,
                                                                       sizeof(ProgVertex), 1u, 0u}),
                           section(6, D9CCommandChunkWireIndexBinding{1, ibH}),
                           section(1, D9CCommandChunkWireRenderState{174u, 1u}),
                           section(10, D9CRect{0, 0, int(kSize / 2), int(kSize)})}));
        D9CCommandChunkWireDrawHeader h0{};
        h0.primitiveType = 4u;
        h0.primitiveCount = 1u;
        h0.baseVertex = 0;
        h0.numVertices = 3u;
        w.record(2, state(h0, {}));

        // Draw 2: NO stream binding section (dirtyStreamMask == 0); baseVertex=8 selects
        // the 2-byte-unaligned slice override on stream 0.
        w.record(28, state({}, {section(10, D9CRect{int(kSize / 2), 0, int(kSize), int(kSize)})}));
        D9CCommandChunkWireDrawHeader h1{};
        h1.primitiveType = 4u;
        h1.primitiveCount = 1u;
        h1.baseVertex = 8;
        h1.numVertices = 3u;
        w.record(2, state(h1, {}));

        // Trailing DISCARD forces both preceding NOOVERWRITE uploads into slice overrides.
        recordUpload(w, 0u, 2048u, D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD, c2);

        sliceProgFx.submit(w);
        const auto px = sliceProgFx.pixels();
        pixel(px, 2, kSize / 2, 0xffff0000u);
        pixel(px, kSize - 2, kSize / 2, 0xff00ff00u);

        dxmt9c_vdecl_release(decl);
        dxmt9c_shader_release(ps);
        dxmt9c_shader_release(vs);
        dxmt9c_buffer_release(localIb);
        dxmt9c_buffer_release(dynVb);
        std::printf("PASS: direct-wire-prog-vs-nooverwrite-unaligned-slice-override\n");
      }
      {
        // Wave 1 Step 5c regression: DISCARD followed by NOOVERWRITE, then a single
        // DrawIndexedPrimitive spanning both ranges, followed by a trailing DISCARD.
        Fixture spanFx;
        struct ProgVertex {
          float x, y, z, w;
          unsigned color;
        };
        constexpr unsigned kUsageDynamicWriteOnly = 0x208u;
        auto* dynVb = dxmt9c_device_create_vertex_buffer_shared(
            spanFx.device, 16u * sizeof(ProgVertex), kUsageDynamicWriteOnly, 0u, 0u, nullptr,
            nullptr);
        auto* localIb = dxmt9c_device_create_index_buffer_shared(
            spanFx.device, 6u * sizeof(std::uint16_t), 0u, 101u, 0u, nullptr, nullptr);
        check(dynVb && localIb, "create dynamic vb/ib for discard+nooverwrite span regression");

        void* ibBits = nullptr;
        check(dxmt9c_buffer_lock(localIb, 0, 0, &ibBits, 0) == 0 && ibBits, "lock spanIb");
        const std::array<std::uint16_t, 6> idx{{0u, 1u, 2u, 3u, 4u, 5u}};
        std::memcpy(ibBits, idx.data(), sizeof(idx));
        check(dxmt9c_buffer_unlock(localIb) == 0, "unlock spanIb");

        const std::array<unsigned, 20> vsPosColor{{
            0xfffe0300u, 0x0200001fu, 0x80000000u, 0x900f0000u, 0x0200001fu,
            0x8000000au, 0x900f0001u, 0x0200001fu, 0x80000000u, 0xe00f0000u,
            0x0200001fu, 0x8000000au, 0xe00f0001u, 0x02000001u, 0xe00f0000u,
            0x90e40000u, 0x02000001u, 0xe00f0001u, 0x90e40001u, 0x0000ffffu,
        }};
        const std::array<unsigned, 8> psColor{{
            0xffff0300u,
            0x0200001fu,
            0x8000000au,
            0x900f0000u,
            0x02000001u,
            0x800f0800u,
            0x90e40000u,
            0x0000ffffu,
        }};
        const std::array<D9CVertexElement, 3> declElems{{
            {0, 0, 3 /*D3DDECLTYPE_FLOAT4*/, 0, 0 /*POSITION*/, 0},
            {0, 16, 4 /*D3DDECLTYPE_D3DCOLOR*/, 0, 10 /*COLOR*/, 0},
            {0xff, 0, 17 /*D3DDECLTYPE_UNUSED*/, 0, 0, 0},
        }};
        auto* vs = dxmt9c_device_create_vertex_shader(spanFx.device, vsPosColor.data(), nullptr);
        auto* ps = dxmt9c_device_create_pixel_shader(spanFx.device, psColor.data(), nullptr);
        auto* decl =
            dxmt9c_device_create_vertex_declaration(spanFx.device, declElems.data(), nullptr);
        check(vs && ps && decl, "create shaders/decl for discard+nooverwrite span regression");

        D9CWireObjectIdentity vbId{};
        check(dxmt9c_buffer_get_wire_identity(dynVb, &vbId) == 0, "span vb wire id");

        const std::array<ProgVertex, 3> leftRed{{
            {-1.0f, -1.0f, 0.5f, 1.0f, 0xffff0000u},
            {0.0f, -1.0f, 0.5f, 1.0f, 0xffff0000u},
            {-1.0f, 3.0f, 0.5f, 1.0f, 0xffff0000u},
        }};
        const std::array<ProgVertex, 3> rightGreen{{
            {0.0f, -1.0f, 0.5f, 1.0f, 0xff00ff00u},
            {3.0f, -1.0f, 0.5f, 1.0f, 0xff00ff00u},
            {0.0f, 3.0f, 0.5f, 1.0f, 0xff00ff00u},
        }};
        const std::array<ProgVertex, 3> trailingBlue{{
            {-1.0f, -1.0f, 0.5f, 1.0f, 0xff0000ffu},
            {3.0f, -1.0f, 0.5f, 1.0f, 0xff0000ffu},
            {-1.0f, 3.0f, 0.5f, 1.0f, 0xff0000ffu},
        }};
        constexpr std::uint32_t kSliceBytes = 3u * sizeof(ProgVertex);
        auto& ring = *spanFx.device->sharedUploadRing;
        std::memset(ring.data, 0, 2048u + kSliceBytes);
        std::memcpy(ring.data + 0u, leftRed.data(), kSliceBytes);
        std::memcpy(ring.data + 512u, rightGreen.data(), kSliceBytes);
        std::memcpy(ring.data + 2048u, trailingBlue.data(), kSliceBytes);
        const std::uint64_t c0 = kSliceBytes;
        const std::uint64_t c1 = 512u + kSliceBytes;
        const std::uint64_t c2 = 2048u + kSliceBytes;
        __atomic_store_n(&ring.header->producerCursor, c2, __ATOMIC_RELEASE);

        auto recordUpload = [&](Wire& wire, std::uint32_t dstOff, std::uint32_t srcOff,
                                std::uint32_t flags, std::uint64_t newCursor) {
          struct UploadRec {
            D9CCommandRecordCommitSharedUploadRanges hdr{};
            D9CBufferRangeUpload range{};
          };
          UploadRec rec{};
          rec.hdr.rangeCount = 1u;
          rec.hdr.newProducerCursor = newCursor;
          rec.range.objectId = vbId.objectId;
          rec.range.generation = vbId.generation;
          rec.range.dstOffset = dstOff;
          rec.range.srcOffset = srcOff;
          rec.range.size = kSliceBytes;
          rec.range.flags = flags;
          wire.record(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, rec);
        };

        Wire w;
        bind(w, spanFx);
        clear(w, 1, 0xff000000u);
        recordUpload(w, 0u, 0u, D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD, c0);
        recordUpload(w, kSliceBytes, 512u, D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE, c1);
        const auto vsH = w.handle(vs->wireIdentity);
        const auto psH = w.handle(ps->wireIdentity);
        const auto declH = w.handle(decl->wireIdentity);
        const auto vbH = w.handle(dynVb->wireIdentity);
        const auto ibH = w.handle(localIb->wireIdentity);
        w.record(
            28, state({}, {arraySection(4,
                                        std::array<D9CCommandChunkWireShaderBinding, 2>{
                                            {{0, 1, vsH, 0}, {1, 1, psH, 0}}}),
                           section(5, D9CCommandChunkWireVertexInput{1, 1, 0u, declH}),
                           section(3, D9CCommandChunkWireStreamBinding{0, 1, vbH, 0u,
                                                                       sizeof(ProgVertex), 1u, 0u}),
                           section(6, D9CCommandChunkWireIndexBinding{1, ibH})}));
        D9CCommandChunkWireDrawHeader hSpan{};
        hSpan.primitiveType = 4u;
        hSpan.primitiveCount = 2u;
        hSpan.baseVertex = 0;
        hSpan.minVertex = 0u;
        hSpan.numVertices = 6u;
        hSpan.startIndex = 0u;
        w.record(2, state(hSpan, {}));
        recordUpload(w, 0u, 2048u, D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD, c2);

        spanFx.submit(w);
        const auto px = spanFx.pixels();
        pixel(px, 2, kSize / 2, 0xffff0000u);
        pixel(px, kSize - 2, kSize / 2, 0xff00ff00u);

        dxmt9c_vdecl_release(decl);
        dxmt9c_shader_release(ps);
        dxmt9c_shader_release(vs);
        dxmt9c_buffer_release(localIb);
        dxmt9c_buffer_release(dynVb);
        std::printf(
            "PASS: direct-wire-discard-plus-nooverwrite-spanning-draw-before-trailing-discard\n");
      }
      {
        // Wave 1 Step 1c regression: SharedCommandRing must scan forged FAST_SUMMARY
        // slots (catching hidden PRESENT) and reject malformed section bodies with failStop.
        // 1) Forged FAST_SUMMARY hiding a PRESENT record must still produce presentOrdinal.
        // Use two isolated fixtures and waitForSharedCommandRingIngested so we follow the
        // single-consumer worker contract without racing ingestPendingSharedCommandSlots.
        {
          Fixture ringFx1;
          check(ringFx1.device->sharedCommandRing != nullptr &&
                    ringFx1.device->sharedCommandRing->header != nullptr &&
                    ringFx1.device->sharedCommandRing->data != nullptr,
                "sharedCommandRing available (subtest 1)");
          auto& ring = *ringFx1.device->sharedCommandRing;
          auto* hdr = ring.header;

          Wire w;
          D9CCommandChunkWirePresent pres{};
          pres.sourceHandleIndex = w.handle(ringFx1.target->wireIdentity);
          w.record(D9C_COMMAND_RECORD_PRESENT, pres);
          const auto blob = w.blob();
          const std::uint64_t seq = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) + 1u;
          const std::uint32_t slotIdx = static_cast<std::uint32_t>((seq - 1u) % ring.slotCount);
          std::memcpy(ring.data + static_cast<std::size_t>(slotIdx) * ring.slotCapacity,
                      blob.data(), blob.size());
          auto& meta = hdr->slots[slotIdx];
          meta.byteSize = static_cast<std::uint32_t>(blob.size());
          meta.recordCount = static_cast<std::uint32_t>(w.records.size());
          meta.handleCount = static_cast<std::uint32_t>(w.handles.size());
          meta.seqToken = seq;
          meta.flags = D9C_SHARED_COMMAND_SLOT_FLAG_FAST_SUMMARY;
          meta.producerIdentity = {};
          __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
          __atomic_store_n(&hdr->producerSeq, seq, __ATOMIC_SEQ_CST);

          std::uint64_t presentOrd = 0u;
          const auto hr =
              dxmt9::d3d9::waitForSharedCommandRingIngested(ringFx1.device, &presentOrd);
          check(__atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) == 1u,
                "forged FAST_SUMMARY valid chunk ingests");
          check(__atomic_load_n(&meta.state, __ATOMIC_ACQUIRE) == 0u,
                "shared ring slot released after snapshotting into unix slab");
          check(ringFx1.device->lastIngestedPresentOrdinal.load(std::memory_order_acquire) != 0u,
                "forged FAST_SUMMARY hiding PRESENT still records unix presentOrdinal");
          if (hr == core::D3D_OK) {
            check(presentOrd != 0u,
                  "waitForSharedCommandRingIngested reports unix presentOrdinal on D3D_OK");
          }
        }

        // 2) Valid outer header/record table with malformed section body (OOB handleIndex)
        // must be rejected with non-D3D_OK and failStop == 1 without advancing consumerSeq.
        {
          Fixture ringFx2;
          check(ringFx2.device->sharedCommandRing != nullptr &&
                    ringFx2.device->sharedCommandRing->header != nullptr &&
                    ringFx2.device->sharedCommandRing->data != nullptr,
                "sharedCommandRing available (subtest 2)");
          auto& ring = *ringFx2.device->sharedCommandRing;
          auto* hdr = ring.header;

          Wire w;
          w.record(28, state({}, {section(5, D9CCommandChunkWireVertexInput{1, 1, 0u, 999u})}));
          const auto blob = w.blob();
          const std::uint64_t seq = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) + 1u;
          const std::uint32_t slotIdx = static_cast<std::uint32_t>((seq - 1u) % ring.slotCount);
          std::memcpy(ring.data + static_cast<std::size_t>(slotIdx) * ring.slotCapacity,
                      blob.data(), blob.size());
          auto& meta = hdr->slots[slotIdx];
          meta.byteSize = static_cast<std::uint32_t>(blob.size());
          meta.recordCount = static_cast<std::uint32_t>(w.records.size());
          meta.handleCount = static_cast<std::uint32_t>(w.handles.size());
          meta.seqToken = seq;
          meta.flags = D9C_SHARED_COMMAND_SLOT_FLAG_FAST_SUMMARY;
          meta.producerIdentity = {};
          __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
          __atomic_store_n(&hdr->producerSeq, seq, __ATOMIC_SEQ_CST);

          const auto hr = dxmt9::d3d9::waitForSharedCommandRingIngested(ringFx2.device, nullptr);
          check(hr != core::D3D_OK && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) == 1u &&
                    __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) == 0u,
                "shared ring rejects malformed section body and enters failStop");
        }
        std::printf("PASS: direct-wire-shared-command-ring-validates-sections-and-scans-present\n");
      }
      {
        // Track 1 end-to-end GPU test: fragmentless depth-only draw
        // (RS_COLORWRITEENABLE = 0) followed by a color draw after mutating
        // PS float const (c0), PsConstB (b0 / FsVolatile), and binding a
        // previously-unused deferred texture/sampler. Must not leak stale
        // PS state and deferred texture/sampler must wake up cleanly.
        Fixture flFx;
        auto* ds = dxmt9c_device_create_depth_stencil(flFx.device, kSize, kSize, 75, 0, 0, 1,
                                                      nullptr, nullptr);
        auto* tex =
            dxmt9c_device_create_texture_shared(flFx.device, 1, 1, 1, 0, 21, 1, nullptr, nullptr);
        check(ds && tex, "fragmentless elision test resources");
        auto writeTexColor = [&](unsigned rgba) {
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(tex, 0, &lr, nullptr, 0) == 0 && lr.bits,
                "fragmentless tex lock");
          std::memcpy(lr.bits, &rgba, sizeof(rgba));
          check(dxmt9c_texture_unlock_rect(tex, 0) == 0, "fragmentless tex unlock");
        };
        writeTexColor(0xff00ff00u);  // GREEN

        // ps_2_0: dcl v0; if b0; mov oC0, v0; else; mov oC0, c0; endif; end
        // for fragmentless -> color c0/b0 wakeup, plus separate texld PS for deferred tex/samp wakeup.
        // Uses FFP XYZRHW VS (kNull) matching FVF=0x144 so Vtx::color -> v0 and (u,v) -> t0.
        const std::array<unsigned, 15> psBoolCode{0xffff0200, 0x0200001f, 0x80000000, 0x900f0000,
                                                  0x01000028, 0xe0e40800, 0x02000001, 0x800f0800,
                                                  0x90e40000, 0x0000002a, 0x02000001, 0x800f0800,
                                                  0xa0e40000, 0x0000002b, 0x0000ffff};
        const std::array<unsigned, 15> psTex0{0xffff0200, 0x0200001f, 0x80000000, 0xb0030000,
                                              0x0200001f, 0x90000000, 0xa00f0800, 0x03000042,
                                              0x800f0000, 0xb0e40000, 0xa0e40800, 0x02000001,
                                              0x800f0800, 0x80e40000, 0xffff};
        auto* psBool = dxmt9c_device_create_pixel_shader(flFx.device, psBoolCode.data(), nullptr);
        auto* psTex = dxmt9c_device_create_pixel_shader(flFx.device, psTex0.data(), nullptr);
        check(psBool && psTex, "fragmentless elision test shaders");

        struct Vtx {
          float x, y, z, rhw;
          unsigned color;
          float u, v;
        };
        auto quadVerts = []() {
          auto s = arraySection(25, std::array<Vtx, 3>{{{-1, -1, .5f, 1, 0xffff0000u, 0, 0},
                                                        {33, -1, .5f, 1, 0xffff0000u, 2, 0},
                                                        {-1, 33, .5f, 1, 0xffff0000u, 0, 2}}});
          s.elementSize = 1;
          s.count = s.bytes.size();
          return s;
        };

        Wire w;
        bind(w, flFx);
        const auto dsH = w.handle(ds->wireIdentity);
        const auto psBoolH = w.handle(psBool->wireIdentity);
        w.record(28, state({}, {section(8, D9CCommandChunkWireDepthStencilBinding{1u, dsH}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                                arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, kNull, 0}, {1, 1, psBoolH, 0}}}),
                                section(1, D9CCommandChunkWireRenderState{174u, 1u})}));
        clear(w, 3, 0xff102030u);

        // Set initial PS c0 = blue, b0 = 0, and draw color stripe 0..4 -> blue.
        std::vector<std::byte> cb;
        append(cb, D9CCommandChunkWireSetConst{0, 1});
        append(cb, std::array<float, 4>{0.0f, 0.0f, 1.0f, 1.0f});
        w.record(17, cb);
        cb.clear();
        append(cb, D9CCommandChunkWireSetConst{0, 1});
        append(cb, 0u);
        w.record(19, cb);
        w.record(28, state({}, {section(10, D9CRect{0, 0, 4, int(kSize)})}));
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4;
        dh.primitiveCount = 1;
        dh.stride = sizeof(Vtx);
        w.record(3, state(dh, {quadVerts()}));

        // Fragmentless depth-only draw: mask color writes to 0, mutate c0 = yellow,
        // b0 = 1, and bind tex onto slot 0 while psBool does NOT sample slot 0.
        cb.clear();
        append(cb, D9CCommandChunkWireSetConst{0, 1});
        append(cb, std::array<float, 4>{1.0f, 1.0f, 0.0f, 1.0f});
        w.record(17, cb);
        cb.clear();
        append(cb, D9CCommandChunkWireSetConst{0, 1});
        append(cb, 1u);
        w.record(19, cb);
        const auto texH = w.handle(tex->wireIdentity);
        w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{168u, 0u}),
                                section(2, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                                section(10, D9CRect{4, 0, 6, int(kSize)})}));
        w.record(3, state(dh, {quadVerts()}));

        // Re-enable color writes and draw stripe 6..9 with psBool -> must see b0=1 (red v0).
        w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{168u, 0xfu}),
                                section(10, D9CRect{6, 0, 9, int(kSize)})}));
        w.record(3, state(dh, {quadVerts()}));

        // Flip b0=0 on stripe 9..12 (without re-uploading c0) -> must see yellow c0 set during fragmentless draw.
        cb.clear();
        append(cb, D9CCommandChunkWireSetConst{0, 1});
        append(cb, 0u);
        w.record(19, cb);
        w.record(28, state({}, {section(10, D9CRect{9, 0, 12, int(kSize)})}));
        w.record(3, state(dh, {quadVerts()}));

        // Switch to psTex sampling slot 0 on stripe 12..16 -> deferred tex/sampler must wake up (green).
        const auto psTexH = w.handle(psTex->wireIdentity);
        w.record(28, state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, psTexH, 0}),
                                section(10, D9CRect{12, 0, 16, int(kSize)})}));
        w.record(3, state(dh, {quadVerts()}));

        flFx.submit(w);
        const auto px = flFx.pixels();
        pixel(px, 2, 8, 0xff0000ffu);   // blue (initial c0, b0=0)
        pixel(px, 5, 8, 0xff102030u);   // clear color (fragmentless write masked)
        pixel(px, 7, 8, 0xffff0000u);   // red (b0=1 woke up after fragmentless skip)
        pixel(px, 10, 8, 0xffffff00u);  // yellow (c0 woke up after fragmentless skip)
        pixel(px, 14, 8, 0xff00ff00u);  // green (deferred slot-0 tex/sampler woke up)

        dxmt9c_shader_release(psTex);
        dxmt9c_shader_release(psBool);
        dxmt9c_texture_release(tex);
        dxmt9c_surface_release(ds);
        std::printf("PASS: direct-wire-fragmentless-elision-and-deferred-bind-wakeup\n");
      }
      {
        // Wave 2 Step 8c regression: overlapping self-StretchRect (BlitFastPath)
        // and scaled self-StretchRect (RenderPassFallback) produce exact pixels.
        Fixture selfFx;
        Wire w;
        bind(w, selfFx);
        // Use explicit clear rects for left/right halves.
        std::vector<std::byte> clearLeft;
        append(clearLeft, D9CCommandChunkWireClear{1u, 0xffff0000u, 1.0f, 0u, 1u,
                                                   sizeof(D9CCommandChunkWireClear)});
        append(clearLeft, D9CRect{0, 0, int(kSize / 2), int(kSize)});
        w.record(20, clearLeft);
        std::vector<std::byte> clearRight;
        append(clearRight, D9CCommandChunkWireClear{1u, 0xff00ff00u, 1.0f, 0u, 1u,
                                                    sizeof(D9CCommandChunkWireClear)});
        append(clearRight, D9CRect{int(kSize / 2), 0, int(kSize), int(kSize)});
        w.record(20, clearRight);

        // 1) Overlapping same-size copy [0,0,12,16] -> [4,0,16,16] via staging.
        const auto rtH = w.handle(selfFx.target->wireIdentity);
        D9CCommandChunkWireStretchRect srOverlap{};
        srOverlap.srcHandleIndex = rtH;
        srOverlap.dstHandleIndex = rtH;
        srOverlap.hasSrcRect = 1u;
        srOverlap.srcRect = {0, 0, 12, int(kSize)};
        srOverlap.hasDstRect = 1u;
        srOverlap.dstRect = {4, 0, int(kSize), int(kSize)};
        srOverlap.filter = 1u;  // POINT
        w.record(D9C_COMMAND_RECORD_STRETCH_RECT, srOverlap);
        selfFx.submit(w);
        const auto px1 = selfFx.pixels();
        pixel(px1, 2, 8, 0xffff0000u);   // untouched red
        pixel(px1, 10, 8, 0xffff0000u);  // copied from x=6 (red)
        pixel(px1, 14, 8, 0xff00ff00u);  // copied from x=10 (green)

        // 2) Scaled self-stretch [0,0,8,16] -> [0,0,16,16] via RenderPassFallback staging.
        Wire w2;
        bind(w2, selfFx);
        const auto rtH2 = w2.handle(selfFx.target->wireIdentity);
        D9CCommandChunkWireStretchRect srScale{};
        srScale.srcHandleIndex = rtH2;
        srScale.dstHandleIndex = rtH2;
        srScale.hasSrcRect = 1u;
        srScale.srcRect = {0, 0, 8, int(kSize)};
        srScale.hasDstRect = 1u;
        srScale.dstRect = {0, 0, int(kSize), int(kSize)};
        srScale.filter = 1u;
        w2.record(D9C_COMMAND_RECORD_STRETCH_RECT, srScale);
        selfFx.submit(w2);
        const auto px2 = selfFx.pixels();
        pixel(px2, 2, 8, 0xffff0000u);
        pixel(px2, 14, 8, 0xffff0000u);
        std::printf("PASS: direct-wire-self-stretch-rect-overlap-and-scaled\n");
      }
      {
        // Wave 2 Step 2 regression: non-writable (Usage==0) DEFAULT texture
        // updated via StretchRect and immediately sampled in the same chunk.
        Fixture nwFx;
        auto* rtBlue = dxmt9c_device_create_render_target(nwFx.device, kSize, kSize, 21, 0, 0, 0,
                                                          nullptr, nullptr);
        auto* rtGreen = dxmt9c_device_create_render_target(nwFx.device, kSize, kSize, 21, 0, 0, 0,
                                                           nullptr, nullptr);
        auto* nwTex = dxmt9c_device_create_texture_shared(nwFx.device, kSize, kSize, 1, 0, 21, 0,
                                                          nullptr, nullptr);
        check(rtBlue && rtGreen && nwTex, "create non-writable StretchRect test resources");
        auto* nwSurf = dxmt9c_texture_get_surface_level(nwTex, 0, nullptr);
        check(nwSurf, "non-writable texture level 0 surface");

        const std::array<unsigned, 15> psTex0{0xffff0200, 0x0200001f, 0x80000000, 0xb0030000,
                                              0x0200001f, 0x90000000, 0xa00f0800, 0x03000042,
                                              0x800f0000, 0xb0e40000, 0xa0e40800, 0x02000001,
                                              0x800f0800, 0x80e40000, 0xffff};
        auto* psTex = dxmt9c_device_create_pixel_shader(nwFx.device, psTex0.data(), nullptr);
        check(psTex, "non-writable StretchRect test PS");
        struct Vtx {
          float x, y, z, rhw;
          unsigned color;
          float u, v;
        };
        auto fullTri = []() {
          auto s = arraySection(25, std::array<Vtx, 3>{{{-1, -1, .5f, 1, 0xffffffffu, 0, 0},
                                                        {33, -1, .5f, 1, 0xffffffffu, 2, 0},
                                                        {-1, 33, .5f, 1, 0xffffffffu, 0, 2}}});
          s.elementSize = 1;
          s.count = s.bytes.size();
          return s;
        };
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4u;
        dh.primitiveCount = 1u;
        dh.stride = sizeof(Vtx);

        Wire w;
        const auto rtBlueH = w.handle(rtBlue->wireIdentity);
        w.record(28,
                 state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtBlueH, 0})}));
        clear(w, 1, 0xff0000ffu);
        const auto rtGreenH = w.handle(rtGreen->wireIdentity);
        w.record(
            28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtGreenH, 0})}));
        clear(w, 1, 0xff00ff00u);
        const auto outH = w.handle(nwFx.target->wireIdentity);
        w.record(28,
                 state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, outH, 0})}));
        clear(w, 1, 0xff000000u);

        D9CCommandChunkWireStretchRect sr1{};
        sr1.srcHandleIndex = w.handle(rtBlue->wireIdentity);
        sr1.dstHandleIndex = w.handle(nwSurf->wireIdentity);
        sr1.filter = 1u;
        w.record(D9C_COMMAND_RECORD_STRETCH_RECT, sr1);

        const auto nwTexH = w.handle(nwTex->wireIdentity);
        const auto psH = w.handle(psTex->wireIdentity);
        w.record(28, state({}, {section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 4>{
                                                 {{22u, 1u}, {137u, 0u}, {7u, 0u}, {174u, 1u}}}),
                                section(2, D9CCommandChunkWireTextureBinding{0, 1, nwTexH, 0}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                                arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, kNull, 0}, {1, 1, psH, 0}}}),
                                section(10, D9CRect{0, 0, 8, int(kSize)})}));
        w.record(3, state(dh, {fullTri()}));

        // Update nwTex in-place via StretchRect WITHOUT rebinding texture slot 0.
        D9CCommandChunkWireStretchRect sr2{};
        sr2.srcHandleIndex = w.handle(rtGreen->wireIdentity);
        sr2.dstHandleIndex = w.handle(nwSurf->wireIdentity);
        sr2.filter = 1u;
        w.record(D9C_COMMAND_RECORD_STRETCH_RECT, sr2);
        w.record(28, state({}, {section(10, D9CRect{8, 0, int(kSize), int(kSize)})}));
        w.record(3, state(dh, {fullTri()}));

        nwFx.submit(w);
        const auto px = nwFx.pixels();
        pixel(px, 4, 8, 0xff0000ffu);
        pixel(px, 12, 8, 0xff00ff00u);

        dxmt9c_shader_release(psTex);
        dxmt9c_surface_release(nwSurf);
        dxmt9c_texture_release(nwTex);
        dxmt9c_surface_release(rtGreen);
        dxmt9c_surface_release(rtBlue);
        std::printf("PASS: direct-wire-nonwritable-tex-updated-via-stretch-rect\n");
      }
      {
        // Wave 2 Step 8g regression: MSAA-to-MSAA depth-stencil StretchRect succeeds.
        Fixture msaaDsFx;
        auto* dsA = dxmt9c_device_create_depth_stencil(msaaDsFx.device, kSize, kSize, 75, 4, 0, 0,
                                                       nullptr, nullptr);
        auto* dsB = dxmt9c_device_create_depth_stencil(msaaDsFx.device, kSize, kSize, 75, 4, 0, 0,
                                                       nullptr, nullptr);
        check(dsA && dsB, "create 4x MSAA depth surfaces");
        Wire w;
        const auto hA = w.handle(dsA->wireIdentity);
        const auto hB = w.handle(dsB->wireIdentity);
        D9CCommandChunkWireStretchRect sr{};
        sr.srcHandleIndex = hA;
        sr.dstHandleIndex = hB;
        sr.filter = 1u;
        w.record(D9C_COMMAND_RECORD_STRETCH_RECT, sr);
        msaaDsFx.submit(w);
        dxmt9c_surface_release(dsB);
        dxmt9c_surface_release(dsA);
        std::printf("PASS: direct-wire-msaa-depth-stretch-rect\n");
      }
      {
        // Wave 4B Step 5.1: SharedCommandRing + doorbell SYNC GPU render oracle.
        Fixture ringGpuFx;
        check(ringGpuFx.device->sharedCommandRing != nullptr &&
                  ringGpuFx.device->sharedCommandRing->header != nullptr &&
                  ringGpuFx.device->sharedCommandRing->data != nullptr,
              "sharedCommandRing available for GPU render");
        Wire w;
        bind(w, ringGpuFx);
        clear(w, 1u, 0xff0000ffu);
        w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                section(10, D9CRect{0, 0, 8, int(kSize)})}));
        draw(w, ringGpuFx, 3u, 0xffff0000u);
        const auto blob = w.blob();
        auto& ring = *ringGpuFx.device->sharedCommandRing;
        auto* hdr = ring.header;
        const std::uint64_t seq = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) + 1u;
        const std::uint32_t slotIdx = static_cast<std::uint32_t>((seq - 1u) % ring.slotCount);
        check(blob.size() <= ring.slotCapacity, "ring GPU render blob fits slot");
        std::memcpy(ring.data + static_cast<std::size_t>(slotIdx) * ring.slotCapacity, blob.data(),
                    blob.size());
        auto& meta = hdr->slots[slotIdx];
        meta.byteSize = static_cast<std::uint32_t>(blob.size());
        meta.recordCount = static_cast<std::uint32_t>(w.records.size());
        meta.handleCount = static_cast<std::uint32_t>(w.handles.size());
        meta.seqToken = seq;
        meta.flags = 0u;
        meta.producerIdentity = {};
        __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&hdr->producerSeq, seq, __ATOMIC_SEQ_CST);
        const int hr =
            dxmt9c_device_ring_doorbell(ringGpuFx.device, D9C_SHARED_COMMAND_RING_DOORBELL_SYNC);
        check(hr == 0, "ring doorbell SYNC succeeds");
        check(d3d9::drainDirectQueue(ringGpuFx.device, "shared-ring-gpu-render"),
              "shared-ring GPU drain");
        ringGpuFx.upper()->flush();
        const auto px = ringGpuFx.pixels();
        pixel(px, 4, 4, 0xffff0000u);
        pixel(px, 14, 14, 0xff0000ffu);
        std::printf("PASS: direct-wire-shared-command-ring-gpu-render\n");
      }
      {
        // Wave 4B Step 5.2: Cube and Volume texture sampling GPU oracle.
        struct VtxUv {
          float x, y, z, rhw;
          unsigned color;
          float u, v;
        };
        auto fullTriUv = []() {
          auto s = arraySection(25, std::array<VtxUv, 3>{{{-1, -1, .5f, 1, 0xffffffffu, 0, 0},
                                                          {33, -1, .5f, 1, 0xffffffffu, 2, 0},
                                                          {-1, 33, .5f, 1, 0xffffffffu, 0, 2}}});
          s.elementSize = 1;
          s.count = s.bytes.size();
          return s;
        };
        auto makeSetPsConstF = [](unsigned reg, float x, float y, float z, float wVal) {
          std::vector<std::byte> b;
          append(b, D9CCommandChunkWireSetConst{reg, 1u});
          append(b, std::array<float, 4>{x, y, z, wVal});
          return b;
        };
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4u;
        dh.primitiveCount = 1u;
        dh.stride = sizeof(VtxUv);

        // Cube texture: face 0 (+X) = red, face 4 (+Z) = blue.
        {
          Fixture cubeFx;
          auto* cubeTex = dxmt9c_device_create_cube_texture_shared(cubeFx.device, 4, 1, 0, 21, 1,
                                                                   nullptr, nullptr);
          check(cubeTex, "create cube texture");
          for (unsigned face = 0u; face < 6u; ++face) {
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(cubeTex, face, &lr, nullptr, 0) == 0 && lr.bits,
                  "cube face lock");
            const unsigned col =
                (face == 0u) ? 0xffff0000u : (face == 4u ? 0xff0000ffu : 0xff00ff00u);
            for (unsigned y = 0u; y < 4u; ++y) {
              auto* row = reinterpret_cast<unsigned*>(static_cast<unsigned char*>(lr.bits) +
                                                      y * static_cast<unsigned>(lr.pitch));
              for (unsigned x = 0u; x < 4u; ++x)
                row[x] = col;
            }
            check(dxmt9c_texture_unlock_rect(cubeTex, face) == 0, "cube face unlock");
          }
          // ps_2_0: dcl_cube s0; texld r0, c0, s0; mov oC0, r0
          const std::array<unsigned, 11> psCubeCode{
              0xffff0200u, 0x0200001fu, 0x98000000u, 0xa00f0800u, 0x03000042u, 0x800f0000u,
              0xa0e40000u, 0xa0e40800u, 0x02000001u, 0x800f0800u, 0x80e40000u};
          std::vector<unsigned> psCubeVec(psCubeCode.begin(), psCubeCode.end());
          psCubeVec.push_back(0xffffu);
          auto* psCube =
              dxmt9c_device_create_pixel_shader(cubeFx.device, psCubeVec.data(), nullptr);
          check(psCube, "create cube PS");

          Wire w;
          const auto rtH = w.handle(cubeFx.target->wireIdentity);
          const auto texH = w.handle(cubeTex->wireIdentity);
          const auto psH = w.handle(psCube->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                  section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                  arraySection(1,
                                               std::array<D9CCommandChunkWireRenderState, 4>{
                                                   {{22, 1}, {137, 0}, {7, 0}, {174, 1}}}),
                                  section(2, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                                  arraySection(14,
                                               std::array<D9CDrawPacketSamplerState, 3>{
                                                   {{0, 5, 1}, {0, 6, 1}, {0, 7, 0}}}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                                  arraySection(4,
                                               std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                   {{0, 1, kNull, 0}, {1, 1, psH, 0}}}),
                                  section(10, D9CRect{0, 0, 8, int(kSize)})}));
          clear(w, 1u, 0xff000000u);
          w.record(D9C_COMMAND_RECORD_SET_PS_CONST_F, makeSetPsConstF(0u, 1.0f, 0.0f, 0.0f, 0.0f));
          w.record(3, state(dh, {fullTriUv()}));
          w.record(28, state({}, {section(10, D9CRect{8, 0, int(kSize), int(kSize)})}));
          w.record(D9C_COMMAND_RECORD_SET_PS_CONST_F, makeSetPsConstF(0u, 0.0f, 0.0f, 1.0f, 0.0f));
          w.record(3, state(dh, {fullTriUv()}));
          cubeFx.submit(w);
          const auto px = cubeFx.pixels();
          pixel(px, 4, 8, 0xffff0000u);
          pixel(px, 12, 8, 0xff0000ffu);
          dxmt9c_shader_release(psCube);
          dxmt9c_texture_release(cubeTex);
        }

        // Volume texture: 4x4x2, slice 0 = cyan, slice 1 = yellow.
        {
          Fixture volFx;
          auto* volTex = dxmt9c_device_create_volume_texture_shared(volFx.device, 4, 4, 2, 1, 0, 21,
                                                                    1, nullptr, nullptr);
          check(volTex, "create volume texture");
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(volTex, 0, &lr, nullptr, 0) == 0 && lr.bits,
                "volume level 0 lock");
          const unsigned slicePitch = static_cast<unsigned>(lr.pitch) * 4u;
          for (unsigned z = 0u; z < 2u; ++z) {
            const unsigned col = (z == 0u) ? 0xff00ffffu : 0xffffff00u;
            for (unsigned y = 0u; y < 4u; ++y) {
              auto* row =
                  reinterpret_cast<unsigned*>(static_cast<unsigned char*>(lr.bits) +
                                              z * slicePitch + y * static_cast<unsigned>(lr.pitch));
              for (unsigned x = 0u; x < 4u; ++x)
                row[x] = col;
            }
          }
          check(dxmt9c_texture_unlock_rect(volTex, 0) == 0, "volume level 0 unlock");

          // ps_2_0: dcl_volume s0; texld r0, c0, s0; mov oC0, r0
          const std::array<unsigned, 12> psVolCode{
              0xffff0200u, 0x0200001fu, 0xa0000000u, 0xa00f0800u, 0x03000042u, 0x800f0000u,
              0xa0e40000u, 0xa0e40800u, 0x02000001u, 0x800f0800u, 0x80e40000u, 0xffffu};
          auto* psVol = dxmt9c_device_create_pixel_shader(volFx.device, psVolCode.data(), nullptr);
          check(psVol, "create volume PS");

          Wire w;
          const auto rtH = w.handle(volFx.target->wireIdentity);
          const auto texH = w.handle(volTex->wireIdentity);
          const auto psH = w.handle(psVol->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                  section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                  arraySection(1,
                                               std::array<D9CCommandChunkWireRenderState, 4>{
                                                   {{22, 1}, {137, 0}, {7, 0}, {174, 1}}}),
                                  section(2, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                                  arraySection(14,
                                               std::array<D9CDrawPacketSamplerState, 3>{
                                                   {{0, 5, 1}, {0, 6, 1}, {0, 7, 0}}}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                                  arraySection(4,
                                               std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                   {{0, 1, kNull, 0}, {1, 1, psH, 0}}}),
                                  section(10, D9CRect{0, 0, 8, int(kSize)})}));
          clear(w, 1u, 0xff000000u);
          w.record(D9C_COMMAND_RECORD_SET_PS_CONST_F, makeSetPsConstF(0u, 0.5f, 0.5f, 0.25f, 0.0f));
          w.record(3, state(dh, {fullTriUv()}));
          w.record(28, state({}, {section(10, D9CRect{8, 0, int(kSize), int(kSize)})}));
          w.record(D9C_COMMAND_RECORD_SET_PS_CONST_F, makeSetPsConstF(0u, 0.5f, 0.5f, 0.75f, 0.0f));
          w.record(3, state(dh, {fullTriUv()}));
          volFx.submit(w);
          const auto px = volFx.pixels();
          pixel(px, 4, 8, 0xff00ffffu);
          pixel(px, 12, 8, 0xffffff00u);
          dxmt9c_shader_release(psVol);
          dxmt9c_texture_release(volTex);
        }
        std::printf("PASS: direct-wire-cube-and-volume-texture-sampling\n");
      }
      {
        // Wave 4B Step 5.3: Compressed DXT1/DXT3/DXT5/ATI1 sampling GPU oracle.
        struct VtxUv {
          float x, y, z, rhw;
          unsigned color;
          float u, v;
        };
        auto fullTriUv = []() {
          auto s = arraySection(25, std::array<VtxUv, 3>{{{-1, -1, .5f, 1, 0xffffffffu, 0, 0},
                                                          {33, -1, .5f, 1, 0xffffffffu, 2, 0},
                                                          {-1, 33, .5f, 1, 0xffffffffu, 0, 2}}});
          s.elementSize = 1;
          s.count = s.bytes.size();
          return s;
        };
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4u;
        dh.primitiveCount = 1u;
        dh.stride = sizeof(VtxUv);
        const std::array<unsigned, 15> psTex0{0xffff0200, 0x0200001f, 0x80000000, 0xb0030000,
                                              0x0200001f, 0x90000000, 0xa00f0800, 0x03000042,
                                              0x800f0000, 0xb0e40000, 0xa0e40800, 0x02000001,
                                              0x800f0800, 0x80e40000, 0xffff};
        auto nearEq = [](int a, int b) { return std::abs(a - b) <= 2; };

        struct BcCase {
          const char* name;
          unsigned fourcc;
          std::vector<unsigned char> block;
          bool redOnly;
        };
        const std::array<BcCase, 4> cases{{
            {"DXT1", 0x31545844u, {0x00, 0xf8, 0x00, 0xf8, 0x00, 0x00, 0x00, 0x00}, false},
            {"DXT3",
             0x33545844u,
             {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0xf8, 0x00, 0xf8, 0x00, 0x00,
              0x00, 0x00},
             false},
            {"DXT5",
             0x35545844u,
             {0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf8, 0x00, 0xf8, 0x00, 0x00,
              0x00, 0x00},
             false},
            {"ATI1", 0x31495441u, {0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, true},
        }};
        for (const auto& c : cases) {
          Fixture bcFx;
          auto* tex = dxmt9c_device_create_texture_shared(bcFx.device, 4, 4, 1, 0, c.fourcc, 1,
                                                          nullptr, nullptr);
          check(tex, "create compressed texture");
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(tex, 0, &lr, nullptr, 0) == 0 && lr.bits,
                "lock compressed texture");
          std::memcpy(lr.bits, c.block.data(), c.block.size());
          check(dxmt9c_texture_unlock_rect(tex, 0) == 0, "unlock compressed texture");
          auto* ps = dxmt9c_device_create_pixel_shader(bcFx.device, psTex0.data(), nullptr);
          check(ps, "create compressed PS");
          Wire w;
          const auto rtH = w.handle(bcFx.target->wireIdentity);
          const auto texH = w.handle(tex->wireIdentity);
          const auto psH = w.handle(ps->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                  section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                  arraySection(1,
                                               std::array<D9CCommandChunkWireRenderState, 4>{
                                                   {{22, 1}, {137, 0}, {7, 0}, {174, 0}}}),
                                  section(2, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                                  arraySection(14,
                                               std::array<D9CDrawPacketSamplerState, 3>{
                                                   {{0, 5, 1}, {0, 6, 1}, {0, 7, 0}}}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
                                  arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                      {{0, 1, kNull, 0}, {1, 1, psH, 0}}})}));
          clear(w, 1u, 0xff000000u);
          w.record(3, state(dh, {fullTriUv()}));
          bcFx.submit(w);
          const auto px = bcFx.pixels();
          const auto off = (8u * kSize + 8u) * 4u;
          const int b = px[off + 0], g = px[off + 1], r = px[off + 2], a = px[off + 3];
          if (c.redOnly) {
            check(nearEq(r, 255), "ATI1 red channel decoded to 255");
          } else {
            check(nearEq(r, 255) && nearEq(g, 0) && nearEq(b, 0) && nearEq(a, 255),
                  "DXT1/3/5 solid red block decoded correctly");
          }
          dxmt9c_shader_release(ps);
          dxmt9c_texture_release(tex);
        }
        std::printf("PASS: direct-wire-compressed-dxt1-dxt3-dxt5-ati1-sampling\n");
      }
      {
        // Wave 4B Step 5.4: FFP and PS linear fog blending GPU oracle.
        Fixture fogFx;
        const std::array<unsigned, 7> psRedCode{0xffff0200u, 0x05000051u, 0xa00f0000u, 0x3f800000u,
                                                0x00000000u, 0x00000000u, 0x3f800000u};
        std::vector<unsigned> psRedVec(psRedCode.begin(), psRedCode.end());
        psRedVec.insert(psRedVec.end(), {0x02000001u, 0x800f0800u, 0xa0e40000u, 0xffffu});
        auto* psRed = dxmt9c_device_create_pixel_shader(fogFx.device, psRedVec.data(), nullptr);
        check(psRed, "create fog test PS");

        auto floatBits = [](float f) {
          unsigned u = 0u;
          std::memcpy(&u, &f, sizeof(u));
          return u;
        };
        auto checkFogBlend = [&](const std::vector<unsigned char>& px, unsigned x, unsigned y,
                                 const char* label) {
          const auto off = (y * kSize + x) * 4u;
          const int b = px[off + 0], g = px[off + 1], r = px[off + 2];
          if (!(r >= 100 && r <= 155 && g >= 100 && g <= 155 && b == 0)) {
            std::fprintf(stderr, "%s fog px=(%d,%d,%d)\n", label, r, g, b);
          }
          check(r >= 100 && r <= 155 && g >= 100 && g <= 155 && b == 0,
                "linear fog blended red and green ~50/50");
        };

        Wire w;
        const auto rtH = w.handle(fogFx.target->wireIdentity);
        w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 9>{
                                                 {{22, 1},
                                                  {137, 0},
                                                  {7, 0},
                                                  {174, 1},
                                                  {28, 1},
                                                  {34, 0xff00ff00u},
                                                  {35, 3u},
                                                  {36, floatBits(0.0f)},
                                                  {37, floatBits(1.0f)}}}),
                                section(2, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}),
                                arraySection(13,
                                             std::array<D9CDrawPacketTextureStageState, 4>{
                                                 {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
                                arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull}),
                                section(10, D9CRect{0, 0, 8, int(kSize)})}));
        clear(w, 1u, 0xff000000u);
        draw(w, fogFx, 3u, 0xffff0000u);
        const auto psH = w.handle(psRed->wireIdentity);
        w.record(28, state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, psH, 0}),
                                section(10, D9CRect{8, 0, int(kSize), int(kSize)})}));
        draw(w, fogFx, 3u, 0xffff0000u);
        fogFx.submit(w);
        const auto px = fogFx.pixels();
        checkFogBlend(px, 4, 8, "FFP");
        checkFogBlend(px, 12, 8, "PS");
        dxmt9c_shader_release(psRed);
        std::printf("PASS: direct-wire-ffp-and-ps-fog\n");
      }
      {
        // Wave 3 R2: WFOG perspective table fog uses eye-space W (1/pos.w),
        // while orthogonal projection / pre-transformed XYZRHW keeps Z-fog.
        auto floatBits = [](float f) {
          unsigned u = 0u;
          std::memcpy(&u, &f, sizeof(u));
          return u;
        };
        auto identityMat = []() {
          D9CMatrix m{};
          m.m[0] = m.m[5] = m.m[10] = m.m[15] = 1.0f;
          return m;
        };
        auto perspectiveMat = []() {
          D9CMatrix m{};
          m.m[0] = 1.0f;
          m.m[5] = 1.0f;
          m.m[10] = 1000.0f / 999.0f;
          m.m[11] = 1.0f;
          m.m[14] = -1000.0f / 999.0f;
          m.m[15] = 0.0f;
          return m;
        };
        struct VtxPosCol {
          float x, y, z;
          unsigned color;
        };
        auto upTri = [](float z, unsigned color) {
          auto s = arraySection(25, std::array<VtxPosCol, 3>{{{-60.0f, -60.0f, z, color},
                                                              {180.0f, -60.0f, z, color},
                                                              {-60.0f, 180.0f, z, color}}});
          s.elementSize = 1;
          s.count = s.bytes.size();
          return s;
        };
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4u;
        dh.primitiveCount = 1u;
        dh.stride = sizeof(VtxPosCol);

        // 1) FFP perspective W-fog: eye z=50, range 10..100 -> 50/90 ~= 0.5556 -> ~142.
        Fixture r2Fx;
        const auto psRedCode = std::array<unsigned, 11>{
            0xffff0200u, 0x05000051u, 0xa00f0000u, 0x3f800000u, 0x3f800000u, 0x3f800000u,
            0x3f800000u, 0x02000001u, 0x800f0800u, 0xa0e40000u, 0x0000ffffu};
        const float clipZ50 = 50.0f * (1000.0f / 999.0f) - (1000.0f / 999.0f);
        // With null vertexDeclaration, translated VS receives fullscreen clip coords in v0.xy;
        // scale by w=50 so NDC covers the full RT with exact eye-space W=50.
        const std::array<unsigned, 20> vsPersp{
            0xfffe0200u,        0x05000051u,      0xa00f0000u, floatBits(50.0f), floatBits(50.0f),
            floatBits(clipZ50), floatBits(50.0f), 0x0200001fu, 0x80000000u,      0x900f0000u,
            0x03000005u,        0x80030000u,      0x90e40000u, 0xa0e40000u,      0x02000001u,
            0x800c0000u,        0xa0e40000u,      0x02000001u, 0xc00f0000u,      0x80e40000u};
        std::vector<unsigned> vsPerspVec(vsPersp.begin(), vsPersp.end());
        vsPerspVec.push_back(0x0000ffffu);
        auto* vsPerspObj =
            dxmt9c_device_create_vertex_shader(r2Fx.device, vsPerspVec.data(), nullptr);
        auto* psWhiteObj =
            dxmt9c_device_create_pixel_shader(r2Fx.device, psRedCode.data(), nullptr);
        check(vsPerspObj && psWhiteObj, "create R2 VS/PS");

        Wire w;
        const auto rtH = w.handle(r2Fx.target->wireIdentity);
        const std::array<D9CDrawPacketTransform, 3> perspXform{{
            {256u, 0u, identityMat()},
            {2u, 0u, identityMat()},
            {3u, 0u, perspectiveMat()},
        }};
        w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 10>{
                                                 {{22, 1},
                                                  {137, 0},
                                                  {7, 0},
                                                  {174, 1},
                                                  {28, 1},
                                                  {34, 0xff000000u},
                                                  {35, 3u},
                                                  {140, 0u},
                                                  {36, floatBits(10.0f)},
                                                  {37, floatBits(100.0f)}}}),
                                section(2, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}),
                                arraySection(13,
                                             std::array<D9CDrawPacketTextureStageState, 4>{
                                                 {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
                                arraySection(15, perspXform),
                                arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x42u, kNull}),
                                section(10, D9CRect{0, 0, 4, int(kSize)})}));
        clear(w, 1u, 0xff00ff00u);
        // Strip 0 (x in [0,4)): FFP perspective W-fog, range 10..100 -> ~142.
        w.record(3, state(dh, {upTri(50.0f, 0xffffffffu)}));
        // Strip 1 (x in [4,8)): FFP perspective W-fog, range 0..1 -> 0.
        w.record(28, state({}, {arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 2>{
                                                 {{36, floatBits(0.0f)}, {37, floatBits(1.0f)}}}),
                                section(10, D9CRect{4, 0, 8, int(kSize)})}));
        w.record(3, state(dh, {upTri(50.0f, 0xffffffffu)}));
        // Strip 2 (x in [8,12)): FFP orthogonal Z-fog, z=0.5, range 0..1 -> ~128.
        w.record(28, state({}, {section(15, D9CDrawPacketTransform{3u, 0u, identityMat()}),
                                section(10, D9CRect{8, 0, 12, int(kSize)})}));
        w.record(3, state(dh, {upTri(0.5f, 0xffffffffu)}));
        // Strip 3 (x in [12,16)): Programmable VS 2.0 + PS 2.0 with perspective projection,
        // range 10..100 -> ~142.
        const auto vsH = w.handle(vsPerspObj->wireIdentity);
        const auto psH = w.handle(psWhiteObj->wireIdentity);
        w.record(28,
                 state({}, {section(15, D9CDrawPacketTransform{3u, 0u, perspectiveMat()}),
                            arraySection(1,
                                         std::array<D9CCommandChunkWireRenderState, 2>{
                                             {{36, floatBits(10.0f)}, {37, floatBits(100.0f)}}}),
                            arraySection(4,
                                         std::array<D9CCommandChunkWireShaderBinding, 2>{
                                             {{0, 1, vsH, 0}, {1, 1, psH, 0}}}),
                            section(10, D9CRect{12, 0, 16, int(kSize)})}));
        w.record(3, state(dh, {upTri(50.0f, 0xffffffffu)}));
        r2Fx.submit(w);
        const auto px = r2Fx.pixels();
        auto checkGray = [&](unsigned x, unsigned y, int lo, int hi, const char* label) {
          const auto off = (y * kSize + x) * 4u;
          const int b = px[off + 0], g = px[off + 1], r = px[off + 2];
          if (!(r >= lo && r <= hi && g >= lo && g <= hi && b >= lo && b <= hi)) {
            std::fprintf(stderr, "R2 %s px=(%d,%d,%d) expected=[%d,%d]\n", label, r, g, b, lo, hi);
          }
          check(r >= lo && r <= hi && g >= lo && g <= hi && b >= lo && b <= hi,
                "R2 W-fog/Z-fog pixel mismatch");
        };
        checkGray(2, 8, 132, 152, "FFP-persp-10..100");
        checkGray(6, 8, 0, 5, "FFP-persp-0..1");
        checkGray(10, 8, 118, 138, "FFP-ortho-0..1");
        checkGray(14, 8, 132, 152, "VS2-PS2-persp-10..100");
        dxmt9c_shader_release(vsPerspObj);
        dxmt9c_shader_release(psWhiteObj);
        std::printf("PASS: direct-wire-r2-perspective-wfog-vs-ortho-zfog\n");
      }
      {
        // Wave 3 R3: FOGENABLE=1 with TABLE=NONE and VERTEX=NONE honors
        // app-supplied fog factor (specular.a in FFP, oFog in VS 1.x/2.x).
        auto floatBits = [](float f) {
          unsigned u = 0u;
          std::memcpy(&u, &f, sizeof(u));
          return u;
        };
        auto identityMat = []() {
          D9CMatrix m{};
          m.m[0] = m.m[5] = m.m[10] = m.m[15] = 1.0f;
          return m;
        };
        struct VtxRhwSpec {
          float x, y, z, rhw;
          unsigned diffuse, specular;
        };
        struct VtxXyzSpec {
          float x, y, z;
          unsigned diffuse, specular;
        };
        auto triRhw = [](unsigned diffuse, unsigned specular) {
          auto s = arraySection(
              25, std::array<VtxRhwSpec, 3>{{{-1.0f, -1.0f, 0.5f, 1.0f, diffuse, specular},
                                             {33.0f, -1.0f, 0.5f, 1.0f, diffuse, specular},
                                             {-1.0f, 33.0f, 0.5f, 1.0f, diffuse, specular}}});
          s.elementSize = 1;
          s.count = s.bytes.size();
          return s;
        };
        auto triXyz = [](unsigned diffuse, unsigned specular) {
          auto s =
              arraySection(25, std::array<VtxXyzSpec, 3>{{{-1.0f, -1.0f, 0.5f, diffuse, specular},
                                                          {3.0f, -1.0f, 0.5f, diffuse, specular},
                                                          {-1.0f, 3.0f, 0.5f, diffuse, specular}}});
          s.elementSize = 1;
          s.count = s.bytes.size();
          return s;
        };
        const std::array<unsigned, 14> vsFog025{
            0xfffe0200u,      0x05000051u,      0xa00f0000u, floatBits(0.25f), floatBits(0.25f),
            floatBits(0.25f), floatBits(0.25f), 0x0200001fu, 0x80000000u,      0x900f0000u,
            0x02000001u,      0xc00f0000u,      0x90e40000u, 0x02000001u};
        std::vector<unsigned> vsFogVec(vsFog025.begin(), vsFog025.end());
        vsFogVec.insert(vsFogVec.end(), {0xc0010001u, 0xa0000000u, 0x0000ffffu});
        const std::array<unsigned, 11> psRedCode{0xffff0200u, 0x05000051u, 0xa00f0000u, 0x3f800000u,
                                                 0x00000000u, 0x00000000u, 0x3f800000u, 0x02000001u,
                                                 0x800f0800u, 0xa0e40000u, 0x0000ffffu};
        Fixture r3Fx;
        auto* vsFogObj = dxmt9c_device_create_vertex_shader(r3Fx.device, vsFogVec.data(), nullptr);
        auto* psRedObj = dxmt9c_device_create_pixel_shader(r3Fx.device, psRedCode.data(), nullptr);
        check(vsFogObj && psRedObj, "create R3 VS/PS");

        Wire w;
        const auto rtH = w.handle(r3Fx.target->wireIdentity);
        const std::array<D9CDrawPacketTransform, 3> idXforms{{
            {256u, 0u, identityMat()},
            {2u, 0u, identityMat()},
            {3u, 0u, identityMat()},
        }};
        w.record(28,
                 state({},
                       {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                        section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                        arraySection(
                            1, std::array<D9CCommandChunkWireRenderState, 9>{{{22, 1},
                                                                              {137, 0},
                                                                              {29, 0},
                                                                              {7, 0},
                                                                              {174, 1},
                                                                              {28, 1},
                                                                              {34, 0xff00ff00u},
                                                                              {35, 0u},
                                                                              {140, 0u}}}),
                        section(2, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}),
                        arraySection(13,
                                     std::array<D9CDrawPacketTextureStageState, 4>{
                                         {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
                        arraySection(15, idXforms),
                        arraySection(4,
                                     std::array<D9CCommandChunkWireShaderBinding, 2>{
                                         {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                        section(5, D9CCommandChunkWireVertexInput{1, 0, 0xc4u, kNull}),
                        section(10, D9CRect{0, 0, 4, int(kSize)})}));
        clear(w, 1u, 0xff000000u);
        D9CCommandChunkWireDrawHeader dhRhw{};
        dhRhw.primitiveType = 4u;
        dhRhw.primitiveCount = 1u;
        dhRhw.stride = sizeof(VtxRhwSpec);
        // Strip 0 (x in [0,4)): XYZRHW specular.a = 0xFF -> pure red.
        w.record(3, state(dhRhw, {triRhw(0xffff0000u, 0xff000000u)}));
        // Strip 1 (x in [4,8)): XYZRHW specular.a = 0x40 -> ~0xFF40BF00.
        w.record(28, state({}, {section(10, D9CRect{4, 0, 8, int(kSize)})}));
        w.record(3, state(dhRhw, {triRhw(0xffff0000u, 0x40000000u)}));
        // Strip 2 (x in [8,12)): Untransformed XYZ specular.a = 0x80 -> ~0xFF807F00.
        D9CCommandChunkWireDrawHeader dhXyz{};
        dhXyz.primitiveType = 4u;
        dhXyz.primitiveCount = 1u;
        dhXyz.stride = sizeof(VtxXyzSpec);
        w.record(28, state({}, {section(5, D9CCommandChunkWireVertexInput{1, 0, 0xc2u, kNull}),
                                section(10, D9CRect{8, 0, 12, int(kSize)})}));
        w.record(3, state(dhXyz, {triXyz(0xffff0000u, 0x80000000u)}));
        // Strip 3 (x in [12,16)): Programmable VS 2.0 oFog=0.25 + PS 2.0 red -> ~0xFF40BF00.
        const auto vsH = w.handle(vsFogObj->wireIdentity);
        const auto psH = w.handle(psRedObj->wireIdentity);
        w.record(28, state({}, {arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, vsH, 0}, {1, 1, psH, 0}}}),
                                section(10, D9CRect{12, 0, 16, int(kSize)})}));
        w.record(3, state(dhXyz, {triXyz(0xffff0000u, 0xff000000u)}));
        r3Fx.submit(w);
        const auto px = r3Fx.pixels();
        auto checkRgb = [&](unsigned x, unsigned y, int rLo, int rHi, int gLo, int gHi,
                            const char* label) {
          const auto off = (y * kSize + x) * 4u;
          const int b = px[off + 0], g = px[off + 1], r = px[off + 2];
          if (!(r >= rLo && r <= rHi && g >= gLo && g <= gHi && b <= 5)) {
            std::fprintf(stderr, "R3 %s px=(%d,%d,%d) exp r=[%d,%d] g=[%d,%d]\n", label, r, g, b,
                         rLo, rHi, gLo, gHi);
          }
          check(r >= rLo && r <= rHi && g >= gLo && g <= gHi && b <= 5,
                "R3 app-supplied fog factor mismatch");
        };
        checkRgb(2, 8, 250, 255, 0, 5, "FFP-RHW-specA-FF");
        checkRgb(6, 8, 56, 72, 183, 199, "FFP-RHW-specA-40");
        checkRgb(10, 8, 118, 138, 117, 137, "FFP-XYZ-specA-80");
        checkRgb(14, 8, 56, 72, 183, 199, "VS2-oFog-0.25");
        dxmt9c_shader_release(vsFogObj);
        dxmt9c_shader_release(psRedObj);
        std::printf("PASS: direct-wire-r3-app-supplied-fog-factor\n");
      }
      {
        // Wave 3 R4: Inverted linear fog preserves sign of (end - start);
        // degenerate start == end uses (depth < end ? 1 : 0).
        auto floatBits = [](float f) {
          unsigned u = 0u;
          std::memcpy(&u, &f, sizeof(u));
          return u;
        };
        struct VtxRhw {
          float x, y, z, rhw;
          unsigned color;
        };
        auto triZ = [](float z) {
          auto s = arraySection(25, std::array<VtxRhw, 3>{{{-1.0f, -1.0f, z, 1.0f, 0xffff0000u},
                                                           {33.0f, -1.0f, z, 1.0f, 0xffff0000u},
                                                           {-1.0f, 33.0f, z, 1.0f, 0xffff0000u}}});
          s.elementSize = 1;
          s.count = s.bytes.size();
          return s;
        };
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4u;
        dh.primitiveCount = 1u;
        dh.stride = sizeof(VtxRhw);
        const std::array<unsigned, 11> psRedCode{0xffff0200u, 0x05000051u, 0xa00f0000u, 0x3f800000u,
                                                 0x00000000u, 0x00000000u, 0x3f800000u, 0x02000001u,
                                                 0x800f0800u, 0xa0e40000u, 0x0000ffffu};
        Fixture r4Fx;
        auto* psRedObj = dxmt9c_device_create_pixel_shader(r4Fx.device, psRedCode.data(), nullptr);
        check(psRedObj, "create R4 PS");
        Wire w;
        const auto rtH = w.handle(r4Fx.target->wireIdentity);
        w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 10>{
                                                 {{22, 1},
                                                  {137, 0},
                                                  {7, 0},
                                                  {174, 1},
                                                  {28, 1},
                                                  {34, 0xff00ff00u},
                                                  {35, 3u},
                                                  {140, 0u},
                                                  {36, floatBits(0.0f)},
                                                  {37, floatBits(1.0f)}}}),
                                section(2, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}),
                                arraySection(13,
                                             std::array<D9CDrawPacketTextureStageState, 4>{
                                                 {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
                                arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44u, kNull}),
                                section(10, D9CRect{0, 0, 4, int(kSize)})}));
        clear(w, 1u, 0xff000000u);
        // (0,0)-(4,16): normal 0->1 at z=0.5 -> 50/50.
        w.record(3, state(dh, {triZ(0.5f)}));
        // (4,0)-(8,8): inverted 1->0 at z=0.5 -> 50/50.
        w.record(28, state({}, {arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 2>{
                                                 {{36, floatBits(1.0f)}, {37, floatBits(0.0f)}}}),
                                section(10, D9CRect{4, 0, 8, 8})}));
        w.record(3, state(dh, {triZ(0.5f)}));
        // (4,8)-(8,16): inverted 1->0 at z=0.25 -> factor 0.25 -> ~64,191.
        w.record(28, state({}, {section(10, D9CRect{4, 8, 8, int(kSize)})}));
        w.record(3, state(dh, {triZ(0.25f)}));
        // (8,0)-(12,5): degen 0.5==0.5 at z=0.25 -> unfogged red.
        w.record(28, state({}, {arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 2>{
                                                 {{36, floatBits(0.5f)}, {37, floatBits(0.5f)}}}),
                                section(10, D9CRect{8, 0, 12, 5})}));
        w.record(3, state(dh, {triZ(0.25f)}));
        // (8,5)-(12,10): degen 0.5==0.5 at z=0.50 -> fully fogged green.
        w.record(28, state({}, {section(10, D9CRect{8, 5, 12, 10})}));
        w.record(3, state(dh, {triZ(0.5f)}));
        // (8,10)-(12,16): degen 0.5==0.5 at z=0.75 -> fully fogged green.
        w.record(28, state({}, {section(10, D9CRect{8, 10, 12, int(kSize)})}));
        w.record(3, state(dh, {triZ(0.75f)}));
        // (12,0)-(16,16): PS 2.0 inverted 1->0 at z=0.5 -> 50/50.
        const auto psH = w.handle(psRedObj->wireIdentity);
        w.record(28, state({}, {arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 2>{
                                                 {{36, floatBits(1.0f)}, {37, floatBits(0.0f)}}}),
                                section(4, D9CCommandChunkWireShaderBinding{1, 1, psH, 0}),
                                section(10, D9CRect{12, 0, 16, int(kSize)})}));
        w.record(3, state(dh, {triZ(0.5f)}));
        r4Fx.submit(w);
        const auto px = r4Fx.pixels();
        auto checkRgb = [&](unsigned x, unsigned y, int rLo, int rHi, int gLo, int gHi,
                            const char* label) {
          const auto off = (y * kSize + x) * 4u;
          const int b = px[off + 0], g = px[off + 1], r = px[off + 2];
          if (!(r >= rLo && r <= rHi && g >= gLo && g <= gHi && b <= 5)) {
            std::fprintf(stderr, "R4 %s px=(%d,%d,%d) exp r=[%d,%d] g=[%d,%d]\n", label, r, g, b,
                         rLo, rHi, gLo, gHi);
          }
          check(r >= rLo && r <= rHi && g >= gLo && g <= gHi && b <= 5,
                "R4 linear fog pixel mismatch");
        };
        checkRgb(2, 8, 118, 138, 118, 138, "FFP-normal-0.5");
        checkRgb(6, 4, 118, 138, 118, 138, "FFP-inv-0.5");
        checkRgb(6, 12, 56, 72, 183, 199, "FFP-inv-0.25");
        checkRgb(10, 2, 250, 255, 0, 5, "FFP-degen-0.25");
        checkRgb(10, 7, 0, 5, 250, 255, "FFP-degen-0.50");
        checkRgb(10, 13, 0, 5, 250, 255, "FFP-degen-0.75");
        checkRgb(14, 8, 118, 138, 118, 138, "PS2-inv-0.5");
        dxmt9c_shader_release(psRedObj);
        std::printf("PASS: direct-wire-r4-inverted-and-degenerate-linear-fog\n");
      }
      {
        // Wave 4B Step 5.5: Active user clip plane GPU oracle.
        Fixture clipFx;
        const std::array<unsigned, 11> vsPass{0xfffe0200u, 0x0200001fu, 0x80000000u, 0x900f0000u,
                                              0x02000001u, 0xc00f0000u, 0x90e40000u, 0x02000001u,
                                              0xd00f0000u, 0xa0e40000u, 0xffffu};
        const std::array<unsigned, 8> psCol{0xffff0200u, 0x0200001fu, 0x8000000au, 0x900f0000u,
                                            0x02000001u, 0x800f0800u, 0x90e40000u, 0xffffu};
        auto* vs = dxmt9c_device_create_vertex_shader(clipFx.device, vsPass.data(), nullptr);
        auto* ps = dxmt9c_device_create_pixel_shader(clipFx.device, psCol.data(), nullptr);
        check(vs && ps, "create clip-plane shaders");

        struct VtxPos4 {
          float x, y, z, w;
        };
        auto triClip = arraySection(25, std::array<VtxPos4, 6>{{{-1, -1, .5f, 1},
                                                                {1, -1, .5f, 1},
                                                                {-1, 1, .5f, 1},
                                                                {-1, 1, .5f, 1},
                                                                {1, -1, .5f, 1},
                                                                {1, 1, .5f, 1}}});
        triClip.elementSize = 1;
        triClip.count = triClip.bytes.size();
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4u;
        dh.primitiveCount = 2u;
        dh.stride = sizeof(VtxPos4);

        Wire w;
        const auto rtH = w.handle(clipFx.target->wireIdentity);
        const auto vsH = w.handle(vs->wireIdentity);
        const auto psH = w.handle(ps->wireIdentity);
        w.record(28,
                 state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                            section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                            arraySection(1,
                                         std::array<D9CCommandChunkWireRenderState, 5>{
                                             {{22, 1}, {137, 0}, {7, 0}, {174, 0}, {152, 1u}}}),
                            section(12, D9CCommandChunkWireClipPlane{0u, 0u, {1.f, 0.f, 0.f, 0.f}}),
                            section(5, D9CCommandChunkWireVertexInput{1, 0, 0x002u, kNull}),
                            arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                {{0, 1, vsH, 0}, {1, 1, psH, 0}}})}));
        std::vector<std::byte> vsConst;
        append(vsConst, D9CCommandChunkWireSetConst{0u, 1u});
        append(vsConst, std::array<float, 4>{1.f, 0.f, 0.f, 1.f});
        w.record(D9C_COMMAND_RECORD_SET_VS_CONST_F, vsConst);
        clear(w, 1u, 0xff000000u);
        w.record(3, state(dh, {triClip}));
        clipFx.submit(w);
        const auto px = clipFx.pixels();
        pixel(px, 2, 8, 0xff000000u);
        pixel(px, 13, 8, 0xffff0000u);
        dxmt9c_shader_release(ps);
        dxmt9c_shader_release(vs);
        std::printf("PASS: direct-wire-active-user-clip-plane\n");
      }
      {
        // Wave 4B Step 5.6: MRT (RT0..RT3) GPU oracle.
        Fixture mrtFx;
        std::array<D9CSurface*, 4> rts{mrtFx.target, nullptr, nullptr, nullptr};
        for (unsigned i = 1u; i < 4u; ++i) {
          rts[i] = dxmt9c_device_create_render_target(mrtFx.device, kSize, kSize, 21, 0, 0, 0,
                                                      nullptr, nullptr);
          check(rts[i], "create MRT RT");
        }
        const std::vector<unsigned> psMrt{
            0xffff0200u, 0x05000051u, 0xa00f0000u, 0x3f800000u, 0x00000000u, 0x00000000u,
            0x3f800000u, 0x05000051u, 0xa00f0001u, 0x00000000u, 0x3f800000u, 0x00000000u,
            0x3f800000u, 0x05000051u, 0xa00f0002u, 0x00000000u, 0x00000000u, 0x3f800000u,
            0x3f800000u, 0x05000051u, 0xa00f0003u, 0x3f800000u, 0x3f800000u, 0x00000000u,
            0x3f800000u, 0x02000001u, 0x800f0800u, 0xa0e40000u, 0x02000001u, 0x800f0801u,
            0xa0e40001u, 0x02000001u, 0x800f0802u, 0xa0e40002u, 0x02000001u, 0x800f0803u,
            0xa0e40003u, 0xffffu};
        auto* ps = dxmt9c_device_create_pixel_shader(mrtFx.device, psMrt.data(), nullptr);
        check(ps, "create MRT PS");
        Wire w;
        std::array<D9CCommandChunkWireRenderTargetBinding, 4> rtBindings{};
        for (unsigned i = 0u; i < 4u; ++i) {
          rtBindings[i] = {i, 1u, w.handle(rts[i]->wireIdentity), 0u};
        }
        const auto psH = w.handle(ps->wireIdentity);
        w.record(28, state({}, {arraySection(7, rtBindings),
                                section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 4>{
                                                 {{22, 1}, {137, 0}, {7, 0}, {174, 0}}}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull}),
                                arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                    {{0, 1, kNull, 0}, {1, 1, psH, 0}}})}));
        clear(w, 1u, 0xff000000u);
        draw(w, mrtFx, 3u, 0xffffffffu);
        mrtFx.submit(w);
        const std::array<unsigned, 4> expected{0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffff00u};
        for (unsigned i = 0u; i < 4u; ++i) {
          core::ReadbackPixels res;
          check(mrtFx.upper()->readbackSurface({.source = rts[i]->obj->handle()}, res),
                "MRT readback");
          const auto off = 8u * res.pitch + 8u * 4u;
          const unsigned got = unsigned(res.bytes[off]) | (unsigned(res.bytes[off + 1]) << 8) |
                               (unsigned(res.bytes[off + 2]) << 16) |
                               (unsigned(res.bytes[off + 3]) << 24);
          check(got == expected[i], "MRT RT0..RT3 pixel color");
        }
        dxmt9c_shader_release(ps);
        for (unsigned i = 1u; i < 4u; ++i)
          dxmt9c_surface_release(rts[i]);
        std::printf("PASS: direct-wire-mrt-rt0-to-rt3\n");
      }
      {
        // Wave 4B Step 5.7: Post-Reset resize, fail-stop Reset recovery, and additional
        // swapchain multi-backbuffer + weak_ptr leak-free lifetime GPU oracle.
        {
          Fixture resetFx;
          Wire w1;
          bind(w1, resetFx);
          clear(w1, 1u, 0xffff0000u);
          resetFx.submit(w1);
          pixel(resetFx.pixels(), 4, 4, 0xffff0000u);

          D9CPresentParams pp{};
          pp.backBufferWidth = 32u;
          pp.backBufferHeight = 32u;
          pp.backBufferFormat = 21u;
          pp.backBufferCount = 1u;
          pp.swapEffect = 1u;
          pp.windowed = 1u;
          pp.presentationInterval = 0x80000000u;
          check(dxmt9c_device_reset(resetFx.device, &pp) == 0, "post-render Reset 32x32");
          auto* newRt = dxmt9c_device_get_render_target(resetFx.device, 0u, nullptr);
          check(newRt && newRt->obj->desc().width == 32u && newRt->obj->desc().height == 32u,
                "post-Reset RT resized to 32x32");
          Wire w2;
          const auto rtH = w2.handle(newRt->wireIdentity);
          w2.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                   section(9, D9CViewport{0, 0, 32, 32, 0, 1})}));
          clear(w2, 1u, 0xff00ff00u);
          resetFx.submit(w2);
          core::ReadbackPixels res;
          check(resetFx.upper()->readbackSurface({.source = newRt->obj->handle()}, res),
                "post-Reset 32x32 readback");
          const auto off = 16u * res.pitch + 16u * 4u;
          const unsigned got = unsigned(res.bytes[off]) | (unsigned(res.bytes[off + 1]) << 8) |
                               (unsigned(res.bytes[off + 2]) << 16) |
                               (unsigned(res.bytes[off + 3]) << 24);
          check(got == 0xff00ff00u, "post-Reset 32x32 cleared green");
          dxmt9c_surface_release(newRt);
        }
        {
          Fixture recoverFx;
          // C1 regression: complete real GPU work BEFORE fail-stop so
          // lastAdmittedOrdinal > 0 when resetAfterFailStop runs.
          Wire preWork;
          bind(preWork, recoverFx);
          clear(preWork, 1u, 0xff00ff00u);
          recoverFx.submit(preWork);
          recoverFx.upper()->directEncodeQueue()->enterFailStop();
          D9CPresentParams pp{};
          pp.backBufferWidth = kSize;
          pp.backBufferHeight = kSize;
          pp.backBufferFormat = 21u;
          pp.backBufferCount = 1u;
          pp.swapEffect = 1u;
          pp.windowed = 1u;
          pp.presentationInterval = 0x80000000u;
          check(dxmt9c_device_reset(recoverFx.device, &pp) == 0,
                "Reset recovers queue from fail-stop after prior work");
          auto* newRt = dxmt9c_device_get_render_target(recoverFx.device, 0u, nullptr);
          check(newRt, "post-recovery RT");
          Wire w;
          const auto rtH = w.handle(newRt->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                  section(9, D9CViewport{0, 0, kSize, kSize, 0, 1})}));
          clear(w, 1u, 0xff0000ffu);
          recoverFx.submit(w);
          core::ReadbackPixels res;
          check(recoverFx.upper()->readbackSurface({.source = newRt->obj->handle()}, res),
                "post-recovery readback");
          const auto off = 4u * res.pitch + 4u * 4u;
          const unsigned got = unsigned(res.bytes[off]) | (unsigned(res.bytes[off + 1]) << 8) |
                               (unsigned(res.bytes[off + 2]) << 16) |
                               (unsigned(res.bytes[off + 3]) << 24);
          check(got == 0xff0000ffu, "post-recovery RT cleared blue");
          dxmt9c_surface_release(newRt);
        }
        {
          // C2, C4, C5 regressions: failed orphan blit counter, failed WSI
          // quiescence flag rollback, and swapchain teardown unregister under fail-stop.
          Fixture lifeFx;
          auto& q = lifeFx.upper()->queue();
          q.noteOrphanBlitSubmitted();
          q.completeOrphanBlit(false);
          check(q.recoverDirectEncodeQueueFromFailStop(), "C2 recover after failed orphan blit");
          check(q.drainDirectEncodeQueue(), "C2 drain completes after failed orphan blit");

          D9CPresentParams pp{};
          pp.backBufferWidth = kSize;
          pp.backBufferHeight = kSize;
          pp.backBufferFormat = 21u;
          pp.backBufferCount = 1u;
          pp.swapEffect = 1u;
          pp.windowed = 1u;
          pp.presentationInterval = 0x80000000u;
          auto* sc = dxmt9c_device_create_additional_swap_chain(lifeFx.device, &pp);
          check(sc && sc->obj->adoptWsiSurface(3u, 0u, 0u, 0u) == 0,
                "C5 additional headless swapchain");
          const auto staleId = sc->obj->snapshotPresentId();
          check(q.lookupPresenter(staleId) != nullptr, "C5 presenter registered");
          q.directEncodeQueue().enterFailStop();
          check(q.beginWsiQuiescence() == wsi::QuiescenceDisposition::QueueStopped,
                "C4 failed beginWsiQuiescence returns QueueStopped");
          std::weak_ptr<core::SwapChain> weakSc = sc->obj;
          dxmt9c_swapchain_release(sc);
          check(weakSc.expired(), "C5 swapchain destroyed");
          check(q.lookupPresenter(staleId) == nullptr,
                "C5 presenter unregistered even under fail-stop");
          check(q.recoverDirectEncodeQueueFromFailStop(), "C4 recover after failed quiescence");
          check(q.beginWsiQuiescence() == wsi::QuiescenceDisposition::Complete,
                "C4 beginWsiQuiescence succeeds after recovery");
          q.endWsiQuiescence();
        }
        {
          // R1 regression: 4 clear-first frames on a non-discardable D24S8
          // surface must NOT authorize speculative depth store elision before frame 5.
          Fixture r1Fx;
          auto sc = r1Fx.device->dev().swapChain();
          check(sc && sc->installPresentOutput(std::make_shared<HeadlessPresentOutput>(
                          r1Fx.upper()->metalDevice(), kSize, kSize,
                          &r1Fx.upper()->queue().residencySet())),
                "R1 headless present output");
          for (int i = 1; i <= 5; ++i) {
            Wire w;
            bind(w, r1Fx);
            const auto ds = w.handle(r1Fx.depth->wireIdentity);
            w.record(28, state({}, {arraySection(1,
                                                 std::array<D9CCommandChunkWireRenderState, 3>{
                                                     {{7, 1}, {14, 1}, {23, 4}}}),
                                    section(8, D9CCommandChunkWireDepthStencilBinding{1, ds})}));
            clear(w, i == 5 ? 1u : 7u, 0xff000000u, 1.0f);
            drawQueuedDepth(w, i == 5 ? 0.75f : 0.25f, i == 5 ? 0xffffffffu : 0xff448822u);
            if (i != 5) {
              w.payload.resize((w.payload.size() + 7) & ~std::size_t{7});
              D9CCommandChunkWirePresent p{};
              p.sourceHandleIndex = w.handle(r1Fx.target->wireIdentity);
              w.record(D9C_COMMAND_RECORD_PRESENT, p);
            }
            r1Fx.submit(w);
          }
          pixel(r1Fx.pixels(), 4, 4, 0xff000000u);
          std::printf("PASS: direct-wire-r1-cross-frame-depth-preservation\n");
        }
        {
          // A1 regression: standalone RGB surface CPU<->GPU coherence in both directions.
          Fixture a1Fx;
          auto* src = dxmt9c_device_create_offscreen_surface(a1Fx.device, kSize, kSize, 21u, 2u,
                                                             nullptr, nullptr);
          auto* rt = dxmt9c_device_create_render_target(a1Fx.device, kSize, kSize, 21u, 0u, 0u, 1u,
                                                        nullptr, nullptr);
          check(src && rt, "A1 create standalone surfaces");
          D9CLockedRect lr{};
          check(dxmt9c_surface_lock_rect(src, &lr, nullptr, 0u) == 0 && lr.bits, "A1 src lock");
          for (unsigned y = 0u; y < kSize; ++y) {
            auto* row = reinterpret_cast<unsigned*>(static_cast<unsigned char*>(lr.bits) +
                                                    y * static_cast<unsigned>(lr.pitch));
            for (unsigned x = 0u; x < kSize; ++x)
              row[x] = 0xff123456u;
          }
          check(dxmt9c_surface_unlock_rect(src) == 0, "A1 src unlock");
          Wire w;
          const auto a = w.handle(src->wireIdentity);
          const auto b = w.handle(rt->wireIdentity);
          w.record(25, D9CCommandChunkWireUpdateSurface{a, b, 0, 0, {}, {}});
          const auto c = w.handle(rt->wireIdentity);
          const auto d = w.handle(a1Fx.target->wireIdentity);
          w.record(22, D9CCommandChunkWireStretchRect{c, d, 0, 0, 0, 0, {}, {}});
          a1Fx.submit(w);
          pixel(a1Fx.pixels(), 4, 4, 0xff123456u);

          Wire w2;
          const auto h = w2.handle(rt->wireIdentity);
          w2.record(23, D9CCommandChunkWireColorFill{h, 0xffabcdefu, 0, 0, {}});
          a1Fx.submit(w2);
          check(dxmt9c_surface_lock_rect(rt, &lr, nullptr, 0x10u) == 0 && lr.bits,
                "A1 RT READONLY lock");
          unsigned readBack = 0u;
          std::memcpy(&readBack, lr.bits, sizeof(readBack));
          check(dxmt9c_surface_unlock_rect(rt) == 0, "A1 RT unlock");
          check(readBack == 0xffabcdefu, "A1 RT READONLY lock sees GPU ColorFill");
          dxmt9c_surface_release(src);
          dxmt9c_surface_release(rt);
          std::printf("PASS: direct-wire-a1-standalone-surface-coherence\n");
        }
        {
          // C3 regression: shared rings and deferred ingest must be reset BEFORE
          // restarting the encode worker after fail-stop recovery.
          for (unsigned iter = 0u; iter < 8u; ++iter) {
            Fixture c3Fx;
            auto& q = c3Fx.upper()->queue();
            Wire preWork;
            bind(preWork, c3Fx);
            clear(preWork, 1u, 0xff00ff00u);
            c3Fx.submit(preWork);
            q.directEncodeQueue().enterFailStop();
            if (c3Fx.device->sharedCommandRing && c3Fx.device->sharedCommandRing->header) {
              auto* hdr = c3Fx.device->sharedCommandRing->header;
              const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
              const auto slotIdx = static_cast<std::uint32_t>(prod % hdr->slotCount);
              auto& slot = hdr->slots[slotIdx];
              const auto dummyBytes = preWork.blob();
              auto* slotPtr =
                  c3Fx.device->sharedCommandRing->data +
                  static_cast<std::size_t>(slotIdx) * c3Fx.device->sharedCommandRing->slotCapacity;
              if (dummyBytes.size() <= c3Fx.device->sharedCommandRing->slotCapacity) {
                std::memcpy(slotPtr, dummyBytes.data(), dummyBytes.size());
                slot.seqToken = prod + 1u;
                slot.byteSize = static_cast<std::uint32_t>(dummyBytes.size());
                slot.recordCount = static_cast<std::uint32_t>(preWork.records.size());
                slot.handleCount = static_cast<std::uint32_t>(preWork.handles.size());
                slot.flags = 0u;
                __atomic_store_n(&slot.state, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&hdr->consumerSeq, prod, __ATOMIC_RELEASE);
                __atomic_store_n(&hdr->producerSeq, prod + 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&hdr->failStop, 0u, __ATOMIC_SEQ_CST);
              }
            }
            D9CPresentParams pp{};
            pp.backBufferWidth = kSize;
            pp.backBufferHeight = kSize;
            pp.backBufferFormat = 21u;
            pp.backBufferCount = 1u;
            pp.swapEffect = 1u;
            pp.windowed = 1u;
            pp.presentationInterval = 0x80000000u;
            check(dxmt9c_device_reset(c3Fx.device, &pp) == 0, "C3 Reset recovers shared rings");
            if (c3Fx.device->sharedCommandRing && c3Fx.device->sharedCommandRing->header) {
              auto* hdr = c3Fx.device->sharedCommandRing->header;
              check(__atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) ==
                        __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE),
                    "C3 sharedCommandRing consumerSeq == producerSeq");
              check(__atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) == 0u,
                    "C3 sharedCommandRing failStop cleared");
            }
            check(!q.directEncodeQueue().isStoppedOrFailStoppedFast(),
                  "C3 encode queue live after Reset");
            auto* newRt = dxmt9c_device_get_render_target(c3Fx.device, 0u, nullptr);
            check(newRt, "C3 post-Reset RT");
            Wire postWork;
            const auto rtH = postWork.handle(newRt->wireIdentity);
            postWork.record(
                28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                               section(9, D9CViewport{0, 0, kSize, kSize, 0, 1})}));
            clear(postWork, 1u, 0xff114488u);
            c3Fx.submit(postWork);
            core::ReadbackPixels res;
            check(c3Fx.upper()->readbackSurface({.source = newRt->obj->handle()}, res),
                  "C3 post-Reset readback");
            const auto off = 4u * res.pitch + 4u * 4u;
            const unsigned got = unsigned(res.bytes[off]) | (unsigned(res.bytes[off + 1]) << 8) |
                                 (unsigned(res.bytes[off + 2]) << 16) |
                                 (unsigned(res.bytes[off + 3]) << 24);
            check(got == 0xff114488u, "C3 post-Reset RT cleared expected color");
            dxmt9c_surface_release(newRt);
          }
          std::printf("PASS: direct-wire-c3-shared-ring-reset-before-worker-restart\n");
        }
        {
          // C6 regression: adoptWsiSurface and teardownWsiSurface must not deadlock
          // with an in-flight Present whose encode worker calls snapshotPresentId().
          Fixture c6Fx;
          auto& q = c6Fx.upper()->queue();
          auto sc = c6Fx.device->dev().swapChain();
          check(sc && sc->adoptWsiSurface(3u, 0u, 0u, 0u) == 0, "C6 initial headless adopt");
          const auto id1 = sc->snapshotPresentId();
          check(q.lookupPresenter(id1) != nullptr, "C6 id1 registered");

          auto gate1 = std::make_shared<QueuedPassGate>();
          direct_wire::DirectTextureUploadTask task1;
          task1.applyCtx = gate1.get();
          task1.stateOwner = gate1;
          task1.applyFn = &QueuedPassGate::hold;
          check(q.directEncodeQueue().enqueueTextureUpload(std::move(task1), true), "C6 gate1");
          while (!gate1->entered.load())
            std::this_thread::yield();
          Wire p1;
          bind(p1, c6Fx);
          clear(p1, 1u, 0xff00ff00u);
          p1.payload.resize((p1.payload.size() + 7u) & ~std::size_t{7u});
          D9CCommandChunkWirePresent pres1{};
          pres1.sourceHandleIndex = p1.handle(c6Fx.target->wireIdentity);
          p1.record(D9C_COMMAND_RECORD_PRESENT, pres1);
          c6Fx.commitAsync(p1);
          std::thread unblock1([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            gate1->go.store(true);
          });
          check(sc->adoptWsiSurface(3u, 0u, 0u, 0u) == 0, "C6 adopt while present in flight");
          unblock1.join();
          const auto id2 = sc->snapshotPresentId();
          check(
              id2 != id1 && q.lookupPresenter(id1) == nullptr && q.lookupPresenter(id2) != nullptr,
              "C6 adopt replaced presentId cleanly");

          auto gate2 = std::make_shared<QueuedPassGate>();
          direct_wire::DirectTextureUploadTask task2;
          task2.applyCtx = gate2.get();
          task2.stateOwner = gate2;
          task2.applyFn = &QueuedPassGate::hold;
          check(q.directEncodeQueue().enqueueTextureUpload(std::move(task2), true), "C6 gate2");
          while (!gate2->entered.load())
            std::this_thread::yield();
          Wire p2;
          bind(p2, c6Fx);
          clear(p2, 1u, 0xff0000ffu);
          p2.payload.resize((p2.payload.size() + 7u) & ~std::size_t{7u});
          D9CCommandChunkWirePresent pres2{};
          pres2.sourceHandleIndex = p2.handle(c6Fx.target->wireIdentity);
          p2.record(D9C_COMMAND_RECORD_PRESENT, pres2);
          c6Fx.commitAsync(p2);
          std::thread unblock2([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            gate2->go.store(true);
          });
          check(sc->teardownWsiSurface() == 0, "C6 teardown while present in flight");
          unblock2.join();
          check(q.lookupPresenter(id2) == nullptr && !sc->snapshotPresentId(),
                "C6 teardown unregistered presentId cleanly");
          std::printf("PASS: direct-wire-c6-wsi-adopt-while-present-inflight\n");
        }
        {
          // A2 regression: UpdateTexture into DEFAULT|DYNAMIC must invalidate
          // CPU mirror / writtenLevelMask so subsequent non-DISCARD lock preserves pixels.
          Fixture a2Fx;
          auto* src = dxmt9c_device_create_texture_shared(a2Fx.device, kSize, kSize, 1u, 0u, 21u,
                                                          2u, nullptr, nullptr);
          auto* dst = dxmt9c_device_create_texture_shared(a2Fx.device, kSize, kSize, 1u, 0x200u,
                                                          21u, 0u, nullptr, nullptr);
          auto* dst2 = dxmt9c_device_create_texture_shared(a2Fx.device, kSize, kSize, 1u, 0x200u,
                                                           21u, 0u, nullptr, nullptr);
          check(src && dst && dst2, "A2 textures created");
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(src, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "A2 src lock");
          for (unsigned y = 0u; y < kSize; ++y) {
            auto* row = reinterpret_cast<unsigned*>(static_cast<unsigned char*>(lr.bits) +
                                                    y * static_cast<unsigned>(lr.pitch));
            for (unsigned x = 0u; x < kSize; ++x)
              row[x] = 0xff112233u;
          }
          check(dxmt9c_texture_unlock_rect(src, 0u) == 0, "A2 src unlock");

          Wire w;
          const auto srcH = w.handle(src->wireIdentity);
          const auto dstH = w.handle(dst->wireIdentity);
          w.record(24u, D9CCommandChunkWireUpdateTexture{srcH, dstH});
          a2Fx.commitAsync(w);
          check(dxmt9c_texture_lock_rect(dst, 0u, &lr, nullptr, 0u) == 0 && lr.bits,
                "A2 dst non-DISCARD lock after wire UpdateTexture");
          auto* row0 = static_cast<unsigned*>(lr.bits);
          auto* row8 = reinterpret_cast<unsigned*>(static_cast<unsigned char*>(lr.bits) +
                                                   8u * static_cast<unsigned>(lr.pitch));
          check(row0[0] == 0xff112233u && row8[8] == 0xff112233u,
                "A2 non-DISCARD lock sees UpdateTexture pixels");
          row0[0] = 0xff445566u;
          check(dxmt9c_texture_unlock_rect(dst, 0u) == 0, "A2 dst unlock");

          check(dxmt9c_texture_lock_rect(dst, 0u, &lr, nullptr, 0x10u) == 0 && lr.bits,
                "A2 dst READONLY lock");
          auto* ro0 = static_cast<unsigned*>(lr.bits);
          auto* ro8 = reinterpret_cast<unsigned*>(static_cast<unsigned char*>(lr.bits) +
                                                  8u * static_cast<unsigned>(lr.pitch));
          check(ro0[0] == 0xff445566u && ro8[8] == 0xff112233u,
                "A2 READONLY lock preserved untouched pixel");
          check(dxmt9c_texture_unlock_rect(dst, 0u) == 0, "A2 dst READONLY unlock");

          auto* dstSurf = dxmt9c_texture_get_surface_level(dst, 0u, nullptr);
          check(dstSurf, "A2 dst level 0 surface");
          Wire copyW;
          const auto fromH = copyW.handle(dstSurf->wireIdentity);
          const auto toH = copyW.handle(a2Fx.target->wireIdentity);
          copyW.record(22u, D9CCommandChunkWireStretchRect{fromH, toH, 0, 0, 0, 0, {}, {}});
          a2Fx.submit(copyW);
          const auto outPx = a2Fx.pixels();
          pixel(outPx, 0, 0, 0xff445566u);
          pixel(outPx, 8, 8, 0xff112233u);

          check(dxmt9c_device_update_texture(a2Fx.device, src, dst2) == 0,
                "A2 direct device_update_texture");
          check(dxmt9c_texture_lock_rect(dst2, 0u, &lr, nullptr, 0u) == 0 && lr.bits,
                "A2 dst2 non-DISCARD lock");
          unsigned got2 = 0u;
          std::memcpy(&got2, lr.bits, sizeof(got2));
          check(dxmt9c_texture_unlock_rect(dst2, 0u) == 0, "A2 dst2 unlock");
          check(got2 == 0xff112233u, "A2 dst2 sees direct UpdateTexture pixels");

          dxmt9c_surface_release(dstSurf);
          dxmt9c_texture_release(dst2);
          dxmt9c_texture_release(dst);
          dxmt9c_texture_release(src);
          std::printf("PASS: direct-wire-a2-update-texture-lock-coherence\n");
        }
        {
          // A3 regression: SetLOD must flush prior open draw references and invalidate
          // encoder sampler LOD skip state without requiring another SetTexture/SetSamplerState.
          Fixture a3Fx;
          auto* tex = dxmt9c_device_create_texture_shared(a3Fx.device, kSize, kSize, 3u, 0u, 21u,
                                                          1u, nullptr, nullptr);
          check(tex, "A3 managed 3-mip texture");
          const std::array<unsigned, 3> mipColors{{0xffff0000u, 0xff00ff00u, 0xff0000ffu}};
          for (unsigned lvl = 0u; lvl < 3u; ++lvl) {
            const unsigned dim = kSize >> lvl;
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(tex, lvl, &lr, nullptr, 0u) == 0 && lr.bits,
                  "A3 mip lock");
            for (unsigned y = 0u; y < dim; ++y) {
              auto* row = reinterpret_cast<unsigned*>(static_cast<unsigned char*>(lr.bits) +
                                                      y * static_cast<unsigned>(lr.pitch));
              for (unsigned x = 0u; x < dim; ++x)
                row[x] = mipColors[lvl];
            }
            check(dxmt9c_texture_unlock_rect(tex, lvl) == 0, "A3 mip unlock");
          }
          struct TexVert {
            float x, y, z, rhw;
            unsigned color;
            float u, v;
          };
          const auto emitQuad = [&](Wire& w, float x0, float x1) {
            D9CCommandChunkWireDrawHeader h{};
            h.primitiveType = 4u;
            h.primitiveCount = 2u;
            h.stride = sizeof(TexVert);
            const float u0 = x0 / float(kSize);
            const float u1 = x1 / float(kSize);
            auto verts = arraySection(
                25, std::array<TexVert, 6>{{{x0, 0.f, 0.5f, 1.f, 0xffffffffu, u0, 0.f},
                                            {x1, 0.f, 0.5f, 1.f, 0xffffffffu, u1, 0.f},
                                            {x0, float(kSize), 0.5f, 1.f, 0xffffffffu, u0, 1.f},
                                            {x0, float(kSize), 0.5f, 1.f, 0xffffffffu, u0, 1.f},
                                            {x1, 0.f, 0.5f, 1.f, 0xffffffffu, u1, 0.f},
                                            {x1, float(kSize), 0.5f, 1.f, 0xffffffffu, u1, 1.f}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3, state(h, {verts}));
          };
          Wire leftW;
          bind(leftW, a3Fx);
          clear(leftW, 1u, 0xff000000u);
          const auto texH = leftW.handle(tex->wireIdentity);
          leftW.record(28,
                       state({}, {section(2, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                                  arraySection(13,
                                               std::array<D9CDrawPacketTextureStageState, 4>{
                                                   {{0, 1, 2}, {0, 2, 2}, {0, 4, 2}, {0, 5, 2}}}),
                                  arraySection(14,
                                               std::array<D9CDrawPacketSamplerState, 3>{
                                                   {{0, 5, 1}, {0, 6, 1}, {0, 7, 1}}}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull})}));
          emitQuad(leftW, 0.f, 8.f);
          a3Fx.commitAsync(leftW);

          (void)dxmt9c_texture_set_lod(tex, 2u);

          Wire rightW;
          emitQuad(rightW, 8.f, 16.f);
          a3Fx.submit(rightW);
          const auto outPx = a3Fx.pixels();
          pixel(outPx, 3, 8, 0xffff0000u);
          pixel(outPx, 12, 8, 0xff0000ffu);
          dxmt9c_texture_release(tex);
          std::printf("PASS: direct-wire-a3-set-lod-ordering\n");
        }
        {
          Fixture scFx;
          D9CPresentParams pp{};
          pp.backBufferWidth = kSize;
          pp.backBufferHeight = kSize;
          pp.backBufferFormat = 21u;
          pp.backBufferCount = 2u;
          pp.swapEffect = 1u;
          pp.windowed = 1u;
          pp.flags = 1u;
          pp.fullScreenRefreshRateHz = 60u;
          pp.presentationInterval = 0x80000000u;
          auto* sc = dxmt9c_device_create_additional_swap_chain(scFx.device, &pp);
          check(sc, "create additional swapchain");
          D9CPresentParams queried{};
          check(dxmt9c_swapchain_get_present_params(sc, &queried) == 0 && queried.flags == 1u &&
                    queried.fullScreenRefreshRateHz == 60u,
                "additional swapchain preserves flags & refreshRate");
          auto* bb0 = dxmt9c_swapchain_get_back_buffer(sc, 0u, 0u, nullptr);
          auto* bb1 = dxmt9c_swapchain_get_back_buffer(sc, 1u, 0u, nullptr);
          auto* bb2 = dxmt9c_swapchain_get_back_buffer(sc, 2u, 0u, nullptr);
          check(bb0 && bb1 && bb0->obj != bb1->obj && !bb2,
                "additional swapchain backbuffer indexing 0, 1 distinct, 2 null");
          std::weak_ptr<core::SwapChain> weakSc = sc->obj;
          dxmt9c_surface_release(bb1);
          dxmt9c_surface_release(bb0);
          dxmt9c_swapchain_release(sc);
          check(weakSc.expired(), "additional swapchain released without GPU leak");
        }
        {
          // C9 & C12 regressions:
          // - Exact equality reset on orphan blit counters keeps in-flight orphans blocking drain.
          // - Failed orphan blit publishes fail-stop before incrementing orphanBlitCompleted_.
          Fixture c9Fx;
          auto& q = c9Fx.upper()->queue();
          q.noteOrphanBlitSubmitted();
          q.completeOrphanBlit(false);
          check(q.recoverDirectEncodeQueueFromFailStop(), "C9 recover after failed orphan blit");
          q.noteOrphanBlitSubmitted();
          std::atomic<bool> drainFinished{false};
          std::atomic<bool> drainResult{false};
          std::thread drainer([&] {
            drainResult.store(q.drainDirectEncodeQueue(), std::memory_order_release);
            drainFinished.store(true, std::memory_order_release);
          });
          std::this_thread::sleep_for(std::chrono::milliseconds(30));
          check(!drainFinished.load(std::memory_order_acquire),
                "C9 in-flight orphan blit still blocks drain after recovery");
          q.completeOrphanBlit(true);
          drainer.join();
          check(drainResult.load(std::memory_order_acquire),
                "C9 drain succeeds once orphan blit completes");

          for (unsigned iter = 0u; iter < 200u; ++iter) {
            q.noteOrphanBlitSubmitted();
            std::thread failer([&] { q.completeOrphanBlit(false); });
            const bool drained = q.drainDirectEncodeQueue();
            failer.join();
            check(!drained, "C12 failed orphan blit must never report drain success");
            check(q.recoverDirectEncodeQueueFromFailStop(), "C12 recover");
          }
          std::printf("PASS: direct-wire-c9-c12-orphan-blit-regressions\n");
        }
        {
          // C7 regression: >=32 dirty MANAGED buffer partial patches must NOT
          // deadlock the encode worker when a shared-ring chunk is published
          // without a WAKE doorbell.
          Fixture c7Fx;
          auto& q = c7Fx.upper()->queue();
          constexpr int kManagedCount = 36;
          constexpr unsigned kManagedBytes = 65536u;
          std::vector<D9CBuffer*> vbs;
          vbs.reserve(kManagedCount);
          const auto drawManaged = [&](Wire& w, D9CBuffer* b) {
            D9CCommandChunkWireDrawHeader h{};
            h.primitiveType = 4u;
            h.primitiveCount = 1u;
            const auto vh = w.handle(b->wireIdentity);
            w.record(1u, state(h, {section(3, D9CCommandChunkWireStreamBinding{
                                                  0, 1, vh, 0, sizeof(Vertex), 1, 0})}));
          };
          for (int i = 0; i < kManagedCount; ++i) {
            auto* b = dxmt9c_device_create_vertex_buffer_shared(c7Fx.device, kManagedBytes, 0x8u,
                                                                0x44u, 1u, nullptr, nullptr);
            check(b, "C7 managed VB");
            void* p = nullptr;
            check(dxmt9c_buffer_lock(b, 0u, 0u, &p, 0u) == 0 && p, "C7 fill lock");
            const auto v = Fixture::vertices(0xff336699u);
            std::memcpy(p, v.data(), sizeof(v));
            check(dxmt9c_buffer_unlock(b) == 0, "C7 fill unlock");
            vbs.push_back(b);
          }
          auto gate = std::make_shared<QueuedPassGate>();
          direct_wire::DirectTextureUploadTask holdTask;
          holdTask.applyCtx = gate.get();
          holdTask.stateOwner = gate;
          holdTask.applyFn = &QueuedPassGate::hold;
          check(q.directEncodeQueue().enqueueTextureUpload(std::move(holdTask), true), "C7 gate");
          while (!gate->entered.load(std::memory_order_acquire))
            std::this_thread::yield();

          Wire w1;
          bind(w1, c7Fx);
          clear(w1, 1u, 0xff000000u);
          for (auto* b : vbs)
            drawManaged(w1, b);
          c7Fx.commitAsync(w1);

          for (auto* b : vbs) {
            void* p = nullptr;
            check(dxmt9c_buffer_lock(b, 256u, 64u, &p, 0u) == 0 && p, "C7 partial lock");
            std::memset(p, 0x5au, 64u);
            check(dxmt9c_buffer_unlock(b) == 0, "C7 partial unlock");
          }
          std::size_t dirtyCount = 0u;
          {
            std::lock_guard dirtyLock(c7Fx.device->dirtyManagedPatchesMutex);
            dirtyCount = c7Fx.device->dirtyManagedPatchBuffers.size();
          }
          check(dirtyCount >= 32u, "C7 >=32 dirty managed buffers queued");

          Wire w2;
          bind(w2, c7Fx);
          for (auto* b : vbs)
            drawManaged(w2, b);
          const auto bytes = w2.blob();
          check(c7Fx.device->sharedCommandRing && c7Fx.device->sharedCommandRing->header,
                "C7 shared ring present");
          auto* hdr = c7Fx.device->sharedCommandRing->header;
          const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
          const auto slotIdx = static_cast<std::uint32_t>(prod % hdr->slotCount);
          auto& slot = hdr->slots[slotIdx];
          auto* slotPtr =
              c7Fx.device->sharedCommandRing->data +
              static_cast<std::size_t>(slotIdx) * c7Fx.device->sharedCommandRing->slotCapacity;
          check(bytes.size() <= c7Fx.device->sharedCommandRing->slotCapacity, "C7 slot fits");
          std::memcpy(slotPtr, bytes.data(), bytes.size());
          slot.seqToken = prod + 1u;
          slot.byteSize = static_cast<std::uint32_t>(bytes.size());
          slot.recordCount = static_cast<std::uint32_t>(w2.records.size());
          slot.handleCount = static_cast<std::uint32_t>(w2.handles.size());
          slot.flags = 0u;
          __atomic_store_n(&slot.state, 1u, __ATOMIC_RELEASE);
          __atomic_store_n(&hdr->producerSeq, prod + 1u, __ATOMIC_RELEASE);
          gate->go.store(true, std::memory_order_release);

          check(d3d9::waitForSharedCommandRingIngested(c7Fx.device) == 0,
                "C7 shared ring ingested without deadlock");
          check(d3d9::drainDirectQueue(c7Fx.device, "C7-regression"),
                "C7 queue drains cleanly without deadlock");
          for (auto* b : vbs)
            dxmt9c_buffer_release(b);
          std::printf("PASS: direct-wire-c7-managed-patch-worker-no-deadlock\n");
        }
        {
          // A6 regression: DEFAULT|DYNAMIC buffer written via direct slab must
          // preserve contents on READONLY and partial flags=0 locks.
          Fixture a6Fx;
          auto* buf = dxmt9c_device_create_vertex_buffer_shared(a6Fx.device, 1024u, 0x200u, 0u, 0u,
                                                                nullptr, nullptr);
          check(buf, "A6 DEFAULT|DYNAMIC VB");
          D9CBufferDirectRingDesc ringDesc{};
          check(
              dxmt9c_buffer_try_enable_direct_ring(buf, &ringDesc) == 0 && ringDesc.slabCount >= 2u,
              "A6 direct ring enabled");
          auto* slab0 = reinterpret_cast<unsigned*>(
              static_cast<std::uintptr_t>(ringDesc.slabAddrs[ringDesc.activeSlab]));
          for (std::size_t i = 0u; i < 1024u / sizeof(unsigned); ++i)
            slab0[i] = 0x11111111u;
          __atomic_thread_fence(__ATOMIC_RELEASE);

          void* p = nullptr;
          check(dxmt9c_buffer_lock(buf, 0u, 0u, &p, 0x10u) == 0 && p, "A6 READONLY lock");
          check(static_cast<unsigned*>(p)[256u / 4u] == 0x11111111u,
                "A6 READONLY lock sees direct slab contents");
          check(dxmt9c_buffer_unlock(buf) == 0, "A6 READONLY unlock");

          check(dxmt9c_buffer_lock(buf, 0u, 16u, &p, 0u) == 0 && p, "A6 partial flags=0 lock");
          static_cast<unsigned*>(p)[0] = 0x22222222u;
          check(dxmt9c_buffer_unlock(buf) == 0, "A6 partial flags=0 unlock");

          check(dxmt9c_buffer_lock(buf, 0u, 0u, &p, 0x10u) == 0 && p, "A6 verify READONLY lock");
          check(static_cast<unsigned*>(p)[0] == 0x22222222u &&
                    static_cast<unsigned*>(p)[256u / 4u] == 0x11111111u,
                "A6 partial flags=0 preserved untouched direct slab bytes");
          check(dxmt9c_buffer_unlock(buf) == 0, "A6 verify unlock");
          dxmt9c_buffer_release(buf);
          std::printf("PASS: direct-wire-a6-dynamic-buffer-partial-lock-coherence\n");
        }
        {
          // A7 + A10 regressions: DEFAULT offscreen plain surfaces must be lockable,
          // CPU<->GPU coherent, and carry RenderTarget usage for ColorFill.
          Fixture a7Fx;
          auto* off = dxmt9c_device_create_offscreen_surface(a7Fx.device, kSize, kSize, 21u, 0u,
                                                             nullptr, nullptr);
          auto* rt = dxmt9c_device_create_render_target(a7Fx.device, kSize, kSize, 21u, 0u, 0u, 1u,
                                                        nullptr, nullptr);
          check(off && off->obj->desc().lockable && rt, "A7 DEFAULT offscreen surface lockable");
          D9CLockedRect lr{};
          check(dxmt9c_surface_lock_rect(off, &lr, nullptr, 0u) == 0 && lr.bits, "A7 lock");
          for (unsigned y = 0u; y < kSize; ++y) {
            auto* row = reinterpret_cast<unsigned*>(static_cast<unsigned char*>(lr.bits) +
                                                    y * static_cast<unsigned>(lr.pitch));
            for (unsigned x = 0u; x < kSize; ++x)
              row[x] = 0xff123456u;
          }
          check(dxmt9c_surface_unlock_rect(off) == 0, "A7 unlock");
          Wire w1;
          const auto hOff = w1.handle(off->wireIdentity);
          const auto hDst = w1.handle(a7Fx.target->wireIdentity);
          w1.record(22u, D9CCommandChunkWireStretchRect{hOff, hDst, 0, 0, 0, 0, {}, {}});
          a7Fx.submit(w1);
          pixel(a7Fx.pixels(), 4, 4, 0xff123456u);

          Wire w2;
          const auto hOff2 = w2.handle(off->wireIdentity);
          w2.record(23u, D9CCommandChunkWireColorFill{hOff2, 0xffabcdefu, 0, 0, {}});
          a7Fx.submit(w2);
          check(dxmt9c_surface_lock_rect(off, &lr, nullptr, 0x10u) == 0 && lr.bits,
                "A7 ColorFill readback lock");
          unsigned got = 0u;
          std::memcpy(&got, lr.bits, sizeof(got));
          check(dxmt9c_surface_unlock_rect(off) == 0, "A7 ColorFill readback unlock");
          check(got == 0xffabcdefu, "A7+A10 DEFAULT offscreen ColorFill visible to CPU");

          Wire w3;
          const auto hRt = w3.handle(rt->wireIdentity);
          w3.record(23u, D9CCommandChunkWireColorFill{hRt, 0xff778899u, 0, 0, {}});
          const auto hRtSrc = w3.handle(rt->wireIdentity);
          const auto hOff3 = w3.handle(off->wireIdentity);
          w3.record(25u, D9CCommandChunkWireUpdateSurface{hRtSrc, hOff3, 0, 0, {}, {}});
          a7Fx.submit(w3);
          check(dxmt9c_surface_lock_rect(off, &lr, nullptr, 0x10u) == 0 && lr.bits,
                "A7 UpdateSurface readback lock");
          std::memcpy(&got, lr.bits, sizeof(got));
          check(dxmt9c_surface_unlock_rect(off) == 0, "A7 UpdateSurface readback unlock");
          check(got == 0xff778899u, "A7 DEFAULT offscreen UpdateSurface visible to CPU");
          dxmt9c_surface_release(rt);
          dxmt9c_surface_release(off);
          std::printf("PASS: direct-wire-a7-a10-default-offscreen-coherence\n");
        }
        {
          // R1 regression: Clear(X) -> SetRT(P)+Draw -> SetRT(R)+sample(P) in one
          // chunk must preserve X's clear color under TBDR subpass fusion.
          Fixture r1FusFx;
          auto* pTex = dxmt9c_device_create_texture_shared(r1FusFx.device, kSize, kSize, 1u, 1u,
                                                           21u, 0u, nullptr, nullptr);
          auto* pSurf = pTex ? dxmt9c_texture_get_surface_level(pTex, 0u, nullptr) : nullptr;
          auto* rSurf = dxmt9c_device_create_render_target(r1FusFx.device, kSize, kSize, 21u, 0u,
                                                           0u, 1u, nullptr, nullptr);
          check(pTex && pSurf && rSurf, "R1 fusion surfaces");
          struct TexVert {
            float x, y, z, rhw;
            unsigned color;
            float u, v;
          };
          Wire w;
          const auto hX = w.handle(r1FusFx.target->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, hX, 0}),
                                  section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                  arraySection(1, std::array<D9CCommandChunkWireRenderState, 4>{
                                                      {{22, 1}, {137, 0}, {7, 0}, {174, 0}}})}));
          clear(w, 1u, 0xff656ed5u);
          const auto hP = w.handle(pSurf->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, hP, 0}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull})}));
          draw(w, r1FusFx, 3u, 0xff22aa44u);
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4u;
          h.primitiveCount = 2u;
          h.stride = sizeof(TexVert);
          auto quad = arraySection(
              25, std::array<TexVert, 6>{
                      {{0.f, 0.f, 0.5f, 1.f, 0xffffffffu, 0.f, 0.f},
                       {float(kSize), 0.f, 0.5f, 1.f, 0xffffffffu, 1.f, 0.f},
                       {0.f, float(kSize), 0.5f, 1.f, 0xffffffffu, 0.f, 1.f},
                       {0.f, float(kSize), 0.5f, 1.f, 0xffffffffu, 0.f, 1.f},
                       {float(kSize), 0.f, 0.5f, 1.f, 0xffffffffu, 1.f, 0.f},
                       {float(kSize), float(kSize), 0.5f, 1.f, 0xffffffffu, 1.f, 1.f}}});
          quad.elementSize = 1;
          quad.count = quad.bytes.size();
          const auto hR = w.handle(rSurf->wireIdentity);
          const auto hPTex = w.handle(pTex->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, hR, 0}),
                                  section(2, D9CCommandChunkWireTextureBinding{0, 1, hPTex, 0}),
                                  arraySection(13,
                                               std::array<D9CDrawPacketTextureStageState, 4>{
                                                   {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull})}));
          w.record(3u, state(h, {quad}));
          r1FusFx.submit(w);
          pixel(r1FusFx.pixels(), 4, 4, 0xff656ed5u);
          dxmt9c_surface_release(rSurf);
          dxmt9c_surface_release(pSurf);
          dxmt9c_texture_release(pTex);
          std::printf("PASS: direct-wire-r1-fusion-clear-other-rt-preserved\n");
        }
        {
          // R2 regression: Clear-only 4x MSAA target must resolve on both Present
          // and StretchRect under TBDR dead-clear culling.
          Fixture r2Fx;
          D9CPresentParams pp{};
          pp.backBufferWidth = kSize;
          pp.backBufferHeight = kSize;
          pp.backBufferFormat = 21u;
          pp.backBufferCount = 1u;
          pp.multiSampleType = 4u;
          pp.swapEffect = 1u;
          pp.windowed = 1u;
          pp.presentationInterval = 0x80000000u;
          check(dxmt9c_device_reset(r2Fx.device, &pp) == 0, "R2 MSAA Reset");
          auto sc = r2Fx.device->dev().swapChain();
          auto presentOut = std::make_shared<HeadlessPresentOutput>(
              r2Fx.upper()->metalDevice(), kSize, kSize, &r2Fx.upper()->queue().residencySet());
          check(sc && sc->installPresentOutput(presentOut), "R2 headless present output");
          auto* msRt = dxmt9c_device_get_render_target(r2Fx.device, 0u, nullptr);
          check(msRt && msRt->obj->multiSampleCount() == 4u, "R2 4x MSAA backbuffer");
          for (int i = 0; i < 2; ++i) {
            Wire w;
            const auto hMs = w.handle(msRt->wireIdentity);
            w.record(28,
                     state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, hMs, 0}),
                                section(9, D9CViewport{0, 0, kSize, kSize, 0, 1})}));
            clear(w, 1u, 0xff00ff00u);
            w.payload.resize((w.payload.size() + 7u) & ~std::size_t{7u});
            D9CCommandChunkWirePresent p{};
            p.sourceHandleIndex = w.handle(msRt->wireIdentity);
            w.record(D9C_COMMAND_RECORD_PRESENT, p);
            r2Fx.submit(w);
          }
          check(presentOut->scheduledCount() >= 2u, "R2 MSAA presented");
          auto* resolveDst = dxmt9c_device_create_render_target(r2Fx.device, kSize, kSize, 21u, 0u,
                                                                0u, 1u, nullptr, nullptr);
          check(resolveDst, "R2 resolve dst");
          Wire wSr;
          const auto hMs = wSr.handle(msRt->wireIdentity);
          wSr.record(28,
                     state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, hMs, 0}),
                                section(9, D9CViewport{0, 0, kSize, kSize, 0, 1})}));
          clear(wSr, 1u, 0xff404040u);
          const auto hMsSrc = wSr.handle(msRt->wireIdentity);
          const auto hDst = wSr.handle(resolveDst->wireIdentity);
          wSr.record(22u, D9CCommandChunkWireStretchRect{hMsSrc, hDst, 0, 0, 0, 0, {}, {}});
          r2Fx.submit(wSr);
          core::ReadbackPixels res;
          check(r2Fx.upper()->readbackSurface({.source = resolveDst->obj->handle()}, res),
                "R2 resolve readback");
          const auto off = 4u * res.pitch + 4u * 4u;
          const unsigned got = unsigned(res.bytes[off]) | (unsigned(res.bytes[off + 1]) << 8) |
                               (unsigned(res.bytes[off + 2]) << 16) |
                               (unsigned(res.bytes[off + 3]) << 24);
          check(got == 0xff404040u, "R2 MSAA clear-only StretchRect resolved expected color");
          dxmt9c_surface_release(resolveDst);
          dxmt9c_surface_release(msRt);
          std::printf("PASS: direct-wire-r2-msaa-clear-only-resolve-preserved\n");
        }
        {
          // C8 regression: corrupt shared-ring slot ingest failure must wake
          // PACE_PRESENT waiters in waitPresentOrdinalBoundary().
          Fixture c8Fx;
          auto& q = c8Fx.upper()->queue();
          std::atomic<bool> woke{false};
          std::thread waiter([&] {
            q.waitPresentOrdinalBoundary(10u, 1u, 1u, false);
            woke.store(true, std::memory_order_release);
          });
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
          check(!woke.load(std::memory_order_acquire), "C8 waiter blocks before ingest fault");
          auto* hdr = c8Fx.device->sharedCommandRing->header;
          const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
          const auto slotIdx = static_cast<std::uint32_t>(prod % hdr->slotCount);
          auto& slot = hdr->slots[slotIdx];
          slot.seqToken = prod + 1u;
          slot.byteSize = 0u;  // corrupt wireBytes triggers ingest fail-stop
          slot.recordCount = 0u;
          slot.handleCount = 0u;
          slot.flags = 0u;
          __atomic_store_n(&slot.state, 1u, __ATOMIC_RELEASE);
          __atomic_store_n(&hdr->producerSeq, prod + 1u, __ATOMIC_RELEASE);
          q.directEncodeQueue().notifyConsumer();
          waiter.join();
          check(woke.load(std::memory_order_acquire), "C8 waiter woke on ingest fail-stop");
          check(q.directEncodeQueue().isStoppedOrFailStoppedFast(), "C8 queue in fail-stop");
          std::printf("PASS: direct-wire-c8-ingest-fail-wakes-present-waiter\n");
        }
        {
          // C10 regression: fail-stop Reset must advance unix/shared present
          // ordinal floor to producerPresentOrdinal so later PACE waits complete.
          Fixture c10Fx;
          auto* hdr = c10Fx.device->sharedCommandRing->header;
          for (int cycle = 1; cycle <= 2; ++cycle) {
            c10Fx.upper()->directEncodeQueue()->enterFailStop();
            const std::uint64_t bumped =
                __atomic_load_n(&hdr->producerPresentOrdinal, __ATOMIC_ACQUIRE) + 2u;
            __atomic_store_n(&hdr->producerPresentOrdinal, bumped, __ATOMIC_RELEASE);
            D9CPresentParams pp{};
            pp.backBufferWidth = kSize;
            pp.backBufferHeight = kSize;
            pp.backBufferFormat = 21u;
            pp.backBufferCount = 1u;
            pp.swapEffect = 1u;
            pp.windowed = 1u;
            pp.presentationInterval = 0x80000000u;
            check(dxmt9c_device_reset(c10Fx.device, &pp) == 0, "C10 Reset");
            check(__atomic_load_n(&hdr->completedPresentOrdinal, __ATOMIC_ACQUIRE) >= bumped,
                  "C10 completedPresentOrdinal synced to producerPresentOrdinal");
          }
          const std::uint64_t targetOrd =
              __atomic_load_n(&hdr->producerPresentOrdinal, __ATOMIC_ACQUIRE);
          c10Fx.upper()->queue().waitPresentOrdinalBoundary(targetOrd + 1u, 1u, 1u, false);
          std::printf("PASS: direct-wire-c10-reset-syncs-present-ordinal-floor\n");
        }
        {
          // C11 regression: Reset after discarding a queued Event query END must
          // reconcile encodedIssueCount with admittedIssueCount so future
          // GetData(FLUSH) completes with S_OK.
          Fixture c11Fx;
          auto& q = c11Fx.upper()->queue();
          auto* evQ = dxmt9c_device_create_query(c11Fx.device, 8u, nullptr, nullptr);
          check(evQ, "C11 Event query");
          auto gate = std::make_shared<QueuedPassGate>();
          direct_wire::DirectTextureUploadTask holdTask;
          holdTask.applyCtx = gate.get();
          holdTask.stateOwner = gate;
          holdTask.applyFn = &QueuedPassGate::hold;
          check(q.directEncodeQueue().enqueueTextureUpload(std::move(holdTask), true), "C11 gate");
          while (!gate->entered.load(std::memory_order_acquire))
            std::this_thread::yield();
          Wire qw;
          const auto qh = qw.handle(evQ->wireIdentity);
          qw.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qh, 1u});
          c11Fx.commitAsync(qw);
          q.directEncodeQueue().enterFailStop();
          gate->go.store(true, std::memory_order_release);
          D9CPresentParams pp{};
          pp.backBufferWidth = kSize;
          pp.backBufferHeight = kSize;
          pp.backBufferFormat = 21u;
          pp.backBufferCount = 1u;
          pp.swapEffect = 1u;
          pp.windowed = 1u;
          pp.presentationInterval = 0x80000000u;
          check(dxmt9c_device_reset(c11Fx.device, &pp) == 0, "C11 Reset");
          check(
              evQ->pollState->encodedIssueCount.load() == evQ->pollState->admittedIssueCount.load(),
              "C11 Reset reconciled encodedIssueCount == admittedIssueCount");
          Wire qw2;
          const auto qh2 = qw2.handle(evQ->wireIdentity);
          qw2.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qh2, 1u});
          c11Fx.submit(qw2);
          std::uint32_t evVal = 0xbaadf00du;
          const auto hr = dxmt9c_query_get_data_wait_hint(evQ, &evVal, sizeof(evVal), 1u, nullptr,
                                                          nullptr, nullptr);
          check(hr == 0 && evVal == 0xbaadf00du,
                "C11 post-Reset Event query GetData(FLUSH) == S_OK");
          dxmt9c_query_release(evQ);
          std::printf("PASS: direct-wire-c11-reset-reconciles-query-counters\n");
        }
        {
          // R3 + R5 regressions:
          // - Single FFP clip plane with scale >= 1.0 must NOT clamp minClip at 1.0.
          // - Two clip planes (x>=0, y>=0) on a single triangle where min(d0,d1)<0
          //   at all 3 vertices must keep the visible quadrant (x>=0, y>=0).
          Fixture clip2Fx;
          struct PosCol3 {
            float x, y, z;
            unsigned color;
          };
          const auto drawBigTri = [&](Wire& w) {
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            dh.stride = sizeof(PosCol3);
            auto verts = arraySection(25, std::array<PosCol3, 3>{{{-1.f, -1.f, 0.5f, 0xffff0000u},
                                                                  {3.f, -1.f, 0.5f, 0xffff0000u},
                                                                  {-1.f, 3.f, 0.5f, 0xffff0000u}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
          };
          const std::array<float, 16> ident{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
          for (const float scale : {1.0f, 10.0f}) {
            Wire w2;
            const auto rtH2 = w2.handle(clip2Fx.target->wireIdentity);
            D9CMatrix mIdent{};
            std::memcpy(mIdent.m, ident.data(), sizeof(ident));
            w2.record(
                28,
                state({},
                      {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH2, 0}),
                       section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                       arraySection(1,
                                    std::array<D9CCommandChunkWireRenderState, 5>{
                                        {{22, 1}, {137, 0}, {7, 0}, {174, 0}, {152, 1u}}}),
                       arraySection(15,
                                    std::array<D9CDrawPacketTransform, 3>{
                                        {{256u, 0u, mIdent}, {2u, 0u, mIdent}, {3u, 0u, mIdent}}}),
                       section(12, D9CCommandChunkWireClipPlane{0u, 0u, {scale, 0.f, 0.f, 0.f}}),
                       section(5, D9CCommandChunkWireVertexInput{1, 0, 0x42u, kNull}),
                       arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                           {{0, 1, kNull, 0}, {1, 1, kNull, 0}}})}));
            clear(w2, 1u, 0xff000000u);
            drawBigTri(w2);
            clip2Fx.submit(w2);
            const auto px = clip2Fx.pixels();
            pixel(px, 2, 8, 0xff000000u);
            pixel(px, 12, 8, 0xffff0000u);
          }
          // R5 FFP 2-plane test: x>=0 and y>=0 (visible quadrant is top-right x>=8, y<8).
          {
            Wire w;
            const auto rtH = w.handle(clip2Fx.target->wireIdentity);
            D9CMatrix mIdent{};
            std::memcpy(mIdent.m, ident.data(), sizeof(ident));
            w.record(
                28,
                state({},
                      {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                       section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                       arraySection(1,
                                    std::array<D9CCommandChunkWireRenderState, 5>{
                                        {{22, 1}, {137, 0}, {7, 0}, {174, 0}, {152, 3u}}}),
                       arraySection(15,
                                    std::array<D9CDrawPacketTransform, 3>{
                                        {{256u, 0u, mIdent}, {2u, 0u, mIdent}, {3u, 0u, mIdent}}}),
                       arraySection(
                           12,
                           std::array<D9CCommandChunkWireClipPlane, 2>{
                               {{0u, 0u, {1.f, 0.f, 0.f, 0.f}}, {1u, 0u, {0.f, 1.f, 0.f, 0.f}}}}),
                       section(5, D9CCommandChunkWireVertexInput{1, 0, 0x42u, kNull}),
                       arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                           {{0, 1, kNull, 0}, {1, 1, kNull, 0}}})}));
            clear(w, 1u, 0xff000000u);
            drawBigTri(w);
            clip2Fx.submit(w);
            const auto px = clip2Fx.pixels();
            pixel(px, 12, 3, 0xffff0000u);
            pixel(px, 3, 3, 0xff000000u);
            pixel(px, 12, 12, 0xff000000u);
            pixel(px, 3, 12, 0xff000000u);
          }
          // R5 + R4 programmable VS test: FVF-only vertex input (0x42, kNull)
          // draws a small triangle (NOT fallback fullscreen) AND handles 2 clip planes.
          {
            const std::array<unsigned, 11> vsPass{
                0xfffe0200u, 0x0200001fu, 0x80000000u, 0x900f0000u, 0x02000001u, 0xc00f0000u,
                0x90e40000u, 0x02000001u, 0xd00f0000u, 0xa0e40000u, 0xffffu};
            const std::array<unsigned, 8> psCol{0xffff0200u, 0x0200001fu, 0x8000000au, 0x900f0000u,
                                                0x02000001u, 0x800f0800u, 0x90e40000u, 0xffffu};
            auto* vs = dxmt9c_device_create_vertex_shader(clip2Fx.device, vsPass.data(), nullptr);
            auto* ps = dxmt9c_device_create_pixel_shader(clip2Fx.device, psCol.data(), nullptr);
            check(vs && ps, "R4/R5 shaders");
            Wire w;
            const auto rtH = w.handle(clip2Fx.target->wireIdentity);
            const auto vsH = w.handle(vs->wireIdentity);
            const auto psH = w.handle(ps->wireIdentity);
            w.record(28,
                     state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 5>{
                                                 {{22, 1}, {137, 0}, {7, 0}, {174, 0}, {152, 3u}}}),
                                arraySection(12,
                                             std::array<D9CCommandChunkWireClipPlane, 2>{
                                                 {{0u, 0u, {1.f, 0.f, 0.f, 0.f}},
                                                  {1u, 0u, {0.f, 1.f, 0.f, 0.f}}}}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x42u, kNull}),
                                arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                    {{0, 1, vsH, 0}, {1, 1, psH, 0}}})}));
            std::vector<std::byte> vsConst;
            append(vsConst, D9CCommandChunkWireSetConst{0u, 1u});
            append(vsConst, std::array<float, 4>{1.f, 0.f, 0.f, 1.f});
            w.record(D9C_COMMAND_RECORD_SET_VS_CONST_F, vsConst);
            clear(w, 1u, 0xff000000u);
            drawBigTri(w);
            clip2Fx.submit(w);
            const auto px = clip2Fx.pixels();
            pixel(px, 12, 3, 0xffff0000u);
            pixel(px, 3, 3, 0xff000000u);
            pixel(px, 12, 12, 0xff000000u);

            // R4: small sub-quad via FVF-only vertex input must NOT cover corner (1,1) or (14,14).
            Wire wR4;
            const auto rtH4 = wR4.handle(clip2Fx.target->wireIdentity);
            const auto vsH4 = wR4.handle(vs->wireIdentity);
            const auto psH4 = wR4.handle(ps->wireIdentity);
            wR4.record(
                28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH4, 0}),
                               arraySection(
                                   1, std::array<D9CCommandChunkWireRenderState, 1>{{{152, 0u}}}),
                               section(5, D9CCommandChunkWireVertexInput{1, 0, 0x42u, kNull}),
                               arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                   {{0, 1, vsH4, 0}, {1, 1, psH4, 0}}})}));
            clear(wR4, 1u, 0xff000000u);
            D9CCommandChunkWireDrawHeader dh4{};
            dh4.primitiveType = 4u;
            dh4.primitiveCount = 2u;
            dh4.stride = sizeof(PosCol3);
            auto subQuad =
                arraySection(25, std::array<PosCol3, 6>{{{0.f, 0.f, 0.5f, 0xffff0000u},
                                                         {0.5f, 0.f, 0.5f, 0xffff0000u},
                                                         {0.f, 0.5f, 0.5f, 0xffff0000u},
                                                         {0.f, 0.5f, 0.5f, 0xffff0000u},
                                                         {0.5f, 0.f, 0.5f, 0xffff0000u},
                                                         {0.5f, 0.5f, 0.5f, 0xffff0000u}}});
            subQuad.elementSize = 1;
            subQuad.count = subQuad.bytes.size();
            wR4.record(3u, state(dh4, {subQuad}));
            clip2Fx.submit(wR4);
            const auto px4 = clip2Fx.pixels();
            pixel(px4, 10, 6, 0xffff0000u);
            pixel(px4, 1, 1, 0xff000000u);
            pixel(px4, 14, 14, 0xff000000u);
            dxmt9c_shader_release(ps);
            dxmt9c_shader_release(vs);
          }
          std::printf("PASS: direct-wire-r3-r4-r5-clip-planes-and-fvf-prog-vs\n");
        }
        {
          // A8 regression: WoW64 sub-rect surface lock/unlock must copy
          // lockFootprint(rowBytes, rows), never nativePitch across left>0.
          Fixture a8Fx;
          auto* s = dxmt9c_device_create_offscreen_surface(a8Fx.device, kSize, kSize, 21u, 2u,
                                                           nullptr, nullptr);
          check(s, "A8 offscreen surface");
          D9CLockedRect init{};
          check(dxmt9c_surface_lock_rect(s, &init, nullptr, 0u) == 0 && init.bits,
                "A8 initial lock");
          for (unsigned y = 0; y < kSize; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(static_cast<char*>(init.bits) +
                                                         static_cast<std::size_t>(y) * init.pitch);
            for (unsigned x = 0; x < kSize; ++x)
              row[x] = 0xff112233u;
          }
          check(dxmt9c_surface_unlock_rect(s) == 0, "A8 initial unlock");

          vm_address_t block = 0;
          constexpr vm_size_t kShadowSize = 65536u;
          check(vm_allocate(mach_task_self(), &block, kShadowSize, VM_FLAGS_ANYWHERE) == 0,
                "A8 vm_allocate");
          s->wow64Lock.shadow.ptr = reinterpret_cast<void*>(block);
          s->wow64Lock.shadow.size = kShadowSize;
          {
            d3d9::devicec::ScopedWow64ClientCall wow;
            D9CLockedRect lr{};
            D9CRect r{8, 0, 16, 16};
            check(dxmt9c_surface_lock_rect(s, &lr, &r, 0u) == 0, "A8 wow64 sub-rect lock");
            check(lr.bits == reinterpret_cast<void*>(block), "A8 used shadow");
            check(s->wow64Lock.rowBytes == 32u && s->wow64Lock.rows == 16u,
                  "A8 lockFootprint rowBytes=32 rows=16");
            for (unsigned y = 0; y < kSize; ++y) {
              auto* row = reinterpret_cast<std::uint32_t*>(static_cast<char*>(lr.bits) +
                                                           static_cast<std::size_t>(y) * lr.pitch);
              for (unsigned x = 0; x < 8u; ++x)
                row[x] = 0xffaabbccu;
            }
            check(dxmt9c_surface_unlock_rect(s) == 0, "A8 wow64 sub-rect unlock");
          }
          s->wow64Lock.shadow.ptr = nullptr;
          s->wow64Lock.shadow.size = 0u;
          vm_deallocate(mach_task_self(), block, kShadowSize);

          D9CLockedRect verifyLr{};
          check(dxmt9c_surface_lock_rect(s, &verifyLr, nullptr, 16u) == 0 && verifyLr.bits,
                "A8 verify lock");
          for (unsigned y = 0; y < kSize; ++y) {
            auto* row = reinterpret_cast<const std::uint32_t*>(
                static_cast<const char*>(verifyLr.bits) +
                static_cast<std::size_t>(y) * verifyLr.pitch);
            for (unsigned x = 0; x < 8u; ++x)
              check(row[x] == 0xff112233u, "A8 left preserved");
            for (unsigned x = 8u; x < kSize; ++x)
              check(row[x] == 0xffaabbccu, "A8 right updated");
          }
          check(dxmt9c_surface_unlock_rect(s) == 0, "A8 verify unlock");
          dxmt9c_surface_release(s);
          std::printf("PASS: direct-wire-a8-wow64-subrect-lock-footprint\n");
        }
        {
          // A11 regression: UpdateTexture copies only dirty rects, ignores
          // D3DLOCK_NO_DIRTY_UPDATE, and honors dxmt9c_texture_add_dirty_box.
          Fixture a11Fx;
          auto* sys = dxmt9c_device_create_texture_shared(a11Fx.device, kSize, kSize, 1u, 0u, 21u,
                                                          2u, nullptr, nullptr);
          auto* dst = dxmt9c_device_create_texture_shared(a11Fx.device, kSize, kSize, 1u, 1u, 21u,
                                                          0u, nullptr, nullptr);
          check(sys && dst, "A11 textures");
          auto* l0 = dxmt9c_texture_get_surface_level(dst, 0u, nullptr);
          check(l0, "A11 dst level 0");
          auto doUpdate = [&] {
            Wire w;
            const auto sh = w.handle(sys->wireIdentity);
            const auto dh = w.handle(dst->wireIdentity);
            w.record(D9C_COMMAND_RECORD_UPDATE_TEXTURE, D9CCommandChunkWireUpdateTexture{sh, dh});
            a11Fx.submit(w);
          };
          auto fillDst = [&](std::uint32_t argb) {
            Wire w;
            const auto dh = w.handle(l0->wireIdentity);
            w.record(D9C_COMMAND_RECORD_COLOR_FILL,
                     D9CCommandChunkWireColorFill{dh, argb, 0u, 0u, {}});
            a11Fx.submit(w);
          };
          auto readDstPx = [&](unsigned x, unsigned y) -> std::uint32_t {
            core::ReadbackPixels px;
            check(a11Fx.upper()->readbackSurface({.source = l0->obj->handle()}, px), "A11 rb");
            std::uint32_t v = 0u;
            std::memcpy(&v, px.bytes.data() + static_cast<std::size_t>(y) * px.pitch + x * 4u, 4u);
            return v;
          };
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(sys, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "A11 lock1");
          for (unsigned y = 0u; y < kSize; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(static_cast<char*>(lr.bits) +
                                                         static_cast<std::size_t>(y) * lr.pitch);
            for (unsigned x = 0u; x < kSize; ++x)
              row[x] = 0xffffffffu;
          }
          check(dxmt9c_texture_unlock_rect(sys, 0u) == 0, "A11 unlock1");
          doUpdate();
          fillDst(0xffff0000u);
          D9CRect rDirty{8, 8, 12, 12};
          check(dxmt9c_texture_lock_rect(sys, 0u, &lr, &rDirty, 0u) == 0 && lr.bits, "A11 lock2");
          for (unsigned y = 0u; y < 4u; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(static_cast<char*>(lr.bits) +
                                                         static_cast<std::size_t>(y) * lr.pitch);
            for (unsigned x = 0u; x < 4u; ++x)
              row[x] = 0xff00ff00u;
          }
          check(dxmt9c_texture_unlock_rect(sys, 0u) == 0, "A11 unlock2");
          doUpdate();
          check(readDstPx(0u, 0u) == 0xffff0000u, "A11 outside dirty preserved");
          check(readDstPx(8u, 8u) == 0xff00ff00u, "A11 inside dirty updated");

          D9CRect rNoDirty{0, 0, 4, 4};
          check(dxmt9c_texture_lock_rect(sys, 0u, &lr, &rNoDirty, 0x8000u) == 0 && lr.bits,
                "A11 NO_DIRTY_UPDATE lock");
          for (unsigned y = 0u; y < 4u; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(static_cast<char*>(lr.bits) +
                                                         static_cast<std::size_t>(y) * lr.pitch);
            for (unsigned x = 0u; x < 4u; ++x)
              row[x] = 0xff0000ffu;
          }
          check(dxmt9c_texture_unlock_rect(sys, 0u) == 0, "A11 NO_DIRTY_UPDATE unlock");
          doUpdate();
          check(readDstPx(0u, 0u) == 0xffff0000u, "A11 NO_DIRTY_UPDATE skipped");

          check(dxmt9c_texture_add_dirty_box(sys, 0u, 1u, 0u, 0u, 0u, 4u, 4u, 1u) == 0,
                "A11 AddDirtyBox");
          doUpdate();
          check(readDstPx(0u, 0u) == 0xff0000ffu, "A11 AddDirtyBox copied");
          dxmt9c_surface_release(l0);
          dxmt9c_texture_release(dst);
          dxmt9c_texture_release(sys);
          std::printf("PASS: direct-wire-a11-update-texture-dirty-regions\n");
        }
        {
          // A12 regression: D16_LOCKABLE and D32F_LOCKABLE GPU Clear -> LockRect
          // and CPU LockRect write -> GPU readback coherence.
          Fixture a12Fx;
          for (const std::uint32_t fmt : {70u, 82u}) {
            auto* ds = dxmt9c_device_create_depth_stencil(a12Fx.device, kSize, kSize, fmt, 0u, 0u,
                                                          0u, nullptr, nullptr);
            check(ds, "A12 lockable depth");
            Wire w;
            const auto rtH = w.handle(a12Fx.target->wireIdentity);
            const auto dsH = w.handle(ds->wireIdentity);
            w.record(28,
                     state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                section(8, D9CCommandChunkWireDepthStencilBinding{1, dsH}),
                                section(9, D9CViewport{0, 0, kSize, kSize, 0, 1})}));
            clear(w, 2u, 0u, 0.5f);
            a12Fx.submit(w);

            D9CLockedRect lr{};
            check(dxmt9c_surface_lock_rect(ds, &lr, nullptr, 0u) == 0 && lr.bits, "A12 lock");
            if (fmt == 70u) {
              std::uint16_t d = 0u;
              std::memcpy(&d, lr.bits, sizeof(d));
              check(d >= 0x7ff0u && d <= 0x8010u, "A12 D16_LOCKABLE Clear(0.5) readback");
              const std::uint16_t writeVal = 0x4000u;
              for (unsigned y = 0u; y < kSize; ++y) {
                auto* row = reinterpret_cast<std::uint16_t*>(
                    static_cast<char*>(lr.bits) + static_cast<std::size_t>(y) * lr.pitch);
                for (unsigned x = 0u; x < kSize; ++x)
                  row[x] = writeVal;
              }
            } else {
              float d = 0.0f;
              std::memcpy(&d, lr.bits, sizeof(d));
              check(d > 0.499f && d < 0.501f, "A12 D32F_LOCKABLE Clear(0.5) readback");
              const float writeVal = 0.25f;
              for (unsigned y = 0u; y < kSize; ++y) {
                auto* row = reinterpret_cast<float*>(static_cast<char*>(lr.bits) +
                                                     static_cast<std::size_t>(y) * lr.pitch);
                for (unsigned x = 0u; x < kSize; ++x)
                  row[x] = writeVal;
              }
            }
            check(dxmt9c_surface_unlock_rect(ds) == 0, "A12 unlock");

            // Draw at z=0.3 (should FAIL LESS depth test against CPU-written 0.25)
            // and z=0.1 (should PASS LESS depth test against 0.25).
            struct Pos4Col {
              float x, y, z, w;
              unsigned color;
            };
            Wire wd;
            const auto rtHd = wd.handle(a12Fx.target->wireIdentity);
            const auto dsHd = wd.handle(ds->wireIdentity);
            wd.record(28,
                      state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtHd, 0}),
                                 section(8, D9CCommandChunkWireDepthStencilBinding{1, dsHd}),
                                 section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                 arraySection(1,
                                              std::array<D9CCommandChunkWireRenderState, 4>{
                                                  {{7, 1u}, {14, 1u}, {23, 2u}, {137, 0u}}}),
                                 section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44u, kNull}),
                                 arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                     {{0, 1, kNull, 0}, {1, 1, kNull, 0}}})}));
            clear(wd, 1u, 0xff000000u);
            auto emitTriZ = [&](float z, unsigned col) {
              D9CCommandChunkWireDrawHeader dh{};
              dh.primitiveType = 4u;
              dh.primitiveCount = 1u;
              dh.stride = sizeof(Pos4Col);
              auto vs = arraySection(25, std::array<Pos4Col, 3>{{{-1.f, -1.f, z, 1.f, col},
                                                                 {33.f, -1.f, z, 1.f, col},
                                                                 {-1.f, 33.f, z, 1.f, col}}});
              vs.elementSize = 1;
              vs.count = vs.bytes.size();
              wd.record(3u, state(dh, {vs}));
            };
            emitTriZ(0.3f, 0xffff0000u);  // rejected by 0.25
            emitTriZ(0.1f, 0xff00ff00u);  // accepted against 0.25
            a12Fx.submit(wd);
            pixel(a12Fx.pixels(), 4, 4, 0xff00ff00u);

            D9CLockedRect lr2{};
            check(dxmt9c_surface_lock_rect(ds, &lr2, nullptr, 16u) == 0 && lr2.bits, "A12 lock2");
            if (fmt == 70u) {
              std::uint16_t d = 0u;
              std::memcpy(&d, lr2.bits, sizeof(d));
              check(d >= 0x1900u && d <= 0x1a00u, "A12 D16_LOCKABLE updated to ~0.1");
            } else {
              float d = 0.0f;
              std::memcpy(&d, lr2.bits, sizeof(d));
              check(d > 0.095f && d < 0.105f, "A12 D32F_LOCKABLE updated to ~0.1");
            }
            check(dxmt9c_surface_unlock_rect(ds) == 0, "A12 unlock2");
            dxmt9c_surface_release(ds);
          }
          std::printf("PASS: direct-wire-a12-lockable-depth-coherence\n");
        }
        {
          // A15 regression: ResetEx must preserve non-target Unix DirectEncodeState
          // (render states such as RS_TEXTURE_FACTOR) across reset.
          Fixture a15Fx;
          Wire wSet;
          wSet.record(
              28,
              state({}, {arraySection(1,
                                      std::array<D9CCommandChunkWireRenderState, 2>{
                                          {{60u, 0xff123456u}, {137u, 0u}}}),
                         arraySection(
                             13, std::array<D9CDrawPacketTextureStageState, 4>{
                                     {{0u, 1u, 2u}, {0u, 2u, 3u}, {0u, 4u, 2u}, {0u, 5u, 3u}}})}));
          a15Fx.submit(wSet);
          D9CPresentParams pp{};
          pp.backBufferWidth = kSize;
          pp.backBufferHeight = kSize;
          pp.backBufferFormat = 21u;
          pp.backBufferCount = 1u;
          pp.swapEffect = 1u;
          pp.windowed = 1u;
          pp.presentationInterval = 0x80000000u;
          check(dxmt9c_device_reset_ex(a15Fx.device, &pp, nullptr) == 0, "A15 ResetEx");
          struct Pos4Col {
            float x, y, z, w;
            unsigned color;
          };
          Wire wDraw;
          const auto rtH = wDraw.handle(a15Fx.target->wireIdentity);
          wDraw.record(28,
                       state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                  section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44u, kNull}),
                                  arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                      {{0, 1, kNull, 0}, {1, 1, kNull, 0}}})}));
          clear(wDraw, 1u, 0xff000000u);
          D9CCommandChunkWireDrawHeader dh{};
          dh.primitiveType = 4u;
          dh.primitiveCount = 1u;
          dh.stride = sizeof(Pos4Col);
          auto verts =
              arraySection(25, std::array<Pos4Col, 3>{{{-1.f, -1.f, 0.5f, 1.f, 0xffffffffu},
                                                       {33.f, -1.f, 0.5f, 1.f, 0xffffffffu},
                                                       {-1.f, 33.f, 0.5f, 1.f, 0xffffffffu}}});
          verts.elementSize = 1;
          verts.count = verts.bytes.size();
          wDraw.record(3u, state(dh, {verts}));
          a15Fx.submit(wDraw);
          pixel(a15Fx.pixels(), 4, 4, 0xff123456u);
          std::printf("PASS: direct-wire-a15-reset-ex-preserves-unix-state\n");
        }
        {
          // R6 regression: auto float mode clamps rsq(0), log(0), and nrm(0)
          // to finite values so rsq(0)*0+0.5, log(0)*0+0.5, nrm(0)+0.5 == 0x80808080.
          Fixture r6Fx;
          const std::array<unsigned, 32> psAlu{
              0xffff0200u, 0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl v0
              0x05000051u, 0xa00f0000u, 0x00000000u, 0x3f000000u,  // def c0 = (0, 0.5, 0, 0)
              0x00000000u, 0x00000000u, 0x02000007u, 0x80010000u, 0xa0000000u,  // rsq r0.x, c0.x
              0x0200000fu, 0x80020000u, 0xa0000000u,                            // log r0.y, c0.x
              0x03000005u, 0x80030000u, 0x80e40000u, 0xa0000000u,  // mul r0.xy, r0, c0.x
              0x03000002u, 0x80030000u, 0x80e40000u, 0xa0550000u,  // add r0.xy, r0, c0.y
              0x02000024u, 0x800f0001u, 0xa0000000u,               // nrm r1, c0.xxxx
              0x03000002u, 0x800c0000u, 0x80e40001u, 0xa0550000u,  // add r0.zw, r1, c0.y
              0x0000ffffu};
          // Replace trailing end with mov oC0, r0; end.
          std::vector<unsigned> psCode(psAlu.begin(), psAlu.end() - 1);
          psCode.insert(psCode.end(), {0x02000001u, 0x800f0800u, 0x80e40000u, 0x0000ffffu});
          auto* ps = dxmt9c_device_create_pixel_shader(r6Fx.device, psCode.data(), nullptr);
          check(ps, "R6 shader");
          Wire w;
          const auto rtH = w.handle(r6Fx.target->wireIdentity);
          const auto psH = w.handle(ps->wireIdentity);
          w.record(28,
                   state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                              section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                              arraySection(
                                  1, std::array<D9CCommandChunkWireRenderState, 1>{{{137u, 0u}}}),
                              section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44u, kNull}),
                              arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                  {{0, 1, kNull, 0}, {1, 1, psH, 0}}})}));
          clear(w, 1u, 0xff000000u);
          struct Pos4Col {
            float x, y, z, w;
            unsigned color;
          };
          D9CCommandChunkWireDrawHeader dh{};
          dh.primitiveType = 4u;
          dh.primitiveCount = 1u;
          dh.stride = sizeof(Pos4Col);
          auto verts =
              arraySection(25, std::array<Pos4Col, 3>{{{-1.f, -1.f, 0.5f, 1.f, 0xffffffffu},
                                                       {33.f, -1.f, 0.5f, 1.f, 0xffffffffu},
                                                       {-1.f, 33.f, 0.5f, 1.f, 0xffffffffu}}});
          verts.elementSize = 1;
          verts.count = verts.bytes.size();
          w.record(3u, state(dh, {verts}));
          r6Fx.submit(w);
          pixel(r6Fx.pixels(), 4, 4, 0x80808080u);
          dxmt9c_shader_release(ps);
          std::printf("PASS: direct-wire-r6-auto-float-finite-rsq-log-nrm\n");
        }
        {
          // R7 regression: ps_1_1 `tex` respects D3DTTFF_PROJECTED and separates
          // StageAirCacheKey when toggled between 0 and 0x103.
          Fixture r7Fx;
          auto* tex = dxmt9c_device_create_texture_shared(r7Fx.device, 2u, 1u, 1u, 0u, 21u, 1u,
                                                          nullptr, nullptr);
          check(tex, "R7 texture");
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(tex, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "R7 lock");
          auto* p = static_cast<std::uint32_t*>(lr.bits);
          p[0] = 0xffff0000u;
          p[1] = 0xff00ff00u;
          check(dxmt9c_texture_unlock_rect(tex, 0u) == 0, "R7 unlock");
          const std::array<unsigned, 7> ps11{0xffff0101u, 0x01000042u, 0xb00f0000u, 0x02000001u,
                                             0x800f0000u, 0xb0e40000u, 0x0000ffffu};
          auto* ps = dxmt9c_device_create_pixel_shader(r7Fx.device, ps11.data(), nullptr);
          check(ps, "R7 ps_1_1");
          struct PosTex3 {
            float x, y, z, u, v, w;
          };
          const std::array<float, 16> ident{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
          D9CMatrix mIdent{};
          std::memcpy(mIdent.m, ident.data(), sizeof(ident));
          for (const std::uint32_t flags : {0u, 0x103u}) {
            Wire w;
            const auto rtH = w.handle(r7Fx.target->wireIdentity);
            const auto txH = w.handle(tex->wireIdentity);
            const auto psH = w.handle(ps->wireIdentity);
            w.record(
                28,
                state(
                    {},
                    {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                     section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                     arraySection(1,
                                  std::array<D9CCommandChunkWireRenderState, 3>{
                                      {{22u, 1u}, {7u, 0u}, {137u, 0u}}}),
                     arraySection(
                         15,
                         std::array<D9CDrawPacketTransform, 3>{
                             {{256u, 0u, mIdent}, {2u, 0u, mIdent}, {3u, 0u, mIdent}}}),
                     arraySection(
                         13,
                         std::array<D9CDrawPacketTextureStageState, 4>{
                             {{0u, 1u, 2u}, {0u, 2u, 2u}, {0u, 11u, 0u}, {0u, 24u, flags}}}),
                     arraySection(
                         2, std::array<D9CCommandChunkWireTextureBinding, 1>{{{0u, 1u, txH, 0u}}}),
                     section(5, D9CCommandChunkWireVertexInput{1, 0, 0x102u | (1u << 16u), kNull}),
                     arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                         {{0, 1, kNull, 0}, {1, 1, psH, 0}}})}));
            clear(w, 1u, 0xff000000u);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            dh.stride = sizeof(PosTex3);
            auto verts =
                arraySection(25, std::array<PosTex3, 3>{{{-1.f, -1.f, 0.5f, 0.75f, 0.25f, 3.0f},
                                                         {3.f, -1.f, 0.5f, 0.75f, 0.25f, 3.0f},
                                                         {-1.f, 3.f, 0.5f, 0.75f, 0.25f, 3.0f}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
            r7Fx.submit(w);
            pixel(r7Fx.pixels(), 4, 4, flags ? 0xffff0000u : 0xff00ff00u);
          }
          dxmt9c_shader_release(ps);
          dxmt9c_texture_release(tex);
          std::printf("PASS: direct-wire-r7-ps11-projected-tex-and-cache-key\n");
        }
        {
          // R8 regression: FFP POINTSCALE multiplies size by viewport height.
          auto fb = [](float v) {
            std::uint32_t u = 0u;
            std::memcpy(&u, &v, sizeof(u));
            return u;
          };
          const std::array<float, 16> ident{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
          D9CMatrix mIdent{};
          std::memcpy(mIdent.m, ident.data(), sizeof(ident));
          struct PosCol3 {
            float x, y, z;
            unsigned color;
          };
          for (const std::uint32_t vpH : {16u, 8u}) {
            Fixture r8Fx;
            Wire w;
            const auto rtH = w.handle(r8Fx.target->wireIdentity);
            w.record(
                28,
                state({},
                      {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                       section(9, D9CViewport{0, 0, kSize, vpH, 0, 1}),
                       arraySection(15,
                                    std::array<D9CDrawPacketTransform, 3>{
                                        {{256u, 0u, mIdent}, {2u, 0u, mIdent}, {3u, 0u, mIdent}}}),
                       arraySection(
                           1, std::array<D9CCommandChunkWireRenderState, 10>{{{7u, 0u},
                                                                              {22u, 1u},
                                                                              {137u, 0u},
                                                                              {154u, fb(0.5f)},
                                                                              {155u, fb(0.0f)},
                                                                              {157u, 1u},
                                                                              {158u, fb(1.0f)},
                                                                              {159u, 0u},
                                                                              {160u, 0u},
                                                                              {166u, fb(64.0f)}}}),
                       section(5, D9CCommandChunkWireVertexInput{1, 0, 0x42u, kNull}),
                       arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                           {{0, 1, kNull, 0}, {1, 1, kNull, 0}}})}));
            clear(w, 1u, 0xff000000u);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 1u;
            dh.primitiveCount = 1u;
            dh.stride = sizeof(PosCol3);
            auto verts = arraySection(
                25, std::array<PosCol3, 1>{
                        {{-1.0f / float(kSize), 1.0f / float(vpH), 0.5f, 0xffffffffu}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
            r8Fx.submit(w);
            const auto px = r8Fx.pixels();
            unsigned covered = 0u;
            for (unsigned y = 0u; y < kSize; ++y) {
              for (unsigned x = 0u; x < kSize; ++x) {
                std::uint32_t c = 0u;
                std::memcpy(&c, px.data() + static_cast<std::size_t>(y) * kSize * 4u + x * 4u, 4u);
                if ((c & 0xffffffu) != 0u) ++covered;
              }
            }
            const unsigned expected = (vpH == 16u ? 64u : 16u);
            if (covered != expected) {
              std::fprintf(stderr, "R8 vpH=%u covered=%u expected=%u\n", vpH, covered, expected);
            }
            check(covered == expected, "R8 POINTSCALE viewport height coverage");
          }
          std::printf("PASS: direct-wire-r8-pointscale-viewport-height\n");
        }
        {
          // R9 regression: XYZRHW, COUNT1, and 2D+COUNT2 row4 bypass translation;
          // 2D+COUNT2 row3 translates.
          Fixture r9Fx;
          auto* tex = dxmt9c_device_create_texture_shared(r9Fx.device, 2u, 1u, 1u, 0u, 21u, 1u,
                                                          nullptr, nullptr);
          check(tex, "R9 texture");
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(tex, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "R9 lock");
          auto* p = static_cast<std::uint32_t*>(lr.bits);
          p[0] = 0xffff0000u;
          p[1] = 0xff00ff00u;
          check(dxmt9c_texture_unlock_rect(tex, 0u) == 0, "R9 unlock");
          const std::array<float, 16> ident{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
          D9CMatrix mIdent{};
          std::memcpy(mIdent.m, ident.data(), sizeof(ident));
          for (int k = 0; k < 4; ++k) {
            // 0: XYZ+COUNT2+row4 (unshifted red)
            // 1: XYZ+COUNT1+row3 (unshifted red)
            // 2: XYZRHW+COUNT2+row3 (unshifted red)
            // 3: XYZ+COUNT2+row3 (shifted green)
            const bool pre = (k == 2);
            const std::uint32_t flags = (k == 1) ? 1u : 2u;
            D9CMatrix mTex = mIdent;
            if (k == 0)
              mTex.m[12] = 0.5f;
            else
              mTex.m[8] = 0.5f;
            Wire w;
            const auto rtH = w.handle(r9Fx.target->wireIdentity);
            const auto txH = w.handle(tex->wireIdentity);
            w.record(
                28,
                state(
                    {},
                    {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                     section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                     arraySection(1,
                                  std::array<D9CCommandChunkWireRenderState, 3>{
                                      {{22u, 1u}, {7u, 0u}, {137u, 0u}}}),
                     arraySection(
                         15, std::array<D9CDrawPacketTransform, 4>{{{256u, 0u, mIdent},
                                                                    {2u, 0u, mIdent},
                                                                    {3u, 0u, mIdent},
                                                                    {16u, 0u, mTex}}}),
                     arraySection(
                         13,
                         std::array<D9CDrawPacketTextureStageState, 4>{
                             {{0u, 1u, 2u}, {0u, 2u, 2u}, {0u, 11u, 0u}, {0u, 24u, flags}}}),
                     arraySection(
                         2, std::array<D9CCommandChunkWireTextureBinding, 1>{{{0u, 1u, txH, 0u}}}),
                     section(5, D9CCommandChunkWireVertexInput{1, 0, pre ? 0x104u : 0x102u, kNull}),
                     arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                         {{0, 1, kNull, 0}, {1, 1, kNull, 0}}})}));
            clear(w, 1u, 0xff000000u);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            if (pre) {
              struct PreV {
                float x, y, z, rhw, u, v;
              };
              dh.stride = sizeof(PreV);
              auto verts =
                  arraySection(25, std::array<PreV, 3>{{{-1.f, -1.f, 0.5f, 1.f, 0.25f, 0.25f},
                                                        {33.f, -1.f, 0.5f, 1.f, 0.25f, 0.25f},
                                                        {-1.f, 33.f, 0.5f, 1.f, 0.25f, 0.25f}}});
              verts.elementSize = 1;
              verts.count = verts.bytes.size();
              w.record(3u, state(dh, {verts}));
            } else {
              struct XyzV {
                float x, y, z, u, v;
              };
              dh.stride = sizeof(XyzV);
              auto verts = arraySection(25, std::array<XyzV, 3>{{{-1.f, -1.f, 0.5f, 0.25f, 0.25f},
                                                                 {3.f, -1.f, 0.5f, 0.25f, 0.25f},
                                                                 {-1.f, 3.f, 0.5f, 0.25f, 0.25f}}});
              verts.elementSize = 1;
              verts.count = verts.bytes.size();
              w.record(3u, state(dh, {verts}));
            }
            r9Fx.submit(w);
            pixel(r9Fx.pixels(), 4, 4, k == 3 ? 0xff00ff00u : 0xffff0000u);
          }
          dxmt9c_texture_release(tex);
          std::printf("PASS: direct-wire-r9-tex-transform-conditions\n");
        }
        {
          // R10 regression: DOTPRODUCT3 color op replicates dot result into alpha.
          Fixture r10Fx;
          struct Pos4Col {
            float x, y, z, w;
            unsigned color;
          };
          Wire w;
          const auto rtH = w.handle(r10Fx.target->wireIdentity);
          w.record(
              28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                             section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                             arraySection(1,
                                          std::array<D9CCommandChunkWireRenderState, 2>{
                                              {{60u, 0xff8080ffu}, {137u, 0u}}}),
                             arraySection(
                                 13, std::array<D9CDrawPacketTextureStageState, 5>{{{0u, 1u, 24u},
                                                                                    {0u, 2u, 0u},
                                                                                    {0u, 3u, 3u},
                                                                                    {0u, 4u, 2u},
                                                                                    {0u, 5u, 0u}}}),
                             section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44u, kNull}),
                             arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, kNull, 0}, {1, 1, kNull, 0}}})}));
          clear(w, 1u, 0xff000000u);
          D9CCommandChunkWireDrawHeader dh{};
          dh.primitiveType = 4u;
          dh.primitiveCount = 1u;
          dh.stride = sizeof(Pos4Col);
          auto verts =
              arraySection(25, std::array<Pos4Col, 3>{{{-1.f, -1.f, 0.5f, 1.f, 0x208080c0u},
                                                       {33.f, -1.f, 0.5f, 1.f, 0x208080c0u},
                                                       {-1.f, 33.f, 0.5f, 1.f, 0x208080c0u}}});
          verts.elementSize = 1;
          verts.count = verts.bytes.size();
          w.record(3u, state(dh, {verts}));
          r10Fx.submit(w);
          const auto px = r10Fx.pixels();
          std::uint32_t outCol = 0u;
          std::memcpy(&outCol, px.data() + (4u * kSize + 4u) * 4u, 4u);
          const unsigned a = (outCol >> 24) & 0xffu;
          const unsigned r = (outCol >> 16) & 0xffu;
          check(a == r && a >= 0x7eu && a <= 0x84u, "R10 DOTPRODUCT3 replicates dot to alpha");
          std::printf("PASS: direct-wire-r10-dot3-alpha-replication\n");
        }
        {
          // C13 / C21 regression: read activeSeq BEFORE currentRetireWatermark()
          // so the observed watermark is guaranteed >= seen, and always join on exit.
          dxmt9::ResidencySetTracker tracker;
          std::atomic<bool> stop{false};
          std::atomic<std::uint64_t> activeSeq{0u};
          std::thread submitter([&] {
            for (std::uint64_t seq = 1u; seq <= 20000u; ++seq) {
              tracker.noteRecordingStarted();
              activeSeq.store(seq, std::memory_order_release);
              tracker.noteSubmittedSeq(seq);
              tracker.noteRecordingEnded();
            }
            stop.store(true, std::memory_order_release);
          });
          struct ThreadJoinGuard {
            std::thread& t;
            ~ThreadJoinGuard() {
              if (t.joinable()) t.join();
            }
          } joinGuard{submitter};
          while (!stop.load(std::memory_order_acquire)) {
            const std::uint64_t seen = activeSeq.load(std::memory_order_acquire);
            const std::uint64_t wm = tracker.currentRetireWatermarkForTest();
            if (seen > 0u) {
              check(wm >= seen, "C13 residency retire watermark never lags in-flight seq");
            }
          }
          submitter.join();
          check(tracker.currentRetireWatermarkForTest() == 20000u, "C13 final watermark");
          std::printf("PASS: direct-wire-c13-residency-watermark-order\n");
        }
        {
          // C17 / A19 regression: back-to-back async UpdateTexture without draining
          // between #1 and #2 must snapshot dirty regions in record order so #2 lands.
          Fixture c17Fx;
          auto* sys = dxmt9c_device_create_texture_shared(c17Fx.device, kSize, kSize, 1u, 0u, 21u,
                                                          2u, nullptr, nullptr);
          auto* dst = dxmt9c_device_create_texture_shared(c17Fx.device, kSize, kSize, 1u, 1u, 21u,
                                                          0u, nullptr, nullptr);
          check(sys && dst, "C17 textures");
          auto* l0 = dxmt9c_texture_get_surface_level(dst, 0u, nullptr);
          check(l0, "C17 dst level 0");
          auto writeAll = [&](std::uint32_t col, std::uint32_t flags) {
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(sys, 0u, &lr, nullptr, flags) == 0 && lr.bits,
                  "C17 lock");
            for (unsigned y = 0u; y < kSize; ++y) {
              auto* row = reinterpret_cast<std::uint32_t*>(static_cast<char*>(lr.bits) +
                                                           static_cast<std::size_t>(y) * lr.pitch);
              for (unsigned x = 0u; x < kSize; ++x)
                row[x] = col;
            }
            check(dxmt9c_texture_unlock_rect(sys, 0u) == 0, "C17 unlock");
          };
          auto queueUpdate = [&] {
            Wire w;
            const auto sh = w.handle(sys->wireIdentity);
            const auto dh = w.handle(dst->wireIdentity);
            w.record(D9C_COMMAND_RECORD_UPDATE_TEXTURE, D9CCommandChunkWireUpdateTexture{sh, dh});
            c17Fx.commitAsync(w);
          };
          auto readDst0 = [&]() -> std::uint32_t {
            core::ReadbackPixels px;
            check(c17Fx.upper()->readbackSurface({.source = l0->obj->handle()}, px), "C17 rb");
            std::uint32_t v = 0u;
            std::memcpy(&v, px.bytes.data(), 4u);
            return v;
          };
          for (unsigned iter = 0u; iter < 50u; ++iter) {
            writeAll(0xffff0000u, 0u);
            queueUpdate();
            writeAll(0xff00ff00u, 0u);
            queueUpdate();
            check(d3d9::drainDirectQueue(c17Fx.device, "c17-lock-drain"), "C17 drain 1");
            check(readDst0() == 0xff00ff00u, "C17 back-to-back LockRect UpdateTexture preserved");

            writeAll(0xffff0000u, 0x8000u);
            check(dxmt9c_texture_add_dirty_box(sys, 0u, 1u, 0u, 0u, 0u, kSize, kSize, 1u) == 0,
                  "C17 addDirty 1");
            queueUpdate();
            writeAll(0xff0000ffu, 0x8000u);
            check(dxmt9c_texture_add_dirty_box(sys, 0u, 1u, 0u, 0u, 0u, kSize, kSize, 1u) == 0,
                  "C17 addDirty 2");
            queueUpdate();
            check(d3d9::drainDirectQueue(c17Fx.device, "c17-dirty-drain"), "C17 drain 2");
            check(readDst0() == 0xff0000ffu,
                  "C17 back-to-back AddDirtyBox UpdateTexture preserved");
          }
          dxmt9c_surface_release(l0);
          dxmt9c_texture_release(dst);
          dxmt9c_texture_release(sys);
          std::printf("PASS: direct-wire-c17-a19-ordered-update-texture-snapshots\n");
        }
        {
          // A20 regression: volume partial dirty box updates slice 2 (front=2, back=3).
          Fixture a20Fx;
          auto* sys = dxmt9c_device_create_volume_texture_shared(a20Fx.device, 4u, 4u, 4u, 1u, 0u,
                                                                 21u, 2u, nullptr, nullptr);
          auto* dst = dxmt9c_device_create_volume_texture_shared(a20Fx.device, 4u, 4u, 4u, 1u, 0u,
                                                                 21u, 1u, nullptr, nullptr);
          check(sys && dst, "A20 volumes");
          auto updateVol = [&] {
            Wire w;
            const auto sh = w.handle(sys->wireIdentity);
            const auto dh = w.handle(dst->wireIdentity);
            w.record(D9C_COMMAND_RECORD_UPDATE_TEXTURE, D9CCommandChunkWireUpdateTexture{sh, dh});
            a20Fx.submit(w);
          };
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(sys, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "A20 lock1");
          for (unsigned z = 0u; z < 4u; ++z) {
            for (unsigned y = 0u; y < 4u; ++y) {
              auto* row = reinterpret_cast<std::uint32_t*>(
                  static_cast<char*>(lr.bits) + static_cast<std::size_t>(z * 4u + y) * lr.pitch);
              for (unsigned x = 0u; x < 4u; ++x)
                row[x] = 0xffff0000u;
            }
          }
          check(dxmt9c_texture_unlock_rect(sys, 0u) == 0, "A20 unlock1");
          updateVol();
          check(dxmt9c_texture_lock_rect(sys, 0u, &lr, nullptr, 0x8000u) == 0 && lr.bits,
                "A20 lock2");
          for (unsigned y = 0u; y < 4u; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(
                static_cast<char*>(lr.bits) + static_cast<std::size_t>(2u * 4u + y) * lr.pitch);
            for (unsigned x = 0u; x < 4u; ++x)
              row[x] = 0xff00ff00u;
          }
          check(dxmt9c_texture_unlock_rect(sys, 0u) == 0, "A20 unlock2");
          check(dxmt9c_texture_add_dirty_subresource_box(sys, 0u, 0u, 1u, 0u, 0u, 2u, 4u, 4u, 3u) ==
                    0,
                "A20 dirty slice 2");
          updateVol();
          std::vector<std::uint8_t> rb(4u * 4u * 4u * 4u, 0u);
          check(a20Fx.upper()->readbackManagedTextureLevel(dst->obj->handle(), 0u, 4u, 4u, 4u, 16u,
                                                           64u, rb),
                "A20 readback");
          std::uint32_t s0 = 0u, s2 = 0u;
          std::memcpy(&s0, rb.data(), 4u);
          std::memcpy(&s2, rb.data() + 2u * 64u, 4u);
          check(s0 == 0xffff0000u && s2 == 0xff00ff00u, "A20 slice 2 updated and slice 0 intact");
          dxmt9c_texture_release(dst);
          dxmt9c_texture_release(sys);
          std::printf("PASS: direct-wire-a20-volume-dirty-slice\n");
        }
        {
          // A21 regression: GetRenderTargetData marks the owning SYSTEMMEM texture dirty
          // so a subsequent UpdateTexture copies the new readback pixels.
          Fixture a21Fx;
          auto* rtTex = dxmt9c_device_create_texture_shared(a21Fx.device, kSize, kSize, 1u, 1u, 21u,
                                                            0u, nullptr, nullptr);
          auto* sysTex = dxmt9c_device_create_texture_shared(a21Fx.device, kSize, kSize, 1u, 0u,
                                                             21u, 2u, nullptr, nullptr);
          auto* dstTex = dxmt9c_device_create_texture_shared(a21Fx.device, kSize, kSize, 1u, 1u,
                                                             21u, 0u, nullptr, nullptr);
          check(rtTex && sysTex && dstTex, "A21 textures");
          auto* rtSurf = dxmt9c_texture_get_surface_level(rtTex, 0u, nullptr);
          auto* sysSurf = dxmt9c_texture_get_surface_level(sysTex, 0u, nullptr);
          auto* dstSurf = dxmt9c_texture_get_surface_level(dstTex, 0u, nullptr);
          check(rtSurf && sysSurf && dstSurf, "A21 surfaces");
          auto roundTrip = [&](std::uint32_t col) {
            {
              Wire w;
              const auto rh = w.handle(rtSurf->wireIdentity);
              w.record(D9C_COMMAND_RECORD_COLOR_FILL,
                       D9CCommandChunkWireColorFill{rh, col, 0u, 0u, {}});
              a21Fx.submit(w);
            }
            {
              Wire w;
              const auto rh = w.handle(rtSurf->wireIdentity);
              const auto sh = w.handle(sysSurf->wireIdentity);
              w.record(D9C_COMMAND_RECORD_READBACK, D9CCommandChunkWireReadback{rh, sh});
              a21Fx.submit(w);
            }
            {
              Wire w;
              const auto sh = w.handle(sysTex->wireIdentity);
              const auto dh = w.handle(dstTex->wireIdentity);
              w.record(D9C_COMMAND_RECORD_UPDATE_TEXTURE, D9CCommandChunkWireUpdateTexture{sh, dh});
              a21Fx.submit(w);
            }
            core::ReadbackPixels px;
            check(a21Fx.upper()->readbackSurface({.source = dstSurf->obj->handle()}, px), "A21 rb");
            std::uint32_t v = 0u;
            std::memcpy(&v, px.bytes.data(), 4u);
            check(v == col, "A21 GetRenderTargetData -> UpdateTexture color match");
          };
          roundTrip(0xff112233u);
          roundTrip(0xff445566u);
          dxmt9c_surface_release(dstSurf);
          dxmt9c_surface_release(sysSurf);
          dxmt9c_surface_release(rtSurf);
          dxmt9c_texture_release(dstTex);
          dxmt9c_texture_release(sysTex);
          dxmt9c_texture_release(rtTex);
          std::printf("PASS: direct-wire-a21-grtd-marks-dirty\n");
        }
        {
          // A22 regression: P8 SYSTEMMEM second LockRect marks dirty for UpdateTexture.
          Fixture a22Fx;
          auto* sys = dxmt9c_device_create_texture_shared(a22Fx.device, 4u, 4u, 1u, 0u, 41u, 2u,
                                                          nullptr, nullptr);
          auto* dst = dxmt9c_device_create_texture_shared(a22Fx.device, 4u, 4u, 1u, 0u, 41u, 1u,
                                                          nullptr, nullptr);
          check(sys && dst, "A22 P8 textures");
          std::array<std::uint32_t, 256> pal{};
          pal[1] = 0xff202020u;
          pal[2] = 0xff808080u;
          check(dxmt9c_texture_set_palette(sys, pal.data(), 256u) == 0, "A22 sys pal");
          check(dxmt9c_texture_set_palette(dst, pal.data(), 256u) == 0, "A22 dst pal");
          auto writeAndUpdate = [&](std::uint8_t idx) {
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(sys, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "A22 lock");
            for (unsigned y = 0u; y < 4u; ++y) {
              std::memset(static_cast<char*>(lr.bits) + static_cast<std::size_t>(y) * lr.pitch, idx,
                          4u);
            }
            check(dxmt9c_texture_unlock_rect(sys, 0u) == 0, "A22 unlock");
            Wire w;
            const auto sh = w.handle(sys->wireIdentity);
            const auto dh = w.handle(dst->wireIdentity);
            w.record(D9C_COMMAND_RECORD_UPDATE_TEXTURE, D9CCommandChunkWireUpdateTexture{sh, dh});
            a22Fx.submit(w);
          };
          writeAndUpdate(1u);
          writeAndUpdate(2u);
          std::vector<std::uint8_t> rb(4u * 4u * 4u, 0u);
          check(a22Fx.upper()->readbackManagedTextureLevel(dst->obj->handle(), 0u, 4u, 4u, 1u, 16u,
                                                           64u, rb),
                "A22 rb");
          std::uint32_t px0 = 0u;
          std::memcpy(&px0, rb.data(), 4u);
          check(px0 == 0xff808080u, "A22 second P8 UpdateTexture updated GPU backing");
          dxmt9c_texture_release(dst);
          dxmt9c_texture_release(sys);
          std::printf("PASS: direct-wire-a22-p8-second-update-texture\n");
        }
        {
          // A23 provider check: dxmt9c_buffer_read_subrange returns pre-existing
          // bytes from outside an active partial Lock on MANAGED, DEFAULT, and
          // SYSTEMMEM buffers.
          Fixture a23Fx;
          constexpr std::uint32_t kBufSize = 1024u * 1024u;
          constexpr std::uint32_t kProbeOff = 512u * 1024u;
          for (const std::uint32_t pool : {1u, 0u, 2u}) {
            auto* vb = dxmt9c_device_create_vertex_buffer_shared(a23Fx.device, kBufSize, 0u, 0u,
                                                                 pool, nullptr, nullptr);
            check(vb, "A23 vb");
            void* ptr = nullptr;
            check(dxmt9c_buffer_lock(vb, 0u, kBufSize, &ptr, 0u) == 0 && ptr, "A23 init lock");
            std::memset(ptr, 0x11, kBufSize);
            std::memset(static_cast<std::uint8_t*>(ptr) + kProbeOff, 0x5a, 64u);
            check(dxmt9c_buffer_unlock(vb) == 0, "A23 init unlock");
            if (pool == 1u) {
              // Ensure the MANAGED buffer is marked GPU-used so partial Lock enters
              // the partial-patch path when active.
              Wire w;
              const auto vbh = w.handle(vb->wireIdentity);
              const auto rth = w.handle(a23Fx.target->wireIdentity);
              w.record(28,
                       state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rth, 0}),
                                  section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x4u, kNull}),
                                  arraySection(3, std::array<D9CCommandChunkWireStreamBinding, 1>{
                                                      {{0u, 1u, vbh, 0u, 16u, 0u, 0u}}})}));
              clear(w, 1u, 0xff000000u);
              a23Fx.commitAsync(w);
            }
            void* partial = nullptr;
            check(dxmt9c_buffer_lock(vb, 0u, 64u, &partial, 0u) == 0 && partial,
                  "A23 partial lock");
            std::array<std::uint8_t, 64> out{};
            check(dxmt9c_buffer_read_subrange(vb, kProbeOff, out.size(), out.data()) == 0,
                  "A23 read_subrange");
            for (const auto b : out) {
              check(b == 0x5au, "A23 read_subrange returned expected sentinel");
            }
            check(dxmt9c_buffer_unlock(vb) == 0, "A23 partial unlock");
            if (pool == 1u) {
              check(d3d9::drainDirectQueue(a23Fx.device, "a23-drain"), "A23 drain");
            }
            dxmt9c_buffer_release(vb);
          }
          std::printf("PASS: direct-wire-a23-buffer-read-subrange\n");
        }
        {
          // A24 regression: explicit GenerateMipSubLevels followed by draw must close the
          // compute encoder opened by drainPendingInitializerOpsInline() before opening render.
          Fixture a24Fx;
          auto* tex = dxmt9c_device_create_texture_shared(a24Fx.device, 8u, 8u, 0u, 0x400u, 21u, 1u,
                                                          nullptr, nullptr);
          check(tex, "A24 autogen tex");
          D9CLockedRect lr{};
          check(dxmt9c_texture_lock_rect(tex, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "A24 lock");
          for (unsigned y = 0u; y < 8u; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(static_cast<char*>(lr.bits) +
                                                         static_cast<std::size_t>(y) * lr.pitch);
            for (unsigned x = 0u; x < 8u; ++x)
              row[x] = 0xff00cc44u;
          }
          check(dxmt9c_texture_unlock_rect(tex, 0u) == 0, "A24 unlock");
          check(dxmt9c_texture_generate_mip_sublevels(tex) == 0, "A24 GenerateMipSubLevels");
          struct PosRhwUv {
            float x, y, z, rhw, u, v;
          };
          Wire w;
          const auto rtH = w.handle(a24Fx.target->wireIdentity);
          const auto txH = w.handle(tex->wireIdentity);
          w.record(
              28,
              state({},
                    {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                     section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                     arraySection(
                         1, std::array<D9CCommandChunkWireRenderState, 2>{{{22u, 1u}, {137u, 0u}}}),
                     arraySection(13,
                                  std::array<D9CDrawPacketTextureStageState, 3>{
                                      {{0u, 1u, 2u}, {0u, 2u, 2u}, {0u, 11u, 0u}}}),
                     arraySection(
                         2, std::array<D9CCommandChunkWireTextureBinding, 1>{{{0u, 1u, txH, 0u}}}),
                     section(5, D9CCommandChunkWireVertexInput{1, 0, 0x104u, kNull}),
                     arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                         {{0, 1, kNull, 0}, {1, 1, kNull, 0}}})}));
          clear(w, 1u, 0xff000000u);
          D9CCommandChunkWireDrawHeader dh{};
          dh.primitiveType = 4u;
          dh.primitiveCount = 1u;
          dh.stride = sizeof(PosRhwUv);
          auto verts =
              arraySection(25, std::array<PosRhwUv, 3>{{{0.f, 0.f, 0.5f, 1.f, 0.5f, 0.5f},
                                                        {32.f, 0.f, 0.5f, 1.f, 0.5f, 0.5f},
                                                        {0.f, 32.f, 0.5f, 1.f, 0.5f, 0.5f}}});
          verts.elementSize = 1;
          verts.count = verts.bytes.size();
          w.record(3u, state(dh, {verts}));
          a24Fx.submit(w);
          pixel(a24Fx.pixels(), 4, 4, 0xff00cc44u);
          dxmt9c_texture_release(tex);
          std::printf("PASS: direct-wire-a24-autogen-mips-before-draw\n");
        }
        {
          // R11 / R12 / R13 / R14 regression:
          //  - R11: PSO memo distinguishes D3DTTFF_PROJECTED with programmable VS + PS.
          //  - R12: COUNT4 preserves .w varying on both AIR and MSL backends.
          //  - R13: Programmable VS divides by .w regardless of COUNT3 vs COUNT4.
          //  - R14: texreg2ar skips stage projection; texbem projects base before bump delta.
          Fixture pFx;
          auto* tex4 = dxmt9c_device_create_texture_shared(pFx.device, 4u, 4u, 1u, 0u, 21u, 1u,
                                                           nullptr, nullptr);
          auto* col1 = dxmt9c_device_create_texture_shared(pFx.device, 1u, 1u, 1u, 0u, 21u, 1u,
                                                           nullptr, nullptr);
          check(tex4 && col1, "R11-R14 textures");
          {
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(tex4, 0u, &lr, nullptr, 0u) == 0 && lr.bits,
                  "R11-R14 lock tex4");
            for (unsigned y = 0u; y < 4u; ++y) {
              auto* row = reinterpret_cast<std::uint32_t*>(static_cast<char*>(lr.bits) +
                                                           static_cast<std::size_t>(y) * lr.pitch);
              for (unsigned x = 0u; x < 4u; ++x)
                row[x] = 0xff000000u | ((x * 0x40u) << 16u) | ((y * 0x40u) << 8u);
            }
            check(dxmt9c_texture_unlock_rect(tex4, 0u) == 0, "R11-R14 unlock tex4");
            check(dxmt9c_texture_lock_rect(col1, 0u, &lr, nullptr, 0u) == 0 && lr.bits,
                  "R11-R14 lock col1");
            *static_cast<std::uint32_t*>(lr.bits) = 0x60a00000u;  // a=.376, r=.627, g=0, b=0
            check(dxmt9c_texture_unlock_rect(col1, 0u) == 0, "R11-R14 unlock col1");
          }
          // vs_1_1: dcl_position v0; dcl_texcoord0 v1; dcl_texcoord1 v2;
          //         mov oPos, v0; mov oT0, v1; mov oT1, v2; end
          const std::array<unsigned, 20> vs11{0xfffe0101u, 0x0200001fu, 0x80000000u, 0x900f0000u,
                                              0x0200001fu, 0x80000005u, 0x900f0001u, 0x0200001fu,
                                              0x80010005u, 0x900f0002u, 0x02000001u, 0xc00f0000u,
                                              0x90e40000u, 0x02000001u, 0xe00f0000u, 0x90e40001u,
                                              0x02000001u, 0xe00f0001u, 0x90e40002u, 0x0000ffffu};
          auto* vs = dxmt9c_device_create_vertex_shader(pFx.device, vs11.data(), nullptr);
          // ps_1_1 tex t1; mov r0, t1; end
          const std::array<unsigned, 7> psTex{0xffff0101u, 0x01000042u, 0xb00f0001u, 0x02000001u,
                                              0x800f0000u, 0xb0e40001u, 0x0000ffffu};
          // ps_1_1 tex t0; texreg2ar t1, t0; mov r0, t1; end
          const std::array<unsigned, 10> psReg2ar{
              0xffff0101u, 0x01000042u, 0xb00f0000u, 0x02000045u, 0xb00f0001u,
              0xb0e40000u, 0x02000001u, 0x800f0000u, 0xb0e40001u, 0x0000ffffu};
          // ps_1_1 tex t0; texbem t1, t0; mov r0, t1; end
          const std::array<unsigned, 10> psBem{0xffff0101u, 0x01000042u, 0xb00f0000u, 0x02000043u,
                                               0xb00f0001u, 0xb0e40000u, 0x02000001u, 0x800f0000u,
                                               0xb0e40001u, 0x0000ffffu};
          auto* ps1 = dxmt9c_device_create_pixel_shader(pFx.device, psTex.data(), nullptr);
          auto* ps2 = dxmt9c_device_create_pixel_shader(pFx.device, psReg2ar.data(), nullptr);
          auto* ps3 = dxmt9c_device_create_pixel_shader(pFx.device, psBem.data(), nullptr);
          check(vs && ps1 && ps2 && ps3, "R11-R14 shaders");
          struct PosTc4 {
            float x, y, z, u0, v0, u, v, s, w;
          };
          auto drawProj = [&](const char* label, D9CShader* useVs, D9CShader* usePs,
                              std::uint32_t tf, float u, float v, float s, float q, float bump,
                              std::uint32_t wantRgb) {
            const std::uint32_t bumpBits = std::bit_cast<std::uint32_t>(bump);
            Wire w;
            const auto rtH = w.handle(pFx.target->wireIdentity);
            const auto cH = w.handle(col1->wireIdentity);
            const auto tH = w.handle(tex4->wireIdentity);
            const auto vsH = useVs ? w.handle(useVs->wireIdentity) : kNull;
            const auto psH = w.handle(usePs->wireIdentity);
            const std::array<float, 16> ident{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            D9CMatrix mIdent{};
            std::memcpy(mIdent.m, ident.data(), sizeof(ident));
            w.record(
                28,
                state(
                    {},
                    {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                     section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                     arraySection(1,
                                  std::array<D9CCommandChunkWireRenderState, 3>{
                                      {{22u, 1u}, {7u, 0u}, {137u, 0u}}}),
                     arraySection(
                         15, std::array<D9CDrawPacketTransform, 5>{{{256u, 0u, mIdent},
                                                                    {2u, 0u, mIdent},
                                                                    {3u, 0u, mIdent},
                                                                    {16u, 0u, mIdent},
                                                                    {17u, 0u, mIdent}}}),
                     arraySection(
                         13, std::array<D9CDrawPacketTextureStageState, 8>{{{0u, 11u, 0u},
                                                                            {0u, 24u, 0u},
                                                                            {1u, 11u, 1u},
                                                                            {1u, 24u, tf},
                                                                            {1u, 7u, bumpBits},
                                                                            {1u, 8u, 0u},
                                                                            {1u, 9u, 0u},
                                                                            {1u, 10u, bumpBits}}}),
                     arraySection(2,
                                  std::array<D9CCommandChunkWireTextureBinding, 2>{
                                      {{0u, 1u, cH, 0u}, {1u, 1u, tH, 0u}}}),
                     arraySection(14, std::array<D9CDrawPacketSamplerState, 10>{{{0u, 1u, 3u},
                                                                                 {0u, 2u, 3u},
                                                                                 {0u, 5u, 1u},
                                                                                 {0u, 6u, 1u},
                                                                                 {0u, 7u, 0u},
                                                                                 {1u, 1u, 3u},
                                                                                 {1u, 2u, 3u},
                                                                                 {1u, 5u, 1u},
                                                                                 {1u, 6u, 1u},
                                                                                 {1u, 7u, 0u}}}),
                     section(5, D9CCommandChunkWireVertexInput{1, 0, 0x202u | (2u << 18u), kNull}),
                     arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                         {{0, 1, vsH, 0}, {1, 1, psH, 0}}})}));
            clear(w, 1u, 0xff102030u);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            dh.stride = sizeof(PosTc4);
            auto verts = arraySection(
                25, std::array<PosTc4, 3>{{{-1.f, -1.f, 0.5f, 0.5f, 0.5f, u, v, s, q},
                                           {3.f, -1.f, 0.5f, 0.5f, 0.5f, u, v, s, q},
                                           {-1.f, 3.f, 0.5f, 0.5f, 0.5f, u, v, s, q}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
            pFx.submit(w);
            const auto px = pFx.pixels();
            std::uint32_t got = 0u;
            std::memcpy(&got, px.data() + (8u * kSize + 8u) * 4u, 4u);
            if ((got & 0xffffffu) != wantRgb) {
              std::fprintf(stderr, "R11-R14 %s got=0x%06x want=0x%06x\n", label, got & 0xffffffu,
                           wantRgb);
              check(false, "R11-R14 ps_1_1 projection pixel mismatch");
            }
          };
          // R11 + R12: COUNT4 with programmable VS toggled 0 -> 0x104 -> 0
          drawProj("vs-count4-off-q1", vs, ps1, 0u, 1.3f, 0.9f, 2.f, 1.f, 0.f, 0xc0c000u);
          drawProj("vs-count4-proj-q1", vs, ps1, 0x104u, 1.3f, 0.9f, 2.f, 1.f, 0.f, 0xc0c000u);
          drawProj("vs-count4-proj-q2", vs, ps1, 0x104u, 1.3f, 0.9f, 2.f, 2.f, 0.f, 0x804000u);
          drawProj("vs-count4-off-q2", vs, ps1, 0u, 1.3f, 0.9f, 2.f, 2.f, 0.f, 0xc0c000u);
          // R12 with FFP VS: COUNT4 q=2
          drawProj("ffp-count4-proj-q2", nullptr, ps1, 0x104u, 1.3f, 0.9f, 2.f, 2.f, 0.f,
                   0x804000u);
          // R13: programmable VS with COUNT3|PROJECTED divides by .w (q), NOT .z (s)
          drawProj("vs-count3-proj-q1", vs, ps1, 0x103u, 1.3f, 0.9f, 2.f, 1.f, 0.f, 0xc0c000u);
          drawProj("vs-count3-proj-q4", vs, ps1, 0x103u, 1.3f, 0.9f, 2.f, 4.f, 0.f, 0x400000u);
          // R14: texreg2ar ignores stage projection; texbem projects base before bump delta
          drawProj("vs-texreg2ar-proj", vs, ps2, 0x103u, 0.1f, 0.1f, 0.0f, 2.f, 0.f, 0x408000u);
          drawProj("vs-texbem-proj", vs, ps3, 0x103u, 0.3f, 0.3f, 0.0f, 2.f, 0.5f, 0x400000u);
          drawProj("ffp-texbem-proj", nullptr, ps3, 0x103u, 0.3f, 0.3f, 2.f, 1.f, 0.5f, 0x400000u);
          dxmt9c_shader_release(ps3);
          dxmt9c_shader_release(ps2);
          dxmt9c_shader_release(ps1);
          dxmt9c_shader_release(vs);
          dxmt9c_texture_release(col1);
          dxmt9c_texture_release(tex4);
          std::printf("PASS: direct-wire-r11-r14-ps1-projection\n");
        }
        {
          // C18 regression: doorbell thread flushing a large MANAGED buffer patch
          // must serialize with the encode worker so the following draw chunk in
          // SharedCommandRing never observes stale vertex data.
          Fixture c18Fx;
          constexpr std::uint32_t kHeadBytes = 80u;
          constexpr std::uint32_t kTailBytes = 1024u * 1024u;
          constexpr std::uint32_t kTotalBytes = kHeadBytes + kTailBytes;
          auto* vb = dxmt9c_device_create_vertex_buffer_shared(c18Fx.device, kTotalBytes, 0u, 0u,
                                                               1u /*MANAGED*/, nullptr, nullptr);
          check(vb, "C18 MANAGED VB");
          auto writeHead = [&](std::uint32_t argb) {
            void* p = nullptr;
            check(dxmt9c_buffer_lock(vb, 0u, kHeadBytes, &p, 0u) == 0 && p, "C18 lock head");
            const auto verts = Fixture::vertices(argb);
            std::memcpy(p, verts.data(), 3u * sizeof(Vertex));
            check(dxmt9c_buffer_unlock(vb) == 0, "C18 unlock head");
          };
          auto writeTail = [&](std::uint8_t val) {
            void* p = nullptr;
            check(dxmt9c_buffer_lock(vb, kHeadBytes, kTailBytes, &p, 0u) == 0 && p,
                  "C18 lock tail");
            std::memset(p, val, kTailBytes);
            check(dxmt9c_buffer_unlock(vb) == 0, "C18 unlock tail");
          };
          auto emitDraw = [&](Wire& w) {
            bind(w, c18Fx);
            clear(w, 1u, 0xff000000u);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            const auto vbh = w.handle(vb->wireIdentity);
            w.record(1u, state(dh, {section(3, D9CCommandChunkWireStreamBinding{
                                                   0u, 1u, vbh, 0u, sizeof(Vertex), 1u, 0u})}));
          };
          {
            void* p = nullptr;
            check(dxmt9c_buffer_lock(vb, 0u, kTotalBytes, &p, 0u) == 0 && p, "C18 init lock");
            std::memset(p, 0, kTotalBytes);
            const auto verts = Fixture::vertices(0xff0000ffu);
            std::memcpy(p, verts.data(), 3u * sizeof(Vertex));
            check(dxmt9c_buffer_unlock(vb) == 0, "C18 init unlock");
            Wire wInit;
            emitDraw(wInit);
            c18Fx.submit(wInit);
          }
          check(c18Fx.device->sharedCommandRing && c18Fx.device->sharedCommandRing->header &&
                    c18Fx.device->sharedCommandRing->data,
                "C18 shared ring present");
          auto& ring = *c18Fx.device->sharedCommandRing;
          auto* hdr = ring.header;
          for (unsigned i = 0u; i < 100u; ++i) {
            const std::uint32_t want = (i & 1u) ? 0xff00ff00u : 0xffff0000u;
            writeHead(want);
            writeTail(static_cast<std::uint8_t>(i + 1u));
            Wire w;
            emitDraw(w);
            const auto blob = w.blob();
            const std::uint64_t seq = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) + 1u;
            const std::uint32_t slotIdx = static_cast<std::uint32_t>((seq - 1u) % ring.slotCount);
            check(blob.size() <= ring.slotCapacity, "C18 blob fits slot");
            std::memcpy(ring.data + static_cast<std::size_t>(slotIdx) * ring.slotCapacity,
                        blob.data(), blob.size());
            auto& meta = hdr->slots[slotIdx];
            meta.byteSize = static_cast<std::uint32_t>(blob.size());
            meta.recordCount = static_cast<std::uint32_t>(w.records.size());
            meta.handleCount = static_cast<std::uint32_t>(w.handles.size());
            meta.seqToken = seq;
            meta.flags = 0u;
            meta.producerIdentity = {};
            __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&hdr->producerSeq, seq, __ATOMIC_SEQ_CST);
            check(dxmt9c_device_ring_doorbell(c18Fx.device,
                                              D9C_SHARED_COMMAND_RING_DOORBELL_WAKE) == 0,
                  "C18 wake doorbell");
            check(d3d9::waitForSharedCommandRingIngested(c18Fx.device) == 0, "C18 ring ingest");
            check(d3d9::drainDirectQueue(c18Fx.device, "C18-drain"), "C18 drain");
            c18Fx.upper()->flush();
            const auto px = c18Fx.pixels();
            std::uint32_t got = 0u;
            std::memcpy(&got, px.data() + (8u * kSize + 8u) * 4u, 4u);
            if (got != want) {
              std::fprintf(stderr, "C18 iter=%u got=0x%08x want=0x%08x\n", i, got, want);
              check(false, "C18 draw observed stale MANAGED vertex data");
            }
          }
          dxmt9c_buffer_release(vb);
          std::printf("PASS: direct-wire-c18-managed-patch-doorbell-race\n");
        }
        {
          // A25 regression: DEFAULT offscreen plain ColorFill followed directly by
          // LockRect sees the filled color (PE side also flushes recorder before lock).
          Fixture a25Fx;
          auto* off = dxmt9c_device_create_offscreen_surface(a25Fx.device, kSize, kSize, 21u, 0u,
                                                             nullptr, nullptr);
          check(off && off->obj->desc().lockable, "A25 offscreen plain surface");
          D9CLockedRect lr{};
          check(dxmt9c_surface_lock_rect(off, &lr, nullptr, 0u) == 0 && lr.bits, "A25 lock init");
          for (unsigned y = 0u; y < kSize; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(static_cast<char*>(lr.bits) +
                                                         static_cast<std::size_t>(y) * lr.pitch);
            for (unsigned x = 0u; x < kSize; ++x)
              row[x] = 0xff111111u;
          }
          check(dxmt9c_surface_unlock_rect(off) == 0, "A25 unlock init");
          Wire w;
          const auto oh = w.handle(off->wireIdentity);
          w.record(D9C_COMMAND_RECORD_COLOR_FILL,
                   D9CCommandChunkWireColorFill{oh, 0xff222222u, 0u, 0u, {}});
          a25Fx.commitAsync(w);
          check(dxmt9c_surface_lock_rect(off, &lr, nullptr, 0x10u) == 0 && lr.bits,
                "A25 lock readback");
          std::uint32_t got = 0u;
          std::memcpy(&got, lr.bits, 4u);
          check(dxmt9c_surface_unlock_rect(off) == 0, "A25 unlock readback");
          check(got == 0xff222222u, "A25 DEFAULT offscreen ColorFill visible on LockRect");
          dxmt9c_surface_release(off);
          std::printf("PASS: direct-wire-a25-default-offscreen-plain-colorfill-lock\n");
        }
        {
          // A26 regression: D3D9 Clear honors D3DRS_SCISSORTESTENABLE (Wine visual.c:1323-1375).
          constexpr std::uint32_t kClearSize = 64u;
          Fixture a26Fx;
          auto* rt = dxmt9c_device_create_render_target(a26Fx.device, kClearSize, kClearSize, 21u,
                                                        0u, 0u, 1u, nullptr, nullptr);
          auto* ds = dxmt9c_device_create_depth_stencil(a26Fx.device, kClearSize, kClearSize, 75u,
                                                        0u, 0u, 0u, nullptr, nullptr);
          check(rt && ds, "A26 surfaces");
          auto readPx = [&](std::uint32_t x, std::uint32_t y) {
            core::ReadbackPixels rb{};
            check(a26Fx.upper()->readbackSurface({.source = rt->obj->handle()}, rb), "A26 rb");
            std::uint32_t col = 0u;
            std::memcpy(&col, rb.bytes.data() + static_cast<std::size_t>(y) * rb.pitch + x * 4u,
                        4u);
            return col;
          };
          {
            Wire w;
            const auto rtH = w.handle(rt->wireIdentity);
            const auto dsH = w.handle(ds->wireIdentity);
            w.record(28,
                     state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                section(8, D9CCommandChunkWireDepthStencilBinding{1, dsH}),
                                section(9, D9CViewport{0, 0, kClearSize, kClearSize, 0, 1}),
                                arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 4>{
                                                 {{22, 1}, {137, 0}, {7, 0}, {174, 0}}}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull})}));
            clear(w, 1u | 2u, 0xffffffffu, 1.0f, 0u);
            w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                    section(10, D9CRect{16, 16, 48, 48})}));
            clear(w, 1u, 0xff00ff00u);
            a26Fx.submit(w);
            check(readPx(8u, 8u) == 0xffffffffu, "A26(a) top-left outside scissor stays white");
            check(readPx(56u, 56u) == 0xffffffffu,
                  "A26(a) bottom-right outside scissor stays white");
            check(readPx(24u, 24u) == 0xff00ff00u, "A26(a) inside scissor cleared green");
          }
          {
            Wire w;
            const auto rtH = w.handle(rt->wireIdentity);
            w.record(28,
                     state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                section(9, D9CViewport{0, 0, kClearSize, kClearSize, 0, 1}),
                                section(1, D9CCommandChunkWireRenderState{174, 1}),
                                section(10, D9CRect{16, 16, 48, 48})}));
            std::vector<std::byte> cRed;
            append(cRed, D9CCommandChunkWireClear{1u, 0xffff0000u, 1.0f, 0u, 1u,
                                                  sizeof(D9CCommandChunkWireClear)});
            append(cRed, D9CRect{0, 0, 32, 32});
            w.record(20u, cRed);
            a26Fx.submit(w);
            check(readPx(24u, 24u) == 0xffff0000u, "A26(b) rect∩scissor cleared red");
            check(readPx(40u, 40u) == 0xff00ff00u, "A26(b) outside rect stays green");
            check(readPx(8u, 8u) == 0xffffffffu, "A26(b) outside scissor stays white");
          }
          {
            Wire w;
            const auto rtH = w.handle(rt->wireIdentity);
            const auto dsH = w.handle(ds->wireIdentity);
            w.record(28,
                     state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                                section(8, D9CCommandChunkWireDepthStencilBinding{1, dsH}),
                                section(9, D9CViewport{0, 0, kClearSize, kClearSize, 0, 1}),
                                arraySection(1,
                                             std::array<D9CCommandChunkWireRenderState, 4>{
                                                 {{22, 1}, {137, 0}, {7, 0}, {174, 0}}}),
                                arraySection(4,
                                             std::array<D9CCommandChunkWireShaderBinding, 2>{
                                                 {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                                section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull})}));
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            dh.stride = sizeof(Vertex);
            auto verts =
                arraySection(25, std::array<Vertex, 3>{{{-1.f, -1.f, 0.5f, 1.f, 0xff0000ffu},
                                                        {129.f, -1.f, 0.5f, 1.f, 0xff0000ffu},
                                                        {-1.f, 129.f, 0.5f, 1.f, 0xff0000ffu}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
            w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{174, 1}),
                                    section(10, D9CRect{16, 16, 48, 48})}));
            clear(w, 1u | 2u, 0xffffff00u, 0.5f, 0u);
            a26Fx.submit(w);
            check(readPx(8u, 8u) == 0xff0000ffu, "A26(c) prior draw outside scissor preserved");
            check(readPx(32u, 32u) == 0xffffff00u, "A26(c) inside scissor cleared yellow");
          }
          dxmt9c_surface_release(ds);
          dxmt9c_surface_release(rt);
          std::printf("PASS: direct-wire-a26-clear-respects-scissor\n");
        }
        {
          // R15 regression: deferred sampler-state-only dirty bit must survive
          // a subsequent SetTexture on the same slot before a sampling PS draws.
          Fixture r15Fx;
          auto makeTex2x1 = [&](std::uint32_t left, std::uint32_t right) {
            auto* t = dxmt9c_device_create_texture_shared(r15Fx.device, 2u, 1u, 1u, 0u, 21u, 1u,
                                                          nullptr, nullptr);
            check(t, "R15 2x1 tex");
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(t, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "R15 lock");
            auto* p = static_cast<std::uint32_t*>(lr.bits);
            p[0] = left;
            p[1] = right;
            check(dxmt9c_texture_unlock_rect(t, 0u) == 0, "R15 unlock");
            return t;
          };
          auto* texA = makeTex2x1(0xffff0000u, 0xff0000ffu);
          auto* texB = makeTex2x1(0xffff0000u, 0xff0000ffu);
          // ps_2_0: def c0, 0, 1, 0, 1; mov oC0, c0; end (does NOT sample slot 0)
          const std::array<unsigned, 11> psSolidFull{
              0xffff0200u, 0x05000051u, 0xa00f0000u, 0x00000000u, 0x3f800000u, 0x00000000u,
              0x3f800000u, 0x02000001u, 0x800f0800u, 0xa0e40000u, 0x0000ffffu};
          const std::array<unsigned, 15> psTex0Code{
              0xffff0200u, 0x0200001fu, 0x80000000u, 0xb0030000u, 0x0200001fu,
              0x90000000u, 0xa00f0800u, 0x03000042u, 0x800f0000u, 0xb0e40000u,
              0xa0e40800u, 0x02000001u, 0x800f0800u, 0x80e40000u, 0x0000ffffu};
          auto* psSolid =
              dxmt9c_device_create_pixel_shader(r15Fx.device, psSolidFull.data(), nullptr);
          auto* psTex = dxmt9c_device_create_pixel_shader(r15Fx.device, psTex0Code.data(), nullptr);
          check(psSolid && psTex, "R15 shaders");
          struct VtxUv {
            float x, y, z, rhw;
            unsigned color;
            float u, v;
          };
          auto drawQuad = [&](Wire& w) {
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            dh.stride = sizeof(VtxUv);
            auto verts = arraySection(
                25, std::array<VtxUv, 3>{{{-1.f, -1.f, .5f, 1.f, 0xffffffffu, 0.5f, 0.5f},
                                          {33.f, -1.f, .5f, 1.f, 0xffffffffu, 0.5f, 0.5f},
                                          {-1.f, 33.f, .5f, 1.f, 0xffffffffu, 0.5f, 0.5f}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
          };
          auto runCase = [&](const char* label, std::uint32_t initFilter,
                             std::uint32_t deferredFilter, bool wantBlended) {
            Wire w;
            const auto rtH = w.handle(r15Fx.target->wireIdentity);
            const auto tAH = w.handle(texA->wireIdentity);
            const auto psTexH = w.handle(psTex->wireIdentity);
            w.record(
                28,
                state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                           section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                           arraySection(1,
                                        std::array<D9CCommandChunkWireRenderState, 4>{
                                            {{22, 1}, {137, 0}, {7, 0}, {174, 0}}}),
                           section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144u, kNull}),
                           section(2, D9CCommandChunkWireTextureBinding{0, 1, tAH, 0}),
                           arraySection(
                               14, std::array<D9CDrawPacketSamplerState, 5>{{{0u, 1u, 3u},
                                                                             {0u, 2u, 3u},
                                                                             {0u, 5u, initFilter},
                                                                             {0u, 6u, initFilter},
                                                                             {0u, 7u, 0u}}}),
                           arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{
                                               {{0, 1, kNull, 0}, {1, 1, psTexH, 0}}})}));
            drawQuad(w);
            // Switch to non-sampling PS and change slot 0 filter (deferred).
            const auto psSolH = w.handle(psSolid->wireIdentity);
            w.record(28, state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, psSolH, 0}),
                                    arraySection(14, std::array<D9CDrawPacketSamplerState, 2>{
                                                         {{0u, 5u, deferredFilter},
                                                          {0u, 6u, deferredFilter}}})}));
            drawQuad(w);
            // Bind new texture on slot 0 (dirtying incomingSampDirty) + switch back to psTex.
            const auto tBH = w.handle(texB->wireIdentity);
            const auto psTexH2 = w.handle(psTex->wireIdentity);
            w.record(28,
                     state({}, {section(2, D9CCommandChunkWireTextureBinding{0, 1, tBH, 0}),
                                section(4, D9CCommandChunkWireShaderBinding{1, 1, psTexH2, 0})}));
            drawQuad(w);
            r15Fx.submit(w);
            const auto px = r15Fx.pixels();
            std::uint32_t got = 0u;
            std::memcpy(&got, px.data() + (8u * kSize + 8u) * 4u, 4u);
            const unsigned r = (got >> 16) & 0xffu;
            const unsigned b = got & 0xffu;
            const bool isBlended = (r > 64u && r < 192u && b > 64u && b < 192u);
            if (isBlended != wantBlended) {
              std::fprintf(stderr, "R15 %s got=0x%08x wantBlended=%d\n", label, got,
                           wantBlended ? 1 : 0);
              check(false, "R15 deferred sampler state lost after SetTexture");
            }
          };
          runCase("point-to-linear", 1u, 2u, true);
          runCase("linear-to-point", 2u, 1u, false);
          dxmt9c_shader_release(psTex);
          dxmt9c_shader_release(psSolid);
          dxmt9c_texture_release(texB);
          dxmt9c_texture_release(texA);
          std::printf("PASS: direct-wire-r15-deferred-sampler-preserved-after-set-texture\n");
        }
        {
          // R16 regression: INTZ must expose a stencil aspect backed by
          // Depth32Float_Stencil8 and pass DXMT9_CERTIFY_TBDR=strict.
          constexpr unsigned kFmtIntz = 0x5a544e49u;  // 'INTZ'
          Fixture r16Fx;
          auto* intzTex = dxmt9c_device_create_texture_shared(r16Fx.device, kSize, kSize, 1u, 2u,
                                                              kFmtIntz, 0u, nullptr, nullptr);
          check(intzTex, "R16 INTZ texture");
          auto* intzDs = dxmt9c_texture_get_surface_level(intzTex, 0u, nullptr);
          check(intzDs, "R16 INTZ level-0 surface");
          Wire w;
          const auto rtH = w.handle(r16Fx.target->wireIdentity);
          const auto dsH = w.handle(intzDs->wireIdentity);
          w.record(
              28,
              state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                         section(8, D9CCommandChunkWireDepthStencilBinding{1, dsH}),
                         section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
                         arraySection(1,
                                      std::array<D9CCommandChunkWireRenderState, 9>{{{22, 1},
                                                                                     {137, 0},
                                                                                     {7, 1},
                                                                                     {14, 1},
                                                                                     {174, 0},
                                                                                     {52, 1},
                                                                                     {56, 3},
                                                                                     {58, 0xffu},
                                                                                     {59, 0xffu}}}),
                         arraySection(4,
                                      std::array<D9CCommandChunkWireShaderBinding, 2>{
                                          {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                         section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull})}));
          clear(w, 1u | 2u | 4u, 0xff000000u, 1.0f, 5u);
          w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{57, 5u})}));
          draw(w, r16Fx, 3u, 0xff00ff00u);
          w.record(28, state({}, {section(1, D9CCommandChunkWireRenderState{57, 6u})}));
          draw(w, r16Fx, 3u, 0xffff0000u);
          r16Fx.submit(w);
          pixel(r16Fx.pixels(), 8u, 8u, 0xff00ff00u);
          dxmt9c_surface_release(intzDs);
          dxmt9c_texture_release(intzTex);
          std::printf("PASS: direct-wire-r16-intz-stencil-and-strict-tbdr\n");
        }
        {
          // C19 + C11 regression: fail-stop recovery resets unixEndGen and clears
          // shared query slots so reused Event (including uningested ring END) and
          // Occlusion (including admitted END) queries re-anchor cleanly at gen=1.
          Fixture c19Fx;
          auto* qEv = dxmt9c_device_create_query(c19Fx.device, 8u /*EVENT*/, nullptr, nullptr);
          auto* qOc = dxmt9c_device_create_query(c19Fx.device, 9u /*OCCLUSION*/, nullptr, nullptr);
          check(qEv && qOc && c19Fx.device->sharedQueryTable, "C19 queries");
          const auto evSlot = dxmt9c_query_get_shared_slot(qEv);
          const auto ocSlot = dxmt9c_query_get_shared_slot(qOc);
          check(evSlot < D9CSharedQueryTableStorage::kSlotCount &&
                    ocSlot < D9CSharedQueryTableStorage::kSlotCount,
                "C19 shared slots");
          // First issue Event and Occlusion BEGIN+END normally (gen=1).
          Wire w1;
          const auto qEvH = w1.handle(qEv->wireIdentity);
          w1.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qEvH, 1u});
          const auto qOcHBegin = w1.handle(qOc->wireIdentity);
          w1.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qOcHBegin, 2u});
          const auto qOcHEnd = w1.handle(qOc->wireIdentity);
          w1.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qOcHEnd, 1u});
          c19Fx.submit(w1);
          check(qEv->unixEndGen == 1u && qOc->unixEndGen == 1u, "C19 pre-fail-stop gen=1");
          // Enter fail-stop and recover via Reset, simulating dropped ring END + admitted Occl.
          auto& dq = *c19Fx.upper()->directEncodeQueue();
          dq.enterFailStop();
          D9CPresentParams pp{};
          pp.backBufferWidth = kSize;
          pp.backBufferHeight = kSize;
          pp.backBufferFormat = 21u;
          pp.windowed = 1u;
          pp.backBufferCount = 1u;
          pp.swapEffect = 1u;
          check(dxmt9c_device_reset(c19Fx.device, &pp) == 0, "C19 fail-stop reset");
          check(qEv->unixEndGen == 0u && qOc->unixEndGen == 0u,
                "C19 reset re-anchors unixEndGen to 0");
          check(__atomic_load_n(&c19Fx.device->sharedQueryTable->slots[evSlot].readyGen,
                                __ATOMIC_ACQUIRE) == 0u &&
                    __atomic_load_n(&c19Fx.device->sharedQueryTable->slots[ocSlot].readyGen,
                                    __ATOMIC_ACQUIRE) == 0u,
                "C19 reset clears shared query slots");
          Wire w2;
          const auto qEvH2 = w2.handle(qEv->wireIdentity);
          w2.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qEvH2, 1u});
          const auto qOcH2Begin = w2.handle(qOc->wireIdentity);
          w2.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qOcH2Begin, 2u});
          const auto qOcH2End = w2.handle(qOc->wireIdentity);
          w2.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qOcH2End, 1u});
          c19Fx.submit(w2);
          check(qEv->unixEndGen == 1u && qOc->unixEndGen == 1u, "C19 post-reset gen=1");
          check(__atomic_load_n(&c19Fx.device->sharedQueryTable->slots[evSlot].readyGen,
                                __ATOMIC_ACQUIRE) == 1u &&
                    __atomic_load_n(&c19Fx.device->sharedQueryTable->slots[ocSlot].readyGen,
                                    __ATOMIC_ACQUIRE) == 1u,
                "C19 post-reset readyGen=1 matches PE gen=1");
          std::uint32_t evVal = 0u, ocVal = 0u;
          check(dxmt9c_query_get_data_wait_hint(qEv, &evVal, sizeof(evVal), 1u, nullptr, nullptr,
                                                nullptr) == 0,
                "C19 Event S_OK");
          check(dxmt9c_query_get_data_wait_hint(qOc, &ocVal, sizeof(ocVal), 1u, nullptr, nullptr,
                                                nullptr) == 0,
                "C19 Occlusion S_OK");
          // Normal (non-fail-stop) Reset also bumps deviceEpoch, so it must re-anchor too.
          check(dxmt9c_device_reset(c19Fx.device, &pp) == 0, "C19 normal reset");
          check(qEv->unixEndGen == 0u && qOc->unixEndGen == 0u,
                "C19 normal reset re-anchors unixEndGen to 0");
          check(__atomic_load_n(&c19Fx.device->sharedQueryTable->slots[evSlot].readyGen,
                                __ATOMIC_ACQUIRE) == 0u &&
                    __atomic_load_n(&c19Fx.device->sharedQueryTable->slots[ocSlot].readyGen,
                                    __ATOMIC_ACQUIRE) == 0u,
                "C19 normal reset clears shared query slots");
          Wire w3;
          const auto qEvH3 = w3.handle(qEv->wireIdentity);
          w3.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qEvH3, 1u});
          const auto qOcH3Begin = w3.handle(qOc->wireIdentity);
          w3.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qOcH3Begin, 2u});
          const auto qOcH3End = w3.handle(qOc->wireIdentity);
          w3.record(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{qOcH3End, 1u});
          c19Fx.submit(w3);
          check(qEv->unixEndGen == 1u && qOc->unixEndGen == 1u, "C19 post-normal-reset gen=1");
          check(__atomic_load_n(&c19Fx.device->sharedQueryTable->slots[evSlot].readyGen,
                                __ATOMIC_ACQUIRE) == 1u &&
                    __atomic_load_n(&c19Fx.device->sharedQueryTable->slots[ocSlot].readyGen,
                                    __ATOMIC_ACQUIRE) == 1u,
                "C19 post-normal-reset readyGen=1");
          dxmt9c_query_release(qOc);
          dxmt9c_query_release(qEv);
          std::printf("PASS: direct-wire-c19-query-recovery-epoch-reset\n");
        }
        {
          // C20 regression: syncPresentOrdinalFloor wakes present-ordinal waiters
          // across fail-stop recovery without stranding any waiter.
          Fixture c20Fx;
          auto& q = c20Fx.upper()->queue();
          for (unsigned iter = 0u; iter < 20u; ++iter) {
            const std::uint64_t targetOrd = static_cast<std::uint64_t>((iter + 1u) * 10u);
            q.directEncodeQueue().enterFailStop();
            check(q.recoverDirectEncodeQueueFromFailStop(nullptr, nullptr), "C20 recover");
            std::atomic<unsigned> finished{0u};
            std::vector<std::thread> waiters;
            waiters.reserve(4u);
            for (unsigned t = 0u; t < 4u; ++t) {
              waiters.emplace_back([&q, targetOrd, &finished]() {
                q.waitPresentOrdinalBoundary(targetOrd, 0u, 1u, true);
                finished.fetch_add(1u, std::memory_order_release);
              });
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            const unsigned earlyDone = finished.load(std::memory_order_acquire);
            q.syncPresentOrdinalFloor(targetOrd);
            for (auto& th : waiters)
              th.join();
            check(earlyDone == 0u, "C20 waiters stay blocked until floor sync");
            check(finished.load(std::memory_order_acquire) == 4u, "C20 all waiters woke");
          }
          std::printf("PASS: direct-wire-c20-sync-present-ordinal-floor-wakes-waiters\n");
        }
        {
          // C9 + C12 regression: post-recovery orphan blit waits remain intact
          // (no early return from stale/unmatched completeOrphanBlit counts).
          Fixture c9Fx;
          auto& q = c9Fx.upper()->queue();
          q.directEncodeQueue().enterFailStop();
          check(q.recoverDirectEncodeQueueFromFailStop(nullptr, nullptr), "C9 recover");
          q.noteOrphanBlitSubmitted();
          std::atomic<bool> waiterDone{false};
          std::thread waiter([&q, &waiterDone]() {
            (void)q.drainDirectEncodeQueue();
            waiterDone.store(true, std::memory_order_release);
          });
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
          const bool stayedBlocked = !waiterDone.load(std::memory_order_acquire);
          q.completeOrphanBlit(true);
          waiter.join();
          check(stayedBlocked, "C9 drainDirectEncodeQueue blocks while new orphan blit is active");
          check(waiterDone.load(std::memory_order_acquire),
                "C9 drainDirectEncodeQueue returns once orphan blit completes");
          std::printf("PASS: direct-wire-c9-c12-orphan-blit-recovery\n");
        }
        {
          // C24 regression: fail-stop recovery CPU-applies both deferredManagedPatchFlushes
          // and queued DirectBufferPatchTask entries instead of dropping writes.
          Fixture c24Fx;
          constexpr std::uint32_t kBufSize = 256u;
          auto* vb = dxmt9c_device_create_vertex_buffer_shared(c24Fx.device, kBufSize, 0u, 0u,
                                                               1u /*MANAGED*/, nullptr, nullptr);
          check(vb, "C24 MANAGED VB");
          void* p = nullptr;
          check(dxmt9c_buffer_lock(vb, 0u, kBufSize, &p, 0u) == 0 && p, "C24 init lock");
          std::memset(p, 0x11, kBufSize);
          check(dxmt9c_buffer_unlock(vb) == 0, "C24 init unlock");
          Wire wInit;
          bind(wInit, c24Fx);
          D9CCommandChunkWireDrawHeader dh{};
          dh.primitiveType = 4u;
          dh.primitiveCount = 1u;
          const auto vbh = wInit.handle(vb->wireIdentity);
          wInit.record(1u, state(dh, {section(3, D9CCommandChunkWireStreamBinding{
                                                     0u, 1u, vbh, 0u, sizeof(Vertex), 1u, 0u})}));
          c24Fx.submit(wInit);

          auto& q = c24Fx.upper()->queue();
          q.directEncodeQueue().enterFailStop();
          {
            D9CDevice::PendingManagedPatchFlush deferred{};
            deferred.obj = vb->obj;
            const std::array<resources::ManagedPatchSlice, 1> dSlices{
                {{.dstOffset = 16u, .srcOffset = 0u, .size = 8u}}};
            const std::vector<std::uint8_t> dBytes(8u, 0xabu);
            deferred.payload = resources::buildManagedPendingPatchPayload(dSlices, dBytes);
            check(deferred.payload != nullptr, "C24 build deferred payload");
            std::lock_guard lock(c24Fx.device->dirtyManagedPatchesMutex);
            c24Fx.device->deferredManagedPatchFlushes.push_back(std::move(deferred));
          }
          D9CPresentParams pp{};
          pp.backBufferWidth = kSize;
          pp.backBufferHeight = kSize;
          pp.backBufferFormat = 21u;
          pp.windowed = 1u;
          pp.backBufferCount = 1u;
          pp.swapEffect = 1u;
          check(dxmt9c_device_reset(c24Fx.device, &pp) == 0, "C24 reset applies deferred patch");
          std::array<std::uint8_t, 8> rb1{};
          check(dxmt9c_buffer_read_subrange(vb, 16u, 8u, rb1.data()) == 0, "C24 readback 1");
          for (std::uint8_t b : rb1)
            check(b == 0xabu, "C24 deferred patch preserved across reset");
          // Also test DirectEncodeQueue direct buffer-patch recovery directly.
          const std::array<resources::ManagedPatchSlice, 1> qSlices{
              {{.dstOffset = 48u, .srcOffset = 0u, .size = 8u}}};
          const std::vector<std::uint8_t> qBytes(8u, 0xcdu);
          q.directEncodeQueue().enterFailStop();
          // Use resetAfterFailStop CPU-apply callback contract directly on pool.
          check(q.applyManagedBufferPatchCpu(vb->obj->handle(), qSlices, qBytes),
                "C24 applyManagedBufferPatchCpu succeeds");
          check(q.recoverDirectEncodeQueueFromFailStop(nullptr, nullptr), "C24 recover queue");
          std::array<std::uint8_t, 8> rb2{};
          check(dxmt9c_buffer_read_subrange(vb, 48u, 8u, rb2.data()) == 0, "C24 readback 2");
          for (std::uint8_t b : rb2)
            check(b == 0xcdu, "C24 CPU patch preserved");
          dxmt9c_buffer_release(vb);
          std::printf("PASS: direct-wire-c24-failstop-reset-preserves-managed-patches\n");
        }
        {
          // C27: dxmt9c_buffer_read_subrange must wait for queued/in-flight
          // MANAGED GPU patches instead of returning stale bytes.
          Fixture c27Fx;
          auto* vb = dxmt9c_device_create_vertex_buffer_shared(c27Fx.device, 256u, 0u, 0u,
                                                               1u /*MANAGED*/, nullptr, nullptr);
          check(vb != nullptr, "C27 create MANAGED VB");
          void* ptr = nullptr;
          check(dxmt9c_buffer_lock(vb, 0u, 256u, &ptr, 0u) == 0 && ptr != nullptr,
                "C27 initial lock");
          std::memset(ptr, 0x11, 256u);
          check(dxmt9c_buffer_unlock(vb) == 0, "C27 initial unlock");
          for (std::uint32_t iter = 0u; iter < 32u; ++iter) {
            const std::uint8_t val = static_cast<std::uint8_t>(0x20u + iter);
            const std::array<resources::ManagedPatchSlice, 1> slices{
                {{.dstOffset = 16u, .srcOffset = 0u, .size = 16u}}};
            const std::vector<std::uint8_t> patch(16u, val);
            check(c27Fx.upper()->patchManagedBufferRangesGpu(vb->obj->handle(), slices, patch,
                                                             /*waitIfFull=*/true),
                  "C27 enqueue GPU patch");
            std::array<std::uint8_t, 16> rb{};
            check(dxmt9c_buffer_read_subrange(vb, 16u, 16u, rb.data()) == 0, "C27 read_subrange");
            for (std::uint8_t b : rb) {
              check(b == val, "C27 read_subrange returned stale MANAGED bytes");
            }
          }
          dxmt9c_buffer_release(vb);
          std::printf("PASS: direct-wire-c27-read-subrange-waits-managed-patch\n");
        }
        {
          // R17 / R18 / R19 / R20 FFP math regressions on both AIR and MSL backends.
          constexpr std::uint32_t kFfpSize = 64u;
          Fixture ffpFx;
          auto* rt = dxmt9c_device_create_render_target(ffpFx.device, kFfpSize, kFfpSize, 21u, 0u,
                                                        0u, 1u, nullptr, nullptr);
          check(rt, "R17-R20 RT");
          auto readPx = [&](std::uint32_t x, std::uint32_t y) {
            core::ReadbackPixels rb{};
            check(ffpFx.upper()->readbackSurface({.source = rt->obj->handle()}, rb), "R17-R20 rb");
            std::uint32_t col = 0u;
            std::memcpy(&col, rb.bytes.data() + static_cast<std::size_t>(y) * rb.pitch + x * 4u,
                        4u);
            return col;
          };
          auto identMat = []() {
            D9CMatrix m{};
            m.m[0] = m.m[5] = m.m[10] = m.m[15] = 1.0f;
            return m;
          };
          auto nearCh = [](unsigned a, unsigned b, int tol = 4) {
            return std::abs(static_cast<int>(a) - static_cast<int>(b)) <= tol;
          };
          // R17: Wine visual.c:29067 SPHEREMAP -> 0x836900.
          {
            const std::array<unsigned, 7> psTc{0xffff0101u, 0x01000040u, 0xb00f0000u, 0x02000001u,
                                               0x800f0000u, 0xb0e40000u, 0x0000ffffu};
            auto* ps = dxmt9c_device_create_pixel_shader(ffpFx.device, psTc.data(), nullptr);
            check(ps, "R17 ps");
            struct PosNorm {
              float x, y, z, nx, ny, nz;
            };
            D9CMatrix xf = identMat();
            xf.m[12] = 0.2f;
            xf.m[13] = 0.2f;
            D9CMatrix mId = identMat();
            Wire w;
            const auto rtH = w.handle(rt->wireIdentity);
            const auto psH = w.handle(ps->wireIdentity);
            w.record(
                28,
                state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                           section(9, D9CViewport{0, 0, kFfpSize, kFfpSize, 0, 1}),
                           arraySection(1,
                                        std::array<D9CCommandChunkWireRenderState, 4>{
                                            {{22, 1}, {137, 0}, {7, 0}, {174, 0}}}),
                           arraySection(15,
                                        std::array<D9CDrawPacketTransform, 3>{
                                            {{256u, 0u, xf}, {2u, 0u, xf}, {3u, 0u, mId}}}),
                           section(13, D9CDrawPacketTextureStageState{0u, 11u, 0x00040000u}),
                           arraySection(4,
                                        std::array<D9CCommandChunkWireShaderBinding, 2>{
                                            {{0, 1, kNull, 0}, {1, 1, psH, 0}}}),
                           section(5, D9CCommandChunkWireVertexInput{1, 0, 0x12u, kNull})}));
            clear(w, 1u, 0xffffffffu);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            dh.stride = sizeof(PosNorm);
            auto verts =
                arraySection(25, std::array<PosNorm, 3>{{{2.0f, -2.0f, 0.1f, 0.8f, 0.0f, 0.7f},
                                                         {-2.0f, -2.0f, 0.1f, 0.8f, 0.0f, 0.7f},
                                                         {0.0f, 2.0f, 0.1f, 0.8f, 0.0f, 0.7f}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
            ffpFx.submit(w);
            const std::uint32_t got = readPx(32u, 32u);
            if (!nearCh((got >> 16) & 0xffu, 0x83u, 4) || !nearCh((got >> 8) & 0xffu, 0x69u, 4) ||
                !nearCh(got & 0xffu, 0x00u, 4)) {
              std::fprintf(stderr, "R17 SPHEREMAP got=0x%06x want=0x836900\n", got & 0xffffffu);
              check(false, "R17 SPHEREMAP mismatch");
            }
            dxmt9c_shader_release(ps);
          }
          // R18: Point light attenuation denominator < 1.0 is NOT clamped to 1.0.
          {
            struct PosNorm {
              float x, y, z, nx, ny, nz;
            };
            D9CMaterial mat{};
            mat.diffuse = {0.25f, 0.25f, 0.25f, 1.0f};
            mat.power = 1.0f;
            D9CLight light{};
            light.type = 1u;  // D3DLIGHT_POINT
            light.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
            light.position[2] = -1.0f;
            light.direction[2] = 1.0f;
            light.range = 100.0f;
            light.attenuation0 = 0.5f;
            D9CMatrix mId = identMat();
            Wire w;
            const auto rtH = w.handle(rt->wireIdentity);
            w.record(
                28,
                state({},
                      {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                       section(9, D9CViewport{0, 0, kFfpSize, kFfpSize, 0, 1}),
                       arraySection(1,
                                    std::array<D9CCommandChunkWireRenderState, 6>{
                                        {{22, 1}, {137, 1}, {7, 0}, {174, 0}, {29, 0}, {139, 0}}}),
                       arraySection(13,
                                    std::array<D9CDrawPacketTextureStageState, 4>{
                                        {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
                       arraySection(15,
                                    std::array<D9CDrawPacketTransform, 3>{
                                        {{256u, 0u, mId}, {2u, 0u, mId}, {3u, 0u, mId}}}),
                       section(11, mat), section(16, D9CCommandChunkWireLight{0u, 0u, light}),
                       section(17, D9CCommandChunkWireLightEnable{0u, 1u}),
                       arraySection(4,
                                    std::array<D9CCommandChunkWireShaderBinding, 2>{
                                        {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                       section(5, D9CCommandChunkWireVertexInput{1, 0, 0x12u, kNull})}));
            clear(w, 1u, 0xff000000u);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 2u;
            dh.stride = sizeof(PosNorm);
            auto verts =
                arraySection(25, std::array<PosNorm, 6>{{{-1.f, -1.f, 0.f, 0.f, 0.f, -1.f},
                                                         {1.f, -1.f, 0.f, 0.f, 0.f, -1.f},
                                                         {-1.f, 1.f, 0.f, 0.f, 0.f, -1.f},
                                                         {-1.f, 1.f, 0.f, 0.f, 0.f, -1.f},
                                                         {1.f, -1.f, 0.f, 0.f, 0.f, -1.f},
                                                         {1.f, 1.f, 0.f, 0.f, 0.f, -1.f}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
            ffpFx.submit(w);
            const std::uint32_t got = readPx(32u, 32u);
            const unsigned r = (got >> 16) & 0xffu;
            // Gouraud corner N.L = 1/sqrt(3): 0.25 * (1/0.5) * (1/sqrt(3)) ≈ 0.2887 (0x4a).
            // Clamping attenuation to 1.0 would yield ~0.1443 (0x25).
            if (!nearCh(r, 0x4au, 4)) {
              std::fprintf(stderr, "R18 point attenuation got=0x%06x (expected ~0x4a)\n",
                           got & 0xffffffu);
              check(false, "R18 point attenuation clamped to 1.0");
            }
          }
          // R19: Material Power 0.0 and 0.5 are NOT floored at 1.0.
          auto runSpecPower = [&](float power, unsigned wantCh, const char* label) {
            struct PosNorm {
              float x, y, z, nx, ny, nz;
            };
            D9CMaterial mat{};
            mat.specular = {0.5f, 0.5f, 0.5f, 1.0f};
            mat.power = power;
            D9CLight light{};
            light.type = 3u;  // D3DLIGHT_DIRECTIONAL
            light.specular = {1.0f, 1.0f, 1.0f, 1.0f};
            light.direction[2] = 1.0f;
            D9CMatrix mId = identMat();
            Wire w;
            const auto rtH = w.handle(rt->wireIdentity);
            w.record(
                28,
                state({},
                      {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                       section(9, D9CViewport{0, 0, kFfpSize, kFfpSize, 0, 1}),
                       arraySection(
                           1,
                           std::array<D9CCommandChunkWireRenderState, 7>{
                               {{22, 1}, {137, 1}, {7, 0}, {174, 0}, {29, 1}, {139, 0}, {142, 0}}}),
                       arraySection(13,
                                    std::array<D9CDrawPacketTextureStageState, 4>{
                                        {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
                       arraySection(15,
                                    std::array<D9CDrawPacketTransform, 3>{
                                        {{256u, 0u, mId}, {2u, 0u, mId}, {3u, 0u, mId}}}),
                       section(11, mat), section(16, D9CCommandChunkWireLight{0u, 0u, light}),
                       section(17, D9CCommandChunkWireLightEnable{0u, 1u}),
                       arraySection(4,
                                    std::array<D9CCommandChunkWireShaderBinding, 2>{
                                        {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                       section(5, D9CCommandChunkWireVertexInput{1, 0, 0x12u, kNull})}));
            clear(w, 1u, 0xff000000u);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            dh.stride = sizeof(PosNorm);
            auto verts = arraySection(
                25, std::array<PosNorm, 3>{{{-1.f, -1.f, 0.f, 0.8660254f, 0.f, -0.5f},
                                            {3.f, -1.f, 0.f, 0.8660254f, 0.f, -0.5f},
                                            {-1.f, 3.f, 0.f, 0.8660254f, 0.f, -0.5f}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
            ffpFx.submit(w);
            const std::uint32_t got = readPx(32u, 32u);
            const unsigned r = (got >> 16) & 0xffu;
            if (!nearCh(r, wantCh, 4)) {
              std::fprintf(stderr, "R19 %s got=0x%02x want=0x%02x\n", label, r, wantCh);
              check(false, "R19 material Power mismatch");
            }
          };
          runSpecPower(0.0f, 0x80u, "power=0");
          runSpecPower(0.5f, 0x5au, "power=0.5");
          runSpecPower(2.0f, 0x20u, "power=2");
          // R20: Vertex blend weights outside [0, 1] are NOT clamped.
          auto runBlend = [&](float weight, std::uint32_t wantX, std::uint32_t bgX,
                              const char* label) {
            struct BlendVtx {
              float x, y, z, w;
              unsigned color;
            };
            D9CMatrix m0 = identMat();
            m0.m[12] = 0.4f;
            D9CMatrix m1 = identMat();
            m1.m[12] = -0.4f;
            D9CMatrix mId = identMat();
            Wire w;
            const auto rtH = w.handle(rt->wireIdentity);
            w.record(
                28,
                state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                           section(9, D9CViewport{0, 0, kFfpSize, kFfpSize, 0, 1}),
                           arraySection(1,
                                        std::array<D9CCommandChunkWireRenderState, 5>{
                                            {{22, 1}, {137, 0}, {7, 0}, {174, 0}, {151, 1}}}),
                           arraySection(13,
                                        std::array<D9CDrawPacketTextureStageState, 4>{
                                            {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
                           arraySection(15, std::array<D9CDrawPacketTransform, 4>{{{256u, 0u, m0},
                                                                                   {257u, 0u, m1},
                                                                                   {2u, 0u, mId},
                                                                                   {3u, 0u, mId}}}),
                           arraySection(4,
                                        std::array<D9CCommandChunkWireShaderBinding, 2>{
                                            {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                           section(5, D9CCommandChunkWireVertexInput{1, 0, 0x46u, kNull})}));
            clear(w, 1u, 0xff000000u);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 2u;
            dh.stride = sizeof(BlendVtx);
            auto verts = arraySection(
                25, std::array<BlendVtx, 6>{{{-0.15f, -0.5f, 0.f, weight, 0xff00ff00u},
                                             {0.15f, -0.5f, 0.f, weight, 0xff00ff00u},
                                             {-0.15f, 0.5f, 0.f, weight, 0xff00ff00u},
                                             {-0.15f, 0.5f, 0.f, weight, 0xff00ff00u},
                                             {0.15f, -0.5f, 0.f, weight, 0xff00ff00u},
                                             {0.15f, 0.5f, 0.f, weight, 0xff00ff00u}}});
            verts.elementSize = 1;
            verts.count = verts.bytes.size();
            w.record(3u, state(dh, {verts}));
            ffpFx.submit(w);
            const std::uint32_t hit = readPx(wantX, 32u);
            const std::uint32_t miss = readPx(bgX, 32u);
            if (hit != 0xff00ff00u || miss != 0xff000000u) {
              std::fprintf(stderr, "R20 %s hit=0x%08x miss=0x%08x\n", label, hit, miss);
              check(false, "R20 vertex blend weight clamped");
            }
          };
          runBlend(1.5f, 57u, 44u, "w=1.5");
          runBlend(-0.5f, 6u, 19u, "w=-0.5");
          dxmt9c_surface_release(rt);
          std::printf("PASS: direct-wire-r17-r20-ffp-spheremap-lighting-blend\n");
        }
        {
          // Wave 2 regressions: A57, A42, A44, R29, R27+R28, R22, R25+R36, R30.
          constexpr std::uint32_t kW2Size = 16u;
          Fixture w2Fx;
          auto* w2Rt = dxmt9c_device_create_render_target(w2Fx.device, kW2Size, kW2Size, 21u, 0u,
                                                          0u, 1u, nullptr, nullptr);
          check(w2Rt != nullptr, "W2 RT");
          auto readW2Px = [&](D9CSurface* s, std::uint32_t x, std::uint32_t y) {
            core::ReadbackPixels rb{};
            check(w2Fx.upper()->readbackSurface({.source = s->obj->handle()}, rb), "W2 rb");
            std::uint32_t col = 0u;
            std::memcpy(&col, rb.bytes.data() + static_cast<std::size_t>(y) * rb.pitch + x * 4u,
                        4u);
            return col;
          };
          auto nearCh = [](unsigned a, unsigned b, int tol = 4) {
            return std::abs(static_cast<int>(a) - static_cast<int>(b)) <= tol;
          };
          auto makePs = [&](const std::vector<std::uint32_t>& words) {
            auto* sh = dxmt9c_device_create_pixel_shader(w2Fx.device, words.data(), nullptr);
            check(sh != nullptr, "W2 ps");
            return sh;
          };
          auto makeVs = [&](const std::vector<std::uint32_t>& words) {
            auto* sh = dxmt9c_device_create_vertex_shader(w2Fx.device, words.data(), nullptr);
            check(sh != nullptr, "W2 vs");
            return sh;
          };
          auto drawQuadUp = [&](Wire& w, float z, std::array<float, 4> uv0,
                                std::array<float, 4> uv1) {
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 2u;
            dh.stride = 8u * sizeof(float);
            std::array<float, 48> v{
                -0.5f,          -0.5f,          z, 1.f, uv0[0], uv0[1], uv0[2], uv0[3],
                kW2Size - 0.5f, -0.5f,          z, 1.f, uv1[0], uv0[1], uv0[2], uv0[3],
                -0.5f,          kW2Size - 0.5f, z, 1.f, uv0[0], uv1[1], uv0[2], uv0[3],
                -0.5f,          kW2Size - 0.5f, z, 1.f, uv0[0], uv1[1], uv0[2], uv0[3],
                kW2Size - 0.5f, -0.5f,          z, 1.f, uv1[0], uv0[1], uv0[2], uv0[3],
                kW2Size - 0.5f, kW2Size - 0.5f, z, 1.f, uv1[0], uv1[1], uv0[2], uv0[3],
            };
            Section vs{25u, 1u, static_cast<unsigned>(v.size() * sizeof(float)), {}};
            vs.bytes.resize(v.size() * sizeof(float));
            std::memcpy(vs.bytes.data(), v.data(), vs.bytes.size());
            w.record(3u, state(dh, {vs}));
          };

          // R29: A4R4G4B4 must not be creatable as a render target texture.
          check(dxmt9c_device_create_texture_shared(w2Fx.device, 16u, 16u, 1u, 1u /*RT*/,
                                                    26u /*A4R4G4B4*/, 0u, nullptr,
                                                    nullptr) == nullptr,
                "R29: A4R4G4B4 RT texture creation must be rejected");
          std::printf("PASS: direct-wire-r29-a4r4g4b4-rt-disabled\n");

          // A57: DEFAULT P8 / A8P8 DirectWire UpdateTexture keeps p8Levels in sync.
          for (std::uint32_t fmt : {41u /*P8*/, 40u /*A8P8*/}) {
            const std::uint32_t bpp = fmt == 41u ? 1u : 2u;
            auto* sys = dxmt9c_device_create_texture_shared(w2Fx.device, 4u, 4u, 1u, 0u, fmt, 2u,
                                                            nullptr, nullptr);
            auto* def = dxmt9c_device_create_texture_shared(w2Fx.device, 4u, 4u, 1u, 0u, fmt, 0u,
                                                            nullptr, nullptr);
            check(sys && def, "A57 p8 textures");
            std::array<std::uint32_t, 256> pal0{};
            std::array<std::uint32_t, 256> pal1{};
            for (std::uint32_t i = 0u; i < 256u; ++i) {
              pal0[i] = 0xff000000u | (i * 0x010101u);
              pal1[i] = 0xff000000u | (i << 8u);
            }
            check(dxmt9c_texture_set_palette(sys, pal0.data(), 256u) == 0, "A57 pal0 sys");
            check(dxmt9c_texture_set_palette(def, pal0.data(), 256u) == 0, "A57 pal0 def");
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(sys, 0u, &lr, nullptr, 0u) == 0 && lr.bits != nullptr,
                  "A57 lock sys");
            for (int y = 0; y < 4; ++y) {
              for (int x = 0; x < 4; ++x) {
                auto* q = static_cast<std::uint8_t*>(lr.bits) + y * lr.pitch + x * bpp;
                q[0] = 0x90u;
                if (bpp == 2u) q[1] = 0xffu;
              }
            }
            check(dxmt9c_texture_unlock_rect(sys, 0u) == 0, "A57 unlock sys");
            {
              Wire w;
              const auto a = w.handle(sys->wireIdentity);
              const auto b = w.handle(def->wireIdentity);
              w.record(24u, [&]() {
                std::vector<std::byte> pay;
                append(pay, D9CCommandChunkWireUpdateTexture{a, b});
                return pay;
              }());
              w2Fx.submit(w);
            }
            check(dxmt9c_texture_set_palette(def, pal1.data(), 256u) == 0, "A57 pal1 def");
            auto* psTex = makePs({0xffff0200u, 0x0200001fu, 0x80000000u, 0xb00f0000u, 0x0200001fu,
                                  0x90000000u, 0xa00f0800u, 0x03000042u, 0x800f0000u, 0xb0e40000u,
                                  0xa0e40800u, 0x02000001u, 0x800f0800u, 0x80e40000u, 0x0000ffffu});
            Wire w;
            const auto rtH = w.handle(w2Rt->wireIdentity);
            const auto texH = w.handle(def->wireIdentity);
            const auto psH = w.handle(psTex->wireIdentity);
            w.record(
                28u,
                state(
                    {},
                    {section(2u, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                     arraySection(4u,
                                  std::array<D9CCommandChunkWireShaderBinding, 2>{
                                      {{0, 1, kNull, 0}, {1, 1, psH, 0}}}),
                     section(5u, D9CCommandChunkWireVertexInput{1, 0, 0x104u | (2u << 16u), kNull}),
                     section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                     section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                     section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                     arraySection(
                         1u,
                         std::array<D9CCommandChunkWireRenderState, 3>{{{7, 0}, {22, 1}, {27, 0}}}),
                     arraySection(
                         14u, std::array<D9CDrawPacketSamplerState, 2>{{{0, 5, 1}, {0, 6, 1}}})}));
            clear(w, 1u, 0xff000000u);
            drawQuadUp(w, 0.f, {0.f, 0.f, 0.f, 1.f}, {1.f, 1.f, 0.f, 0.f});
            w2Fx.submit(w);
            const std::uint32_t px = readW2Px(w2Rt, 8u, 8u);
            if (px != 0xff009000u) {
              std::fprintf(stderr, "A57 fmt=%u got=0x%08x want=0xff009000\n", fmt, px);
              check(false, "A57 DEFAULT palettized UpdateTexture lost p8Levels on palette change");
            }
            dxmt9c_shader_release(psTex);
            dxmt9c_texture_release(def);
            dxmt9c_texture_release(sys);
          }
          std::printf("PASS: direct-wire-a57-default-p8-palette-sync\n");

          // A42: OOB stream offset and OOB indexed draw skip cleanly without device loss.
          {
            auto* vb = dxmt9c_device_create_vertex_buffer_shared(w2Fx.device, 128u, 0u, 0x44u, 1u,
                                                                 nullptr, nullptr);
            auto* ib = dxmt9c_device_create_index_buffer_shared(w2Fx.device, 12u, 0u, 101u, 1u,
                                                                nullptr, nullptr);
            check(vb && ib, "A42 buffers");
            void* p = nullptr;
            check(dxmt9c_buffer_lock(vb, 0u, 128u, &p, 0u) == 0 && p, "A42 lock vb");
            struct PosCol {
              float x, y, z, w;
              std::uint32_t c;
            };
            const std::array<PosCol, 4> q{
                {{-0.5f, -0.5f, 0.f, 1.f, 0xff00ff00u},
                 {kW2Size - 0.5f, -0.5f, 0.f, 1.f, 0xff00ff00u},
                 {-0.5f, kW2Size - 0.5f, 0.f, 1.f, 0xff00ff00u},
                 {kW2Size - 0.5f, kW2Size - 0.5f, 0.f, 1.f, 0xff00ff00u}}};
            std::memcpy(p, q.data(), sizeof(q));
            check(dxmt9c_buffer_unlock(vb) == 0, "A42 unlock vb");
            check(dxmt9c_buffer_lock(ib, 0u, 12u, &p, 0u) == 0 && p, "A42 lock ib");
            const std::array<std::uint16_t, 6> idx{{0, 1, 2, 2, 1, 3}};
            std::memcpy(p, idx.data(), sizeof(idx));
            check(dxmt9c_buffer_unlock(ib) == 0, "A42 unlock ib");

            Wire w;
            const auto rtH = w.handle(w2Rt->wireIdentity);
            const auto vbH = w.handle(vb->wireIdentity);
            const auto ibH = w.handle(ib->wireIdentity);
            w.record(
                28u,
                state({},
                      {section(3u, D9CCommandChunkWireStreamBinding{0, 1, vbH, 4096u,
                                                                    sizeof(PosCol), 0u, 0u}),
                       arraySection(4u,
                                    std::array<D9CCommandChunkWireShaderBinding, 2>{
                                        {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                       section(5u, D9CCommandChunkWireVertexInput{1, 0, 0x44u, kNull}),
                       section(6u, D9CCommandChunkWireIndexBinding{1, ibH}),
                       section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                       section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                       section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                       arraySection(
                           1u, std::array<D9CCommandChunkWireRenderState, 2>{{{7, 0}, {22, 1}}}),
                       arraySection(13u, std::array<D9CDrawPacketTextureStageState, 2>{
                                             {{0, 1, 1}, {0, 4, 1}}})}));
            clear(w, 1u, 0xff112233u);
            D9CCommandChunkWireDrawHeader dh{};
            dh.primitiveType = 4u;
            dh.primitiveCount = 1u;
            w.record(1u, state(dh, {}));  // OOB stream offset
            const auto vbH2 = w.handle(vb->wireIdentity);
            w.record(28u, state({}, {section(3u, D9CCommandChunkWireStreamBinding{
                                                     0, 1, vbH2, 0u, sizeof(PosCol), 0u, 0u})}));
            dh.primitiveCount = 2u;
            w.record(2u, state(dh, {}));  // valid indexed draw (arms repeat)
            dh.startIndex = 1000u;
            w.record(2u, state(dh, {}));  // OOB StartIndex (repeat decline -> skip)
            dh.startIndex = 0u;
            dh.primitiveCount = 5000u;
            w.record(2u, state(dh, {}));  // OOB count -> skip
            dh.primitiveCount = 2u;
            w.record(2u, state(dh, {}));  // trailing valid draw proves device survived
            w2Fx.submit(w);
            check(readW2Px(w2Rt, 8u, 8u) == 0xff00ff00u,
                  "A42: device must survive OOB stream/index draws and render valid follow-up");
            dxmt9c_buffer_release(ib);
            dxmt9c_buffer_release(vb);
            std::printf("PASS: direct-wire-a42-oob-draw-skip\n");
          }

          // A44: mismatched color/depth MSAA and undersized depth survive without device loss.
          {
            auto* ms4Rt = dxmt9c_device_create_render_target(w2Fx.device, kW2Size, kW2Size, 21u, 4u,
                                                             0u, 0u, nullptr, nullptr);
            auto* ds1x = dxmt9c_device_create_depth_stencil(w2Fx.device, kW2Size, kW2Size, 75u, 0u,
                                                            0u, 0u, nullptr, nullptr);
            auto* dsSmall = dxmt9c_device_create_depth_stencil(w2Fx.device, 8u, 8u, 75u, 0u, 0u, 0u,
                                                               nullptr, nullptr);
            check(ms4Rt && ds1x && dsSmall, "A44 surfaces");
            for (int kind = 0; kind < 2; ++kind) {
              Wire w;
              const auto rtH = w.handle((kind == 0 ? ms4Rt : w2Rt)->wireIdentity);
              const auto dsH = w.handle((kind == 0 ? ds1x : dsSmall)->wireIdentity);
              w.record(
                  28u,
                  state({},
                        {section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                         section(8u, D9CCommandChunkWireDepthStencilBinding{1, dsH}),
                         section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                         arraySection(4u,
                                      std::array<D9CCommandChunkWireShaderBinding, 2>{
                                          {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                         section(5u, D9CCommandChunkWireVertexInput{1, 0, 0x104u, kNull}),
                         arraySection(
                             1u, std::array<D9CCommandChunkWireRenderState, 2>{{{7, 1}, {22, 1}}}),
                         arraySection(13u, std::array<D9CDrawPacketTextureStageState, 2>{
                                               {{0, 1, 1}, {0, 4, 1}}})}));
              clear(w, 1u, 0xff224466u);
              drawQuadUp(w, 0.5f, {}, {});
              w2Fx.submit(w);
            }
            dxmt9c_surface_release(dsSmall);
            dxmt9c_surface_release(ds1x);
            dxmt9c_surface_release(ms4Rt);
            std::printf("PASS: direct-wire-a44-mismatched-ds-survives\n");
          }

          // R27 + R28: float RT suppressed views and G16R16 return 1.0 in missing channels
          // under both Tbdr and Conservative pass lowering modes.
          {
            auto* psConst =
                makePs({0xffff0200u, 0x02000001u, 0x800f0800u, 0xa0e40000u, 0x0000ffffu});
            auto* psSample =
                makePs({0xffff0200u, 0x0200001fu, 0x80000000u, 0xb00f0000u, 0x0200001fu,
                        0x90000000u, 0xa00f0800u, 0x03000042u, 0x800f0000u, 0xb0e40000u,
                        0xa0e40800u, 0x02000001u, 0x800f0800u, 0x80e40000u, 0x0000ffffu});
            struct FmtCase {
              std::uint32_t fmt;
              std::uint32_t chMask;
              const char* name;
            };
            for (int mode = 0; mode < 2; ++mode) {
              w2Fx.upper()->queue().setPassLoweringModeForTest(
                  mode == 0 ? direct_wire::PassLoweringMode::Tbdr
                            : direct_wire::PassLoweringMode::Conservative);
              for (const auto& fc : std::array<FmtCase, 4>{{{114u, 1u, "R32F"},
                                                            {111u, 1u, "R16F"},
                                                            {112u, 3u, "G16R16F"},
                                                            {34u, 3u, "G16R16"}}}) {
                auto* rtTex = dxmt9c_device_create_texture_shared(
                    w2Fx.device, kW2Size, kW2Size, 1u, 1u /*RT*/, fc.fmt, 0u, nullptr, nullptr);
                check(rtTex != nullptr, "R27/R28 RT tex");
                auto* rtSurf = dxmt9c_texture_get_surface_level(rtTex, 0u, nullptr);
                check(rtSurf != nullptr, "R27/R28 RT surf");
                Wire w;
                const auto srcH = w.handle(rtSurf->wireIdentity);
                const auto pcH = w.handle(psConst->wireIdentity);
                w.record(
                    28u,
                    state({},
                          {section(2u, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}),
                           arraySection(4u,
                                        std::array<D9CCommandChunkWireShaderBinding, 2>{
                                            {{0, 1, kNull, 0}, {1, 1, pcH, 0}}}),
                           section(5u, D9CCommandChunkWireVertexInput{1, 0, 0x104u | (2u << 16u),
                                                                      kNull}),
                           section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, srcH, 0}),
                           section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                           section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                           arraySection(1u, std::array<D9CCommandChunkWireRenderState, 3>{
                                                {{7, 0}, {22, 1}, {27, 0}}})}));
                clear(w, 1u, 0u);
                {
                  std::vector<std::byte> c;
                  append(c, D9CCommandChunkWireSetConst{0, 1});
                  append(c, std::array<float, 4>{0.2f, 0.4f, 0.6f, 1.0f});
                  w.record(17u, c);
                }
                drawQuadUp(w, 0.f, {0.f, 0.f, 0.f, 1.f}, {1.f, 1.f, 0.f, 0.f});
                const auto texH2 = w.handle(rtTex->wireIdentity);
                const auto psH2 = w.handle(psSample->wireIdentity);
                const auto dstH2 = w.handle(w2Rt->wireIdentity);
                w.record(
                    28u,
                    state({}, {section(2u, D9CCommandChunkWireTextureBinding{0, 1, texH2, 0}),
                               section(4u, D9CCommandChunkWireShaderBinding{1, 1, psH2, 0}),
                               section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, dstH2, 0}),
                               arraySection(14u, std::array<D9CDrawPacketSamplerState, 3>{
                                                     {{0, 1, 3}, {0, 5, 1}, {0, 6, 1}}})}));
                drawQuadUp(w, 0.f, {0.f, 0.f, 0.f, 1.f}, {1.f, 1.f, 0.f, 0.f});
                w2Fx.submit(w);
                const std::uint32_t px = readW2Px(w2Rt, 8u, 8u);
                const unsigned gotR = (px >> 16u) & 0xffu;
                const unsigned gotG = (px >> 8u) & 0xffu;
                const unsigned gotB = px & 0xffu;
                const unsigned wantG = (fc.chMask & 2u) ? 102u : 255u;
                if (!nearCh(gotR, 51u, 4) || !nearCh(gotG, wantG, 4) || !nearCh(gotB, 255u, 4)) {
                  std::fprintf(stderr, "R27/R28 mode=%d fmt=%s got=(%u,%u,%u) want=(51,%u,255)\n",
                               mode, fc.name, gotR, gotG, gotB, wantG);
                  check(false, "R27/R28 missing float/RG RT channel must read 1.0");
                }
                dxmt9c_surface_release(rtSurf);
                dxmt9c_texture_release(rtTex);
              }
            }
            dxmt9c_shader_release(psSample);
            dxmt9c_shader_release(psConst);
            std::printf("PASS: direct-wire-r27-r28-rt-missing-channels-one\n");
          }

          // R22: MRT2 half4 outputs with fused tile read on logical color(1).
          {
            w2Fx.upper()->queue().setPassLoweringModeForTest(direct_wire::PassLoweringMode::Tbdr);
            auto* rt0 = dxmt9c_device_create_texture_shared(w2Fx.device, kW2Size, kW2Size, 1u, 1u,
                                                            21u, 0u, nullptr, nullptr);
            auto* rt1 = dxmt9c_device_create_texture_shared(w2Fx.device, kW2Size, kW2Size, 1u, 1u,
                                                            21u, 0u, nullptr, nullptr);
            auto* s0 = dxmt9c_texture_get_surface_level(rt0, 0u, nullptr);
            auto* s1 = dxmt9c_texture_get_surface_level(rt1, 0u, nullptr);
            auto* psFill =
                makePs({0xffff0200u, 0x02000001u, 0x800f0800u, 0xa0e40000u, 0x0000ffffu});
            auto* psFuse = makePs({0xffff0200u, 0x0200001fu, 0x80000000u, 0xb00f0000u, 0x0200001fu,
                                   0x90000000u, 0xa00f0800u, 0x03000042u, 0x800f0000u, 0xb0e40000u,
                                   0xa0e40800u, 0x02000001u, 0x800f0800u, 0x80e40000u, 0x02000001u,
                                   0x800f0801u, 0xa0e40000u, 0x0000ffffu});
            Wire w;
            const auto s1H = w.handle(s1->wireIdentity);
            const auto pfH = w.handle(psFill->wireIdentity);
            w.record(
                28u,
                state({}, {section(2u, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}),
                           arraySection(4u,
                                        std::array<D9CCommandChunkWireShaderBinding, 2>{
                                            {{0, 1, kNull, 0}, {1, 1, pfH, 0}}}),
                           section(5u, D9CCommandChunkWireVertexInput{1, 0, 0x104u | (2u << 16u),
                                                                      kNull}),
                           section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, s1H, 0}),
                           section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                           section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                           arraySection(1u, std::array<D9CCommandChunkWireRenderState, 3>{
                                                {{7, 0}, {22, 1}, {27, 0}}})}));
            clear(w, 1u, 0u);
            {
              std::vector<std::byte> c;
              append(c, D9CCommandChunkWireSetConst{0, 1});
              append(c, std::array<float, 4>{0.0f, 0.75f, 0.25f, 1.0f});
              w.record(17u, c);
            }
            drawQuadUp(w, 0.f, {0.f, 0.f, 0.f, 1.f}, {1.f, 1.f, 0.f, 0.f});
            const auto t1H2 = w.handle(rt1->wireIdentity);
            const auto pmH2 = w.handle(psFuse->wireIdentity);
            const auto s0H2 = w.handle(s0->wireIdentity);
            const auto s1H2 = w.handle(s1->wireIdentity);
            w.record(
                28u,
                state({}, {section(2u, D9CCommandChunkWireTextureBinding{0, 1, t1H2, 0}),
                           section(4u, D9CCommandChunkWireShaderBinding{1, 1, pmH2, 0}),
                           arraySection(7u, std::array<D9CCommandChunkWireRenderTargetBinding, 2>{
                                                {{0, 1, s0H2, 0}, {1, 1, s1H2, 0}}})}));
            drawQuadUp(w, 0.f, {0.f, 0.f, 0.f, 1.f}, {1.f, 1.f, 0.f, 0.f});
            w2Fx.submit(w);
            const std::uint32_t px = readW2Px(s0, 8u, 8u);
            if (!nearCh((px >> 8u) & 0xffu, 191u, 4) || !nearCh(px & 0xffu, 64u, 4)) {
              std::fprintf(stderr, "R22 got=0x%08x\n", px);
              check(false, "R22 MRT2 half4 fused tile read mismatch");
            }
            {
              Wire cleanup;
              const auto rtH = cleanup.handle(w2Rt->wireIdentity);
              cleanup.record(
                  28u,
                  state({}, {arraySection(7u, std::array<D9CCommandChunkWireRenderTargetBinding, 2>{
                                                  {{0, 1, rtH, 0}, {1, 1, kNull, 0}}})}));
              w2Fx.submit(cleanup);
            }
            dxmt9c_shader_release(psFuse);
            dxmt9c_shader_release(psFill);
            dxmt9c_surface_release(s1);
            dxmt9c_surface_release(s0);
            dxmt9c_texture_release(rt1);
            dxmt9c_texture_release(rt0);
            std::printf("PASS: direct-wire-r22-mrt2-half4-fused-tile-read\n");
          }

          // R25 + R36: FFP PS + programmable VS (0x102) and FFP VS (0x100) divide by w.
          {
            auto* tex = dxmt9c_device_create_texture_shared(w2Fx.device, 4u, 4u, 1u, 0u, 21u, 1u,
                                                            nullptr, nullptr);
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(tex, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "R25 lock");
            for (int y = 0; y < 4; ++y) {
              for (int x = 0; x < 4; ++x) {
                const std::uint32_t c = 0xff000000u |
                                        (static_cast<std::uint32_t>(x * 64 + 32) << 16u) |
                                        (static_cast<std::uint32_t>(y * 64 + 32) << 8u);
                std::memcpy(static_cast<std::byte*>(lr.bits) + y * lr.pitch + x * 4, &c, 4u);
              }
            }
            check(dxmt9c_texture_unlock_rect(tex, 0u) == 0, "R25 unlock");
            // vs_1_1: mov oPos, v0; mov oT0, c5
            auto* vs11 = makeVs({0xfffe0101u, 0x0200001fu, 0x80000000u, 0x900f0000u, 0x02000001u,
                                 0xc00f0000u, 0x90e40000u, 0x02000001u, 0xe00f0000u, 0xa0e40005u,
                                 0x0000ffffu});
            D9CMatrix mId{};
            mId.m[0] = mId.m[5] = mId.m[10] = mId.m[15] = 1.0f;
            for (int useProgVs = 0; useProgVs < 2; ++useProgVs) {
              Wire w;
              const auto rtH = w.handle(w2Rt->wireIdentity);
              const auto texH = w.handle(tex->wireIdentity);
              const auto vsH = useProgVs ? w.handle(vs11->wireIdentity) : kNull;
              const std::uint32_t ttff = useProgVs ? 0x102u : 0x100u;
              w.record(
                  28u,
                  state(
                      {},
                      {section(2u, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                       arraySection(4u,
                                    std::array<D9CCommandChunkWireShaderBinding, 2>{
                                        {{0, 1, vsH, 0}, {1, 1, kNull, 0}}}),
                       section(5u,
                               D9CCommandChunkWireVertexInput{1, 0, 0x102u | (2u << 16u), kNull}),
                       section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                       section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                       section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                       arraySection(
                           1u, std::array<D9CCommandChunkWireRenderState, 2>{{{22, 1}, {137, 0}}}),
                       arraySection(13u,
                                    std::array<D9CDrawPacketTextureStageState, 7>{{{0, 1, 2},
                                                                                   {0, 2, 2},
                                                                                   {0, 3, 0},
                                                                                   {0, 4, 3},
                                                                                   {0, 11, 0},
                                                                                   {0, 24, ttff},
                                                                                   {1, 1, 1}}}),
                       arraySection(14u,
                                    std::array<D9CDrawPacketSamplerState, 4>{
                                        {{0, 1, 1}, {0, 2, 1}, {0, 5, 1}, {0, 6, 1}}}),
                       arraySection(
                           15u,
                           std::array<D9CDrawPacketTransform, 4>{
                               {{256u, 0u, mId}, {2u, 0u, mId}, {3u, 0u, mId}, {16u, 0u, mId}}})}));
              clear(w, 1u, 0xff000000u);
              {
                std::vector<std::byte> c;
                append(c, D9CCommandChunkWireSetConst{5, 1});
                append(c, std::array<float, 4>{1.3f, 0.9f, 2.2f, 2.0f});
                w.record(14u, c);
              }
              D9CCommandChunkWireDrawHeader dh{};
              dh.primitiveType = 4u;
              dh.primitiveCount = 1u;
              dh.stride = 7u * sizeof(float);
              const std::array<float, 21> verts{
                  -1.f, -1.f, 0.5f, 1.3f, 0.9f, 2.2f, 2.0f, 3.f,  -1.f, 0.5f, 1.3f,
                  0.9f, 2.2f, 2.0f, -1.f, 3.f,  0.5f, 1.3f, 0.9f, 2.2f, 2.0f,
              };
              Section vs{25u, 1u, static_cast<unsigned>(verts.size() * sizeof(float)), {}};
              vs.bytes.resize(verts.size() * sizeof(float));
              std::memcpy(vs.bytes.data(), verts.data(), vs.bytes.size());
              w.record(3u, state(dh, {vs}));
              w2Fx.submit(w);
              // (1.3/2, 0.9/2) = (0.65, 0.45) -> texel (2, 1) -> R=0xa0, G=0x60.
              const std::uint32_t px = readW2Px(w2Rt, 8u, 8u);
              if ((px & 0x00ffff00u) != 0x00a06000u) {
                std::fprintf(stderr, "R25/R36 progVs=%d got=0x%08x want=0xffa06000\n", useProgVs,
                             px);
                check(false, "R25/R36 FFP PS projected divide by w mismatch");
              }
            }
            dxmt9c_shader_release(vs11);
            dxmt9c_texture_release(tex);
            std::printf("PASS: direct-wire-r25-r36-ffp-ps-projected-divide-w\n");
          }

          // R30: texldl and texldd apply D3DSAMP_MIPMAPLODBIAS (+1.0f).
          {
            auto* mipTex = dxmt9c_device_create_texture_shared(w2Fx.device, 4u, 4u, 3u, 0u, 21u, 1u,
                                                               nullptr, nullptr);
            const std::array<std::uint32_t, 3> mipCols{{0xffff0000u, 0xff00ff00u, 0xff0000ffu}};
            for (std::uint32_t lv = 0u; lv < 3u; ++lv) {
              const int dim = 4 >> lv;
              D9CLockedRect lr{};
              check(dxmt9c_texture_lock_rect(mipTex, lv, &lr, nullptr, 0u) == 0 && lr.bits,
                    "R30 lock");
              for (int y = 0; y < dim; ++y) {
                for (int x = 0; x < dim; ++x) {
                  std::memcpy(static_cast<std::byte*>(lr.bits) + y * lr.pitch + x * 4, &mipCols[lv],
                              4u);
                }
              }
              check(dxmt9c_texture_unlock_rect(mipTex, lv) == 0, "R30 unlock");
            }
            auto* psLod = makePs({0xffff0300u, 0x0200001fu, 0x80000005u, 0x900f0000u, 0x0200001fu,
                                  0x90000000u, 0xa00f0800u, 0x0300005fu /*texldl*/, 0x800f0800u,
                                  0x90e40000u, 0xa0e40800u, 0x0000ffffu});
            auto* psGrad =
                makePs({0xffff0300u, 0x0200001fu, 0x80000005u, 0x900f0000u, 0x0200001fu,
                        0x90000000u, 0xa00f0800u, 0x0500005du /*texldd*/, 0x800f0800u, 0x90e40000u,
                        0xa0e40800u, 0xa0e40000u, 0xa0e40000u, 0x0000ffffu});
            for (int isGrad = 0; isGrad < 2; ++isGrad) {
              Wire w;
              const auto rtH = w.handle(w2Rt->wireIdentity);
              const auto texH = w.handle(mipTex->wireIdentity);
              const auto psH = w.handle((isGrad ? psGrad : psLod)->wireIdentity);
              const std::uint32_t biasBits = std::bit_cast<std::uint32_t>(1.0f);
              w.record(
                  28u,
                  state({},
                        {section(2u, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                         arraySection(4u,
                                      std::array<D9CCommandChunkWireShaderBinding, 2>{
                                          {{0, 1, kNull, 0}, {1, 1, psH, 0}}}),
                         section(5u,
                                 D9CCommandChunkWireVertexInput{1, 0, 0x104u | (2u << 16u), kNull}),
                         section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                         section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                         section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                         arraySection(
                             1u, std::array<D9CCommandChunkWireRenderState, 2>{{{7, 0}, {22, 1}}}),
                         arraySection(14u,
                                      std::array<D9CDrawPacketSamplerState, 4>{
                                          {{0, 5, 1}, {0, 6, 1}, {0, 7, 1}, {0, 8, biasBits}}})}));
              clear(w, 1u, 0u);
              if (isGrad) {
                std::vector<std::byte> c;
                append(c, D9CCommandChunkWireSetConst{0, 1});
                append(c, std::array<float, 4>{0.25f, 0.0f, 0.0f, 0.0f});  // mip 0 -> biased mip 1
                w.record(17u, c);
              }
              drawQuadUp(w, 0.f, {0.5f, 0.5f, 0.f, 0.f}, {0.5f, 0.5f, 0.f, 0.f});
              w2Fx.submit(w);
              const std::uint32_t px = readW2Px(w2Rt, 8u, 8u);
              if (px != mipCols[1]) {
                std::fprintf(stderr, "R30 isGrad=%d got=0x%08x want=0x%08x\n", isGrad, px,
                             mipCols[1]);
                check(false, "R30 texldl/texldd ignored D3DSAMP_MIPMAPLODBIAS");
              }
            }
            dxmt9c_shader_release(psGrad);
            dxmt9c_shader_release(psLod);
            dxmt9c_texture_release(mipTex);
            std::printf("PASS: direct-wire-r30-texldl-texldd-lodbias\n");
          }

          // Wave 3 regressions: C12, C13, C18, C28, C29, C31, A24 per-mip, A28/A29, A33, A45, A48.
          {
            // C31: skipped present defaults and CbHazardTracker uncommitted barrier plan.
            Presenter::EncodeResult er{};
            Presenter::Metal4PresentOutput po{};
            check(!er.skipped && !er.encoded && !po.skipped && !po.encoded, "C31 defaults");
            direct_wire::CbHazardTracker tracker;
            const std::uint64_t bb[1] = {42u};
            const std::span<const std::uint64_t> ids(bb, 1u);
            (void)tracker.planRenderPass(ids, {}, false, false);
            tracker.recordRenderPass(ids, {}, false, false, /*emitFence=*/true);
            (void)tracker.planRenderPass({}, ids, false, false, {}, /*advanceWatermarks=*/false);
            tracker.onCommandBufferCommitted(1u, 0u);
            direct_wire::CbHazardTracker readTracker = tracker;
            const auto nextW = tracker.planRenderPass(ids, {}, false, false);
            const auto nextR = readTracker.planRenderPass({}, ids, false, false);
            check(nextW.hasAnySync() && nextW.needsDeviceVisibility,
                  "C31 uncommitted skipped present keeps write barrier");
            check(nextR.hasAnySync() && nextR.needsDeviceVisibility,
                  "C31 uncommitted skipped present keeps read barrier");
            std::printf("PASS: direct-wire-c31-skipped-present-barrier\n");
          }
          {
            // C12 (orphan-window): failed orphan blit never reports drained.
            Fixture c12Fx;
            auto& q = c12Fx.upper()->queue();
            int early = 0;
            for (int iter = 0; iter < 120; ++iter) {
              q.noteOrphanBlitSubmitted();
              std::atomic<bool> go{false};
              std::atomic<int> ok{0};
              std::thread drainer([&] {
                go.store(true, std::memory_order_release);
                if (q.drainDirectEncodeQueue()) ok.store(1, std::memory_order_release);
              });
              while (!go.load(std::memory_order_acquire))
                std::this_thread::yield();
              std::this_thread::sleep_for(std::chrono::microseconds((iter % 7) * 5));
              q.completeOrphanBlit(false);
              drainer.join();
              early += ok.load(std::memory_order_acquire);
              check(q.recoverDirectEncodeQueueFromFailStop(nullptr, nullptr), "C12 recover");
            }
            check(early == 0, "C12 failed orphan blit must not report drained");
            std::printf("PASS: direct-wire-c12-orphan-window\n");
          }
          {
            // C13 (residency): bounded removal vs submitter race.
            id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
            ResidencySetTracker rt;
            rt.init(metal_base::MtlDeviceRef{reinterpret_cast<obj_handle_t>(dev)});
            id<MTLBuffer> buf = [dev newBufferWithLength:4096 options:0];
            const obj_handle_t h = reinterpret_cast<obj_handle_t>(buf);
            std::atomic<std::uint64_t> go{0u}, done{0u};
            std::atomic<bool> stop{false};
            std::thread submit([&] {
              std::uint64_t seen = 0u;
              while (!stop.load(std::memory_order_acquire)) {
                const std::uint64_t g = go.load(std::memory_order_acquire);
                if (g == seen) continue;
                seen = g;
                for (unsigned i = 0u; i < (g % 97u); ++i) {
                  std::atomic_signal_fence(std::memory_order_relaxed);
                }
                rt.noteSubmittedSeq(g);
                rt.noteRecordingEnded();
                done.store(g, std::memory_order_release);
              }
            });
            std::uint64_t early = 0u;
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
            for (std::uint64_t seq = 1u; std::chrono::steady_clock::now() < end; ++seq) {
              rt.addTransientAllocation(h);
              rt.noteRecordingStarted();
              go.store(seq, std::memory_order_release);
              for (unsigned i = 0u; i < (seq % 89u); ++i) {
                std::atomic_signal_fence(std::memory_order_relaxed);
              }
              rt.removeTransientAllocation(h);
              while (done.load(std::memory_order_acquire) != seq)
                std::this_thread::yield();
              rt.commitIfDirty();
              if (rt.deferredRemovalCountForTest() == 0u) ++early;
              rt.noteCompletedSeq(seq);
              rt.noteCompletedSeq(seq);
              rt.commitIfDirty();
            }
            stop.store(true, std::memory_order_release);
            submit.join();
            check(early == 0u, "C13 residency removal must defer while CB is in flight");
            std::printf("PASS: direct-wire-c13-residency-deferred-removal\n");
          }
          {
            // C18 (managed-race-1024): MANAGED partial lock + ring publish + doorbell.
            Fixture c18Fx;
            constexpr unsigned kBytes = 8u << 20;
            auto* vb = dxmt9c_device_create_vertex_buffer_shared(c18Fx.device, kBytes, 0x8u, 0x44u,
                                                                 1u, nullptr, nullptr);
            check(vb != nullptr, "C18 vb");
            auto publish = [&](const Wire& w) {
              auto& ring = *c18Fx.device->sharedCommandRing;
              auto* hdr = ring.header;
              const auto blob = w.blob();
              const auto seq = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) + 1u;
              const auto idx = static_cast<std::uint32_t>((seq - 1u) % ring.slotCount);
              check(blob.size() <= ring.slotCapacity, "C18 blob fits ring");
              check(__atomic_load_n(&hdr->slots[idx].state, __ATOMIC_ACQUIRE) == 0u, "C18 free");
              std::memcpy(ring.data + static_cast<std::size_t>(idx) * ring.slotCapacity,
                          blob.data(), blob.size());
              auto& m = hdr->slots[idx];
              m.byteSize = static_cast<std::uint32_t>(blob.size());
              m.recordCount = static_cast<std::uint32_t>(w.records.size());
              m.handleCount = static_cast<std::uint32_t>(w.handles.size());
              m.seqToken = seq;
              m.flags = 0u;
              m.producerIdentity = {};
              __atomic_store_n(&m.state, 1u, __ATOMIC_RELEASE);
              __atomic_store_n(&hdr->producerSeq, seq, __ATOMIC_SEQ_CST);
            };
            int stale = 0;
            for (int iter = 0; iter < 60; ++iter) {
              const std::uint32_t want =
                  0xff000000u | (static_cast<std::uint32_t>(iter + 1) * 0x010203u & 0xffffffu);
              const auto verts = Fixture::vertices(want);
              void* p = nullptr;
              check(dxmt9c_buffer_lock(vb, 0u, sizeof(verts), &p, 0u) == 0 && p, "C18 lock0");
              std::memcpy(p, verts.data(), sizeof(verts));
              check(dxmt9c_buffer_unlock(vb) == 0, "C18 unlock0");
              {
                Wire w1;
                bind(w1, c18Fx);
                D9CCommandChunkWireDrawHeader dh{};
                dh.primitiveType = 4u;
                dh.primitiveCount = 1u;
                const auto vbh = w1.handle(vb->wireIdentity);
                w1.record(1u,
                          state(dh, {section(3, D9CCommandChunkWireStreamBinding{
                                                    0u, 1u, vbh, 0u, sizeof(Vertex), 1u, 0u})}));
                c18Fx.commitAsync(w1);
              }
              const std::uint32_t want2 =
                  0xff000000u | (static_cast<std::uint32_t>(iter + 100) * 0x030105u & 0xffffffu);
              const auto verts2 = Fixture::vertices(want2);
              void* p2 = nullptr;
              check(dxmt9c_buffer_lock(vb, 0u, sizeof(verts2), &p2, 0u) == 0 && p2, "C18 lock1");
              std::memcpy(p2, verts2.data(), sizeof(verts2));
              check(dxmt9c_buffer_unlock(vb) == 0, "C18 unlock1");
              void* p3 = nullptr;
              check(dxmt9c_buffer_lock(vb, 4096u, 1024u, &p3, 0u) == 0 && p3, "C18 patch lock");
              std::memset(p3, iter & 0xff, 1024u);
              check(dxmt9c_buffer_unlock(vb) == 0, "C18 patch unlock");
              {
                Wire w2;
                bind(w2, c18Fx);
                clear(w2, 1u, 0xff000000u);
                D9CCommandChunkWireDrawHeader dh{};
                dh.primitiveType = 4u;
                dh.primitiveCount = 1u;
                const auto vbh = w2.handle(vb->wireIdentity);
                w2.record(1u,
                          state(dh, {section(3, D9CCommandChunkWireStreamBinding{
                                                    0u, 1u, vbh, 0u, sizeof(Vertex), 1u, 0u})}));
                publish(w2);
              }
              check(dxmt9c_device_ring_doorbell(c18Fx.device,
                                                D9C_SHARED_COMMAND_RING_DOORBELL_WAKE) == 0,
                    "C18 doorbell");
              check(d3d9::waitForSharedCommandRingIngested(c18Fx.device) == 0, "C18 ingest");
              check(d3d9::drainDirectQueue(c18Fx.device, "C18"), "C18 drain");
              const auto px = c18Fx.pixels();
              std::uint32_t got = 0u;
              std::memcpy(&got, px.data() + (4 * kSize + 4) * 4, 4u);
              if (got != want2) ++stale;
            }
            check(stale == 0, "C18 managed race saw stale vertex color");
            dxmt9c_buffer_release(vb);
            std::printf("PASS: direct-wire-c18-managed-race-doorbell\n");
          }
          {
            // C28: late doorbell / drain after fail-stop must preserve popped MANAGED patches.
            Fixture c28Fx;
            auto& q = c28Fx.upper()->queue();
            constexpr unsigned kBytes = 8u << 20;
            D9CPresentParams pp{};
            pp.backBufferWidth = kSize;
            pp.backBufferHeight = kSize;
            pp.backBufferFormat = 21u;
            pp.windowed = 1u;
            pp.backBufferCount = 1u;
            pp.swapEffect = 1u;
            for (int mode = 0; mode < 4; ++mode) {
              auto* vb = dxmt9c_device_create_vertex_buffer_shared(c28Fx.device, kBytes, 0x8u,
                                                                   0x44u, 1u, nullptr, nullptr);
              check(vb != nullptr, "C28 vb");
              void* p = nullptr;
              check(dxmt9c_buffer_lock(vb, 0u, 256u, &p, 0u) == 0 && p, "C28 init lock");
              std::memset(p, 0x11, 256u);
              check(dxmt9c_buffer_unlock(vb) == 0, "C28 init unlock");
              {
                Wire w;
                bind(w, c28Fx);
                clear(w, 1u, 0xff000000u);
                D9CCommandChunkWireDrawHeader dh{};
                dh.primitiveType = 4u;
                dh.primitiveCount = 1u;
                const auto vbh = w.handle(vb->wireIdentity);
                w.record(1u, state(dh, {section(3, D9CCommandChunkWireStreamBinding{
                                                       0u, 1u, vbh, 0u, sizeof(Vertex), 1u, 0u})}));
                c28Fx.submit(w);
              }
              auto gate = std::make_shared<QueuedPassGate>();
              direct_wire::DirectTextureUploadTask gt{};
              gt.applyCtx = gate.get();
              gt.stateOwner = gate;
              gt.applyFn = &QueuedPassGate::hold;
              check(q.directEncodeQueue().enqueueTextureUpload(std::move(gt), true), "C28 gate");
              while (!gate->entered.load(std::memory_order_acquire))
                std::this_thread::yield();
              {
                Wire w;
                bind(w, c28Fx);
                clear(w, 1u, 0xff000000u);
                D9CCommandChunkWireDrawHeader dh{};
                dh.primitiveType = 4u;
                dh.primitiveCount = 1u;
                const auto vbh = w.handle(vb->wireIdentity);
                w.record(1u, state(dh, {section(3, D9CCommandChunkWireStreamBinding{
                                                       0u, 1u, vbh, 0u, sizeof(Vertex), 1u, 0u})}));
                c28Fx.commitAsync(w);
              }
              void* p2 = nullptr;
              check(dxmt9c_buffer_lock(vb, 4096u, 64u, &p2, 0u) == 0 && p2, "C28 patch lock");
              std::memset(p2, 0x22, 64u);
              check(dxmt9c_buffer_unlock(vb) == 0, "C28 patch unlock");
              if (mode < 2) {
                check(d3d9::flushDirtyManagedBufferPatches(c28Fx.device), "C28 flush");
              }
              q.directEncodeQueue().enterFailStop();
              if (mode % 2 == 0) {
                (void)dxmt9c_device_ring_doorbell(c28Fx.device,
                                                  D9C_SHARED_COMMAND_RING_DOORBELL_WAKE);
              } else {
                (void)d3d9::drainDirectQueue(c28Fx.device, "C28-late");
              }
              gate->go.store(true, std::memory_order_release);
              std::this_thread::sleep_for(std::chrono::milliseconds(20));
              check(dxmt9c_device_reset(c28Fx.device, &pp) == 0, "C28 reset");
              dxmt9c_surface_release(c28Fx.target);
              c28Fx.target = dxmt9c_device_get_render_target(c28Fx.device, 0u, nullptr);
              std::array<std::uint8_t, 64> got{};
              check(dxmt9c_buffer_read_subrange(vb, 4096u, 64u, got.data()) == 0, "C28 read");
              check(got[0] == 0x22 && got[63] == 0x22,
                    "C28 patch survived late flush after fail-stop");
              dxmt9c_buffer_release(vb);
            }
            std::printf("PASS: direct-wire-c28-late-flush-preserves-managed-patch\n");
          }
          {
            // C29: fail-stop recovery replays dropped texture uploads and dirty snapshots.
            Fixture c29Fx;
            auto& q = c29Fx.upper()->queue();
            auto fillSolid = [](D9CTexture* t, std::uint32_t col) {
              D9CLockedRect lr{};
              check(dxmt9c_texture_lock_rect(t, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "C29 lock");
              for (int y = 0; y < 64; ++y) {
                auto* row = reinterpret_cast<std::uint32_t*>(static_cast<std::byte*>(lr.bits) +
                                                             y * lr.pitch);
                for (int x = 0; x < 64; ++x)
                  row[x] = col;
              }
              check(dxmt9c_texture_unlock_rect(t, 0u) == 0, "C29 unlock");
            };
            auto submitUpd = [&](D9CTexture* s, D9CTexture* d, bool async) {
              Wire w;
              const auto sh = w.handle(s->wireIdentity);
              const auto dh = w.handle(d->wireIdentity);
              w.record(D9C_COMMAND_RECORD_UPDATE_TEXTURE, D9CCommandChunkWireUpdateTexture{sh, dh});
              if (async)
                c29Fx.commitAsync(w);
              else
                c29Fx.submit(w);
            };
            D9CPresentParams pp{};
            pp.backBufferWidth = kSize;
            pp.backBufferHeight = kSize;
            pp.backBufferFormat = 21u;
            pp.windowed = 1u;
            pp.backBufferCount = 1u;
            pp.swapEffect = 1u;
            auto* src = dxmt9c_device_create_texture_shared(c29Fx.device, 64u, 64u, 1u, 0u, 21u, 2u,
                                                            nullptr, nullptr);
            auto* dst = dxmt9c_device_create_texture_shared(c29Fx.device, 64u, 64u, 1u, 0u, 21u, 0u,
                                                            nullptr, nullptr);
            fillSolid(src, 0xffff0000u);
            submitUpd(src, dst, false);
            check(d3d9::drainDirectQueue(c29Fx.device, "C29-init"), "C29 init drain");
            auto gate = std::make_shared<QueuedPassGate>();
            direct_wire::DirectTextureUploadTask gt{};
            gt.applyCtx = gate.get();
            gt.stateOwner = gate;
            gt.applyFn = &QueuedPassGate::hold;
            check(q.directEncodeQueue().enqueueTextureUpload(std::move(gt), true), "C29 gate");
            while (!gate->entered.load(std::memory_order_acquire))
              std::this_thread::yield();
            fillSolid(src, 0xff00ff00u);
            submitUpd(src, dst, true);
            q.directEncodeQueue().enterFailStop();
            gate->go.store(true, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            check(dxmt9c_device_reset(c29Fx.device, &pp) == 0, "C29 reset");
            dxmt9c_surface_release(c29Fx.target);
            c29Fx.target = dxmt9c_device_get_render_target(c29Fx.device, 0u, nullptr);
            // Re-issue UpdateTexture alone (no AddDirtyRect / no rewrite).
            submitUpd(src, dst, false);
            check(d3d9::drainDirectQueue(c29Fx.device, "C29-after"), "C29 after drain");
            auto* dstS = dxmt9c_texture_get_surface_level(dst, 0u, nullptr);
            core::ReadbackPixels rb{};
            check(c29Fx.upper()->readbackSurface({.source = dstS->obj->handle()}, rb), "C29 rb");
            std::uint32_t got = 0u;
            std::memcpy(&got, rb.bytes.data() + 8u * rb.pitch + 8u * 4u, 4u);
            check(got == 0xff00ff00u, "C29 dropped upload & dirty snapshot recovered");
            dxmt9c_surface_release(dstS);
            dxmt9c_texture_release(dst);
            dxmt9c_texture_release(src);
            std::printf("PASS: direct-wire-c29-failstop-texture-upload-and-dirty-recovery\n");
          }
          {
            // A24 per-mip verification: 16x16 AUTOGENMIPMAP sampled at LOD 0..4 via texldl.
            auto* tex = dxmt9c_device_create_texture_shared(w2Fx.device, 16u, 16u, 0u, 0x400u, 21u,
                                                            1u, nullptr, nullptr);
            check(tex != nullptr, "A24p tex");
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(tex, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "A24p lock");
            for (int y = 0; y < 16; ++y) {
              auto* row =
                  reinterpret_cast<std::uint32_t*>(static_cast<std::byte*>(lr.bits) + y * lr.pitch);
              for (int x = 0; x < 16; ++x) {
                row[x] = (y < 8) ? (x < 8 ? 0xffff0000u : 0xff00ff00u)
                                 : (x < 8 ? 0xff0000ffu : 0xffffffffu);
              }
            }
            check(dxmt9c_texture_unlock_rect(tex, 0u) == 0, "A24p unlock");
            check(dxmt9c_texture_generate_mip_sublevels(tex) == 0, "A24p genmips");
            auto* psLod = makePs({0xffff0300u, 0x0200001fu, 0x80000005u, 0x900f0000u, 0x0200001fu,
                                  0x90000000u, 0xa00f0800u, 0x0300005fu /*texldl*/, 0x800f0800u,
                                  0x90e40000u, 0xa0e40800u, 0x0000ffffu});
            auto sampleAt = [&](float u, float v, float lod) {
              Wire w;
              const auto rtH = w.handle(w2Rt->wireIdentity);
              const auto texH = w.handle(tex->wireIdentity);
              const auto psH = w.handle(psLod->wireIdentity);
              w.record(
                  28u,
                  state({},
                        {section(2u, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                         arraySection(4u,
                                      std::array<D9CCommandChunkWireShaderBinding, 2>{
                                          {{0, 1, kNull, 0}, {1, 1, psH, 0}}}),
                         section(5u,
                                 D9CCommandChunkWireVertexInput{1, 0, 0x104u | (2u << 16u), kNull}),
                         section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                         section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                         section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                         arraySection(
                             1u, std::array<D9CCommandChunkWireRenderState, 2>{{{7, 0}, {22, 1}}}),
                         arraySection(14u, std::array<D9CDrawPacketSamplerState, 4>{
                                               {{0, 5, 1}, {0, 6, 1}, {0, 7, 1}, {0, 8, 0u}}})}));
              clear(w, 1u, 0u);
              drawQuadUp(w, 0.f, {u, v, 0.f, lod}, {u, v, 0.f, lod});
              w2Fx.submit(w);
              return readW2Px(w2Rt, 8u, 8u);
            };
            for (int lod = 0; lod <= 3; ++lod) {
              const float fl = static_cast<float>(lod);
              check(sampleAt(0.25f, 0.25f, fl) == 0xffff0000u, "A24p TL");
              check(sampleAt(0.75f, 0.25f, fl) == 0xff00ff00u, "A24p TR");
              check(sampleAt(0.25f, 0.75f, fl) == 0xff0000ffu, "A24p BL");
              check(sampleAt(0.75f, 0.75f, fl) == 0xffffffffu, "A24p BR");
            }
            const std::uint32_t mip4 = sampleAt(0.5f, 0.5f, 4.0f);
            check(nearCh((mip4 >> 16u) & 0xffu, 128u, 4) && nearCh((mip4 >> 8u) & 0xffu, 128u, 4) &&
                      nearCh(mip4 & 0xffu, 128u, 4),
                  "A24p mip4 average");
            dxmt9c_shader_release(psLod);
            dxmt9c_texture_release(tex);
            std::printf("PASS: direct-wire-a24-autogen-per-mip-values\n");
          }
          {
            // A28/A29: buffer read_subrange after DYNAMIC DISCARD/NOOVERWRITE and with held MANAGED lock.
            auto* dvb = dxmt9c_device_create_vertex_buffer_shared(w2Fx.device, 4096u, 0x208u, 0u,
                                                                  0u, nullptr, nullptr);
            check(dvb != nullptr, "A28 dyn VB");
            void* p = nullptr;
            check(dxmt9c_buffer_lock(dvb, 0u, 256u, &p, 0x2000u) == 0 && p, "A28 discard lock");
            std::memset(p, 0x5a, 256u);
            check(dxmt9c_buffer_unlock(dvb) == 0, "A28 discard unlock");
            {
              Wire w;
              bind(w, w2Fx);
              D9CCommandChunkWireDrawHeader dh{};
              dh.primitiveType = 4u;
              dh.primitiveCount = 1u;
              const auto vbh = w.handle(dvb->wireIdentity);
              w.record(1u, state(dh, {section(3, D9CCommandChunkWireStreamBinding{
                                                     0u, 1u, vbh, 0u, sizeof(Vertex), 1u, 0u})}));
              w2Fx.commitAsync(w);
            }
            void* p2 = nullptr;
            check(dxmt9c_buffer_lock(dvb, 2048u, 64u, &p2, 0x1000u) == 0 && p2, "A28 noow lock");
            std::memset(p2, 0xa5, 64u);
            check(dxmt9c_buffer_unlock(dvb) == 0, "A28 noow unlock");
            std::array<std::uint8_t, 64> r0{}, r1{};
            check(dxmt9c_buffer_read_subrange(dvb, 0u, 64u, r0.data()) == 0, "A28 rb0");
            check(dxmt9c_buffer_read_subrange(dvb, 2048u, 64u, r1.data()) == 0, "A28 rb1");
            check(r0[0] == 0x5a && r1[0] == 0xa5, "A28 read_subrange saw fresh DYNAMIC bytes");
            dxmt9c_buffer_release(dvb);

            auto* mvb = dxmt9c_device_create_vertex_buffer_shared(w2Fx.device, 4096u, 0u, 0u, 1u,
                                                                  nullptr, nullptr);
            void* pm = nullptr;
            check(dxmt9c_buffer_lock(mvb, 0u, 4096u, &pm, 0u) == 0 && pm, "A29 init lock");
            std::memset(pm, 0x33, 4096u);
            check(dxmt9c_buffer_unlock(mvb) == 0, "A29 init unlock");
            void* held = nullptr;
            check(dxmt9c_buffer_lock(mvb, 1024u, 256u, &held, 0u) == 0 && held, "A29 held lock");
            std::array<std::uint8_t, 64> rm{};
            check(dxmt9c_buffer_read_subrange(mvb, 0u, 64u, rm.data()) == 0, "A29 read");
            std::memset(held, 0x77, 256u);
            check(dxmt9c_buffer_unlock(mvb) == 0, "A29 held unlock");
            std::array<std::uint8_t, 64> rh{};
            check(dxmt9c_buffer_read_subrange(mvb, 1024u, 64u, rh.data()) == 0, "A29 rb held");
            check(rm[0] == 0x33 && rh[0] == 0x77, "A29 held app lock preserved");
            dxmt9c_buffer_release(mvb);
            std::printf("PASS: direct-wire-a28-a29-buffer-read-subrange\n");
          }
          {
            // A45: DXT1 and DXT5 DEFAULT offscreen surface LockRect block readback.
            struct DxtCase {
              std::uint32_t fmt;
              std::uint32_t blockBytes;
            };
            for (const DxtCase dc :
                 {DxtCase{0x31545844u /*DXT1*/, 8u}, DxtCase{0x35545844u /*DXT5*/, 16u}}) {
              auto* sys = dxmt9c_device_create_texture_shared(w2Fx.device, 16u, 16u, 1u, 0u, dc.fmt,
                                                              2u, nullptr, nullptr);
              auto* off = dxmt9c_device_create_offscreen_surface(w2Fx.device, 16u, 16u, dc.fmt, 0u,
                                                                 nullptr, nullptr);
              check(sys && off, "A45 alloc");
              const std::uint32_t rowBytes = 4u * dc.blockBytes;
              std::vector<std::uint8_t> expected(4u * rowBytes);
              for (std::size_t i = 0u; i < expected.size(); ++i) {
                expected[i] = static_cast<std::uint8_t>((i * 37u + 13u) & 0xffu);
              }
              D9CLockedRect slr{};
              check(dxmt9c_texture_lock_rect(sys, 0u, &slr, nullptr, 0u) == 0 && slr.bits,
                    "A45 sys lock");
              for (int y = 0; y < 4; ++y) {
                std::memcpy(static_cast<std::byte*>(slr.bits) + y * slr.pitch,
                            expected.data() + y * rowBytes, rowBytes);
              }
              check(dxmt9c_texture_unlock_rect(sys, 0u) == 0, "A45 sys unlock");
              auto* srcS = dxmt9c_texture_get_surface_level(sys, 0u, nullptr);
              Wire w;
              const auto sh = w.handle(srcS->wireIdentity);
              const auto dh = w.handle(off->wireIdentity);
              w.record(D9C_COMMAND_RECORD_UPDATE_SURFACE,
                       D9CCommandChunkWireUpdateSurface{sh, dh, 0u, 0u, {}, {}});
              w2Fx.submit(w);
              D9CLockedRect dlr{};
              check(dxmt9c_surface_lock_rect(off, &dlr, nullptr, 0x10u) == 0 && dlr.bits,
                    "A45 off lock");
              for (int y = 0; y < 4; ++y) {
                check(std::memcmp(static_cast<const std::byte*>(dlr.bits) + y * dlr.pitch,
                                  expected.data() + y * rowBytes, rowBytes) == 0,
                      "A45 DXT offscreen readback bytes match source");
              }
              check(dxmt9c_surface_unlock_rect(off) == 0, "A45 off unlock");
              dxmt9c_surface_release(srcS);
              dxmt9c_surface_release(off);
              dxmt9c_texture_release(sys);
            }
            std::printf("PASS: direct-wire-a45-dxt-offscreen-readback\n");
          }
          {
            // A48 + A33: two disjoint dirty rects must not copy the center between them.
            auto* a = dxmt9c_device_create_texture_shared(w2Fx.device, 64u, 64u, 1u, 0u, 21u, 2u,
                                                          nullptr, nullptr);
            auto* b = dxmt9c_device_create_texture_shared(w2Fx.device, 64u, 64u, 1u, 0u, 21u, 2u,
                                                          nullptr, nullptr);
            auto* x = dxmt9c_device_create_texture_shared(w2Fx.device, 64u, 64u, 1u, 0u, 21u, 0u,
                                                          nullptr, nullptr);
            auto fillRect = [](D9CTexture* t, const D9CRect* rc, std::uint32_t col) {
              D9CLockedRect lr{};
              check(dxmt9c_texture_lock_rect(t, 0u, &lr, rc, 0u) == 0 && lr.bits, "A48 lock");
              const int w = rc ? (rc->right - rc->left) : 64;
              const int h = rc ? (rc->bottom - rc->top) : 64;
              for (int y = 0; y < h; ++y) {
                auto* row = reinterpret_cast<std::uint32_t*>(static_cast<std::byte*>(lr.bits) +
                                                             y * lr.pitch);
                for (int px = 0; px < w; ++px)
                  row[px] = col;
              }
              check(dxmt9c_texture_unlock_rect(t, 0u) == 0, "A48 unlock");
            };
            auto upd = [&](D9CTexture* s, D9CTexture* d) {
              Wire w;
              const auto sh = w.handle(s->wireIdentity);
              const auto dh = w.handle(d->wireIdentity);
              w.record(D9C_COMMAND_RECORD_UPDATE_TEXTURE, D9CCommandChunkWireUpdateTexture{sh, dh});
              w2Fx.submit(w);
            };
            fillRect(a, nullptr, 0xffff0000u);
            upd(a, x);
            fillRect(b, nullptr, 0xff00ff00u);
            upd(b, x);
            const D9CRect r0{0, 0, 8, 8};
            const D9CRect r1{56, 56, 64, 64};
            fillRect(a, &r0, 0xffffff00u);
            fillRect(a, &r1, 0xffffff00u);
            check(dxmt9c_texture_add_dirty_subresource_box(a, 0u, 0u, 1u, 0u, 0u, 0u, 8u, 8u, 1u) ==
                      0,
                  "A33 dirty box");
            check(dxmt9c_texture_add_dirty_box(a, 0u, 1u, 56u, 56u, 0u, 64u, 64u, 1u) == 0,
                  "A33 dirty box 2");
            upd(a, x);
            auto* xs = dxmt9c_texture_get_surface_level(x, 0u, nullptr);
            check(readW2Px(xs, 2u, 2u) == 0xffffff00u && readW2Px(xs, 60u, 60u) == 0xffffff00u &&
                      readW2Px(xs, 32u, 32u) == 0xff00ff00u,
                  "A48 disjoint dirty rects preserve center pixel");
            dxmt9c_surface_release(xs);
            dxmt9c_texture_release(x);
            dxmt9c_texture_release(b);
            dxmt9c_texture_release(a);
            std::printf("PASS: direct-wire-a48-a33-disjoint-dirty-rects\n");
          }
          {
            // C40: WoW64 widened NOOVERWRITE sync fallback lock on DYNAMIC|WRITEONLY
            // must preserve bytes outside the app-written slice.
            Fixture c40Fx;
            constexpr std::uint32_t kBufBytes = 65536u;
            auto* vb = dxmt9c_device_create_vertex_buffer_shared(c40Fx.device, kBufBytes, 0x208u,
                                                                 0u, 0u, nullptr, nullptr);
            check(vb != nullptr, "C40 dyn wo VB");
            void* initPtr = nullptr;
            check(dxmt9c_buffer_lock(vb, 0u, kBufBytes, &initPtr, 0x2000u /*DISCARD*/) == 0 &&
                      initPtr,
                  "C40 init lock");
            std::memset(initPtr, 0x5a, kBufBytes);
            check(dxmt9c_buffer_unlock(vb) == 0, "C40 init unlock");
            vm_address_t block = 0;
            check(vm_allocate(mach_task_self(), &block, kBufBytes, VM_FLAGS_ANYWHERE) == 0,
                  "C40 vm_allocate");
            std::memset(reinterpret_cast<void*>(block), 0x11, kBufBytes);
            vb->wow64Lock.shadow.ptr = reinterpret_cast<void*>(block);
            vb->wow64Lock.shadow.size = kBufBytes;
            {
              d3d9::devicec::ScopedWow64ClientCall wow;
              void* p = nullptr;
              check(dxmt9c_buffer_lock(vb, 0u, kBufBytes, &p, 0x1000u /*NOOVERWRITE*/) == 0 && p,
                    "C40 widened NOOVERWRITE lock");
              check(p == reinterpret_cast<void*>(block), "C40 used injected shadow");
              std::memset(p, 0xa5, 64u);
              check(dxmt9c_buffer_unlock(vb) == 0, "C40 unlock");
            }
            vb->wow64Lock.shadow.ptr = nullptr;
            vb->wow64Lock.shadow.size = 0u;
            vm_deallocate(mach_task_self(), block, kBufBytes);
            std::array<std::uint8_t, 64> head{}, tail{};
            check(dxmt9c_buffer_read_subrange(vb, 0u, 64u, head.data()) == 0, "C40 rb head");
            check(dxmt9c_buffer_read_subrange(vb, 64u, 64u, tail.data()) == 0, "C40 rb tail");
            check(head[0] == 0xa5 && head[63] == 0xa5 && tail[0] == 0x5a && tail[63] == 0x5a,
                  "C40 widened WoW64 NOOVERWRITE preserved unwritten bytes");
            dxmt9c_buffer_release(vb);
            std::printf("PASS: direct-wire-c40-wow64-nooverwrite-shadow\n");
          }
          {
            // A63: readbackManagedTextureLevel called on the direct encode thread
            // must flush the open CB directly and return without self-deadlocking.
            Fixture a63Fx;
            auto& q = a63Fx.upper()->queue();
            auto* tex = dxmt9c_device_create_texture_shared(a63Fx.device, 32u, 32u, 1u, 0u, 21u,
                                                            1u /*MANAGED*/, nullptr, nullptr);
            check(tex && tex->obj, "A63 managed tex");
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(tex, 0u, &lr, nullptr, 0u) == 0 && lr.bits, "A63 lock");
            std::memset(lr.bits, 0x3c, static_cast<std::size_t>(lr.pitch) * 32u);
            check(dxmt9c_texture_unlock_rect(tex, 0u) == 0, "A63 unlock");
            check(d3d9::drainDirectQueue(a63Fx.device, "A63-init"), "A63 init drain");
            struct A63Ctx {
              CommandQueue* q = nullptr;
              core::TextureHandle h{};
              std::atomic<bool> done{false};
              std::atomic<bool> ok{false};
            };
            auto ctx = std::make_shared<A63Ctx>();
            ctx->q = &q;
            ctx->h = tex->obj->handle();
            direct_wire::DirectTextureUploadTask task{};
            task.applyCtx = ctx.get();
            task.stateOwner = ctx;
            task.applyFn = [](void*) noexcept { return true; };
            task.inlineApplyFn = [](void* raw, direct_wire::DirectInlineTextureEncodeFn,
                                    void*) noexcept -> bool {
              auto* c = static_cast<A63Ctx*>(raw);
              std::vector<std::uint8_t> buf(32u * 32u * 4u, 0u);
              const bool rbOk =
                  c->q->readbackManagedTextureLevel(c->h, 0u, 32u, 32u, 1u, 32u * 4u, 0u, buf);
              c->ok.store(rbOk && buf[0] == 0x3c, std::memory_order_release);
              c->done.store(true, std::memory_order_release);
              return rbOk;
            };
            check(q.directEncodeQueue().enqueueTextureUpload(std::move(task), true), "A63 enqueue");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!ctx->done.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) {
              std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            check(ctx->done.load(std::memory_order_acquire) &&
                      ctx->ok.load(std::memory_order_acquire),
                  "A63 readbackManagedTextureLevel on encode thread succeeded without deadlock");
            dxmt9c_texture_release(tex);
            std::printf("PASS: direct-wire-a63-encode-thread-readback\n");
          }
          {
            // C34: orphan inline upload adopted by an unrelated chunk must bump
            // lastUsedSeqId so a subsequent Fast Path A CPU write cannot race the blit.
            // Use 128x128 RGBA8 (64 KiB > 32 KiB) so encodeInlineTextureUpload takes
            // Fast Path B (GPU ring blit on an orphan CB) instead of Fast Path A CPU copy.
            Fixture c34Fx;
            auto& q = c34Fx.upper()->queue();
            auto* tex = dxmt9c_device_create_texture_shared(c34Fx.device, 128u, 128u, 1u, 0u, 21u,
                                                            1u /*MANAGED*/, nullptr, nullptr);
            check(tex && tex->obj, "C34 tex");
            const auto h = tex->obj->handle();
            auto initBuf = std::vector<std::uint8_t>(128u * 128u * 4u, 0x11);
            struct C34Upload {
              core::TextureHandle h{};
              std::vector<std::uint8_t> bytes;
            };
            auto up = std::make_shared<C34Upload>();
            up->h = h;
            up->bytes = initBuf;
            direct_wire::DirectTextureUploadTask t{};
            t.applyCtx = up.get();
            t.stateOwner = up;
            t.applyFn = [](void*) noexcept { return true; };
            t.inlineApplyFn = [](void* raw, direct_wire::DirectInlineTextureEncodeFn fn,
                                 void* enc) noexcept -> bool {
              auto* u = static_cast<C34Upload*>(raw);
              return fn(enc, u->h, 0u, 128u, 128u, 1u, 128u * 4u, 0u, u->bytes.data(),
                        u->bytes.size());
            };
            check(q.directEncodeQueue().enqueueTextureUpload(std::move(t), true), "C34 enqueue");
            // Submit an unrelated chunk that does not reference `tex`.
            Wire w;
            clear(w, 1u, 0xff000000u);
            c34Fx.commitAsync(w);
            check(d3d9::drainDirectQueue(c34Fx.device, "C34-adopt"), "C34 adopt drain");
            const auto* rec = q.pool().findTexture(h.value);
            check(rec && rec->lastUsedSeqId > 0u,
                  "C34 adopted orphan upload stamped texture lastUsedSeqId");
            dxmt9c_texture_release(tex);
            std::printf("PASS: direct-wire-c34-orphan-adopt-seq-stamp\n");
          }
          {
            // C35: fail-stopped device with a queued texture upload must let
            // dxmt9c_texture_release return immediately instead of hanging.
            Fixture c35Fx;
            auto& q = c35Fx.upper()->queue();
            auto* tex = dxmt9c_device_create_texture_shared(c35Fx.device, 32u, 32u, 1u, 0u, 21u,
                                                            1u /*MANAGED*/, nullptr, nullptr);
            check(tex != nullptr, "C35 tex");
            auto sync = tex->ensureUploadSync();
            sync->markPending(0u);
            q.directEncodeQueue().enterFailStop();
            const auto start = std::chrono::steady_clock::now();
            dxmt9c_texture_release(tex);
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count();
            check(elapsedMs < 1000, "C35 release returned promptly on fail-stop");
            sync->markCompleted(0u);
            // A65: fail-stopped Ex device keeps TestCooperativeLevel=D3D_OK and reports
            // DEVICELOST via CheckDeviceState; non-Ex devices are verified in W2.1 below.
            check(dxmt9c_device_test_cooperative_level(c35Fx.device) == 0,
                  "A65 fail-stopped Ex TestCooperativeLevel stays D3D_OK");
            check(dxmt9c_device_check_device_state(c35Fx.device, 0u) ==
                      static_cast<int32_t>(core::D3DERR_DEVICELOST),
                  "A65 fail-stopped Ex CheckDeviceState reports DEVICELOST");
            std::printf("PASS: direct-wire-c35-failstop-release-and-a65-tcl\n");
          }
          {
            // C36: repeated orphan-CB uploads without chunk commits must reclaim
            // staging ring spans/segments instead of leaking unboundedly.
            Fixture c36Fx;
            auto& q = c36Fx.upper()->queue();
            id<MTLDevice> mtlDev = metal_direct::mtlDevice(q.device());
            auto* tex = dxmt9c_device_create_texture_shared(c36Fx.device, 1024u, 512u, 1u, 0u, 21u,
                                                            1u /*MANAGED*/, nullptr, nullptr);
            check(tex && tex->obj, "C36 tex");
            struct C36Upload {
              core::TextureHandle h{};
              std::vector<std::uint8_t> bytes;
            };
            auto up = std::make_shared<C36Upload>();
            up->h = tex->obj->handle();
            up->bytes.assign(1024u * 512u * 4u, 0x42);
            const std::uint64_t baseAlloc = [mtlDev currentAllocatedSize];
            for (int iter = 0; iter < 40; ++iter) {
              direct_wire::DirectTextureUploadTask t{};
              t.applyCtx = up.get();
              t.stateOwner = up;
              t.applyFn = [](void*) noexcept { return true; };
              t.inlineApplyFn = [](void* raw, direct_wire::DirectInlineTextureEncodeFn fn,
                                   void* enc) noexcept -> bool {
                auto* u = static_cast<C36Upload*>(raw);
                return fn(enc, u->h, 0u, 1024u, 512u, 1u, 1024u * 4u, 0u, u->bytes.data(),
                          u->bytes.size());
              };
              check(q.directEncodeQueue().enqueueTextureUpload(std::move(t), true), "C36 enqueue");
              check(d3d9::drainDirectQueue(c36Fx.device, "C36-drain"), "C36 drain");
            }
            const std::uint64_t endAlloc = [mtlDev currentAllocatedSize];
            const std::uint64_t growth = endAlloc > baseAlloc ? (endAlloc - baseAlloc) : 0u;
            check(growth < 48ull * 1024ull * 1024ull,
                  "C36 orphan uploads did not leak staging memory unboundedly");
            dxmt9c_texture_release(tex);
            std::printf("PASS: direct-wire-c36-orphan-ring-reclaim\n");
          }
          {
            // A65: DXT1 GetRenderTargetData (READBACK) preserves block bytes and device health.
            constexpr std::uint32_t kDxt1 = 0x31545844u;
            auto* srcTex = dxmt9c_device_create_texture_shared(w2Fx.device, 16u, 16u, 1u, 0u, kDxt1,
                                                               0u /*DEFAULT*/, nullptr, nullptr);
            auto* sysTex = dxmt9c_device_create_texture_shared(w2Fx.device, 16u, 16u, 1u, 0u, kDxt1,
                                                               2u /*SYSTEMMEM*/, nullptr, nullptr);
            auto* dstOff = dxmt9c_device_create_offscreen_surface(
                w2Fx.device, 16u, 16u, kDxt1, 2u /*SYSTEMMEM*/, nullptr, nullptr);
            check(srcTex && sysTex && dstOff, "A65 dxt alloc");
            std::vector<std::uint8_t> expected(4u * 32u);
            for (std::size_t i = 0u; i < expected.size(); ++i) {
              expected[i] = static_cast<std::uint8_t>((i * 19u + 7u) & 0xffu);
            }
            D9CLockedRect slr{};
            check(dxmt9c_texture_lock_rect(sysTex, 0u, &slr, nullptr, 0u) == 0 && slr.bits,
                  "A65 sys lock");
            for (int y = 0; y < 4; ++y) {
              std::memcpy(static_cast<std::byte*>(slr.bits) + y * slr.pitch,
                          expected.data() + y * 32u, 32u);
            }
            check(dxmt9c_texture_unlock_rect(sysTex, 0u) == 0, "A65 sys unlock");
            auto* srcS = dxmt9c_texture_get_surface_level(srcTex, 0u, nullptr);
            auto* sysS = dxmt9c_texture_get_surface_level(sysTex, 0u, nullptr);
            {
              Wire w;
              const auto sh = w.handle(sysS->wireIdentity);
              const auto dh = w.handle(srcS->wireIdentity);
              w.record(D9C_COMMAND_RECORD_UPDATE_SURFACE,
                       D9CCommandChunkWireUpdateSurface{sh, dh, 0u, 0u, {}, {}});
              w2Fx.submit(w);
            }
            {
              Wire w;
              const auto sh = w.handle(srcS->wireIdentity);
              const auto dh = w.handle(dstOff->wireIdentity);
              w.record(D9C_COMMAND_RECORD_READBACK, D9CCommandChunkWireReadback{sh, dh});
              w2Fx.submit(w);
            }
            D9CLockedRect dlr{};
            check(dxmt9c_surface_lock_rect(dstOff, &dlr, nullptr, 0x10u) == 0 && dlr.bits,
                  "A65 dst lock");
            for (int y = 0; y < 4; ++y) {
              check(std::memcmp(static_cast<const std::byte*>(dlr.bits) + y * dlr.pitch,
                                expected.data() + y * 32u, 32u) == 0,
                    "A65 DXT1 READBACK bytes match source");
            }
            check(dxmt9c_surface_unlock_rect(dstOff) == 0, "A65 dst unlock");
            check(dxmt9c_device_test_cooperative_level(w2Fx.device) == 0,
                  "A65 device stays healthy after DXT1 readback");
            dxmt9c_surface_release(sysS);
            dxmt9c_surface_release(srcS);
            dxmt9c_surface_release(dstOff);
            dxmt9c_texture_release(sysTex);
            dxmt9c_texture_release(srcTex);
            std::printf("PASS: direct-wire-a65-dxt1-readback\n");
          }
          {
            // A67/R39: StretchRect render path honors D3D9 channel swizzles.
            auto testStretchFmt = [&](std::uint32_t fmt, const void* pixelBytes,
                                      std::size_t pixelSize, std::uint32_t expectedArgb,
                                      const char* label) {
              auto* src = dxmt9c_device_create_offscreen_surface(w2Fx.device, 8u, 8u, fmt, 0u,
                                                                 nullptr, nullptr);
              auto* dst = dxmt9c_device_create_render_target(w2Fx.device, 8u, 8u, 21u, 0u, 0u, 0u,
                                                             nullptr, nullptr);
              check(src && dst, label);
              D9CLockedRect lr{};
              check(dxmt9c_surface_lock_rect(src, &lr, nullptr, 0u) == 0 && lr.bits, label);
              for (int y = 0; y < 8; ++y) {
                auto* row = static_cast<std::byte*>(lr.bits) + y * lr.pitch;
                for (int x = 0; x < 8; ++x) {
                  std::memcpy(row + static_cast<std::size_t>(x) * pixelSize, pixelBytes, pixelSize);
                }
              }
              check(dxmt9c_surface_unlock_rect(src) == 0, label);
              Wire w;
              const auto sh = w.handle(src->wireIdentity);
              const auto dh = w.handle(dst->wireIdentity);
              w.record(D9C_COMMAND_RECORD_STRETCH_RECT,
                       D9CCommandChunkWireStretchRect{sh, dh, 0u, 0u, 1u, 0u, {}, {}});
              w2Fx.submit(w);
              const std::uint32_t got = readW2Px(dst, 4u, 4u);
              check(got == expectedArgb, label);
              dxmt9c_surface_release(dst);
              dxmt9c_surface_release(src);
            };
            const std::uint32_t x8 = 0x00336699u;
            testStretchFmt(22u /*X8R8G8B8*/, &x8, 4u, 0xff336699u, "A67/R39 X8R8G8B8 alpha=ff");
            const std::uint16_t a4 = 0x9836u;
            testStretchFmt(26u /*A4R4G4B4*/, &a4, 2u, 0x99883366u, "A67/R39 A4R4G4B4");
            const std::uint8_t l8 = 0x66u;
            testStretchFmt(50u /*L8*/, &l8, 1u, 0xff666666u, "A67/R39 L8");
            const std::uint16_t a8l8 = 0x8066u;
            testStretchFmt(51u /*A8L8*/, &a8l8, 2u, 0x80666666u, "A67/R39 A8L8");
            const std::uint16_t r16f = 0x3400u;  // 0.25f -> ~64
            {
              auto* src = dxmt9c_device_create_offscreen_surface(w2Fx.device, 8u, 8u, 111u /*R16F*/,
                                                                 0u, nullptr, nullptr);
              auto* dst = dxmt9c_device_create_render_target(w2Fx.device, 8u, 8u, 21u, 0u, 0u, 0u,
                                                             nullptr, nullptr);
              check(src && dst, "A67/R39 R16F alloc");
              D9CLockedRect lr{};
              check(dxmt9c_surface_lock_rect(src, &lr, nullptr, 0u) == 0 && lr.bits,
                    "A67/R39 R16F lock");
              for (int y = 0; y < 8; ++y) {
                auto* row = reinterpret_cast<std::uint16_t*>(static_cast<std::byte*>(lr.bits) +
                                                             y * lr.pitch);
                for (int x = 0; x < 8; ++x)
                  row[x] = r16f;
              }
              check(dxmt9c_surface_unlock_rect(src) == 0, "A67/R39 R16F unlock");
              Wire w;
              const auto sh = w.handle(src->wireIdentity);
              const auto dh = w.handle(dst->wireIdentity);
              w.record(D9C_COMMAND_RECORD_STRETCH_RECT,
                       D9CCommandChunkWireStretchRect{sh, dh, 0u, 0u, 1u, 0u, {}, {}});
              w2Fx.submit(w);
              const std::uint32_t got = readW2Px(dst, 4u, 4u);
              check(nearCh((got >> 16u) & 0xffu, 64u, 2) && ((got >> 8u) & 0xffu) == 255u &&
                        (got & 0xffu) == 255u && ((got >> 24u) & 0xffu) == 255u,
                    "A67/R39 R16F expands missing channels to 1");
              dxmt9c_surface_release(dst);
              dxmt9c_surface_release(src);
            }
            const std::uint16_t g16r16f[2] = {0x3400u /*0.25f*/, 0x3800u /*0.5f*/};
            {
              auto* src = dxmt9c_device_create_offscreen_surface(
                  w2Fx.device, 8u, 8u, 112u /*G16R16F*/, 0u, nullptr, nullptr);
              auto* dst = dxmt9c_device_create_render_target(w2Fx.device, 8u, 8u, 21u, 0u, 0u, 0u,
                                                             nullptr, nullptr);
              check(src && dst, "A67/R39 G16R16F alloc");
              D9CLockedRect lr{};
              check(dxmt9c_surface_lock_rect(src, &lr, nullptr, 0u) == 0 && lr.bits,
                    "A67/R39 G16R16F lock");
              for (int y = 0; y < 8; ++y) {
                auto* row = static_cast<std::byte*>(lr.bits) + y * lr.pitch;
                for (int x = 0; x < 8; ++x)
                  std::memcpy(row + x * 4, g16r16f, 4u);
              }
              check(dxmt9c_surface_unlock_rect(src) == 0, "A67/R39 G16R16F unlock");
              Wire w;
              const auto sh = w.handle(src->wireIdentity);
              const auto dh = w.handle(dst->wireIdentity);
              w.record(D9C_COMMAND_RECORD_STRETCH_RECT,
                       D9CCommandChunkWireStretchRect{sh, dh, 0u, 0u, 1u, 0u, {}, {}});
              w2Fx.submit(w);
              const std::uint32_t got = readW2Px(dst, 4u, 4u);
              check(nearCh((got >> 16u) & 0xffu, 64u, 2) && nearCh((got >> 8u) & 0xffu, 128u, 2) &&
                        (got & 0xffu) == 255u && ((got >> 24u) & 0xffu) == 255u,
                    "A67/R39 G16R16F expands missing channels to 1");
              dxmt9c_surface_release(dst);
              dxmt9c_surface_release(src);
            }
            std::printf("PASS: direct-wire-a67-r39-stretchrect-swizzles\n");
          }
          {
            // R37: float RT sampled via vertex shader texldl (slot 16 / vs s0)
            // must expand missing channels to 1.0 instead of 0.0 on both backends.
            auto* vsSample =
                makeVs({0xfffe0300u, 0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
                        0x0200001fu, 0x80000005u, 0x900f0001u,               // dcl_texcoord0 v1
                        0x0200001fu, 0x90000000u, 0xa00f0800u,               // dcl_2d s0
                        0x0200001fu, 0x80000000u, 0xe00f0000u,               // dcl_position o0
                        0x0200001fu, 0x8000000au, 0xe00f0001u,               // dcl_color0 o1
                        0x02000001u, 0xe00f0000u, 0x90e40000u,               // mov o0, v0
                        0x0300005fu, 0xe00f0001u, 0x90e40001u, 0xa0e40800u, 0x0000ffffu});
            auto* psPass =
                makePs({0xffff0300u, 0x0200001fu, 0x8000000au, 0x900f0000u,  // dcl_color0 v0
                        0x02000001u, 0x800f0800u, 0x90e40000u,               // mov oC0, v0
                        0x0000ffffu});
            const D9CVertexElement elems[3] = {
                {0u, 0u, 3u /*FLOAT4*/, 0u, 0u /*POS*/, 0u},
                {0u, 16u, 3u /*FLOAT4*/, 0u, 5u /*TEXCOORD*/, 0u},
                {0xffu, 0u, 17u /*UNUSED*/, 0u, 0u, 0u},
            };
            auto* decl = dxmt9c_device_create_vertex_declaration(w2Fx.device, elems, nullptr);
            check(vsSample && psPass && decl, "R37 shaders/decl");
            for (const std::uint32_t fmt : {111u /*R16F*/, 112u /*G16R16F*/}) {
              auto* ft = dxmt9c_device_create_texture_shared(
                  w2Fx.device, 8u, 8u, 1u, 1u /*RENDERTARGET*/, fmt, 0u, nullptr, nullptr);
              check(ft != nullptr, "R37 float RT texture");
              auto* fs = dxmt9c_texture_get_surface_level(ft, 0u, nullptr);
              {
                Wire w;
                const auto fsh = w.handle(fs->wireIdentity);
                w.record(
                    28u,
                    state({}, {section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, fsh, 0}),
                               section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull})}));
                clear(w, 1u, 0xff408040u);
                w2Fx.submit(w);
              }
              {
                Wire w;
                const auto rtH = w.handle(w2Rt->wireIdentity);
                const auto texH = w.handle(ft->wireIdentity);
                const auto vsH = w.handle(vsSample->wireIdentity);
                const auto psH = w.handle(psPass->wireIdentity);
                const auto declH = w.handle(decl->wireIdentity);
                D9CCommandChunkWireDrawHeader dh{};
                dh.primitiveType = 4u;
                dh.primitiveCount = 2u;
                dh.stride = 8u * sizeof(float);
                std::array<float, 48> v{
                    -1.f, -1.f, 0.f, 1.f, 0.5f, 0.5f, 0.f, 0.f, 1.f,  -1.f, 0.f, 1.f,
                    0.5f, 0.5f, 0.f, 0.f, -1.f, 1.f,  0.f, 1.f, 0.5f, 0.5f, 0.f, 0.f,
                    -1.f, 1.f,  0.f, 1.f, 0.5f, 0.5f, 0.f, 0.f, 1.f,  -1.f, 0.f, 1.f,
                    0.5f, 0.5f, 0.f, 0.f, 1.f,  1.f,  0.f, 1.f, 0.5f, 0.5f, 0.f, 0.f,
                };
                w.record(
                    28u,
                    state(
                        {},
                        {section(2u, D9CCommandChunkWireTextureBinding{16u, 1u, texH, 0u}),
                         arraySection(4u,
                                      std::array<D9CCommandChunkWireShaderBinding, 2>{
                                          {{0, 1, vsH, 0}, {1, 1, psH, 0}}}),
                         section(5u, D9CCommandChunkWireVertexInput{1, 1, 0u, declH}),
                         section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                         section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                         section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                         arraySection(
                             1u, std::array<D9CCommandChunkWireRenderState, 2>{{{7, 0}, {22, 1}}}),
                         arraySection(14u, std::array<D9CDrawPacketSamplerState, 3>{
                                               {{16, 5, 1}, {16, 6, 1}, {16, 7, 1}}})}));
                clear(w, 1u, 0u);
                w.record(3u, state(dh, {Section{25u, 1u, static_cast<unsigned>(sizeof(v)),
                                                std::vector<std::byte>(
                                                    reinterpret_cast<const std::byte*>(v.data()),
                                                    reinterpret_cast<const std::byte*>(v.data()) +
                                                        sizeof(v))}}));
                w2Fx.submit(w);
              }
              const std::uint32_t got = readW2Px(w2Rt, 8u, 8u);
              const bool greenExpectedOne = (fmt == 111u);
              check((got & 0xffu) == 255u && ((got >> 24u) & 0xffu) == 255u &&
                        (!greenExpectedOne || ((got >> 8u) & 0xffu) == 255u),
                    "R37 vertex texture float RT fills missing channels with 1.0");
              dxmt9c_surface_release(fs);
              dxmt9c_texture_release(ft);
            }
            dxmt9c_vdecl_release(decl);
            dxmt9c_shader_release(psPass);
            dxmt9c_shader_release(vsSample);
            std::printf("PASS: direct-wire-r37-vertex-float-rt-one-fill\n");
          }
          {
            // R42: consecutive read-only depth passes with Store action must emit
            // a synchronization barrier and succeed under strict TBDR certification.
            auto* ds = dxmt9c_device_create_depth_stencil(w2Fx.device, kW2Size, kW2Size, 75u, 0u,
                                                          0u, 0u, nullptr, nullptr);
            auto* rtA = dxmt9c_device_create_render_target(w2Fx.device, kW2Size, kW2Size, 21u, 0u,
                                                           0u, 0u, nullptr, nullptr);
            auto* rtB = dxmt9c_device_create_render_target(w2Fx.device, kW2Size, kW2Size, 21u, 0u,
                                                           0u, 0u, nullptr, nullptr);
            check(ds && rtA && rtB, "R42 alloc");
            Wire w;
            const auto aH = w.handle(rtA->wireIdentity);
            const auto dsH = w.handle(ds->wireIdentity);
            w.record(
                28u,
                state(
                    {},
                    {section(2u, D9CCommandChunkWireTextureBinding{16u, 0u, kNull, 0u}),
                     arraySection(4u,
                                  std::array<D9CCommandChunkWireShaderBinding, 2>{
                                      {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                     section(5u, D9CCommandChunkWireVertexInput{1, 0, 0x104u | (2u << 16u), kNull}),
                     section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, aH, 0}),
                     section(8u, D9CCommandChunkWireDepthStencilBinding{1, dsH}),
                     section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                     arraySection(
                         1u, std::array<D9CCommandChunkWireRenderState, 2>{{{7, 1}, {14, 1}}})}));
            clear(w, 3u, 0xff112233u);
            // Switch to read-only depth (ZENABLE=1, ZWRITEENABLE=0) across two passes.
            w.record(28u, state({}, {arraySection(1u, std::array<D9CCommandChunkWireRenderState, 2>{
                                                          {{7, 1}, {14, 0}}})}));
            drawQuadUp(w, 0.25f, {0, 0, 0, 0}, {1, 1, 0, 0});
            const auto bH = w.handle(rtB->wireIdentity);
            w.record(28u,
                     state({}, {section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, bH, 0})}));
            drawQuadUp(w, 0.25f, {0, 0, 0, 0}, {1, 1, 0, 0});
            w2Fx.submit(w);
            dxmt9c_surface_release(rtB);
            dxmt9c_surface_release(rtA);
            dxmt9c_surface_release(ds);
            std::printf("PASS: direct-wire-r42-readonly-depth-store-barrier\n");
          }

          // Tier 2: D3DFILL_POINT via Metal 4 Mesh Shader (projective culling + strip/fan + restore to SOLID).
          {
            const auto vecBytesSection = [](unsigned short kind, const std::vector<float>& v) {
              Section s{kind, 1u, static_cast<unsigned>(v.size() * sizeof(float)), {}};
              s.bytes.resize(v.size() * sizeof(float));
              if (!s.bytes.empty()) {
                std::memcpy(s.bytes.data(), v.data(), s.bytes.size());
              }
              return s;
            };
            const auto emitPosTColored = [&](Wire& w, std::uint32_t primType,
                                             std::uint32_t primCount,
                                             const std::vector<float>& rawVerts) {
              D9CCommandChunkWireDrawHeader h{};
              h.primitiveType = primType;
              h.primitiveCount = primCount;
              h.stride = 20u;
              w.record(3u, state(h, {vecBytesSection(25u, rawVerts)}));
            };
            const float greenF = std::bit_cast<float>(0xff00ff00u);
            // CW triangle in screen space covering interior (6,6): (2,2) -> (13,2) -> (2,13)
            const std::vector<float> cwTri{
                2.0f,  2.0f,  0.5f, 1.0f, greenF,  //
                13.0f, 2.0f,  0.5f, 1.0f, greenF,  //
                2.0f,  13.0f, 0.5f, 1.0f, greenF,
            };
            auto runFillPoint = [&](std::uint32_t fillMode, std::uint32_t cullMode) {
              Wire w;
              const auto rtH = w.handle(w2Rt->wireIdentity);
              w.record(28u,
                       state({},
                             {section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                              section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                              section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                              section(2u, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}),
                              arraySection(4u,
                                           std::array<D9CCommandChunkWireShaderBinding, 2>{
                                               {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
                              section(5u, D9CCommandChunkWireVertexInput{1, 0, 0x44u, kNull}),
                              arraySection(1u,
                                           std::array<D9CCommandChunkWireRenderState, 6>{
                                               {{7, 0},
                                                {8, fillMode},
                                                {22, cullMode},
                                                {27, 0},
                                                {154, std::bit_cast<std::uint32_t>(2.0f)},
                                                {174, 0}}}),
                              arraySection(13u, std::array<D9CDrawPacketTextureStageState, 2>{
                                                    {{0, 1, 2}, {0, 2, 0}}})}));
              clear(w, 1u, 0xff000000u);
              emitPosTColored(w, 4u /*TriangleList*/, 1u, cwTri);
              w2Fx.submit(w);
            };
            runFillPoint(1u /*D3DFILL_POINT*/, 1u /*CULL_NONE*/);
            check(((readW2Px(w2Rt, 2u, 2u) >> 8u) & 0xffu) > 200u &&
                      ((readW2Px(w2Rt, 13u, 2u) >> 8u) & 0xffu) > 200u &&
                      ((readW2Px(w2Rt, 2u, 13u) >> 8u) & 0xffu) > 200u &&
                      ((readW2Px(w2Rt, 6u, 6u) >> 8u) & 0xffu) < 10u,
                  "Tier2 D3DFILL_POINT CULL_NONE must light vertices only");
            runFillPoint(1u /*D3DFILL_POINT*/, 3u /*CULL_CCW*/);
            check(((readW2Px(w2Rt, 2u, 2u) >> 8u) & 0xffu) > 200u &&
                      ((readW2Px(w2Rt, 6u, 6u) >> 8u) & 0xffu) < 10u,
                  "Tier2 D3DFILL_POINT CULL_CCW must keep CW triangle corners");
            runFillPoint(1u /*D3DFILL_POINT*/, 2u /*CULL_CW*/);
            check(((readW2Px(w2Rt, 2u, 2u) >> 8u) & 0xffu) < 10u &&
                      ((readW2Px(w2Rt, 13u, 2u) >> 8u) & 0xffu) < 10u &&
                      ((readW2Px(w2Rt, 2u, 13u) >> 8u) & 0xffu) < 10u,
                  "Tier2 D3DFILL_POINT CULL_CW must cull CW triangle corners");
            // Restoring D3DFILL_SOLID must fill interior (6,6) on the regular pipeline.
            runFillPoint(3u /*D3DFILL_SOLID*/, 1u /*CULL_NONE*/);
            check(((readW2Px(w2Rt, 6u, 6u) >> 8u) & 0xffu) > 200u,
                  "Tier2 restoring D3DFILL_SOLID must fill triangle interior");
            // TriangleStrip and TriangleFan under D3DFILL_POINT.
            {
              Wire w;
              clear(w, 1u, 0xff000000u);
              w.record(28u,
                       state({}, {arraySection(1u, std::array<D9CCommandChunkWireRenderState, 2>{
                                                       {{8, 1}, {22, 1}}})}));
              const std::vector<float> quadStrip{
                  2.0f, 2.0f,  0.5f, 1.0f, greenF, 13.0f, 2.0f,  0.5f, 1.0f, greenF,
                  2.0f, 13.0f, 0.5f, 1.0f, greenF, 13.0f, 13.0f, 0.5f, 1.0f, greenF,
              };
              emitPosTColored(w, 5u /*TriangleStrip*/, 2u, quadStrip);
              w2Fx.submit(w);
              check(((readW2Px(w2Rt, 13u, 13u) >> 8u) & 0xffu) > 200u &&
                        ((readW2Px(w2Rt, 7u, 7u) >> 8u) & 0xffu) < 10u,
                    "Tier2 D3DFILL_POINT TriangleStrip corners");
            }
            {
              Wire w;
              clear(w, 1u, 0xff000000u);
              const std::vector<float> quadFan{
                  2.0f,  2.0f,  0.5f, 1.0f, greenF, 13.0f, 2.0f,  0.5f, 1.0f, greenF,
                  13.0f, 13.0f, 0.5f, 1.0f, greenF, 2.0f,  13.0f, 0.5f, 1.0f, greenF,
              };
              emitPosTColored(w, 6u /*TriangleFan*/, 2u, quadFan);
              w2Fx.submit(w);
              check(((readW2Px(w2Rt, 13u, 13u) >> 8u) & 0xffu) > 200u &&
                        ((readW2Px(w2Rt, 7u, 7u) >> 8u) & 0xffu) < 10u,
                    "Tier2 D3DFILL_POINT TriangleFan corners");
            }
            {
              Wire restore;
              restore.record(28u, state({}, {section(1u, D9CCommandChunkWireRenderState{8u, 3u})}));
              w2Fx.submit(restore);
            }
            // Verify non-indexed startVertex=1 and indexed baseVertex=1 do not double-add offsets.
            {
              struct PosTCol {
                float x, y, z, w;
                std::uint32_t c;
              };
              const std::array<PosTCol, 4> verts{{
                  {14.0f, 14.0f, 0.5f, 1.0f, 0xffff0000u},  // dummy red sentinel at index 0
                  {2.0f, 2.0f, 0.5f, 1.0f, 0xff00ff00u},
                  {13.0f, 2.0f, 0.5f, 1.0f, 0xff00ff00u},
                  {2.0f, 13.0f, 0.5f, 1.0f, 0xff00ff00u},
              }};
              auto* vb = dxmt9c_device_create_vertex_buffer_shared(w2Fx.device, sizeof(verts), 0u,
                                                                   0x44u, 1u, nullptr, nullptr);
              auto* ib = dxmt9c_device_create_index_buffer_shared(
                  w2Fx.device, 3u * sizeof(std::uint16_t), 0u, 101u, 1u, nullptr, nullptr);
              check(vb && ib, "Tier2 D3DFILL_POINT offset buffers");
              void* p = nullptr;
              check(dxmt9c_buffer_lock(vb, 0u, sizeof(verts), &p, 0u) == 0 && p,
                    "Tier2 D3DFILL_POINT vb lock");
              std::memcpy(p, verts.data(), sizeof(verts));
              check(dxmt9c_buffer_unlock(vb) == 0, "Tier2 D3DFILL_POINT vb unlock");
              check(dxmt9c_buffer_lock(ib, 0u, 3u * sizeof(std::uint16_t), &p, 0u) == 0 && p,
                    "Tier2 D3DFILL_POINT ib lock");
              const std::array<std::uint16_t, 3> idx{{0u, 1u, 2u}};
              std::memcpy(p, idx.data(), sizeof(idx));
              check(dxmt9c_buffer_unlock(ib) == 0, "Tier2 D3DFILL_POINT ib unlock");

              auto checkCornerOnly = [&](const char* label) {
                check(((readW2Px(w2Rt, 2u, 2u) >> 8u) & 0xffu) > 200u &&
                          ((readW2Px(w2Rt, 13u, 2u) >> 8u) & 0xffu) > 200u &&
                          ((readW2Px(w2Rt, 2u, 13u) >> 8u) & 0xffu) > 200u &&
                          ((readW2Px(w2Rt, 14u, 14u) >> 16u) & 0xffu) < 10u &&
                          ((readW2Px(w2Rt, 6u, 6u) >> 8u) & 0xffu) < 10u,
                      label);
              };

              Wire wStart;
              const auto vbH = wStart.handle(vb->wireIdentity);
              const auto ibH = wStart.handle(ib->wireIdentity);
              wStart.record(
                  28u,
                  state({}, {section(3u, D9CCommandChunkWireStreamBinding{0u, 1u, vbH, 0u,
                                                                          sizeof(PosTCol), 0u, 0u}),
                             section(6u, D9CCommandChunkWireIndexBinding{1u, ibH}),
                             arraySection(1u, std::array<D9CCommandChunkWireRenderState, 2>{
                                                  {{8u, 1u}, {22u, 1u}}})}));
              clear(wStart, 1u, 0xff000000u);
              D9CCommandChunkWireDrawHeader dhStart{};
              dhStart.primitiveType = 4u;
              dhStart.primitiveCount = 1u;
              dhStart.startVertex = 1u;
              wStart.record(1u, state(dhStart, {}));
              w2Fx.submit(wStart);
              checkCornerOnly("Tier2 D3DFILL_POINT non-indexed startVertex=1 corners");

              Wire wBase;
              const auto vbH2 = wBase.handle(vb->wireIdentity);
              const auto ibH2 = wBase.handle(ib->wireIdentity);
              wBase.record(
                  28u,
                  state({}, {section(3u, D9CCommandChunkWireStreamBinding{0u, 1u, vbH2, 0u,
                                                                          sizeof(PosTCol), 0u, 0u}),
                             section(6u, D9CCommandChunkWireIndexBinding{1u, ibH2})}));
              clear(wBase, 1u, 0xff000000u);
              D9CCommandChunkWireDrawHeader dhBase{};
              dhBase.primitiveType = 4u;
              dhBase.primitiveCount = 1u;
              dhBase.startIndex = 0u;
              dhBase.baseVertex = 1;
              wBase.record(2u, state(dhBase, {}));
              w2Fx.submit(wBase);
              checkCornerOnly("Tier2 D3DFILL_POINT indexed baseVertex=1 corners");

              Wire restore;
              restore.record(28u, state({}, {section(1u, D9CCommandChunkWireRenderState{8u, 3u})}));
              w2Fx.submit(restore);
              dxmt9c_buffer_release(ib);
              dxmt9c_buffer_release(vb);
            }
            std::printf("PASS: direct-wire-tier2-fillmode-point-culling\n");
          }

          // Tier 2: D3DRS_WRAP0 cylindrical unwrapping via Metal 4 Mesh Shader (FFP + programmable).
          {
            auto* gradTex = dxmt9c_device_create_texture_shared(w2Fx.device, 16u, 1u, 1u, 0u, 21u,
                                                                1u, nullptr, nullptr);
            check(gradTex != nullptr, "Tier2 wrap gradTex");
            D9CLockedRect lr{};
            check(dxmt9c_texture_lock_rect(gradTex, 0u, &lr, nullptr, 0u) == 0 && lr.bits,
                  "Tier2 wrap gradTex lock");
            for (int x = 0; x < 16; ++x) {
              const float u = (float(x) + 0.5f) / 16.0f;
              const float dist = std::fabs(u - 0.5f) * 2.0f;
              const std::uint8_t r = static_cast<std::uint8_t>(std::round(dist * 255.0f));
              const std::uint8_t b = static_cast<std::uint8_t>(std::round((1.0f - dist) * 255.0f));
              const std::uint32_t bgra = 0xff000000u | (std::uint32_t(r) << 16u) | b;
              std::memcpy(static_cast<std::byte*>(lr.bits) + x * 4, &bgra, 4u);
            }
            check(dxmt9c_texture_unlock_rect(gradTex, 0u) == 0, "Tier2 wrap gradTex unlock");

            auto runWrap = [&](std::uint32_t wrap0, D9CShader* psOpt) {
              Wire w;
              const auto rtH = w.handle(w2Rt->wireIdentity);
              const auto texH = w.handle(gradTex->wireIdentity);
              const auto psH = psOpt ? w.handle(psOpt->wireIdentity) : kNull;
              w.record(
                  28u,
                  state(
                      {},
                      {section(7u, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}),
                       section(8u, D9CCommandChunkWireDepthStencilBinding{1, kNull}),
                       section(9u, D9CViewport{0, 0, kW2Size, kW2Size, 0, 1}),
                       section(2u, D9CCommandChunkWireTextureBinding{0, 1, texH, 0}),
                       arraySection(4u,
                                    std::array<D9CCommandChunkWireShaderBinding, 2>{
                                        {{0, 1, kNull, 0}, {1, 1, psH, 0}}}),
                       section(5u, D9CCommandChunkWireVertexInput{1, 0, 0x104u, kNull}),
                       arraySection(
                           1u,
                           std::array<D9CCommandChunkWireRenderState, 5>{
                               {{7, 0}, {8, 3}, {22, 1}, {27, 0}, {128, wrap0}}}),
                       arraySection(14u,
                                    std::array<D9CDrawPacketSamplerState, 4>{
                                        {{0, 1, 1}, {0, 2, 1}, {0, 5, 2}, {0, 6, 2}}}),
                       arraySection(
                           13u, std::array<D9CDrawPacketTextureStageState, 5>{
                                    {{0, 1, 2}, {0, 2, 2}, {0, 11, 0}, {0, 24, 0}, {1, 1, 1}}})}));
              clear(w, 1u, 0xff000000u);
              const std::vector<float> quad{
                  -0.5f, -0.5f, 0.5f, 1.0f, 0.9f, 0.5f,  //
                  15.5f, -0.5f, 0.5f, 1.0f, 0.1f, 0.5f,  //
                  15.5f, 15.5f, 0.5f, 1.0f, 0.1f, 0.5f,  //
                  -0.5f, -0.5f, 0.5f, 1.0f, 0.9f, 0.5f,  //
                  15.5f, 15.5f, 0.5f, 1.0f, 0.1f, 0.5f,  //
                  -0.5f, 15.5f, 0.5f, 1.0f, 0.9f, 0.5f,
              };
              D9CCommandChunkWireDrawHeader h{};
              h.primitiveType = 4u;
              h.primitiveCount = 2u;
              h.stride = 24u;
              Section vs{25u, 1u, static_cast<unsigned>(quad.size() * sizeof(float)), {}};
              vs.bytes.resize(quad.size() * sizeof(float));
              std::memcpy(vs.bytes.data(), quad.data(), vs.bytes.size());
              w.record(3u, state(h, {vs}));
              w2Fx.submit(w);
              return readW2Px(w2Rt, 8u, 8u);
            };
            const std::uint32_t ffpOff = runWrap(0u, nullptr);
            const std::uint32_t ffpOn = runWrap(1u, nullptr);
            check((ffpOff & 0xffu) > 200u && ((ffpOff >> 16u) & 0xffu) < 40u,
                  "Tier2 FFP WRAP0=0 midpoint must sample blue center");
            check(((ffpOn >> 16u) & 0xffu) > 200u && (ffpOn & 0xffu) < 40u,
                  "Tier2 FFP WRAP0=1 midpoint must sample red seam");
            auto* psTex = makePs({0xffff0200u, 0x0200001fu, 0x80000000u, 0xb00f0000u, 0x0200001fu,
                                  0x90000000u, 0xa00f0800u, 0x03000042u, 0x800f0000u, 0xb0e40000u,
                                  0xa0e40800u, 0x02000001u, 0x800f0800u, 0x80e40000u, 0x0000ffffu});
            const std::uint32_t psOff = runWrap(0u, psTex);
            const std::uint32_t psOn = runWrap(1u, psTex);
            check((psOff & 0xffu) > 200u && ((psOff >> 16u) & 0xffu) < 40u,
                  "Tier2 PS WRAP0=0 midpoint must sample blue center");
            check(((psOn >> 16u) & 0xffu) > 200u && (psOn & 0xffu) < 40u,
                  "Tier2 PS WRAP0=1 midpoint must sample red seam");
            {
              Wire restore;
              restore.record(28u,
                             state({}, {section(1u, D9CCommandChunkWireRenderState{128u, 0u})}));
              w2Fx.submit(restore);
            }
            dxmt9c_shader_release(psTex);
            dxmt9c_texture_release(gradTex);
            std::printf("PASS: direct-wire-tier2-wrap0-cylindrical\n");
          }

          dxmt9c_surface_release(w2Rt);
        }
        {
          // W2.1: dxmt9c_device_reset_transaction atomic Recover -> Adopt -> CoreReset -> Commit/Rollback.
          D9CFactory* fac = dxmt9c_factory_create();
          check(fac != nullptr, "W2.1 factory");
          D9CPresentParams pp{};
          pp.backBufferWidth = 16u;
          pp.backBufferHeight = 16u;
          pp.backBufferFormat = 21u;
          pp.backBufferCount = 1u;
          pp.swapEffect = 1u;
          pp.windowed = 1u;
          pp.presentationInterval = 0x80000000u;

          // Base device (isExtended = 0).
          D9CDevice* baseDev = nullptr;
          check(dxmt9c_factory_create_device2(fac, 0u, &pp, 0u, nullptr, 0u, &baseDev) == 0 &&
                    baseDev != nullptr,
                "W2.1 base device create");
          baseDev->dev().upperDevice()->directEncodeQueue()->enterFailStop();
          check(dxmt9c_device_test_cooperative_level(baseDev) ==
                    static_cast<int32_t>(core::D3DERR_DEVICENOTRESET),
                "W2.1 base device test_cooperative_level reports DEVICENOTRESET after fail-stop");
          check(dxmt9::d3d9::loadDeviceHealthWord(baseDev->sharedQueueProgress).failStopOrLost(),
                "W2.1 healthWord reports failStopOrLost after fail-stop");
          const std::uint32_t preEpoch =
              dxmt9::d3d9::loadDeviceHealthWord(baseDev->sharedQueueProgress).epoch;

          D9CResetRequest req{};
          req.structSize = sizeof(req);
          req.flavor = D9C_RESET_FLAVOR_BASE;
          req.hasCandidateWsi = 1u;
          req.flags = D9C_RESET_REQ_ALLOW_HEADLESS_FALLBACK;
          req.presentParams = pp;
          req.candidateWsi.structSize = sizeof(req.candidateWsi);
          req.candidateWsi.protocol = 3u;  // headless
          D9CResetOutcome out{};
          check(dxmt9c_device_reset_transaction(baseDev, &req, &out) == 0,
                "W2.1 reset_transaction recovers base device");
          check(out.hr == 0 && out.adoptedBinding == D9C_RESET_ADOPTED_CANDIDATE &&
                    out.deviceEpoch > preEpoch,
                "W2.1 reset_transaction adopts candidate and advances epoch");
          check(!dxmt9::d3d9::loadDeviceHealthWord(baseDev->sharedQueueProgress).failStopOrLost(),
                "W2.1 healthWord cleared after reset_transaction");
          check(dxmt9c_device_test_cooperative_level(baseDev) == 0,
                "W2.1 base device cooperative level healthy after reset_transaction");
          auto* postRt = dxmt9c_device_get_render_target(baseDev, 0u, nullptr);
          check(postRt != nullptr, "W2.1 post-reset RT");
          Wire postWire;
          const auto rtH = postWire.handle(postRt->wireIdentity);
          postWire.record(
              28u, state({}, {section(7u, D9CCommandChunkWireRenderTargetBinding{0u, 1u, rtH, 0u}),
                              section(9u, D9CViewport{0u, 0u, 16u, 16u, 0.f, 1.f})}));
          clear(postWire, 1u, 0xff114477u);
          const auto postBlob = postWire.blob();
          D9CCommandChunk postChunk{};
          postChunk.version = D9C_COMMAND_CHUNK_VERSION;
          postChunk.recordCount = static_cast<uint32_t>(postWire.records.size());
          postChunk.recordBytes = static_cast<uint64_t>(postBlob.size());
          postChunk.records = address(postBlob.data());
          postChunk.handleCount = static_cast<uint32_t>(postWire.handles.size());
          check(dxmt9c_device_commit_chunk(baseDev, &postChunk) == 0,
                "W2.1 post-reset draw chunk admitted");
          check(dxmt9c_device_present(baseDev, nullptr, nullptr, 0u, nullptr, 0u) == 0,
                "W2.1 post-reset present succeeds");
          dxmt9c_surface_release(postRt);

          // Invalid PresentParams rolls back candidate binding cleanly.
          D9CResetRequest badReq = req;
          badReq.hasFallbackWsi = 1u;
          badReq.fallbackWsi = req.candidateWsi;
          badReq.presentParams.swapEffect = 99u;
          D9CResetOutcome badOut{};
          const int32_t badHr = dxmt9c_device_reset_transaction(baseDev, &badReq, &badOut);
          check(badHr == static_cast<int32_t>(core::D3DERR_INVALIDCALL) &&
                    badOut.adoptedBinding == D9C_RESET_ADOPTED_OLD,
                "W2.1 invalid PresentParams rolls back to old binding");
          dxmt9c_device_release(baseDev);

          // Extended device (isExtended = 1): TestCooperativeLevel stays D3D_OK,
          // CheckDeviceState reports DEVICELOST under fail-stop then D3D_OK after recovery.
          D9CDevice* exDev = nullptr;
          check(dxmt9c_factory_create_device2(fac, 0u, &pp, 0u, nullptr, 1u, &exDev) == 0 &&
                    exDev != nullptr,
                "W2.1 ex device create");
          exDev->dev().upperDevice()->directEncodeQueue()->enterFailStop();
          check(dxmt9c_device_test_cooperative_level(exDev) == 0,
                "W2.1 ex device test_cooperative_level stays D3D_OK");
          check(dxmt9c_device_check_device_state(exDev, 0u) ==
                    static_cast<int32_t>(core::D3DERR_DEVICELOST),
                "W2.1 ex device check_device_state reports DEVICELOST after fail-stop");
          req.flavor = D9C_RESET_FLAVOR_EX;
          out = {};
          check(dxmt9c_device_reset_transaction(exDev, &req, &out) == 0 &&
                    dxmt9c_device_check_device_state(exDev, 0u) == 0,
                "W2.1 ex device reset_transaction restores check_device_state to D3D_OK");
          dxmt9c_device_release(exDev);
          dxmt9c_factory_release(fac);
          std::printf("PASS: direct-wire-w21-reset-transaction-and-health\n");
        }
        std::printf("PASS: direct-wire-post-reset-failstop-and-additional-swapchain-gpu\n");
      }
    }
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
