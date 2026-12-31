// R-BACK-46.9 Differential Metal 4 GPU Oracle: Conservative vs TBDR pass lowering.
// Runs identical multi-pass D3D9 V2 wire workloads under both PassLoweringMode::Conservative
// and PassLoweringMode::Tbdr on the real Apple Silicon Metal 4 backend with MTL_DEBUG_LAYER=1,
// asserting:
//   1. TBDR optimizations actively fire under Tbdr (store elision, Memoryless, shadow hoist),
//   2. Conservative strictly disables all TBDR elisions/hoisting/Memoryless (all counters == 0),
//   3. GPU readback pixels match bit-for-bit across every scene.

#include "provider/ingress/device_c_direct_queue.hpp"
#import <Metal/Metal.h>

#include "provider/wire/device_c_chunk_validate.hpp"
#include "provider/wire/device_c_common.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "metal/tbdr/dxmt9_cross_validator_client.hpp"
#include "metal/tbdr/dxmt9_tbdr_validator_client.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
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
  header.sectionPayloadOffset = static_cast<unsigned>(
      sizeof(header) + sections.size() * sizeof(D9CCommandChunkWireSectionDesc));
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

struct VertexUv {
  float x, y, z, rhw;
  unsigned color;
  float u, v;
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

// Exact D3D9 1:1 pixel-aligned fullscreen quad: POSITIONT (x, y) maps to Metal
// screen (x + 0.5, y + 0.5), so x in [-0.5, W-0.5] with u = (x + 0.5) / W hits
// every texel center ((px + 0.5)/W, (py + 0.5)/H) exactly.
std::array<VertexUv, 6> fullscreen1To1QuadVertices(float z, unsigned color, float uBias = 0.0f) {
  const float x0 = -0.5f, y0 = -0.5f;
  const float x1 = static_cast<float>(kSize) - 0.5f;
  const float y1 = static_cast<float>(kSize) - 0.5f;
  const float u0 = 0.0f + uBias, v0 = 0.0f;
  const float u1 = 1.0f + uBias, v1 = 1.0f;
  return {{{x0, y0, z, 1.0f, color, u0, v0},
           {x1, y0, z, 1.0f, color, u1, v0},
           {x0, y1, z, 1.0f, color, u0, v1},
           {x1, y0, z, 1.0f, color, u1, v0},
           {x1, y1, z, 1.0f, color, u1, v1},
           {x0, y1, z, 1.0f, color, u0, v1}}};
}

void emitDrawQuadUv(Wire& w, float z, unsigned color, float uBias = 0.0f) {
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = 4;  // D3DPT_TRIANGLELIST
  h.primitiveCount = 2;
  h.stride = sizeof(VertexUv);
  const auto verts = fullscreen1To1QuadVertices(z, color, uBias);
  Section up = arraySection(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, verts);
  up.elementSize = 1;
  up.count = static_cast<unsigned>(up.bytes.size());
  w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, makeStatePayload(h, {up}));
}

void emitDrawIndexedQuadUv(Wire& w, float z, unsigned color, float uBias = 0.0f) {
  const float x0 = -0.5f, y0 = -0.5f;
  const float x1 = static_cast<float>(kSize) - 0.5f;
  const float y1 = static_cast<float>(kSize) - 0.5f;
  const float u0 = 0.0f + uBias, v0 = 0.0f;
  const float u1 = 1.0f + uBias, v1 = 1.0f;
  const std::array<VertexUv, 4> verts = {{{x0, y0, z, 1.0f, color, u0, v0},
                                          {x1, y0, z, 1.0f, color, u1, v0},
                                          {x0, y1, z, 1.0f, color, u0, v1},
                                          {x1, y1, z, 1.0f, color, u1, v1}}};
  const std::array<std::uint16_t, 6> indices = {0u, 1u, 2u, 1u, 3u, 2u};
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = 4;  // D3DPT_TRIANGLELIST
  h.minVertex = 0;
  h.numVertices = 4;
  h.primitiveCount = 2;
  h.stride = sizeof(VertexUv);
  h.indexFormat = 101;  // D3DFMT_INDEX16
  Section upIdx = arraySection(D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA, indices);
  upIdx.elementSize = 1;
  upIdx.count = static_cast<unsigned>(upIdx.bytes.size());
  Section upVert = arraySection(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, verts);
  upVert.elementSize = 1;
  upVert.count = static_cast<unsigned>(upVert.bytes.size());
  w.record(D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP, makeStatePayload(h, {upIdx, upVert}));
}

void emitStretchRect(Wire& w, D9CSurface* src, D9CSurface* dst) {
  const unsigned srcIdx = w.handle(src->wireIdentity);
  const unsigned dstIdx = w.handle(dst->wireIdentity);
  std::vector<std::byte> bytes;
  append(bytes, D9CCommandChunkWireStretchRect{srcIdx, dstIdx, 0u, 0u, 1u, 0u, {}, {}});
  w.record(D9C_COMMAND_RECORD_STRETCH_RECT, bytes);
}

constexpr std::uint32_t d3dInst(std::uint32_t op, std::uint32_t count) {
  return (op & 0xffffu) | ((count & 0xfu) << 24u);
}
constexpr std::uint32_t d3dDst(std::uint32_t type, std::uint32_t idx, std::uint32_t mask = 0xfu) {
  return 0x80000000u | ((type & 0x7u) << 28u) | (((type >> 3u) & 0x3u) << 11u) | (idx & 0x7ffu) |
         ((mask & 0xfu) << 16u);
}
constexpr std::uint32_t d3dSrc(std::uint32_t type, std::uint32_t idx, std::uint32_t swiz = 0xe4u) {
  return 0x80000000u | ((type & 0x7u) << 28u) | (((type >> 3u) & 0x3u) << 11u) | (idx & 0x7ffu) |
         ((swiz & 0xffu) << 16u);
}
std::uint32_t f32Bits(float v) {
  std::uint32_t b = 0u;
  std::memcpy(&b, &v, sizeof(b));
  return b;
}

void emitClear(Wire& w, unsigned flags, unsigned color, float z = 1.0f, unsigned stencil = 0u) {
  std::vector<std::byte> bytes;
  append(bytes,
         D9CCommandChunkWireClear{flags, color, z, stencil, 0u, sizeof(D9CCommandChunkWireClear)});
  w.record(D9C_COMMAND_RECORD_CLEAR, bytes);
}

void emitClearRect(Wire& w, unsigned flags, unsigned color, float z, unsigned stencil,
                   D9CRect rect) {
  std::vector<std::byte> bytes;
  append(bytes,
         D9CCommandChunkWireClear{flags, color, z, stencil, 1u, sizeof(D9CCommandChunkWireClear)});
  append(bytes, rect);
  w.record(D9C_COMMAND_RECORD_CLEAR, bytes);
}

void emitSetPsConstF(Wire& w, unsigned startReg, std::array<float, 4> val) {
  std::vector<std::byte> bytes;
  append(bytes, D9CCommandChunkWireSetConst{startReg, 1u});
  append(bytes, val);
  w.record(D9C_COMMAND_RECORD_SET_PS_CONST_F, bytes);
}

void emitSetVsConstF(Wire& w, unsigned startReg, std::array<float, 4> val) {
  std::vector<std::byte> bytes;
  append(bytes, D9CCommandChunkWireSetConst{startReg, 1u});
  append(bytes, val);
  w.record(D9C_COMMAND_RECORD_SET_VS_CONST_F, bytes);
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
  sections.push_back(arraySection(
      D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE,
      std::array<D9CDrawPacketTextureStageState, 4>{{{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}));
  sections.push_back(arraySection(
      D9C_COMMAND_CHUNK_SECTION_SHADER,
      std::array<D9CCommandChunkWireShaderBinding, 2>{{{0, 1, kNull, 0}, {1, 1, kNull, 0}}}));
  sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
                             D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull}));
  if (!rsList.empty()) {
    Section rsSec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
                  sizeof(D9CCommandChunkWireRenderState),
                  static_cast<unsigned>(rsList.size()),
                  {}};
    for (const auto& rs : rsList)
      append(rsSec.bytes, rs);
    sections.push_back(std::move(rsSec));
  }
  w.record(D9C_COMMAND_RECORD_APPLY_STATE, makeStatePayload({}, std::move(sections)));
}

struct ModeFixture {
  D9CFactory* factory = nullptr;
  D9CDevice* device = nullptr;
  D9CSurface* backbuffer = nullptr;
  std::vector<D9CSurface*> ownedSurfaces;
  std::vector<D9CTexture*> ownedTextures;
  std::vector<D9CShader*> ownedShaders;
  std::vector<D9CVertexDecl*> ownedDecls;

  explicit ModeFixture(PassLoweringMode mode) {
    factory = dxmt9c_factory_create();
    check(factory != nullptr, "factory create");
    D9CPresentParams params{};
    params.backBufferWidth = kSize;
    params.backBufferHeight = kSize;
    params.backBufferFormat = 21;  // A8R8G8B8
    params.backBufferCount = 1;
    params.swapEffect = 1;  // DISCARD
    params.windowed = 1;
    params.presentationInterval = 0x80000000u;
    device = ([&]() -> D9CDevice* {
      D9CDevice* _dev = nullptr;
      return dxmt9c_factory_create_device2(factory, 0, &params, 0, nullptr, 1u, &_dev) == 0
                 ? _dev
                 : nullptr;
    }());
    check(device && device->directWireEnabled, "direct wire device create");
    upper()->queue().setPassLoweringModeForTest(mode);
    upper()->queue().resetPassLoweringStatsForTest();
    backbuffer = dxmt9c_device_get_render_target(device, 0, nullptr);
    check(backbuffer != nullptr, "backbuffer");
  }

  Device* upper() { return device->dev().upperDevice().get(); }

  D9CSurface* createRt(unsigned width = kSize, unsigned height = kSize, unsigned msaa = 0u) {
    D9CSurface* s =
        dxmt9c_device_create_render_target(device, width, height, 21, msaa, 0, 0, nullptr, nullptr);
    check(s != nullptr, "create render target");
    ownedSurfaces.push_back(s);
    return s;
  }

  D9CSurface* createDs(unsigned width = kSize, unsigned height = kSize, unsigned msaa = 0u,
                       unsigned discard = 0u) {
    D9CSurface* s = dxmt9c_device_create_depth_stencil(device, width, height, 75 /* D24S8 */, msaa,
                                                       0, discard, nullptr, nullptr);
    check(s != nullptr, "create depth stencil");
    ownedSurfaces.push_back(s);
    return s;
  }

  struct RtTexturePair {
    D9CTexture* tex = nullptr;
    D9CSurface* surf = nullptr;
  };

  RtTexturePair createRtTexture(unsigned width = kSize, unsigned height = kSize) {
    D9CTexture* tex = dxmt9c_device_create_texture_shared(
        device, width, height, 1u, 1u /* D3DUSAGE_RENDERTARGET */, 21u /* A8R8G8B8 */,
        0u /* DEFAULT */, nullptr, nullptr);
    check(tex != nullptr, "create RT texture");
    D9CSurface* surf = dxmt9c_texture_get_surface_level(tex, 0u, nullptr);
    check(surf != nullptr, "get RT texture surface level 0");
    ownedTextures.push_back(tex);
    ownedSurfaces.push_back(surf);
    return {tex, surf};
  }

  D9CShader* createPixelShader(const std::vector<std::uint32_t>& words) {
    D9CShader* sh = dxmt9c_device_create_pixel_shader(device, words.data(), nullptr);
    check(sh != nullptr, "create pixel shader");
    ownedShaders.push_back(sh);
    return sh;
  }

  D9CShader* createVertexShader(const std::vector<std::uint32_t>& words) {
    D9CShader* sh = dxmt9c_device_create_vertex_shader(device, words.data(), nullptr);
    check(sh != nullptr, "create vertex shader");
    ownedShaders.push_back(sh);
    return sh;
  }

  D9CVertexDecl* createVertexDecl(const std::vector<D9CVertexElement>& elems) {
    D9CVertexDecl* decl = dxmt9c_device_create_vertex_declaration(device, elems.data(), nullptr);
    check(decl != nullptr, "create vertex decl");
    ownedDecls.push_back(decl);
    return decl;
  }

  void commitChunk(const Wire& wire) {
    const auto bytes = wire.blob();
    const auto valid =
        d3d9::validateCommandChunk(bytes, {D9C_COMMAND_CHUNK_VERSION,
                                           static_cast<unsigned>(wire.records.size()),
                                           static_cast<unsigned>(wire.handles.size()),
                                           {}});
    check(valid.valid(), "chunk valid");
    D9CCommandChunk chunk{};
    chunk.version = D9C_COMMAND_CHUNK_VERSION;
    chunk.recordCount = static_cast<unsigned>(wire.records.size());
    chunk.handleCount = static_cast<unsigned>(wire.handles.size());
    chunk.recordBytes = static_cast<unsigned>(bytes.size());
    chunk.records = address(bytes.data());
    check(dxmt9c_device_commit_chunk(device, &chunk) == 0, "commit chunk");
  }

  void drainAndFlush() {
    check(d3d9::drainDirectQueue(device, "pass-lowering-oracle"), "drain queue");
    upper()->flush();
  }

  void submit(const Wire& wire) {
    commitChunk(wire);
    drainAndFlush();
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
    for (auto* d : ownedDecls)
      dxmt9c_vdecl_release(d);
    for (auto* sh : ownedShaders)
      dxmt9c_shader_release(sh);
    for (auto* s : ownedSurfaces)
      dxmt9c_surface_release(s);
    for (auto* t : ownedTextures)
      dxmt9c_texture_release(t);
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
    std::fprintf(
        stderr,
        "[FAIL] %s pixel mismatch: %zu byte diffs (first at byte %zu: cons=0x%02x tbdr=0x%02x; "
        "px0 cons=%02x,%02x,%02x,%02x tbdr=%02x,%02x,%02x,%02x; "
        "cons_passes=%llu tbdr_passes=%llu fused=%llu elided=%llu)\n",
        name, diffCount, firstDiff, unsigned(conservative.pixels[firstDiff]),
        unsigned(tbdr.pixels[firstDiff]), unsigned(conservative.pixels[0]),
        unsigned(conservative.pixels[1]), unsigned(conservative.pixels[2]),
        unsigned(conservative.pixels[3]), unsigned(tbdr.pixels[0]), unsigned(tbdr.pixels[1]),
        unsigned(tbdr.pixels[2]), unsigned(tbdr.pixels[3]),
        static_cast<unsigned long long>(conservative.stats.openedPasses),
        static_cast<unsigned long long>(tbdr.stats.openedPasses),
        static_cast<unsigned long long>(tbdr.stats.fusedSubpasses),
        static_cast<unsigned long long>(tbdr.stats.elidedSubpassStores));
    throw std::runtime_error(std::string(name) + " pixel mismatch");
  }
  check(conservative.stats.discardedColorStores == 0u, "conservative discardedColorStores == 0");
  check(conservative.stats.discardedDepthStores == 0u, "conservative discardedDepthStores == 0");
  check(conservative.stats.discardedStencilStores == 0u,
        "conservative discardedStencilStores == 0");
  check(conservative.stats.hoistedShadowPasses == 0u, "conservative hoistedShadowPasses == 0");
  check(conservative.stats.fusedSubpasses == 0u, "conservative fusedSubpasses == 0");
  check(conservative.stats.elidedSubpassStores == 0u, "conservative elidedSubpassStores == 0");
  check(conservative.stats.memorylessSurfacesCreated == 0u,
        "conservative memorylessSurfacesCreated == 0");
  check(conservative.stats.strippedColorAttachments == 0u,
        "conservative strippedColorAttachments == 0");
  check(conservative.stats.unwrittenStencilElided == 0u,
        "conservative unwrittenStencilElided == 0");
  check(conservative.stats.deadDrawsSkipped == 0u, "conservative deadDrawsSkipped == 0");
  check(conservative.stats.deadClearPassesCulled == 0u, "conservative deadClearPassesCulled == 0");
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

void emitBindFusedPassState(Wire& w, std::array<D9CSurface*, 4> rts, D9CSurface* ds,
                            std::array<D9CTexture*, 4> texs, D9CShader* ps, unsigned fvf,
                            std::vector<D9CCommandChunkWireRenderState> rsList) {
  std::vector<Section> sections;
  {
    std::array<D9CCommandChunkWireRenderTargetBinding, 4> rtBindings{};
    for (unsigned s = 0u; s < 4u; ++s) {
      rtBindings[s] = {s, 1u, rts[s] ? w.handle(rts[s]->wireIdentity) : kNull, 0u};
    }
    sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, rtBindings));
  }
  const unsigned dsIdx = ds ? w.handle(ds->wireIdentity) : kNull;
  sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
                             D9CCommandChunkWireDepthStencilBinding{1u, dsIdx}));
  sections.push_back(
      section(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, D9CViewport{0, 0, kSize, kSize, 0.0f, 1.0f}));
  {
    std::array<D9CCommandChunkWireTextureBinding, 4> texBindings{};
    for (unsigned s = 0u; s < 4u; ++s) {
      texBindings[s] = {s, 1u, texs[s] ? w.handle(texs[s]->wireIdentity) : kNull, 0u};
    }
    sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_TEXTURE, texBindings));
  }
  const unsigned psIdx = ps ? w.handle(ps->wireIdentity) : kNull;
  sections.push_back(arraySection(
      D9C_COMMAND_CHUNK_SECTION_SHADER,
      std::array<D9CCommandChunkWireShaderBinding, 2>{{{0u, 1u, kNull, 0u}, {1u, 1u, psIdx, 0u}}}));
  sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
                             D9CCommandChunkWireVertexInput{1u, 0u, fvf, kNull}));
  if (!rsList.empty()) {
    Section rsSec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
                  sizeof(D9CCommandChunkWireRenderState),
                  static_cast<unsigned>(rsList.size()),
                  {}};
    for (const auto& rs : rsList)
      append(rsSec.bytes, rs);
    sections.push_back(std::move(rsSec));
  }
  w.record(D9C_COMMAND_RECORD_APPLY_STATE, makeStatePayload({}, std::move(sections)));
}

// ps_3_0: texld r0, v0, s0; add oC0, r0, c0 (def c0 = (0.25, 0.125, 0.375, 0.0))
std::vector<std::uint32_t> makePs3SampleAddConst(float rAdd, float gAdd, float bAdd) {
  return {
      0xFFFF0300u,
      d3dInst(81u /* DEF */, 5u),
      d3dDst(2u /* CONST */, 0u),
      f32Bits(rAdd),
      f32Bits(gAdd),
      f32Bits(bAdd),
      f32Bits(0.0f),
      d3dInst(31u /* DCL */, 2u),
      0x80000005u,  // TEXCOORD0
      d3dDst(1u /* INPUT */, 0u),
      d3dInst(31u /* DCL */, 2u),
      0x90000000u,  // 2D sampler
      d3dDst(10u /* SAMPLER */, 0u),
      d3dInst(66u /* TEX */, 3u),
      d3dDst(0u /* TEMP */, 0u),
      d3dSrc(1u /* INPUT */, 0u),
      d3dSrc(10u /* SAMPLER */, 0u),
      d3dInst(2u /* ADD */, 3u),
      d3dDst(0u /* TEMP */, 0u),
      d3dSrc(0u /* TEMP */, 0u),
      d3dSrc(2u /* CONST */, 0u),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(8u /* COLOROUT */, 0u),
      d3dSrc(0u /* TEMP */, 0u),
      0x0000FFFFu,
  };
}

// ps_3_0: MRT G-buffer writer: oC0 = (0.5, 0.25, 0.75, 1.0), oC1 = (0.5, 1.0, 0.5, 1.0)
std::vector<std::uint32_t> makePs3MrtGBufferWriter() {
  return {
      0xFFFF0300u,
      d3dInst(81u /* DEF */, 5u),
      d3dDst(2u /* CONST */, 0u),
      f32Bits(0.5f),
      f32Bits(0.25f),
      f32Bits(0.75f),
      f32Bits(1.0f),
      d3dInst(81u /* DEF */, 5u),
      d3dDst(2u /* CONST */, 1u),
      f32Bits(0.5f),
      f32Bits(1.0f),
      f32Bits(0.5f),
      f32Bits(1.0f),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(8u /* COLOROUT */, 0u),
      d3dSrc(2u /* CONST */, 0u),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(8u /* COLOROUT */, 1u),
      d3dSrc(2u /* CONST */, 1u),
      0x0000FFFFu,
  };
}

// ps_3_0: Deferred lighting reading BOTH s0 and s1 at direct v0: oC0 = s0 * s1
std::vector<std::uint32_t> makePs3DualSampleMul() {
  return {
      0xFFFF0300u,
      d3dInst(31u /* DCL */, 2u),
      0x80000005u,  // TEXCOORD0
      d3dDst(1u /* INPUT */, 0u),
      d3dInst(31u /* DCL */, 2u),
      0x90000000u,  // 2D sampler 0
      d3dDst(10u /* SAMPLER */, 0u),
      d3dInst(31u /* DCL */, 2u),
      0x90000000u,  // 2D sampler 1
      d3dDst(10u /* SAMPLER */, 1u),
      d3dInst(66u /* TEX */, 3u),
      d3dDst(0u /* TEMP */, 0u),
      d3dSrc(1u /* INPUT */, 0u),
      d3dSrc(10u /* SAMPLER */, 0u),
      d3dInst(66u /* TEX */, 3u),
      d3dDst(0u /* TEMP */, 1u),
      d3dSrc(1u /* INPUT */, 0u),
      d3dSrc(10u /* SAMPLER */, 1u),
      d3dInst(5u /* MUL */, 3u),
      d3dDst(0u /* TEMP */, 0u),
      d3dSrc(0u /* TEMP */, 0u),
      d3dSrc(0u /* TEMP */, 1u),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(8u /* COLOROUT */, 0u),
      d3dSrc(0u /* TEMP */, 0u),
      0x0000FFFFu,
  };
}

// ps_3_0: Neighbor-offset UV read (`add r1, v0, c0; texld r0, r1, s0`) -> MUST NOT fuse!
std::vector<std::uint32_t> makePs3OffsetUvSample() {
  return {
      0xFFFF0300u,
      d3dInst(81u /* DEF */, 5u),
      d3dDst(2u /* CONST */, 0u),
      f32Bits(0.125f),
      f32Bits(0.0f),
      f32Bits(0.0f),
      f32Bits(0.0f),
      d3dInst(31u /* DCL */, 2u),
      0x80000005u,  // TEXCOORD0
      d3dDst(1u /* INPUT */, 0u),
      d3dInst(31u /* DCL */, 2u),
      0x90000000u,  // 2D sampler 0
      d3dDst(10u /* SAMPLER */, 0u),
      d3dInst(2u /* ADD */, 3u),
      d3dDst(0u /* TEMP */, 1u),
      d3dSrc(1u /* INPUT */, 0u),
      d3dSrc(2u /* CONST */, 0u),
      d3dInst(66u /* TEX */, 3u),
      d3dDst(0u /* TEMP */, 0u),
      d3dSrc(0u /* TEMP */, 1u),
      d3dSrc(10u /* SAMPLER */, 0u),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(8u /* COLOROUT */, 0u),
      d3dSrc(0u /* TEMP */, 0u),
      0x0000FFFFu,
  };
}

