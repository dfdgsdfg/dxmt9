#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/core.hpp"
#include "../../../src/dxmt9/shader/dxmt9_d3d9_bytecode.hpp"
#include "../../../src/dxmt9/shader/dxmt9_draw_shader.hpp"
#include "../../../src/dxmt9/pipeline/dxmt9_shader_archive.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_air_emitter.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_sources.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_ssa_ir.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_translator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <span>
#include <sstream>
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

[[noreturn]] void fail(std::string message) {
  throw std::runtime_error(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

u32 encodeRegisterType(u32 regType) {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}

u32 makeVersionToken(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}

u32 makeInst(u32 opcode, u32 operandCount, u32 controls = 0u) {
  return (opcode & 0xffffu) | ((operandCount & 0xfu) << 24) | ((controls & 0xffu) << 16);
}

u32 makeDst(u32 regType, u32 index, u32 writeMask = 0xfu, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 20) |
         ((writeMask & 0xfu) << 16) | (index & 0x7ffu);
}

u32 makeSrc(u32 regType, u32 index, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (index & 0x7ffu);
}

u32 makeSwizzle(u8 x, u8 y, u8 z, u8 w) {
  return static_cast<u32>(x & 3u) | (static_cast<u32>(y & 3u) << 2) |
         (static_cast<u32>(z & 3u) << 4) | (static_cast<u32>(w & 3u) << 6);
}

u32 makeDcl(u32 usage, u32 usageIndex) {
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16);
}

void emitDef(std::vector<u32>& words, u32 regIdx, float x, float y, float z, float w) {
  words.push_back(makeInst(kD3DSIO_DEF, 5u));
  words.push_back(makeDst(kD3DSPR_CONST, regIdx));
  words.push_back(std::bit_cast<u32>(x));
  words.push_back(std::bit_cast<u32>(y));
  words.push_back(std::bit_cast<u32>(z));
  words.push_back(std::bit_cast<u32>(w));
}

ShaderRef makeShaderRef(std::uint64_t hash, const std::vector<u32>& words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  code.bytes.assign(first, last);
  code.hash = hash;
  return ShaderRef::makeBytecode(hash, std::move(code));
}

struct ShaderPair {
  std::string name;
  IrModule vs;
  IrModule fs;
};

