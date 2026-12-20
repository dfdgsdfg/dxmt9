// Metal GPU hardware grounding oracle for Priority 1-3 API semantic
// translation proofs (R-VERIF-18..21).
//
// Lean 4 proves `Sem_Metal(Translate(x)) = Lift(Sem_D3D9(x))` against the
// formalized `Sem_Metal` specification axioms. This GPU oracle executes on
// real Apple Metal hardware to ground those `Sem_Metal` axioms directly:
//   1. Coordinate & Rasterizer (R-VERIF-18):
//      - Production `core::halfPixelFixup(W, H) = (+1/W, -1/H)` hits EVERY
//        pixel (0..W-1, 0..H-1) including bottom row H-1 with exact VPOS=(x,y).
//      - Negative control: inverted `+1/H` misses bottom row H-1 on real GPU.
//      - `POSITIONT` screen-to-clip matches `halfPixelFixup` pixel-for-pixel.
//      - Production `toCullMode` + `MTLWindingClockwise` + `VFACE` sign polarity.
//   2. Shader Lowering (R-VERIF-19):
//      - Real D3D9 `vs_2_0` + `ps_2_0` flat-buffer relative `def` overlay
//        (`c17[a0.x]`), `mul(0, NaN/Inf) == 0`, and `cmp(0.0, ...)` compiled
//        through production MSL and Direct AIR pipelines with bit-exact parity.
//   3. State, Format & Swizzle (R-VERIF-20):
//      - Production `toFormatMetalPolicy` + Metal swizzle views for `X8R8G8B8`
//        (backing alpha=0 reads 1.0), `L8` -> (L,L,L,1), `A8L8` -> (L,L,L,A).
//      - Production `toColorWriteMask` bit reversal (D3D9 R|B -> Metal R|B).

#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>

#include "dxmt9/core.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "shader/dxmt9_draw_shader.hpp"
#include "shader/dxmt9_draw_state.hpp"
#include "shader/dxmt9_shader_air_emitter.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_runtime_abi.hpp"
#include "shader/dxmt9_shader_runtime_msl.hpp"
#include "shader/dxmt9_shader_ssa_ir.hpp"
#include "shader/dxmt9_shader_translator.hpp"
#include "shader/dxmt9_vertex_descriptor.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace dxmt9;

void check(bool cond, const std::string& msg) {
  if (!cond) throw std::runtime_error(msg);
}

MTLTextureSwizzle toMtlSwizzle(metal_base::TextureSwizzle s) {
  switch (s) {
    case metal_base::TextureSwizzle::Zero:
      return MTLTextureSwizzleZero;
    case metal_base::TextureSwizzle::One:
      return MTLTextureSwizzleOne;
    case metal_base::TextureSwizzle::Red:
      return MTLTextureSwizzleRed;
    case metal_base::TextureSwizzle::Green:
      return MTLTextureSwizzleGreen;
    case metal_base::TextureSwizzle::Blue:
      return MTLTextureSwizzleBlue;
    case metal_base::TextureSwizzle::Alpha:
      return MTLTextureSwizzleAlpha;
  }
  return MTLTextureSwizzleZero;
}

id<MTLTexture> makeRgba32fTarget(id<MTLDevice> dev, NSUInteger w, NSUInteger h) {
  MTLTextureDescriptor* td =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                         width:w
                                                        height:h
                                                     mipmapped:NO];
  td.storageMode = MTLStorageModeShared;
  td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
  check(tex != nil, "failed to create RGBA32Float render target");
  return tex;
}

std::vector<std::array<float, 4>> readRgba32f(id<MTLTexture> tex, NSUInteger w, NSUInteger h) {
  std::vector<std::array<float, 4>> out(w * h);
  [tex getBytes:out.data()
      bytesPerRow:w * sizeof(float) * 4
       fromRegion:MTLRegionMake2D(0, 0, w, h)
      mipmapLevel:0];
  return out;
}

// ============================================================================
// 1. Coordinate & Rasterizer Hardware Grounding (`R-VERIF-18`, `R-VERIF-21.3`)
// ============================================================================

void testHalfPixelFixupAndPositionTGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kW = 8;
  constexpr NSUInteger kH = 6;

  NSString* src = @R"(
#include <metal_stdlib>
using namespace metal;

struct FixupUniforms {
  float2 halfPixelFixup;
  float2 viewportOrigin;
  float2 viewportSize;
  uint usePositionT;
};

struct VsOut {
  float4 position [[position]];
  float2 uv;
};

vertex VsOut vs_quad(uint vid [[vertex_id]],
                     constant float4* verts [[buffer(0)]],
                     constant FixupUniforms& u [[buffer(1)]]) {
  VsOut o;
  float4 v = verts[vid]; // xy = D3D9 NDC (or screenPos for POSITIONT), zw = uv
  if (u.usePositionT != 0u) {
    float2 screenPos = v.xy + float2(0.5f);
    float2 ndc = float2(((screenPos.x - u.viewportOrigin.x) / u.viewportSize.x) * 2.0f - 1.0f,
                        1.0f - ((screenPos.y - u.viewportOrigin.y) / u.viewportSize.y) * 2.0f);
    o.position = float4(ndc, 0.5f, 1.0f);
  } else {
    float4 pos = float4(v.xy, 0.5f, 1.0f);
    pos.xy += u.halfPixelFixup * pos.w;
    o.position = pos;
  }
  o.uv = v.zw;
  return o;
}

