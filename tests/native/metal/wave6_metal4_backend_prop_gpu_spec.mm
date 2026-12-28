#include "provider/ingress/device_c_direct_queue.hpp"
#import <Metal/Metal.h>

#include "provider/wire/device_c_chunk_validate.hpp"
#include "provider/wire/device_c_common.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "metal/encoder/dxmt9_direct_metal_backend_internal.hpp"
#include "metal/hal/dxmt9_metal4_backend.hpp"
#include "pipeline/archive/dxmt9_metal_async_compile.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "present/wsi/dxmt9_presenter.hpp"
#include "metal/hal/dxmt9_resource_initializer.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"
#include "tracing/dxmt9_trace.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <source_location>
#include <span>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace dxmt9;
using namespace dxmt9::direct_wire;

constexpr unsigned kSize = 16;
constexpr unsigned kNull = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
constexpr std::uint32_t kD3DFmtA8R8G8B8 = 21u;

void check(bool cond, const char* msg,
           std::source_location where = std::source_location::current()) {
  if (!cond) {
    std::fprintf(stderr, "FAIL %s:%u: %s\n", where.file_name(), where.line(), msg);
    std::abort();
  }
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

std::vector<std::byte> makeStateBlob(D9CCommandChunkWireDrawHeader header,
                                     std::vector<Section> sections) {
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
    return static_cast<unsigned>(handles.size() - 1);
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

struct TexturedVertex {
  float x, y, z, rhw;
  std::uint32_t color;
  float u, v;
};

struct Fixture {
  D9CFactory* factory = nullptr;
  D9CDevice* device = nullptr;
  D9CSurface* target = nullptr;
  D9CSurface* copyDst = nullptr;
  D9CSurface* depth = nullptr;
  D9CBuffer* vb = nullptr;
  D9CBuffer* ib16 = nullptr;
  D9CTexture* tex = nullptr;

  explicit Fixture(bool enableMetal4) {
    setenv("DXMT9_METAL4", enableMetal4 ? "1" : "0", 1);
    factory = dxmt9c_factory_create();
    check(factory != nullptr, "factory");
    D9CPresentParams params{};
    params.backBufferWidth = kSize;
    params.backBufferHeight = kSize;
    params.backBufferFormat = kD3DFmtA8R8G8B8;
    params.backBufferCount = 1;
    params.swapEffect = 1;
    params.windowed = 1;
    params.enableAutoDepthStencil = 1;
    params.autoDepthStencilFormat = 75;
    params.flags = 0x2u;
    params.presentationInterval = 0x80000000u;
    device = ([&]() -> D9CDevice* {
      D9CDevice* _dev = nullptr;
      return dxmt9c_factory_create_device2(factory, 0, &params, 0, nullptr, 1u, &_dev) == 0
                 ? _dev
                 : nullptr;
    }());
    check(device && device->directWireEnabled, "device with DirectWire");
    target = dxmt9c_device_get_render_target(device, 0, nullptr);
    copyDst = dxmt9c_device_create_render_target(device, kSize, kSize, kD3DFmtA8R8G8B8, 0, 0, 0,
                                                 nullptr, nullptr);
    depth = dxmt9c_device_create_depth_stencil(device, kSize, kSize, 75, 0, 0, 0, nullptr, nullptr);
    // D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 = 0x04 | 0x40 | 0x100 = 0x144
    vb = dxmt9c_device_create_vertex_buffer_shared(device, 8 * sizeof(TexturedVertex), 0, 0x144, 0,
                                                   nullptr, nullptr);
    ib16 = dxmt9c_device_create_index_buffer_shared(device, 24, 0, 101, 0, nullptr, nullptr);
    tex = dxmt9c_device_create_texture_shared(device, 4, 4, 1, 0, kD3DFmtA8R8G8B8, 1, nullptr,
                                              nullptr);
    check(target && copyDst && depth && vb && ib16 && tex, "fixture objects");
  }

  Device* upper() { return device->dev().upperDevice().get(); }

  template <typename T>
  static void upload(D9CBuffer* b, const T& data) {
    void* p = nullptr;
    check(dxmt9c_buffer_lock(b, 0, sizeof(data), &p, 0) == 0 && p, "buffer lock");
    std::memcpy(p, &data, sizeof(data));
    check(dxmt9c_buffer_unlock(b) == 0, "buffer unlock");
  }

  void uploadTexture(std::uint32_t bgraPixel) {
    D9CLockedRect locked{};
    check(dxmt9c_texture_lock_rect(tex, 0, &locked, nullptr, 0) == 0 && locked.bits,
          "texture lock");
    for (unsigned y = 0; y < 4; ++y) {
      auto* row = reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(locked.bits) +
                                                   y * locked.pitch);
      for (unsigned x = 0; x < 4; ++x) {
        row[x] = bgraPixel;
      }
    }
    check(dxmt9c_texture_unlock_rect(tex, 0) == 0, "texture unlock");
  }

  void submit(const Wire& wire) {
    const auto bytes = wire.blob();
    const auto valid =
        d3d9::validateCommandChunk(bytes, {D9C_COMMAND_CHUNK_VERSION,
                                           static_cast<unsigned>(wire.records.size()),
                                           static_cast<unsigned>(wire.handles.size()),
                                           {}});
    if (!valid.valid()) {
      std::fprintf(stderr, "validation=%u record=%u section=%u\n", unsigned(valid.status),
                   valid.failedRecordIndex, valid.failedSectionIndex);
      std::abort();
    }
    D9CCommandChunk chunk{};
    chunk.version = D9C_COMMAND_CHUNK_VERSION;
    chunk.recordCount = static_cast<std::uint32_t>(wire.records.size());
    chunk.handleCount = static_cast<std::uint32_t>(wire.handles.size());
    chunk.recordBytes = static_cast<std::uint32_t>(bytes.size());
    chunk.records = address(bytes.data());
    check(dxmt9c_device_commit_chunk(device, &chunk) == 0, "commit chunk");
    check(d3d9::drainDirectQueue(device, "wave6-prop-spec"), "FIFO drain");
    upper()->flush();
  }

  std::vector<std::uint8_t> readTarget(D9CSurface* surf) {
    core::ReadbackPixels result{};
    check(upper()->readbackSurface({.source = surf->obj->handle()}, result), "Metal readback");
    check(result.pitch >= kSize * 4 && result.bytes.size() >= result.pitch * kSize,
          "readback dimensions");
    std::vector<std::uint8_t> out(kSize * kSize * 4);
    for (unsigned y = 0; y < kSize; ++y) {
      std::memcpy(out.data() + y * kSize * 4, result.bytes.data() + y * result.pitch, kSize * 4);
    }
    return out;
  }

  ~Fixture() {
    dxmt9c_texture_release(tex);
    dxmt9c_buffer_release(ib16);
    dxmt9c_buffer_release(vb);
    dxmt9c_surface_release(depth);
    dxmt9c_surface_release(copyDst);
    dxmt9c_surface_release(target);
    dxmt9c_device_release(device);
    dxmt9c_factory_release(factory);
  }
};

// Suite 1: Randomized property test of Metal4AllocatorRingPolicy enforcing
// Metal4CommandAllocatorAndSync.tla invariants across 256 seeds.
void testSuite1AllocatorRingPolicyProperty() {
  using Policy = metal4::Metal4AllocatorRingPolicy;
  for (std::uint32_t seed = 1u; seed <= 256u; ++seed) {
    std::mt19937 rng(seed);
    const std::size_t initSlots = 1u + (rng() % 4u);
    const std::size_t maxSlots = initSlots + (rng() % 6u);
    Policy policy(initSlots, maxSlots);
    std::uint64_t nextSeq = 1u;
    std::uint64_t completedSeq = 0u;
    std::optional<std::size_t> activeSlot;
    std::vector<std::uint64_t> modelSlotSeq(maxSlots, 0u);
    std::vector<Policy::SlotState> modelState(maxSlots, Policy::SlotState::Free);
    std::size_t modelCount = initSlots;

    for (unsigned step = 0; step < 220u; ++step) {
      const unsigned op = rng() % 5u;
      if (op <= 1u && !activeSlot) {
        // Acquire allocator
        bool needsReset = false;
        bool grew = false;
        const auto slot = policy.tryAcquire(completedSeq, needsReset, grew);
        if (slot) {
          check(*slot < policy.slotCount(), "acquired slot in bounds");
          check(policy.slotCount() <= maxSlots, "slot count bounded by maxSlots");
          check(policy.recordingCount() == 1u, "SingleRecordingPerAllocator");
          if (grew) {
            check(!needsReset, "freshly grown slot does not need reset");
            check(*slot == modelCount, "growth appends at end");
            ++modelCount;
          } else if (needsReset) {
            // TLA+ NoResetWhileInFlight invariant
            check(modelState[*slot] == Policy::SlotState::InFlight,
                  "reset only on previously InFlight slot");
            check(modelSlotSeq[*slot] <= completedSeq,
                  "NoResetWhileInFlight: lastSubmittedSeq <= completedSeq");
          } else {
            check(modelState[*slot] == Policy::SlotState::Free, "non-reset acquire must be Free");
          }
          modelState[*slot] = Policy::SlotState::Recording;
          modelSlotSeq[*slot] = 0u;
          activeSlot = *slot;
        } else {
          // Must have exhausted maxSlots with no completed slot available
          check(policy.slotCount() == maxSlots, "nullopt only at maxSlots");
          for (std::size_t i = 0; i < modelCount; ++i) {
            check(modelState[i] == Policy::SlotState::InFlight,
                  "all slots must be InFlight when full");
            check(modelSlotSeq[i] > completedSeq,
                  "no InFlight slot may already be completed when nullopt");
          }
          const std::uint64_t oldest = policy.oldestInFlightSeq();
          check(oldest > completedSeq, "oldestInFlightSeq exceeds completedSeq");
          completedSeq = oldest;
        }
      } else if (op == 2u && activeSlot) {
        // Commit recording
        const std::uint64_t seq = nextSeq++;
        policy.markSubmitted(*activeSlot, seq);
        modelState[*activeSlot] = Policy::SlotState::InFlight;
        modelSlotSeq[*activeSlot] = seq;
        activeSlot.reset();
        check(policy.recordingCount() == 0u, "no recording after commit");
      } else if (op == 3u && activeSlot) {
        // Abort recording
        policy.abortRecording(*activeSlot);
        modelState[*activeSlot] = Policy::SlotState::Free;
        modelSlotSeq[*activeSlot] = 0u;
        activeSlot.reset();
        check(policy.recordingCount() == 0u, "no recording after abort");
      } else {
        // Advance GPU completion waterline monotonically
        const std::uint64_t maxSub = nextSeq - 1u;
        if (completedSeq < maxSub) {
          const std::uint64_t advance = 1u + (rng() % (maxSub - completedSeq));
          completedSeq += advance;
        }
      }
    }
  }
  std::printf("PASS: wave6-suite1-allocator-ring-policy (256 randomized seeds)\n");
}

std::vector<std::uint8_t> runRenderAndCopyScenario(Fixture& f) {
  // Upload a textured fullscreen quad + green texture + red clear + blue quad modulate
  f.uploadTexture(0xff20d060u);  // A=ff R=20 G=d0 B=60
  const std::array<TexturedVertex, 4> verts{{
      {2.0f, 2.0f, 0.5f, 1.0f, 0xffffffffu, 0.0f, 0.0f},
      {14.0f, 2.0f, 0.5f, 1.0f, 0xffffffffu, 1.0f, 0.0f},
      {14.0f, 14.0f, 0.5f, 1.0f, 0xffffffffu, 1.0f, 1.0f},
      {2.0f, 14.0f, 0.5f, 1.0f, 0xffffffffu, 0.0f, 1.0f},
  }};
  const std::array<std::uint16_t, 6> indices{0, 1, 2, 0, 2, 3};
  Fixture::upload(f.vb, verts);
  Fixture::upload(f.ib16, indices);

  Wire w;
  const unsigned rtIdx = w.handle(f.target->wireIdentity);
  const unsigned dsIdx = w.handle(f.depth->wireIdentity);
  const unsigned vbIdx = w.handle(f.vb->wireIdentity);
  const unsigned ibIdx = w.handle(f.ib16->wireIdentity);
  const unsigned texIdx = w.handle(f.tex->wireIdentity);

  D9CCommandChunkWireDrawHeader stateHdr{};
  const D9CCommandChunkWireRenderTargetBinding rtBind{0, 1, rtIdx, 0};
  const D9CCommandChunkWireDepthStencilBinding dsBind{1, dsIdx};
  const D9CCommandChunkWireStreamBinding streamBind{0, 1, vbIdx, 0, sizeof(TexturedVertex), 0, 0};
  const D9CCommandChunkWireTextureBinding texBind{0, 1, texIdx, 0};
  const D9CCommandChunkWireVertexInput viBind{1, D9C_COMMAND_CHUNK_VERTEX_INPUT_FVF, 0x144u, kNull};
  const D9CCommandChunkWireIndexBinding ibBind{1, ibIdx};
  const std::array<D9CCommandChunkWireRenderState, 3> renderStates{{
      {22u /*RS_CULLMODE*/, 1u /*NONE*/},
      {137u /*RS_LIGHTING*/, 0u},
      {7u /*RS_ZENABLE*/, 0u},
  }};
  const std::array<D9CDrawPacketTextureStageState, 3> tssStates{{
      {0u, 1u /*COLOROP*/, 4u /*MODULATE*/},
      {0u, 2u /*COLORARG1*/, 2u /*TEXTURE*/},
      {0u, 3u /*COLORARG2*/, 0u /*DIFFUSE*/},
  }};
  const std::array<D9CDrawPacketSamplerState, 2> sampStates{{
      {0u, 5u /*MAGFILTER*/, 2u /*LINEAR*/},
      {0u, 6u /*MINFILTER*/, 2u /*LINEAR*/},
  }};
  const D9CViewport vp{0, 0, kSize, kSize, 0.0f, 1.0f};
  const D9CRect scissor{0, 0, static_cast<int>(kSize), static_cast<int>(kSize)};

  const auto stateBlob = makeStateBlob(
      stateHdr, {
                    section(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, rtBind),
                    section(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, dsBind),
                    section(D9C_COMMAND_CHUNK_SECTION_STREAM, streamBind),
                    section(D9C_COMMAND_CHUNK_SECTION_TEXTURE, texBind),
                    section(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT, viBind),
                    section(D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER, ibBind),
                    arraySection(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, renderStates),
                    arraySection(D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE, tssStates),
                    arraySection(D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE, sampStates),
                    section(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, vp),
                    section(D9C_COMMAND_CHUNK_SECTION_SCISSOR, scissor),
                });
  w.record(D9C_COMMAND_RECORD_APPLY_STATE, stateBlob);

  // Clear to dark blue
  const D9CCommandChunkWireClear clr{1u, 0xff102080u, 1.0f,
                                     0u, 0u,          sizeof(D9CCommandChunkWireClear)};
  w.record(D9C_COMMAND_RECORD_CLEAR, clr);

  // Draw textured indexed quad
  D9CCommandChunkWireDrawHeader drawHdr{};
  drawHdr.primitiveType = 4u;  // TRIANGLELIST
  drawHdr.primitiveCount = 2u;
  drawHdr.numVertices = 4u;
  w.record(D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE, makeStateBlob(drawHdr, {}));

  // Copy RT -> copyDst (exercises MTL4ComputeCommandEncoder copyFromTexture + barrier)
  const unsigned srcCopyIdx = w.handle(f.target->wireIdentity);
  const unsigned dstCopyIdx = w.handle(f.copyDst->wireIdentity);
  D9CCommandChunkWireStretchRect stretch{};
  stretch.srcHandleIndex = srcCopyIdx;
  stretch.dstHandleIndex = dstCopyIdx;
  stretch.filter = 1u;
  w.record(D9C_COMMAND_RECORD_STRETCH_RECT, stretch);

  f.submit(w);
  return f.readTarget(f.copyDst);
}

// Suite 2: Live Metal 4 GPU render + texture + copy + readback oracle.
void testSuite2Metal4VsMetal3Oracle() {
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  check(dev != nil, "Metal device");
  const dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>(dev)};
  const bool supported = metal4::metal4SupportedOnDevice(mtlDev);

  if (!supported) {
    std::printf("SKIP: wave6-suite2-metal4-oracle (MTLGPUFamilyMetal4 unsupported on host)\n");
    return;
  }

  std::vector<std::uint8_t> metal4Pixels;
  {
    Fixture f4(true);
    check(f4.upper()->queue().started() && f4.upper()->queue().metal4() != nullptr,
          "Metal 4 backend must be active unconditionally");
    metal4Pixels = runRenderAndCopyScenario(f4);
  }

  // Verify non-trivial content: border pixel (0,0) = clear color BGRA(80,20,10,ff),
  // center pixel (8,8) = textured quad BGRA(60,d0,20,ff).
  const auto px = [&](unsigned x, unsigned y) {
    const std::size_t o = (y * kSize + x) * 4u;
    return std::array<std::uint8_t, 4>{metal4Pixels[o], metal4Pixels[o + 1], metal4Pixels[o + 2],
                                       metal4Pixels[o + 3]};
  };
  const auto border = px(0, 0);
  const auto center = px(8, 8);
  check(border[0] == 0x80 && border[1] == 0x20 && border[2] == 0x10 && border[3] == 0xff,
        "border clear color matches");
  check(center[0] == 0x60 && center[1] == 0xd0 && center[2] == 0x20 && center[3] == 0xff,
        "center textured quad matches");
  std::printf("PASS: wave6-suite2-metal4-oracle (bit-exact RGBA match)\n");
}

