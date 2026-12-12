// R-BACK-46.9 Differential Metal 4 GPU Oracle: Conservative vs TBDR pass lowering.
// Runs identical multi-pass D3D9 V2 wire workloads under both PassLoweringMode::Conservative
// and PassLoweringMode::Tbdr on the real Apple Silicon Metal 4 backend with MTL_DEBUG_LAYER=1,
// asserting:
//   1. TBDR optimizations actively fire under Tbdr (store elision, Memoryless, shadow hoist),
//   2. Conservative strictly disables all TBDR elisions/hoisting/Memoryless (all counters == 0),
//   3. GPU readback pixels match bit-for-bit across every scene.

#include "device_c_direct_queue.hpp"
#import <Metal/Metal.h>

#include "device_c_chunk_validate.hpp"
#include "device_c_common.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "metal/dxmt9_command_queue.hpp"
#include "metal/dxmt9_device.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace dxmt9;
using dxmt9::direct_wire::PassLoweringMode;
using dxmt9::direct_wire::PassLoweringStats;
using dxmt9::direct_wire::resolvePassLoweringMode;

constexpr unsigned kSize = 32;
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

std::vector<std::byte> makeStatePayload(D9CCommandChunkWireDrawHeader header,
                                        std::vector<Section> sections) {
  std::sort(sections.begin(), sections.end(),
            [](const Section& a, const Section& b) { return a.kind < b.kind; });
  header.sectionCount = static_cast<unsigned>(sections.size());
  header.sectionTableOffset = sizeof(header);
  header.sectionPayloadOffset =
      static_cast<unsigned>(sizeof(header) + sections.size() * sizeof(D9CCommandChunkWireSectionDesc));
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

  std::vector<std::byte> blob() const {
    const D9CCommandChunkWireHeader h{
        2,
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
    std::vector<std::byte> bytes;
    append(bytes, h);
    for (const auto& r : records) append(bytes, r);
    for (const auto& entry : handles) append(bytes, entry);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    return bytes;
  }
};

struct Vertex {
  float x, y, z, rhw;
  unsigned color;
};

std::array<Vertex, 6> quadVertices(float x0, float y0, float x1, float y1, float z,
                                   unsigned color) {
  return {{{x0, y0, z, 1.0f, color},
           {x1, y0, z, 1.0f, color},
           {x0, y1, z, 1.0f, color},
           {x1, y0, z, 1.0f, color},
           {x1, y1, z, 1.0f, color},
           {x0, y1, z, 1.0f, color}}};
}

void emitClear(Wire& w, unsigned flags, unsigned color, float z = 1.0f, unsigned stencil = 0u) {
  std::vector<std::byte> bytes;
  append(bytes, D9CCommandChunkWireClear{flags, color, z, stencil, 0u,
                                         sizeof(D9CCommandChunkWireClear)});
  w.record(D9C_COMMAND_RECORD_CLEAR, bytes);
}

void emitDrawQuad(Wire& w, float x0, float y0, float x1, float y1, float z, unsigned color) {
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = 4;  // D3DPT_TRIANGLELIST
  h.primitiveCount = 2;
  h.stride = sizeof(Vertex);
  const auto verts = quadVertices(x0, y0, x1, y1, z, color);
  Section up = arraySection(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, verts);
  up.elementSize = 1;
  up.count = static_cast<unsigned>(up.bytes.size());
  w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, makeStatePayload(h, {up}));
}

