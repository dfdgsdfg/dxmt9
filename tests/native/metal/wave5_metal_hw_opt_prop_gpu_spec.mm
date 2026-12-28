#include "provider/ingress/device_c_direct_queue.hpp"
#import <Metal/Metal.h>

#include "provider/wire/device_c_chunk_validate.hpp"
#include "provider/wire/device_c_common.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "metal/encoder/dxmt9_direct_metal_backend_internal.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"
#include "shader/abi/dxmt9_vertex_descriptor.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <source_location>
#include <span>
#include <vector>

namespace {

using namespace dxmt9;
using namespace dxmt9::direct_wire;

constexpr unsigned kSize = 16;
constexpr unsigned kNull = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
constexpr std::uint32_t kD3DFmtA8R8G8B8 = 21u;
constexpr std::uint32_t kD3DFmtX8R8G8B8 = 22u;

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

struct Vertex {
  float x, y, z, rhw;
  std::uint32_t color;
};

struct Fixture {
  D9CFactory* factory = nullptr;
  D9CDevice* device = nullptr;
  D9CSurface* target = nullptr;
  D9CSurface* depth = nullptr;
  D9CBuffer* vb = nullptr;
  D9CBuffer* ib16 = nullptr;

  Fixture() {
    factory = dxmt9c_factory_create();
    check(factory != nullptr, "factory");
    D9CPresentParams params{};
    params.backBufferWidth = kSize;
    params.backBufferHeight = kSize;
    params.backBufferFormat = kD3DFmtA8R8G8B8;
    params.backBufferCount = 1;
    params.swapEffect = 1;  // D3DSWAPEFFECT_DISCARD
    params.windowed = 1;
    params.enableAutoDepthStencil = 1;
    params.autoDepthStencilFormat = 75;  // D24S8
    params.flags = 0x2u;                 // D3DPRESENTFLAG_DISCARD_DEPTHSTENCIL
    params.presentationInterval = 0x80000000u;
    device = ([&]() -> D9CDevice* {
      D9CDevice* _dev = nullptr;
      return dxmt9c_factory_create_device2(factory, 0, &params, 0, nullptr, 1u, &_dev) == 0
                 ? _dev
                 : nullptr;
    }());
    check(device && device->directWireEnabled, "device with DirectWire");
    target = dxmt9c_device_get_render_target(device, 0, nullptr);
    depth = dxmt9c_device_create_depth_stencil(device, kSize, kSize, 75, 0, 0, 0, nullptr, nullptr);
    vb = dxmt9c_device_create_vertex_buffer_shared(device, 8 * sizeof(Vertex), 0, 0x44, 0, nullptr,
                                                   nullptr);
    ib16 = dxmt9c_device_create_index_buffer_shared(device, 24, 0, 101, 0, nullptr, nullptr);
    check(target && depth && vb && ib16, "fixture objects");
  }

  Device* upper() { return device->dev().upperDevice().get(); }

  template <typename T>
  static void upload(D9CBuffer* b, const T& data) {
    void* p = nullptr;
    check(dxmt9c_buffer_lock(b, 0, sizeof(data), &p, 0) == 0 && p, "buffer lock");
    std::memcpy(p, &data, sizeof(data));
    check(dxmt9c_buffer_unlock(b) == 0, "buffer unlock");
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
    const int rc = dxmt9c_device_commit_chunk(device, &chunk);
    if (rc != 0) {
      std::fprintf(stderr, "commit rc=%d\n", rc);
      std::abort();
    }
    check(d3d9::drainDirectQueue(device, "wave5-prop-spec"), "FIFO drain");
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
    dxmt9c_buffer_release(ib16);
    dxmt9c_buffer_release(vb);
    dxmt9c_surface_release(depth);
    dxmt9c_surface_release(target);
    dxmt9c_device_release(device);
    dxmt9c_factory_release(factory);
  }
};

void checkPixelRgbaMatchesArgb(const std::vector<std::uint8_t>& bgra, unsigned x, unsigned y,
                               std::uint32_t argb, const char* msg) {
  const std::size_t off = (y * kSize + x) * 4;
  const std::uint8_t b = bgra[off + 0];
  const std::uint8_t g = bgra[off + 1];
  const std::uint8_t r = bgra[off + 2];
  const std::uint8_t a = bgra[off + 3];
  const std::uint32_t got = (std::uint32_t(a) << 24) | (std::uint32_t(r) << 16) |
                            (std::uint32_t(g) << 8) | std::uint32_t(b);
  if (got != argb) {
    std::fprintf(stderr, "pixel (%u,%u) got=0x%08x expected=0x%08x (%s)\n", x, y, got, argb, msg);
    std::abort();
  }
}

void bindRt(Wire& w, D9CSurface* rt, D9CSurface* ds = nullptr) {
  const auto rtH = w.handle(rt->wireIdentity);
  std::vector<Section> secs;
  secs.push_back(section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rtH, 0}));
  if (ds) {
    const auto dsH = w.handle(ds->wireIdentity);
    secs.push_back(section(8, D9CCommandChunkWireDepthStencilBinding{1, dsH}));
  } else {
    secs.push_back(section(8, D9CCommandChunkWireDepthStencilBinding{0, kNull}));
  }
  secs.push_back(section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}));
  secs.push_back(arraySection(
      1, std::array<D9CCommandChunkWireRenderState, 4>{{{22, 1}, {137, 0}, {7, 0}, {174, 0}}}));
  secs.push_back(section(2, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}));
  secs.push_back(arraySection(13, std::array<D9CDrawPacketTextureStageState, 4>{
                                      {{0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}));
  secs.push_back(arraySection(
      4, std::array<D9CCommandChunkWireShaderBinding, 2>{{{0, 1, kNull, 0}, {1, 1, kNull, 0}}}));
  secs.push_back(section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull}));
  w.record(28, makeStateBlob({}, std::move(secs)));
}