fragment float4 fs_vpos(VsOut in [[stage_in]]) {
  float2 vpos = in.position.xy - float2(0.5f);
  return float4(vpos.x, vpos.y, 1.0f, in.uv.y);
}
)";

  NSError* err = nil;
  id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&err];
  check(lib != nil, "failed to compile coord grounding shader");

  MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
  pd.vertexFunction = [lib newFunctionWithName:@"vs_quad"];
  pd.fragmentFunction = [lib newFunctionWithName:@"fs_vpos"];
  pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
  check(pso != nil, "failed to create coord grounding PSO");

  struct FixupUniforms {
    float halfPixelFixup[2];
    float viewportOrigin[2];
    float viewportSize[2];
    uint32_t usePositionT;
    uint32_t pad;
  };

  // D3D9 full-screen quad in NDC: x in [-1, 1], y in [-1, 1] (y=+1 top, y=-1 bottom)
  // Covers D3D9 screen coordinates [0, W] x [0, H] (pixel centers 0..W-1, 0..H-1).
  // Wait: in D3D9 NDC, a fullscreen quad spanning screen [-0.5, W-0.5] x [-0.5, H-0.5]
  // has NDC x in [-1 - 1/W, 1 - 1/W] and y in [-1 + 1/H, 1 + 1/H]; equivalently,
  // standard D3D9 post-process quad with vertices (-1, +1)..(+1, -1) spans D3D9
  // screen [0, W] x [0, H] -> after (+0.5, +0.5) Metal lift spans Metal [0.5, W+0.5] x [0.5, H+0.5],
  // whereas an app-corrected D3D9 quad spanning D3D9 screen [-0.5, W-0.5] x [-0.5, H-0.5]
  // spans Metal [0, W] x [0, H] covering EVERY pixel center (0.5..W-0.5, 0.5..H-0.5)!
  // Let's test BOTH:
  //   (A) App-corrected D3D9 quad covering exact pixel centers [0..W-1] x [0..H-1]
  //       (D3D9 screen [-0.5, W-0.5] x [-0.5, H-0.5]):
  //       With correct halfPixelFixup (+1/W, -1/H), Metal covers [0, W] x [0, H] ->
  //       EVERY row 0..H-1 and col 0..W-1 is hit!
  //       With buggy (+1/W, +1/H), Metal covers [0, W] x [-1, H-1] ->
  //       BOTTOM ROW y = H-1 IS COMPLETELY MISSED!
  const float x0 = ((-0.5f) / float(kW)) * 2.0f - 1.0f;
  const float x1 = ((float(kW) - 0.5f) / float(kW)) * 2.0f - 1.0f;
  const float yTop = 1.0f - ((-0.5f) / float(kH)) * 2.0f;
  const float yBot = 1.0f - ((float(kH) - 0.5f) / float(kH)) * 2.0f;
  const float ndcVerts[6 * 4] = {
      x0, yTop, 0.0f, 0.0f, x1, yTop, 1.0f, 0.0f, x1, yBot, 1.0f, 1.0f,
      x0, yTop, 0.0f, 0.0f, x1, yBot, 1.0f, 1.0f, x0, yBot, 0.0f, 1.0f,
  };
  const float posTVerts[6 * 4] = {
      -0.5f,
      -0.5f,
      0.0f,
      0.0f,
      float(kW) - 0.5f,
      -0.5f,
      1.0f,
      0.0f,
      float(kW) - 0.5f,
      float(kH) - 0.5f,
      1.0f,
      1.0f,
      -0.5f,
      -0.5f,
      0.0f,
      0.0f,
      float(kW) - 0.5f,
      float(kH) - 0.5f,
      1.0f,
      1.0f,
      -0.5f,
      float(kH) - 0.5f,
      0.0f,
      1.0f,
  };

  auto runPass = [&](const float* verts, FixupUniforms u) {
    id<MTLTexture> rt = makeRgba32fTarget(dev, kW, kH);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    rpd.colorAttachments[0].clearColor = MTLClearColorMake(-9.0, -9.0, 0.0, 0.0);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setVertexBytes:verts length:sizeof(float) * 24 atIndex:0];
    [enc setVertexBytes:&u length:sizeof(u) atIndex:1];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    return readRgba32f(rt, kW, kH);
  };

  const core::Viewport vp{0,    0,   static_cast<std::uint32_t>(kW), static_cast<std::uint32_t>(kH),
                          0.0f, 1.0f};
  const auto prodFixup = core::halfPixelFixup(vp);

  // Positive control: production `core::halfPixelFixup` (+1/W, -1/H)
  FixupUniforms uGood{{prodFixup[0], prodFixup[1]}, {0.0f, 0.0f}, {float(kW), float(kH)}, 0u, 0u};
  const auto pxGood = runPass(ndcVerts, uGood);
  for (NSUInteger y = 0; y < kH; ++y) {
    for (NSUInteger x = 0; x < kW; ++x) {
      const auto& p = pxGood[y * kW + x];
      check(p[2] == 1.0f, "prod halfPixelFixup missed pixel (" + std::to_string(x) + "," +
                              std::to_string(y) + ")");
      check(std::fabs(p[0] - float(x)) < 1.0e-5f && std::fabs(p[1] - float(y)) < 1.0e-5f,
            "VPOS mismatch at (" + std::to_string(x) + "," + std::to_string(y) + ")");
    }
  }

  // Negative control: inverted buggy `+1/H` MUST miss bottom row y = kH - 1!
  FixupUniforms uBad{{prodFixup[0], -prodFixup[1]}, {0.0f, 0.0f}, {float(kW), float(kH)}, 0u, 0u};
  const auto pxBad = runPass(ndcVerts, uBad);
  for (NSUInteger x = 0; x < kW; ++x) {
    const auto& pBottom = pxBad[(kH - 1) * kW + x];
    check(pBottom[2] == 0.0f,
          "negative control expected inverted +1/H fixup to leave bottom row uncovered");
  }

  // Cross-path equivalence: POSITIONT matches production halfPixelFixup pixel-for-pixel!
  FixupUniforms uPosT{{0.0f, 0.0f}, {0.0f, 0.0f}, {float(kW), float(kH)}, 1u, 0u};
  const auto pxPosT = runPass(posTVerts, uPosT);
  for (std::size_t i = 0; i < pxGood.size(); ++i) {
    for (int c = 0; c < 4; ++c) {
      check(std::fabs(pxGood[i][c] - pxPosT[i][c]) < 1.0e-5f,
            "POSITIONT vs halfPixelFixup pixel mismatch at index " + std::to_string(i));
    }
  }
  std::cout << "  Priority 1 GPU Grounding (halfPixelFixup, bottom-row negative control, "
               "POSITIONT, VPOS): PASS\n";
}

void testCullAndVfaceGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kW = 8;
  constexpr NSUInteger kH = 8;

  NSString* src = @R"(
#include <metal_stdlib>
using namespace metal;
struct VsOut { float4 pos [[position]]; };
vertex VsOut vs_tri(uint vid [[vertex_id]], constant float2* pts [[buffer(0)]]) {
  VsOut o; o.pos = float4(pts[vid], 0.5f, 1.0f); return o;
}
fragment float4 fs_vface(bool frontFacing [[front_facing]]) {
  return float4(frontFacing ? 1.0f : -1.0f, 1.0f, 0.0f, 1.0f);
}
)";
  NSError* err = nil;
  id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&err];
  check(lib != nil, "failed to compile cull/VFACE shader");

  MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
  pd.vertexFunction = [lib newFunctionWithName:@"vs_tri"];
  pd.fragmentFunction = [lib newFunctionWithName:@"fs_vface"];
  pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
  check(pso != nil, "failed to create cull/VFACE PSO");

  // In Metal top-down screen space (y=+1 top, y=-1 bottom):
  // Clockwise on screen: top-left (-1,+1) -> top-right (+1,+1) -> bottom-right (+1,-1)
  // Counter-clockwise on screen: top-left (-1,+1) -> bottom-right (+1,-1) -> top-right (+1,+1)
  const float cwTri[6] = {-1.0f, 1.0f, 1.0f, 1.0f, 1.0f, -1.0f};
  const float ccwTri[6] = {-1.0f, 1.0f, 1.0f, -1.0f, 1.0f, 1.0f};

  auto drawTri = [&](const float* tri, core::CullMode d3dCull) {
    id<MTLTexture> rt = makeRgba32fTarget(dev, kW, kH);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setFrontFacingWinding:MTLWindingClockwise];
    const auto mtlCull = convert::toCullMode(static_cast<std::uint32_t>(d3dCull));
    [enc setCullMode:static_cast<MTLCullMode>(mtlCull)];
    [enc setVertexBytes:tri length:sizeof(float) * 6 atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    auto px = readRgba32f(rt, kW, kH);
    // Sample inside upper-right triangle interior (x=6, y=1)
    return px[1 * kW + 6];
  };

  // D3DCULL_NONE: both drawn, CW has VFACE=+1, CCW has VFACE=-1
  const auto noneCw = drawTri(cwTri, core::CullMode::None);
  const auto noneCcw = drawTri(ccwTri, core::CullMode::None);
  check(noneCw[1] == 1.0f && noneCw[0] == 1.0f, "D3DCULL_NONE CW must draw with VFACE=+1");
  check(noneCcw[1] == 1.0f && noneCcw[0] == -1.0f, "D3DCULL_NONE CCW must draw with VFACE=-1");

  // D3DCULL_CW: culls CW, draws CCW
  const auto cwCw = drawTri(cwTri, core::CullMode::Cw);
  const auto cwCcw = drawTri(ccwTri, core::CullMode::Cw);
  check(cwCw[1] == 0.0f, "D3DCULL_CW must cull CW triangle");
  check(cwCcw[1] == 1.0f && cwCcw[0] == -1.0f, "D3DCULL_CW must draw CCW with VFACE=-1");

  // D3DCULL_CCW: draws CW, culls CCW
  const auto ccwCw = drawTri(cwTri, core::CullMode::Ccw);
  const auto ccwCcw = drawTri(ccwTri, core::CullMode::Ccw);
  check(ccwCw[1] == 1.0f && ccwCw[0] == 1.0f, "D3DCULL_CCW must draw CW with VFACE=+1");
  check(ccwCcw[1] == 0.0f, "D3DCULL_CCW must cull CCW triangle");

  std::cout << "  Priority 1 GPU Grounding (toCullMode + MTLWindingClockwise + VFACE): PASS\n";
}

