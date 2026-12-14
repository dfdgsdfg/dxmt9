#import <Metal/Metal.h>
#import <objc/runtime.h>

#include "dxmt9_direct_metal_backend_internal.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "dxmt9_direct_wire_error.hpp"
#include "dxmt9_direct_wire_draw_adapter.hpp"
#include "shader/dxmt9_draw_state.hpp"
#include "shader/dxmt9_ffp_shaders.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_translator.hpp"
#include "shader/dxmt9_draw_shader.hpp"
#include "shader/dxmt9_shader_sources.hpp"
#include "shader/dxmt9_vs_const_banks.hpp"
#include "d3d9_uma_const_ring.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_perf_counters_internal.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>

namespace dxmt9::direct_wire {
// Native oracle seam: keep the production diagnostics interfaces unchanged.
__attribute__((visibility("default"))) std::array<std::uint64_t, 2>
directWireUniformUploadBytesForTest() noexcept {
  const auto& counters = perf::detail::counters();
  return {counters.uniformVsConstsBytes.load(std::memory_order_relaxed),
          counters.uniformPsConstsBytes.load(std::memory_order_relaxed)};
}
__attribute__((visibility("default"))) std::array<std::uint64_t, 3>
directWireRenderPassAndGpuStatsForTest() noexcept {
  const auto& counters = perf::detail::counters();
  return {counters.renderPassBegin.load(std::memory_order_relaxed),
          counters.gpuCommandBufferTimeSamples.load(std::memory_order_relaxed),
          counters.gpuCommandBufferErrors.load(std::memory_order_relaxed)};
}
__attribute__((visibility("default"))) bool directWireVerifyDirectPsoKeyParityForTest() noexcept {
  using namespace dxmt9::core;
  using namespace dxmt9::pipeline;
  DirectEncodeState s;
  s.bindToCurrentThread();

  auto checkParity = [&](const ShaderRef& vs, const ShaderRef& ps, u32 fvf,
                         std::array<u32, 4> colorFmts, u32 depthFmt, u32 stencilFmt,
                         u32 sampleCount, std::array<std::uint8_t, 20> texShapes) -> bool {
    const u32 clipMask = s.renderStates[RS_CLIPPING] ? s.renderStates[RS_CLIP_PLANE_ENABLE] : 0u;
    DrawShaderLayoutContext layout{};
    layout.vertexDecl.fvf = fvf;
    layout.vertexShader = vs;
    layout.pixelShader = ps;
    layout.clipPlaneMask = clipMask;
    for (unsigned i = 0; i < kMaxStreams; ++i) {
      layout.vertexDecl.streams[i].offset = s.streams[i].offset;
      layout.vertexDecl.streams[i].stride = s.streams[i].stride;
    }
    FlatDrawStateRecord hot{};
    constexpr u32 renderKeys[]{
        7,   8,   9,   14,  15,  16,  19,  20,  22,  23,  24,  25,  26,  27,  28,  29,  34,
        35,  36,  37,  38,  48,  52,  53,  54,  55,  56,  57,  58,  59,  60,  128, 129, 130,
        131, 132, 133, 134, 135, 136, 137, 139, 140, 141, 142, 143, 145, 146, 147, 148, 151,
        152, 154, 155, 156, 157, 158, 159, 160, 161, 162, 163, 166, 167, 168, 170, 171, 172,
        173, 174, 175, 176, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190,
        191, 192, 193, 194, 195, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207, 208, 209};
    for (auto i : renderKeys) {
      hot.renderStates.entries[hot.renderStates.count++] = {i, s.renderStates[i]};
    }
    for (unsigned i = 0; i < kMaxTextureStages; ++i) {
      auto& target = hot.textureStageStates[i];
      for (u32 j = 1; j < s.textureStageStates[i].size(); ++j) {
        if (j != 12) target.entries[target.count++] = {j, s.textureStageStates[i][j]};
      }
      const auto shape = texShapes[i];
      const auto texType =
          (shape & 1u) != 0u ? static_cast<TextureType>((shape >> 1) & 0x7u) : TextureType::TwoD;
      target.entries[target.count++] = {TSS_TEXTURE_TYPE, static_cast<u32>(texType)};
    }
    for (unsigned i = 0; i < kMaxTextures; ++i) {
      hot.textures[i] = s.textures[i];
      if (s.textures[i]) hot.textureMask |= 1u << i;
      auto& samp = hot.samplerStates[i];
      for (u32 j = 1; j < s.samplerStates[i].size(); ++j) {
        samp.entries[samp.count++] = {j, s.samplerStates[i][j]};
      }
    }
    hot.clipPlaneMask = clipMask;
    hot.colorAttachments[0].sampleCount = sampleCount;
    FlatDrawStateView view{&hot, &layout};
    auto blend = dxmt9::pipeline::detail::makeBlendAttachmentKeys(view);
    for (unsigned i = 0; i < 4; ++i) {
      blend[i].pixelFormat = colorFmts[i];
      blend[i] = dxmt9::pipeline::detail::canonicalizeBlendAttachmentKey(blend[i]);
    }
    const auto expected = makeShaderVariantKey(view, colorFmts, blend, depthFmt, stencilFmt, false);

    const auto decodedLayout = vs.isFfpVertex()
                                   ? dxmt9::ffp::decodeFixedFunctionVertexLayout(layout.vertexDecl)
                                   : std::optional<dxmt9::ffp::FixedFunctionVertexLayout>{};
    const u64 declHash =
        decodedLayout ? decodedLayout->hash : dxmt9::ffp::hashVertexDeclaration(layout.vertexDecl);
    DirectShaderVariantKeyInput input{};
    input.renderStates = s.renderStates;
    input.samplerStates = &s.samplerStates;
    input.boundTexShapes = &texShapes;
    input.nonNullTextureMask = s.nonNullTextureMask;
    input.vertexShader = vs;
    input.pixelShader = ps;
    input.declLayoutHash = declHash;
    input.fvf = fvf;
    input.clipPlaneMask = clipMask;
    input.depthFormat = depthFmt;
    input.stencilFormat = stencilFmt;
    input.sampleCount = sampleCount;
    input.colorFormats = colorFmts;
    input.forceTextureWhiteOverride = false;
    const auto actual = makeDirectShaderVariantKey(input);
    return actual == expected;
  };

  ShaderRef progVs{};
  progVs.payload = ShaderRef::BytecodePayload{};
  progVs.hash = 0x1122334455667788ull;
  ShaderRef progPs{};
  progPs.payload = ShaderRef::BytecodePayload{};
  progPs.hash = 0x8877665544332211ull;
  std::array<std::uint8_t, 20> shapes{};
  shapes[0] = 1u | (static_cast<std::uint8_t>(TextureType::Cube) << 1);
  shapes[2] = 1u | (static_cast<std::uint8_t>(TextureType::TwoD) << 1);
  s.nonNullTextureMask = 0x5u;
  s.textures[0] = Handle{10};
  s.textures[2] = Handle{11};
  s.renderStates[RS_ALPHABLEND_ENABLE] = 1u;
  s.renderStates[RS_SEPARATE_ALPHA_BLEND_ENABLE] = 1u;
  s.renderStates[RS_SRC_BLEND] = static_cast<u32>(BlendFactor::BothSrcAlpha);
  s.renderStates[RS_DEST_BLEND] = static_cast<u32>(BlendFactor::InvSrcAlpha);
  s.renderStates[RS_SRC_BLEND_ALPHA] = static_cast<u32>(BlendFactor::One);
  s.renderStates[RS_DEST_BLEND_ALPHA] = static_cast<u32>(BlendFactor::Zero);
  s.renderStates[RS_COLOR_WRITE_ENABLE1] = 0x7u;
  s.renderStates[RS_FOG_ENABLE] = 1u;
  s.renderStates[RS_FOG_TABLE_MODE] = static_cast<u32>(FogMode::Linear);
  s.renderStates[RS_ALPHA_TEST_ENABLE] = 1u;
  s.renderStates[RS_ADAPTIVETESS_Y] = kFourCcAtoc;
  s.renderStates[RS_CLIPPING] = 1u;
  s.renderStates[RS_CLIP_PLANE_ENABLE] = 0x3u;
  s.samplerStates[1][SAMP_MIPMAP_LOD_BIAS] = std::bit_cast<u32>(-1.5f);
  if (!checkParity(progVs, progPs, 0x102u, {87u, 87u, 0u, 0u}, 70u, 70u, 4u, shapes)) return false;

  s.reset();
  FfpVertexKey vk{};
  vk.lightingEnabled = true;
  vk.hash = 0xaaaa111122223333ull;
  ShaderRef ffpVs = ShaderRef::makeFfpVertex(vk.hash, vk);
  FfpPixelKey pk{};
  pk.stages[0].colorOp = static_cast<u32>(TextureOp::Modulate);
  pk.hash = 0xbbbb111122223333ull;
  ShaderRef ffpPs = ShaderRef::makeFfpPixel(pk.hash, pk);
  s.nonNullTextureMask = 0x1u;
  s.textures[0] = Handle{10};
  return checkParity(ffpVs, ffpPs, 0x102u, {87u, 0u, 0u, 0u}, 70u, 0u, 1u, shapes);
}

namespace {
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using namespace core;

struct DirectRenderEncoder {
  using SetAddrImp = void (*)(id, SEL, MTLGPUAddress, NSUInteger);
  using SetAddrStrideImp = void (*)(id, SEL, MTLGPUAddress, NSUInteger, NSUInteger);
  using SetResIdImp = void (*)(id, SEL, MTLResourceID, NSUInteger);
  using SetPsoImp = void (*)(id, SEL, id);
  using SetDssImp = void (*)(id, SEL, id);
  using SetStencilRefImp = void (*)(id, SEL, uint32_t);
  using SetCullImp = void (*)(id, SEL, MTLCullMode);
  using SetViewportImp = void (*)(id, SEL, MTLViewport);
  using SetScissorImp = void (*)(id, SEL, MTLScissorRect);
  using DrawIndexedImp = void (*)(id, SEL, MTLPrimitiveType, NSUInteger, MTLIndexType,
                                  MTLGPUAddress, NSUInteger, NSUInteger, NSInteger, NSUInteger);
  using DrawPrimImp = void (*)(id, SEL, MTLPrimitiveType, NSUInteger, NSUInteger, NSUInteger,
                               NSUInteger);

  struct RenderEncImpCache {
    Class cls = nil;
    SEL selSetPso = nullptr;
    SEL selSetDss = nullptr;
    SEL selSetStencilRef = nullptr;
    SEL selSetCull = nullptr;
    SEL selSetViewport = nullptr;
    SEL selSetScissor = nullptr;
    SEL selDrawIndexed = nullptr;
    SEL selDrawPrim = nullptr;
    SetPsoImp impSetPso = nullptr;
    SetDssImp impSetDss = nullptr;
    SetStencilRefImp impSetStencilRef = nullptr;
    SetCullImp impSetCull = nullptr;
    SetViewportImp impSetViewport = nullptr;
    SetScissorImp impSetScissor = nullptr;
    DrawIndexedImp impDrawIndexed = nullptr;
    DrawPrimImp impDrawPrim = nullptr;

    void resolve(id enc) noexcept {
      if (!enc) return;
      Class c = object_getClass(enc);
      if (c == cls) return;
      cls = c;
      selSetPso = @selector(setRenderPipelineState:);
      selSetDss = @selector(setDepthStencilState:);
      selSetStencilRef = @selector(setStencilReferenceValue:);
      selSetCull = @selector(setCullMode:);
      selSetViewport = @selector(setViewport:);
      selSetScissor = @selector(setScissorRect:);
      selDrawIndexed = @selector(drawIndexedPrimitives:indexCount:indexType:indexBuffer:
                                 indexBufferLength:instanceCount:baseVertex:baseInstance:);
      selDrawPrim = @selector(drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:);
      impSetPso = reinterpret_cast<SetPsoImp>([enc methodForSelector:selSetPso]);
      impSetDss = reinterpret_cast<SetDssImp>([enc methodForSelector:selSetDss]);
      impSetStencilRef =
          reinterpret_cast<SetStencilRefImp>([enc methodForSelector:selSetStencilRef]);
      impSetCull = reinterpret_cast<SetCullImp>([enc methodForSelector:selSetCull]);
      impSetViewport = reinterpret_cast<SetViewportImp>([enc methodForSelector:selSetViewport]);
      impSetScissor = reinterpret_cast<SetScissorImp>([enc methodForSelector:selSetScissor]);
      impDrawIndexed = reinterpret_cast<DrawIndexedImp>([enc methodForSelector:selDrawIndexed]);
      impDrawPrim = reinterpret_cast<DrawPrimImp>([enc methodForSelector:selDrawPrim]);
    }
  };

  static RenderEncImpCache& renderEncImps() noexcept {
    static thread_local RenderEncImpCache cache;
    return cache;
  }

  struct ArgTableImpCache {
    Class cls = nil;
    SEL selSetAddr = nullptr;
    SEL selSetAddrStride = nullptr;
    SEL selSetTex = nullptr;
    SEL selSetSamp = nullptr;
    SetAddrImp impSetAddr = nullptr;
    SetAddrStrideImp impSetAddrStride = nullptr;
    SetResIdImp impSetTex = nullptr;
    SetResIdImp impSetSamp = nullptr;

    void resolve(id tbl) noexcept {
      if (!tbl) return;
      Class c = object_getClass(tbl);
      if (c == cls) return;
      cls = c;
      selSetAddr = @selector(setAddress:atIndex:);
      selSetAddrStride = @selector(setAddress:attributeStride:atIndex:);
      selSetTex = @selector(setTexture:atIndex:);
      selSetSamp = @selector(setSamplerState:atIndex:);
      impSetAddr = reinterpret_cast<SetAddrImp>([tbl methodForSelector:selSetAddr]);
      impSetAddrStride =
          reinterpret_cast<SetAddrStrideImp>([tbl methodForSelector:selSetAddrStride]);
      impSetTex = reinterpret_cast<SetResIdImp>([tbl methodForSelector:selSetTex]);
      impSetSamp = reinterpret_cast<SetResIdImp>([tbl methodForSelector:selSetSamp]);
    }
  };

  static ArgTableImpCache& argTableImps() noexcept {
    static thread_local ArgTableImpCache cache;
    return cache;
  }

  void* mtl4 = nullptr;
  void* vsTable = nullptr;
  void* fsTable = nullptr;
  std::uint64_t (*uploadBytes)(void* ctx, const void* ptr, std::size_t len) = nullptr;
  void* uploadCtx = nullptr;
  ArgTableImpCache* imps = nullptr;
  RenderEncImpCache* encImps = nullptr;

  DirectRenderEncoder(void* rawEnc4, void* rawVsTable, void* rawFsTable,
                      std::uint64_t (*uploadFn)(void*, const void*, std::size_t),
                      void* ctx) noexcept
      : mtl4(rawEnc4),
        vsTable(rawVsTable),
        fsTable(rawFsTable),
        uploadBytes(uploadFn),
        uploadCtx(ctx),
        imps(&argTableImps()),
        encImps(&renderEncImps()) {
    if (vsTable) imps->resolve(metal_direct::objcCast<id>(vsTable));
    if (mtl4) encImps->resolve(metal_direct::objcCast<id>(mtl4));
  }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunguarded-availability-new"
  void setRenderPipelineState(metal_base::MtlRenderPipelineRef pso) {
    id obj = metal_direct::objcCast<id>(pso.handle);
    encImps->impSetPso(metal_direct::objcCast<id>(mtl4), encImps->selSetPso, obj);
  }

  void setDepthStencilStateOnly(metal_base::MtlDepthStencilRef dss) {
    id obj = metal_direct::objcCast<id>(dss.handle);
    encImps->impSetDss(metal_direct::objcCast<id>(mtl4), encImps->selSetDss, obj);
  }

  void setDepthStencilState(metal_base::MtlDepthStencilRef dss, std::uint8_t stencilRef) {
    id obj = metal_direct::objcCast<id>(dss.handle);
    id enc = metal_direct::objcCast<id>(mtl4);
    encImps->impSetDss(enc, encImps->selSetDss, obj);
    encImps->impSetStencilRef(enc, encImps->selSetStencilRef, stencilRef);
  }

  void setStencilReferenceValue(std::uint8_t stencilRef) {
    encImps->impSetStencilRef(metal_direct::objcCast<id>(mtl4), encImps->selSetStencilRef,
                              stencilRef);
  }

  void setBlendColorAndStencilRef(float r, float g, float b, float a, std::uint8_t stencilRef) {
    id<MTL4RenderCommandEncoder> enc4 = metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(mtl4);
    [enc4 setBlendColorRed:r green:g blue:b alpha:a];
    encImps->impSetStencilRef(metal_direct::objcCast<id>(mtl4), encImps->selSetStencilRef,
                              stencilRef);
  }

  void setRasterizerStateDelta(const DirectBindingShadow::RasterizerBindDelta& delta,
                               metal_base::TriangleFillMode fillMode, metal_base::CullMode cullMode,
                               metal_base::DepthClipMode clipMode, metal_base::Winding winding,
                               float depthBias, float slopeScale, float depthBiasClamp) {
    id<MTL4RenderCommandEncoder> enc4 = metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(mtl4);
    if (delta.fillChanged) {
      [enc4 setTriangleFillMode:static_cast<MTLTriangleFillMode>(fillMode)];
    }
    if (delta.cullChanged) {
      encImps->impSetCull(metal_direct::objcCast<id>(mtl4), encImps->selSetCull,
                          static_cast<MTLCullMode>(cullMode));
    }
    if (delta.initClipWinding) {
      [enc4 setDepthClipMode:static_cast<MTLDepthClipMode>(clipMode)];
      [enc4 setFrontFacingWinding:static_cast<MTLWinding>(winding)];
    }
    if (delta.biasChanged) {
      [enc4 setDepthBias:depthBias slopeScale:slopeScale clamp:depthBiasClamp];
    }
  }

  void setViewport(const metal_base::Viewport& vp) {
    const MTLViewport mv{vp.originX, vp.originY, vp.width, vp.height, vp.znear, vp.zfar};
    encImps->impSetViewport(metal_direct::objcCast<id>(mtl4), encImps->selSetViewport, mv);
  }

  void setScissorRect(const metal_base::ScissorRect& sr) {
    const MTLScissorRect msr{static_cast<NSUInteger>(sr.x), static_cast<NSUInteger>(sr.y),
                             static_cast<NSUInteger>(sr.width), static_cast<NSUInteger>(sr.height)};
    encImps->impSetScissor(metal_direct::objcCast<id>(mtl4), encImps->selSetScissor, msr);
  }

  void setVertexBufferAddress(u64 gpuAddr, u32 idx) {
    id tbl = metal_direct::objcCast<id>(vsTable);
    imps->impSetAddr(tbl, imps->selSetAddr, gpuAddr, idx);
  }

  void setFragmentBufferAddress(u64 gpuAddr, u32 idx) {
    id tbl = metal_direct::objcCast<id>(fsTable);
    imps->impSetAddr(tbl, imps->selSetAddr, gpuAddr, idx);
  }

  void setVertexBuffer(metal_base::MtlBufferRef buf, u64 off, u32 idx, u64 cachedGpuAddr = 0u) {
    const std::uint64_t addr =
        cachedGpuAddr
            ? (cachedGpuAddr + off)
            : (buf.handle
                   ? static_cast<std::uint64_t>([metal_direct::mtlBuffer(buf) gpuAddress]) + off
                   : 0u);
    imps->impSetAddr(metal_direct::objcCast<id>(vsTable), imps->selSetAddr, addr, idx);
  }

  void setVertexBufferWithStride(metal_base::MtlBufferRef buf, u64 off, u32 stride, u32 idx,
                                 u64 cachedGpuAddr = 0u) {
    const std::uint64_t addr =
        cachedGpuAddr
            ? (cachedGpuAddr + off)
            : (buf.handle
                   ? static_cast<std::uint64_t>([metal_direct::mtlBuffer(buf) gpuAddress]) + off
                   : 0u);
    imps->impSetAddrStride(metal_direct::objcCast<id>(vsTable), imps->selSetAddrStride, addr,
                           static_cast<NSUInteger>(stride), idx);
  }

  void setVertexBufferOffset(metal_base::MtlBufferRef buf, u64 off, u32 idx,
                             u64 cachedGpuAddr = 0u) {
    setVertexBuffer(buf, off, idx, cachedGpuAddr);
  }

  void setFragmentBuffer(metal_base::MtlBufferRef buf, u64 off, u32 idx, u64 cachedGpuAddr = 0u) {
    const std::uint64_t addr =
        cachedGpuAddr
            ? (cachedGpuAddr + off)
            : (buf.handle
                   ? static_cast<std::uint64_t>([metal_direct::mtlBuffer(buf) gpuAddress]) + off
                   : 0u);
    imps->impSetAddr(metal_direct::objcCast<id>(fsTable), imps->selSetAddr, addr, idx);
  }

  void setFragmentBufferOffset(metal_base::MtlBufferRef buf, u64 off, u32 idx,
                               u64 cachedGpuAddr = 0u) {
    setFragmentBuffer(buf, off, idx, cachedGpuAddr);
  }

  void setVertexBytes(const void* ptr, std::size_t len, u32 idx) {
    const std::uint64_t addr = uploadBytes ? uploadBytes(uploadCtx, ptr, len) : 0u;
    imps->impSetAddr(metal_direct::objcCast<id>(vsTable), imps->selSetAddr, addr, idx);
  }

  void setFragmentBytes(const void* ptr, std::size_t len, u32 idx) {
    const std::uint64_t addr = uploadBytes ? uploadBytes(uploadCtx, ptr, len) : 0u;
    imps->impSetAddr(metal_direct::objcCast<id>(fsTable), imps->selSetAddr, addr, idx);
  }

  void setFragmentTexture(metal_base::MtlTextureRef tex, u32 idx, u64 cachedGpuId = 0u) {
    const MTLResourceID rid =
        cachedGpuId
            ? MTLResourceID{cachedGpuId}
            : (tex.handle ? [metal_direct::mtlTexture(tex) gpuResourceID] : MTLResourceID{0});
    imps->impSetTex(metal_direct::objcCast<id>(fsTable), imps->selSetTex, rid, idx);
  }

  void setFragmentTextures(const metal_base::MtlTextureRef* texs, const u64* cachedGpuIds,
                           u32 start, u32 count) {
    id tbl = metal_direct::objcCast<id>(fsTable);
    for (u32 i = 0; i < count; ++i) {
      const u64 cid = cachedGpuIds ? cachedGpuIds[start + i] : 0u;
      const auto h = texs[start + i].handle;
      const MTLResourceID rid =
          cid ? MTLResourceID{cid}
              : (h ? [metal_direct::mtlTexture(metal_base::MtlTextureRef{h}) gpuResourceID]
                   : MTLResourceID{0});
      imps->impSetTex(tbl, imps->selSetTex, rid, start + i);
    }
  }

  void setVertexTexture(metal_base::MtlTextureRef tex, u32 idx, u64 cachedGpuId = 0u) {
    const MTLResourceID rid =
        cachedGpuId
            ? MTLResourceID{cachedGpuId}
            : (tex.handle ? [metal_direct::mtlTexture(tex) gpuResourceID] : MTLResourceID{0});
    imps->impSetTex(metal_direct::objcCast<id>(vsTable), imps->selSetTex, rid, idx);
  }

  void setVertexTextures(const metal_base::MtlTextureRef* texs, const u64* cachedGpuIds, u32 start,
                         u32 count) {
    id tbl = metal_direct::objcCast<id>(vsTable);
    for (u32 i = 0; i < count; ++i) {
      const u64 cid = cachedGpuIds ? cachedGpuIds[start + i] : 0u;
      const auto h = texs[start + i].handle;
      const MTLResourceID rid =
          cid ? MTLResourceID{cid}
              : (h ? [metal_direct::mtlTexture(metal_base::MtlTextureRef{h}) gpuResourceID]
                   : MTLResourceID{0});
      imps->impSetTex(tbl, imps->selSetTex, rid, start + i);
    }
  }

  void setFragmentSamplerState(metal_base::MtlSamplerRef samp, u32 idx, u64 cachedGpuId = 0u) {
    const MTLResourceID rid =
        cachedGpuId
            ? MTLResourceID{cachedGpuId}
            : (samp.handle ? [metal_direct::mtlSampler(samp) gpuResourceID] : MTLResourceID{0});
    imps->impSetSamp(metal_direct::objcCast<id>(fsTable), imps->selSetSamp, rid, idx);
  }

  void setFragmentSamplerStates(const metal_base::MtlSamplerRef* samps, const u64* cachedGpuIds,
                                u32 start, u32 count) {
    id tbl = metal_direct::objcCast<id>(fsTable);
    for (u32 i = 0; i < count; ++i) {
      const u64 cid = cachedGpuIds ? cachedGpuIds[start + i] : 0u;
      const auto h = samps[start + i].handle;
      const MTLResourceID rid =
          cid ? MTLResourceID{cid}
              : (h ? [metal_direct::mtlSampler(metal_base::MtlSamplerRef{h}) gpuResourceID]
                   : MTLResourceID{0});
      imps->impSetSamp(tbl, imps->selSetSamp, rid, start + i);
    }
  }

  void setVertexSamplerState(metal_base::MtlSamplerRef samp, u32 idx, u64 cachedGpuId = 0u) {
    const MTLResourceID rid =
        cachedGpuId
            ? MTLResourceID{cachedGpuId}
            : (samp.handle ? [metal_direct::mtlSampler(samp) gpuResourceID] : MTLResourceID{0});
    imps->impSetSamp(metal_direct::objcCast<id>(vsTable), imps->selSetSamp, rid, idx);
  }

  void setVertexSamplerStates(const metal_base::MtlSamplerRef* samps, const u64* cachedGpuIds,
                              u32 start, u32 count) {
    id tbl = metal_direct::objcCast<id>(vsTable);
    for (u32 i = 0; i < count; ++i) {
      const u64 cid = cachedGpuIds ? cachedGpuIds[start + i] : 0u;
      const auto h = samps[start + i].handle;
      const MTLResourceID rid =
          cid ? MTLResourceID{cid}
              : (h ? [metal_direct::mtlSampler(metal_base::MtlSamplerRef{h}) gpuResourceID]
                   : MTLResourceID{0});
      imps->impSetSamp(tbl, imps->selSetSamp, rid, start + i);
    }
  }

  void drawIndexedPrimitives(metal_base::PrimitiveType prim, metal_base::IndexType idxType,
                             u64 count, metal_base::MtlBufferRef ib, u64 ibOff, u32 instances,
                             std::int32_t baseVertex, u32 baseInstance, u64 cachedIbGpuAddr = 0u,
                             u64 cachedIbBytes = 0u) {
    id<MTLBuffer> mtlIb = metal_direct::mtlBuffer(ib);
    const std::uint64_t ibLen =
        cachedIbBytes ? cachedIbBytes : (mtlIb ? static_cast<std::uint64_t>([mtlIb length]) : 0u);
    const std::uint64_t ibAddr =
        cachedIbGpuAddr ? (cachedIbGpuAddr + ibOff)
                        : (mtlIb ? static_cast<std::uint64_t>([mtlIb gpuAddress]) + ibOff : 0u);
    const std::uint64_t availLen = ibLen > ibOff ? (ibLen - ibOff) : 0u;
    encImps->impDrawIndexed(metal_direct::objcCast<id>(mtl4), encImps->selDrawIndexed,
                            static_cast<MTLPrimitiveType>(prim), static_cast<NSUInteger>(count),
                            static_cast<MTLIndexType>(idxType), ibAddr,
                            static_cast<NSUInteger>(availLen), static_cast<NSUInteger>(instances),
                            static_cast<NSInteger>(baseVertex),
                            static_cast<NSUInteger>(baseInstance));
  }

  void drawPrimitives(metal_base::PrimitiveType prim, u32 vertexStart, u32 count, u32 instances) {
    encImps->impDrawPrim(metal_direct::objcCast<id>(mtl4), encImps->selDrawPrim,
                         static_cast<MTLPrimitiveType>(prim), static_cast<NSUInteger>(vertexStart),
                         static_cast<NSUInteger>(count), static_cast<NSUInteger>(instances), 0);
  }
#pragma clang diagnostic pop
};

bool has(DirectDirtyMask mask, DirectDirtyMask bit) {
  return (mask & bit) != DirectDirtyMask::None;
}
void clean(DirectEncodeState& s, DirectDirtyMask bits) {
  const auto keep = ~static_cast<u32>(bits);
  s.stateDirty = static_cast<DirectDirtyMask>(static_cast<u32>(s.stateDirty) & keep);
  s.encoderDirty = static_cast<DirectDirtyMask>(static_cast<u32>(s.encoderDirty) & keep);
}
u64 mix(u64 seed, u64 value) {
  return (seed ^ value) * 1099511628211ull;
}

// Match the canonical FFP key's field-wise FNV projection, including fields
// which are not read by the currently selected source variant.
FfpVertexKey vertexKey(const DirectEncodeState& s) {
  const auto& r = s.renderStates;
  FfpVertexKey k;
  k.lightingEnabled = r[RS_LIGHTING] != 0;
  k.specularEnabled = r[RS_SPECULAR_ENABLE] != 0;
  k.normalizeNormals = r[RS_NORMALIZE_NORMALS] != 0;
  k.localViewer = r[RS_LOCAL_VIEWER] != 0;
  k.colorVertexEnabled = r[141] != 0;
  for (unsigned i = 0; i < kMaxLights; ++i) {
    k.lightEnabled[i] = s.lights[i].enabled;
    k.lightType[i] = s.lights[i].light.type;
  }
  const u32 materialSources[]{RS_EMISSIVE_MATERIAL_SOURCE, RS_AMBIENT_MATERIAL_SOURCE,
                              RS_DIFFUSE_MATERIAL_SOURCE, RS_SPECULAR_MATERIAL_SOURCE};
  for (unsigned i = 0; i < 4; ++i)
    k.colorMaterialMode[i] = k.colorVertexEnabled ? r[materialSources[i]] : 0;
  k.fogMode =
      static_cast<FogMode>(r[RS_FOG_TABLE_MODE] ? r[RS_FOG_TABLE_MODE] : r[RS_FOG_FROM_VERTEX]);
  k.fogFromVertex = r[RS_FOG_FROM_VERTEX] != 0;
  k.rangeFog = r[RS_RANGE_FOG] != 0;
  for (unsigned i = 0; i < kMaxTextureStages; ++i) {
    k.texCoordGen[i] = s.textureStageStates[i][TSS_TEXCOORD_INDEX];
    k.texTransformFlags[i] = s.textureStageStates[i][TSS_TEXTURE_TRANSFORM_FLAGS];
  }
  k.vertexBlend = r[RS_VERTEX_BLEND];
  k.indexedVertexBlend = r[RS_INDEXED_VERTEX_BLEND_ENABLE] != 0;
  k.clipPlaneMask = r[RS_CLIP_PLANE_ENABLE];
  k.pointSpriteEnable = r[RS_POINT_SPRITE_ENABLE] != 0;
  k.pointScaleEnable = r[RS_POINT_SCALE_ENABLE] != 0;
  u64 h = 1469598103934665603ull;
  for (bool b : {k.lightingEnabled, k.specularEnabled, k.normalizeNormals, k.localViewer,
                 k.colorVertexEnabled})
    h = mix(h, b);
  for (auto v : k.lightEnabled)
    h = mix(h, v);
  for (auto v : k.lightType)
    h = mix(h, v);
  for (auto v : k.colorMaterialMode)
    h = mix(h, v);
  h = mix(h, static_cast<u32>(k.fogMode));
  h = mix(h, k.fogFromVertex);
  h = mix(h, k.rangeFog);
  for (auto v : k.texCoordGen)
    h = mix(h, v);
  for (auto v : k.texTransformFlags)
    h = mix(h, v);
  h = mix(h, k.vertexBlend);
  h = mix(h, k.indexedVertexBlend);
  h = mix(h, k.clipPlaneMask);
  h = mix(h, k.pointSpriteEnable);
  k.hash = mix(h, k.pointScaleEnable);
  return k;
}
FfpPixelKey pixelKey(const DirectEncodeState& s, resources::Pool& pool,
                     resources::TextureHandleCache& texCache) {
  FfpPixelKey k;
  u64 h = 1469598103934665603ull;
  for (unsigned i = 0; i < kMaxTextureStages; ++i) {
    const auto& t = s.textureStageStates[i];
    auto& v = k.stages[i];
    v.colorOp = t[TSS_COLOR_OP];
    v.colorArg1 = t[TSS_COLOR_ARG1];
    v.colorArg2 = t[TSS_COLOR_ARG2];
    v.colorArg0 = t[TSS_COLOR_ARG0];
    v.alphaOp = t[TSS_ALPHA_OP];
    v.alphaArg1 = t[TSS_ALPHA_ARG1];
    v.alphaArg2 = t[TSS_ALPHA_ARG2];
    v.alphaArg0 = t[TSS_ALPHA_ARG0];
    v.resultArg = t[TSS_RESULT_ARG];
    if (const auto* texture = pool.findTexture(s.textures[i].value, texCache))
      v.texType = static_cast<u32>(texture->desc.type);
    v.texCoordIndex = t[TSS_TEXCOORD_INDEX];
    for (auto n : {v.colorOp, v.colorArg1, v.colorArg2, v.colorArg0, v.alphaOp, v.alphaArg1,
                   v.alphaArg2, v.alphaArg0, v.resultArg, v.texType, v.texCoordIndex})
      h = mix(h, n);
  }
  const auto& r = s.renderStates;
  k.fogMode =
      static_cast<FogMode>(r[RS_FOG_TABLE_MODE] ? r[RS_FOG_TABLE_MODE] : r[RS_FOG_FROM_VERTEX]);
  k.alphaTestEnable = r[RS_ALPHA_TEST_ENABLE] != 0;
  k.alphaTestFunc = r[RS_ALPHA_FUNC];
  k.pointSpriteEnable = r[RS_POINT_SPRITE_ENABLE] != 0;
  h = mix(h, static_cast<u32>(k.fogMode));
  h = mix(h, k.alphaTestEnable);
  h = mix(h, k.alphaTestFunc);
  k.hash = mix(h, k.pointSpriteEnable);
  return k;
}

Matrix4x4 matrix(const D9CMatrix& m) {
  Matrix4x4 out;
  std::copy_n(m.m, 16, out.m.begin());
  return out;
}
Matrix4x4 product(const Matrix4x4& a, const Matrix4x4& b) {
  Matrix4x4 out;
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned c = 0; c < 4; ++c)
      for (unsigned i = 0; i < 4; ++i)
        out.m[r * 4 + c] += a.m[r * 4 + i] * b.m[i * 4 + c];
  return out;
}
bool inverse(const Matrix4x4& m, Matrix4x4& out) {
  double a[4][8]{};
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned c = 0; c < 4; ++c) {
      a[r][c] = m.m[r * 4 + c];
      a[r][c + 4] = r == c;
    }
  for (unsigned c = 0; c < 4; ++c) {
    unsigned p = c;
    for (unsigned r = c + 1; r < 4; ++r)
      if (std::abs(a[r][c]) > std::abs(a[p][c])) p = r;
    if (std::abs(a[p][c]) < 1.0e-20) return false;
    for (unsigned i = 0; i < 8; ++i)
      std::swap(a[p][i], a[c][i]);
    const double scale = 1.0 / a[c][c];
    for (auto& v : a[c])
      v *= scale;
    for (unsigned r = 0; r < 4; ++r) {
      if (r == c) continue;
      const double f = a[r][c];
      if (f == 0) continue;
      for (unsigned i = 0; i < 8; ++i)
        a[r][i] -= f * a[c][i];
    }
  }
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned c = 0; c < 4; ++c)
      out.m[r * 4 + c] = static_cast<float>(a[r][c + 4]);
  return true;
}
using Rows = std::array<std::array<float, 4>, 4>;
Rows rows(const Matrix4x4& m, bool transpose = false) {
  Rows out;
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned c = 0; c < 4; ++c)
      out[r][c] = m.m[transpose ? c * 4 + r : r * 4 + c];
  return out;
}
std::array<float, 4> color(const D9CColorRGBA& c) {
  return {c.r, c.g, c.b, c.a};
}
std::array<float, 4> argb(u32 v) {
  return {float((v >> 16) & 255) / 255, float((v >> 8) & 255) / 255, float(v & 255) / 255,
          float(v >> 24) / 255};
}
}  // namespace