// Generates a valid SM3 VS+FS pair whose varyings vary across the quad.
ShaderPair buildRandomShaderPair(u32 seed, bool allowIf, bool allowTexkill) {
  std::mt19937 rng(seed);
  auto randFloat = [&](float lo, float hi) {
    std::uniform_real_distribution<float> dist(lo, hi);
    return dist(rng);
  };
  auto randSwz = [&]() { return makeSwizzle(rng() & 3u, rng() & 3u, rng() & 3u, rng() & 3u); };
  auto randSafeMod = [&]() -> u32 {
    static constexpr u32 kMods[] = {0u, 1u, 2u, 6u, 7u, 11u};
    return kMods[rng() % std::size(kMods)];
  };

  // VS: inputs v0 (Position), v1 (Color0); outputs Position, Color0 (locn0), Texcoord0 (locn2).
  std::vector<u32> vsWords = {
      makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u), makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 2u),
  };
  emitDef(vsWords, 0u, 0.25f, 0.5f, 0.75f, 1.0f);
  emitDef(vsWords, 1u, randFloat(0.2f, 0.9f), randFloat(0.2f, 0.9f), randFloat(0.2f, 0.9f), 1.0f);
  vsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEMP, 0u));
  vsWords.push_back(makeSrc(kD3DSPR_INPUT, 1u));
  vsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEMP, 1u));
  vsWords.push_back(makeSrc(kD3DSPR_CONST, 1u));

  static constexpr u32 kVsOps[] = {
      kD3DSIO_MOV, kD3DSIO_ADD, kD3DSIO_SUB, kD3DSIO_MUL, kD3DSIO_MAD, kD3DSIO_MIN,
      kD3DSIO_MAX, kD3DSIO_LRP, kD3DSIO_FRC, kD3DSIO_ABS, kD3DSIO_DP3, kD3DSIO_SINCOS,
  };
  for (u32 i = 0; i < 4u; ++i) {
    const u32 op = kVsOps[rng() % std::size(kVsOps)];
    const bool unary =
        (op == kD3DSIO_MOV || op == kD3DSIO_FRC || op == kD3DSIO_ABS || op == kD3DSIO_SINCOS);
    const bool ternary = (op == kD3DSIO_MAD || op == kD3DSIO_LRP);
    const u32 opCnt = unary ? 2u : (ternary ? 4u : 3u);
    vsWords.push_back(makeInst(op, opCnt));
    vsWords.push_back(makeDst(kD3DSPR_TEMP, rng() % 2u, 0xfu, 1u));  // .sat keeps colors bounded
    if (op == kD3DSIO_SINCOS) {
      vsWords.push_back(makeSrc(kD3DSPR_INPUT, 1u, 0x00u, 0u));
    } else {
      vsWords.push_back(
          makeSrc(rng() & 1u ? kD3DSPR_INPUT : kD3DSPR_TEMP, rng() & 1u, randSwz(), randSafeMod()));
    }
    if (!unary) vsWords.push_back(makeSrc(kD3DSPR_CONST, 2u + (rng() % 2u), randSwz(), 0u));
    if (ternary) vsWords.push_back(makeSrc(kD3DSPR_CONST, 0u, randSwz(), 0u));
  }
  vsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEXCRDOUT, 0u));
  vsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  vsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEXCRDOUT, 1u));
  vsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  vsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEXCRDOUT, 2u));
  vsWords.push_back(makeSrc(kD3DSPR_INPUT, 1u));
  vsWords.push_back(makeInst(kD3DSIO_END, 0u));

  // FS: reads Color0 (locn0) and Texcoord0 (locn2), exercises random ALU + optional IF/ELSE + optional TEXKILL.
  std::vector<u32> fsWords = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),
  };
  emitDef(fsWords, 0u, 0.35f, 0.55f, 0.75f, 1.0f);
  emitDef(fsWords, 1u, randFloat(0.25f, 0.85f), randFloat(0.25f, 0.85f), randFloat(0.25f, 0.85f),
          1.0f);

  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 1u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 1u));

  static constexpr u32 kFsOps[] = {
      kD3DSIO_MOV, kD3DSIO_ADD, kD3DSIO_SUB, kD3DSIO_MUL,    kD3DSIO_MAD, kD3DSIO_MIN,
      kD3DSIO_MAX, kD3DSIO_DP3, kD3DSIO_DP4, kD3DSIO_DP2ADD, kD3DSIO_FRC, kD3DSIO_ABS,
      kD3DSIO_SGN, kD3DSIO_LRP, kD3DSIO_SLT, kD3DSIO_SGE,    kD3DSIO_CMP, kD3DSIO_CND,
      kD3DSIO_RCP, kD3DSIO_RSQ, kD3DSIO_POW, kD3DSIO_EXP,    kD3DSIO_LOG, kD3DSIO_SINCOS,
  };
  for (u32 i = 0; i < 6u; ++i) {
    const u32 op = kFsOps[rng() % std::size(kFsOps)];
    const bool unary = (op == kD3DSIO_MOV || op == kD3DSIO_FRC || op == kD3DSIO_ABS ||
                        op == kD3DSIO_SGN || op == kD3DSIO_RCP || op == kD3DSIO_RSQ ||
                        op == kD3DSIO_EXP || op == kD3DSIO_LOG || op == kD3DSIO_SINCOS);
    const bool ternary = (op == kD3DSIO_MAD || op == kD3DSIO_DP2ADD || op == kD3DSIO_LRP ||
                          op == kD3DSIO_CMP || op == kD3DSIO_CND);
    const u32 opCnt = unary ? 2u : (ternary ? 4u : 3u);
    fsWords.push_back(makeInst(op, opCnt));
    fsWords.push_back(makeDst(kD3DSPR_TEMP, rng() % 2u, 1u + (rng() % 15u), 1u));  // .sat
    if (op == kD3DSIO_RCP || op == kD3DSIO_RSQ || op == kD3DSIO_LOG || op == kD3DSIO_POW) {
      // Keep positive nonzero domain so reciprocal/log stay well away from Inf/NaN.
      fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u, randSwz(), 0u));
    } else if (op == kD3DSIO_SINCOS) {
      fsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u, 0x00u, 0u));
    } else {
      fsWords.push_back(makeSrc(kD3DSPR_TEMP, rng() % 2u, randSwz(), randSafeMod()));
    }
    if (!unary) {
      fsWords.push_back(
          makeSrc(kD3DSPR_CONST, (op == kD3DSIO_POW) ? 0u : (2u + (rng() % 2u)), randSwz(), 0u));
    }
    if (ternary) {
      fsWords.push_back(makeSrc(kD3DSPR_CONST, 1u, randSwz(), 0u));
    }
  }

  if (allowIf) {
    fsWords.push_back(makeInst(kD3DSIO_IFC, 2u, 1u));  // >
    fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u, 0x00u));
    fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x00u));
    fsWords.push_back(makeInst(kD3DSIO_MAD, 4u));
    fsWords.push_back(makeDst(kD3DSPR_TEMP, 0u, 0xfu, 1u));
    fsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u));
    fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u));
    fsWords.push_back(makeSrc(kD3DSPR_CONST, 1u));
    fsWords.push_back(makeInst(kD3DSIO_ELSE, 0u));
    fsWords.push_back(makeInst(kD3DSIO_LRP, 4u));
    fsWords.push_back(makeDst(kD3DSPR_TEMP, 0u, 0xfu, 1u));
    fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u));
    fsWords.push_back(makeSrc(kD3DSPR_TEMP, 1u));
    fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    fsWords.push_back(makeInst(kD3DSIO_ENDIF, 0u));
  }

  if (allowTexkill) {
    // Discard pixels where (v1.x - 0.5) < 0 (guarantees partial-quad discard).
    fsWords.push_back(makeInst(kD3DSIO_SUB, 3u));
    fsWords.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x1u));
    fsWords.push_back(makeSrc(kD3DSPR_INPUT, 1u, 0x00u));
    fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x55u));  // 0.55f
    fsWords.push_back(makeInst(kD3DSIO_TEXKILL, 1u));
    fsWords.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x1u));
  }

  // Output non-zero alpha + bounded RGB.
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_COLOROUT, 0u, 0x7u, 1u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_COLOROUT, 0u, 0x8u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u, 0xffu));  // .w = 1.0f
  fsWords.push_back(makeInst(kD3DSIO_END, 0u));

  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0x500000ull + seed * 2ull, vsWords), true, DrawDesc{});
  auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0x500001ull + seed * 2ull, fsWords), false, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
  check(verifyIr(vsIr).has_value() && verifyIr(fsIr).has_value(), "lowered fuzz IR failed verifyIr");
  optimizeSsaIr(vsIr);
  optimizeSsaIr(fsIr);
  check(verifyIr(vsIr).has_value() && verifyIr(fsIr).has_value(),
        "optimized fuzz IR failed verifyIr");

  return {"seed_" + std::to_string(seed), std::move(vsIr), std::move(fsIr)};
}