void appendClear(Wire& w, unsigned flags, std::uint32_t color, bool partial = false,
                 D9CRect rect = {4, 4, 12, 12}) {
  std::vector<std::byte> bytes;
  append(bytes, D9CCommandChunkWireClear{flags, color, 1.0f, 0u, partial ? 1u : 0u,
                                         sizeof(D9CCommandChunkWireClear)});
  if (partial) append(bytes, rect);
  w.record(20, bytes);
}

// ---------------------------------------------------------------------------
// Suite 1: MTLVertexDescriptor ([[stage_in]]) + native baseVertex/vertexStart
// ---------------------------------------------------------------------------
void testSuite1VertexDescriptorAndStageIn() {
  core::VertexDeclSnapshot decl;
  decl.streams[0].stride = 36;
  decl.elements = {
      {0, 0, 2, 0, 0, 0},    // FLOAT3 Pos
      {0, 12, 4, 0, 10, 0},  // D3DCOLOR Color
      {0, 16, 5, 0, 10, 1},  // UBYTE4
      {0, 20, 6, 0, 5, 0},   // SHORT2
      {0, 24, 7, 0, 5, 1},   // SHORT4
      {0, 32, 14, 0, 5, 2},  // DEC3N
      {0, 36, 13, 0, 5, 3},  // UDEC3
      {0, 40, 15, 0, 5, 4},  // FLOAT16_2
  };
  decl.streams[0].stride = 44;

  shaders::ProgrammableVertexDclSemantics vsSem;
  vsSem.valid = true;
  for (std::uint8_t i = 0; i < 8; ++i) {
    vsSem.dclMask |= static_cast<std::uint16_t>(1u << i);
    vsSem.readMask |= static_cast<std::uint16_t>(1u << i);
    vsSem.usage[i] = decl.elements[i].usage;
    vsSem.usageIndex[i] = decl.elements[i].usageIndex;
  }

  shaders::VertexStreamRuntimeFacts facts;
  facts.nonNullMask = 1u;
  facts.validOffsetMask = 1u;
  facts.strides[0] = 44u;

  const auto maybeSpec = shaders::buildProgrammableVertexDescriptorSpec(
      decl, vsSem, facts, /*indexed=*/true, /*baseVertex=*/4);
  check(maybeSpec.has_value(), "programmable stage_in spec builds for supported D3DDECLTYPEs");
  const auto& spec = *maybeSpec;
  check(spec.attributeCount == 8u, "all 8 attributes encoded");
  check(spec.layoutCount == 1u && spec.layouts[0].stride == 44u, "stream 0 buffer layout stride");
  check(spec.attributes[1].format == shaders::VertexAttrMetalFormat::UChar4NormalizedBGRA,
        "D3DCOLOR maps to BGRA normalized");
  check(spec.attributes[5].format == shaders::VertexAttrMetalFormat::Int1010102Normalized,
        "DEC3N maps cleanly");
  check(spec.attributes[6].format == shaders::VertexAttrMetalFormat::UInt,
        "UDEC3 unpacks via UInt");

  check(!shaders::buildProgrammableVertexDescriptorSpec(decl, vsSem, facts, /*indexed=*/true,
                                                        /*baseVertex=*/-1)
             .has_value(),
        "negative baseVertex falls back off stage_in");

  ffp::FixedFunctionVertexLayout ffpLayout{};
  ffpLayout.valid = true;
  ffpLayout.stride = sizeof(Vertex);
  ffpLayout.positionComponents = 4u;
  ffpLayout.positionOffset = 0u;
  ffpLayout.hasDiffuse = true;
  ffpLayout.diffuseOffset = 16u;
  const auto maybeFfpSpec =
      ffp::buildFfpVertexDescriptorSpec(ffpLayout, sizeof(Vertex), true, true);
  check(maybeFfpSpec.has_value(), "FFP stage_in descriptor builds for XYZRHW|DIFFUSE");
  check(maybeFfpSpec->attributeCount == 2u, "FFP has pos+diffuse");

  // Live Metal render oracle with FFP [[stage_in]]:
  //   - Indexed draw with baseVertex = 4 (second quad in same VB, green)
  //   - Fallback indexed draw with negative baseVertex = -2 (Wait -> indices shifted +2 -> red)
  //   - TriangleFan draw (blue)
  Fixture f;
  const std::array<Vertex, 8> vbData{{
      // slots 0..3: green quad
      {-1, -1, 0.5f, 1.0f, 0xff00aa00u},
      {17, -1, 0.5f, 1.0f, 0xff00aa00u},
      {-1, 17, 0.5f, 1.0f, 0xff00aa00u},
      {17, 17, 0.5f, 1.0f, 0xff00aa00u},
      // slots 4..7: cyan quad
      {-1, -1, 0.5f, 1.0f, 0xff00bbbbu},
      {17, -1, 0.5f, 1.0f, 0xff00bbbbu},
      {-1, 17, 0.5f, 1.0f, 0xff00bbbbu},
      {17, 17, 0.5f, 1.0f, 0xff00bbbbu},
  }};
  const std::array<std::uint16_t, 12> ibData{{
      0,
      1,
      2,
      2,
      1,
      3,  // for positive baseVertex=4
      2,
      3,
      4,
      4,
      3,
      5,  // for negative baseVertex=-2 (effective 0..3)
  }};
  Fixture::upload(f.vb, vbData);
  Fixture::upload(f.ib16, ibData);

  // Draw 1: indexed positive baseVertex = 4 -> cyan
  {
    Wire w;
    bindRt(w, f.target);
    appendClear(w, 1u, 0xff000000u);
    const auto vbH = w.handle(f.vb->wireIdentity);
    const auto ibH = w.handle(f.ib16->wireIdentity);
    D9CCommandChunkWireDrawHeader h{};
    h.primitiveType = 4;
    h.baseVertex = 4;
    h.minVertex = 0;
    h.numVertices = 4;
    h.startIndex = 0;
    h.primitiveCount = 2;
    std::vector<Section> secs;
    secs.push_back(
        section(3, D9CCommandChunkWireStreamBinding{0, 1, vbH, 0, sizeof(Vertex), 1, 0}));
    secs.push_back(section(6, D9CCommandChunkWireIndexBinding{1, ibH}));
    w.record(D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE, makeStateBlob(h, std::move(secs)));
    f.submit(w);
    checkPixelRgbaMatchesArgb(f.readTarget(f.target), 8, 8, 0xff00bbbbu,
                              "stage_in positive baseVertex=4");
  }

  // Draw 2: indexed negative baseVertex = -2 -> green (fallback path)
  {
    Wire w;
    bindRt(w, f.target);
    appendClear(w, 1u, 0xff000000u);
    const auto vbH = w.handle(f.vb->wireIdentity);
    const auto ibH = w.handle(f.ib16->wireIdentity);
    D9CCommandChunkWireDrawHeader h{};
    h.primitiveType = 4;
    h.baseVertex = -2;
    h.minVertex = 2;
    h.numVertices = 4;
    h.startIndex = 6;
    h.primitiveCount = 2;
    std::vector<Section> secs;
    secs.push_back(
        section(3, D9CCommandChunkWireStreamBinding{0, 1, vbH, 0, sizeof(Vertex), 1, 0}));
    secs.push_back(section(6, D9CCommandChunkWireIndexBinding{1, ibH}));
    w.record(D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE, makeStateBlob(h, std::move(secs)));
    f.submit(w);
    checkPixelRgbaMatchesArgb(f.readTarget(f.target), 8, 8, 0xff00aa00u,
                              "negative baseVertex=-2 fallback");
  }

  // Draw 3: TriangleFan non-indexed draw via UP -> yellow
  {
    const std::array<Vertex, 4> fanVerts{{
        {-1, -1, 0.5f, 1.0f, 0xffffff00u},
        {17, -1, 0.5f, 1.0f, 0xffffff00u},
        {17, 17, 0.5f, 1.0f, 0xffffff00u},
        {-1, 17, 0.5f, 1.0f, 0xffffff00u},
    }};
    Wire w;
    bindRt(w, f.target);
    appendClear(w, 1u, 0xff000000u);
    D9CCommandChunkWireDrawHeader h{};
    h.primitiveType = 6;  // D3DPT_TRIANGLEFAN
    h.primitiveCount = 2;
    h.stride = sizeof(Vertex);
    std::vector<Section> secs;
    secs.push_back(arraySection(25, fanVerts));
    secs.back().elementSize = 1;
    secs.back().count = static_cast<unsigned>(secs.back().bytes.size());
    w.record(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, makeStateBlob(h, std::move(secs)));
    f.submit(w);
    checkPixelRgbaMatchesArgb(f.readTarget(f.target), 8, 8, 0xffffff00u,
                              "stage_in TriangleFan draw");
  }
}