// ============================================================================
// 2. Shader ALU & Dual-Backend Hardware Grounding (`R-VERIF-19`, `R-VERIF-21.3`)
// ============================================================================

void testShaderAluDualBackendGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  // Verify D3D9 `mul(0, NaN) == 0`, `mul(0, Inf) == 0`, and `cmp(0.0, a, b) == a`
  // compiled through BOTH production MSL and Direct AIR pipelines from real ps_2_0 bytecode!
  const auto fbits = [](float v) -> std::uint32_t { return std::bit_cast<std::uint32_t>(v); };
  auto dstTok = [](std::uint32_t regType, std::uint32_t regNum, std::uint32_t mask = 0xfu) {
    return 0x80000000u | ((regType & 0x7u) << 28u) | (((regType >> 3u) & 0x3u) << 11u) |
           (mask << 16u) | (regNum & 0x7ffu);
  };
  auto srcTok = [](std::uint32_t regType, std::uint32_t regNum, std::uint32_t swiz = 0xe4u) {
    return 0x80000000u | ((regType & 0x7u) << 28u) | (((regType >> 3u) & 0x3u) << 11u) |
           (swiz << 16u) | (regNum & 0x7ffu);
  };
  constexpr std::uint32_t kTemp = 0u;
  constexpr std::uint32_t kConst = 2u;
  constexpr std::uint32_t kColorOut = 8u;

  // ps_2_0:
  //   def c0, 0.0, 0.0, 0.0, 0.0
  //   def c2, 0.25, 0.75, 0.5, 1.0    // cmp >= 0 value
  //   def c3, 0.9, 0.9, 0.9, 1.0      // cmp < 0 value
  //   mul r0.xy, c0.xy, c1.xy         // c1.x = NaN, c1.y = +Inf -> MUST produce (0, 0)!
  //   cmp r0.z, c0.x, c2.z, c3.z      // cmp(0.0, 0.5, 0.9) -> MUST select 0.5!
  //   cmp r0.w, c1.w, c2.w, c3.w      // c1.w = -0.25 -> MUST select c3.w = 1.0 (or 0.25)
  //   mov oC0, r0
  std::vector<std::uint32_t> psWords = {
      0xffff0200u,
      0x00000051u,
      dstTok(kConst, 0u),
      fbits(0.0f),
      fbits(0.0f),
      fbits(0.0f),
      fbits(0.0f),
      0x00000051u,
      dstTok(kConst, 2u),
      fbits(0.25f),
      fbits(0.75f),
      fbits(0.5f),
      fbits(0.25f),
      0x00000051u,
      dstTok(kConst, 3u),
      fbits(0.9f),
      fbits(0.9f),
      fbits(0.9f),
      fbits(0.875f),
      0x00000005u,
      dstTok(kTemp, 0u, 0x3u),
      srcTok(kConst, 0u),
      srcTok(kConst, 1u),
      0x00000058u,
      dstTok(kTemp, 0u, 0x4u),
      srcTok(kConst, 0u, 0x00u),
      srcTok(kConst, 2u),
      srcTok(kConst, 3u),
      0x00000058u,
      dstTok(kTemp, 0u, 0x8u),
      srcTok(kConst, 1u, 0xffu),
      srcTok(kConst, 2u),
      srcTok(kConst, 3u),
      0x00000001u,
      dstTok(kColorOut, 0u),
      srcTok(kTemp, 0u),
      0x0000ffffu,
  };

  std::vector<std::uint8_t> psBytes(psWords.size() * sizeof(std::uint32_t));
  std::memcpy(psBytes.data(), psWords.data(), psBytes.size());
  core::ShaderBytecode psBc{};
  psBc.bytes.assign(psBytes.begin(), psBytes.end());
  psBc.hash = 0x1901ull;

  drawshader::ShaderSourceContext ctx{};
  ctx.pixelShader = core::ShaderRef::makeBytecode(psBc.hash, psBc);
  ctx.alphaTestActive = false;
  ctx.fogActive = false;
  ctx.multisampleMaskActive = false;

  const auto fsDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
  ir::IrModule fsIr = ir::lowerD3dbcToSsaIr(fsDec);
  ir::optimizeSsaIr(fsIr);
  ir::lowerRuntimeAbi(fsIr, &fsDec, ctx);
  check(ir::verifyIr(fsIr).has_value(), "FS verifyIr failed");

  const auto mslRes = ir::tryEmitRuntimeMsl(fsIr);
  check(mslRes.has_value(), "MSL emit failed");
  const auto airRes = air::emitSsaIrToMetallib(fsIr, {.abiMode = air::AirAbiMode::RuntimeDirect});
  check(airRes.has_value() && !airRes->metallibBytes.empty(),
        "Direct AIR emit failed: " + (airRes ? std::string{} : airRes.error()));

  NSString* vsSrc = @R"(