struct VertexData {
  float pos[4];
  float color[4];
};

id<MTLRenderPipelineState> buildMslPso(id<MTLDevice> device, const IrModule& vsIr,
                                       const IrModule& fsIr, MTLPixelFormat fmt) {
  const std::string vsMsl = emitSsaIrToMsl(vsIr);
  const std::string fsMsl = emitSsaIrToMsl(fsIr);
  NSError* err = nil;
  id<MTLLibrary> vsLib = [device newLibraryWithSource:[NSString stringWithUTF8String:vsMsl.c_str()]
                                              options:nil
                                                error:&err];
  if (!vsLib)
    fail("MSL VS compile failed: " +
         std::string(err ? [[err localizedDescription] UTF8String] : ""));
  id<MTLLibrary> fsLib = [device newLibraryWithSource:[NSString stringWithUTF8String:fsMsl.c_str()]
                                              options:nil
                                                error:&err];
  if (!fsLib)
    fail("MSL FS compile failed: " +
         std::string(err ? [[err localizedDescription] UTF8String] : ""));

  MTLRenderPipelineDescriptor* desc = [MTLRenderPipelineDescriptor new];
  desc.vertexFunction = [vsLib newFunctionWithName:@"vertexMain"];
  desc.fragmentFunction = [fsLib newFunctionWithName:@"fragmentMain"];
  desc.colorAttachments[0].pixelFormat = fmt;
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  for (const auto& in : vsIr.inputs) {
    vd.attributes[in.locationIndex].format = MTLVertexFormatFloat4;
    vd.attributes[in.locationIndex].offset = in.locationIndex * 16u;
    vd.attributes[in.locationIndex].bufferIndex = 1u;
  }
  vd.layouts[1].stride = sizeof(VertexData);
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  desc.vertexDescriptor = vd;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:desc error:&err];
  if (!pso)
    fail("MSL PSO failed: " + std::string(err ? [[err localizedDescription] UTF8String] : ""));
  return pso;
}