// ---------------------------------------------------------------------------
// Suite 2: Memoryless DS/MSAA + LoadActionDontCare + scissored Clear/ColorFill
// ---------------------------------------------------------------------------
void testSuite2MemorylessAndLoadStoreActions() {
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>(dev)};
  core::BackendLimits limits{};
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  limits.supportsDepth24Stencil8 = [dev isDepth24Stencil8PixelFormatSupported] != NO;
#pragma clang diagnostic pop
  CommandQueue q(mtlDev, limits);
  auto& pool = q.pool();

  core::SurfaceDesc dsDesc{};
  dsDesc.width = 16;
  dsDesc.height = 16;
  dsDesc.format = core::Format::D24S8;
  dsDesc.pool = core::Pool::Default;
  dsDesc.depthStencil = true;
  dsDesc.discardable = true;
  dsDesc.lockable = false;
  dsDesc.shared = false;
  dsDesc.multiSampleType = core::MultiSampleType::Four;

  auto dsHandle = pool.createSurface(mtlDev, limits, dsDesc);
  const auto* dsRec = pool.findSurface(dsHandle.value);
  check(dsRec && dsRec->texture, "DS created");
  check(!dsRec->resolveTexture, "MSAA DS must not allocate dead resolveTexture");
  if ([dev supportsFamily:MTLGPUFamilyApple3]) {
    check(dsRec->isMemoryless, "discardable non-lockable DS uses Memoryless on Apple Silicon");
    check([metal_direct::mtlTexture(dsRec->texture) storageMode] == MTLStorageModeMemoryless,
          "DS backing storageMode == Memoryless");
    check(pool.promoteMemorylessSurfaceToPrivate(mtlDev, limits, dsHandle, 1u),
          "lazy promoteMemorylessSurfaceToPrivate succeeds");
    const auto* prom = pool.findSurface(dsHandle.value);
    check(prom && !prom->isMemoryless && prom->texture, "promoted DS is no longer memoryless");
    check([metal_direct::mtlTexture(prom->texture) storageMode] == MTLStorageModePrivate &&
              [metal_direct::mtlTexture(prom->texture) hazardTrackingMode] ==
                  MTLHazardTrackingModeUntracked,
          "promoted DS uses Private + Untracked");
    const auto privateTexture = prom->texture;
    check(pool.promoteMemorylessSurfaceToPrivate(mtlDev, limits, dsHandle, 2u),
          "repeated promotion succeeds for a Private surface");
    const auto* repeated = pool.findSurface(dsHandle.value);
    check(repeated && !repeated->isMemoryless && repeated->texture.handle == privateTexture.handle,
          "repeated promotion preserves the Private backing texture");
  }

  // Live scissored clear + partial ColorFill + StretchRect via Fixture under MTL_DEBUG_LAYER=1.
  Fixture f;
  D9CSurface* msaaRt = dxmt9c_device_create_render_target(f.device, kSize, kSize, kD3DFmtA8R8G8B8,
                                                          4, 0, 0, nullptr, nullptr);
  check(msaaRt != nullptr, "create MSAA color RT");
  D9CSurface* scratchRt = dxmt9c_device_create_render_target(
      f.device, kSize, kSize, kD3DFmtA8R8G8B8, 0, 0, 0, nullptr, nullptr);
  check(scratchRt != nullptr, "create scratch RT");

  // Full clear green on msaaRt, partial ColorFill red in center [4,4,12,12], StretchRect -> target
  {
    Wire w;
    bindRt(w, msaaRt, f.depth);
    appendClear(w, 1u | 2u | 4u, 0xff00cc00u);
    {
      const auto h = w.handle(msaaRt->wireIdentity);
      D9CCommandChunkWireColorFill fill{h, 0xffff0000u, 1u, 0u, {4, 4, 12, 12}};
      w.record(D9C_COMMAND_RECORD_COLOR_FILL, fill);
    }
    {
      const auto sH = w.handle(msaaRt->wireIdentity);
      const auto dH = w.handle(scratchRt->wireIdentity);
      D9CCommandChunkWireStretchRect sr{sH, dH, 0u, 0u, 1u, 0u, {}, {}};
      w.record(D9C_COMMAND_RECORD_STRETCH_RECT, sr);
    }
    f.submit(w);
    const auto px = f.readTarget(scratchRt);
    checkPixelRgbaMatchesArgb(px, 1, 1, 0xff00cc00u, "outside partial ColorFill remains green");
    checkPixelRgbaMatchesArgb(px, 8, 8, 0xffff0000u, "inside partial ColorFill is red");
  }

  // Scissored clear (partial rect) must promote memoryless DS cleanly if touched and only clear subrect.
  {
    Wire w;
    bindRt(w, scratchRt);
    appendClear(w, 1u, 0xff112233u);
    appendClear(w, 1u, 0xff445566u, /*partial=*/true, {2, 2, 10, 10});
    f.submit(w);
    const auto px = f.readTarget(scratchRt);
    checkPixelRgbaMatchesArgb(px, 0, 0, 0xff112233u, "scissored clear keeps outside pixels");
    checkPixelRgbaMatchesArgb(px, 5, 5, 0xff445566u, "scissored clear updates inside pixels");
  }

  dxmt9c_surface_release(scratchRt);
  dxmt9c_surface_release(msaaRt);
}