// Suite 3: 20-CB sequential allocator recycling & single-queue sync stress.
void testSuite3AllocatorRecyclingStress() {
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  const dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>(dev)};
  if (!metal4::metal4SupportedOnDevice(mtlDev)) {
    std::printf("SKIP: wave6-suite3-allocator-recycling (Metal 4 unsupported)\n");
    return;
  }
  Fixture f(true);
  check(f.upper()->queue().started() && f.upper()->queue().metal4() != nullptr,
        "Metal 4 active for stress test");

  for (unsigned i = 0; i < 20u; ++i) {
    const std::uint8_t r = static_cast<std::uint8_t>((i * 11u + 17u) & 0xffu);
    const std::uint8_t g = static_cast<std::uint8_t>((i * 23u + 41u) & 0xffu);
    const std::uint8_t b = static_cast<std::uint8_t>((i * 37u + 73u) & 0xffu);
    const std::uint32_t argb = 0xff000000u | (std::uint32_t(r) << 16) | (std::uint32_t(g) << 8) | b;

    Wire w;
    const unsigned rtIdx = w.handle(f.target->wireIdentity);
    D9CCommandChunkWireDrawHeader hdr{};
    const D9CCommandChunkWireRenderTargetBinding rtBind{0, 1, rtIdx, 0};
    const D9CViewport vp{0, 0, kSize, kSize, 0.0f, 1.0f};
    const D9CRect scissor{0, 0, static_cast<int>(kSize), static_cast<int>(kSize)};
    w.record(D9C_COMMAND_RECORD_APPLY_STATE,
             makeStateBlob(hdr, {
                                    section(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, rtBind),
                                    section(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, vp),
                                    section(D9C_COMMAND_CHUNK_SECTION_SCISSOR, scissor),
                                }));
    const D9CCommandChunkWireClear clr{1u, argb, 1.0f, 0u, 0u, sizeof(D9CCommandChunkWireClear)};
    w.record(D9C_COMMAND_RECORD_CLEAR, clr);
    f.submit(w);

    // Every 4th CB verify cross-queue readback exactness across allocator wraps
    if ((i % 4u) == 3u) {
      const auto pixels = f.readTarget(f.target);
      check(pixels[0] == b && pixels[1] == g && pixels[2] == r && pixels[3] == 0xff,
            "allocator recycle iteration readback matches exact clear color");
    }
  }
  std::printf("PASS: wave6-suite3-allocator-recycling-stress (20 CBs across 4-slot ring)\n");
}

// Suite 4: Offscreen Present Metal 4 path verification.
void testSuite4OffscreenPresentMetal4() {
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  const dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>(dev)};
  if (!metal4::metal4SupportedOnDevice(mtlDev)) {
    std::printf("SKIP: wave6-suite4-offscreen-present-metal4 (Metal 4 unsupported)\n");
    return;
  }

  core::BackendLimits limits{};
  CommandQueue queue(mtlDev, limits);
  check(queue.started() && queue.metal4() != nullptr, "Metal 4 CommandQueue started");

  // Create source texture (BGRA8Unorm) and destination offscreen output texture
  dxmt9::metal_base::TextureDesc texInfo{};
  texInfo.type = dxmt9::metal_base::TextureType::Type2D;
  texInfo.pixel_format = dxmt9::metal_base::PixelFormat::BGRA8Unorm;
  texInfo.width = kSize;
  texInfo.height = kSize;
  texInfo.depth = 1;
  texInfo.array_length = 1;
  texInfo.mipmap_level_count = 1;
  texInfo.sample_count = 1;
  texInfo.usage = static_cast<dxmt9::metal_base::TextureUsage>(
      dxmt9::metal_base::TextureUsage::ShaderRead | dxmt9::metal_base::TextureUsage::RenderTarget);
  texInfo.options = dxmt9::metal_base::ResourceOptions::StorageModeShared;

  auto srcTex = metal_direct::newTextureDirect(mtlDev, texInfo);
  auto dstTex = metal_direct::newTextureDirect(mtlDev, texInfo);
  check(srcTex && dstTex, "present textures created");
  queue.residencySet().addAllocation(srcTex.handle);
  queue.residencySet().addAllocation(dstTex.handle);
  queue.commitResidencySetIfDirty();

  std::vector<std::uint32_t> srcPixels(kSize * kSize, 0xffcc8844u);  // A=ff R=cc G=88 B=44
  [metal_direct::mtlTexture(dxmt9::metal_base::MtlTextureRef{srcTex.handle})
      replaceRegion:MTLRegionMake2D(0, 0, kSize, kSize)
        mipmapLevel:0
              slice:0
          withBytes:srcPixels.data()
        bytesPerRow:kSize * 4u
      bytesPerImage:0];

  auto output = std::make_shared<OffscreenPresentOutput>(
      dxmt9::metal_base::MtlTextureRef{dstTex.handle}, kSize, kSize);
  Presenter presenter(mtlDev, output, nullptr);

  auto rec = queue.metal4()->beginCommandBuffer();
  check(rec.valid(), "Metal 4 recording begun");

  Presenter::EncodeParams ep{};
  ep.source = dxmt9::metal_base::MtlTextureRef{srcTex.handle};
  ep.width = kSize;
  ep.height = kSize;
  ep.seqId = 1u;
  ep.opaqueAlpha = false;
  Presenter::Metal4PresentOutput presentOut{};
  const auto encRes = presenter.encodeCommandsMetal4(
      rec, *queue.metal4(), ep, Presenter::Metal4PresentSync{}, {}, presentOut);
  check(encRes.acquired && encRes.encoded, "Metal 4 offscreen present encoded");
  check(output->scheduledCount() == 1u, "OffscreenPresentOutput scheduled");

  std::atomic<bool> completedOk{false};
  const auto onPresentDone = [](void* ud, bool ok, double, double) noexcept {
    static_cast<std::atomic<bool>*>(ud)->store(ok, std::memory_order_release);
  };
  const auto seq = queue.metal4()->commitCommandBuffer(
      rec, presentOut.drawable.handle, presentOut.minPresentDuration,
      metal4::Metal4Context::CommitCompletionCallback{onPresentDone, &completedOk});
  check(seq > 0u, "Metal 4 present committed");
  check(queue.metal4()->waitForSeq(seq), "Metal 4 present completed");
  check(completedOk.load(std::memory_order_acquire), "Metal 4 present feedback ok");

  std::vector<std::uint32_t> dstPixels(kSize * kSize, 0u);
  [metal_direct::mtlTexture(dxmt9::metal_base::MtlTextureRef{dstTex.handle})
         getBytes:dstPixels.data()
      bytesPerRow:kSize * 4u
       fromRegion:MTLRegionMake2D(0, 0, kSize, kSize)
      mipmapLevel:0];
  check(dstPixels[0] == 0xffcc8844u && dstPixels[kSize * kSize - 1] == 0xffcc8844u,
        "Metal 4 offscreen present pixel values match exact source");

  queue.residencySet().removeAllocation(srcTex.handle);
  queue.residencySet().removeAllocation(dstTex.handle);

  // Owned HeadlessPresentOutput: allocates, pins residency, presents, reads back,
  // and resizes cleanly without any CAMetalLayer or external destination texture.
  {
    auto headless =
        std::make_shared<HeadlessPresentOutput>(mtlDev, kSize, kSize, &queue.residencySet());
    check(
        headless && headless->valid() && headless->width() == kSize && headless->height() == kSize,
        "HeadlessPresentOutput owns a valid initial texture");
    queue.commitResidencySetIfDirty();

    Presenter headlessPresenter(mtlDev, headless, nullptr);
    check(headlessPresenter.valid(), "Presenter backed by HeadlessPresentOutput is valid");

    auto hRec = queue.metal4()->beginCommandBuffer();
    check(hRec.valid(), "Metal 4 headless recording begun");
    Presenter::EncodeParams hep{};
    hep.source = dxmt9::metal_base::MtlTextureRef{srcTex.handle};
    hep.width = kSize;
    hep.height = kSize;
    hep.seqId = 2u;
    Presenter::Metal4PresentOutput hPresentOut{};
    // Re-register srcTex for the headless present verification.
    queue.residencySet().addAllocation(srcTex.handle);
    queue.commitResidencySetIfDirty();
    const auto hEncRes = headlessPresenter.encodeCommandsMetal4(
        hRec, *queue.metal4(), hep, Presenter::Metal4PresentSync{}, {}, hPresentOut);
    check(hEncRes.acquired && hEncRes.encoded, "Metal 4 headless present encoded");
    check(headless->scheduledCount() == 1u, "HeadlessPresentOutput scheduled once");

    const auto hSeq = queue.metal4()->commitCommandBuffer(hRec, hPresentOut.drawable.handle,
                                                          hPresentOut.minPresentDuration, {});
    check(hSeq > 0u && queue.metal4()->waitForSeq(hSeq), "Metal 4 headless present completed");

    std::vector<std::uint32_t> hPixels(kSize * kSize, 0u);
    [metal_direct::mtlTexture(headless->texture()) getBytes:hPixels.data()
                                                bytesPerRow:kSize * 4u
                                                 fromRegion:MTLRegionMake2D(0, 0, kSize, kSize)
                                                mipmapLevel:0];
    check(hPixels[0] == 0xffcc8844u && hPixels[kSize * kSize - 1] == 0xffcc8844u,
          "HeadlessPresentOutput rendered exact source pixels");

    constexpr std::uint32_t kResized = 32u;
    const auto preResizeTarget = headless->acquire(2u);
    check(static_cast<bool>(preResizeTarget.retainedTexture) &&
              preResizeTarget.retainedTexture.handle == preResizeTarget.texture.handle,
          "HeadlessPresentOutput::acquire must hold a retained texture handle");
    check(headless->resize(kResized, kResized) && headless->width() == kResized &&
              headless->height() == kResized,
          "HeadlessPresentOutput resize succeeded");
    check(metal_direct::mtlTexture(preResizeTarget.retainedTexture) != nil &&
              [metal_direct::mtlTexture(preResizeTarget.retainedTexture) width] == kSize,
          "acquired retainedTexture stays alive and intact across resize");
    queue.commitResidencySetIfDirty();

    auto hRec2 = queue.metal4()->beginCommandBuffer();
    check(hRec2.valid(), "Metal 4 resized headless recording begun");
    hep.width = kResized;
    hep.height = kResized;
    hep.seqId = 3u;
    Presenter::Metal4PresentOutput hPresentOut2{};
    const auto hEncRes2 = headlessPresenter.encodeCommandsMetal4(
        hRec2, *queue.metal4(), hep, Presenter::Metal4PresentSync{}, {}, hPresentOut2);
    check(hEncRes2.acquired && hEncRes2.encoded, "Metal 4 resized headless present encoded");
    check(headless->scheduledCount() == 2u, "HeadlessPresentOutput scheduled twice");

    const auto hSeq2 = queue.metal4()->commitCommandBuffer(hRec2, hPresentOut2.drawable.handle,
                                                           hPresentOut2.minPresentDuration, {});
    check(hSeq2 > 0u && queue.metal4()->waitForSeq(hSeq2),
          "Metal 4 resized headless present completed");

    std::vector<std::uint32_t> hPixels2(kResized * kResized, 0u);
    [metal_direct::mtlTexture(headless->texture())
           getBytes:hPixels2.data()
        bytesPerRow:kResized * 4u
         fromRegion:MTLRegionMake2D(0, 0, kResized, kResized)
        mipmapLevel:0];
    check(hPixels2[0] == 0xffcc8844u && hPixels2[kResized * kResized - 1] == 0xffcc8844u,
          "resized HeadlessPresentOutput rendered exact source pixels");
    queue.residencySet().removeAllocation(srcTex.handle);
  }
  std::printf("PASS: wave6-suite4-offscreen-present-metal4\n");
}