void emitBindTargets(Wire& w, D9CSurface* rt, D9CSurface* ds,
                     std::vector<D9CCommandChunkWireRenderState> rsList) {
  const unsigned rtIdx = rt ? w.handle(rt->wireIdentity) : kNull;
  const unsigned dsIdx = ds ? w.handle(ds->wireIdentity) : kNull;
  std::vector<Section> sections;
  sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
                             D9CCommandChunkWireRenderTargetBinding{0, 1, rtIdx, 0}));
  sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
                             D9CCommandChunkWireDepthStencilBinding{1, dsIdx}));
  sections.push_back(
      section(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, D9CViewport{0, 0, kSize, kSize, 0.0f, 1.0f}));
  sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                             D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}));
  sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE,
                                  std::array<D9CDrawPacketTextureStageState, 4>{
                                      {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}));
  sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_SHADER,
                                  std::array<D9CCommandChunkWireShaderBinding, 2>{
                                      {{0, 1, kNull, 0}, {1, 1, kNull, 0}}}));
  sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
                             D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull}));
  if (!rsList.empty()) {
    Section rsSec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
                  sizeof(D9CCommandChunkWireRenderState),
                  static_cast<unsigned>(rsList.size()),
                  {}};
    for (const auto& rs : rsList) append(rsSec.bytes, rs);
    sections.push_back(std::move(rsSec));
  }
  w.record(D9C_COMMAND_RECORD_APPLY_STATE, makeStatePayload({}, std::move(sections)));
}

struct ModeFixture {
  D9CFactory* factory = nullptr;
  D9CDevice* device = nullptr;
  D9CSurface* backbuffer = nullptr;
  std::vector<D9CSurface*> ownedSurfaces;

  explicit ModeFixture(PassLoweringMode mode) {
    factory = dxmt9c_factory_create();
    check(factory != nullptr, "factory create");
    const D9CPresentParams params{.backBufferWidth = kSize,
                                  .backBufferHeight = kSize,
                                  .backBufferFormat = 21,  // A8R8G8B8
                                  .backBufferCount = 1,
                                  .swapEffect = 1,  // DISCARD
                                  .windowed = 1,
                                  .presentationInterval = 0x80000000u};
    device = ([&]() -> D9CDevice* { D9CDevice* _dev = nullptr; return dxmt9c_factory_create_device2(factory, 0, &params, 0, nullptr, &_dev) == 0 ? _dev : nullptr; }());
    check(device && device->directWireEnabled, "direct wire device create");
    upper()->queue().setPassLoweringModeForTest(mode);
    upper()->queue().resetPassLoweringStatsForTest();
    D9CCommandChunkNegotiation negotiation{};
    negotiation.peSupportedVersions = D9C_COMMAND_CHUNK_CAP_CURRENT;
    negotiation.pePreferredVersion = 2;
    negotiation.peSupportedTransports = D9C_COMMAND_CHUNK_TRANSPORT_CONTIGUOUS;
    negotiation.pePreferredTransport = D9C_COMMAND_CHUNK_TRANSPORT_CONTIGUOUS;
    check(dxmt9c_device_negotiate_command_chunk(device, &negotiation) == 0,
          "negotiate contiguous transport");
    backbuffer = dxmt9c_device_get_render_target(device, 0);
    check(backbuffer != nullptr, "backbuffer");
  }

  Device* upper() { return device->dev().upperDevice().get(); }

  D9CSurface* createRt(unsigned width = kSize, unsigned height = kSize, unsigned msaa = 0u) {
    D9CSurface* s =
        dxmt9c_device_create_render_target(device, width, height, 21, msaa, 0, 0, nullptr);
    check(s != nullptr, "create render target");
    ownedSurfaces.push_back(s);
    return s;
  }

  D9CSurface* createDs(unsigned width = kSize, unsigned height = kSize, unsigned msaa = 0u,
                       unsigned discard = 0u) {
    D9CSurface* s = dxmt9c_device_create_depth_stencil(device, width, height, 75 /* D24S8 */, msaa,
                                                       0, discard, nullptr);
    check(s != nullptr, "create depth stencil");
    ownedSurfaces.push_back(s);
    return s;
  }

  void submit(const Wire& wire) {
    const auto bytes = wire.blob();
    const auto valid = d3d9::validateCommandChunk(
        bytes, {D9C_COMMAND_CHUNK_VERSION, static_cast<unsigned>(wire.records.size()),
                static_cast<unsigned>(wire.handles.size()), {}});
    check(valid.valid(), "chunk valid");
    D9CCommandChunk chunk{};
    chunk.version = D9C_COMMAND_CHUNK_VERSION;
    chunk.recordCount = static_cast<unsigned>(wire.records.size());
    chunk.handleCount = static_cast<unsigned>(wire.handles.size());
    chunk.recordBytes = static_cast<unsigned>(bytes.size());
    chunk.records = address(bytes.data());
    check(dxmt9c_device_commit_chunk(device, &chunk) == 0, "commit chunk");
    check(d3d9::drainDirectQueue(device, "pass-lowering-oracle"), "drain queue");
    upper()->flush();
  }