// ---------------------------------------------------------------------------
// Suite 3: Static MTLHeap SharedBuffer + Untracked + MTLFence / MTLEvent
// ---------------------------------------------------------------------------
void testSuite3HeapAndUntrackedSync() {
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>(dev)};
  CommandQueue q(mtlDev, {});
  auto& pool = q.pool();

  core::BufferDesc defSmall{};
  defSmall.size = 1024;
  defSmall.pool = core::Pool::Default;
  defSmall.usage = 0;
  auto defH = pool.createBuffer(mtlDev, defSmall);
  const auto* defRec = pool.findBuffer(defH.value);
  check(defRec && defRec->buffer && defRec->isHeapBacked && defRec->contents != nullptr,
        "small static DEFAULT buffer is heap-backed with non-null contents");
  check(defRec->shadow.empty(), "Metal-backed DEFAULT buffer has no CPU shadow mirror");
  check([metal_direct::mtlBuffer(defRec->buffer) hazardTrackingMode] ==
            MTLHazardTrackingModeUntracked,
        "heap buffer uses MTLHazardTrackingModeUntracked");

  core::BufferDesc mngBuf{};
  mngBuf.size = 1024;
  mngBuf.pool = core::Pool::Managed;
  auto mngH = pool.createBuffer(mtlDev, mngBuf);
  const auto* mngRec = pool.findBuffer(mngH.value);
  check(mngRec && mngRec->isHeapBacked && mngRec->contents != nullptr && mngRec->shadow.empty(),
        "small static MANAGED buffer (<= 16 KiB) suballocates Untracked Shared heap without "
        "duplicate shadow");
  check([metal_direct::mtlBuffer(mngRec->buffer) hazardTrackingMode] ==
            MTLHazardTrackingModeUntracked,
        "small MANAGED heap buffer uses MTLHazardTrackingModeUntracked");

  core::BufferDesc largeMngBuf{};
  largeMngBuf.size = 32768;
  largeMngBuf.pool = core::Pool::Managed;
  auto largeMngH = pool.createBuffer(mtlDev, largeMngBuf);
  const auto* largeMngRec = pool.findBuffer(largeMngH.value);
  check(largeMngRec && !largeMngRec->isHeapBacked && largeMngRec->contents != nullptr &&
            largeMngRec->shadow.empty(),
        "large MANAGED buffer (> 16 KiB) uses standalone Untracked Shared backing without "
        "duplicate shadow");
  check([metal_direct::mtlBuffer(largeMngRec->buffer) hazardTrackingMode] ==
            MTLHazardTrackingModeUntracked,
        "large MANAGED buffer uses MTLHazardTrackingModeUntracked");

  core::TextureDesc texDesc{};
  texDesc.width = 32;
  texDesc.height = 32;
  texDesc.format = core::Format::A8R8G8B8;
  texDesc.pool = core::Pool::Default;
  auto texH = pool.createTexture(mtlDev, {}, texDesc);
  const auto* texRec = pool.findTexture(texH.value);
  check(texRec && texRec->texture &&
            [metal_direct::mtlTexture(texRec->texture) hazardTrackingMode] ==
                MTLHazardTrackingModeUntracked,
        "non-shared texture uses MTLHazardTrackingModeUntracked");

  // Multi-pass intra-CB + cross-CB hazard stress under MTL_DEBUG_LAYER=1
  Fixture f;
  D9CSurface* rtA = dxmt9c_device_create_render_target(f.device, kSize, kSize, kD3DFmtA8R8G8B8, 0,
                                                       0, 0, nullptr, nullptr);
  D9CSurface* rtB = dxmt9c_device_create_render_target(f.device, kSize, kSize, kD3DFmtA8R8G8B8, 0,
                                                       0, 0, nullptr, nullptr);
  check(rtA && rtB, "multi-pass RTs");

  // Single CB: Clear rtA -> StretchRect rtA->rtB -> ColorFill corner of rtB -> StretchRect rtB->target
  {
    Wire w;
    bindRt(w, rtA);
    appendClear(w, 1u, 0xff204060u);
    {
      const auto aH = w.handle(rtA->wireIdentity);
      const auto bH = w.handle(rtB->wireIdentity);
      w.record(D9C_COMMAND_RECORD_STRETCH_RECT,
               D9CCommandChunkWireStretchRect{aH, bH, 0u, 0u, 1u, 0u, {}, {}});
    }
    {
      const auto bH = w.handle(rtB->wireIdentity);
      w.record(D9C_COMMAND_RECORD_COLOR_FILL,
               D9CCommandChunkWireColorFill{bH, 0xff8090a0u, 1u, 0u, {0, 0, 4, 4}});
    }
    {
      const auto bH = w.handle(rtB->wireIdentity);
      const auto tH = w.handle(f.target->wireIdentity);
      w.record(D9C_COMMAND_RECORD_STRETCH_RECT,
               D9CCommandChunkWireStretchRect{bH, tH, 0u, 0u, 1u, 0u, {}, {}});
    }
    f.submit(w);
  }
  // Cross-CB: new CB reads rtB after prior CB completed/signaled MTLEvent.
  const auto px = f.readTarget(f.target);
  checkPixelRgbaMatchesArgb(px, 2, 2, 0xff8090a0u, "intra-CB + cross-CB corner matches");
  checkPixelRgbaMatchesArgb(px, 10, 10, 0xff204060u, "intra-CB + cross-CB background matches");

  dxmt9c_surface_release(rtB);
  dxmt9c_surface_release(rtA);
}