id<MTLRenderPipelineState> buildAirPso(id<MTLDevice> device, const IrModule& vsIr,
                                       const IrModule& fsIr, MTLPixelFormat fmt) {
  const auto vsRes = emitSsaIrToMetallib(vsIr);
  check(vsRes.has_value(), "AIR VS emit failed: " + (vsRes ? "" : vsRes.error()));
  const auto fsRes = emitSsaIrToMetallib(fsIr);
  check(fsRes.has_value(), "AIR FS emit failed: " + (fsRes ? "" : fsRes.error()));

  NSError* err = nil;
  dispatch_data_t vsData =
      dispatch_data_create(vsRes->metallibBytes.data(), vsRes->metallibBytes.size(),
                           dispatch_get_global_queue(0, 0), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  dispatch_data_t fsData =
      dispatch_data_create(fsRes->metallibBytes.data(), fsRes->metallibBytes.size(),
                           dispatch_get_global_queue(0, 0), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> vsLib = [device newLibraryWithData:vsData error:&err];
  if (!vsLib)
    fail("AIR VS load failed: " + std::string(err ? [[err localizedDescription] UTF8String] : ""));
  id<MTLLibrary> fsLib = [device newLibraryWithData:fsData error:&err];
  if (!fsLib)
    fail("AIR FS load failed: " + std::string(err ? [[err localizedDescription] UTF8String] : ""));

  MTLRenderPipelineDescriptor* desc = [MTLRenderPipelineDescriptor new];
  desc.vertexFunction =
      [vsLib newFunctionWithName:[NSString stringWithUTF8String:vsRes->entryName.c_str()]];
  desc.fragmentFunction =
      [fsLib newFunctionWithName:[NSString stringWithUTF8String:fsRes->entryName.c_str()]];
  desc.colorAttachments[0].pixelFormat = fmt;
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  for (const auto& in : vsIr.inputs) {
    vd.attributes[in.locationIndex].format = MTLVertexFormatFloat4;
    vd.attributes[in.locationIndex].offset = in.locationIndex * 16u;
    vd.attributes[in.locationIndex].bufferIndex = 1u;
  }
  vd.layouts[1].stride = sizeof(VertexData);
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  desc.vertexDescriptor = vd;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:desc error:&err];
  if (!pso)
    fail("AIR PSO failed: " + std::string(err ? [[err localizedDescription] UTF8String] : ""));
  return pso;
}

template <typename PixelT>
std::vector<PixelT> renderQuadAndReadback(id<MTLDevice> device, id<MTLCommandQueue> queue,
                                          id<MTLRenderPipelineState> pso, MTLPixelFormat fmt) {
  constexpr u32 kW = 32u;
  constexpr u32 kH = 32u;
  MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt
                                                                                width:kW
                                                                               height:kH
                                                                            mipmapped:NO];
  td.usage = MTLTextureUsageRenderTarget;
  td.storageMode = MTLStorageModeShared;
  id<MTLTexture> tex = [device newTextureWithDescriptor:td];

  static const VertexData kVerts[6] = {
      {{-1.0f, -1.0f, 0.0f, 1.0f}, {0.10f, 0.20f, 0.80f, 1.0f}},
      {{1.0f, -1.0f, 0.0f, 1.0f}, {0.90f, 0.30f, 0.40f, 1.0f}},
      {{-1.0f, 1.0f, 0.0f, 1.0f}, {0.20f, 0.85f, 0.30f, 1.0f}},
      {{-1.0f, 1.0f, 0.0f, 1.0f}, {0.20f, 0.85f, 0.30f, 1.0f}},
      {{1.0f, -1.0f, 0.0f, 1.0f}, {0.90f, 0.30f, 0.40f, 1.0f}},
      {{1.0f, 1.0f, 0.0f, 1.0f}, {0.75f, 0.90f, 0.15f, 1.0f}},
  };
  static const float kConsts[4 * 4] = {
      0.40f, 0.60f, 0.80f, 1.0f, 0.20f, 0.30f, 0.50f, 1.0f,
      0.70f, 0.25f, 0.45f, 1.0f, 0.15f, 0.85f, 0.65f, 1.0f,
  };

  id<MTLCommandBuffer> cb = [queue commandBuffer];
  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd.colorAttachments[0].texture = tex;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
  rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);

  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:pso];
  [enc setVertexBytes:kVerts length:sizeof(kVerts) atIndex:1u];
  [enc setVertexBytes:kConsts length:sizeof(kConsts) atIndex:0u];
  [enc setFragmentBytes:kConsts length:sizeof(kConsts) atIndex:3u];
  [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0u vertexCount:6u];
  [enc endEncoding];

  [cb commit];
  [cb waitUntilCompleted];
  check(cb.status == MTLCommandBufferStatusCompleted, "Metal draw command buffer failed");

  std::vector<PixelT> out(kW * kH * 4u);
  [tex getBytes:out.data()
      bytesPerRow:kW * 4u * sizeof(PixelT)
       fromRegion:MTLRegionMake2D(0u, 0u, kW, kH)
      mipmapLevel:0u];
  return out;
}

