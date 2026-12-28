#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "seed_loader.hpp"

#include "dxmt9/core_constants.hpp"
#include "dxmt9/device_c.h"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "provider/wire/device_c_chunk_validate.hpp"
#include "provider/wire/device_c_common.hpp"
#include "provider/ingress/device_c_direct_queue.hpp"

#include <mach/mach_time.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer) || \
    __has_feature(thread_sanitizer) || __has_feature(coverage_sanitizer)
#error "Benchmark timing must not be instrumented"
#endif
#endif

namespace {

using namespace dxmt9;
using dxmt9::direct_wire::PassLoweringMode;
using dxmt9::direct_wire::PassLoweringStats;

void require(bool cond, const char* msg) {
  if (!cond) throw std::runtime_error(msg);
}

std::string quote(const std::string& text) {
  std::string out = "\"";
  for (unsigned char c : text) {
    if (c < 32) throw std::runtime_error("control character in provenance");
    if (c == '"' || c == '\\') out += '\\';
    out += static_cast<char>(c);
  }
  return out + '"';
}

D9CWireHandle wireAddress(const void* p) noexcept {
  const auto addr = reinterpret_cast<std::uintptr_t>(p);
  return {static_cast<std::uint32_t>(addr), static_cast<std::uint32_t>(addr >> 32u)};
}

template <typename T>
T wireLoad(const std::byte* bytes) {
  T val;
  std::memcpy(&val, bytes, sizeof(val));
  return val;
}

template <typename T>
void appendBytes(std::vector<std::byte>& out, const T& val) {
  const std::size_t off = out.size();
  out.resize(off + sizeof(val));
  std::memcpy(out.data() + off, &val, sizeof(val));
}

constexpr std::uint32_t d3dInst(std::uint32_t op, std::uint32_t len) noexcept {
  return (op & 0xFFFFu) | ((len & 0xFu) << 24u);
}

constexpr std::uint32_t d3dDst(std::uint32_t regType, std::uint32_t regNum,
                               std::uint32_t mask = 0xFu) noexcept {
  return 0x80000000u | (regNum & 0x7FFu) | ((mask & 0xFu) << 16u) | ((regType & 0x7u) << 28u) |
         (((regType >> 3u) & 0x3u) << 11u);
}

constexpr std::uint32_t d3dSrc(std::uint32_t regType, std::uint32_t regNum,
                               std::uint32_t swiz = 0xE4u) noexcept {
  return 0x80000000u | (regNum & 0x7FFu) | ((swiz & 0xFFu) << 16u) | ((regType & 0x7u) << 28u) |
         (((regType >> 3u) & 0x3u) << 11u);
}

std::uint32_t f32Bits(float v) noexcept {
  std::uint32_t b = 0u;
  std::memcpy(&b, &v, sizeof(b));
  return b;
}

struct Vertex3 {
  float x, y, z;
};

struct SectionSpec {
  std::uint16_t kind = 0u;
  std::uint16_t elementSize = 0u;
  std::uint32_t count = 0u;
  std::vector<std::byte> bytes;
};

template <typename T>
SectionSpec makeSection(std::uint16_t kind, const T& val) {
  SectionSpec s{kind, static_cast<std::uint16_t>(sizeof(T)), 1u, {}};
  appendBytes(s.bytes, val);
  return s;
}

std::vector<std::byte> makeApplyStatePayload(std::vector<SectionSpec> sections) {
  std::sort(sections.begin(), sections.end(),
            [](const SectionSpec& a, const SectionSpec& b) { return a.kind < b.kind; });
  D9CCommandChunkWireDrawHeader h{};
  h.sectionCount = static_cast<std::uint32_t>(sections.size());
  h.sectionTableOffset = sizeof(h);
  h.sectionPayloadOffset = static_cast<std::uint32_t>(
      sizeof(h) + sections.size() * sizeof(D9CCommandChunkWireSectionDesc));
  std::vector<std::byte> buf(h.sectionPayloadOffset);
  std::memcpy(buf.data(), &h, sizeof(h));
  for (std::size_t i = 0u; i < sections.size(); ++i) {
    const auto& s = sections[i];
    buf.resize((buf.size() + 3u) & ~std::size_t{3u});
    const D9CCommandChunkWireSectionDesc desc{s.kind, s.elementSize, s.count,
                                              static_cast<std::uint32_t>(buf.size()),
                                              static_cast<std::uint32_t>(s.bytes.size())};
    std::memcpy(buf.data() + sizeof(h) + i * sizeof(desc), &desc, sizeof(desc));
    buf.insert(buf.end(), s.bytes.begin(), s.bytes.end());
  }
  buf.resize((buf.size() + 3u) & ~std::size_t{3u});
  return buf;
}

class GpuFixture {
public:
  PassLoweringMode mode = PassLoweringMode::Tbdr;
  std::uint32_t rtWidth = 1280u;
  std::uint32_t rtHeight = 720u;
  D9CFactory* factory = nullptr;
  D9CDevice* device = nullptr;
  D9CSurface* backbuffer = nullptr;
  D9CSurface* rt0Surface = nullptr;
  std::vector<D9CSurface*> ownedSurfaces;
  std::vector<D9CTexture*> ownedTextures;
  std::vector<D9CBuffer*> ownedBuffers;
  std::vector<D9CShader*> ownedShaders;
  std::vector<D9CVertexDecl*> ownedDecls;
  std::vector<D9CQuery*> ownedQueries;
  std::unordered_map<std::uint64_t, D9CWireObjectIdentity> liveMap;
  std::vector<std::byte> initBlob;
  std::uint32_t initRecords = 0u;
  std::uint32_t initHandles = 0u;