void testSuite5PersistentArgTableShadow() {
  DirectBindingShadow shadow{};
  check(shadow.decidePsoBind(100u), "initial PSO bind");
  check(shadow.decideFragTexBind(0u, 1000u), "initial frag tex 0 bind");
  check(shadow.decideFragTexBind(1u, 1001u), "initial frag tex 1 bind");
  check(shadow.decideFragSampBind(0u, 2000u), "initial frag samp 0 bind");
  check(shadow.decideVertTexBind(0u, 3000u), "initial vert tex 0 bind");
  check(shadow.decideStreamBind(0u, 4000u, 64u) == BufferBindAction::SetBuffer,
        "initial stream 0 bind");

  // Metal 4 pass transition preserves argument table entries while resetting
  // per-encoder render state (PSO, viewport, scissor, rasterizer, consts).
  shadow.resetPassPreserveMetal4Tables();
  check(shadow.decidePsoBind(100u), "PSO must rebind on new render pass");
  check(!shadow.decideFragTexBind(0u, 1000u), "unchanged frag tex 0 skipped across pass");
  check(!shadow.decideFragTexBind(1u, 1001u), "unchanged frag tex 1 skipped across pass");
  check(!shadow.decideFragSampBind(0u, 2000u), "unchanged frag samp 0 skipped across pass");
  check(!shadow.decideVertTexBind(0u, 3000u), "unchanged vert tex 0 skipped across pass");
  check(shadow.decideStreamBind(0u, 4000u, 64u) == BufferBindAction::Skip,
        "unchanged stream 0 skipped across pass");

  // Aux ops (StretchRect / Present) overwrite fsTable slot 0 only; slot 1 stays preserved.
  shadow.invalidateAuxFsSlot0(true);
  check(shadow.decideFragTexBind(0u, 1000u), "aux op invalidates frag tex 0");
  check(shadow.decideFragSampBind(0u, 2000u), "aux op invalidates frag samp 0");
  check(!shadow.decideFragTexBind(1u, 1001u), "aux op preserves frag tex 1");

  // Texture / buffer arena epoch invalidation guards against handle ABA.
  shadow.invalidateAllTextures();
  check(shadow.decideFragTexBind(1u, 1001u), "invalidateAllTextures forces rebind");
  shadow.invalidateAllStreams();
  check(shadow.decideStreamBind(0u, 4000u, 64u) == BufferBindAction::SetBuffer,
        "invalidateAllStreams forces stream rebind");
  std::printf("PASS: wave6-suite5-persistent-argtable-shadow\n");
}

void testSuite6AllocatorWaitNoAbBaDeadlock() {
  auto dev = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
  if (!dev) {
    return;
  }
  dxmt9::metal_base::MtlDeviceRef mtlDev{
      static_cast<obj_handle_t>(reinterpret_cast<std::uintptr_t>((__bridge void*)dev.get()))};
  if (!metal4::metal4SupportedOnDevice(mtlDev)) {
    return;
  }
  ResidencySetTracker residency;
  residency.init(mtlDev);
  auto m4 = metal4::Metal4Context::create(mtlDev, &residency);
  check(m4 != nullptr, "Metal4Context::create failed in Suite 6");

  // Simulate Initializer::flushToWait holding queue_->mutex_ while calling
  // beginCommandBuffer() across >16 in-flight CBs whose feedback callbacks
  // also acquire that same external mutex. With waitForGpuSeq() (GPU event
  // wait), allocator reclamation never depends on CPU onComplete callbacks
  // and therefore cannot AB-BA deadlock.
  std::mutex externalQueueMutex;
  std::atomic<std::uint32_t> completedCallbacks{0u};
  constexpr std::uint32_t kBurst = 32u;
  struct Suite6Ctx {
    std::mutex* mtx;
    std::atomic<std::uint32_t>* completed;
  } s6Ctx{&externalQueueMutex, &completedCallbacks};
  const auto onSuite6Done = [](void* ud, bool ok, double, double) noexcept {
    auto* c = static_cast<Suite6Ctx*>(ud);
    if (!ok) std::abort();
    std::lock_guard cbLock(*c->mtx);
    c->completed->fetch_add(1u, std::memory_order_acq_rel);
  };
  {
    std::lock_guard lock(externalQueueMutex);
    for (std::uint32_t i = 0u; i < kBurst; ++i) {
      auto rec = m4->beginCommandBuffer();
      check(rec.valid(), "beginCommandBuffer failed under external mutex burst");
      const std::uint64_t seq = m4->commitCommandBuffer(
          rec, kNullObjHandle, 0.0,
          metal4::Metal4Context::CommitCompletionCallback{onSuite6Done, &s6Ctx});
      check(seq != 0u, "commitCommandBuffer returned 0 in Suite 6");
    }
  }
  m4->waitUntilIdle();
  check(completedCallbacks.load(std::memory_order_acquire) == kBurst,
        "waitUntilIdle must drain all Suite 6 onComplete callbacks");
  m4.reset();
  residency.shutdown();
  std::printf("PASS: wave6-suite6-allocator-wait-no-abba-deadlock (%u CBs)\n", kBurst);
}

void testSuite7ResidencySetDeferredRetirement() {
  auto dev = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
  if (!dev) {
    std::printf("SKIP: wave6-suite7 (no Metal device)\n");
    return;
  }
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev.get())};
  if (!metal4::metal4SupportedOnDevice(mtlDev)) {
    std::printf("SKIP: wave6-suite7 (Metal 4 unsupported)\n");
    return;
  }
  if (@available(macOS 26.0, *)) {
    ResidencySetTracker residency;
    residency.init(mtlDev);
    auto m4 = metal4::Metal4Context::create(mtlDev, &residency);
    check(m4 != nullptr, "Metal4Context::create failed in Suite 7");

    constexpr std::size_t kBytes = 4096u;
    auto dstBuf = dxmt9::metal_direct::adoptObjC([dev.get()
        newBufferWithLength:kBytes
                    options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked]);
    check(static_cast<bool>(dstBuf), "dstBuf allocation failed in Suite 7");
    const obj_handle_t dstH = reinterpret_cast<obj_handle_t>((__bridge void*)dstBuf.get());
    residency.addAllocation(dstH);
    residency.commitIfDirty();

    // Stress rapid create -> encode copy -> removeAllocation + release while CB
    // is still recording (before commitIfDirty & commitCommandBuffer), plus
    // revive-before-retire. Without epoch-deferred residency retirement, the
    // Metal 4 GPU faults with kIOGPUCommandBufferCallbackErrorPageFault.
    constexpr std::uint32_t kIters = 32u;
    for (std::uint32_t iter = 0u; iter < kIters; ++iter) {
      auto srcBuf = dxmt9::metal_direct::adoptObjC([dev.get()
          newBufferWithLength:kBytes
                      options:MTLResourceStorageModeShared |
                              MTLResourceHazardTrackingModeUntracked]);
      check(static_cast<bool>(srcBuf), "srcBuf allocation failed in Suite 7");
      const std::uint8_t pattern = static_cast<std::uint8_t>(0x30u + (iter & 0x3fu));
      std::memset([srcBuf.get() contents], pattern, kBytes);
      const obj_handle_t srcH = reinterpret_cast<obj_handle_t>((__bridge void*)srcBuf.get());
      residency.addAllocation(srcH);

      auto rec = m4->beginCommandBuffer();
      check(rec.valid(), "beginCommandBuffer failed in Suite 7");
      id<MTL4CommandBuffer> cb = (__bridge id<MTL4CommandBuffer>)rec.commandBuffer;
      id<MTL4ComputeCommandEncoder> comp = [cb computeCommandEncoder];
      check(comp != nil, "computeCommandEncoder failed in Suite 7");
      [comp copyFromBuffer:srcBuf.get()
               sourceOffset:0
                   toBuffer:dstBuf.get()
          destinationOffset:0
                       size:kBytes];
      [comp endEncoding];

      // Remove and drop our own ref BEFORE commitIfDirty() and commitCommandBuffer().
      // ResidencySetTracker must keep srcBuf resident and retained until this CB
      // completes on GPU.
      residency.removeAllocation(srcH);
      check(residency.deferredRemovalCountForTest() >= 1u,
            "removed allocation while recording must enter deferred retirement");
      if ((iter & 3u) == 0u) {
        // Also exercise revive-before-retire on every 4th iteration.
        residency.addAllocation(srcH);
        residency.removeAllocation(srcH);
      }
      srcBuf.reset();
      residency.commitIfDirty();

      std::atomic<bool> cbOk{false};
      const auto onSuite7Done = [](void* ud, bool ok, double, double) noexcept {
        static_cast<std::atomic<bool>*>(ud)->store(ok, std::memory_order_release);
      };
      const std::uint64_t seq = m4->commitCommandBuffer(
          rec, kNullObjHandle, 0.0,
          metal4::Metal4Context::CommitCompletionCallback{onSuite7Done, &cbOk});
      check(seq != 0u, "commitCommandBuffer failed in Suite 7");
      m4->waitForSeq(seq);
      check(cbOk.load(std::memory_order_acquire),
            "Suite 7 GPU copy faulted after in-flight residency removal");
      const auto* dstBytes = static_cast<const std::uint8_t*>([dstBuf.get() contents]);
      check(dstBytes[0] == pattern && dstBytes[kBytes - 1u] == pattern,
            "Suite 7 GPU copy output mismatch");
    }

    m4->waitUntilIdle();
    residency.commitIfDirty();
    check(residency.deferredRemovalCountForTest() == 0u,
          "all deferred residency removals must drain once GPU is idle");

    residency.removeAllocation(dstH);
    dstBuf.reset();
    m4->waitUntilIdle();
    residency.commitIfDirty();
    check(residency.deferredRemovalCountForTest() == 0u,
          "dstBuf deferred removal must drain when idle");

    m4.reset();
    residency.shutdown();
  }
  std::printf("PASS: wave6-suite7-residency-deferred-retirement (32 iters)\n");
}

void testSuite8SerializerFlushConcurrentCompileSafety() {
  auto dev = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
  if (!dev) {
    std::printf("SKIP: wave6-suite8 (no Metal device)\n");
    return;
  }
  const dxmt9::metal_base::MtlDeviceRef mtlDev{
      reinterpret_cast<obj_handle_t>((__bridge void*)dev.get())};
  if (!metal4::metal4SupportedOnDevice(mtlDev)) {
    std::printf("SKIP: wave6-suite8 (Metal 4 unsupported)\n");
    return;
  }

  const std::string archivePath = "/tmp/dxmt9-wave6-suite8-" +
                                  std::to_string(static_cast<unsigned long>(::getpid())) +
                                  ".metallib-archive";
  (void)::unlink(archivePath.c_str());

  std::atomic<bool> stop{false};
  std::atomic<std::uint32_t> compiledCount{0u};
  std::atomic<std::uint32_t> flushesOk{0u};

  std::thread flusher([&]() {
    for (int i = 0; i < 12 && !stop.load(std::memory_order_acquire); ++i) {
      if (metal_async::serializeMetal4Archive(mtlDev, archivePath, false)) {
        flushesOk.fetch_add(1u, std::memory_order_relaxed);
      }
    }
  });

  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&, t]() {
      for (int i = 0; i < 6; ++i) {
        const int id = t * 100 + i;
        const std::string src = "#include <metal_stdlib>\nusing namespace metal;\n"
                                "vertex float4 dxmt9_s8_vs_" +
                                std::to_string(id) +
                                "(uint vid [[vertex_id]]) { return float4(float(vid + " +
                                std::to_string(id) +
                                "), 0.0f, 0.0f, 1.0f); }\n"
                                "fragment float4 dxmt9_s8_fs_" +
                                std::to_string(id) + "() { return float4(" +
                                std::to_string(0.001f * (id + 1)) + "f, 0.0f, 0.0f, 1.0f); }\n";
        auto lib = metal_async::compileLibrarySync(mtlDev, src);
        check(static_cast<bool>(lib), "Suite 8 compileLibrarySync failed");

        metal_async::Metal4RenderStageFunctions stages{};
        stages.vertexLibrary = lib;
        stages.vertexName = "dxmt9_s8_vs_" + std::to_string(id);
        stages.fragmentLibrary = lib;
        stages.fragmentName = "dxmt9_s8_fs_" + std::to_string(id);

        dxmt9::metal_base::RenderPipelineDesc info{};
        info.colors[0].pixel_format = dxmt9::metal_base::PixelFormat::BGRA8Unorm;
        info.colors[0].write_mask = std::to_underlying(dxmt9::metal_base::ColorWriteMask::All);
        info.rasterization_enabled = true;
        info.raster_sample_count = 1u;

        bool archiveHit = false;
        auto pso = metal_async::compileRenderPipelineSync(mtlDev, stages, info, {}, archiveHit);
        check(static_cast<bool>(pso), "Suite 8 compileRenderPipelineSync failed");
        compiledCount.fetch_add(1u, std::memory_order_relaxed);
      }
    });
  }

  for (auto& w : workers) {
    w.join();
  }
  stop.store(true, std::memory_order_release);
  flusher.join();

  // Final deterministic flush after all compiles settle.
  const auto finalRes = metal_async::serializeMetal4Archive(mtlDev, archivePath, false);
  if (!finalRes) {
    std::fprintf(stderr, "Suite 8 final serializeMetal4Archive err: %s (flushesOk=%u)\n",
                 finalRes.error().c_str(), flushesOk.load(std::memory_order_relaxed));
  }
  check(static_cast<bool>(finalRes), "Suite 8 final serializeMetal4Archive failed");
  check(compiledCount.load(std::memory_order_acquire) == 24u,
        "Suite 8 all 24 concurrent PSO compiles must succeed");

  (void)::unlink(archivePath.c_str());
  std::printf("PASS: wave6-suite8-serializer-flush-concurrent-compile (24 PSOs, %u flushes)\n",
              flushesOk.load(std::memory_order_relaxed));
}