float fp16ToFloat(uint16_t h) {
  __fp16 val;
  std::memcpy(&val, &h, sizeof(val));
  return static_cast<float>(val);
}

void runDeterminismAndHooksCheck() {
  unsetenv("DXMT9_SHADER_AIR_BACKEND");
  check(dxmt9::shaders::useAirShaderBackend(), "DXMT9_SHADER_AIR_BACKEND must default ON");
  setenv("DXMT9_SHADER_AIR_BACKEND", "0", 1);
  check(!dxmt9::shaders::useAirShaderBackend(),
        "DXMT9_SHADER_AIR_BACKEND=0 must disable AIR backend");
  unsetenv("DXMT9_SHADER_AIR_BACKEND");
  const auto pair = buildRandomShaderPair(1u, true, false);
  const auto r1 = emitSsaIrToMetallib(pair.vs);
  const auto r2 = emitSsaIrToMetallib(pair.vs);
  check(r1.has_value() && r2.has_value() && r1->metallibBytes == r2->metallibBytes &&
            r1->hash == r2->hash,
        "AIR metallib emission must be deterministic");
}

void runDifferentialGpuFuzzing(id<MTLDevice> device, id<MTLCommandQueue> queue) {
  u32 totalCases = 0u;
  u32 discardCases = 0u;
  for (u32 seed = 1u; seed <= 60u; ++seed) {
    const bool useIf = (seed % 2u) == 0u;
    const bool useTexkill = (seed % 5u) == 0u;
    if (useTexkill) ++discardCases;
    const auto pair = buildRandomShaderPair(seed, useIf, useTexkill);

    // Check RGBA8Unorm parity (<= 1 LSB color, exact alpha/discard).
    id<MTLRenderPipelineState> msl8 =
        buildMslPso(device, pair.vs, pair.fs, MTLPixelFormatRGBA8Unorm);
    id<MTLRenderPipelineState> air8 =
        buildAirPso(device, pair.vs, pair.fs, MTLPixelFormatRGBA8Unorm);
    const auto pMsl8 =
        renderQuadAndReadback<uint8_t>(device, queue, msl8, MTLPixelFormatRGBA8Unorm);
    const auto pAir8 =
        renderQuadAndReadback<uint8_t>(device, queue, air8, MTLPixelFormatRGBA8Unorm);

    u32 activePixels = 0u;
    u32 discardedPixels = 0u;
    for (size_t i = 0; i < pMsl8.size(); i += 4u) {
      const bool mAlive = pMsl8[i + 3] != 0u;
      const bool aAlive = pAir8[i + 3] != 0u;
      if (mAlive != aAlive) {
        fail("RGBA8 alpha/discard mismatch on " + pair.name + " at pixel " +
             std::to_string(i / 4u));
      }
      if (mAlive) {
        ++activePixels;
      } else {
        ++discardedPixels;
      }
      for (size_t c = 0; c < 4u; ++c) {
        const int diff = std::abs(static_cast<int>(pMsl8[i + c]) - static_cast<int>(pAir8[i + c]));
        if (diff > 1) {
          fail("RGBA8 color diff > 1 LSB on " + pair.name + " channel=" + std::to_string(c) +
               " msl=" + std::to_string(pMsl8[i + c]) + " air=" + std::to_string(pAir8[i + c]));
        }
      }
    }
    check(activePixels > 0u, "zero active pixels on " + pair.name);
    if (useTexkill) {
      check(discardedPixels > 0u, "TEXKILL case did not discard any pixels on " + pair.name);
    }

    // Also verify RGBA16Float parity on every 4th seed.
    if ((seed % 4u) == 0u) {
      id<MTLRenderPipelineState> msl16 =
          buildMslPso(device, pair.vs, pair.fs, MTLPixelFormatRGBA16Float);
      id<MTLRenderPipelineState> air16 =
          buildAirPso(device, pair.vs, pair.fs, MTLPixelFormatRGBA16Float);
      const auto pMsl16 =
          renderQuadAndReadback<uint16_t>(device, queue, msl16, MTLPixelFormatRGBA16Float);
      const auto pAir16 =
          renderQuadAndReadback<uint16_t>(device, queue, air16, MTLPixelFormatRGBA16Float);
      for (size_t i = 0; i < pMsl16.size(); ++i) {
        const float mf = fp16ToFloat(pMsl16[i]);
        const float af = fp16ToFloat(pAir16[i]);
        check(std::isfinite(mf) && std::isfinite(af),
              "non-finite RGBA16Float pixel on " + pair.name);
        const float tol = 2e-3f + 2e-3f * std::max(std::fabs(mf), std::fabs(af));
        if (std::fabs(mf - af) > tol) {
          fail("RGBA16Float mismatch on " + pair.name + " msl=" + std::to_string(mf) +
               " air=" + std::to_string(af));
        }
      }
    }
    ++totalCases;
  }
  std::cout << "  differential GPU fuzz: " << totalCases << " SM3 VS+FS pairs PASS ("
            << discardCases << " with TEXKILL discard)\n";
}