  GpuFixture(PassLoweringMode m, std::uint32_t width, std::uint32_t height, bool discardDs)
      : mode(m), rtWidth(width), rtHeight(height) {
    factory = dxmt9c_factory_create();
    require(factory != nullptr, "dxmt9c_factory_create failed");
    D9CPresentParams params{};
    params.backBufferWidth = rtWidth;
    params.backBufferHeight = rtHeight;
    params.backBufferFormat = 21u;  // A8R8G8B8
    params.backBufferCount = 1u;
    params.swapEffect = 1u;  // DISCARD
    params.windowed = 1u;
    params.presentationInterval = 0x80000000u;  // IMMEDIATE
    const std::int32_t rc =
        dxmt9c_factory_create_device2(factory, 0u, &params, 0u, nullptr, 1u, &device);
    require(rc == 0 && device != nullptr && device->directWireEnabled,
            "dxmt9c_factory_create_device2 DirectWire failed");
    upper()->queue().setPassLoweringModeForTest(mode);
    upper()->queue().resetPassLoweringStatsForTest();
    upper()->queue().resetGpuExecutionStatsForTest();
    if (device->sharedConstRing && device->sharedConstRing->data &&
        device->sharedConstRing->capacity >= 65536u) {
      constexpr std::array<float, 4> kUmaPattern{0.125f, 0.25f, 0.0625f, 1.0f};
      auto* dst = device->sharedConstRing->data;
      for (std::size_t off = 0u; off + sizeof(kUmaPattern) <= 65536u; off += sizeof(kUmaPattern)) {
        std::memcpy(dst + off, kUmaPattern.data(), sizeof(kUmaPattern));
      }
      if (device->sharedConstRing->header) {
        __atomic_store_n(&device->sharedConstRing->header->producerCursor, 65536ull,
                         __ATOMIC_RELEASE);
      }
    }
    backbuffer = dxmt9c_device_get_render_target(device, 0u, nullptr);
    require(backbuffer != nullptr, "backbuffer missing");

    // RT + Texture alias pairs matching synthetic owner = id / 2.
    createRtTextureAlias(2u, 3u);
    createRtTextureAlias(4u, 5u);
    createRtTextureAlias(6u, 7u);
    createRtTextureAlias(30u, 31u);

    // D24S8 depth-stencil surfaces at synthetic IDs 8 and 28.
    createDepthStencil(8u, discardDs);
    createDepthStencil(28u, discardDs);

    // Occlusion queries at synthetic IDs 40 and 42.
    createOcclusionQuery(40u);
    createOcclusionQuery(42u);

    // Distinct textures at synthetic IDs 9, 11, 13.
    createPatternTexture(9u, 0xFF3399CCu);
    createPatternTexture(11u, 0xFF44AA66u);
    createPatternTexture(13u, 0xFFCC6633u);

    // Vertex buffers at synthetic IDs 10, 12.
    createVertexBuffer(10u, 0.0f);
    createVertexBuffer(12u, 0.05f);

    // Index buffers at synthetic IDs 14, 15.
    createIndexBuffer(14u);
    createIndexBuffer(15u);

    // 8 vertex shaders: 16, 20 plus 60..70 for 64-PSO SFIV/app-profile churn.
    createVsVariant(16u, 0u);
    createVsVariant(20u, 1u);
    for (std::uint32_t i = 0u; i < 6u; ++i)
      createVsVariant(60u + i * 2u, i + 2u);

    // 8 pixel shaders: 18, 22 plus 80..90 for 64-PSO churn, plus CoP deferred ps_3_0 (92, 94, 96).
    createPsVariant(18u, 0u);
    createPsVariant(22u, 1u);
    for (std::uint32_t i = 0u; i < 6u; ++i)
      createPsVariant(80u + i * 2u, i + 2u);
    createPsMrtGBuf(92u);
    createPsDualSampleMul(94u);
    createPsSampleAddConst(96u);

    // Vertex declarations at synthetic IDs 24, 26.
    createVertexDecl(24u);
    createVertexDecl(26u);

    buildInitChunk();
  }

  ~GpuFixture() {
    if (device) {
      (void)d3d9::drainDirectQueue(device);
    }
    for (auto* q : ownedQueries)
      dxmt9c_query_release(q);
    for (auto* d : ownedDecls)
      dxmt9c_vdecl_release(d);
    for (auto* sh : ownedShaders)
      dxmt9c_shader_release(sh);
    for (auto* b : ownedBuffers)
      dxmt9c_buffer_release(b);
    for (auto* s : ownedSurfaces)
      dxmt9c_surface_release(s);
    for (auto* t : ownedTextures)
      dxmt9c_texture_release(t);
    if (backbuffer) dxmt9c_surface_release(backbuffer);
    if (device) dxmt9c_device_release(device);
    if (factory) dxmt9c_factory_release(factory);
  }

  GpuFixture(const GpuFixture&) = delete;
  GpuFixture& operator=(const GpuFixture&) = delete;

  Device* upper() const noexcept { return device->dev().upperDevice().get(); }
  CommandQueue& queue() const noexcept { return upper()->queue(); }

  void submitInitAndClear() {
    D9CCommandChunk chunk{};
    chunk.version = D9C_COMMAND_CHUNK_VERSION;
    chunk.recordCount = initRecords;
    chunk.handleCount = initHandles;
    chunk.recordBytes = static_cast<std::uint32_t>(initBlob.size());
    chunk.records = wireAddress(initBlob.data());
    require(dxmt9c_device_commit_chunk(device, &chunk) == 0, "init chunk commit failed");
    require(d3d9::drainDirectQueue(device), "init drain failed");
  }

