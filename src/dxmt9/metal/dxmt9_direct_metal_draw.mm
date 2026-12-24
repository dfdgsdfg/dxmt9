// @formal-binding: domain=pass_lowering lean=Dxmt9Semantics.TbdrPassKernelSemantics tla=formal/tla/direct_wire/TbdrDeferredHazardAndAlias.tla
#import <Metal/Metal.h>
#import <objc/runtime.h>

#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_direct_metal_draw_internal.hpp"
#include "generated/dxmt9_tbdr_pass_tables.generated.hpp"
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
#include "shader/dxmt9_shader_varying_linkage.hpp"
#include "shader/dxmt9_vs_const_banks.hpp"
#include "d3d9_uma_const_ring.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace dxmt9::direct_wire {
// Native oracle seam: keep the production diagnostics interfaces unchanged.
__attribute__((visibility("default"))) std::array<std::uint64_t, 2>
directWireUniformUploadBytesForTest() noexcept {
  return perf::readUniformUploadBytes();
}
__attribute__((visibility("default"))) std::array<std::uint64_t, 3>
directWireRenderPassAndGpuStatsForTest() noexcept {
  return perf::readRenderPassAndGpuStats();
}
__attribute__((visibility("default"))) std::array<std::uint64_t, 6>
directWireCommandStreamStatsForTest() noexcept {
  return perf::readCommandStreamStats();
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

  using ImpCache = MetalDirectBackendOps::DirectMetal4ImpCache;

  void resolveEnc(id enc) noexcept {
    if (!enc || enc == imps->lastEnc) return;
    imps->lastEnc = enc;
    Class c = object_getClass(enc);
    if (c == static_cast<Class>(imps->encCls)) return;
    imps->encCls = c;
    SEL sPso = @selector(setRenderPipelineState:);
    SEL sDss = @selector(setDepthStencilState:);
    SEL sSref = @selector(setStencilReferenceValue:);
    SEL sCull = @selector(setCullMode:);
    SEL sVp = @selector(setViewport:);
    SEL sSc = @selector(setScissorRect:);
    SEL sDi = @selector(drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferLength:
                        instanceCount:baseVertex:baseInstance:);
    SEL sDp = @selector(drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:);
    imps->selSetPso = sPso;
    imps->selSetDss = sDss;
    imps->selSetStencilRef = sSref;
    imps->selSetCull = sCull;
    imps->selSetViewport = sVp;
    imps->selSetScissor = sSc;
    imps->selDrawIndexed = sDi;
    imps->selDrawPrim = sDp;
    imps->impSetPso = reinterpret_cast<void*>([enc methodForSelector:sPso]);
    imps->impSetDss = reinterpret_cast<void*>([enc methodForSelector:sDss]);
    imps->impSetStencilRef = reinterpret_cast<void*>([enc methodForSelector:sSref]);
    imps->impSetCull = reinterpret_cast<void*>([enc methodForSelector:sCull]);
    imps->impSetViewport = reinterpret_cast<void*>([enc methodForSelector:sVp]);
    imps->impSetScissor = reinterpret_cast<void*>([enc methodForSelector:sSc]);
    imps->impDrawIndexed = reinterpret_cast<void*>([enc methodForSelector:sDi]);
    imps->impDrawPrim = reinterpret_cast<void*>([enc methodForSelector:sDp]);
  }

  void resolveTbl(id tbl) noexcept {
    if (!tbl || tbl == imps->lastTbl) return;
    imps->lastTbl = tbl;
    Class c = object_getClass(tbl);
    if (c == static_cast<Class>(imps->tblCls)) return;
    imps->tblCls = c;
    SEL sAddr = @selector(setAddress:atIndex:);
    SEL sStride = @selector(setAddress:attributeStride:atIndex:);
    SEL sTex = @selector(setTexture:atIndex:);
    SEL sSamp = @selector(setSamplerState:atIndex:);
    imps->selSetAddr = sAddr;
    imps->selSetAddrStride = sStride;
    imps->selSetTex = sTex;
    imps->selSetSamp = sSamp;
    imps->impSetAddr = reinterpret_cast<void*>([tbl methodForSelector:sAddr]);
    imps->impSetAddrStride = reinterpret_cast<void*>([tbl methodForSelector:sStride]);
    imps->impSetTex = reinterpret_cast<void*>([tbl methodForSelector:sTex]);
    imps->impSetSamp = reinterpret_cast<void*>([tbl methodForSelector:sSamp]);
  }

  void* mtl4 = nullptr;
  void* vsTable = nullptr;
  void* fsTable = nullptr;
  std::uint64_t (*uploadBytes)(void* ctx, const void* ptr, std::size_t len) = nullptr;
  void* uploadCtx = nullptr;
  ImpCache* imps = nullptr;

  DirectRenderEncoder(void* rawEnc4, void* rawVsTable, void* rawFsTable,
                      std::uint64_t (*uploadFn)(void*, const void*, std::size_t), void* ctx,
                      ImpCache& impCache) noexcept
      : mtl4(rawEnc4),
        vsTable(rawVsTable),
        fsTable(rawFsTable),
        uploadBytes(uploadFn),
        uploadCtx(ctx),
        imps(&impCache) {
    resolveTbl(metal_direct::objcCast<id>(vsTable));
    resolveEnc(metal_direct::objcCast<id>(mtl4));
  }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunguarded-availability-new"
  void setRenderPipelineState(metal_base::MtlRenderPipelineRef pso) {
    id obj = metal_direct::objcCast<id>(pso.handle);
    reinterpret_cast<SetPsoImp>(imps->impSetPso)(metal_direct::objcCast<id>(mtl4),
                                                 static_cast<SEL>(imps->selSetPso), obj);
  }

  void setDepthStencilStateOnly(metal_base::MtlDepthStencilRef dss) {
    id obj = metal_direct::objcCast<id>(dss.handle);
    reinterpret_cast<SetDssImp>(imps->impSetDss)(metal_direct::objcCast<id>(mtl4),
                                                 static_cast<SEL>(imps->selSetDss), obj);
  }

  void setDepthStencilState(metal_base::MtlDepthStencilRef dss, std::uint8_t stencilRef) {
    id obj = metal_direct::objcCast<id>(dss.handle);
    id enc = metal_direct::objcCast<id>(mtl4);
    reinterpret_cast<SetDssImp>(imps->impSetDss)(enc, static_cast<SEL>(imps->selSetDss), obj);
    reinterpret_cast<SetStencilRefImp>(imps->impSetStencilRef)(
        enc, static_cast<SEL>(imps->selSetStencilRef), stencilRef);
  }

  void setStencilReferenceValue(std::uint8_t stencilRef) {
    reinterpret_cast<SetStencilRefImp>(imps->impSetStencilRef)(
        metal_direct::objcCast<id>(mtl4), static_cast<SEL>(imps->selSetStencilRef), stencilRef);
  }

  void setBlendColorAndStencilRef(float r, float g, float b, float a, std::uint8_t stencilRef) {
    id<MTL4RenderCommandEncoder> enc4 = metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(mtl4);
    [enc4 setBlendColorRed:r green:g blue:b alpha:a];
    reinterpret_cast<SetStencilRefImp>(imps->impSetStencilRef)(
        metal_direct::objcCast<id>(mtl4), static_cast<SEL>(imps->selSetStencilRef), stencilRef);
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
      reinterpret_cast<SetCullImp>(imps->impSetCull)(metal_direct::objcCast<id>(mtl4),
                                                     static_cast<SEL>(imps->selSetCull),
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
    reinterpret_cast<SetViewportImp>(imps->impSetViewport)(
        metal_direct::objcCast<id>(mtl4), static_cast<SEL>(imps->selSetViewport), mv);
  }

  void setScissorRect(const metal_base::ScissorRect& sr) {
    const MTLScissorRect msr{static_cast<NSUInteger>(sr.x), static_cast<NSUInteger>(sr.y),
                             static_cast<NSUInteger>(sr.width), static_cast<NSUInteger>(sr.height)};
    reinterpret_cast<SetScissorImp>(imps->impSetScissor)(
        metal_direct::objcCast<id>(mtl4), static_cast<SEL>(imps->selSetScissor), msr);
  }

  void setVertexBufferAddress(u64 gpuAddr, u32 idx) {
    id tbl = metal_direct::objcCast<id>(vsTable);
    reinterpret_cast<SetAddrImp>(imps->impSetAddr)(tbl, static_cast<SEL>(imps->selSetAddr), gpuAddr,
                                                   idx);
  }

  void setFragmentBufferAddress(u64 gpuAddr, u32 idx) {
    id tbl = metal_direct::objcCast<id>(fsTable);
    reinterpret_cast<SetAddrImp>(imps->impSetAddr)(tbl, static_cast<SEL>(imps->selSetAddr), gpuAddr,
                                                   idx);
  }

  void setVertexBuffer(metal_base::MtlBufferRef buf, u64 off, u32 idx, u64 cachedGpuAddr = 0u) {
    const std::uint64_t addr =
        cachedGpuAddr
            ? (cachedGpuAddr + off)
            : (buf.handle
                   ? static_cast<std::uint64_t>([metal_direct::mtlBuffer(buf) gpuAddress]) + off
                   : 0u);
    reinterpret_cast<SetAddrImp>(imps->impSetAddr)(metal_direct::objcCast<id>(vsTable),
                                                   static_cast<SEL>(imps->selSetAddr), addr, idx);
  }

  void setVertexBufferWithStride(metal_base::MtlBufferRef buf, u64 off, u32 stride, u32 idx,
                                 u64 cachedGpuAddr = 0u) {
    const std::uint64_t addr =
        cachedGpuAddr
            ? (cachedGpuAddr + off)
            : (buf.handle
                   ? static_cast<std::uint64_t>([metal_direct::mtlBuffer(buf) gpuAddress]) + off
                   : 0u);
    reinterpret_cast<SetAddrStrideImp>(imps->impSetAddrStride)(
        metal_direct::objcCast<id>(vsTable), static_cast<SEL>(imps->selSetAddrStride), addr,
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
    reinterpret_cast<SetAddrImp>(imps->impSetAddr)(metal_direct::objcCast<id>(fsTable),
                                                   static_cast<SEL>(imps->selSetAddr), addr, idx);
  }

  void setFragmentBufferOffset(metal_base::MtlBufferRef buf, u64 off, u32 idx,
                               u64 cachedGpuAddr = 0u) {
    setFragmentBuffer(buf, off, idx, cachedGpuAddr);
  }

  void setVertexBytes(const void* ptr, std::size_t len, u32 idx) {
    const std::uint64_t addr = uploadBytes ? uploadBytes(uploadCtx, ptr, len) : 0u;
    reinterpret_cast<SetAddrImp>(imps->impSetAddr)(metal_direct::objcCast<id>(vsTable),
                                                   static_cast<SEL>(imps->selSetAddr), addr, idx);
  }

  void setFragmentBytes(const void* ptr, std::size_t len, u32 idx) {
    const std::uint64_t addr = uploadBytes ? uploadBytes(uploadCtx, ptr, len) : 0u;
    reinterpret_cast<SetAddrImp>(imps->impSetAddr)(metal_direct::objcCast<id>(fsTable),
                                                   static_cast<SEL>(imps->selSetAddr), addr, idx);
  }

  void setFragmentTexture(metal_base::MtlTextureRef tex, u32 idx, u64 cachedGpuId = 0u) {
    const MTLResourceID rid =
        cachedGpuId
            ? MTLResourceID{cachedGpuId}
            : (tex.handle ? [metal_direct::mtlTexture(tex) gpuResourceID] : MTLResourceID{0});
    reinterpret_cast<SetResIdImp>(imps->impSetTex)(metal_direct::objcCast<id>(fsTable),
                                                   static_cast<SEL>(imps->selSetTex), rid, idx);
  }

  void setFragmentTextures(const metal_base::MtlTextureRef* texs, const u64* cachedGpuIds,
                           u32 start, u32 count) {
    id tbl = metal_direct::objcCast<id>(fsTable);
    const auto fn = reinterpret_cast<SetResIdImp>(imps->impSetTex);
    const SEL sel = static_cast<SEL>(imps->selSetTex);
    for (u32 i = 0; i < count; ++i) {
      const u64 cid = cachedGpuIds ? cachedGpuIds[start + i] : 0u;
      const auto h = texs[start + i].handle;
      const MTLResourceID rid =
          cid ? MTLResourceID{cid}
              : (h ? [metal_direct::mtlTexture(metal_base::MtlTextureRef{h}) gpuResourceID]
                   : MTLResourceID{0});
      fn(tbl, sel, rid, start + i);
    }
  }

  void setVertexTexture(metal_base::MtlTextureRef tex, u32 idx, u64 cachedGpuId = 0u) {
    const MTLResourceID rid =
        cachedGpuId
            ? MTLResourceID{cachedGpuId}
            : (tex.handle ? [metal_direct::mtlTexture(tex) gpuResourceID] : MTLResourceID{0});
    reinterpret_cast<SetResIdImp>(imps->impSetTex)(metal_direct::objcCast<id>(vsTable),
                                                   static_cast<SEL>(imps->selSetTex), rid, idx);
  }

  void setVertexTextures(const metal_base::MtlTextureRef* texs, const u64* cachedGpuIds, u32 start,
                         u32 count) {
    id tbl = metal_direct::objcCast<id>(vsTable);
    const auto fn = reinterpret_cast<SetResIdImp>(imps->impSetTex);
    const SEL sel = static_cast<SEL>(imps->selSetTex);
    for (u32 i = 0; i < count; ++i) {
      const u64 cid = cachedGpuIds ? cachedGpuIds[start + i] : 0u;
      const auto h = texs[start + i].handle;
      const MTLResourceID rid =
          cid ? MTLResourceID{cid}
              : (h ? [metal_direct::mtlTexture(metal_base::MtlTextureRef{h}) gpuResourceID]
                   : MTLResourceID{0});
      fn(tbl, sel, rid, start + i);
    }
  }

  void setFragmentSamplerState(metal_base::MtlSamplerRef samp, u32 idx, u64 cachedGpuId = 0u) {
    const MTLResourceID rid =
        cachedGpuId
            ? MTLResourceID{cachedGpuId}
            : (samp.handle ? [metal_direct::mtlSampler(samp) gpuResourceID] : MTLResourceID{0});
    reinterpret_cast<SetResIdImp>(imps->impSetSamp)(metal_direct::objcCast<id>(fsTable),
                                                    static_cast<SEL>(imps->selSetSamp), rid, idx);
  }

  void setFragmentSamplerStates(const metal_base::MtlSamplerRef* samps, const u64* cachedGpuIds,
                                u32 start, u32 count) {
    id tbl = metal_direct::objcCast<id>(fsTable);
    const auto fn = reinterpret_cast<SetResIdImp>(imps->impSetSamp);
    const SEL sel = static_cast<SEL>(imps->selSetSamp);
    for (u32 i = 0; i < count; ++i) {
      const u64 cid = cachedGpuIds ? cachedGpuIds[start + i] : 0u;
      const auto h = samps[start + i].handle;
      const MTLResourceID rid =
          cid ? MTLResourceID{cid}
              : (h ? [metal_direct::mtlSampler(metal_base::MtlSamplerRef{h}) gpuResourceID]
                   : MTLResourceID{0});
      fn(tbl, sel, rid, start + i);
    }
  }

  void setVertexSamplerState(metal_base::MtlSamplerRef samp, u32 idx, u64 cachedGpuId = 0u) {
    const MTLResourceID rid =
        cachedGpuId
            ? MTLResourceID{cachedGpuId}
            : (samp.handle ? [metal_direct::mtlSampler(samp) gpuResourceID] : MTLResourceID{0});
    reinterpret_cast<SetResIdImp>(imps->impSetSamp)(metal_direct::objcCast<id>(vsTable),
                                                    static_cast<SEL>(imps->selSetSamp), rid, idx);
  }

  void setVertexSamplerStates(const metal_base::MtlSamplerRef* samps, const u64* cachedGpuIds,
                              u32 start, u32 count) {
    id tbl = metal_direct::objcCast<id>(vsTable);
    const auto fn = reinterpret_cast<SetResIdImp>(imps->impSetSamp);
    const SEL sel = static_cast<SEL>(imps->selSetSamp);
    for (u32 i = 0; i < count; ++i) {
      const u64 cid = cachedGpuIds ? cachedGpuIds[start + i] : 0u;
      const auto h = samps[start + i].handle;
      const MTLResourceID rid =
          cid ? MTLResourceID{cid}
              : (h ? [metal_direct::mtlSampler(metal_base::MtlSamplerRef{h}) gpuResourceID]
                   : MTLResourceID{0});
      fn(tbl, sel, rid, start + i);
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
    reinterpret_cast<DrawIndexedImp>(imps->impDrawIndexed)(
        metal_direct::objcCast<id>(mtl4), static_cast<SEL>(imps->selDrawIndexed),
        static_cast<MTLPrimitiveType>(prim), static_cast<NSUInteger>(count),
        static_cast<MTLIndexType>(idxType), ibAddr, static_cast<NSUInteger>(availLen),
        static_cast<NSUInteger>(instances), static_cast<NSInteger>(baseVertex),
        static_cast<NSUInteger>(baseInstance));
  }

  void drawPrimitives(metal_base::PrimitiveType prim, u32 vertexStart, u32 count, u32 instances) {
    reinterpret_cast<DrawPrimImp>(imps->impDrawPrim)(
        metal_direct::objcCast<id>(mtl4), static_cast<SEL>(imps->selDrawPrim),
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
static_assert(std::is_trivially_copyable_v<BufferView> &&
              std::is_trivially_destructible_v<BufferView>);
struct UninitBufferView {
  union {
    std::byte uninit;
    BufferView view;
  };
  UninitBufferView() noexcept {}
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
      const bool fitsSlice =
          hintByteOffset >= ov.dstOffset &&
          (hintByteSize == 0u ? (hintByteOffset - ov.dstOffset < ov.size)
                              : (hintByteOffset - ov.dstOffset <= ov.size &&
                                 hintByteSize <= ov.size - (hintByteOffset - ov.dstOffset)));
      if (fitsSlice) {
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
      if (hintByteSize != 0u && ov.dstOffset <= std::numeric_limits<u64>::max() - ov.size &&
          hintByteOffset <= std::numeric_limits<u64>::max() - hintByteSize &&
          hintByteOffset < ov.dstOffset + ov.size && ov.dstOffset < hintByteOffset + hintByteSize) {
        return false;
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

}  // namespace

using namespace core;
using draw_detail::argb;
using draw_detail::clearFloatMaskPrefix;
using draw_detail::color;
using draw_detail::ffpPixelConstants;
using draw_detail::ffpVertexConstants;
using draw_detail::inverse;
using draw_detail::maskNonZero;
using draw_detail::masksIntersect;
using draw_detail::matrix;
using draw_detail::mix;
using draw_detail::pixelKey;
using draw_detail::product;
using draw_detail::progVsFixupConstants;
using draw_detail::Rows;
using draw_detail::rows;
using draw_detail::setFloatMaskPrefix;
using draw_detail::vertexCount;
using draw_detail::vertexKey;

void MetalDirectBackendOps::recordTracedDraw(
    const DirectEncodeState& s, u32 recordType, const D9CCommandChunkWireDrawHeader& drawHeader,
    std::span<const DirectWireBufferSnapshot> bufferSnapshots,
    const DirectUpData& upData) noexcept {
  if (!loweringTrace_) return;
  std::array<std::uint64_t, 4> rtOwningIds{};
  for (std::size_t i = 0u; i < 4u; ++i) {
    rtOwningIds[i] = s.renderTargets[i] ? resolveOwningTextureId(s.renderTargets[i]) : 0u;
  }
  const std::uint8_t dsMask = s.depthStencil ? resolveSurfaceSupportedAspectMask(s.depthStencil)
                                             : 0u;
  const std::uint8_t attachedDsMask = static_cast<std::uint8_t>(
      (activeTraceDsHasDepth_ ? 2u : 0u) | (activeTraceDsHasStencil_ ? 4u : 0u));
  auto access = computeTracedDrawAccess(s, static_cast<std::uint8_t>(dsMask & attachedDsMask),
                                        rtOwningIds);
  const std::uint8_t overwriteMask = computeFullscreenOpaqueOverwriteMask(
      s, recordType, drawHeader, bufferSnapshots, upData.vertex, upData.index, nullptr);
  std::vector<TbdrSubSampleRef> extSampled;
  const std::uint32_t boundSampMask =
      s.nonNullTextureMask &
      generated::tbdrActiveDrawSampledMask(resolveSampledTextureMask(s), 0u,
                                           lastBoundFragmentlessDepthOnly_);
  const std::uint32_t extSampMask = activeFusedSubpassActive_
                                        ? (boundSampMask & ~activeSubpassFusedSamplerMask_)
                                        : boundSampMask;
  std::uint32_t sampMask = extSampMask;
  while (sampMask != 0u) {
    const unsigned slot = static_cast<unsigned>(std::countr_zero(sampMask));
    sampMask &= sampMask - 1u;
    const core::Handle tex = s.textures[slot];
    if (!tex) continue;
    const std::uint64_t tid = resolveSampledTextureOwningId(tex);
    if (tid != 0u) {
      extSampled.push_back({tid, resolveSampledTextureAspect(tex), 0u});
    }
  }
  std::vector<std::uint64_t> tileReads;
  std::vector<std::pair<std::uint8_t, std::uint8_t>> shaderTileInputs;
  if (activeFusedSubpassActive_) {
    for (std::uint8_t r = 0u; r < activeTraceSubpassTileReadCount_; ++r) {
      if (activeTraceSubpassTileReadIds_[r] != 0u) {
        tileReads.push_back(activeTraceSubpassTileReadIds_[r]);
      }
    }
    for (std::size_t r = 0u; r < kMaxTileReadsPerSubpass; ++r) {
      if (activeBoundPsoTileSamplers_[r] < core::kMaxFragmentSamplers &&
          activeBoundPsoTileLogicalSlots_[r] < 8u) {
        shaderTileInputs.emplace_back(activeBoundPsoTileSamplers_[r],
                                      activeBoundPsoTileLogicalSlots_[r]);
      }
    }
  }
  if (crossCertifyCapture_ != nullptr && s.pixelShader && cachedPsRef_ &&
      cachedPsRef_->isBytecode() && cachedPsUsage_ && lastBoundCrossShaderCtxValid_) {
    RuntimeCrossDrawCapture cap{};
    cap.opId = activeTraceOpId_;
    cap.psRef = *cachedPsRef_;
    cap.sourceCtx = lastBoundCrossShaderCtx_;
    cap.fastMath = lastBoundCrossFastMath_;
    cap.usageClaim.isVs = false;
    cap.usageClaim.samplerMask = cachedPsUsage_->samplerMask;
    cap.usageClaim.psUsesDiscard =
        cachedPsUsage_->psUsesDiscard || lastBoundCrossShaderCtx_.alphaTestActive;
    cap.usageClaim.psWritesDepth = cachedPsUsage_->psWritesDepth;
    cap.usageClaim.psWrittenColorMask = cachedPsUsage_->psWrittenColorMask;
    cap.usageClaim.fragmentlessDepthOnly = lastBoundCrossShaderCtx_.fragmentlessDepthOnly;
    cap.usageClaim.fusedTilePairs = shaderTileInputs;
    cap.tbdrCtx.colorWriteMask = access.colorWriteMask;
    cap.tbdrCtx.fullOverColorMask = static_cast<std::uint8_t>(overwriteMask & 0x0fu);
    cap.tbdrCtx.fullOverDepth = (overwriteMask & 0x10u) != 0u;
    cap.tbdrCtx.physColorCount = activeTracePhysColorCount_;
    cap.tbdrCtx.logToPhys = activeTraceLogToPhys_;
    cap.tbdrCtx.boundSampledTexMask = boundSampMask;
    cap.tbdrCtx.extSampledMask = extSampMask;
    cap.tbdrCtx.hasDepthOrStencil = activeTraceDsHasDepth_ || activeTraceDsHasStencil_;
    cap.tbdrCtx.tileReadPhys = activeTraceTileReadPhys_;
    crossCertifyCapture_->draws.push_back(std::move(cap));
  }
  loweringTrace_->recordDraw(activeTraceOpId_, access,
                             static_cast<std::uint8_t>(overwriteMask & 0x0fu),
                             (overwriteMask & 0x10u) != 0u, false, std::move(extSampled),
                             std::move(tileReads), hasActiveOcclusionQuery(),
                             std::move(shaderTileInputs), true);
}

IndexedRepeatResult MetalDirectBackendOps::tryRepeatIndexed(
    const DirectEncodeState& s, const D9CCommandChunkWireDrawHeader& draw) {
  // The previous draw fully resolved the current pass and chunk snapshots.
  // Unused streams and an unused fixed-function PS may remain dirty. Neither
  // can become visible without a sparse delta or an intervening command.
  if (countersEnabled_) ++drawCounters_.repeatCandidates;
  const auto dirty = effectiveDrawDirtyMask(s.stateDirty, s.encoderDirty);
  constexpr auto allowed = DirectDirtyMask::Streams | DirectDirtyMask::FfpPs;
  if (failed_ || !renderPassOpen_ || !activeMetal4RenderEncoder_ || !cachedStageInValid_ ||
      s.viewport.width == 0u || s.viewport.height == 0u || !cachedStageInUse_ ||
      !cachedStageInIndexed_ || cachedStageInUp_ || cachedStageInBaseVertexNeg_ ||
      draw.baseVertex < 0 || !hasBoundVsVolatile_ ||
      (!lastBoundFragmentlessDepthOnly_ && !hasBoundFsVolatile_) || !cachedStreamFreqValid_ ||
      s.streamFreqDirty ||
      !cachedIbViewValid_ || !s.indexBuffer || cachedIbHandle_ != s.indexBuffer ||
      !cachedIbBuffer_.handle || !cachedIbGpuAddr_ || !inStreamBufferOverrides_.empty() ||
      deferredOcclusionScope_ || activePassVisibilityCounting_ || tableTexInvalidated_ ||
      tableBufInvalidated_ || bindingShadow_.auxTouchedTexSamp0 || passTexRevalidateMask_ ||
      (crossCertifyCapture_ != nullptr && !lastBoundCrossShaderCtxValid_) ||
      (s.dirtyStreamMask & cachedConsumedStreams_) || (dirty & allowed) != dirty) {
    if (countersEnabled_) {
      if (!cachedStageInValid_ || !cachedStageInUse_)
        ++drawCounters_.repeatNoStageIn;
      else if (!inStreamBufferOverrides_.empty())
        ++drawCounters_.repeatOverrides;
    }
    return IndexedRepeatResult::Declined;
  }
  const bool wide = cachedIbType_ == IndexType::UInt32;
  if (!indexedTrianglesFit(draw.primitiveCount, draw.startIndex, cachedIbSize_, wide)) {
    // A42: decline out-of-range indexed repeats so the normal path skips the
    // draw cleanly instead of fail-stopping the device.
    return IndexedRepeatResult::Declined;
  }
  if (cachedIbOffset_ > UINT64_MAX - cachedIbSize_ ||
      cachedIbGpuAddr_ > UINT64_MAX - (cachedIbOffset_ + cachedIbSize_)) {
    (void)logDirectWireFailure(activeSeqId_);
    return IndexedRepeatResult::Failed;
  }
  const u64 count = u64(draw.primitiveCount) * 3u;
  const u64 start = cachedIbOffset_ + u64(draw.startIndex) * (wide ? 4u : 2u);
  DirectRenderEncoder encoder(activeMetal4RenderEncoder_.get(), nullptr, nullptr, nullptr, nullptr,
                              metal4ImpCache_);
  encoder.drawIndexedPrimitives(metal_base::PrimitiveType::Triangle,
                                convert::toIndexType(cachedIbType_), count, cachedIbBuffer_, start,
                                cachedInstances_, draw.baseVertex, 0u, cachedIbGpuAddr_,
                                cachedIbOffset_ + cachedIbSize_);
  if (countersEnabled_) {
    ++drawCounters_.repeated;
    drawCounters_.record(draw.primitiveType, draw.primitiveCount, count, true, false, 0u, 0u);
  }
  if (loweringTrace_) {
    recordTracedDraw(s, D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE, draw, {}, {});
  }
  return IndexedRepeatResult::Encoded;
}

bool MetalDirectBackendOps::flushDirtyBindingsAndDraw(
    DirectEncodeState& s, u32 recordType, const D9CCommandChunkWireDrawHeader& draw,
    std::span<const DirectWireHandleRef> resolvedHandles,
    std::span<const DirectWireBufferSnapshot> snapshots, const DirectUpData& upData) {
  const auto upVertexBytes = upData.vertex;
  const auto upIndexBytes = upData.index;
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
                              activeMetal4_.fsTable, uploadBytesForMetal4, this, metal4ImpCache_);
  auto& pool = queue_.pool();
  const auto& adapter = cachedDrawAdapter_;
  if (cachedShaderUsageGen_ != shaderUsageCache_.generation()) {
    cachedVsUsage_ = nullptr;
    cachedPsUsage_ = nullptr;
    cachedShaderUsageGen_ = shaderUsageCache_.generation();
  }
  if (s.vertexShader && (s.vertexShader != cachedVsHandle_ || !cachedVsUsage_ || !cachedVsRef_)) {
    auto* entry = resolvedVsCache_.find(s.vertexShader.value);
    if (!entry) {
      ShaderRef ref;
      if (!adapter.resolveVertexShader ||
          !adapter.resolveVertexShader(adapter.userdata, s.vertexShader, ref))
        return logDirectWireFailure(activeSeqId_);
      entry = resolvedVsCache_.emplace(s.vertexShader.value,
                                       ResolvedDirectShader{.ref = std::move(ref)});
    }
    const auto gen = shaderUsageCache_.generation();
    if (!entry->usage || entry->usageGen != gen) {
      entry->usage = &resolveShaderUsage(entry->ref, true);
      entry->usageGen = shaderUsageCache_.generation();
      if (cachedShaderUsageGen_ != entry->usageGen) {
        cachedPsUsage_ = nullptr;
        cachedShaderUsageGen_ = entry->usageGen;
      }
    }
    cachedVsHandle_ = s.vertexShader;
    cachedVsRef_ = &entry->ref;
    cachedVsUsage_ = entry->usage;
  }
  if (s.pixelShader && (s.pixelShader != cachedPsHandle_ || !cachedPsUsage_ || !cachedPsRef_)) {
    auto* entry = resolvedPsCache_.find(s.pixelShader.value);
    if (!entry) {
      ShaderRef ref;
      if (!adapter.resolvePixelShader ||
          !adapter.resolvePixelShader(adapter.userdata, s.pixelShader, ref))
        return logDirectWireFailure(activeSeqId_);
      entry = resolvedPsCache_.emplace(s.pixelShader.value,
                                       ResolvedDirectShader{.ref = std::move(ref)});
    }
    const auto gen = shaderUsageCache_.generation();
    if (!entry->usage || entry->usageGen != gen) {
      entry->usage = &resolveShaderUsage(entry->ref, false);
      entry->usageGen = shaderUsageCache_.generation();
      if (cachedShaderUsageGen_ != entry->usageGen) {
        cachedShaderUsageGen_ = entry->usageGen;
        if (s.vertexShader && cachedVsRef_) {
          auto* vsEntry = resolvedVsCache_.find(s.vertexShader.value);
          cachedVsUsage_ = &resolveShaderUsage(*cachedVsRef_, true);
          cachedShaderUsageGen_ = shaderUsageCache_.generation();
          if (vsEntry) {
            vsEntry->usage = cachedVsUsage_;
            vsEntry->usageGen = cachedShaderUsageGen_;
          }
        } else {
          cachedVsUsage_ = nullptr;
        }
      }
    }
    cachedPsHandle_ = s.pixelShader;
    cachedPsRef_ = &entry->ref;
    cachedPsUsage_ = entry->usage;
  }
  DXMT9_ASSERT(!s.vertexShader || (cachedVsRef_ && cachedVsUsage_));
  DXMT9_ASSERT(!s.pixelShader || (cachedPsRef_ && cachedPsUsage_));
  // Indexed/skinned shaders (hasRelativeConstReads) use a single flat VsConsts/PsConsts
  // buffer at slot 0 so dynamic bone loads (`c[a0.x + k]`) compile to a single AGX load
  // instead of an 11-way bank switch; non-indexed shaders keep 11-bank / 7-bank sub-banks.
  const bool useDirectVsBanks = bool(s.vertexShader) && !cachedVsUsage_->constants.indexedFloat &&
                                !cachedVsUsage_->constants.unknown && ensureDirectVsBankDummy();
  const bool useDirectPsBanks = bool(s.pixelShader) && !cachedPsUsage_->constants.indexedFloat &&
                                !cachedPsUsage_->constants.unknown && ensureDirectVsBankDummy();
  if (s.vertexDeclaration != cachedDeclHandle_) {
    VertexDeclSnapshot decl;
    if (s.vertexDeclaration &&
        (!adapter.resolveVertexDecl ||
         !adapter.resolveVertexDecl(adapter.userdata, s.vertexDeclaration, decl)))
      return logDirectWireFailure(activeSeqId_);
    cachedDeclSnapshot_ = std::move(decl);
    cachedDeclHandle_ = s.vertexDeclaration;
    u32 consumed = 0u;
    bool hasPositionT = false;
    for (const auto& element : cachedDeclSnapshot_.elements) {
      if (element.stream < kMaxStreams) consumed |= 1u << element.stream;
      if (element.usage == 9u) hasPositionT = true;  // D3DDECLUSAGE_POSITIONT
    }
    cachedDeclPreTransformed_ =
        hasPositionT ||
        (cachedDeclSnapshot_.elements.empty() && (cachedDeclSnapshot_.fvf & 0x0Eu) == 0x04u);
    cachedConsumedStreams_ = consumed ? consumed : 1u;
  }
  if (!s.vertexDeclaration &&
      (cachedDeclHandle_ || cachedDeclSnapshot_.fvf != s.fvf ||
       (s.fvf != 0u && cachedDeclSnapshot_.elements.empty()))) {
    cachedDeclHandle_ = {};
    cachedDeclSnapshot_.fvf = s.fvf;
    cachedDeclSnapshot_.elements.clear();
    if (s.fvf != 0u) {
      ffp::expandFvfToVertexElements(s.fvf, cachedDeclSnapshot_.elements);
    }
    cachedDeclPreTransformed_ = (s.fvf & 0x0Eu) == 0x04u;  // D3DFVF_XYZRHW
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
      const std::uint8_t shape = t ? t->directShape : 0u;
      const std::uint8_t supSwz = t ? t->suppressedReadSwizzle : 0u;
      if (shape != boundTexShapes_[i] || supSwz != boundTexSuppressedSwizzle_[i]) {
        const bool shadowFlipped = ((shape ^ boundTexShapes_[i]) & 0x10u) != 0u;
        boundTexShapes_[i] = shape;
        boundTexSuppressedSwizzle_[i] = supSwz;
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
  if (!cachedStreamFreqValid_ || s.streamFreqDirty) {
    for (unsigned i = 0; i < kMaxStreams; ++i) {
      cachedStreamFrequencies_[i] = s.streams[i].frequency;
    }
    cachedInstances_ =
        direct_wire::generated::resolveDrawInstanceCount(true, cachedStreamFrequencies_[0]);
    cachedStreamFreqValid_ = true;
    s.streamFreqDirty = false;
  }
  const std::int32_t base = indexed ? draw.baseVertex : static_cast<std::int32_t>(draw.startVertex);
  u32 stride = up ? draw.stride : s.streams[0].stride;
  const bool baseVertexNeg = indexed && draw.baseVertex < 0;
  std::array<UninitBufferView, kMaxStreams> preResolvedStreams;
  u32 preResolvedStreamMask = 0u;
  const bool allStreamsEncDirtyForStageIn = has(s.encoderDirty, DirectDirtyMask::Streams);
  const u32 consumedDirtyStreams = allStreamsEncDirtyForStageIn
                                       ? cachedConsumedStreams_
                                       : (u32(s.dirtyStreamMask) & cachedConsumedStreams_);
  bool sliceOverrideMayAffectConsumed = false;
  if (hasAnySliceOverride_ && sliceOverrideBloomMask_ != 0u && !inStreamBufferOverrides_.empty()) {
    for (u32 m = cachedConsumedStreams_; m != 0u; m &= m - 1u) {
      const unsigned i = static_cast<unsigned>(std::countr_zero(m));
      if ((up && i == 0u) || !s.streams[i].handle) continue;
      const std::uint64_t bh = s.streams[i].handle.value * 0x9e3779b97f4a7c15ull;
      const std::uint64_t bmask = (1ull << (bh & 63u)) | (1ull << ((bh >> 32u) & 63u));
      if ((sliceOverrideBloomMask_ & bmask) == bmask) {
        sliceOverrideMayAffectConsumed = true;
        break;
      }
    }
  }
  const bool upOnlyStream0 = up && cachedStageInUp_ && (cachedConsumedStreams_ & ~1u) == 0u;
  const bool streamsAffectStageIn =
      (upOnlyStream0 ? ((u32(s.dirtyStreamMask) & (cachedConsumedStreams_ & ~1u)) != 0u)
                     : (consumedDirtyStreams != 0u)) ||
      sliceOverrideMayAffectConsumed;
  bool stageInDirty = true;
  const bool progSemMatch = s.vertexShader && cachedStageInValid_ && cachedStageInIsProg_ &&
                            s.vertexDeclaration == cachedStageInDecl_ &&
                            (s.vertexDeclaration || s.fvf == cachedStageInFvf_) &&
                            baseVertexNeg == cachedStageInBaseVertexNeg_ &&
                            cachedVsUsage_->vertexInputs == cachedStageInVsSem_;
  if (s.vertexShader && cachedDeclSnapshot_.elements.empty() && (up || stride != 0u)) {
    // Without vertex declaration elements, programmable stage_in always
    // yields attributeCount == 0 and declines regardless of stream bindings.
    stageInDirty = false;
    cachedStageInUse_ = false;
    cachedStageInHash_ = 0ull;
    cachedStageInFfpLayoutHash_ = 0ull;
    cachedStageInUp_ = up;
    cachedStageInIndexed_ = indexed;
    cachedStageInBaseVertexNeg_ = baseVertexNeg;
    cachedStageInIsProg_ = true;
    cachedStageInStride_ = stride;
    cachedStageInStream0Freq_ = cachedStreamFrequencies_[0];
    cachedStageInDecl_ = s.vertexDeclaration;
    cachedStageInVs_ = s.vertexShader;
    cachedStageInFvf_ = s.fvf;
    cachedStageInVsSem_ = cachedVsUsage_->vertexInputs;
    cachedStageInValid_ = true;
  } else if (progSemMatch && !streamsAffectStageIn && up == cachedStageInUp_ &&
             (!up || stride == cachedStageInStride_) && (up || indexed == cachedStageInIndexed_)) {
    stageInDirty = false;
    cachedStageInIndexed_ = indexed;
    cachedStageInVs_ = s.vertexShader;
  } else if (progSemMatch && cachedStageInUse_ && !baseVertexNeg &&
             (cachedConsumedStreams_ & ~1u) == 0u && stride != 0u &&
             stride == cachedStageInStride_ &&
             cachedStreamFrequencies_[0] == cachedStageInStream0Freq_) {
    if (up) {
      stageInDirty = false;
      cachedStageInUp_ = true;
      cachedStageInIndexed_ = indexed;
      cachedStageInVs_ = s.vertexShader;
    } else if (s.streams[0].handle) {
      const bool perVertexStep0 = shaders::streamIsPerVertexStep(0u, cachedStreamFrequencies_[0]);
      const u64 sliceHintOff =
          s.streams[0].offset + ((perVertexStep0 && draw.baseVertex > 0 && indexed)
                                     ? u64(draw.baseVertex) * stride
                                     : ((perVertexStep0 && !indexed && draw.startVertex > 0)
                                            ? u64(draw.startVertex) * stride
                                            : 0u));
      BufferView checkView;
      if (bufferView(pool, bufHandleCache_, s.streams[0].handle, snapshots,
                     inStreamBufferOverrides_, checkView, sliceHintOff, 0u) &&
          (checkView.sliceBaseDstOffset != 0u || s.streams[0].offset <= checkView.size)) {
        preResolvedStreams[0].view = checkView;
        preResolvedStreamMask = 1u;
        const u64 effOff = checkView.sliceBaseDstOffset != 0u
                               ? checkView.offset
                               : (checkView.offset + s.streams[0].offset);
        if ((effOff & 3u) == 0u) {
          stageInDirty = false;
          cachedStageInUp_ = false;
          cachedStageInIndexed_ = indexed;
          cachedStageInVs_ = s.vertexShader;
        }
      }
    }
  } else {
    stageInDirty =
        !cachedStageInValid_ || streamsAffectStageIn || s.vertexDeclaration != cachedStageInDecl_ ||
        s.vertexShader != cachedStageInVs_ || s.fvf != cachedStageInFvf_ ||
        up != cachedStageInUp_ || indexed != cachedStageInIndexed_ ||
        baseVertexNeg != cachedStageInBaseVertexNeg_ || (up && stride != cachedStageInStride_);
  }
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
        bool hasCheckView = false;
        if ((preResolvedStreamMask & (1u << i)) != 0u) {
          checkView = preResolvedStreams[i].view;
          hasCheckView = true;
        } else {
          const u64 streamStrideI = (up && i == 0) ? stride : s.streams[i].stride;
          const bool perVertexStepI =
              shaders::streamIsPerVertexStep(i, cachedStreamFrequencies_[i]);
          const u64 sliceHintOff =
              s.streams[i].offset + ((perVertexStepI && draw.baseVertex > 0 && indexed)
                                         ? u64(draw.baseVertex) * streamStrideI
                                         : ((perVertexStepI && !indexed && draw.startVertex > 0)
                                                ? u64(draw.startVertex) * streamStrideI
                                                : 0u));
          hasCheckView =
              s.streams[i].handle &&
              bufferView(pool, bufHandleCache_, s.streams[i].handle, snapshots,
                         inStreamBufferOverrides_, checkView, sliceHintOff, 0u) &&
              (checkView.sliceBaseDstOffset != 0u || s.streams[i].offset <= checkView.size);
        }
        if (hasCheckView) {
          preResolvedStreams[i].view = checkView;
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
      bool builtStageIn = false;
      if (generated::stageInAllowedForDraw(indexed, draw.baseVertex, cachedStreamFrequencies_[0])) {
        if (s.vertexShader) {
          builtStageIn = shaders::buildProgrammableVertexDescriptorSpecInto(
              cachedDeclSnapshot_, cachedVsUsage_->vertexInputs, streamFacts, indexed,
              draw.baseVertex, cachedStageInSpec_);
        } else if (fixedFfpLayout) {
          if (streamFacts.strides[0] == 0u) streamFacts.strides[0] = stride;
          builtStageIn = ffp::buildFfpVertexDescriptorSpecInto(*fixedFfpLayout, streamFacts,
                                                               cachedStageInSpec_);
        }
      }
      if (builtStageIn) {
        cachedStageInSpec_.enableDynamicStrides();
        useStageInLocal = true;
      }
    }
    cachedStageInUse_ = useStageInLocal;
    cachedStageInHash_ = useStageInLocal ? cachedStageInSpec_.hash() : 0ull;
    cachedStageInFfpLayoutHash_ =
        s.vertexShader
            ? 0ull
            : (fixedFfpLayout
                   ? (useStageInLocal ? ffp::hashFixedFunctionLayoutForStageIn(*fixedFfpLayout)
                                      : fixedFfpLayout->hash)
                   : ffp::hashVertexDeclaration(cachedDeclSnapshot_));
    cachedStageInUp_ = up;
    cachedStageInIndexed_ = indexed;
    cachedStageInBaseVertexNeg_ = baseVertexNeg;
    cachedStageInIsProg_ = static_cast<bool>(s.vertexShader);
    cachedStageInStride_ = stride;
    cachedStageInStream0Freq_ = cachedStreamFrequencies_[0];
    cachedStageInDecl_ = s.vertexDeclaration;
    cachedStageInVs_ = s.vertexShader;
    cachedStageInFvf_ = s.fvf;
    if (s.vertexShader) {
      cachedStageInVsSem_ = cachedVsUsage_->vertexInputs;
    }
    cachedStageInValid_ = true;
  } else if (!up && !stride) {
    stride = cachedStageInStride_;
  }
  const shaders::VertexDescriptorSpec& stageInSpec = cachedStageInSpec_;
  const bool useStageIn = cachedStageInUse_;
  const std::uint64_t stageInHash = cachedStageInHash_;
  const bool isPointPrim = (topology == PrimitiveType::PointList);
  std::uint64_t rawPullStridesHash = 0u;
  if (!useStageIn) {
    // RawBufferPull bakes streams[1..15].stride directly into the compiled VS
    // (MSL & Direct AIR). Hash consumed non-zero stream strides so stride-only
    // changes between consecutive RawBufferPull draws always re-resolve Pipeline.
    std::uint64_t sh = 14695981039346656037ull;
    for (u32 m = cachedConsumedStreams_ & ~1u; m != 0u; m &= m - 1u) {
      const unsigned i = static_cast<unsigned>(std::countr_zero(m));
      sh ^=
          (static_cast<std::uint64_t>(i) << 32u) | static_cast<std::uint64_t>(s.streams[i].stride);
      sh *= 1099511628211ull;
    }
    rawPullStridesHash = sh;
  }
  const std::uint64_t ffpLayoutHash = s.vertexShader ? 0ull : cachedStageInFfpLayoutHash_;
  if (useStageIn != lastDrawUsedStageIn_ || (useStageIn && stageInHash != lastDrawStageInHash_) ||
      (!useStageIn && rawPullStridesHash != lastDrawRawPullStridesHash_) ||
      (!s.vertexShader && ffpLayoutHash != lastDrawFfpLayoutHash_) ||
      isPointPrim != lastDrawWasPointPrim_) {
    dirty = dirty | DirectDirtyMask::Pipeline;
  }

  // Keep large value projections out of constant/stream-only draws. The
  // canonical pure helpers remain the authority for keys and sampler probes.
  const bool psAllowsFog = !s.pixelShader || cachedPsUsage_->allowsFfpFog;
  const bool psNeedsFfpPs = !s.pixelShader || cachedPsUsage_->readsFfpPs ||
                            (psAllowsFog && state::fragmentFogCouldApply(s.renderStates));
  bool lodBiasBecameActive = false;
  const auto colorFormats = [&]() -> std::array<u32, 4> {
    return {std::to_underlying(activeColorFormat(0)), std::to_underlying(activeColorFormat(1)),
            std::to_underlying(activeColorFormat(2)), std::to_underlying(activeColorFormat(3))};
  };
  bool needsPipeline = has(dirty, DirectDirtyMask::Pipeline) ||
                       (crossCertifyCapture_ != nullptr && !lastBoundCrossShaderCtxValid_);
  std::optional<DirectPsoInputs> memoInputs;
  if (needsPipeline && psoMemoEnabled_ && s.vertexShader && s.pixelShader &&
      !activeFusedSubpassActive_ && !psoCacheDiagnosticsEnabled_) {
    const DirectPsoDrawContext context{
        .formats = colorFormats(),
        .descriptorHash = stageInHash,
        .sampleCount = activeSampleCount(),
        .declFvf = cachedDeclSnapshot_.fvf,
        .usedSamplers = cachedPsUsage_->samplerMask & 0xffffu,
        .stageIn = useStageIn,
        .point = isPointPrim,
        .depthOrStencil = activeDepthFormat() != metal_base::PixelFormat::Invalid ||
                          activeStencilFormat() != metal_base::PixelFormat::Invalid,
        .vsBanks = useDirectVsBanks,
        .psBanks = useDirectPsBanks};
    const auto& rtCfg = util::runtimeConfig();
    memoInputs.emplace(s, context, boundTexShapes_, up, draw.stride, rtCfg.samplerLodBias,
                       rtCfg.clampNegativeLodBias, &boundTexSuppressedSwizzle_);
    if (countersEnabled_) ++drawCounters_.psoMemoProbes;
    if (const auto* ready = psoMemo_.find(*memoInputs)) {
      bool memoCrossOk = true;
      if (crossCertifyCapture_ != nullptr) {
        const auto cit = crossMemoCtxByPso_.find(ready->handle);
        if (cit == crossMemoCtxByPso_.end()) {
          memoCrossOk = false;
        } else {
          if (ready->fragmentlessDepthOnly != cit->second.ctx.fragmentlessDepthOnly ||
              ready->samplerLodBias != cit->second.ctx.samplerLodBias) {
            return logDirectWireFailure(activeSeqId_);
          }
          lastBoundCrossShaderCtx_ = cit->second.ctx;
          lastBoundCrossFastMath_ = cit->second.fastMath;
          lastBoundCrossShaderCtxValid_ = true;
        }
      }
      if (memoCrossOk) {
        if (countersEnabled_) {
          ++drawCounters_.psoMemoHits;
          perf::countPipelineCacheHit(perf::PipelineKind::Draw);
        }
        lodBiasBecameActive = ready->samplerLodBias && !lastBoundSamplerLodBias_;
        lastBoundSamplerLodBias_ = ready->samplerLodBias;
        lastBoundFragmentlessDepthOnly_ = ready->fragmentlessDepthOnly;
        if (bindingShadow_.decidePsoBind(ready->handle)) {
          encoder.setRenderPipelineState(metal_base::MtlRenderPipelineRef{ready->handle});
        }
        // DirectPsoMemo.DrawUsesSerialPso, including a fresh encoder.
        DXMT9_ASSERT(ready->handle && bindingShadow_.lastBoundPsoHandle == ready->handle);
        lastDrawUsedStageIn_ = useStageIn;
        lastDrawStageInHash_ = stageInHash;
        lastDrawRawPullStridesHash_ = rawPullStridesHash;
        lastDrawFfpLayoutHash_ = ffpLayoutHash;
        lastDrawWasPointPrim_ = isPointPrim;
        clean(s, DirectDirtyMask::Pipeline);
        needsPipeline = false;
      }
    }
  }
  if (needsPipeline) {
    const auto formats = memoInputs ? memoInputs->context.formats : colorFormats();
    metal_base::MtlRenderPipelineRef resolvedPso{};
    bool resolvedSamplerLodBias = false;
    bool resolvedFragmentlessDepthOnly = false;
    if (!resolveDrawPipelineSlow(s, draw, formats, stageInSpec, useStageIn, stageInHash,
                                 isPointPrim, up, useDirectVsBanks, useDirectPsBanks, resolvedPso,
                                 lodBiasBecameActive, resolvedSamplerLodBias,
                                 resolvedFragmentlessDepthOnly)) {
      return false;
    }
    lastBoundFragmentlessDepthOnly_ = resolvedFragmentlessDepthOnly;
    if (bindingShadow_.decidePsoBind(resolvedPso.handle)) {
      encoder.setRenderPipelineState(resolvedPso);
    }
    lastDrawUsedStageIn_ = useStageIn;
    lastDrawStageInHash_ = stageInHash;
    lastDrawRawPullStridesHash_ = rawPullStridesHash;
    lastDrawFfpLayoutHash_ = ffpLayoutHash;
    lastDrawWasPointPrim_ = isPointPrim;
    clean(s, DirectDirtyMask::Pipeline);
    if (memoInputs) {
      psoMemo_.insert(*memoInputs, {bindingShadow_.lastBoundPsoHandle, resolvedSamplerLodBias,
                                    resolvedFragmentlessDepthOnly});
    }
  }
  const bool bindFragmentStage =
      generated::tbdrShouldBindFragmentStage(lastBoundFragmentlessDepthOnly_);
  const bool flushFfpPs = bindFragmentStage && psNeedsFfpPs &&
                          (has(dirty, DirectDirtyMask::FfpPs) || !hasBoundFfpPs_ ||
                           lastFfpPsPreTransformed_ != cachedDeclPreTransformed_);
  if (has(dirty, DirectDirtyMask::DepthStencil)) {
    const auto& r = s.renderStates;
    const bool forceVis = debug::forceVisibleDraw();
    // Inside a coalesced/fused render pass, a shared DS may be physically attached
    // for another subpass even when the current D3D9 logical state has depthStencil==0.
    // Gate depth/stencil testing on both logical binding and physical format!
    const bool dsBound = static_cast<bool>(s.depthStencil);
    const bool hasDepthFmt = dsBound && activeDepthFormat() != metal_base::PixelFormat::Invalid;
    const bool hasStencilFmt = dsBound && activeStencilFormat() != metal_base::PixelFormat::Invalid;
    const bool stencilOn = !forceVis && hasStencilFmt && r[RS_STENCIL_ENABLE] != 0u;
    const auto stencilRef = static_cast<std::uint8_t>(r[RS_STENCIL_REF]);
    const bool stencilChanged = !hasBoundDepthState_ || stencilRef != lastStencilRef_;
    if (!stencilOn) [[likely]] {
      const bool depthEnable = !forceVis && hasDepthFmt && r[RS_Z_ENABLE] != 0u;
      const bool depthWrite = convert::generated::depthCanWrite(
          !forceVis && hasDepthFmt, r[RS_Z_ENABLE] != 0u, r[RS_Z_WRITE_ENABLE] != 0u);
      const u32 rawFunc = depthEnable ? r[RS_Z_FUNC] : static_cast<u32>(CompareFunc::Always);
      const u32 canonFunc =
          (rawFunc >= 1u && rawFunc <= 8u) ? rawFunc : static_cast<u32>(CompareFunc::Always);
      const std::uint8_t fastIdx = static_cast<std::uint8_t>(
          (depthEnable ? 16u : 0u) | (depthWrite ? 8u : 0u) | (canonFunc - 1u));
      if (!hasBoundDepthState_ || lastBoundNoStencilIdx_ != fastIdx) {
        const auto& slot = fastNoStencilDss_[fastIdx];
        const metal_base::MtlDepthStencilRef dss =
            slot ? metal_base::MtlDepthStencilRef{slot.handle}
                 : resolveNoStencilDssSlow(fastIdx, depthEnable, depthWrite, canonFunc);
        if (!dss.handle) return logDirectWireFailure(activeSeqId_);
        if (stencilChanged) {
          encoder.setDepthStencilState(dss, stencilRef);
          lastStencilRef_ = stencilRef;
          (void)bindingShadow_.decideStencilRefBind(stencilRef);
        } else {
          encoder.setDepthStencilStateOnly(dss);
        }
        lastBoundNoStencilIdx_ = fastIdx;
        hasBoundDepthState_ = true;
      } else if (stencilChanged) {
        if (bindingShadow_.decideStencilRefBind(stencilRef)) {
          encoder.setStencilReferenceValue(stencilRef);
        }
        lastStencilRef_ = stencilRef;
      }
    } else {
      metal_base::MtlDepthStencilRef dss{};
      bool depthChanged = false;
      if (!resolveStencilDssSlow(s, hasDepthFmt, dss, depthChanged)) {
        return logDirectWireFailure(activeSeqId_);
      }
      if (depthChanged) {
        if (stencilChanged) {
          encoder.setDepthStencilState(dss, stencilRef);
          lastStencilRef_ = stencilRef;
          (void)bindingShadow_.decideStencilRefBind(stencilRef);
        } else {
          encoder.setDepthStencilStateOnly(dss);
        }
        hasBoundDepthState_ = true;
      } else if (stencilChanged) {
        if (bindingShadow_.decideStencilRefBind(stencilRef)) {
          encoder.setStencilReferenceValue(stencilRef);
        }
        lastStencilRef_ = stencilRef;
      }
    }
    clean(s, DirectDirtyMask::DepthStencil);
  }
  if (has(dirty, DirectDirtyMask::CullRasterizer)) {
    float bias = 0.0f;
    if (const u32 rawDepthBias = s.renderStates[RS_DEPTH_BIAS]; rawDepthBias != 0u) {
      if (const auto* ds = findCachedSurface(s.depthStencil.value);
          ds && ds->desc.depthStencil && convert::formatHasDepthAspect(ds->desc.format))
        bias = convert::toMetalDepthBiasConstant(std::bit_cast<float>(rawDepthBias),
                                                 ds->desc.format, activeDepthFormat());
    }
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
    const double vpW = double(s.viewport.width);
    const double vpH = double(s.viewport.height);
    if (vpW > 0.0 && vpH > 0.0) {
      const double rawNear = std::isfinite(s.viewport.minZ) ? double(s.viewport.minZ) : 0.0;
      const double rawFar = std::isfinite(s.viewport.maxZ) ? double(s.viewport.maxZ) : 1.0;
      const double zNear = std::clamp<double>(rawNear, 0.0, 1.0);
      const double zFar = std::clamp<double>(rawFar, 0.0, 1.0);
      const metal_base::Viewport vp{
          double(s.viewport.x), double(s.viewport.y), vpW, vpH, zNear, zFar};
      if (bindingShadow_.decideViewportBind(vp.originX, vp.originY, vp.width, vp.height, vp.znear,
                                            vp.zfar)) {
        encoder.setViewport(vp);
      }
    }
    clean(s, DirectDirtyMask::Viewport);
  }
  if (has(dirty, DirectDirtyMask::Scissor)) {
    const bool enabled = s.renderStates[RS_SCISSOR_TEST_ENABLE] != 0;
    const auto& r = s.scissorRect;
    const auto clamped = convert::generated::clampMetalScissorRect(
        enabled, r.left, r.top, r.right, r.bottom, activeWidth(), activeHeight());
    const metal_base::ScissorRect sr{clamped.x, clamped.y, clamped.width, clamped.height};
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
    const u64 shaderH = vertex ? (s.vertexShader ? cachedVsRef_->hash : 0ull)
                               : (s.pixelShader ? cachedPsRef_->hash : 0ull);
    const std::uint8_t mode = (vertex ? useDirectVsBanks : useDirectPsBanks) ? 1u : 0u;
    if (fastConstClean_[stage] && absorbedConstVersion_[stage] == version &&
        fastConstShaderHash_[stage] == shaderH &&
        fastConstWrapEpoch_[stage] == constRing_.wrapEpoch &&
        fastConstCbEpoch_[stage] == activeCbEpoch_ && fastConstMode_[stage] == mode) {
      clean(s, bits);
      return true;
    }
    const CachedShaderUsage* shaderUsagePtr = vertex ? (s.vertexShader ? cachedVsUsage_ : nullptr)
                                                     : (s.pixelShader ? cachedPsUsage_ : nullptr);
    if (shaderUsagePtr && absorbedConstVersion_[stage] == version && !has(dirty, bits) &&
        !shaderUsagePtr->constants.unknown && !shaderUsagePtr->constants.indexedFloat &&
        shaderUsagePtr->usedDirectBankMask == 0u && !shaderUsagePtr->constants.indexedInt &&
        shaderUsagePtr->constants.intCount == 0u) {
      return true;
    }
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
      u32 activeBanks = indexedOrUnknown ? ((1u << uniform::kVsDirectBankCount) - 1u)
                                         : static_cast<u32>(shaderUsagePtr->usedDirectBankMask);
      while (activeBanks != 0u) {
        const u32 b = static_cast<u32>(std::countr_zero(activeBanks));
        activeBanks &= activeBanks - 1u;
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
      u32 activeBanks = indexedOrUnknown ? ((1u << uniform::kPsConstBankCount) - 1u)
                                         : static_cast<u32>(shaderUsagePtr->usedDirectBankMask);
      while (activeBanks != 0u) {
        const u32 b = static_cast<u32>(std::countr_zero(activeBanks));
        activeBanks &= activeBanks - 1u;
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
    } else if (s.umaFlat[stage].live && !s.umaFlatOverlay[stage].maxDirtyReg &&
               umaConstRingGpuDataAddr_ != 0u && bytes <= s.umaFlat[stage].bytes) {
      if (countersEnabled_) ++drawCounters_.flatDirectBinds;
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
      const bool gatherFlat = s.umaFlat[stage].live && usage.indexedFloat && !usage.indexedInt &&
                              !usage.unknown && !usage.intCount && bytes == s.umaFlat[stage].bytes;
      if (s.umaFlat[stage].live && !gatherFlat) {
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
          (!gatherFlat || uploadedConstVersion_[stage] == version) && !anyFloatStale && !intStale;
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
        // A dirty indexed file is 3584 or 4096 bytes. A content probe walks
        // every word and still requires a byte comparison on hit. Copy once
        // into a fresh slice. Unchanged slices still reuse the epoch check.
        const bool canCache = floatOnlyFlat && !usage.indexedFloat && constRing_.contents &&
                              constRing_.gpuAddress != 0u;
        if (countersEnabled_ && canCache) drawCounters_.flatHashBytes += bytes;
        if (canCache &&
            (flatHash = uniform::ConstBankSliceCache::hashBytes(flatSrcPtr,
                                                                static_cast<std::size_t>(bytes)),
             flatSliceCache_[stage].lookup(constRing_.wrapEpoch, flatHash, flatSrcPtr,
                                           static_cast<std::size_t>(bytes), constRing_.contents,
                                           constRing_.capacity, cacheHit))) {
          if (countersEnabled_) ++drawCounters_.flatCacheHits;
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
          if (gatherFlat) {
            if (!s.copyUmaFlatTo(stage, {dst, static_cast<std::size_t>(bytes)}))
              return logDirectWireFailure(activeSeqId_);
          } else if (vertex) {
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
          if (canCache && dstBuf.handle == constRing_.buffer.handle &&
              constRing_.gpuAddress != 0u) {
            flatSliceCache_[stage].insert(constRing_.wrapEpoch, flatHash, dstOffset,
                                          uploadedConstGpuAddr_[stage],
                                          static_cast<std::uint32_t>(bytes), activeCbEpoch_);
          }
          if (countersEnabled_) {
            drawCounters_.flatUploadBytes += bytes;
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
  if (!constants(true) || (bindFragmentStage && !constants(false)))
    return logDirectWireFailure(activeSeqId_);
  const bool useCompactFixup = static_cast<bool>(s.vertexShader);
  if (has(dirty, DirectDirtyMask::FfpVs) || !hasBoundFfpVs_ ||
      lastFfpVsWasCompact_ != useCompactFixup) {
    if (useCompactFixup) {
      const auto compactFixup = progVsFixupConstants(s);
      const bool bytesChanged =
          !hasBoundFfpVs_ || !lastFfpVsWasCompact_ ||
          std::memcmp(&compactFixup, lastFfpVsUpload_.data(), sizeof(compactFixup)) != 0;
      if (bytesChanged) {
        encoder.setVertexBytes(&compactFixup, sizeof(compactFixup), 3);
        std::memcpy(lastFfpVsUpload_.data(), &compactFixup, sizeof(compactFixup));
      }
    } else if (prepareFfpVertexConstantsSlow(s, !hasBoundFfpVs_ || lastFfpVsWasCompact_)) {
      encoder.setVertexBytes(lastFfpVsUpload_.data(), lastFfpVsUpload_.size(), 3);
    }
    lastFfpVsWasCompact_ = useCompactFixup;
    hasBoundFfpVs_ = true;
    clean(s, DirectDirtyMask::FfpVs);
  }
  if (flushFfpPs) {
    if (prepareFfpPixelConstantsSlow(s, !hasBoundFfpPs_, cachedDeclPreTransformed_)) {
      encoder.setFragmentBytes(lastFfpPsUpload_.data(), lastFfpPsUpload_.size(), 3);
    }
    hasBoundFfpPs_ = true;
    lastFfpPsPreTransformed_ = cachedDeclPreTransformed_;
    clean(s, DirectDirtyMask::FfpPs);
  }
  if (!bindFragmentStage) {
    if (has(dirty, DirectDirtyMask::Samplers) || lodBiasBecameActive) {
      deferredLodBiasDirty_ = true;
    }
  } else if (lastBoundSamplerLodBias_ &&
             (has(dirty, DirectDirtyMask::Samplers) || !hasBoundLodBias_ || lodBiasBecameActive ||
              deferredLodBiasDirty_)) {
    const auto& rtCfg = util::runtimeConfig();
    state::SamplerLodBias bias;
    for (unsigned i = 0; i < kMaxFragmentSamplers; ++i) {
      const auto raw = s.samplerStates[i][SAMP_MIPMAP_LOD_BIAS];
      bias.bias[i] = convert::computeEffectiveSamplerLodBias(raw, rtCfg.samplerLodBias,
                                                             rtCfg.clampNegativeLodBias);
    }
    if (!hasBoundLodBias_ || std::memcmp(&bias, &lastLodBias_, sizeof(bias)) != 0) {
      encoder.setFragmentBytes(&bias, sizeof(bias), 4);
      lastLodBias_ = bias;
      hasBoundLodBias_ = true;
    }
    deferredLodBiasDirty_ = false;
  }
  const u32 incomingSampDirty =
      has(dirty, DirectDirtyMask::Samplers)
          ? ((has(s.encoderDirty, DirectDirtyMask::Samplers) ? 0xfffffu : s.dirtySamplerMask) &
             0xfffffu)
          : 0u;
  const u32 incomingSampStateOnly =
      has(dirty, DirectDirtyMask::Samplers)
          ? (has(s.encoderDirty, DirectDirtyMask::Samplers)
                 ? incomingSampDirty
                 : (s.dirtySamplerStateOnlyMask & incomingSampDirty))
          : 0u;
  const u32 pendingSampMask = (incomingSampDirty | deferredSampBindMask_) & 0xfffffu;
  const u32 pendingSampStateOnly =
      (incomingSampStateOnly | deferredSampStateOnlyMask_) & pendingSampMask;
  const u32 effectiveTexDirtyMask =
      generated::tbdrEffectiveTexDirtyMask(texDirtyMask, activeSubpassFusedSamplerMask_);
  const u32 pendingTexMask = (effectiveTexDirtyMask | deferredTexBindMask_) & 0xfffffu;
  const bool needSampledMask = generated::tbdrNeedSampledMask(
      pendingTexMask, pendingSampMask, passDeferredTexHazardMask_);
  const u32 rawSampledMask = needSampledMask ? resolveSampledTextureMask(s) : 0u;
  const std::uint32_t sampledMask = generated::tbdrActiveDrawSampledMask(
      rawSampledMask, activeSubpassFusedSamplerMask_, lastBoundFragmentlessDepthOnly_);
  const u32 texBindNowMask = generated::tbdrActiveTexBindMask(
      effectiveTexDirtyMask, deferredTexBindMask_, sampledMask, boundWritableTexMask_,
      activeWriteTextures_.count);
  u32 nextDeferredTexMask = generated::tbdrDeferredTexBindMask(
      effectiveTexDirtyMask, deferredTexBindMask_, sampledMask, boundWritableTexMask_,
      activeWriteTextures_.count);
  const u32 sampDirtyMask =
      generated::tbdrActiveSampBindMask(pendingSampMask, sampledMask);
  const u32 nextDeferredSampMask =
      generated::tbdrDeferredSampBindMask(pendingSampMask, sampledMask);
  u32 tsMask = texBindNowMask | sampDirtyMask;
  if (tsMask != 0u) {
    std::array<metal_base::MtlTextureRef, kMaxFragmentSamplers> fragTexToBind;
    std::array<u64, kMaxFragmentSamplers> fragTexGpuIds;
    std::array<metal_base::MtlTextureRef, kMaxVertexTextureSamplers> vertTexToBind;
    std::array<u64, kMaxVertexTextureSamplers> vertTexGpuIds;
    std::array<metal_base::MtlSamplerRef, kMaxFragmentSamplers> fragSampToBind;
    std::array<u64, kMaxFragmentSamplers> fragSampGpuIds;
    std::array<metal_base::MtlSamplerRef, kMaxVertexTextureSamplers> vertSampToBind;
    std::array<u64, kMaxVertexTextureSamplers> vertSampGpuIds;
    u32 fragTexBindMask = 0u;
    u32 vertTexBindMask = 0u;
    u32 fragSampBindMask = 0u;
    u32 vertSampBindMask = 0u;
    while (tsMask) {
      const unsigned i = std::countr_zero(tsMask);
      tsMask &= tsMask - 1;
      const u32 bit = 1u << i;
      if (texBindNowMask & bit) {
        metal_base::MtlTextureRef texture;
        u64 texGpuId = 0u;
        // Skip binding an active render attachment into an unsampled or tile-fused slot so
        // Metal validation sees no attachment/sampled-texture aliasing.
        const std::uint64_t texOwningId = resolveSampledTextureOwningId(s.textures[i]);
        const bool suppressFusedTileAlias = (activeSubpassFusedSamplerMask_ & bit) != 0u;
        const bool suppressUnusedAlias = generated::tbdrSuppressUnusedAlias(
            suppressFusedTileAlias, (sampledMask & bit) != 0u, activeWriteTextures_.count != 0u,
            hasActivePassRawHazard(activeWriteTextures_, texOwningId));
        if (suppressUnusedAlias) {
          suppressedAliasTexMask_ |= bit;
          if (!suppressFusedTileAlias) {
            nextDeferredTexMask |= bit;
          }
        } else {
          suppressedAliasTexMask_ &= ~bit;
        }
        const auto* t = (texDirtyMask & bit) != 0u
                            ? lookedUpTextures[i]
                            : (s.textures[i] ? findCachedTexture(s.textures[i].value) : nullptr);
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
            const auto texHazardPlan =
                cbHazardTracker_.planDrawSampledTexture(texOwningId, isVertStage);
            if (texHazardPlan.hasAnySync()) {
              waitMetal4RenderBarrierPlan(activeMetal4RenderEncoder_.get(), texHazardPlan);
            }
            cbHazardTracker_.recordActivePassSampledTexture(texOwningId, isVertStage,
                                                            isWritableAttachment);
            passDeferredTexHazardMask_ &= ~bit;
          } else if (generated::tbdrShouldDeferTexHazard(
                         (sampledMask & bit) != 0u, isWritableAttachment,
                         cbHazardTracker_.hasUnwaitedTrackedWrite(texOwningId))) {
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
      }
      if (sampDirtyMask & bit) {
        u32 lod = 0;
        if (s.textures[i]) {
          if (cachedTexLodHandles_[i] == s.textures[i]) {
            lod = cachedTexLods_[i];
          } else {
            auto& lodSlot = texLodL0_[s.textures[i].value & 63u];
            if (lodSlot.handle == s.textures[i].value) {
              lod = lodSlot.lod;
              cachedTexLodHandles_[i] = s.textures[i];
              cachedTexLods_[i] = lod;
            } else if (adapter.resolveTextureLod &&
                       adapter.resolveTextureLod(adapter.userdata, s.textures[i], lod)) {
              cachedTexLodHandles_[i] = s.textures[i];
              cachedTexLods_[i] = lod;
              lodSlot = {.handle = s.textures[i].value, .lod = lod, .pad = 0u};
            }
          }
        }
        const bool depthCompare =
            (i < kMaxFragmentSamplers) && ((boundTexShapes_[i] & 0x10u) != 0u);
        // Skip 14-word sampler key hash + map lookup only when dirtySamplerMask was
        // triggered solely by a texture bind whose resolved LOD AND depth-compare
        // mode both match the sampler already bound on this slot (R-VERIF-24.4).
        if (!has(s.encoderDirty, DirectDirtyMask::Samplers) &&
            (pendingSampStateOnly & bit) == 0u &&
            (cachedBoundSamplerLodValidMask_ & bit) != 0u && cachedBoundSamplerLod_[i] == lod &&
            ((cachedBoundSamplerDepthCompareMask_ & bit) != 0u) == depthCompare) {
          continue;
        }
        const std::uint64_t packedKey = packDirectSamplerKey(
            s.samplerStates[i], lod, depthCompare, util::runtimeConfig().samplerAnisotropy);
        metal_base::MtlSamplerRef sampler{};
        u64 sampGpuId = 0u;
        auto& l0 = samplerSlotL0_[i];
        if ((samplerSlotL0ValidMask_ & bit) != 0u && l0.packedKey == packedKey) {
          sampler = metal_base::MtlSamplerRef{l0.handle};
          sampGpuId = l0.gpuResourceId;
        } else if (auto* hit = localSamplerCache_.find(packedKey)) {
          sampler = metal_base::MtlSamplerRef{hit->state.handle};
          sampGpuId = hit->gpuResourceId;
          l0 = {.packedKey = packedKey, .handle = sampler.handle, .gpuResourceId = sampGpuId};
          samplerSlotL0ValidMask_ |= bit;
        } else {
          if (!resolveSamplerMissSlow(s, i, packedKey, lod, depthCompare, sampler, sampGpuId)) {
            return logDirectWireFailure(activeSeqId_);
          }
          l0 = {.packedKey = packedKey, .handle = sampler.handle, .gpuResourceId = sampGpuId};
          samplerSlotL0ValidMask_ |= bit;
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
        if (depthCompare) {
          cachedBoundSamplerDepthCompareMask_ |= bit;
        } else {
          cachedBoundSamplerDepthCompareMask_ &= ~bit;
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
  }
  deferredTexBindMask_ =
      nextDeferredTexMask | (texDirtyMask & activeSubpassFusedSamplerMask_);
  deferredSampBindMask_ = nextDeferredSampMask;
  deferredSampStateOnlyMask_ = pendingSampStateOnly & nextDeferredSampMask;
  if (texDirtyMask != 0u) {
    s.dirtyTextureMask &= ~texDirtyMask;
    clean(s, dirty & DirectDirtyMask::Textures);
  }
  if (incomingSampDirty != 0u) {
    s.dirtySamplerMask &= ~incomingSampDirty;
    s.dirtySamplerStateOnlyMask &= ~incomingSampDirty;
    clean(s, dirty & DirectDirtyMask::Samplers);
  }
  if (u32 deferredSampled =
          generated::tbdrConsumeDeferredHazardSlots(passDeferredTexHazardMask_, sampledMask);
      deferredSampled != 0u) {
    passDeferredTexHazardMask_ =
        generated::tbdrRemainingDeferredHazardMask(passDeferredTexHazardMask_, sampledMask);
    while (deferredSampled) {
      const unsigned i = std::countr_zero(deferredSampled);
      deferredSampled &= deferredSampled - 1u;
      if (s.textures[i]) {
        const bool isVertStage = i >= kMaxFragmentSamplers;
        const std::uint64_t texOwningId = resolveSampledTextureOwningId(s.textures[i]);
        const auto texHazardPlan =
            cbHazardTracker_.planDrawSampledTexture(texOwningId, isVertStage);
        if (texHazardPlan.hasAnySync()) {
          waitMetal4RenderBarrierPlan(activeMetal4RenderEncoder_.get(), texHazardPlan);
        }
        const auto* deferredTex = findCachedTexture(s.textures[i].value);
        const bool isDeferredWritable =
            deferredTex &&
            (deferredTex->desc.usage & (core::UsageRenderTarget | core::UsageDepthStencil)) != 0u;
        cbHazardTracker_.recordActivePassSampledTexture(texOwningId, isVertStage,
                                                        isDeferredWritable);
      }
    }
  }
  const u32 consumedStreams = cachedConsumedStreams_;
  auto bindUp = [&](std::span<const std::byte> bytes, u32 offset, BufferView& out) {
    if (upData.sharedEnd) {
      constexpr u64 header = sizeof(D9CSharedConstRingHeader);
      out = {umaConstRingBuffer_, header + offset, bytes.size(), umaConstRingGpuDataAddr_ - header,
             bytes.data()};
      return true;
    }
    metal_base::MtlBufferRef buffer{};
    u64 transientOffset = 0;
    std::byte* ptr = nullptr;
    if (!reserveUpTransient(bytes.size(), 16, buffer, transientOffset, ptr)) return false;
    std::memcpy(ptr, bytes.data(), bytes.size());
    const auto address = buffer.handle == constRing_.buffer.handle ? constRing_.gpuAddress : 0u;
    out = {buffer, transientOffset, bytes.size(), address, ptr};
    return true;
  };
  BufferView vertex;
  if (up) {
    if (upVertexBytes.empty() || !draw.stride) return logDirectWireFailure(activeSeqId_);
    if (!indexed && count > upVertexBytes.size() / draw.stride) {
      clean(s, dirty & (DirectDirtyMask::IndexBuffer | DirectDirtyMask::RenderTargets));
      s.dirtyStreamMask |= 1;
      s.encoderDirty = s.encoderDirty | DirectDirtyMask::Streams;
      return true;
    }
    if (!bindUp(upVertexBytes, upData.vertexOffset, vertex))
      return logDirectWireFailure(activeSeqId_);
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
          const bool perVertexStepI =
              shaders::streamIsPerVertexStep(i, cachedStreamFrequencies_[i]);
          if (perVertexStepI) {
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
  const bool allStreamsEncDirty = has(s.encoderDirty, DirectDirtyMask::Streams);
  const u32 bindMask =
      consumedStreams & (allStreamsEncDirty ? consumedStreams : u32(s.dirtyStreamMask));
  if (bindMask != 0u || allStreamsEncDirty) {
    bool skipOobStreamDraw = false;
    for (u32 m = bindMask; m != 0u; m &= m - 1u) {
      const unsigned i = static_cast<unsigned>(std::countr_zero(m));
      if (up && i == 0) continue;
      const u32 stStride = (i == 0u && stride != 0u) ? stride : s.streams[i].stride;
      const bool perVertexStepI = shaders::streamIsPerVertexStep(i, cachedStreamFrequencies_[i]);
      const u64 shiftBytes =
          perVertexStepI
              ? (shiftedBaseVertexToStreams
                     ? u64(base) * stStride
                     : (shiftedStartVertexToStreams ? u64(draw.startVertex) * stStride : 0u))
              : 0u;
      const u64 logicalReadOff = s.streams[i].offset + shiftBytes;
      const u64 streamHintBytes =
          hasAnySliceOverride_
              ? (!indexed ? (perVertexStepI ? u64(count) * stStride : 0u)
                          : (perVertexStepI && draw.numVertices > 0u
                                 ? (u64(draw.minVertex) + u64(draw.numVertices)) * stStride
                                 : 0u))
              : 0u;
      BufferView b;
      if ((preResolvedStreamMask & (1u << i)) != 0u && !shiftedBaseVertexToStreams &&
          !shiftedStartVertexToStreams && preResolvedStreams[i].view.sliceBaseDstOffset == 0u) {
        b = preResolvedStreams[i].view;
      } else if (s.streams[i].handle) {
        if (!bufferView(pool, bufHandleCache_, s.streams[i].handle, snapshots,
                        inStreamBufferOverrides_, b, logicalReadOff, streamHintBytes)) {
          return logDirectWireFailure(activeSeqId_);
        }
        // A42: out-of-bounds stream offset skips this draw without fail-stop.
        if (b.sliceBaseDstOffset == 0u && (b.size == 0u || logicalReadOff >= b.size)) {
          skipOobStreamDraw = true;
          continue;
        }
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
    if (skipOobStreamDraw) {
      clean(s, dirty & (DirectDirtyMask::IndexBuffer | DirectDirtyMask::RenderTargets));
      if (up) {
        s.dirtyStreamMask |= 1;
        s.encoderDirty = s.encoderDirty | DirectDirtyMask::Streams;
        if (indexed) s.encoderDirty = s.encoderDirty | DirectDirtyMask::IndexBuffer;
      }
      return true;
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
      if (!bindUp(upIndexBytes, upData.indexOffset, indices))
        return logDirectWireFailure(activeSeqId_);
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
    const u64 maxIndices = indices.size / width;
    if (effectiveStartIndex > maxIndices || count > maxIndices - effectiveStartIndex) {
      // A42: out-of-range StartIndex or index count skips this draw cleanly.
      clean(s, dirty & (DirectDirtyMask::IndexBuffer | DirectDirtyMask::RenderTargets));
      if (up) {
        s.dirtyStreamMask |= 1;
        s.encoderDirty = s.encoderDirty | DirectDirtyMask::Streams;
        s.encoderDirty = s.encoderDirty | DirectDirtyMask::IndexBuffer;
      }
      return true;
    }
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
        !s.vertexShader || !useStageIn || cachedVsUsage_->constants.boolCount > 0u ||
        cachedVsUsage_->constants.indexedBool || cachedVsUsage_->constants.unknown;
    if (vsNeedsDrawVolatile && !(useStageIn && hasBoundVsVolatile_ && lastDrawVolatileWasStageIn_ &&
                                 cachedVsBoolMask_ == lastDrawVolatile_.vsBoolMask)) {
      static constexpr std::array<u32, kMaxStreams> kZeroStreamFreqs{};
      const auto rawBase = (shiftedBaseVertexToStreams || shiftedStartVertexToStreams) ? 0 : base;
      const auto vol = useStageIn
                           ? state::buildDrawVolatile(0, 0, 0, kZeroStreamFreqs, cachedVsBoolMask_)
                           : state::buildDrawVolatile(rawBase, 0, stride, cachedStreamFrequencies_,
                                                      cachedVsBoolMask_);
      if (!hasBoundVsVolatile_ || std::memcmp(&vol, &lastDrawVolatile_, sizeof(vol)) != 0) {
        encoder.setVertexBytes(&vol, sizeof(vol), 5);
        lastDrawVolatile_ = vol;
      }
      lastDrawVolatileWasStageIn_ = useStageIn;
    }
    hasBoundVsVolatile_ = true;
    if (!bindFragmentStage) {
      if (has(dirty, DirectDirtyMask::Pipeline | DirectDirtyMask::PsConstB)) {
        deferredFsVolatileDirty_ = true;
      }
    } else if (!hasBoundFsVolatile_ ||
               has(dirty, DirectDirtyMask::Pipeline | DirectDirtyMask::PsConstB) ||
               deferredFsVolatileDirty_) {
      const auto fs = state::makeFsVolatile(
          s.renderStates[RS_ALPHA_TEST_ENABLE], s.renderStates[RS_ALPHA_FUNC],
          s.renderStates[RS_ALPHA_REF],
          activeSampleCount() > 1 ? s.renderStates[RS_MULTISAMPLE_MASK] : 0xffffffffu,
          cachedPsBoolMask_);
      if (!hasBoundFsVolatile_ || std::memcmp(&fs, &lastFsVolatile_, sizeof(fs)) != 0) {
        encoder.setFragmentBytes(&fs, sizeof(fs), 5);
        lastFsVolatile_ = fs;
      }
      hasBoundFsVolatile_ = true;
      deferredFsVolatileDirty_ = false;
    }
    clean(s, DirectDirtyMask::DrawVolatile);
  } else if (bindFragmentStage && (deferredFsVolatileDirty_ || !hasBoundFsVolatile_)) {
    const auto fs = state::makeFsVolatile(
        s.renderStates[RS_ALPHA_TEST_ENABLE], s.renderStates[RS_ALPHA_FUNC],
        s.renderStates[RS_ALPHA_REF],
        activeSampleCount() > 1 ? s.renderStates[RS_MULTISAMPLE_MASK] : 0xffffffffu,
        cachedPsBoolMask_);
    if (!hasBoundFsVolatile_ || std::memcmp(&fs, &lastFsVolatile_, sizeof(fs)) != 0) {
      encoder.setFragmentBytes(&fs, sizeof(fs), 5);
      lastFsVolatile_ = fs;
    }
    hasBoundFsVolatile_ = true;
    deferredFsVolatileDirty_ = false;
  }
  const u32 instances =
      direct_wire::generated::resolveDrawInstanceCount(indexed, cachedStreamFrequencies_[0]);
  const std::int32_t hwBaseVertex = useStageIn ? (shiftedBaseVertexToStreams ? 0 : base) : 0;
  const u32 hwVertexStart =
      useStageIn ? (shiftedStartVertexToStreams ? 0u : static_cast<u32>(draw.startVertex)) : 0u;
  // D3D9 spec: a 0-width or 0-height viewport discards all rasterized fragments.
  // Skip draw emission BEFORE marking stencil writes or arming deferred
  // occlusion queries, while preserving UP stream/index dirtying.
  if (s.viewport.width == 0u || s.viewport.height == 0u) {
    clean(s, dirty & (DirectDirtyMask::IndexBuffer | DirectDirtyMask::RenderTargets));
    if (up) {
      s.dirtyStreamMask |= 1;
      s.encoderDirty = s.encoderDirty | DirectDirtyMask::Streams;
      if (indexed) s.encoderDirty = s.encoderDirty | DirectDirtyMask::IndexBuffer;
    }
    return true;
  }
  if (activeStencilStorePending_ && !activePassWroteStencil_ &&
      drawWritesStencilState(
          s.renderStates[RS_STENCIL_ENABLE] != 0u, s.renderStates[RS_STENCIL_WRITEMASK],
          s.renderStates[RS_STENCIL_FAIL], s.renderStates[RS_STENCIL_ZFAIL],
          s.renderStates[RS_STENCIL_PASS], s.renderStates[RS_TWO_SIDED_STENCIL_MODE] != 0u,
          s.renderStates[RS_STENCIL_CCW_FAIL], s.renderStates[RS_STENCIL_CCW_ZFAIL],
          s.renderStates[RS_STENCIL_CCW_PASS], s.renderStates[RS_CULL_MODE])) {
    activePassWroteStencil_ = true;
  }
  if (deferredOcclusionScope_ && !armDeferredOcclusionScopeForDraw()) {
    return logDirectWireFailure(activeSeqId_);
  }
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
          // contents is already the logical CPU view; offset is GPU binding state.
          std::memcpy(&value, indices.contents + (effectiveStartIndex + i) * width, width);
        }
        return value;
      };
      if (useU16) {
        for (u32 i = 0; i < draw.primitiveCount; ++i) {
          // Rotate fan triplet so D3D9's provoking vertex (i + 1) sits in
          // Metal's first-vertex slot while preserving winding.
          const std::uint16_t tri[]{static_cast<std::uint16_t>(sourceIndex(i + 1)),
                                    static_cast<std::uint16_t>(sourceIndex(i + 2)),
                                    static_cast<std::uint16_t>(sourceIndex(0))};
          std::memcpy(dst + u64(i) * sizeof(tri), tri, sizeof(tri));
        }
        encoder.drawIndexedPrimitives(metal_base::PrimitiveType::Triangle,
                                      metal_base::IndexType::UInt16, triangleIndices, fanBuf,
                                      fanOff, instances, hwBaseVertex, 0);
      } else {
        for (u32 i = 0; i < draw.primitiveCount; ++i) {
          const u32 tri[]{sourceIndex(i + 1), sourceIndex(i + 2), sourceIndex(0)};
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
  if (upData.sharedEnd) {
    activeCbMaxUmaConstCursor_ = std::max(activeCbMaxUmaConstCursor_, upData.sharedEnd);
    if (countersEnabled_) {
      ++drawCounters_.sharedUpCalls;
      drawCounters_.sharedUpBytes += upVertexBytes.size() + upIndexBytes.size();
    }
  }
  if (countersEnabled_)
    drawCounters_.record(draw.primitiveType, draw.primitiveCount, count, indexed,
                         draw.primitiveType == 6, upVertexBytes.size(), upIndexBytes.size());
  if (loweringTrace_) {
    recordTracedDraw(s, recordType, draw, snapshots, upData);
  }
  clean(s, dirty & (DirectDirtyMask::IndexBuffer | DirectDirtyMask::RenderTargets));
  if (up) {
    s.dirtyStreamMask |= 1;
    s.encoderDirty = s.encoderDirty | DirectDirtyMask::Streams;
    if (indexed) s.encoderDirty = s.encoderDirty | DirectDirtyMask::IndexBuffer;
  }
  return true;
}

[[gnu::noinline]] bool MetalDirectBackendOps::prepareFfpVertexConstantsSlow(
    const DirectEncodeState& s, bool forceUpload) noexcept {
  const auto c = ffpVertexConstants(s);
  constexpr std::size_t kAlignedVsSize = (sizeof(c) + 15u) & ~std::size_t{15u};
  static_assert(kAlignedVsSize == sizeof(lastFfpVsUpload_));
  std::array<std::byte, kAlignedVsSize> upload;
  std::memcpy(upload.data(), &c, sizeof(c));
  if constexpr (kAlignedVsSize > sizeof(c)) {
    std::memset(upload.data() + sizeof(c), 0, kAlignedVsSize - sizeof(c));
  }
  if (!forceUpload && std::memcmp(upload.data(), lastFfpVsUpload_.data(), kAlignedVsSize) == 0) {
    return false;
  }
  std::memcpy(lastFfpVsUpload_.data(), upload.data(), kAlignedVsSize);
  return true;
}

[[gnu::noinline]] bool MetalDirectBackendOps::prepareFfpPixelConstantsSlow(
    const DirectEncodeState& s, bool forceUpload, bool preTransformed) noexcept {
  const auto c = ffpPixelConstants(s, preTransformed);
  constexpr std::size_t kAlignedPsSize = (sizeof(c) + 15u) & ~std::size_t{15u};
  static_assert(kAlignedPsSize == sizeof(lastFfpPsUpload_));
  std::array<std::byte, kAlignedPsSize> upload;
  std::memcpy(upload.data(), &c, sizeof(c));
  if constexpr (kAlignedPsSize > sizeof(c)) {
    std::memset(upload.data() + sizeof(c), 0, kAlignedPsSize - sizeof(c));
  }
  if (!forceUpload && std::memcmp(upload.data(), lastFfpPsUpload_.data(), kAlignedPsSize) == 0) {
    return false;
  }
  std::memcpy(lastFfpPsUpload_.data(), upload.data(), kAlignedPsSize);
  return true;
}

[[gnu::noinline]] metal_base::MtlDepthStencilRef MetalDirectBackendOps::resolveNoStencilDssSlow(
    std::uint8_t fastIdx, bool depthEnable, bool depthWrite, std::uint32_t canonFunc) noexcept {
  auto& slot = fastNoStencilDss_[fastIdx];
  if (!slot) {
    pipeline::DepthStencilKey depthKey;
    depthKey.depthEnable = depthEnable;
    depthKey.depthWrite = depthWrite;
    depthKey.depthFunc = canonFunc;
    auto d = queue_.device();
    slot = queue_.pipelineCache().depthStencilStateFor(d, depthKey);
  }
  return metal_base::MtlDepthStencilRef{slot.handle};
}

[[gnu::noinline]] bool MetalDirectBackendOps::resolveStencilDssSlow(
    const DirectEncodeState& s, bool hasDepthFmt, metal_base::MtlDepthStencilRef& outDss,
    bool& outDepthChanged) noexcept {
  const auto& r = s.renderStates;
  pipeline::DepthStencilKey depthKey;
  depthKey.depthEnable = hasDepthFmt && r[RS_Z_ENABLE] != 0u;
  depthKey.depthWrite = convert::generated::depthCanWrite(hasDepthFmt, r[RS_Z_ENABLE] != 0u,
                                                          r[RS_Z_WRITE_ENABLE] != 0u);
  depthKey.depthFunc = depthKey.depthEnable ? r[RS_Z_FUNC] : static_cast<u32>(CompareFunc::Always);
  auto& front = depthKey.front;
  front.enabled = true;
  front.compareFunction = r[RS_STENCIL_FUNC];
  front.failureOperation = r[RS_STENCIL_FAIL];
  front.depthFailureOperation = r[RS_STENCIL_ZFAIL];
  front.passOperation = r[RS_STENCIL_PASS];
  front.readMask = r[RS_STENCIL_MASK];
  front.writeMask = r[RS_STENCIL_WRITEMASK];
  depthKey.back = front;
  if (convert::generated::effectiveTwoSidedStencil(r[RS_TWO_SIDED_STENCIL_MODE] != 0u,
                                                   r[RS_CULL_MODE])) {
    depthKey.back.compareFunction = r[RS_STENCIL_CCW_FUNC];
    depthKey.back.failureOperation = r[RS_STENCIL_CCW_FAIL];
    depthKey.back.depthFailureOperation = r[RS_STENCIL_CCW_ZFAIL];
    depthKey.back.passOperation = r[RS_STENCIL_CCW_PASS];
  }
  outDepthChanged =
      !hasBoundDepthState_ || lastBoundNoStencilIdx_ != 0xffu || depthKey != lastDepthKey_;
  if (!outDepthChanged) return true;
  if (auto* hit = localDepthStencilCache_.find(depthKey)) {
    outDss = metal_base::MtlDepthStencilRef{hit->handle};
  } else {
    auto d = queue_.device();
    auto builtDss = queue_.pipelineCache().depthStencilStateFor(d, depthKey);
    if (!builtDss) return false;
    outDss = metal_base::MtlDepthStencilRef{builtDss.handle};
    localDepthStencilCache_.emplace(depthKey, std::move(builtDss));
  }
  lastDepthKey_ = depthKey;
  lastBoundNoStencilIdx_ = 0xffu;
  return true;
}

[[gnu::noinline]] bool MetalDirectBackendOps::resolveSamplerMissSlow(
    const DirectEncodeState& s, unsigned slot, std::uint64_t packedKey, std::uint32_t lod,
    bool depthCompare, metal_base::MtlSamplerRef& outSampler, std::uint64_t& outGpuId) noexcept {
  auto dev = queue_.device();
  core::FlatStateSet<core::kMaxSamplerStates> samplerStates;
  for (u32 j = 1; j < s.samplerStates[slot].size(); ++j)
    samplerStates.entries[samplerStates.count++] = {j, s.samplerStates[slot][j]};
  auto builtSampler =
      queue_.pipelineCache().samplerStateFor(dev, samplerStates, float(lod), depthCompare);
  if (!builtSampler) return false;
  outSampler = metal_base::MtlSamplerRef{builtSampler.handle};
  outGpuId = metal_direct::samplerGpuResourceId(outSampler);
  localSamplerCache_.emplace(packedKey, DirectCachedSampler{
                                            .state = std::move(builtSampler),
                                            .gpuResourceId = outGpuId,
                                        });
  return true;
}

[[gnu::noinline]] bool MetalDirectBackendOps::resolveDrawPipelineSlow(
    const DirectEncodeState& s, const D9CCommandChunkWireDrawHeader& draw,
    const std::array<std::uint32_t, 4>& formats, const shaders::VertexDescriptorSpec& stageInSpec,
    bool useStageIn, std::uint64_t stageInHash, bool isPointPrim, bool up, bool useDirectVsBanks,
    bool useDirectPsBanks, metal_base::MtlRenderPipelineRef& outPso, bool& outLodBiasBecameActive,
    bool& outSamplerLodBias, bool& outFragmentlessDepthOnly) {
  auto& pool = queue_.pool();
  auto& cache = queue_.pipelineCache();
  const auto clipMask = s.renderStates[RS_CLIPPING] ? s.renderStates[RS_CLIP_PLANE_ENABLE] : 0;
  std::optional<DrawShaderLayoutContext> layoutStorage;
  std::optional<FlatDrawStateRecord> hotStorage;
  auto populateHotAndLayout = [&](bool fullTssAndSamplers) {
    if (layoutStorage && hotStorage) return;
    auto& layout = layoutStorage.emplace();
    layout.vertexDecl = cachedDeclSnapshot_;
    if (s.vertexShader) layout.vertexShader = *cachedVsRef_;
    if (s.pixelShader) layout.pixelShader = *cachedPsRef_;
    if (!s.vertexShader) {
      auto key = vertexKey(s);
      layout.vertexShader = ShaderRef::makeFfpVertex(key.hash, key);
    }
    if (!s.pixelShader) {
      auto key = pixelKey(s, pool, texHandleCache_, draw.primitiveType == 1u);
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

  ShaderRef localVsRef{};
  ShaderRef localPsRef{};
  const ShaderRef* vsRefPtr = nullptr;
  const ShaderRef* psRefPtr = nullptr;
  const auto makeKey = [&]() __attribute__((always_inline)) -> pipeline::ShaderVariantKey {
    if (psoCacheDiagnosticsEnabled_) {
      populateHotAndLayout(!s.pixelShader);
      FlatDrawStateView view{&*hotStorage, &*layoutStorage};
      auto blend = pipeline::detail::makeBlendAttachmentKeys(view);
      for (unsigned i = 0; i < 4; ++i) {
        blend[i].pixelFormat = formats[i];
        blend[i] = pipeline::detail::canonicalizeBlendAttachmentKey(blend[i]);
      }
      // Metal 4 decouples depth/stencil pixel formats from PSOs, matching the
      // fast path below so diagnostic/non-fast draws never fork PSO keys.
      auto diagKey = pipeline::makeShaderVariantKey(
          view, formats, blend, 0u, 0u, false,
          s.pixelShader ? (cachedPsUsage_->samplerMask & 0xffffu) : 0xffffu, airBackendEnabled_);
      diagKey.useStageInVertexFetch = useStageIn;
      diagKey.vertexDescriptorHash = stageInHash;
      diagKey.sampleCount = activeSampleCount();
      vsRefPtr = &layoutStorage->vertexShader;
      psRefPtr = &layoutStorage->pixelShader;
      return diagKey;
    }
    if (s.vertexShader) {
      vsRefPtr = cachedVsRef_;
    } else {
      auto vKey = vertexKey(s);
      localVsRef = ShaderRef::makeFfpVertex(vKey.hash, vKey);
      vsRefPtr = &localVsRef;
    }
    if (s.pixelShader) {
      psRefPtr = cachedPsRef_;
    } else {
      auto pKey = pixelKey(s, pool, texHandleCache_, draw.primitiveType == 1u);
      localPsRef = ShaderRef::makeFfpPixel(pKey.hash, pKey);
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
      declHash = cachedStageInFfpLayoutHash_;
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
      keyInput.psUsedSamplerMask = cachedPsUsage_->samplerMask & 0xffffu;
      bool usesTypes = true;
      if (const auto* bc = psRefPtr->bytecode(); bc && bc->bytes.size() >= 4u) {
        std::uint32_t ver = 0u;
        std::memcpy(&ver, bc->bytes.data(), sizeof(ver));
        usesTypes = (ver & 0xffffu) < 0x0200u;
      }
      keyInput.psUsesTextureTypes = usesTypes;
    }
    keyInput.airBackendOverride = airBackendEnabled_;
    return pipeline::makeDirectShaderVariantKey(keyInput);
  };
  pipeline::ShaderVariantKey key = makeKey();

  shaders::VSOutLayout resolvedVsOut = shaders::fullVSOutLayout();
  if (shouldTrimVsOut(vsRefPtr->hash, psRefPtr->hash)) {
    if (s.pixelShader && cachedPsUsage_->hasPsLiveness) {
      resolvedVsOut = (key.fogActive && key.fogConfig == 4u && !debug::disableFog())
                          ? cachedPsUsage_->psLivenessWithFog
                          : cachedPsUsage_->psLivenessNoFog;
      resolvedVsOut.pointSize = isPointPrim;
    } else if (!s.pixelShader && psRefPtr->pixelKey() != nullptr) {
      resolvedVsOut = drawshader::resolveFfpPixelVaryingLiveness(
          *psRefPtr->pixelKey(), s.nonNullTextureMask, key.fogActive, debug::disableFog());
      resolvedVsOut.pointSize = isPointPrim;
    }
  } else if (s.pixelShader && cachedPsUsage_->hasPsLiveness) {
    resolvedVsOut = shaders::mergeUntrimmedVsOutLayout(cachedPsUsage_->psLivenessNoFog);
  }
  key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
  key.pointSpriteActive = shaders::generated::pointSpriteActive(
      isPointPrim, s.renderStates[RS_POINT_SPRITE_ENABLE] != 0u);
  if (key.pointSpriteActive) {
    key.hash = mix(key.hash, 0x70737072697465ull);
  }
  u32 fetch4Mask = 0u;
  u32 depthMask = 0u;
  u16 shadowMask = 0u;
  u32 x8AlphaMask = 0u;
  u64 floatOneFillPacked = 0ull;
  for (u32 stage = 0; stage < core::kMaxFragmentSamplers; ++stage) {
    const u32 bit = 1u << stage;
    if ((key.textureMask & bit) == 0u) continue;
    const std::uint8_t supSwz = boundTexSuppressedSwizzle_[stage];
    if (supSwz == 1u) {
      x8AlphaMask |= bit;
    } else if (supSwz == 2u) {
      floatOneFillPacked |= (1ull << (stage * 2u));
    } else if (supSwz == 3u) {
      floatOneFillPacked |= (2ull << (stage * 2u));
    }
    const std::uint8_t shape = boundTexShapes_[stage];
    if ((shape & 1u) == 0u) continue;
    const auto type = static_cast<TextureType>((shape >> 1) & 0x7u);
    const bool isFetch4 = (shape & 0x80u) != 0u &&
                          (type == TextureType::TwoD || type == TextureType::Array2D) &&
                          s.samplerStates[stage][SAMP_MIPMAP_LOD_BIAS] == kFourCcGet4 &&
                          s.samplerStates[stage][SAMP_MAG_FILTER] == 1u;
    if (isFetch4) {
      fetch4Mask |= bit;
    }
    if ((shape & 0x40u) != 0u && type == TextureType::TwoD) {
      depthMask |= bit;
      if (!isFetch4 && (shape & 0x10u) != 0u) shadowMask |= static_cast<u16>(bit);
    }
  }
  // R37: include vertex texture slots 16..19 for float-RT / X8 suppressed swizzles.
  for (u32 stage = core::kMaxFragmentSamplers; stage < core::kMaxSamplers; ++stage) {
    if (!s.textures[stage]) continue;
    const std::uint8_t supSwz = boundTexSuppressedSwizzle_[stage];
    if (supSwz == 1u) {
      x8AlphaMask |= (1u << stage);
    } else if (supSwz == 2u) {
      floatOneFillPacked |= (1ull << (stage * 2u));
    } else if (supSwz == 3u) {
      floatOneFillPacked |= (2ull << (stage * 2u));
    }
  }
  key.fetch4SamplerMask = fetch4Mask;
  if (key.fetch4SamplerMask)
    key.hash = mix(mix(key.hash, 0x666574636834ull), key.fetch4SamplerMask);
  key.x8AlphaOneTextureMask = x8AlphaMask;
  key.floatRtOneFillPacked = floatOneFillPacked;
  if (x8AlphaMask) key.hash = mix(mix(key.hash, 0x7838616c70686131ull), x8AlphaMask);
  if (floatOneFillPacked)
    key.hash = mix(mix(key.hash, 0x666c743166696c6cull), floatOneFillPacked);
  key.sampledDepthTextureMask = depthMask;
  if (key.sampledDepthTextureMask)
    key.hash = mix(mix(key.hash, 0x64657074685f6d61ull), key.sampledDepthTextureMask);
  key.shadowCompareMask = shadowMask;
  if (key.shadowCompareMask) {
    key.hash = mix(mix(key.hash, 0x736861646f77636dull), key.shadowCompareMask);
    for (u32 tc = 0u; tc < shaders::kMaxVsOutTexcoords; ++tc) {
      if ((resolvedVsOut.texcoordMask & (1u << tc)) != 0u && resolvedVsOut.texcoordWidth[tc] < 3u) {
        resolvedVsOut.texcoordWidth[tc] = 3u;
      }
    }
    key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
  }
  key.vsDirectBankedFloat = useDirectVsBanks;
  key.psDirectBankedFloat = useDirectPsBanks;
  if (s.pixelShader) {
    u16 halfMask = 0u;
    u32 psSamp = cachedPsUsage_->samplerMask & 0xffffu;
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
    const u16 projPacked = computePs1ProjectedDivisorPacked(s, key.textureMask, boundTexShapes_);
    key.ps1ProjectedDivisorPacked = projPacked;
    if (projPacked != 0u) {
      key.hash = mix(mix(key.hash, 0x70733170726f6a31ull), projPacked);
    }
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
      (!s.pixelShader || (!cachedPsUsage_->psWritesDepth && !cachedPsUsage_->psUsesDiscard));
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
  key.vertexSourceHash = 0u;
  key.fragmentSourceHash = 0u;
  const auto& probeKey = key;
  outLodBiasBecameActive = key.samplerLodBias && !lastBoundSamplerLodBias_;
  outSamplerLodBias = key.samplerLodBias;
  outFragmentlessDepthOnly = key.fragmentlessDepthOnly;
  lastBoundSamplerLodBias_ = key.samplerLodBias;
  auto buildShaderSourceContext = [&]() -> drawshader::ShaderSourceContext {
    populateHotAndLayout(/*fullTssAndSamplers=*/true);
    auto source = drawshader::makeShaderSourceContext(*layoutStorage, *hotStorage);
    source.vsOutLayout = resolvedVsOut;
    source.isPointPrimitive = isPointPrim;
    source.pointSpriteEnable = key.pointSpriteActive;
    source.flatShading = key.flatShading;
    source.useStageInVertexFetch = useStageIn;
    if (useStageIn) {
      source.vertexDescriptor = stageInSpec;
    }
    source.fetch4SamplerMask = key.fetch4SamplerMask;
    source.x8AlphaOneTextureMask = key.x8AlphaOneTextureMask;
    source.floatRtOneFillPacked = key.floatRtOneFillPacked;
    source.sampledDepthTextureMask = key.sampledDepthTextureMask;
    source.shadowCompareMask = key.shadowCompareMask;
    source.samplerLodBias = key.samplerLodBias;
    source.vsDirectBankedFloat = key.vsDirectBankedFloat;
    source.psDirectBankedFloat = key.psDirectBankedFloat;
    source.halfSampleSafeMask = key.halfSampleSafeMask;
    source.ps1ProjectedDivisorPacked = key.ps1ProjectedDivisorPacked;
    source.fragmentlessDepthOnly = key.fragmentlessDepthOnly;
    source.multisampleMaskActive = key.multisampleMaskActive;
    if (activeFusedSubpassActive_) {
      source.fusedTileInputSamplers = key.fusedTileInputSamplers;
      source.fusedTileLogicalSlots = key.fusedTileLogicalSlots;
    }
    return source;
  };
  if (crossCertifyCapture_ != nullptr) {
    lastBoundCrossShaderCtx_ = buildShaderSourceContext();
    lastBoundCrossShaderCtxValid_ = true;
    lastBoundCrossFastMath_ = !util::generated::usesStrictFloatEmulation(
        static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation));
  }
  metal_base::MtlRenderPipelineRef pso{};
  metal_base::MtlRenderPipelineHandle builtPso{};
  auto& l0Slot = fastPsoL0_[probeKey.hash & (kFastPsoL0Slots - 1u)];
  if (l0Slot.psoHandle != kNullObjHandle && l0Slot.key == probeKey) {
    if (psoCacheDiagnosticsEnabled_)
      perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Hit);
    if (countersEnabled_) perf::countPipelineCacheHit(perf::PipelineKind::Draw);
    pso = metal_base::MtlRenderPipelineRef{l0Slot.psoHandle};
  } else if (auto* cachedPso = localPsoCache_.find(probeKey)) {
    if (psoCacheDiagnosticsEnabled_)
      perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Hit);
    if (countersEnabled_) perf::countPipelineCacheHit(perf::PipelineKind::Draw);
    pso = metal_base::MtlRenderPipelineRef{cachedPso->handle};
    l0Slot.key = probeKey;
    l0Slot.psoHandle = pso.handle;
  } else {
    builtPso = cache.findCachedDrawPipeline(key);
    if (!builtPso) {
      auto source =
          crossCertifyCapture_ != nullptr ? lastBoundCrossShaderCtx_ : buildShaderSourceContext();
      auto& archive = queue_.shaderArchive();
      auto device = metal_base::MtlDeviceHandle(queue_.device());
      builtPso =
          cache.getOrBuildDrawPipeline(device, key, std::move(source), &archive.reference()).get();
    }
    if (builtPso) {
      pso = metal_base::MtlRenderPipelineRef{builtPso.handle};
      localPsoCache_.emplace(probeKey, std::move(builtPso));
      l0Slot.key = probeKey;
      l0Slot.psoHandle = pso.handle;
    }
  }
  if (!pso) return logDirectWireFailure(activeSeqId_);
  if (crossCertifyCapture_ != nullptr && lastBoundCrossShaderCtxValid_) {
    crossMemoCtxByPso_[pso.handle] =
        CrossMemoEntry{lastBoundCrossShaderCtx_, lastBoundCrossFastMath_};
  }
  if (activeFusedSubpassActive_) {
    activeBoundPsoTileSamplers_ = probeKey.fusedTileInputSamplers;
    activeBoundPsoTileLogicalSlots_ = probeKey.fusedTileLogicalSlots;
  } else {
    activeBoundPsoTileSamplers_.fill(0xffu);
    activeBoundPsoTileLogicalSlots_.fill(0xffu);
  }
  outPso = pso;
  return true;
}

}  // namespace dxmt9::direct_wire
