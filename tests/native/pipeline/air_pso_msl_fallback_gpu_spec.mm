#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/core.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "pipeline/archive/dxmt9_shader_archive.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/ir/dxmt9_ffp_ir_lower.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace dxmt9::air;
using namespace dxmt9::core;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::ir;

namespace {

[[noreturn]] void fail(std::string msg) {
  throw std::runtime_error(std::move(msg));
}

void check(bool cond, std::string_view msg) {
  if (!cond) {
    fail(std::string(msg));
  }
}

constexpr u32 makeVersionToken(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | (major << 8) | minor;
}
constexpr u32 makeInst(u32 op, u32 operandCount, u32 control = 0u) {
  return (op & 0xffffu) | ((control & 0xffu) << 16) | ((operandCount & 0xfu) << 24);
}
constexpr u32 makeDcl(u32 usage, u32 usageIndex, u32 texType = 2u) {
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16) | ((texType & 0xfu) << 27);
}
constexpr u32 makeDst(u32 regType, u32 regNum, u32 mask = 0xfu, u32 resultMod = 0u) {
  return (1u << 31) | ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11) |
         (regNum & 0x7ffu) | ((mask & 0xfu) << 16) | ((resultMod & 0xfu) << 20);
}
constexpr u32 makeSrc(u32 regType, u32 regNum, u32 swizzle = 0xe4u, u32 srcMod = 0u) {
  return (1u << 31) | ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11) |
         (regNum & 0x7ffu) | ((swizzle & 0xffu) << 16) | ((srcMod & 0xfu) << 24);
}

void emitDef(std::vector<u32>& out, u32 regIdx, float x, float y, float z, float w) {
  out.push_back(makeInst(kD3DSIO_DEF, 5u));
  out.push_back(makeDst(kD3DSPR_CONST, regIdx));
  out.push_back(std::bit_cast<u32>(x));
  out.push_back(std::bit_cast<u32>(y));
  out.push_back(std::bit_cast<u32>(z));
  out.push_back(std::bit_cast<u32>(w));
}

ShaderRef makeShaderRef(u64 hash, const std::vector<u32>& words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  code.bytes.assign(first, first + words.size() * sizeof(u32));
  code.hash = hash;
  return ShaderRef::makeBytecode(hash, std::move(code));
}

struct PosVertex {
  float pos[4];
};

struct alignas(16) HostProgVsFixup {
  float clipPlanes[6][4]{};
  float halfPixelFixup[2]{0.0f, 0.0f};
  u32 clipPlaneMask = 0u;
  float pointSize = 1.0f;
  float pointSizeMin = 1.0f;
  float pointSizeMax = 64.0f;
  float _pad0 = 0.0f;
  float _pad1 = 0.0f;
};

struct alignas(16) HostFfpPsConsts {
  float textureFactor[4]{1.0f, 1.0f, 1.0f, 1.0f};
  float stageConstants[8][4]{};
  float alphaRef = 0.5f;
  float fogStart = 0.2f;
  float fogEnd = 0.8f;
  float fogDensity = 1.5f;
  u32 alphaTestEnable = 0u;
  u32 alphaTestFunc = 0u;
  u32 fogMode = 0u;
  u32 fogSource = 0u;
  float bumpEnvMat[8][4]{};
  float bumpEnvLum[8][2]{};
  float fogColor[4]{0.0f, 0.0f, 0.0f, 1.0f};
};

struct HostDrawVolatile {
  std::int32_t vertexBaseIndex = 0;
  u32 vertexStreamOffset = 0u;
  u32 vertexStreamStride = sizeof(PosVertex);
  u32 vsBoolMask = 0u;
  u32 streamInstanceDivisors[16]{};
};

struct HostFsVolatile {
  u32 alphaTest = 0u;
  float alphaRef = 0.5f;
  u32 sampleMask = 0xffffffffu;
  u32 psBoolMask = 0u;
};

struct alignas(16) HostVsConsts {
  float vsFloatConst[256][4]{};
  std::int32_t vsIntConst[16][4]{};
  u32 vsBoolConst[16]{};
};

struct alignas(16) HostPsConsts {
  float psFloatConst[224][4]{};
  std::int32_t psIntConst[16][4]{};
  u32 psBoolConst[16]{};
};