  std::vector<std::byte> remapChunk(const std::vector<std::byte>& src,
                                    std::uint32_t& outRecordCount,
                                    std::uint32_t& outHandleCount) const {
    require(src.size() >= sizeof(D9CCommandChunkWireHeader), "short chunk");
    const auto h = wireLoad<D9CCommandChunkWireHeader>(src.data());
    std::vector<std::byte> dst = src;
    for (std::uint32_t i = 0u; i < h.handleCount; ++i) {
      const std::size_t off = h.handleTableOffset + i * sizeof(D9CCommandChunkWireHandleEntry);
      require(off + sizeof(D9CCommandChunkWireHandleEntry) <= dst.size(), "handle offset OOB");
      auto entry = wireLoad<D9CCommandChunkWireHandleEntry>(dst.data() + off);
      const auto it = liveMap.find(entry.objectId);
      require(it != liveMap.end(), "unmapped synthetic objectId in seed");
      entry.kind = it->second.kind;
      entry.generation = it->second.generation;
      entry.objectId = it->second.objectId;
      std::memcpy(dst.data() + off, &entry, sizeof(entry));
    }
    const auto valid = d3d9::validateCommandChunk(
        dst, {D9C_COMMAND_CHUNK_VERSION, h.recordCount, h.handleCount, {}});
    require(valid.valid(), "remapped V2 chunk failed validation");
    outRecordCount = h.recordCount;
    outHandleCount = h.handleCount;
    return dst;
  }

  std::vector<unsigned char> readbackRt0() const {
    require(rt0Surface != nullptr, "missing RT0 surface");
    upper()->flush();
    core::ReadbackPixels px;
    require(upper()->readbackSurface({.source = rt0Surface->obj->handle()}, px),
            "readbackSurface RT0 failed");
    require(px.pitch >= rtWidth * 4u && px.bytes.size() >= px.pitch * rtHeight, "readback OOB");
    std::vector<unsigned char> out(rtWidth * rtHeight * 4u);
    for (std::uint32_t y = 0u; y < rtHeight; ++y) {
      std::memcpy(out.data() + y * rtWidth * 4u, px.bytes.data() + y * px.pitch, rtWidth * 4u);
    }
    return out;
  }

private:
  void createRtTextureAlias(std::uint64_t surfSyntheticId, std::uint64_t texSyntheticId) {
    D9CWireObjectIdentity texId{};
    D9CTexture* tex = dxmt9c_device_create_texture_shared(
        device, rtWidth, rtHeight, 1u, 1u /* D3DUSAGE_RENDERTARGET */, 21u /* A8R8G8B8 */,
        0u /* DEFAULT */, nullptr, &texId);
    require(tex != nullptr, "create RT texture failed");
    D9CWireObjectIdentity surfId{};
    D9CSurface* surf = dxmt9c_texture_get_surface_level(tex, 0u, &surfId);
    require(surf != nullptr, "get RT surface level 0 failed");
    ownedTextures.push_back(tex);
    ownedSurfaces.push_back(surf);
    if (surfSyntheticId == 2u) rt0Surface = surf;
    liveMap[texSyntheticId] = texId;
    liveMap[surfSyntheticId] = surfId;
  }

  void createDepthStencil(std::uint64_t syntheticId, bool discardDs) {
    D9CWireObjectIdentity dsId{};
    D9CSurface* ds = dxmt9c_device_create_depth_stencil(device, rtWidth, rtHeight, 75u, 0u, 0u,
                                                        discardDs ? 1u : 0u, nullptr, &dsId);
    require(ds != nullptr, "depth stencil create failed");
    ownedSurfaces.push_back(ds);
    liveMap[syntheticId] = dsId;
  }

  void createOcclusionQuery(std::uint64_t syntheticId) {
    D9CWireObjectIdentity qId{};
    D9CQuery* q =
        dxmt9c_device_create_query(device, 9u /* D3DQUERYTYPE_OCCLUSION */, &qId, nullptr);
    require(q != nullptr, "create occlusion query failed");
    ownedQueries.push_back(q);
    liveMap[syntheticId] = qId;
  }

  void createPatternTexture(std::uint64_t syntheticId, std::uint32_t rgba) {
    constexpr std::uint32_t kTexSize = 64u;
    D9CWireObjectIdentity texId{};
    D9CTexture* tex = dxmt9c_device_create_texture_shared(
        device, kTexSize, kTexSize, 1u, 0u, 21u /* A8R8G8B8 */, 1u /* MANAGED */, nullptr, &texId);
    require(tex != nullptr, "create pattern texture failed");
    D9CLockedRect locked{};
    require(dxmt9c_texture_lock_rect(tex, 0u, &locked, nullptr, 0u) == 0 && locked.bits != nullptr,
            "texture lock failed");
    for (std::uint32_t y = 0u; y < kTexSize; ++y) {
      auto* row = reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(locked.bits) +
                                                   y * static_cast<std::size_t>(locked.pitch));
      for (std::uint32_t x = 0u; x < kTexSize; ++x)
        row[x] = rgba ^ ((x ^ y) * 0x010101u);
    }
    require(dxmt9c_texture_unlock_rect(tex, 0u) == 0, "texture unlock failed");
    ownedTextures.push_back(tex);
    liveMap[syntheticId] = texId;
  }