bool MetalDirectBackendOps::reserveUpTransient(std::size_t bytes, std::size_t align,
                                               metal_base::MtlBufferRef& outBuffer,
                                               std::uint64_t& outOffset, std::byte*& outContents) {
  align = std::max<std::size_t>(align, 16u);
  const std::size_t alignedBytes =
      std::max<std::size_t>(align, (bytes + align - 1u) & ~(align - 1u));
  return reserveConstBump(bytes, align, alignedBytes, outBuffer, outOffset, outContents);
}

void MetalDirectBackendOps::recomputeRingSafeEnd(SharedBumpRingState& ring) noexcept {
  if (!ring.contents) {
    ring.safeEnd = 0u;
    return;
  }
  std::size_t safeEnd = ring.capacity;
  const auto clampSpan = [&](std::size_t begin, std::size_t end) noexcept {
    if (end <= ring.cursor) return;
    const std::size_t limit = (begin <= ring.cursor) ? ring.cursor : begin;
    if (limit < safeEnd) safeEnd = limit;
  };
  for (const auto& s : ring.inFlight) {
    clampSpan(s.begin, s.end);
  }
  for (const auto& s : ring.currentCbSpans) {
    clampSpan(s.begin, s.end);
  }
  for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
    clampSpan(ring.cbReusedSpans[i].begin, ring.cbReusedSpans[i].end);
  }
  ring.safeEnd = safeEnd;
}

void MetalDirectBackendOps::retireRingCbSpans(SharedBumpRingState& ring, std::uint64_t committedSeq,
                                              bool tailCommit, bool drainedCompleted) noexcept {
  if (drainedCompleted) {
    ring.currentCbSpans.clear();
    for (const auto& buf : ring.currentCbRetired) {
      queue_.residencySet().removeAllocation(buf.handle);
    }
    ring.currentCbRetired.clear();
    ring.cbStart = ring.cursor;
    ring.cbHasSpan = false;
    ring.cbReusedSpanCount = 0u;
    ++ring.wrapEpoch;
    recomputeRingSafeEnd(ring);
    return;
  }
  if (!tailCommit) {
    for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
      const auto& sp = ring.cbReusedSpans[i];
      if (sp.end > sp.begin) {
        ring.currentCbSpans.push_back({sp.begin, sp.end, 0u});
      }
    }
    if (ring.cbHasSpan && ring.cursor > ring.cbStart) {
      ring.currentCbSpans.push_back({ring.cbStart, ring.cursor, 0u});
    }
    ring.cbStart = ring.cursor;
    ring.cbHasSpan = false;
    ring.cbReusedSpanCount = 0u;
    recomputeRingSafeEnd(ring);
    return;
  }
  if (committedSeq != 0u) {
    for (auto& span : ring.currentCbSpans) {
      if (span.end > span.begin) {
        ring.inFlight.push_back({span.begin, span.end, committedSeq});
      }
    }
    for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
      const auto& sp = ring.cbReusedSpans[i];
      if (sp.end > sp.begin) {
        ring.inFlight.push_back({sp.begin, sp.end, committedSeq});
      }
    }
    if (ring.cbHasSpan && ring.cursor > ring.cbStart) {
      ring.inFlight.push_back({ring.cbStart, ring.cursor, committedSeq});
    }
    for (auto& oldBuf : ring.currentCbRetired) {
      if (oldBuf) {
        ring.retired.push_back({std::move(oldBuf), committedSeq});
      }
    }
    ring.lastCommittedSeq = std::max(ring.lastCommittedSeq, committedSeq);
  }
  ring.currentCbSpans.clear();
  ring.currentCbRetired.clear();
  ring.cbStart = ring.cursor;
  ring.cbHasSpan = false;
  ring.cbReusedSpanCount = 0u;
  recomputeRingSafeEnd(ring);
}

void MetalDirectBackendOps::syncSharedConstRingBinding() noexcept {
  const std::uint64_t epoch = queue_.sharedConstRingEpoch();
  if (__builtin_expect(epoch == umaConstRingEpoch_, 1)) return;
  auto binding = queue_.sharedConstRing();
  umaConstRingHeader_ = binding.header;
  umaConstRingCpuData_ = binding.cpuData;
  umaConstRingGpuDataAddr_ = binding.gpuDataAddr;
  umaConstRingCapacity_ = binding.capacity;
  umaConstRingMemOwner_ = std::move(binding.memoryOwner);
  umaConstRingBufOwner_ = std::move(binding.metalBufferOwner);
  umaConstRingEpoch_ = epoch;
  if (activeEncodeState_) {
    activeEncodeState_->setUmaConstRing(umaConstRingCpuData_, umaConstRingCapacity_);
  }
}

void MetalDirectBackendOps::materializeStageUmaBanksToShadow(DirectEncodeState& state,
                                                             std::uint32_t stage) noexcept {
  if (stage > 1u) return;
  const std::uint32_t bankCount = d3d9::umaBankCount(stage);
  for (std::uint32_t b = 0u; b < bankCount; ++b) {
    auto& slot = (stage == 0u) ? state.umaVsBanks[b] : state.umaPsBanks[b];
    if (!slot.live) continue;
    (void)state.materializeUmaBankToShadow(stage, b);
    const std::uint32_t startReg = d3d9::umaBankStartReg(stage, b);
    const std::uint32_t regCount = d3d9::umaBankRegCount(stage, b);
    for (std::uint32_t r = 0u; r < regCount; ++r) {
      const std::uint32_t reg = startReg + r;
      const std::uint64_t bit = 1ull << (reg & 63u);
      everWrittenConstFloatMask_[stage][reg >> 6u] |= bit;
      staleBankConstFloatMask_[stage][reg >> 6u] |= bit;
      staleFlatConstFloatMask_[stage][reg >> 6u] |= bit;
      state.dirtyConstFloatMask[stage][reg >> 6u] &= ~bit;
    }
    if (stage == 0u) {
      uploadedVsBankBuffer_[b] = {};
      uploadedVsBankSeq_[b] = 0u;
    } else {
      uploadedPsBankBuffer_[b] = {};
      uploadedPsBankSeq_[b] = 0u;
    }
    fastConstClean_[stage] = false;
  }
}

void MetalDirectBackendOps::materializeStageUmaFlatToShadow(DirectEncodeState& state,
                                                            std::uint32_t stage) noexcept {
  if (stage > 1u || !state.umaFlat[stage].live) return;
  (void)state.materializeUmaFlatToShadow(stage);
  if (stage == 0u) {
    everWrittenConstFloatMask_[0].fill(~0ull);
    staleBankConstFloatMask_[0].fill(~0ull);
    staleFlatConstFloatMask_[0].fill(~0ull);
    state.dirtyConstFloatMask[0].fill(0ull);
    for (std::uint32_t b = 0u; b < uniform::kVsDirectBankCount; ++b) {
      uploadedVsBankBuffer_[b] = {};
      uploadedVsBankSeq_[b] = 0u;
    }
  } else {
    constexpr std::array<std::uint64_t, 4> kPsFull{~0ull, ~0ull, ~0ull, 0x00000000ffffffffull};
    everWrittenConstFloatMask_[1] = kPsFull;
    staleBankConstFloatMask_[1] = kPsFull;
    staleFlatConstFloatMask_[1] = kPsFull;
    state.dirtyConstFloatMask[1].fill(0ull);
    for (std::uint32_t b = 0u; b < uniform::kPsConstBankCount; ++b) {
      uploadedPsBankBuffer_[b] = {};
      uploadedPsBankSeq_[b] = 0u;
    }
  }
  uploadedConstBuffer_[stage] = {};
  uploadedConstSeq_[stage] = 0u;
  fastConstClean_[stage] = false;
}

void MetalDirectBackendOps::retireUmaConstRingAtCbCommit(CbCompletionPayload* payload) noexcept {
  if (!umaConstRingHeader_ || umaConstRingCapacity_ == 0u) return;
  if (activeCbMaxUmaConstCursor_ > umaConstRingHighWater_) {
    umaConstRingHighWater_ = activeCbMaxUmaConstCursor_;
  }
  if (activeEncodeState_ && activeEncodeState_->umaConstRingHighWater > umaConstRingHighWater_) {
    umaConstRingHighWater_ = activeEncodeState_->umaConstRingHighWater;
  }
  std::uint64_t safeRelease = umaConstRingHighWater_;
  if (activeEncodeState_) {
    auto promoteOrPinStage = [&](std::uint32_t stage) noexcept {
      const std::uint32_t count = d3d9::umaBankCount(stage);
      for (std::uint32_t b = 0u; b < count; ++b) {
        auto& slot =
            (stage == 0u) ? activeEncodeState_->umaVsBanks[b] : activeEncodeState_->umaPsBanks[b];
        if (!slot.live) continue;
        if (d3d9::shouldPromoteStaticUmaBank(umaConstRingHighWater_, slot.cursor,
                                             umaConstRingCapacity_)) {
          (void)activeEncodeState_->materializeUmaBankToShadow(stage, b);
          const std::uint32_t startReg = d3d9::umaBankStartReg(stage, b);
          const std::uint32_t regCount = d3d9::umaBankRegCount(stage, b);
          for (std::uint32_t r = 0u; r < regCount; ++r) {
            const std::uint32_t reg = startReg + r;
            const std::uint64_t bit = 1ull << (reg & 63u);
            everWrittenConstFloatMask_[stage][reg >> 6u] |= bit;
            staleBankConstFloatMask_[stage][reg >> 6u] |= bit;
            staleFlatConstFloatMask_[stage][reg >> 6u] |= bit;
            activeEncodeState_->dirtyConstFloatMask[stage][reg >> 6u] &= ~bit;
          }
          if (stage == 0u) {
            uploadedVsBankBuffer_[b] = {};
            uploadedVsBankSeq_[b] = 0u;
          } else {
            uploadedPsBankBuffer_[b] = {};
            uploadedPsBankSeq_[b] = 0u;
          }
          fastConstClean_[stage] = false;
        } else if (slot.cursor < safeRelease) {
          safeRelease = slot.cursor;
        }
      }
      auto& flatSlot = activeEncodeState_->umaFlat[stage];
      if (flatSlot.live) {
        if (d3d9::shouldPromoteStaticUmaBank(umaConstRingHighWater_, flatSlot.cursor,
                                             umaConstRingCapacity_)) {
          materializeStageUmaFlatToShadow(*activeEncodeState_, stage);
        } else if (flatSlot.cursor < safeRelease) {
          safeRelease = flatSlot.cursor;
        }
      }
    };
    promoteOrPinStage(0u);
    promoteOrPinStage(1u);
  }
  activeCbMaxUmaConstCursor_ = 0u;
  if (payload && safeRelease > 0u) {
    payload->umaConstRingHeader = umaConstRingHeader_;
    payload->umaConstRingReleaseCursor = safeRelease;
  }
}

void MetalDirectBackendOps::releaseUmaConstRingOnDrain() noexcept {
  if (!umaConstRingHeader_) return;
  if (activeCbMaxUmaConstCursor_ > umaConstRingHighWater_) {
    umaConstRingHighWater_ = activeCbMaxUmaConstCursor_;
  }
  if (activeEncodeState_) {
    if (activeEncodeState_->umaConstRingHighWater > umaConstRingHighWater_) {
      umaConstRingHighWater_ = activeEncodeState_->umaConstRingHighWater;
    }
    materializeStageUmaFlatToShadow(*activeEncodeState_, 0u);
    materializeStageUmaFlatToShadow(*activeEncodeState_, 1u);
    materializeStageUmaBanksToShadow(*activeEncodeState_, 0u);
    materializeStageUmaBanksToShadow(*activeEncodeState_, 1u);
  }
  activeCbMaxUmaConstCursor_ = 0u;
  if (umaConstRingHighWater_ > 0u) {
    std::uint64_t cur = __atomic_load_n(&umaConstRingHeader_->gpuCompletedCursor, __ATOMIC_RELAXED);
    while (umaConstRingHighWater_ > cur &&
           !__atomic_compare_exchange_n(&umaConstRingHeader_->gpuCompletedCursor, &cur,
                                        umaConstRingHighWater_, true, __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED)) {
    }
  }
}

void MetalDirectBackendOps::retireCbRingSpans(std::uint64_t committedSeq, bool tailCommit,
                                              bool drainedCompleted) noexcept {
  retireRingCbSpans(constRing_, committedSeq, tailCommit, drainedCompleted);
  retireRingCbSpans(texUploadRing_, committedSeq, tailCommit, drainedCompleted);
  ++activeCbEpoch_;
  fastConstClean_ = {};
  // Metal 4 argument tables retain valid GPU addresses across non-wrap CBs;
  // only invalidate table const shadows if constRing_ wrapped/grew.
  if (lastConstShadowWrapEpoch_ != constRing_.wrapEpoch) {
    bindingShadow_.invalidateAllConsts();
    lastConstShadowWrapEpoch_ = constRing_.wrapEpoch;
  }
  hasBoundFfpVs_ = false;
  hasBoundFfpPs_ = false;
  hasBoundLodBias_ = false;
  hasBoundVolatile_ = false;
}

bool MetalDirectBackendOps::reserveRingBump(SharedBumpRingState& ring, std::size_t bytes,
                                            std::size_t align, std::size_t validationTail,
                                            metal_base::MtlBufferRef& outBuffer,
                                            std::uint64_t& outOffset, std::byte*& outContents) {
  align = std::max<std::size_t>(align, 16u);
  const std::size_t alignedBytes =
      std::max<std::size_t>(align, (bytes + align - 1u) & ~(align - 1u));
  const std::size_t requiredTail = std::max(alignedBytes, validationTail);
  const auto alignUp = [align](std::size_t v) noexcept -> std::size_t {
    return (v + align - 1u) & ~(align - 1u);
  };
  std::size_t cand = alignUp(ring.cursor);
  if (ring.contents && cand <= ring.safeEnd && requiredTail <= ring.safeEnd - cand) {
    if (!ring.cbHasSpan) {
      ring.cbStart = cand;
      ring.cbHasSpan = true;
    }
    outBuffer = metal_base::MtlBufferRef{ring.buffer.handle};
    outOffset = cand;
    outContents = ring.contents + cand;
    ring.cursor = cand + alignedBytes;
    return true;
  }

  const auto completedSeq = queue_.completedSeqIdAcquire();
  while (!ring.inFlight.empty() && ring.inFlight.front().seqId <= completedSeq) {
    ring.inFlight.pop_front();
  }
  while (!ring.retired.empty() && ring.retired.front().seqId <= completedSeq) {
    queue_.residencySet().removeAllocation(ring.retired.front().buffer.handle);
    ring.retired.pop_front();
  }
  const auto overlapsAny = [&](std::size_t begin, std::size_t end) noexcept -> bool {
    for (const auto& s : ring.inFlight) {
      if (begin < s.end && end > s.begin) return true;
    }
    for (const auto& s : ring.currentCbSpans) {
      if (begin < s.end && end > s.begin) return true;
    }
    for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
      if (begin < ring.cbReusedSpans[i].end && end > ring.cbReusedSpans[i].begin) {
        return true;
      }
    }
    if (ring.cbHasSpan && begin < ring.cursor && end > ring.cbStart) {
      return true;
    }
    return false;
  };

  bool needGrow = !ring.contents || cand > ring.capacity || requiredTail > ring.capacity - cand ||
                  overlapsAny(cand, cand + alignedBytes);
  if (needGrow && ring.contents && requiredTail <= ring.capacity &&
      !overlapsAny(0u, alignedBytes)) {
    for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
      const auto& sp = ring.cbReusedSpans[i];
      if (sp.end > sp.begin) {
        ring.currentCbSpans.push_back({sp.begin, sp.end, 0u});
      }
    }
    if (ring.cbHasSpan && ring.cursor > ring.cbStart) {
      ring.currentCbSpans.push_back({ring.cbStart, ring.cursor, 0u});
    }
    ring.cursor = 0u;
    ring.cbStart = 0u;
    ring.cbHasSpan = false;
    ring.cbReusedSpanCount = 0u;
    ++ring.wrapEpoch;
    cand = 0u;
    needGrow = false;
  }
  if (needGrow) {
    std::size_t newCap =
        std::max<std::size_t>(ring.initialCapacity, ring.capacity ? ring.capacity * 2u : 0u);
    while (newCap < requiredTail) {
      newCap *= 2u;
    }
    id<MTLDevice> dev = metal_direct::mtlDevice(queue_.device());
    id<MTLBuffer> newBuf = dev ? [dev newBufferWithLength:newCap
                                                  options:MTLResourceStorageModeShared |
                                                          MTLResourceHazardTrackingModeUntracked]
                               : nil;
    void* newPtr = newBuf ? [newBuf contents] : nullptr;
    if (!newBuf || !newPtr) {
      if (newBuf) [newBuf release];
      return false;
    }
    @autoreleasepool {
      [newBuf setLabel:[NSString stringWithUTF8String:ring.label]];
    }
    if (ring.buffer) {
      if (ring.cbHasSpan || ring.cbReusedSpanCount > 0u || !ring.currentCbSpans.empty()) {
        ring.currentCbRetired.push_back(std::move(ring.buffer));
      } else {
        const std::uint64_t retireSeq =
            !ring.inFlight.empty() ? ring.inFlight.back().seqId : ring.lastCommittedSeq;
        if (retireSeq > completedSeq) {
          ring.retired.push_back({std::move(ring.buffer), retireSeq});
        } else {
          queue_.residencySet().removeAllocation(ring.buffer.handle);
        }
      }
    }
    ring.inFlight.clear();
    ring.currentCbSpans.clear();
    ring.buffer = metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(newBuf);
    queue_.residencySet().addAllocation(ring.buffer.handle);
    ring.contents = static_cast<std::byte*>(newPtr);
    ring.gpuAddress = static_cast<std::uint64_t>([newBuf gpuAddress]);
    ring.capacity = newCap;
    ring.cursor = 0u;
    ring.cbStart = 0u;
    ring.cbHasSpan = false;
    ring.cbReusedSpanCount = 0u;
    ++ring.wrapEpoch;
    cand = 0u;
  }
  if (!ring.cbHasSpan) {
    ring.cbStart = cand;
    ring.cbHasSpan = true;
  }
  outBuffer = metal_base::MtlBufferRef{ring.buffer.handle};
  outOffset = cand;
  outContents = ring.contents + cand;
  ring.cursor = cand + alignedBytes;
  recomputeRingSafeEnd(ring);
  return true;
}

bool MetalDirectBackendOps::reserveConstBump(std::size_t bytes, std::size_t align,
                                             std::size_t validationTail,
                                             metal_base::MtlBufferRef& outBuffer,
                                             std::uint64_t& outOffset, std::byte*& outContents) {
  return reserveRingBump(constRing_, bytes, align, validationTail, outBuffer, outOffset,
                         outContents);
}