// ps_3_0: `mov r0.xy, v0; mov r0.zw, c1; texldl r1, r0, s0; add oC0, r1, c0`
std::vector<std::uint32_t> makePs3MovTexldlAddConst(float addR, float addG, float addB) {
  return {
      0xFFFF0300u,
      d3dInst(81u /* DEF */, 5u),
      d3dDst(2u /* CONST */, 0u),
      f32Bits(addR),
      f32Bits(addG),
      f32Bits(addB),
      f32Bits(0.0f),
      d3dInst(81u /* DEF */, 5u),
      d3dDst(2u /* CONST */, 1u),
      f32Bits(0.0f),
      f32Bits(0.0f),
      f32Bits(0.0f),
      f32Bits(0.0f),
      d3dInst(31u /* DCL */, 2u),
      0x80000005u,  // TEXCOORD0
      d3dDst(1u /* INPUT */, 0u),
      d3dInst(31u /* DCL */, 2u),
      0x90000000u,  // 2D sampler 0
      d3dDst(10u /* SAMPLER */, 0u),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(0u /* TEMP */, 0u, 0x3u),
      d3dSrc(1u /* INPUT */, 0u),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(0u /* TEMP */, 0u, 0xcu),
      d3dSrc(2u /* CONST */, 1u),
      d3dInst(95u /* TEXLDL */, 3u),
      d3dDst(0u /* TEMP */, 1u),
      d3dSrc(0u /* TEMP */, 0u),
      d3dSrc(10u /* SAMPLER */, 0u),
      d3dInst(2u /* ADD */, 3u),
      d3dDst(0u /* TEMP */, 1u),
      d3dSrc(0u /* TEMP */, 1u),
      d3dSrc(2u /* CONST */, 0u),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(8u /* COLOROUT */, 0u),
      d3dSrc(0u /* TEMP */, 1u),
      0x0000FFFFu,
  };
}

// ps_3_0: `mad r0.xy, vPos.xy, c0.xy, c0.zw; texld r1, r0, s0; add oC0, r1, c1`
std::vector<std::uint32_t> makePs3VPosMadAddConst(float addR, float addG, float addB) {
  return {
      0xFFFF0300u,
      d3dInst(81u /* DEF */, 5u),
      d3dDst(2u /* CONST */, 1u),
      f32Bits(addR),
      f32Bits(addG),
      f32Bits(addB),
      f32Bits(0.0f),
      d3dInst(31u /* DCL */, 2u),
      0x80000000u,
      d3dDst(17u /* MISCTYPE */, 0u, 0x3u),  // vPos.xy
      d3dInst(31u /* DCL */, 2u),
      0x90000000u,  // 2D sampler 0
      d3dDst(10u /* SAMPLER */, 0u),
      d3dInst(4u /* MAD */, 4u),
      d3dDst(0u /* TEMP */, 0u, 0x3u),
      d3dSrc(17u /* MISCTYPE */, 0u),
      d3dSrc(2u /* CONST */, 0u, 0xe4u),
      d3dSrc(2u /* CONST */, 0u, 0xeeu),
      d3dInst(66u /* TEX */, 3u),
      d3dDst(0u /* TEMP */, 1u),
      d3dSrc(0u /* TEMP */, 0u),
      d3dSrc(10u /* SAMPLER */, 0u),
      d3dInst(2u /* ADD */, 3u),
      d3dDst(0u /* TEMP */, 1u),
      d3dSrc(0u /* TEMP */, 1u),
      d3dSrc(2u /* CONST */, 1u),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(8u /* COLOROUT */, 0u),
      d3dSrc(0u /* TEMP */, 1u),
      0x0000FFFFu,
  };
}

// Scene 7: Live Metal 4 1:1 2-Pass Post-Process Subpass Fusion (`setColorAttachmentMap:` + `[[color(1)]]`).
enum class Scene7Query { None, Local, Inherited };

SceneOutput runScene7SubpassFusion1To1(PassLoweringMode mode, Scene7Query begin = Scene7Query::None,
                                       bool endInNextChunk = false) {
  ModeFixture f(mode);
  const auto inter = f.createRtTexture();
  D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.25f, 0.125f, 0.375f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };
  Wire w;
  D9CQuery* query = nullptr;
  auto issue = [&](Wire& wire, unsigned flags) {
    std::vector<std::byte> payload;
    append(payload, D9CCommandChunkWireQueryIssue{wire.handle(query->wireIdentity), flags});
    wire.record(D9C_COMMAND_RECORD_QUERY_ISSUE, payload);
  };
  if (begin != Scene7Query::None) {
    query = dxmt9c_device_create_query(f.device, 9u /* OCCLUSION */, nullptr, nullptr);
    check(query, "scene7 occlusion query");
    if (begin == Scene7Query::Inherited) {
      Wire start;
      issue(start, 2u);
      f.submit(start);
    } else {
      issue(w, 2u);
    }
  }
  // Pass 0 (Producer): clear inter RT to dark blue, draw red-green left half.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff204060u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xff804020u);

  // Pass 1 (Consumer): 1:1 fullscreen quad sampling inter RT -> backbuffer.
  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, psPost, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuadUv(w, 0.5f, 0xffffffffu);

  // Trailing full clear of inter RT proves inter RT is dead after Pass 1.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff000000u);

  if (query && !endInNextChunk) issue(w, 1u);
  f.submit(w);
  if (query) {
    if (endInNextChunk) {
      Wire end;
      issue(end, 1u);
      f.submit(end);
    }
    unsigned samples = 0u;
    const auto hr = dxmt9c_query_get_data_wait_hint(query, &samples, sizeof(samples), 1u, nullptr,
                                                    nullptr, nullptr);
    dxmt9c_query_release(query);
    // Only the producer's left half and the consumer's full quad contribute.
    check(hr == 0 && samples == (16u + kSize) * kSize, "scene7 occlusion sample total");
    std::printf("scene7-query %s begin=%s end=%s samples=%u passes=%llu fused=%llu\n",
                mode == PassLoweringMode::Conservative ? "conservative" : "tbdr",
                begin == Scene7Query::Inherited ? "inherited" : "local",
                endInNextChunk ? "next" : "local", samples,
                static_cast<unsigned long long>(f.stats().openedPasses),
                static_cast<unsigned long long>(f.stats().fusedSubpasses));
  }
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 8: Live Multi-RT / Multi-Subpass 3-Stage Deferred Chain (2-RT G-Buffer -> Lighting -> ToneMap)
// fused into ONE Metal 4 render pass with 3 elided intermediate DRAM stores!
SceneOutput runScene8MultiSubpassDeferredChain(PassLoweringMode mode) {
  ModeFixture f(mode);
  const auto gAlbedo = f.createRtTexture();
  const auto gNormal = f.createRtTexture();
  const auto hdrLit = f.createRtTexture();
  D9CShader* psGBuf = f.createPixelShader(makePs3MrtGBufferWriter());
  D9CShader* psLight = f.createPixelShader(makePs3DualSampleMul());
  D9CShader* psTone = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.25f, 0.0625f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };
  Wire w;
  // Subpass 0: 2-RT G-Buffer (albedo + normal).
  emitBindFusedPassState(w, {gAlbedo.surf, gNormal.surf, nullptr, nullptr}, nullptr, {}, psGBuf,
                         0x44u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuad(w, 4, 4, 28, 28, 0.5f, 0xffffffffu);

  // Subpass 1: Deferred Lighting reads BOTH gAlbedo (s0) and gNormal (s1) -> hdrLit.
  emitBindFusedPassState(w, {hdrLit.surf, nullptr, nullptr, nullptr}, nullptr,
                         {gAlbedo.tex, gNormal.tex, nullptr, nullptr}, psLight, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuadUv(w, 0.5f, 0xffffffffu);

  // Subpass 2: ToneMap reads hdrLit (s0) -> backbuffer.
  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {hdrLit.tex, nullptr, nullptr, nullptr}, psTone, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuadUv(w, 0.5f, 0xffffffffu);

  // Trailing clears prove all 3 transient intermediates are dead after ToneMap.
  emitBindFusedPassState(w, {gAlbedo.surf, gNormal.surf, hdrLit.surf, nullptr}, nullptr, {},
                         nullptr, 0x44u, baseRs);
  emitClear(w, 1u, 0xff000000u);

  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 9: Negative fail-closed Subpass Fusion (UV-offset blur shader & shifted UV quad MUST NOT fuse).
SceneOutput runScene9SubpassFusionFailClosed(PassLoweringMode mode, bool offsetShader) {
  ModeFixture f(mode);
  const auto inter = f.createRtTexture();
  D9CShader* ps = f.createPixelShader(offsetShader ? makePs3OffsetUvSample()
                                                   : makePs3SampleAddConst(0.1f, 0.1f, 0.1f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };
  Wire w;
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff102030u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xffdd4422u);

  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, ps, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuadUv(w, 0.5f, 0xffffffffu, /*uBias=*/offsetShader ? 0.0f : 0.25f);

  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff000000u);

  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 10: MSAA 4x discardable RT resolved via StretchRect -> TBDR keeps Memoryless +
// MTLStoreActionMultisampleResolve without promoting MSAA sample buffer to Private DRAM.
SceneOutput runScene10MsaaDiscardResolveStretchRect(PassLoweringMode mode) {
  ModeFixture f(mode);
  D9CSurface* msaaRt = f.createRt(kSize, kSize, /*msaa=*/4u);
  Wire w;
  emitBindTargets(w, msaaRt, nullptr,
                  {{core::RS_CULL_MODE, 1u},
                   {core::RS_LIGHTING, 0u},
                   {core::RS_Z_ENABLE, 0u},
                   {core::RS_STENCIL_ENABLE, 0u}});
  emitClear(w, 1u, 0xff112244u);
  emitDrawQuad(w, 6, 6, 26, 26, 0.5f, 0xffee8833u);
  emitStretchRect(w, msaaRt, f.backbuffer);
  // Trailing clear of msaaRt proves MSAA sample buffer is dead after StretchRect resolve.
  emitBindTargets(w, msaaRt, nullptr, {{core::RS_CULL_MODE, 1u}});
  emitClear(w, 1u, 0xff000000u);
  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 11: Shadow-Pass Hoisting + Subpass Fusion composition!
// Stream order: [Producer(inter), IndependentShadow(shadowDs), Consumer(backbuffer reading inter)].
// TBDR hoists Shadow ahead of Producer, making Producer+Consumer adjacent and fusing them into 1 pass!
SceneOutput runScene11HoistThenSubpassFusion(PassLoweringMode mode) {
  ModeFixture f(mode);
  const auto inter = f.createRtTexture();
  D9CSurface* shadowDs = f.createDs(kSize, kSize, 0u, /*discard=*/0u);
  D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.25f, 0.25f, 0.0f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };
  Wire w;
  // Pass 0: Producer writes inter RT.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff103050u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xff4080c0u);

  // Pass 1: Independent depth-only shadow pass interleaved in the middle!
  emitBindTargets(w, nullptr, shadowDs,
                  {{core::RS_CULL_MODE, 1u},
                   {core::RS_LIGHTING, 0u},
                   {core::RS_Z_ENABLE, 1u},
                   {core::RS_Z_WRITE_ENABLE, 1u},
                   {core::RS_Z_FUNC, 4u},
                   {core::RS_STENCIL_ENABLE, 0u}});
  emitClear(w, 6u, 0u, 1.0f, 0u);
  emitDrawQuad(w, 0, 0, kSize, kSize, 0.4f, 0xffffffffu);

  // Pass 2: Consumer samples inter RT 1:1 -> backbuffer.
  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, psPost, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuadUv(w, 0.5f, 0xffffffffu);

  // Trailing clear proves inter RT is dead after Pass 2.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff000000u);

  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 12: Live Metal 4 Subpass Fusion with `DrawIndexedPrimitiveUP` 4-vert/6-index consumer quad.
SceneOutput runScene12IndexedSubpassFusion(PassLoweringMode mode) {
  ModeFixture f(mode);
  const auto inter = f.createRtTexture();
  D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.1875f, 0.3125f, 0.125f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };
  Wire w;
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff183048u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xff6080a0u);

  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, psPost, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawIndexedQuadUv(w, 0.5f, 0xffffffffu);

  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff000000u);

  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 13: Mid-Chunk Pass-Only Island after BOTH a preexisting open deferred pass across chunks
// AND an interleaved non-pass `StretchRect` barrier inside Chunk 2!
// Verifies the unified island scanner closes the preexisting pass cleanly, replays StretchRect,
// and still fuses the downstream `[Producer(inter), IndexedConsumer(backbuffer)]` island.
SceneOutput runScene13MidChunkIslandAfterOpenPassAndStretchRect(PassLoweringMode mode) {
  ModeFixture f(mode);
  const auto scratchA = f.createRtTexture();
  const auto scratchB = f.createRtTexture();
  const auto inter = f.createRtTexture();
  D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.25f, 0.125f, 0.25f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };

  // Chunk 1: leaves a deferred pass open on scratchA (no trailing flush/present).
  Wire w1;
  emitBindFusedPassState(w1, {scratchA.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                         0x44u, baseRs);
  emitClear(w1, 1u, 0xff224466u);
  emitDrawQuad(w1, 0, 0, 16, 16, 0.5f, 0xffaa5522u);

  // Chunk 2: enters with state_.passOpen == true on scratchA, draws once more into scratchA,
  // executes a non-pass StretchRect barrier, then executes a self-contained pass-only island
  // [Producer(inter), IndexedConsumer(backbuffer), Clear(inter)].
  Wire w2;
  emitDrawQuad(w2, 16, 16, kSize, kSize, 0.5f, 0xff33cc77u);
  emitStretchRect(w2, scratchA.surf, scratchB.surf);

  // Mid-chunk pass-only island begins here!
  emitBindFusedPassState(w2, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w2, 1u, 0xff102030u);
  emitDrawQuad(w2, 0, 0, 16, kSize, 0.5f, 0xff705030u);

  emitBindFusedPassState(w2, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, psPost, 0x144u, baseRs);
  emitClear(w2, 1u, 0xff000000u);
  emitDrawIndexedQuadUv(w2, 0.5f, 0xffffffffu);

  emitBindFusedPassState(w2, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w2, 1u, 0xff000000u);

  f.commitChunk(w1);
  f.commitChunk(w2);
  f.drainAndFlush();
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 14: Store-Keeping Subpass Fusion on a LIVE intermediate RT!
// Pass 0 writes `inter`, Pass 1 samples `inter` 1:1 -> `outA`, Pass 2 reads BOTH `inter` (still
// live!) and `outA` -> `backbuffer`. TBDR fuses Pass 0 + Pass 1 with `MTLStoreActionStore` kept
// on `inter` (eliminating Pass 1's DRAM read + pass split) while keeping `inter` intact for Pass 2!
SceneOutput runScene14StoreKeepingSubpassFusionLiveInter(PassLoweringMode mode) {
  ModeFixture f(mode);
  const auto inter = f.createRtTexture();
  const auto outA = f.createRtTexture();
  D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.25f, 0.125f));
  D9CShader* psCombine = f.createPixelShader(makePs3DualSampleMul());
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };
  Wire w;
  // Pass 0: Producer writes inter RT.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff406080u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xffa0c060u);

  // Pass 1: Consumer reads inter 1:1 -> outA (inter is STILL LIVE for Pass 2!).
  emitBindFusedPassState(w, {outA.surf, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, psPost, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawIndexedQuadUv(w, 0.5f, 0xffffffffu);

  // Non-pass StretchRect separates Pass 2 so Pass 0+1 must store `inter` to DRAM for Pass 2!
  const auto dummy = f.createRtTexture();
  emitStretchRect(w, outA.surf, dummy.surf);

  // Pass 2: Reads BOTH `inter` (from DRAM!) and `outA` -> backbuffer.
  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, outA.tex, nullptr, nullptr}, psCombine, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuadUv(w, 0.5f, 0xffffffffu);

  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 15: Ping-Pong WAR External-Sample Alias Fail-Closed (`rtB -> rtA -> rtB`).
// Pass 0 reads `rtB` (externally) and writes `rtA`; Pass 1 reads `rtA` 1:1 and writes `rtB`.
// TBDR MUST fail closed (cannot bind `rtB` as both pass color attachment and sampled texture!).
SceneOutput runScene15PingPongWarAliasFailClosed(PassLoweringMode mode) {
  ModeFixture f(mode);
  const auto rtA = f.createRtTexture();
  const auto rtB = f.createRtTexture();
  D9CShader* psStep1 = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.0625f, 0.0f));
  D9CShader* psStep2 = f.createPixelShader(makePs3SampleAddConst(0.0f, 0.125f, 0.25f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };
  Wire w;
  // Seed rtB in a separate chunk first so Pass 0 reads populated rtB.
  emitBindFusedPassState(w, {rtB.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff304050u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xff804020u);
  f.submit(w);

  Wire w2;
  // Pass 0: samples rtB externally, writes rtA.
  emitBindFusedPassState(w2, {rtA.surf, nullptr, nullptr, nullptr}, nullptr,
                         {rtB.tex, nullptr, nullptr, nullptr}, psStep1, 0x144u, baseRs);
  emitClear(w2, 1u, 0xff000000u);
  emitDrawQuadUv(w2, 0.5f, 0xffffffffu);

  // Pass 1: samples rtA 1:1, overwrites rtB -> WAR alias with Pass 0! MUST NOT fuse!
  emitBindFusedPassState(w2, {rtB.surf, nullptr, nullptr, nullptr}, nullptr,
                         {rtA.tex, nullptr, nullptr, nullptr}, psStep2, 0x144u, baseRs);
  emitClear(w2, 1u, 0xff000000u);
  emitDrawQuadUv(w2, 0.5f, 0xffffffffu);

  // Copy rtB -> backbuffer for readback comparison.
  emitStretchRect(w2, rtB.surf, f.backbuffer);
  f.submit(w2);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 16: PS Affine Coordinate Lattice (`mov` + `texldl` AND `vPos` `mad` with 8-triangle mesh)
// 3-Stage Subpass Fusion on Apple Silicon Metal 4 GPU!
SceneOutput runScene16PsMovTexldlAndVPosSubpassFusion(PassLoweringMode mode) {
  ModeFixture f(mode);
  const auto interA = f.createRtTexture();
  const auto interB = f.createRtTexture();
  D9CShader* psMovTexldl = f.createPixelShader(makePs3MovTexldlAddConst(0.125f, 0.125f, 0.0625f));
  D9CShader* psVPosMad = f.createPixelShader(makePs3VPosMadAddConst(0.0625f, 0.1875f, 0.25f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };
  Wire w;
  // Subpass 0: Producer writes interA.
  emitBindFusedPassState(w, {interA.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff203040u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xff705030u);

  // Subpass 1: `mov r0.xy, v0` + `texldl r1, r0, s0` reads interA -> writes interB.
  emitBindFusedPassState(w, {interB.surf, nullptr, nullptr, nullptr}, nullptr,
                         {interA.tex, nullptr, nullptr, nullptr}, psMovTexldl, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawIndexedQuadUv(w, 0.5f, 0xffffffffu);

  // Subpass 2: `mad r0.xy, vPos.xy, c0.xy, c0.zw; texld` reads interB -> writes backbuffer
  // using an 8-triangle 2x2 tiled mesh (`primitiveCount = 8`, no TEXCOORD in FVF = 0x44)!
  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {interB.tex, nullptr, nullptr, nullptr}, psVPosMad, 0x44u, baseRs);
  emitSetPsConstF(w, 0u,
                  {1.0f / static_cast<float>(kSize), 1.0f / static_cast<float>(kSize),
                   0.5f / static_cast<float>(kSize), 0.5f / static_cast<float>(kSize)});
  emitClear(w, 1u, 0xff000000u);
  {
    const float h = static_cast<float>(kSize) * 0.5f;
    std::vector<Vertex> gridVerts;
    for (int gy = 0; gy < 2; ++gy) {
      for (int gx = 0; gx < 2; ++gx) {
        const auto q = quadVertices(gx * h, gy * h, (gx + 1) * h, (gy + 1) * h, 0.5f, 0xffffffffu);
        gridVerts.insert(gridVerts.end(), q.begin(), q.end());
      }
    }
    D9CCommandChunkWireDrawHeader dh{};
    dh.primitiveType = 4;   // D3DPT_TRIANGLELIST
    dh.primitiveCount = 8;  // > 2 triangles! Only VPOS proof allows arbitrary geometry!
    dh.stride = sizeof(Vertex);
    Section up{D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA,
               1,
               static_cast<unsigned>(gridVerts.size() * sizeof(Vertex)),
               {}};
    up.bytes.resize(gridVerts.size() * sizeof(Vertex));
    std::memcpy(up.bytes.data(), gridVerts.data(), up.bytes.size());
    w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, makeStatePayload(dh, {up}));
  }

  // Trailing clear proves interA and interB are dead after Subpass 2.
  emitBindFusedPassState(w, {interA.surf, interB.surf, nullptr, nullptr}, nullptr, {}, nullptr,
                         0x44u, baseRs);
  emitClear(w, 1u, 0xff000000u);

  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 17: Per-island upload-free Subpass Fusion in a chunk that ALSO contains
// leading and trailing in-stream buffer `UploadCommit` records!
// Proves the whole-chunk `inStreamUploads.empty()` bailout is removed safely:
// uploads execute in exact API order while upload-free pass islands fuse bit-exactly.
SceneOutput runScene17SubpassFusionWithInStreamUploadCommit(PassLoweringMode mode) {
  ModeFixture f(mode);
  check(f.device->sharedUploadRing != nullptr, "sharedUploadRing allocated for Scene 17");
  D9CBuffer* dynVb =
      dxmt9c_device_create_vertex_buffer_shared(f.device, 256u, 0x208u, 0u, 0u, nullptr, nullptr);
  check(dynVb != nullptr, "dynamic VB created for Scene 17");

  const auto inter = f.createRtTexture();
  D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.25f, 0.1875f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };

  // Stage two different 64-byte payloads into the shared upload ring (leading + trailing).
  std::array<std::uint32_t, 16> preData{};
  preData.fill(0x11223344u);
  std::array<std::uint32_t, 16> postData{};
  postData.fill(0x55667788u);
  std::memcpy(f.device->sharedUploadRing->data + 0u, preData.data(), sizeof(preData));
  std::memcpy(f.device->sharedUploadRing->data + 64u, postData.data(), sizeof(postData));
  f.device->sharedUploadRing->consumerTracker.reset();
  __atomic_store_n(&f.device->sharedUploadRing->header->consumerCursor, 0u, __ATOMIC_RELEASE);

  auto emitBufUploadCommit = [&](Wire& w, std::uint32_t ringSrcOff, std::uint64_t newProdCursor) {
    struct UploadPayload {
      D9CCommandRecordCommitSharedUploadRanges hdr{};
      D9CBufferRangeUpload range{};
    };
    UploadPayload p{};
    p.hdr.rangeCount = 1u;
    p.hdr.reserved0 = 0u;
    p.hdr.newProducerCursor = newProdCursor;
    p.range.objectId = dynVb->wireIdentity.objectId;
    p.range.generation = dynVb->wireIdentity.generation;
    p.range.dstOffset = 0u;
    p.range.srcOffset = ringSrcOff;
    p.range.size = 64u;
    p.range.flags = D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD;
    std::vector<std::byte> bytes(sizeof(p));
    std::memcpy(bytes.data(), &p, sizeof(p));
    w.record(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, bytes);
  };

  Wire w;
  // Leading in-stream buffer UploadCommit before the pass island.
  emitBufUploadCommit(w, 0u, 64u);

  // Upload-free pass island: Pass 0 (inter) -> Pass 1 (backbuffer reading inter 1:1).
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff305070u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xff90b040u);

  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, psPost, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuadUv(w, 0.5f, 0xffffffffu);

  // Trailing clear proves `inter` is dead after Pass 1 (enables Store-Eliding Fusion).
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff000000u);

  // Trailing in-stream buffer UploadCommit after the pass island (must execute after!).
  emitBufUploadCommit(w, 64u, 128u);

  f.submit(w);
  const auto pixels = f.readback(f.backbuffer);
  const auto stats = f.stats();

  // Verify the trailing UploadCommit executed in order and updated the Metal buffer backing.
  const auto upper = f.device->dev().upperDevice();
  const auto* bufRec = upper ? upper->pool()->findBuffer(dynVb->obj->handle().value) : nullptr;
  check(bufRec != nullptr && bufRec->contents != nullptr, "dynVb contents valid after Scene 17");
  check(std::memcmp(bufRec->contents, postData.data(), sizeof(postData)) == 0,
        "trailing UploadCommit executed in exact API order after fused pass island");
  check(__atomic_load_n(&f.device->sharedUploadRing->header->consumerCursor, __ATOMIC_ACQUIRE) ==
            128u,
        "sharedUploadRing consumerCursor advanced past both leading and trailing UploadCommits");

  dxmt9c_buffer_release(dynVb);
  return {pixels, stats};
}

// Scene 18: Target 1 — Fullscreen Opaque Overwrite Load Elision (`MTLLoadActionDontCare`)
// + Fail-Closed Matrix (alpha-blend, partial quad, scissor, texkill).
enum class Scene18Variant : std::uint8_t {
  OpaqueFullscreen = 0,
  AlphaBlendedFullscreen = 1,
  PartialQuad = 2,
  ScissoredFullscreen = 3,
  TexkillFullscreen = 4,
  CullCcwFrontFacing = 5,
  CullCcwBackFacing = 6,
  SubpixelShortQuad = 7,
  DepthOverwriteAlphaBlended = 8,
  DepthZFuncLessFailClosed = 9,
};

std::vector<std::uint32_t> makePs3SolidColor(float r, float g, float b, float a) {
  std::vector<std::uint32_t> w = {
      0xffff0300u,  // ps_3_0
      d3dInst(0x0051u, 5u), d3dDst(2u, 0u), f32Bits(r),     f32Bits(g), f32Bits(b),
      f32Bits(a),                                            // def c0, r, g, b, a
      d3dInst(0x0001u, 2u), d3dDst(8u, 0u), d3dSrc(2u, 0u),  // mov oC0, c0
      0x0000ffffu,
  };
  return w;
}

std::vector<std::uint32_t> makePs3TexkillColor() {
  std::
      vector<std::uint32_t>
          w =
              {
                  0xffff0300u,                                           // ps_3_0
                  d3dInst(0x001fu, 2u), 0x80000005u,    d3dDst(1u, 0u),  // dcl_texcoord0 v0
                  d3dInst(0x0051u, 5u), d3dDst(2u, 0u), f32Bits(0.25f),
                  f32Bits(0.75f),       f32Bits(0.5f),
                  f32Bits(1.0f),  // def c0
                  d3dInst(0x0051u, 5u), d3dDst(2u, 1u), f32Bits(-0.5f),
                  f32Bits(-0.5f),       f32Bits(0.0f),
                  f32Bits(0.0f),  // def c1
                  d3dInst(0x0002u, 3u), d3dDst(0u, 0u), d3dSrc(1u, 0u),
                  d3dSrc(2u, 1u),  // add r0, v0, c1 (negative for u < 0.5 or v < 0.5)
                  d3dInst(0x0041u, 1u), d3dDst(0u, 0u),                  // texkill r0
                  d3dInst(0x0001u, 2u), d3dDst(8u, 0u), d3dSrc(2u, 0u),  // mov oC0, c0
                  0x0000ffffu,
  };
  return w;
}

SceneOutput runScene18FullscreenOpaqueOverwrite(PassLoweringMode mode, Scene18Variant variant) {
  ModeFixture f(mode);
  const auto rt = f.createRtTexture();
  const bool usesDepthVariant = (variant == Scene18Variant::DepthOverwriteAlphaBlended ||
                                 variant == Scene18Variant::DepthZFuncLessFailClosed);
  D9CSurface* ds = usesDepthVariant ? f.createDs(kSize, kSize, 0u, /*discard=*/0u) : nullptr;
  D9CShader* psSolid = f.createPixelShader(makePs3SolidColor(0.2f, 0.8f, 0.4f, 0.5f));
  D9CShader* psKill = f.createPixelShader(makePs3TexkillColor());
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},
      {core::RS_FILL_MODE, 3u},
      {core::RS_LIGHTING, 0u},
      {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u},
      {core::RS_ALPHABLEND_ENABLE, 0u},
      {core::RS_ALPHA_TEST_ENABLE, 0u},
      {core::RS_CLIP_PLANE_ENABLE, 0u},
      {core::RS_SCISSOR_TEST_ENABLE, 0u},
      {core::RS_COLOR_WRITE_ENABLE, 0xfu},
      {core::RS_SRGB_WRITE_ENABLE, 0u},
  };

  // Pass 0 (Chunk 1): Seed `rt` with red + a blue corner square and store to DRAM.
  Wire w1;
  emitBindFusedPassState(w1, {rt.surf, nullptr, nullptr, nullptr}, ds, {}, nullptr, 0x44u, baseRs);
  emitClear(w1, usesDepthVariant ? (1u | 2u | 4u) : 1u, 0xffcc2211u);
  emitDrawQuad(w1, 0, 0, 12, 12, 0.5f, 0xff1144eeu);
  f.submit(w1);

  // Pass 1 (Chunk 2, NO Clear!): Re-open `rt` and draw the candidate quad.
  Wire w2;
  std::vector<D9CCommandChunkWireRenderState> rs2 = baseRs;
  D9CShader* ps2 = psSolid;
  D9CRect scissor{0, 0, static_cast<std::int32_t>(kSize), static_cast<std::int32_t>(kSize)};
  if (variant == Scene18Variant::AlphaBlendedFullscreen ||
      variant == Scene18Variant::DepthOverwriteAlphaBlended) {
    rs2.push_back({core::RS_ALPHABLEND_ENABLE, 1u});
    rs2.push_back({core::RS_SRC_BLEND, 5u});   // SRCALPHA
    rs2.push_back({core::RS_DEST_BLEND, 6u});  // INVSRCALPHA
  } else if (variant == Scene18Variant::ScissoredFullscreen) {
    rs2.push_back({core::RS_SCISSOR_TEST_ENABLE, 1u});
    scissor = {0, 0, 16, 16};
  } else if (variant == Scene18Variant::TexkillFullscreen) {
    ps2 = psKill;
  } else if (variant == Scene18Variant::CullCcwFrontFacing ||
             variant == Scene18Variant::CullCcwBackFacing) {
    rs2.push_back({core::RS_CULL_MODE, 3u /* D3DCULL_CCW */});
  }
  if (variant == Scene18Variant::DepthOverwriteAlphaBlended) {
    rs2.push_back({core::RS_Z_ENABLE, 1u});
    rs2.push_back({core::RS_Z_WRITE_ENABLE, 1u});
    rs2.push_back({core::RS_Z_FUNC, 8u /* D3DCMP_ALWAYS */});
  } else if (variant == Scene18Variant::DepthZFuncLessFailClosed) {
    rs2.push_back({core::RS_Z_ENABLE, 1u});
    rs2.push_back({core::RS_Z_WRITE_ENABLE, 1u});
    rs2.push_back({core::RS_Z_FUNC, 2u /* D3DCMP_LESS */});
  }

  const std::uint32_t fvf = (variant == Scene18Variant::TexkillFullscreen) ? 0x144u : 0x44u;
  emitBindFusedPassState(w2, {rt.surf, nullptr, nullptr, nullptr}, ds, {}, ps2, fvf, rs2);
  w2.record(D9C_COMMAND_RECORD_APPLY_STATE,
            makeStatePayload({}, {section(D9C_COMMAND_CHUNK_SECTION_SCISSOR, scissor)}));

  if (variant == Scene18Variant::PartialQuad) {
    emitDrawQuad(w2, 0.0f, 0.0f, 16.0f, 16.0f, 0.5f, 0xffffffffu);
  } else if (variant == Scene18Variant::SubpixelShortQuad) {
    // 0.1px short of the rightmost pixel center (kSize - 0.5) -> must fail closed!
    emitDrawQuad(w2, -0.5f, -0.5f, static_cast<float>(kSize) - 1.1f,
                 static_cast<float>(kSize) - 0.5f, 0.5f, 0xffffffffu);
  } else if (variant == Scene18Variant::TexkillFullscreen) {
    emitDrawQuadUv(w2, 0.5f, 0xffffffffu);
  } else if (variant == Scene18Variant::CullCcwBackFacing) {
    // Reversed (CCW in screen space) fullscreen quad -> culled under D3DCULL_CCW!
    emitDrawQuad(w2, static_cast<float>(kSize) - 0.5f, -0.5f, -0.5f,
                 static_cast<float>(kSize) - 0.5f, 0.5f, 0xffffffffu);
  } else {
    emitDrawQuad(w2, -0.5f, -0.5f, static_cast<float>(kSize) - 0.5f,
                 static_cast<float>(kSize) - 0.5f, 0.25f, 0xffffffffu);
  }
  f.submit(w2);

  // For depth variants, issue a follow-up depth-tested draw (ZFUNC=LESS at z=0.4 vs written z=0.25
  // and z=0.1 vs written z=0.25) so GPU readback observes exact written depth values!
  if (usesDepthVariant) {
    Wire w3;
    std::vector<D9CCommandChunkWireRenderState> rs3 = baseRs;
    rs3.push_back({core::RS_Z_ENABLE, 1u});
    rs3.push_back({core::RS_Z_WRITE_ENABLE, 0u});
    rs3.push_back({core::RS_Z_FUNC, 2u /* D3DCMP_LESS */});
    emitBindFusedPassState(w3, {rt.surf, nullptr, nullptr, nullptr}, ds, {}, nullptr, 0x44u, rs3);
    emitDrawQuad(w3, 0.0f, 0.0f, 16.0f, 32.0f, 0.4f, 0xffff00ffu);   // fails against 0.25
    emitDrawQuad(w3, 16.0f, 0.0f, 32.0f, 32.0f, 0.1f, 0xff00ffffu);  // passes against 0.25
    f.submit(w3);
  }
  return {f.readback(rt.surf), f.stats()};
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

  using dxmt9::direct_wire::ffpStageTileInputTexcoordIndex;
  check(
      ffpStageTileInputTexcoordIndex(4u, 2u, 0u, false, false, 0u) == std::optional<std::int8_t>{2},
      "FFP stage with FFP VS uses TSS_TEXCOORD_INDEX & 7");
  check(
      ffpStageTileInputTexcoordIndex(4u, 2u, 0u, false, true, 1u) == std::optional<std::int8_t>{1},
      "FFP stage with programmable VS reads VSOut::texcoord[stage]");
  check(!ffpStageTileInputTexcoordIndex(1u, 0u, 0u, false, false, 0u).has_value(),
        "D3DTOP_DISABLE rejected");
  check(!ffpStageTileInputTexcoordIndex(22u, 0u, 0u, false, false, 0u).has_value(),
        "D3DTOP_BUMPENVMAP rejected");
  check(!ffpStageTileInputTexcoordIndex(23u, 0u, 0u, false, false, 0u).has_value(),
        "D3DTOP_BUMPENVMAPLUMINANCE rejected");
  check(!ffpStageTileInputTexcoordIndex(4u, 0u, 2u, false, false, 0u).has_value(),
        "TSS_TEXTURE_TRANSFORM_FLAGS != 0 rejected for FFP VS");
  check(!ffpStageTileInputTexcoordIndex(4u, 0x00010000u, 0u, false, false, 0u).has_value(),
        "TSS_TEXCOORD_INDEX texgen rejected for FFP VS");
  check(!ffpStageTileInputTexcoordIndex(4u, 0u, 0u, true, false, 0u).has_value(),
        "RS_POINT_SPRITE_ENABLE rejected");
}

}  // namespace

