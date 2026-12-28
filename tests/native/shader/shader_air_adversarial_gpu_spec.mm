#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

using namespace dxmt9::air;
using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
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
  return (vertex ? 0xfffeu : 0xffffu) << 16 | (major << 8) | minor;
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
constexpr u32 makeSrc(u32 regType, u32 regNum, u32 swizzle = 0xe4u, u32 srcMod = 0u,
                      bool rel = false) {
  return (1u << 31) | ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11) |
         (regNum & 0x7ffu) | (rel ? (1u << 13) : 0u) | ((swizzle & 0xffu) << 16) |
         ((srcMod & 0xfu) << 24);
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
  const auto* p = reinterpret_cast<const u8*>(words.data());
  code.bytes.assign(p, p + words.size() * sizeof(u32));
  code.hash = hash;
  return ShaderRef::makeBytecode(hash, std::move(code));
}

float fp16ToFloat(uint16_t h) {
  const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
  const uint32_t exp = (h >> 10) & 0x1fu;
  const uint32_t mant = h & 0x3ffu;
  uint32_t fBits = 0u;
  if (exp == 0u) {
    if (mant == 0u)
      fBits = sign;
    else {
      uint32_t m = mant;
      int e = -14;
      while ((m & 0x400u) == 0u) {
        m <<= 1u;
        --e;
      }
      fBits = sign | (static_cast<uint32_t>(e + 127) << 23) | ((m & 0x3ffu) << 13);
    }
  } else if (exp == 0x1fu) {
    fBits = sign | 0x7f800000u | (mant << 13);
  } else {
    fBits = sign | ((exp + 112u) << 23) | (mant << 13);
  }
  return std::bit_cast<float>(fBits);
}

struct Vertex {
  float pos[4];
  float color[4];
  float uv[4];
};

constexpr u32 kRtSize = 16u;

std::vector<u32> makeBaseVs() {
  std::vector<u32> w = {
      makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 2u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u), makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 2u), makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 2u),
      makeSrc(kD3DSPR_INPUT, 2u),     makeInst(kD3DSIO_END, 0u),
  };
  return w;
}

MTLVertexDescriptor* makeVertexDesc(const IrModule& vsIr) {
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  for (const auto& in : vsIr.inputs) {
    vd.attributes[in.locationIndex].format = MTLVertexFormatFloat4;
    vd.attributes[in.locationIndex].offset = in.locationIndex * 16u;
    vd.attributes[in.locationIndex].bufferIndex = 1u;
  }
  vd.layouts[1].stride = sizeof(Vertex);
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  return vd;
}