  void createVertexBuffer(std::uint64_t syntheticId, float bias) {
    constexpr std::uint32_t kVbBytes = 4096u;
    D9CWireObjectIdentity vbId{};
    D9CBuffer* vb = dxmt9c_device_create_vertex_buffer_shared(device, kVbBytes, 0u, 0x002u,
                                                              1u /* MANAGED */, nullptr, &vbId);
    require(vb != nullptr, "create VB failed");
    void* ptr = nullptr;
    require(dxmt9c_buffer_lock(vb, 0u, kVbBytes, &ptr, 0u) == 0 && ptr != nullptr,
            "VB lock failed");
    auto* verts = static_cast<Vertex3*>(ptr);
    const std::size_t count = kVbBytes / sizeof(Vertex3);
    const std::array<Vertex3, 3> tri{{
        {-0.75f + bias, -0.75f, 0.5f},
        {0.75f - bias, -0.75f, 0.5f},
        {0.0f, 0.75f - bias, 0.5f},
    }};
    for (std::size_t i = 0u; i < count; ++i)
      verts[i] = tri[i % tri.size()];
    require(dxmt9c_buffer_unlock(vb) == 0, "VB unlock failed");
    ownedBuffers.push_back(vb);
    liveMap[syntheticId] = vbId;
  }

  void createIndexBuffer(std::uint64_t syntheticId) {
    constexpr std::uint32_t kIbBytes = 1024u;
    D9CWireObjectIdentity ibId{};
    D9CBuffer* ib = dxmt9c_device_create_index_buffer_shared(device, kIbBytes, 0u, 101u,
                                                             1u /* MANAGED */, nullptr, &ibId);
    require(ib != nullptr, "create IB failed");
    void* ptr = nullptr;
    require(dxmt9c_buffer_lock(ib, 0u, kIbBytes, &ptr, 0u) == 0 && ptr != nullptr,
            "IB lock failed");
    auto* idx = static_cast<std::uint16_t*>(ptr);
    const std::size_t count = kIbBytes / sizeof(std::uint16_t);
    for (std::size_t i = 0u; i < count; ++i)
      idx[i] = static_cast<std::uint16_t>(i % 3u);
    require(dxmt9c_buffer_unlock(ib) == 0, "IB unlock failed");
    ownedBuffers.push_back(ib);
    liveMap[syntheticId] = ibId;
  }

  void createVsVariant(std::uint64_t syntheticId, std::uint32_t variant) {
    std::vector<std::uint32_t> words = {
        0xFFFE0300u, d3dInst(31u, 2u), 0x80000000u,      d3dDst(1u, 0u), d3dInst(31u, 2u),
        0x80000000u, d3dDst(6u, 0u),   d3dInst(31u, 2u), 0x80000005u,    d3dDst(6u, 1u),
    };
    if (variant == 1u) {
      words.insert(words.end(), {
                                    d3dInst(81u, 5u),
                                    d3dDst(2u, 31u),
                                    f32Bits(0.0f),
                                    f32Bits(0.0f),
                                    f32Bits(0.0f),
                                    f32Bits(0.0f),
                                    d3dInst(2u, 3u),
                                    d3dDst(6u, 0u),
                                    d3dSrc(1u, 0u),
                                    d3dSrc(2u, 31u),
                                    d3dInst(1u, 2u),
                                    d3dDst(6u, 1u),
                                    d3dSrc(1u, 0u),
                                });
    } else if (variant >= 2u) {
      words.insert(words.end(), {
                                    d3dInst(81u, 5u),
                                    d3dDst(2u, 31u),
                                    f32Bits(0.01f * static_cast<float>(variant)),
                                    f32Bits(0.0f),
                                    f32Bits(0.0f),
                                    f32Bits(0.0f),
                                    d3dInst(1u, 2u),
                                    d3dDst(6u, 0u),
                                    d3dSrc(1u, 0u),
                                    d3dInst(2u, 3u),
                                    d3dDst(6u, 1u),
                                    d3dSrc(1u, 0u),
                                    d3dSrc(2u, 31u),
                                });
    } else {
      words.insert(words.end(), {
                                    d3dInst(1u, 2u),
                                    d3dDst(6u, 0u),
                                    d3dSrc(1u, 0u),
                                    d3dInst(1u, 2u),
                                    d3dDst(6u, 1u),
                                    d3dSrc(1u, 0u),
                                });
    }
    words.push_back(0x0000FFFFu);
    D9CWireObjectIdentity id{};
    D9CShader* sh = dxmt9c_device_create_vertex_shader(device, words.data(), &id);
    require(sh != nullptr, "create vertex shader failed");
    ownedShaders.push_back(sh);
    liveMap[syntheticId] = id;
  }

  void createPsVariant(std::uint64_t syntheticId, std::uint32_t variant) {
    std::vector<std::uint32_t> words = {
        0xFFFF0300u,      d3dInst(31u, 2u), 0x80000005u,     d3dDst(1u, 0u),
        d3dInst(31u, 2u), 0x90000000u,      d3dDst(10u, 0u),
    };
    if (variant >= 1u) {
      const float bias = variant == 1u ? 0.0625f : 0.01f * static_cast<float>(variant);
      words.insert(words.end(), {
                                    d3dInst(81u, 5u),
                                    d3dDst(2u, 31u),
                                    f32Bits(bias),
                                    f32Bits(0.0f),
                                    f32Bits(0.0f),
                                    f32Bits(0.0f),
                                });
    }
    words.insert(words.end(), {d3dInst(66u, 3u), d3dDst(0u, 0u), d3dSrc(1u, 0u), d3dSrc(10u, 0u)});
    if (variant >= 1u) {
      words.insert(words.end(), {d3dInst(2u, 3u), d3dDst(8u, 0u), d3dSrc(0u, 0u), d3dSrc(2u, 31u)});
    } else {
      words.insert(words.end(), {d3dInst(1u, 2u), d3dDst(8u, 0u), d3dSrc(0u, 0u)});
    }
    words.push_back(0x0000FFFFu);
    D9CWireObjectIdentity id{};
    D9CShader* sh = dxmt9c_device_create_pixel_shader(device, words.data(), &id);
    require(sh != nullptr, "create pixel shader failed");
    ownedShaders.push_back(sh);
    liveMap[syntheticId] = id;
  }