// Scene 19: Rule H — Color attachment stripping when COLORWRITEENABLE=0 on a Z-prepass,
// including both fragmentless depth-only AND alpha-tested fragment shader with stripped color
// attachment, plus D3D9 larger-DS render-area preservation.
SceneOutput runScene19RuleHColorStrip(PassLoweringMode mode, bool alphaTestActive, bool largerDs) {
  ModeFixture f(mode);
  D9CSurface* ds = f.createDs(largerDs ? kSize * 2u : kSize, largerDs ? kSize * 2u : kSize, 0u,
                              /*discard=*/0u);
  // Chunk 1: Clear color=blue, depth=1.0; paint full red quad at z=0.8.
  {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1},
                     {core::RS_LIGHTING, 0},
                     {core::RS_Z_ENABLE, 1},
                     {core::RS_Z_WRITE_ENABLE, 1},
                     {core::RS_Z_FUNC, 4},
                     {core::RS_COLOR_WRITE_ENABLE, 0xf},
                     {core::RS_ALPHA_TEST_ENABLE, 0}});
    emitClear(w, 7u, 0xff1122aau, 1.0f, 0u);
    emitDrawQuad(w, 0, 0, kSize, kSize, 0.8f, 0xffcc2222u);
    f.submit(w);
  }
  // Chunk 2: Z-prepass on center box [6..26) with COLORWRITEENABLE=0 (z=0.3).
  // Rule H strips color attachment 0; RT0 must preserve its red pixels and DS gets z=0.3!
  {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1},
                     {core::RS_LIGHTING, 0},
                     {core::RS_Z_ENABLE, 1},
                     {core::RS_Z_WRITE_ENABLE, 1},
                     {core::RS_Z_FUNC, 4},
                     {core::RS_COLOR_WRITE_ENABLE, 0u},
                     {core::RS_ALPHA_TEST_ENABLE, alphaTestActive ? 1u : 0u},
                     {core::RS_ALPHA_FUNC, 7u /* GREATEREQUAL */},
                     {core::RS_ALPHA_REF, 128u}});
    emitDrawQuad(w, 6, 6, 26, 26, 0.3f, 0xff00ff00u);
    f.submit(w);
  }
  // Chunk 3: Re-enable COLORWRITEENABLE=0xf and draw yellow quad at z=0.5.
  // Inside [6..26) depth test (0.5 < 0.3) fails -> stays red; outside turns yellow.
  {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1},
                     {core::RS_LIGHTING, 0},
                     {core::RS_Z_ENABLE, 1},
                     {core::RS_Z_WRITE_ENABLE, 0},
                     {core::RS_Z_FUNC, 2 /* LESS */},
                     {core::RS_COLOR_WRITE_ENABLE, 0xf},
                     {core::RS_ALPHA_TEST_ENABLE, 0}});
    emitDrawQuad(w, 0, 0, kSize, kSize, 0.5f, 0xffffee22u);
    f.submit(w);
  }
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 20: Gate 1 — Unwritten Stencil DontCare on fresh D24S8 surface followed by
// explicit stencil clear, stencil write, and stencil EQUAL readback.
SceneOutput runScene20UnwrittenStencilDontCare(PassLoweringMode mode) {
  ModeFixture f(mode);
  D9CSurface* ds = f.createDs(kSize, kSize, 0u, /*discard=*/0u);
  // Chunk 1: Pass with STENCIL_ENABLE=1 (read-only KEEP, WRITEMASK=0) on fresh D24S8
  // where stencil was NEVER cleared or written -> Gate 1 elides stencil load+store!
  {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1},
                     {core::RS_LIGHTING, 0},
                     {core::RS_Z_ENABLE, 1},
                     {core::RS_Z_WRITE_ENABLE, 1},
                     {core::RS_Z_FUNC, 4},
                     {core::RS_STENCIL_ENABLE, 1},
                     {core::RS_STENCIL_FUNC, 8 /* ALWAYS */},
                     {core::RS_STENCIL_PASS, 1 /* KEEP */},
                     {core::RS_STENCIL_FAIL, 1 /* KEEP */},
                     {core::RS_STENCIL_ZFAIL, 1 /* KEEP */},
                     {core::RS_STENCIL_WRITEMASK, 0x00}});
    emitClear(w, 3u /* Color|Depth only — stencil untouched! */, 0xff102030u, 1.0f, 0u);
    emitDrawQuad(w, 0, 0, kSize, kSize, 0.7f, 0xff335577u);
    f.submit(w);
  }
  // Chunk 2: Now clear stencil=0 and write stencil=7 on left half [0..16).
  {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1},
                     {core::RS_LIGHTING, 0},
                     {core::RS_Z_ENABLE, 0},
                     {core::RS_Z_WRITE_ENABLE, 0},
                     {core::RS_STENCIL_ENABLE, 1},
                     {core::RS_STENCIL_FUNC, 8 /* ALWAYS */},
                     {core::RS_STENCIL_PASS, 3 /* REPLACE */},
                     {core::RS_STENCIL_REF, 7},
                     {core::RS_STENCIL_MASK, 0xff},
                     {core::RS_STENCIL_WRITEMASK, 0xff}});
    emitClear(w, 4u /* Stencil only */, 0u, 1.0f, 0u);
    emitDrawQuad(w, 0, 0, kSize / 2, kSize, 0.5f, 0xff448844u);
    f.submit(w);
  }
  // Chunk 3: Read stencil EQUAL 7 -> must paint magenta ONLY on left half [0..16).
  {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1},
                     {core::RS_LIGHTING, 0},
                     {core::RS_Z_ENABLE, 0},
                     {core::RS_Z_WRITE_ENABLE, 0},
                     {core::RS_STENCIL_ENABLE, 1},
                     {core::RS_STENCIL_FUNC, 3 /* EQUAL */},
                     {core::RS_STENCIL_PASS, 1 /* KEEP */},
                     {core::RS_STENCIL_REF, 7},
                     {core::RS_STENCIL_MASK, 0xff},
                     {core::RS_STENCIL_WRITEMASK, 0x00}});
    emitDrawQuad(w, 0, 0, kSize, kSize, 0.5f, 0xffee22eeu);
    f.submit(w);
  }
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 21: Gate 3 — Dead draw skip when no writes & no query, vs exact occlusion
// sample count preservation when an occlusion query IS active.
struct Scene21Output {
  SceneOutput scene;
  std::uint32_t occSamples = 0u;
};

Scene21Output runScene21DeadDrawAndOcclusion(PassLoweringMode mode) {
  ModeFixture f(mode);
  D9CSurface* ds = f.createDs(kSize, kSize, 0u, /*discard=*/0u);
  D9CQuery* query = dxmt9c_device_create_query(f.device, 9u /* OCCLUSION */, nullptr, nullptr);
  check(query, "scene21 occlusion query");
  {
    Wire w;
    // Clear green + depth=1.0, then draw with COLORWRITEENABLE=0, ZWRITE=0, STENCIL=0 (DEAD!).
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1},
                     {core::RS_LIGHTING, 0},
                     {core::RS_Z_ENABLE, 0},
                     {core::RS_Z_WRITE_ENABLE, 0},
                     {core::RS_STENCIL_ENABLE, 0},
                     {core::RS_COLOR_WRITE_ENABLE, 0u}});
    emitClear(w, 7u, 0xff22aa44u, 1.0f, 0u);
    emitDrawQuad(w, 0, 0, kSize, kSize, 0.5f, 0xffff0000u);  // Dead draw -> skipped!
    // Now start occlusion query and issue identical no-write draw -> MUST NOT be skipped!
    std::vector<std::byte> qBegin;
    append(qBegin, D9CCommandChunkWireQueryIssue{w.handle(query->wireIdentity), 2u /* BEGIN */});
    w.record(D9C_COMMAND_RECORD_QUERY_ISSUE, qBegin);
    emitDrawQuad(w, 4, 4, 20, 20, 0.5f, 0xff0000ffu);  // 16x16 = 256 pixels!
    std::vector<std::byte> qEnd;
    append(qEnd, D9CCommandChunkWireQueryIssue{w.handle(query->wireIdentity), 1u /* END */});
    w.record(D9C_COMMAND_RECORD_QUERY_ISSUE, qEnd);
    f.submit(w);
  }
  std::uint32_t samples = 0u;
  const auto hr = dxmt9c_query_get_data_wait_hint(query, &samples, sizeof(samples), 1u, nullptr,
                                                  nullptr, nullptr);
  dxmt9c_query_release(query);
  check(hr == 0, "scene21 occlusion query completed");
  return {{f.readback(f.backbuffer), f.stats()}, samples};
}