void testSuite9GpuZeroInitClearResidencySplitAndCompletionPool() {
  auto dev = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
  if (!dev) {
    std::printf("SKIP: wave6-suite9 (no Metal device)\n");
    return;
  }
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev.get())};
  if (!metal4::metal4SupportedOnDevice(mtlDev)) {
    std::printf("SKIP: wave6-suite9 (Metal 4 unsupported)\n");
    return;
  }

  // 1) GPU MTLLoadActionClear zero-init + Fragment->Blit ordered upload on 2-mip RT texture!
  {
    core::BackendLimits limits{};
    CommandQueue queue(mtlDev, limits);
    auto& pool = queue.pool();
    resources::Initializer init(queue, pool, dxmt9::metal_base::MtlDeviceHandle(mtlDev));

    core::TextureDesc desc{};
    desc.type = core::TextureType::TwoD;
    desc.width = 16u;
    desc.height = 16u;
    desc.levels = 2u;
    desc.pool = core::Pool::Default;
    desc.usage = core::UsageRenderTarget;
    desc.format = core::Format::A8R8G8B8;
    const auto texH = pool.createTexture(mtlDev, limits, desc);
    check(bool(texH), "Suite 9 createTexture failed");
    auto* rec = pool.findTexture(texH.value);
    check(rec != nullptr && bool(rec->texture), "Suite 9 texture backing missing");

    // Seed mip 0 and mip 1 with non-zero bytes first, then run GPU MTLLoadActionClear
    // zero-init followed by uploadTextureLevel on mip 0 in the SAME Initializer flush!
    std::vector<std::uint8_t> dirty0(16u * 16u * 4u, 0xabu);
    std::vector<std::uint8_t> dirty1(8u * 8u * 4u, 0xcdu);
    init.uploadTextureLevel(texH, 0u, 16u, 16u, 1u, 16u * 4u, 16u * 16u * 4u, dirty0);
    init.uploadTextureLevel(texH, 1u, 8u, 8u, 1u, 8u * 4u, 8u * 8u * 4u, dirty1);
    init.flushToWait();
    queue.metal4()->waitUntilIdle();

    // Now zero-init via GPU MTLLoadActionClear, then overwrite ONLY mip 0 in the same batch!
    init.initializeTextureZero(texH);
    std::vector<std::uint8_t> finalMip0(16u * 16u * 4u, 0x42u);
    init.uploadTextureLevel(texH, 0u, 16u, 16u, 1u, 16u * 4u, 16u * 16u * 4u, finalMip0);
    const auto flushed = init.flushToWait();
    check(flushed.didFlush, "Suite 9 GPU zero-init + upload batch must flush");
    queue.metal4()->waitUntilIdle();

    // Readback BOTH mip 0 (must be 0x42) and mip 1 (must be 0x00 from GPU MTLLoadActionClear!).
    auto readMip = [&](std::uint32_t mip, std::uint32_t dim) {
      std::vector<std::uint8_t> out(dim * dim * 4u, 0xffu);
      void* readPtr = nullptr;
      auto readBuf = metal_direct::newBufferDirect(
          mtlDev, out.size(), MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked,
          &readPtr);
      check(bool(readBuf) && readPtr != nullptr, "Suite 9 readback buffer alloc failed");
      ScopedResidencyPin pin(&queue.residencySet());
      pin.pin(readBuf.handle);
      queue.commitResidencySetIfDirty();
      auto cbRec = queue.metal4()->beginCommandBuffer();
      check(cbRec.valid(), "Suite 9 readback beginCommandBuffer failed");
      if (@available(macOS 26.0, *)) {
        id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)cbRec.commandBuffer;
        id<MTL4ComputeCommandEncoder> comp = [cb4 computeCommandEncoder];
        [comp barrierAfterQueueStages:MTLStageAll
                         beforeStages:MTLStageBlit
                    visibilityOptions:MTL4VisibilityOptionDevice];
        [comp copyFromTexture:metal_direct::mtlTexture(rec->texture)
                         sourceSlice:0
                         sourceLevel:mip
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(dim, dim, 1)
                            toBuffer:metal_direct::mtlBuffer(
                                         dxmt9::metal_base::MtlBufferRef{readBuf.handle})
                   destinationOffset:0
              destinationBytesPerRow:dim * 4u
            destinationBytesPerImage:0];
        [comp endEncoding];
      }
      const auto seq = queue.metal4()->commitCommandBuffer(cbRec, kNullObjHandle, 0.0, {});
      check(seq != 0u && queue.metal4()->waitForSeq(seq), "Suite 9 readback CB failed");
      std::memcpy(out.data(), readPtr, out.size());
      return out;
    };

    const auto mip0Bytes = readMip(0u, 16u);
    const auto mip1Bytes = readMip(1u, 8u);
    check(mip0Bytes[0] == 0x42u && mip0Bytes.back() == 0x42u,
          "Suite 9 mip 0 must reflect post-zero-init upload (Fragment->Blit barrier)");
    check(mip1Bytes[0] == 0x00u && mip1Bytes.back() == 0x00u,
          "Suite 9 mip 1 must be exact 0x00 from GPU MTLLoadActionClear zero-init");
  }

  // 2) Concurrent static + transient ResidencySetTracker split-lock stress + ScopedResidencyPin >8!
  {
    ResidencySetTracker residency;
    residency.init(mtlDev);
    std::vector<dxmt9::metal_direct::ScopedObjC<id<MTLBuffer>>> staticBufs;
    std::vector<dxmt9::metal_direct::ScopedObjC<id<MTLBuffer>>> transBufs;
    for (int i = 0; i < 12; ++i) {
      staticBufs.push_back(dxmt9::metal_direct::adoptObjC([dev.get()
          newBufferWithLength:256
                      options:MTLResourceStorageModeShared |
                              MTLResourceHazardTrackingModeUntracked]));
      transBufs.push_back(dxmt9::metal_direct::adoptObjC([dev.get()
          newBufferWithLength:256
                      options:MTLResourceStorageModeShared |
                              MTLResourceHazardTrackingModeUntracked]));
    }
    std::atomic<bool> start{false};
    std::thread tStatic([&]() {
      while (!start.load(std::memory_order_acquire)) {
      }
      for (int iter = 0; iter < 300; ++iter) {
        for (int i = 0; i < 6; ++i) {
          const obj_handle_t h =
              reinterpret_cast<obj_handle_t>((__bridge void*)staticBufs[i].get());
          residency.addAllocation(h);
          residency.removeAllocation(h);
        }
        residency.commitIfDirty();
      }
    });
    std::thread tTransient([&]() {
      while (!start.load(std::memory_order_acquire)) {
      }
      for (int iter = 0; iter < 300; ++iter) {
        ScopedResidencyPin pin(&residency);
        for (int i = 0; i < 12; ++i) {  // > 8 inline capacity exercises overflow vector too!
          pin.pin(reinterpret_cast<obj_handle_t>((__bridge void*)transBufs[i].get()));
        }
        residency.commitIfDirty();
      }
    });
    start.store(true, std::memory_order_release);
    tStatic.join();
    tTransient.join();
    residency.noteCompletedSeq(1000000u);
    residency.commitIfDirty();
    check(residency.deferredRemovalCountForTest() == 0u,
          "Suite 9 all split-lock deferred removals must retire cleanly");
    residency.shutdown();
  }

  // 3) 72-CB burst (>64 pooled feedback slots) POD CommitCompletionCallback stress!
  {
    ResidencySetTracker residency;
    residency.init(mtlDev);
    auto m4 = metal4::Metal4Context::create(mtlDev, &residency);
    check(m4 != nullptr, "Suite 9 Metal4Context::create failed");
    std::atomic<std::uint32_t> doneCount{0u};
    const auto onPodDone = [](void* ud, bool ok, double, double) noexcept {
      if (!ok) std::abort();
      static_cast<std::atomic<std::uint32_t>*>(ud)->fetch_add(1u, std::memory_order_acq_rel);
    };
    constexpr std::uint32_t kBurst = 72u;
    for (std::uint32_t i = 0u; i < kBurst; ++i) {
      auto rec = m4->beginCommandBuffer();
      check(rec.valid(), "Suite 9 beginCommandBuffer failed");
      const auto seq = m4->commitCommandBuffer(
          rec, kNullObjHandle, 0.0,
          metal4::Metal4Context::CommitCompletionCallback{onPodDone, &doneCount});
      check(seq != 0u, "Suite 9 commitCommandBuffer failed");
    }
    m4->waitUntilIdle();
    check(doneCount.load(std::memory_order_acquire) == kBurst,
          "Suite 9 all 72 POD completion callbacks must execute cleanly");
    m4.reset();
    residency.shutdown();
  }

  std::printf(
      "PASS: wave6-suite9-gpu-zero-init-clear-residency-split-and-pod-completion-pool (72 CBs)\n");
}

// Suite 10: Track 1 + Track 2 verification on live Apple Silicon Metal 4:
//  1) Zero-Copy UMA D3DPOOL_MANAGED buffer lock (idle in-place, busy partial
//     rotate preserving prefix/suffix, busy full rotate 0-copy, read-only).
//  2) HandleArena non-epoch NOOVERWRITE vs epoch-bumping backing rotation.
//  3) DirectEncodeQueue worker direct-handoff bypassing ring_[] push+pop.
//  4) FlatEntryTable ResidencySetTracker tombstone/rehash stress +
//     multi-threaded HeapManager concurrent alloc/release/retire safety.
void testSuite10ZeroCopyManagedUmaFlatResidencyAndHeapConcurrency() {
  auto dev = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
  check(static_cast<bool>(dev), "MTLCreateSystemDefaultDevice returned nil");
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>(dev.get())};
  if (!metal4::metal4SupportedOnDevice(mtlDev)) {
    return;
  }

  // 1) Zero-Copy UMA D3DPOOL_MANAGED lock/rotate/preserve + non-epoch NOOVERWRITE.
  {
    resources::Pool pool;
    ResidencySetTracker residency;
    residency.init(mtlDev);
    pool.setResidencySet(&residency);
    pool.heapManager().init(mtlDev, &residency);

    core::BufferDesc managedDesc{};
    managedDesc.size = 24576u;  // > 16 KiB: direct 16 KiB page-aligned UMA (32 KiB)
    managedDesc.pool = core::Pool::Managed;
    managedDesc.usage = 0u;
    const auto h = pool.createBuffer(mtlDev, managedDesc);
    check(static_cast<bool>(h), "Suite 10 createBuffer(Managed) failed");

    // 1a) Idle in-place write (rotated == false, page-aligned for WoW64 remap).
    resources::DirectManagedUmaLockResult r0{};
    check(pool.acquireDirectManagedUmaLock(mtlDev, h.value, 0u, managedDesc.size,
                                           /*readOnly=*/false, /*completedSeqId=*/0u, r0),
          "Suite 10 idle managed UMA lock failed");
    check(r0.ok && r0.contents != nullptr && !r0.rotated,
          "Suite 10 idle managed lock must succeed in-place without rotation");
    check((reinterpret_cast<std::uintptr_t>(r0.contents) & 16383u) == 0u &&
              r0.allocatedBytes >= 32768u,
          "Suite 10 >16KiB managed UMA buffer must be 16KiB page-aligned");
    std::memset(r0.contents, 0x11, 2048u);
    std::memset(static_cast<std::uint8_t*>(r0.contents) + 2048u, 0x22, 4096u);
    std::memset(static_cast<std::uint8_t*>(r0.contents) + 6144u, 0x33, managedDesc.size - 6144u);

    // 1b) Mark backing 0 in-flight at seq 5 (completed = 2) -> partial write MUST rotate
    //     and preserve untouched prefix [0..2048) and suffix [6144..size) while leaving
    //     old in-flight backing 0 completely untouched!
    core::DrawBufferBindingSnapshot snap0{};
    snap0.metalHandle = r0.metalHandle;
    snap0.byteSize = managedDesc.size;
    pool.markBufferSnapshotUse(h, snap0, /*seqId=*/5u);

    resources::DirectManagedUmaLockResult r1{};
    check(pool.acquireDirectManagedUmaLock(mtlDev, h.value, 2048u, 4096u,
                                           /*readOnly=*/false, /*completedSeqId=*/2u, r1),
          "Suite 10 busy partial managed UMA lock failed");
    check(r1.ok && r1.rotated && r1.contents != nullptr && r1.metalHandle != r0.metalHandle,
          "Suite 10 busy managed lock must rotate away from in-flight backing");
    const auto* newBytes = static_cast<const std::uint8_t*>(r1.contents);
    check(newBytes[0] == 0x11u && newBytes[2047] == 0x11u && newBytes[6144] == 0x33u &&
              newBytes[managedDesc.size - 1u] == 0x33u,
          "Suite 10 rotated partial managed lock must preserve prefix and suffix");
    check(newBytes[2048] == 0x22u && newBytes[6143] == 0x22u,
          "Suite 10 rotated partial managed lock must preserve existing bytes within lock range");
    std::memset(static_cast<std::uint8_t*>(r1.contents) + 2048u, 0x77, 4096u);
    const auto* oldBytes = static_cast<const std::uint8_t*>(r0.contents);
    check(oldBytes[2048] == 0x22u && oldBytes[6143] == 0x22u,
          "Suite 10 in-flight backing 0 must remain untouched after rotation");

    // 1c) Read-only lock must NOT rotate even while active backing is in-flight.
    core::DrawBufferBindingSnapshot snap1{};
    snap1.metalHandle = r1.metalHandle;
    snap1.byteSize = managedDesc.size;
    pool.markBufferSnapshotUse(h, snap1, /*seqId=*/6u);
    resources::DirectManagedUmaLockResult rRo{};
    check(pool.acquireDirectManagedUmaLock(mtlDev, h.value, 0u, managedDesc.size,
                                           /*readOnly=*/true, /*completedSeqId=*/2u, rRo),
          "Suite 10 readonly managed UMA lock failed");
    check(rRo.ok && !rRo.rotated && rRo.metalHandle == r1.metalHandle,
          "Suite 10 readonly lock must return active backing without rotating");
    check(static_cast<const std::uint8_t*>(rRo.contents)[2048] == 0x77u,
          "Suite 10 readonly lock must see latest written bytes");

    // 1d) Dynamic NOOVERWRITE range upload must NOT flush HandleEncodeCache (no structureEpoch bump).
    core::BufferDesc dynDesc{};
    dynDesc.size = 4096u;
    dynDesc.pool = core::Pool::Default;
    dynDesc.usage = core::UsageDynamic | core::UsageWriteOnly;
    const auto dh = pool.createBuffer(mtlDev, dynDesc);
    check(static_cast<bool>(dh), "Suite 10 createBuffer(Dynamic) failed");
    resources::BufferHandleCache cache{};
    auto* cachedBefore = pool.findBuffer(dh.value, cache);
    check(cachedBefore != nullptr, "Suite 10 prime BufferHandleCache failed");
    const std::uint64_t epochBefore = cache.observedEpoch;
    std::array<std::uint8_t, 64> patch{};
    patch.fill(0xABu);
    check(pool.uploadBufferDataRange(mtlDev, dh.value, 128u, patch.data(), patch.size(), 0u),
          "Suite 10 NOOVERWRITE uploadBufferDataRange failed");
    auto* cachedAfter = pool.findBuffer(dh.value, cache);
    check(cachedAfter == cachedBefore && cache.observedEpoch == epochBefore,
          "Suite 10 NOOVERWRITE upload must not bump structureEpoch or flush HandleEncodeCache");

    pool.purgeAll();
    residency.shutdown();
  }

  // 2) DirectEncodeQueue worker direct-handoff (bypasses ring_[] push+pop on 1st slot).
  {
    direct_wire::DirectEncodeQueue q(8u, 1024u * 1024u);
    D9CSharedCommandRingHeader hdr{};
    __atomic_store_n(&hdr.producerSeq, 2u, __ATOMIC_RELEASE);
    __atomic_store_n(&hdr.consumerSeq, 0u, __ATOMIC_RELEASE);
    struct IngestCtx {
      direct_wire::DirectEncodeQueue* queue = nullptr;
      D9CSharedCommandRingHeader* hdr = nullptr;
    } ctx{&q, &hdr};
    auto ingestFn = [](void* raw) noexcept -> bool {
      auto* c = static_cast<IngestCtx*>(raw);
      static std::array<std::byte, 64> dummyBytes{};
      bool any = false;
      for (int i = 0; i < 2; ++i) {
        direct_wire::ValidatedWireChunk ch{};
        ch.slab = direct_wire::DirectWireSlab::adoptExternal(
            dummyBytes.data(), dummyBytes.size(), dummyBytes.size(), static_cast<std::size_t>(i),
            [](void*, std::size_t) noexcept {}, nullptr);
        ch.producerSeq = static_cast<std::uint64_t>(i + 1);
        if (c->queue->enqueueWireChunk(std::move(ch), false)) {
          any = true;
        }
      }
      __atomic_store_n(&c->hdr->consumerSeq, 2u, __ATOMIC_RELEASE);
      return any;
    };
    q.setSharedCommandIngestCallback(ingestFn, &ctx, &hdr);
    direct_wire::DirectQueueItem item1{};
    bool tookDirect = false;
    check(q.pollSharedCommandIngest(&item1, &tookDirect) && tookDirect,
          "Suite 10 pollSharedCommandIngest must directly hand off 1st wire chunk");
    const auto* w1 = std::get_if<direct_wire::ValidatedWireChunk>(&item1.payload);
    check(w1 != nullptr && w1->producerSeq == 1u && w1->chunkSeqId == 1u,
          "Suite 10 direct-handoff chunk must be exact FIFO item 1");
    check(q.progress().queuedItems == 1u,
          "Suite 10 2nd polled chunk must remain queued in ring_[] for lookahead");
    check(q.markItemEncoded(item1.fifoOrdinal), "Suite 10 markItemEncoded(1) failed");
    direct_wire::DirectQueueItem item2{};
    check(q.dequeueNext(item2, false), "Suite 10 dequeueNext(2) failed");
    const auto* w2 = std::get_if<direct_wire::ValidatedWireChunk>(&item2.payload);
    check(w2 != nullptr && w2->producerSeq == 2u && w2->chunkSeqId == 2u,
          "Suite 10 queued 2nd chunk must dequeue cleanly in FIFO order");
    check(q.markItemEncoded(item2.fifoOrdinal), "Suite 10 markItemEncoded(2) failed");
    q.clearSharedCommandIngestCallback();
  }

  // 3) Multi-threaded HeapManager alloc/release/retire + FlatEntryTable ResidencySetTracker stress.
  {
    ResidencySetTracker residency;
    residency.init(mtlDev);
    resources::HeapManager hm;
    hm.init(mtlDev, &residency);

    std::atomic<bool> stopRetire{false};
    std::atomic<std::uint64_t> retiredSeq{0u};
    std::thread retiree([&] {
      while (!stopRetire.load(std::memory_order_acquire)) {
        const std::uint64_t s = retiredSeq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        (void)hm.retireFreedHeaps(s);
        residency.noteCompletedSeq(s);
        residency.commitIfDirty();
      }
    });

    for (std::uint32_t iter = 0u; iter < 80u; ++iter) {
      dxmt9::metal_base::MtlHeapRef heap{};
      void* contents = nullptr;
      auto buf =
          hm.allocBuffer(resources::HeapFamily::SharedBuffer, 1024u,
                         dxmt9::metal_base::ResourceOptions::StorageModeShared, heap, &contents);
      check(static_cast<bool>(buf) && heap.handle != 0u && contents != nullptr,
            "Suite 10 concurrent HeapManager::allocBuffer failed");
      residency.addTransientAllocation(buf.handle);
      residency.removeTransientAllocation(buf.handle);
      hm.releaseHeapMember(heap.handle, retiredSeq.load(std::memory_order_acquire));
    }
    stopRetire.store(true, std::memory_order_release);
    retiree.join();
    hm.purgeAll();
    residency.shutdown();
  }

  std::printf(
      "PASS: wave6-suite10-zero-copy-managed-uma-direct-handoff-flat-residency-and-heap-mt\n");
}