  void createPsFromWords(std::uint64_t syntheticId, const std::vector<std::uint32_t>& words) {
    D9CWireObjectIdentity id{};
    D9CShader* sh = dxmt9c_device_create_pixel_shader(device, words.data(), &id);
    require(sh != nullptr, "create ps_3_0 subpass shader failed");
    ownedShaders.push_back(sh);
    liveMap[syntheticId] = id;
  }

  void createPsMrtGBuf(std::uint64_t syntheticId) {
    createPsFromWords(
        syntheticId,
        {
            0xFFFF0300u,    d3dInst(81u, 5u), d3dDst(2u, 0u),   f32Bits(0.5f),   f32Bits(0.25f),
            f32Bits(0.75f), f32Bits(1.0f),    d3dInst(81u, 5u), d3dDst(2u, 1u),  f32Bits(0.5f),
            f32Bits(1.0f),  f32Bits(0.5f),    f32Bits(1.0f),    d3dInst(1u, 2u), d3dDst(8u, 0u),
            d3dSrc(2u, 0u), d3dInst(1u, 2u),  d3dDst(8u, 1u),   d3dSrc(2u, 1u),  0x0000FFFFu,
        });
  }

  void createPsDualSampleMul(std::uint64_t syntheticId) {
    createPsFromWords(
        syntheticId,
        {
            0xFFFF0300u,      d3dInst(31u, 2u), 0x80000005u,      d3dDst(1u, 0u),  d3dInst(31u, 2u),
            0x90000000u,      d3dDst(10u, 0u),  d3dInst(31u, 2u), 0x90000000u,     d3dDst(10u, 1u),
            d3dInst(66u, 3u), d3dDst(0u, 0u),   d3dSrc(1u, 0u),   d3dSrc(10u, 0u), d3dInst(66u, 3u),
            d3dDst(0u, 1u),   d3dSrc(1u, 0u),   d3dSrc(10u, 1u),  d3dInst(5u, 3u), d3dDst(0u, 0u),
            d3dSrc(0u, 0u),   d3dSrc(0u, 1u),   d3dInst(1u, 2u),  d3dDst(8u, 0u),  d3dSrc(0u, 0u),
            0x0000FFFFu,
        });
  }

  void createPsSampleAddConst(std::uint64_t syntheticId) {
    createPsFromWords(
        syntheticId,
        {
            0xFFFF0300u,      d3dInst(81u, 5u), d3dDst(2u, 0u),   f32Bits(0.125f),  f32Bits(0.25f),
            f32Bits(0.0625f), f32Bits(0.0f),    d3dInst(31u, 2u), 0x80000005u,      d3dDst(1u, 0u),
            d3dInst(31u, 2u), 0x90000000u,      d3dDst(10u, 0u),  d3dInst(66u, 3u), d3dDst(0u, 0u),
            d3dSrc(1u, 0u),   d3dSrc(10u, 0u),  d3dInst(2u, 3u),  d3dDst(0u, 0u),   d3dSrc(0u, 0u),
            d3dSrc(2u, 0u),   d3dInst(1u, 2u),  d3dDst(8u, 0u),   d3dSrc(0u, 0u),   0x0000FFFFu,
        });
  }

  void createVertexDecl(std::uint64_t syntheticId) {
    const std::array<D9CVertexElement, 2> elems{{
        {0u, 0u, 2u /* FLOAT3 */, 0u, 0u /* POSITION */, 0u},
        {0xFFu, 0u, 17u /* UNUSED */, 0u, 0u, 0u},
    }};
    D9CWireObjectIdentity id{};
    D9CVertexDecl* decl = dxmt9c_device_create_vertex_declaration(device, elems.data(), &id);
    require(decl != nullptr, "create vertex decl failed");
    ownedDecls.push_back(decl);
    liveMap[syntheticId] = id;
  }

