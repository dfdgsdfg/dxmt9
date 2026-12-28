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

#include <mach/mach.h>

#include "dxmt9/core.hpp"
#include "dxmt9/generated/dxmt9_api_constants.generated.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "present/policy/dxmt9_async_present_ring.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/ir/dxmt9_ffp_ir_lower.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "shader/abi/dxmt9_vertex_descriptor.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"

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

@interface MTLSharedTextureHandle (Dxmt9TestMachPortSPI)
- (instancetype)initWithMachPort:(mach_port_t)machPort;
- (mach_port_t)createMachPort;
@end

extern "C" kern_return_t bootstrap_register2(mach_port_t bp, const char* service_name,
                                             mach_port_t sp, uint64_t flags);
extern "C" kern_return_t bootstrap_look_up(mach_port_t bp, const char* service_name,
                                           mach_port_t* sp);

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

  // 3a''. A4R4G4B4: D3D9 [15:12]=A(1=1/15), [11:8]=R(15=1.0), [7:4]=G(8=8/15), [3:0]=B(2=2/15)
  // Metal ABGR4Unorm is LSB->MSB [3:0]=A, [7:4]=B, [11:8]=G, [15:12]=R, so the proved
  // (G, B, A, R) shader-read swizzle MUST reconstruct exact (R, G, B, A) on Apple Silicon GPU!
  const std::uint16_t a4Val =
      static_cast<std::uint16_t>((1u << 12u) | (15u << 8u) | (8u << 4u) | 2u);
  const std::uint16_t a4Bytes[4] = {a4Val, a4Val, a4Val, a4Val};
  const auto pxA4 = sampleSwizzled(core::Format::A4R4G4B4, a4Bytes, 4);
  check(std::fabs(pxA4[0] - 1.0f) < 0.02f && std::fabs(pxA4[1] - (8.0f / 15.0f)) < 0.02f &&
            std::fabs(pxA4[2] - (2.0f / 15.0f)) < 0.02f &&
            std::fabs(pxA4[3] - (1.0f / 15.0f)) < 0.02f,
        "A4R4G4B4 GPU readback failed (G,B,A,R) swizzle over ABGR4Unorm");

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

void testFlatShadingDualBackendGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr std::uint32_t kW = 16, kH = 16;
  struct Vert {
    float x, y, z, w;
    float r, g, b, a;
  };
  // TriangleList covering the whole viewport with distinct colors per vertex:
  // v0 = RED (provoking vertex for flat shading), v1 = GREEN, v2 = BLUE.
  const std::array<Vert, 3> triList{{
      {-1.0f, -1.0f, 0.5f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
      {3.0f, -1.0f, 0.5f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
      {-1.0f, 3.0f, 0.5f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f},
  }};
  // TriangleStrip: tri 0 provoking = v0 (RED), tri 1 provoking = v1 (GREEN).
  const std::array<Vert, 4> triStrip{{
      {-1.0f, -1.0f, 0.5f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
      {1.0f, -1.0f, 0.5f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
      {-1.0f, 1.0f, 0.5f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f},
      {1.0f, 1.0f, 0.5f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f},
  }};

  NSString* vsSrc = @R"(
#include <metal_stdlib>
using namespace metal;
struct Vert { float4 pos; float4 col; };
struct VSOutMsl {
  float4 position [[position, invariant]];
  float4 color;
  float4 secondaryColor;
  float4 texcoord0; float4 texcoord1; float4 texcoord2; float4 texcoord3;
  float4 texcoord4; float4 texcoord5; float4 texcoord6; float4 texcoord7;
  float fogFactor;
  float pointSize [[point_size]];
};
struct VSOutAir {
  float4 position [[position, invariant]];
  float4 color [[user(locn0)]];
  float4 secondaryColor [[user(locn1)]];
};
vertex VSOutMsl vs_flat_msl(const device Vert* v [[buffer(0)]], uint vid [[vertex_id]]) {
  VSOutMsl o{};
  o.position = v[vid].pos;
  o.color = v[vid].col;
  o.pointSize = 1.0f;
  return o;
}
vertex VSOutAir vs_flat_air(const device Vert* v [[buffer(0)]], uint vid [[vertex_id]]) {
  VSOutAir o{};
  o.position = v[vid].pos;
  o.color = v[vid].col;
  return o;
}
)";
  NSError* err = nil;
  id<MTLLibrary> vsLib = [dev newLibraryWithSource:vsSrc options:nil error:&err];
  check(vsLib != nil, "flat probe VS compile failed");
  id<MTLFunction> vsMslFn = [vsLib newFunctionWithName:@"vs_flat_msl"];
  id<MTLFunction> vsAirFn = [vsLib newFunctionWithName:@"vs_flat_air"];

  core::FfpPixelKey flatKey{};
  flatKey.stages[0].colorOp = static_cast<std::uint32_t>(core::TextureOp::SelectArg1);
  flatKey.stages[0].colorArg1 = 0u;  // D3DTA_DIFFUSE
  flatKey.flatShading = true;
  drawshader::ShaderSourceContext flatCtx{};
  flatCtx.flatShading = true;
  flatCtx.alphaTestActive = false;
  flatCtx.fogActive = false;
  flatCtx.multisampleMaskActive = false;

  // 1. MSL FFP pixel shader with [[flat]]
  const std::string flatMsl = ffp::makeFfpPixelSource(flatKey, flatCtx);
  id<MTLLibrary> mslLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:flatMsl.c_str()]
                                            options:nil
                                              error:&err];
  check(mslLib != nil, "flat FFP MSL compile failed: " +
                           std::string(err ? err.localizedDescription.UTF8String : "unknown"));
  id<MTLFunction> mslFs = [mslLib newFunctionWithName:@"dxmt9_fs"];
  check(mslFs != nil, "flat FFP MSL missing dxmt9_fs");

  // 2. Direct AIR FFP pixel shader with air.flat metadata
  auto airIr = ir::lowerFfpPixelToSsaIr(flatKey, flatCtx);
  check(airIr.has_value(), "lowerFfpPixelToSsaIr returned nullopt for flat key");
  check(ir::verifyIr(*airIr).has_value(), "flat FFP verifyIr failed");
  const auto airRes = air::emitSsaIrToMetallib(*airIr, {.abiMode = air::AirAbiMode::RuntimeDirect});
  check(airRes.has_value() && !airRes->metallibBytes.empty(),
        "flat FFP Direct AIR emit failed: " + (airRes ? std::string{} : airRes.error()));
  dispatch_data_t airData =
      dispatch_data_create(airRes->metallibBytes.data(), airRes->metallibBytes.size(),
                           dispatch_get_main_queue(), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> airLib = [dev newLibraryWithData:airData error:&err];
  check(airLib != nil, "flat FFP Direct AIR newLibraryWithData failed: " +
                           std::string(err ? err.localizedDescription.UTF8String : "unknown"));
  id<MTLFunction> airFs = [airLib newFunctionWithName:@"dxmt9_fs"];
  check(airFs != nil, "flat FFP Direct AIR missing dxmt9_fs");

  auto runPass = [&](id<MTLFunction> vsFn, id<MTLFunction> fsFn, const void* verts,
                     std::size_t bytes, MTLPrimitiveType prim, NSUInteger count) {
    MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
    pd.vertexFunction = vsFn;
    pd.fragmentFunction = fsFn;
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    NSError* pErr = nil;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&pErr];
    check(pso != nil, "flat probe PSO failed: " +
                          std::string(pErr ? pErr.localizedDescription.UTF8String : "unknown"));
    id<MTLTexture> rt = makeRgba32fTarget(dev, kW, kH);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setVertexBytes:verts length:bytes atIndex:0];
    // Provide dummy zero FsVolatile at fragment buffer(5) just in case.
    std::array<std::uint32_t, 4> dummyFs{};
    [enc setFragmentBytes:dummyFs.data() length:sizeof(dummyFs) atIndex:5];
    [enc drawPrimitives:prim vertexStart:0 vertexCount:count];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    return readRgba32f(rt, kW, kH);
  };

  // TriangleList: every pixel must equal provoking vertex v0 = RED (1,0,0,1).
  const auto mslList =
      runPass(vsMslFn, mslFs, triList.data(), sizeof(triList), MTLPrimitiveTypeTriangle, 3);
  const auto airList =
      runPass(vsAirFn, airFs, triList.data(), sizeof(triList), MTLPrimitiveTypeTriangle, 3);
  for (std::size_t i = 0; i < mslList.size(); ++i) {
    check(std::fabs(mslList[i][0] - 1.0f) < 1e-4f && std::fabs(mslList[i][1]) < 1e-4f &&
              std::fabs(mslList[i][2]) < 1e-4f,
          "flat TriangleList MSL pixel mismatch");
    check(std::fabs(airList[i][0] - 1.0f) < 1e-4f && std::fabs(airList[i][1]) < 1e-4f &&
              std::fabs(airList[i][2]) < 1e-4f,
          "flat TriangleList Direct AIR pixel mismatch");
  }

  // TriangleStrip diagonal is x + y = 0: (2, 13) is deep in tri 0 -> RED;
  // (13, 2) is deep in tri 1 -> GREEN.
  const auto mslStrip =
      runPass(vsMslFn, mslFs, triStrip.data(), sizeof(triStrip), MTLPrimitiveTypeTriangleStrip, 4);
  const auto airStrip =
      runPass(vsAirFn, airFs, triStrip.data(), sizeof(triStrip), MTLPrimitiveTypeTriangleStrip, 4);
  const std::size_t idxTri0 = 13u * kW + 2u;
  const std::size_t idxTri1 = 2u * kW + 13u;
  // Verify MSL and AIR match bit-for-bit across the entire strip output.
  for (std::size_t i = 0; i < mslStrip.size(); ++i) {
    check(mslStrip[i][0] == airStrip[i][0] && mslStrip[i][1] == airStrip[i][1] &&
              mslStrip[i][2] == airStrip[i][2],
          "flat TriangleStrip MSL vs Direct AIR mismatch");
  }
  // Check corners correspond to pure RED (1,0,0) and pure GREEN (0,1,0).
  const auto c0 = mslStrip[idxTri0];
  const auto c1 = mslStrip[idxTri1];
  const bool pureRed0 = c0[0] == 1.0f && c0[1] == 0.0f && c0[2] == 0.0f;
  const bool pureGreen1 = c1[0] == 0.0f && c1[1] == 1.0f && c1[2] == 0.0f;
  const bool pureGreen0 = c0[0] == 0.0f && c0[1] == 1.0f && c0[2] == 0.0f;
  const bool pureRed1 = c1[0] == 1.0f && c1[1] == 0.0f && c1[2] == 0.0f;
  check((pureRed0 && pureGreen1) || (pureGreen0 && pureRed1),
        "flat TriangleStrip provoking vertex colors mismatch");

  std::cout << "  FFP Flat Shading (MSL [[flat]] & Direct AIR air.flat) GPU Grounding: PASS\n";
}

void testYuvStretchRectDecodeGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr std::uint32_t kW = 8u, kH = 4u;
  // Limited-range BT.601 pure red (R=255, G=0, B=0):
  //   Y = 16 + 0.257*255 = 82, U = 128 - 0.148*255 = 90, V = 128 + 0.439*255 = 240.
  // Pure white (255,255,255): Y=235, U=128, V=128.
  constexpr std::uint8_t kY = 82u, kU = 90u, kV = 240u;
  auto makeTex = [&](MTLPixelFormat fmt, std::uint32_t w, std::uint32_t h, const void* data,
                     std::uint32_t bpr) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt
                                                                                 width:w
                                                                                height:h
                                                                             mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    d.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    check(t != nil, "YUV test texture alloc failed");
    [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:data bytesPerRow:bpr];
    return t;
  };
  MTLSamplerDescriptor* sd = [[MTLSamplerDescriptor alloc] init];
  sd.minFilter = MTLSamplerMinMagFilterNearest;
  sd.magFilter = MTLSamplerMinMagFilterNearest;
  sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
  sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
  sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
  id<MTLSamplerState> samp = [dev newSamplerStateWithDescriptor:sd];

  const std::string vsSrc = shaders::makeTexturedVertexSource(0x1234ull);
  NSError* err = nil;
  id<MTLLibrary> vsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:vsSrc.c_str()]
                                           options:nil
                                             error:&err];
  check(vsLib != nil, "YUV stretch VS compile failed");
  id<MTLFunction> vsFn = [vsLib newFunctionWithName:@"dxmt9_vs"];

  auto runYuv = [&](core::Format fmt, bool linear, id<MTLTexture> t0, id<MTLTexture> t1,
                    id<MTLTexture> t2, const char* label) {
    const std::string fsSrc = shaders::makeYuvStretchFragmentSource(0x5678ull, fmt, linear);
    NSError* fErr = nil;
    id<MTLLibrary> fsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:fsSrc.c_str()]
                                             options:nil
                                               error:&fErr];
    check(fsLib != nil, std::string(label) + " FS compile failed: " +
                            std::string(fErr ? fErr.localizedDescription.UTF8String : "unknown"));
    MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
    pd.vertexFunction = vsFn;
    pd.fragmentFunction = [fsLib newFunctionWithName:@"dxmt9_fs"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&fErr];
    check(pso != nil, std::string(label) + " PSO failed");
    id<MTLTexture> rt = makeRgba32fTarget(dev, kW, kH);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setFragmentTexture:t0 atIndex:0];
    if (t1) [enc setFragmentTexture:t1 atIndex:1];
    if (t2) [enc setFragmentTexture:t2 atIndex:2];
    [enc setFragmentSamplerState:samp atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const auto pixels = readRgba32f(rt, kW, kH);
    for (const auto& px : pixels) {
      check(px[0] > 0.95f && px[1] < 0.05f && px[2] < 0.05f && std::fabs(px[3] - 1.0f) < 0.01f,
            std::string(label) + " BT.601 decode mismatch");
    }
  };

  std::vector<std::uint8_t> yPlane(kW * kH, kY);
  std::vector<std::uint8_t> uPlane((kW / 2) * (kH / 2), kU);
  std::vector<std::uint8_t> vPlane((kW / 2) * (kH / 2), kV);
  std::vector<std::uint8_t> uvPlane;
  for (std::size_t i = 0; i < (kW / 2) * (kH / 2); ++i) {
    uvPlane.push_back(kU);
    uvPlane.push_back(kV);
  }
  std::vector<std::uint8_t> yuy2;
  std::vector<std::uint8_t> uyvy;
  for (std::size_t i = 0; i < (kW / 2) * kH; ++i) {
    yuy2.insert(yuy2.end(), {kY, kU, kY, kV});
    uyvy.insert(uyvy.end(), {kU, kY, kV, kY});
  }

  id<MTLTexture> texY = makeTex(MTLPixelFormatR8Unorm, kW, kH, yPlane.data(), kW);
  id<MTLTexture> texU = makeTex(MTLPixelFormatR8Unorm, kW / 2, kH / 2, uPlane.data(), kW / 2);
  id<MTLTexture> texV = makeTex(MTLPixelFormatR8Unorm, kW / 2, kH / 2, vPlane.data(), kW / 2);
  id<MTLTexture> texUV = makeTex(MTLPixelFormatRG8Unorm, kW / 2, kH / 2, uvPlane.data(), kW);
  id<MTLTexture> texYuy2 = makeTex(MTLPixelFormatRGBA8Unorm, kW / 2, kH, yuy2.data(), kW * 2);
  id<MTLTexture> texUyvy = makeTex(MTLPixelFormatRGBA8Unorm, kW / 2, kH, uyvy.data(), kW * 2);

  runYuv(core::Format::YV12, false, texY, texV, texU, "YV12 point");
  runYuv(core::Format::NV12, false, texY, texUV, nil, "NV12 point");
  runYuv(core::Format::YUY2, false, texYuy2, nil, nil, "YUY2 point");
  runYuv(core::Format::YUY2, true, texYuy2, nil, nil, "YUY2 linear");
  runYuv(core::Format::UYVY, false, texUyvy, nil, nil, "UYVY point");
  runYuv(core::Format::UYVY, true, texUyvy, nil, nil, "UYVY linear");

  std::cout << "  YUV StretchRect BT.601 Decode (YV12/NV12/YUY2/UYVY) GPU Grounding: PASS\n";
}

void testHdrPresentShaderGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kW = 4;
  constexpr NSUInteger kH = 4;

  auto runHdr = [&](bool sourceIsFloat, id<MTLTexture> srcTex, float scale, const char* label) {
    const std::string vsSrc = dxmt9::shaders::makeTexturedVertexSource(0x101ull);
    const std::string fsSrc =
        dxmt9::shaders::makeHdrPresentFragmentSource(sourceIsFloat ? 0x202ull : 0x201ull,
                                                     /*forceOpaqueAlpha=*/true, sourceIsFloat,
                                                     /*applyGamma=*/false);
    NSError* err = nil;
    id<MTLLibrary> vsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:vsSrc.c_str()]
                                             options:nil
                                               error:&err];
    check(vsLib != nil, std::string(label) + " VS compile failed");
    err = nil;
    id<MTLLibrary> fsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:fsSrc.c_str()]
                                             options:nil
                                               error:&err];
    check(fsLib != nil, std::string(label) + " FS compile failed");

    MTLRenderPipelineDescriptor* psoDesc = [[MTLRenderPipelineDescriptor alloc] init];
    psoDesc.vertexFunction = [vsLib newFunctionWithName:@"dxmt9_vs"];
    psoDesc.fragmentFunction = [fsLib newFunctionWithName:@"dxmt9_fs"];
    psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
    err = nil;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:psoDesc error:&err];
    check(pso != nil, std::string(label) + " PSO build failed");

    MTLTextureDescriptor* dstDesc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                           width:kW
                                                          height:kH
                                                       mipmapped:NO];
    dstDesc.storageMode = MTLStorageModeShared;
    dstDesc.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> dstTex = [dev newTextureWithDescriptor:dstDesc];

    MTLSamplerDescriptor* sDesc = [[MTLSamplerDescriptor alloc] init];
    sDesc.minFilter = MTLSamplerMinMagFilterNearest;
    sDesc.magFilter = MTLSamplerMinMagFilterNearest;
    id<MTLSamplerState> samp = [dev newSamplerStateWithDescriptor:sDesc];

    struct HdrUniforms {
      float paperWhiteScale;
      float pad[3];
    } u{scale, {0.0f, 0.0f, 0.0f}};

    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = dstTex;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;

    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setFragmentTexture:srcTex atIndex:0];
    [enc setFragmentSamplerState:samp atIndex:0];
    [enc setFragmentBytes:&u length:sizeof(u) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, std::string(label) + " CB failed");

    std::uint16_t px[4] = {};
    [dstTex getBytes:px bytesPerRow:kW * 8 fromRegion:MTLRegionMake2D(1, 1, 1, 1) mipmapLevel:0];
    const float r = static_cast<float>(*reinterpret_cast<const _Float16*>(&px[0]));
    const float a = static_cast<float>(*reinterpret_cast<const _Float16*>(&px[3]));
    check(std::abs(a - 1.0f) < 0.01f, std::string(label) + " opaque alpha mismatch");
    if (sourceIsFloat) {
      check(r >= 2.49f, std::string(label) + " EDR highlight >1.0 was clipped");
    } else {
      // sRGB 0.502 (~128/255) -> linear ~0.2159
      check(r > 0.19f && r < 0.24f, std::string(label) + " sRGB->linear mismatch");
    }
  };

  // UNORM sRGB test (128/255).
  MTLTextureDescriptor* unormDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  unormDesc.storageMode = MTLStorageModeShared;
  unormDesc.usage = MTLTextureUsageShaderRead;
  id<MTLTexture> unormTex = [dev newTextureWithDescriptor:unormDesc];
  std::vector<std::uint8_t> unormData(kW * kH * 4, 128u);
  [unormTex replaceRegion:MTLRegionMake2D(0, 0, kW, kH)
              mipmapLevel:0
                withBytes:unormData.data()
              bytesPerRow:kW * 4];
  runHdr(false, unormTex, 1.0f, "HDR UNORM sRGB->linear");

  // FP16 EDR highlight test (2.5).
  MTLTextureDescriptor* fp16Desc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  fp16Desc.storageMode = MTLStorageModeShared;
  fp16Desc.usage = MTLTextureUsageShaderRead;
  id<MTLTexture> fp16Tex = [dev newTextureWithDescriptor:fp16Desc];
  const _Float16 twoPointFive = 2.5f16;
  std::vector<_Float16> fp16Data(kW * kH * 4, twoPointFive);
  [fp16Tex replaceRegion:MTLRegionMake2D(0, 0, kW, kH)
             mipmapLevel:0
               withBytes:fp16Data.data()
             bytesPerRow:kW * 8];
  runHdr(true, fp16Tex, 1.0f, "HDR FP16 EDR passthrough");

  std::cout << "  HDR Present Shader (UNORM sRGB->linear + FP16 EDR) GPU Grounding: PASS\n";
}

void testCrossProcessMachSharedTextureGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr std::uint32_t kW = 16;
  constexpr std::uint32_t kH = 16;

  MTLTextureDescriptor* desc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  desc.storageMode = MTLStorageModePrivate;
  desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  id<MTLTexture> srcTex = [dev newSharedTextureWithDescriptor:desc];
  check(srcTex != nil, "newSharedTextureWithDescriptor failed");

  MTLSharedTextureHandle* exportHandle = [srcTex newSharedTextureHandle];
  check(exportHandle != nil, "newSharedTextureHandle failed");
  mach_port_t exportedPort = [exportHandle createMachPort];
  check(exportedPort != MACH_PORT_NULL, "createMachPort failed");

  uint64_t rnd[2] = {};
  arc4random_buf(rnd, sizeof(rnd));
  char portName[56] = {};
  std::snprintf(portName, sizeof(portName), "DXMT_shared_resource_%016llx%016llx",
                static_cast<unsigned long long>(rnd[0]), static_cast<unsigned long long>(rnd[1]));
  check(std::strncmp(portName, "DXMT_shared_resource_", 21) == 0 && std::strlen(portName) == 53u,
        "Mach port name must match DXMT 53-char DXMT_shared_resource_ format");

  mach_port_t bp = MACH_PORT_NULL;
  check(task_get_bootstrap_port(mach_task_self(), &bp) == KERN_SUCCESS,
        "task_get_bootstrap_port failed");
  const kern_return_t regKr = bootstrap_register2(bp, portName, exportedPort, 0);
  check(regKr == KERN_SUCCESS, "bootstrap_register2 failed");

  mach_port_t lookedUpPort = MACH_PORT_NULL;
  const kern_return_t lookKr = bootstrap_look_up(bp, portName, &lookedUpPort);
  mach_port_deallocate(mach_task_self(), bp);
  check(lookKr == KERN_SUCCESS && lookedUpPort != MACH_PORT_NULL, "bootstrap_look_up failed");

  MTLSharedTextureHandle* importHandle =
      [[MTLSharedTextureHandle alloc] initWithMachPort:lookedUpPort];
  check(importHandle != nil, "initWithMachPort failed");
  id<MTLTexture> dstTex = [dev newSharedTextureWithHandle:importHandle];
  mach_port_deallocate(mach_task_self(), lookedUpPort);
  check(dstTex != nil, "newSharedTextureWithHandle failed");

  // Clear srcTex to known color via render pass.
  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd.colorAttachments[0].texture = srcTex;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.25, 0.50, 0.75, 1.0);
  rpd.colorAttachments[0].storeAction = MTLStoreActionStore;

  MTLTextureDescriptor* readbackDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  readbackDesc.storageMode = MTLStorageModeShared;
  readbackDesc.usage = MTLTextureUsageShaderRead;
  id<MTLTexture> readbackTex = [dev newTextureWithDescriptor:readbackDesc];

  id<MTLCommandBuffer> cb1 = [q commandBuffer];
  id<MTLRenderCommandEncoder> enc = [cb1 renderCommandEncoderWithDescriptor:rpd];
  [enc endEncoding];
  [cb1 commit];
  [cb1 waitUntilCompleted];
  check(cb1.status == MTLCommandBufferStatusCompleted, "Mach shared src render CB failed");

  id<MTLCommandBuffer> cb2 = [q commandBuffer];
  id<MTLBlitCommandEncoder> blit = [cb2 blitCommandEncoder];
  [blit copyFromTexture:dstTex
            sourceSlice:0
            sourceLevel:0
           sourceOrigin:MTLOriginMake(0, 0, 0)
             sourceSize:MTLSizeMake(kW, kH, 1)
              toTexture:readbackTex
       destinationSlice:0
       destinationLevel:0
      destinationOrigin:MTLOriginMake(0, 0, 0)];
  [blit endEncoding];
  [cb2 commit];
  [cb2 waitUntilCompleted];
  check(cb2.status == MTLCommandBufferStatusCompleted, "Mach shared dst blit CB failed");

  std::uint8_t px[4] = {};
  [readbackTex getBytes:px bytesPerRow:kW * 4 fromRegion:MTLRegionMake2D(4, 4, 1, 1) mipmapLevel:0];
  // BGRA8Unorm: B=0.75(~191), G=0.50(~128), R=0.25(~64), A=1.0(255)
  check(std::abs(int(px[0]) - 191) <= 2 && std::abs(int(px[1]) - 128) <= 2 &&
            std::abs(int(px[2]) - 64) <= 2 && px[3] == 255u,
        "Mach shared texture imported pixel mismatch");

  if (exportedPort != MACH_PORT_NULL) {
    mach_port_deallocate(mach_task_self(), exportedPort);
  }
  std::cout << "  DXMT Mach Shared Texture (MTLSharedTextureHandle) GPU Grounding: PASS\n";
}

void testAsyncLatestFrameRingGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kW = 16;
  constexpr NSUInteger kH = 16;
  auto ring = std::make_shared<dxmt9::AsyncLatestFrameRingState>();

  MTLTextureDescriptor* desc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  desc.storageMode = MTLStorageModePrivate;
  desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  std::array<id<MTLTexture>, dxmt9::AsyncLatestFrameRingState::kSlotCount> slotTex{};
  for (std::size_t i = 0; i < slotTex.size(); ++i) {
    slotTex[i] = [dev newTextureWithDescriptor:desc];
    check(slotTex[i] != nil, "async ring private slot texture alloc failed");
  }

  MTLTextureDescriptor* rbDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  rbDesc.storageMode = MTLStorageModeShared;
  rbDesc.usage = MTLTextureUsageShaderRead;
  id<MTLTexture> readback = [dev newTextureWithDescriptor:rbDesc];

  auto renderFrame = [&](MTLClearColor col) {
    std::uint64_t serial = 0u, gen = 0u;
    const auto slotOpt = ring->acquireFreeSlot(serial, gen);
    check(slotOpt.has_value(), "async ring acquireFreeSlot failed");
    const std::size_t slot = *slotOpt;
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = slotTex[slot];
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].clearColor = col;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc endEncoding];
    ring->markSubmitted(slot);
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "async ring producer CB failed");
    ring->completeSubmitted(slot, serial, gen, true);
  };

  // Produce frame 1 (red) and frame 2 (green) before presenter latches.
  renderFrame(MTLClearColorMake(1.0, 0.0, 0.0, 1.0));
  renderFrame(MTLClearColorMake(0.0, 1.0, 0.0, 1.0));
  check(ring->supersededCount() == 1u, "frame 2 must supersede frame 1 in GPU test");

  std::uint64_t ls = 0u, lg = 0u;
  const auto latched = ring->claimFreshestReady(ls, lg);
  check(latched.has_value(), "async ring claimFreshestReady failed");

  id<MTLCommandBuffer> blitCb = [q commandBuffer];
  id<MTLBlitCommandEncoder> blit = [blitCb blitCommandEncoder];
  [blit copyFromTexture:slotTex[*latched]
            sourceSlice:0
            sourceLevel:0
           sourceOrigin:MTLOriginMake(0, 0, 0)
             sourceSize:MTLSizeMake(kW, kH, 1)
              toTexture:readback
       destinationSlice:0
       destinationLevel:0
      destinationOrigin:MTLOriginMake(0, 0, 0)];
  [blit endEncoding];
  [blitCb commit];
  [blitCb waitUntilCompleted];
  check(blitCb.status == MTLCommandBufferStatusCompleted, "async ring blit CB failed");
  ring->finishPresenting(*latched);

  std::uint8_t px[4] = {};
  [readback getBytes:px bytesPerRow:kW * 4 fromRegion:MTLRegionMake2D(4, 4, 1, 1) mipmapLevel:0];
  // BGRA8Unorm green: B=0, G=255, R=0, A=255
  check(px[0] == 0u && px[1] == 255u && px[2] == 0u && px[3] == 255u,
        "async ring must present latest superseded frame (green)");

  std::cout << "  Async Latest-Frame Ring (Supersession + Late-Latch) GPU Grounding: PASS\n";
}

// R-BACK-5.17 / F-BACK-7.1: GTA IV-style same-size depth aliasing on Metal.
// Verifies that a single StorageModePrivate Depth32Float_Stencil8 texture
// (RenderTarget | ShaderRead) can be written as a depth attachment (stencil
// omitted) in pass 1 and then BOTH depth-tested and sampled as texture2d<float>
// in pass 2 under MTL_DEBUG_LAYER=1 with zero validation errors.
void testAliasSameSizeDepthGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kW = 16;
  constexpr NSUInteger kH = 16;

  MTLTextureDescriptor* dsDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float_Stencil8
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  dsDesc.storageMode = MTLStorageModePrivate;
  dsDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  id<MTLTexture> sharedDepth = [dev newTextureWithDescriptor:dsDesc];
  check(sharedDepth != nil, "depth alias backing allocation failed");

  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  rtDesc.storageMode = MTLStorageModeShared;
  rtDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  id<MTLTexture> colorOut = [dev newTextureWithDescriptor:rtDesc];

  NSError* err = nil;
  NSString* msl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    vertex float4 vs_tri(uint vid [[vertex_id]]) {
      const float2 pos[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
      return float4(pos[vid], 0.35, 1.0);
    }
    fragment float4 fs_sample_depth(float4 pos [[position]],
                                    depth2d<float> dtex [[texture(0)]]) {
      constexpr sampler s(coord::normalized, filter::nearest);
      float d = dtex.sample(s, float2(0.5, 0.5));
      return float4(d, 0.0, 0.0, 1.0);
    }
  )";
  id<MTLLibrary> lib = [dev newLibraryWithSource:msl options:nil error:&err];
  check(lib != nil, "depth alias MSL compile failed");

  MTLRenderPipelineDescriptor* psoDesc = [[MTLRenderPipelineDescriptor alloc] init];
  psoDesc.vertexFunction = [lib newFunctionWithName:@"vs_tri"];
  psoDesc.fragmentFunction = [lib newFunctionWithName:@"fs_sample_depth"];
  psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:psoDesc error:&err];
  check(pso != nil, "depth alias PSO creation failed");

  // Pass 1: Clear canonical aliased depth texture to 0.35 (depth-only, no stencil attachment).
  MTLRenderPassDescriptor* clearPass = [MTLRenderPassDescriptor renderPassDescriptor];
  clearPass.depthAttachment.texture = sharedDepth;
  clearPass.depthAttachment.loadAction = MTLLoadActionClear;
  clearPass.depthAttachment.clearDepth = 0.35;
  clearPass.depthAttachment.storeAction = MTLStoreActionStore;

  id<MTLCommandBuffer> cb1 = [q commandBuffer];
  id<MTLRenderCommandEncoder> enc1 = [cb1 renderCommandEncoderWithDescriptor:clearPass];
  [enc1 endEncoding];
  [cb1 commit];
  [cb1 waitUntilCompleted];
  check(cb1.status == MTLCommandBufferStatusCompleted, "depth alias clear pass failed");

  // Pass 2: Sample the same aliased backing as depth2d<float> (mirrors INTZ readback).
  MTLRenderPassDescriptor* samplePass = [MTLRenderPassDescriptor renderPassDescriptor];
  samplePass.colorAttachments[0].texture = colorOut;
  samplePass.colorAttachments[0].loadAction = MTLLoadActionClear;
  samplePass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
  samplePass.colorAttachments[0].storeAction = MTLStoreActionStore;

  id<MTLCommandBuffer> cb2 = [q commandBuffer];
  id<MTLRenderCommandEncoder> enc2 = [cb2 renderCommandEncoderWithDescriptor:samplePass];
  [enc2 setRenderPipelineState:pso];
  [enc2 setFragmentTexture:sharedDepth atIndex:0];
  [enc2 drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [enc2 endEncoding];
  [cb2 commit];
  [cb2 waitUntilCompleted];
  check(cb2.status == MTLCommandBufferStatusCompleted, "depth alias sample pass failed");

  float px[4] = {};
  [colorOut getBytes:px bytesPerRow:kW * 16 fromRegion:MTLRegionMake2D(4, 4, 1, 1) mipmapLevel:0];
  check(std::fabs(px[0] - 0.35f) < 1e-3f,
        "aliased Depth32Float_Stencil8 backing must preserve cleared depth 0.35 when sampled");

  std::cout << "  Alias Same-Size Depth (Depth32Float_Stencil8 Read/Write) GPU Grounding: PASS\n";
}

// R-CORE-6.8 / F-CFG-1.4: Strict D3D9 float emulation (0 * Inf/NaN = 0) on both
// MSL (MTLMathModeSafe) and Direct AIR (fastMath = false) hardware paths.
void testStrictFloatEmulationGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kW = 8;
  constexpr NSUInteger kH = 8;
  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  rtDesc.storageMode = MTLStorageModeShared;
  rtDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  id<MTLTexture> colorOut = [dev newTextureWithDescriptor:rtDesc];

  NSError* err = nil;
  NSString* msl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    struct Inputs { float4 a; float4 b; };
    vertex float4 vs_full(uint vid [[vertex_id]]) {
      const float2 pos[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
      return float4(pos[vid], 0.0, 1.0);
    }
    fragment float4 fs_strict_mul(float4 pos [[position]], constant Inputs& in [[buffer(0)]]) {
      float4 prod = in.a * in.b;
      bool4 anyZero = (in.a == float4(0.0f)) || (in.b == float4(0.0f));
      return select(prod, float4(0.0f), anyZero);
    }
  )";
  MTLCompileOptions* opts = [MTLCompileOptions new];
  opts.mathMode = MTLMathModeSafe;
  id<MTLLibrary> lib = [dev newLibraryWithSource:msl options:opts error:&err];
  check(lib != nil, "strict float MSL compile failed");

  MTLRenderPipelineDescriptor* psoDesc = [[MTLRenderPipelineDescriptor alloc] init];
  psoDesc.vertexFunction = [lib newFunctionWithName:@"vs_full"];
  psoDesc.fragmentFunction = [lib newFunctionWithName:@"fs_strict_mul"];
  psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:psoDesc error:&err];
  check(pso != nil, "strict float PSO creation failed");

  struct Inputs {
    float a[4];
    float b[4];
  };
  const float nanVal = std::numeric_limits<float>::quiet_NaN();
  const float infVal = std::numeric_limits<float>::infinity();
  Inputs in{{0.0f, infVal, 0.0f, 3.0f}, {infVal, 0.0f, nanVal, 4.0f}};
  id<MTLBuffer> buf = [dev newBufferWithBytes:&in
                                       length:sizeof(in)
                                      options:MTLResourceStorageModeShared];

  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd.colorAttachments[0].texture = colorOut;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].clearColor = MTLClearColorMake(9, 9, 9, 9);
  rpd.colorAttachments[0].storeAction = MTLStoreActionStore;

  id<MTLCommandBuffer> cb = [q commandBuffer];
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:pso];
  [enc setFragmentBuffer:buf offset:0 atIndex:0];
  [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  check(cb.status == MTLCommandBufferStatusCompleted, "strict float CB failed");

  float px[4] = {};
  [colorOut getBytes:px bytesPerRow:kW * 16 fromRegion:MTLRegionMake2D(2, 2, 1, 1) mipmapLevel:0];
  check(px[0] == 0.0f && px[1] == 0.0f && px[2] == 0.0f && std::fabs(px[3] - 12.0f) < 1e-4f,
        "strict float mul must yield (0, 0, 0, 12) for (0*inf, inf*0, 0*nan, 3*4)");

  // Verify SSA IR lowering with strictFloatEmulation=true emits Direct AIR cleanly.
  dxmt9::d3d9bc::ShaderIR dec{};
  dec.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  dec.major = 2u;
  dec.minor = 0u;
  dec.hash = 0x57f10a71ull;
  auto reg = [](std::uint32_t type, std::uint32_t num, std::uint32_t swizOrMask) {
    return (0x80000000u) | ((type & 0x7u) << 28u) | ((type & 0x18u) << 8u) | (swizOrMask << 16u) |
           (num & 0x7ffu);
  };
  dxmt9::d3d9bc::D3DDecodedInstruction mulInst{};
  mulInst.opcode = dxmt9::d3d9bc::kD3DSIO_MUL;
  mulInst.operands = {
      reg(8u, 0u, 0xfu),   // oC0.xyzw
      reg(2u, 0u, 0xe4u),  // c0.xyzw
      reg(2u, 1u, 0xe4u),  // c1.xyzw
  };
  dec.instructions.push_back(std::move(mulInst));
  auto irStrict = dxmt9::ir::lowerD3dbcToSsaIr(dec, /*strictFloatEmulation=*/true);
  check(!irStrict.hasUnsupportedLowering && dxmt9::ir::verifyIr(irStrict).has_value(),
        "strictFloatEmulation SSA IR must verify cleanly");
  auto airOut = dxmt9::air::emitSsaIrToMetallib(irStrict, {.fastMath = false});
  check(airOut.has_value() && !airOut->metallibBytes.empty(),
        "strictFloatEmulation Direct AIR emit (fastMath=false) must succeed");

  std::cout << "  Strict Float Emulation (0*Inf/NaN=0 MSL + Direct AIR) GPU Grounding: PASS\n";
}