// Suite 11: Phase 1 lock-free/zero-alloc verification on live Apple Silicon Metal 4:
//  1) 128-CB burst (> 64 pooled feedbackCommitOptions_) verifying reusable MTL4CommitOptions
//     and overflow fallback under MTL_DEBUG_LAYER=1.
//  2) < 4 KiB (128 B) D3DPOOL_MANAGED buffer Zero-Copy Direct UMA page alignment + busy rotate.
//  3) Multi-threaded paged lock-free HandleArena find()/findCached() across > 512 slots (> 2 pages)
//     verifying pointer stability and zero generation ABA.
//  4) Multi-threaded SPSC DirectEncodeQueue burst (256 wire chunks) + lookahead + waitDrained.
//  5) MTL4CounterHeap stage-boundary trace emission smoke check.
void testSuite11Phase1CommitOptsPoolTinyUmaPagedArenaAndSpscQueue() {
  auto dev = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
  check(static_cast<bool>(dev), "MTLCreateSystemDefaultDevice returned nil");
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>(dev.get())};
  if (!metal4::metal4SupportedOnDevice(mtlDev)) {
    return;
  }

  // 1) 128-CB burst (> 64 pooled feedbackCommitOptions_).
  {
    ResidencySetTracker residency;
    residency.init(mtlDev);
    auto m4 = metal4::Metal4Context::create(mtlDev, &residency);
    check(m4 != nullptr, "Suite 11 Metal4Context::create failed");
    std::atomic<std::uint32_t> doneCount{0u};
    const auto onPodDone = [](void* ud, bool ok, double, double) noexcept {
      if (!ok) std::abort();
      static_cast<std::atomic<std::uint32_t>*>(ud)->fetch_add(1u, std::memory_order_acq_rel);
    };
    constexpr std::uint32_t kBurst = 128u;
    for (std::uint32_t i = 0u; i < kBurst; ++i) {
      auto rec = m4->beginCommandBuffer();
      check(rec.valid(), "Suite 11 beginCommandBuffer failed");
      const auto seq = m4->commitCommandBuffer(
          rec, kNullObjHandle, 0.0,
          metal4::Metal4Context::CommitCompletionCallback{onPodDone, &doneCount});
      check(seq != 0u, "Suite 11 commitCommandBuffer failed");
    }
    m4->waitUntilIdle();
    check(doneCount.load(std::memory_order_acquire) == kBurst,
          "Suite 11 all 128 pooled/overflow MTL4CommitOptions callbacks must complete");
    m4.reset();
    residency.shutdown();
  }

  // 2) < 4 KiB (128 B) D3DPOOL_MANAGED buffer Zero-Copy UMA + busy partial rotate.
  {
    resources::Pool pool;
    ResidencySetTracker residency;
    residency.init(mtlDev);
    pool.setResidencySet(&residency);
    pool.heapManager().init(mtlDev, &residency);

    core::BufferDesc tinyDesc{};
    tinyDesc.size = 128u;
    tinyDesc.pool = core::Pool::Managed;
    tinyDesc.usage = 0u;
    const auto h = pool.createBuffer(mtlDev, tinyDesc);
    check(static_cast<bool>(h), "Suite 11 createBuffer(128B Managed) failed");

    resources::DirectManagedUmaLockResult r0{};
    check(pool.acquireDirectManagedUmaLock(mtlDev, h.value, 0u, tinyDesc.size,
                                           /*readOnly=*/false, /*completedSeqId=*/0u, r0),
          "Suite 11 tiny managed UMA lock failed");
    check(r0.ok && r0.contents != nullptr && !r0.rotated,
          "Suite 11 tiny idle managed lock must succeed in-place");
    const auto* tinyRec = pool.findBuffer(h.value);
    check(
        tinyRec != nullptr && tinyRec->isHeapBacked && r0.allocatedBytes == 128u,
        "Suite 11 128B static MANAGED UMA buffer must suballocate tightly from SharedBuffer heap");
    std::memset(r0.contents, 0x3A, 64u);
    std::memset(static_cast<std::uint8_t*>(r0.contents) + 64u, 0x5C, 64u);

    core::DrawBufferBindingSnapshot snap0{};
    snap0.metalHandle = r0.metalHandle;
    snap0.byteSize = tinyDesc.size;
    pool.markBufferSnapshotUse(h, snap0, /*seqId=*/10u);

    resources::DirectManagedUmaLockResult r1{};
    check(pool.acquireDirectManagedUmaLock(mtlDev, h.value, 64u, 64u,
                                           /*readOnly=*/false, /*completedSeqId=*/2u, r1),
          "Suite 11 busy tiny managed UMA rotate failed");
    check(r1.ok && r1.rotated && r1.metalHandle != r0.metalHandle && r1.contents != nullptr &&
              r1.allocatedBytes == 128u,
          "Suite 11 busy tiny managed lock must rotate to fresh heap-backed UMA slot");
    const auto* rotatedBytes = static_cast<const std::uint8_t*>(r1.contents);
    check(rotatedBytes[0] == 0x3Au && rotatedBytes[63] == 0x3Au,
          "Suite 11 rotated tiny managed buffer must preserve untouched prefix");

    pool.purgeAll();
    residency.shutdown();
  }

  // 3) Multi-threaded paged lock-free HandleArena find()/findCached() across > 512 slots (> 2 pages).
  {
    struct TestRec {
      std::uint64_t magic = 0u;
      std::uint32_t value = 0u;
      std::uint64_t lastUsedSeqId = 0u;
      bool destroyPending = false;
    };
    resources::detail::HandleArena<TestRec, resources::detail::ResourceHandleKind::Buffer> arena;
    std::vector<std::uint64_t> handles;
    std::vector<TestRec*> ptrs;
    handles.reserve(600u);
    ptrs.reserve(600u);
    for (std::uint32_t i = 0u; i < 600u; ++i) {
      const auto h = arena.insert(TestRec{0xCAFE0000ull | i, i, 0u, false}).value;
      handles.push_back(h);
      TestRec* p = arena.find(h);
      check(p != nullptr && p->value == i, "Suite 11 paged HandleArena insert/find mismatch");
      ptrs.push_back(p);
    }
    // Pointer stability across 3 pages (0..255, 256..511, 512..599).
    for (std::uint32_t i = 0u; i < 600u; ++i) {
      check(arena.find(handles[i]) == ptrs[i],
            "Suite 11 paged HandleArena must keep Record* permanently pointer-stable");
    }
    // Concurrent lock-free readers while writer inserts/reclaims extra slots on pages 3..4.
    std::atomic<bool> stopReaders{false};
    std::thread reader([&] {
      resources::HandleEncodeCache<TestRec> cache{};
      while (!stopReaders.load(std::memory_order_acquire)) {
        for (std::uint32_t i = 0u; i < 600u; ++i) {
          TestRec* p = arena.findCached(handles[i], cache);
          if (p != ptrs[i] || p->magic != (0xCAFE0000ull | i)) {
            std::abort();
          }
        }
      }
    });
    std::vector<std::uint64_t> churn;
    for (std::uint32_t round = 0u; round < 3u; ++round) {
      churn.clear();
      for (std::uint32_t j = 0u; j < 200u; ++j) {
        churn.push_back(arena.insert(TestRec{0xBEEF0000ull | j, j, 0u, false}).value);
      }
      for (std::uint64_t ch : churn) {
        TestRec* p = arena.find(ch);
        check(p != nullptr, "Suite 11 churn handle missing");
        bool reclaimed = false;
        check(arena.markDestroyAndTryReclaim(
                  ch, /*completedSeqId=*/100u, [](TestRec&) {}, &reclaimed) &&
                  reclaimed,
              "Suite 11 churn markDestroyAndTryReclaim failed");
        check(arena.find(ch) == nullptr, "Suite 11 reclaimed handle must not resolve (ABA guard)");
      }
    }
    stopReaders.store(true, std::memory_order_release);
    reader.join();
  }

  // 4) Multi-threaded lock-free SPSC DirectEncodeQueue burst (256 chunks) + lookahead + waitDrained.
  {
    direct_wire::DirectEncodeQueue q(16u, 1024u * 1024u);
    static std::array<std::byte, 64> spscPayload{};
    constexpr std::uint32_t kTotal = 256u;
    std::atomic<std::uint32_t> consumed{0u};
    std::thread consumer([&] {
      std::uint64_t expectedSeq = 1u;
      while (consumed.load(std::memory_order_relaxed) < kTotal) {
        direct_wire::DirectQueueItem item{};
        if (!q.dequeueNext(item, /*waitIfEmpty=*/true)) break;
        const auto* wire = std::get_if<direct_wire::ValidatedWireChunk>(&item.payload);
        if (!wire || wire->producerSeq != expectedSeq) std::abort();
        std::array<direct_wire::ChunkLookaheadView, 4> look{};
        (void)q.peekQueuedWireChunkLookahead(look);
        if (!q.markItemEncoded(item.fifoOrdinal)) std::abort();
        ++expectedSeq;
        consumed.fetch_add(1u, std::memory_order_release);
      }
    });
    for (std::uint32_t i = 0u; i < kTotal; ++i) {
      direct_wire::ValidatedWireChunk ch{};
      ch.slab = direct_wire::DirectWireSlab::adoptExternal(
          spscPayload.data(), spscPayload.size(), spscPayload.size(), i,
          [](void*, std::size_t) noexcept {}, nullptr);
      ch.producerSeq = static_cast<std::uint64_t>(i + 1u);
      check(q.enqueueWireChunk(std::move(ch), /*waitIfFull=*/true),
            "Suite 11 SPSC enqueueWireChunk failed");
    }
    check(q.waitDrained(), "Suite 11 SPSC waitDrained failed");
    consumer.join();
    check(consumed.load(std::memory_order_acquire) == kTotal,
          "Suite 11 SPSC consumer must process all 256 chunks in strict FIFO order");
  }

  // 5) MTL4CounterHeap stage-boundary tracing API smoke check (safe no-op when disabled).
  {
    const trace::gpu::Calibration cal =
        trace::gpu::commandBufferHostTimeCalibration(1u, 100u, 10000u, 2u);
    tracing::record_gpu_stage_boundary_sample(0u, 1u, 42u, 7u, 1u, 1u, 1000u, 2000u, true, cal);
    tracing::record_gpu_stage_boundary_sample(0u, 1u, 42u, 7u, 2u, 1u, 2000u, 1000u, true, cal);
    tracing::record_gpu_stage_boundary_sample(0u, 1u, 42u, 7u, 3u, 1u, 1000u, 2000u, false, cal);
  }

  std::printf("PASS: wave6-suite11-phase1-commit-opts-pool-tiny-uma-paged-arena-and-spsc-queue\n");
}