  void buildInitChunk() {
    std::vector<D9CCommandChunkWireHandleEntry> handles;
    auto pushH = [&](std::uint64_t syn) -> std::uint32_t {
      const auto& id = liveMap.at(syn);
      handles.push_back({id.kind, id.generation, id.objectId});
      return static_cast<std::uint32_t>(handles.size() - 1u);
    };
    const std::uint32_t hTex = pushH(11u);
    const std::uint32_t hVb = pushH(10u);
    const std::uint32_t hVs = pushH(16u);
    const std::uint32_t hPs = pushH(18u);
    const std::uint32_t hIb = pushH(14u);
    const std::uint32_t hRt = pushH(2u);
    const std::uint32_t hDs = pushH(8u);

    std::vector<SectionSpec> secs;
    SectionSpec rs{
        D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, sizeof(D9CCommandChunkWireRenderState), 4u, {}};
    for (const auto& pair : std::array<D9CCommandChunkWireRenderState, 4>{
             {{7u, 1u}, {14u, 1u}, {22u, 1u}, {174u, 0u}}}) {
      appendBytes(rs.bytes, pair);
    }
    secs.push_back(std::move(rs));
    secs.push_back(makeSection(D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                               D9CCommandChunkWireTextureBinding{0u, 1u, hTex, 0u}));
    secs.push_back(makeSection(D9C_COMMAND_CHUNK_SECTION_STREAM,
                               D9CCommandChunkWireStreamBinding{0u, 1u, hVb, 0u, 12u, 1u, 0u}));
    SectionSpec shSec{
        D9C_COMMAND_CHUNK_SECTION_SHADER, sizeof(D9CCommandChunkWireShaderBinding), 2u, {}};
    appendBytes(shSec.bytes, D9CCommandChunkWireShaderBinding{0u, 1u, hVs, 0u});
    appendBytes(shSec.bytes, D9CCommandChunkWireShaderBinding{1u, 1u, hPs, 0u});
    secs.push_back(std::move(shSec));
    secs.push_back(makeSection(
        D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
        D9CCommandChunkWireVertexInput{1u, 0u, 0x002u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX}));
    secs.push_back(makeSection(D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER,
                               D9CCommandChunkWireIndexBinding{1u, hIb}));
    secs.push_back(makeSection(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
                               D9CCommandChunkWireRenderTargetBinding{0u, 1u, hRt, 0u}));
    secs.push_back(makeSection(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
                               D9CCommandChunkWireDepthStencilBinding{1u, hDs}));
    secs.push_back(makeSection(D9C_COMMAND_CHUNK_SECTION_VIEWPORT,
                               D9CViewport{0u, 0u, rtWidth, rtHeight, 0.0f, 1.0f}));
    secs.push_back(makeSection(
        D9C_COMMAND_CHUNK_SECTION_SCISSOR,
        D9CRect{0, 0, static_cast<std::int32_t>(rtWidth), static_cast<std::int32_t>(rtHeight)}));
    const auto applyPayload = makeApplyStatePayload(std::move(secs));

    const D9CCommandChunkWireClear clearRec{7u, 0xFF102030u, 1.0f,
                                            0u, 0u,          sizeof(D9CCommandChunkWireClear)};
    std::vector<std::byte> clearPayload;
    appendBytes(clearPayload, clearRec);

    const std::uint32_t clearOff = static_cast<std::uint32_t>(applyPayload.size());
    const std::uint32_t arenaSize =
        static_cast<std::uint32_t>(applyPayload.size() + clearPayload.size());

    const std::uint32_t recTableOff = sizeof(D9CCommandChunkWireHeader);
    const std::uint32_t hdlTableOff =
        recTableOff + 2u * static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireRecordHeader));
    const std::uint32_t arenaOff =
        hdlTableOff + static_cast<std::uint32_t>(handles.size() * sizeof(handles[0]));

    const D9CCommandChunkWireHeader hdr{
        D9C_COMMAND_CHUNK_WIRE_VERSION,
        sizeof(D9CCommandChunkWireHeader),
        sizeof(D9CCommandChunkWireRecordHeader),
        sizeof(D9CCommandChunkWireHandleEntry),
        recTableOff,
        2u,
        hdlTableOff,
        static_cast<std::uint32_t>(handles.size()),
        arenaOff,
        arenaSize,
        0u,
        0u,
    };
    const D9CCommandChunkWireRecordHeader r0{D9C_COMMAND_RECORD_APPLY_STATE,
                                             0u,
                                             0u,
                                             static_cast<std::uint32_t>(applyPayload.size()),
                                             0u,
                                             static_cast<std::uint32_t>(handles.size()),
                                             0u,
                                             0u};
    const D9CCommandChunkWireRecordHeader r1{D9C_COMMAND_RECORD_CLEAR,
                                             0u,
                                             clearOff,
                                             static_cast<std::uint32_t>(clearPayload.size()),
                                             static_cast<std::uint32_t>(handles.size()),
                                             0u,
                                             0u,
                                             0u};
    initBlob.clear();
    appendBytes(initBlob, hdr);
    appendBytes(initBlob, r0);
    appendBytes(initBlob, r1);
    for (const auto& he : handles)
      appendBytes(initBlob, he);
    initBlob.insert(initBlob.end(), applyPayload.begin(), applyPayload.end());
    initBlob.insert(initBlob.end(), clearPayload.begin(), clearPayload.end());
    initRecords = 2u;
    initHandles = static_cast<std::uint32_t>(handles.size());
    require(d3d9::validateCommandChunk(initBlob,
                                       {D9C_COMMAND_CHUNK_VERSION, initRecords, initHandles, {}})
                .valid(),
            "init chunk invalid");
  }
};

struct SampleTimings {
  double submitNs = 0.0;
  double encodeNs = 0.0;
  double elapsedNs = 0.0;
  double gpuNs = 0.0;
  std::uint64_t gpuSamples = 0u;
};

std::size_t parseCount(const std::string& text, bool allowZero, std::size_t maxValue = 100000) {
  require(!text.empty() && text.find_first_not_of("0123456789") == std::string::npos,
          "invalid count");
  const auto n = std::stoull(text);
  require(n <= maxValue && (allowZero || n > 0u), "count out of range");
  return n;
}

PassLoweringMode parseLowering(const std::string& text) {
  if (text == "tbdr") return PassLoweringMode::Tbdr;
  if (text == "conservative") return PassLoweringMode::Conservative;
  throw std::runtime_error("invalid pass-lowering mode: " + text);
}

}  // namespace