void testNumericalEdgesAndDerivatives(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  const auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0xc000u, makeBaseVs()), true, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);

  // 1. Transcendentals + signed modifiers (RCP, RSQ, EXP, LOG, POW, ABS, NEG, SAT) in RGBA16Float
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 1u),
    };
    emitDef(ps, 0u, 0.25f, 0.5f, 0.75f, 1.5f);
    emitDef(ps, 1u, -0.5f, 0.0f, 1.25f, 2.0f);
    // r0 = rcp(c0)
    ps.push_back(makeInst(kD3DSIO_RCP, 2u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 0u, 0xfu, 1u));
    ps.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x00u));
    // r1 = rsq(abs(v1.x) + c0.x)
    ps.push_back(makeInst(kD3DSIO_ADD, 3u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 1u));
    ps.push_back(makeSrc(kD3DSPR_INPUT, 1u, 0xe4u, 11u /* abs */));
    ps.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x00u));
    ps.push_back(makeInst(kD3DSIO_RSQ, 2u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 1u, 0xfu, 1u));
    ps.push_back(makeSrc(kD3DSPR_TEMP, 1u, 0x00u));
    // r2 = exp(neg(c0.y)) * pow(c0.z, c1.w) + log(c0.w)
    ps.push_back(makeInst(kD3DSIO_EXP, 2u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 2u));
    ps.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x55u, 1u /* neg */));
    ps.push_back(makeInst(kD3DSIO_POW, 3u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 3u));
    ps.push_back(makeSrc(kD3DSPR_CONST, 0u, 0xaau));
    ps.push_back(makeSrc(kD3DSPR_CONST, 1u, 0xffu));
    ps.push_back(makeInst(kD3DSIO_LOG, 2u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 4u));
    ps.push_back(makeSrc(kD3DSPR_CONST, 0u, 0xffu));
    ps.push_back(makeInst(kD3DSIO_MAD, 4u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 0u, 0xfu, 1u));
    ps.push_back(makeSrc(kD3DSPR_TEMP, 2u));
    ps.push_back(makeSrc(kD3DSPR_TEMP, 3u));
    ps.push_back(makeSrc(kD3DSPR_TEMP, 4u));
    ps.push_back(makeInst(kD3DSIO_LRP, 4u));
    ps.push_back(makeDst(kD3DSPR_COLOROUT, 0u, 0xfu, 1u));
    ps.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x55u));
    ps.push_back(makeSrc(kD3DSPR_TEMP, 0u));
    ps.push_back(makeSrc(kD3DSPR_TEMP, 1u));
    ps.push_back(makeInst(kD3DSIO_END, 0u));

    const auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0xc001u, ps),
                                                                         false, DrawDesc{});
    IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
    optimizeSsaIr(fsIr);

    NSError* err = nil;
    id<MTLLibrary> vsMslLib =
        [dev newLibraryWithSource:[NSString stringWithUTF8String:emitSsaIrToMsl(vsIr).c_str()]
                          options:nil
                            error:&err];
    id<MTLLibrary> fsMslLib =
        [dev newLibraryWithSource:[NSString stringWithUTF8String:emitSsaIrToMsl(fsIr).c_str()]
                          options:nil
                            error:&err];
    check(vsMslLib && fsMslLib, "MSL edge compile failed");
    const auto vsAir = emitSsaIrToMetallib(vsIr);
    const auto fsAir = emitSsaIrToMetallib(fsIr);
    check(vsAir.has_value() && fsAir.has_value(), "AIR edge emit failed");
    id<MTLLibrary> vsAirLib =
        [dev newLibraryWithData:dispatch_data_create(vsAir->metallibBytes.data(),
                                                     vsAir->metallibBytes.size(), nullptr,
                                                     DISPATCH_DATA_DESTRUCTOR_DEFAULT)
                          error:&err];
    id<MTLLibrary> fsAirLib =
        [dev newLibraryWithData:dispatch_data_create(fsAir->metallibBytes.data(),
                                                     fsAir->metallibBytes.size(), nullptr,
                                                     DISPATCH_DATA_DESTRUCTOR_DEFAULT)
                          error:&err];
    check(vsAirLib && fsAirLib, "AIR edge library load failed");

    auto build = [&](id<MTLLibrary> vl, id<MTLLibrary> fl) {
      MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
      d.vertexFunction = [vl newFunctionWithName:@"vertexMain"];
      d.fragmentFunction = [fl newFunctionWithName:@"fragmentMain"];
      d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
      d.vertexDescriptor = makeVertexDesc(vsIr);
      return [dev newRenderPipelineStateWithDescriptor:d error:&err];
    };
    const Vertex verts[6] = {
        {{-1, -1, 0.2f, 1}, {0.2f, 0.4f, 0.6f, 1}, {0.1f, 0.1f, 0, 1}},
        {{1, -1, 0.2f, 1}, {0.8f, 0.2f, 0.4f, 1}, {0.9f, 0.1f, 0, 1}},
        {{1, 1, 0.2f, 1}, {0.4f, 0.8f, 0.2f, 1}, {0.9f, 0.9f, 0, 1}},
        {{-1, -1, 0.2f, 1}, {0.2f, 0.4f, 0.6f, 1}, {0.1f, 0.1f, 0, 1}},
        {{1, 1, 0.2f, 1}, {0.4f, 0.8f, 0.2f, 1}, {0.9f, 0.9f, 0, 1}},
        {{-1, 1, 0.2f, 1}, {0.5f, 0.5f, 0.5f, 1}, {0.1f, 0.9f, 0, 1}},
    };
    auto run = [&](id<MTLRenderPipelineState> pso) {
      MTLTextureDescriptor* td =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                             width:kRtSize
                                                            height:kRtSize
                                                         mipmapped:NO];
      td.usage = MTLTextureUsageRenderTarget;
      td.storageMode = MTLStorageModeShared;
      id<MTLTexture> rt = [dev newTextureWithDescriptor:td];
      MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
      rpd.colorAttachments[0].texture = rt;
      rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
      rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLCommandBuffer> cb = [q commandBuffer];
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
      [enc setRenderPipelineState:pso];
      [enc setVertexBytes:verts length:sizeof(verts) atIndex:1];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      std::vector<uint16_t> out(kRtSize * kRtSize * 4u);
      [rt getBytes:out.data()
          bytesPerRow:kRtSize * 8u
           fromRegion:MTLRegionMake2D(0, 0, kRtSize, kRtSize)
          mipmapLevel:0];
      return out;
    };
    const auto m = run(build(vsMslLib, fsMslLib));
    const auto a = run(build(vsAirLib, fsAirLib));
    for (size_t i = 0; i < m.size(); ++i) {
      const float mf = fp16ToFloat(m[i]);
      const float af = fp16ToFloat(a[i]);
      check(std::isfinite(mf) && std::isfinite(af), "non-finite edge pixel");
      check(std::fabs(mf - af) <= 2e-3f + 2e-3f * std::fabs(mf),
            "RGBA16F edge diff exceeded tolerance");
    }
    std::cout << "  adversarial [numerical_edges_rgba16f]: PASS\n";
  }

  // 2. DSX/DSY + partial-quad TEXKILL
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 1u),
    };
    emitDef(ps, 0u, 0.5f, 4.0f, 1.0f, 1.0f);
    ps.push_back(makeInst(kD3DSIO_DSX, 2u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 0u));
    ps.push_back(makeSrc(kD3DSPR_INPUT, 1u));
    ps.push_back(makeInst(kD3DSIO_DSY, 2u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 1u));
    ps.push_back(makeSrc(kD3DSPR_INPUT, 1u));
    ps.push_back(makeInst(kD3DSIO_SUB, 3u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x1u));
    ps.push_back(makeSrc(kD3DSPR_INPUT, 1u, 0x00u));
    ps.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x00u));
    ps.push_back(makeInst(kD3DSIO_TEXKILL, 1u));
    ps.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x1u));
    ps.push_back(makeInst(kD3DSIO_ADD, 3u));
    ps.push_back(makeDst(kD3DSPR_COLOROUT, 0u, 0x7u, 1u));
    ps.push_back(makeSrc(kD3DSPR_TEMP, 0u));
    ps.push_back(makeSrc(kD3DSPR_TEMP, 1u));
    ps.push_back(makeInst(kD3DSIO_MOV, 2u));
    ps.push_back(makeDst(kD3DSPR_COLOROUT, 0u, 0x8u));
    ps.push_back(makeSrc(kD3DSPR_CONST, 0u, 0xffu));
    ps.push_back(makeInst(kD3DSIO_END, 0u));

    const auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0xc002u, ps),
                                                                         false, DrawDesc{});
    IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
    optimizeSsaIr(fsIr);
    NSError* err = nil;
    id<MTLLibrary> vsMslLib =
        [dev newLibraryWithSource:[NSString stringWithUTF8String:emitSsaIrToMsl(vsIr).c_str()]
                          options:nil
                            error:&err];
    id<MTLLibrary> fsMslLib =
        [dev newLibraryWithSource:[NSString stringWithUTF8String:emitSsaIrToMsl(fsIr).c_str()]
                          options:nil
                            error:&err];
    const auto vsAir = emitSsaIrToMetallib(vsIr);
    const auto fsAir = emitSsaIrToMetallib(fsIr);
    check(vsAir.has_value() && fsAir.has_value(), "DSX/DSY+TEXKILL AIR emit failed");
    id<MTLLibrary> vsAirLib =
        [dev newLibraryWithData:dispatch_data_create(vsAir->metallibBytes.data(),
                                                     vsAir->metallibBytes.size(), nullptr,
                                                     DISPATCH_DATA_DESTRUCTOR_DEFAULT)
                          error:&err];
    id<MTLLibrary> fsAirLib =
        [dev newLibraryWithData:dispatch_data_create(fsAir->metallibBytes.data(),
                                                     fsAir->metallibBytes.size(), nullptr,
                                                     DISPATCH_DATA_DESTRUCTOR_DEFAULT)
                          error:&err];

    auto run8 = [&](id<MTLLibrary> vl, id<MTLLibrary> fl) {
      MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
      d.vertexFunction = [vl newFunctionWithName:@"vertexMain"];
      d.fragmentFunction = [fl newFunctionWithName:@"fragmentMain"];
      d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
      d.vertexDescriptor = makeVertexDesc(vsIr);
      id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:d error:&err];
      check(pso != nil, "dsx/dsy PSO failed");
      MTLTextureDescriptor* td =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                             width:kRtSize
                                                            height:kRtSize
                                                         mipmapped:NO];
      td.usage = MTLTextureUsageRenderTarget;
      td.storageMode = MTLStorageModeShared;
      id<MTLTexture> rt = [dev newTextureWithDescriptor:td];
      const Vertex verts[6] = {
          {{-1, -1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
          {{1, -1, 0.2f, 1}, {1, 1, 1, 1}, {1, 0, 0, 1}},
          {{1, 1, 0.2f, 1}, {1, 1, 1, 1}, {1, 1, 0, 1}},
          {{-1, -1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
          {{1, 1, 0.2f, 1}, {1, 1, 1, 1}, {1, 1, 0, 1}},
          {{-1, 1, 0.2f, 1}, {1, 1, 1, 1}, {0, 1, 0, 1}},
      };
      MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
      rpd.colorAttachments[0].texture = rt;
      rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
      rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLCommandBuffer> cb = [q commandBuffer];
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
      [enc setRenderPipelineState:pso];
      [enc setVertexBytes:verts length:sizeof(verts) atIndex:1];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      std::vector<u8> out(kRtSize * kRtSize * 4u);
      [rt getBytes:out.data()
          bytesPerRow:kRtSize * 4u
           fromRegion:MTLRegionMake2D(0, 0, kRtSize, kRtSize)
          mipmapLevel:0];
      return out;
    };
    const auto m = run8(vsMslLib, fsMslLib);
    const auto a = run8(vsAirLib, fsAirLib);
    u32 discarded = 0u, active = 0u;
    for (size_t i = 0; i < m.size(); i += 4u) {
      check((m[i + 3] == 0u) == (a[i + 3] == 0u), "dsx/dsy texkill alpha mismatch");
      if (m[i + 3] == 0u)
        ++discarded;
      else
        ++active;
      for (size_t c = 0; c < 4u; ++c) {
        check(std::abs(static_cast<int>(m[i + c]) - static_cast<int>(a[i + c])) <= 1,
              "dsx/dsy color diff > 1 LSB");
      }
    }
    if (discarded == 0u || active == 0u) {
      std::cerr << "discarded=" << discarded << " active=" << active << "\n"
                << emitSsaIrToMsl(fsIr) << "\n";
    }
    check(discarded > 0u && active > 0u,
          "partial-quad texkill must have both active & discarded pixels");
    std::cout << "  adversarial [dsx_dsy_partial_texkill]: PASS\n";
  }
}

// Five-state-class Direct AIR vs MSL parity oracle on `_pp` shader (R-CORE-SHADER-8.3)
void testFiveStateClassDirectAirVsMslOracle(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  const auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0xc100u, makeBaseVs()), true, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);

  // _pp fragment ALU chain executes in exact FP32 across both MSL and Direct AIR.
  std::vector<u32> ps = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),
  };
  emitDef(ps, 0u, 0.5f, 0.25f, 0.75f, 0.8f);
  ps.push_back(makeInst(kD3DSIO_MUL, 3u));
  ps.push_back(makeDst(kD3DSPR_TEMP, 0u, 0xfu, 2u /* _pp */));
  ps.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  ps.push_back(makeSrc(kD3DSPR_CONST, 0u));
  ps.push_back(makeInst(kD3DSIO_ADD, 3u));
  ps.push_back(makeDst(kD3DSPR_TEMP, 0u, 0xfu, 3u /* _sat + _pp */));
  ps.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  ps.push_back(makeSrc(kD3DSPR_INPUT, 1u));
  ps.push_back(makeInst(kD3DSIO_MOV, 2u));
  ps.push_back(makeDst(kD3DSPR_COLOROUT, 0u, 0xfu, 2u /* _pp */));
  ps.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  ps.push_back(makeInst(kD3DSIO_END, 0u));

  const auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0xc101u, ps),
                                                                       false, DrawDesc{});
  IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
  optimizeSsaIr(fsIr);

  const std::string vsMsl = emitSsaIrToMsl(vsIr);
  const std::string fsMsl = emitSsaIrToMsl(fsIr);
  const auto fsAir = emitSsaIrToMetallib(fsIr);
  check(fsAir.has_value() && !fsAir->metallibBytes.empty(), "5-class Direct AIR emit failed");
  check(fsMsl.find("half4") == std::string::npos, "_pp ALU must remain exact FP32");

  NSError* err = nil;
  id<MTLLibrary> vsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:vsMsl.c_str()]
                                           options:nil
                                             error:&err];
  id<MTLLibrary> fsLibMsl = [dev newLibraryWithSource:[NSString stringWithUTF8String:fsMsl.c_str()]
                                              options:nil
                                                error:&err];
  dispatch_data_t airData =
      dispatch_data_create(fsAir->metallibBytes.data(), fsAir->metallibBytes.size(), nullptr,
                           DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> fsLibAir = [dev newLibraryWithData:airData error:&err];
  check(vsLib && fsLibMsl && fsLibAir, "5-class Direct AIR vs MSL library build failed");

  struct StateClass {
    const char* name;
    bool depthEnabled;
    bool depthWrite;
    MTLCompareFunction depthFunc;
    bool blendEnabled;
    MTLBlendFactor srcRgb;
    MTLBlendFactor dstRgb;
  };
  const StateClass classes[] = {
      {"depth_write_opaque", true, true, MTLCompareFunctionLess, false, MTLBlendFactorOne,
       MTLBlendFactorZero},
      {"depth_read_noblend", true, false, MTLCompareFunctionLessEqual, false, MTLBlendFactorOne,
       MTLBlendFactorZero},
      {"blend_off", false, false, MTLCompareFunctionAlways, false, MTLBlendFactorOne,
       MTLBlendFactorZero},
      {"alpha_blend", false, false, MTLCompareFunctionAlways, true, MTLBlendFactorSourceAlpha,
       MTLBlendFactorOneMinusSourceAlpha},
      {"screen_blend", false, false, MTLCompareFunctionAlways, true, MTLBlendFactorOne,
       MTLBlendFactorOneMinusSourceColor},
  };

  const Vertex verts[6] = {
      {{-1, -1, 0.3f, 1}, {0.4f, 0.6f, 0.8f, 0.7f}, {0.2f, 0.1f, 0, 1}},
      {{1, -1, 0.3f, 1}, {0.8f, 0.4f, 0.2f, 0.7f}, {0.1f, 0.2f, 0, 1}},
      {{1, 1, 0.3f, 1}, {0.2f, 0.8f, 0.4f, 0.7f}, {0.3f, 0.3f, 0, 1}},
      {{-1, -1, 0.3f, 1}, {0.4f, 0.6f, 0.8f, 0.7f}, {0.2f, 0.1f, 0, 1}},
      {{1, 1, 0.3f, 1}, {0.2f, 0.8f, 0.4f, 0.7f}, {0.3f, 0.3f, 0, 1}},
      {{-1, 1, 0.3f, 1}, {0.5f, 0.5f, 0.5f, 0.7f}, {0.15f, 0.25f, 0, 1}},
  };

  for (const auto& sc : classes) {
    auto runClass = [&](id<MTLLibrary> fl) {
      MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
      d.vertexFunction = [vsLib newFunctionWithName:@"vertexMain"];
      d.fragmentFunction = [fl newFunctionWithName:@"fragmentMain"];
      d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
      d.colorAttachments[0].blendingEnabled = sc.blendEnabled ? YES : NO;
      d.colorAttachments[0].sourceRGBBlendFactor = sc.srcRgb;
      d.colorAttachments[0].destinationRGBBlendFactor = sc.dstRgb;
      d.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
      d.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorZero;
      if (sc.depthEnabled) d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
      d.vertexDescriptor = makeVertexDesc(vsIr);
      id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:d error:&err];
      check(pso != nil, std::string("FP16 oracle PSO failed for ") + sc.name);

      MTLDepthStencilDescriptor* dsd = [MTLDepthStencilDescriptor new];
      dsd.depthWriteEnabled = sc.depthWrite ? YES : NO;
      dsd.depthCompareFunction = sc.depthFunc;
      id<MTLDepthStencilState> ds =
          sc.depthEnabled ? [dev newDepthStencilStateWithDescriptor:dsd] : nil;

      MTLTextureDescriptor* td =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                             width:kRtSize
                                                            height:kRtSize
                                                         mipmapped:NO];
      td.usage = MTLTextureUsageRenderTarget;
      td.storageMode = MTLStorageModeShared;
      id<MTLTexture> rt = [dev newTextureWithDescriptor:td];

      id<MTLTexture> depth = nil;
      if (sc.depthEnabled) {
        MTLTextureDescriptor* dd =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                               width:kRtSize
                                                              height:kRtSize
                                                           mipmapped:NO];
        dd.usage = MTLTextureUsageRenderTarget;
        dd.storageMode = MTLStorageModePrivate;
        depth = [dev newTextureWithDescriptor:dd];
      }

      MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
      rpd.colorAttachments[0].texture = rt;
      rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.25, 0.25, 0.25, 1.0);
      rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
      if (depth) {
        rpd.depthAttachment.texture = depth;
        rpd.depthAttachment.loadAction = MTLLoadActionClear;
        rpd.depthAttachment.clearDepth = 0.8;
        rpd.depthAttachment.storeAction = MTLStoreActionStore;
      }
      id<MTLCommandBuffer> cb = [q commandBuffer];
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
      [enc setRenderPipelineState:pso];
      if (ds) [enc setDepthStencilState:ds];
      [enc setVertexBytes:verts length:sizeof(verts) atIndex:1];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      std::vector<u8> out(kRtSize * kRtSize * 4u);
      [rt getBytes:out.data()
          bytesPerRow:kRtSize * 4u
           fromRegion:MTLRegionMake2D(0, 0, kRtSize, kRtSize)
          mipmapLevel:0];
      return out;
    };

    const auto pMsl = runClass(fsLibMsl);
    const auto pAir = runClass(fsLibAir);
    u32 changedFromClear = 0u;
    for (size_t i = 0; i < pMsl.size(); i += 4u) {
      if (pMsl[i] != 64u || pMsl[i + 1] != 64u) ++changedFromClear;
      for (size_t c = 0; c < 4u; ++c) {
        const int diff = std::abs(static_cast<int>(pMsl[i + c]) - static_cast<int>(pAir[i + c]));
        if (diff > 1) {
          fail(std::string("5-class AIR vs MSL oracle > 1 LSB in ") + sc.name +
               " msl=" + std::to_string(pMsl[i + c]) + " air=" + std::to_string(pAir[i + c]));
        }
      }
    }
    check(changedFromClear > 0u,
          std::string("5-class AIR vs MSL oracle zero active pixels in ") + sc.name);
    std::cout << "  5-class AIR vs MSL oracle [" << sc.name << "]: PASS\n";
  }
}