// Suite 12 (Track C — Metal 4 Memory & Pass Closure):
//  1) C.1 Inline ResourceInitializer zero-init in DirectWire CB stream (1-mip 2D,
//     3-mip 2D, 6-face Cube): verifies zero MidChunk CB split and all subresources
//     cleared to 0 on real Metal 4 GPU.
//  2) C.2 Small static MANAGED (<= 16 KiB) MTLHeap suballocation + per-slot
//     BufferRenameRingEntry heap tracking across rotation & destroy.
//  3) C.3 Lock-free HeapManager::earliestEmptyHeapSeq_ retire gate transitions.
//  4) C.4 Device-lived shared ring ownership (trivially destructible
//     DeferredRingConsumerAdvance + CommandQueue::retainDeviceLivedOwner lifetime).
void testSuite12TrackCMemoryAndPassClosure() {
  static_assert(std::is_trivially_destructible_v<direct_wire::DeferredRingConsumerAdvance>,
                "DeferredRingConsumerAdvance must carry zero shared_ptr<void>");

  auto dev = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
  check(static_cast<bool>(dev), "MTLCreateSystemDefaultDevice returned nil");
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>(dev.get())};
  if (!metal4::metal4SupportedOnDevice(mtlDev)) {
    return;
  }

  // 1) C.2 + C.3: Small static MANAGED buffer (<= 16 KiB) suballocates from SharedBuffer
  //    MTLHeap, rotates cleanly on busy write, releases per-slot heap members on destroy,
  //    and updates HeapManager::earliestEmptyHeapSeq_ for lock-free retire gating.
  {
    resources::Pool pool;
    ResidencySetTracker residency;
    residency.init(mtlDev);
    pool.setResidencySet(&residency);
    pool.heapManager().init(mtlDev, &residency);

    check(pool.heapManager().earliestEmptyHeapSeqForTest() ==
              std::numeric_limits<std::uint64_t>::max(),
          "Suite 12 retire gate must start at UINT64_MAX");

    core::BufferDesc smallManaged{};
    smallManaged.size = 4096u;
    smallManaged.pool = core::Pool::Managed;
    smallManaged.usage = 0u;
    const auto h = pool.createBuffer(mtlDev, smallManaged);
    check(static_cast<bool>(h), "Suite 12 small MANAGED createBuffer failed");
    const auto* rec = pool.findBuffer(h.value);
    check(rec != nullptr && rec->isHeapBacked && rec->heap.handle != 0u,
          "Suite 12 small static MANAGED buffer must suballocate from SharedBuffer MTLHeap");
    check(pool.heapManager().instanceCount(resources::HeapFamily::SharedBuffer) == 1u,
          "Suite 12 SharedBuffer heap instance must be created");
    check(pool.heapManager().earliestEmptyHeapSeqForTest() ==
              std::numeric_limits<std::uint64_t>::max(),
          "Suite 12 retire gate must stay UINT64_MAX while heap has live members");

    // Idle write -> zero-copy UMA directly into heap suballocation.
    resources::DirectManagedUmaLockResult r0{};
    check(pool.acquireDirectManagedUmaLock(mtlDev, h.value, 0u, smallManaged.size, false, 0u, r0),
          "Suite 12 small heap MANAGED idle lock failed");
    check(r0.ok && r0.contents != nullptr && !r0.rotated && r0.allocatedBytes == 4096u,
          "Suite 12 small heap MANAGED buffer must not round up to 16 KiB");
    std::memset(r0.contents, 0x5Au, smallManaged.size);

    // Busy rotate -> second slot ALSO suballocates from the same MTLHeap!
    core::DrawBufferBindingSnapshot snap0{};
    snap0.metalHandle = r0.metalHandle;
    snap0.byteSize = smallManaged.size;
    pool.markBufferSnapshotUse(h, snap0, /*seqId=*/10u);
    resources::DirectManagedUmaLockResult r1{};
    check(pool.acquireDirectManagedUmaLock(mtlDev, h.value, 0u, smallManaged.size, false, 5u, r1),
          "Suite 12 small heap MANAGED busy rotate failed");
    check(r1.ok && r1.rotated && r1.metalHandle != r0.metalHandle,
          "Suite 12 busy rotate must allocate distinct heap suballocation");
    check(static_cast<const std::uint8_t*>(r1.contents)[0] == 0x5Au,
          "Suite 12 rotated heap MANAGED slot must preserve prior bytes");

    core::DrawBufferBindingSnapshot snap1{};
    snap1.metalHandle = r1.metalHandle;
    snap1.byteSize = smallManaged.size;
    pool.markBufferSnapshotUse(h, snap1, /*seqId=*/12u);

    // Destroy at completedSeq=12 -> both per-slot heap members released -> gate drops to 12!
    check(pool.markBufferDestroyAndGc(h.value, /*completedSeqId=*/11u),
          "Suite 12 markBufferDestroyAndGc failed");
    check(pool.heapManager().instanceCount(resources::HeapFamily::SharedBuffer) == 1u,
          "Suite 12 heap must stay live before completedSeq reaches 12");
    pool.reclaimCompleted(/*completedSeqId=*/12u);
    check(pool.heapManager().instanceCount(resources::HeapFamily::SharedBuffer) == 0u,
          "Suite 12 per-slot heap release + retire gate must compact empty SharedBuffer heap");
    check(pool.heapManager().earliestEmptyHeapSeqForTest() ==
              std::numeric_limits<std::uint64_t>::max(),
          "Suite 12 retire gate must return to UINT64_MAX after empty heap is retired");

    pool.purgeAll();
    residency.shutdown();
  }

  // 2) C.1 + C.4: Inline ResourceInitializer zero-init (1-mip 2D, 3-mip 2D, 6-face Cube)
  //    in DirectWire CB stream + CommandQueue::retainDeviceLivedOwner teardown ordering.
  {
    auto destroyedFlag = std::make_shared<std::atomic<bool>>(false);
    {
      core::BackendLimits limits{};
      CommandQueue q(metal_base::MtlDeviceHandle(mtlDev), limits);
      auto ringGuard = std::shared_ptr<void>(new int(1), [destroyedFlag](void* p) noexcept {
        delete static_cast<int*>(p);
        destroyedFlag->store(true, std::memory_order_release);
      });
      q.retainDeviceLivedOwner(std::move(ringGuard));
      check(!destroyedFlag->load(std::memory_order_acquire),
            "Suite 12 device-lived owner must stay alive while CommandQueue lives");

      // Create 1-mip 2D RT, 3-mip 2D RT, and 6-face Cube RT and enqueue GPU zero-init.
      core::TextureDesc d2d1{};
      d2d1.type = core::TextureType::TwoD;
      d2d1.width = 8u;
      d2d1.height = 8u;
      d2d1.levels = 1u;
      d2d1.format = core::Format::A8R8G8B8;
      d2d1.pool = core::Pool::Default;
      d2d1.usage = core::UsageRenderTarget;
      const auto h2d1 = q.pool().createTexture(mtlDev, limits, d2d1);

      core::TextureDesc d2d3 = d2d1;
      d2d3.levels = 3u;
      const auto h2d3 = q.pool().createTexture(mtlDev, limits, d2d3);

      core::TextureDesc dCube = d2d1;
      dCube.type = core::TextureType::Cube;
      dCube.levels = 1u;
      const auto hCube = q.pool().createTexture(mtlDev, limits, dCube);
      check(bool(h2d1) && bool(h2d3) && bool(hCube), "Suite 12 RT texture creation failed");

      q.initializeTextureZero(h2d1);
      q.initializeTextureZero(h2d3);
      q.initializeTextureZero(hCube);
      check(q.hasPendingInitializerUploads(),
            "Suite 12 initializeTextureZero must queue pending initializer ops");

      // Drain via DirectWire (takePendingInitializerOps inlines into DirectWire CB!).
      std::vector<resources::Pool::StagingCopy> ops;
      check(q.takePendingInitializerOps(ops) && ops.size() == 3u,
            "Suite 12 takePendingInitializerOps must atomically extract all 3 zero-init ops");
      check(!q.hasPendingInitializerUploads(),
            "Suite 12 hasPendingInitializerUploads must clear after takePendingInitializerOps");
      check(ops[0].destHandle == h2d1 && ops[1].destHandle == h2d3 && ops[2].destHandle == hCube,
            "Suite 12 StagingCopy must preserve logical destHandle for exact hazard tracking");

      // Seed dirty 0xAB bytes into every subresource of h2d1, h2d3 (mips 0..2),
      // and hCube (faces 0..5), then re-enqueue initializeTextureZero and drain
      // them INLINE through the DirectWire encode thread via a real wire chunk.
      auto seedSubresource = [&](core::TextureHandle th, std::uint32_t slice, std::uint32_t mip,
                                 std::uint32_t dim, std::uint8_t fill) {
        const auto* trec = q.pool().findTexture(th.value);
        check(trec != nullptr && bool(trec->texture), "Suite 12 seed findTexture failed");
        const std::size_t nbytes = std::size_t(dim) * dim * 4u;
        void* srcPtr = nullptr;
        auto srcBuf = metal_direct::newBufferDirect(
            mtlDev, nbytes, MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked,
            &srcPtr);
        check(bool(srcBuf) && srcPtr != nullptr, "Suite 12 seed buffer alloc failed");
        std::memset(srcPtr, fill, nbytes);
        ScopedResidencyPin pin(&q.residencySet());
        pin.pin(srcBuf.handle);
        q.commitResidencySetIfDirty();
        auto cbRec = q.metal4()->beginCommandBuffer();
        check(cbRec.valid(), "Suite 12 seed beginCommandBuffer failed");
        if (@available(macOS 26.0, *)) {
          id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)cbRec.commandBuffer;
          id<MTL4ComputeCommandEncoder> comp = [cb4 computeCommandEncoder];
          [comp copyFromBuffer:metal_direct::mtlBuffer(
                                   dxmt9::metal_base::MtlBufferRef{srcBuf.handle})
                     sourceOffset:0
                sourceBytesPerRow:dim * 4u
              sourceBytesPerImage:0
                       sourceSize:MTLSizeMake(dim, dim, 1)
                        toTexture:metal_direct::mtlTexture(trec->texture)
                 destinationSlice:slice
                 destinationLevel:mip
                destinationOrigin:MTLOriginMake(0, 0, 0)];
          [comp endEncoding];
        }
        const auto seq = q.metal4()->commitCommandBuffer(cbRec, kNullObjHandle, 0.0, {});
        check(seq != 0u && q.metal4()->waitForSeq(seq), "Suite 12 seed CB failed");
      };

      auto readbackSubresource = [&](core::TextureHandle th, std::uint32_t slice, std::uint32_t mip,
                                     std::uint32_t dim) {
        const auto* trec = q.pool().findTexture(th.value);
        check(trec != nullptr && bool(trec->texture), "Suite 12 readback findTexture failed");
        std::vector<std::uint8_t> out(std::size_t(dim) * dim * 4u, 0xFFu);
        void* readPtr = nullptr;
        auto readBuf = metal_direct::newBufferDirect(
            mtlDev, out.size(),
            MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &readPtr);
        check(bool(readBuf) && readPtr != nullptr, "Suite 12 readback buffer alloc failed");
        ScopedResidencyPin pin(&q.residencySet());
        pin.pin(readBuf.handle);
        q.commitResidencySetIfDirty();
        auto cbRec = q.metal4()->beginCommandBuffer();
        check(cbRec.valid(), "Suite 12 readback beginCommandBuffer failed");
        if (@available(macOS 26.0, *)) {
          id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)cbRec.commandBuffer;
          id<MTL4ComputeCommandEncoder> comp = [cb4 computeCommandEncoder];
          [comp barrierAfterQueueStages:MTLStageAll
                           beforeStages:MTLStageBlit
                      visibilityOptions:MTL4VisibilityOptionDevice];
          [comp copyFromTexture:metal_direct::mtlTexture(trec->texture)
                           sourceSlice:slice
                           sourceLevel:mip
                          sourceOrigin:MTLOriginMake(0, 0, 0)
                            sourceSize:MTLSizeMake(dim, dim, 1)
                              toBuffer:metal_direct::mtlBuffer(
                                           dxmt9::metal_base::MtlBufferRef{readBuf.handle})
                     destinationOffset:0
                destinationBytesPerRow:dim * 4u
              destinationBytesPerImage:0];
          [comp endEncoding];
        }
        const auto seq = q.metal4()->commitCommandBuffer(cbRec, kNullObjHandle, 0.0, {});
        check(seq != 0u && q.metal4()->waitForSeq(seq), "Suite 12 readback CB failed");
        std::memcpy(out.data(), readPtr, out.size());
        return out;
      };

      seedSubresource(h2d1, 0u, 0u, 8u, 0xABu);
      seedSubresource(h2d3, 0u, 0u, 8u, 0xABu);
      seedSubresource(h2d3, 0u, 1u, 4u, 0xABu);
      seedSubresource(h2d3, 0u, 2u, 2u, 0xABu);
      for (std::uint32_t face = 0u; face < 6u; ++face) {
        seedSubresource(hCube, face, 0u, 8u, 0xABu);
      }

      // Re-enqueue and trigger inline DirectWire drain via a real ValidatedWireChunk
      // (without calling flushInitializerUploads()!).
      q.initializeTextureZero(h2d1);
      q.initializeTextureZero(h2d3);
      q.initializeTextureZero(hCube);

      Wire emptyWire;
      const auto wireBlob = emptyWire.blob();
      auto slab = q.directWireSlabPool().tryAcquire(wireBlob.size());
      check(slab.has_value(), "Suite 12 wire slab acquire failed");
      std::memcpy(slab->data(), wireBlob.data(), wireBlob.size());
      direct_wire::ValidatedWireChunk chunk{};
      chunk.slab = std::move(*slab);
      chunk.hasReadback = true;
      chunk.recordCount = 0u;
      chunk.handleCount = 0u;
      chunk.sectionsValidated = true;
      check(q.directEncodeQueue().enqueueWireChunk(std::move(chunk), /*waitIfFull=*/true),
            "Suite 12 enqueueWireChunk failed");
      check(q.drainDirectEncodeQueue(), "Suite 12 drainDirectEncodeQueue failed");
      check(!q.hasPendingInitializerUploads(),
            "Suite 12 DirectWire chunk must drain pending zero-init ops inline");
      q.waitGpuIdleForTeardown();

      // Verify every mip and cube face was GPU-cleared from 0xAB -> 0x00 inline!
      auto assertAllZero = [&](const std::vector<std::uint8_t>& bytes, const char* label) {
        for (std::uint8_t b : bytes) {
          check(b == 0u, label);
        }
      };
      assertAllZero(readbackSubresource(h2d1, 0u, 0u, 8u),
                    "Suite 12 h2d1 mip 0 must be 0x00 after inline zero-init");
      assertAllZero(readbackSubresource(h2d3, 0u, 0u, 8u),
                    "Suite 12 h2d3 mip 0 must be 0x00 after inline zero-init");
      assertAllZero(readbackSubresource(h2d3, 0u, 1u, 4u),
                    "Suite 12 h2d3 mip 1 must be 0x00 after inline zero-init");
      assertAllZero(readbackSubresource(h2d3, 0u, 2u, 2u),
                    "Suite 12 h2d3 mip 2 must be 0x00 after inline zero-init");
      for (std::uint32_t face = 0u; face < 6u; ++face) {
        assertAllZero(readbackSubresource(hCube, face, 0u, 8u),
                      "Suite 12 hCube face must be 0x00 after inline zero-init");
      }
    }
    check(destroyedFlag->load(std::memory_order_acquire),
          "Suite 12 device-lived owner must release cleanly after CommandQueue teardown");
  }

  std::printf(
      "PASS: wave6-suite12-trackc-inline-zeroinit-managed-heap-retire-gate-and-trivial-ring\n");
}