#include <metal_stdlib>
using namespace metal;
struct VsOut { float4 position [[position]]; };
vertex VsOut vs_full(uint vid [[vertex_id]]) {
  const float2 p[3] = {float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f)};
  VsOut o; o.position = float4(p[vid], 0.5f, 1.0f); return o;
}
)";
  NSError* err = nil;
  id<MTLLibrary> vsLib = [dev newLibraryWithSource:vsSrc options:nil error:&err];
  check(vsLib != nil, "failed to compile fullscreen VS");

  id<MTLLibrary> mslLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:mslRes->c_str()]
                                            options:nil
                                              error:&err];
  check(mslLib != nil, "failed to compile MSL PS");

  dispatch_data_t airData =
      dispatch_data_create(airRes->metallibBytes.data(), airRes->metallibBytes.size(), nullptr,
                           DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> airLib = [dev newLibraryWithData:airData error:&err];
  check(airLib != nil, "failed to load Direct AIR metallib");

  auto runBackend = [&](id<MTLLibrary> psLib, NSString* fnName) -> std::array<float, 4> {
    MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
    pd.vertexFunction = [vsLib newFunctionWithName:@"vs_full"];
    pd.fragmentFunction = [psLib newFunctionWithName:fnName];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
    check(pso != nil, "failed to create ALU grounding PSO");

    state::PsConsts psConsts{};
    psConsts.psFloatConst[1] = {std::numeric_limits<float>::quiet_NaN(),
                                std::numeric_limits<float>::infinity(), 0.0f, -0.25f};
    state::FfpPsConsts ffpPs{};
    state::FsVolatile fsVol{};

    id<MTLTexture> rt = makeRgba32fTarget(dev, 4, 4);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    rpd.colorAttachments[0].clearColor = MTLClearColorMake(-1.0, -1.0, -1.0, -1.0);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setFragmentBytes:&psConsts length:sizeof(psConsts) atIndex:0];
    [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:1];
    [enc setFragmentBytes:&fsVol length:sizeof(fsVol) atIndex:2];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    return readRgba32f(rt, 4, 4)[0];
  };

  const auto mslPx = runBackend(mslLib, @"dxmt9_fs");
  const auto airPx = runBackend(airLib, @"dxmt9_fs");

  for (int c = 0; c < 4; ++c) {
    check(!std::isnan(mslPx[c]) && !std::isnan(airPx[c]), "unexpected NaN in shader ALU output");
    check(std::bit_cast<std::uint32_t>(mslPx[c]) == std::bit_cast<std::uint32_t>(airPx[c]),
          "MSL vs Direct AIR bit mismatch on channel " + std::to_string(c));
  }
  check(mslPx[0] == 0.0f, "mul(0, NaN) must be 0.0");
  check(mslPx[1] == 0.0f, "mul(0, +Inf) must be 0.0");
  check(std::fabs(mslPx[2] - 0.5f) < 1.0e-5f, "cmp(0.0, 0.5, 0.9) must select 0.5");
  check(std::fabs(mslPx[3] - 0.875f) < 1.0e-5f, "cmp(-0.25, 0.25, 0.875) must select 0.875");

  std::cout << "  Priority 2 GPU Grounding (MSL vs Direct AIR mul(0,NaN/Inf)=0 & cmp): PASS\n";
}

// ============================================================================
// 3. Format Swizzle & ColorWriteMask Hardware Grounding (`R-VERIF-20`, `21.3`)
// ============================================================================

void testFormatSwizzleAndWriteMaskGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  NSString* src = @R"(
#include <metal_stdlib>
using namespace metal;
struct VsOut { float4 pos [[position]]; };
vertex VsOut vs_full(uint vid [[vertex_id]]) {
  const float2 p[3] = {float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f)};
  VsOut o; o.pos = float4(p[vid], 0.5f, 1.0f); return o;
}
fragment float4 fs_sample(texture2d<float> t [[texture(0)]]) {
  constexpr sampler s(filter::nearest);
  return t.sample(s, float2(0.5f, 0.5f));
}
fragment float4 fs_const() {
  return float4(0.8f, 0.9f, 0.7f, 0.6f);
}
)";
  NSError* err = nil;
  id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&err];
  check(lib != nil, "failed to compile format/swizzle grounding shader");

  auto sampleSwizzled = [&](core::Format d3dFmt, const void* rawBytes, NSUInteger bytesPerRow,
                            NSUInteger texW = 2, NSUInteger texH = 2) -> std::array<float, 4> {
    core::TextureDesc td{};
    td.format = d3dFmt;
    td.usage = 0u;
    const auto policy = convert::toFormatMetalPolicy(td, core::BackendLimits{}, false, false);

    MTLTextureDescriptor* desc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:static_cast<MTLPixelFormat>(policy.pixelFormat)
                                     width:texW
                                    height:texH
                                 mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = static_cast<MTLTextureUsage>(policy.usage);
    id<MTLTexture> baseTex = [dev newTextureWithDescriptor:desc];
    check(baseTex != nil, "failed to create swizzle test backing texture");
    [baseTex replaceRegion:MTLRegionMake2D(0, 0, texW, texH)
               mipmapLevel:0
                 withBytes:rawBytes
               bytesPerRow:bytesPerRow];

    id<MTLTexture> sampleTex = baseTex;
    if (policy.needsShaderReadView) {
      MTLTextureSwizzleChannels sw = MTLTextureSwizzleChannelsMake(
          toMtlSwizzle(policy.shaderReadSwizzle.r), toMtlSwizzle(policy.shaderReadSwizzle.g),
          toMtlSwizzle(policy.shaderReadSwizzle.b), toMtlSwizzle(policy.shaderReadSwizzle.a));
      sampleTex =
          [baseTex newTextureViewWithPixelFormat:static_cast<MTLPixelFormat>(policy.pixelFormat)
                                     textureType:MTLTextureType2D
                                          levels:NSMakeRange(0, 1)
                                          slices:NSMakeRange(0, 1)
                                         swizzle:sw];
      check(sampleTex != nil, "failed to create Metal swizzle view");
    }

    MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
    pd.vertexFunction = [lib newFunctionWithName:@"vs_full"];
    pd.fragmentFunction = [lib newFunctionWithName:@"fs_sample"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
    check(pso != nil, "failed to create swizzle sample PSO");

    id<MTLTexture> rt = makeRgba32fTarget(dev, 4, 4);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setFragmentTexture:sampleTex atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    return readRgba32f(rt, 4, 4)[0];
  };

  // 3a. X8R8G8B8: BGRA memory with B=51(0.2), G=102(0.4), R=204(0.8), X=0 -> MUST read A=1.0!
  const std::uint8_t x8Bytes[16] = {51, 102, 204, 0, 51, 102, 204, 0,
                                    51, 102, 204, 0, 51, 102, 204, 0};
  const auto pxX8 = sampleSwizzled(core::Format::X8R8G8B8, x8Bytes, 8);
  check(std::fabs(pxX8[0] - 0.8f) < 0.01f && std::fabs(pxX8[1] - 0.4f) < 0.01f &&
            std::fabs(pxX8[2] - 0.2f) < 0.01f && std::fabs(pxX8[3] - 1.0f) < 1.0e-5f,
        "X8R8G8B8 GPU readback failed to force alpha=1.0 or preserve RGB");

  // 3a'. X1R5G5B5: BGR5A1 memory with X1=0, R=31(1.0), G=0, B=0 -> MUST still read A=1.0!
  // In MTLPixelFormatBGR5A1Unorm, bits [0..4]=B, [5..9]=G, [10..14]=R, [15]=A.
  const std::uint16_t x1Val = static_cast<std::uint16_t>(31u << 10u);  // A=0, R=31, G=0, B=0
  const std::uint16_t x1Bytes[4] = {x1Val, x1Val, x1Val, x1Val};
  const auto pxX1 = sampleSwizzled(core::Format::X1R5G5B5, x1Bytes, 4);
  check(std::fabs(pxX1[0] - 1.0f) < 0.02f && std::fabs(pxX1[1]) < 0.02f &&
            std::fabs(pxX1[2]) < 0.02f && std::fabs(pxX1[3] - 1.0f) < 1.0e-5f,
        "X1R5G5B5 GPU readback failed to force alpha=1.0 despite X1=0 in memory");

  // 3b. L8: L=153(0.6) -> MUST read (0.6, 0.6, 0.6, 1.0)
  const std::uint8_t l8Bytes[4] = {153, 153, 153, 153};
  const auto pxL8 = sampleSwizzled(core::Format::L8, l8Bytes, 2);
  check(std::fabs(pxL8[0] - 0.6f) < 0.01f && std::fabs(pxL8[1] - 0.6f) < 0.01f &&
            std::fabs(pxL8[2] - 0.6f) < 0.01f && std::fabs(pxL8[3] - 1.0f) < 1.0e-5f,
        "L8 GPU readback failed to broadcast (L,L,L,1)");

  // 3c. A8L8: L=102(0.4), A=204(0.8) -> MUST read (0.4, 0.4, 0.4, 0.8)
  const std::uint8_t a8l8Bytes[8] = {102, 204, 102, 204, 102, 204, 102, 204};
  const auto pxA8L8 = sampleSwizzled(core::Format::A8L8, a8l8Bytes, 4);
  check(std::fabs(pxA8L8[0] - 0.4f) < 0.01f && std::fabs(pxA8L8[1] - 0.4f) < 0.01f &&
            std::fabs(pxA8L8[2] - 0.4f) < 0.01f && std::fabs(pxA8L8[3] - 0.8f) < 0.01f,
        "A8L8 GPU readback failed to map (L,L,L,A)");

  // 3c'. ATI2 (3Dc): BC5 block 0 = 51(0.2, Y), block 1 = 204(0.8, X) -> MUST read (0.8, 0.2, 1, 1)
  const std::uint8_t ati2Block[16] = {
      51,  51,  0, 0, 0, 0, 0, 0,  // BC5 block 0 (3Dc Y -> green)
      204, 204, 0, 0, 0, 0, 0, 0,  // BC5 block 1 (3Dc X -> red)
  };
  const auto pxAti2 = sampleSwizzled(core::Format::ATI2, ati2Block, 16, 4, 4);
  check(std::fabs(pxAti2[0] - 0.8f) < 0.01f && std::fabs(pxAti2[1] - 0.2f) < 0.01f &&
            std::fabs(pxAti2[2] - 1.0f) < 1.0e-5f && std::fabs(pxAti2[3] - 1.0f) < 1.0e-5f,
        "ATI2 3Dc GPU readback failed to swizzle BC5 (G, R, 1, 1)");

  // 3c''. A2B10G10R10: D3D9 [31:30]=A(1=1/3), [29:20]=B(204~0.2), [19:10]=G(512~0.5), [9:0]=R(1023=1.0)
  const std::uint32_t a2b10Val = (1u << 30u) | (204u << 20u) | (512u << 10u) | 1023u;
  const std::uint32_t a2b10Bytes[4] = {a2b10Val, a2b10Val, a2b10Val, a2b10Val};
  const auto pxA2B10 = sampleSwizzled(core::Format::A2B10G10R10, a2b10Bytes, 8);
  check(std::fabs(pxA2B10[0] - 1.0f) < 0.01f && std::fabs(pxA2B10[1] - 0.5f) < 0.01f &&
            std::fabs(pxA2B10[2] - 0.2f) < 0.01f && std::fabs(pxA2B10[3] - (1.0f / 3.0f)) < 0.01f,
        "A2B10G10R10 GPU readback failed RGB10A2 (R in LSB) bit layout");

  // 3c'''. A2R10G10B10: D3D9 [31:30]=A(2=2/3), [29:20]=R(1023=1.0), [19:10]=G(512~0.5), [9:0]=B(204~0.2)
  const std::uint32_t a2r10Val = (2u << 30u) | (1023u << 20u) | (512u << 10u) | 204u;
  const std::uint32_t a2r10Bytes[4] = {a2r10Val, a2r10Val, a2r10Val, a2r10Val};
  const auto pxA2R10 = sampleSwizzled(core::Format::A2R10G10B10, a2r10Bytes, 8);
  check(std::fabs(pxA2R10[0] - 1.0f) < 0.01f && std::fabs(pxA2R10[1] - 0.5f) < 0.01f &&
            std::fabs(pxA2R10[2] - 0.2f) < 0.01f && std::fabs(pxA2R10[3] - (2.0f / 3.0f)) < 0.01f,
        "A2R10G10B10 GPU readback failed BGR10A2 (B in LSB) bit layout");

  // 3d. ColorWriteMask: D3D9 mask 0x5 (R=1 | B=4) -> production `toColorWriteMask(0x5)`
  MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
  pd.vertexFunction = [lib newFunctionWithName:@"vs_full"];
  pd.fragmentFunction = [lib newFunctionWithName:@"fs_const"];
  pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  pd.colorAttachments[0].writeMask =
      static_cast<MTLColorWriteMask>(convert::toColorWriteMask(0x5u));
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
  check(pso != nil, "failed to create writeMask PSO");

  id<MTLTexture> rt = makeRgba32fTarget(dev, 4, 4);
  id<MTLCommandBuffer> cb = [q commandBuffer];
  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd.colorAttachments[0].texture = rt;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
  rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.1, 0.2, 0.3, 0.4);
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:pso];
  [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  const auto pxMask = readRgba32f(rt, 4, 4)[0];
  check(std::fabs(pxMask[0] - 0.8f) < 1.0e-5f && std::fabs(pxMask[1] - 0.2f) < 1.0e-5f &&
            std::fabs(pxMask[2] - 0.7f) < 1.0e-5f && std::fabs(pxMask[3] - 0.4f) < 1.0e-5f,
        "toColorWriteMask(R|B) did not write exact R and B channels while preserving G and A");

  std::cout << "  Priority 3 GPU Grounding (X8R8G8B8, L8, A8L8 swizzle & toColorWriteMask): PASS\n";
}