dxmt9::metal_base::MtlLibraryHandle buildStageInAirVertexLibrary(
    dxmt9::metal_base::MtlDeviceRef& mtlDev, const ShaderRef& vsRef) {
  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = vsRef;
  ctx.useStageInVertexFetch = true;
  ctx.isPointPrimitive = false;
  ctx.vertexDecl.elements = {{0u, 0u, 3u, 0u, 0u, 0u}};
  ctx.vertexDecl.streams[0].stride = sizeof(PosVertex);
  ctx.vertexDescriptor.attributeCount = 1u;
  ctx.vertexDescriptor.attributes[0] = dxmt9::shaders::VertexAttributeDesc{
      0u, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, 0u};
  ctx.vertexDescriptor.layoutCount = 1u;
  ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
      1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(PosVertex), 1u};

  const auto vsDec = dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(vsRef, true, ctx);
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);
  lowerRuntimeAbi(vsIr, &vsDec, ctx);
  const auto vr = verifyIr(vsIr);
  check(vr.has_value(), "stage-in VS IR invalid: " + (vr ? "" : vr.error().message));
  const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
  check(vsAir.has_value(), "stage-in VS AIR emit failed: " + (vsAir ? "" : vsAir.error()));
  auto lib = dxmt9::shaders::makeLibraryFromData(mtlDev, vsAir->metallibBytes);
  check(bool(lib), "newLibraryWithData must succeed for stage-in AIR vertex library");
  return lib;
}

dxmt9::pipeline::ShaderVariantKey makeBaseKey(u32 colorFormat, u32 depthFormat = 0u,
                                              u32 sampleCount = 1u,
                                              bool fragmentless = false) {
  dxmt9::pipeline::ShaderVariantKey key{};
  key.vsIdentityHash = 0xfeed0001u;
  key.psIdentityHash = fragmentless ? 0u : 0xfeed0002u;
  key.airBackend = true;
  key.useStageInVertexFetch = false;
  key.sampleCount = sampleCount;
  key.fragmentlessDepthOnly = fragmentless;
  key.colorFormats[0] = colorFormat;
  key.depthFormat = depthFormat;
  key.blend[0].colorWriteMask = colorFormat != 0u ? 0xfu : 0u;
  dxmt9::pipeline::finalizeShaderVariantKeyHash(key);
  return key;
}

std::array<std::uint8_t, 8 * 8 * 4> renderQuad(id<MTLDevice> dev, id<MTLCommandQueue> q,
                                               id<MTLRenderPipelineState> pso) {
  constexpr NSUInteger kSize = 8u;
  auto* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                width:kSize
                                                               height:kSize
                                                            mipmapped:NO];
  td.storageMode = MTLStorageModeShared;
  td.usage = MTLTextureUsageRenderTarget;
  id<MTLTexture> rt = [dev newTextureWithDescriptor:td];
  check(rt != nil, "render target allocation failed");

  constexpr std::array<PosVertex, 6> kQuad = {{
      {{-1.0f, -1.0f, 0.5f, 1.0f}},
      {{1.0f, -1.0f, 0.5f, 1.0f}},
      {{-1.0f, 1.0f, 0.5f, 1.0f}},
      {{-1.0f, 1.0f, 0.5f, 1.0f}},
      {{1.0f, -1.0f, 0.5f, 1.0f}},
      {{1.0f, 1.0f, 0.5f, 1.0f}},
  }};
  id<MTLBuffer> vb = [dev newBufferWithBytes:kQuad.data()
                                      length:sizeof(kQuad)
                                     options:MTLResourceStorageModeShared];
  HostVsConsts vsC{};
  HostPsConsts psC{};
  id<MTLBuffer> vsBuf = [dev newBufferWithBytes:&vsC
                                         length:sizeof(vsC)
                                        options:MTLResourceStorageModeShared];
  id<MTLBuffer> psBuf = [dev newBufferWithBytes:&psC
                                         length:sizeof(psC)
                                        options:MTLResourceStorageModeShared];
  check(vb && vsBuf && psBuf, "buffer allocation failed");

  HostProgVsFixup vsFixup{};
  HostFfpPsConsts ffpPs{};
  HostDrawVolatile dv{};
  HostFsVolatile fsv{};

  MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
  rp.colorAttachments[0].texture = rt;
  rp.colorAttachments[0].loadAction = MTLLoadActionClear;
  rp.colorAttachments[0].storeAction = MTLStoreActionStore;
  rp.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);

  id<MTLCommandBuffer> cb = [q commandBuffer];
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
  [enc setRenderPipelineState:pso];
  [enc setVertexBuffer:vsBuf offset:0 atIndex:0];
  [enc setVertexBuffer:vb offset:0 atIndex:1];
  [enc setVertexBytes:&vsFixup length:sizeof(vsFixup) atIndex:3];
  [enc setVertexBytes:&dv length:sizeof(dv) atIndex:5];
  [enc setFragmentBuffer:psBuf offset:0 atIndex:0];
  [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:3];
  [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
  [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  check(cb.status == MTLCommandBufferStatusCompleted && !cb.error,
        "GPU draw with MSL-fallback PSO failed");

  std::array<std::uint8_t, 8 * 8 * 4> pixels{};
  [rt getBytes:pixels.data()
      bytesPerRow:kSize * 4u
       fromRegion:MTLRegionMake2D(0, 0, kSize, kSize)
      mipmapLevel:0];
  return pixels;
}

}  // namespace