struct ToolPaths {
  std::string extractor;
  std::string compiler;
  std::string python;
  std::string disasm;
};

void writeBinaryFile(const std::filesystem::path& p, std::span<const u8> bytes) {
  std::ofstream ofs(p, std::ios::binary);
  check(ofs.good(), "failed to open output file " + p.string());
  ofs.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  check(ofs.good(), "failed to write output file " + p.string());
}

void writeTextFile(const std::filesystem::path& p, std::string_view text) {
  std::ofstream ofs(p);
  check(ofs.good(), "failed to open text file " + p.string());
  ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
  check(ofs.good(), "failed to write text file " + p.string());
}

void runAgxBinaryComparison(const ToolPaths& tools) {
  if (tools.extractor.empty() || tools.compiler.empty() || tools.python.empty() ||
      tools.disasm.empty()) {
    std::cout << "  AGX binary comparison: skipped (no CLI tool paths passed)\n";
    return;
  }
  namespace fs = std::filesystem;
  const fs::path tmpDir = fs::temp_directory_path() / ("dxmt9_air_agx_" + std::to_string(getpid()));
  fs::create_directories(tmpDir);

  struct AgxCase {
    std::string label;
    u32 seed;
    bool useIf;
    bool useTexkill;
  };
  const AgxCase cases[] = {
      {"alu_def_const", 7u, false, false},
      {"if_else_branch", 12u, true, false},
      {"texkill_discard", 15u, true, true},
      {"mixed_transcendental", 21u, false, false},
  };

  for (const auto& c : cases) {
    const auto pair = buildRandomShaderPair(c.seed, c.useIf, c.useTexkill);
    const std::string vsMsl = emitSsaIrToMsl(pair.vs);
    const std::string fsMsl = emitSsaIrToMsl(pair.fs);
    const auto vsAir = emitSsaIrToMetallib(pair.vs);
    const auto fsAir = emitSsaIrToMetallib(pair.fs);
    check(vsAir.has_value() && fsAir.has_value(), "AGX case AIR emit failed for " + c.label);

    const fs::path vsMslP = tmpDir / (c.label + "_vs.metal");
    const fs::path fsMslP = tmpDir / (c.label + "_fs.metal");
    const fs::path vsAirP = tmpDir / (c.label + "_vs.metallib");
    const fs::path fsAirP = tmpDir / (c.label + "_fs.metallib");
    const fs::path mslBinP = tmpDir / (c.label + "_msl.bin");
    const fs::path airBinP = tmpDir / (c.label + "_air.bin");

    writeTextFile(vsMslP, vsMsl);
    writeTextFile(fsMslP, fsMsl);
    writeBinaryFile(vsAirP, vsAir->metallibBytes);
    writeBinaryFile(fsAirP, fsAir->metallibBytes);

    const std::string cmdMsl = "\"" + tools.compiler + "\" --output \"" + mslBinP.string() +
                               "\" --vs \"" + vsMslP.string() + "\" --fs \"" + fsMslP.string() +
                               "\" >/dev/null";
    const std::string cmdAir = "\"" + tools.compiler + "\" --output \"" + airBinP.string() +
                               "\" --vs-metallib \"" + vsAirP.string() + "\" --fs-metallib \"" +
                               fsAirP.string() + "\" >/dev/null";
    check(std::system(cmdMsl.c_str()) == 0, "agx_archive_compile MSL failed on " + c.label);
    check(std::system(cmdAir.c_str()) == 0, "agx_archive_compile AIR failed on " + c.label);

    const fs::path pyAuditP = tmpDir / "check_agx.py";
    writeTextFile(pyAuditP, R"PY(
import io, json, subprocess, sys
from contextlib import redirect_stdout
from pathlib import Path

extractor, disasm_path, msl_bin, air_bin, expect_discard = sys.argv[1:6]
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

m = inspect(msl_bin)
a = inspect(air_bin)
assert "vertex" in a and "fragment" in a, f"missing stage in AIR archive: {a}"
for st in ("vertex", "fragment"):
    assert a[st]["stack_ops"] == 0, f"AIR {st} stack_ops={a[st]['stack_ops']}"
    assert a[st]["todo_ops"] == 0, f"AIR {st} todo_ops={a[st]['todo_ops']}"
assert a["fragment"]["zs_emit"] == 0, f"unexpected zs_emit in AIR fragment"
if expect_discard == "1":
    assert a["fragment"]["sample_mask"] >= 1, f"expected sample_mask for TEXKILL"
else:
    assert a["fragment"]["sample_mask"] == 0, f"unexpected sample_mask on opaque AIR fragment"
print(json.dumps({"msl": m, "air": a}))
)PY");

    const std::string cmdCheck = "\"" + tools.python + "\" \"" + pyAuditP.string() + "\" \"" +
                                 tools.extractor + "\" \"" + tools.disasm + "\" \"" +
                                 mslBinP.string() + "\" \"" + airBinP.string() + "\" " +
                                 (c.useTexkill ? "1" : "0");
    FILE* pipe = popen(cmdCheck.c_str(), "r");
    check(pipe != nullptr, "popen failed for AGX audit");
    char buf[1024];
    std::string out;
    while (std::fgets(buf, sizeof(buf), pipe) != nullptr) {
      out += buf;
    }
    const int rc = pclose(pipe);
    check(rc == 0, "AGX binary comparison failed on " + c.label + ": " + out);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
      out.pop_back();
    std::cout << "  AGX [" << c.label << "]: " << out << "\n";
  }

  fs::remove_all(tmpDir);
}