bool MetalDirectBackendOps::ensureDirectVsBankDummy() {
  if (directVsBankDummyBuffer_) {
    return true;
  }
  id<MTLDevice> dev = metal_direct::mtlDevice(queue_.device());
  if (!dev) return false;
  const std::size_t bufLen = uniform::kVsConstBankMaxBytes;
  id<MTLBuffer> buf = [dev
      newBufferWithLength:bufLen
                  options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
  if (!buf) return false;
  if (void* ptr = [buf contents]) {
    std::memset(ptr, 0, bufLen);
  }
  [buf setLabel:@"direct_wire_vs_bank_dummy"];
  directVsBankDummyBuffer_ = metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(buf);
  directVsBankDummyGpuAddr_ = static_cast<std::uint64_t>([buf gpuAddress]);
  queue_.residencySet().addAllocation(directVsBankDummyBuffer_.handle);
  return true;
}

bool MetalDirectBackendOps::ensureStaticFanIndexBuffer(std::uint32_t primitiveCount) {
  if (primitiveCount == 0u || primitiveCount > kStaticFanMaxU16Prims) return false;
  if (staticFanIndexBuffer_ && staticFanCapacityPrims_ >= primitiveCount) return true;
  const std::size_t len = std::size_t{kStaticFanMaxU16Prims} * 3u * sizeof(std::uint16_t);
  id<MTLBuffer> buf = [metal_direct::mtlDevice(queue_.device())
      newBufferWithLength:len
                  options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
  auto* dst = buf ? static_cast<std::uint16_t*>([buf contents]) : nullptr;
  if (!buf || !dst) {
    if (buf) [buf release];
    staticFanIndexBuffer_ = {};
    staticFanCapacityPrims_ = 0;
    return false;
  }
  for (std::uint32_t i = 0; i < kStaticFanMaxU16Prims; ++i) {
    dst[i * 3u + 0u] = 0u;
    dst[i * 3u + 1u] = static_cast<std::uint16_t>(i + 1u);
    dst[i * 3u + 2u] = static_cast<std::uint16_t>(i + 2u);
  }
  [buf setLabel:@"direct_wire_static_fan_ib"];
  staticFanIndexGpuAddr_ = static_cast<std::uint64_t>([buf gpuAddress]);
  staticFanIndexBytes_ = static_cast<std::uint64_t>(len);
  staticFanIndexBuffer_ = metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(buf);
  queue_.residencySet().addAllocation(staticFanIndexBuffer_.handle);
  staticFanCapacityPrims_ = kStaticFanMaxU16Prims;
  return true;
}

namespace {
state::ProgVsFixupConsts progVsFixupConstants(const DirectEncodeState& s) {
  state::ProgVsFixupConsts out{};
  out.clipPlaneMask = s.renderStates[RS_CLIPPING] ? s.renderStates[RS_CLIP_PLANE_ENABLE] : 0;
  for (unsigned i = 0; i < kMaxClipPlanes; ++i) {
    if ((out.clipPlaneMask & (1u << i)) != 0u) {
      out.clipPlanes[i] = s.clipPlanes[i];
    }
  }
  out.halfPixelFixup = s.viewport.width && s.viewport.height
                           ? std::array<float, 2>{1.0f / s.viewport.width, 1.0f / s.viewport.height}
                           : std::array<float, 2>{};
  auto f = [&](u32 key) { return std::bit_cast<float>(s.renderStates[key]); };
  out.pointSize = f(RS_POINTSIZE);
  out.pointSizeMin = f(RS_POINTSIZE_MIN);
  out.pointSizeMax = f(RS_POINTSIZE_MAX);
  return out;
}
state::FfpVsConsts ffpVertexConstants(const DirectEncodeState& s) {
  state::FfpVsConsts out;
  const u32 clipMask = s.renderStates[RS_CLIPPING] ? s.renderStates[RS_CLIP_PLANE_ENABLE] : 0u;
  if (!s.vertexShader) {
    const auto view = matrix(s.transforms[XFORM_VIEW]);
    const auto projection = matrix(s.transforms[XFORM_PROJECTION]);
    const u32 vertexBlend = s.renderStates[RS_VERTEX_BLEND];
    const u32 blendCount = vertexBlend == 0u ? 1u : std::min<u32>(4u, (vertexBlend & 0xffu) + 1u);
    const bool lighting = s.renderStates[RS_LIGHTING] != 0u;
    bool needsNormalMatrix = lighting;
    if (!needsNormalMatrix) {
      for (unsigned i = 0; i < kMaxTextureStages; ++i) {
        const u32 gen = s.textureStageStates[i][TSS_TEXCOORD_INDEX] & 0xffff0000u;
        if (gen == 0x00010000u || gen == 0x00030000u || gen == 0x00040000u) {
          needsNormalMatrix = true;
          break;
        }
      }
    }
    for (unsigned i = 0; i < blendCount; ++i) {
      const auto wv = product(matrix(s.transforms[XFORM_WORLD_BASE + i]), view);
      out.ffpBlendWorldView[i] = rows(wv);
      out.ffpBlendWorldViewProj[i] = rows(product(wv, projection));
      if (needsNormalMatrix) {
        Matrix4x4 inv;
        if (inverse(wv, inv))
          out.ffpBlendNormalMatrix[i] = rows(inv, true);
        else {
          out.ffpBlendNormalMatrix[i] = {};
          for (unsigned j = 0; j < 4; ++j)
            out.ffpBlendNormalMatrix[i][j][j] = 1;
        }
      } else {
        for (unsigned j = 0; j < 4; ++j)
          out.ffpBlendNormalMatrix[i][j][j] = 1;
      }
    }
    out.ffpWorldView = out.ffpBlendWorldView[0];
    out.ffpWorldViewProj = out.ffpBlendWorldViewProj[0];
    out.ffpNormalMatrix = out.ffpBlendNormalMatrix[0];
    if (lighting) {
      out.materialEmissive = color(s.material.emissive);
      out.materialAmbient = color(s.material.ambient);
      out.materialDiffuse = color(s.material.diffuse);
      out.materialSpecular = color(s.material.specular);
      out.materialPower = {s.material.power, 0, 0, 0};
      out.globalAmbient = argb(s.renderStates[RS_AMBIENT]);
      for (unsigned i = 0; i < kMaxLights; ++i) {
        if (!s.lights[i].enabled) continue;
        const auto& l = s.lights[i].light;
        out.lightDiffuse[i] = color(l.diffuse);
        out.lightAmbient[i] = color(l.ambient);
        out.lightSpecular[i] = color(l.specular);
        float lenSq = 0.0f;
        for (unsigned c = 0; c < 3; ++c) {
          float dir = 0.0f, pos = view.m[12 + c];
          for (unsigned r = 0; r < 3; ++r) {
            dir += l.direction[r] * view.m[r * 4 + c];
            pos += l.position[r] * view.m[r * 4 + c];
          }
          out.lightDirection[i][c] = dir;
          lenSq += dir * dir;
          out.lightPosition[i][c] = pos;
        }
        const float len = std::sqrt(lenSq);
        if (len > 1.0e-8f) {
          const float invLen = 1.0f / len;
          for (unsigned c = 0; c < 3; ++c)
            out.lightDirection[i][c] *= invLen;
        }
        out.lightPosition[i][3] = l.range;
        out.lightAttenuation[i] = {l.attenuation0, l.attenuation1, l.attenuation2, l.falloff};
        out.lightSpotCone[i] = {std::cos(l.theta * 0.5f), std::cos(l.phi * 0.5f), 0, 0};
      }
    }
    for (unsigned i = 0; i < kMaxTextureStages; ++i) {
      if (s.textureStageStates[i][TSS_TEXTURE_TRANSFORM_FLAGS] != 0u) {
        out.ffpTextureTransforms[i] = rows(matrix(s.transforms[XFORM_TEXTURE_BASE + i]));
      }
    }
  }
  out.clipPlaneMask = clipMask;
  if (clipMask != 0u) {
    Matrix4x4 inv;
    const bool transformPlanes =
        !s.vertexShader &&
        inverse(product(matrix(s.transforms[XFORM_VIEW]), matrix(s.transforms[XFORM_PROJECTION])),
                inv);
    for (unsigned i = 0; i < kMaxClipPlanes; ++i) {
      if (!(clipMask & (1u << i))) continue;
      out.clipPlanes[i] = s.clipPlanes[i];
      if (transformPlanes)
        for (unsigned r = 0; r < 4; ++r) {
          out.clipPlanes[i][r] = 0;
          for (unsigned c = 0; c < 4; ++c)
            out.clipPlanes[i][r] += inv.m[r * 4 + c] * s.clipPlanes[i][c];
        }
    }
  }
  out.halfPixelFixup = s.viewport.width && s.viewport.height
                           ? std::array<float, 2>{1.0f / s.viewport.width, 1.0f / s.viewport.height}
                           : std::array<float, 2>{};
  out.viewportOrigin = {float(s.viewport.x), float(s.viewport.y)};
  out.viewportSize = {float(std::max(1u, s.viewport.width)),
                      float(std::max(1u, s.viewport.height))};
  auto f = [&](u32 key) { return std::bit_cast<float>(s.renderStates[key]); };
  out.fogStart = f(RS_FOG_START);
  out.fogEnd = f(RS_FOG_END);
  out.fogDensity = f(RS_FOG_DENSITY);
  out.fogMode = s.renderStates[RS_FOG_FROM_VERTEX];
  out.rangeFog = s.renderStates[RS_RANGE_FOG] != 0;
  out.pointSize = f(RS_POINTSIZE);
  out.pointSizeMin = f(RS_POINTSIZE_MIN);
  out.pointSizeMax = f(RS_POINTSIZE_MAX);
  out.pointScaleA = f(RS_POINTSCALE_A);
  out.pointScaleB = f(RS_POINTSCALE_B);
  out.pointScaleC = f(RS_POINTSCALE_C);
  return out;
}

state::FfpPsConsts ffpPixelConstants(const DirectEncodeState& s) {
  state::FfpPsConsts out;
  out.textureFactor = argb(s.renderStates[RS_TEXTURE_FACTOR]);
  out.alphaTestEnable = !debug::disableAlphaTest() && (s.renderStates[RS_ALPHA_TEST_ENABLE] != 0u);
  out.alphaTestFunc = s.renderStates[RS_ALPHA_FUNC];
  u32 fogMode = s.renderStates[RS_FOG_TABLE_MODE];
  u32 fogSource = 0u;
  if (s.renderStates[RS_FOG_ENABLE] == 0u) {
    fogMode = static_cast<u32>(FogMode::None);
  } else if (fogMode == static_cast<u32>(FogMode::None)) {
    fogMode = s.renderStates[RS_FOG_FROM_VERTEX];
    fogSource = fogMode != static_cast<u32>(FogMode::None) ? 1u : 0u;
  }
  out.fogMode = fogMode;
  out.fogSource = fogSource;
  out.fogColor = argb(s.renderStates[RS_FOG_COLOR]);
  out.alphaRef = static_cast<float>(s.renderStates[RS_ALPHA_REF]) / 255.0f;
  out.fogStart = std::bit_cast<float>(s.renderStates[RS_FOG_START]);
  out.fogEnd = std::bit_cast<float>(s.renderStates[RS_FOG_END]);
  out.fogDensity = std::bit_cast<float>(s.renderStates[RS_FOG_DENSITY]);
  for (u32 stage = 0; stage < core::kMaxTextureStages; ++stage) {
    const auto& tss = s.textureStageStates[stage];
    out.stageConstants[stage] = argb(tss[core::TSS_CONSTANT]);
    out.bumpEnvMat[stage] = {
        std::bit_cast<float>(tss[core::TSS_BUMPENVMAT00]),
        std::bit_cast<float>(tss[core::TSS_BUMPENVMAT01]),
        std::bit_cast<float>(tss[core::TSS_BUMPENVMAT10]),
        std::bit_cast<float>(tss[core::TSS_BUMPENVMAT11]),
    };
    out.bumpEnvLum[stage] = {
        std::bit_cast<float>(tss[core::TSS_BUMPENVLSCALE]),
        std::bit_cast<float>(tss[core::TSS_BUMPENVLOFFSET]),
    };
  }
  return out;
}

bool masksIntersect(const std::array<std::uint64_t, 4>& a,
                    const std::array<std::uint64_t, 4>& b) noexcept {
  return ((a[0] & b[0]) | (a[1] & b[1]) | (a[2] & b[2]) | (a[3] & b[3])) != 0ull;
}

bool maskNonZero(const std::array<std::uint64_t, 4>& a) noexcept {
  return (a[0] | a[1] | a[2] | a[3]) != 0ull;
}

void clearFloatMaskPrefix(std::array<std::uint64_t, 4>& mask, std::size_t count) noexcept {
  for (std::size_t w = 0; w < 4u && count > 0u; ++w) {
    const std::size_t bits = std::min<std::size_t>(count, 64u);
    if (bits == 64u) {
      mask[w] = 0ull;
    } else {
      mask[w] &= ~((1ull << bits) - 1ull);
    }
    count -= bits;
  }
}

void setFloatMaskPrefix(std::array<std::uint64_t, 4>& mask, std::size_t count) noexcept {
  for (std::size_t w = 0; w < 4u && count > 0u; ++w) {
    const std::size_t bits = std::min<std::size_t>(count, 64u);
    if (bits == 64u) {
      mask[w] = ~0ull;
    } else {
      mask[w] |= ((1ull << bits) - 1ull);
    }
    count -= bits;
  }
}

// A captured entry is authoritative, including failure: never substitute the
// mutable rename-ring mirror when a captured identity is missing or invalid.
struct BufferView {
  metal_base::MtlBufferRef buffer{};
  u64 offset = 0, size = 0, gpuAddress = 0;
  const std::byte* contents = nullptr;
  // Non-zero when resolved via a NOOVERWRITE zero-copy UMA slice override:
  // `offset` and `contents` correspond to logical D3D9 buffer byte `sliceBaseDstOffset`.
  u64 sliceBaseDstOffset = 0;
};
bool bufferView(resources::Pool& pool, resources::BufferHandleCache& bufCache, Handle handle,
                std::span<const DirectWireBufferSnapshot> snapshots,
                std::span<const DirectBufferUploadOverride> overrides, BufferView& out,
                u64 hintByteOffset = 0u, u64 hintByteSize = 0u) {
  // Search overrides newest-first so slice overrides match exact [dstOffset, dstOffset+size).
  for (std::size_t idx = overrides.size(); idx > 0u; --idx) {
    const auto& ov = overrides[idx - 1u];
    if (ov.buffer != handle) continue;
    if (ov.isSliceOverride) {
      if (hintByteOffset >= ov.dstOffset && hintByteOffset - ov.dstOffset <= ov.size &&
          hintByteSize <= ov.size - (hintByteOffset - ov.dstOffset)) {
        if (!ov.backingIdentity || ov.offset > std::numeric_limits<u64>::max() - ov.size)
          return false;
        const u64 delta = hintByteOffset - ov.dstOffset;
        out = {metal_base::MtlBufferRef{ov.backingIdentity},
               ov.offset + delta,
               ov.size - delta,
               ov.gpuAddress,
               reinterpret_cast<const std::byte*>(ov.contentsAddress) + delta,
               hintByteOffset};
        return true;
      }
      continue;
    }
    if (!ov.backingIdentity || ov.offset > std::numeric_limits<u64>::max() - ov.size) return false;
    out = {
        metal_base::MtlBufferRef{ov.backingIdentity},           ov.offset, ov.size, ov.gpuAddress,
        reinterpret_cast<const std::byte*>(ov.contentsAddress), 0u};
    return true;
  }
  if (snapshots.size() > 8u) {
    const auto it = std::lower_bound(
        snapshots.begin(), snapshots.end(), handle.value,
        [](const DirectWireBufferSnapshot& b, u64 key) noexcept { return b.buffer.value < key; });
    if (it != snapshots.end() && it->buffer == handle) {
      if (!it->backingIdentity || it->offset > std::numeric_limits<u64>::max() - it->size)
        return false;
      out = {metal_base::MtlBufferRef{it->backingIdentity},
             it->offset,
             it->size,
             it->gpuAddress,
             reinterpret_cast<const std::byte*>(it->contentsAddress),
             0u};
      return true;
    }
  } else {
    for (const auto& b : snapshots) {
      if (b.buffer != handle) continue;
      if (!b.backingIdentity || b.offset > std::numeric_limits<u64>::max() - b.size) return false;
      out = {metal_base::MtlBufferRef{b.backingIdentity},           b.offset, b.size, b.gpuAddress,
             reinterpret_cast<const std::byte*>(b.contentsAddress), 0u};
      return true;
    }
  }
  const auto* b = pool.findBuffer(handle.value, bufCache);
  if (!b || !b->buffer || b->hasVersionedBacking()) return false;
  out = {metal_base::MtlBufferRef{b->buffer.handle}, 0, b->desc.size, b->gpuAddress,
         static_cast<const std::byte*>(b->contents), 0u};
  return true;
}
u64 vertexCount(u32 type, u32 primitives) {
  switch (type) {
    case 1:
      return primitives;
    case 2:
      return u64(primitives) * 2;
    case 3:
      return u64(primitives) + 1;
    case 4:
      return u64(primitives) * 3;
    case 5:
    case 6:
      return u64(primitives) + 2;
    default:
      return 0;
  }
}
}  // namespace

MetalDirectBackendOps::CachedShaderUsage MetalDirectBackendOps::resolveShaderUsage(
    const core::ShaderRef& ref, bool vertex) {
  constexpr std::uint32_t kAllFragmentMask = (1u << kMaxFragmentSamplers) - 1u;
  constexpr std::uint32_t kAllVertexMask = ((1u << kMaxVertexTextureSamplers) - 1u)
                                           << kVertexTextureSampler0;
  if (!ref.isBytecode()) {
    CachedShaderUsage fallback{};
    fallback.constants.unknown = false;
    return fallback;
  }
  const auto key = ref.hash ^ (vertex ? 0x5653ull : 0x5053ull);
  if (const auto* hit = shaderUsageCache_.find(key)) return *hit;
  CachedShaderUsage result{};
  auto& bounds = result.constants;
  result.samplerMask = vertex ? kAllVertexMask : kAllFragmentMask;
  const auto module = translator::detail_::translateD3DBytecodeToSpirv(ref, vertex, {});
  if (const auto* bc = ref.bytecode(); bc && !bc->bytes.empty() && !module.instructions.empty()) {
    const auto usage = translator::detail_::collectConstantUsage(module);
    bounds.floatCount = static_cast<std::uint16_t>(std::min(usage.floatCount, 65535u));
    bounds.intCount = static_cast<std::uint16_t>(std::min(usage.intCount, 65535u));
    bounds.boolCount = static_cast<std::uint16_t>(std::min(usage.boolCount, 65535u));
    bounds.unknown = false;
    bounds.indexedFloat |= usage.hasIndexedFloat;
    bounds.indexedInt |= usage.hasIndexedInt;
    bounds.indexedBool |= usage.hasIndexedBool;
    using namespace translator::detail_;
    using namespace d3d9bc;
    std::uint32_t samplerMask = 0;
    if (!vertex) {
      const auto samplers = collectPixelSamplerUsage(module, {});
      const std::size_t limit = std::min<std::size_t>(samplers.size(), kMaxFragmentSamplers);
      for (std::size_t s = 0; s < limit; ++s) {
        if (!samplers[s]) continue;
        samplerMask |= (1u << s);
      }
      std::array<std::uint8_t, 4> writtenColorChans{};
      std::uint32_t cfDepth = 0u;
      for (const auto& instruction : module.instructions) {
        if (instruction.opcode == kD3DSIO_IF || instruction.opcode == kD3DSIO_IFC ||
            instruction.opcode == kD3DSIO_LOOP || instruction.opcode == kD3DSIO_REP ||
            instruction.opcode == kD3DSIO_CALL || instruction.opcode == kD3DSIO_CALLNZ) {
          ++cfDepth;
        } else if (instruction.opcode == kD3DSIO_ENDIF || instruction.opcode == kD3DSIO_ENDLOOP ||
                   instruction.opcode == kD3DSIO_ENDREP) {
          if (cfDepth > 0u) --cfDepth;
        }
        if (instruction.opcode == kD3DSIO_TEXBEM || instruction.opcode == kD3DSIO_TEXBEML ||
            instruction.opcode == kD3DSIO_BEM) {
          result.readsFfpPs = true;
        }
        if (instruction.opcode == kD3DSIO_TEXKILL) {
          result.psUsesDiscard = true;
        }
        if (opcodeWritesFirstOperand(instruction.opcode) && !instruction.operands.empty()) {
          const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
          if (dst.kind == D3DRegisterKind::DepthOut) {
            result.psWritesDepth = true;
          } else if (cfDepth == 0u && dst.kind == D3DRegisterKind::ColorOut && dst.index < 4u) {
            writtenColorChans[dst.index] |=
                static_cast<std::uint8_t>(decodeWriteMask(instruction.operands[0]) & 0xfu);
          }
        }
      }
      if (module.major <= 1u) {
        result.psWrittenColorMask = 1u;
      } else {
        for (std::uint8_t c = 0u; c < 4u; ++c) {
          if (writtenColorChans[c] == 0xfu) {
            result.psWrittenColorMask |= static_cast<std::uint8_t>(1u << c);
          }
        }
      }
      result.psTileCoordProofs = analyzePixelShaderTileCoords(module);
      result.psLivenessNoFog = translator::collectTranslatedFragmentVaryingLiveness(module, false);
      result.psLivenessWithFog = translator::collectTranslatedFragmentVaryingLiveness(module, true);
      result.hasPsLiveness = true;
    } else {
      std::array<std::int8_t, 16> vsOutSemantic{};
      vsOutSemantic.fill(-1);  // -2 = POSITION, 0..7 = TEXCOORD[k]
      bool vsHasControlFlow = false;
      bool vsPosDirectOk = false;
      bool vsPosTouched = false;
      std::array<std::int8_t, 8> vsPassTc{};
      vsPassTc.fill(-1);  // -1 = unseen, 0..7 = direct input TC, -2 = disqualified
      for (const auto& instruction : module.instructions) {
        if (instruction.opcode == kD3DSIO_DCL && instruction.operands.size() >= 2) {
          const u32 semanticToken = instruction.operands[0];
          const auto dst = decodeRegisterRef(instruction.operands[1], module.stage);
          const u32 usage = (semanticToken & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT;
          const u32 usageIdx =
              (semanticToken & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT;
          if (dst.kind == D3DRegisterKind::Input && dst.index < 16u) {
            result.vertexInputs.dclMask |= static_cast<std::uint16_t>(1u << dst.index);
            result.vertexInputs.usage[dst.index] = static_cast<std::uint8_t>(usage);
            result.vertexInputs.usageIndex[dst.index] = static_cast<std::uint8_t>(usageIdx);
            result.vertexInputs.valid = true;
          } else if (module.major >= 3u && dst.kind == D3DRegisterKind::TexCoordOut &&
                     dst.index < 16u) {
            if (usage == kD3DDeclUsagePosition && usageIdx == 0u) {
              vsOutSemantic[dst.index] = -2;
            } else if (usage == kD3DDeclUsageTexcoord && usageIdx < 8u) {
              vsOutSemantic[dst.index] = static_cast<std::int8_t>(usageIdx);
            }
          }
          continue;
        }
        if (instruction.opcode == kD3DSIO_IF || instruction.opcode == kD3DSIO_IFC ||
            instruction.opcode == kD3DSIO_LOOP || instruction.opcode == kD3DSIO_REP ||
            instruction.opcode == kD3DSIO_CALL || instruction.opcode == kD3DSIO_CALLNZ) {
          vsHasControlFlow = true;
        }
        if (instruction.opcode != kD3DSIO_COMMENT && instruction.opcode != kD3DSIO_PHASE &&
            instruction.opcode != kD3DSIO_DEF && instruction.opcode != kD3DSIO_DEFI &&
            instruction.opcode != kD3DSIO_DEFB) {
          const size_t firstSrc = opcodeWritesFirstOperand(instruction.opcode) ? 1u : 0u;
          for (size_t i = firstSrc; i < instruction.operands.size(); ++i) {
            const auto reg = decodeRegisterRef(instruction.operands[i], module.stage);
            if (reg.kind != D3DRegisterKind::Input) continue;
            if (i < instruction.relAddrTokens.size() && instruction.relAddrTokens[i] != 0u) {
              result.vertexInputs.indexedInputRead = true;
            }
            if (reg.index < 16u) {
              result.vertexInputs.readMask |= static_cast<std::uint16_t>(1u << reg.index);
            }
          }
          if (opcodeWritesFirstOperand(instruction.opcode) && !instruction.operands.empty()) {
            const u32 dstTok = instruction.operands[0];
            const auto dst = decodeRegisterRef(dstTok, module.stage);
            const bool isPosOut = (dst.kind == D3DRegisterKind::RastOut && dst.index == 0u) ||
                                  (module.major >= 3u && dst.kind == D3DRegisterKind::TexCoordOut &&
                                   dst.index < 16u && vsOutSemantic[dst.index] == -2);
            std::int8_t outTc = -1;
            if (module.major < 3u && dst.kind == D3DRegisterKind::TexCoordOut && dst.index < 8u) {
              outTc = static_cast<std::int8_t>(dst.index);
            } else if (module.major >= 3u && dst.kind == D3DRegisterKind::TexCoordOut &&
                       dst.index < 16u && vsOutSemantic[dst.index] >= 0) {
              outTc = vsOutSemantic[dst.index];
            }
            if (isPosOut) {
              bool ok = false;
              if (!vsPosTouched && instruction.opcode == kD3DSIO_MOV &&
                  instruction.operands.size() >= 2u && decodeDestModifier(dstTok) == 0u &&
                  (decodeWriteMask(dstTok) & 0xfu) == 0xfu) {
                const u32 srcTok = instruction.operands[1];
                const auto src = decodeRegisterRef(srcTok, module.stage);
                const auto swiz = decodeSwizzle(srcTok);
                if (src.kind == D3DRegisterKind::Input && src.index < 16u &&
                    (result.vertexInputs.dclMask & (1u << src.index)) != 0u &&
                    result.vertexInputs.usage[src.index] == kD3DDeclUsagePosition &&
                    result.vertexInputs.usageIndex[src.index] == 0u &&
                    decodeSourceModifier(srcTok) == 0u && swiz[0] == 0u && swiz[1] == 1u &&
                    swiz[2] == 2u && swiz[3] == 3u) {
                  ok = true;
                }
              }
              vsPosTouched = true;
              vsPosDirectOk = ok;
            } else if (outTc >= 0 && outTc < 8) {
              bool ok = false;
              std::int8_t srcTc = -1;
              if (vsPassTc[outTc] == -1 && instruction.opcode == kD3DSIO_MOV &&
                  instruction.operands.size() >= 2u && decodeDestModifier(dstTok) == 0u &&
                  (decodeWriteMask(dstTok) & 0x3u) == 0x3u) {
                const u32 srcTok = instruction.operands[1];
                const auto src = decodeRegisterRef(srcTok, module.stage);
                const auto swiz = decodeSwizzle(srcTok);
                if (src.kind == D3DRegisterKind::Input && src.index < 16u &&
                    (result.vertexInputs.dclMask & (1u << src.index)) != 0u &&
                    result.vertexInputs.usage[src.index] == kD3DDeclUsageTexcoord &&
                    result.vertexInputs.usageIndex[src.index] < 8u &&
                    decodeSourceModifier(srcTok) == 0u && swiz[0] == 0u && swiz[1] == 1u) {
                  srcTc = static_cast<std::int8_t>(result.vertexInputs.usageIndex[src.index]);
                  ok = true;
                }
              }
              vsPassTc[outTc] = ok ? srcTc : static_cast<std::int8_t>(-2);
            }
          }
        }
        if (!isTextureSampleOpcode(instruction.opcode)) continue;
        const u32 s = textureSamplerIndex(instruction, module.stage);
        if (s < kMaxVertexTextureSamplers) samplerMask |= (1u << (kVertexTextureSampler0 + s));
      }
      if (!vsHasControlFlow && !result.vertexInputs.indexedInputRead && samplerMask == 0u &&
          vsPosDirectOk) {
        result.vsIsDirectNdcPassThrough = true;
        for (std::size_t t = 0u; t < 8u; ++t) {
          result.vsPassthroughTexcoord[t] =
              (vsPassTc[t] >= 0) ? vsPassTc[t] : static_cast<std::int8_t>(-1);
        }
      }
    }
    result.samplerMask = samplerMask;
    std::array<bool, 256> defFloat{};
    std::array<bool, 16> defInt{};
    std::array<bool, 16> defBool{};
    for (const auto& instruction : module.instructions) {
      if (instruction.operands.empty()) continue;
      const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
      // Match the emitter's indexed-destination promotion, not just indexed reads.
      if (opcodeWritesFirstOperand(instruction.opcode) && !instruction.relAddrTokens.empty() &&
          instruction.relAddrTokens[0] != 0u) {
        switch (dst.kind) {
          case D3DRegisterKind::ConstFloat:
            bounds.indexedFloat = true;
            break;
          case D3DRegisterKind::ConstInt:
            bounds.indexedInt = true;
            break;
          case D3DRegisterKind::ConstBool:
            bounds.indexedBool = true;
            break;
          default:
            break;
        }
      }
      if (instruction.opcode == kD3DSIO_DEF && instruction.operands.size() >= 5 &&
          dst.kind == D3DRegisterKind::ConstFloat && dst.index < defFloat.size())
        defFloat[dst.index] = true;
      if (instruction.opcode == kD3DSIO_DEFI && instruction.operands.size() >= 5 &&
          dst.kind == D3DRegisterKind::ConstInt && dst.index < defInt.size())
        defInt[dst.index] = true;
      if (instruction.opcode == kD3DSIO_DEFB && instruction.operands.size() >= 2 &&
          dst.kind == D3DRegisterKind::ConstBool && dst.index < defBool.size())
        defBool[dst.index] = true;
    }
    ConstantUsage hostReads;
    const auto noteHostRead = [&](D3DRegisterKind kind, u32 index) {
      switch (kind) {
        case D3DRegisterKind::ConstFloat:
          if (index < defFloat.size() && defFloat[index]) return;
          if (index < 256u) {
            result.usedFloatMask[index >> 6] |= (1ull << (index & 63u));
          }
          break;
        case D3DRegisterKind::ConstInt:
          if (index < defInt.size() && defInt[index]) return;
          break;
        case D3DRegisterKind::ConstBool:
          if (index < defBool.size() && defBool[index]) return;
          break;
        default:
          return;
      }
      noteConstantUsage(hostReads, kind, index);
    };
    for (const auto& instruction : module.instructions) {
      // Keep source classification identical to collectConstantUsage: control
      // flow can read operand zero, while DEF operands are literal bits.
      std::size_t sourceBegin = 1;
      switch (instruction.opcode) {
        case kD3DSIO_IF:
        case kD3DSIO_IFC:
        case kD3DSIO_BREAKP:
        case kD3DSIO_TEXDEPTH:
        case kD3DSIO_REP:
          sourceBegin = 0;
          break;
        case kD3DSIO_LOOP:
          sourceBegin = instruction.operands.size() > 1 ? 1u : 0u;
          break;
        case kD3DSIO_DEF:
        case kD3DSIO_DEFI:
        case kD3DSIO_DEFB:
        case kD3DSIO_DCL:
        case kD3DSIO_LABEL:
        case kD3DSIO_CALL:
          sourceBegin = instruction.operands.size();
          break;
        default:
          break;
      }
      for (std::size_t i = sourceBegin; i < instruction.operands.size(); ++i) {
        const auto src = decodeRegisterRef(instruction.operands[i], module.stage);
        noteHostRead(src.kind, src.index);
      }
      const auto rows = matrixConstantRows(instruction.opcode);
      if (rows > 1 && instruction.operands.size() > 2) {
        const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
        if (base.kind == D3DRegisterKind::ConstFloat)
          for (u32 r = 0; r < rows; ++r)
            noteHostRead(base.kind, base.index + r);
      }
    }
    // H226 hoists DEF-only banks into immutable locals. Runtime-written banks
    // still copy the entire usage prefix from the host buffer before execution.
    if (!bounds.indexedFloat && !usage.floatRuntimeWrite)
      bounds.floatCount = static_cast<std::uint16_t>(std::min(hostReads.floatCount, 65535u));
    if (!bounds.indexedInt && !usage.intRuntimeWrite)
      bounds.intCount = static_cast<std::uint16_t>(std::min(hostReads.intCount, 65535u));
    if (!bounds.indexedBool && !usage.boolRuntimeWrite)
      bounds.boolCount = static_cast<std::uint16_t>(std::min(hostReads.boolCount, 65535u));
    if (bounds.indexedFloat || bounds.unknown) {
      result.usedFloatMask.fill(~0ull);
    } else if (usage.floatRuntimeWrite) {
      setFloatMaskPrefix(result.usedFloatMask, std::min<std::size_t>(bounds.floatCount, 256u));
    }
  } else {
    result.usedFloatMask.fill(~0ull);
  }
  if (shaderUsageCache_.size() > 4096) shaderUsageCache_.clear();
  shaderUsageCache_.emplace(key, result);
  return result;
}

core::ShaderConstantUsageBounds MetalDirectBackendOps::resolveShaderConstantUsage(
    const core::ShaderRef& ref, bool vertex) {
  return resolveShaderUsage(ref, vertex).constants;
}

std::uint32_t MetalDirectBackendOps::resolveSampledTextureMaskForShaders(
    core::Handle vs, core::Handle ps, std::uint32_t ffpStageMask) {
  constexpr std::uint32_t kAllFragmentMask = (1u << kMaxFragmentSamplers) - 1u;
  constexpr std::uint32_t kAllVertexMask = ((1u << kMaxVertexTextureSamplers) - 1u)
                                           << kVertexTextureSampler0;
  // Query a small direct-mapped cache keyed by (handle, isVs) so ChunkPassDag
  // lookahead scans never clobber the hot draw-path cachedVsHandle_/cachedPsHandle_.
  auto lookupMask = [&](core::Handle h, bool isVs, std::uint32_t fallbackMask) -> std::uint32_t {
    if (!h) return 0u;
    if (isVs && h == cachedVsHandle_ && cachedVsUsageValid_) {
      return cachedVsUsage_.samplerMask;
    }
    if (!isVs && h == cachedPsHandle_ && cachedPsUsageValid_) {
      return cachedPsUsage_.samplerMask;
    }
    const std::uint64_t tagged = (h.value << 1u) | (isVs ? 1ull : 0ull);
    auto& slot = shaderSamplerMaskCache_[tagged & (kSamplerMaskCacheSize - 1u)];
    if (slot.taggedHandle == tagged) {
      return slot.samplerMask;
    }
    ShaderRef ref;
    const bool ok =
        isVs ? (cachedDrawAdapter_.resolveVertexShader &&
                cachedDrawAdapter_.resolveVertexShader(cachedDrawAdapter_.userdata, h, ref))
             : (cachedDrawAdapter_.resolvePixelShader &&
                cachedDrawAdapter_.resolvePixelShader(cachedDrawAdapter_.userdata, h, ref));
    if (!ok) {
      return fallbackMask;
    }
    const std::uint32_t mask = resolveShaderUsage(ref, isVs).samplerMask;
    slot.taggedHandle = tagged;
    slot.samplerMask = mask;
    return mask;
  };
  const std::uint32_t fragMask = ps ? lookupMask(ps, false, kAllFragmentMask) : ffpStageMask;
  const std::uint32_t vertMask = vs ? lookupMask(vs, true, kAllVertexMask) : 0u;
  return fragMask | vertMask;
}

std::uint32_t MetalDirectBackendOps::resolveSampledTextureMask(const DirectEncodeState& s) {
  std::uint32_t ffpStageMask = 0;
  if (!s.pixelShader) {
    for (unsigned stage = 0; stage < kMaxTextureStages; ++stage) {
      if (s.textureStageStates[stage][TSS_COLOR_OP] != static_cast<u32>(TextureOp::Disable) ||
          s.textureStageStates[stage][TSS_ALPHA_OP] != static_cast<u32>(TextureOp::Disable))
        ffpStageMask |= (1u << stage);
    }
  }
  return resolveSampledTextureMaskForShaders(s.vertexShader, s.pixelShader, ffpStageMask);
}

SubpassDrawFusionCheck MetalDirectBackendOps::inspectSubpassDrawFusion(
    const DirectEncodeState& s, std::uint32_t recordType,
    const D9CCommandChunkWireDrawHeader& drawHeader,
    std::span<const DirectWireHandleRef> resolvedHandles,
    std::span<const DirectWireBufferSnapshot> bufferSnapshots,
    std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
    std::span<const std::uint64_t> earlierWrittenOwningIds, std::uint32_t rtWidth,
    std::uint32_t rtHeight) {
  (void)resolvedHandles;
  SubpassDrawFusionCheck out{};
  auto reject = [&](SubpassFusionDiagReason r) noexcept -> SubpassDrawFusionCheck {
    out.eligible = false;
    out.rejectReason = r;
    return out;
  };
  if (passLoweringMode_ != PassLoweringMode::Tbdr || rtWidth == 0u || rtHeight == 0u ||
      earlierWrittenOwningIds.empty()) {
    return reject(SubpassFusionDiagReason::RejectSurfaceIneligible);
  }
  if (!s.pixelShader) {
    return reject(SubpassFusionDiagReason::RejectNoPs);
  }
  if (debug::forcePixelVFlip() || debug::forceTextureWhite() ||
      debug::forceFullscreenVertexShader() || debug::forceFragmentShaderColor()) {
    return reject(SubpassFusionDiagReason::RejectSurfaceIneligible);
  }
  if (s.viewport.x != 0u || s.viewport.y != 0u || s.viewport.width != rtWidth ||
      s.viewport.height != rtHeight) {
    return reject(SubpassFusionDiagReason::RejectViewport);
  }
  if (s.renderStates[RS_SRGB_WRITE_ENABLE] != 0u) {
    return reject(SubpassFusionDiagReason::RejectSrgb);
  }
  const bool isIndexed = (recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE ||
                          recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
  const bool isUp = (recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                     recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
  if (!isIndexed && recordType != D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP &&
      recordType != D9C_COMMAND_RECORD_DRAW_PRIMITIVE) {
    return reject(SubpassFusionDiagReason::RejectSurfaceIneligible);
  }

  auto adapter = cachedDrawAdapter_;
  if (!adapter.resolvePixelShader) {
    DirectQueryIssueAdapter qTmp{};
    DirectPresentDescAdapter pTmp{};
    queue_.copyDirectAdapters(adapter, qTmp, pTmp);
    cachedDrawAdapter_ = adapter;
  }
  if (!adapter.resolvePixelShader) return reject(SubpassFusionDiagReason::RejectNoPs);

  ShaderRef psRef{};
  if (!adapter.resolvePixelShader(adapter.userdata, s.pixelShader, psRef)) {
    return reject(SubpassFusionDiagReason::RejectNoPs);
  }
  const CachedShaderUsage psUsage = resolveShaderUsage(psRef, false);

  CachedShaderUsage vsUsage{};
  bool hasResolvedVs = false;
  if (s.vertexShader) {
    if (!adapter.resolveVertexShader)
      return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
    ShaderRef vsRef{};
    if (!adapter.resolveVertexShader(adapter.userdata, s.vertexShader, vsRef)) {
      return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
    }
    vsUsage = resolveShaderUsage(vsRef, true);
    hasResolvedVs = true;
  }

  auto isEarlierWritten = [&](std::uint64_t owningId) noexcept -> bool {
    if (owningId == 0u) return false;
    for (std::uint64_t id : earlierWrittenOwningIds) {
      if (id == owningId) return true;
    }
    return false;
  };

  // Refuse if vertex stage samples any texture produced by an earlier subpass.
  if (hasResolvedVs) {
    const std::uint32_t vsSamp = vsUsage.samplerMask >> kVertexTextureSampler0;
    for (std::uint32_t v = 0u; v < kMaxVertexTextureSamplers; ++v) {
      if ((vsSamp & (1u << v)) == 0u) continue;
      const core::Handle texH = s.textures[kVertexTextureSampler0 + v];
      if (texH && isEarlierWritten(resolveSampledTextureOwningId(texH))) {
        return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
      }
    }
  }

  struct RequiredTcInput {
    bool isTexcoord = false;
    bool isZW = false;
    std::int8_t tcIdx = -1;
    float scaleU = 1.0f;
    float biasU = 0.0f;
    float scaleV = 1.0f;
    float biasV = 0.0f;
  };
  std::array<RequiredTcInput, kMaxTileReadsPerSubpass> requiredInputs{};
  bool needsTexcoordGeometryProof = false;
  const std::span<const float> psConstF(&s.psConstF[0][0], s.psConstF.size() * 4u);

  const std::uint32_t psSamp = psUsage.samplerMask & 0xffffu;
  for (std::uint32_t stage = 0u; stage < kMaxFragmentSamplers; ++stage) {
    if ((psSamp & (1u << stage)) == 0u) continue;
    const core::Handle texH = s.textures[stage];
    if (!texH) continue;
    const std::uint64_t owningId = resolveSampledTextureOwningId(texH);
    if (!isEarlierWritten(owningId)) continue;

    // This sampler reads an earlier subpass RT -> MUST satisfy strict 1:1 tile-read proof.
    const auto& proof = psUsage.psTileCoordProofs[stage];
    if (!proof.isValid()) return reject(SubpassFusionDiagReason::RejectPsCoord);
    if (s.samplerStates[stage][SAMP_SRGB_TEXTURE] != 0u) {
      return reject(SubpassFusionDiagReason::RejectSrgb);
    }
    if (s.samplerStates[stage][SAMP_MIPMAP_LOD_BIAS] == kFourCcGet4) {
      return reject(SubpassFusionDiagReason::RejectTexFormat);
    }
    const auto* texRec = findCachedTexture(texH.value);
    if (!texRec || !texRec->texture) return reject(SubpassFusionDiagReason::RejectTexFormat);
    if (texRec->desc.type != TextureType::TwoD || texRec->desc.width != rtWidth ||
        texRec->desc.height != rtHeight || texRec->desc.levels > 1u) {
      return reject(SubpassFusionDiagReason::RejectTexFormat);
    }
    if ((texRec->desc.usage & core::UsageDepthStencil) != 0u) {
      return reject(SubpassFusionDiagReason::RejectTexFormat);
    }
    if (texRec->desc.format == Format::X8R8G8B8 || texRec->desc.format == Format::X8B8G8R8) {
      return reject(SubpassFusionDiagReason::RejectTexFormat);
    }
    for (std::uint8_t r = 0u; r < out.tileInputCount; ++r) {
      if (out.tileInputOwningIds[r] == owningId) {
        return reject(SubpassFusionDiagReason::RejectPlannerOther);
      }
    }
    if (out.tileInputCount >= kMaxTileReadsPerSubpass) {
      return reject(SubpassFusionDiagReason::RejectPlannerOther);
    }
    const std::uint8_t slot = out.tileInputCount;
    if (proof.isVPos()) {
      const bool pointFilter = (s.samplerStates[stage][SAMP_MIN_FILTER] <= 1u &&
                                s.samplerStates[stage][SAMP_MAG_FILTER] <= 1u);
      if (!evaluatePsVPosPixelAligned1To1(proof, psConstF, rtWidth, rtHeight, pointFilter)) {
        return reject(SubpassFusionDiagReason::RejectPsCoord);
      }
      requiredInputs[slot].isTexcoord = false;
    } else {
      float su = 1.0f, bu = 0.0f, sv = 1.0f, bv = 0.0f;
      if (!evaluatePsTexcoordAffine(proof, psConstF, su, bu, sv, bv)) {
        return reject(SubpassFusionDiagReason::RejectPsCoord);
      }
      requiredInputs[slot].isTexcoord = true;
      requiredInputs[slot].isZW = (proof.kind == PsSamplerTileCoordProof::Kind::TexcoordZW);
      requiredInputs[slot].tcIdx = static_cast<std::int8_t>(proof.tcIndex);
      requiredInputs[slot].scaleU = su;
      requiredInputs[slot].biasU = bu;
      requiredInputs[slot].scaleV = sv;
      requiredInputs[slot].biasV = bv;
      needsTexcoordGeometryProof = true;
    }
    out.tileInputSamplers[slot] = static_cast<std::uint8_t>(stage);
    out.tileInputOwningIds[slot] = owningId;
    ++out.tileInputCount;
  }

  if (out.tileInputCount == 0u) return reject(SubpassFusionDiagReason::RejectSurfaceIneligible);

  // If EVERY fused tile input is proven 1:1 via screen-space VPOS (with full RT viewport),
  // every rasterized pixel (px, py) reads its own tile pixel regardless of VS or mesh geometry.
  if (!needsTexcoordGeometryProof) {
    out.eligible = true;
    out.rejectReason = SubpassFusionDiagReason::None;
    return out;
  }

  if (hasResolvedVs && !vsUsage.vsIsDirectNdcPassThrough) {
    return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
  }

  const auto topology = static_cast<PrimitiveType>(drawHeader.primitiveType);
  std::uint32_t vertexCount = 0u;
  if (topology == PrimitiveType::TriangleList) {
    if (drawHeader.primitiveCount < 1u || drawHeader.primitiveCount > 2u) {
      return reject(SubpassFusionDiagReason::RejectPrimCount);
    }
    vertexCount = drawHeader.primitiveCount * 3u;
  } else if (topology == PrimitiveType::TriangleStrip) {
    if (drawHeader.primitiveCount < 1u || drawHeader.primitiveCount > 2u) {
      return reject(SubpassFusionDiagReason::RejectPrimCount);
    }
    vertexCount = drawHeader.primitiveCount + 2u;
  } else {
    return reject(SubpassFusionDiagReason::RejectPrimCount);
  }

  // Resolve readable buffer slice helper (snapshot first, then live UMA pool record).
  auto resolveReadableBuffer = [&](core::Handle h, std::uint64_t byteOffset,
                                   const std::byte*& outPtr, std::size_t& outSize) noexcept {
    outPtr = nullptr;
    outSize = 0u;
    if (!h) return;
    for (const auto& snap : bufferSnapshots) {
      if (snap.buffer == h && snap.contentsAddress != 0u && snap.size >= byteOffset) {
        outPtr =
            reinterpret_cast<const std::byte*>(static_cast<std::uintptr_t>(snap.contentsAddress)) +
            byteOffset;
        outSize = static_cast<std::size_t>(snap.size - byteOffset);
        return;
      }
    }
    const auto* bufRec = findCachedBuffer(h.value);
    if (bufRec && bufRec->contents != nullptr && bufRec->desc.size >= byteOffset) {
      outPtr = static_cast<const std::byte*>(bufRec->contents) + byteOffset;
      outSize = static_cast<std::size_t>(bufRec->desc.size - byteOffset);
    }
  };

  // Resolve stream-0 vertex bytes and optional index bytes for geometry 1:1 proof.
  const std::byte* vertexBytes = nullptr;
  std::size_t vertexByteSize = 0u;
  std::uint32_t stride = 0u;
  const std::byte* indexBytes = nullptr;
  std::size_t indexByteSize = 0u;
  bool indexIs32Bit = false;
  std::int32_t baseVertex = 0;
  std::uint32_t startIndex = 0u;

  if (isUp) {
    vertexBytes = upVertexBytes.data();
    vertexByteSize = upVertexBytes.size();
    stride = drawHeader.stride;
    if (isIndexed) {
      indexBytes = upIndexBytes.data();
      indexByteSize = upIndexBytes.size();
      indexIs32Bit = (drawHeader.indexFormat == 102u /* D3DFMT_INDEX32 */);
      baseVertex = 0;
      startIndex = 0u;
    }
  } else {
    const auto& st0 = s.streams[0];
    if (!st0.handle || st0.stride == 0u) {
      return reject(SubpassFusionDiagReason::RejectUnreadableBuffer);
    }
    stride = st0.stride;
    const std::uint64_t vbBase =
        isIndexed ? static_cast<std::uint64_t>(st0.offset)
                  : (static_cast<std::uint64_t>(st0.offset) +
                     static_cast<std::uint64_t>(drawHeader.startVertex) * stride);
    resolveReadableBuffer(st0.handle, vbBase, vertexBytes, vertexByteSize);
    if (isIndexed) {
      if (!s.indexBuffer || !adapter.resolveIndexType) {
        return reject(SubpassFusionDiagReason::RejectUnreadableBuffer);
      }
      IndexType idxType = IndexType::UInt16;
      if (!adapter.resolveIndexType(adapter.userdata, s.indexBuffer, idxType)) {
        return reject(SubpassFusionDiagReason::RejectUnreadableBuffer);
      }
      indexIs32Bit = (idxType == IndexType::UInt32);
      resolveReadableBuffer(s.indexBuffer, 0u, indexBytes, indexByteSize);
      baseVertex = drawHeader.baseVertex;
      startIndex = drawHeader.startIndex;
    }
  }
  if (!vertexBytes || stride == 0u || (isIndexed && !indexBytes)) {
    return reject(SubpassFusionDiagReason::RejectUnreadableBuffer);
  }

  // Resolve stream-0 Position / Texcoord byte offsets from VertexDecl or FVF.
  bool foundPos = false;
  bool posIsPretransformed = false;
  bool posHasW = false;
  std::uint32_t posOffset = 0u;
  std::array<std::int32_t, 8> uvOffsets{};
  std::array<std::uint8_t, 8> uvComps{};
  uvOffsets.fill(-1);

  if (s.vertexDeclaration && adapter.resolveVertexDecl) {
    VertexDeclSnapshot decl{};
    if (!adapter.resolveVertexDecl(adapter.userdata, s.vertexDeclaration, decl)) {
      return reject(SubpassFusionDiagReason::RejectVertexData);
    }
    for (std::uint32_t e = 0u; e < decl.elements.count && e < decl.elements.data.size(); ++e) {
      const auto& el = decl.elements.data[e];
      if (el.stream != 0u || el.method != 0u) continue;
      if (el.usage == ffp::kD3DDeclUsagePositionT && el.usageIndex == 0u && el.type == 3u) {
        foundPos = true;
        posIsPretransformed = true;
        posHasW = true;
        posOffset = el.offset;
      } else if (el.usage == ffp::kD3DDeclUsagePosition && el.usageIndex == 0u &&
                 (el.type == 2u || el.type == 3u)) {
        foundPos = true;
        posIsPretransformed = false;
        posHasW = (el.type == 3u);
        posOffset = el.offset;
      } else if (el.usage == ffp::kD3DDeclUsageTexcoord && el.usageIndex < 8u &&
                 (el.type == 1u || el.type == 2u || el.type == 3u)) {
        uvOffsets[el.usageIndex] = static_cast<std::int32_t>(el.offset);
        uvComps[el.usageIndex] = static_cast<std::uint8_t>(el.type + 1u);  // 1->2, 2->3, 3->4
      }
    }
  } else if (s.fvf != 0u) {
    const std::uint32_t posMask = s.fvf & 0x000eu;
    std::uint32_t off = 0u;
    if (posMask == 0x0004u) {  // D3DFVF_XYZRHW
      foundPos = true;
      posIsPretransformed = true;
      posHasW = true;
      posOffset = 0u;
      off = 16u;
    } else if (posMask == 0x0002u) {  // D3DFVF_XYZ
      foundPos = true;
      posIsPretransformed = false;
      posHasW = false;
      posOffset = 0u;
      off = 12u;
    } else {
      return reject(SubpassFusionDiagReason::RejectVertexData);
    }
    if ((s.fvf & 0x0010u) != 0u) off += 12u;  // D3DFVF_NORMAL
    if ((s.fvf & 0x0020u) != 0u) off += 4u;   // D3DFVF_PSIZE
    if ((s.fvf & 0x0040u) != 0u) off += 4u;   // D3DFVF_DIFFUSE
    if ((s.fvf & 0x0080u) != 0u) off += 4u;   // D3DFVF_SPECULAR
    const std::uint32_t texCount = (s.fvf >> 8u) & 0xfu;
    for (std::uint32_t t = 0u; t < texCount && t < 8u; ++t) {
      const std::uint32_t fmtBits = (s.fvf >> (16u + t * 2u)) & 0x3u;
      const std::uint32_t comps = (fmtBits == 0u)   ? 2u
                                  : (fmtBits == 1u) ? 3u
                                  : (fmtBits == 2u) ? 4u
                                                    : 1u;
      if (comps >= 2u) {
        uvOffsets[t] = static_cast<std::int32_t>(off);
        uvComps[t] = static_cast<std::uint8_t>(comps);
      }
      off += comps * 4u;
    }
  }

  if (!foundPos) return reject(SubpassFusionDiagReason::RejectVertexData);
  if (!s.vertexShader) {
    if (!posIsPretransformed) return reject(SubpassFusionDiagReason::RejectVertexData);
    for (std::uint8_t r = 0u; r < out.tileInputCount; ++r) {
      if (!requiredInputs[r].isTexcoord) continue;
      const std::int8_t tc = requiredInputs[r].tcIdx;
      const bool needZW = requiredInputs[r].isZW;
      if (tc < 0 || tc >= 8 || uvOffsets[tc] < 0 || (needZW && uvComps[tc] < 4u)) {
        return reject(SubpassFusionDiagReason::RejectVertexData);
      }
      const std::uint32_t uvOff = static_cast<std::uint32_t>(uvOffsets[tc]) + (needZW ? 8u : 0u);
      const bool aligned =
          isIndexed ? isIndexedPositionTQuadPixelAligned1To1(
                          vertexBytes, vertexByteSize, stride, baseVertex, indexBytes,
                          indexByteSize, indexIs32Bit, startIndex, vertexCount, posOffset, uvOff,
                          rtWidth, rtHeight, requiredInputs[r].scaleU, requiredInputs[r].biasU,
                          requiredInputs[r].scaleV, requiredInputs[r].biasV)
                    : isPositionTQuadPixelAligned1To1(
                          vertexBytes, vertexByteSize, stride, vertexCount, posOffset, uvOff,
                          rtWidth, rtHeight, requiredInputs[r].scaleU, requiredInputs[r].biasU,
                          requiredInputs[r].scaleV, requiredInputs[r].biasV);
      if (!aligned) {
        return reject(SubpassFusionDiagReason::RejectVertexData);
      }
    }
  } else {
    if (posIsPretransformed) return reject(SubpassFusionDiagReason::RejectVertexData);
    for (std::uint8_t r = 0u; r < out.tileInputCount; ++r) {
      if (!requiredInputs[r].isTexcoord) continue;
      const std::int8_t outTc = requiredInputs[r].tcIdx;
      const bool needZW = requiredInputs[r].isZW;
      if (outTc < 0 || outTc >= 8) return reject(SubpassFusionDiagReason::RejectVertexData);
      const std::int8_t inTc = vsUsage.vsPassthroughTexcoord[outTc];
      if (inTc < 0 || inTc >= 8 || uvOffsets[inTc] < 0 || (needZW && uvComps[inTc] < 4u)) {
        return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
      }
      const std::uint32_t uvOff = static_cast<std::uint32_t>(uvOffsets[inTc]) + (needZW ? 8u : 0u);
      const bool aligned =
          isIndexed
              ? isIndexedNdcPassThroughQuadPixelAligned1To1(
                    vertexBytes, vertexByteSize, stride, baseVertex, indexBytes, indexByteSize,
                    indexIs32Bit, startIndex, vertexCount, posOffset, posHasW, uvOff, rtWidth,
                    rtHeight, requiredInputs[r].scaleU, requiredInputs[r].biasU,
                    requiredInputs[r].scaleV, requiredInputs[r].biasV)
              : isNdcPassThroughQuadPixelAligned1To1(
                    vertexBytes, vertexByteSize, stride, vertexCount, posOffset, posHasW, uvOff,
                    rtWidth, rtHeight, requiredInputs[r].scaleU, requiredInputs[r].biasU,
                    requiredInputs[r].scaleV, requiredInputs[r].biasV);
      if (!aligned) {
        return reject(SubpassFusionDiagReason::RejectVertexData);
      }
    }
  }

  out.eligible = true;
  out.rejectReason = SubpassFusionDiagReason::None;
  return out;
}

std::uint8_t MetalDirectBackendOps::computeFullscreenOpaqueOverwriteMask(
    const DirectEncodeState& s, std::uint32_t recordType,
    const D9CCommandChunkWireDrawHeader& drawHeader,
    std::span<const DirectWireBufferSnapshot> bufferSnapshots,
    std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
    const PendingClearState* pendingClear) {
  if (passLoweringMode_ != PassLoweringMode::Tbdr) return 0u;
  // Fast O(1) render-state rejection: require opaque, unblended, un-tested, solid,
  // unculled, unclipped draw with no depth/stencil rejection.
  const std::uint32_t cullMode = s.renderStates[RS_CULL_MODE];
  if (s.renderStates[RS_ALPHABLEND_ENABLE] != 0u || s.renderStates[RS_ALPHA_TEST_ENABLE] != 0u ||
      s.renderStates[RS_STENCIL_ENABLE] != 0u || s.renderStates[RS_CLIP_PLANE_ENABLE] != 0u ||
      s.renderStates[RS_FILL_MODE] != 3u /* D3DFILL_SOLID */ ||
      (cullMode != 1u /* NONE */ && cullMode != 2u /* CW */ && cullMode != 3u /* CCW */)) {
    return 0u;
  }
  if (s.renderStates[RS_Z_ENABLE] != 0u && s.renderStates[RS_Z_FUNC] != 8u /* D3DCMP_ALWAYS */) {
    return 0u;
  }

  // Wire primitiveType is 1-based D3DPRIMITIVETYPE (4=TRIANGLELIST, 5=TRIANGLESTRIP).
  const bool isTriList = (drawHeader.primitiveType == 4u /* D3DPT_TRIANGLELIST */);
  const bool isStrip = (drawHeader.primitiveType == 5u /* D3DPT_TRIANGLESTRIP */);
  if ((!isTriList && !isStrip) || drawHeader.primitiveCount == 0u ||
      drawHeader.primitiveCount > 2u || (isStrip && drawHeader.primitiveCount != 2u)) {
    return 0u;
  }
  const std::uint32_t vertexCount =
      isStrip ? (drawHeader.primitiveCount + 2u) : (drawHeader.primitiveCount * 3u);

  const bool isIndexed = (recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE ||
                          recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
  const bool isUp = (recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                     recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
  if (!isIndexed && recordType != D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP &&
      recordType != D9C_COMMAND_RECORD_DRAW_PRIMITIVE) {
    return 0u;
  }

  // Determine common RT dimensions & candidate RT mask (skipping already-cleared or
  // masked-write RTs).
  std::uint32_t rtW = 0u, rtH = 0u;
  std::uint8_t candidateMask = 0u;
  constexpr std::array<std::uint32_t, 4> kColorWriteRs = {
      RS_COLOR_WRITE_ENABLE, RS_COLOR_WRITE_ENABLE1, RS_COLOR_WRITE_ENABLE2,
      RS_COLOR_WRITE_ENABLE3};
  for (std::uint8_t i = 0u; i < 4u; ++i) {
    const core::Handle rtHdl = s.renderTargets[i];
    if (!rtHdl) continue;
    const auto* surf = findCachedSurface(rtHdl.value);
    if (!surf || !surf->texture || surf->desc.depthStencil) continue;
    if (rtW == 0u) {
      rtW = surf->desc.width;
      rtH = surf->desc.height;
    } else if (surf->desc.width != rtW || surf->desc.height != rtH) {
      return 0u;
    }
    const bool alreadyCleared = pendingClear && (pendingClear->aspects & 1u) != 0u &&
                                pendingClear->renderTargets[i] == rtHdl;
    if (alreadyCleared) continue;
    if ((s.renderStates[kColorWriteRs[i]] & 0xfu) != 0xfu) continue;
    candidateMask |= static_cast<std::uint8_t>(1u << i);
  }
  if (candidateMask == 0u || rtW == 0u || rtH == 0u) return 0u;

  // Viewport & scissor must cover the full RT.
  if (s.viewport.x != 0u || s.viewport.y != 0u || s.viewport.width < rtW ||
      s.viewport.height < rtH) {
    return 0u;
  }
  if (s.renderStates[RS_SCISSOR_TEST_ENABLE] != 0u) {
    if (s.scissorRect.left > 0 || s.scissorRect.top > 0 ||
        s.scissorRect.right < static_cast<std::int32_t>(rtW) ||
        s.scissorRect.bottom < static_cast<std::int32_t>(rtH)) {
      return 0u;
    }
  }

  auto adapter = cachedDrawAdapter_;
  if (!adapter.resolvePixelShader) {
    DirectQueryIssueAdapter qTmp{};
    DirectPresentDescAdapter pTmp{};
    queue_.copyDirectAdapters(adapter, qTmp, pTmp);
    cachedDrawAdapter_ = adapter;
  }

  // Pixel shader proof: must not discard (`texkill`), and only RTs unconditionally
  // written with full `xyzw` mask qualify.
  if (s.pixelShader) {
    if (!adapter.resolvePixelShader) return 0u;
    ShaderRef psRef{};
    if (!adapter.resolvePixelShader(adapter.userdata, s.pixelShader, psRef)) return 0u;
    const CachedShaderUsage psUsage = resolveShaderUsage(psRef, false);
    if (psUsage.psUsesDiscard) return 0u;
    candidateMask &= psUsage.psWrittenColorMask;
  } else {
    candidateMask &= 1u;  // FFP writes RT0 only.
  }
  if (candidateMask == 0u) return 0u;

  // Vertex shader proof: either pre-transformed POSITIONT (`!s.vertexShader`) OR
  // direct unmodified NDC passthrough VS.
  if (s.vertexShader) {
    if (!adapter.resolveVertexShader) return 0u;
    ShaderRef vsRef{};
    if (!adapter.resolveVertexShader(adapter.userdata, s.vertexShader, vsRef)) return 0u;
    const CachedShaderUsage vsUsage = resolveShaderUsage(vsRef, true);
    if (!vsUsage.vsIsDirectNdcPassThrough) return 0u;
  }

  // Resolve readable vertex/index bytes.
  auto resolveReadableBuffer = [&](core::Handle h, std::uint64_t byteOffset,
                                   const std::byte*& outPtr, std::size_t& outSize) noexcept {
    outPtr = nullptr;
    outSize = 0u;
    if (!h) return;
    for (const auto& snap : bufferSnapshots) {
      if (snap.buffer == h && snap.contentsAddress != 0u && snap.size >= byteOffset) {
        outPtr =
            reinterpret_cast<const std::byte*>(static_cast<std::uintptr_t>(snap.contentsAddress)) +
            byteOffset;
        outSize = static_cast<std::size_t>(snap.size - byteOffset);
        return;
      }
    }
    const auto* bufRec = findCachedBuffer(h.value);
    if (bufRec && bufRec->contents != nullptr && bufRec->desc.size >= byteOffset) {
      outPtr = static_cast<const std::byte*>(bufRec->contents) + byteOffset;
      outSize = static_cast<std::size_t>(bufRec->desc.size - byteOffset);
    }
  };

  const std::byte* vertexBytes = nullptr;
  std::size_t vertexByteSize = 0u;
  std::uint32_t stride = 0u;
  const std::byte* indexBytes = nullptr;
  std::size_t indexByteSize = 0u;
  bool indexIs32Bit = false;
  std::int32_t baseVertex = 0;
  std::uint32_t startIndex = 0u;

  if (isUp) {
    vertexBytes = upVertexBytes.data();
    vertexByteSize = upVertexBytes.size();
    stride = drawHeader.stride;
    if (isIndexed) {
      indexBytes = upIndexBytes.data();
      indexByteSize = upIndexBytes.size();
      indexIs32Bit = (drawHeader.indexFormat == 102u /* D3DFMT_INDEX32 */);
    }
  } else {
    const auto& stream0 = s.streams[0];
    if (!stream0.handle || stream0.stride == 0u) return 0u;
    if (stream0.frequency != 0u && stream0.frequency != 1u) return 0u;
    stride = stream0.stride;
    if (isIndexed) {
      if (!s.indexBuffer || !adapter.resolveIndexType) return 0u;
      IndexType idxType = IndexType::UInt16;
      if (!adapter.resolveIndexType(adapter.userdata, s.indexBuffer, idxType)) return 0u;
      indexIs32Bit = (idxType == IndexType::UInt32);
      resolveReadableBuffer(s.indexBuffer, 0u, indexBytes, indexByteSize);
      resolveReadableBuffer(stream0.handle, stream0.offset, vertexBytes, vertexByteSize);
      baseVertex = drawHeader.baseVertex;
      startIndex = drawHeader.startIndex;
    } else {
      const std::uint64_t startByte = static_cast<std::uint64_t>(stream0.offset) +
                                      static_cast<std::uint64_t>(drawHeader.startVertex) * stride;
      resolveReadableBuffer(stream0.handle, startByte, vertexBytes, vertexByteSize);
    }
  }
  if (!vertexBytes || stride < 12u || (isIndexed && !indexBytes)) return 0u;

  // Locate POSITION / POSITIONT element on stream 0.
  bool foundPos = false;
  bool posIsPretransformed = false;
  bool posHasW = false;
  std::uint32_t posOffset = 0u;
  if (s.vertexDeclaration) {
    if (!adapter.resolveVertexDecl) return 0u;
    VertexDeclSnapshot decl{};
    if (!adapter.resolveVertexDecl(adapter.userdata, s.vertexDeclaration, decl)) return 0u;
    for (std::uint32_t e = 0u; e < decl.elements.count && e < decl.elements.data.size(); ++e) {
      const auto& el = decl.elements.data[e];
      if (el.stream != 0u || el.method != 0u) continue;
      if (el.usage == ffp::kD3DDeclUsagePositionT && el.usageIndex == 0u && el.type == 3u) {
        foundPos = true;
        posIsPretransformed = true;
        posHasW = true;
        posOffset = el.offset;
        break;
      }
      if (el.usage == ffp::kD3DDeclUsagePosition && el.usageIndex == 0u &&
          (el.type == 2u || el.type == 3u)) {
        foundPos = true;
        posIsPretransformed = false;
        posHasW = (el.type == 3u);
        posOffset = el.offset;
        break;
      }
    }
  } else if (s.fvf != 0u) {
    const std::uint32_t posMask = s.fvf & 0x000eu;
    if (posMask == 0x0004u /* D3DFVF_XYZRHW */) {
      foundPos = true;
      posIsPretransformed = true;
      posHasW = true;
      posOffset = 0u;
    } else if (posMask == 0x0002u /* D3DFVF_XYZ */) {
      foundPos = true;
      posIsPretransformed = false;
      posHasW = false;
      posOffset = 0u;
    }
  }
  if (!foundPos) return 0u;
  if (!s.vertexShader && !posIsPretransformed) return 0u;
  if (s.vertexShader && posIsPretransformed) return 0u;
  const std::uint32_t posBytes = posHasW ? 16u : 12u;
  if (stride < posOffset + posBytes) return 0u;

  // Extract 2D pixel coordinates for the 3..6 vertices and verify convex fullscreen coverage.
  std::array<std::array<float, 2>, 6> pts{};
  const std::size_t idxElemSize = indexIs32Bit ? 4u : 2u;
  if (isIndexed) {
    const std::uint64_t endIdx =
        static_cast<std::uint64_t>(startIndex) + static_cast<std::uint64_t>(vertexCount);
    if (endIdx * idxElemSize > indexByteSize) return 0u;
  } else if (static_cast<std::uint64_t>(vertexCount) * stride > vertexByteSize) {
    return 0u;
  }

  for (std::uint32_t k = 0u; k < vertexCount; ++k) {
    std::int64_t vertIdx = static_cast<std::int64_t>(k);
    if (isIndexed) {
      const std::byte* idxPtr =
          indexBytes + (static_cast<std::size_t>(startIndex) + k) * idxElemSize;
      std::uint32_t rawIdx = 0u;
      if (indexIs32Bit) {
        std::memcpy(&rawIdx, idxPtr, 4u);
      } else {
        std::uint16_t raw16 = 0u;
        std::memcpy(&raw16, idxPtr, 2u);
        rawIdx = raw16;
      }
      vertIdx = static_cast<std::int64_t>(baseVertex) + static_cast<std::int64_t>(rawIdx);
      if (vertIdx < 0) return 0u;
    }
    const std::uint64_t vertOff = static_cast<std::uint64_t>(vertIdx) * stride;
    if (vertOff + stride > vertexByteSize) return 0u;
    float pos[4]{0.0f, 0.0f, 0.0f, 1.0f};
    std::memcpy(pos, vertexBytes + vertOff + posOffset, posBytes);
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]) ||
        !std::isfinite(pos[3])) {
      return 0u;
    }
    if (pos[2] < 0.0f || pos[2] > 1.0f) return 0u;  // Guard against near/far clip plane clipping!
    if (posIsPretransformed) {
      if (pos[3] <= 1.0e-6f) return 0u;
      pts[k] = {pos[0] + 0.5f, pos[1] + 0.5f};
    } else {
      if (std::fabs(pos[3] - 1.0f) > 1.0e-5f) return 0u;
      pts[k] = {(pos[0] * 0.5f + 0.5f) * static_cast<float>(rtW) + 0.5f,
                (-pos[1] * 0.5f + 0.5f) * static_cast<float>(rtH) - 0.5f};
    }
  }

  if (!isFullscreenRectCoveredByPixels(
          std::span<const std::array<float, 2>>(pts.data(), vertexCount), isStrip, rtW, rtH,
          cullMode)) {
    return 0u;
  }
  return candidateMask;
}

void MetalDirectBackendOps::prefetchLookaheadShaders(
    std::span<const std::byte> currentSlab, std::span<const DirectWireHandleRef> currentHandles,
    std::uint32_t currentRecordCount, const DirectEncodeState& currentState,
    std::span<const ChunkLookaheadView> lookaheadChunks) {
  if (!cachedDrawAdapter_.resolveVertexShader || !cachedDrawAdapter_.resolvePixelShader) {
    return;
  }
  if (prefetchedShaderHandles_.size() > 4096u) {
    prefetchedShaderHandles_.clear();
  }
  if (prefetchedPsoKeys_.size() > 4096u) {
    prefetchedPsoKeys_.clear();
  }

  // Steady-state O(handles) skip: when every shader handle in the current chunk
  // and queued lookahead chunks is already warm in `prefetchedShaderHandles_`,
  // avoid re-parsing up to 32*(1+L) chunk records on every chunk replay.
  auto hasUnseenShaderHandle = [&](std::span<const DirectWireHandleRef> handles) -> bool {
    for (const auto& h : handles) {
      if (h.kind == D9C_CHUNK_HANDLE_KIND_SHADER && h.handle) {
        const u64 vsTag = h.handle.value << 1u;
        const u64 psTag = vsTag | 1ull;
        if (!prefetchedShaderHandles_.contains(vsTag) &&
            !prefetchedShaderHandles_.contains(psTag)) {
          return true;
        }
      }
    }
    return false;
  };
  bool anyUnseenShader = hasUnseenShaderHandle(currentHandles);
  for (std::size_t idx = 0u; !anyUnseenShader && idx < lookaheadChunks.size(); ++idx) {
    anyUnseenShader = hasUnseenShaderHandle(lookaheadChunks[idx].handles);
  }
  if (!anyUnseenShader) {
    return;
  }

  constexpr u32 kMaxNewShadersPerChunk = 8u;
  constexpr u32 kMaxPrefetchedPsosPerChunk = 4u;
  constexpr u32 kMaxRecordsPerChunk = 32u;
  u32 newShadersResolved = 0u;
  u32 prefetchedPsos = 0u;

  auto& pool = queue_.pool();
  auto& cache = queue_.pipelineCache();

  auto scanChunkForPrefetch = [&](std::span<const std::byte> slab,
                                  std::span<const DirectWireHandleRef> handles, u32 recordCount,
                                  bool allowSpeculativePso) {
    if (slab.size() < sizeof(D9CCommandChunkWireHeader) || recordCount == 0u) {
      return;
    }
    D9CCommandChunkWireHeader header{};
    std::memcpy(&header, slab.data(), sizeof(header));
    const u32 limit = std::min(recordCount, std::min(header.recordCount, kMaxRecordsPerChunk));

    bool canBuildPso = allowSpeculativePso && renderPassOpen_ &&
                       currentState.vertexDeclaration == cachedDeclHandle_;
    Handle specVs = currentState.vertexShader;
    Handle specPs = currentState.pixelShader;

    for (u32 recIdx = 0u; recIdx < limit; ++recIdx) {
      if (newShadersResolved >= kMaxNewShadersPerChunk && !canBuildPso) {
        return;
      }
      const std::size_t recOff =
          static_cast<std::size_t>(header.recordTableOffset) +
          static_cast<std::size_t>(recIdx) * sizeof(D9CCommandChunkWireRecordHeader);
      if (recOff + sizeof(D9CCommandChunkWireRecordHeader) > slab.size()) {
        return;
      }
      D9CCommandChunkWireRecordHeader rec{};
      std::memcpy(&rec, slab.data() + recOff, sizeof(rec));
      const std::size_t payOff =
          static_cast<std::size_t>(header.payloadArenaOffset) + rec.payloadOffset;
      if (payOff > slab.size() || rec.payloadSize > slab.size() - payOff) {
        return;
      }
      const auto kind = classifyDirectWireOpcode(rec.type);
      if (kind != DirectWireOpcodeClass::ApplyState && kind != DirectWireOpcodeClass::Draw) {
        if (kind != DirectWireOpcodeClass::ConstantUpload &&
            kind != DirectWireOpcodeClass::UploadCommit) {
          canBuildPso = false;
        }
        continue;
      }
      const std::span<const std::byte> payload(slab.data() + payOff, rec.payloadSize);
      if (payload.size() < sizeof(D9CCommandChunkWireDrawHeader)) {
        return;
      }
      D9CCommandChunkWireDrawHeader drawHdr{};
      std::memcpy(&drawHdr, payload.data(), sizeof(drawHdr));
      const std::uint64_t tableEnd =
          static_cast<std::uint64_t>(drawHdr.sectionTableOffset) +
          static_cast<std::uint64_t>(drawHdr.sectionCount) * sizeof(D9CCommandChunkWireSectionDesc);
      if (drawHdr.reserved0 || drawHdr.sectionCount > D9C_COMMAND_CHUNK_SECTION_COUNT ||
          drawHdr.sectionTableOffset < sizeof(drawHdr) || (drawHdr.sectionTableOffset % 4u) != 0u ||
          tableEnd > payload.size() || drawHdr.sectionPayloadOffset < tableEnd ||
          drawHdr.sectionPayloadOffset > payload.size()) {
        return;
      }

      bool shaderChangedThisRecord = false;
      for (u32 sec = 0u; sec < drawHdr.sectionCount; ++sec) {
        const std::size_t descOff =
            static_cast<std::size_t>(drawHdr.sectionTableOffset) +
            static_cast<std::size_t>(sec) * sizeof(D9CCommandChunkWireSectionDesc);
        D9CCommandChunkWireSectionDesc desc{};
        std::memcpy(&desc, payload.data() + descOff, sizeof(desc));
        if (desc.payloadOffset < drawHdr.sectionPayloadOffset ||
            desc.payloadOffset > payload.size() ||
            desc.byteSize > payload.size() - desc.payloadOffset) {
          return;
        }
        // Any RT/DS/RS/texture/stream/vertex-input/UP mutation stops speculative
        // PSO guessing for later records while still decoding cold shader IR.
        if (desc.kind == 1u || desc.kind == 2u || desc.kind == 3u || desc.kind == 5u ||
            desc.kind == 7u || desc.kind == 8u || desc.kind == 12u || desc.kind == 13u ||
            desc.kind == 14u || desc.kind == 24u || desc.kind == 25u) {
          canBuildPso = false;
        }
        if (desc.kind != 4u) {
          continue;
        }
        const std::size_t count = desc.byteSize / sizeof(D9CCommandChunkWireShaderBinding);
        for (std::size_t b = 0u; b < count; ++b) {
          D9CCommandChunkWireShaderBinding binding{};
          std::memcpy(
              &binding,
              payload.data() + desc.payloadOffset + b * sizeof(D9CCommandChunkWireShaderBinding),
              sizeof(binding));
          Handle h{};
          if (binding.valid && binding.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX &&
              binding.handleIndex < handles.size()) {
            h = handles[binding.handleIndex].handle;
          }
          if (binding.stage == 0u) {
            specVs = h;
            shaderChangedThisRecord = true;
          } else if (binding.stage == 1u) {
            specPs = h;
            shaderChangedThisRecord = true;
          }
          if (!h) continue;
          const u64 tagged = (h.value << 1u) | (binding.stage == 0u ? 0ull : 1ull);
          if (newShadersResolved < kMaxNewShadersPerChunk &&
              prefetchedShaderHandles_.insert(tagged)) {
            ShaderRef ref;
            const bool isVs = (binding.stage == 0u);
            const bool ok =
                isVs ? cachedDrawAdapter_.resolveVertexShader(cachedDrawAdapter_.userdata, h, ref)
                     : cachedDrawAdapter_.resolvePixelShader(cachedDrawAdapter_.userdata, h, ref);
            if (ok) {
              (void)resolveShaderUsage(ref, isVs);
              ++newShadersResolved;
            }
          }
        }
      }

      if (canBuildPso && shaderChangedThisRecord && specVs && specPs &&
          prefetchedPsos < kMaxPrefetchedPsosPerChunk && drawHdr.primitiveCount != 0u &&
          kind == DirectWireOpcodeClass::Draw && (drawHdr.flags & 1u) == 0u) {
        ShaderRef vsRef, psRef;
        if (!cachedDrawAdapter_.resolveVertexShader(cachedDrawAdapter_.userdata, specVs, vsRef) ||
            !cachedDrawAdapter_.resolvePixelShader(cachedDrawAdapter_.userdata, specPs, psRef)) {
          continue;
        }
        const auto vsUsage = resolveShaderUsage(vsRef, true);
        const auto psUsage = resolveShaderUsage(psRef, false);
        shaders::VertexDescriptorSpec prefetchStageInSpec{};
        bool prefetchUseStageIn = false;
        if (!debug::forceFullscreenVertexShader()) {
          shaders::VertexStreamRuntimeFacts pfFacts{};
          pfFacts.nonNullMask = 0u;
          pfFacts.validOffsetMask = 0xffffu;
          for (unsigned i = 0; i < kMaxStreams; ++i) {
            pfFacts.strides[i] = currentState.streams[i].stride;
            pfFacts.frequencies[i] = currentState.streams[i].frequency;
            if (currentState.streams[i].handle) pfFacts.nonNullMask |= (1u << i);
          }
          std::optional<shaders::VertexDescriptorSpec> prefetchStageInOpt;
          if (vsRef.isBytecode()) {
            prefetchStageInOpt = shaders::buildProgrammableVertexDescriptorSpec(
                cachedDeclSnapshot_, vsUsage.vertexInputs, pfFacts, false, 0);
          } else {
            const auto fixedLayout = ffp::decodeFixedFunctionVertexLayout(cachedDeclSnapshot_);
            if (fixedLayout) {
              const u32 pfStride = pfFacts.strides[0] ? pfFacts.strides[0] : fixedLayout->stride;
              prefetchStageInOpt = ffp::buildFfpVertexDescriptorSpec(
                  *fixedLayout, pfStride, (pfFacts.nonNullMask & 1u) != 0u, true);
            }
          }
          if (prefetchStageInOpt) {
            prefetchStageInSpec = *prefetchStageInOpt;
            prefetchUseStageIn = true;
            prefetchStageInSpec.enableDynamicStrides();
          }
        }
        // Match live draw declHash canonicalization: StageIn zeroes stream
        // strides in declHash because dynamic vertex strides decouple PSOs.
        VertexDeclSnapshot pfDecl = cachedDeclSnapshot_;
        for (unsigned i = 0; i < kMaxStreams; ++i) {
          pfDecl.streams[i].stride = prefetchUseStageIn ? 0u : currentState.streams[i].stride;
        }
        const auto declHash = ffp::hashVertexDeclaration(pfDecl);
        const auto clipMask = currentState.renderStates[RS_CLIPPING]
                                  ? currentState.renderStates[RS_CLIP_PLANE_ENABLE]
                                  : 0u;
        std::array<u32, 4> formats{
            std::to_underlying(activeColorFormat(0)), std::to_underlying(activeColorFormat(1)),
            std::to_underlying(activeColorFormat(2)), std::to_underlying(activeColorFormat(3))};
        pipeline::DirectShaderVariantKeyInput keyInput{};
        keyInput.renderStates = currentState.renderStates;
        keyInput.samplerStates = &currentState.samplerStates;
        keyInput.boundTexShapes = &boundTexShapes_;
        keyInput.nonNullTextureMask = currentState.nonNullTextureMask;
        keyInput.vertexShader = vsRef;
        keyInput.pixelShader = psRef;
        keyInput.declLayoutHash = declHash;
        keyInput.fvf = cachedDeclSnapshot_.fvf;
        keyInput.clipPlaneMask = clipMask;
        // Metal 4 MTL4RenderPipelineDescriptor decouples depth/stencil pixel
        // formats from PSOs, collapsing depth/stencil format PSO duplicates.
        keyInput.depthFormat = 0u;
        keyInput.stencilFormat = 0u;
        keyInput.sampleCount = activeSampleCount();
        keyInput.colorFormats = formats;
        keyInput.useStageInVertexFetch = prefetchUseStageIn;
        keyInput.vertexDescriptorHash = prefetchUseStageIn ? prefetchStageInSpec.hash() : 0ull;
        keyInput.psUsedSamplerMask = psUsage.samplerMask & 0xffffu;
        {
          bool usesTypes = true;
          if (const auto* bc = psRef.bytecode(); bc && bc->bytes.size() >= 4u) {
            std::uint32_t ver = 0u;
            std::memcpy(&ver, bc->bytes.data(), sizeof(ver));
            usesTypes = (ver & 0xffffu) < 0x0200u;
          }
          keyInput.psUsesTextureTypes = usesTypes;
        }
        auto key = pipeline::makeDirectShaderVariantKey(keyInput);
        shaders::VSOutLayout resolvedVsOut = shaders::fullVSOutLayout();
        if (shaders::vsoutTrimEnabled() &&
            drawshader::vsoutTrimAllowlistMatches(vsRef.hash, psRef.hash) &&
            psUsage.hasPsLiveness) {
          resolvedVsOut = (key.fogActive && key.fogConfig == 4u && !debug::disableFog())
                              ? psUsage.psLivenessWithFog
                              : psUsage.psLivenessNoFog;
          resolvedVsOut.pointSize = (drawHdr.primitiveType == 1u);
        }
        key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
        u32 fetch4Mask = 0u;
        u32 depthMask = 0u;
        u16 shadowMask = 0u;
        for (u32 stage = 0; stage < core::kMaxFragmentSamplers; ++stage) {
          const u32 bit = 1u << stage;
          if ((key.textureMask & bit) == 0u) continue;
          const std::uint8_t shape = boundTexShapes_[stage];
          if ((shape & 1u) == 0u) continue;
          const auto type = static_cast<TextureType>((shape >> 1) & 0x7u);
          if ((shape & 0x80u) != 0u &&
              (type == TextureType::TwoD || type == TextureType::Array2D) &&
              currentState.samplerStates[stage][SAMP_MIPMAP_LOD_BIAS] == kFourCcGet4 &&
              currentState.samplerStates[stage][SAMP_MAG_FILTER] == 1u) {
            fetch4Mask |= bit;
          } else if ((shape & 0x40u) != 0u && type == TextureType::TwoD) {
            depthMask |= bit;
            if ((shape & 0x10u) != 0u) shadowMask |= static_cast<u16>(bit);
          }
        }
        key.fetch4SamplerMask = fetch4Mask;
        if (key.fetch4SamplerMask)
          key.hash = mix(mix(key.hash, 0x666574636834ull), key.fetch4SamplerMask);
        key.sampledDepthTextureMask = depthMask;
        if (key.sampledDepthTextureMask)
          key.hash = mix(mix(key.hash, 0x64657074685f6d61ull), key.sampledDepthTextureMask);
        key.shadowCompareMask = shadowMask;
        if (key.shadowCompareMask) {
          key.hash = mix(mix(key.hash, 0x736861646f77636dull), key.shadowCompareMask);
          for (u32 tc = 0u; tc < core::kMaxTextureStages; ++tc) {
            if ((resolvedVsOut.texcoordMask & (1u << tc)) != 0u &&
                resolvedVsOut.texcoordWidth[tc] < 3u) {
              resolvedVsOut.texcoordWidth[tc] = 3u;
            }
          }
          key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
        }
        key.vsDirectBankedFloat = !vsUsage.constants.indexedFloat && !vsUsage.constants.unknown &&
                                  ensureDirectVsBankDummy();
        key.psDirectBankedFloat = !psUsage.constants.indexedFloat && !psUsage.constants.unknown &&
                                  ensureDirectVsBankDummy();
        if (currentState.pixelShader.value != 0u) {
          u16 halfMask = 0u;
          u32 psSamp = psUsage.samplerMask & 0xffffu;
          while (psSamp != 0u) {
            const u32 st = std::countr_zero(psSamp);
            psSamp &= psSamp - 1u;
            const std::uint8_t shape = boundTexShapes_[st];
            if ((shape & 0x20u) != 0u && (shape & 0x40u) == 0u &&
                (key.fetch4SamplerMask & (1u << st)) == 0u) {
              halfMask |= static_cast<u16>(1u << st);
            }
          }
          key.halfSampleSafeMask = halfMask;
        }
        bool allColorWritesMasked = true;
        for (unsigned ci = 0u; ci < core::kMaxRenderTargets; ++ci) {
          if (formats[ci] != 0u && (key.blend[ci].colorWriteMask & 0xfu) != 0u) {
            allColorWritesMasked = false;
            break;
          }
        }
        const bool psSideEffectFree = !key.alphaTestActive && !key.alphaToCoverage &&
                                      !key.multisampleMaskActive &&
                                      !debug::forceFragmentShaderColor() &&
                                      (!psUsage.psWritesDepth && !psUsage.psUsesDiscard);
        if (allColorWritesMasked && psSideEffectFree &&
            (activeDepthFormat() != metal_base::PixelFormat::Invalid ||
             activeStencilFormat() != metal_base::PixelFormat::Invalid)) {
          key.fragmentlessDepthOnly = true;
          resolvedVsOut = shaders::positionOnlyVSOutLayout();
          resolvedVsOut.pointSize = (drawHdr.primitiveType == 1u);
          key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
        }
        const auto probeKey = pipeline::makeShaderVariantProbeKey(key);
        if (!localPsoCache_.find(probeKey) && !cache.findCachedDrawPipeline(key) &&
            prefetchedPsoKeys_.insert(probeKey)) {
          (void)vsUsage;
          (void)pool;
          DrawShaderLayoutContext layout{};
          layout.vertexDecl = cachedDeclSnapshot_;
          layout.vertexShader = vsRef;
          layout.pixelShader = psRef;
          layout.clipPlaneMask = clipMask;
          for (unsigned sidx = 0; sidx < kMaxStreams; ++sidx) {
            layout.vertexDecl.streams[sidx].offset = currentState.streams[sidx].offset;
            layout.vertexDecl.streams[sidx].stride = currentState.streams[sidx].stride;
          }
          FlatDrawStateRecord hot{};
          for (u32 rs : std::array<u32, 12>{7, 14, 15, 22, 23, 24, 25, 27, 28, 35, 137, 140}) {
            hot.renderStates.entries[hot.renderStates.count++] = {rs,
                                                                  currentState.renderStates[rs]};
          }
          hot.colorAttachments[0].sampleCount = activeSampleCount();
          for (unsigned t = 0; t < kMaxTextureStages; ++t) {
            const std::uint8_t shape = boundTexShapes_[t];
            const auto texType = (shape & 1u) != 0u ? static_cast<TextureType>((shape >> 1) & 0x7u)
                                                    : TextureType::TwoD;
            hot.textureStageStates[t].entries[hot.textureStageStates[t].count++] = {
                TSS_TEXTURE_TYPE, static_cast<u32>(texType)};
          }
          for (unsigned t = 0; t < kMaxTextures; ++t) {
            hot.textures[t] = currentState.textures[t];
            if (currentState.textures[t]) hot.textureMask |= 1u << t;
            const u32 rawBias = currentState.samplerStates[t][SAMP_MIPMAP_LOD_BIAS];
            if (rawBias != 0u) {
              hot.samplerStates[t].entries[hot.samplerStates[t].count++] = {SAMP_MIPMAP_LOD_BIAS,
                                                                            rawBias};
            }
          }
          auto source = drawshader::makeShaderSourceContext(layout, hot);
          source.vsOutLayout = resolvedVsOut;
          source.useStageInVertexFetch = key.useStageInVertexFetch;
          if (key.useStageInVertexFetch) {
            source.vertexDescriptor = prefetchStageInSpec;
          }
          source.fetch4SamplerMask = key.fetch4SamplerMask;
          source.sampledDepthTextureMask = key.sampledDepthTextureMask;
          source.shadowCompareMask = key.shadowCompareMask;
          source.samplerLodBias = key.samplerLodBias;
          source.vsDirectBankedFloat = key.vsDirectBankedFloat;
          source.psDirectBankedFloat = key.psDirectBankedFloat;
          source.halfSampleSafeMask = key.halfSampleSafeMask;
          source.fragmentlessDepthOnly = key.fragmentlessDepthOnly;
          source.multisampleMaskActive = key.multisampleMaskActive;
          if (activeFusedSubpassActive_) {
            source.fusedTileInputSamplers = key.fusedTileInputSamplers;
            source.fusedTileLogicalSlots = key.fusedTileLogicalSlots;
          }
          auto& archive = queue_.shaderArchive();
          auto dev = metal_base::MtlDeviceHandle(queue_.device());
          if (cache.prefetchDrawPipeline(dev, key, std::move(source), &archive.reference())) {
            ++prefetchedPsos;
          }
        }
      }
    }
  };

  scanChunkForPrefetch(currentSlab, currentHandles, currentRecordCount,
                       /*allowSpeculativePso=*/true);
  if (activeSeqId_ > lastPrefetchedChunkSeq_) {
    lastPrefetchedChunkSeq_ = activeSeqId_;
  }
  for (const auto& la : lookaheadChunks) {
    if (newShadersResolved >= kMaxNewShadersPerChunk) break;
    if (la.chunkSeqId != 0u && la.chunkSeqId <= lastPrefetchedChunkSeq_) {
      continue;
    }
    scanChunkForPrefetch(la.slab, la.handles, la.recordCount, /*allowSpeculativePso=*/false);
    if (la.chunkSeqId > lastPrefetchedChunkSeq_) {
      lastPrefetchedChunkSeq_ = la.chunkSeqId;
    }
  }
}

void MetalDirectBackendOps::applyInStreamBufferOverrides(
    std::span<const DirectBufferUploadOverride> overrides, DirectEncodeState& state) {
  if (overrides.empty()) return;
  bool anyIbMatched = false;
  std::uint16_t matchedStreamMask = 0u;
  for (const auto& ov : overrides) {
    if (!ov.isSliceOverride || ov.isDiscard) {
      // Full backing replacement / DISCARD supersedes all prior overrides & slices for this buffer.
      std::erase_if(inStreamBufferOverrides_, [&](const DirectBufferUploadOverride& existing) {
        return existing.buffer == ov.buffer;
      });
      inStreamBufferOverrides_.push_back(ov);
    } else {
      // NOOVERWRITE range slice: append alongside earlier slices of the same generation.
      inStreamBufferOverrides_.push_back(ov);
      hasAnySliceOverride_ = true;
      const std::uint64_t h = ov.buffer.value * 0x9e3779b97f4a7c15ull;
      sliceOverrideBloomMask_ |= (1ull << (h & 63u)) | (1ull << ((h >> 32u) & 63u));
    }
    if (state.indexBuffer == ov.buffer) {
      anyIbMatched = true;
    }
    for (std::size_t slot = 0u; slot < state.streams.size(); ++slot) {
      if (state.streams[slot].handle == ov.buffer) {
        matchedStreamMask |= static_cast<std::uint16_t>(1u << slot);
      }
    }
  }
  if (anyIbMatched) {
    cachedIbViewValid_ = false;
    state.encoderDirty = state.encoderDirty | DirectDirtyMask::IndexBuffer;
  }
  if (matchedStreamMask != 0u) {
    cachedStageInValid_ = false;
    state.encoderDirty = state.encoderDirty | DirectDirtyMask::Streams;
    state.dirtyStreamMask |= matchedStreamMask;
  }
}

bool MetalDirectBackendOps::flushDirtyBindingsAndDraw(
    DirectEncodeState& s, u32 recordType, const D9CCommandChunkWireDrawHeader& draw,
    std::span<const DirectWireHandleRef> resolvedHandles,
    std::span<const DirectWireBufferSnapshot> snapshots, std::span<const std::byte> upVertexBytes,
    std::span<const std::byte> upIndexBytes) {
  (void)resolvedHandles;
  if (failed_ || !renderPassOpen_ || !activeMetal4RenderEncoder_) {
    return logDirectWireFailure(activeSeqId_);
  }
  // Draw-header addressing is per-record even without a sparse state delta.
  s.encoderDirty = s.encoderDirty | DirectDirtyMask::DrawVolatile;
  if (tableTexInvalidated_) {
    tableTexInvalidated_ = false;
    s.encoderDirty = s.encoderDirty | DirectDirtyMask::Textures;
    s.dirtyTextureMask = 0xfffffu;
  }
  if (tableBufInvalidated_) {
    tableBufInvalidated_ = false;
    s.encoderDirty = s.encoderDirty | DirectDirtyMask::Streams | DirectDirtyMask::IndexBuffer;
    s.dirtyStreamMask = 0xffffu;
    cachedIbViewValid_ = false;
  }
  if (bindingShadow_.auxTouchedTexSamp0) {
    bindingShadow_.auxTouchedTexSamp0 = false;
    s.stateDirty = s.stateDirty | DirectDirtyMask::Textures | DirectDirtyMask::Samplers;
    s.dirtyTextureMask |= 1u;
    s.dirtySamplerMask |= 1u;
  }
  if (passTexRevalidateMask_ != 0u) {
    s.stateDirty = s.stateDirty | DirectDirtyMask::Textures;
    s.dirtyTextureMask |= passTexRevalidateMask_;
    passTexRevalidateMask_ = 0u;
  }
  // Backing captures are chunk-scoped, not D3D state. Match snapshots
  // selectively against bound streams and index buffer rather than dirtying all
  // 16 stream slots on every chunk.
  if (!snapshots.empty() && !chunkSnapshotsBound_) {
    chunkSnapshotsBound_ = true;
    std::uint32_t matchedStreams = 0u;
    bool matchedIb = false;
    for (const auto& snap : snapshots) {
      for (unsigned i = 0; i < kMaxStreams; ++i) {
        if (s.streams[i].handle == snap.buffer) {
          matchedStreams |= (1u << i);
        }
      }
      if (s.indexBuffer == snap.buffer) {
        matchedIb = true;
      }
    }
    if (matchedStreams != 0u) {
      s.stateDirty = s.stateDirty | DirectDirtyMask::Streams;
      s.dirtyStreamMask |= matchedStreams;
    }
    if (matchedIb) {
      s.stateDirty = s.stateDirty | DirectDirtyMask::IndexBuffer;
      cachedIbViewValid_ = false;
    }
  }
  DirectDirtyMask dirty = effectiveDrawDirtyMask(s.stateDirty, s.encoderDirty);
  const bool up = recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                  recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP;
  const bool indexed = recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE ||
                       recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP;
  if (recordType < D9C_COMMAND_RECORD_DRAW_PRIMITIVE ||
      recordType > D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP)
    return logDirectWireFailure(activeSeqId_);
  const u64 count = vertexCount(draw.primitiveType, draw.primitiveCount);
  if (!count || count > std::numeric_limits<u32>::max()) return logDirectWireFailure(activeSeqId_);
  const auto topology = static_cast<PrimitiveType>(draw.primitiveType - 1);
  const auto uploadBytesForMetal4 =
      +[](void* ctx, const void* ptr, std::size_t len) -> std::uint64_t {
    if (!ctx || !ptr || len == 0u) return 0u;
    auto* self = static_cast<MetalDirectBackendOps*>(ctx);
    metal_base::MtlBufferRef buf{};
    std::uint64_t off = 0u;
    std::byte* dst = nullptr;
    const std::size_t aligned = std::max<std::size_t>(16u, (len + 15u) & ~std::size_t{15u});
    if (!self->reserveRingBump(self->constRing_, aligned, 16u, aligned, buf, off, dst) || !dst) {
      return 0u;
    }
    std::memcpy(dst, ptr, len);
    if (buf.handle == self->constRing_.buffer.handle && self->constRing_.gpuAddress != 0u) {
      return self->constRing_.gpuAddress + off;
    }
    return static_cast<std::uint64_t>([metal_direct::mtlBuffer(buf) gpuAddress]) + off;
  };
  DirectRenderEncoder encoder(activeMetal4RenderEncoder_.get(), activeMetal4_.vsTable,
                              activeMetal4_.fsTable, uploadBytesForMetal4, this);
  auto& pool = queue_.pool();
  auto& cache = queue_.pipelineCache();
  const auto& adapter = cachedDrawAdapter_;
  if (s.vertexShader && (s.vertexShader != cachedVsHandle_ || !cachedVsUsageValid_)) {
    if (s.vertexShader != cachedVsHandle_) {
      ShaderRef ref;
      if (!adapter.resolveVertexShader ||
          !adapter.resolveVertexShader(adapter.userdata, s.vertexShader, ref))
        return logDirectWireFailure(activeSeqId_);
      cachedVsRef_ = std::move(ref);
      cachedVsHandle_ = s.vertexShader;
    }
    cachedVsUsage_ = resolveShaderUsage(cachedVsRef_, true);
    cachedVsUsageValid_ = true;
  }
  if (s.pixelShader && (s.pixelShader != cachedPsHandle_ || !cachedPsUsageValid_)) {
    if (s.pixelShader != cachedPsHandle_) {
      ShaderRef ref;
      if (!adapter.resolvePixelShader ||
          !adapter.resolvePixelShader(adapter.userdata, s.pixelShader, ref))
        return logDirectWireFailure(activeSeqId_);
      cachedPsRef_ = std::move(ref);
      cachedPsHandle_ = s.pixelShader;
    }
    cachedPsUsage_ = resolveShaderUsage(cachedPsRef_, false);
    cachedPsUsageValid_ = true;
  }
  // Indexed/skinned shaders (hasRelativeConstReads) use a single flat VsConsts/PsConsts
  // buffer at slot 0 so dynamic bone loads (`c[a0.x + k]`) compile to a single AGX load
  // instead of an 11-way bank switch; non-indexed shaders keep 11-bank / 7-bank sub-banks.
  const bool useDirectVsBanks = bool(s.vertexShader) && !cachedVsUsage_.constants.indexedFloat &&
                                !cachedVsUsage_.constants.unknown && ensureDirectVsBankDummy();
  const bool useDirectPsBanks = bool(s.pixelShader) && !cachedPsUsage_.constants.indexedFloat &&
                                !cachedPsUsage_.constants.unknown && ensureDirectVsBankDummy();
  if (s.vertexDeclaration != cachedDeclHandle_) {
    VertexDeclSnapshot decl;
    if (s.vertexDeclaration &&
        (!adapter.resolveVertexDecl ||
         !adapter.resolveVertexDecl(adapter.userdata, s.vertexDeclaration, decl)))
      return logDirectWireFailure(activeSeqId_);
    cachedDeclSnapshot_ = std::move(decl);
    cachedDeclHandle_ = s.vertexDeclaration;
    u32 consumed = 0u;
    for (const auto& element : cachedDeclSnapshot_.elements)
      if (element.stream < kMaxStreams) consumed |= 1u << element.stream;
    cachedConsumedStreams_ = consumed ? consumed : 1u;
  }
  if (!s.vertexDeclaration) {
    cachedDeclSnapshot_.fvf = s.fvf;
    cachedConsumedStreams_ = 1u;
  }
  std::array<const resources::TextureRecord*, kMaxTextures> lookedUpTextures;
  const u32 texDirtyMask =
      has(dirty, DirectDirtyMask::Textures)
          ? ((has(s.encoderDirty, DirectDirtyMask::Textures) ? 0xfffffu : s.dirtyTextureMask) &
             0xfffffu)
          : 0u;
  if (texDirtyMask) {
    u32 mask = texDirtyMask;
    while (mask) {
      const auto i = std::countr_zero(mask);
      mask &= mask - 1;
      const auto* t = lookedUpTextures[i] = findCachedTexture(s.textures[i].value);
      std::uint8_t shape = 0;
      if (t) {
        const auto format = t->desc.format;
        const bool rawDepth =
            format == Format::INTZ || format == Format::DF16 || format == Format::DF24;
        const bool shadowDepth = format == Format::D24S8 || format == Format::D24X8 ||
                                 format == Format::D16 || format == Format::D32 ||
                                 format == Format::D24FS8;
        const bool depth = rawDepth || shadowDepth;
        const bool fetch4 = rawDepth || format == Format::R16F || format == Format::R32F ||
                            format == Format::A8 || format == Format::L8 || format == Format::L16;
        const bool halfSafe =
            !depth &&
            (format == Format::A8R8G8B8 || format == Format::X8R8G8B8 ||
             format == Format::A8B8G8R8 || format == Format::X8B8G8R8 || format == Format::R5G6B5 ||
             format == Format::X1R5G5B5 || format == Format::A1R5G5B5 ||
             format == Format::A4R4G4B4 || format == Format::A8 || format == Format::L8 ||
             format == Format::A8L8 || format == Format::DXT1 || format == Format::DXT2 ||
             format == Format::DXT3 || format == Format::DXT4 || format == Format::DXT5 ||
             format == Format::A16B16G16R16F || format == Format::G16R16F ||
             format == Format::R16F || format == Format::V8U8 || format == Format::Q8W8V8U8 ||
             format == Format::ATI1 || format == Format::ATI2);
        shape = 1u | (static_cast<std::uint8_t>(t->desc.type) << 1) | (shadowDepth ? 0x10u : 0u) |
                (halfSafe ? 0x20u : 0u) | (depth ? 0x40u : 0u) | (fetch4 ? 0x80u : 0u);
      }
      if (shape != boundTexShapes_[i]) {
        const bool shadowFlipped = ((shape ^ boundTexShapes_[i]) & 0x10u) != 0u;
        boundTexShapes_[i] = shape;
        dirty = dirty | DirectDirtyMask::Pipeline;
        if (!s.pixelShader) dirty = dirty | DirectDirtyMask::FfpPs;
        if (shadowFlipped && static_cast<u32>(i) < kMaxFragmentSamplers) {
          const u32 sbit = 1u << i;
          s.dirtySamplerMask |= sbit;
          s.dirtySamplerStateOnlyMask |= sbit;
          dirty = dirty | DirectDirtyMask::Samplers;
        }
      }
    }
  }
  // Evaluate stream frequencies, stride, and stage_in MTLVertexDescriptor eligibility
  // prior to PSO lookup so stage_in <-> pulling transitions update Pipeline cleanly.
  if (!cachedStreamFreqValid_ || has(dirty, DirectDirtyMask::Streams)) {
    u32 maxInst = 1u;
    for (unsigned i = 0; i < kMaxStreams; ++i) {
      const u32 freq = s.streams[i].frequency;
      cachedStreamFrequencies_[i] = freq;
      if (freq & 0x40000000u) maxInst = std::max(maxInst, freq & 0x3fffffffu);
    }
    cachedInstances_ = maxInst;
    cachedStreamFreqValid_ = true;
  }
  const std::int32_t base = indexed ? draw.baseVertex : static_cast<std::int32_t>(draw.startVertex);
  u32 stride = up ? draw.stride : s.streams[0].stride;
  const bool baseVertexNeg = indexed && draw.baseVertex < 0;
  std::array<BufferView, kMaxStreams> preResolvedStreams{};
  u32 preResolvedStreamMask = 0u;
  const bool stageInDirty =
      !cachedStageInValid_ || has(dirty, DirectDirtyMask::Streams) ||
      s.vertexDeclaration != cachedStageInDecl_ || s.vertexShader != cachedStageInVs_ ||
      s.fvf != cachedStageInFvf_ || up != cachedStageInUp_ || indexed != cachedStageInIndexed_ ||
      baseVertexNeg != cachedStageInBaseVertexNeg_ || (up && stride != cachedStageInStride_);
  if (stageInDirty) {
    std::optional<ffp::FixedFunctionVertexLayout> fixedFfpLayout;
    if (!s.vertexShader || (!up && !stride)) {
      for (unsigned i = 0; i < kMaxStreams; ++i) {
        cachedDeclSnapshot_.streams[i].offset = s.streams[i].offset;
        cachedDeclSnapshot_.streams[i].stride = (up && i == 0) ? draw.stride : s.streams[i].stride;
      }
      fixedFfpLayout = ffp::decodeFixedFunctionVertexLayout(cachedDeclSnapshot_);
      if (!up && !stride) {
        stride = fixedFfpLayout ? fixedFfpLayout->stride
                                : ffp::computeVertexDeclStride(cachedDeclSnapshot_);
      }
    }
    shaders::VertexDescriptorSpec stageInSpec{};
    bool useStageInLocal = false;
    if (!debug::forceFullscreenVertexShader()) {
      shaders::VertexStreamRuntimeFacts streamFacts{};
      streamFacts.nonNullMask = up ? 1u : 0u;
      streamFacts.validOffsetMask = up ? 1u : 0u;
      for (unsigned i = 0; i < kMaxStreams; ++i) {
        streamFacts.strides[i] = (up && i == 0) ? stride : s.streams[i].stride;
        streamFacts.frequencies[i] = cachedStreamFrequencies_[i];
        if ((cachedConsumedStreams_ & (1u << i)) == 0u || (up && i == 0)) {
          continue;
        }
        BufferView checkView;
        const u64 streamStrideI = (up && i == 0) ? stride : s.streams[i].stride;
        const bool perVertexStepI = (cachedStreamFrequencies_[i] & 0x40000000u) == 0u;
        const u64 sliceHintOff =
            s.streams[i].offset + ((perVertexStepI && draw.baseVertex > 0 && indexed)
                                       ? u64(draw.baseVertex) * streamStrideI
                                       : ((perVertexStepI && !indexed && draw.startVertex > 0)
                                              ? u64(draw.startVertex) * streamStrideI
                                              : 0u));
        if (s.streams[i].handle &&
            bufferView(pool, bufHandleCache_, s.streams[i].handle, snapshots,
                       inStreamBufferOverrides_, checkView, sliceHintOff, 0u) &&
            (checkView.sliceBaseDstOffset != 0u || s.streams[i].offset <= checkView.size)) {
          preResolvedStreams[i] = checkView;
          preResolvedStreamMask |= (1u << i);
          streamFacts.nonNullMask |= (1u << i);
          const u64 effOff = checkView.sliceBaseDstOffset != 0u
                                 ? checkView.offset
                                 : (checkView.offset + s.streams[i].offset);
          if ((effOff & 3u) == 0u) {
            streamFacts.validOffsetMask |= (1u << i);
          }
        }
      }
      std::optional<shaders::VertexDescriptorSpec> stageInSpecOpt;
      if (s.vertexShader) {
        stageInSpecOpt = shaders::buildProgrammableVertexDescriptorSpec(
            cachedDeclSnapshot_, cachedVsUsage_.vertexInputs, streamFacts, indexed,
            draw.baseVertex);
      } else if (fixedFfpLayout && !baseVertexNeg) {
        stageInSpecOpt = ffp::buildFfpVertexDescriptorSpec(
            *fixedFfpLayout, stride, (streamFacts.nonNullMask & 1u) != 0u,
            (streamFacts.validOffsetMask & 1u) != 0u);
      }
      if (stageInSpecOpt) {
        stageInSpec = *stageInSpecOpt;
        useStageInLocal = true;
        stageInSpec.enableDynamicStrides();
      }
    }
    cachedStageInUse_ = useStageInLocal;
    cachedStageInSpec_ = stageInSpec;
    cachedStageInHash_ = useStageInLocal ? stageInSpec.hash() : 0ull;
    cachedStageInUp_ = up;
    cachedStageInIndexed_ = indexed;
    cachedStageInBaseVertexNeg_ = baseVertexNeg;
    cachedStageInStride_ = stride;
    cachedStageInDecl_ = s.vertexDeclaration;
    cachedStageInVs_ = s.vertexShader;
    cachedStageInFvf_ = s.fvf;
    cachedStageInValid_ = true;
  } else if (!up && !stride) {
    stride = cachedStageInStride_;
  }
  const shaders::VertexDescriptorSpec& stageInSpec = cachedStageInSpec_;
  const bool useStageIn = cachedStageInUse_;
  const std::uint64_t stageInHash = cachedStageInHash_;
  if (useStageIn != lastDrawUsedStageIn_ || (useStageIn && stageInHash != lastDrawStageInHash_)) {
    dirty = dirty | DirectDirtyMask::Pipeline;
  }

  // Keep large value projections out of constant/stream-only draws. The
  // canonical pure helpers remain the authority for keys and sampler probes.
  const bool psNeedsFfpPs =
      !s.pixelShader || cachedPsUsage_.readsFfpPs || state::fragmentFogCouldApply(s.renderStates);
  const bool flushFfpPs = psNeedsFfpPs && (has(dirty, DirectDirtyMask::FfpPs) || !hasBoundFfpPs_);
  bool lodBiasBecameActive = false;
  if (has(dirty, DirectDirtyMask::Pipeline)) {
    const auto clipMask = s.renderStates[RS_CLIPPING] ? s.renderStates[RS_CLIP_PLANE_ENABLE] : 0;
    std::optional<DrawShaderLayoutContext> layoutStorage;
    std::optional<FlatDrawStateRecord> hotStorage;
    auto populateHotAndLayout = [&](bool fullTssAndSamplers) {
      if (layoutStorage && hotStorage) return;
      auto& layout = layoutStorage.emplace();
      layout.vertexDecl = cachedDeclSnapshot_;
      if (s.vertexShader) layout.vertexShader = cachedVsRef_;
      if (s.pixelShader) layout.pixelShader = cachedPsRef_;
      if (!s.vertexShader) {
        auto key = vertexKey(s);
        layout.vertexShader = ShaderRef::makeFfpVertex(key.hash, key);
      }
      if (!s.pixelShader) {
        auto key = pixelKey(s, pool, texHandleCache_);
        layout.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
      }
      layout.clipPlaneMask = clipMask;
      for (unsigned i = 0; i < kMaxStreams; ++i) {
        layout.vertexDecl.streams[i].offset = s.streams[i].offset;
        layout.vertexDecl.streams[i].stride = up && i == 0 ? draw.stride : s.streams[i].stride;
      }
      auto& hot = hotStorage.emplace();
      constexpr u32 renderKeys[]{
          7,   8,   9,   14,  15,  16,  19,  20,  22,  23,  24,  25,  26,  27,  28,  29,  34,
          35,  36,  37,  38,  48,  52,  53,  54,  55,  56,  57,  58,  59,  60,  128, 129, 130,
          131, 132, 133, 134, 135, 136, 137, 139, 140, 141, 142, 143, 145, 146, 147, 148, 151,
          152, 154, 155, 156, 157, 158, 159, 160, 161, 162, 163, 166, 167, 168, 170, 171, 172,
          173, 174, 175, 176, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190,
          191, 192, 193, 194, 195, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207, 208, 209};
      for (auto i : renderKeys)
        hot.renderStates.entries[hot.renderStates.count++] = {i, s.renderStates[i]};
      for (unsigned i = 0; i < kMaxTextureStages; ++i) {
        auto& target = hot.textureStageStates[i];
        if (fullTssAndSamplers) {
          for (u32 j = 1; j < s.textureStageStates[i].size(); ++j)
            if (j != 12) target.entries[target.count++] = {j, s.textureStageStates[i][j]};
        }
        const std::uint8_t shape = boundTexShapes_[i];
        const auto texType =
            (shape & 1u) != 0u ? static_cast<TextureType>((shape >> 1) & 0x7u) : TextureType::TwoD;
        target.entries[target.count++] = {TSS_TEXTURE_TYPE, static_cast<u32>(texType)};
      }
      for (unsigned i = 0; i < kMaxTextures; ++i) {
        hot.textures[i] = s.textures[i];
        if (s.textures[i]) hot.textureMask |= 1u << i;
        auto& sampler = hot.samplerStates[i];
        if (fullTssAndSamplers) {
          for (u32 j = 1; j < s.samplerStates[i].size(); ++j)
            sampler.entries[sampler.count++] = {j, s.samplerStates[i][j]};
        } else {
          const u32 rawBias = s.samplerStates[i][SAMP_MIPMAP_LOD_BIAS];
          if (rawBias != 0u) {
            sampler.entries[sampler.count++] = {SAMP_MIPMAP_LOD_BIAS, rawBias};
          }
        }
      }
      for (unsigned i = 0; i < kMaxStreams; ++i) {
        const auto& stream = s.streams[i];
        hot.streamBuffers[i] = stream.handle;
        hot.streamOffsets[i] = stream.offset;
        hot.streamStrides[i] = stream.stride;
        hot.streamFrequencies[i] = stream.frequency;
        if (stream.handle) hot.streamMask |= 1u << i;
      }
      hot.clipPlaneMask = clipMask;
      hot.viewport.viewport = {s.viewport.x,      s.viewport.y,    s.viewport.width,
                               s.viewport.height, s.viewport.minZ, s.viewport.maxZ};
      hot.depthStencil.handle = s.depthStencil;
      for (unsigned i = 0; i < 4; ++i) {
        hot.colorAttachments[i].handle = s.renderTargets[i];
        hot.colorAttachments[i].sampleCount = activeSampleCount();
      }
    };

    std::array<u32, 4> formats{
        std::to_underlying(activeColorFormat(0)), std::to_underlying(activeColorFormat(1)),
        std::to_underlying(activeColorFormat(2)), std::to_underlying(activeColorFormat(3))};
    pipeline::ShaderVariantKey key{};
    ShaderRef localVsRef{};
    ShaderRef localPsRef{};
    const ShaderRef* vsRefPtr = nullptr;
    const ShaderRef* psRefPtr = nullptr;
    if (perf::psoCacheDiagnosticsEnabled()) {
      populateHotAndLayout(!s.pixelShader);
      FlatDrawStateView view{&*hotStorage, &*layoutStorage};
      auto blend = pipeline::detail::makeBlendAttachmentKeys(view);
      for (unsigned i = 0; i < 4; ++i) {
        blend[i].pixelFormat = formats[i];
        blend[i] = pipeline::detail::canonicalizeBlendAttachmentKey(blend[i]);
      }
      // Metal 4 decouples depth/stencil pixel formats from PSOs, matching the
      // fast path below so diagnostic/non-fast draws never fork PSO keys.
      key = pipeline::makeShaderVariantKey(view, formats, blend, 0u, 0u, false);
      key.useStageInVertexFetch = useStageIn;
      key.vertexDescriptorHash = stageInHash;
      key.sampleCount = activeSampleCount();
      vsRefPtr = &layoutStorage->vertexShader;
      psRefPtr = &layoutStorage->pixelShader;
    } else {
      if (s.vertexShader) {
        vsRefPtr = &cachedVsRef_;
      } else {
        auto key = vertexKey(s);
        localVsRef = ShaderRef::makeFfpVertex(key.hash, key);
        vsRefPtr = &localVsRef;
      }
      if (s.pixelShader) {
        psRefPtr = &cachedPsRef_;
      } else {
        auto key = pixelKey(s, pool, texHandleCache_);
        localPsRef = ShaderRef::makeFfpPixel(key.hash, key);
        psRefPtr = &localPsRef;
      }
      u64 declHash = 0u;
      if (s.vertexShader) {
        bool strideMatch = cachedLastDeclLayoutValid_ &&
                           cachedLastDeclLayoutHandle_ == s.vertexDeclaration &&
                           cachedLastDeclLayoutFvf_ == cachedDeclSnapshot_.fvf;
        if (strideMatch) {
          for (unsigned i = 0; i < kMaxStreams; ++i) {
            const u32 effStride =
                useStageIn ? 0u : ((up && i == 0) ? draw.stride : s.streams[i].stride);
            if (cachedLastDeclLayoutStrides_[i] != effStride) {
              strideMatch = false;
              break;
            }
          }
        }
        if (strideMatch) {
          declHash = cachedLastDeclLayoutHash_;
        } else {
          VertexDeclSnapshot tmpDecl = cachedDeclSnapshot_;
          for (unsigned i = 0; i < kMaxStreams; ++i) {
            tmpDecl.streams[i].stride =
                useStageIn ? 0u : ((up && i == 0) ? draw.stride : s.streams[i].stride);
            cachedLastDeclLayoutStrides_[i] = tmpDecl.streams[i].stride;
          }
          declHash = ffp::hashVertexDeclaration(tmpDecl);
          cachedLastDeclLayoutHandle_ = s.vertexDeclaration;
          cachedLastDeclLayoutFvf_ = cachedDeclSnapshot_.fvf;
          cachedLastDeclLayoutHash_ = declHash;
          cachedLastDeclLayoutValid_ = true;
        }
      } else {
        VertexDeclSnapshot tmpDecl = cachedDeclSnapshot_;
        for (unsigned i = 0; i < kMaxStreams; ++i) {
          tmpDecl.streams[i].offset = s.streams[i].offset;
          tmpDecl.streams[i].stride = (up && i == 0) ? draw.stride : s.streams[i].stride;
        }
        const auto layout = ffp::decodeFixedFunctionVertexLayout(tmpDecl);
        declHash = layout ? layout->hash : ffp::hashVertexDeclaration(tmpDecl);
      }
      pipeline::DirectShaderVariantKeyInput keyInput{};
      keyInput.renderStates = s.renderStates;
      keyInput.samplerStates = &s.samplerStates;
      keyInput.boundTexShapes = &boundTexShapes_;
      keyInput.nonNullTextureMask = s.nonNullTextureMask;
      keyInput.vertexShader = *vsRefPtr;
      keyInput.pixelShader = *psRefPtr;
      keyInput.declLayoutHash = declHash;
      keyInput.fvf = cachedDeclSnapshot_.fvf;
      keyInput.clipPlaneMask = clipMask;
      // Metal 4 MTL4RenderPipelineDescriptor decouples depth/stencil pixel
      // formats from PSOs, collapsing depth/stencil format PSO duplicates.
      keyInput.depthFormat = 0u;
      keyInput.stencilFormat = 0u;
      keyInput.sampleCount = activeSampleCount();
      keyInput.colorFormats = formats;
      keyInput.forceTextureWhiteOverride = false;
      keyInput.useStageInVertexFetch = useStageIn;
      keyInput.vertexDescriptorHash = stageInHash;
      if (s.pixelShader) {
        keyInput.psUsedSamplerMask = cachedPsUsage_.samplerMask & 0xffffu;
        bool usesTypes = true;
        if (const auto* bc = psRefPtr->bytecode(); bc && bc->bytes.size() >= 4u) {
          std::uint32_t ver = 0u;
          std::memcpy(&ver, bc->bytes.data(), sizeof(ver));
          usesTypes = (ver & 0xffffu) < 0x0200u;
        }
        keyInput.psUsesTextureTypes = usesTypes;
      }
      key = pipeline::makeDirectShaderVariantKey(keyInput);
    }

    const bool isPointPrim = (topology == PrimitiveType::PointList);
    shaders::VSOutLayout resolvedVsOut = shaders::fullVSOutLayout();
    if (shaders::vsoutTrimEnabled() &&
        drawshader::vsoutTrimAllowlistMatches(vsRefPtr->hash, psRefPtr->hash)) {
      if (s.pixelShader && cachedPsUsage_.hasPsLiveness) {
        resolvedVsOut = (key.fogActive && key.fogConfig == 4u && !debug::disableFog())
                            ? cachedPsUsage_.psLivenessWithFog
                            : cachedPsUsage_.psLivenessNoFog;
        resolvedVsOut.pointSize = isPointPrim;
      } else if (!s.pixelShader && psRefPtr->pixelKey() != nullptr) {
        resolvedVsOut = drawshader::resolveFfpPixelVaryingLiveness(
            *psRefPtr->pixelKey(), s.nonNullTextureMask, key.fogActive, debug::disableFog());
        resolvedVsOut.pointSize = isPointPrim;
      }
    }
    key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
    u32 fetch4Mask = 0u;
    u32 depthMask = 0u;
    u16 shadowMask = 0u;
    for (u32 stage = 0; stage < core::kMaxFragmentSamplers; ++stage) {
      const u32 bit = 1u << stage;
      if ((key.textureMask & bit) == 0u) continue;
      const std::uint8_t shape = boundTexShapes_[stage];
      if ((shape & 1u) == 0u) continue;
      const auto type = static_cast<TextureType>((shape >> 1) & 0x7u);
      if ((shape & 0x80u) != 0u && (type == TextureType::TwoD || type == TextureType::Array2D) &&
          s.samplerStates[stage][SAMP_MIPMAP_LOD_BIAS] == kFourCcGet4 &&
          s.samplerStates[stage][SAMP_MAG_FILTER] == 1u) {
        fetch4Mask |= bit;
      } else if ((shape & 0x40u) != 0u && type == TextureType::TwoD) {
        depthMask |= bit;
        if ((shape & 0x10u) != 0u) shadowMask |= static_cast<u16>(bit);
      }
    }
    key.fetch4SamplerMask = fetch4Mask;
    if (key.fetch4SamplerMask)
      key.hash = mix(mix(key.hash, 0x666574636834ull), key.fetch4SamplerMask);
    key.sampledDepthTextureMask = depthMask;
    if (key.sampledDepthTextureMask)
      key.hash = mix(mix(key.hash, 0x64657074685f6d61ull), key.sampledDepthTextureMask);
    key.shadowCompareMask = shadowMask;
    if (key.shadowCompareMask) {
      key.hash = mix(mix(key.hash, 0x736861646f77636dull), key.shadowCompareMask);
      for (u32 tc = 0u; tc < core::kMaxTextureStages; ++tc) {
        if ((resolvedVsOut.texcoordMask & (1u << tc)) != 0u &&
            resolvedVsOut.texcoordWidth[tc] < 3u) {
          resolvedVsOut.texcoordWidth[tc] = 3u;
        }
      }
      key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
    }
    key.vsDirectBankedFloat = useDirectVsBanks;
    key.psDirectBankedFloat = useDirectPsBanks;
    if (s.pixelShader) {
      u16 halfMask = 0u;
      u32 psSamp = cachedPsUsage_.samplerMask & 0xffffu;
      while (psSamp != 0u) {
        const u32 st = std::countr_zero(psSamp);
        psSamp &= psSamp - 1u;
        const std::uint8_t shape = boundTexShapes_[st];
        if ((shape & 0x20u) != 0u && (shape & 0x40u) == 0u &&
            (key.fetch4SamplerMask & (1u << st)) == 0u) {
          halfMask |= static_cast<u16>(1u << st);
        }
      }
      key.halfSampleSafeMask = halfMask;
    }
    // Enable fragmentless depth-only PSOs when every attached color target has
    // colorWriteMask == 0 and the fragment stage has no discard / depth-write /
    // alpha-test / A2C side effects (shadow maps, Z-prepass).
    bool allColorWritesMasked = true;
    for (unsigned ci = 0u; ci < core::kMaxRenderTargets; ++ci) {
      if (formats[ci] != 0u && (key.blend[ci].colorWriteMask & 0xfu) != 0u) {
        allColorWritesMasked = false;
        break;
      }
    }
    const bool psSideEffectFree =
        !key.alphaTestActive && !key.alphaToCoverage && !key.multisampleMaskActive &&
        !debug::forceFragmentShaderColor() &&
        (!s.pixelShader || (!cachedPsUsage_.psWritesDepth && !cachedPsUsage_.psUsesDiscard));
    if (allColorWritesMasked && psSideEffectFree &&
        (activeDepthFormat() != metal_base::PixelFormat::Invalid ||
         activeStencilFormat() != metal_base::PixelFormat::Invalid)) {
      key.fragmentlessDepthOnly = true;
      resolvedVsOut = shaders::positionOnlyVSOutLayout();
      resolvedVsOut.pointSize = isPointPrim;
      key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
    }
    if (activeFusedSubpassActive_) {
      key.usesColorAttachmentMapping = true;
      key.fusedTileInputSamplers = activeSubpassFusedTileSamplers_;
      key.fusedTileLogicalSlots = activeSubpassFusedTileLogicalSlots_;
      key.fusedTilePixelFormats = activeSubpassFusedTileFormats_;
    }
    const auto probeKey = pipeline::makeShaderVariantProbeKey(key);
    lodBiasBecameActive = key.samplerLodBias && !lastBoundSamplerLodBias_;
    lastBoundSamplerLodBias_ = key.samplerLodBias;
    if (hasLastPsoKey_ && bindingShadow_.lastBoundPsoHandle != 0 && lastPsoKey_ == probeKey) {
      if (perf::psoCacheDiagnosticsEnabled())
        perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Hit);
      perf::countPipelineCacheHit(perf::PipelineKind::Draw);
      clean(s, DirectDirtyMask::Pipeline);
    } else {
      metal_base::MtlRenderPipelineRef pso{};
      metal_base::MtlRenderPipelineHandle builtPso{};
      auto& l0Slot = fastPsoL0_[probeKey.hash & (kFastPsoL0Slots - 1u)];
      if (l0Slot.psoHandle != kNullObjHandle && l0Slot.key == probeKey) {
        if (perf::psoCacheDiagnosticsEnabled())
          perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Hit);
        perf::countPipelineCacheHit(perf::PipelineKind::Draw);
        pso = metal_base::MtlRenderPipelineRef{l0Slot.psoHandle};
      } else if (auto* cachedPso = localPsoCache_.find(probeKey)) {
        if (perf::psoCacheDiagnosticsEnabled())
          perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Hit);
        perf::countPipelineCacheHit(perf::PipelineKind::Draw);
        pso = metal_base::MtlRenderPipelineRef{cachedPso->handle};
        l0Slot.key = probeKey;
        l0Slot.psoHandle = pso.handle;
      } else {
        builtPso = cache.findCachedDrawPipeline(key);
        if (!builtPso) {
          populateHotAndLayout(/*fullTssAndSamplers=*/true);
          auto source = drawshader::makeShaderSourceContext(*layoutStorage, *hotStorage);
          source.vsOutLayout = resolvedVsOut;
          source.useStageInVertexFetch = useStageIn;
          if (useStageIn) {
            source.vertexDescriptor = stageInSpec;
          }
          source.fetch4SamplerMask = key.fetch4SamplerMask;
          source.sampledDepthTextureMask = key.sampledDepthTextureMask;
          source.shadowCompareMask = key.shadowCompareMask;
          source.samplerLodBias = key.samplerLodBias;
          source.vsDirectBankedFloat = key.vsDirectBankedFloat;
          source.psDirectBankedFloat = key.psDirectBankedFloat;
          source.halfSampleSafeMask = key.halfSampleSafeMask;
          source.fragmentlessDepthOnly = key.fragmentlessDepthOnly;
          source.multisampleMaskActive = key.multisampleMaskActive;
          if (activeFusedSubpassActive_) {
            source.fusedTileInputSamplers = key.fusedTileInputSamplers;
            source.fusedTileLogicalSlots = key.fusedTileLogicalSlots;
          }
          auto& archive = queue_.shaderArchive();
          auto device = metal_base::MtlDeviceHandle(queue_.device());
          builtPso =
              cache.getOrBuildDrawPipeline(device, key, std::move(source), &archive.reference())
                  .get();
        }
        if (builtPso) {
          pso = metal_base::MtlRenderPipelineRef{builtPso.handle};
          localPsoCache_.emplace(probeKey, std::move(builtPso));
          l0Slot.key = probeKey;
          l0Slot.psoHandle = pso.handle;
        }
      }
      if (!pso) return logDirectWireFailure(activeSeqId_);
      if (bindingShadow_.decidePsoBind(pso.handle)) {
        encoder.setRenderPipelineState(pso);
      }
      lastPsoKey_ = probeKey;
      hasLastPsoKey_ = true;
      lastDrawUsedStageIn_ = useStageIn;
      lastDrawStageInHash_ = stageInHash;
      clean(s, DirectDirtyMask::Pipeline);
    }
  }
  if (has(dirty, DirectDirtyMask::DepthStencil)) {
    pipeline::DepthStencilKey depthKey;
    const auto& r = s.renderStates;
    if (!debug::forceVisibleDraw()) {
      depthKey.depthEnable = r[RS_Z_ENABLE] != 0;
      depthKey.depthWrite = depthKey.depthEnable && r[RS_Z_WRITE_ENABLE] != 0;
      depthKey.depthFunc =
          depthKey.depthEnable ? r[RS_Z_FUNC] : static_cast<u32>(CompareFunc::Always);
      auto& front = depthKey.front;
      front.enabled = r[RS_STENCIL_ENABLE] != 0;
      front.compareFunction = r[RS_STENCIL_FUNC];
      front.failureOperation = r[RS_STENCIL_FAIL];
      front.depthFailureOperation = r[RS_STENCIL_ZFAIL];
      front.passOperation = r[RS_STENCIL_PASS];
      front.readMask = r[RS_STENCIL_MASK];
      front.writeMask = r[RS_STENCIL_WRITEMASK];
      depthKey.back = front;
      if (r[RS_TWO_SIDED_STENCIL_MODE]) {
        depthKey.back.compareFunction = r[RS_STENCIL_CCW_FUNC];
        depthKey.back.failureOperation = r[RS_STENCIL_CCW_FAIL];
        depthKey.back.depthFailureOperation = r[RS_STENCIL_CCW_ZFAIL];
        depthKey.back.passOperation = r[RS_STENCIL_CCW_PASS];
      }
    }
    if (activeDepthFormat() == metal_base::PixelFormat::Invalid) {
      depthKey.depthEnable = false;
      depthKey.depthWrite = false;
      depthKey.depthFunc = static_cast<u32>(CompareFunc::Always);
    }
    if (activeStencilFormat() == metal_base::PixelFormat::Invalid) {
      depthKey.front.enabled = false;
      depthKey.back.enabled = false;
    }
    const auto stencilRef = static_cast<std::uint8_t>(s.renderStates[RS_STENCIL_REF]);
    const bool depthChanged = !hasBoundDepthState_ || depthKey != lastDepthKey_;
    const bool stencilChanged = !hasBoundDepthState_ || stencilRef != lastStencilRef_;
    if (depthChanged) {
      metal_base::MtlDepthStencilRef dss{};
      if (auto* hit = localDepthStencilCache_.find(depthKey)) {
        dss = metal_base::MtlDepthStencilRef{hit->handle};
      } else {
        auto d = queue_.device();
        auto builtDss = cache.depthStencilStateFor(d, depthKey);
        if (!builtDss) return logDirectWireFailure(activeSeqId_);
        dss = metal_base::MtlDepthStencilRef{builtDss.handle};
        localDepthStencilCache_.emplace(depthKey, std::move(builtDss));
      }
      if (stencilChanged) {
        encoder.setDepthStencilState(dss, stencilRef);
        lastStencilRef_ = stencilRef;
        (void)bindingShadow_.decideStencilRefBind(stencilRef);
      } else {
        encoder.setDepthStencilStateOnly(dss);
      }
      lastDepthKey_ = depthKey;
      hasBoundDepthState_ = true;
    } else if (stencilChanged) {
      if (bindingShadow_.decideStencilRefBind(stencilRef)) {
        encoder.setStencilReferenceValue(stencilRef);
      }
      lastStencilRef_ = stencilRef;
    }
    clean(s, DirectDirtyMask::DepthStencil);
  }
  if (has(dirty, DirectDirtyMask::CullRasterizer)) {
    float bias = 0;
    if (const auto* ds = findCachedSurface(s.depthStencil.value);
        ds && ds->desc.depthStencil && convert::formatHasDepthAspect(ds->desc.format))
      bias = convert::toMetalDepthBiasConstant(std::bit_cast<float>(s.renderStates[RS_DEPTH_BIAS]),
                                               ds->desc.format, activeDepthFormat());
    const auto fillMode = s.renderStates[RS_FILL_MODE] == 2 ? metal_base::TriangleFillMode::Lines
                                                            : metal_base::TriangleFillMode::Fill;
    const auto cullMode = convert::toCullMode(s.renderStates[RS_CULL_MODE]);
    const float slopeBias = std::bit_cast<float>(s.renderStates[RS_SLOPE_SCALE_DEPTH_BIAS]);
    if (const auto delta = bindingShadow_.decideRasterizerBindDelta(
            static_cast<std::uint32_t>(fillMode), static_cast<std::uint32_t>(cullMode),
            std::bit_cast<u32>(bias), std::bit_cast<u32>(slopeBias));
        delta.any()) {
      encoder.setRasterizerStateDelta(delta, fillMode, cullMode, metal_base::DepthClipMode::Clip,
                                      metal_base::Winding::Clockwise, bias, slopeBias, 0);
    }
    clean(s, DirectDirtyMask::CullRasterizer);
  }
  if (has(dirty, DirectDirtyMask::Viewport)) {
    const metal_base::Viewport vp{double(s.viewport.x),     double(s.viewport.y),
                                  double(s.viewport.width), double(s.viewport.height),
                                  s.viewport.minZ,          s.viewport.maxZ};
    if (bindingShadow_.decideViewportBind(vp.originX, vp.originY, vp.width, vp.height, vp.znear,
                                          vp.zfar)) {
      encoder.setViewport(vp);
    }
    clean(s, DirectDirtyMask::Viewport);
  }
  if (has(dirty, DirectDirtyMask::Scissor)) {
    const bool enabled = s.renderStates[RS_SCISSOR_TEST_ENABLE] != 0;
    const auto& r = s.scissorRect;
    const u64 left = enabled ? std::clamp<std::int64_t>(r.left, 0, activeWidth()) : 0;
    const u64 top = enabled ? std::clamp<std::int64_t>(r.top, 0, activeHeight()) : 0;
    const u64 right =
        enabled ? std::clamp<std::int64_t>(r.right, left, activeWidth()) : activeWidth();
    const u64 bottom =
        enabled ? std::clamp<std::int64_t>(r.bottom, top, activeHeight()) : activeHeight();
    const metal_base::ScissorRect sr{left, top, right - left, bottom - top};
    if (bindingShadow_.decideScissorBind(sr.x, sr.y, sr.width, sr.height)) {
      encoder.setScissorRect(sr);
    }
    clean(s, DirectDirtyMask::Scissor);
  }
  if (has(dirty, DirectDirtyMask::StencilRef)) {
    const auto stencilRef = static_cast<std::uint8_t>(s.renderStates[RS_STENCIL_REF]);
    if (bindingShadow_.decideStencilRefBind(stencilRef)) {
      lastStencilRef_ = stencilRef;
      encoder.setStencilReferenceValue(stencilRef);
    }
    clean(s, DirectDirtyMask::StencilRef);
  }
  if (has(dirty, DirectDirtyMask::BlendFactor)) {
    const u32 rawBlend = s.renderStates[RS_BLEND_FACTOR];
    if (bindingShadow_.decideBlendColorBind(rawBlend)) {
      const auto c = argb(rawBlend);
      lastStencilRef_ = static_cast<std::uint8_t>(s.renderStates[RS_STENCIL_REF]);
      (void)bindingShadow_.decideStencilRefBind(lastStencilRef_);
      encoder.setBlendColorAndStencilRef(c[0], c[1], c[2], c[3], lastStencilRef_);
    }
    clean(s, DirectDirtyMask::BlendFactor);
  }
  // The shader ABI packs F/I/B into one stage buffer. A changed bank requires
  // a fresh complete slice so unchanged registers survive the binding switch.
  if (s.resetGeneration != lastSeenResetGeneration_) {
    lastSeenResetGeneration_ = s.resetGeneration;
    everWrittenConstFloatMask_ = {};
    staleBankConstFloatMask_ = {};
    staleFlatConstFloatMask_ = {};
    uploadedVsBankBuffer_ = {};
    uploadedVsBankOffset_ = {};
    uploadedVsBankGpuAddr_ = {};
    uploadedVsBankBytes_ = {};
    uploadedVsBankSeq_ = {};
    uploadedVsBankCbEpoch_ = {};
    uploadedPsBankBuffer_ = {};
    uploadedPsBankOffset_ = {};
    uploadedPsBankGpuAddr_ = {};
    uploadedPsBankBytes_ = {};
    uploadedPsBankSeq_ = {};
    uploadedPsBankCbEpoch_ = {};
    uploadedConstCbEpoch_ = {};
    fastConstClean_ = {};
    for (auto& c : vsBankSliceCache_)
      c.clear();
    for (auto& c : psBankSliceCache_)
      c.clear();
    for (auto& c : flatSliceCache_)
      c.clear();
  }
  if (s.renderPassGeneration != lastConstBoundPassGen_) {
    boundConstVersion_ = {};
    boundConstBytes_ = {};
    lastConstBoundPassGen_ = s.renderPassGeneration;
  }
  auto constants = [&](bool vertex) {
    // Bools travel via DrawVolatile.vsBoolMask / FsVolatile.psBoolMask (slot 5),
    // so buffer 0 only tracks float and int constant dirty/upload state.
    const auto bits = vertex ? (DirectDirtyMask::VsConstF | DirectDirtyMask::VsConstI)
                             : (DirectDirtyMask::PsConstF | DirectDirtyMask::PsConstI);
    const unsigned stage = vertex ? 0 : 1;
    const auto version = vertex ? s.vsBufferConstVersion : s.psBufferConstVersion;
    const u64 shaderH = vertex ? (s.vertexShader ? cachedVsRef_.hash : 0ull)
                               : (s.pixelShader ? cachedPsRef_.hash : 0ull);
    const std::uint8_t mode = (vertex ? useDirectVsBanks : useDirectPsBanks) ? 1u : 0u;
    if (fastConstClean_[stage] && absorbedConstVersion_[stage] == version &&
        fastConstShaderHash_[stage] == shaderH &&
        fastConstWrapEpoch_[stage] == constRing_.wrapEpoch &&
        fastConstCbEpoch_[stage] == activeCbEpoch_ && fastConstMode_[stage] == mode) {
      clean(s, bits);
      return true;
    }
    const CachedShaderUsage* shaderUsagePtr = vertex ? (s.vertexShader ? &cachedVsUsage_ : nullptr)
                                                     : (s.pixelShader ? &cachedPsUsage_ : nullptr);
    ShaderConstantUsageBounds usage{};
    if (shaderUsagePtr) {
      usage = shaderUsagePtr->constants;
    } else {
      usage.unknown = false;
    }
    if (absorbedConstVersion_[stage] != version) {
      for (std::size_t w = 0; w < 4u; ++w) {
        const std::uint64_t dirtyWord = s.dirtyConstFloatMask[stage][w];
        everWrittenConstFloatMask_[stage][w] |= dirtyWord;
        staleBankConstFloatMask_[stage][w] |= dirtyWord;
        staleFlatConstFloatMask_[stage][w] |= dirtyWord;
        s.dirtyConstFloatMask[stage][w] = 0ull;
      }
      staleConstInt_[stage] = staleConstInt_[stage] || s.dirtyConstInt[stage];
      s.dirtyConstInt[stage] = false;
      absorbedConstVersion_[stage] = version;
    }
    if (has(dirty, bits)) {
      constexpr unsigned capacities[]{256, 16, 16, 224, 16, 16};
      for (unsigned i = vertex ? 0 : 3; i < (vertex ? 2u : 5u); ++i) {
        const auto& range = s.constDirtyRanges[i];
        if (range.minDirtyReg > range.maxDirtyReg || range.maxDirtyReg > capacities[i])
          return logDirectWireFailure(activeSeqId_);
      }
    }
    if (vertex && useDirectVsBanks && s.vertexShader) {
      if (s.umaFlat[0].live) {
        materializeStageUmaFlatToShadow(s, 0u);
      }
      const bool indexedOrUnknown = usage.unknown || usage.indexedFloat || !shaderUsagePtr;
      for (u32 b = 0u; b < uniform::kVsDirectBankCount; ++b) {
        const u32 bankUsedMask =
            indexedOrUnknown ? uniform::vsDirectBankFullMask(b)
                             : uniform::extractVsDirectBankMask(shaderUsagePtr->usedFloatMask, b);
        const auto& umaSlot = s.umaVsBanks[b];
        if (umaSlot.live && umaConstRingGpuDataAddr_ != 0u) {
          if (bankUsedMask != 0u) {
            const std::uint64_t gpuAddr = umaConstRingGpuDataAddr_ + umaSlot.physOffset;
            if (umaSlot.endCursor > activeCbMaxUmaConstCursor_) {
              activeCbMaxUmaConstCursor_ = umaSlot.endCursor;
            }
            uniform::clearVsDirectBankMaskPrefix(staleBankConstFloatMask_[0], b,
                                                 uniform::vsDirectBankRegCount(b));
            {
              const u32 bStart = uniform::vsDirectBankStartReg(b);
              const u32 bRegs = uniform::vsDirectBankRegCount(b);
              for (u32 r = 0u; r < bRegs; ++r) {
                everWrittenConstFloatMask_[0][(bStart + r) >> 6u] |= (1ull << ((bStart + r) & 63u));
              }
            }
            uploadedVsBankBuffer_[b] = {};
            uploadedVsBankGpuAddr_[b] = gpuAddr;
            uploadedVsBankBytes_[b] = umaSlot.bytes;
            uploadedVsBankSeq_[b] = 0u;
            if (bindingShadow_.decideVsBankBind(b, gpuAddr)) {
              encoder.setVertexBufferAddress(gpuAddr, uniform::vsDirectBankMetalSlot(b));
            }
          }
          continue;
        }
        const u32 bankStaleMask = uniform::extractVsDirectBankMask(staleBankConstFloatMask_[0], b);
        const bool bankEverWritten =
            uniform::extractVsDirectBankMask(everWrittenConstFloatMask_[0], b) != 0u;
        const bool sliceValidInEpoch =
            uploadedVsBankBuffer_[b] && uploadedVsBankSeq_[b] == constRing_.wrapEpoch;
        const auto dec = uniform::decideVsDirectBankUpload(
            b, bankUsedMask, bankStaleMask, indexedOrUnknown, bankEverWritten, sliceValidInEpoch,
            uploadedVsBankBytes_[b]);
        if (dec.useDummy) {
          if (indexedOrUnknown && bindingShadow_.decideVsBankBind(b, directVsBankDummyGpuAddr_)) {
            encoder.setVertexBufferAddress(directVsBankDummyGpuAddr_,
                                           uniform::vsDirectBankMetalSlot(b));
          }
          continue;
        }
        if (dec.needUpload) {
          const u32 uploadFloats = dec.floatCount;
          const u64 uploadBytes = dec.uploadBytes;
          const std::size_t valTail = uniform::vsDirectBankMaxBytes(b);
          const u32 startReg = uniform::vsDirectBankStartReg(b);
          const void* srcPtr = &s.vsConstF[startReg];
          const std::uint64_t bankHash = uniform::ConstBankSliceCache::hashBytes(
              srcPtr, static_cast<std::size_t>(uploadBytes));
          uniform::ConstBankSliceCache::Hit cacheHit{};
          if (constRing_.contents && constRing_.gpuAddress != 0u &&
              vsBankSliceCache_[b].lookup(constRing_.wrapEpoch, bankHash, srcPtr,
                                          static_cast<std::size_t>(uploadBytes),
                                          constRing_.contents, constRing_.capacity, cacheHit)) {
            if (cacheHit.cbEpoch != activeCbEpoch_) {
              constexpr std::size_t kConstAlign = state::kConstantBufferOffsetAlignment;
              const std::size_t alignedSlice = std::max<std::size_t>(
                  kConstAlign, (cacheHit.bytes + kConstAlign - 1u) & ~(kConstAlign - 1u));
              constRing_.noteReusedSlice(cacheHit.offset, alignedSlice);
              vsBankSliceCache_[b].updateHitCbEpoch(cacheHit, activeCbEpoch_);
            }
            uniform::clearVsDirectBankMaskPrefix(staleBankConstFloatMask_[0], b, uploadFloats);
            uploadedVsBankBuffer_[b] = metal_base::MtlBufferRef{constRing_.buffer.handle};
            uploadedVsBankOffset_[b] = cacheHit.offset;
            uploadedVsBankGpuAddr_[b] = cacheHit.gpuAddr;
            uploadedVsBankBytes_[b] = cacheHit.bytes;
            uploadedVsBankSeq_[b] = constRing_.wrapEpoch;
            uploadedVsBankCbEpoch_[b] = activeCbEpoch_;
          } else {
            metal_base::MtlBufferRef dstBuf{};
            u64 dstOffset = 0;
            std::byte* dst = nullptr;
            if (!reserveConstBump(uploadBytes, state::kConstantBufferOffsetAlignment, valTail,
                                  dstBuf, dstOffset, dst)) {
              return logDirectWireFailure(activeSeqId_);
            }
            std::memcpy(dst, srcPtr, uploadBytes);
            uniform::clearVsDirectBankMaskPrefix(staleBankConstFloatMask_[0], b, uploadFloats);
            uploadedVsBankBuffer_[b] = dstBuf;
            uploadedVsBankOffset_[b] = dstOffset;
            uploadedVsBankGpuAddr_[b] =
                (dstBuf.handle == constRing_.buffer.handle && constRing_.gpuAddress != 0u)
                    ? (constRing_.gpuAddress + dstOffset)
                    : (metal_direct::bufferGpuAddress(dstBuf) + dstOffset);
            uploadedVsBankBytes_[b] = uploadBytes;
            uploadedVsBankSeq_[b] = constRing_.wrapEpoch;
            uploadedVsBankCbEpoch_[b] = activeCbEpoch_;
            if (dstBuf.handle == constRing_.buffer.handle && constRing_.gpuAddress != 0u) {
              vsBankSliceCache_[b].insert(constRing_.wrapEpoch, bankHash, dstOffset,
                                          uploadedVsBankGpuAddr_[b],
                                          static_cast<std::uint32_t>(uploadBytes), activeCbEpoch_);
            }
            if (countersEnabled_) {
              perf::countUniformVsConsts(uploadBytes);
            }
          }
        } else if (uploadedVsBankCbEpoch_[b] != activeCbEpoch_ &&
                   uploadedVsBankBuffer_[b].handle == constRing_.buffer.handle) {
          constexpr std::size_t kConstAlign = state::kConstantBufferOffsetAlignment;
          const std::size_t alignedSlice = std::max<std::size_t>(
              kConstAlign, (uploadedVsBankBytes_[b] + kConstAlign - 1u) & ~(kConstAlign - 1u));
          constRing_.noteReusedSlice(uploadedVsBankOffset_[b], alignedSlice);
          uploadedVsBankCbEpoch_[b] = activeCbEpoch_;
        }
        if (bindingShadow_.decideVsBankBind(b, uploadedVsBankGpuAddr_[b])) {
          encoder.setVertexBufferAddress(uploadedVsBankGpuAddr_[b],
                                         uniform::vsDirectBankMetalSlot(b));
        }
      }
      const bool needVsInt = usage.indexedInt || usage.intCount > 0u;
      if (!needVsInt) {
        boundConstVersion_[0] = version;
        boundConstBytes_[0] = 0u;
      } else {
        const u64 intBytes = sizeof(s.vsConstI);
        const bool intStale = staleConstInt_[0];
        const bool intSliceFresh =
            uploadedConstBuffer_[0] && uploadedConstSeq_[0] == constRing_.wrapEpoch &&
            uploadedConstIsCompactInt_[0] && uploadedConstBytes_[0] >= intBytes && !intStale;
        if (!intSliceFresh) {
          metal_base::MtlBufferRef dstBuf{};
          u64 dstOffset = 0;
          std::byte* dst = nullptr;
          if (!reserveConstBump(intBytes, state::kConstantBufferOffsetAlignment, intBytes, dstBuf,
                                dstOffset, dst)) {
            return logDirectWireFailure(activeSeqId_);
          }
          std::memcpy(dst, s.vsConstI.data(), sizeof(s.vsConstI));
          staleConstInt_[0] = false;
          uploadedConstBuffer_[0] = dstBuf;
          uploadedConstOffset_[0] = dstOffset;
          uploadedConstGpuAddr_[0] =
              (dstBuf.handle == constRing_.buffer.handle && constRing_.gpuAddress != 0u)
                  ? (constRing_.gpuAddress + dstOffset)
                  : (metal_direct::bufferGpuAddress(dstBuf) + dstOffset);
          uploadedConstVersion_[0] = version;
          uploadedConstBytes_[0] = intBytes;
          uploadedConstSeq_[0] = constRing_.wrapEpoch;
          uploadedConstCbEpoch_[0] = activeCbEpoch_;
          uploadedConstIsCompactInt_[0] = true;
          if (countersEnabled_) perf::countUniformVsConsts(intBytes);
        } else if (uploadedConstCbEpoch_[0] != activeCbEpoch_ &&
                   uploadedConstBuffer_[0].handle == constRing_.buffer.handle) {
          constexpr std::size_t kConstAlign = state::kConstantBufferOffsetAlignment;
          const std::size_t alignedSlice = std::max<std::size_t>(
              kConstAlign, (uploadedConstBytes_[0] + kConstAlign - 1u) & ~(kConstAlign - 1u));
          constRing_.noteReusedSlice(uploadedConstOffset_[0], alignedSlice);
          uploadedConstCbEpoch_[0] = activeCbEpoch_;
        }
        const u64 constOffset = uploadedConstOffset_[0];
        const u64 constBaseGpuAddr =
            uploadedConstGpuAddr_[0] >= constOffset ? (uploadedConstGpuAddr_[0] - constOffset) : 0u;
        const auto action =
            bindingShadow_.decideConstBind(0, uploadedConstBuffer_[0].handle, constOffset);
        if (action == BufferBindAction::SetOffset) {
          encoder.setVertexBufferOffset(uploadedConstBuffer_[0], constOffset, 0, constBaseGpuAddr);
        } else if (action == BufferBindAction::SetBuffer) {
          encoder.setVertexBuffer(uploadedConstBuffer_[0], constOffset, 0, constBaseGpuAddr);
        }
        boundConstVersion_[0] = version;
        boundConstBytes_[0] = uploadedConstBytes_[0];
      }
      for (unsigned i = 0; i < 2u; ++i)
        s.constDirtyRanges[i].clear();
      clean(s, bits);
      fastConstShaderHash_[0] = shaderH;
      fastConstWrapEpoch_[0] = constRing_.wrapEpoch;
      fastConstCbEpoch_[0] = activeCbEpoch_;
      fastConstMode_[0] = mode;
      fastConstClean_[0] = true;
      return true;
    }
    if (!vertex && useDirectPsBanks && s.pixelShader) {
      if (s.umaFlat[1].live) {
        materializeStageUmaFlatToShadow(s, 1u);
      }
      const bool indexedOrUnknown = usage.unknown || usage.indexedFloat || !shaderUsagePtr;
      for (u32 b = 0u; b < uniform::kPsConstBankCount; ++b) {
        const u32 bankUsedMask = indexedOrUnknown
                                     ? 0xffffffffu
                                     : uniform::extractVsBankMask(shaderUsagePtr->usedFloatMask, b);
        const auto& umaSlot = s.umaPsBanks[b];
        if (umaSlot.live && umaConstRingGpuDataAddr_ != 0u) {
          if (bankUsedMask != 0u) {
            const std::uint64_t gpuAddr = umaConstRingGpuDataAddr_ + umaSlot.physOffset;
            if (umaSlot.endCursor > activeCbMaxUmaConstCursor_) {
              activeCbMaxUmaConstCursor_ = umaSlot.endCursor;
            }
            uniform::clearVsBankMaskPrefix(staleBankConstFloatMask_[1], b,
                                           uniform::kPsConstBankRegs);
            {
              const u32 bStart = b * uniform::kPsConstBankRegs;
              everWrittenConstFloatMask_[1][b >> 1u] |= (0xffffffffull << ((b & 1u) * 32u));
              (void)bStart;
            }
            uploadedPsBankBuffer_[b] = {};
            uploadedPsBankGpuAddr_[b] = gpuAddr;
            uploadedPsBankBytes_[b] = umaSlot.bytes;
            uploadedPsBankSeq_[b] = 0u;
            if (bindingShadow_.decidePsBankBind(b, gpuAddr)) {
              encoder.setFragmentBufferAddress(gpuAddr, uniform::kPsConstBankDirectBaseSlot + b);
            }
          }
          continue;
        }
        const u32 bankStaleMask = uniform::extractVsBankMask(staleBankConstFloatMask_[1], b);
        const bool bankEverWritten =
            uniform::extractVsBankMask(everWrittenConstFloatMask_[1], b) != 0u;
        const bool sliceValidInEpoch =
            uploadedPsBankBuffer_[b] && uploadedPsBankSeq_[b] == constRing_.wrapEpoch;
        const auto dec = uniform::decideVsBankUpload(bankUsedMask, bankStaleMask, indexedOrUnknown,
                                                     bankEverWritten, sliceValidInEpoch,
                                                     uploadedPsBankBytes_[b]);
        if (dec.useDummy) {
          if (indexedOrUnknown && bindingShadow_.decidePsBankBind(b, directVsBankDummyGpuAddr_)) {
            encoder.setFragmentBufferAddress(directVsBankDummyGpuAddr_,
                                             uniform::kPsConstBankDirectBaseSlot + b);
          }
          continue;
        }
        if (dec.needUpload) {
          const u32 uploadFloats = dec.floatCount;
          const u64 uploadBytes = dec.uploadBytes;
          const void* srcPtr = &s.psConstF[b * uniform::kPsConstBankRegs];
          const std::uint64_t bankHash = uniform::ConstBankSliceCache::hashBytes(
              srcPtr, static_cast<std::size_t>(uploadBytes));
          uniform::ConstBankSliceCache::Hit cacheHit{};
          if (constRing_.contents && constRing_.gpuAddress != 0u &&
              psBankSliceCache_[b].lookup(constRing_.wrapEpoch, bankHash, srcPtr,
                                          static_cast<std::size_t>(uploadBytes),
                                          constRing_.contents, constRing_.capacity, cacheHit)) {
            if (cacheHit.cbEpoch != activeCbEpoch_) {
              constexpr std::size_t kConstAlign = state::kConstantBufferOffsetAlignment;
              const std::size_t alignedSlice = std::max<std::size_t>(
                  kConstAlign, (cacheHit.bytes + kConstAlign - 1u) & ~(kConstAlign - 1u));
              constRing_.noteReusedSlice(cacheHit.offset, alignedSlice);
              psBankSliceCache_[b].updateHitCbEpoch(cacheHit, activeCbEpoch_);
            }
            uniform::clearVsBankMaskPrefix(staleBankConstFloatMask_[1], b, uploadFloats);
            uploadedPsBankBuffer_[b] = metal_base::MtlBufferRef{constRing_.buffer.handle};
            uploadedPsBankOffset_[b] = cacheHit.offset;
            uploadedPsBankGpuAddr_[b] = cacheHit.gpuAddr;
            uploadedPsBankBytes_[b] = cacheHit.bytes;
            uploadedPsBankSeq_[b] = constRing_.wrapEpoch;
            uploadedPsBankCbEpoch_[b] = activeCbEpoch_;
          } else {
            metal_base::MtlBufferRef dstBuf{};
            u64 dstOffset = 0;
            std::byte* dst = nullptr;
            if (!reserveConstBump(uploadBytes, state::kConstantBufferOffsetAlignment,
                                  uniform::kPsConstBankMaxBytes, dstBuf, dstOffset, dst)) {
              return logDirectWireFailure(activeSeqId_);
            }
            std::memcpy(dst, srcPtr, uploadBytes);
            uniform::clearVsBankMaskPrefix(staleBankConstFloatMask_[1], b, uploadFloats);
            uploadedPsBankBuffer_[b] = dstBuf;
            uploadedPsBankOffset_[b] = dstOffset;
            uploadedPsBankGpuAddr_[b] =
                (dstBuf.handle == constRing_.buffer.handle && constRing_.gpuAddress != 0u)
                    ? (constRing_.gpuAddress + dstOffset)
                    : (metal_direct::bufferGpuAddress(dstBuf) + dstOffset);
            uploadedPsBankBytes_[b] = uploadBytes;
            uploadedPsBankSeq_[b] = constRing_.wrapEpoch;
            uploadedPsBankCbEpoch_[b] = activeCbEpoch_;
            if (dstBuf.handle == constRing_.buffer.handle && constRing_.gpuAddress != 0u) {
              psBankSliceCache_[b].insert(constRing_.wrapEpoch, bankHash, dstOffset,
                                          uploadedPsBankGpuAddr_[b],
                                          static_cast<std::uint32_t>(uploadBytes), activeCbEpoch_);
            }
            if (countersEnabled_) {
              perf::countUniformPsConsts(uploadBytes);
            }
          }
        } else if (uploadedPsBankCbEpoch_[b] != activeCbEpoch_ &&
                   uploadedPsBankBuffer_[b].handle == constRing_.buffer.handle) {
          constexpr std::size_t kConstAlign = state::kConstantBufferOffsetAlignment;
          const std::size_t alignedSlice = std::max<std::size_t>(
              kConstAlign, (uploadedPsBankBytes_[b] + kConstAlign - 1u) & ~(kConstAlign - 1u));
          constRing_.noteReusedSlice(uploadedPsBankOffset_[b], alignedSlice);
          uploadedPsBankCbEpoch_[b] = activeCbEpoch_;
        }
        if (bindingShadow_.decidePsBankBind(b, uploadedPsBankGpuAddr_[b])) {
          encoder.setFragmentBufferAddress(uploadedPsBankGpuAddr_[b],
                                           uniform::kPsConstBankDirectBaseSlot + b);
        }
      }
      const bool needPsInt = usage.indexedInt || usage.intCount > 0u;
      if (!needPsInt) {
        boundConstVersion_[1] = version;
        boundConstBytes_[1] = 0u;
      } else {
        const u64 intBytes = sizeof(s.psConstI);
        const bool intStale = staleConstInt_[1];
        const bool intSliceFresh =
            uploadedConstBuffer_[1] && uploadedConstSeq_[1] == constRing_.wrapEpoch &&
            uploadedConstIsCompactInt_[1] && uploadedConstBytes_[1] >= intBytes && !intStale;
        if (!intSliceFresh) {
          metal_base::MtlBufferRef dstBuf{};
          u64 dstOffset = 0;
          std::byte* dst = nullptr;
          if (!reserveConstBump(intBytes, state::kConstantBufferOffsetAlignment, intBytes, dstBuf,
                                dstOffset, dst)) {
            return logDirectWireFailure(activeSeqId_);
          }
          std::memcpy(dst, s.psConstI.data(), sizeof(s.psConstI));
          staleConstInt_[1] = false;
          uploadedConstBuffer_[1] = dstBuf;
          uploadedConstOffset_[1] = dstOffset;
          uploadedConstGpuAddr_[1] =
              (dstBuf.handle == constRing_.buffer.handle && constRing_.gpuAddress != 0u)
                  ? (constRing_.gpuAddress + dstOffset)
                  : (metal_direct::bufferGpuAddress(dstBuf) + dstOffset);
          uploadedConstVersion_[1] = version;
          uploadedConstBytes_[1] = intBytes;
          uploadedConstSeq_[1] = constRing_.wrapEpoch;
          uploadedConstCbEpoch_[1] = activeCbEpoch_;
          uploadedConstIsCompactInt_[1] = true;
          if (countersEnabled_) perf::countUniformPsConsts(intBytes);
        } else if (uploadedConstCbEpoch_[1] != activeCbEpoch_ &&
                   uploadedConstBuffer_[1].handle == constRing_.buffer.handle) {
          constexpr std::size_t kConstAlign = state::kConstantBufferOffsetAlignment;
          const std::size_t alignedSlice = std::max<std::size_t>(
              kConstAlign, (uploadedConstBytes_[1] + kConstAlign - 1u) & ~(kConstAlign - 1u));
          constRing_.noteReusedSlice(uploadedConstOffset_[1], alignedSlice);
          uploadedConstCbEpoch_[1] = activeCbEpoch_;
        }
        const u64 constOffset = uploadedConstOffset_[1];
        const u64 constBaseGpuAddr =
            uploadedConstGpuAddr_[1] >= constOffset ? (uploadedConstGpuAddr_[1] - constOffset) : 0u;
        const auto action =
            bindingShadow_.decideConstBind(1, uploadedConstBuffer_[1].handle, constOffset);
        if (action == BufferBindAction::SetOffset) {
          encoder.setFragmentBufferOffset(uploadedConstBuffer_[1], constOffset, 0,
                                          constBaseGpuAddr);
        } else if (action == BufferBindAction::SetBuffer) {
          encoder.setFragmentBuffer(uploadedConstBuffer_[1], constOffset, 0, constBaseGpuAddr);
        }
        boundConstVersion_[1] = version;
        boundConstBytes_[1] = uploadedConstBytes_[1];
      }
      for (unsigned i = 3; i < 5u; ++i)
        s.constDirtyRanges[i].clear();
      clean(s, bits);
      fastConstShaderHash_[1] = shaderH;
      fastConstWrapEpoch_[1] = constRing_.wrapEpoch;
      fastConstCbEpoch_[1] = activeCbEpoch_;
      fastConstMode_[1] = mode;
      fastConstClean_[1] = true;
      return true;
    }
    materializeStageUmaBanksToShadow(s, stage);
    const auto shaderConstantUploadBytes = [](core::ShaderConstantUsageBounds u, u32 maxFloatCount,
                                              u64 fullStructBytes) noexcept -> u64 {
      constexpr u64 kFloat4Bytes = 16u;
      constexpr u64 kInt4Bytes = 16u;
      if (u.unknown || u.indexedFloat || u.indexedInt) {
        return fullStructBytes;
      }
      const u64 floatCount = std::min<u64>(u.floatCount, maxFloatCount);
      const u64 intCount = std::min<u64>(u.intCount, core::kMaxIntegerConstants);
      const u64 floatEnd = floatCount * kFloat4Bytes;
      const u64 intEnd =
          intCount == 0u ? 0u
                         : static_cast<u64>(maxFloatCount) * kFloat4Bytes + intCount * kInt4Bytes;
      const u64 prefixBytes = std::max(floatEnd, intEnd);
      return prefixBytes == 0u ? kFloat4Bytes : prefixBytes;
    };
    const auto bytes = [&]() noexcept -> u64 {
      if (vertex) {
        if (usage.indexedFloat && !usage.indexedInt && !usage.unknown && usage.intCount == 0u) {
          return sizeof(s.vsConstF);
        }
        return shaderConstantUploadBytes(usage, static_cast<u32>(core::kMaxVertexConstants),
                                         sizeof(state::VsConsts));
      }
      if (usage.indexedFloat && !usage.indexedInt && !usage.unknown && usage.intCount == 0u) {
        return sizeof(s.psConstF);
      }
      return shaderConstantUploadBytes(usage, static_cast<u32>(core::kMaxPixelConstants),
                                       sizeof(state::PsConsts));
    }();
    const bool zeroUsage = !usage.unknown && !usage.indexedFloat && !usage.indexedInt &&
                           !usage.floatCount && !usage.intCount;
    if (zeroUsage || bytes == 0u) {
      boundConstVersion_[stage] = version;
      boundConstBytes_[stage] = 0u;
    } else if (s.umaFlat[stage].live && umaConstRingGpuDataAddr_ != 0u &&
               bytes <= s.umaFlat[stage].bytes) {
      const auto& umaFlat = s.umaFlat[stage];
      const std::uint64_t gpuAddr = umaConstRingGpuDataAddr_ + umaFlat.physOffset;
      if (umaFlat.endCursor > activeCbMaxUmaConstCursor_) {
        activeCbMaxUmaConstCursor_ = umaFlat.endCursor;
      }
      const std::size_t maxFloats = vertex ? 256u : 224u;
      if (vertex) {
        everWrittenConstFloatMask_[0].fill(~0ull);
      } else {
        everWrittenConstFloatMask_[1] = {~0ull, ~0ull, ~0ull, 0x00000000ffffffffull};
      }
      clearFloatMaskPrefix(staleFlatConstFloatMask_[stage], maxFloats);
      uploadedConstBuffer_[stage] = {};
      uploadedConstOffset_[stage] = 0u;
      uploadedConstGpuAddr_[stage] = gpuAddr;
      uploadedConstVersion_[stage] = version;
      uploadedConstBytes_[stage] = umaFlat.bytes;
      uploadedConstSeq_[stage] = 0u;
      uploadedConstIsCompactInt_[stage] = false;
      constexpr std::uint64_t kUmaFlatShadowHandle = ~std::uint64_t{0u};
      const auto action = bindingShadow_.decideConstBind(stage, kUmaFlatShadowHandle, gpuAddr);
      if (action != BufferBindAction::Skip) {
        if (vertex)
          encoder.setVertexBufferAddress(gpuAddr, 0);
        else
          encoder.setFragmentBufferAddress(gpuAddr, 0);
      }
      boundConstVersion_[stage] = version;
      boundConstBytes_[stage] = umaFlat.bytes;
    } else {
      if (s.umaFlat[stage].live) {
        materializeStageUmaFlatToShadow(s, stage);
      }
      const bool floatMaskActive =
          shaderUsagePtr && !usage.unknown && !usage.indexedFloat && !usage.indexedInt;
      const bool anyFloatStale = floatMaskActive ? masksIntersect(staleFlatConstFloatMask_[stage],
                                                                  shaderUsagePtr->usedFloatMask)
                                                 : maskNonZero(staleFlatConstFloatMask_[stage]);
      const bool intStale = usage.intCount > 0u && staleConstInt_[stage];
      const bool sliceFreshInEpoch =
          uploadedConstBuffer_[stage] && uploadedConstSeq_[stage] == constRing_.wrapEpoch &&
          !uploadedConstIsCompactInt_[stage] && uploadedConstBytes_[stage] >= bytes &&
          !anyFloatStale && !intStale;
      if (!sliceFreshInEpoch) {
        constexpr std::size_t kConstAlign = state::kConstantBufferOffsetAlignment;
        const std::size_t floatBankBytes = vertex ? sizeof(s.vsConstF) : sizeof(s.psConstF);
        const std::size_t maxFloats = vertex ? 256u : 224u;
        const std::size_t copiedFloats = std::min<std::size_t>(bytes / 16u, maxFloats);
        const bool floatOnlyFlat = (bytes <= floatBankBytes);
        const void* flatSrcPtr = vertex ? static_cast<const void*>(s.vsConstF.data())
                                        : static_cast<const void*>(s.psConstF.data());
        std::uint64_t flatHash = 0u;
        uniform::ConstBankSliceCache::Hit cacheHit{};
        if (floatOnlyFlat && constRing_.contents && constRing_.gpuAddress != 0u &&
            (flatHash = uniform::ConstBankSliceCache::hashBytes(flatSrcPtr,
                                                                static_cast<std::size_t>(bytes)),
             flatSliceCache_[stage].lookup(constRing_.wrapEpoch, flatHash, flatSrcPtr,
                                           static_cast<std::size_t>(bytes), constRing_.contents,
                                           constRing_.capacity, cacheHit))) {
          if (cacheHit.cbEpoch != activeCbEpoch_) {
            const std::size_t alignedSlice = std::max<std::size_t>(
                kConstAlign, (cacheHit.bytes + kConstAlign - 1u) & ~(kConstAlign - 1u));
            constRing_.noteReusedSlice(cacheHit.offset, alignedSlice);
            flatSliceCache_[stage].updateHitCbEpoch(cacheHit, activeCbEpoch_);
          }
          clearFloatMaskPrefix(staleFlatConstFloatMask_[stage], copiedFloats);
          uploadedConstBuffer_[stage] = metal_base::MtlBufferRef{constRing_.buffer.handle};
          uploadedConstOffset_[stage] = cacheHit.offset;
          uploadedConstGpuAddr_[stage] = cacheHit.gpuAddr;
          uploadedConstVersion_[stage] = version;
          uploadedConstBytes_[stage] = cacheHit.bytes;
          uploadedConstSeq_[stage] = constRing_.wrapEpoch;
          uploadedConstCbEpoch_[stage] = activeCbEpoch_;
          uploadedConstIsCompactInt_[stage] = false;
        } else {
          const std::size_t constValidationTail =
              vertex ? sizeof(state::VsConsts) : sizeof(state::PsConsts);
          metal_base::MtlBufferRef dstBuf{};
          u64 dstOffset = 0;
          std::byte* dst = nullptr;
          if (!reserveConstBump(bytes, kConstAlign, constValidationTail, dstBuf, dstOffset, dst)) {
            return logDirectWireFailure(activeSeqId_);
          }
          const auto copy = [&](std::size_t offset, const auto& source) {
            if (offset < bytes)
              std::memcpy(dst + offset, source.data(),
                          std::min<u64>(bytes - offset, sizeof(source)));
          };
          static_assert(offsetof(state::VsConsts, vsFloatConst) == 0 &&
                        sizeof(s.vsConstF) == sizeof(state::VsConsts::vsFloatConst));
          static_assert(offsetof(state::PsConsts, psFloatConst) == 0 &&
                        sizeof(s.psConstF) == sizeof(state::PsConsts::psFloatConst));
          if (vertex) {
            if (bytes <= sizeof(s.vsConstF)) {
              std::memcpy(dst, s.vsConstF.data(), bytes);
            } else {
              copy(offsetof(state::VsConsts, vsFloatConst), s.vsConstF);
              copy(offsetof(state::VsConsts, vsIntConst), s.vsConstI);
              copy(offsetof(state::VsConsts, vsBoolConst), s.vsConstB);
            }
          } else {
            if (bytes <= sizeof(s.psConstF)) {
              std::memcpy(dst, s.psConstF.data(), bytes);
            } else {
              copy(offsetof(state::PsConsts, psFloatConst), s.psConstF);
              copy(offsetof(state::PsConsts, psIntConst), s.psConstI);
              copy(offsetof(state::PsConsts, psBoolConst), s.psConstB);
            }
          }
          clearFloatMaskPrefix(staleFlatConstFloatMask_[stage], copiedFloats);
          if (bytes > floatBankBytes) {
            staleConstInt_[stage] = false;
          }
          uploadedConstBuffer_[stage] = dstBuf;
          uploadedConstOffset_[stage] = dstOffset;
          uploadedConstGpuAddr_[stage] =
              (dstBuf.handle == constRing_.buffer.handle && constRing_.gpuAddress != 0u)
                  ? (constRing_.gpuAddress + dstOffset)
                  : (metal_direct::bufferGpuAddress(dstBuf) + dstOffset);
          uploadedConstVersion_[stage] = version;
          uploadedConstBytes_[stage] = bytes;
          uploadedConstSeq_[stage] = constRing_.wrapEpoch;
          uploadedConstCbEpoch_[stage] = activeCbEpoch_;
          uploadedConstIsCompactInt_[stage] = false;
          if (floatOnlyFlat && dstBuf.handle == constRing_.buffer.handle &&
              constRing_.gpuAddress != 0u) {
            flatSliceCache_[stage].insert(constRing_.wrapEpoch, flatHash, dstOffset,
                                          uploadedConstGpuAddr_[stage],
                                          static_cast<std::uint32_t>(bytes), activeCbEpoch_);
          }
          if (countersEnabled_) {
            if (vertex)
              perf::countUniformVsConsts(bytes);
            else
              perf::countUniformPsConsts(bytes);
          }
        }
      } else if (uploadedConstCbEpoch_[stage] != activeCbEpoch_ &&
                 uploadedConstBuffer_[stage].handle == constRing_.buffer.handle) {
        constexpr std::size_t kConstAlign = state::kConstantBufferOffsetAlignment;
        const std::size_t alignedSlice = std::max<std::size_t>(
            kConstAlign, (uploadedConstBytes_[stage] + kConstAlign - 1u) & ~(kConstAlign - 1u));
        constRing_.noteReusedSlice(uploadedConstOffset_[stage], alignedSlice);
        uploadedConstCbEpoch_[stage] = activeCbEpoch_;
      }
      const u64 constOffset = uploadedConstOffset_[stage];
      const u64 constBaseGpuAddr = uploadedConstGpuAddr_[stage] >= constOffset
                                       ? (uploadedConstGpuAddr_[stage] - constOffset)
                                       : 0u;
      const auto action =
          bindingShadow_.decideConstBind(stage, uploadedConstBuffer_[stage].handle, constOffset);
      if (action == BufferBindAction::SetOffset) {
        if (vertex)
          encoder.setVertexBufferOffset(uploadedConstBuffer_[stage], constOffset, 0,
                                        constBaseGpuAddr);
        else
          encoder.setFragmentBufferOffset(uploadedConstBuffer_[stage], constOffset, 0,
                                          constBaseGpuAddr);
      } else if (action == BufferBindAction::SetBuffer) {
        if (vertex)
          encoder.setVertexBuffer(uploadedConstBuffer_[stage], constOffset, 0, constBaseGpuAddr);
        else
          encoder.setFragmentBuffer(uploadedConstBuffer_[stage], constOffset, 0, constBaseGpuAddr);
      }
      boundConstVersion_[stage] = version;
      boundConstBytes_[stage] = uploadedConstBytes_[stage];
    }
    for (unsigned i = vertex ? 0 : 3; i < (vertex ? 2u : 5u); ++i)
      s.constDirtyRanges[i].clear();
    clean(s, bits);
    fastConstShaderHash_[stage] = shaderH;
    fastConstWrapEpoch_[stage] = constRing_.wrapEpoch;
    fastConstCbEpoch_[stage] = activeCbEpoch_;
    fastConstMode_[stage] = mode;
    fastConstClean_[stage] = true;
    return true;
  };
  if (!constants(true) || !constants(false)) return logDirectWireFailure(activeSeqId_);
  const bool useCompactFixup = static_cast<bool>(s.vertexShader);
  if (has(dirty, DirectDirtyMask::FfpVs) || !hasBoundFfpVs_ ||
      lastFfpVsWasCompact_ != useCompactFixup) {
    state::ProgVsFixupConsts compactFixup{};
    std::array<std::byte, (sizeof(state::FfpVsConsts) + 15u) & ~std::size_t{15u}> fullUpload{};
    const std::byte* uploadPtr = nullptr;
    std::size_t uploadSize = 0u;
    if (useCompactFixup) {
      compactFixup = progVsFixupConstants(s);
      uploadPtr = reinterpret_cast<const std::byte*>(&compactFixup);
      uploadSize = sizeof(compactFixup);
    } else {
      // Metal rounds the struct's tail to its float4 alignment. Own and zero
      // that padding rather than reading past the host value with a rounded size.
      const auto c = ffpVertexConstants(s);
      uploadSize = fullUpload.size();
      std::memcpy(fullUpload.data(), &c, sizeof(c));
      uploadPtr = fullUpload.data();
    }
    const bool bytesChanged = !hasBoundFfpVs_ || lastFfpVsWasCompact_ != useCompactFixup ||
                              std::memcmp(uploadPtr, lastFfpVsUpload_.data(), uploadSize) != 0;
    if (bytesChanged) {
      encoder.setVertexBytes(uploadPtr, uploadSize, 3);
      std::memcpy(lastFfpVsUpload_.data(), uploadPtr, uploadSize);
    }
    lastFfpVsWasCompact_ = useCompactFixup;
    hasBoundFfpVs_ = true;
    clean(s, DirectDirtyMask::FfpVs);
  }
  if (flushFfpPs) {
    const auto c = ffpPixelConstants(s);
    std::array<std::byte, (sizeof(c) + 15u) & ~std::size_t{15u}> upload{};
    std::memcpy(upload.data(), &c, sizeof(c));
    const bool bytesChanged =
        !hasBoundFfpPs_ || std::memcmp(upload.data(), lastFfpPsUpload_.data(), upload.size()) != 0;
    if (bytesChanged) {
      encoder.setFragmentBytes(upload.data(), upload.size(), 3);
      lastFfpPsUpload_ = upload;
    }
    hasBoundFfpPs_ = true;
    clean(s, DirectDirtyMask::FfpPs);
  }
  if (lastBoundSamplerLodBias_ &&
      (has(dirty, DirectDirtyMask::Samplers) || !hasBoundLodBias_ || lodBiasBecameActive)) {
    state::SamplerLodBias bias;
    for (unsigned i = 0; i < kMaxTextureStages; ++i) {
      const auto raw = s.samplerStates[i][SAMP_MIPMAP_LOD_BIAS];
      bias.bias[i] = raw == kFourCcGet4 || raw == kFourCcGet1 ? 0.0f : std::bit_cast<float>(raw);
    }
    if (!hasBoundLodBias_ || std::memcmp(&bias, &lastLodBias_, sizeof(bias)) != 0) {
      encoder.setFragmentBytes(&bias, sizeof(bias), 4);
      lastLodBias_ = bias;
      hasBoundLodBias_ = true;
    }
  }
  const u32 sampDirtyMask =
      has(dirty, DirectDirtyMask::Samplers)
          ? ((has(s.encoderDirty, DirectDirtyMask::Samplers) ? 0xfffffu : s.dirtySamplerMask) &
             0xfffffu)
          : 0u;
  const u32 effectiveTexDirtyMask = texDirtyMask | activeSubpassFusedSamplerMask_;
  if (u32 tsMask = effectiveTexDirtyMask | sampDirtyMask; tsMask != 0u) {
    const std::uint32_t sampledMask =
        (effectiveTexDirtyMask && activeWriteTextures_.count != 0 ? resolveSampledTextureMask(s)
                                                                  : 0xffffffffu) &
        ~activeSubpassFusedSamplerMask_;
    std::optional<metal_base::MtlDeviceHandle> samplerDevice;
    std::array<metal_base::MtlTextureRef, kMaxFragmentSamplers> fragTexToBind{};
    std::array<u64, kMaxFragmentSamplers> fragTexGpuIds{};
    std::array<metal_base::MtlTextureRef, kMaxVertexTextureSamplers> vertTexToBind{};
    std::array<u64, kMaxVertexTextureSamplers> vertTexGpuIds{};
    std::array<metal_base::MtlSamplerRef, kMaxFragmentSamplers> fragSampToBind{};
    std::array<u64, kMaxFragmentSamplers> fragSampGpuIds{};
    std::array<metal_base::MtlSamplerRef, kMaxVertexTextureSamplers> vertSampToBind{};
    std::array<u64, kMaxVertexTextureSamplers> vertSampGpuIds{};
    u32 fragTexBindMask = 0u;
    u32 vertTexBindMask = 0u;
    u32 fragSampBindMask = 0u;
    u32 vertSampBindMask = 0u;
    while (tsMask) {
      const unsigned i = std::countr_zero(tsMask);
      tsMask &= tsMask - 1;
      const u32 bit = 1u << i;
      if (effectiveTexDirtyMask & bit) {
        metal_base::MtlTextureRef texture;
        u64 texGpuId = 0u;
        // Skip binding an active render attachment into an unsampled or tile-fused slot so
        // Metal validation sees no attachment/sampled-texture aliasing.
        const bool suppressFusedTileAlias = (activeSubpassFusedSamplerMask_ & bit) != 0u;
        const bool suppressUnusedAlias =
            suppressFusedTileAlias ||
            (!(sampledMask & bit) && activeWriteTextures_.count != 0 &&
             hasActivePassRawHazard(activeWriteTextures_, s.textures[i].value));
        if (suppressUnusedAlias) {
          suppressedAliasTexMask_ |= bit;
        } else {
          suppressedAliasTexMask_ &= ~bit;
        }
        const auto* t = lookedUpTextures[i];
        const bool isWritableAttachment =
            t && (t->desc.usage & (core::UsageRenderTarget | core::UsageDepthStencil)) != 0u;
        if (isWritableAttachment) {
          boundWritableTexMask_ |= bit;
        } else {
          boundWritableTexMask_ &= ~bit;
        }
        if (t && !suppressUnusedAlias) {
          const bool srgbTex = s.samplerStates[i][SAMP_SRGB_TEXTURE] != 0;
          texture = resources::textureForShaderRead(*t, srgbTex);
          texGpuId = resources::textureGpuResourceIdForShaderRead(*t, srgbTex);
          if (texGpuId == 0u && texture.handle) {
            texGpuId = metal_direct::textureGpuResourceId(texture);
          }
          if ((sampledMask & bit) != 0u) {
            const bool isVertStage = i >= kMaxFragmentSamplers;
            const std::uint64_t texOwningId = s.textures[i].value;
            const auto texHazardPlan =
                cbHazardTracker_.planDrawSampledTexture(texOwningId, isVertStage);
            if (texHazardPlan.hasAnySync()) {
              waitMetal4RenderBarrierPlan(activeMetal4RenderEncoder_.get(), texHazardPlan);
            }
            cbHazardTracker_.recordActivePassSampledTexture(texOwningId, isVertStage,
                                                            isWritableAttachment);
            if (isWritableAttachment) {
              const std::uint8_t readAspect =
                  (t->desc.usage & core::UsageDepthStencil) != 0u ? 2u : 1u;
              crossFrameLedger_.noteReadOrLoadIfTracked(texOwningId, readAspect);
            }
            passDeferredTexHazardMask_ &= ~bit;
          } else if (isWritableAttachment) {
            passDeferredTexHazardMask_ |= bit;
          } else {
            passDeferredTexHazardMask_ &= ~bit;
          }
        }
        if (i < kMaxFragmentSamplers) {
          if (bindingShadow_.decideFragTexBind(i, texture.handle)) {
            fragTexToBind[i] = texture;
            fragTexGpuIds[i] = texGpuId;
            fragTexBindMask |= 1u << i;
          }
        } else {
          const unsigned vi = i - kMaxFragmentSamplers;
          if (bindingShadow_.decideVertTexBind(vi, texture.handle)) {
            vertTexToBind[vi] = texture;
            vertTexGpuIds[vi] = texGpuId;
            vertTexBindMask |= 1u << vi;
          }
        }
        s.dirtyTextureMask &= ~bit;
      }
      if (sampDirtyMask & bit) {
        u32 lod = 0;
        if (s.textures[i]) {
          if (cachedTexLodHandles_[i] == s.textures[i])
            lod = cachedTexLods_[i];
          else if (adapter.resolveTextureLod &&
                   adapter.resolveTextureLod(adapter.userdata, s.textures[i], lod)) {
            cachedTexLodHandles_[i] = s.textures[i];
            cachedTexLods_[i] = lod;
          }
        }
        // Skip 14-word sampler key hash + map lookup when dirtySamplerMask was
        // only triggered by a texture bind whose resolved LOD matches the
        // sampler already bound on this slot.
        if (!has(s.encoderDirty, DirectDirtyMask::Samplers) &&
            (s.dirtySamplerStateOnlyMask & bit) == 0u &&
            (cachedBoundSamplerLodValidMask_ & bit) != 0u && cachedBoundSamplerLod_[i] == lod) {
          s.dirtySamplerMask &= ~bit;
          continue;
        }
        const bool depthCompare =
            (i < kMaxFragmentSamplers) && ((boundTexShapes_[i] & 0x10u) != 0u);
        DirectSamplerKey skey{};
        for (u32 j = 1; j < s.samplerStates[i].size(); ++j)
          skey.states[j - 1] = s.samplerStates[i][j];
        skey.lodBits = std::bit_cast<u32>(float(lod));
        skey.depthCompare = depthCompare;
        metal_base::MtlSamplerRef sampler{};
        u64 sampGpuId = 0u;
        if (auto* hit = localSamplerCache_.find(skey)) {
          sampler = metal_base::MtlSamplerRef{hit->state.handle};
          sampGpuId = hit->gpuResourceId;
        } else {
          if (!samplerDevice) samplerDevice.emplace(queue_.device());
          core::FlatStateSet<core::kMaxSamplerStates> samplerStates;
          for (u32 j = 1; j < s.samplerStates[i].size(); ++j)
            samplerStates.entries[samplerStates.count++] = {j, s.samplerStates[i][j]};
          auto builtSampler =
              cache.samplerStateFor(*samplerDevice, samplerStates, float(lod), depthCompare);
          if (!builtSampler) return logDirectWireFailure(activeSeqId_);
          sampler = metal_base::MtlSamplerRef{builtSampler.handle};
          sampGpuId = metal_direct::samplerGpuResourceId(sampler);
          localSamplerCache_.emplace(skey, DirectCachedSampler{
                                               .state = std::move(builtSampler),
                                               .gpuResourceId = sampGpuId,
                                           });
        }
        if (i < kMaxFragmentSamplers) {
          if (bindingShadow_.decideFragSampBind(i, sampler.handle)) {
            fragSampToBind[i] = sampler;
            fragSampGpuIds[i] = sampGpuId;
            fragSampBindMask |= 1u << i;
          }
        } else {
          const unsigned vi = i - kMaxFragmentSamplers;
          if (bindingShadow_.decideVertSampBind(vi, sampler.handle)) {
            vertSampToBind[vi] = sampler;
            vertSampGpuIds[vi] = sampGpuId;
            vertSampBindMask |= 1u << vi;
          }
        }
        cachedBoundSamplerLod_[i] = lod;
        cachedBoundSamplerLodValidMask_ |= bit;
        s.dirtySamplerMask &= ~bit;
        s.dirtySamplerStateOnlyMask &= ~bit;
      }
    }
    if (u32 deferredSampled = passDeferredTexHazardMask_ & sampledMask; deferredSampled != 0u) {
      passDeferredTexHazardMask_ &= ~deferredSampled;
      while (deferredSampled) {
        const unsigned i = std::countr_zero(deferredSampled);
        deferredSampled &= deferredSampled - 1u;
        if (s.textures[i]) {
          const bool isVertStage = i >= kMaxFragmentSamplers;
          const std::uint64_t texOwningId = s.textures[i].value;
          const auto texHazardPlan =
              cbHazardTracker_.planDrawSampledTexture(texOwningId, isVertStage);
          if (texHazardPlan.hasAnySync()) {
            waitMetal4RenderBarrierPlan(activeMetal4RenderEncoder_.get(), texHazardPlan);
          }
          cbHazardTracker_.recordActivePassSampledTexture(texOwningId, isVertStage, true);
          const auto* deferredTex = findCachedTexture(texOwningId);
          const std::uint8_t readAspect =
              (deferredTex && (deferredTex->desc.usage & core::UsageDepthStencil) != 0u) ? 2u : 1u;
          crossFrameLedger_.noteReadOrLoadIfTracked(texOwningId, readAspect);
        }
      }
    }
    const auto flushRanges = [](u32 mask, auto&& emitSingle, auto&& emitRange) {
      while (mask != 0u) {
        const u32 start = static_cast<u32>(std::countr_zero(mask));
        u32 shifted = mask >> start;
        const u32 len = static_cast<u32>(std::countr_one(shifted));
        const u32 runBits = ((1u << len) - 1u) << start;
        mask &= ~runBits;
        if (len == 1u)
          emitSingle(start);
        else
          emitRange(start, len);
      }
    };
    flushRanges(
        fragTexBindMask,
        [&](u32 idx) { encoder.setFragmentTexture(fragTexToBind[idx], idx, fragTexGpuIds[idx]); },
        [&](u32 start, u32 len) {
          encoder.setFragmentTextures(fragTexToBind.data(), fragTexGpuIds.data(), start, len);
        });
    flushRanges(
        vertTexBindMask,
        [&](u32 idx) { encoder.setVertexTexture(vertTexToBind[idx], idx, vertTexGpuIds[idx]); },
        [&](u32 start, u32 len) {
          encoder.setVertexTextures(vertTexToBind.data(), vertTexGpuIds.data(), start, len);
        });
    flushRanges(
        fragSampBindMask,
        [&](u32 idx) {
          encoder.setFragmentSamplerState(fragSampToBind[idx], idx, fragSampGpuIds[idx]);
        },
        [&](u32 start, u32 len) {
          encoder.setFragmentSamplerStates(fragSampToBind.data(), fragSampGpuIds.data(), start,
                                           len);
        });
    flushRanges(
        vertSampBindMask,
        [&](u32 idx) {
          encoder.setVertexSamplerState(vertSampToBind[idx], idx, vertSampGpuIds[idx]);
        },
        [&](u32 start, u32 len) {
          encoder.setVertexSamplerStates(vertSampToBind.data(), vertSampGpuIds.data(), start, len);
        });
    clean(s, dirty & (DirectDirtyMask::Textures | DirectDirtyMask::Samplers));
  }
  const u32 consumedStreams = cachedConsumedStreams_;
  BufferView vertex;
  if (up) {
    if (upVertexBytes.empty() || !draw.stride ||
        (!indexed && count > upVertexBytes.size() / draw.stride))
      return logDirectWireFailure(activeSeqId_);
    metal_base::MtlBufferRef upBuf{};
    u64 upOff = 0;
    std::byte* upPtr = nullptr;
    if (!reserveUpTransient(upVertexBytes.size(), 16, upBuf, upOff, upPtr))
      return logDirectWireFailure(activeSeqId_);
    std::memcpy(upPtr, upVertexBytes.data(), upVertexBytes.size());
    const u64 upGpuAddr = (upBuf.handle == constRing_.buffer.handle && constRing_.gpuAddress != 0u)
                              ? constRing_.gpuAddress
                              : 0u;
    vertex = {upBuf, upOff, upVertexBytes.size(), upGpuAddr, upPtr};
    const auto upAction =
        bindingShadow_.decideStreamBind(0u, vertex.buffer.handle, vertex.offset, stride);
    if (upAction != BufferBindAction::Skip) {
      encoder.setVertexBufferWithStride(vertex.buffer, vertex.offset, stride, 1, vertex.gpuAddress);
    }
    // Transient UP draw overwrote slot 1; mark stream 0 dirty so the next
    // non-UP draw rebinds s.streams[0].
    s.dirtyStreamMask |= 1u;
    s.stateDirty = s.stateDirty | DirectDirtyMask::Streams;
  }
  {
    u32 unboundConsumed = 0u;
    for (u32 m = consumedStreams; m != 0u; m &= m - 1u) {
      const unsigned i = static_cast<unsigned>(std::countr_zero(m));
      if (!(up && i == 0) && !bindingShadow_.boundStreamValid[i]) {
        unboundConsumed |= (1u << i);
      }
    }
    if (unboundConsumed != 0u) {
      s.dirtyStreamMask |= unboundConsumed;
      dirty = dirty | DirectDirtyMask::Streams;
    }
  }
  bool shiftedBaseVertexToStreams = false;
  bool shiftedStartVertexToStreams = false;
  if (hasAnySliceOverride_ && sliceOverrideBloomMask_ != 0u && !inStreamBufferOverrides_.empty()) {
    for (u32 m = consumedStreams; m != 0u; m &= m - 1u) {
      const unsigned i = static_cast<unsigned>(std::countr_zero(m));
      if ((up && i == 0) || !s.streams[i].handle) continue;
      const std::uint64_t bh = s.streams[i].handle.value * 0x9e3779b97f4a7c15ull;
      const std::uint64_t bmask = (1ull << (bh & 63u)) | (1ull << ((bh >> 32u) & 63u));
      if ((sliceOverrideBloomMask_ & bmask) != bmask) continue;
      for (const auto& ov : inStreamBufferOverrides_) {
        if (ov.buffer == s.streams[i].handle && ov.isSliceOverride) {
          s.dirtyStreamMask |= static_cast<std::uint16_t>(1u << i);
          dirty = dirty | DirectDirtyMask::Streams;
          const bool perVertexStepI = (cachedStreamFrequencies_[i] & 0x40000000u) == 0u;
          if (perVertexStepI && s.streams[i].offset < ov.dstOffset) {
            if (indexed && base > 0) shiftedBaseVertexToStreams = true;
            if (!indexed && draw.startVertex > 0) shiftedStartVertexToStreams = true;
          }
          break;
        }
      }
    }
    if (shiftedBaseVertexToStreams || shiftedStartVertexToStreams) {
      s.dirtyStreamMask |= static_cast<std::uint16_t>(consumedStreams);
      dirty = dirty | DirectDirtyMask::Streams;
    }
  }
  if (has(dirty, DirectDirtyMask::Streams) || (s.dirtyStreamMask & consumedStreams) != 0u) {
    const bool allStreamsEncDirty = has(s.encoderDirty, DirectDirtyMask::Streams);
    const u32 bindMask =
        consumedStreams & (allStreamsEncDirty ? consumedStreams : u32(s.dirtyStreamMask));
    for (u32 m = bindMask; m != 0u; m &= m - 1u) {
      const unsigned i = static_cast<unsigned>(std::countr_zero(m));
      if (up && i == 0) continue;
      const u32 stStride = (i == 0u && stride != 0u) ? stride : s.streams[i].stride;
      const bool perVertexStepI = (cachedStreamFrequencies_[i] & 0x40000000u) == 0u;
      const u64 shiftBytes =
          perVertexStepI
              ? (shiftedBaseVertexToStreams
                     ? u64(base) * stStride
                     : (shiftedStartVertexToStreams ? u64(draw.startVertex) * stStride : 0u))
              : 0u;
      const u64 logicalReadOff = s.streams[i].offset + shiftBytes;
      BufferView b;
      if ((preResolvedStreamMask & (1u << i)) != 0u && !shiftedBaseVertexToStreams &&
          !shiftedStartVertexToStreams && preResolvedStreams[i].sliceBaseDstOffset == 0u) {
        b = preResolvedStreams[i];
      } else if (s.streams[i].handle &&
                 (!bufferView(pool, bufHandleCache_, s.streams[i].handle, snapshots,
                              inStreamBufferOverrides_, b, logicalReadOff, 0u) ||
                  (b.sliceBaseDstOffset == 0u && logicalReadOff > b.size))) {
        return logDirectWireFailure(activeSeqId_);
      }
      const unsigned slot = ffp::vertexShaderStreamBufferSlot(i);
      const u64 streamOffset = b.sliceBaseDstOffset != 0u ? b.offset : (b.offset + logicalReadOff);
      const auto streamAction =
          bindingShadow_.decideStreamBind(i, b.buffer.handle, streamOffset, stStride);
      if (streamAction != BufferBindAction::Skip) {
        encoder.setVertexBufferWithStride(b.buffer, streamOffset, stStride, slot, b.gpuAddress);
      }
      s.dirtyStreamMask &= ~(1u << i);
    }
    s.encoderDirty = static_cast<DirectDirtyMask>(static_cast<u32>(s.encoderDirty) &
                                                  ~static_cast<u32>(DirectDirtyMask::Streams));
    if (s.dirtyStreamMask == 0u) {
      s.stateDirty = static_cast<DirectDirtyMask>(static_cast<u32>(s.stateDirty) &
                                                  ~static_cast<u32>(DirectDirtyMask::Streams));
    }
  }
  BufferView indices;
  IndexType type = IndexType::UInt16;
  u64 effectiveStartIndex = u64(draw.startIndex);
  if (indexed) {
    if (up) {
      type = draw.indexFormat == 102 ? IndexType::UInt32 : IndexType::UInt16;
      if (upIndexBytes.empty()) return logDirectWireFailure(activeSeqId_);
      metal_base::MtlBufferRef upIbBuf{};
      u64 upIbOff = 0;
      std::byte* upIbPtr = nullptr;
      if (!reserveUpTransient(upIndexBytes.size(), 16, upIbBuf, upIbOff, upIbPtr))
        return logDirectWireFailure(activeSeqId_);
      std::memcpy(upIbPtr, upIndexBytes.data(), upIndexBytes.size());
      const u64 upIbGpuAddr =
          (upIbBuf.handle == constRing_.buffer.handle && constRing_.gpuAddress != 0u)
              ? constRing_.gpuAddress
              : 0u;
      indices = {upIbBuf, upIbOff, upIndexBytes.size(), upIbGpuAddr, upIbPtr, 0u};
    } else {
      if (!s.indexBuffer) return logDirectWireFailure(activeSeqId_);
      bool ibHasSliceOverride = false;
      if (hasAnySliceOverride_ && sliceOverrideBloomMask_ != 0u) {
        const std::uint64_t ibh = s.indexBuffer.value * 0x9e3779b97f4a7c15ull;
        const std::uint64_t ibMask = (1ull << (ibh & 63u)) | (1ull << ((ibh >> 32u) & 63u));
        if ((sliceOverrideBloomMask_ & ibMask) == ibMask) {
          for (const auto& ov : inStreamBufferOverrides_) {
            if (ov.buffer == s.indexBuffer && ov.isSliceOverride) {
              ibHasSliceOverride = true;
              break;
            }
          }
        }
      }
      if (!cachedIbViewValid_ || s.indexBuffer != cachedIbHandle_ ||
          has(dirty, DirectDirtyMask::IndexBuffer) || ibHasSliceOverride) {
        if (s.indexBuffer != cachedIbHandle_) {
          if (!adapter.resolveIndexType ||
              !adapter.resolveIndexType(adapter.userdata, s.indexBuffer, cachedIbType_))
            return logDirectWireFailure(activeSeqId_);
          cachedIbHandle_ = s.indexBuffer;
        }
        const u64 probeWidth = cachedIbType_ == IndexType::UInt32 ? 4u : 2u;
        const u64 probeStartByte = u64(draw.startIndex) * probeWidth;
        const u64 probeByteCount = count * probeWidth;
        if (!bufferView(pool, bufHandleCache_, s.indexBuffer, snapshots, inStreamBufferOverrides_,
                        indices, probeStartByte, probeByteCount))
          return logDirectWireFailure(activeSeqId_);
        if (indices.sliceBaseDstOffset != 0u) {
          effectiveStartIndex = 0u;
          cachedIbViewValid_ = false;
        } else {
          cachedIbBuffer_ = metal_base::MtlBufferRef{indices.buffer.handle};
          cachedIbOffset_ = indices.offset;
          cachedIbSize_ = indices.size;
          cachedIbGpuAddr_ = indices.gpuAddress;
          cachedIbContents_ = indices.contents;
          cachedIbViewValid_ = true;
        }
      } else {
        indices = {metal_base::MtlBufferRef{cachedIbBuffer_.handle},
                   cachedIbOffset_,
                   cachedIbSize_,
                   cachedIbGpuAddr_,
                   cachedIbContents_,
                   0u};
      }
      type = cachedIbType_;
    }
    const u64 width = type == IndexType::UInt32 ? 4 : 2;
    if (effectiveStartIndex * width > indices.size ||
        count * width > indices.size - effectiveStartIndex * width)
      return logDirectWireFailure(activeSeqId_);
  }
  if (has(dirty, DirectDirtyMask::VsConstB)) {
    const auto& r = s.constDirtyRanges[2];
    if (r.minDirtyReg > r.maxDirtyReg || r.maxDirtyReg > 16u)
      return logDirectWireFailure(activeSeqId_);
    s.constDirtyRanges[2].clear();
    cachedVsBoolMask_ = state::packBoolConstantMask(s.vsConstB);
    cachedVsBoolValid_ = true;
    clean(s, DirectDirtyMask::VsConstB);
  } else if (!cachedVsBoolValid_) {
    cachedVsBoolMask_ = state::packBoolConstantMask(s.vsConstB);
    cachedVsBoolValid_ = true;
  }
  if (has(dirty, DirectDirtyMask::PsConstB)) {
    const auto& r = s.constDirtyRanges[5];
    if (r.minDirtyReg > r.maxDirtyReg || r.maxDirtyReg > 16u)
      return logDirectWireFailure(activeSeqId_);
    s.constDirtyRanges[5].clear();
    cachedPsBoolMask_ = state::packBoolConstantMask(s.psConstB);
    cachedPsBoolValid_ = true;
    clean(s, DirectDirtyMask::PsConstB);
  } else if (!cachedPsBoolValid_) {
    cachedPsBoolMask_ = state::packBoolConstantMask(s.psConstB);
    cachedPsBoolValid_ = true;
  }
  if (has(dirty, DirectDirtyMask::DrawVolatile)) {
    const bool vsNeedsDrawVolatile =
        !s.vertexShader || !useStageIn || cachedVsUsage_.constants.boolCount > 0u ||
        cachedVsUsage_.constants.indexedBool || cachedVsUsage_.constants.unknown;
    if (vsNeedsDrawVolatile && !(useStageIn && hasBoundVolatile_ && lastDrawVolatileWasStageIn_ &&
                                 cachedVsBoolMask_ == lastDrawVolatile_.vsBoolMask)) {
      static constexpr std::array<u32, kMaxStreams> kZeroStreamFreqs{};
      const auto rawBase = (shiftedBaseVertexToStreams || shiftedStartVertexToStreams) ? 0 : base;
      const auto vol = useStageIn
                           ? state::buildDrawVolatile(0, 0, 0, kZeroStreamFreqs, cachedVsBoolMask_)
                           : state::buildDrawVolatile(rawBase, 0, stride, cachedStreamFrequencies_,
                                                      cachedVsBoolMask_);
      if (!hasBoundVolatile_ || std::memcmp(&vol, &lastDrawVolatile_, sizeof(vol)) != 0) {
        encoder.setVertexBytes(&vol, sizeof(vol), 5);
        lastDrawVolatile_ = vol;
      }
      lastDrawVolatileWasStageIn_ = useStageIn;
    }
    if (!hasBoundVolatile_ || has(dirty, DirectDirtyMask::Pipeline | DirectDirtyMask::PsConstB)) {
      const auto fs = state::makeFsVolatile(
          s.renderStates[RS_ALPHA_TEST_ENABLE], s.renderStates[RS_ALPHA_FUNC],
          s.renderStates[RS_ALPHA_REF],
          activeSampleCount() > 1 ? s.renderStates[RS_MULTISAMPLE_MASK] : 0xffffffffu,
          cachedPsBoolMask_);
      if (!hasBoundVolatile_ || std::memcmp(&fs, &lastFsVolatile_, sizeof(fs)) != 0) {
        encoder.setFragmentBytes(&fs, sizeof(fs), 5);
        lastFsVolatile_ = fs;
      }
    }
    hasBoundVolatile_ = true;
    clean(s, DirectDirtyMask::DrawVolatile);
  }
  const u32 instances = cachedInstances_;
  const std::int32_t hwBaseVertex = useStageIn ? (shiftedBaseVertexToStreams ? 0 : base) : 0;
  const u32 hwVertexStart =
      useStageIn ? (shiftedStartVertexToStreams ? 0u : static_cast<u32>(draw.startVertex)) : 0u;
  if (draw.primitiveType == 6) {
    if (!indexed && draw.primitiveCount <= kStaticFanMaxU16Prims &&
        ensureStaticFanIndexBuffer(draw.primitiveCount)) {
      encoder.drawIndexedPrimitives(
          metal_base::PrimitiveType::Triangle, metal_base::IndexType::UInt16,
          u64(draw.primitiveCount) * 3u, metal_base::MtlBufferRef{staticFanIndexBuffer_.handle}, 0,
          instances, hwBaseVertex, 0, staticFanIndexGpuAddr_, staticFanIndexBytes_);
    } else {
      if (indexed && !indices.contents) return logDirectWireFailure(activeSeqId_);
      const u64 triangleIndices = u64(draw.primitiveCount) * 3;
      const bool useU16 = indexed && type == IndexType::UInt16;
      const std::size_t indexSize = useU16 ? sizeof(std::uint16_t) : sizeof(std::uint32_t);
      if (triangleIndices > std::numeric_limits<std::size_t>::max() / indexSize)
        return logDirectWireFailure(activeSeqId_);
      metal_base::MtlBufferRef fanBuf{};
      u64 fanOff = 0;
      std::byte* dst = nullptr;
      if (!reserveUpTransient(triangleIndices * indexSize, 16, fanBuf, fanOff, dst))
        return logDirectWireFailure(activeSeqId_);
      auto sourceIndex = [&](u32 i) {
        u32 value = i;
        if (indexed) {
          const auto width = type == IndexType::UInt32 ? 4u : 2u;
          value = 0;
          const bool contentsPreOffset = up || indices.sliceBaseDstOffset != 0u;
          std::memcpy(&value,
                      indices.contents + (contentsPreOffset ? 0 : indices.offset) +
                          (effectiveStartIndex + i) * width,
                      width);
        }
        return value;
      };
      if (useU16) {
        for (u32 i = 0; i < draw.primitiveCount; ++i) {
          const std::uint16_t tri[]{static_cast<std::uint16_t>(sourceIndex(0)),
                                    static_cast<std::uint16_t>(sourceIndex(i + 1)),
                                    static_cast<std::uint16_t>(sourceIndex(i + 2))};
          std::memcpy(dst + u64(i) * sizeof(tri), tri, sizeof(tri));
        }
        encoder.drawIndexedPrimitives(metal_base::PrimitiveType::Triangle,
                                      metal_base::IndexType::UInt16, triangleIndices, fanBuf,
                                      fanOff, instances, hwBaseVertex, 0);
      } else {
        for (u32 i = 0; i < draw.primitiveCount; ++i) {
          const u32 tri[]{sourceIndex(0), sourceIndex(i + 1), sourceIndex(i + 2)};
          std::memcpy(dst + u64(i) * sizeof(tri), tri, sizeof(tri));
        }
        encoder.drawIndexedPrimitives(metal_base::PrimitiveType::Triangle,
                                      metal_base::IndexType::UInt32, triangleIndices, fanBuf,
                                      fanOff, instances, hwBaseVertex, 0);
      }
    }
  } else if (indexed) {
    encoder.drawIndexedPrimitives(
        convert::toPrimitiveType(topology), convert::toIndexType(type), count, indices.buffer,
        indices.offset + effectiveStartIndex * (type == IndexType::UInt32 ? 4 : 2), instances,
        hwBaseVertex, 0, indices.gpuAddress, indices.offset + indices.size);
  } else {
    encoder.drawPrimitives(convert::toPrimitiveType(topology), hwVertexStart,
                           static_cast<u32>(count), instances);
  }
  if (countersEnabled_)
    perf::countDrawCall(draw.primitiveType, draw.primitiveCount, count, indexed,
                        draw.primitiveType == 6, upVertexBytes.size(), upIndexBytes.size());
  clean(s, dirty & (DirectDirtyMask::IndexBuffer | DirectDirtyMask::RenderTargets));
  if (up) {
    s.dirtyStreamMask |= 1;
    s.encoderDirty = s.encoderDirty | DirectDirtyMask::Streams;
    if (indexed) s.encoderDirty = s.encoderDirty | DirectDirtyMask::IndexBuffer;
  }
  return true;
}

}  // namespace dxmt9::direct_wire