  std::vector<unsigned char> readback(D9CSurface* surf) {
    core::ReadbackPixels result;
    check(upper()->readbackSurface({.source = surf->obj->handle()}, result), "readback");
    check(result.pitch >= kSize * 4 && result.bytes.size() >= result.pitch * kSize,
          "readback bounds");
    std::vector<unsigned char> out(kSize * kSize * 4);
    for (unsigned y = 0; y < kSize; ++y) {
      std::memcpy(out.data() + y * kSize * 4, result.bytes.data() + y * result.pitch, kSize * 4);
    }
    return out;
  }

  PassLoweringStats stats() { return upper()->queue().passLoweringStatsForTest(); }

  ~ModeFixture() {
    for (auto* s : ownedSurfaces) dxmt9c_surface_release(s);
    dxmt9c_surface_release(backbuffer);
    dxmt9c_device_release(device);
    dxmt9c_factory_release(factory);
  }
};

struct SceneOutput {
  std::vector<unsigned char> pixels;
  PassLoweringStats stats{};
};

void checkExactParity(const char* name, const SceneOutput& conservative, const SceneOutput& tbdr) {
  if (conservative.pixels != tbdr.pixels) {
    std::size_t diffCount = 0;
    std::size_t firstDiff = 0;
    for (std::size_t i = 0; i < conservative.pixels.size(); ++i) {
      if (conservative.pixels[i] != tbdr.pixels[i]) {
        if (diffCount == 0) firstDiff = i;
        ++diffCount;
      }
    }
    std::fprintf(stderr,
                 "[FAIL] %s pixel mismatch: %zu byte diffs (first at byte %zu: cons=0x%02x tbdr=0x%02x)\n",
                 name, diffCount, firstDiff, unsigned(conservative.pixels[firstDiff]),
                 unsigned(tbdr.pixels[firstDiff]));
    throw std::runtime_error(std::string(name) + " pixel mismatch");
  }
  check(conservative.stats.discardedColorStores == 0u, "conservative discardedColorStores == 0");
  check(conservative.stats.discardedDepthStores == 0u, "conservative discardedDepthStores == 0");
  check(conservative.stats.discardedStencilStores == 0u,
        "conservative discardedStencilStores == 0");
  check(conservative.stats.hoistedShadowPasses == 0u, "conservative hoistedShadowPasses == 0");
  check(conservative.stats.memorylessSurfacesCreated == 0u,
        "conservative memorylessSurfacesCreated == 0");
  check(conservative.stats.conservativeChunks > 0u, "conservative chunks recorded");
  check(tbdr.stats.tbdrChunks > 0u, "tbdr chunks recorded");
}

// Scene 1: Discardable Memoryless D24S8 + cross-pass DS store elision on full DS re-clear.
SceneOutput runScene1MemorylessAndDsElision(PassLoweringMode mode) {
  ModeFixture f(mode);
  D9CSurface* ds = f.createDs(kSize, kSize, 0u, /*discard=*/1u);
  Wire w;
  emitBindTargets(w, f.backbuffer, ds,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 1},
                   {core::RS_Z_WRITE_ENABLE, 1},
                   {core::RS_Z_FUNC, 4 /* LESS_EQUAL */},
                   {core::RS_STENCIL_ENABLE, 0}});
  // Pass 1: clear color + DS, write z=0.5 red across whole RT.
  emitClear(w, 7u, 0xff102030u, 1.0f, 0u);
  emitDrawQuad(w, 0, 0, kSize, kSize, 0.5f, 0xffcc3322u);
  // Pass 2: clear DS only (overwrites Pass 1 DS -> TBDR discards Pass 1 DS store!).
  emitClear(w, 6u, 0u, 1.0f, 0u);
  // Draw z=0.25 green on left half, then z=0.75 blue across whole RT (must NOT overwrite left).
  emitDrawQuad(w, 0, 0, kSize / 2, kSize, 0.25f, 0xff22bb44u);
  emitDrawQuad(w, 0, 0, kSize, kSize, 0.75f, 0xff2244eeu);
  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 2: Combined D24S8 aspect pruning — Pass 1 writes depth+stencil, Pass 2 uses depth only,