void runColdCompileBenchmark(id<MTLDevice> device) {
  constexpr u32 kCount = 20u;
  std::vector<ShaderPair> pairs;
  pairs.reserve(kCount);
  std::vector<std::string> vsMsls(kCount), fsMsls(kCount);
  std::vector<AirEmitResult> vsAirs(kCount), fsAirs(kCount);

  for (u32 i = 0; i < kCount; ++i) {
    pairs.push_back(buildRandomShaderPair(1000u + i, (i % 2u) == 0u, (i % 5u) == 0u));
    vsMsls[i] = emitSsaIrToMsl(pairs.back().vs);
    fsMsls[i] = emitSsaIrToMsl(pairs.back().fs);
    vsAirs[i] = emitSsaIrToMetallib(pairs.back().vs);
    fsAirs[i] = emitSsaIrToMetallib(pairs.back().fs);
    check(vsAirs[i].has_value() && fsAirs[i].has_value(), "bench AIR emit failed");
  }

  using clock = std::chrono::steady_clock;
  double mslLibUs = 0.0, mslPsoUs = 0.0;
  double airLibUs = 0.0, airPsoUs = 0.0;

  for (u32 i = 0; i < kCount; ++i) {
    NSError* err = nil;
    const auto t0 = clock::now();
    id<MTLLibrary> vLib =
        [device newLibraryWithSource:[NSString stringWithUTF8String:vsMsls[i].c_str()]
                             options:nil
                               error:&err];
    id<MTLLibrary> fLib =
        [device newLibraryWithSource:[NSString stringWithUTF8String:fsMsls[i].c_str()]
                             options:nil
                               error:&err];
    const auto t1 = clock::now();
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [vLib newFunctionWithName:@"vertexMain"];
    d.fragmentFunction = [fLib newFunctionWithName:@"fragmentMain"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
    for (const auto& in : pairs[i].vs.inputs) {
      vd.attributes[in.locationIndex].format = MTLVertexFormatFloat4;
      vd.attributes[in.locationIndex].offset = in.locationIndex * 16u;
      vd.attributes[in.locationIndex].bufferIndex = 1u;
    }
    vd.layouts[1].stride = sizeof(VertexData);
    vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
    d.vertexDescriptor = vd;
    id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:d error:&err];
    check(pso != nil, "bench MSL PSO failed");
    const auto t2 = clock::now();
    mslLibUs += std::chrono::duration<double, std::micro>(t1 - t0).count();
    mslPsoUs += std::chrono::duration<double, std::micro>(t2 - t1).count();
  }

  for (u32 i = 0; i < kCount; ++i) {
    NSError* err = nil;
    const auto t0 = clock::now();
    dispatch_data_t vData =
        dispatch_data_create(vsAirs[i]->metallibBytes.data(), vsAirs[i]->metallibBytes.size(),
                             dispatch_get_global_queue(0, 0), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    dispatch_data_t fData =
        dispatch_data_create(fsAirs[i]->metallibBytes.data(), fsAirs[i]->metallibBytes.size(),
                             dispatch_get_global_queue(0, 0), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> vLib = [device newLibraryWithData:vData error:&err];
    id<MTLLibrary> fLib = [device newLibraryWithData:fData error:&err];
    const auto t1 = clock::now();
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction =
        [vLib newFunctionWithName:[NSString stringWithUTF8String:vsAirs[i]->entryName.c_str()]];
    d.fragmentFunction =
        [fLib newFunctionWithName:[NSString stringWithUTF8String:fsAirs[i]->entryName.c_str()]];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
    for (const auto& in : pairs[i].vs.inputs) {
      vd.attributes[in.locationIndex].format = MTLVertexFormatFloat4;
      vd.attributes[in.locationIndex].offset = in.locationIndex * 16u;
      vd.attributes[in.locationIndex].bufferIndex = 1u;
    }
    vd.layouts[1].stride = sizeof(VertexData);
    vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
    d.vertexDescriptor = vd;
    id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:d error:&err];
    check(pso != nil, "bench AIR PSO failed");
    const auto t2 = clock::now();
    airLibUs += std::chrono::duration<double, std::micro>(t1 - t0).count();
    airPsoUs += std::chrono::duration<double, std::micro>(t2 - t1).count();
  }

  const double mslLibMs = mslLibUs / 1000.0;
  const double airLibMs = airLibUs / 1000.0;
  const double mslPsoMs = mslPsoUs / 1000.0;
  const double airPsoMs = airPsoUs / 1000.0;
  const double speedup = (airLibMs > 0.0) ? (mslLibMs / airLibMs) : 0.0;
  std::printf("  cold-compile benchmark (%u pairs): msl_lib_ms=%.3f air_lib_ms=%.3f "
              "lib_speedup=%.2fx msl_pso_ms=%.3f air_pso_ms=%.3f\n",
              kCount, mslLibMs, airLibMs, speedup, mslPsoMs, airPsoMs);
}

}  // namespace