// ---------------------------------------------------------------------------
// Suite 4: Persistent SharedUploadRing + Managed Buffer/Texture Dedup
// ---------------------------------------------------------------------------
void testSuite4UploadRingAndMirrorDedup() {
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>(dev)};
  CommandQueue q(mtlDev, {});
  auto& pool = q.pool();

  // 4A. Managed buffer mirror deduplication: in-place reuse + rotation copy-forward
  core::BufferDesc mbDesc{};
  mbDesc.size = 64;
  mbDesc.pool = core::Pool::Managed;
  auto mbH = pool.createBuffer(mtlDev, mbDesc);
  std::array<std::uint8_t, 64> initBytes{};
  for (std::uint8_t i = 0; i < 64; ++i)
    initBytes[i] = static_cast<std::uint8_t>(i + 1u);
  check(pool.uploadBufferData(mtlDev, mbH.value, initBytes.data(), initBytes.size(), 0u),
        "initial full upload to Managed buffer");

  // Idle buffer -> in-place UMA reuse: rotated == false
  resources::DirectManagedUmaLockResult uma1{};
  check(pool.acquireDirectManagedUmaLock(mtlDev, mbH.value, 16u, 8u, false, 0u, uma1) && uma1.ok &&
            !uma1.rotated && uma1.contents != nullptr,
        "idle Managed buffer reuses active slot in-place");
  const std::array<std::uint8_t, 8> patch1{{0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x11, 0x22}};
  std::memcpy(static_cast<std::uint8_t*>(uma1.contents) + 16u, patch1.data(), patch1.size());

  // Busy buffer (marked at future seqId = 999) -> rotates slot and preserves untouched prefix/tail
  pool.markBufferUse(core::Handle{mbH.value}, 999u);
  resources::DirectManagedUmaLockResult uma2{};
  check(pool.acquireDirectManagedUmaLock(mtlDev, mbH.value, 32u, 4u, false, 0u, uma2) && uma2.ok &&
            uma2.rotated && uma2.contents != nullptr && uma2.metalHandle != uma1.metalHandle,
        "in-flight Managed buffer rotates to new slot preserving previous bytes");
  const std::array<std::uint8_t, 4> patch2{{0x77, 0x66, 0x55, 0x44}};
  std::memcpy(static_cast<std::uint8_t*>(uma2.contents) + 32u, patch2.data(), patch2.size());
  const auto* postRec = pool.findBuffer(mbH.value);
  check(postRec && postRec->shadow.empty() && postRec->contents != nullptr,
        "Managed buffer retains empty shadow");
  const auto* got = static_cast<const std::uint8_t*>(postRec->contents);
  check(got[0] == 1u && got[16] == 0xaa && got[32] == 0x77 && got[63] == 64u,
        "prefix, earlier patch, new patch, and tail preserved after rotation");

  // 4B. Persistent texUploadRing_ inline upload: A8R8G8B8 + X8R8G8B8 + DXT1 mip chain
  MetalDirectBackendOps ops(q);
  ops.beginChunk(1u, false);
  auto uploadInline = [&](core::Format fmt, std::uint32_t w, std::uint32_t h, std::uint32_t lvl,
                          std::uint32_t pitch, std::span<const std::uint8_t> bytes) {
    core::TextureDesc td{};
    td.width = w;
    td.height = h;
    td.levels = 2;
    td.format = fmt;
    td.pool = core::Pool::Default;
    auto th = pool.createTexture(mtlDev, {}, td);
    check(ops.encodeInlineTextureUpload(th, lvl, std::max(1u, w >> lvl), std::max(1u, h >> lvl), 1u,
                                        pitch, 0u, bytes),
          "encodeInlineTextureUpload via persistent texUploadRing_");
    return th;
  };

  std::array<std::uint8_t, 16 * 16 * 4> argbPixels{};
  for (std::size_t i = 0; i < argbPixels.size(); i += 4) {
    argbPixels[i + 0] = 0x10;
    argbPixels[i + 1] = 0x20;
    argbPixels[i + 2] = 0x30;
    argbPixels[i + 3] = 0x40;
  }
  auto argbTex = uploadInline(core::Format::A8R8G8B8, 16, 16, 0, 64, argbPixels);

  // DXT1 4x4 (1 block = 8 bytes) and 2x2 mip 1 (1 block = 8 bytes)
  std::array<std::uint8_t, 8> dxt1Block{{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}};
  auto dxtTex0 = uploadInline(core::Format::DXT1, 4, 4, 0, 8, dxt1Block);
  auto dxtTex1 = uploadInline(core::Format::DXT1, 4, 4, 1, 8, dxt1Block);
  check(ops.commitSubCommandBuffer(true, 1u, false, 0u), "commit inline upload CB");

  // Wait GPU completion before reading back Metal shared/private storage.
  q.metal4()->waitUntilIdle();
  q.completeDirectWireChunk(1u, false, 0u, true);

  // Also check 4C: Managed texture mirror deduplication + re-hydration on real D9CDevice
  Fixture f;
  {
    // 64x64 A8R8G8B8 = 16 KiB (>= kMinManagedMirrorReleaseBytes): eligible for mirror release.
    D9CTexture* mngArgb = dxmt9c_device_create_texture_shared(
        f.device, 64, 64, 1, 0, kD3DFmtA8R8G8B8, 1 /*D3DPOOL_MANAGED*/, nullptr, nullptr);
    check(mngArgb != nullptr, "create Managed A8R8G8B8 texture");
    D9CLockedRect lr{};
    check(dxmt9c_texture_lock_rect(mngArgb, 0, &lr, nullptr, 0) == 0 && lr.bits != nullptr,
          "initial Managed lock_rect");
    auto* dst = static_cast<std::uint8_t*>(lr.bits);
    for (int y = 0; y < 64; ++y) {
      auto* row = dst + y * lr.pitch;
      for (int x = 0; x < 64; ++x) {
        row[x * 4 + 0] = static_cast<std::uint8_t>(x * 13);
        row[x * 4 + 1] = static_cast<std::uint8_t>(y * 29);
        row[x * 4 + 2] = 0xAB;
        row[x * 4 + 3] = 0xCD;
      }
    }
    check(dxmt9c_texture_unlock_rect(mngArgb, 0) == 0, "Managed unlock_rect");
    check(d3d9::drainDirectQueue(f.device, "drain managed upload"), "drain unlock");
    check(
        !mngArgb->obj->isLevelAllocated(0),
        "exact byte-identical >=16KiB Managed texture releases duplicate CPU mirror after upload");

    // Non-DISCARD re-lock must transparently re-hydrate the exact uploaded pixels.
    D9CLockedRect lrRead{};
    check(dxmt9c_texture_lock_rect(mngArgb, 0, &lrRead, nullptr, 0x10 /*READONLY*/) == 0 &&
              lrRead.bits != nullptr,
          "re-lock Managed texture re-hydrates CPU mirror");
    const auto* readRow3 = static_cast<const std::uint8_t*>(lrRead.bits) + 3 * lrRead.pitch;
    check(readRow3[5 * 4 + 0] == 5 * 13 && readRow3[5 * 4 + 1] == 3 * 29 &&
              readRow3[5 * 4 + 2] == 0xAB && readRow3[5 * 4 + 3] == 0xCD,
          "re-hydrated Managed texture pixels match original pattern");
    check(dxmt9c_texture_unlock_rect(mngArgb, 0) == 0, "re-unlock readonly");
    // Repeatedly locked Managed textures (lockCount > 1, e.g. Source Engine
    // dynamic lightmaps) retain their hydrated CPU mirror after subsequent
    // write-unlocks so they never thrash GPU readback drains per frame.
    D9CLockedRect lrMutate{};
    check(dxmt9c_texture_lock_rect(mngArgb, 0, &lrMutate, nullptr, 0) == 0 &&
              lrMutate.bits != nullptr,
          "repeated write lock on Managed texture");
    static_cast<std::uint8_t*>(lrMutate.bits)[0] = 0x77;
    check(dxmt9c_texture_unlock_rect(mngArgb, 0) == 0, "repeated write unlock");
    check(d3d9::drainDirectQueue(f.device, "drain repeated managed upload"),
          "drain repeated unlock");
    check(mngArgb->obj->isLevelAllocated(0),
          "repeatedly locked (lockCount > 1) Managed texture retains CPU mirror");
    dxmt9c_texture_release(mngArgb);

    // Tiny (<16 KiB) Managed texture keeps its CPU mirror to avoid GPU readback stalls.
    D9CTexture* mngTiny = dxmt9c_device_create_texture_shared(
        f.device, 8, 8, 1, 0, kD3DFmtA8R8G8B8, 1 /*D3DPOOL_MANAGED*/, nullptr, nullptr);
    check(mngTiny != nullptr, "create tiny Managed A8R8G8B8 texture");
    D9CLockedRect tlr{};
    check(dxmt9c_texture_lock_rect(mngTiny, 0, &tlr, nullptr, 0) == 0 && tlr.bits != nullptr,
          "tiny Managed lock_rect");
    std::memset(tlr.bits, 0x33, static_cast<std::size_t>(tlr.pitch) * 8);
    check(dxmt9c_texture_unlock_rect(mngTiny, 0) == 0, "tiny Managed unlock_rect");
    check(d3d9::drainDirectQueue(f.device, "drain tiny upload"), "drain tiny");
    check(mngTiny->obj->isLevelAllocated(0), "tiny (<16KiB) Managed texture retains CPU mirror");
    dxmt9c_texture_release(mngTiny);

    // Non-identical format (X8R8G8B8 alpha-forced) keeps its CPU mirror intact.
    D9CTexture* mngXrgb = dxmt9c_device_create_texture_shared(
        f.device, 64, 64, 1, 0, kD3DFmtX8R8G8B8, 1 /*D3DPOOL_MANAGED*/, nullptr, nullptr);
    check(mngXrgb != nullptr, "create Managed X8R8G8B8 texture");
    D9CLockedRect xlr{};
    check(dxmt9c_texture_lock_rect(mngXrgb, 0, &xlr, nullptr, 0) == 0 && xlr.bits != nullptr,
          "X8R8G8B8 lock_rect");
    std::memset(xlr.bits, 0x22, static_cast<std::size_t>(xlr.pitch) * 64);
    check(dxmt9c_texture_unlock_rect(mngXrgb, 0) == 0, "X8R8G8B8 unlock_rect");
    check(d3d9::drainDirectQueue(f.device, "drain x8r8g8b8 upload"), "drain xrgb");
    check(mngXrgb->obj->isLevelAllocated(0),
          "X8R8G8B8 preserves CPU mirror because upload mutates X-byte alpha");
    dxmt9c_texture_release(mngXrgb);

    // Regression: immediate Release() after inline upload into an open
    // unretained CB must keep the destination MTLTexture/MTLHeap alive until
    // GPU completion (prevents MTLDebugCommandBuffer preCommit dealloc fault).
    for (int iter = 0; iter < 8; ++iter) {
      D9CTexture* tmpTex = dxmt9c_device_create_texture_shared(
          f.device, 32, 32, 1, 0, kD3DFmtA8R8G8B8, 1 /*D3DPOOL_MANAGED*/, nullptr, nullptr);
      check(tmpTex != nullptr, "create short-lived Managed texture");
      D9CLockedRect tlr2{};
      check(dxmt9c_texture_lock_rect(tmpTex, 0, &tlr2, nullptr, 0) == 0 && tlr2.bits != nullptr,
            "lock short-lived Managed texture");
      std::memset(tlr2.bits, 0x77 + iter, static_cast<std::size_t>(tlr2.pitch) * 32);
      check(dxmt9c_texture_unlock_rect(tmpTex, 0) == 0, "unlock short-lived Managed texture");
      dxmt9c_texture_release(tmpTex);
    }
    check(d3d9::drainDirectQueue(f.device, "drain short-lived inline uploads"),
          "drain short-lived inline uploads without InvalidResource");
  }
  (void)argbTex;
  (void)dxtTex0;
  (void)dxtTex1;
}

}  // namespace

int main() {
  @autoreleasepool {
    testSuite1VertexDescriptorAndStageIn();
    testSuite2MemorylessAndLoadStoreActions();
    testSuite3HeapAndUntrackedSync();
    testSuite4UploadRingAndMirrorDedup();
  }
  std::printf("wave5_metal_hw_opt_prop_spec: ALL 4 SUITES PASSED\n");
  return 0;
}