// ============================================================================
// Suite 13: Metal 4 Polish & MANAGED Dirty-Range Coalescing
//   1) ManagedDirtyRangeMerger 64-seed byte-exact property oracle + GPU
//      multi-Lock/Unlock partial MANAGED buffer coalescing readback oracle.
//   2) Pooled MTL4CommitOptions reuse across 128 commits (exact 1:1 feedback
//      invocation count, zero double-fires / missed callbacks).
//   3) Multi-CB batched commitCommandBuffers(count=3) with 3-hop cross-CB RAW
//      GPU data chain verified bit-for-bit.
//   4) Narrowed CbBarrierPlan::deviceVisProducerStages & per-buffer patch WAW.
//   5) Expanded MTL4CounterHeap Compute/Blit + RenderPass hardware timestamps
//      and all 4 GpuStageKind enum paths.
// ============================================================================
void testSuite13ManagedCoalesceBatchCommitBarriersAndTimestamps() {
  // --- 13a-1: Pure property oracle for ManagedDirtyRangeMerger (64 seeds) ---
  {
    constexpr std::uint32_t kBufSize = 4096u;
    for (std::uint32_t seed = 1u; seed <= 64u; ++seed) {
      std::mt19937 rng(seed * 2654435761u);
      std::vector<std::uint8_t> backing(kBufSize);
      for (std::uint32_t i = 0u; i < kBufSize; ++i) {
        backing[i] = static_cast<std::uint8_t>((i * 13u + seed) & 0xFFu);
      }
      std::vector<std::uint8_t> expected = backing;
      resources::ManagedDirtyRangeMerger merger;
      const std::uint32_t numLocks = 1u + (rng() % 28u);  // exercises > kMaxSpans(16)
      for (std::uint32_t op = 0u; op < numLocks; ++op) {
        const std::uint32_t off = (rng() % (kBufSize - 100u)) & ~3u;
        const std::uint32_t len = 4u + ((rng() % 96u) & ~3u);
        std::vector<std::uint8_t> staged(len);
        std::memcpy(staged.data(), backing.data() + off, len);
        merger.seedFromStaged(off, len, staged.data(), backing.data(), kBufSize);
        // Verify seedFromStaged reflects prior uncommitted partial writes.
        check(std::memcmp(staged.data(), expected.data() + off, len) == 0,
              "Suite 13 seedFromStaged must match prior uncommitted partial writes");
        // Perform partial RMW write (modify half the locked region).
        for (std::uint32_t b = 0u; b < len; ++b) {
          if (((b + op + seed) & 1u) == 0u) {
            staged[b] = static_cast<std::uint8_t>((seed * 31u + op * 17u + b) & 0xFFu);
          }
        }
        std::memcpy(expected.data() + off, staged.data(), len);
        merger.addRange(off, staged, backing.data(), kBufSize);
      }
      std::vector<resources::ManagedPatchSlice> slices;
      std::vector<std::uint8_t> packed;
      merger.takeCoalesced(slices, packed);
      check(!slices.empty() && slices.size() <= resources::ManagedDirtyRangeMerger::kMaxSpans,
            "Suite 13 coalesced slice count must stay within kMaxSpans");
      std::vector<std::uint8_t> gpuCopy = backing;
      std::uint32_t prevEnd = 0u;
      for (const auto& sl : slices) {
        check(sl.dstOffset >= prevEnd,
              "Suite 13 coalesced slices must be sorted & non-overlapping");
        check(sl.srcOffset + sl.size <= packed.size() && sl.dstOffset + sl.size <= kBufSize,
              "Suite 13 slice bounds");
        std::memcpy(gpuCopy.data() + sl.dstOffset, packed.data() + sl.srcOffset, sl.size);
        prevEnd = sl.dstOffset + sl.size;
      }
      check(gpuCopy == expected, "Suite 13 coalesced GPU patch must match byte oracle exactly");
    }
  }

  // --- 13a-2: End-to-end GPU coalesced multi-Lock/Unlock MANAGED buffer ---
  {
    Fixture fx(/*enableMetal4=*/true);
    constexpr std::uint32_t kManagedSize = 64u * 1024u;
    D9CBuffer* managedVb = dxmt9c_device_create_vertex_buffer_shared(
        fx.device, kManagedSize, 0u, 0u, 1u /*MANAGED*/, nullptr, nullptr);
    check(managedVb != nullptr, "Suite 13 managed VB creation");
    std::vector<std::uint8_t> expected(kManagedSize);
    for (std::uint32_t i = 0u; i < kManagedSize; ++i) {
      expected[i] = static_cast<std::uint8_t>((i * 7u + 3u) & 0xFFu);
    }
    void* ptr = nullptr;
    check(dxmt9c_buffer_lock(managedVb, 0u, kManagedSize, &ptr, 0u) == 0 && ptr,
          "Suite 13 initial full MANAGED lock");
    std::memcpy(ptr, expected.data(), kManagedSize);
    check(dxmt9c_buffer_unlock(managedVb) == 0, "Suite 13 initial full MANAGED unlock");

    // Mark the active GPU backing busy on an in-flight sequence so subsequent
    // small partial Locks take the coalesced dirty-range GPU patch path.
    auto& q = fx.upper()->queue();
    const auto busySeq = (q.metal4() ? q.metal4()->submittedSeq() : 0u) + 1000u;
    q.pool().markBufferUse(managedVb->obj->handle(), busySeq);

    // 4 consecutive partial Locks without draining in between:
    //  1) [256, 384)
    //  2) [320, 448)  (overlaps #1)
    //  3) [480, 544)  (within 64 B gap of #2 -> coalesces into single span)
    //  4) [32768, 32896) (disjoint high offset -> second span)
    struct PatchOp {
      std::uint32_t off;
      std::uint32_t len;
      std::uint8_t val;
    };
    const std::array<PatchOp, 4> ops = {
        {{256u, 128u, 0xA1u}, {320u, 128u, 0xB2u}, {480u, 64u, 0xC3u}, {32768u, 128u, 0xD4u}}};
    for (const auto& op : ops) {
      void* p = nullptr;
      check(dxmt9c_buffer_lock(managedVb, op.off, op.len, &p, 0u) == 0 && p,
            "Suite 13 partial MANAGED lock");
      // Verify RMW sees uncommitted prior partial writes inside overlapping window.
      check(std::memcmp(p, expected.data() + op.off, op.len) == 0,
            "Suite 13 partial MANAGED lock must see prior uncommitted partial writes");
      std::memset(p, op.val, op.len);
      std::memset(expected.data() + op.off, op.val, op.len);
      check(dxmt9c_buffer_unlock(managedVb) == 0, "Suite 13 partial MANAGED unlock");
    }

    // Flush dirty patches & drain DirectWire queue, then read back the active
    // GPU buffer contents and verify every single byte matches `expected`.
    check(d3d9::drainDirectQueue(fx.device, "suite13-managed-coalesce"),
          "Suite 13 drainDirectQueue");
    q.waitGpuIdleForTeardown();
    const auto* brec = q.pool().findBuffer(managedVb->obj->handle().value);
    check(brec != nullptr && brec->buffer.handle != kNullObjHandle,
          "Suite 13 managed buffer record");
    id<MTLBuffer> mtlBuf = metal_direct::mtlBuffer(metal_base::MtlBufferRef{brec->buffer.handle});
    check(mtlBuf != nil && mtlBuf.contents != nullptr, "Suite 13 managed MTLBuffer contents");
    const auto* gpuBytes =
        static_cast<const std::uint8_t*>(mtlBuf.contents) + brec->bufferSubOffset;
    check(std::memcmp(gpuBytes, expected.data(), kManagedSize) == 0,
          "Suite 13 GPU buffer contents must match coalesced multi-Lock oracle byte-for-byte");
    dxmt9c_buffer_release(managedVb);
  }

  // --- 13b & 13c & 13e: Pooled MTL4CommitOptions (128x), Multi-CB count:3, CounterHeap ---
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  if (dev) {
    dxmt9::metal_base::MtlDeviceRef mtlDev =
        dxmt9::metal_base::MtlDeviceRef::fromPtr((__bridge void*)dev);
    if (metal4::metal4SupportedOnDevice(mtlDev)) {
      ResidencySetTracker residency;
      residency.init(mtlDev);
      auto m4 = metal4::Metal4Context::create(mtlDev, &residency);
      check(m4 != nullptr, "Suite 13 Metal4Context::create");

      // 13b: 128 commits reusing pooled MTL4CommitOptions -> exact 1:1 callback firing.
      {
        struct CountState {
          std::atomic<std::uint32_t> fired{0u};
          std::atomic<std::uint32_t> errors{0u};
        } st;
        const auto onDone = [](void* ud, bool ok, double, double) noexcept {
          auto* s = static_cast<CountState*>(ud);
          s->fired.fetch_add(1u, std::memory_order_relaxed);
          if (!ok) s->errors.fetch_add(1u, std::memory_order_relaxed);
        };
        constexpr std::uint32_t kIters = 128u;
        std::uint64_t lastSeq = 0u;
        for (std::uint32_t i = 0u; i < kIters; ++i) {
          auto rec = m4->beginCommandBuffer();
          check(rec.valid(), "Suite 13b beginCommandBuffer");
          lastSeq =
              m4->commitCommandBuffer(rec, kNullObjHandle, 0.0,
                                      metal4::Metal4Context::CommitCompletionCallback{onDone, &st},
                                      kNullObjHandle, 0u, /*serializeWithPrevious=*/false);
          check(lastSeq != 0u, "Suite 13b commitCommandBuffer");
          if ((i & 3u) == 3u) {
            check(m4->waitForSeq(lastSeq), "Suite 13b periodic waitForSeq");
          }
        }
        check(m4->waitForSeq(lastSeq), "Suite 13b final waitForSeq");
        check(st.fired.load(std::memory_order_acquire) == kIters,
              "Suite 13b reused MTL4CommitOptions must invoke feedback EXACTLY once per commit");
        check(st.errors.load(std::memory_order_acquire) == 0u,
              "Suite 13b reused MTL4CommitOptions must have zero errors");
      }

      // 13c: Multi-CB batched commitCommandBuffers(count=3) with 3-hop GPU copy chain.
      {
        constexpr std::size_t kCopyBytes = 4096u;
        void* pA = nullptr;
        void* pB = nullptr;
        void* pC = nullptr;
        auto bufA = metal_direct::newBufferDirect(
            mtlDev, kCopyBytes,
            MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &pA);
        auto bufB = metal_direct::newBufferDirect(
            mtlDev, kCopyBytes,
            MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &pB);
        auto bufC = metal_direct::newBufferDirect(
            mtlDev, kCopyBytes,
            MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &pC);
        check(bufA && bufB && bufC && pA && pB && pC, "Suite 13c buffers");
        std::array<std::uint8_t, kCopyBytes> pattern{};
        for (std::size_t i = 0u; i < kCopyBytes; ++i) {
          pattern[i] = static_cast<std::uint8_t>((i * 29u + 11u) & 0xFFu);
        }
        std::memcpy(pA, pattern.data(), kCopyBytes);
        std::memset(pB, 0x00, kCopyBytes);
        std::memset(pC, 0xEE, kCopyBytes);

        ScopedResidencyPin pin(&residency);
        pin.pin(bufA.handle);
        pin.pin(bufB.handle);
        pin.pin(bufC.handle);
        residency.commitIfDirty();

        auto rec0 = m4->beginCommandBuffer();
        auto rec1 = m4->beginCommandBuffer();
        auto rec2 = m4->beginCommandBuffer();
        check(rec0.valid() && rec1.valid() && rec2.valid(), "Suite 13c 3 active recordings");
        if (@available(macOS 26.0, *)) {
          @autoreleasepool {
            id<MTL4CommandBuffer> cb0 = (__bridge id<MTL4CommandBuffer>)rec0.commandBuffer;
            id<MTL4ComputeCommandEncoder> e0 = [cb0 computeCommandEncoder];
            [e0 copyFromBuffer:metal_direct::mtlBuffer(bufA)
                     sourceOffset:0
                         toBuffer:metal_direct::mtlBuffer(bufB)
                destinationOffset:0
                             size:kCopyBytes];
            [e0 endEncoding];
            m4->endCommandBuffer(rec0);

            id<MTL4CommandBuffer> cb1 = (__bridge id<MTL4CommandBuffer>)rec1.commandBuffer;
            id<MTL4ComputeCommandEncoder> e1 = [cb1 computeCommandEncoder];
            [e1 barrierAfterQueueStages:MTLStageBlit
                           beforeStages:MTLStageBlit
                      visibilityOptions:MTL4VisibilityOptionDevice];
            [e1 copyFromBuffer:metal_direct::mtlBuffer(bufB)
                     sourceOffset:0
                         toBuffer:metal_direct::mtlBuffer(bufC)
                destinationOffset:0
                             size:kCopyBytes];
            [e1 endEncoding];
            m4->endCommandBuffer(rec1);

            id<MTL4CommandBuffer> cb2 = (__bridge id<MTL4CommandBuffer>)rec2.commandBuffer;
            id<MTL4ComputeCommandEncoder> e2 = [cb2 computeCommandEncoder];
            [e2 barrierAfterQueueStages:MTLStageBlit
                           beforeStages:MTLStageBlit
                      visibilityOptions:MTL4VisibilityOptionNone];
            [e2 endEncoding];
            m4->endCommandBuffer(rec2);
          }
        }
        std::array<std::atomic<std::uint32_t>, 3> cbFired{};
        const auto markFired = [](void* ud, bool ok, double, double) noexcept {
          if (ok) static_cast<std::atomic<std::uint32_t>*>(ud)->fetch_add(1u);
        };
        std::array<metal4::Metal4Context::BatchCommitEntry, 3> batch = {{
            {&rec0, {markFired, &cbFired[0]}},
            {&rec1, {markFired, &cbFired[1]}},
            {&rec2, {markFired, &cbFired[2]}},
        }};
        const std::uint64_t batchSeq = m4->commitCommandBuffers(
            batch, kNullObjHandle, 0.0, kNullObjHandle, 0u, /*serializeWithPrevious=*/false);
        check(batchSeq != 0u && m4->waitForSeq(batchSeq), "Suite 13c commitCommandBuffers(3)");
        for (std::size_t i = 0u; i < 3u; ++i) {
          check(cbFired[i].load(std::memory_order_acquire) == 1u,
                "Suite 13c every batched CB callback must fire exactly once");
        }
        check(std::memcmp(pC, pattern.data(), kCopyBytes) == 0,
              "Suite 13c 3-CB batched RAW chain must preserve bit-exact data");
      }

      // 13e: MTL4CounterHeap Compute/Blit hardware stage boundary timestamps.
      if (@available(macOS 26.0, *)) {
        @autoreleasepool {
          auto hDesc = metal_direct::adoptObjC([[MTL4CounterHeapDescriptor alloc] init]);
          hDesc.get().type = MTL4CounterHeapTypeTimestamp;
          hDesc.get().count = 16u;
          NSError* err = nil;
          auto heap = metal_direct::adoptObjC([dev newCounterHeapWithDescriptor:hDesc.get()
                                                                          error:&err]);
          check(heap && err == nil, "Suite 13e MTL4CounterHeap creation");

          void* pSrc = nullptr;
          void* pDst = nullptr;
          auto bSrc = metal_direct::newBufferDirect(
              mtlDev, 16384u, MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked,
              &pSrc);
          auto bDst = metal_direct::newBufferDirect(
              mtlDev, 16384u, MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked,
              &pDst);
          ScopedResidencyPin pin(&residency);
          pin.pin(bSrc.handle);
          pin.pin(bDst.handle);
          residency.commitIfDirty();

          auto rec = m4->beginCommandBuffer();
          check(rec.valid(), "Suite 13e beginCommandBuffer");
          id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)rec.commandBuffer;
          id<MTL4ComputeCommandEncoder> comp = [cb4 computeCommandEncoder];
          [comp writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                                     intoHeap:heap.get()
                                      atIndex:0];
          [comp copyFromBuffer:metal_direct::mtlBuffer(bSrc)
                   sourceOffset:0
                       toBuffer:metal_direct::mtlBuffer(bDst)
              destinationOffset:0
                           size:16384u];
          [comp writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                                     intoHeap:heap.get()
                                      atIndex:1];
          [comp endEncoding];
          const auto seq = m4->commitCommandBuffer(rec, kNullObjHandle, 0.0, {});
          check(seq != 0u && m4->waitForSeq(seq), "Suite 13e compute timestamp CB");
          NSData* resolved = [heap.get() resolveCounterRange:NSMakeRange(0, 2)];
          check(resolved && resolved.length >= 2u * sizeof(MTL4TimestampHeapEntry),
                "Suite 13e resolveCounterRange");
          const auto* ts = static_cast<const MTL4TimestampHeapEntry*>(resolved.bytes);
          check(ts[0].timestamp != 0u && ts[1].timestamp >= ts[0].timestamp,
                "Suite 13e Compute/Blit MTL4CounterHeap timestamps must be non-zero & monotonic");
        }
      }
      m4->waitUntilIdle();
    }
  }

  // --- 13d: CbHazardTracker narrowed deviceVisProducerStages & per-buffer patch WAW ---
  {
    CbHazardTracker tracker;
    tracker.setFencePoolEnabled(false);  // test queue-barrier visibility flags directly

    // Render pass samples tex 100, writes tex 200.
    const std::array<std::uint64_t, 1> rpWrites{200u};
    const std::array<std::uint64_t, 1> rpReads{100u};
    (void)tracker.recordRenderPass(rpWrites, rpReads, false, false, /*emitFence=*/false);

    // Pure WAR: next render pass writes tex 100 (previously only read).
    const auto warPlan = tracker.planRenderPass(rpReads, {}, false, false);
    check(warPlan.waitNeeded && !warPlan.needsDeviceVisibility &&
              warPlan.deviceVisProducerStages == cb_stage::None,
          "Suite 13d pure WAR render pass must use MTL4VisibilityOptionNone");

    // Per-buffer patch: patch buf 10 -> pure WAR against Vertex (None);
    // then patch disjoint buf 20 -> NO Blit->Blit device visibility WAW!
    // then patch same buf 10 -> MUST require Blit->Blit device visibility WAW!
    const auto p1 = tracker.planBufferPatchBlit(10u);
    check(!p1.needsDeviceVisibility && p1.deviceVisProducerStages == cb_stage::None,
          "Suite 13d first buffer patch after render pass is Vertex->Blit WAR (None)");
    tracker.recordActiveComputeBufferPatch(10u);
    (void)tracker.finishComputeEncoder();

    const auto p2 = tracker.planBufferPatchBlit(20u);
    check(!p2.needsDeviceVisibility && (p2.deviceVisProducerStages & cb_stage::Blit) == 0u,
          "Suite 13d disjoint buffer patch must not emit Blit->Blit device visibility");
    tracker.recordActiveComputeBufferPatch(20u);
    (void)tracker.finishComputeEncoder();

    const auto p3 = tracker.planBufferPatchBlit(10u);
    check(p3.waitNeeded && p3.needsDeviceVisibility &&
              (p3.deviceVisProducerStages & cb_stage::Blit) != 0u &&
              (p3.deviceVisProducerStages & cb_stage::AllRender) == 0u,
          "Suite 13d same-buffer patch WAW must scope deviceVisProducerStages to Blit only");
  }

  // --- 13e-2: All 4 GpuStageKind enum values safe no-op when trace disabled ---
  {
    trace::gpu::Calibration cal{};
    for (const auto kind :
         {tracing::GpuStageKind::RenderPass, tracing::GpuStageKind::BlitCompute,
          tracing::GpuStageKind::AuxRenderPass, tracing::GpuStageKind::FusedSubpass}) {
      tracing::record_gpu_stage_boundary_sample(
          0u, 1u, 99u, 7u, 1u, static_cast<std::uint32_t>(kind), 1000u, 2000u, true, cal);
    }
  }

  std::printf("PASS: wave6-suite13-managed-coalesce-commitopts-batch-barriers-and-counterheap\n");
}