// Pass 3 uses stencil only and must observe stencil written by Pass 1.
SceneOutput runScene2CombinedD24S8AspectPruning(PassLoweringMode mode) {
  ModeFixture f(mode);
  D9CSurface* ds = f.createDs(kSize, kSize, 0u, /*discard=*/0u);
  D9CSurface* scratch = f.createRt();

  // Pass 1: write depth=0.4 and stencil=5 on center box [8..24).
  Wire w1;
  emitBindTargets(w1, f.backbuffer, ds,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 1},
                   {core::RS_Z_WRITE_ENABLE, 1},
                   {core::RS_Z_FUNC, 4},
                   {core::RS_STENCIL_ENABLE, 1},
                   {core::RS_STENCIL_FUNC, 8 /* ALWAYS */},
                   {core::RS_STENCIL_PASS, 3 /* REPLACE */},
                   {core::RS_STENCIL_REF, 5},
                   {core::RS_STENCIL_MASK, 0xff},
                   {core::RS_STENCIL_WRITEMASK, 0xff}});
  emitClear(w1, 7u, 0xff111122u, 1.0f, 0u);
  emitDrawQuad(w1, 8, 8, 24, 24, 0.4f, 0xff884422u);
  f.submit(w1);

  // Pass 2: switch RT to scratch (forces pass split), use ONLY depth (STENCIL_ENABLE=0).
  Wire w2;
  emitBindTargets(w2, scratch, ds,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 1},
                   {core::RS_Z_WRITE_ENABLE, 1},
                   {core::RS_Z_FUNC, 4},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitClear(w2, 1u, 0xff000000u, 1.0f, 0u);
  emitDrawQuad(w2, 0, 0, kSize, kSize, 0.6f, 0xff555555u);
  f.submit(w2);

  // Pass 3: back to backbuffer with Z_ENABLE=0, STENCIL_ENABLE=1 (EQUAL 5).
  // Must paint bright yellow ONLY inside [8..24) where Pass 1 wrote stencil=5!
  Wire w3;
  emitBindTargets(w3, f.backbuffer, ds,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 0},
                   {core::RS_Z_WRITE_ENABLE, 0},
                   {core::RS_STENCIL_ENABLE, 1},
                   {core::RS_STENCIL_FUNC, 3 /* EQUAL */},
                   {core::RS_STENCIL_PASS, 1 /* KEEP */},
                   {core::RS_STENCIL_REF, 5},
                   {core::RS_STENCIL_MASK, 0xff},
                   {core::RS_STENCIL_WRITEMASK, 0x00}});
  emitDrawQuad(w3, 0, 0, kSize, kSize, 0.5f, 0xffeeee11u);
  f.submit(w3);

  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 3: Cross-pass color store elision (dead Pass 1 overwritten by full Clear in Pass 2).