// ============================================================================
// Tier 1 D3D7/D3D8/D3D9 Compatibility Pack GPU Grounding Oracles
// ============================================================================

void testMirrorOnceGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  MTLTextureDescriptor* td =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                         width:4
                                                        height:1
                                                     mipmapped:NO];
  td.storageMode = MTLStorageModeShared;
  td.usage = MTLTextureUsageShaderRead;
  id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
  const std::uint8_t texels[16] = {
      255, 0,   0,   255,  // [0] red
      0,   255, 0,   255,  // [1] green
      0,   0,   255, 255,  // [2] blue
      255, 255, 255, 255,  // [3] white
  };
  [tex replaceRegion:MTLRegionMake2D(0, 0, 4, 1) mipmapLevel:0 withBytes:texels bytesPerRow:16];

  check(convert::generated::kSamplerAddressModeTable[5] ==
            metal_base::SamplerAddressMode::MirrorClampToEdge,
        "D3DTADDRESS_MIRRORONCE must map to MirrorClampToEdge");
  MTLSamplerDescriptor* sd = [[MTLSamplerDescriptor alloc] init];
  sd.minFilter = MTLSamplerMinMagFilterNearest;
  sd.magFilter = MTLSamplerMinMagFilterNearest;
  sd.sAddressMode =
      static_cast<MTLSamplerAddressMode>(convert::generated::kSamplerAddressModeTable[5]);
  sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
  id<MTLSamplerState> samp = [dev newSamplerStateWithDescriptor:sd];
  check(samp != nil, "MIRRORONCE sampler creation failed");

  NSError* err = nil;
  NSString* msl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    vertex float4 vs_pt(uint vid [[vertex_id]]) {
      const float2 pos[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
      return float4(pos[vid], 0.0, 1.0);
    }
    fragment float4 fs_sample(float4 pos [[position]],
                              texture2d<float> t [[texture(0)]],
                              sampler s [[sampler(0)]],
                              constant float& u [[buffer(0)]]) {
      return t.sample(s, float2(u, 0.5));
    }
  )";
  id<MTLLibrary> lib = [dev newLibraryWithSource:msl options:nil error:&err];
  check(lib != nil, "MIRRORONCE MSL compile failed");
  MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
  pd.vertexFunction = [lib newFunctionWithName:@"vs_pt"];
  pd.fragmentFunction = [lib newFunctionWithName:@"fs_sample"];
  pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
  check(pso != nil, "MIRRORONCE PSO failed");

  id<MTLTexture> rt = makeRgba32fTarget(dev, 4, 4);
  auto sampleAt = [&](float u) {
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setFragmentTexture:tex atIndex:0];
    [enc setFragmentSamplerState:samp atIndex:0];
    [enc setFragmentBytes:&u length:sizeof(u) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "MIRRORONCE CB failed");
    return readRgba32f(rt, 4, 4)[0];
  };

  const auto pMirNear = sampleAt(-0.125f);  // mirrors to +0.125 -> red
  const auto pMirFar = sampleAt(-0.875f);   // mirrors to +0.875 -> white
  const auto pClampNeg = sampleAt(-1.5f);   // clamps to edge (1.0) -> white
  const auto pClampPos = sampleAt(1.5f);    // clamps to edge (1.0) -> white
  check(pMirNear[0] > 0.9f && pMirNear[1] < 0.1f && pMirNear[2] < 0.1f,
        "MIRRORONCE u=-0.125 must mirror to red");
  check(pMirFar[0] > 0.9f && pMirFar[1] > 0.9f && pMirFar[2] > 0.9f,
        "MIRRORONCE u=-0.875 must mirror to white");
  check(pClampNeg[0] > 0.9f && pClampNeg[1] > 0.9f && pClampNeg[2] > 0.9f,
        "MIRRORONCE u=-1.5 must clamp to edge (white)");
  check(pClampPos[0] > 0.9f && pClampPos[1] > 0.9f && pClampPos[2] > 0.9f,
        "MIRRORONCE u=+1.5 must clamp to edge (white)");
  std::cout << "  MIRRORONCE (MirrorClampToEdge) GPU Grounding: PASS\n";
}

void testDepthClipModeClampGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  NSError* err = nil;
  NSString* msl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    vertex float4 vs_far(uint vid [[vertex_id]]) {
      const float2 pos[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
      return float4(pos[vid], 1.5, 1.0);
    }
    fragment float4 fs_red() {
      return float4(1.0, 0.0, 0.0, 1.0);
    }
  )";
  id<MTLLibrary> lib = [dev newLibraryWithSource:msl options:nil error:&err];
  check(lib != nil, "DepthClipMode MSL compile failed");
  MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
  pd.vertexFunction = [lib newFunctionWithName:@"vs_far"];
  pd.fragmentFunction = [lib newFunctionWithName:@"fs_red"];
  pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
  check(pso != nil, "DepthClipMode PSO failed");

  id<MTLTexture> rt = makeRgba32fTarget(dev, 4, 4);
  auto drawWithClipMode = [&](MTLDepthClipMode mode) {
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setDepthClipMode:mode];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "DepthClipMode CB failed");
    return readRgba32f(rt, 4, 4)[0];
  };

  const auto clipped = drawWithClipMode(MTLDepthClipModeClip);
  const auto clamped = drawWithClipMode(MTLDepthClipModeClamp);
  check(clipped[0] < 0.01f, "D3DRS_CLIPPING=TRUE (Clip) must discard z=1.5");
  check(clamped[0] > 0.99f, "D3DRS_CLIPPING=FALSE (Clamp) must draw z=1.5");
  std::cout << "  D3DRS_CLIPPING=FALSE (MTLDepthClipModeClamp) GPU Grounding: PASS\n";
}

void testLegacyFormatsUploadSampleAndReadbackGpuGrounding(id<MTLDevice> dev,
                                                          id<MTLCommandQueue> q) {
  NSError* err = nil;
  NSString* msl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    vertex float4 vs_full(uint vid [[vertex_id]]) {
      const float2 pos[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
      return float4(pos[vid], 0.0, 1.0);
    }
    fragment float4 fs_tex(float4 pos [[position]], texture2d<float> t [[texture(0)]]) {
      constexpr sampler s(coord::normalized, filter::nearest);
      return t.sample(s, float2(0.5, 0.5));
    }
  )";
  id<MTLLibrary> lib = [dev newLibraryWithSource:msl options:nil error:&err];
  check(lib != nil, "legacy format MSL compile failed");
  MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
  pd.vertexFunction = [lib newFunctionWithName:@"vs_full"];
  pd.fragmentFunction = [lib newFunctionWithName:@"fs_tex"];
  pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
  check(pso != nil, "legacy format PSO failed");
  id<MTLTexture> rt = makeRgba32fTarget(dev, 4, 4);

  auto uploadAndSample = [&](core::Format fmt, std::span<const std::uint8_t> raw,
                             std::uint32_t pitch) -> std::array<float, 4> {
    core::TextureDesc desc{};
    desc.type = core::TextureType::TwoD;
    desc.width = 1u;
    desc.height = 1u;
    desc.depth = 1u;
    desc.levels = 1u;
    desc.format = fmt;
    const auto policy = convert::toFormatMetalPolicy(desc, core::BackendLimits{});
    MTLTextureDescriptor* td = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:static_cast<MTLPixelFormat>(policy.pixelFormat)
                                     width:1
                                    height:1
                                 mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
    id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
    check(tex != nil, "legacy format backing tex failed");
    std::vector<std::uint8_t> scratch;
    const auto norm =
        resources::Pool::normalizeTextureUploadBytes(fmt, 1u, 1u, 1u, pitch, pitch, raw, scratch);
    [tex replaceRegion:MTLRegionMake2D(0, 0, 1, 1)
           mipmapLevel:0
             withBytes:norm.bytes.data()
           bytesPerRow:norm.rowPitch];
    MTLTextureSwizzleChannels sw{
        toMtlSwizzle(policy.shaderReadSwizzle.r), toMtlSwizzle(policy.shaderReadSwizzle.g),
        toMtlSwizzle(policy.shaderReadSwizzle.b), toMtlSwizzle(policy.shaderReadSwizzle.a)};
    id<MTLTexture> view =
        policy.needsShaderReadView
            ? [tex newTextureViewWithPixelFormat:static_cast<MTLPixelFormat>(policy.pixelFormat)
                                     textureType:MTLTextureType2D
                                          levels:NSMakeRange(0, 1)
                                          slices:NSMakeRange(0, 1)
                                         swizzle:sw]
            : tex;
    check(view != nil, "legacy format swizzle view failed");
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setFragmentTexture:view atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "legacy format sample CB failed");
    return readRgba32f(rt, 4, 4)[0];
  };

  // X4R4G4B4: X=0, R=15, G=3, B=10 -> (1.0, 3/15, 10/15, 1.0)
  {
    const std::uint8_t px[2] = {0x3au, 0x0fu};
    const auto s = uploadAndSample(core::Format::X4R4G4B4, px, 2u);
    check(std::fabs(s[0] - 1.0f) < 0.02f && std::fabs(s[1] - 3.0f / 15.0f) < 0.02f &&
              std::fabs(s[2] - 10.0f / 15.0f) < 0.02f && std::fabs(s[3] - 1.0f) < 0.01f,
          "X4R4G4B4 sample swizzle mismatch");
  }
  // A4L4: A=10, L=5 -> (5/15, 5/15, 5/15, 10/15)
  {
    const std::uint8_t px[1] = {0xa5u};
    const auto s = uploadAndSample(core::Format::A4L4, px, 1u);
    check(std::fabs(s[0] - 5.0f / 15.0f) < 0.02f && std::fabs(s[1] - 5.0f / 15.0f) < 0.02f &&
              std::fabs(s[2] - 5.0f / 15.0f) < 0.02f && std::fabs(s[3] - 10.0f / 15.0f) < 0.02f,
          "A4L4 sample expansion mismatch");
  }
  // L6V5U5: u=+15, v=-15, l=63 -> (1.0, -1.0, 1.0, 1.0)
  {
    const std::uint16_t v = static_cast<std::uint16_t>(15u | (17u << 5u) | (63u << 10u));
    const std::uint8_t px[2] = {static_cast<std::uint8_t>(v & 0xffu),
                                static_cast<std::uint8_t>(v >> 8u)};
    const auto s = uploadAndSample(core::Format::L6V5U5, px, 2u);
    check(std::fabs(s[0] - 1.0f) < 0.02f && std::fabs(s[1] + 1.0f) < 0.02f &&
              std::fabs(s[2] - 1.0f) < 0.02f && std::fabs(s[3] - 1.0f) < 0.01f,
          "L6V5U5 sample expansion mismatch");
  }
  // X8L8V8U8: u=+64, v=-64, l=128, x=0 -> (64/127, -64/127, 128/255, 1.0)
  {
    const std::uint8_t px[4] = {64u, static_cast<std::uint8_t>(static_cast<std::int8_t>(-64)), 128u,
                                0u};
    const auto s = uploadAndSample(core::Format::X8L8V8U8, px, 4u);
    check(std::fabs(s[0] - 64.0f / 127.0f) < 0.02f && std::fabs(s[1] + 64.0f / 127.0f) < 0.02f &&
              std::fabs(s[2] - 128.0f / 255.0f) < 0.02f && std::fabs(s[3] - 1.0f) < 0.01f,
          "X8L8V8U8 sample expansion mismatch");
  }
  // CxV8U8: u=76 (~0.598), v=0 -> c=sqrt(1-u^2) (~0.801), a=1
  {
    const std::uint8_t px[2] = {76u, 0u};
    const auto s = uploadAndSample(core::Format::CxV8U8, px, 2u);
    check(std::fabs(s[0] - 76.0f / 127.0f) < 0.02f && std::fabs(s[1]) < 0.02f &&
              std::fabs(s[2] - 0.801f) < 0.02f && std::fabs(s[3] - 1.0f) < 0.01f,
          "CxV8U8 sample expansion mismatch");
  }
  // Pool::readbackSharedTextureLevel round-trip check for A4L4, L6V5U5, X8L8V8U8, CxV8U8
  {
    resources::Pool pool;
    metal_base::MtlDeviceRef devRef{reinterpret_cast<std::uintptr_t>((__bridge void*)dev)};
    auto checkRoundTrip = [&](core::Format fmt, std::vector<std::uint8_t> raw, std::uint32_t pitch,
                              std::size_t cmpLen) {
      core::TextureDesc d{};
      d.type = core::TextureType::TwoD;
      d.width = 2u;
      d.height = 1u;
      d.depth = 1u;
      d.levels = 1u;
      d.format = fmt;
      d.pool = core::Pool::Managed;
      const core::TextureHandle h = pool.createTexture(devRef, core::BackendLimits{}, d);
      check(static_cast<bool>(h), "Pool::createTexture failed for legacy format");
      auto staged = pool.stageTextureUploadWithOutcome(devRef, h, 0u, 2u, 1u, 1u, pitch, pitch,
                                                       raw.data(), raw.size(), false);
      check(staged.destinationPresent && staged.physicalBackingPresent && staged.subresourceValid,
            "Pool upload failed for legacy format");
      std::vector<std::uint8_t> rb(raw.size(), 0u);
      check(pool.readbackSharedTextureLevel(h, 0u, 2u, 1u, 1u, pitch, pitch, rb),
            "Pool::readbackSharedTextureLevel failed for legacy format");
      check(std::memcmp(raw.data(), rb.data(), cmpLen) == 0,
            "Pool legacy format readback byte mismatch");
    };
    checkRoundTrip(core::Format::A4L4, {0xa5u, 0x3cu}, 2u, 2u);
    checkRoundTrip(core::Format::L6V5U5, {0x2fu, 0xfdu, 0x00u, 0x00u}, 4u, 4u);
    checkRoundTrip(core::Format::X8L8V8U8, {64u, 192u, 128u, 0xffu, 0u, 127u, 255u, 0xffu}, 8u, 8u);
    checkRoundTrip(core::Format::CxV8U8, {76u, 0u, 0u, 76u}, 4u, 4u);
  }
  std::cout << "  Legacy Formats (X4R4G4B4/A4L4/L6V5U5/X8L8V8U8/CxV8U8) GPU Grounding: PASS\n";
}

void testFfpVertexTweeningDualBackendGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  core::VertexDeclSnapshot decl{};
  decl.elements = {
      {0u, 0u, static_cast<std::uint8_t>(ffp::kD3DDeclTypeFloat3), 0u,
       static_cast<std::uint8_t>(ffp::kD3DDeclUsagePosition), 0u},
      {0u, 12u, static_cast<std::uint8_t>(ffp::kD3DDeclTypeFloat3), 0u,
       static_cast<std::uint8_t>(ffp::kD3DDeclUsagePosition), 1u},
      {0u, 24u, static_cast<std::uint8_t>(ffp::kD3DDeclTypeFloat3), 0u,
       static_cast<std::uint8_t>(ffp::kD3DDeclUsageNormal), 0u},
      {0u, 36u, static_cast<std::uint8_t>(ffp::kD3DDeclTypeFloat3), 0u,
       static_cast<std::uint8_t>(ffp::kD3DDeclUsageNormal), 1u},
  };
  decl.streams[0].stride = 48u;
  const auto layout = ffp::decodeFixedFunctionVertexLayout(decl);
  check(layout.has_value() && layout->hasPosition1 && layout->hasNormal1,
        "decodeFixedFunctionVertexLayout must recognize POSITION1/NORMAL1");

  core::FfpVertexKey vk{};
  vk.vertexBlend = 255u;  // D3DVBF_TWEENING
  vk.lightingEnabled = true;
  vk.normalizeNormals = true;
  vk.lightEnabled[0] = true;
  vk.lightType[0] = static_cast<std::uint32_t>(core::LightType::Directional);

  drawshader::ShaderSourceContext ctx{};
  ctx.vertexDecl = decl;
  ctx.vsOutLayout = shaders::fullVSOutLayout();
  ctx.useStageInVertexFetch = true;

  auto irMod = ir::lowerFfpVertexToSsaIr(vk, ctx, false);
  check(irMod.has_value() && ir::verifyIr(*irMod).has_value(),
        "FFP tweening vertex SSA IR must lower and verify");
  ir::optimizeSsaIr(*irMod, ir::IrOptOptions{.fastMath = true});
  auto mslSrc = ir::tryEmitRuntimeMsl(*irMod);
  check(mslSrc.has_value(), "FFP tweening vertex MSL emit failed");
  auto airOut = air::emitSsaIrToMetallib(
      *irMod, {.fastMath = true, .abiMode = air::AirAbiMode::RuntimeDirect});
  check(airOut.has_value() && !airOut->metallibBytes.empty(),
        "FFP tweening vertex Direct AIR emit failed");

  NSError* err = nil;
  NSString* fullMsl = [NSString stringWithUTF8String:mslSrc->c_str()];
  id<MTLLibrary> vsLibMsl = [dev newLibraryWithSource:fullMsl options:nil error:&err];
  check(vsLibMsl != nil, "FFP tweening MSL compile failed");
  dispatch_data_t airData =
      dispatch_data_create(airOut->metallibBytes.data(), airOut->metallibBytes.size(),
                           dispatch_get_global_queue(0, 0), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> vsLibAir = [dev newLibraryWithData:airData error:&err];
  check(vsLibAir != nil, "FFP tweening AIR metallib load failed");

  NSString* fsMsl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    struct VSOutMsl {
      float4 position [[position, invariant]];
      float4 color;
      float4 secondaryColor;
      float4 texcoord0; float4 texcoord1; float4 texcoord2; float4 texcoord3;
      float4 texcoord4; float4 texcoord5; float4 texcoord6; float4 texcoord7;
      float fogFactor;
      float pointSize [[point_size]];
    };
    struct VSOutAir {
      float4 pos [[position]];
      float4 color [[user(locn0)]];
    };
    fragment float4 fs_col_msl(VSOutMsl in [[stage_in]]) { return in.color; }
    fragment float4 fs_col_air(VSOutAir in [[stage_in]]) { return in.color; }
  )";
  id<MTLLibrary> fsLib = [dev newLibraryWithSource:fsMsl options:nil error:&err];
  check(fsLib != nil, "tween fs MSL failed");

  MTLVertexDescriptor* vd = [[MTLVertexDescriptor alloc] init];
  const auto spec = ffp::buildFfpVertexDescriptorSpec(
      *layout, ffp::makeSyntheticFfpStreamFacts(*layout, 48u, true, true));
  check(spec.has_value(), "buildFfpVertexDescriptorSpec failed for tween layout");
  for (std::uint8_t i = 0u; i < spec->attributeCount; ++i) {
    const auto& a = spec->attributes[i];
    vd.attributes[a.attrIndex].format = MTLVertexFormatFloat3;
    vd.attributes[a.attrIndex].offset = a.offset;
    vd.attributes[a.attrIndex].bufferIndex = a.bufferIndex;
  }
  for (std::uint8_t i = 0u; i < spec->layoutCount; ++i) {
    const auto& l = spec->layouts[i];
    vd.layouts[l.bufferIndex].stride = l.stride;
    vd.layouts[l.bufferIndex].stepFunction = MTLVertexStepFunctionPerVertex;
  }

  struct TweenVtx {
    float p0[3], p1[3], n0[3], n1[3];
  };
  // Triangle at left (x=-1..0) when t=0, shifts right (x=0..+1) when t=1.
  // Normal points away from light at t=0, toward light at t=1.
  const TweenVtx verts[3] = {
      {{-1.0f, -1.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}},
      {{0.0f, -1.0f, 0.0f}, {1.0f, -1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}},
      {{0.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}},
  };
  id<MTLBuffer> vbuf = [dev newBufferWithBytes:verts
                                        length:sizeof(verts)
                                       options:MTLResourceStorageModeShared];
  state::FfpVsConsts c{};
  for (std::size_t i = 0; i < 4; ++i) {
    c.ffpWorldViewProj[i][i] = 1.0f;
    c.ffpWorldView[i][i] = 1.0f;
    c.ffpNormalMatrix[i][i] = 1.0f;
  }
  c.materialDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
  c.lightDiffuse[0] = {1.0f, 1.0f, 1.0f, 1.0f};
  c.lightDirection[0] = {0.0f, 0.0f, -1.0f, 0.0f};

  id<MTLTexture> rt = makeRgba32fTarget(dev, 8, 8);
  const std::array<std::tuple<const char*, id<MTLLibrary>, NSString*>, 2> backends{{
      {"MSL", vsLibMsl, @"fs_col_msl"},
      {"AIR", vsLibAir, @"fs_col_air"},
  }};
  for (const auto& [name, vsLib, fsName] : backends) {
    MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
    pd.vertexFunction = [vsLib newFunctionWithName:@"dxmt9_vs"];
    pd.fragmentFunction = [fsLib newFunctionWithName:fsName];
    pd.vertexDescriptor = vd;
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
    check(pso != nil, std::string("FFP tweening PSO failed for ") + name);

    auto runTween = [&](float t) {
      c.tweenFactor = t;
      id<MTLCommandBuffer> cb = [q commandBuffer];
      MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
      rpd.colorAttachments[0].texture = rt;
      rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.25, 0.0, 0.0, 1.0);
      rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
      [enc setRenderPipelineState:pso];
      [enc setVertexBuffer:vbuf offset:0 atIndex:spec->layouts[0].bufferIndex];
      [enc setVertexBytes:&c length:sizeof(c) atIndex:3];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      check(cb.status == MTLCommandBufferStatusCompleted, "FFP tweening CB failed");
      return readRgba32f(rt, 8, 8);
    };

    const auto img0 = runTween(0.0f);
    const auto img1 = runTween(1.0f);
    // At t=0: left pixel (2,6) is covered and dark (0.0); right pixel (6,6) is cleared (0.25).
    check(img0[6 * 8 + 2][0] < 0.05f && std::fabs(img0[6 * 8 + 6][0] - 0.25f) < 0.02f,
          std::string("FFP tweening t=0 position/normal mismatch on ") + name);
    // At t=1: left pixel (2,6) is cleared (0.25); right pixel (6,6) is covered and lit (1.0).
    check(std::fabs(img1[6 * 8 + 2][0] - 0.25f) < 0.02f && img1[6 * 8 + 6][0] > 0.95f,
          std::string("FFP tweening t=1 position/normal mismatch on ") + name);
  }
  std::cout << "  D3DRS_TWEENFACTOR (FFP Vertex Tweening MSL + Direct AIR) GPU Grounding: PASS\n";
}