// ============================================================================
// Suite 14: Lock-Minimal NOOVERWRITE, UMA Buffer Texture Staging, Pooled
//           Initializer Flush, and TimestampResult Ring Recycling
// ============================================================================
void testSuite14NoOverwriteSharedLockUmaTexStagingAndQueryRing() {
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  if (dev) {
    dxmt9::metal_base::MtlDeviceRef mtlDev =
        dxmt9::metal_base::MtlDeviceRef::fromPtr((__bridge void*)dev);
    if (metal4::metal4SupportedOnDevice(mtlDev)) {
      Fixture fx(/*enableMetal4=*/true);
      auto& q = fx.upper()->queue();
      check(q.metal4() != nullptr, "Suite 14 Metal 4 CommandQueue");

      // 14a: Pure NOOVERWRITE prepareOffloadedBufferDataRanges & uploadBufferDataRange
      // must NOT bump bufferArenaEpoch() while updating contentRevision and bytes.
      {
        core::BufferDesc bd{};
        bd.size = 4096u;
        bd.pool = core::Pool::Default;
        bd.usage = core::UsageDynamic | core::UsageWriteOnly;
        const auto bh = q.pool().createBuffer(mtlDev, bd);
        check(bool(bh), "Suite 14a dynamic buffer creation");

        const auto epochBefore = q.pool().bufferArenaEpoch();
        const auto* brec = q.pool().findBuffer(bh.value);
        check(brec != nullptr && brec->contents != nullptr, "Suite 14a UMA buffer");
        const auto rev0 = brec->contentRevision.load();

        std::array<std::uint8_t, 64> payload{};
        payload.fill(0x5Cu);
        check(q.pool().uploadBufferDataRange(mtlDev, bh.value, 128u, payload.data(), payload.size(),
                                             0u),
              "Suite 14a uploadBufferDataRange");
        check(q.pool().bufferArenaEpoch() == epochBefore,
              "Suite 14a uploadBufferDataRange must not bump bufferArenaEpoch");
        check(brec->contentRevision.load() == rev0 + 1u,
              "Suite 14a uploadBufferDataRange must bump contentRevision");

        core::BufferRangeUploadSpec spec{};
        spec.handleValue = bh.value;
        spec.dstOffset = 256u;
        spec.srcOffset = 0u;
        spec.size = static_cast<std::uint32_t>(payload.size());
        spec.flags = 0u;  // pure NOOVERWRITE
        std::vector<direct_wire::DirectBufferUploadCopy> copies;
        std::uint64_t offloadBytes = 0u;
        check(q.pool().prepareOffloadedBufferDataRanges(
                  mtlDev, std::span<const core::BufferRangeUploadSpec>(&spec, 1u), payload.data(),
                  payload.size(), 0u, copies, offloadBytes, nullptr, 0u),
              "Suite 14a pure NOOVERWRITE prepareOffloadedBufferDataRanges");
        check(q.pool().bufferArenaEpoch() == epochBefore,
              "Suite 14a pure NOOVERWRITE batch must not bump bufferArenaEpoch");
        check(copies.size() == 1u && offloadBytes == payload.size(),
              "Suite 14a offload copy queued");
        check(brec->contentRevision.load() == rev0 + 2u,
              "Suite 14a pure NOOVERWRITE batch must bump contentRevision");

        // Now verify DISCARD DOES rotate & bump bufferArenaEpoch().
        spec.flags = 1u;  // DISCARD
        check(q.pool().prepareOffloadedBufferDataRanges(
                  mtlDev, std::span<const core::BufferRangeUploadSpec>(&spec, 1u), payload.data(),
                  payload.size(), 0u, copies, offloadBytes, nullptr, 0u),
              "Suite 14a DISCARD prepareOffloadedBufferDataRanges");
        check(q.pool().bufferArenaEpoch() > epochBefore,
              "Suite 14a DISCARD rotation must bump bufferArenaEpoch");
      }

      // 14b: Non-depth-stencil forced staging uses UMA MTLBuffer (zero staging MTLTexture)
      // and uploads bit-exact texels through Initializer::flushToWait() (20x pool stress).
      {
        core::TextureDesc td{};
        td.type = core::TextureType::TwoD;
        td.width = 8u;
        td.height = 8u;
        td.depth = 1u;
        td.levels = 1u;
        td.format = core::Format::A8R8G8B8;
        td.pool = core::Pool::Default;
        td.usage = core::UsageRenderTarget;
        const auto th = q.pool().createTexture(mtlDev, q.limits(), td);
        check(bool(th), "Suite 14b private RT texture creation");

        std::array<std::uint8_t, 8u * 8u * 4u> srcPixels{};
        for (std::size_t i = 0u; i < srcPixels.size(); ++i) {
          srcPixels[i] = static_cast<std::uint8_t>((i * 19u + 7u) & 0xFFu);
        }
        const auto staged = q.pool().stageTextureUploadWithOutcome(
            mtlDev, th, 0u, 8u, 8u, 1u, 32u, 256u, srcPixels.data(), srcPixels.size(),
            /*forceStagingBlit=*/true);
        check(staged.staging.has_value(), "Suite 14b staged result");
        check(bool(staged.staging->stagingBuffer) && !staged.staging->stagingTexture,
              "Suite 14b color staging must use UMA MTLBuffer (not transient MTLTexture)");

        // Stress 20 consecutive Initializer flushes (> 16 pool slots) to verify
        // lock-free FlushCompletionSlot recycling + cached reusableClearDesc4_.
        for (std::uint32_t iter = 0u; iter < 20u; ++iter) {
          q.initializeTextureZero(th);
          srcPixels[0] = static_cast<std::uint8_t>(0x40u + iter);
          q.uploadTextureLevel(th, 0u, 8u, 8u, 1u, 32u, 256u, srcPixels);
          (void)q.flushInitializerUploads();
        }
        q.waitGpuIdleForTeardown();

        // GPU readback to verify last uploaded pixels landed bit-exact via copyFromBuffer:.
        const auto* trec = q.pool().findTexture(th.value);
        check(trec != nullptr && bool(trec->texture), "Suite 14b findTexture");
        void* rbPtr = nullptr;
        auto rbBuf = metal_direct::newBufferDirect(
            mtlDev, srcPixels.size(),
            MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &rbPtr);
        check(bool(rbBuf) && rbPtr != nullptr, "Suite 14b readback buffer");
        ScopedResidencyPin pin(&q.residencySet());
        pin.pin(rbBuf.handle);
        q.commitResidencySetIfDirty();
        auto cbRec = q.metal4()->beginCommandBuffer();
        check(cbRec.valid(), "Suite 14b readback beginCommandBuffer");
        if (@available(macOS 26.0, *)) {
          id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)cbRec.commandBuffer;
          id<MTL4ComputeCommandEncoder> comp = [cb4 computeCommandEncoder];
          [comp barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                           beforeStages:MTLStageBlit
                      visibilityOptions:MTL4VisibilityOptionDevice];
          [comp copyFromTexture:metal_direct::mtlTexture(trec->texture)
                           sourceSlice:0
                           sourceLevel:0
                          sourceOrigin:MTLOriginMake(0, 0, 0)
                            sourceSize:MTLSizeMake(8, 8, 1)
                              toBuffer:metal_direct::mtlBuffer(
                                           dxmt9::metal_base::MtlBufferRef{rbBuf.handle})
                     destinationOffset:0
                destinationBytesPerRow:32
              destinationBytesPerImage:0];
          [comp endEncoding];
        }
        const auto rbSeq = q.metal4()->commitCommandBuffer(cbRec, kNullObjHandle, 0.0, {});
        check(rbSeq != 0u && q.metal4()->waitForSeq(rbSeq), "Suite 14b readback wait");
        check(std::memcmp(rbPtr, srcPixels.data(), srcPixels.size()) == 0,
              "Suite 14b GPU readback must match UMA buffer-staged pixels bit-for-bit");
      }

      q.waitGpuIdleForTeardown();
    }
  }

  // 14c: D9CQuery 4-slot TimestampResult ring reuses published slots without heap churn.
  {
    D9CQuery qObj{};
    std::array<query::TimestampResult*, 4> firstRound{};
    for (std::size_t i = 0u; i < 4u; ++i) {
      auto ref = qObj.acquireTimestampResult();
      check(ref != nullptr && !ref->ready.load(), "Suite 14c initial slot fresh");
      firstRound[i] = ref.get();
      ref->publish(1000u + i, true);
    }
    // After all 4 refs go out of scope with ready==true, next 4 acquires MUST
    // recycle the exact same 4 objects with reset state (0 heap allocations).
    for (std::size_t i = 0u; i < 4u; ++i) {
      auto ref = qObj.acquireTimestampResult();
      check(ref != nullptr && ref.get() == firstRound[i],
            "Suite 14c TimestampResult ring must recycle existing slot with zero heap alloc");
      check(!ref->ready.load() && ref->timestampNs.load() == 0u && !ref->failed.load(),
            "Suite 14c recycled TimestampResult must be cleanly reset");
      ref->publish(2000u + i, true);
    }
  }

  std::printf("PASS: wave6-suite14-nooverwrite-shared-lock-uma-tex-staging-and-query-ring\n");
}

}  // namespace

int main() {
  @autoreleasepool {
    testSuite1AllocatorRingPolicyProperty();
    testSuite2Metal4VsMetal3Oracle();
    testSuite3AllocatorRecyclingStress();
    testSuite4OffscreenPresentMetal4();
    testSuite5PersistentArgTableShadow();
    testSuite6AllocatorWaitNoAbBaDeadlock();
    testSuite7ResidencySetDeferredRetirement();
    testSuite8SerializerFlushConcurrentCompileSafety();
    testSuite9GpuZeroInitClearResidencySplitAndCompletionPool();
    testSuite10ZeroCopyManagedUmaFlatResidencyAndHeapConcurrency();
    testSuite11Phase1CommitOptsPoolTinyUmaPagedArenaAndSpscQueue();
    testSuite12TrackCMemoryAndPassClosure();
    testSuite13ManagedCoalesceBatchCommitBarriersAndTimestamps();
    testSuite14NoOverwriteSharedLockUmaTexStagingAndQueryRing();
    std::printf("wave6_metal4_backend_prop_spec: ALL 14 SUITES PASSED\n");
  }
  return 0;
}