SceneOutput runScene3ColorStoreElision(PassLoweringMode mode) {
  ModeFixture f(mode);
  Wire w;
  emitBindTargets(w, f.backbuffer, nullptr,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 0},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitClear(w, 1u, 0xff112233u);
  emitDrawQuad(w, 0, 0, kSize, kSize, 0.5f, 0xffaa00aau);
  // Full color clear makes Pass 1 color store dead -> TBDR elides it!
  emitClear(w, 1u, 0xff223344u);
  emitDrawQuad(w, 4, 4, 28, 28, 0.5f, 0xff33cc88u);
  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 4: MSAA 4x render target with resolve & multi-pass preservation.
SceneOutput runScene4MsaaResolve(PassLoweringMode mode) {
  ModeFixture f(mode);
  D9CSurface* msaaRt = f.createRt(kSize, kSize, /*msaa=*/4u);
  Wire w;
  emitBindTargets(w, msaaRt, nullptr,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 0},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitClear(w, 1u, 0xff101040u);
  emitDrawQuad(w, 4, 4, 28, 28, 0.5f, 0xffdd7722u);
  f.submit(w);
  // Second pass without clear on MSAA RT: tests MSAA store preservation across passes!
  Wire w2;
  emitBindTargets(w2, msaaRt, nullptr,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 0},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitDrawQuad(w2, 10, 10, 22, 22, 0.5f, 0xff22ddccu);
  f.submit(w2);
  return {f.readback(msaaRt), f.stats()};
}

// Scene 5: Read-only DS pass between depth-writing passes (exercises DS read-only hazard relaxation).
SceneOutput runScene5ReadOnlyDsHazard(PassLoweringMode mode) {
  ModeFixture f(mode);
  D9CSurface* ds = f.createDs(kSize, kSize, 0u, /*discard=*/0u);
  D9CSurface* auxRt = f.createRt();
  Wire w;
  // Pass 1: write depth=0.5 on whole screen.
  emitBindTargets(w, f.backbuffer, ds,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 1},
                   {core::RS_Z_WRITE_ENABLE, 1},
                   {core::RS_Z_FUNC, 4},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitClear(w, 7u, 0xff050505u, 1.0f, 0u);
  emitDrawQuad(w, 0, 0, kSize, kSize, 0.5f, 0xff226633u);

  // Pass 2: read-only depth test on auxRt (Z_WRITE_ENABLE=0).
  emitBindTargets(w, auxRt, ds,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 1},
                   {core::RS_Z_WRITE_ENABLE, 0},
                   {core::RS_Z_FUNC, 4},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuad(w, 0, 0, kSize, kSize, 0.3f, 0xff4488ffu);

  // Pass 3: write depth=0.2 on backbuffer upper-left, then draw z=0.35 across whole screen.
  emitBindTargets(w, f.backbuffer, ds,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 1},
                   {core::RS_Z_WRITE_ENABLE, 1},
                   {core::RS_Z_FUNC, 4},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitDrawQuad(w, 0, 0, 16, 16, 0.2f, 0xffee3344u);
  emitDrawQuad(w, 0, 0, kSize, kSize, 0.35f, 0xff4499eeu);
  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 6: Interleaved depth-only shadow pass hoisted ahead of main pass under TBDR,
// kept in strict stream order under Conservative.
SceneOutput runScene6ShadowPassHoist(PassLoweringMode mode) {
  ModeFixture f(mode);
  D9CSurface* mainDs = f.createDs(kSize, kSize, 0u, /*discard=*/0u);
  D9CSurface* shadowDs = f.createDs(kSize, kSize, 0u, /*discard=*/0u);
  Wire w;
  // Pass A: draw mainRt + mainDs.
  emitBindTargets(w, f.backbuffer, mainDs,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 1},
                   {core::RS_Z_WRITE_ENABLE, 1},
                   {core::RS_Z_FUNC, 4},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitClear(w, 7u, 0xff102030u, 1.0f, 0u);
  emitDrawQuad(w, 0, 0, 16, 32, 0.5f, 0xffcc5511u);

  // Pass B: independent depth-only shadow pass on shadowDs (no RT).
  emitBindTargets(w, nullptr, shadowDs,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 1},
                   {core::RS_Z_WRITE_ENABLE, 1},
                   {core::RS_Z_FUNC, 4},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitClear(w, 6u, 0u, 1.0f, 0u);
  emitDrawQuad(w, 0, 0, kSize, kSize, 0.4f, 0xffffffffu);

  // Pass C: resume mainRt + mainDs (coalesces with Pass A after Pass B hoists under TBDR!).
  emitBindTargets(w, f.backbuffer, mainDs,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 1},
                   {core::RS_Z_WRITE_ENABLE, 1},
                   {core::RS_Z_FUNC, 4},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitDrawQuad(w, 16, 0, 32, 32, 0.3f, 0xff1188ccu);
  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

void verifyResolver() {
  check(resolvePassLoweringMode(nullptr) == PassLoweringMode::Tbdr, "nullptr -> Tbdr");
  check(resolvePassLoweringMode("") == PassLoweringMode::Tbdr, "empty -> Tbdr");
  check(resolvePassLoweringMode("tbdr") == PassLoweringMode::Tbdr, "tbdr -> Tbdr");
  check(resolvePassLoweringMode("TBDR") == PassLoweringMode::Tbdr, "TBDR -> Tbdr");
  check(resolvePassLoweringMode("1") == PassLoweringMode::Tbdr, "1 -> Tbdr");
  check(resolvePassLoweringMode("conservative") == PassLoweringMode::Conservative,
        "conservative -> Conservative");
  check(resolvePassLoweringMode("Conservative") == PassLoweringMode::Conservative,
        "Conservative -> Conservative");
  check(resolvePassLoweringMode("0") == PassLoweringMode::Conservative, "0 -> Conservative");
  check(resolvePassLoweringMode("off") == PassLoweringMode::Conservative, "off -> Conservative");
  check(resolvePassLoweringMode("imr") == PassLoweringMode::Conservative, "imr -> Conservative");
}

}  // namespace

int main() {
  verifyResolver();

  {
    const auto cons = runScene1MemorylessAndDsElision(PassLoweringMode::Conservative);
    const auto tbdr = runScene1MemorylessAndDsElision(PassLoweringMode::Tbdr);
    checkExactParity("scene1-memoryless-ds-elision", cons, tbdr);
    check(tbdr.stats.memorylessSurfacesCreated > 0u,
          "TBDR created Memoryless discardable DS surface");
    check(tbdr.stats.discardedDepthStores > 0u, "TBDR elided overwritten DS store");
  }
  {
    const auto cons = runScene2CombinedD24S8AspectPruning(PassLoweringMode::Conservative);
    const auto tbdr = runScene2CombinedD24S8AspectPruning(PassLoweringMode::Tbdr);
    checkExactParity("scene2-combined-d24s8-aspect-pruning", cons, tbdr);
    // Verify center pixel [16,16] actually got stencil-tested yellow (BGRA: B=0x11, G=0xee, R=0xee).
    const std::size_t centerOff = (16 * kSize + 16) * 4;
    check(cons.pixels[centerOff + 0] == 0x11 && cons.pixels[centerOff + 1] == 0xee &&
              cons.pixels[centerOff + 2] == 0xee,
          "center pixel passed stencil==5 test");
  }
  {
    const auto cons = runScene3ColorStoreElision(PassLoweringMode::Conservative);
    const auto tbdr = runScene3ColorStoreElision(PassLoweringMode::Tbdr);
    checkExactParity("scene3-color-store-elision", cons, tbdr);
    check(tbdr.stats.discardedColorStores > 0u, "TBDR elided dead Pass 1 color store");
  }
  {
    const auto cons = runScene4MsaaResolve(PassLoweringMode::Conservative);
    const auto tbdr = runScene4MsaaResolve(PassLoweringMode::Tbdr);
    checkExactParity("scene4-msaa-resolve-preserve", cons, tbdr);
  }
  {
    const auto cons = runScene5ReadOnlyDsHazard(PassLoweringMode::Conservative);
    const auto tbdr = runScene5ReadOnlyDsHazard(PassLoweringMode::Tbdr);
    checkExactParity("scene5-readonly-ds-hazard", cons, tbdr);
  }
  {
    const auto cons = runScene6ShadowPassHoist(PassLoweringMode::Conservative);
    const auto tbdr = runScene6ShadowPassHoist(PassLoweringMode::Tbdr);
    checkExactParity("scene6-shadow-pass-hoist", cons, tbdr);
    check(tbdr.stats.hoistedShadowPasses > 0u, "TBDR hoisted independent shadow pass");
    check(tbdr.stats.coalescedSplitPasses > 0u, "TBDR coalesced split main passes");
  }

  std::printf("PASS: pass_lowering_differential_oracle_spec (6 Metal 4 GPU scenes + resolver)\n");
  return 0;
}