struct ToolPaths {
  std::string extractor;
  std::string compiler;
  std::string python;
  std::string disasm;
};

int runCmd(const std::string& cmd, std::string* capturedStdout = nullptr) {
  FILE* pipe = popen(cmd.c_str(), "r");
  if (!pipe) return -1;
  std::string buf;
  char tmp[512];
  while (const size_t n = std::fread(tmp, 1u, sizeof(tmp), pipe)) {
    buf.append(tmp, n);
  }
  const int st = pclose(pipe);
  if (capturedStdout) *capturedStdout = std::move(buf);
  return st;
}

void writeFile(const std::filesystem::path& p, std::span<const u8> bytes) {
  std::ofstream ofs(p, std::ios::binary);
  check(ofs.good(), "failed to open " + p.string());
  ofs.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}
void writeText(const std::filesystem::path& p, std::string_view text) {
  std::ofstream ofs(p);
  check(ofs.good(), "failed to open " + p.string());
  ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void testAgxBatchGate(const ToolPaths& tools) {
  if (tools.extractor.empty() || tools.compiler.empty() || tools.python.empty() ||
      tools.disasm.empty()) {
    std::cout << "  AGX batch gate: skipped (tool args missing)\n";
    return;
  }
  namespace fs = std::filesystem;
  const fs::path tmpDir = fs::temp_directory_path() / ("dxmt9_adv_agx_" + std::to_string(getpid()));
  fs::create_directories(tmpDir);

  const auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0xc200u, makeBaseVs()), true, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);

  // Case 1: Textured + Branch + TEXKILL
  std::vector<u32> psTexBranch = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 2u),
      makeDst(kD3DSPR_SAMPLER, 0u),
  };
  emitDef(psTexBranch, 0u, 0.5f, 0.25f, 0.75f, 1.0f);
  psTexBranch.push_back(makeInst(kD3DSIO_TEX, 3u));
  psTexBranch.push_back(makeDst(kD3DSPR_TEMP, 0u));
  psTexBranch.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  psTexBranch.push_back(makeSrc(kD3DSPR_SAMPLER, 0u));
  psTexBranch.push_back(makeInst(kD3DSIO_IFC, 2u, 1u));
  psTexBranch.push_back(makeSrc(kD3DSPR_INPUT, 0u, 0x00u));
  psTexBranch.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x00u));
  psTexBranch.push_back(makeInst(kD3DSIO_MUL, 3u));
  psTexBranch.push_back(makeDst(kD3DSPR_TEMP, 0u));
  psTexBranch.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  psTexBranch.push_back(makeSrc(kD3DSPR_CONST, 0u));
  psTexBranch.push_back(makeInst(kD3DSIO_ELSE, 0u));
  psTexBranch.push_back(makeInst(kD3DSIO_TEXKILL, 1u));
  psTexBranch.push_back(makeDst(kD3DSPR_INPUT, 0u));
  psTexBranch.push_back(makeInst(kD3DSIO_ENDIF, 0u));
  psTexBranch.push_back(makeInst(kD3DSIO_MOV, 2u));
  psTexBranch.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  psTexBranch.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  psTexBranch.push_back(makeInst(kD3DSIO_END, 0u));

  // Case 2: oDepth + TEXKILL
  std::vector<u32> psODepth = {
      makeVersionToken(false, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_DEPTHOUT, 0u, 0x1u),
      makeSrc(kD3DSPR_INPUT, 0u, 0x00u),
      makeInst(kD3DSIO_END, 0u),
  };

  struct Case {
    const char* name;
    std::vector<u32> ps;
    bool expectZs;
    bool expectMask;
  };
  const Case cases[] = {
      {"tex_branch_texkill", std::move(psTexBranch), false, true},
      {"odepth_write", std::move(psODepth), true, false},
  };

  for (const auto& c : cases) {
    const auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0xc210u, c.ps), false, DrawDesc{});
    IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
    optimizeSsaIr(fsIr);

    const auto vsAir = emitSsaIrToMetallib(vsIr);
    const auto fsAir = emitSsaIrToMetallib(fsIr);
    check(vsAir.has_value() && fsAir.has_value(),
          std::string("AGX adversarial emit failed for ") + c.name);

    const fs::path vsMslP = tmpDir / (std::string(c.name) + "_vs.metal");
    const fs::path fsMslP = tmpDir / (std::string(c.name) + "_fs.metal");
    const fs::path vsAirP = tmpDir / (std::string(c.name) + "_vs.metallib");
    const fs::path fsAirP = tmpDir / (std::string(c.name) + "_fs.metallib");
    const fs::path mslBin = tmpDir / (std::string(c.name) + "_msl.bin");
    const fs::path airBin = tmpDir / (std::string(c.name) + "_air.bin");
    writeText(vsMslP, emitSsaIrToMsl(vsIr));
    writeText(fsMslP, emitSsaIrToMsl(fsIr));
    writeFile(vsAirP, vsAir->metallibBytes);
    writeFile(fsAirP, fsAir->metallibBytes);

    const std::string depthFlag = c.expectZs ? " --with-depth" : "";
    const std::string cmdMsl = "\"" + tools.compiler + "\" --output \"" + mslBin.string() +
                               "\" --vs \"" + vsMslP.string() + "\" --fs \"" + fsMslP.string() +
                               "\"" + depthFlag;
    const std::string cmdAir = "\"" + tools.compiler + "\" --output \"" + airBin.string() +
                               "\" --vs-metallib \"" + vsAirP.string() + "\" --fs-metallib \"" +
                               fsAirP.string() + "\"" + depthFlag;
    check(runCmd(cmdMsl) == 0, std::string("MSL archive compile failed on ") + c.name);
    check(runCmd(cmdAir) == 0, std::string("AIR archive compile failed on ") + c.name);

    const fs::path pyAuditP = tmpDir / "check_adv_agx.py";
    writeText(pyAuditP, R"PY(
import io, json, subprocess, sys
from contextlib import redirect_stdout
from pathlib import Path

extractor, disasm_path, msl_bin, air_bin, expect_zs, expect_mask = sys.argv[1:7]
sys.path.insert(0, str(Path(disasm_path).parent))
import disassemble

def inspect(archive_path):
    res = {}
    for stage in ("vertex", "fragment"):
        blob = subprocess.check_output([extractor, f"--extract-{stage}", "-", archive_path])
        if not blob:
            continue
        listing = subprocess.check_output([extractor, "--list-shaders", "-"], input=blob).decode()
        for line in listing.splitlines():
            parts = line.strip().partition(" ")
            if not parts[2]:
                continue
            name = parts[2]
            if name != "_agc.main":
                continue
            data = subprocess.check_output([extractor, "--extract-named-shader", name, "--output", "-", "-"], input=blob)
            while len(data) > 2 and data[-2] == 8 and data[-1] == 0:
                data = data[:-2]
            buf = io.StringIO()
            with redirect_stdout(buf):
                disassemble.disassemble(data, code_offset=0)
            insns = stack_ops = todo_ops = sample_mask = zs_emit = 0
            for ln in buf.getvalue().splitlines():
                s = ln.strip()
                if not s or ":" not in s:
                    continue
                p = s.split(None, 3)
                if len(p) < 3 or not p[0].endswith(":"):
                    continue
                insns += 1
                m = p[2]
                base = m.split(".", 1)[0]
                if "TODO" in m or "?" in m:
                    todo_ops += 1
                if m.startswith("stack_") or m.startswith("TODO.stack_"):
                    stack_ops += 1
                if base == "sample_mask":
                    sample_mask += 1
                if base == "zs_emit":
                    zs_emit += 1
            res[stage] = {
                "insns": insns,
                "stack_ops": stack_ops,
                "todo_ops": todo_ops,
                "sample_mask": sample_mask,
                "zs_emit": zs_emit,
            }
    return res

report = {"msl": inspect(msl_bin), "air": inspect(air_bin)}
print(json.dumps(report))
for bk in ("msl", "air"):
    for st, m in report[bk].items():
        assert m["stack_ops"] == 0, f"{bk}.{st} stack_ops={m['stack_ops']}"
    if expect_zs == "1":
        assert report[bk]["fragment"]["zs_emit"] > 0, f"{bk} expected zs_emit > 0"
    if expect_mask == "1":
        assert report[bk]["fragment"]["sample_mask"] > 0, f"{bk} expected sample_mask > 0"
for st in report["msl"]:
    if st in report["air"]:
        assert report["air"][st]["todo_ops"] <= report["msl"][st]["todo_ops"], (
            f"air.{st} todo_ops={report['air'][st]['todo_ops']} > msl={report['msl'][st]['todo_ops']}"
        )
)PY");
    const std::string pyCmd = "\"" + tools.python + "\" \"" + pyAuditP.string() + "\" \"" +
                              tools.extractor + "\" \"" + tools.disasm + "\" \"" + mslBin.string() +
                              "\" \"" + airBin.string() + "\" " + (c.expectZs ? "1" : "0") + " " +
                              (c.expectMask ? "1" : "0");
    std::string outJson;
    check(runCmd(pyCmd, &outJson) == 0, std::string("AGX disasm failed on ") + c.name);
    while (!outJson.empty() && (outJson.back() == '\n' || outJson.back() == '\r'))
      outJson.pop_back();
    std::cout << "  AGX adversarial [" << c.name << "]: " << outJson << "\n";
  }
  std::error_code ec;
  fs::remove_all(tmpDir, ec);
}

}  // namespace

int main(int argc, char** argv) {
  ToolPaths tools{};
  for (int i = 1; i + 1 < argc; ++i) {
    const std::string_view k = argv[i];
    if (k == "--extractor")
      tools.extractor = argv[++i];
    else if (k == "--compiler")
      tools.compiler = argv[++i];
    else if (k == "--python")
      tools.python = argv[++i];
    else if (k == "--disasm")
      tools.disasm = argv[++i];
  }

  @autoreleasepool {
    try {
      id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
      check(dev != nil, "no Metal device");
      id<MTLCommandQueue> q = [dev newCommandQueue];
      check(q != nil, "no command queue");

      testNumericalEdgesAndDerivatives(dev, q);
      testFiveStateClassDirectAirVsMslOracle(dev, q);
      testAgxBatchGate(tools);
    } catch (const std::exception& ex) {
      std::cerr << "dxmt9-shader-air-adversarial-spec FAIL: " << ex.what() << "\n";
      return 1;
    }
  }
  std::cout << "dxmt9-shader-air-adversarial-spec: PASS\n";
  return 0;
}