// Scene 22: Rules F & I — Overwritten unread clear-only pass culling (positive) and
// sampled live clear preservation (negative control).
SceneOutput runScene22DeadClearCulling(PassLoweringMode mode, bool sampleIntermediateClear) {
  ModeFixture f(mode);
  const auto rt = f.createRtTexture();
  Wire w;
  // Clear rt.surf to bright red, then switch to backbuffer!
  emitBindTargets(w, rt.surf, nullptr,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 0},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitClear(w, 1u, 0xffee1122u);
  if (sampleIntermediateClear) {
    // Negative control: StretchRect reads rt.surf into backbuffer -> red clear is LIVE!
    emitStretchRect(w, rt.surf, f.backbuffer);
  } else {
    // Positive case: backbuffer draws solid blue without reading rt.surf -> red clear on rt.surf
    // is overwritten unread by the cyan clear below, so Rule I culls the red clear-only pass!
    emitBindTargets(w, f.backbuffer, nullptr,
                    {{core::RS_CULL_MODE, 1},
                     {core::RS_LIGHTING, 0},
                     {core::RS_Z_ENABLE, 0},
                     {core::RS_STENCIL_ENABLE, 0}});
    emitClear(w, 1u, 0xff1133ccu);
    emitDrawQuad(w, 0, 0, kSize, kSize, 0.5f, 0xff2244ddu);
  }
  // Now rebind rt.surf, full-clear to cyan, draw small yellow box, then StretchRect to backbuffer
  // (in positive case) or keep backbuffer (in negative control, so red pixels are verified!).
  emitBindTargets(w, rt.surf, nullptr,
                  {{core::RS_CULL_MODE, 1},
                   {core::RS_LIGHTING, 0},
                   {core::RS_Z_ENABLE, 0},
                   {core::RS_STENCIL_ENABLE, 0}});
  emitClear(w, 1u, 0xff22eeffu);
  emitDrawQuad(w, 8, 8, 24, 24, 0.5f, 0xffffee11u);
  if (!sampleIntermediateClear) {
    emitStretchRect(w, rt.surf, f.backbuffer);
  }
  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 23: Regression test for fused TBDR consumer subpass with multiple draws
// where Draw 2 has texDirtyMask == 0 while activeSubpassFusedSamplerMask_ != 0
// (guarding lookedUpTextures[i]) and verifying openRts/drawPredicatesDirty after
// advanceFusedSubpass.
SceneOutput runScene23FusedSubpassMultiDrawNonDirtyTex(PassLoweringMode mode) {
  ModeFixture f(mode);
  const auto inter = f.createRtTexture();
  D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.0625f, 0.1875f));
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},         {core::RS_LIGHTING, 0u},
      {core::RS_Z_ENABLE, 0u},          {core::RS_STENCIL_ENABLE, 0u},
      {core::RS_SRGB_WRITE_ENABLE, 0u}, {core::RS_SCISSOR_TEST_ENABLE, 0u},
  };
  Wire w;
  // Pass 0 (Producer): clear inter RT dark blue, draw warm left half.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff203040u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xff503010u);

  // Pass 1 (Consumer): bind inter.tex on s0, issue Draw 1a (opaque) and then Draw 1b
  // (additive blend, NO texture section -> texDirtyMask == 0 while fused tile sampler
  // mask bit 0 is active).
  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, psPost, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuadUv(w, 0.5f, 0xffffffffu);

  // Draw 1b: update only blend + scissor state (texDirtyMask == 0) and draw again.
  w.record(
      D9C_COMMAND_RECORD_APPLY_STATE,
      makeStatePayload({}, {arraySection(1u, std::array<D9CCommandChunkWireRenderState, 4>{{
                                                 {core::RS_ALPHABLEND_ENABLE, 1u},
                                                 {core::RS_SRC_BLEND, 2u},   // ONE
                                                 {core::RS_DEST_BLEND, 2u},  // ONE
                                                 {core::RS_SCISSOR_TEST_ENABLE, 1u},
                                             }}),
                            section(10u, D9CRect{int(kSize / 2), 0, int(kSize), int(kSize)})}));
  emitDrawQuadUv(w, 0.5f, 0xffffffffu);

  // Trailing clear on inter proves inter is dead after Pass 1 -> Store-Eliding Fusion.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff000000u);

  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 24: UMA constant-ring Subpass Fusion GPU oracle (positive 1:1 fusion
// + negative fail-closed when live UMA PS constant holds a misaligned UV bias
// while shadow psConstF[0] is 0).
std::vector<std::uint32_t> makePs3DynamicUmaOffsetAndAdd() {
  return {
      0xFFFF0300u,
      d3dInst(31u /* DCL */, 2u),
      0x80000005u,  // TEXCOORD0
      d3dDst(1u /* INPUT */, 0u),
      d3dInst(31u /* DCL */, 2u),
      0x90000000u,  // 2D sampler 0
      d3dDst(10u /* SAMPLER */, 0u),
      d3dInst(2u /* ADD */, 3u),
      d3dDst(0u /* TEMP */, 1u),
      d3dSrc(1u /* INPUT */, 0u),
      d3dSrc(2u /* CONST */, 0u),
      d3dInst(66u /* TEX */, 3u),
      d3dDst(0u /* TEMP */, 0u),
      d3dSrc(0u /* TEMP */, 1u),
      d3dSrc(10u /* SAMPLER */, 0u),
      d3dInst(2u /* ADD */, 3u),
      d3dDst(0u /* TEMP */, 0u),
      d3dSrc(0u /* TEMP */, 0u),
      d3dSrc(2u /* CONST */, 1u),
      d3dInst(1u /* MOV */, 2u),
      d3dDst(8u /* COLOROUT */, 0u),
      d3dSrc(0u /* TEMP */, 0u),
      0x0000FFFFu,
  };
}

SceneOutput runScene24UmaConstSubpassFusion(PassLoweringMode mode, bool misalignedUmaBias) {
  ModeFixture f(mode);
  check(f.device->sharedConstRing && f.device->sharedConstRing->data &&
            f.device->sharedConstRing->capacity >= 8192u,
        "scene24 requires active UMA constant ring");
  // Populate UMA flat PS bank at cursor 0 with c0 = UV bias, c1 = color add.
  std::memset(f.device->sharedConstRing->data, 0, 4096u);
  const std::array<float, 4> umaC0 = misalignedUmaBias
                                         ? std::array<float, 4>{0.25f, 0.0f, 0.0f, 0.0f}
                                         : std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f};
  const std::array<float, 4> umaC1{0.125f, 0.25f, 0.0625f, 0.0f};
  std::memcpy(f.device->sharedConstRing->data, umaC0.data(), sizeof(umaC0));
  std::memcpy(f.device->sharedConstRing->data + 16u, umaC1.data(), sizeof(umaC1));
  if (f.device->sharedConstRing->header) {
    __atomic_store_n(&f.device->sharedConstRing->header->producerCursor, 4096ull, __ATOMIC_RELEASE);
  }

  const auto inter = f.createRtTexture();
  D9CShader* psUma = f.createPixelShader(makePs3DynamicUmaOffsetAndAdd());
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
  };
  Wire w;
  // Seed shadow psConstF[0] with the OPPOSITE alignment of the UMA bank so a
  // stale-shadow read during inspectSubpassDrawFusion would immediately flip
  // fusion eligibility!
  emitSetPsConstF(w, 0u,
                  misalignedUmaBias ? std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}
                                    : std::array<float, 4>{0.25f, 0.25f, 0.0f, 0.0f});

  // Pass 0 (Producer): clear inter RT and draw left half.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff204060u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xff804020u);

  // Pass 1 (Consumer): binds flat PS UMA const bank + fullscreen 1:1 quad.
  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, psUma, 0x144u, baseRs);
  emitClear(w, 1u, 0xff000000u);
  {
    D9CCommandChunkWireDrawHeader h{};
    h.primitiveType = 4;
    h.primitiveCount = 2;
    h.stride = sizeof(VertexUv);
    const auto verts = fullscreen1To1QuadVertices(0.5f, 0xffffffffu, 0.0f);
    Section up = arraySection(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, verts);
    up.elementSize = 1;
    up.count = static_cast<unsigned>(up.bytes.size());
    const std::array<D9CCommandChunkWireUmaConstBank, 1> umaBanks{{{0ull, 1u, 0xffffu, 224u, 0u}}};
    Section umaSec = arraySection(D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, umaBanks);
    w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, makeStatePayload(h, {up, umaSec}));
  }

  // Trailing clear proves inter RT is dead after Pass 1.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff000000u);

  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 25: Fullscreen opaque overwrite with X-Ray-style POSITIONT subpixel
// epsilon (`+1e-5f`) and no-op render states (ALWAYS alpha/stencil, ONE/ZERO/ADD
// blend), plus negative fail-closed controls (inset > subpixel snap, non-identity
// separate alpha blend, two-sided stencil with CCW != ALWAYS).
enum class Scene25Case {
  PositiveExactOriginAndNoOpRs,
  NegativeInsetSubpixelXrayEps,
  NegativeInsetBeyondSubpixel,
  NegativeSeparateAlphaBlend,
  NegativeTwoSidedCcwStencil,
};

SceneOutput runScene25FullscreenOverwriteSubpixelAndNoOpRs(PassLoweringMode mode,
                                                           Scene25Case kind) {
  ModeFixture f(mode);
  const auto rt = f.createRtTexture();
  // Chunk 1: pre-fill RT with bright magenta so any missed pixel (e.g. (0, 0))
  // immediately exposes a LoadActionDontCare mismatch vs Conservative Load.
  {
    Wire w1;
    emitBindTargets(w1, rt.surf, nullptr,
                    {{core::RS_CULL_MODE, 1u},
                     {core::RS_LIGHTING, 0u},
                     {core::RS_Z_ENABLE, 0u},
                     {core::RS_STENCIL_ENABLE, 0u},
                     {core::RS_ALPHABLEND_ENABLE, 0u},
                     {core::RS_ALPHA_TEST_ENABLE, 0u},
                     {core::RS_SRGB_WRITE_ENABLE, 0u}});
    emitClear(w1, 1u, 0xffff00ffu);
    emitDrawQuad(w1, 0, 0, 8, 8, 0.5f, 0xffff00ffu);
    f.submit(w1);
  }
  // Chunk 2: overwrite RT WITHOUT Clear, using a POSITIONT 2-triangle quad.
  // Exact origin (eps = 0.0f) covers Metal (0.5, 0.5) .. (W+0.5, H+0.5);
  // positive insets (1e-5f, 0.05f) fail closed under exact rational coverage.
  {
    const float eps = (kind == Scene25Case::NegativeInsetBeyondSubpixel)    ? 0.05f
                      : (kind == Scene25Case::NegativeInsetSubpixelXrayEps) ? 1.0e-5f
                                                                            : 0.0f;
    const float w = static_cast<float>(kSize);
    const float h = static_cast<float>(kSize);
    const std::uint32_t solidGreen = 0x8020c040u;
    const std::array<Vertex, 6> verts{{
        {eps, h + eps, 0.5f, 1.0f, solidGreen},
        {eps, eps, 0.5f, 1.0f, solidGreen},
        {w + eps, h + eps, 0.5f, 1.0f, solidGreen},
        {w + eps, eps, 0.5f, 1.0f, solidGreen},
        {w + eps, h + eps, 0.5f, 1.0f, solidGreen},
        {eps, eps, 0.5f, 1.0f, solidGreen},
    }};
    std::vector<D9CCommandChunkWireRenderState> rs = {
        // D3D9 TWOSIDEDSTENCILMODE is active only under D3DCULL_NONE (R-VERIF-33.1/33.3).
        {core::RS_CULL_MODE,
         (kind == Scene25Case::NegativeTwoSidedCcwStencil) ? 1u /* D3DCULL_NONE */ : 3u /* CCW */},
        {core::RS_FILL_MODE, 3u},  // D3DFILL_SOLID
        {core::RS_COLOR_WRITE_ENABLE, 0xfu},
        {core::RS_CLIP_PLANE_ENABLE, 0u},
        {core::RS_SCISSOR_TEST_ENABLE, 0u},
        {core::RS_LIGHTING, 0u},
        {core::RS_Z_ENABLE, 1u},
        {core::RS_Z_FUNC, 8u},  // D3DCMP_ALWAYS
        {core::RS_Z_WRITE_ENABLE, 0u},
        {core::RS_ALPHA_TEST_ENABLE, 1u},
        {core::RS_ALPHA_FUNC, 8u},  // D3DCMP_ALWAYS
        {core::RS_STENCIL_ENABLE, 1u},
        {core::RS_STENCIL_FUNC, 8u},  // D3DCMP_ALWAYS
        {core::RS_TWO_SIDED_STENCIL_MODE,
         (kind == Scene25Case::NegativeTwoSidedCcwStencil) ? 1u : 0u},
        {core::RS_STENCIL_CCW_FUNC,
         (kind == Scene25Case::NegativeTwoSidedCcwStencil) ? 3u /* EQUAL */ : 8u},
        {core::RS_ALPHABLEND_ENABLE, 1u},
        {core::RS_SRC_BLEND, 2u},   // ONE
        {core::RS_DEST_BLEND, 1u},  // ZERO
        {core::RS_BLEND_OP, 1u},    // ADD
        {core::RS_SEPARATE_ALPHA_BLEND_ENABLE,
         (kind == Scene25Case::NegativeSeparateAlphaBlend) ? 1u : 0u},
        {core::RS_SRC_BLEND_ALPHA,
         (kind == Scene25Case::NegativeSeparateAlphaBlend) ? 5u /* SRCALPHA */ : 2u},
        {core::RS_DEST_BLEND_ALPHA,
         (kind == Scene25Case::NegativeSeparateAlphaBlend) ? 6u /* INVSRCALPHA */ : 1u},
        {core::RS_BLEND_OP_ALPHA, 1u},
        {core::RS_SRGB_WRITE_ENABLE, 0u},
    };
    Wire w2;
    emitBindTargets(w2, rt.surf, nullptr, rs);
    D9CCommandChunkWireDrawHeader dh{};
    dh.primitiveType = 4u;  // D3DPT_TRIANGLELIST
    dh.primitiveCount = 2u;
    dh.stride = sizeof(Vertex);
    Section up = arraySection(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, verts);
    up.elementSize = 1;
    up.count = static_cast<unsigned>(up.bytes.size());
    w2.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, makeStatePayload(dh, {up}));
    emitStretchRect(w2, rt.surf, f.backbuffer);
    f.submit(w2);
  }
  return {f.readback(f.backbuffer), f.stats()};
}

// Scene 27: Boundary B — TBDR in-pass clear lowering and cross-Present lookahead.
enum class Scene27Case {
  MidPassZOnlyAfterCullScissor,
  MidPassSubViewportColorDsSrgb,
  MidPassClearUnderOcclusion,
  MidPassStencilClearUnwrittenGuard,
  CrossPresentLookaheadPendingClearOnly,
  FullOverwriteCloseAndCoalesceDsDiscard,
};

struct Scene27Output {
  SceneOutput scene;
  unsigned occlusionSamples = 0u;
};

Scene27Output runScene27InPassClearAndLookahead(PassLoweringMode mode, Scene27Case kind) {
  ModeFixture f(mode);
  D9CSurface* ds = f.createDs(kSize, kSize, 0u, 0u);
  unsigned occSamples = 0u;
  auto emitRs = [&](Wire& w, std::vector<D9CCommandChunkWireRenderState> rsList) {
    Section rsSec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
                  sizeof(D9CCommandChunkWireRenderState),
                  static_cast<unsigned>(rsList.size()),
                  {}};
    for (const auto& rs : rsList)
      append(rsSec.bytes, rs);
    w.record(D9C_COMMAND_RECORD_APPLY_STATE, makeStatePayload({}, {std::move(rsSec)}));
  };

  if (kind == Scene27Case::MidPassZOnlyAfterCullScissor) {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 3u},
                     {core::RS_Z_ENABLE, 1u},
                     {core::RS_Z_WRITE_ENABLE, 1u},
                     {core::RS_Z_FUNC, 2u /* LESS */},
                     {core::RS_SCISSOR_TEST_ENABLE, 1u},
                     {core::RS_STENCIL_ENABLE, 0u}});
    D9CRect halfSc{0, 0, static_cast<std::int32_t>(kSize / 2u), static_cast<std::int32_t>(kSize)};
    w.record(D9C_COMMAND_RECORD_APPLY_STATE,
             makeStatePayload({}, {section(D9C_COMMAND_CHUNK_SECTION_SCISSOR, halfSc)}));
    emitClear(w, 3u, 0xff102030u, 1.0f);
    // Near quad at z=0.2 in left half.
    emitDrawQuad(w, 0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0.2f, 0xffff2020u);
    // Mid-pass partial Z-only clear under full scissor; must stay in-pass in TBDR.
    D9CRect fullSc{0, 0, static_cast<std::int32_t>(kSize), static_cast<std::int32_t>(kSize)};
    D9CRect partialZRect{0, 0, static_cast<std::int32_t>(kSize - 4u),
                         static_cast<std::int32_t>(kSize)};
    w.record(D9C_COMMAND_RECORD_APPLY_STATE,
             makeStatePayload({}, {section(D9C_COMMAND_CHUNK_SECTION_SCISSOR, fullSc)}));
    emitClearRect(w, 2u, 0u, 1.0f, 0u, partialZRect);
    // Far quad at z=0.8 over right half (and would fail against z=0.2 if Z clear failed).
    emitDrawQuad(w, 0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0.8f, 0xff20e040u);
    f.submit(w);
    return {{f.readback(f.backbuffer), f.stats()}, 0u};
  }

  if (kind == Scene27Case::MidPassSubViewportColorDsSrgb) {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1u},
                     {core::RS_Z_ENABLE, 1u},
                     {core::RS_Z_WRITE_ENABLE, 1u},
                     {core::RS_Z_FUNC, 4u /* LESSEQUAL */},
                     {core::RS_SRGB_WRITE_ENABLE, 1u},
                     {core::RS_SCISSOR_TEST_ENABLE, 0u}});
    emitClear(w, 3u, 0xff304050u, 1.0f);
    emitDrawQuad(w, 0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0.3f, 0xff2040a0u);
    D9CViewport subVp{4, 4, 16, 16, 0.0f, 1.0f};
    w.record(D9C_COMMAND_RECORD_APPLY_STATE,
             makeStatePayload({}, {section(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, subVp)}));
    emitClear(w, 3u, 0xffc08040u, 0.9f);
    D9CViewport fullVp{0, 0, kSize, kSize, 0.0f, 1.0f};
    w.record(D9C_COMMAND_RECORD_APPLY_STATE,
             makeStatePayload({}, {section(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, fullVp)}));
    emitDrawQuad(w, 0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0.6f, 0xff10d020u);
    f.submit(w);
    return {{f.readback(f.backbuffer), f.stats()}, 0u};
  }

  if (kind == Scene27Case::MidPassClearUnderOcclusion) {
    D9CQuery* q = dxmt9c_device_create_query(f.device, 9u /* OCCLUSION */, nullptr, nullptr);
    check(q != nullptr, "scene27c occlusion query");
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1u},
                     {core::RS_Z_ENABLE, 1u},
                     {core::RS_Z_WRITE_ENABLE, 1u},
                     {core::RS_Z_FUNC, 4u /* LESSEQUAL */}});
    emitClear(w, 3u, 0xff000000u, 1.0f);
    std::vector<std::byte> qBegin;
    append(qBegin, D9CCommandChunkWireQueryIssue{w.handle(q->wireIdentity), 2u});
    w.record(D9C_COMMAND_RECORD_QUERY_ISSUE, qBegin);
    emitDrawQuad(w, 0, 0, 16, kSize, 0.2f, 0xffff0000u);
    emitClearRect(
        w, 2u, 0u, 1.0f, 0u,
        D9CRect{0, 0, static_cast<std::int32_t>(kSize), static_cast<std::int32_t>(kSize)});
    emitDrawQuad(w, 0, 0, 8, kSize, 0.7f, 0xff00ff00u);
    std::vector<std::byte> qEnd;
    append(qEnd, D9CCommandChunkWireQueryIssue{w.handle(q->wireIdentity), 1u});
    w.record(D9C_COMMAND_RECORD_QUERY_ISSUE, qEnd);
    f.submit(w);
    const auto hr = dxmt9c_query_get_data_wait_hint(q, &occSamples, sizeof(occSamples), 1u, nullptr,
                                                    nullptr, nullptr);
    dxmt9c_query_release(q);
    check(hr == 0, "scene27c occlusion query wait");
    return {{f.readback(f.backbuffer), f.stats()}, occSamples};
  }

  if (kind == Scene27Case::MidPassStencilClearUnwrittenGuard) {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1u},
                     {core::RS_Z_ENABLE, 1u},
                     {core::RS_Z_WRITE_ENABLE, 1u},
                     {core::RS_STENCIL_ENABLE, 0u}});
    emitClear(w, 3u, 0xff101010u, 1.0f, 0x00u);
    emitDrawQuad(w, 0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0.5f, 0xff404040u);
    emitClearRect(w, 4u, 0u, 1.0f, 0x5au, D9CRect{8, 8, 24, 24});
    emitRs(w, {{core::RS_STENCIL_ENABLE, 1u},
               {core::RS_STENCIL_FUNC, 3u /* EQUAL */},
               {core::RS_STENCIL_REF, 0x5au},
               {core::RS_STENCIL_MASK, 0xffu},
               {core::RS_Z_FUNC, 8u /* ALWAYS */}});
    emitDrawQuad(w, 0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0.5f, 0xff30e0ffu);
    f.submit(w);
    return {{f.readback(f.backbuffer), f.stats()}, 0u};
  }

  if (kind == Scene27Case::FullOverwriteCloseAndCoalesceDsDiscard) {
    Wire w;
    emitBindTargets(w, f.backbuffer, ds,
                    {{core::RS_CULL_MODE, 1u},
                     {core::RS_LIGHTING, 0u},
                     {core::RS_Z_ENABLE, 1u},
                     {core::RS_Z_WRITE_ENABLE, 1u},
                     {core::RS_Z_FUNC, 4u /* LESSEQUAL */},
                     {core::RS_STENCIL_ENABLE, 0u}});
    emitClear(w, 7u, 0xff102030u, 1.0f, 0u);
    emitDrawQuad(w, 0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0.5f, 0xffcc3322u);
    // Full overwrite of Color+Depth+Stencil hits CloseAndCoalesce and discards prior pass stores.
    emitClear(w, 7u, 0xff081018u, 1.0f, 0u);
    emitDrawQuad(w, 0, 0, static_cast<float>(kSize / 2u), static_cast<float>(kSize), 0.25f,
                 0xff22bb44u);
    f.submit(w);
    return {{f.readback(f.backbuffer), f.stats()}, 0u};
  }

  // Cross-chunk lookahead PendingClearOnly (headless ModeFixture has hwnd=0, so
  // Present is exercised in cross_chunk_render_graph_prop_spec.cpp; here we use
  // a back-to-back two-chunk queue ending in a depth-only PendingClear).
  const auto rt = f.createRtTexture();
  Wire w1;
  emitBindTargets(w1, rt.surf, ds,
                  {{core::RS_CULL_MODE, 1u},
                   {core::RS_Z_ENABLE, 1u},
                   {core::RS_Z_WRITE_ENABLE, 1u},
                   {core::RS_Z_FUNC, 4u}});
  emitClear(w1, 3u, 0xff203040u, 1.0f);
  emitDrawQuad(w1, 0, 0, 16, kSize, 0.25f, 0xffe06020u);
  emitStretchRect(w1, rt.surf, f.backbuffer);

  Wire w2;
  emitBindTargets(
      w2, rt.surf, ds,
      {{core::RS_CULL_MODE, 1u}, {core::RS_Z_ENABLE, 1u}, {core::RS_Z_WRITE_ENABLE, 1u}});
  emitClear(w2, 2u, 0u, 1.0f);
  f.commitChunk(w1);
  f.commitChunk(w2);
  f.drainAndFlush();
  return {{f.readback(f.backbuffer), f.stats()}, 0u};
}

enum class Scene26Case {
  PositiveFfpModulate,
  NegativeTexTransform,
  NegativeBumpEnvMap,
};