int main() {
  @autoreleasepool {
    try {
      ::unsetenv("DXMT9_SHADER_AIR_BACKEND");
      id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
      check(dev != nil, "MTLCreateSystemDefaultDevice returned nil");
      id<MTLCommandQueue> q = [dev newCommandQueue];
      check(q != nil, "newCommandQueue returned nil");
      dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};
      dxmt9::metal_base::MtlDeviceHandle mtlDevHandle(mtlDev);

      // Minimal SM3 clip-space pass-through VS + constant-color PS (0.25, 0.50, 0.75, 1.0).
      const std::vector<u32> vsWords = {
          makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
          makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
          makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 0u),
          makeSrc(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_END, 0u),
      };
      std::vector<u32> psWords = {makeVersionToken(false, 3u, 0u)};
      emitDef(psWords, 0u, 0.25f, 0.50f, 0.75f, 1.0f);
      psWords.push_back(makeInst(kD3DSIO_MOV, 2u));
      psWords.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
      psWords.push_back(makeSrc(kD3DSPR_CONST, 0u));
      psWords.push_back(makeInst(kD3DSIO_END, 0u));

      const ShaderRef vsRef = makeShaderRef(0x9a000001u, vsWords);
      const ShaderRef psRef = makeShaderRef(0x9a000002u, psWords);

      // Real Direct AIR vertex library compiled with [[stage_in]] that passes newLibraryWithData:
      // but fails MTL4Compiler linking against a RawBufferPull pipeline with no vertex descriptor.
      auto vsStageInLib = buildStageInAirVertexLibrary(mtlDev, vsRef);

      dxmt9::drawshader::ShaderSourceContext ctxRawPull{};
      ctxRawPull.vertexShader = vsRef;
      ctxRawPull.pixelShader = psRef;
      ctxRawPull.useStageInVertexFetch = false;
      ctxRawPull.isPointPrimitive = false;
      ctxRawPull.vertexDecl.elements = {{0u, 0u, 3u, 0u, 0u, 0u}};
      ctxRawPull.vertexDecl.streams[0].stride = sizeof(PosVertex);

      dxmt9::pipeline::Cache cache{};
      cache.setAirPsoStageLibraryOverrideForTest(vsStageInLib, {});

      const auto fails0 = dxmt9::perf::test::snapshotPipelineBuildFailures();

      // 1. Programmable SM3 VS+PS AIR PSO fail -> MSL recovery + pixel correctness check.
      const auto keyRawPull = makeBaseKey(static_cast<u32>(MTLPixelFormatRGBA8Unorm));
      auto pso1 = cache.getOrBuildDrawPipeline(mtlDevHandle, keyRawPull, ctxRawPull, nullptr).get();
      check(bool(pso1), "case 1: AIR PSO fail must recover via MSL fallback");

      const auto stats1 = cache.stageCacheStatsForTest();
      const auto fails1 = dxmt9::perf::test::snapshotPipelineBuildFailures();
      check(stats1.airPsoMslFallbackAttempts == 1u && stats1.airPsoMslFallbackSuccesses == 1u,
            "case 1: expected 1 fallback attempt and 1 success");
      check(stats1.mslFallbackLibraryMisses == 2u,
            "case 1: expected 2 MSL fallback library misses (VS + FS)");
      check(fails1.draw == fails0.draw && fails1.pso == fails0.pso &&
                fails1.library == fails0.library,
            "case 1: recovered fallback must not increment pipeline failure counters");
      check(fails1.airPsoMslFallback == fails0.airPsoMslFallback + 1u &&
                fails1.airPsoMslFallbackRecovered == fails0.airPsoMslFallbackRecovered + 1u,
            "case 1: perf counters must record fallback attempt and recovery");

      id<MTLRenderPipelineState> mtlPso1 =
          (__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(pso1.handle);
      const auto pixels = renderQuad(dev, q, mtlPso1);
      for (std::size_t i = 0u; i < pixels.size(); i += 4u) {
        check(std::abs(static_cast<int>(pixels[i + 0u]) - 64) <= 2 &&
                  std::abs(static_cast<int>(pixels[i + 1u]) - 128) <= 2 &&
                  std::abs(static_cast<int>(pixels[i + 2u]) - 191) <= 2 &&
                  pixels[i + 3u] == 255u,
              "case 1: rendered pixel mismatch after MSL PSO fallback");
      }

      // 2. Cache-hit reuse after recovery.
      auto cached1 = cache.findCachedDrawPipeline(keyRawPull);
      auto pso1Again =
          cache.getOrBuildDrawPipeline(mtlDevHandle, keyRawPull, ctxRawPull, nullptr).get();
      check(cached1.handle == pso1.handle && pso1Again.handle == pso1.handle,
            "case 2: recovered PSO must stay cached and reuse same handle");
      const auto stats2 = cache.stageCacheStatsForTest();
      check(stats2.airPsoMslFallbackAttempts == 1u && stats2.mslFallbackLibraryMisses == 2u,
            "case 2: cache hit must not retry fallback or recompile MSL libraries");

      // 3. Second PSO variant sharing the same failing AIR shader pair hits MSL library cache.
      auto keyRawPullBlend = keyRawPull;
      keyRawPullBlend.blend[0].blendingEnabled = true;
      dxmt9::pipeline::finalizeShaderVariantKeyHash(keyRawPullBlend);
      auto pso3 =
          cache.getOrBuildDrawPipeline(mtlDevHandle, keyRawPullBlend, ctxRawPull, nullptr).get();
      check(bool(pso3), "case 3: blended variant must recover via MSL fallback");
      const auto stats3 = cache.stageCacheStatsForTest();
      check(stats3.airPsoMslFallbackAttempts == 2u && stats3.airPsoMslFallbackSuccesses == 2u &&
                stats3.mslFallbackLibraryHits >= 2u && stats3.mslFallbackLibraryMisses == 2u,
            "case 3: second variant must reuse cached VS+FS MSL fallback libraries");

      // 4. FFP VS+PS AIR PSO fail -> MSL recovery.
      FfpVertexKey vk{};
      vk.hash = 0x9b000001u;
      FfpPixelKey pk{};
      pk.hash = 0x9b000002u;
      pk.stages[0].colorOp = static_cast<u32>(TextureOp::SelectArg1);
      pk.stages[0].colorArg1 = 0u;  // DIFFUSE
      pk.stages[0].alphaOp = static_cast<u32>(TextureOp::SelectArg1);
      pk.stages[0].alphaArg1 = 0u;
      dxmt9::drawshader::ShaderSourceContext ctxFfp{};
      ctxFfp.vertexShader = ShaderRef::makeFfpVertex(vk.hash, vk);
      ctxFfp.pixelShader = ShaderRef::makeFfpPixel(pk.hash, pk);
      ctxFfp.useStageInVertexFetch = false;
      ctxFfp.isPointPrimitive = false;
      ctxFfp.vertexDecl.fvf = 0x0002u /* D3DFVF_XYZ */ | 0x0040u /* D3DFVF_DIFFUSE */;
      ctxFfp.vertexDecl.streams[0].stride = 16u;
      auto keyFfp = makeBaseKey(static_cast<u32>(MTLPixelFormatRGBA8Unorm));
      keyFfp.vsIdentityHash = vk.hash;
      keyFfp.psIdentityHash = pk.hash;
      keyFfp.fvf = ctxFfp.vertexDecl.fvf;
      dxmt9::pipeline::finalizeShaderVariantKeyHash(keyFfp);
      auto pso4 = cache.getOrBuildDrawPipeline(mtlDevHandle, keyFfp, ctxFfp, nullptr).get();
      check(bool(pso4), "case 4: FFP AIR PSO fail must recover via MSL fallback");
      const auto stats4 = cache.stageCacheStatsForTest();
      check(stats4.airPsoMslFallbackAttempts == 3u && stats4.airPsoMslFallbackSuccesses == 3u,
            "case 4: FFP recovery must increment fallback attempt and success");

      // 5. Fragmentless depth-only AIR PSO fail -> MSL recovery.
      auto ctxDepth = ctxRawPull;
      ctxDepth.fragmentlessDepthOnly = true;
      auto keyDepth =
          makeBaseKey(0u, static_cast<u32>(MTLPixelFormatDepth32Float), 1u, /*fragmentless=*/true);
      auto pso5 = cache.getOrBuildDrawPipeline(mtlDevHandle, keyDepth, ctxDepth, nullptr).get();
      check(bool(pso5), "case 5: fragmentless depth-only AIR PSO fail must recover via MSL");
      const auto stats5 = cache.stageCacheStatsForTest();
      check(stats5.airPsoMslFallbackAttempts == 4u && stats5.airPsoMslFallbackSuccesses == 4u,
            "case 5: fragmentless recovery must increment fallback attempt and success");

      // 6. Negative control: unbuildable sampleCount=64 fails both AIR and MSL PSO creation.
      const auto failsBeforeNeg = dxmt9::perf::test::snapshotPipelineBuildFailures();
      const auto statsBeforeNeg = cache.stageCacheStatsForTest();
      auto keyBad = makeBaseKey(static_cast<u32>(MTLPixelFormatRGBA8Unorm), 0u, /*sampleCount=*/64u);
      auto pso6 = cache.getOrBuildDrawPipeline(mtlDevHandle, keyBad, ctxRawPull, nullptr).get();
      check(!pso6, "case 6: sampleCount=64 must fail both AIR and MSL PSO creation");
      const auto stats6 = cache.stageCacheStatsForTest();
      const auto fails6 = dxmt9::perf::test::snapshotPipelineBuildFailures();
      check(stats6.airPsoMslFallbackAttempts == statsBeforeNeg.airPsoMslFallbackAttempts + 1u &&
                stats6.airPsoMslFallbackSuccesses == statsBeforeNeg.airPsoMslFallbackSuccesses,
            "case 6: failed MSL retry must increment attempts without incrementing successes");
      check(fails6.pso == failsBeforeNeg.pso + 1u && fails6.draw == failsBeforeNeg.draw + 1u,
            "case 6: failed MSL retry must increment pipeline_build_fail_pso and draw");

      // 7. Healthy AIR path after clearing override must not trigger fallback.
      cache.setAirPsoStageLibraryOverrideForTest({}, {});
      const auto statsBeforeHealthy = cache.stageCacheStatsForTest();
      auto keyHealthy = makeBaseKey(static_cast<u32>(MTLPixelFormatBGRA8Unorm));
      auto pso7 =
          cache.getOrBuildDrawPipeline(mtlDevHandle, keyHealthy, ctxRawPull, nullptr).get();
      check(bool(pso7), "case 7: healthy AIR PSO must succeed after clearing override");
      const auto stats7 = cache.stageCacheStatsForTest();
      check(stats7.airPsoMslFallbackAttempts == statsBeforeHealthy.airPsoMslFallbackAttempts,
            "case 7: healthy AIR PSO must not invoke MSL fallback");

      cache.shutdown();
      std::cout << "air-pso-msl-fallback-gpu-spec: PASS\n";
      return 0;
    } catch (const std::exception& e) {
      std::cerr << "air-pso-msl-fallback-gpu-spec FAILED: " << e.what() << "\n";
      return 1;
    }
  }
}