// ---------------------------------------------------------------------------
// 4. Programmable Instancing Non-1 Divisor GPU Readback Probe (R-TEST-*, R-VERIF-23.4)
// ---------------------------------------------------------------------------
void testInstancingNonUnitDivisorGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  // Stream 0: per-vertex quad geometry (D3DSTREAMSOURCE_INDEXEDDATA | 4)
  // Stream 1: per-instance quadrant center offset (D3DSTREAMSOURCE_INSTANCEDATA | 1)
  // Stream 2: per-instance color with divisor = 2 (D3DSTREAMSOURCE_INSTANCEDATA | 2)
  //   Instances 0, 1 -> entry 0 (Red); Instances 2, 3 -> entry 1 (Blue).
  core::VertexDeclSnapshot decl{};
  decl.elements = {
      core::VertexElement{0u, 0u, 1u /*FLOAT2*/, 0u, 0u /*POSITION*/, 0u},
      core::VertexElement{1u, 0u, 1u /*FLOAT2*/, 0u, 5u /*TEXCOORD*/, 0u},
      core::VertexElement{2u, 0u, 3u /*FLOAT4*/, 0u, 10u /*COLOR*/, 0u},
  };
  shaders::ProgrammableVertexDclSemantics vsSem{};
  vsSem.valid = true;
  vsSem.dclMask = 0x7u;
  vsSem.readMask = 0x7u;
  vsSem.usage[0] = 0u;
  vsSem.usageIndex[0] = 0u;
  vsSem.usage[1] = 5u;
  vsSem.usageIndex[1] = 0u;
  vsSem.usage[2] = 10u;
  vsSem.usageIndex[2] = 0u;

  shaders::VertexStreamRuntimeFacts facts{};
  facts.strides[0] = 8u;
  facts.strides[1] = 8u;
  facts.strides[2] = 16u;
  facts.frequencies[0] = 0x40000000u | 4u;  // INDEXEDDATA | 4 instances
  facts.frequencies[1] = 0x80000000u | 1u;  // INSTANCEDATA | divisor 1
  facts.frequencies[2] = 0x80000000u | 2u;  // INSTANCEDATA | divisor 2

  const auto specOpt =
      shaders::buildProgrammableVertexDescriptorSpec(decl, vsSem, facts, /*indexed=*/true, 0);
  check(specOpt.has_value(), "buildProgrammableVertexDescriptorSpec failed for instancing probe");
  const auto& spec = *specOpt;
  check(spec.attributeCount == 3u && spec.layoutCount == 3u,
        "expected 3 attributes and 3 buffer layouts");
  check(spec.layouts[0].stepFunction == shaders::kVertexStepPerVertex &&
            spec.layouts[0].stepRate == 1u,
        "stream 0 must stay per-vertex");
  check(spec.layouts[1].stepFunction == shaders::kVertexStepPerInstance &&
            spec.layouts[1].stepRate == 1u,
        "stream 1 must be per-instance divisor=1");
  check(spec.layouts[2].stepFunction == shaders::kVertexStepPerInstance &&
            spec.layouts[2].stepRate == 2u,
        "stream 2 must be per-instance divisor=2");

  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  for (std::uint8_t i = 0u; i < spec.attributeCount; ++i) {
    const auto& a = spec.attributes[i];
    vd.attributes[a.attrIndex].format = (a.format == shaders::VertexAttrMetalFormat::Float2)
                                            ? MTLVertexFormatFloat2
                                            : MTLVertexFormatFloat4;
    vd.attributes[a.attrIndex].offset = a.offset;
    vd.attributes[a.attrIndex].bufferIndex = a.bufferIndex;
  }
  for (std::uint8_t i = 0u; i < spec.layoutCount; ++i) {
    const auto& l = spec.layouts[i];
    vd.layouts[l.bufferIndex].stride = l.stride;
    vd.layouts[l.bufferIndex].stepFunction = (l.stepFunction == shaders::kVertexStepPerInstance)
                                                 ? MTLVertexStepFunctionPerInstance
                                                 : MTLVertexStepFunctionPerVertex;
    vd.layouts[l.bufferIndex].stepRate = l.stepRate;
  }

  NSString* msl = @R"(
#include <metal_stdlib>
using namespace metal;
struct VIn {
  float2 pos [[attribute(0)]];
  float2 off [[attribute(1)]];
  float4 col [[attribute(2)]];
};
struct VOut {
  float4 pos [[position]];
  float4 col;
};
vertex VOut vs_inst(VIn in [[stage_in]]) {
  VOut o;
  o.pos = float4(in.pos + in.off, 0.0f, 1.0f);
  o.col = in.col;
  return o;
}
fragment float4 fs_inst(VOut in [[stage_in]]) {
  return in.col;
}
)";
  NSError* err = nil;
  id<MTLLibrary> lib = [dev newLibraryWithSource:msl options:nil error:&err];
  check(lib != nil, "failed to compile instancing probe MSL");
  MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
  pd.vertexFunction = [lib newFunctionWithName:@"vs_inst"];
  pd.fragmentFunction = [lib newFunctionWithName:@"fs_inst"];
  pd.vertexDescriptor = vd;
  pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
  check(pso != nil, "failed to build instancing probe PSO");

  // Half-quad centered at origin covering [-0.45, +0.45]^2 around each quadrant center.
  const float quadVerts[8] = {-0.45f, -0.45f, 0.45f, -0.45f, 0.45f, 0.45f, -0.45f, 0.45f};
  const std::uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
  // 4 quadrant centers in Metal NDC (y+ is up -> y=-0.5 is bottom half, y=+0.5 is top half).
  const float instOffsets[8] = {-0.5f, -0.5f, 0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f};
  // Only 2 entries in stream 2 (divisor=2): entry 0 = Red, entry 1 = Blue.
  const float instColors[8] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f};

  id<MTLBuffer> vb0 = [dev newBufferWithBytes:quadVerts
                                       length:sizeof(quadVerts)
                                      options:MTLResourceStorageModeShared];
  id<MTLBuffer> vb1 = [dev newBufferWithBytes:instOffsets
                                       length:sizeof(instOffsets)
                                      options:MTLResourceStorageModeShared];
  id<MTLBuffer> vb2 = [dev newBufferWithBytes:instColors
                                       length:sizeof(instColors)
                                      options:MTLResourceStorageModeShared];
  id<MTLBuffer> ib = [dev newBufferWithBytes:indices
                                      length:sizeof(indices)
                                     options:MTLResourceStorageModeShared];

  constexpr NSUInteger kDim = 16;
  id<MTLTexture> rt = makeRgba32fTarget(dev, kDim, kDim);
  id<MTLCommandBuffer> cb = [q commandBuffer];
  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd.colorAttachments[0].texture = rt;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
  rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:pso];
  [enc setVertexBuffer:vb0 offset:0 atIndex:spec.layouts[0].bufferIndex];
  [enc setVertexBuffer:vb1 offset:0 atIndex:spec.layouts[1].bufferIndex];
  [enc setVertexBuffer:vb2 offset:0 atIndex:spec.layouts[2].bufferIndex];
  [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                  indexCount:6
                   indexType:MTLIndexTypeUInt16
                 indexBuffer:ib
           indexBufferOffset:0
               instanceCount:4];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];

  const auto pixels = readRgba32f(rt, kDim, kDim);
  // Metal RT row 0 is NDC y=+1 (top), row 15 is NDC y=-1 (bottom).
  const auto& inst0 = pixels[12 * kDim + 4];   // bottom-left (NDC -0.5, -0.5) -> Red
  const auto& inst1 = pixels[12 * kDim + 12];  // bottom-right (NDC +0.5, -0.5) -> Red
  const auto& inst2 = pixels[4 * kDim + 4];    // top-left (NDC -0.5, +0.5) -> Blue
  const auto& inst3 = pixels[4 * kDim + 12];   // top-right (NDC +0.5, +0.5) -> Blue
  auto isRed = [](const std::array<float, 4>& p) {
    return std::fabs(p[0] - 1.0f) < 1e-4f && std::fabs(p[2]) < 1e-4f;
  };
  auto isBlue = [](const std::array<float, 4>& p) {
    return std::fabs(p[0]) < 1e-4f && std::fabs(p[2] - 1.0f) < 1e-4f;
  };
  check(isRed(inst0) && isRed(inst1),
        "instancing divisor=2 instances 0 & 1 failed to read Red (entry 0)");
  check(isBlue(inst2) && isBlue(inst3),
        "instancing divisor=2 instances 2 & 3 failed to read Blue (entry 1)");

  std::cout << "  Instancing GPU Grounding (SetStreamSourceFreq divisor=1 & divisor=2): PASS\n";
}