int main(int argc, char** argv) {
  try {
    (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    std::string manifest = DXMT9_BENCH_SOURCE_ROOT "/benchmarks/seeds/pbt/MANIFEST.toml";
    std::string selection, passLowering = "tbdr", compare = "none", output;
    std::size_t batch = 1u, warmup = 5u, iters = 15u, rounds = 4u;
    std::uint32_t rtWidth = 1280u, rtHeight = 720u;
    bool discardDs = false, skipPixelCheck = false;

    for (int i = 1; i < argc; ++i) {
      const std::string flag = argv[i];
      if (flag == "--help") {
        std::cout << "dxmt9-bench-gpu [--manifest PATH] [--seed ID|PATH]\n"
                     "  [--pass-lowering tbdr|conservative] [--compare none|lowering]\n"
                     "  [--batch N] [--warmup N] [--iters N] [--rounds N]\n"
                     "  [--rt-width N] [--rt-height N] [--discard-ds] [--skip-pixel-check] "
                     "[--output JSONL]\n";
        return 0;
      }
      if (flag == "--discard-ds") {
        discardDs = true;
        continue;
      }
      if (flag == "--skip-pixel-check") {
        skipPixelCheck = true;
        continue;
      }
      require(i + 1 < argc, "missing option value");
      const std::string value = argv[++i];
      if (flag == "--manifest")
        manifest = value;
      else if (flag == "--seed")
        selection = value;
      else if (flag == "--pass-lowering")
        passLowering = value;
      else if (flag == "--compare")
        compare = value;
      else if (flag == "--batch")
        batch = parseCount(value, false, 1000u);
      else if (flag == "--warmup")
        warmup = parseCount(value, true, 10000u);
      else if (flag == "--iters")
        iters = parseCount(value, false, 10000u);
      else if (flag == "--rounds")
        rounds = parseCount(value, false, 10000u);
      else if (flag == "--rt-width")
        rtWidth = static_cast<std::uint32_t>(parseCount(value, false, 4096u));
      else if (flag == "--rt-height")
        rtHeight = static_cast<std::uint32_t>(parseCount(value, false, 4096u));
      else if (flag == "--output")
        output = value;
      else
        throw std::runtime_error("unknown option: " + flag);
    }
    require(compare == "none" || compare == "lowering", "invalid --compare mode");
    require(compare == "none" || rounds % 4u == 0u,
            "--compare lowering requires rounds divisible by 4 (ABBA)");

    mach_timebase_info_data_t timebase{};
    require(mach_timebase_info(&timebase) == KERN_SUCCESS && timebase.denom != 0u, "no mach timer");

    std::ofstream file;
    if (!output.empty()) {
      file.open(output);
      require(bool(file), "cannot open output");
    }
    std::ostream& out = output.empty() ? std::cout : file;
    out << std::setprecision(12);

    struct ActiveLane {
      std::string laneName;
      std::string loweringName;
      std::unique_ptr<GpuFixture> fixture;
    };
    std::vector<ActiveLane> lanes;
    if (compare == "lowering") {
      lanes.push_back({"conservative", "conservative",
                       std::make_unique<GpuFixture>(PassLoweringMode::Conservative, rtWidth,
                                                    rtHeight, discardDs)});
      lanes.push_back(
          {"tbdr", "tbdr",
           std::make_unique<GpuFixture>(PassLoweringMode::Tbdr, rtWidth, rtHeight, discardDs)});
    } else {
      lanes.push_back({"direct-wire-gpu", passLowering,
                       std::make_unique<GpuFixture>(parseLowering(passLowering), rtWidth, rtHeight,
                                                    discardDs)});
    }

    for (const auto& seed : bench::loadSeeds(manifest, selection)) {
      std::vector<std::vector<std::byte>> remappedBlobs(lanes.size());
      std::vector<D9CCommandChunk> chunks(lanes.size());
      std::vector<PassLoweringStats> preStats(lanes.size());
      std::vector<std::vector<unsigned char>> prePixels(lanes.size());
      const std::uint64_t errBeforePrecheck = perf::readRenderPassAndGpuStats()[2];
      const bool checkPixels = (compare == "lowering" && !skipPixelCheck);

      // Untimed precheck: remap handles, run 1 chunk, capture PassLoweringStats & verify RT0 pixels.
      for (std::size_t li = 0u; li < lanes.size(); ++li) {
        @autoreleasepool {
          auto& fx = *lanes[li].fixture;
          fx.submitInitAndClear();
          std::uint32_t recCount = 0u, hdlCount = 0u;
          remappedBlobs[li] = fx.remapChunk(seed.bytes, recCount, hdlCount);
          chunks[li] = {
              D9C_COMMAND_CHUNK_VERSION,
              recCount,
              static_cast<std::uint32_t>(remappedBlobs[li].size()),
              wireAddress(remappedBlobs[li].data()),
              hdlCount,
              {},
          };
          fx.queue().resetPassLoweringStatsForTest();
          require(dxmt9c_device_commit_chunk(fx.device, &chunks[li]) == 0,
                  "precheck commit_chunk failed");
          require(d3d9::drainDirectQueue(fx.device), "precheck drainDirectQueue failed");
          preStats[li] = fx.queue().passLoweringStatsForTest();
          if (checkPixels) prePixels[li] = fx.readbackRt0();
        }
      }
      require(perf::readRenderPassAndGpuStats()[2] == errBeforePrecheck,
              "Metal GPU command buffer error during precheck");
      if (checkPixels) {
        require(prePixels[0] == prePixels[1],
                ("RT0 pixel parity mismatch between conservative and tbdr for seed " + seed.seed_id)
                    .c_str());
      }

      // Warm-up passes (excluded from timing).
      for (std::size_t li = 0u; li < lanes.size(); ++li) {
        auto& fx = *lanes[li].fixture;
        for (std::size_t w = 0u; w < warmup; ++w) {
          @autoreleasepool {
            for (std::size_t b = 0u; b < batch; ++b) {
              require(dxmt9c_device_commit_chunk(fx.device, &chunks[li]) == 0,
                      "warmup commit failed");
            }
            require(d3d9::drainDirectQueue(fx.device), "warmup drain failed");
          }
        }
      }

      const double ticksToNs =
          static_cast<double>(timebase.numer) / static_cast<double>(timebase.denom);
      std::vector<SampleTimings> samples(iters);

      for (std::size_t round = 0u; round < rounds; ++round) {
        const std::size_t li =
            (lanes.size() == 1u) ? 0u : ((round % 4u == 0u || round % 4u == 3u) ? 0u : 1u);
        auto& fx = *lanes[li].fixture;
        const std::uint64_t errBeforeRound = perf::readRenderPassAndGpuStats()[2];
        for (std::size_t i = 0u; i < iters; ++i) {
          @autoreleasepool {
            const auto gpuBefore = fx.queue().gpuExecutionStatsForTest();
            const std::uint64_t t0 = mach_absolute_time();
            for (std::size_t b = 0u; b < batch; ++b) {
              require(dxmt9c_device_commit_chunk(fx.device, &chunks[li]) == 0,
                      "timed commit_chunk failed");
            }
            const std::uint64_t t1 = mach_absolute_time();
            fx.queue().directEncodeQueue().requestFlush();
            require(fx.queue().directEncodeQueue().waitDrained(), "encode waitDrained failed");
            const std::uint64_t t2 = mach_absolute_time();
            require(d3d9::drainDirectQueue(fx.device), "GPU drain failed");
            const std::uint64_t t3 = mach_absolute_time();
            const auto gpuAfter = fx.queue().gpuExecutionStatsForTest();
            samples[i] = {
                static_cast<double>(t1 - t0) * ticksToNs,
                static_cast<double>(t2 - t0) * ticksToNs,
                static_cast<double>(t3 - t0) * ticksToNs,
                static_cast<double>(gpuAfter.totalGpuNs - gpuBefore.totalGpuNs),
                gpuAfter.samples - gpuBefore.samples,
            };
            require(samples[i].elapsedNs > 0.0, "nonpositive GPU elapsed_ns");
          }
        }
        const std::uint64_t gpuErrors = perf::readRenderPassAndGpuStats()[2] - errBeforeRound;
        require(gpuErrors == 0u, "Metal GPU command buffer error during timed round");

        const double totalRecords =
            static_cast<double>(seed.record_count) * static_cast<double>(batch);
        const double totalDraws = static_cast<double>(seed.draw_count) * static_cast<double>(batch);
        const char* qualification = (compare == "lowering")
                                        ? "observer-off-native-metal4-gpu-policy-abba"
                                        : "observer-off-native-metal4-gpu";
        const auto& st = preStats[li];
        for (std::size_t i = 0u; i < iters; ++i) {
          const double ns = samples[i].elapsedNs;
          out << "{\"scenario\":\"direct_metal4_gpu\""
              << ",\"lane\":" << quote(lanes[li].laneName)
              << ",\"qualification\":" << quote(qualification)
              << ",\"pass_lowering\":" << quote(lanes[li].loweringName)
              << ",\"rt_width\":" << rtWidth << ",\"rt_height\":" << rtHeight
              << ",\"seed_id\":" << quote(seed.seed_id) << ",\"seed_sha256\":" << quote(seed.sha256)
              << ",\"campaign_id\":" << quote(seed.campaign_id)
              << ",\"source\":" << quote(seed.source)
              << ",\"workload_class\":" << quote(seed.workload_class)
              << ",\"seed\":" << quote(seed.path.string()) << ",\"round\":" << round
              << ",\"sample\":" << i << ",\"iterations\":" << batch << ",\"elapsed_ns\":" << ns
              << ",\"submit_ns\":" << samples[i].submitNs
              << ",\"encode_ns\":" << samples[i].encodeNs << ",\"gpu_ns\":" << samples[i].gpuNs
              << ",\"gpu_samples\":" << samples[i].gpuSamples
              << ",\"record_count\":" << seed.record_count << ",\"draw_count\":" << seed.draw_count
              << ",\"draws_per_sec\":" << (totalDraws * 1e9 / ns)
              << ",\"ns_per_record\":" << (ns / totalRecords)
              << ",\"ns_per_draw\":" << (ns / totalDraws) << ",\"gpu_errors\":" << gpuErrors
              << ",\"pixel_parity_checked\":" << (checkPixels ? "true" : "false")
              << ",\"opened_passes\":" << st.openedPasses
              << ",\"discarded_color_stores\":" << st.discardedColorStores
              << ",\"discarded_depth_stores\":" << st.discardedDepthStores
              << ",\"discarded_stencil_stores\":" << st.discardedStencilStores
              << ",\"fused_subpasses\":" << st.fusedSubpasses
              << ",\"elided_subpass_stores\":" << st.elidedSubpassStores
              << ",\"subpass_blocked_uma_const_islands\":" << st.subpassBlockedUmaConstIslands
              << ",\"fullscreen_overwrite_dont_care_loads\":" << st.fullscreenOverwriteDontCareLoads
              << ",\"memoryless_surfaces_created\":" << st.memorylessSurfacesCreated
              << ",\"counter_scope\":\"separate-metal4-gpu-precheck\""
              << ",\"allocation_scope\":\"unmeasured-metal-driver\"}\n";
        }
      }
    }
    require(bool(out), "output write failed");
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "dxmt9-bench-gpu: " << e.what() << '\n';
    return 1;
  }
}