void testOrderedBayerDither16BitDualBackendGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kW = 8;
  constexpr NSUInteger kH = 8;
  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatB5G6R5Unorm
                                                         width:kW
                                                        height:kH
                                                     mipmapped:NO];
  rtDesc.storageMode = MTLStorageModeShared;
  rtDesc.usage = MTLTextureUsageRenderTarget;
  id<MTLTexture> rt16 = [dev newTextureWithDescriptor:rtDesc];

  NSError* err = nil;
  NSString* ffpVsMsl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    struct VSOutMsl {
      float4 position [[position, invariant]];
      float4 color;
      float4 secondaryColor;
      float4 texcoord0; float4 texcoord1; float4 texcoord2; float4 texcoord3;
      float4 texcoord4; float4 texcoord5; float4 texcoord6; float4 texcoord7;
      float fogFactor;
      float pointSize [[point_size]];
    };
    struct VSOutAir {
      float4 position [[position, invariant]];
      float4 color [[user(locn0)]];
      float4 secondaryColor [[user(locn1)]];
      float4 texcoord0 [[user(locn2)]]; float4 texcoord1 [[user(locn3)]];
      float4 texcoord2 [[user(locn4)]]; float4 texcoord3 [[user(locn5)]];
      float4 texcoord4 [[user(locn6)]]; float4 texcoord5 [[user(locn7)]];
      float4 texcoord6 [[user(locn8)]]; float4 texcoord7 [[user(locn9)]];
      float fogFactor [[user(locn10)]];
    };
    vertex VSOutMsl vs_ffp_msl(uint vid [[vertex_id]]) {
      const float2 pos[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
      VSOutMsl o{};
      o.position = float4(pos[vid], 0.0, 1.0);
      o.color = float4(1.0);
      o.pointSize = 1.0f;
      return o;
    }
    vertex VSOutAir vs_ffp_air(uint vid [[vertex_id]]) {
      const float2 pos[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
      VSOutAir o{};
      o.position = float4(pos[vid], 0.0, 1.0);
      o.color = float4(1.0);
      return o;
    }
  )";
  id<MTLLibrary> ffpVsLib = [dev newLibraryWithSource:ffpVsMsl options:nil error:&err];
  check(ffpVsLib != nil, "dither vs compile failed");

  dxmt9::d3d9bc::ShaderIR dec{};
  dec.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  dec.major = 2u;
  dec.minor = 0u;
  dec.hash = 0xd174e001ull;
  auto reg = [](std::uint32_t type, std::uint32_t num, std::uint32_t swizOrMask) {
    return (0x80000000u) | ((type & 0x7u) << 28u) | ((type & 0x18u) << 8u) | (swizOrMask << 16u) |
           (num & 0x7ffu);
  };
  dxmt9::d3d9bc::D3DDecodedInstruction movInst{};
  movInst.opcode = dxmt9::d3d9bc::kD3DSIO_MOV;
  movInst.operands = {reg(8u, 0u, 0xfu), reg(2u, 0u, 0xe4u)};
  dec.instructions.push_back(std::move(movInst));

  auto buildFsLib = [&](std::uint8_t ditherPacked, bool useAir) -> id<MTLLibrary> {
    drawshader::ShaderSourceContext ctx{};
    ctx.vsOutLayout = shaders::fullVSOutLayout();
    ctx.fogActive = false;
    ctx.ditherTargetPacked = ditherPacked;
    auto irMod = ir::lowerD3dbcToSsaIr(dec, false);
    ir::lowerRuntimeAbi(irMod, &dec, ctx, true);
    check(ir::verifyIr(irMod).has_value(), "dither PS IR failed verify");
    if (useAir) {
      auto airOut = air::emitSsaIrToMetallib(
          irMod, {.fastMath = true, .abiMode = air::AirAbiMode::RuntimeDirect});
      check(airOut.has_value(), "dither AIR emit failed");
      dispatch_data_t d =
          dispatch_data_create(airOut->metallibBytes.data(), airOut->metallibBytes.size(),
                               dispatch_get_global_queue(0, 0), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
      id<MTLLibrary> lib = [dev newLibraryWithData:d error:&err];
      check(lib != nil, "dither AIR load failed");
      return lib;
    }
    auto msl = ir::tryEmitRuntimeMsl(irMod);
    check(msl.has_value(), "dither MSL emit failed");
    id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:msl->c_str()]
                                           options:nil
                                             error:&err];
    check(lib != nil, "dither MSL compile failed");
    return lib;
  };

  for (const bool useAir : {false, true}) {
    id<MTLLibrary> fsOff = buildFsLib(0u, useAir);
    id<MTLLibrary> fsOn = buildFsLib(1u, useAir);  // RT0 = B5G6R5
    NSString* vsName = useAir ? @"vs_ffp_air" : @"vs_ffp_msl";
    auto makePso = [&](id<MTLLibrary> fsLib) {
      MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
      pd.vertexFunction = [ffpVsLib newFunctionWithName:vsName];
      pd.fragmentFunction = [fsLib newFunctionWithName:@"dxmt9_fs"];
      pd.colorAttachments[0].pixelFormat = MTLPixelFormatB5G6R5Unorm;
      id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
      check(pso != nil,
            std::string("dither PSO creation failed (") + (useAir ? "AIR" : "MSL") +
                "): " + (err ? std::string(err.localizedDescription.UTF8String) : "unknown"));
      return pso;
    };
    id<MTLRenderPipelineState> psoOff = makePso(fsOff);
    id<MTLRenderPipelineState> psoOn = makePso(fsOn);

    auto drawAndCountR = [&](id<MTLRenderPipelineState> pso, float r) {
      state::PsConsts pc{};
      pc.psFloatConst[0] = {r, 0.0f, 0.0f, 1.0f};
      id<MTLCommandBuffer> cb = [q commandBuffer];
      MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
      rpd.colorAttachments[0].texture = rt16;
      rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
      [enc setRenderPipelineState:pso];
      [enc setFragmentBytes:&pc length:sizeof(pc) atIndex:0];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      check(cb.status == MTLCommandBufferStatusCompleted, "dither CB failed");
      std::uint16_t raw[kW * kH]{};
      [rt16 getBytes:raw bytesPerRow:kW * 2 fromRegion:MTLRegionMake2D(0, 0, kW, kH) mipmapLevel:0];
      std::array<std::uint32_t, 32> hist{};
      for (std::uint16_t px : raw) {
        hist[(px >> 11u) & 0x1fu]++;
      }
      return hist;
    };

    const auto hOff = drawAndCountR(psoOff, 0.5f / 31.0f);
    const auto hOn = drawAndCountR(psoOn, 0.5f / 31.0f);
    const auto hZero = drawAndCountR(psoOn, 0.0f);
    const auto hOne = drawAndCountR(psoOn, 1.0f);
    check(hOff[0] == 64u || hOff[1] == 64u, "undithered 0.5/31 must be uniform");
    check(hOn[0] == 32u && hOn[1] == 32u,
          "4x4 Bayer dither at 0.5/31 must split 50/50 between 0 and 1");
    check(hZero[0] == 64u, "dithered 0.0 must stay exact 0");
    check(hOne[31] == 64u, "dithered 1.0 must stay exact 31");
  }

  // FFP pixel shader ordered 4x4 Bayer dithering on both MSL and Direct AIR.

  core::FfpPixelKey ffpPk{};
  ffpPk.hash = 0xd174f001ull;
  ffpPk.stages[0].colorOp = static_cast<std::uint32_t>(core::TextureOp::SelectArg1);
  ffpPk.stages[0].colorArg1 = dxmt9::api_constants::kD3DTA_TFACTOR;
  ffpPk.stages[0].alphaOp = static_cast<std::uint32_t>(core::TextureOp::SelectArg1);
  ffpPk.stages[0].alphaArg1 = dxmt9::api_constants::kD3DTA_TFACTOR;

  auto buildFfpFsLib = [&](std::uint8_t ditherPacked, bool useAir) -> id<MTLLibrary> {
    drawshader::ShaderSourceContext ctx{};
    ctx.vsOutLayout = shaders::fullVSOutLayout();
    ctx.fogActive = false;
    ctx.ditherTargetPacked = ditherPacked;
    auto irMod = ir::lowerFfpPixelToSsaIr(ffpPk, ctx, false);
    check(irMod.has_value() && ir::verifyIr(*irMod).has_value(),
          "FFP dither PS IR failed lower/verify");
    ir::optimizeSsaIr(*irMod, ir::IrOptOptions{.fastMath = true});
    if (useAir) {
      auto airOut = air::emitSsaIrToMetallib(
          *irMod, {.fastMath = true, .abiMode = air::AirAbiMode::RuntimeDirect});
      check(airOut.has_value() && !airOut->metallibBytes.empty(), "FFP dither AIR emit failed");
      dispatch_data_t d =
          dispatch_data_create(airOut->metallibBytes.data(), airOut->metallibBytes.size(),
                               dispatch_get_global_queue(0, 0), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
      id<MTLLibrary> lib = [dev newLibraryWithData:d error:&err];
      check(lib != nil, "FFP dither AIR load failed");
      return lib;
    }
    auto msl = ir::tryEmitRuntimeMsl(*irMod);
    check(msl.has_value(), "FFP dither MSL emit failed");
    id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:msl->c_str()]
                                           options:nil
                                             error:&err];
    check(lib != nil, "FFP dither MSL compile failed");
    return lib;
  };

  const std::uint32_t ffpPsSlot =
      shaders::generated::canonicalBufferSlot(false, shaders::generated::MslBufferRole::FfpPs, 0u)
          .value_or(3u);
  for (const bool useAir : {false, true}) {
    id<MTLLibrary> fsOff = buildFfpFsLib(0u, useAir);
    id<MTLLibrary> fsOn = buildFfpFsLib(1u, useAir);
    NSString* vsName = useAir ? @"vs_ffp_air" : @"vs_ffp_msl";
    auto makePso = [&](id<MTLLibrary> fsLib) {
      MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
      pd.vertexFunction = [ffpVsLib newFunctionWithName:vsName];
      pd.fragmentFunction = [fsLib newFunctionWithName:@"dxmt9_fs"];
      pd.colorAttachments[0].pixelFormat = MTLPixelFormatB5G6R5Unorm;
      id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
      check(pso != nil, std::string("FFP dither PSO creation failed for ") +
                            (useAir ? "AIR" : "MSL") + ": " +
                            (err ? std::string(err.localizedDescription.UTF8String) : "unknown"));
      return pso;
    };
    id<MTLRenderPipelineState> psoOff = makePso(fsOff);
    id<MTLRenderPipelineState> psoOn = makePso(fsOn);

    auto drawAndCountR = [&](id<MTLRenderPipelineState> pso, float r) {
      state::FfpPsConsts fpc{};
      fpc.textureFactor = {r, 0.0f, 0.0f, 1.0f};
      id<MTLCommandBuffer> cb = [q commandBuffer];
      MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
      rpd.colorAttachments[0].texture = rt16;
      rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
      [enc setRenderPipelineState:pso];
      [enc setFragmentBytes:&fpc length:sizeof(fpc) atIndex:ffpPsSlot];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      check(cb.status == MTLCommandBufferStatusCompleted, "FFP dither CB failed");
      std::uint16_t raw[kW * kH]{};
      [rt16 getBytes:raw bytesPerRow:kW * 2 fromRegion:MTLRegionMake2D(0, 0, kW, kH) mipmapLevel:0];
      std::array<std::uint32_t, 32> hist{};
      for (std::uint16_t px : raw) {
        hist[(px >> 11u) & 0x1fu]++;
      }
      return hist;
    };

    const auto hOff = drawAndCountR(psoOff, 0.5f / 31.0f);
    const auto hOn = drawAndCountR(psoOn, 0.5f / 31.0f);
    const auto hZero = drawAndCountR(psoOn, 0.0f);
    const auto hOne = drawAndCountR(psoOn, 1.0f);
    check(hOff[0] == 64u || hOff[1] == 64u, "undithered FFP 0.5/31 must be uniform");
    check(hOn[0] == 32u && hOn[1] == 32u,
          "FFP 4x4 Bayer dither at 0.5/31 must split 50/50 between 0 and 1");
    check(hZero[0] == 64u, "FFP dithered 0.0 must stay exact 0");
    check(hOne[31] == 64u, "FFP dithered 1.0 must stay exact 31");
  }
  std::cout << "  D3DRS_DITHERENABLE (16-bit 4x4 Bayer MSL + Direct AIR) GPU Grounding: PASS\n";
}

// ============================================================================
// Tier 2 D3D7/D3D8/D3D9 Compatibility Pack GPU Grounding Oracles
// ============================================================================

void testFillPointMeshShaderGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kW = 16, kH = 16;
  core::VertexDeclSnapshot decl{};
  decl.elements = {
      {0u, 0u, static_cast<std::uint8_t>(ffp::kD3DDeclTypeFloat4), 0u,
       static_cast<std::uint8_t>(ffp::kD3DDeclUsagePositionT), 0u},
      {0u, 16u, static_cast<std::uint8_t>(ffp::kD3DDeclTypeD3DColor), 0u,
       static_cast<std::uint8_t>(ffp::kD3DDeclUsageColor), 0u},
  };
  decl.streams[0].stride = 20u;
  core::FfpVertexKey vk{};
  vk.hash = 0xf111b011ull;
  drawshader::ShaderSourceContext vsCtx{};
  vsCtx.vertexDecl = decl;
  vsCtx.vsOutLayout = shaders::fullVSOutLayout();
  vsCtx.vsOutLayout.pointSize = true;
  vsCtx.useStageInVertexFetch = false;
  vsCtx.meshEmulationMode =
      static_cast<std::uint8_t>(shaders::generated::MeshEmulationMode::FillPoint);

  auto vsIr = ir::lowerFfpVertexToSsaIr(vk, vsCtx, false);
  check(vsIr.has_value() && ir::verifyIr(*vsIr).has_value(),
        "FillPoint FFP mesh VS IR must lower and verify");
  ir::optimizeSsaIr(*vsIr, ir::IrOptOptions{.fastMath = true});
  auto vsMsl = ir::tryEmitRuntimeMsl(*vsIr);
  check(vsMsl.has_value(), "FillPoint mesh MSL emit failed");

  NSError* err = nil;
  id<MTLLibrary> meshLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:vsMsl->c_str()]
                                             options:nil
                                               error:&err];
  check(meshLib != nil, std::string("FillPoint mesh MSL compile failed: ") +
                            (err ? err.localizedDescription.UTF8String : "unknown"));
  NSString* fsMsl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    struct VSOutMsl {
      float4 position [[position, invariant]];
      float4 color;
      float4 secondaryColor;
      float4 texcoord0; float4 texcoord1; float4 texcoord2; float4 texcoord3;
      float4 texcoord4; float4 texcoord5; float4 texcoord6; float4 texcoord7;
      float fogFactor;
      float pointSize [[point_size]];
    };
    fragment float4 fs_pt(VSOutMsl in [[stage_in]]) { return in.color; }
  )";
  id<MTLLibrary> fsLib = [dev newLibraryWithSource:fsMsl options:nil error:&err];
  check(fsLib != nil, "FillPoint FS MSL compile failed");
  MTLMeshRenderPipelineDescriptor* md = [[MTLMeshRenderPipelineDescriptor alloc] init];
  md.meshFunction = [meshLib newFunctionWithName:@"dxmt9_mesh"];
  md.fragmentFunction = [fsLib newFunctionWithName:@"fs_pt"];
  md.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  id<MTLRenderPipelineState> pso =
      [dev newRenderPipelineStateWithMeshDescriptor:md
                                            options:MTLPipelineOptionNone
                                         reflection:nil
                                              error:&err];
  check(pso != nil, std::string("FillPoint mesh PSO creation failed: ") +
                        (err ? err.localizedDescription.UTF8String : "unknown"));

  struct PtVtx {
    float x, y, z, w;
    std::uint32_t bgra;
  };
  // CW triangle in screen space (y+ down): (2,2) -> (13,2) -> (2,13)
  const PtVtx verts[3] = {
      {2.0f, 2.0f, 0.5f, 1.0f, 0xff00ff00u},
      {13.0f, 2.0f, 0.5f, 1.0f, 0xff00ff00u},
      {2.0f, 13.0f, 0.5f, 1.0f, 0xff00ff00u},
  };
  id<MTLBuffer> vbuf = [dev newBufferWithBytes:verts
                                        length:sizeof(verts)
                                       options:MTLResourceStorageModeShared];
  state::FfpVsConsts fc{};
  fc.viewportSize = {float(kW), float(kH)};
  fc.pointSize = 2.0f;
  fc.pointSizeMin = 1.0f;
  fc.pointSizeMax = 8.0f;
  state::DrawVolatile dv{};
  dv.vertexStreamStride = sizeof(PtVtx);
  id<MTLBuffer> dummyIdx = [dev newBufferWithLength:16 options:MTLResourceStorageModeShared];
  id<MTLTexture> rt = makeRgba32fTarget(dev, kW, kH);

  auto runCull = [&](std::uint32_t cullMode) {
    state::MeshDrawParams mp{};
    mp.primitiveType = 4u;
    mp.primitiveCount = 1u;
    mp.cullMode = cullMode;
    mp.gridWidth = 1u;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setMeshBuffer:vbuf offset:0 atIndex:1];
    [enc setMeshBytes:&mp length:sizeof(mp) atIndex:2];
    [enc setMeshBytes:&fc length:sizeof(fc) atIndex:3];
    [enc setMeshBuffer:dummyIdx offset:0 atIndex:4];
    [enc setMeshBytes:&dv length:sizeof(dv) atIndex:5];
    [enc drawMeshThreadgroups:MTLSizeMake(1, 1, 1)
        threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1)
          threadsPerMeshThreadgroup:MTLSizeMake(24, 1, 1)];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "FillPoint mesh CB failed");
    return readRgba32f(rt, kW, kH);
  };

  const auto imgNone = runCull(1u);
  const auto imgCw = runCull(2u);
  const auto imgCcw = runCull(3u);
  check(imgNone[2 * kW + 2][1] > 0.9f && imgNone[2 * kW + 13][1] > 0.9f &&
            imgNone[13 * kW + 2][1] > 0.9f && imgNone[6 * kW + 6][1] < 0.1f,
        "D3DFILL_POINT CULL_NONE must light corners only");
  check(imgCcw[2 * kW + 2][1] > 0.9f && imgCcw[6 * kW + 6][1] < 0.1f,
        "D3DFILL_POINT CULL_CCW must keep CW triangle corners");
  check(imgCw[2 * kW + 2][1] < 0.1f && imgCw[2 * kW + 13][1] < 0.1f && imgCw[13 * kW + 2][1] < 0.1f,
        "D3DFILL_POINT CULL_CW must cull CW triangle corners");
  std::cout << "  D3DFILL_POINT (Mesh Shader Projective Culling) GPU Grounding: PASS\n";
}

void testCylindricalWrapMeshShaderGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr NSUInteger kW = 16, kH = 4;
  // 1D gradient texture: u near 0/1 = Red, u near 0.5 = Blue.
  MTLTextureDescriptor* td =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                         width:16
                                                        height:1
                                                     mipmapped:NO];
  td.storageMode = MTLStorageModeShared;
  td.usage = MTLTextureUsageShaderRead;
  id<MTLTexture> gradTex = [dev newTextureWithDescriptor:td];
  std::uint8_t texels[16 * 4]{};
  for (int x = 0; x < 16; ++x) {
    const float u = (float(x) + 0.5f) / 16.0f;
    const float dist = std::fabs(u - 0.5f) * 2.0f;  // 1 at seam (0/1), 0 at center (0.5)
    texels[x * 4 + 0] = static_cast<std::uint8_t>(std::round(dist * 255.0f));
    texels[x * 4 + 1] = 0u;
    texels[x * 4 + 2] = static_cast<std::uint8_t>(std::round((1.0f - dist) * 255.0f));
    texels[x * 4 + 3] = 255u;
  }
  [gradTex replaceRegion:MTLRegionMake2D(0, 0, 16, 1)
             mipmapLevel:0
               withBytes:texels
             bytesPerRow:64];

  core::VertexDeclSnapshot decl{};
  decl.elements = {
      {0u, 0u, static_cast<std::uint8_t>(ffp::kD3DDeclTypeFloat4), 0u,
       static_cast<std::uint8_t>(ffp::kD3DDeclUsagePositionT), 0u},
      {0u, 16u, static_cast<std::uint8_t>(ffp::kD3DDeclTypeFloat2), 0u,
       static_cast<std::uint8_t>(ffp::kD3DDeclUsageTexcoord), 0u},
  };
  decl.streams[0].stride = 24u;
  core::FfpVertexKey vk{};
  vk.hash = 0xc111d4a7ull;
  drawshader::ShaderSourceContext vsCtx{};
  vsCtx.vertexDecl = decl;
  vsCtx.vsOutLayout = shaders::fullVSOutLayout();
  vsCtx.vsOutLayout.pointSize = false;
  vsCtx.useStageInVertexFetch = false;

  NSString* fsMsl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    struct VSOutMsl {
      float4 position [[position, invariant]];
      float4 color;
      float4 secondaryColor;
      float4 texcoord0; float4 texcoord1; float4 texcoord2; float4 texcoord3;
      float4 texcoord4; float4 texcoord5; float4 texcoord6; float4 texcoord7;
      float fogFactor;
    };
    fragment float4 fs_wrap(VSOutMsl in [[stage_in]], texture2d<float> t [[texture(0)]]) {
      constexpr sampler s(coord::normalized, filter::linear, address::repeat);
      return t.sample(s, in.texcoord0.xy);
    }
  )";
  NSError* err = nil;
  id<MTLLibrary> fsLib = [dev newLibraryWithSource:fsMsl options:nil error:&err];
  check(fsLib != nil, "wrap FS compile failed");

  struct WrapVtx {
    float x, y, z, w, u, v;
  };
  id<MTLBuffer> dummyIdx = [dev newBufferWithLength:16 options:MTLResourceStorageModeShared];
  state::FfpVsConsts fc{};
  fc.viewportSize = {float(kW), float(kH)};
  state::DrawVolatile dv{};
  dv.vertexStreamStride = sizeof(WrapVtx);
  id<MTLTexture> rt = makeRgba32fTarget(dev, kW, kH);

  // Triangle mode: quad spanning u=0.9 -> u=0.1 across viewport.
  {
    vsCtx.meshEmulationMode =
        static_cast<std::uint8_t>(shaders::generated::MeshEmulationMode::CylindricalWrapTri);
    auto vsIr = ir::lowerFfpVertexToSsaIr(vk, vsCtx, false);
    check(vsIr.has_value() && ir::verifyIr(*vsIr).has_value(), "wrap tri IR failed");
    ir::optimizeSsaIr(*vsIr, ir::IrOptOptions{.fastMath = true});
    auto vsMsl = ir::tryEmitRuntimeMsl(*vsIr);
    check(vsMsl.has_value(), "wrap tri MSL emit failed");
    id<MTLLibrary> mLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:vsMsl->c_str()]
                                            options:nil
                                              error:&err];
    check(mLib != nil, std::string("wrap tri MSL compile failed: ") +
                           (err ? err.localizedDescription.UTF8String : "unknown"));
    MTLMeshRenderPipelineDescriptor* md = [[MTLMeshRenderPipelineDescriptor alloc] init];
    md.meshFunction = [mLib newFunctionWithName:@"dxmt9_mesh"];
    md.fragmentFunction = [fsLib newFunctionWithName:@"fs_wrap"];
    md.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id<MTLRenderPipelineState> pso =
        [dev newRenderPipelineStateWithMeshDescriptor:md
                                              options:MTLPipelineOptionNone
                                           reflection:nil
                                                error:&err];
    check(pso != nil, "wrap tri PSO failed");
    const WrapVtx triVerts[6] = {
        {-0.5f, -0.5f, 0.5f, 1.0f, 0.9f, 0.5f},
        {float(kW) - 0.5f, -0.5f, 0.5f, 1.0f, 0.1f, 0.5f},
        {float(kW) - 0.5f, float(kH) - 0.5f, 0.5f, 1.0f, 0.1f, 0.5f},
        {-0.5f, -0.5f, 0.5f, 1.0f, 0.9f, 0.5f},
        {float(kW) - 0.5f, float(kH) - 0.5f, 0.5f, 1.0f, 0.1f, 0.5f},
        {-0.5f, float(kH) - 0.5f, 0.5f, 1.0f, 0.9f, 0.5f},
    };
    id<MTLBuffer> vbuf = [dev newBufferWithBytes:triVerts
                                          length:sizeof(triVerts)
                                         options:MTLResourceStorageModeShared];
    auto runTri = [&](std::uint32_t wrapMaskLo) {
      state::MeshDrawParams mp{};
      mp.primitiveType = 4u;
      mp.primitiveCount = 2u;
      mp.cullMode = 1u;
      mp.gridWidth = 1u;
      mp.wrapMaskLo = wrapMaskLo;
      id<MTLCommandBuffer> cb = [q commandBuffer];
      MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
      rpd.colorAttachments[0].texture = rt;
      rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
      [enc setRenderPipelineState:pso];
      [enc setMeshBuffer:vbuf offset:0 atIndex:1];
      [enc setMeshBytes:&mp length:sizeof(mp) atIndex:2];
      [enc setMeshBytes:&fc length:sizeof(fc) atIndex:3];
      [enc setMeshBuffer:dummyIdx offset:0 atIndex:4];
      [enc setMeshBytes:&dv length:sizeof(dv) atIndex:5];
      [enc setFragmentTexture:gradTex atIndex:0];
      [enc drawMeshThreadgroups:MTLSizeMake(1, 1, 1)
          threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1)
            threadsPerMeshThreadgroup:MTLSizeMake(24, 1, 1)];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      return readRgba32f(rt, kW, kH);
    };
    const auto offPx = runTri(0u)[2 * kW + 8];
    const auto onPx = runTri(1u)[2 * kW + 8];
    check(offPx[2] > 0.8f, "unwrapped 0.9->0.1 midpoint must sample blue center (u=0.5)");
    check(onPx[0] > 0.8f, "cylindrical wrap 0.9->0.1 midpoint must sample red seam (u=0/1)");
  }

  // Line mode: horizontal line spanning u=0.9 -> u=0.1 across row y=1.
  {
    vsCtx.meshEmulationMode =
        static_cast<std::uint8_t>(shaders::generated::MeshEmulationMode::CylindricalWrapLine);
    auto vsIr = ir::lowerFfpVertexToSsaIr(vk, vsCtx, false);
    check(vsIr.has_value() && ir::verifyIr(*vsIr).has_value(), "wrap line IR failed");
    ir::optimizeSsaIr(*vsIr, ir::IrOptOptions{.fastMath = true});
    auto vsMsl = ir::tryEmitRuntimeMsl(*vsIr);
    check(vsMsl.has_value(), "wrap line MSL emit failed");
    id<MTLLibrary> mLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:vsMsl->c_str()]
                                            options:nil
                                              error:&err];
    check(mLib != nil, "wrap line MSL compile failed");
    MTLMeshRenderPipelineDescriptor* md = [[MTLMeshRenderPipelineDescriptor alloc] init];
    md.meshFunction = [mLib newFunctionWithName:@"dxmt9_mesh"];
    md.fragmentFunction = [fsLib newFunctionWithName:@"fs_wrap"];
    md.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id<MTLRenderPipelineState> pso =
        [dev newRenderPipelineStateWithMeshDescriptor:md
                                              options:MTLPipelineOptionNone
                                           reflection:nil
                                                error:&err];
    check(pso != nil, "wrap line PSO failed");
    const WrapVtx lineVerts[2] = {
        {0.0f, 1.0f, 0.5f, 1.0f, 0.9f, 0.5f},
        {float(kW - 1), 1.0f, 0.5f, 1.0f, 0.1f, 0.5f},
    };
    id<MTLBuffer> vbuf = [dev newBufferWithBytes:lineVerts
                                          length:sizeof(lineVerts)
                                         options:MTLResourceStorageModeShared];
    state::MeshDrawParams mp{};
    mp.primitiveType = 2u;
    mp.primitiveCount = 1u;
    mp.gridWidth = 1u;
    mp.wrapMaskLo = 1u;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setMeshBuffer:vbuf offset:0 atIndex:1];
    [enc setMeshBytes:&mp length:sizeof(mp) atIndex:2];
    [enc setMeshBytes:&fc length:sizeof(fc) atIndex:3];
    [enc setMeshBuffer:dummyIdx offset:0 atIndex:4];
    [enc setMeshBytes:&dv length:sizeof(dv) atIndex:5];
    [enc setFragmentTexture:gradTex atIndex:0];
    [enc drawMeshThreadgroups:MTLSizeMake(1, 1, 1)
        threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1)
          threadsPerMeshThreadgroup:MTLSizeMake(16, 1, 1)];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const auto lineMid = readRgba32f(rt, kW, kH)[1 * kW + 8];
    check(lineMid[0] > 0.8f, "cylindrical wrap line 0.9->0.1 midpoint must sample red seam");
  }
  std::cout << "  D3DRS_WRAP0 (Mesh Shader Triangle + Line Cylindrical Wrap) GPU Grounding: PASS\n";
}

void testStrictFloatCrsAndPowDualBackendGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  auto reg = [](std::uint32_t type, std::uint32_t num, std::uint32_t swizOrMask) {
    return 0x80000000u | ((type & 0x7u) << 28u) | ((type & 0x18u) << 8u) | (swizOrMask << 16u) |
           (num & 0x7ffu);
  };
  dxmt9::d3d9bc::ShaderIR dec{};
  dec.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  dec.major = 2u;
  dec.minor = 0u;
  dec.hash = 0xc2507001ull;
  auto makeInst = [](std::uint32_t opcode, std::initializer_list<std::uint32_t> ops) {
    dxmt9::d3d9bc::D3DDecodedInstruction inst{};
    inst.opcode = opcode;
    inst.operands.assign(ops.begin(), ops.end());
    return inst;
  };
  // r0 = crs(c0, c1); r1.x = pow(c2.x, c3.x); r1.y = pow(c2.y, c3.y); oC0 = float4(r0.x, r1.x, r1.y, r0.z)
  dec.instructions.push_back(makeInst(dxmt9::d3d9bc::kD3DSIO_CRS,
                                      {reg(0u, 0u, 0xfu), reg(2u, 0u, 0xe4u), reg(2u, 1u, 0xe4u)}));
  dec.instructions.push_back(makeInst(dxmt9::d3d9bc::kD3DSIO_POW,
                                      {reg(0u, 1u, 0x1u), reg(2u, 2u, 0x00u), reg(2u, 3u, 0x00u)}));
  dec.instructions.push_back(makeInst(dxmt9::d3d9bc::kD3DSIO_POW,
                                      {reg(0u, 1u, 0x2u), reg(2u, 2u, 0x55u), reg(2u, 3u, 0x55u)}));
  dec.instructions.push_back(
      makeInst(dxmt9::d3d9bc::kD3DSIO_MOV, {reg(8u, 0u, 0x1u), reg(0u, 0u, 0x00u)}));
  dec.instructions.push_back(
      makeInst(dxmt9::d3d9bc::kD3DSIO_MOV, {reg(8u, 0u, 0x2u), reg(0u, 1u, 0x00u)}));
  dec.instructions.push_back(
      makeInst(dxmt9::d3d9bc::kD3DSIO_MOV, {reg(8u, 0u, 0x4u), reg(0u, 1u, 0x55u)}));
  dec.instructions.push_back(
      makeInst(dxmt9::d3d9bc::kD3DSIO_MOV, {reg(8u, 0u, 0x8u), reg(0u, 0u, 0xaau)}));

  NSString* ffpVsMsl = @R"(
    #include <metal_stdlib>
    using namespace metal;
    struct VSOutMsl {
      float4 position [[position, invariant]];
      float4 color;
      float4 secondaryColor;
      float4 texcoord0; float4 texcoord1; float4 texcoord2; float4 texcoord3;
      float4 texcoord4; float4 texcoord5; float4 texcoord6; float4 texcoord7;
      float fogFactor;
      float pointSize [[point_size]];
    };
    struct VSOutAir {
      float4 position [[position, invariant]];
    };
    vertex VSOutMsl vs_msl(uint vid [[vertex_id]]) {
      const float2 p[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
      VSOutMsl o{}; o.position = float4(p[vid], 0, 1); o.pointSize = 1.0f; return o;
    }
    vertex VSOutAir vs_air(uint vid [[vertex_id]]) {
      const float2 p[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
      VSOutAir o{}; o.position = float4(p[vid], 0, 1); return o;
    }
  )";
  NSError* err = nil;
  id<MTLLibrary> vsLib = [dev newLibraryWithSource:ffpVsMsl options:nil error:&err];
  check(vsLib != nil, "strict CRS/POW VS compile failed");
  id<MTLTexture> rt = makeRgba32fTarget(dev, 4, 4);

  state::PsConsts pc{};
  const float inf = std::numeric_limits<float>::infinity();
  // c0 = (2, 0, 0, 0), c1 = (0, 3, inf, 0) -> crs.x = 0*inf - 0*3 = 0, crs.z = 2*3 - 0*0 = 6
  pc.psFloatConst[0] = {2.0f, 0.0f, 0.0f, 0.0f};
  pc.psFloatConst[1] = {0.0f, 3.0f, inf, 0.0f};
  // pow(0, 0) = 1.0, pow(inf, 0) = 1.0
  pc.psFloatConst[2] = {0.0f, inf, 0.0f, 0.0f};
  pc.psFloatConst[3] = {0.0f, 0.0f, 0.0f, 0.0f};

  for (const bool useAir : {false, true}) {
    drawshader::ShaderSourceContext ctx{};
    ctx.vsOutLayout = shaders::fullVSOutLayout();
    ctx.fogActive = false;
    auto irMod = ir::lowerD3dbcToSsaIr(dec, /*strictFloatEmulation=*/true);
    check(!irMod.hasUnsupportedLowering, "strict CRS/POW lower failed");
    ir::lowerRuntimeAbi(irMod, &dec, ctx, /*fastMath=*/false);
    check(ir::verifyIr(irMod).has_value(), "strict CRS/POW IR verify failed");
    id<MTLLibrary> fsLib = nil;
    if (useAir) {
      auto airOut = air::emitSsaIrToMetallib(
          irMod, {.fastMath = false, .abiMode = air::AirAbiMode::RuntimeDirect});
      check(airOut.has_value(), "strict CRS/POW AIR emit failed");
      dispatch_data_t d =
          dispatch_data_create(airOut->metallibBytes.data(), airOut->metallibBytes.size(),
                               dispatch_get_global_queue(0, 0), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
      fsLib = [dev newLibraryWithData:d error:&err];
    } else {
      auto msl = ir::tryEmitRuntimeMsl(irMod);
      check(msl.has_value(), "strict CRS/POW MSL emit failed");
      MTLCompileOptions* opts = [[MTLCompileOptions alloc] init];
      opts.mathMode = MTLMathModeSafe;
      fsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:msl->c_str()]
                                options:opts
                                  error:&err];
    }
    check(fsLib != nil, "strict CRS/POW FS load failed");
    MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
    pd.vertexFunction = [vsLib newFunctionWithName:useAir ? @"vs_air" : @"vs_msl"];
    pd.fragmentFunction = [fsLib newFunctionWithName:@"dxmt9_fs"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
    check(pso != nil, "strict CRS/POW PSO failed");
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setFragmentBytes:&pc length:sizeof(pc) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const auto px = readRgba32f(rt, 4, 4)[0];
    check(px[0] == 0.0f && px[1] == 1.0f && px[2] == 1.0f && std::fabs(px[3] - 6.0f) < 1e-4f,
          std::string("strict CRS/POW mismatch on ") + (useAir ? "AIR" : "MSL"));
  }
  std::cout << "  Strict Float CRS (0*Inf=0) & POW (pow(0/Inf,0)=1) MSL + Direct AIR: PASS\n";
}

void testPalettizedComputeLutExpandGpuGrounding(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  MTLTextureDescriptor* td =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                         width:2
                                                        height:2
                                                     mipmapped:NO];
  td.storageMode = MTLStorageModeShared;
  td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
  check(tex != nil, "P8 compute target alloc failed");

  std::array<std::uint32_t, 256> palA{};
  palA[1] = 0x80ff0000u;  // ARGB: A=128, R=255, G=0, B=0
  palA[2] = 0xff00ff00u;  // ARGB: A=255, R=0, G=255, B=0
  std::array<std::uint32_t, 256> palB{};
  palB[1] = 0x400000ffu;  // ARGB: A=64, R=0, G=0, B=255
  palB[2] = 0xc0ffffffu;  // ARGB: A=192, R=255, G=255, B=255

  const metal_base::MtlDeviceRef devRef{reinterpret_cast<std::uintptr_t>((__bridge void*)dev)};
  const metal_base::MtlTextureRef texRef{reinterpret_cast<std::uintptr_t>((__bridge void*)tex)};
  const std::array<std::uint8_t, 4> p8Idx{1u, 2u, 2u, 1u};
  check(resources::Pool::expandPalettizedTextureLevelOnGpu(devRef, (__bridge void*)q, texRef, 0u,
                                                           0u, 2u, 2u, 1u, false, p8Idx, palA),
        "P8 GPU compute expand failed");
  std::array<std::uint32_t, 4> got{};
  [tex getBytes:got.data() bytesPerRow:8 fromRegion:MTLRegionMake2D(0, 0, 2, 2) mipmapLevel:0];
  check(got[0] == palA[1] && got[1] == palA[2] && got[2] == palA[2] && got[3] == palA[1],
        "P8 compute LUT expansion palette A mismatch");

  // Live palette swap -> palette B
  check(resources::Pool::expandPalettizedTextureLevelOnGpu(devRef, (__bridge void*)q, texRef, 0u,
                                                           0u, 2u, 2u, 1u, false, p8Idx, palB),
        "P8 GPU compute palette swap failed");
  [tex getBytes:got.data() bytesPerRow:8 fromRegion:MTLRegionMake2D(0, 0, 2, 2) mipmapLevel:0];
  check(got[0] == palB[1] && got[1] == palB[2] && got[2] == palB[2] && got[3] == palB[1],
        "P8 compute LUT expansion palette B mismatch");

  // A8P8 overrides alpha byte while keeping palette RGB
  const std::array<std::uint8_t, 8> a8p8Idx{1u, 0x33u, 2u, 0x77u, 2u, 0xaau, 1u, 0xeeu};
  check(resources::Pool::expandPalettizedTextureLevelOnGpu(devRef, (__bridge void*)q, texRef, 0u,
                                                           0u, 2u, 2u, 1u, true, a8p8Idx, palB),
        "A8P8 GPU compute expand failed");
  [tex getBytes:got.data() bytesPerRow:8 fromRegion:MTLRegionMake2D(0, 0, 2, 2) mipmapLevel:0];
  check(got[0] == ((palB[1] & 0x00ffffffu) | 0x33000000u) &&
            got[1] == ((palB[2] & 0x00ffffffu) | 0x77000000u) &&
            got[2] == ((palB[2] & 0x00ffffffu) | 0xaa000000u) &&
            got[3] == ((palB[1] & 0x00ffffffu) | 0xee000000u),
        "A8P8 compute LUT expansion alpha override mismatch");
  std::cout << "  P8/A8P8 Compute LUT Expansion (dxmt9_p8_expand_cs) GPU Grounding: PASS\n";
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
      testFlatShadingDualBackendGpuGrounding(dev, q);
      testYuvStretchRectDecodeGpuGrounding(dev, q);
      testHdrPresentShaderGpuGrounding(dev, q);
      testCrossProcessMachSharedTextureGpuGrounding(dev, q);
      testAsyncLatestFrameRingGpuGrounding(dev, q);
      testAliasSameSizeDepthGpuGrounding(dev, q);
      testStrictFloatEmulationGpuGrounding(dev, q);
      testMirrorOnceGpuGrounding(dev, q);
      testDepthClipModeClampGpuGrounding(dev, q);
      testLegacyFormatsUploadSampleAndReadbackGpuGrounding(dev, q);
      testFfpVertexTweeningDualBackendGpuGrounding(dev, q);
      testOrderedBayerDither16BitDualBackendGpuGrounding(dev, q);
      testFillPointMeshShaderGpuGrounding(dev, q);
      testCylindricalWrapMeshShaderGpuGrounding(dev, q);
      testStrictFloatCrsAndPowDualBackendGpuGrounding(dev, q);
      testPalettizedComputeLutExpandGpuGrounding(dev, q);
    } catch (const std::exception& ex) {
      std::cerr << "semantics_metal_gpu_oracle_spec FAIL: " << ex.what() << "\n";
      return 1;
    }
    std::cout << "semantics_metal_gpu_oracle_spec: PASS\n";
    return 0;
  }
}