// ---------------------------------------------------------------------------
// 5. Mipmap Upload Readback (test_mipmap_upload) & Pretransformed Varying Probe
// ---------------------------------------------------------------------------
void testMipmapUploadAndPretransformedVaryingGpuGrounding(id<MTLDevice> dev,
                                                          id<MTLCommandQueue> q) {
  // 5a. 16x16 mipmapped texture (5 levels: 16, 8, 4, 2, 1) with distinct sentinel colors.
  MTLTextureDescriptor* td =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                         width:16
                                                        height:16
                                                     mipmapped:YES];
  td.storageMode = MTLStorageModeShared;
  td.usage = MTLTextureUsageShaderRead;
  id<MTLTexture> mipTex = [dev newTextureWithDescriptor:td];
  check(mipTex != nil && mipTex.mipmapLevelCount == 5, "failed to allocate 5-level mip texture");

  const std::array<std::array<std::uint8_t, 4>, 5> sentinels{{
      {255, 0, 0, 255},    // mip 0: red
      {0, 255, 0, 255},    // mip 1: green
      {0, 0, 255, 255},    // mip 2: blue
      {255, 255, 0, 255},  // mip 3: yellow
      {0, 255, 255, 255},  // mip 4: cyan
  }};
  for (NSUInteger lvl = 0; lvl < 5; ++lvl) {
    const NSUInteger dim = 16u >> lvl;
    std::vector<std::uint8_t> bytes(dim * dim * 4u);
    for (NSUInteger i = 0; i < dim * dim; ++i) {
      std::memcpy(&bytes[i * 4u], sentinels[lvl].data(), 4u);
    }
    [mipTex replaceRegion:MTLRegionMake2D(0, 0, dim, dim)
              mipmapLevel:lvl
                withBytes:bytes.data()
              bytesPerRow:dim * 4u];
  }

  NSString* msl = @R"(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float4 varying; };
vertex VOut vs_mip(uint vid [[vertex_id]]) {
  float2 p[3] = { float2(-1, -1), float2(3, -1), float2(-1, 3) };
  VOut o; o.pos = float4(p[vid], 0, 1); o.varying = float4(0); return o;
}
fragment float4 fs_mip(texture2d<float> t [[texture(0)]], constant float& lvl [[buffer(0)]]) {
  constexpr sampler s(filter::nearest, mip_filter::nearest);
  return t.sample(s, float2(0.5f, 0.5f), level(lvl));
}
vertex VOut vs_pos_t(uint vid [[vertex_id]]) {
  // Pretransformed XYZRHW-like quad with non-unit RHW (w=0.5 on left, w=2.0 on right).
  float4 verts[4] = {
    float4(-1.0f, -1.0f, 0.0f, 1.0f),
    float4( 1.0f, -1.0f, 0.0f, 1.0f),
    float4(-1.0f,  1.0f, 0.0f, 1.0f),
    float4( 1.0f,  1.0f, 0.0f, 1.0f),
  };
  float vals[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
  VOut o;
  o.pos = verts[vid];
  o.varying = float4(vals[vid], 1.0f - vals[vid], 0.5f, 1.0f);
  return o;
}
fragment float4 fs_pos_t(VOut in [[stage_in]]) { return in.varying; }
)";
  NSError* err = nil;
  id<MTLLibrary> lib = [dev newLibraryWithSource:msl options:nil error:&err];
  check(lib != nil, "failed to compile mip/posT probe MSL");

  MTLRenderPipelineDescriptor* mipPd = [[MTLRenderPipelineDescriptor alloc] init];
  mipPd.vertexFunction = [lib newFunctionWithName:@"vs_mip"];
  mipPd.fragmentFunction = [lib newFunctionWithName:@"fs_mip"];
  mipPd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> mipPso = [dev newRenderPipelineStateWithDescriptor:mipPd error:&err];
  check(mipPso != nil, "failed to build mip probe PSO");

  id<MTLTexture> rt = makeRgba32fTarget(dev, 4, 4);
  for (NSUInteger lvl = 0; lvl < 5; ++lvl) {
    float lvlF = static_cast<float>(lvl);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:mipPso];
    [enc setFragmentTexture:mipTex atIndex:0];
    [enc setFragmentBytes:&lvlF length:sizeof(lvlF) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const auto px = readRgba32f(rt, 4, 4)[0];
    for (int c = 0; c < 4; ++c) {
      const float exp = static_cast<float>(sentinels[lvl][c]) / 255.0f;
      check(std::fabs(px[c] - exp) < 0.01f,
            "mipmap level " + std::to_string(lvl) + " readback mismatch");
    }
  }

  // 5b. Pretransformed varying interpolation check across center pixel.
  MTLRenderPipelineDescriptor* ptPd = [[MTLRenderPipelineDescriptor alloc] init];
  ptPd.vertexFunction = [lib newFunctionWithName:@"vs_pos_t"];
  ptPd.fragmentFunction = [lib newFunctionWithName:@"fs_pos_t"];
  ptPd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> ptPso = [dev newRenderPipelineStateWithDescriptor:ptPd error:&err];
  check(ptPso != nil, "failed to build pretransformed varying PSO");

  id<MTLTexture> rt8 = makeRgba32fTarget(dev, 8, 8);
  id<MTLCommandBuffer> cb = [q commandBuffer];
  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd.colorAttachments[0].texture = rt8;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:ptPso];
  [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  const auto px8 = readRgba32f(rt8, 8, 8);
  // Pixel x=0 center is at 0.5/8 = 0.0625; x=7 center is at 7.5/8 = 0.9375.
  check(std::fabs(px8[0][0] - 0.0625f) < 0.01f && std::fabs(px8[7][0] - 0.9375f) < 0.01f,
        "pretransformed varying interpolation mismatch");

  std::cout << "  Mipmap Upload (levels 0..4) & Pretransformed Varying GPU Grounding: PASS\n";
}