// Scene 26: FFP (`ps = nullptr`) 1-stage TBDR subpass fusion (positive) and
// fail-closed controls (TSS_TEXTURE_TRANSFORM_FLAGS != 0 and D3DTOP_BUMPENVMAP).
SceneOutput runScene26FfpSubpassFusion(PassLoweringMode mode, Scene26Case kind) {
  ModeFixture f(mode);
  const auto inter = f.createRtTexture();
  const std::vector<D9CCommandChunkWireRenderState> baseRs = {
      {core::RS_CULL_MODE, 1u},
      {core::RS_LIGHTING, 0u},
      {core::RS_Z_ENABLE, 0u},
      {core::RS_STENCIL_ENABLE, 0u},
      {core::RS_SRGB_WRITE_ENABLE, 0u},
      {core::RS_ALPHABLEND_ENABLE, 0u},
      {core::RS_POINT_SPRITE_ENABLE, 0u},
  };
  Wire w;
  // Pass 0 (Producer): clear inter RT dark blue, draw warm left half.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff2060c0u);
  emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xffe08040u);

  // Pass 1 (Consumer): FFP (`ps = nullptr`) sampling inter.tex on stage 0.
  emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                         {inter.tex, nullptr, nullptr, nullptr}, nullptr, 0x144u, baseRs);
  {
    const std::uint32_t colorOp0 =
        (kind == Scene26Case::NegativeBumpEnvMap) ? 22u /* D3DTOP_BUMPENVMAP */ : 4u /* MODULATE */;
    const std::uint32_t texXform0 =
        (kind == Scene26Case::NegativeTexTransform) ? 2u /* D3DTTFF_COUNT2 */ : 0u;
    const std::array<D9CDrawPacketTextureStageState, 8> tss{{
        {0u, core::TSS_COLOR_OP, colorOp0},
        {0u, core::TSS_COLOR_ARG1, 2u /* D3DTA_TEXTURE */},
        {0u, core::TSS_COLOR_ARG2, 0u /* D3DTA_DIFFUSE */},
        {0u, core::TSS_ALPHA_OP, 2u /* D3DTOP_SELECTARG1 */},
        {0u, core::TSS_ALPHA_ARG1, 2u /* D3DTA_TEXTURE */},
        {0u, core::TSS_TEXCOORD_INDEX, 0u},
        {0u, core::TSS_TEXTURE_TRANSFORM_FLAGS, texXform0},
        {1u, core::TSS_COLOR_OP, 1u /* D3DTOP_DISABLE */},
    }};
    w.record(
        D9C_COMMAND_RECORD_APPLY_STATE,
        makeStatePayload({}, {arraySection(D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE, tss)}));
  }
  emitClear(w, 1u, 0xff000000u);
  emitDrawQuadUv(w, 0.5f, 0xffc080ffu);

  // Overwrite inter unread in the same chunk so TBDR can prove inter is transient
  // and elide its intermediate store when fused.
  emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                         baseRs);
  emitClear(w, 1u, 0xff000000u);

  f.submit(w);
  return {f.readback(f.backbuffer), f.stats()};
}