int main(int argc, const char** argv) {
  @autoreleasepool {
    try {
      ToolPaths tools{};
      for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--extractor") == 0)
          tools.extractor = argv[++i];
        else if (std::strcmp(argv[i], "--compiler") == 0)
          tools.compiler = argv[++i];
        else if (std::strcmp(argv[i], "--python") == 0)
          tools.python = argv[++i];
        else if (std::strcmp(argv[i], "--disasm") == 0)
          tools.disasm = argv[++i];
      }

      runDeterminismAndHooksCheck();

      id<MTLDevice> device = MTLCreateSystemDefaultDevice();
      if (!device) {
        std::cout << "dxmt9-shader-air-diff-spec: SKIP (no Metal device)\n";
        return 77;
      }
      id<MTLCommandQueue> queue = [device newCommandQueue];
      check(queue != nil, "failed to create MTLCommandQueue");

      runDifferentialGpuFuzzing(device, queue);
      runAgxBinaryComparison(tools);
      runColdCompileBenchmark(device);

      std::cout << "dxmt9-shader-air-diff-spec: PASS\n";
      return 0;
    } catch (const std::exception& e) {
      std::cerr << "dxmt9-shader-air-diff-spec FAIL: " << e.what() << "\n";
      return 1;
    }
  }
}