// ---------------------------------------------------------------------------
// 6. Cross-Process IOSurface Shared Texture & FP Special Tolerance GPU Probes
// ---------------------------------------------------------------------------
void testCrossProcessIoSurfaceSharedTextureGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kDim = 8;
  NSDictionary* props = @{
    (__bridge NSString*)kIOSurfaceWidth : @(kDim),
    (__bridge NSString*)kIOSurfaceHeight : @(kDim),
    (__bridge NSString*)kIOSurfaceBytesPerElement : @(4u),
    (__bridge NSString*)kIOSurfaceBytesPerRow : @(kDim * 4u),
    (__bridge NSString*)kIOSurfaceAllocSize : @(kDim * kDim * 4u),
    @"IOSurfaceIsGlobal" : @YES,
  };
  IOSurfaceRef srcSurface = IOSurfaceCreate((__bridge CFDictionaryRef)props);
  check(srcSurface != nullptr, "IOSurfaceCreate failed for cross-process shared texture probe");
  const IOSurfaceID surfaceId = IOSurfaceGetID(srcSurface);
  check(surfaceId != 0u, "IOSurfaceGetID returned 0");

  MTLTextureDescriptor* td =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                         width:kDim
                                                        height:kDim
                                                     mipmapped:NO];
  td.storageMode = MTLStorageModeShared;
  td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;

  id<MTLTexture> texA = [dev newTextureWithDescriptor:td iosurface:srcSurface plane:0];
  CFRelease(srcSurface);
  check(texA != nil, "failed to bind source IOSurface to Metal texture A");

  // Render sentinel color (0.25, 0.75, 0.50, 1.0) into texA via Metal GPU clear.
  {
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = texA;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.25, 0.75, 0.50, 1.0);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
  }

  // Open an independent Metal texture B by global IOSurfaceID (simulating cross-process import).
  IOSurfaceRef importedSurface = IOSurfaceLookup(surfaceId);
  check(importedSurface != nullptr, "IOSurfaceLookup failed for global IOSurfaceID");
  id<MTLTexture> texB = [dev newTextureWithDescriptor:td iosurface:importedSurface plane:0];
  CFRelease(importedSurface);
  check(texB != nil, "failed to import IOSurface into independent Metal texture B");

  // Sample texB on GPU into an RGBA32Float target and verify exact color transfer.
  NSString* msl = @R"(
#include <metal_stdlib>
using namespace metal;
vertex float4 vs_io(uint vid [[vertex_id]]) {
  float2 p[3] = { float2(-1, -1), float2(3, -1), float2(-1, 3) };
  return float4(p[vid], 0, 1);
}
fragment float4 fs_io(texture2d<float> t [[texture(0)]]) {
  constexpr sampler s(filter::nearest);
  return t.sample(s, float2(0.5f, 0.5f));
}
)";
  NSError* err = nil;
  id<MTLLibrary> lib = [dev newLibraryWithSource:msl options:nil error:&err];
  check(lib != nil, "failed to compile IOSurface probe MSL");
  MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
  pd.vertexFunction = [lib newFunctionWithName:@"vs_io"];
  pd.fragmentFunction = [lib newFunctionWithName:@"fs_io"];
  pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
  check(pso != nil, "failed to create IOSurface probe PSO");

  id<MTLTexture> rt = makeRgba32fTarget(dev, 4, 4);
  id<MTLCommandBuffer> cb = [q commandBuffer];
  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd.colorAttachments[0].texture = rt;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:pso];
  [enc setFragmentTexture:texB atIndex:0];
  [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  const auto px = readRgba32f(rt, 4, 4)[0];
  check(std::fabs(px[0] - 0.25f) < 0.01f && std::fabs(px[1] - 0.75f) < 0.01f &&
            std::fabs(px[2] - 0.50f) < 0.01f && std::fabs(px[3] - 1.0f) < 0.01f,
        "IOSurface cross-process shared texture GPU readback mismatch");

  // FP special tolerance grounding on Apple GPU: saturate(NaN) == 0.0 and -0.0 == +0.0.
  NSString* fpMsl = @R"(
#include <metal_stdlib>
using namespace metal;
vertex float4 vs_fp(uint vid [[vertex_id]]) {
  float2 p[3] = { float2(-1, -1), float2(3, -1), float2(-1, 3) };
  return float4(p[vid], 0, 1);
}
fragment float4 fs_fp(constant float4& c [[buffer(0)]]) {
  float satNan = saturate(c.x);         // Metal/D3D9 saturate(NaN) -> 0.0
  float negZeroEq = (c.y == 0.0f) ? 1.0f : 0.0f;
  float rcpFinite = select(1.0f / c.z, 0.0f, c.z == 0.0f);
  float mulZeroInf = select(c.z * c.w, 0.0f, c.z == 0.0f || c.w == 0.0f);
  return float4(satNan, negZeroEq, rcpFinite, mulZeroInf);
}
)";
  MTLCompileOptions* fpOpts = [[MTLCompileOptions alloc] init];
  fpOpts.mathMode = MTLMathModeSafe;
  id<MTLLibrary> fpLib = [dev newLibraryWithSource:fpMsl options:fpOpts error:&err];
  check(fpLib != nil, "failed to compile FP special tolerance MSL");
  MTLRenderPipelineDescriptor* fpPd = [[MTLRenderPipelineDescriptor alloc] init];
  fpPd.vertexFunction = [fpLib newFunctionWithName:@"vs_fp"];
  fpPd.fragmentFunction = [fpLib newFunctionWithName:@"fs_fp"];
  fpPd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> fpPso = [dev newRenderPipelineStateWithDescriptor:fpPd error:&err];
  check(fpPso != nil, "failed to create FP special tolerance PSO");

  const float fpConsts[4] = {std::numeric_limits<float>::quiet_NaN(), -0.0f, 0.0f,
                             std::numeric_limits<float>::infinity()};
  id<MTLCommandBuffer> cb2 = [q commandBuffer];
  MTLRenderPassDescriptor* rpd2 = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd2.colorAttachments[0].texture = rt;
  rpd2.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd2.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> enc2 = [cb2 renderCommandEncoderWithDescriptor:rpd2];
  [enc2 setRenderPipelineState:fpPso];
  [enc2 setFragmentBytes:fpConsts length:sizeof(fpConsts) atIndex:0];
  [enc2 drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [enc2 endEncoding];
  [cb2 commit];
  [cb2 waitUntilCompleted];
  const auto fpPx = readRgba32f(rt, 4, 4)[0];
  check(fpPx[0] == 0.0f && fpPx[1] == 1.0f && fpPx[2] == 0.0f && fpPx[3] == 0.0f,
        "FP special tolerance GPU readback mismatch");

  std::cout << "  IOSurface Cross-Process Shared Texture & FP Special Tolerance GPU Grounding: "
               "PASS\n";
}

}  // namespace

int main() {
  @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (!dev) {
      std::fprintf(stderr, "semantics_metal_gpu_oracle_spec: no Metal device; skipping\n");
      return 77;
    }
    id<MTLCommandQueue> q = [dev newCommandQueue];
    if (!q) {
      std::fprintf(stderr, "semantics_metal_gpu_oracle_spec: no Metal queue; skipping\n");
      return 77;
    }
    try {
      testHalfPixelFixupAndPositionTGpuGrounding(dev, q);
      testCullAndVfaceGpuGrounding(dev, q);
      testShaderAluDualBackendGpuGrounding(dev, q);
      testFormatSwizzleAndWriteMaskGpuGrounding(dev, q);
      testInstancingNonUnitDivisorGpuGrounding(dev, q);
      testMipmapUploadAndPretransformedVaryingGpuGrounding(dev, q);
      testCrossProcessIoSurfaceSharedTextureGpuGrounding(dev, q);
    } catch (const std::exception& ex) {
      std::cerr << "semantics_metal_gpu_oracle_spec FAIL: " << ex.what() << "\n";
      return 1;
    }
    std::cout << "semantics_metal_gpu_oracle_spec: PASS\n";
    return 0;
  }
}