int main() {
  setenv("DXMT9_METAL_OCCLUSION", "1", 1);
  const auto certifyMode = dxmt9::direct_wire::runtimeTbdrCertifyMode();
  if (certifyMode != dxmt9::direct_wire::RuntimeTbdrCertifyMode::Off) {
    dxmt9::direct_wire::resetRuntimeTbdrCertifyStatsForTest();
  }
  const auto crossCertifyMode = dxmt9::direct_wire::runtimeCrossCertifyMode();
  if (crossCertifyMode != dxmt9::direct_wire::RuntimeCrossCertifyMode::Off) {
    dxmt9::direct_wire::resetRuntimeCrossCertifyStatsForTest();
  }
  verifyResolver();

  {
    const auto cons = runScene1MemorylessAndDsElision(PassLoweringMode::Conservative);
    const auto tbdr = runScene1MemorylessAndDsElision(PassLoweringMode::Tbdr);
    checkExactParity("scene1-memoryless-ds-elision", cons, tbdr);
    check(tbdr.stats.memorylessSurfacesCreated > 0u,
          "TBDR created Memoryless discardable DS surface");
    check(tbdr.stats.openedPasses < cons.stats.openedPasses,
          "TBDR kept mid-pass DS clear inside open render pass");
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
  {
    const auto cons = runScene7SubpassFusion1To1(PassLoweringMode::Conservative);
    const auto tbdr = runScene7SubpassFusion1To1(PassLoweringMode::Tbdr);
    checkExactParity("scene7-subpass-fusion-1to1", cons, tbdr);
    check(tbdr.stats.fusedSubpasses == 1u, "TBDR fused 2-pass post-process into 1 Metal 4 pass");
    check(tbdr.stats.elidedSubpassStores == 1u, "TBDR elided transient intermediate RT DRAM store");
    check(tbdr.stats.openedPasses < cons.stats.openedPasses,
          "TBDR opened strictly fewer Metal 4 render passes than Conservative");
    // Verify non-trivial expected output at pixel (4, 4): inter=(0x80,0x40,0x20) + (0.25,0.125,0.375)
    const std::size_t off = (4 * kSize + 4) * 4;
    check(cons.pixels[off + 2] > 0xb0 && cons.pixels[off + 0] > 0x70,
          "scene7 output pixels reflect both producer color and consumer PS addition");
  }
  // Metal4VisibilityAccumulation. A local BEGIN blocks fusion. An inherited
  // scope must count both draws while preserving the fused encoder and store saving.
  for (const auto begin : {Scene7Query::Local, Scene7Query::Inherited}) {
    for (bool endInNextChunk : {false, true}) {
      const auto cons =
          runScene7SubpassFusion1To1(PassLoweringMode::Conservative, begin, endInNextChunk);
      const auto tbdr = runScene7SubpassFusion1To1(PassLoweringMode::Tbdr, begin, endInNextChunk);
      checkExactParity("scene7b-query-subpass-fusion", cons, tbdr);
      const auto expectedFusions = begin == Scene7Query::Inherited ? 1u : 0u;
      check(cons.stats.openedPasses == 3u && tbdr.stats.openedPasses == 3u - expectedFusions &&
                tbdr.stats.fusedSubpasses == expectedFusions &&
                tbdr.stats.elidedSubpassStores == expectedFusions,
            "scene7b occlusion scope and subpass fusion must coexist");
    }
  }
  {
    const auto cons = runScene8MultiSubpassDeferredChain(PassLoweringMode::Conservative);
    const auto tbdr = runScene8MultiSubpassDeferredChain(PassLoweringMode::Tbdr);
    checkExactParity("scene8-multi-subpass-deferred-chain", cons, tbdr);
    check(tbdr.stats.fusedSubpasses == 2u,
          "TBDR fused 3-stage deferred chain (GBuffer->Lighting->ToneMap) into 1 Metal 4 pass");
    check(tbdr.stats.elidedSubpassStores == 3u,
          "TBDR elided all 3 transient intermediate DRAM stores (albedo + normal + hdr)");
    check(tbdr.stats.openedPasses + 2u == cons.stats.openedPasses,
          "TBDR reduced 3 deferred render passes to 1");
    // Center pixel (16, 16): albedo=(0.5,0.25,0.75) * normal=(0.5,1.0,0.5) = (0.25,0.25,0.375)
    // + tone=(0.125,0.25,0.0625) = (0.375,0.5,0.4375) -> R~96, G~128, B~112
    const std::size_t centerOff = (16 * kSize + 16) * 4;
    check(cons.pixels[centerOff + 2] >= 90 && cons.pixels[centerOff + 2] <= 102 &&
              cons.pixels[centerOff + 1] >= 122 && cons.pixels[centerOff + 1] <= 134 &&
              cons.pixels[centerOff + 0] >= 106 && cons.pixels[centerOff + 0] <= 118,
          "scene8 multi-subpass deferred chain produced exact expected RGB output");
  }
  {
    const auto consA = runScene9SubpassFusionFailClosed(PassLoweringMode::Conservative, true);
    const auto tbdrA = runScene9SubpassFusionFailClosed(PassLoweringMode::Tbdr, true);
    checkExactParity("scene9a-subpass-fusion-fail-closed-offset-shader", consA, tbdrA);
    check(tbdrA.stats.fusedSubpasses == 0u, "TBDR failed closed on UV-offset shader");

    const auto consB = runScene9SubpassFusionFailClosed(PassLoweringMode::Conservative, false);
    const auto tbdrB = runScene9SubpassFusionFailClosed(PassLoweringMode::Tbdr, false);
    checkExactParity("scene9b-subpass-fusion-fail-closed-shifted-quad", consB, tbdrB);
    check(tbdrB.stats.fusedSubpasses == 0u, "TBDR failed closed on non-1:1 shifted quad UV");
  }
  {
    const auto cons = runScene10MsaaDiscardResolveStretchRect(PassLoweringMode::Conservative);
    const auto tbdr = runScene10MsaaDiscardResolveStretchRect(PassLoweringMode::Tbdr);
    checkExactParity("scene10-msaa-discard-resolve-stretch-rect", cons, tbdr);
    check(tbdr.stats.memorylessSurfacesCreated > 0u, "TBDR created Memoryless 4x MSAA RT");
    check(tbdr.stats.discardedColorStores > 0u,
          "TBDR used MTLStoreActionMultisampleResolve before StretchRect");
  }
  {
    const auto cons = runScene11HoistThenSubpassFusion(PassLoweringMode::Conservative);
    const auto tbdr = runScene11HoistThenSubpassFusion(PassLoweringMode::Tbdr);
    checkExactParity("scene11-hoist-then-subpass-fusion", cons, tbdr);
    check(tbdr.stats.hoistedShadowPasses > 0u, "TBDR hoisted interleaved shadow pass");
    check(tbdr.stats.fusedSubpasses == 1u,
          "TBDR fused Producer+Consumer immediately after hoisting shadow pass");
  }
  {
    const auto cons = runScene12IndexedSubpassFusion(PassLoweringMode::Conservative);
    const auto tbdr = runScene12IndexedSubpassFusion(PassLoweringMode::Tbdr);
    checkExactParity("scene12-indexed-subpass-fusion", cons, tbdr);
    check(tbdr.stats.fusedSubpasses == 1u,
          "TBDR fused DrawIndexedPrimitiveUP 1:1 fullscreen quad consumer");
    check(tbdr.stats.elidedSubpassStores == 1u,
          "TBDR elided intermediate RT store on indexed subpass fusion");
    check(tbdr.stats.openedPasses < cons.stats.openedPasses,
          "TBDR opened strictly fewer passes on indexed subpass fusion");
  }
  {
    const auto cons =
        runScene13MidChunkIslandAfterOpenPassAndStretchRect(PassLoweringMode::Conservative);
    const auto tbdr = runScene13MidChunkIslandAfterOpenPassAndStretchRect(PassLoweringMode::Tbdr);
    checkExactParity("scene13-mid-chunk-island-after-open-pass-and-stretchrect", cons, tbdr);
    check(tbdr.stats.fusedSubpasses == 1u,
          "TBDR fused mid-chunk pass-only island after preexisting open pass and StretchRect");
    check(tbdr.stats.elidedSubpassStores == 1u,
          "TBDR elided intermediate RT store inside mid-chunk pass-only island");
    check(tbdr.stats.openedPasses < cons.stats.openedPasses,
          "TBDR opened strictly fewer passes across multi-chunk open-pass + mid-chunk island");
  }
  {
    const auto cons = runScene14StoreKeepingSubpassFusionLiveInter(PassLoweringMode::Conservative);
    const auto tbdr = runScene14StoreKeepingSubpassFusionLiveInter(PassLoweringMode::Tbdr);
    checkExactParity("scene14-store-keeping-subpass-fusion-live-inter", cons, tbdr);
    check(tbdr.stats.fusedSubpasses == 1u,
          "TBDR fused live-intermediate producer+consumer via Store-Keeping Subpass Fusion");
    check(tbdr.stats.elidedSubpassStores == 0u,
          "TBDR kept MTLStoreActionStore on live intermediate RT");
    check(tbdr.stats.openedPasses < cons.stats.openedPasses,
          "TBDR opened strictly fewer passes on Store-Keeping Subpass Fusion");
  }
  {
    const auto cons = runScene15PingPongWarAliasFailClosed(PassLoweringMode::Conservative);
    const auto tbdr = runScene15PingPongWarAliasFailClosed(PassLoweringMode::Tbdr);
    checkExactParity("scene15-ping-pong-war-alias-fail-closed", cons, tbdr);
    check(tbdr.stats.fusedSubpasses == 0u,
          "TBDR failed closed on ping-pong WAR external-sample alias");
  }
  {
    const auto cons = runScene16PsMovTexldlAndVPosSubpassFusion(PassLoweringMode::Conservative);
    const auto tbdr = runScene16PsMovTexldlAndVPosSubpassFusion(PassLoweringMode::Tbdr);
    checkExactParity("scene16-ps-mov-texldl-and-vpos-subpass-fusion", cons, tbdr);
    check(tbdr.stats.fusedSubpasses == 2u,
          "TBDR fused 3-stage mov+texldl and 8-tri VPOS mad chain into 1 Metal 4 pass");
    check(tbdr.stats.elidedSubpassStores == 2u,
          "TBDR elided both transient intermediate stores in mov+texldl+VPOS chain");
    check(tbdr.stats.openedPasses + 2u == cons.stats.openedPasses,
          "TBDR reduced 3 render passes to 1 on mov+texldl+VPOS chain");
  }
  {
    const auto cons =
        runScene17SubpassFusionWithInStreamUploadCommit(PassLoweringMode::Conservative);
    const auto tbdr = runScene17SubpassFusionWithInStreamUploadCommit(PassLoweringMode::Tbdr);
    checkExactParity("scene17-subpass-fusion-with-instream-upload-commit", cons, tbdr);
    check(tbdr.stats.fusedSubpasses == 1u,
          "TBDR fused upload-free pass island despite leading/trailing in-stream UploadCommits");
    check(tbdr.stats.elidedSubpassStores == 1u,
          "TBDR elided intermediate RT store inside upload-free island");
    check(tbdr.stats.openedPasses < cons.stats.openedPasses,
          "TBDR opened strictly fewer passes with leading/trailing in-stream UploadCommits");
  }
  {
    const auto consPos = runScene18FullscreenOpaqueOverwrite(PassLoweringMode::Conservative,
                                                             Scene18Variant::OpaqueFullscreen);
    const auto tbdrPos = runScene18FullscreenOpaqueOverwrite(PassLoweringMode::Tbdr,
                                                             Scene18Variant::OpaqueFullscreen);
    checkExactParity("scene18a-fullscreen-opaque-overwrite-dontcare", consPos, tbdrPos);
    check(tbdrPos.stats.fullscreenOverwriteDontCareLoads >= 1u,
          "TBDR elided color load via MTLLoadActionDontCare on opaque fullscreen quad");
    check(consPos.stats.fullscreenOverwriteDontCareLoads == 0u,
          "Conservative kept MTLLoadActionLoad on opaque fullscreen quad");

    const auto consCullPos = runScene18FullscreenOpaqueOverwrite(
        PassLoweringMode::Conservative, Scene18Variant::CullCcwFrontFacing);
    const auto tbdrCullPos = runScene18FullscreenOpaqueOverwrite(
        PassLoweringMode::Tbdr, Scene18Variant::CullCcwFrontFacing);
    checkExactParity("scene18f-cull-ccw-front-facing-dontcare", consCullPos, tbdrCullPos);
    check(tbdrCullPos.stats.fullscreenOverwriteDontCareLoads >= 1u,
          "TBDR elided color load on front-facing CW quad under D3DCULL_CCW");

    const auto consDepthPos = runScene18FullscreenOpaqueOverwrite(
        PassLoweringMode::Conservative, Scene18Variant::DepthOverwriteAlphaBlended);
    const auto tbdrDepthPos = runScene18FullscreenOpaqueOverwrite(
        PassLoweringMode::Tbdr, Scene18Variant::DepthOverwriteAlphaBlended);
    checkExactParity("scene18h-fullscreen-depth-overwrite-dontcare", consDepthPos, tbdrDepthPos);
    check(tbdrDepthPos.stats.fullscreenOverwriteDontCareLoads >= 1u,
          "TBDR elided depth load via MTLLoadActionDontCare on fullscreen ZFUNC=ALWAYS overwrite");
    check(consDepthPos.stats.fullscreenOverwriteDontCareLoads == 0u,
          "Conservative kept MTLLoadActionLoad on fullscreen depth overwrite");

    const std::array<std::pair<Scene18Variant, const char*>, 7> failClosedCases = {{
        {Scene18Variant::AlphaBlendedFullscreen, "scene18b-fail-closed-alpha-blend"},
        {Scene18Variant::PartialQuad, "scene18c-fail-closed-partial-quad"},
        {Scene18Variant::ScissoredFullscreen, "scene18d-fail-closed-scissor"},
        {Scene18Variant::TexkillFullscreen, "scene18e-fail-closed-texkill"},
        {Scene18Variant::CullCcwBackFacing, "scene18g-fail-closed-cull-ccw-backfacing"},
        {Scene18Variant::SubpixelShortQuad, "scene18i-fail-closed-subpixel-short-quad"},
        {Scene18Variant::DepthZFuncLessFailClosed, "scene18j-fail-closed-depth-zfunc-less"},
    }};
    for (const auto& [v, name] : failClosedCases) {
      const auto c = runScene18FullscreenOpaqueOverwrite(PassLoweringMode::Conservative, v);
      const auto t = runScene18FullscreenOpaqueOverwrite(PassLoweringMode::Tbdr, v);
      checkExactParity(name, c, t);
      check(t.stats.fullscreenOverwriteDontCareLoads == 0u, name);
    }
  }
  {
    const auto consA = runScene19RuleHColorStrip(PassLoweringMode::Conservative, false, false);
    const auto tbdrA = runScene19RuleHColorStrip(PassLoweringMode::Tbdr, false, false);
    checkExactParity("scene19a-rule-h-color-strip-fragmentless", consA, tbdrA);
    check(tbdrA.stats.strippedColorAttachments >= 1u,
          "TBDR stripped unwritten color attachment on Z-prepass");

    const auto consB = runScene19RuleHColorStrip(PassLoweringMode::Conservative, true, false);
    const auto tbdrB = runScene19RuleHColorStrip(PassLoweringMode::Tbdr, true, false);
    checkExactParity("scene19b-rule-h-color-strip-alpha-test-fs", consB, tbdrB);
    check(tbdrB.stats.strippedColorAttachments >= 1u,
          "TBDR stripped unwritten color attachment with active alpha-test FS");

    const auto consC = runScene19RuleHColorStrip(PassLoweringMode::Conservative, false, true);
    const auto tbdrC = runScene19RuleHColorStrip(PassLoweringMode::Tbdr, false, true);
    checkExactParity("scene19c-rule-h-color-strip-larger-ds-area", consC, tbdrC);
    check(tbdrC.stats.strippedColorAttachments >= 1u,
          "TBDR stripped color attachment while preserving smaller-RT render area on larger DS");
  }
  {
    const auto cons = runScene20UnwrittenStencilDontCare(PassLoweringMode::Conservative);
    const auto tbdr = runScene20UnwrittenStencilDontCare(PassLoweringMode::Tbdr);
    checkExactParity("scene20-unwritten-stencil-dontcare", cons, tbdr);
    check(tbdr.stats.unwrittenStencilElided >= 1u,
          "TBDR elided unwritten stencil load+store before first stencil write");
  }
  {
    const auto cons = runScene21DeadDrawAndOcclusion(PassLoweringMode::Conservative);
    const auto tbdr = runScene21DeadDrawAndOcclusion(PassLoweringMode::Tbdr);
    checkExactParity("scene21-dead-draw-skip-and-occlusion", cons.scene, tbdr.scene);
    check(tbdr.scene.stats.deadDrawsSkipped >= 1u, "TBDR skipped dead no-write draw");
    check(cons.occSamples > 0u && tbdr.occSamples == cons.occSamples,
          "occlusion query sample count matches Conservative bit-for-bit");
  }
  {
    const auto consPos = runScene22DeadClearCulling(PassLoweringMode::Conservative, false);
    const auto tbdrPos = runScene22DeadClearCulling(PassLoweringMode::Tbdr, false);
    checkExactParity("scene22a-rule-i-overwritten-clear-culled", consPos, tbdrPos);
    check(tbdrPos.stats.deadClearPassesCulled >= 1u,
          "TBDR culled overwritten unread clear-only pass");
    check(tbdrPos.stats.openedPasses < consPos.stats.openedPasses,
          "TBDR opened strictly fewer passes after culling dead clear");

    const auto consNeg = runScene22DeadClearCulling(PassLoweringMode::Conservative, true);
    const auto tbdrNeg = runScene22DeadClearCulling(PassLoweringMode::Tbdr, true);
    checkExactParity("scene22b-rule-i-live-sampled-clear-preserved", consNeg, tbdrNeg);
    check(tbdrNeg.stats.deadClearPassesCulled == 0u, "TBDR preserved live sampled clear-only pass");
  }
  {
    const auto cons = runScene23FusedSubpassMultiDrawNonDirtyTex(PassLoweringMode::Conservative);
    const auto tbdr = runScene23FusedSubpassMultiDrawNonDirtyTex(PassLoweringMode::Tbdr);
    checkExactParity("scene23-fused-subpass-multidraw-nondirty-tex", cons, tbdr);
    check(tbdr.stats.fusedSubpasses == 1u,
          "TBDR fused 2-draw consumer subpass into 1 Metal 4 pass");
    check(tbdr.stats.elidedSubpassStores == 1u,
          "TBDR elided transient intermediate RT store on 2-draw consumer subpass");
    check(tbdr.stats.openedPasses < cons.stats.openedPasses,
          "TBDR opened strictly fewer passes on 2-draw consumer subpass");
    const std::size_t leftOff = (4 * kSize + 4) * 4;
    const std::size_t rightOff = (4 * kSize + (kSize - 4)) * 4;
    check(cons.pixels[rightOff + 0] > cons.pixels[leftOff + 0] ||
              cons.pixels[rightOff + 1] > cons.pixels[leftOff + 1] ||
              cons.pixels[rightOff + 2] != cons.pixels[leftOff + 2],
          "scene23 second additive draw in consumer subpass produced distinct right-half pixels");
  }

  {
    const auto consPos = runScene24UmaConstSubpassFusion(PassLoweringMode::Conservative, false);
    const auto tbdrPos = runScene24UmaConstSubpassFusion(PassLoweringMode::Tbdr, false);
    checkExactParity("scene24a-uma-const-subpass-fusion-positive", consPos, tbdrPos);
    check(tbdrPos.stats.fusedSubpasses == 1u,
          "TBDR fused 1:1 consumer subpass with live UMA flat PS constant bank");
    check(tbdrPos.stats.elidedSubpassStores == 1u,
          "TBDR elided intermediate RT store on UMA-const fused subpass");
    check(tbdrPos.stats.subpassBlockedUmaConstIslands == 0u,
          "TBDR did not block UMA-const island when UMA ring is bound");
    check(tbdrPos.stats.openedPasses < consPos.stats.openedPasses,
          "TBDR opened strictly fewer passes on UMA-const subpass fusion");

    const auto consNeg = runScene24UmaConstSubpassFusion(PassLoweringMode::Conservative, true);
    const auto tbdrNeg = runScene24UmaConstSubpassFusion(PassLoweringMode::Tbdr, true);
    checkExactParity("scene24b-uma-const-subpass-fusion-fail-closed-misaligned", consNeg, tbdrNeg);
    check(tbdrNeg.stats.fusedSubpasses == 0u,
          "TBDR failed closed when live UMA PS constant holds misaligned UV bias");
  }

  {
    const auto consA = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Conservative, Scene25Case::PositiveExactOriginAndNoOpRs);
    const auto tbdrA = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Tbdr, Scene25Case::PositiveExactOriginAndNoOpRs);
    checkExactParity("scene25a-fullscreen-overwrite-exact-origin-noop-rs", consA, tbdrA);
    check(tbdrA.stats.fullscreenOverwriteDontCareLoads >= 1u,
          "TBDR applied DontCare load on exact-origin POSITIONT quad with no-op RS");
    // Verify top-left pixel (0, 0) actually rasterized solidGreen (BGRA: 0x40, 0xc0, 0x20, 0x80),
    // NOT leftover magenta (0xff, 0x00, 0xff, 0xff)!
    check(consA.pixels[0] == 0x40 && consA.pixels[1] == 0xc0 && consA.pixels[2] == 0x20,
          "exact-origin POSITIONT quad covered pixel (0, 0)");

    const auto consB = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Conservative, Scene25Case::NegativeInsetBeyondSubpixel);
    const auto tbdrB = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Tbdr, Scene25Case::NegativeInsetBeyondSubpixel);
    checkExactParity("scene25b-fullscreen-overwrite-fail-closed-inset", consB, tbdrB);
    check(tbdrB.stats.fullscreenOverwriteDontCareLoads == 0u,
          "TBDR failed closed on 0.05px inset quad");
    check(consB.pixels[0] == 0xff && consB.pixels[1] == 0x00 && consB.pixels[2] == 0xff,
          "0.05px inset quad genuinely misses pixel (0, 0) and preserves magenta");

    const auto consC = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Conservative, Scene25Case::NegativeSeparateAlphaBlend);
    const auto tbdrC = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Tbdr, Scene25Case::NegativeSeparateAlphaBlend);
    checkExactParity("scene25c-fullscreen-overwrite-fail-closed-sep-alpha", consC, tbdrC);
    check(tbdrC.stats.fullscreenOverwriteDontCareLoads == 0u,
          "TBDR failed closed on non-identity separate alpha blend");

    const auto consD = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Conservative, Scene25Case::NegativeTwoSidedCcwStencil);
    const auto tbdrD = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Tbdr, Scene25Case::NegativeTwoSidedCcwStencil);
    checkExactParity("scene25d-fullscreen-overwrite-fail-closed-twosided-stencil", consD, tbdrD);
    check(tbdrD.stats.fullscreenOverwriteDontCareLoads == 0u,
          "TBDR failed closed on two-sided stencil with CCW != ALWAYS");

    const auto consE = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Conservative, Scene25Case::NegativeInsetSubpixelXrayEps);
    const auto tbdrE = runScene25FullscreenOverwriteSubpixelAndNoOpRs(
        PassLoweringMode::Tbdr, Scene25Case::NegativeInsetSubpixelXrayEps);
    checkExactParity("scene25e-fullscreen-overwrite-fail-closed-subpixel-eps", consE, tbdrE);
    check(tbdrE.stats.fullscreenOverwriteDontCareLoads == 0u,
          "TBDR failed closed on +1e-5 inset quad under exact rational coverage");
  }

  {
    const auto consPos = runScene26FfpSubpassFusion(PassLoweringMode::Conservative,
                                                    Scene26Case::PositiveFfpModulate);
    const auto tbdrPos =
        runScene26FfpSubpassFusion(PassLoweringMode::Tbdr, Scene26Case::PositiveFfpModulate);
    checkExactParity("scene26a-ffp-subpass-fusion-positive", consPos, tbdrPos);
    check(tbdrPos.stats.fusedSubpasses == 1u,
          "TBDR fused 1:1 FFP (ps=nullptr) consumer subpass into 1 Metal 4 pass");
    check(tbdrPos.stats.elidedSubpassStores == 1u,
          "TBDR elided intermediate RT store on FFP fused subpass");
    check(tbdrPos.stats.openedPasses < consPos.stats.openedPasses,
          "TBDR opened strictly fewer passes on FFP subpass fusion");
    const std::size_t leftOff = (4 * kSize + 4) * 4;
    const std::size_t rightOff = (4 * kSize + (kSize - 4)) * 4;
    check(consPos.pixels[leftOff + 0] != consPos.pixels[rightOff + 0] ||
              consPos.pixels[leftOff + 2] != consPos.pixels[rightOff + 2],
          "scene26a FFP fused subpass preserved distinct left/right modulated pixels");

    const auto consNegXform = runScene26FfpSubpassFusion(PassLoweringMode::Conservative,
                                                         Scene26Case::NegativeTexTransform);
    const auto tbdrNegXform =
        runScene26FfpSubpassFusion(PassLoweringMode::Tbdr, Scene26Case::NegativeTexTransform);
    checkExactParity("scene26b-ffp-subpass-fusion-fail-closed-tex-transform", consNegXform,
                     tbdrNegXform);
    check(tbdrNegXform.stats.fusedSubpasses == 0u,
          "TBDR failed closed on FFP TSS_TEXTURE_TRANSFORM_FLAGS != 0");

    const auto consNegBump =
        runScene26FfpSubpassFusion(PassLoweringMode::Conservative, Scene26Case::NegativeBumpEnvMap);
    const auto tbdrNegBump =
        runScene26FfpSubpassFusion(PassLoweringMode::Tbdr, Scene26Case::NegativeBumpEnvMap);
    checkExactParity("scene26c-ffp-subpass-fusion-fail-closed-bumpenvmap", consNegBump,
                     tbdrNegBump);
    check(tbdrNegBump.stats.fusedSubpasses == 0u, "TBDR failed closed on FFP D3DTOP_BUMPENVMAP");
  }

  {
    const auto consA = runScene27InPassClearAndLookahead(PassLoweringMode::Conservative,
                                                         Scene27Case::MidPassZOnlyAfterCullScissor);
    const auto tbdrA = runScene27InPassClearAndLookahead(PassLoweringMode::Tbdr,
                                                         Scene27Case::MidPassZOnlyAfterCullScissor);
    checkExactParity("scene27a-mid-pass-z-only-cull-scissor", consA.scene, tbdrA.scene);
    check(tbdrA.scene.stats.openedPasses < consA.scene.stats.openedPasses,
          "TBDR kept mid-pass Z-only clear inside the open render pass");

    const auto consB = runScene27InPassClearAndLookahead(
        PassLoweringMode::Conservative, Scene27Case::MidPassSubViewportColorDsSrgb);
    const auto tbdrB = runScene27InPassClearAndLookahead(
        PassLoweringMode::Tbdr, Scene27Case::MidPassSubViewportColorDsSrgb);
    checkExactParity("scene27b-mid-pass-subvp-color-ds-srgb", consB.scene, tbdrB.scene);

    const auto consC = runScene27InPassClearAndLookahead(PassLoweringMode::Conservative,
                                                         Scene27Case::MidPassClearUnderOcclusion);
    const auto tbdrC = runScene27InPassClearAndLookahead(PassLoweringMode::Tbdr,
                                                         Scene27Case::MidPassClearUnderOcclusion);
    checkExactParity("scene27c-mid-pass-clear-under-occlusion", consC.scene, tbdrC.scene);
    check(consC.occlusionSamples == tbdrC.occlusionSamples,
          "scene27c occlusion sample count matches Conservative bit-for-bit");

    const auto consD = runScene27InPassClearAndLookahead(
        PassLoweringMode::Conservative, Scene27Case::MidPassStencilClearUnwrittenGuard);
    const auto tbdrD = runScene27InPassClearAndLookahead(
        PassLoweringMode::Tbdr, Scene27Case::MidPassStencilClearUnwrittenGuard);
    checkExactParity("scene27d-mid-pass-stencil-clear-unwritten-guard", consD.scene, tbdrD.scene);

    const auto consE = runScene27InPassClearAndLookahead(
        PassLoweringMode::Conservative, Scene27Case::CrossPresentLookaheadPendingClearOnly);
    const auto tbdrE = runScene27InPassClearAndLookahead(
        PassLoweringMode::Tbdr, Scene27Case::CrossPresentLookaheadPendingClearOnly);
    checkExactParity("scene27e-cross-present-lookahead-pending-clear-only", consE.scene,
                     tbdrE.scene);

    const auto consF = runScene27InPassClearAndLookahead(
        PassLoweringMode::Conservative, Scene27Case::FullOverwriteCloseAndCoalesceDsDiscard);
    const auto tbdrF = runScene27InPassClearAndLookahead(
        PassLoweringMode::Tbdr, Scene27Case::FullOverwriteCloseAndCoalesceDsDiscard);
    checkExactParity("scene27f-full-overwrite-close-and-coalesce-ds-discard", consF.scene,
                     tbdrF.scene);
    check(tbdrF.scene.stats.discardedDepthStores > 0u,
          "scene27f TBDR discarded overwritten depth store on CloseAndCoalesce");
    check(tbdrF.scene.stats.discardedColorStores > 0u,
          "scene27f TBDR discarded overwritten color store on CloseAndCoalesce");
  }

  // Scene 28: ColMajorMat4 VS + FLOAT2 position + o1.zw written before o1.xy.
  //   28a: Fullscreen overwrite kills prior non-cleared RT0 store via ChunkPassDag FO edge.
  //   28b: 1:1 subpass fusion with ColMajorMat4 + FLOAT2 + +0.5/H Y half-pixel bias.
  {
    struct Pos2Uv {
      float x, y;
      float u, v;
    };
    auto makeVs3ColMajorMat4ZwBeforeXy = []() -> std::vector<std::uint32_t> {
      auto dcl = [](std::uint32_t usage, std::uint32_t idx) {
        return 0x80000000u | (usage & 0xfu) | ((idx & 0xfu) << 16);
      };
      auto dst = [](std::uint32_t type, std::uint32_t idx, std::uint32_t mask = 0xfu) {
        return 0x80000000u | ((type & 0x7u) << 28) | (((type >> 3) & 0x3u) << 11) |
               ((mask & 0xfu) << 16) | (idx & 0x7ffu);
      };
      auto src = [](std::uint32_t type, std::uint32_t idx, std::uint32_t swiz = 0xe4u) {
        return 0x80000000u | ((type & 0x7u) << 28) | (((type >> 3) & 0x3u) << 11) |
               ((swiz & 0xffu) << 16) | (idx & 0x7ffu);
      };
      return {
          0xFFFE0300u,                                         // vs_3_0
          0x0200001Fu,        dcl(0u, 0u),       dst(1u, 0u),  // dcl_position v0
          0x0200001Fu,        dcl(5u, 0u),       dst(1u, 1u),  // dcl_texcoord v1
          0x0200001Fu,        dcl(0u, 0u),       dst(6u, 0u),  // dcl_position o0
          0x0200001Fu,        dcl(5u, 0u),       dst(6u, 1u),  // dcl_texcoord o1
          0x03000005u,        dst(0u, 0u),       src(2u, 1u),
          src(1u, 0u, 0x55u),  // mul r0, c1, v0.y
          0x04000004u,        dst(0u, 0u),       src(2u, 0u),
          src(1u, 0u, 0x00u), src(0u, 0u),  // mad r0, c0, v0.x, r0
          0x04000004u,        dst(0u, 0u),       src(2u, 2u),
          src(1u, 0u, 0xAAu), src(0u, 0u),  // mad r0, c2, v0.z, r0
          0x04000004u,        dst(6u, 0u),       src(2u, 3u),
          src(1u, 0u, 0xFFu), src(0u, 0u),                            // mad o0, c3, v0.w, r0
          0x02000001u,        dst(6u, 1u, 0xcu), src(2u, 4u, 0x44u),  // mov o1.zw, c4.xyxy
          0x02000001u,        dst(6u, 1u, 0x3u), src(1u, 1u, 0xe4u),  // mov o1.xy, v1.xyzw
          0x0000FFFFu,                                                // end
      };
    };
    const std::vector<D9CVertexElement> pos2UvDecl = {
        {0u, 0u, 1u /* FLOAT2 */, 0u, 0u /* POSITION */, 0u},
        {0u, 8u, 1u /* FLOAT2 */, 0u, 5u /* TEXCOORD */, 0u},
        {0xffu, 0u, 17u /* UNUSED */, 0u, 0u, 0u},
    };
    const float du = 0.5f / static_cast<float>(kSize);
    const float dv = 0.5f / static_cast<float>(kSize);
    const std::array<Pos2Uv, 3> fsTri = {{
        {0.0f, 0.0f, 0.0f + du, 0.0f + dv},
        {2.0f, 0.0f, 2.0f + du, 0.0f + dv},
        {0.0f, 2.0f, 0.0f + du, 2.0f + dv},
    }};
    auto emitBindProgVs = [&](Wire& w, std::array<D9CSurface*, 4> rts,
                              std::array<D9CTexture*, 4> texs, D9CShader* vs, D9CShader* ps,
                              D9CVertexDecl* decl,
                              std::vector<D9CCommandChunkWireRenderState> rsList) {
      std::vector<Section> sections;
      std::array<D9CCommandChunkWireRenderTargetBinding, 4> rtB{};
      for (unsigned s = 0u; s < 4u; ++s) {
        rtB[s] = {s, 1u, rts[s] ? w.handle(rts[s]->wireIdentity) : kNull, 0u};
      }
      sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, rtB));
      sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
                                 D9CCommandChunkWireDepthStencilBinding{1u, kNull}));
      sections.push_back(
          section(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, D9CViewport{0, 0, kSize, kSize, 0.0f, 1.0f}));
      std::array<D9CCommandChunkWireTextureBinding, 4> texB{};
      for (unsigned s = 0u; s < 4u; ++s) {
        texB[s] = {s, 1u, texs[s] ? w.handle(texs[s]->wireIdentity) : kNull, 0u};
      }
      sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_TEXTURE, texB));
      const unsigned vsIdx = vs ? w.handle(vs->wireIdentity) : kNull;
      const unsigned psIdx = ps ? w.handle(ps->wireIdentity) : kNull;
      sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_SHADER,
                                      std::array<D9CCommandChunkWireShaderBinding, 2>{
                                          {{0u, 1u, vsIdx, 0u}, {1u, 1u, psIdx, 0u}}}));
      const unsigned declIdx = decl ? w.handle(decl->wireIdentity) : kNull;
      sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
                                 D9CCommandChunkWireVertexInput{
                                     1u, D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION, 0u, declIdx}));
      if (!rsList.empty()) {
        Section rsSec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
                      sizeof(D9CCommandChunkWireRenderState),
                      static_cast<unsigned>(rsList.size()),
                      {}};
        for (const auto& rs : rsList)
          append(rsSec.bytes, rs);
        sections.push_back(std::move(rsSec));
      }
      w.record(D9C_COMMAND_RECORD_APPLY_STATE, makeStatePayload({}, std::move(sections)));
    };
    const std::vector<D9CCommandChunkWireRenderState> baseRs = {
        {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
        {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
    };
    auto emitMat4 = [&](Wire& w) {
      emitSetVsConstF(w, 0u, {2.0f, 0.0f, 0.0f, 0.0f});
      emitSetVsConstF(w, 1u, {0.0f, -2.0f, 0.0f, 0.0f});
      emitSetVsConstF(w, 2u, {0.0f, 0.0f, 1.0f, 0.0f});
      emitSetVsConstF(w, 3u, {-1.0f, 1.0f, 0.5f, 1.0f});
      emitSetVsConstF(w, 4u, {0.25f, 0.75f, 0.0f, 0.0f});
    };
    auto emitFsTri = [&](Wire& w) {
      D9CCommandChunkWireDrawHeader h{};
      h.primitiveType = 4u;
      h.primitiveCount = 1u;
      h.stride = sizeof(Pos2Uv);
      Section up = arraySection(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, fsTri);
      up.elementSize = 1;
      up.count = static_cast<unsigned>(up.bytes.size());
      w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, makeStatePayload(h, {up}));
    };

    auto run28a = [&](PassLoweringMode mode) -> SceneOutput {
      ModeFixture f(mode);
      D9CSurface* scratch = f.createRt();
      D9CSurface* scratch2 = f.createRt();
      D9CShader* vs = f.createVertexShader(makeVs3ColMajorMat4ZwBeforeXy());
      D9CShader* psSolid = f.createPixelShader(makePs3SolidColor(0.1f, 0.8f, 0.3f, 1.0f));
      D9CVertexDecl* decl = f.createVertexDecl(pos2UvDecl);
      Wire w;
      emitMat4(w);
      // Pass 0: write half-width red to backbuffer (not fullscreen).
      emitBindTargets(w, f.backbuffer, nullptr, baseRs);
      emitDrawQuad(w, 0, 0, kSize / 2, kSize, 0.5f, 0xffff2222u);
      // Pass 1: write half-width blue to scratch, followed by a non-pass
      // StretchRect(scratch -> scratch2) island boundary that does not touch
      // backbuffer liveness so clustering keeps Pass 0 and Pass 2 separate.
      emitBindTargets(w, scratch, nullptr, baseRs);
      emitDrawQuad(w, 0, 0, kSize / 2, kSize, 0.5f, 0xff2222ffu);
      emitStretchRect(w, scratch, scratch2);
      // Pass 2: NO Clear! Fullscreen ColMajorMat4 FLOAT2 overwrite on backbuffer.
      emitBindProgVs(w, {f.backbuffer, nullptr, nullptr, nullptr}, {}, vs, psSolid, decl, baseRs);
      emitFsTri(w);
      f.submit(w);
      return {f.readback(f.backbuffer), f.stats()};
    };
    const auto cons28a = run28a(PassLoweringMode::Conservative);
    const auto tbdr28a = run28a(PassLoweringMode::Tbdr);
    checkExactParity("scene28a-colmajor-mat4-full-overwrite-kill", cons28a, tbdr28a);
    check(tbdr28a.pixels[1] > 180u && tbdr28a.pixels[2] < 40u,
          "scene28a expected green BGRA pixel output from ColMajorMat4 fullscreen draw");
    check(tbdr28a.stats.fullscreenOverwriteDontCareLoads == 1u,
          "scene28a TBDR expected fullscreenOverwriteDontCareLoads == 1");
    check(tbdr28a.stats.discardedColorStores == 1u,
          "scene28a TBDR expected prior RT0 store discarded by ChunkPassDag FO kill edge");

    auto run28b = [&](PassLoweringMode mode) -> SceneOutput {
      ModeFixture f(mode);
      const auto inter = f.createRtTexture();
      D9CShader* vs = f.createVertexShader(makeVs3ColMajorMat4ZwBeforeXy());
      D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.25f, 0.0625f));
      D9CVertexDecl* decl = f.createVertexDecl(pos2UvDecl);
      Wire w;
      emitMat4(w);
      // Pass 0 (Producer): draw distinct left/right halves into inter.
      emitBindTargets(w, inter.surf, nullptr, baseRs);
      emitClear(w, 1u, 0xff102050u);
      emitDrawQuad(w, 0, 0, kSize / 2, kSize, 0.5f, 0xffcc2211u);
      // Pass 1 (Consumer): 1:1 subpass fusion using ColMajorMat4 + FLOAT2 + o1.zw before o1.xy.
      emitBindProgVs(w, {f.backbuffer, nullptr, nullptr, nullptr},
                     {inter.tex, nullptr, nullptr, nullptr}, vs, psPost, decl, baseRs);
      emitClear(w, 1u, 0xff000000u);
      emitFsTri(w);
      // Trailing clear proves inter is dead after Pass 1.
      emitBindTargets(w, inter.surf, nullptr, baseRs);
      emitClear(w, 1u, 0xff000000u);
      f.submit(w);
      return {f.readback(f.backbuffer), f.stats()};
    };
    const auto cons28b = run28b(PassLoweringMode::Conservative);
    const auto tbdr28b = run28b(PassLoweringMode::Tbdr);
    checkExactParity("scene28b-colmajor-mat4-subpass-fusion", cons28b, tbdr28b);
    const std::size_t leftOff28 = (4 * kSize + 4) * 4;
    const std::size_t rightOff28 = (4 * kSize + (kSize - 4)) * 4;
    check(cons28b.pixels[leftOff28 + 0] != cons28b.pixels[rightOff28 + 0] ||
              cons28b.pixels[leftOff28 + 2] != cons28b.pixels[rightOff28 + 2],
          "scene28b preserved distinct left/right pixels");
    check(tbdr28b.stats.fusedSubpasses == 1u, "scene28b TBDR fused 1:1 ColMajorMat4 subpass");
    check(tbdr28b.stats.elidedSubpassStores == 1u,
          "scene28b TBDR elided intermediate RT store on ColMajorMat4 subpass fusion");
  }

  // Scene 29: Shared `UMA_UP` in-order subpass fusion (Track 1).
  //   Positive: Pass 0 & Pass 1 vertices live in sharedConstRing (`UMA_UP`);
  //   TBDR fuses subpasses in producer order (hoist disabled), elides inter store,
  //   matches Conservative bit-exactly, and retires `gpuCompletedCursor` past both slices.
  //   Negative: Misaligned UVs in `UMA_UP` fail closed (`fusedSubpasses == 0`).
  {
    auto runScene29 = [&](PassLoweringMode mode, bool misalignedUmaUp) -> SceneOutput {
      ModeFixture f(mode);
      check(f.device->sharedConstRing && f.device->sharedConstRing->data &&
                f.device->sharedConstRing->header && f.device->sharedConstRing->capacity >= 8192u,
            "scene29 requires active UMA constant ring");
      const auto& ring = f.device->sharedConstRing;
      const auto inter = f.createRtTexture();
      D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.25f, 0.0625f));
      const std::vector<D9CCommandChunkWireRenderState> baseRs = {
          {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
          {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
      };

      const auto p0Verts =
          quadVertices(0.0f, 0.0f, 16.0f, static_cast<float>(kSize), 0.5f, 0xff804020u);
      const auto p1Verts =
          fullscreen1To1QuadVertices(0.5f, 0xffffffffu, misalignedUmaUp ? 0.25f : 0.0f);
      const std::uint32_t p0Bytes = static_cast<std::uint32_t>(p0Verts.size() * sizeof(Vertex));
      const std::uint32_t p1Bytes = static_cast<std::uint32_t>(p1Verts.size() * sizeof(VertexUv));
      const auto p0Layout = d3d9::umaUpLayout(p0Bytes, 0u);
      const auto p1Layout = d3d9::umaUpLayout(p1Bytes, 0u);
      check(p0Layout.span > 0u && p1Layout.span > 0u, "scene29 UMA_UP layouts valid");

      const std::uint64_t p0Cursor = 0u;
      const std::uint64_t p1Cursor = p0Cursor + p0Layout.span;
      const std::uint64_t endCursor = p1Cursor + p1Layout.span;
      std::memset(ring->data, 0, static_cast<std::size_t>(endCursor));
      std::memcpy(ring->data + p0Cursor, p0Verts.data(), p0Bytes);
      std::memcpy(ring->data + p1Cursor, p1Verts.data(), p1Bytes);
      __atomic_store_n(&ring->header->gpuCompletedCursor, 0ull, __ATOMIC_RELEASE);
      __atomic_store_n(&ring->header->producerCursor, endCursor, __ATOMIC_RELEASE);

      Wire w;
      emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitClear(w, 1u, 0xff204060u);
      {
        D9CCommandChunkWireDrawHeader h{};
        h.primitiveType = 4u;
        h.primitiveCount = 2u;
        h.stride = sizeof(Vertex);
        const D9CCommandChunkWireUmaUp up{p0Cursor, p0Bytes, 0u};
        w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
                 makeStatePayload(h, {section(D9C_COMMAND_CHUNK_SECTION_UMA_UP, up)}));
      }

      emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                             {inter.tex, nullptr, nullptr, nullptr}, psPost, 0x144u, baseRs);
      emitClear(w, 1u, 0xff000000u);
      {
        D9CCommandChunkWireDrawHeader h{};
        h.primitiveType = 4u;
        h.primitiveCount = 2u;
        h.stride = sizeof(VertexUv);
        const D9CCommandChunkWireUmaUp up{p1Cursor, p1Bytes, 0u};
        w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
                 makeStatePayload(h, {section(D9C_COMMAND_CHUNK_SECTION_UMA_UP, up)}));
      }

      // Trailing clear proves `inter` is dead after Pass 1.
      emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitClear(w, 1u, 0xff000000u);

      f.submit(w);
      auto pixels = f.readback(f.backbuffer);
      auto stats = f.stats();
      const std::uint64_t retired =
          __atomic_load_n(&ring->header->gpuCompletedCursor, __ATOMIC_ACQUIRE);
      check(retired >= endCursor, "scene29 gpuCompletedCursor retired past both UMA_UP slices");
      return {std::move(pixels), stats};
    };

    const auto consPos = runScene29(PassLoweringMode::Conservative, false);
    const auto tbdrPos = runScene29(PassLoweringMode::Tbdr, false);
    checkExactParity("scene29-uma-up-subpass-fusion-aligned", consPos, tbdrPos);
    check(consPos.stats.fusedSubpasses == 0u, "scene29 aligned Conservative must not fuse");
    check(tbdrPos.stats.fusedSubpasses == 1u, "scene29 aligned TBDR must fuse UMA_UP subpass");
    check(tbdrPos.stats.elidedSubpassStores == 1u,
          "scene29 aligned TBDR must elide intermediate RT store");
    check(tbdrPos.stats.hoistedShadowPasses == 0u,
          "scene29 aligned TBDR must keep UMA_UP island strictly in-order");

    const auto consNeg = runScene29(PassLoweringMode::Conservative, true);
    const auto tbdrNeg = runScene29(PassLoweringMode::Tbdr, true);
    checkExactParity("scene29-uma-up-subpass-fusion-misaligned", consNeg, tbdrNeg);
    check(tbdrNeg.stats.fusedSubpasses == 0u,
          "scene29 misaligned UMA_UP must fail closed without fusing");
  }

  // Scene 30: Pure-buffer in-stream `UploadCommit` across in-order subpass fusion (Track 2).
  //   - InterPassDiscardAligned: pre-populated misaligned VB replaced by aligned DISCARD in gap.
  //   - InterPassDiscardMisaligned: pre-populated aligned VB replaced by misaligned DISCARD in gap.
  //   - InPassNoOverwriteCopyAligned: non-discard partial copy placed inside Pass 1 after Clear.
  {
    enum class Scene30Variant : std::uint8_t {
      InterPassDiscardAligned = 0,
      InterPassDiscardMisaligned = 1,
      InPassNoOverwriteCopyAligned = 2,
    };
    auto runScene30 = [&](PassLoweringMode mode, Scene30Variant variant) -> SceneOutput {
      ModeFixture f(mode);
      check(f.device->sharedUploadRing != nullptr && f.device->sharedUploadRing->data != nullptr &&
                f.device->sharedUploadRing->header != nullptr,
            "scene30 requires active sharedUploadRing");
      constexpr std::uint32_t kSlotBytes = 256u;
      D9CBuffer* dynVb = dxmt9c_device_create_vertex_buffer_shared(
          f.device, kSlotBytes * 2u, 0x208u, 0u, 0u, nullptr, nullptr);
      check(dynVb != nullptr, "scene30 dynamic VB created");

      const auto inter = f.createRtTexture();
      D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.25f, 0.0625f));
      const std::vector<D9CCommandChunkWireRenderState> baseRs = {
          {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
          {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
      };

      const auto alignedVerts = fullscreen1To1QuadVertices(0.5f, 0xffffffffu, 0.0f);
      const auto misalignedVerts = fullscreen1To1QuadVertices(0.5f, 0xffffffffu, 0.25f);
      const std::uint32_t p1Bytes = static_cast<std::uint32_t>(sizeof(alignedVerts));
      check(p1Bytes <= kSlotBytes, "scene30 vertex payload fits slot");

      // Pre-populate dynVb backing opposite to the pending upload so stale reads fail loudly.
      const auto& initVerts =
          (variant == Scene30Variant::InterPassDiscardMisaligned) ? alignedVerts : misalignedVerts;
      const auto& uploadVerts =
          (variant == Scene30Variant::InterPassDiscardMisaligned) ? misalignedVerts : alignedVerts;
      std::memcpy(f.device->sharedUploadRing->data + 0u, initVerts.data(), p1Bytes);
      std::memcpy(f.device->sharedUploadRing->data + kSlotBytes, uploadVerts.data(), p1Bytes);
      f.device->sharedUploadRing->consumerTracker.reset();
      __atomic_store_n(&f.device->sharedUploadRing->header->consumerCursor, 0u, __ATOMIC_RELEASE);

      auto emitBufUploadCommit = [&](Wire& w, std::uint32_t dstOff, std::uint32_t ringSrcOff,
                                     std::uint32_t flags, std::uint64_t newProdCursor) {
        struct UploadPayload {
          D9CCommandRecordCommitSharedUploadRanges hdr{};
          D9CBufferRangeUpload range{};
        };
        UploadPayload p{};
        p.hdr.rangeCount = 1u;
        p.hdr.reserved0 = 0u;
        p.hdr.newProducerCursor = newProdCursor;
        p.range.objectId = dynVb->wireIdentity.objectId;
        p.range.generation = dynVb->wireIdentity.generation;
        p.range.dstOffset = dstOff;
        p.range.srcOffset = ringSrcOff;
        p.range.size = p1Bytes;
        p.range.flags = flags;
        std::vector<std::byte> bytes(sizeof(p));
        std::memcpy(bytes.data(), &p, sizeof(p));
        w.record(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, bytes);
      };

      const std::uint32_t initDstOff =
          (variant == Scene30Variant::InPassNoOverwriteCopyAligned) ? kSlotBytes : 0u;
      // Commit initial state in a separate chunk so snapshots/backing hold the opposite UVs.
      {
        Wire wInit;
        emitBufUploadCommit(wInit, initDstOff, 0u, D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD,
                            kSlotBytes);
        f.submit(wInit);
      }

      const std::uint32_t drawDstOff =
          (variant == Scene30Variant::InPassNoOverwriteCopyAligned) ? kSlotBytes : 0u;
      const std::uint32_t uploadFlags = (variant == Scene30Variant::InPassNoOverwriteCopyAligned)
                                            ? D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE
                                            : D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD;
      const std::uint64_t endCursor = kSlotBytes * 2u;

      Wire w;
      // Pass 0 (Producer): draw left half into `inter`.
      emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitClear(w, 1u, 0xff204060u);
      emitDrawQuad(w, 0, 0, 16, kSize, 0.5f, 0xff804020u);

      if (variant != Scene30Variant::InPassNoOverwriteCopyAligned) {
        // Gap pure-buffer DISCARD upload between Pass 0 and Pass 1.
        emitBufUploadCommit(w, drawDstOff, kSlotBytes, uploadFlags, endCursor);
      }

      // Pass 1 (Consumer): bind `dynVb` stream 0 and sample `inter`.
      {
        std::vector<Section> sections;
        const unsigned rtIdx = w.handle(f.backbuffer->wireIdentity);
        sections.push_back(arraySection(
            D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
            std::array<D9CCommandChunkWireRenderTargetBinding, 4>{{{0u, 1u, rtIdx, 0u},
                                                                   {1u, 1u, kNull, 0u},
                                                                   {2u, 1u, kNull, 0u},
                                                                   {3u, 1u, kNull, 0u}}}));
        sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
                                   D9CCommandChunkWireDepthStencilBinding{1u, kNull}));
        sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_VIEWPORT,
                                   D9CViewport{0, 0, kSize, kSize, 0.0f, 1.0f}));
        const unsigned texIdx = w.handle(inter.tex->wireIdentity);
        sections.push_back(
            arraySection(D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                         std::array<D9CCommandChunkWireTextureBinding, 4>{{{0u, 1u, texIdx, 0u},
                                                                           {1u, 1u, kNull, 0u},
                                                                           {2u, 1u, kNull, 0u},
                                                                           {3u, 1u, kNull, 0u}}}));
        const unsigned vbIdx = w.handle(dynVb->wireIdentity);
        sections.push_back(section(
            D9C_COMMAND_CHUNK_SECTION_STREAM,
            D9CCommandChunkWireStreamBinding{0u, 1u, vbIdx, drawDstOff, sizeof(VertexUv), 1u, 0u}));
        const unsigned psIdx = w.handle(psPost->wireIdentity);
        sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_SHADER,
                                        std::array<D9CCommandChunkWireShaderBinding, 2>{
                                            {{0u, 1u, kNull, 0u}, {1u, 1u, psIdx, 0u}}}));
        sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
                                   D9CCommandChunkWireVertexInput{1u, 0u, 0x144u, kNull}));
        Section rsSec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
                      sizeof(D9CCommandChunkWireRenderState),
                      static_cast<unsigned>(baseRs.size()),
                      {}};
        for (const auto& rs : baseRs)
          append(rsSec.bytes, rs);
        sections.push_back(std::move(rsSec));
        w.record(D9C_COMMAND_RECORD_APPLY_STATE, makeStatePayload({}, std::move(sections)));
      }
      emitClear(w, 1u, 0xff000000u);
      if (variant == Scene30Variant::InPassNoOverwriteCopyAligned) {
        // Pure-buffer non-discard copy INSIDE Pass 1's segment after Clear.
        emitBufUploadCommit(w, drawDstOff, kSlotBytes, uploadFlags, endCursor);
      }
      {
        D9CCommandChunkWireDrawHeader h{};
        h.primitiveType = 4u;
        h.startVertex = 0u;
        h.primitiveCount = 2u;
        w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeStatePayload(h, {}));
      }

      // Trailing clear proves `inter` is dead after Pass 1.
      emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitClear(w, 1u, 0xff000000u);

      f.submit(w);
      auto pixels = f.readback(f.backbuffer);
      auto stats = f.stats();
      const std::uint64_t retired =
          __atomic_load_n(&f.device->sharedUploadRing->header->consumerCursor, __ATOMIC_ACQUIRE);
      check(retired == endCursor,
            "scene30 sharedUploadRing consumerCursor advanced past all UploadCommits");
      dxmt9c_buffer_release(dynVb);
      return {std::move(pixels), stats};
    };

    const auto consDiscOk =
        runScene30(PassLoweringMode::Conservative, Scene30Variant::InterPassDiscardAligned);
    const auto tbdrDiscOk =
        runScene30(PassLoweringMode::Tbdr, Scene30Variant::InterPassDiscardAligned);
    checkExactParity("scene30a-interpass-discard-aligned", consDiscOk, tbdrDiscOk);
    check(tbdrDiscOk.stats.fusedSubpasses == 1u,
          "scene30a TBDR must fuse across inter-pass DISCARD buffer upload");
    check(tbdrDiscOk.stats.elidedSubpassStores == 1u,
          "scene30a TBDR must elide intermediate RT store");
    check(tbdrDiscOk.stats.hoistedShadowPasses == 0u,
          "scene30a TBDR must keep upload-bridged island strictly in-order");

    const auto consDiscBad =
        runScene30(PassLoweringMode::Conservative, Scene30Variant::InterPassDiscardMisaligned);
    const auto tbdrDiscBad =
        runScene30(PassLoweringMode::Tbdr, Scene30Variant::InterPassDiscardMisaligned);
    checkExactParity("scene30b-interpass-discard-misaligned", consDiscBad, tbdrDiscBad);
    check(tbdrDiscBad.stats.fusedSubpasses == 0u,
          "scene30b TBDR must fail closed on pending misaligned DISCARD upload");

    const auto consNoOv =
        runScene30(PassLoweringMode::Conservative, Scene30Variant::InPassNoOverwriteCopyAligned);
    const auto tbdrNoOv =
        runScene30(PassLoweringMode::Tbdr, Scene30Variant::InPassNoOverwriteCopyAligned);
    checkExactParity("scene30c-inpass-nooverwrite-copy-aligned", consNoOv, tbdrNoOv);
    check(tbdrNoOv.stats.fusedSubpasses == 1u,
          "scene30c TBDR must fuse across in-pass pure-buffer copy after Clear");
    check(tbdrNoOv.stats.elidedSubpassStores == 1u,
          "scene30c TBDR must elide intermediate RT store");
    check(tbdrNoOv.stats.hoistedShadowPasses == 0u,
          "scene30c TBDR must keep in-pass upload island strictly in-order");
  }

  // Scene 31: FXC `float4(v0.xyz, 1.0)` MAD position idiom (Track 3).
  //   31a: DirectNdcW1 (`def c0 [1,0,0,0]; mad o0, v0.xyzx, c0.xxxy, c0.yyyx`) with FLOAT4 w=99.
  //   31b: RowMajorMat4W1 (`mad r0, v0.xyzx, c4.xxxy, c4.yyyx; dp4 o0.{x,y,z,w}, r0, c{0..3}`)
  //        with FLOAT4 w=99, verifying 1:1 subpass fusion + fullscreen overwrite load-DontCare.
  {
    struct Pos4Uv {
      float x, y, z, w;
      float u, v;
    };
    const std::vector<D9CVertexElement> pos4UvDecl = {
        {0u, 0u, 3u /* FLOAT4 */, 0u, 0u /* POSITION */, 0u},
        {0u, 16u, 1u /* FLOAT2 */, 0u, 5u /* TEXCOORD */, 0u},
        {0xffu, 0u, 17u /* UNUSED */, 0u, 0u, 0u},
    };
    auto dcl = [](std::uint32_t usage, std::uint32_t idx) {
      return 0x80000000u | (usage & 0xfu) | ((idx & 0xfu) << 16);
    };
    auto dst = [](std::uint32_t type, std::uint32_t idx, std::uint32_t mask = 0xfu) {
      return 0x80000000u | ((type & 0x7u) << 28) | (((type >> 3) & 0x3u) << 11) |
             ((mask & 0xfu) << 16) | (idx & 0x7ffu);
    };
    auto src = [](std::uint32_t type, std::uint32_t idx, std::uint32_t swiz = 0xe4u) {
      return 0x80000000u | ((type & 0x7u) << 28) | (((type >> 3) & 0x3u) << 11) |
             ((swiz & 0xffu) << 16) | (idx & 0x7ffu);
    };
    auto makeVs3DirectNdcW1 = [&]() -> std::vector<std::uint32_t> {
      return {
          0xFFFE0300u,  // vs_3_0
          0x05000051u,
          dst(2u, 0u),
          0x3f800000u,
          0u,
          0u,
          0u,  // def c0, 1, 0, 0, 0
          0x0200001Fu,
          dcl(0u, 0u),
          dst(1u, 0u),  // dcl_position v0
          0x0200001Fu,
          dcl(5u, 0u),
          dst(1u, 1u),  // dcl_texcoord v1
          0x0200001Fu,
          dcl(0u, 0u),
          dst(6u, 0u),  // dcl_position o0
          0x0200001Fu,
          dcl(5u, 0u),
          dst(6u, 1u),  // dcl_texcoord o1
          0x04000004u,
          dst(6u, 0u),
          src(1u, 0u, 0x24u),  // mad o0, v0.xyzx,
          src(2u, 0u, 0x40u),
          src(2u, 0u, 0x15u),  //     c0.xxxy, c0.yyyx
          0x02000001u,
          dst(6u, 1u, 0x3u),
          src(1u, 1u, 0xe4u),  // mov o1.xy, v1
          0x0000FFFFu,
      };
    };
    auto makeVs3RowMajorMat4W1 = [&]() -> std::vector<std::uint32_t> {
      return {
          0xFFFE0300u,  // vs_3_0
          0x05000051u,
          dst(2u, 4u),
          0x3f800000u,
          0u,
          0u,
          0u,  // def c4, 1, 0, 0, 0
          0x0200001Fu,
          dcl(0u, 0u),
          dst(1u, 0u),  // dcl_position v0
          0x0200001Fu,
          dcl(5u, 0u),
          dst(1u, 1u),  // dcl_texcoord v1
          0x0200001Fu,
          dcl(0u, 0u),
          dst(6u, 0u),  // dcl_position o0
          0x0200001Fu,
          dcl(5u, 0u),
          dst(6u, 1u),  // dcl_texcoord o1
          0x04000004u,
          dst(0u, 0u),
          src(1u, 0u, 0x24u),  // mad r0, v0.xyzx,
          src(2u, 4u, 0x40u),
          src(2u, 4u, 0x15u),  //     c4.xxxy, c4.yyyx
          0x03000009u,
          dst(6u, 0u, 0x1u),
          src(0u, 0u),
          src(2u, 0u),  // dp4 o0.x, r0, c0
          0x03000009u,
          dst(6u, 0u, 0x2u),
          src(0u, 0u),
          src(2u, 1u),  // dp4 o0.y, r0, c1
          0x03000009u,
          dst(6u, 0u, 0x4u),
          src(0u, 0u),
          src(2u, 2u),  // dp4 o0.z, r0, c2
          0x03000009u,
          dst(6u, 0u, 0x8u),
          src(0u, 0u),
          src(2u, 3u),  // dp4 o0.w, r0, c3
          0x02000001u,
          dst(6u, 1u, 0x3u),
          src(1u, 1u, 0xe4u),  // mov o1.xy, v1
          0x0000FFFFu,
      };
    };
    const float du = 0.5f / static_cast<float>(kSize);
    const float dv = 0.5f / static_cast<float>(kSize);
    const std::array<Pos4Uv, 3> ndcW99Tri = {{
        {-1.0f, 1.0f, 0.5f, 99.0f, 0.0f + du, 0.0f + dv},
        {3.0f, 1.0f, 0.5f, 99.0f, 2.0f + du, 0.0f + dv},
        {-1.0f, -3.0f, 0.5f, 99.0f, 0.0f + du, 2.0f + dv},
    }};
    const std::array<Pos4Uv, 3> matW99Tri = {{
        {0.0f, 0.0f, 0.0f, 99.0f, 0.0f + du, 0.0f + dv},
        {2.0f, 0.0f, 0.0f, 99.0f, 2.0f + du, 0.0f + dv},
        {0.0f, 2.0f, 0.0f, 99.0f, 0.0f + du, 2.0f + dv},
    }};
    const std::vector<D9CCommandChunkWireRenderState> baseRs = {
        {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
        {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
    };
    auto emitBindProgVs = [&](Wire& w, std::array<D9CSurface*, 4> rts,
                              std::array<D9CTexture*, 4> texs, D9CShader* vs, D9CShader* ps,
                              D9CVertexDecl* decl) {
      std::vector<Section> sections;
      std::array<D9CCommandChunkWireRenderTargetBinding, 4> rtB{};
      for (unsigned s = 0u; s < 4u; ++s) {
        rtB[s] = {s, 1u, rts[s] ? w.handle(rts[s]->wireIdentity) : kNull, 0u};
      }
      sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, rtB));
      sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
                                 D9CCommandChunkWireDepthStencilBinding{1u, kNull}));
      sections.push_back(
          section(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, D9CViewport{0, 0, kSize, kSize, 0.0f, 1.0f}));
      std::array<D9CCommandChunkWireTextureBinding, 4> texB{};
      for (unsigned s = 0u; s < 4u; ++s) {
        texB[s] = {s, 1u, texs[s] ? w.handle(texs[s]->wireIdentity) : kNull, 0u};
      }
      sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_TEXTURE, texB));
      const unsigned vsIdx = vs ? w.handle(vs->wireIdentity) : kNull;
      const unsigned psIdx = ps ? w.handle(ps->wireIdentity) : kNull;
      sections.push_back(arraySection(D9C_COMMAND_CHUNK_SECTION_SHADER,
                                      std::array<D9CCommandChunkWireShaderBinding, 2>{
                                          {{0u, 1u, vsIdx, 0u}, {1u, 1u, psIdx, 0u}}}));
      const unsigned declIdx = decl ? w.handle(decl->wireIdentity) : kNull;
      sections.push_back(section(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
                                 D9CCommandChunkWireVertexInput{
                                     1u, D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION, 0u, declIdx}));
      Section rsSec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
                    sizeof(D9CCommandChunkWireRenderState),
                    static_cast<unsigned>(baseRs.size()),
                    {}};
      for (const auto& rs : baseRs)
        append(rsSec.bytes, rs);
      sections.push_back(std::move(rsSec));
      w.record(D9C_COMMAND_RECORD_APPLY_STATE, makeStatePayload({}, std::move(sections)));
    };
    auto emitTri = [&](Wire& w, const std::array<Pos4Uv, 3>& tri) {
      D9CCommandChunkWireDrawHeader h{};
      h.primitiveType = 4u;
      h.primitiveCount = 1u;
      h.stride = sizeof(Pos4Uv);
      Section up = arraySection(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, tri);
      up.elementSize = 1;
      up.count = static_cast<unsigned>(up.bytes.size());
      w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, makeStatePayload(h, {up}));
    };

    auto run31 = [&](PassLoweringMode mode, bool useRowMat) -> SceneOutput {
      ModeFixture f(mode);
      const auto inter = f.createRtTexture();
      D9CShader* vs =
          f.createVertexShader(useRowMat ? makeVs3RowMajorMat4W1() : makeVs3DirectNdcW1());
      D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.25f, 0.0625f));
      D9CVertexDecl* decl = f.createVertexDecl(pos4UvDecl);
      Wire w;
      if (useRowMat) {
        emitSetVsConstF(w, 0u, {2.0f, 0.0f, 0.0f, -1.0f});
        emitSetVsConstF(w, 1u, {0.0f, -2.0f, 0.0f, 1.0f});
        emitSetVsConstF(w, 2u, {0.0f, 0.0f, 1.0f, 0.5f});
        emitSetVsConstF(w, 3u, {0.0f, 0.0f, 0.0f, 1.0f});
      }
      emitBindTargets(w, inter.surf, nullptr, baseRs);
      emitClear(w, 1u, 0xff102050u);
      emitDrawQuad(w, 0, 0, kSize / 2, kSize, 0.5f, 0xffcc2211u);
      emitBindProgVs(w, {f.backbuffer, nullptr, nullptr, nullptr},
                     {inter.tex, nullptr, nullptr, nullptr}, vs, psPost, decl);
      if (!useRowMat) {
        emitClear(w, 1u, 0xff000000u);
      }
      emitTri(w, useRowMat ? matW99Tri : ndcW99Tri);
      emitBindTargets(w, inter.surf, nullptr, baseRs);
      emitClear(w, 1u, 0xff000000u);
      f.submit(w);
      return {f.readback(f.backbuffer), f.stats()};
    };

    const auto cons31a = run31(PassLoweringMode::Conservative, false);
    const auto tbdr31a = run31(PassLoweringMode::Tbdr, false);
    checkExactParity("scene31a-direct-ndc-w1-subpass-fusion", cons31a, tbdr31a);
    check(tbdr31a.stats.fusedSubpasses == 1u, "scene31a TBDR fused DirectNdcW1 subpass");
    check(tbdr31a.stats.elidedSubpassStores == 1u, "scene31a TBDR elided intermediate RT store");

    const auto cons31b = run31(PassLoweringMode::Conservative, true);
    const auto tbdr31b = run31(PassLoweringMode::Tbdr, true);
    checkExactParity("scene31b-row-mat4-w1-fusion-and-load-elision", cons31b, tbdr31b);
    check(tbdr31b.stats.fusedSubpasses == 1u, "scene31b TBDR fused RowMajorMat4W1 subpass");
    check(tbdr31b.stats.elidedSubpassStores == 1u, "scene31b TBDR elided intermediate RT store");
    check(tbdr31b.stats.fullscreenOverwriteDontCareLoads == 1u,
          "scene31b TBDR expected fullscreenOverwriteDontCareLoads == 1 on un-cleared backbuffer");
  }

  // Scene 32 (F-BACK-46.12): Interleaved independent Color RT clustering (A1, B1, A2, B2, A3, B3).
  // TBDR clusters same-target passes into [A1+A2+A3, B1+B2+B3, Composite] (3 passes vs 7).
  {
    auto run32 = [&](PassLoweringMode mode) -> SceneOutput {
      ModeFixture f(mode);
      const auto rtA = f.createRtTexture();
      const auto rtB = f.createRtTexture();
      D9CShader* psComp = f.createPixelShader(makePs3DualSampleMul());
      const std::vector<D9CCommandChunkWireRenderState> baseRs = {
          {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
          {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
      };
      // Chunk 1: pre-clear rtA and rtB so Chunk 2 has zero pending clears on A1..B3.
      {
        Wire init;
        emitBindFusedPassState(init, {rtA.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                               0x44u, baseRs);
        emitClear(init, 1u, 0xff406080u);
        emitBindFusedPassState(init, {rtB.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                               0x44u, baseRs);
        emitClear(init, 1u, 0xff305070u);
        f.submit(init);
      }
      // Chunk 2: alternating independent Color RT writes (no trailing consumer
      // in the same chunk so fusionEdge does not hold B3 out of clustering).
      Wire w;
      emitBindFusedPassState(w, {rtA.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitDrawQuad(w, 0, 0, 10, kSize, 0.5f, 0xffe04020u);
      emitBindFusedPassState(w, {rtB.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitDrawQuad(w, 0, 0, 10, kSize, 0.5f, 0xff40e080u);

      emitBindFusedPassState(w, {rtA.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitDrawQuad(w, 10, 0, 21, kSize, 0.5f, 0xff20c0e0u);
      emitBindFusedPassState(w, {rtB.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitDrawQuad(w, 10, 0, 21, kSize, 0.5f, 0xffe0a040u);

      emitBindFusedPassState(w, {rtA.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitDrawQuad(w, 21, 0, kSize, kSize, 0.5f, 0xff8040f0u);
      emitBindFusedPassState(w, {rtB.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitDrawQuad(w, 21, 0, kSize, kSize, 0.5f, 0xffc0e030u);
      f.submit(w);

      // Chunk 3: composite both clustered render targets into backbuffer.
      Wire comp;
      emitBindFusedPassState(comp, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                             {rtA.tex, rtB.tex, nullptr, nullptr}, psComp, 0x144u, baseRs);
      emitClear(comp, 1u, 0xff000000u);
      emitDrawQuadUv(comp, 0.5f, 0xffffffffu);
      f.submit(comp);
      return {f.readback(f.backbuffer), f.stats()};
    };
    const auto cons32 = run32(PassLoweringMode::Conservative);
    const auto tbdr32 = run32(PassLoweringMode::Tbdr);
    checkExactParity("scene32-interleaved-color-rt-clustering", cons32, tbdr32);
    check(cons32.stats.reorderedPasses == 0u, "scene32 conservative reorderedPasses == 0");
    check(tbdr32.stats.reorderedPasses > 0u, "scene32 TBDR reordered alternating Color RT passes");
    check(tbdr32.stats.coalescedSplitPasses >= 4u,
          "scene32 TBDR coalesced >=4 split Color RT passes");
    check(tbdr32.stats.openedPasses + 4u <= cons32.stats.openedPasses,
          "scene32 TBDR opened >=4 fewer Metal 4 render passes than Conservative");
    const std::size_t pxLeft = (8 * kSize + 4) * 4;
    const std::size_t pxRight = (8 * kSize + 26) * 4;
    check(cons32.pixels[pxLeft + 0] != cons32.pixels[pxRight + 0] ||
              cons32.pixels[pxLeft + 1] != cons32.pixels[pxRight + 1] ||
              cons32.pixels[pxLeft + 2] != cons32.pixels[pxRight + 2],
          "scene32 composite produced distinct pixels across clustered thirds");
  }

  // Scene 33 (F-BACK-46.12): Coalesced group hint union safety under inverted tail.
  // A1 (MRT0+MRT1+DS, COLORWRITEENABLE1=0, stencil KEEP/readonly) interleaved with
  // independent B1 (rtB, no DS), then A2 (MRT0+MRT1+DS, COLORWRITEENABLE1=0xf, stencil REPLACE=7).
  // Reorders to [A1, A2, B1, Read] so A1+A2 coalesce WITH hasInvertedTail=true; group hints MUST
  // union colorWrittenMask (0x3) and writesStencil (true) and preserve DS stencil for Read.
  {
    auto run33 = [&](PassLoweringMode mode) -> SceneOutput {
      ModeFixture f(mode);
      const auto mrt0 = f.createRtTexture();
      const auto mrt1 = f.createRtTexture();
      const auto rtB = f.createRtTexture();
      D9CSurface* ds = f.createDs(kSize, kSize, 0u, /*discard=*/0u);
      D9CShader* psGBuf = f.createPixelShader(makePs3MrtGBufferWriter());
      const std::vector<D9CCommandChunkWireRenderState> baseRs = {
          {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
          {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
      };
      // Chunk 1: pre-clear MRT0, MRT1, rtB, and DS (stencil = 1).
      {
        Wire init;
        emitBindFusedPassState(init, {mrt0.surf, mrt1.surf, nullptr, nullptr}, ds, {}, nullptr,
                               0x44u, baseRs);
        emitClear(init, 7u, 0xff102030u, 1.0f, 1u);
        emitBindFusedPassState(init, {mrt1.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                               0x44u, baseRs);
        emitClear(init, 1u, 0xff104020u);
        emitBindFusedPassState(init, {rtB.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                               0x44u, baseRs);
        emitClear(init, 1u, 0xff050505u);
        f.submit(init);
      }
      // Chunk 2: A1, B1, A2, Read(stencil == 7).
      Wire w;
      emitBindFusedPassState(
          w, {mrt0.surf, mrt1.surf, nullptr, nullptr}, ds, {}, psGBuf, 0x44u,
          {{core::RS_CULL_MODE, 1u},
           {core::RS_LIGHTING, 0u},
           {core::RS_Z_ENABLE, 0u},
           {core::RS_Z_WRITE_ENABLE, 0u},
           {core::RS_COLOR_WRITE_ENABLE1, 0x0u},
           {core::RS_STENCIL_ENABLE, 1u},
           {core::RS_STENCIL_FUNC, 8u /* ALWAYS */},
           {core::RS_STENCIL_PASS, 1u /* KEEP */},
           {core::RS_STENCIL_FAIL, 1u /* KEEP */},
           {core::RS_STENCIL_ZFAIL, 1u /* KEEP */},
           {core::RS_STENCIL_WRITEMASK, 0x00u},
           {core::RS_SRGB_WRITE_ENABLE, 0u}});
      emitDrawQuad(w, 0, 0, kSize / 2, kSize, 0.5f, 0xffffffffu);

      emitBindFusedPassState(
          w, {rtB.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
          {{core::RS_CULL_MODE, 1u},
           {core::RS_LIGHTING, 0u},
           {core::RS_Z_ENABLE, 0u},
           {core::RS_COLOR_WRITE_ENABLE1, 0xfu},
           {core::RS_STENCIL_ENABLE, 0u},
           {core::RS_SRGB_WRITE_ENABLE, 0u}});
      emitDrawQuad(w, 0, 0, 20, kSize, 0.5f, 0xff33aaeeu);

      emitBindFusedPassState(
          w, {mrt0.surf, mrt1.surf, nullptr, nullptr}, ds, {}, psGBuf, 0x44u,
          {{core::RS_CULL_MODE, 1u},
           {core::RS_LIGHTING, 0u},
           {core::RS_Z_ENABLE, 0u},
           {core::RS_Z_WRITE_ENABLE, 0u},
           {core::RS_COLOR_WRITE_ENABLE1, 0xfu},
           {core::RS_STENCIL_ENABLE, 1u},
           {core::RS_STENCIL_FUNC, 8u /* ALWAYS */},
           {core::RS_STENCIL_PASS, 3u /* REPLACE */},
           {core::RS_STENCIL_FAIL, 1u /* KEEP */},
           {core::RS_STENCIL_ZFAIL, 1u /* KEEP */},
           {core::RS_STENCIL_REF, 7u},
           {core::RS_STENCIL_MASK, 0xffu},
           {core::RS_STENCIL_WRITEMASK, 0xffu},
           {core::RS_SRGB_WRITE_ENABLE, 0u}});
      emitDrawQuad(w, kSize / 2, 0, kSize, kSize, 0.5f, 0xffffffffu);

      emitBindFusedPassState(
          w, {f.backbuffer, nullptr, nullptr, nullptr}, ds, {}, nullptr, 0x44u,
          {{core::RS_CULL_MODE, 1u},
           {core::RS_LIGHTING, 0u},
           {core::RS_Z_ENABLE, 0u},
           {core::RS_Z_WRITE_ENABLE, 0u},
           {core::RS_STENCIL_ENABLE, 1u},
           {core::RS_STENCIL_FUNC, 3u /* EQUAL */},
           {core::RS_STENCIL_PASS, 1u /* KEEP */},
           {core::RS_STENCIL_FAIL, 1u /* KEEP */},
           {core::RS_STENCIL_ZFAIL, 1u /* KEEP */},
           {core::RS_STENCIL_REF, 7u},
           {core::RS_STENCIL_MASK, 0xffu},
           {core::RS_STENCIL_WRITEMASK, 0x00u},
           {core::RS_SRGB_WRITE_ENABLE, 0u}});
      emitClear(w, 1u, 0xff000000u);
      emitDrawQuad(w, 0, 0, kSize, kSize, 0.5f, 0xffffee22u);
      f.submit(w);

      // Concatenate MRT0, MRT1, rtB, and backbuffer so checkExactParity covers all 4 surfaces.
      const auto p0 = f.readback(mrt0.surf);
      const auto p1 = f.readback(mrt1.surf);
      const auto pB = f.readback(rtB.surf);
      const auto pBack = f.readback(f.backbuffer);
      std::vector<unsigned char> all;
      all.reserve(p0.size() + p1.size() + pB.size() + pBack.size());
      all.insert(all.end(), p0.begin(), p0.end());
      all.insert(all.end(), p1.begin(), p1.end());
      all.insert(all.end(), pB.begin(), pB.end());
      all.insert(all.end(), pBack.begin(), pBack.end());
      return {std::move(all), f.stats()};
    };
    const auto cons33 = run33(PassLoweringMode::Conservative);
    const auto tbdr33 = run33(PassLoweringMode::Tbdr);
    checkExactParity("scene33-coalesced-group-hint-safety", cons33, tbdr33);
    check(tbdr33.stats.reorderedPasses > 0u, "scene33 TBDR reordered A1/B1/A2");
    check(tbdr33.stats.coalescedSplitPasses >= 1u, "scene33 TBDR coalesced A1+A2");
    check(tbdr33.stats.openedPasses < cons33.stats.openedPasses,
          "scene33 TBDR opened fewer passes than Conservative");
    const std::size_t surfBytes = static_cast<std::size_t>(kSize) * kSize * 4u;
    const std::size_t mrt1Left = surfBytes + (8 * kSize + 4) * 4;
    const std::size_t mrt1Right = surfBytes + (8 * kSize + 24) * 4;
    check(tbdr33.pixels[mrt1Left + 1] != tbdr33.pixels[mrt1Right + 1],
          "scene33 MRT1 preserved mask on A1 and write on A2");
    const std::size_t backLeft = 3u * surfBytes + (8 * kSize + 4) * 4;
    const std::size_t backRight = 3u * surfBytes + (8 * kSize + 24) * 4;
    check(tbdr33.pixels[backLeft + 2] == 0x00u && tbdr33.pixels[backRight + 2] > 0xd0u,
          "scene33 preserved A2 stencil write for trailing stencil-EQUAL read pass");
  }

  // Scene 34 (F-BACK-46.12): General scheduler unlocks store-eliding subpass fusion.
  // Pass 0: Write(inter), Pass 1: Independent Color RT C, Pass 2: 1:1 Read(inter)->backbuffer,
  // Pass 3: trailing clear of inter. Move 3b advances Pass 0 -> [1, 0, 2, 3], avoiding an
  // inverted tail so Pass 0+2 fuse with store elision intact.
  {
    auto run34 = [&](PassLoweringMode mode) -> SceneOutput {
      ModeFixture f(mode);
      const auto inter = f.createRtTexture();
      const auto rtC = f.createRtTexture();
      D9CShader* psPost = f.createPixelShader(makePs3SampleAddConst(0.125f, 0.25f, 0.0625f));
      const std::vector<D9CCommandChunkWireRenderState> baseRs = {
          {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
          {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
      };
      Wire w;
      emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitClear(w, 1u, 0xff204060u);
      emitDrawQuad(w, 0, 0, kSize / 2, kSize, 0.5f, 0xff804020u);

      emitBindFusedPassState(w, {rtC.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr, 0x44u,
                             baseRs);
      emitClear(w, 1u, 0xff102030u);
      emitDrawQuad(w, 4, 4, 28, 28, 0.5f, 0xff44cc88u);

      emitBindFusedPassState(w, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                             {inter.tex, nullptr, nullptr, nullptr}, psPost, 0x144u, baseRs);
      emitClear(w, 1u, 0xff000000u);
      emitDrawQuadUv(w, 0.5f, 0xffffffffu);

      emitBindFusedPassState(w, {inter.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                             0x44u, baseRs);
      emitClear(w, 1u, 0xff000000u);

      f.submit(w);
      return {f.readback(f.backbuffer), f.stats()};
    };
    const auto cons34 = run34(PassLoweringMode::Conservative);
    const auto tbdr34 = run34(PassLoweringMode::Tbdr);
    checkExactParity("scene34-scheduler-unlocks-subpass-fusion", cons34, tbdr34);
    check(tbdr34.stats.reorderedPasses > 0u,
          "scene34 TBDR reordered producer past independent Color RT C");
    check(tbdr34.stats.fusedSubpasses == 1u, "scene34 TBDR fused unlocked Producer+Consumer");
    check(tbdr34.stats.elidedSubpassStores == 1u,
          "scene34 TBDR preserved store elision via Move 3b forward-advance");
  }

  // Scene 35 (F-BACK-46.12): Atomic single-CB Color RT clustering with live UMA_UP and
  // UMA_CONST_BANK slices under default MidChunkCommitPolicy::Off.
  {
    auto run35 = [&](PassLoweringMode mode) -> SceneOutput {
      ModeFixture f(mode);
      check(f.device->sharedConstRing && f.device->sharedConstRing->data &&
                f.device->sharedConstRing->header && f.device->sharedConstRing->capacity >= 8192u,
            "scene35 requires active UMA constant ring");
      const auto& ring = f.device->sharedConstRing;
      const auto rtA = f.createRtTexture();
      const auto rtB = f.createRtTexture();
      D9CShader* psConst = f.createPixelShader({
          0xFFFF0300u,
          d3dInst(1u /* MOV */, 2u),
          d3dDst(8u /* COLOROUT */, 0u),
          d3dSrc(2u /* CONST */, 0u),
          0x0000FFFFu,
      });
      D9CShader* psComp = f.createPixelShader(makePs3DualSampleMul());
      const std::vector<D9CCommandChunkWireRenderState> baseRs = {
          {core::RS_CULL_MODE, 1u},      {core::RS_LIGHTING, 0u},          {core::RS_Z_ENABLE, 0u},
          {core::RS_STENCIL_ENABLE, 0u}, {core::RS_SRGB_WRITE_ENABLE, 0u},
      };
      // Chunk 1: pre-clear rtA and rtB.
      {
        Wire init;
        emitBindFusedPassState(init, {rtA.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                               0x44u, baseRs);
        emitClear(init, 1u, 0xff203040u);
        emitBindFusedPassState(init, {rtB.surf, nullptr, nullptr, nullptr}, nullptr, {}, nullptr,
                               0x44u, baseRs);
        emitClear(init, 1u, 0xff304050u);
        f.submit(init);
      }

      const std::array<std::array<Vertex, 6>, 4> quads = {
          quadVertices(0.0f, 0.0f, 16.0f, static_cast<float>(kSize), 0.5f, 0xffffffffu),
          quadVertices(0.0f, 0.0f, 16.0f, static_cast<float>(kSize), 0.5f, 0xffffffffu),
          quadVertices(16.0f, 0.0f, static_cast<float>(kSize), static_cast<float>(kSize), 0.5f,
                       0xffffffffu),
          quadVertices(16.0f, 0.0f, static_cast<float>(kSize), static_cast<float>(kSize), 0.5f,
                       0xffffffffu),
      };
      const std::array<std::array<float, 4>, 4> colors = {{
          {0.9f, 0.3f, 0.2f, 1.0f},
          {0.4f, 0.9f, 0.5f, 1.0f},
          {0.2f, 0.7f, 0.95f, 1.0f},
          {0.95f, 0.8f, 0.25f, 1.0f},
      }};
      std::array<std::uint64_t, 4> upCursors{};
      std::array<std::uint64_t, 4> bankCursors{};
      const std::uint32_t quadBytes = static_cast<std::uint32_t>(quads[0].size() * sizeof(Vertex));
      const auto upLayout = d3d9::umaUpLayout(quadBytes, 0u);
      check(upLayout.span > 0u, "scene35 UMA_UP layout valid");
      std::uint64_t cursor = 0u;
      for (std::size_t i = 0u; i < 4u; ++i) {
        upCursors[i] = cursor;
        cursor += upLayout.span;
      }
      cursor = (cursor + 255ull) & ~255ull;
      constexpr std::uint64_t kPsFlatBankBytes = 224ull * 16ull;  // 3584 B (256-aligned)
      for (std::size_t i = 0u; i < 4u; ++i) {
        bankCursors[i] = cursor;
        cursor += kPsFlatBankBytes;
      }
      const std::uint64_t endCursor = cursor;
      check(endCursor <= ring->capacity, "scene35 UMA ring fits slices");
      std::memset(ring->data, 0, static_cast<std::size_t>(endCursor));
      for (std::size_t i = 0u; i < 4u; ++i) {
        std::memcpy(ring->data + upCursors[i], quads[i].data(), quadBytes);
        std::memcpy(ring->data + bankCursors[i], colors[i].data(), sizeof(colors[i]));
      }
      __atomic_store_n(&ring->header->gpuCompletedCursor, 0ull, __ATOMIC_RELEASE);
      __atomic_store_n(&ring->header->producerCursor, endCursor, __ATOMIC_RELEASE);

      Wire w;
      for (std::size_t i = 0u; i < 4u; ++i) {
        D9CSurface* rt = (i % 2u == 0u) ? rtA.surf : rtB.surf;
        emitBindFusedPassState(w, {rt, nullptr, nullptr, nullptr}, nullptr, {}, psConst, 0x44u,
                               baseRs);
        D9CCommandChunkWireDrawHeader h{};
        h.primitiveType = 4u;
        h.primitiveCount = 2u;
        h.stride = sizeof(Vertex);
        const D9CCommandChunkWireUmaUp up{upCursors[i], quadBytes, 0u};
        const std::array<D9CCommandChunkWireUmaConstBank, 1> umaBanks{
            {{bankCursors[i], 1u, 0xffffu, 224u, 0u}}};
        w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
                 makeStatePayload(h, {section(D9C_COMMAND_CHUNK_SECTION_UMA_UP, up),
                                      arraySection(D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK,
                                                   umaBanks)}));
      }
      f.submit(w);

      // Chunk 3: composite both clustered UMA render targets into backbuffer.
      Wire comp;
      emitBindFusedPassState(comp, {f.backbuffer, nullptr, nullptr, nullptr}, nullptr,
                             {rtA.tex, rtB.tex, nullptr, nullptr}, psComp, 0x144u, baseRs);
      emitClear(comp, 1u, 0xff000000u);
      emitDrawQuadUv(comp, 0.5f, 0xffffffffu);
      f.submit(comp);
      auto pixels = f.readback(f.backbuffer);
      auto stats = f.stats();
      const std::uint64_t retired =
          __atomic_load_n(&ring->header->gpuCompletedCursor, __ATOMIC_ACQUIRE);
      check(retired >= endCursor, "scene35 gpuCompletedCursor retired past UMA slices");
      return {std::move(pixels), stats};
    };
    const auto cons35 = run35(PassLoweringMode::Conservative);
    const auto tbdr35 = run35(PassLoweringMode::Tbdr);
    checkExactParity("scene35-atomic-cb-uma-color-clustering", cons35, tbdr35);
    check(tbdr35.stats.reorderedPasses > 0u,
          "scene35 TBDR reordered UMA Color RT passes under atomic single-CB policy");
    check(tbdr35.stats.coalescedSplitPasses >= 2u,
          "scene35 TBDR coalesced >=2 split UMA Color RT passes");
    check(tbdr35.stats.openedPasses < cons35.stats.openedPasses,
          "scene35 TBDR opened fewer render passes than Conservative");
  }

  if (crossCertifyMode != dxmt9::direct_wire::RuntimeCrossCertifyMode::Off) {
    const auto crossStats = dxmt9::direct_wire::runtimeCrossCertifyStats();
    check(
        crossStats.validated > 0u && crossStats.rejected == 0u && crossStats.validatorErrors == 0u,
        "DXMT9_CERTIFY_CROSS gate failed (expected >0 validated, 0 rejected, 0 errors)");
  }
  if (certifyMode != dxmt9::direct_wire::RuntimeTbdrCertifyMode::Off) {
    const auto stats = dxmt9::direct_wire::runtimeTbdrCertifyStats();
    check(stats.validated >= 26u && stats.rejected == 0u && stats.validatorErrors == 0u,
          "DXMT9_CERTIFY_TBDR gate failed (expected >=26 validated, 0 rejected, 0 errors)");
    if (crossCertifyMode != dxmt9::direct_wire::RuntimeCrossCertifyMode::Off) {
      const auto crossStats = dxmt9::direct_wire::runtimeCrossCertifyStats();
      std::printf("PASS: pass_lowering_differential_oracle_spec (26 Metal 4 GPU scenes + resolver, "
                  "certified=%llu cross_certified=%llu)\n",
                  static_cast<unsigned long long>(stats.validated),
                  static_cast<unsigned long long>(crossStats.validated));
    } else {
      std::printf("PASS: pass_lowering_differential_oracle_spec (26 Metal 4 GPU scenes + resolver, "
                  "certified=%llu)\n",
                  static_cast<unsigned long long>(stats.validated));
    }
  } else {
    std::printf(
        "PASS: pass_lowering_differential_oracle_spec (26 Metal 4 GPU scenes + resolver)\n");
  }
  return 0;
}
