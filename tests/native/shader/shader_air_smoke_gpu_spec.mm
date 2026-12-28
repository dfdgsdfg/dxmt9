#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "shader/air/dxmt9_air_bitcode_writer.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <limits>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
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

std::string sha256Hex(std::span<const u8> data) {
  const auto d = sha256(data);
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (u8 b : d) {
    out.push_back(kHex[(b >> 4) & 0xfu]);
    out.push_back(kHex[b & 0xfu]);
  }
  return out;
}

void testSha256NistVectors() {
  {
    const auto h = sha256Hex({});
    check(h == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
          "SHA-256 empty string vector mismatch: " + h);
  }
  {
    const char* s = "abc";
    const auto h = sha256Hex(std::span<const u8>(reinterpret_cast<const u8*>(s), 3));
    check(h == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "SHA-256 'abc' vector mismatch: " + h);
  }
  {
    const char* s = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const auto h = sha256Hex(std::span<const u8>(reinterpret_cast<const u8*>(s), std::strlen(s)));
    check(h == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
          "SHA-256 448-bit vector mismatch: " + h);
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

id<MTLLibrary> loadMetallib(id<MTLDevice> device, const std::vector<u8>& bytes,
                            std::string_view label) {
  check(bytes.size() >= 88u, std::string(label) + ": metallib smaller than 88-byte header");
  check(bytes[0] == 'M' && bytes[1] == 'T' && bytes[2] == 'L' && bytes[3] == 'B',
        std::string(label) + ": missing MTLB magic");
  dispatch_data_t data =
      dispatch_data_create(bytes.data(), bytes.size(), dispatch_get_global_queue(0, 0),
                           DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  NSError* err = nil;
  id<MTLLibrary> lib = [device newLibraryWithData:data error:&err];
  if (!lib) {
    const char* msg = err ? [[err localizedDescription] UTF8String] : "unknown Metal error";
    fail(std::string(label) + ": newLibraryWithData failed: " + msg);
  }
  return lib;
}

void buildPipelineWithAir(id<MTLDevice> device, const IrModule& vsIr, const IrModule& fsIr,
                          std::string_view label, bool withVertexAttr) {
  const auto vsRes = emitSsaIrToMetallib(vsIr);
  check(vsRes.has_value(), std::string(label) + " VS emit failed: " + (vsRes ? "" : vsRes.error()));
  const auto fsRes = emitSsaIrToMetallib(fsIr);
  check(fsRes.has_value(), std::string(label) + " FS emit failed: " + (fsRes ? "" : fsRes.error()));

  // Determinism check.
  const auto vsRes2 = emitSsaIrToMetallib(vsIr);
  check(vsRes2.has_value() && vsRes->metallibBytes == vsRes2->metallibBytes,
        std::string(label) + ": non-deterministic metallib emission");

  id<MTLLibrary> vsLib = loadMetallib(device, vsRes->metallibBytes, std::string(label) + " VS");
  id<MTLLibrary> fsLib = loadMetallib(device, fsRes->metallibBytes, std::string(label) + " FS");

  id<MTLFunction> vsFn =
      [vsLib newFunctionWithName:[NSString stringWithUTF8String:vsRes->entryName.c_str()]];
  check(vsFn != nil, std::string(label) + ": missing VS entry function");
  id<MTLFunction> fsFn =
      [fsLib newFunctionWithName:[NSString stringWithUTF8String:fsRes->entryName.c_str()]];
  check(fsFn != nil, std::string(label) + ": missing FS entry function");

  // Also compile MSL fallback oracle to bisect VS vs FS AIR loading if needed.
  const std::string vsMsl = emitSsaIrToMsl(vsIr);
  const std::string fsMsl = emitSsaIrToMsl(fsIr);
  NSError* mslErr = nil;
  id<MTLLibrary> vsMslLib =
      [device newLibraryWithSource:[NSString stringWithUTF8String:vsMsl.c_str()]
                           options:nil
                             error:&mslErr];
  check(vsMslLib != nil, "MSL VS compile failed");
  id<MTLLibrary> fsMslLib =
      [device newLibraryWithSource:[NSString stringWithUTF8String:fsMsl.c_str()]
                           options:nil
                             error:&mslErr];
  check(fsMslLib != nil, "MSL FS compile failed");
  id<MTLFunction> vsMslFn = [vsMslLib newFunctionWithName:@"vertexMain"];
  id<MTLFunction> fsMslFn = [fsMslLib newFunctionWithName:@"fragmentMain"];

  auto tryBuild = [&](id<MTLFunction> v, id<MTLFunction> f, const char* tag) -> std::string {
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = v;
    d.fragmentFunction = f;
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    if (withVertexAttr) {
      MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
      for (const auto& in : vsIr.inputs) {
        vd.attributes[in.locationIndex].format = MTLVertexFormatFloat4;
        vd.attributes[in.locationIndex].offset = in.locationIndex * 16u;
        vd.attributes[in.locationIndex].bufferIndex = 1u;
      }
      vd.layouts[1].stride =
          static_cast<NSUInteger>(std::max<size_t>(1u, vsIr.inputs.size()) * 16u);
      vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
      d.vertexDescriptor = vd;
    }
    NSError* e = nil;
    id<MTLRenderPipelineState> p = [device newRenderPipelineStateWithDescriptor:d error:&e];
    if (p) return {};
    return std::string(tag) + ": " + (e ? [[e localizedDescription] UTF8String] : "unknown");
  };

  const std::string eAirBoth = tryBuild(vsFn, fsFn, "air_both");
  if (!eAirBoth.empty()) {
    const std::string eVsAir = tryBuild(vsFn, fsMslFn, "vs_air_fs_msl");
    const std::string eFsAir = tryBuild(vsMslFn, fsFn, "vs_msl_fs_air");
    fail(std::string(label) + " -> " + eAirBoth + " | " + eVsAir + " | " + eFsAir);
  }
}

void testMinimalPassthroughAndSolid(id<MTLDevice> device) {
  std::vector<u32> vsWords = {
      makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_RASTOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_END, 0u),
  };
  std::vector<u32> fsWords = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DEF, 5u), makeDst(kD3DSPR_CONST, 0u),
      std::bit_cast<u32>(0.25f),       std::bit_cast<u32>(0.5f),  std::bit_cast<u32>(0.75f),
      std::bit_cast<u32>(1.0f),        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_CONST, 0u),      makeInst(kD3DSIO_END, 0u),
  };
  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x1001ull, vsWords),
                                                                 true, DrawDesc{});
  auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x1002ull, fsWords),
                                                                 false, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
  optimizeSsaIr(vsIr);
  optimizeSsaIr(fsIr);
  buildPipelineWithAir(device, vsIr, fsIr, "minimal_passthrough_solid", true);
}

void testAluConstBranchDiscard(id<MTLDevice> device) {
  // VS: position + color varying, c0 transform + MAD + SINCOS + IF/ELSE.
  std::vector<u32> vsWords = {
      makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
  };
  emitDef(vsWords, 1u, 0.5f, 1.0f, 2.0f, 0.25f);
  // r0 = v0 * c0 + c1
  vsWords.push_back(makeInst(kD3DSIO_MAD, 4u));
  vsWords.push_back(makeDst(kD3DSPR_TEMP, 0u));
  vsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  vsWords.push_back(makeSrc(kD3DSPR_CONST, 0u));
  vsWords.push_back(makeSrc(kD3DSPR_CONST, 1u));
  // r1 = sincos(v0.x)
  vsWords.push_back(makeInst(kD3DSIO_SINCOS, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEMP, 1u));
  vsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u, 0x00u));
  // if (v1.x > 0.5) r2 = r1 else r2 = v1
  vsWords.push_back(makeInst(kD3DSIO_IFC, 2u, 1u));
  vsWords.push_back(makeSrc(kD3DSPR_INPUT, 1u, 0x00u));
  vsWords.push_back(makeSrc(kD3DSPR_CONST, 1u, 0x00u));
  vsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEMP, 2u, 0xfu, 1u));  // .sat
  vsWords.push_back(makeSrc(kD3DSPR_TEMP, 1u));
  vsWords.push_back(makeInst(kD3DSIO_ELSE, 0u));
  vsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEMP, 2u));
  vsWords.push_back(makeSrc(kD3DSPR_INPUT, 1u));
  vsWords.push_back(makeInst(kD3DSIO_ENDIF, 0u));
  // o0 = r0, o1 = r2
  vsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEXCRDOUT, 0u));
  vsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  vsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  vsWords.push_back(makeDst(kD3DSPR_TEXCRDOUT, 1u));
  vsWords.push_back(makeSrc(kD3DSPR_TEMP, 2u));
  vsWords.push_back(makeInst(kD3DSIO_END, 0u));

  // FS: reads color varying v0, exercises DP3, RCP, RSQ, POW, LRP, CMP, TEXKILL.
  std::vector<u32> fsWords = {
      makeVersionToken(false, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
  };
  emitDef(fsWords, 0u, 0.25f, 0.5f, 0.75f, 1.0f);
  fsWords.push_back(makeInst(kD3DSIO_DP3, 3u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u));
  fsWords.push_back(makeInst(kD3DSIO_RSQ, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 1u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u, 0x00u));
  fsWords.push_back(makeInst(kD3DSIO_POW, 3u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 2u));
  fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u, 0x00u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x55u));
  fsWords.push_back(makeInst(kD3DSIO_LRP, 4u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 3u, 0xfu, 1u));  // .sat
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 1u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 1u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 2u));
  fsWords.push_back(makeInst(kD3DSIO_TEXKILL, 1u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 3u, 0x1u));
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 3u));
  fsWords.push_back(makeInst(kD3DSIO_END, 0u));

  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x1003ull, vsWords),
                                                                 true, DrawDesc{});
  auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x1004ull, fsWords),
                                                                 false, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
  optimizeSsaIr(vsIr);
  optimizeSsaIr(fsIr);
  buildPipelineWithAir(device, vsIr, fsIr, "alu_const_branch_discard", true);
}

void testDemandedLaneNarrowingGpuParity(id<MTLDevice> device) {
  // Exercises 1-lane (.x, .w), 2-lane (.xy), and 3-lane (.xyz) demanded-lanes
  // narrowing across scalar constant-bank loads, DEF literals, Unary/Binary/
  // Ternary ALU (MAD, LRP, RCP, RSQ, SAT, SLT, CMP), Swizzle, WriteMaskMerge,
  // and Phi -> narrowed consumer, then compares rendered RGBA32Float pixels
  // between Direct AIR and MSL on the actual Metal GPU.
  std::vector<u32> vsWords = {
      makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u), makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_END, 0u),
  };

  // FS:
  //  - c0.w (1-lane scalar bank load!) -> r0.x = rcp(c0.w + 1.0)
  //  - c1.xy (2-lane) + v0.xy -> r1.xy = mad_sat(v0, c1, c2)
  //  - c3.xyz (3-lane) -> r2.xyz = lrp(r0.x, c3, v0)
  //  - if (v0.x > 0.25) r3 = c4 else r3 = v0 (Phi -> narrowed .y consumer!)
  //  - r4.x = r1.x, r4.y = r3.y, r4.z = r2.z, r4.w = r0.x (WriteMaskMerge)
  //  - oC0 = r4
  std::vector<u32> fsWords = {
      makeVersionToken(false, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
  };
  emitDef(fsWords, 2u, 0.25f, 0.1f, 0.2f, 1.0f);
  // r0.x = add(c0.wwww, c2.wwww) -> 1-lane LoadConstFloat (c0.w) + defFloat
  fsWords.push_back(makeInst(kD3DSIO_ADD, 3u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 0u, 0x1u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u, 0xffu));  // .wwww
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 2u, 0xffu));  // .wwww
  // r0.x = rcp(r0.x)
  fsWords.push_back(makeInst(kD3DSIO_RCP, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 0u, 0x1u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u, 0x00u));
  // r1.xy = mad_sat(v0, c1, c2) -> 2-lane demanded
  fsWords.push_back(makeInst(kD3DSIO_MAD, 4u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 1u, 0x3u, 1u));  // .xy _sat
  fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 1u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 2u));
  // r2.xyz = lrp(r0.xxxx, c3, v0) -> 3-lane demanded (only .z used later!)
  fsWords.push_back(makeInst(kD3DSIO_LRP, 4u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x7u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u, 0x00u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 3u));
  fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  // if (v0.x > c2.x) r3 = c4 else r3 = v0  (Phi feeding narrowed .y consumer)
  fsWords.push_back(makeInst(kD3DSIO_IFC, 2u, 1u));
  fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u, 0x00u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 2u, 0x00u));
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 3u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 4u));
  fsWords.push_back(makeInst(kD3DSIO_ELSE, 0u));
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 3u));
  fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  fsWords.push_back(makeInst(kD3DSIO_ENDIF, 0u));
  // Assemble r4 from disjoint lanes via WriteMaskMerge
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 4u, 0x3u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 1u));
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 4u, 0x2u));  // overwrite .y from Phi r3.y
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 3u));
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 4u, 0x4u));  // .z from r2.z
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 2u));
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 4u, 0x8u));  // .w from r0.x
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u, 0x00u));
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 4u));
  fsWords.push_back(makeInst(kD3DSIO_END, 0u));

  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x1011ull, vsWords),
                                                                 true, DrawDesc{});
  auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x1012ull, fsWords),
                                                                 false, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
  optimizeSsaIr(vsIr);
  optimizeSsaIr(fsIr);

  const auto vsAir = emitSsaIrToMetallib(vsIr);
  const auto fsRes = emitSsaIrToMetallibWithTrace(fsIr);
  check(vsAir.has_value(), "narrowing VS AIR emit failed: " + (vsAir ? "" : vsAir.error()));
  check(fsRes.has_value(), "narrowing FS AIR emit failed: " + (fsRes ? "" : fsRes.error()));
  const auto* fsAir = &fsRes->emit;
  check(fsAir->narrowedInstructionCount >= 4u, "expected >= 4 narrowed FS AIR instructions, got " +
                                                   std::to_string(fsAir->narrowedInstructionCount));
  check(fsAir->scalarConstLoadCount >= 1u,
        "expected >= 1 scalar constant-bank load in narrowed FS AIR, got " +
            std::to_string(fsAir->scalarConstLoadCount));
  {
    std::istringstream iss(fsRes->trace.traceV1Text);
    std::string line;
    while (std::getline(iss, line)) {
      if (line.find("CAST ") == std::string::npos) continue;
      std::istringstream ls(line);
      std::string resId, op, srcId, castCode;
      if ((ls >> resId >> op >> srcId >> castCode) && op == "CAST") {
        check(castCode != "11",
              "expected zero kCastBitcast on scalar constant-bank load, line=" + line);
      }
    }
  }

  id<MTLLibrary> vsAirLib = loadMetallib(device, vsAir->metallibBytes, "narrowing VS");
  id<MTLLibrary> fsAirLib = loadMetallib(device, fsAir->metallibBytes, "narrowing FS");
  id<MTLFunction> vsAirFn = [vsAirLib newFunctionWithName:@"vertexMain"];
  id<MTLFunction> fsAirFn = [fsAirLib newFunctionWithName:@"fragmentMain"];
  check(vsAirFn && fsAirFn, "narrowing AIR entry functions missing");

  const std::string vsMsl = emitSsaIrToMsl(vsIr);
  const std::string fsMsl = emitSsaIrToMsl(fsIr);
  NSError* err = nil;
  id<MTLLibrary> vsMslLib =
      [device newLibraryWithSource:[NSString stringWithUTF8String:vsMsl.c_str()]
                           options:nil
                             error:&err];
  id<MTLLibrary> fsMslLib =
      [device newLibraryWithSource:[NSString stringWithUTF8String:fsMsl.c_str()]
                           options:nil
                             error:&err];
  check(vsMslLib && fsMslLib, "narrowing MSL compile failed");
  id<MTLFunction> vsMslFn = [vsMslLib newFunctionWithName:@"vertexMain"];
  id<MTLFunction> fsMslFn = [fsMslLib newFunctionWithName:@"fragmentMain"];

  auto renderQuad = [&](id<MTLFunction> vf, id<MTLFunction> ff) -> std::array<float, 4> {
    MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
    psoDesc.vertexFunction = vf;
    psoDesc.fragmentFunction = ff;
    psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
    vd.attributes[0].format = MTLVertexFormatFloat4;
    vd.attributes[0].offset = 0u;
    vd.attributes[0].bufferIndex = 1u;
    vd.attributes[1].format = MTLVertexFormatFloat4;
    vd.attributes[1].offset = 16u;
    vd.attributes[1].bufferIndex = 1u;
    vd.layouts[1].stride = 32u;
    vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
    psoDesc.vertexDescriptor = vd;
    NSError* pErr = nil;
    id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:psoDesc
                                                                            error:&pErr];
    check(pso != nil, "narrowing PSO failed: " +
                          std::string(pErr ? [[pErr localizedDescription] UTF8String] : ""));

    MTLTextureDescriptor* rtDesc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                           width:4
                                                          height:4
                                                       mipmapped:NO];
    rtDesc.usage = MTLTextureUsageRenderTarget;
    rtDesc.storageMode = MTLStorageModeShared;
    id<MTLTexture> rt = [device newTextureWithDescriptor:rtDesc];

    struct Vtx {
      float pos[4];
      float col[4];
    };
    const Vtx verts[3] = {
        {{-1.0f, -1.0f, 0.0f, 1.0f}, {0.6f, 0.3f, 0.4f, 0.9f}},
        {{3.0f, -1.0f, 0.0f, 1.0f}, {0.6f, 0.3f, 0.4f, 0.9f}},
        {{-1.0f, 3.0f, 0.0f, 1.0f}, {0.6f, 0.3f, 0.4f, 0.9f}},
    };
    id<MTLBuffer> vbuf = [device newBufferWithBytes:verts
                                             length:sizeof(verts)
                                            options:MTLResourceStorageModeShared];
    float psConsts[8][4] = {
        {9.0f, 9.0f, 9.0f, 3.0f},   // c0 (only .w = 3.0 demanded -> scalar load!)
        {0.5f, 0.25f, 9.0f, 9.0f},  // c1 (only .x used)
        {0.0f, 0.0f, 0.0f, 0.0f},   // c2 (overridden by DEF)
        {0.1f, 0.2f, 0.8f, 9.0f},   // c3 (only .z = 0.8 demanded -> scalar load!)
        {0.7f, 0.85f, 0.9f, 1.0f},  // c4 (Phi incoming)
    };
    id<MTLBuffer> cbuf = [device newBufferWithBytes:psConsts
                                             length:sizeof(psConsts)
                                            options:MTLResourceStorageModeShared];

    id<MTLCommandQueue> q = [device newCommandQueue];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vbuf offset:0 atIndex:1];
    [enc setFragmentBuffer:cbuf offset:0 atIndex:3];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "narrowing draw CB failed");

    std::array<float, 4> px{};
    [rt getBytes:px.data()
        bytesPerRow:4 * sizeof(float) * 4
         fromRegion:MTLRegionMake2D(2, 2, 1, 1)
        mipmapLevel:0];
    return px;
  };

  const auto pxAir = renderQuad(vsAirFn, fsAirFn);
  const auto pxMsl = renderQuad(vsMslFn, fsMslFn);
  // Expected:
  //  r0.x = rcp(3.0 + 1.0) = 0.25
  //  r1.x = sat(0.6 * 0.5 + 0.25) = 0.55
  //  r3.y = 0.85 (since v0.x = 0.6 > 0.25)
  //  r2.z = lrp(0.25, 0.8, 0.4) = 0.4 + 0.25 * (0.8 - 0.4) = 0.5
  const std::array<float, 4> expected{0.55f, 0.85f, 0.5f, 0.25f};
  for (size_t c = 0; c < 4u; ++c) {
    check(std::fabs(pxAir[c] - pxMsl[c]) <= 1e-5f,
          "narrowing AIR vs MSL mismatch at lane " + std::to_string(c) +
              ": air=" + std::to_string(pxAir[c]) + " msl=" + std::to_string(pxMsl[c]));
    check(std::fabs(pxAir[c] - expected[c]) <= 1e-5f,
          "narrowing AIR vs expected mismatch at lane " + std::to_string(c) +
              ": air=" + std::to_string(pxAir[c]) + " exp=" + std::to_string(expected[c]));
  }
}

void testRcpSqrtFastPathGpuParity(id<MTLDevice> device) {
  // Minimal passthrough VS + PS testing:
  //  - oC0.x = rcp(rsq(abs(dp3(v0.xyz, v0.xyz)))) -> Sqrt(dp3) = length(v0.xyz)
  //  - oC0.y = rcp(max(v0.x, 1.3f))               -> fast fdiv (proven >= 1.3)
  //  - oC0.z = rcp(saturate(v0.y) + 0.1f)         -> fast fdiv (proven >= 0.1)
  //  - oC0.w = rcp(v0.w)                          -> strict guard (v0.w = 0.0 -> FLT_MAX!)
  std::vector<u32> vsWords = {
      0xfffe0300u,
      makeInst(kD3DSIO_DCL, 2u),
      0x80000000u,
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      0x80000005u,
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_END, 0u),
  };

  IrModule fsIr;
  fsIr.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  fsIr.major = 3u;
  fsIr.minor = 0u;
  InputDecl in0{};
  in0.id = InputId{0u};
  in0.registerIndex = 0u;
  in0.locationIndex = 0u;
  in0.semantic = InputSemantic::Texcoord;
  in0.usage = 5u;
  in0.usageIndex = 0u;
  in0.type = ValueType::f32Ty(4u);
  fsIr.inputs = {in0};
  OutputDecl out0{};
  out0.id = OutputId{0u};
  out0.semantic = OutputSemantic::Color;
  out0.type = ValueType::f32Ty(4u);
  fsIr.outputs = {out0};
  BasicBlock bb;
  bb.id = BlockId{0u};
  bb.label = "entry";
  auto add = [&](ValueType ty, InstPayload payload) -> ValueId {
    const u32 id = static_cast<u32>(fsIr.instructions.size());
    IrInstruction ins{};
    ins.result = ty.isVoid() ? ValueId{} : ValueId{id};
    ins.type = ty;
    ins.payload = std::move(payload);
    fsIr.instructions.push_back(std::move(ins));
    bb.instIndices.push_back(id);
    return ValueId{id};
  };
  const ValueId v = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId vx = add(ValueType::f32Ty(1u), ExtractLane{v, 0u});
  const ValueId vy = add(ValueType::f32Ty(1u), ExtractLane{v, 1u});
  const ValueId vw = add(ValueType::f32Ty(1u), ExtractLane{v, 3u});
  const ValueId dp = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, v, v});
  const ValueId absDp = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, dp});
  const ValueId rsqDp = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, absDp});
  const ValueId outX = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, rsqDp});
  const ValueId maxD =
      add(ValueType::f32Ty(1u),
          BinaryOp{BinaryKind::Max, vx, add(ValueType::f32Ty(1u), ConstFloat{1.3f})});
  const ValueId outY = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, maxD});
  const ValueId satY = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, vy});
  const ValueId denZ =
      add(ValueType::f32Ty(1u),
          BinaryOp{BinaryKind::Add, satY, add(ValueType::f32Ty(1u), ConstFloat{0.1f})});
  const ValueId outZ = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, denZ});
  const ValueId outW = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, vw});
  const ValueId vec = add(ValueType::f32Ty(4u), ConstructVec{{outX, outY, outZ, outW}, 4u});
  (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, vec});
  bb.terminator = Return{};
  fsIr.blocks.push_back(std::move(bb));
  fsIr.structuredBody.push_back(BlockNode{BlockId{0u}});

  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x1021ull, vsWords),
                                                                 true, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);
  for (const auto& outDecl : vsIr.outputs) {
    if (outDecl.semantic == OutputSemantic::Texcoord) {
      fsIr.inputs[0].locationIndex = outDecl.locationIndex;
      break;
    }
  }
  optimizeSsaIr(fsIr);

  const auto vsAir = emitSsaIrToMetallib(vsIr);
  const auto fsAir = emitSsaIrToMetallib(fsIr);
  check(vsAir.has_value(), "rcp/sqrt VS AIR emit failed");
  check(fsAir.has_value(), "rcp/sqrt FS AIR emit failed: " + (fsAir ? "" : fsAir.error()));
  check(fsAir->fastRcpCount == 2u,
        "expected exactly 2 fast Rcp emissions (max>=1.3 and sat+0.1), got " +
            std::to_string(fsAir->fastRcpCount));

  id<MTLLibrary> vsLib = loadMetallib(device, vsAir->metallibBytes, "rcp/sqrt VS");
  id<MTLLibrary> fsLib = loadMetallib(device, fsAir->metallibBytes, "rcp/sqrt FS");
  MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
  psoDesc.vertexFunction = [vsLib newFunctionWithName:@"vertexMain"];
  psoDesc.fragmentFunction = [fsLib newFunctionWithName:@"fragmentMain"];
  psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  vd.attributes[0].format = MTLVertexFormatFloat4;
  vd.attributes[0].offset = 0u;
  vd.attributes[0].bufferIndex = 1u;
  vd.attributes[1].format = MTLVertexFormatFloat4;
  vd.attributes[1].offset = 16u;
  vd.attributes[1].bufferIndex = 1u;
  vd.layouts[1].stride = 32u;
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  psoDesc.vertexDescriptor = vd;
  NSError* pErr = nil;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:psoDesc
                                                                          error:&pErr];
  check(pso != nil, "rcp/sqrt PSO failed: " +
                        std::string(pErr ? [[pErr localizedDescription] UTF8String] : ""));

  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                         width:4
                                                        height:4
                                                     mipmapped:NO];
  rtDesc.usage = MTLTextureUsageRenderTarget;
  rtDesc.storageMode = MTLStorageModeShared;
  id<MTLTexture> rt = [device newTextureWithDescriptor:rtDesc];

  struct Vtx {
    float pos[4];
    float attr[4];
  };
  // attr = (3.0, 0.4, 0.0, 0.0) -> length = sqrt(9.16), max(3, 1.3)=3 -> 1/3, sat(0.4)+0.1=0.5 -> 2.0, rcp(0.0) = FLT_MAX.
  const Vtx verts[3] = {
      {{-1.0f, -1.0f, 0.0f, 1.0f}, {3.0f, 0.4f, 0.0f, 0.0f}},
      {{3.0f, -1.0f, 0.0f, 1.0f}, {3.0f, 0.4f, 0.0f, 0.0f}},
      {{-1.0f, 3.0f, 0.0f, 1.0f}, {3.0f, 0.4f, 0.0f, 0.0f}},
  };
  id<MTLBuffer> vbuf = [device newBufferWithBytes:verts
                                           length:sizeof(verts)
                                          options:MTLResourceStorageModeShared];
  id<MTLCommandQueue> q = [device newCommandQueue];
  id<MTLCommandBuffer> cb = [q commandBuffer];
  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd.colorAttachments[0].texture = rt;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:pso];
  [enc setVertexBuffer:vbuf offset:0 atIndex:1];
  [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  check(cb.status == MTLCommandBufferStatusCompleted, "rcp/sqrt draw CB failed");

  std::array<float, 4> px{};
  [rt getBytes:px.data()
      bytesPerRow:4 * sizeof(float) * 4
       fromRegion:MTLRegionMake2D(2, 2, 1, 1)
      mipmapLevel:0];
  check(std::fabs(px[0] - std::sqrt(9.16f)) <= 1e-4f, "rcp(rsq(dp3)) -> sqrt mismatch");
  check(std::fabs(px[1] - (1.0f / 3.0f)) <= 1e-5f, "fast rcp(max(3, 1.3)) mismatch");
  check(std::fabs(px[2] - 2.0f) <= 1e-5f, "fast rcp(sat(0.4) + 0.1) mismatch");
  check(std::isfinite(px[3]) && px[3] > 1.0e37f,
        "unknown rcp(0.0f) must preserve strict +FLT_MAX guard");
}

void testSincosAndCmpFoldGpuParity(id<MTLDevice> device) {
  using namespace dxmt9::d3d9bc;
  const std::vector<u32> vsWords = {
      0xfffe0300u,
      makeInst(kD3DSIO_DCL, 2u),
      0x80000000u,
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      0x80000005u,
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_END, 0u),
  };

  IrModule fsIr;
  fsIr.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  fsIr.major = 3u;
  fsIr.minor = 0u;
  InputDecl inDecl{};
  inDecl.id = InputId{0u};
  inDecl.registerIndex = 0u;
  inDecl.locationIndex = 0u;
  inDecl.semantic = InputSemantic::Texcoord;
  inDecl.usage = 5u;
  inDecl.usageIndex = 0u;
  inDecl.type = ValueType::f32Ty(4u);
  fsIr.inputs = {inDecl};
  OutputDecl outDecl{};
  outDecl.id = OutputId{0u};
  outDecl.semantic = OutputSemantic::Color;
  outDecl.type = ValueType::f32Ty(4u);
  fsIr.outputs = {outDecl};

  BasicBlock bb;
  bb.id = BlockId{0u};
  bb.label = "entry";
  auto add = [&](ValueType ty, InstPayload payload) -> ValueId {
    const u32 id = static_cast<u32>(fsIr.instructions.size());
    IrInstruction inst{};
    inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
    inst.type = ty;
    inst.payload = std::move(payload);
    fsIr.instructions.push_back(std::move(inst));
    bb.instIndices.push_back(id);
    return ValueId{id};
  };

  // attr = (angle=7.5f, zLow=0.00005f, zHigh=0.25f, unused)
  // .x = sin(rangeReduced(attr.x))  -> sin(7.5)
  // .y = cos(rangeReduced(attr.x))  -> cos(7.5)
  // .z = Cmp((-attr.y + 0.0001f).wwww, 100.0f, attr.y).w -> 100.0f (0.0001 >= 0.00005)
  // .w = Cmp((-attr.z + 0.0001f).wwww, 100.0f, attr.z).w -> 0.25f  (0.0001 < 0.25)
  const ValueId in0 = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId inv2Pi = add(ValueType::f32Ty(4u),
                             ConstFloat4{{0.159154937f, 0.159154937f, 0.159154937f, 0.159154937f}});
  const ValueId half4 = add(ValueType::f32Ty(4u), ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}});
  const ValueId twoPi =
      add(ValueType::f32Ty(4u), ConstFloat4{{6.28318548f, 6.28318548f, 6.28318548f, 6.28318548f}});
  const ValueId negPi = add(ValueType::f32Ty(4u),
                            ConstFloat4{{-3.14159274f, -3.14159274f, -3.14159274f, -3.14159274f}});
  const ValueId x4 = add(ValueType::f32Ty(4u), Swizzle{in0, {0u, 0u, 0u, 0u}, 4u});
  const ValueId t1 = add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, x4, inv2Pi, half4});
  const ValueId t2 = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Frc, t1});
  const ValueId t3 = add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, t2, twoPi, negPi});
  const ValueId ang = add(ValueType::f32Ty(1u), ExtractLane{t3, 0u});
  const ValueId sinV = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Sin, ang});
  const ValueId cosV = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Cos, ang});

  const ValueId eps = add(ValueType::f32Ty(4u), ConstFloat4{{1.0e-4f, 1.0e-4f, 1.0e-4f, 1.0e-4f}});
  const ValueId farC = add(ValueType::f32Ty(4u), ConstFloat4{{100.0f, 100.0f, 100.0f, 100.0f}});
  const ValueId y4 = add(ValueType::f32Ty(4u), Swizzle{in0, {1u, 1u, 1u, 1u}, 4u});
  const ValueId ny4 = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, y4});
  const ValueId dy4 = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, ny4, eps});
  const ValueId selY = add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Cmp, dy4, farC, y4});
  const ValueId resZ = add(ValueType::f32Ty(1u), ExtractLane{selY, 3u});

  const ValueId z4 = add(ValueType::f32Ty(4u), Swizzle{in0, {2u, 2u, 2u, 2u}, 4u});
  const ValueId nz4 = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, z4});
  const ValueId dz4 = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, nz4, eps});
  const ValueId selZ = add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Cmp, dz4, farC, z4});
  const ValueId resW = add(ValueType::f32Ty(1u), ExtractLane{selZ, 3u});

  const ValueId outVec = add(ValueType::f32Ty(4u), ConstructVec{{sinV, cosV, resZ, resW}, 4u});
  (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, outVec});
  bb.terminator = Return{};
  fsIr.blocks.push_back(std::move(bb));
  fsIr.structuredBody.push_back(BlockNode{BlockId{0u}});

  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x1022ull, vsWords),
                                                                 true, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);
  for (const auto& od : vsIr.outputs) {
    if (od.semantic == OutputSemantic::Texcoord) {
      fsIr.inputs[0].locationIndex = od.locationIndex;
      break;
    }
  }
  optimizeSsaIr(fsIr);
  check(verifyIr(fsIr).has_value(), "sincos/cmp GPU test IR invalid");

  const auto vsRes = emitSsaIrToMetallib(vsIr);
  const auto fsRes = emitSsaIrToMetallib(fsIr);
  check(vsRes.has_value(), "sincos/cmp VS AIR emit failed");
  check(fsRes.has_value(), "sincos/cmp FS AIR emit failed: " + (fsRes ? "" : fsRes.error()));
  check(fsRes->narrowedInstructionCount > 0u,
        "folded Cmp -> Select(Ge) must still narrow demanded lanes in Direct AIR");

  id<MTLLibrary> vsLib = loadMetallib(device, vsRes->metallibBytes, "sincos/cmp VS");
  id<MTLLibrary> fsLib = loadMetallib(device, fsRes->metallibBytes, "sincos/cmp FS");
  MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
  psoDesc.vertexFunction = [vsLib newFunctionWithName:@"vertexMain"];
  psoDesc.fragmentFunction = [fsLib newFunctionWithName:@"fragmentMain"];
  psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  vd.attributes[0].format = MTLVertexFormatFloat4;
  vd.attributes[0].offset = 0u;
  vd.attributes[0].bufferIndex = 1u;
  vd.attributes[1].format = MTLVertexFormatFloat4;
  vd.attributes[1].offset = 16u;
  vd.attributes[1].bufferIndex = 1u;
  vd.layouts[1].stride = 32u;
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  psoDesc.vertexDescriptor = vd;
  NSError* pErr = nil;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:psoDesc
                                                                          error:&pErr];
  check(pso != nil, "sincos/cmp PSO failed: " +
                        std::string(pErr ? [[pErr localizedDescription] UTF8String] : ""));

  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                         width:4
                                                        height:4
                                                     mipmapped:NO];
  rtDesc.usage = MTLTextureUsageRenderTarget;
  rtDesc.storageMode = MTLStorageModeShared;
  id<MTLTexture> rt = [device newTextureWithDescriptor:rtDesc];

  struct Vtx {
    float pos[4];
    float attr[4];
  };
  const Vtx verts[3] = {
      {{-1.0f, -1.0f, 0.0f, 1.0f}, {7.5f, 5.0e-5f, 0.25f, 0.0f}},
      {{3.0f, -1.0f, 0.0f, 1.0f}, {7.5f, 5.0e-5f, 0.25f, 0.0f}},
      {{-1.0f, 3.0f, 0.0f, 1.0f}, {7.5f, 5.0e-5f, 0.25f, 0.0f}},
  };
  id<MTLBuffer> vbuf = [device newBufferWithBytes:verts
                                           length:sizeof(verts)
                                          options:MTLResourceStorageModeShared];
  id<MTLCommandQueue> q = [device newCommandQueue];
  id<MTLCommandBuffer> cb = [q commandBuffer];
  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  rpd.colorAttachments[0].texture = rt;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:pso];
  [enc setVertexBuffer:vbuf offset:0 atIndex:1];
  [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  check(cb.status == MTLCommandBufferStatusCompleted, "sincos/cmp draw CB failed");

  std::array<float, 4> px{};
  [rt getBytes:px.data()
      bytesPerRow:4 * sizeof(float) * 4
       fromRegion:MTLRegionMake2D(2, 2, 1, 1)
      mipmapLevel:0];
  check(std::fabs(px[0] - std::sin(7.5f)) <= 1e-4f, "unwrapped sin(7.5) GPU parity mismatch");
  check(std::fabs(px[1] - std::cos(7.5f)) <= 1e-4f, "unwrapped cos(7.5) GPU parity mismatch");
  check(std::fabs(px[2] - 100.0f) <= 1e-5f, "folded Cmp true branch mismatch");
  check(std::fabs(px[3] - 0.25f) <= 1e-5f, "folded Cmp false branch mismatch");
}

void testPredicatedBoolAirCompileAndLoad(id<MTLDevice> device) {
  // Regression test for Audit 4 A4-P0-1 (`!p0` UnaryKind::Not on <4 x i1>),
  // A4-P0-2 (`(p0.x)` scalar-broadcast bool swizzle), and A4-P1-S3 (`SETP`
  // destination write mask). Compiles and loads on real Apple Metal compiler.
  constexpr u32 kPredicatedBit = 1u << 28u;
  constexpr u32 kSrcModNot = 13u << 24u;  // D3DSPSM_NOT
  std::vector<u32> fsWords;
  fsWords.push_back(0xffff0300u);  // ps_3_0
  // setp_gt p0.xy, v0, c0
  fsWords.push_back(makeInst(kD3DSIO_SETP, 3u, 1u));
  fsWords.push_back(makeDst(kD3DSPR_PREDICATE, 0u, 0x3u));
  fsWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 0u));
  // mov r0, c1
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 1u));
  // (p0.xxxx) mov r0, c2  (triggers narrowed 1-lane bool -> <4 x i1> swizzle splat)
  fsWords.push_back(makeInst(kD3DSIO_MOV, 3u) | kPredicatedBit);
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_PREDICATE, 0u, 0x00u));
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 2u));
  // (!p0.xyzw) mov r0, c3 (triggers UnaryKind::Not on <4 x i1>)
  fsWords.push_back(makeInst(kD3DSIO_MOV, 3u) | kPredicatedBit);
  fsWords.push_back(makeDst(kD3DSPR_TEMP, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_PREDICATE, 0u, 0xe4u) | kSrcModNot);
  fsWords.push_back(makeSrc(kD3DSPR_CONST, 3u));
  // mov oC0, r0
  fsWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  fsWords.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  fsWords.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  fsWords.push_back(makeInst(kD3DSIO_END, 0u));

  auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x1099ull, fsWords),
                                                                 false, DrawDesc{});
  IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
  optimizeSsaIr(fsIr);
  const auto fsAir = emitSsaIrToMetallib(fsIr);
  check(fsAir.has_value(), "predicated bool AIR emit failed: " + (fsAir ? "" : fsAir.error()));
  id<MTLLibrary> lib = loadMetallib(device, fsAir->metallibBytes, "predicated bool FS");
  id<MTLFunction> fn = [lib newFunctionWithName:@"fragmentMain"];
  check(fn != nil, "predicated bool AIR fragmentMain missing");
}

void testRoundElisionAndBoolMaskCache(id<MTLDevice> device) {
  auto countSubstr = [](std::string_view text, std::string_view needle) -> size_t {
    size_t count = 0u;
    size_t pos = 0u;
    while ((pos = text.find(needle, pos)) != std::string_view::npos) {
      ++count;
      pos += needle.size();
    }
    return count;
  };
  auto makeBasePs = []() -> IrModule {
    IrModule mod;
    mod.stage = D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    InputDecl in0{};
    in0.id = InputId{0u};
    in0.registerIndex = 0u;
    in0.locationIndex = 0u;
    in0.semantic = InputSemantic::Texcoord;
    in0.usage = 5u;
    in0.usageIndex = 0u;
    in0.type = ValueType::f32Ty(4u);
    mod.inputs = {in0};
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs.push_back(out0);
    return mod;
  };

  // 1) Same-block FloatToInt(Floor(x)) elides redundant `air.fast_round`.
  {
    IrModule mod = makeBasePs();
    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto add = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId v0 = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId x = add(ValueType::f32Ty(1u), ExtractLane{v0, 0u});
    const ValueId fl = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Floor, x});
    const ValueId fi = add(ValueType::i32Ty(1u), UnaryOp{UnaryKind::FloatToInt, fl});
    const ValueId fiRaw = add(ValueType::i32Ty(1u), UnaryOp{UnaryKind::FloatToInt, x});
    const ValueId sumI = add(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, fi, fiRaw});
    const ValueId asF = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::IntToFloat, sumI});
    const ValueId cZero = add(ValueType::f32Ty(1u), ConstFloat{0.0f});
    const ValueId outV = add(ValueType::f32Ty(4u), ConstructVec{{asF, cZero, cZero, cZero}, 4u});
    (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});

    const auto res = emitSsaIrToMetallibWithTrace(mod);
    check(res.has_value(), "FloatToInt(Floor(x)) AIR emit failed: " + (res ? "" : res.error()));
    const size_t roundCalls = countSubstr(res->trace.traceV1Text, "CALL air.fast_round");
    check(roundCalls == 1u,
          "expected exactly 1 air.fast_round (elided for Floor, kept for raw x), got " +
              std::to_string(roundCalls));
    id<MTLLibrary> lib = loadMetallib(device, res->emit.metallibBytes, "round elision FS");
    id<MTLFunction> fn = [lib newFunctionWithName:@"fragmentMain"];
    check(fn != nil, "round elision FS fragmentMain missing");
  }

  // 2) Repeated LoadConstBool in the same block caches the volatile mask load.
  {
    IrModule mod = makeBasePs();
    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto add = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId b0 = add(ValueType::boolTy(1u), LoadConstBool{0u});
    const ValueId b1 = add(ValueType::boolTy(1u), LoadConstBool{1u});
    const ValueId b2 = add(ValueType::boolTy(1u), LoadConstBool{2u});
    const ValueId c0 = add(ValueType::f32Ty(1u), ConstFloat{0.0f});
    const ValueId c1 = add(ValueType::f32Ty(1u), ConstFloat{1.0f});
    const ValueId s0 = add(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, b0, c1, c0});
    const ValueId s1 = add(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, b1, c1, c0});
    const ValueId s2 = add(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, b2, c1, c0});
    const ValueId outV = add(ValueType::f32Ty(4u), ConstructVec{{s0, s1, s2, c1}, 4u});
    (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});

    const auto res = emitSsaIrToMetallibWithTrace(mod);
    check(res.has_value(), "repeated LoadConstBool AIR emit failed: " + (res ? "" : res.error()));
    const size_t loads = countSubstr(res->trace.traceV1Text, "LOAD ");
    check(loads == 1u, "expected exactly 1 cached volatile LOAD for 3 LoadConstBool ops, got " +
                           std::to_string(loads));
    id<MTLLibrary> lib = loadMetallib(device, res->emit.metallibBytes, "bool mask cache FS");
    id<MTLFunction> fn = [lib newFunctionWithName:@"fragmentMain"];
    check(fn != nil, "bool mask cache FS fragmentMain missing");
  }
}

void testNarrowedPhiAndPowNegHalfGpuParity(id<MTLDevice> device) {
  auto countSubstr = [](std::string_view text, std::string_view needle) -> size_t {
    size_t count = 0u;
    size_t pos = 0u;
    while ((pos = text.find(needle, pos)) != std::string_view::npos) {
      ++count;
      pos += needle.size();
    }
    return count;
  };

  const std::vector<u32> vsWords = {
      0xfffe0300u,
      makeInst(kD3DSIO_DCL, 2u),
      0x80000000u,
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      0x80000005u,
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_END, 0u),
  };

  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x10aaull, vsWords),
                                                                 true, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);
  u32 texLoc = 0u;
  for (const auto& od : vsIr.outputs) {
    if (od.semantic == OutputSemantic::Texcoord) {
      texLoc = od.locationIndex;
      break;
    }
  }

  // Build PS with:
  // - 1-lane narrowed Phi (only .x demanded) and 2-lane narrowed Phi (only .xz demanded)
  // - Pow(x, -0.5) and Pow(x, -1.5) (must emit air.fast_rsqrt, zero log2/exp2)
  IrModule fsIr;
  fsIr.stage = D3DShaderStage::Pixel;
  fsIr.major = 3u;
  fsIr.minor = 0u;
  InputDecl in0{};
  in0.id = InputId{0u};
  in0.registerIndex = 0u;
  in0.locationIndex = texLoc;
  in0.semantic = InputSemantic::Texcoord;
  in0.usage = 5u;
  in0.usageIndex = 0u;
  in0.type = ValueType::f32Ty(4u);
  fsIr.inputs = {in0};
  OutputDecl out0{};
  out0.id = OutputId{0u};
  out0.semantic = OutputSemantic::Color;
  out0.type = ValueType::f32Ty(4u);
  fsIr.outputs = {out0};

  BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
  BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
  BasicBlock b2{BlockId{2u}, "else", {}, Return{}};
  BasicBlock b3{BlockId{3u}, "merge", {}, Return{}};
  auto add = [&](BasicBlock& bb, ValueType ty, InstPayload p) -> ValueId {
    const u32 id = static_cast<u32>(fsIr.instructions.size());
    fsIr.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                              PrecisionHint::Full, false, std::move(p)});
    bb.instIndices.push_back(id);
    return ValueId{id};
  };
  const ValueId v0 = add(b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId vx = add(b0, ValueType::f32Ty(1u), ExtractLane{v0, 0u});
  const ValueId zero1 = add(b0, ValueType::f32Ty(1u), ConstFloat{0.0f});
  const ValueId cond = add(b0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, vx, zero1});
  b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};

  const ValueId tA = add(b1, ValueType::f32Ty(4u), ConstFloat4{{4.0f, 99.0f, 16.0f, 88.0f}});
  const ValueId tB = add(b1, ValueType::f32Ty(4u), ConstFloat4{{1.0f, 77.0f, 4.0f, 66.0f}});
  const ValueId tSum = add(b1, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, tA, tB});
  b1.terminator = Branch{BlockId{3u}};

  const ValueId eA = add(b2, ValueType::f32Ty(4u), ConstFloat4{{9.0f, 55.0f, 25.0f, 44.0f}});
  const ValueId eB = add(b2, ValueType::f32Ty(4u), ConstFloat4{{0.0f, 33.0f, 0.0f, 22.0f}});
  const ValueId eSum = add(b2, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, eA, eB});
  b2.terminator = Branch{BlockId{3u}};

  const ValueId phi1 = add(b3, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, tA}, {BlockId{2u}, eA}}});
  const ValueId phi2 =
      add(b3, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, tSum}, {BlockId{2u}, eSum}}});
  const ValueId p1x = add(b3, ValueType::f32Ty(1u), ExtractLane{phi1, 0u});
  const ValueId p2x = add(b3, ValueType::f32Ty(1u), ExtractLane{phi2, 0u});
  const ValueId p2z = add(b3, ValueType::f32Ty(1u), ExtractLane{phi2, 2u});
  const ValueId expNH = add(b3, ValueType::f32Ty(1u), ConstFloat{-0.5f});
  const ValueId expNTH = add(b3, ValueType::f32Ty(1u), ConstFloat{-1.5f});
  const ValueId powNH = add(b3, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Pow, p1x, expNH});
  const ValueId powNTH = add(b3, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Pow, p1x, expNTH});
  const ValueId outV = add(b3, ValueType::f32Ty(4u), ConstructVec{{powNH, powNTH, p2x, p2z}, 4u});
  (void)add(b3, ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
  b3.terminator = Return{};
  fsIr.blocks = {std::move(b0), std::move(b1), std::move(b2), std::move(b3)};
  fsIr.structuredBody = {
      IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {BlockNode{BlockId{2u}}}, BlockId{3u}},
      BlockNode{BlockId{3u}},
  };

  check(verifyIr(fsIr).has_value(), "narrowed Phi + Pow(-0.5/-1.5) IR invalid");
  const auto vsAir = emitSsaIrToMetallib(vsIr);
  const auto fsRes = emitSsaIrToMetallibWithTrace(fsIr);
  check(vsAir.has_value(), "narrowed Phi VS AIR emit failed");
  check(fsRes.has_value(), "narrowed Phi FS AIR emit failed: " + (fsRes ? "" : fsRes.error()));
  check(fsRes->emit.narrowedInstructionCount >= 4u,
        "expected narrowed Phi + incoming ops (>= 4), got " +
            std::to_string(fsRes->emit.narrowedInstructionCount));
  check(countSubstr(fsRes->trace.traceV1Text, "CALL air.fast_rsqrt") == 2u,
        "Pow(-0.5) and Pow(-1.5) must emit exactly 2 air.fast_rsqrt calls");
  check(countSubstr(fsRes->trace.traceV1Text, "CALL air.fast_log2") == 0u &&
            countSubstr(fsRes->trace.traceV1Text, "CALL air.fast_exp2") == 0u,
        "Pow(-0.5) and Pow(-1.5) must emit zero log2/exp2 calls");

  id<MTLLibrary> vsLib = loadMetallib(device, vsAir->metallibBytes, "phi/pow VS");
  id<MTLLibrary> fsLib = loadMetallib(device, fsRes->emit.metallibBytes, "phi/pow FS");
  MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
  psoDesc.vertexFunction = [vsLib newFunctionWithName:@"vertexMain"];
  psoDesc.fragmentFunction = [fsLib newFunctionWithName:@"fragmentMain"];
  psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  vd.attributes[0].format = MTLVertexFormatFloat4;
  vd.attributes[0].offset = 0u;
  vd.attributes[0].bufferIndex = 1u;
  vd.attributes[1].format = MTLVertexFormatFloat4;
  vd.attributes[1].offset = 16u;
  vd.attributes[1].bufferIndex = 1u;
  vd.layouts[1].stride = 32u;
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  psoDesc.vertexDescriptor = vd;
  NSError* pErr = nil;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:psoDesc
                                                                          error:&pErr];
  check(pso != nil,
        "phi/pow PSO failed: " + std::string(pErr ? [[pErr localizedDescription] UTF8String] : ""));

  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                         width:4
                                                        height:4
                                                     mipmapped:NO];
  rtDesc.usage = MTLTextureUsageRenderTarget;
  rtDesc.storageMode = MTLStorageModeShared;
  id<MTLTexture> rt = [device newTextureWithDescriptor:rtDesc];

  struct Vtx {
    float pos[4];
    float attr[4];
  };
  auto runDraw = [&](float flag) -> std::array<float, 4> {
    const Vtx verts[3] = {
        {{-1.0f, -1.0f, 0.0f, 1.0f}, {flag, 0.0f, 0.0f, 0.0f}},
        {{3.0f, -1.0f, 0.0f, 1.0f}, {flag, 0.0f, 0.0f, 0.0f}},
        {{-1.0f, 3.0f, 0.0f, 1.0f}, {flag, 0.0f, 0.0f, 0.0f}},
    };
    id<MTLBuffer> vbuf = [device newBufferWithBytes:verts
                                             length:sizeof(verts)
                                            options:MTLResourceStorageModeShared];
    id<MTLCommandQueue> q = [device newCommandQueue];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vbuf offset:0 atIndex:1];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "phi/pow draw CB failed");
    std::array<float, 4> px{};
    [rt getBytes:px.data()
        bytesPerRow:4 * sizeof(float) * 4
         fromRegion:MTLRegionMake2D(2, 2, 1, 1)
        mipmapLevel:0];
    return px;
  };

  // Then branch: p1x = 4 -> 4^-0.5 = 0.5, 4^-1.5 = 0.125, p2x = 5, p2z = 20
  const auto pxT = runDraw(1.0f);
  check(std::fabs(pxT[0] - 0.5f) <= 1e-4f,
        "Pow(4, -0.5) GPU parity mismatch: got " + std::to_string(pxT[0]) + "," +
            std::to_string(pxT[1]) + "," + std::to_string(pxT[2]) + "," + std::to_string(pxT[3]));
  check(std::fabs(pxT[1] - 0.125f) <= 1e-4f, "Pow(4, -1.5) GPU parity mismatch");
  check(std::fabs(pxT[2] - 5.0f) <= 1e-5f, "narrowed 2-lane Phi then .x mismatch");
  check(std::fabs(pxT[3] - 20.0f) <= 1e-5f, "narrowed 2-lane Phi then .z mismatch");

  // Else branch: p1x = 9 -> 9^-0.5 = 1/3, 9^-1.5 = 1/27, p2x = 9, p2z = 25
  const auto pxE = runDraw(-1.0f);
  check(std::fabs(pxE[0] - (1.0f / 3.0f)) <= 1e-4f, "Pow(9, -0.5) GPU parity mismatch");
  check(std::fabs(pxE[1] - (1.0f / 27.0f)) <= 1e-4f, "Pow(9, -1.5) GPU parity mismatch");
  check(std::fabs(pxE[2] - 9.0f) <= 1e-5f, "narrowed 2-lane Phi else .x mismatch");
  check(std::fabs(pxE[3] - 25.0f) <= 1e-5f, "narrowed 2-lane Phi else .z mismatch");
}

void testTier1AndTier2RsqGpuParity(id<MTLDevice> device) {
  auto countSubstr = [](std::string_view text, std::string_view needle) -> size_t {
    size_t count = 0u;
    size_t pos = 0u;
    while ((pos = text.find(needle, pos)) != std::string_view::npos) {
      ++count;
      pos += needle.size();
    }
    return count;
  };

  const std::vector<u32> vsWords = {
      0xfffe0300u,
      makeInst(kD3DSIO_DCL, 2u),
      0x80000000u,
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      0x80000005u,
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_END, 0u),
  };
  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x10bbull, vsWords),
                                                                 true, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);
  u32 texLoc = 0u;
  for (const auto& od : vsIr.outputs) {
    if (od.semantic == OutputSemantic::Texcoord) {
      texLoc = od.locationIndex;
      break;
    }
  }

  // PS computes:
  //   oC0.x = rsq(abs(v0.x))                      (Tier-2: fmin(rsqrt, FLT_MAX))
  //   oC0.y = rsq(dp3(v0.xyz, v0.xyz))            (Tier-2: fmin(rsqrt, FLT_MAX))
  //   oC0.z = rsq(dp3(float3(v0.x, v0.y, -1), ..))(Tier-1: 1-op air.fast_rsqrt)
  //   oC0.w = 1.0f
  IrModule fsIr;
  fsIr.stage = D3DShaderStage::Pixel;
  fsIr.major = 3u;
  fsIr.minor = 0u;
  InputDecl in0{};
  in0.id = InputId{0u};
  in0.registerIndex = 0u;
  in0.locationIndex = texLoc;
  in0.semantic = InputSemantic::Texcoord;
  in0.usage = 5u;
  in0.usageIndex = 0u;
  in0.type = ValueType::f32Ty(4u);
  fsIr.inputs = {in0};
  OutputDecl out0{};
  out0.id = OutputId{0u};
  out0.semantic = OutputSemantic::Color;
  out0.type = ValueType::f32Ty(4u);
  fsIr.outputs = {out0};
  BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
  auto add = [&](ValueType ty, InstPayload p) -> ValueId {
    const u32 id = static_cast<u32>(fsIr.instructions.size());
    fsIr.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                              PrecisionHint::Full, false, std::move(p)});
    b0.instIndices.push_back(id);
    return ValueId{id};
  };
  const ValueId v0 = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId v0x = add(ValueType::f32Ty(1u), ExtractLane{v0, 0u});
  const ValueId v0y = add(ValueType::f32Ty(1u), ExtractLane{v0, 1u});
  const ValueId absX = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, v0x});
  const ValueId rsqAbs = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, absX});
  const ValueId dpDyn = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, v0, v0});
  const ValueId rsqDyn = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dpDyn});
  const ValueId negOne = add(ValueType::f32Ty(1u), ConstFloat{-1.0f});
  const ValueId dir = add(ValueType::f32Ty(3u), ConstructVec{{v0x, v0y, negOne}, 3u});
  const ValueId dpConst = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, dir, dir});
  const ValueId rsqConst = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dpConst});
  const ValueId one = add(ValueType::f32Ty(1u), ConstFloat{1.0f});
  const ValueId outV = add(ValueType::f32Ty(4u), ConstructVec{{rsqAbs, rsqDyn, rsqConst, one}, 4u});
  (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
  b0.terminator = Return{};
  fsIr.blocks = {std::move(b0)};
  fsIr.structuredBody = {BlockNode{BlockId{0u}}};

  check(verifyIr(fsIr).has_value(), "Tier-1/Tier-2 rsq GPU parity IR invalid");
  const auto vsAir = emitSsaIrToMetallib(vsIr);
  const auto fsRes = emitSsaIrToMetallibWithTrace(fsIr);
  check(vsAir.has_value() && fsRes.has_value(), "Tier-1/Tier-2 rsq AIR emit failed");
  check(countSubstr(fsRes->trace.traceV1Text, "CALL air.fast_rsqrt") == 3u &&
            countSubstr(fsRes->trace.traceV1Text, "CALL air.fast_fmin") == 2u &&
            countSubstr(fsRes->trace.traceV1Text, "VSEL ") == 0u,
        "expected 3 air.fast_rsqrt, 2 air.fast_fmin, 0 VSEL for hybrid Tier-1/Tier-2 rsq");

  id<MTLLibrary> vsLib = loadMetallib(device, vsAir->metallibBytes, "rsq-opt VS");
  id<MTLLibrary> fsLib = loadMetallib(device, fsRes->emit.metallibBytes, "rsq-opt FS");
  MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
  psoDesc.vertexFunction = [vsLib newFunctionWithName:@"vertexMain"];
  psoDesc.fragmentFunction = [fsLib newFunctionWithName:@"fragmentMain"];
  psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  vd.attributes[0].format = MTLVertexFormatFloat4;
  vd.attributes[0].offset = 0u;
  vd.attributes[0].bufferIndex = 1u;
  vd.attributes[1].format = MTLVertexFormatFloat4;
  vd.attributes[1].offset = 16u;
  vd.attributes[1].bufferIndex = 1u;
  vd.layouts[1].stride = 32u;
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  psoDesc.vertexDescriptor = vd;
  NSError* pErr = nil;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:psoDesc
                                                                          error:&pErr];
  check(pso != nil, "rsq-opt PSO failed");

  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                         width:4
                                                        height:4
                                                     mipmapped:NO];
  rtDesc.usage = MTLTextureUsageRenderTarget;
  rtDesc.storageMode = MTLStorageModeShared;
  id<MTLTexture> rt = [device newTextureWithDescriptor:rtDesc];

  struct Vtx {
    float pos[4];
    float attr[4];
  };
  auto runDraw = [&](float x, float y, float z) -> std::array<float, 4> {
    const Vtx verts[3] = {
        {{-1.0f, -1.0f, 0.0f, 1.0f}, {x, y, z, 0.0f}},
        {{3.0f, -1.0f, 0.0f, 1.0f}, {x, y, z, 0.0f}},
        {{-1.0f, 3.0f, 0.0f, 1.0f}, {x, y, z, 0.0f}},
    };
    id<MTLBuffer> vbuf = [device newBufferWithBytes:verts
                                             length:sizeof(verts)
                                            options:MTLResourceStorageModeShared];
    id<MTLCommandQueue> q = [device newCommandQueue];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vbuf offset:0 atIndex:1];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "rsq-opt draw CB failed");
    std::array<float, 4> px{};
    [rt getBytes:px.data()
        bytesPerRow:4 * sizeof(float) * 4
         fromRegion:MTLRegionMake2D(2, 2, 1, 1)
        mipmapLevel:0];
    return px;
  };

  constexpr float kFltMax = 3.402823466e+38f;
  const float kInf = std::numeric_limits<float>::infinity();
  auto rsqStrictRef = [&](float x) -> float {
    if (!(x > 0.0f)) return kFltMax;
    const float r = 1.0f / std::sqrt(x);
    if (r > kFltMax) return kFltMax;
    if (r < 0.0f) return 0.0f;
    return r;
  };

  // Sweep scalar Tier-2 rsq(abs(x)) across normal, zero, and +inf edge values.
  const std::array<float, 6> vals = {0.0f, std::numeric_limits<float>::min(), 1e-6f, 1.0f, 1e38f,
                                     kInf};
  for (float x : vals) {
    const auto px = runDraw(x, 0.0f, 0.0f);
    const float exp = rsqStrictRef(x);
    const bool ok =
        (exp == kFltMax)
            ? (px[0] == kFltMax)
            : (exp == 0.0f
                   // Apple AGX fast_rsqrt(+inf) returns 2^-64 (0x1f800000), identical to the
                   // guarded rsq path since +inf > 0.0f invokes the same intrinsic.
                   ? (std::isfinite(px[0]) && px[0] >= 0.0f && px[0] < 1e-18f)
                   : (std::isfinite(px[0]) &&
                      std::fabs(px[0] - exp) <= std::max(1e-5f, exp * 1e-3f)));
    check(ok, "Tier-2 fmin(rsqrt(abs(x)), FLT_MAX) mismatch for x=" + std::to_string(x) +
                  " got=" + std::to_string(px[0]) +
                  " got_bits=" + std::to_string(std::bit_cast<u32>(px[0])) +
                  " exp=" + std::to_string(exp));
  }
  // Subnormal 1e-42f under Apple GPU fast-math FTZ/DAZ flushes to 0.0f -> clamped FLT_MAX.
  {
    const auto px = runDraw(1e-42f, 0.0f, 0.0f);
    check(std::isfinite(px[0]) && px[0] == kFltMax,
          "Tier-2 fmin(rsqrt(abs(1e-42f)), FLT_MAX) must clamp FTZ subnormal to FLT_MAX, got=" +
              std::to_string(px[0]));
  }
  // Check dp3((0,0,0), (0,0,0)) -> FLT_MAX and dp3((0,0,-1), (0,0,-1)) -> 1.0f.
  {
    const auto px = runDraw(0.0f, 0.0f, 0.0f);
    check(px[1] == kFltMax, "dp3(0,0) Tier-2 rsq must clamp to FLT_MAX");
    check(std::fabs(px[2] - 1.0f) <= 1e-4f, "dp3((0,0,-1)) Tier-1 rsq must be 1.0f");
  }
  // Check dp3((3,4,0), (3,4,0)) -> 0.2f.
  {
    const auto px = runDraw(3.0f, 4.0f, 0.0f);
    check(std::fabs(px[1] - 0.2f) <= 1e-4f, "dp3((3,4,0)) Tier-2 rsq must be 0.2f");
    check(std::fabs(px[2] - (1.0f / std::sqrt(26.0f))) <= 1e-4f,
          "dp3((3,4,-1)) Tier-1 rsq must be 1/sqrt(26)");
  }
}

void testGuardedArcpRcpGpuParity(id<MTLDevice> device) {
  const std::vector<u32> vsWords = {
      makeVersionToken(true, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_END, 0u),
  };
  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x10bcull, vsWords),
                                                                 true, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);
  u32 texLoc = 0u;
  for (const auto& od : vsIr.outputs) {
    if (od.semantic == OutputSemantic::Texcoord) {
      texLoc = od.locationIndex;
      break;
    }
  }

  IrModule fsIr;
  fsIr.stage = D3DShaderStage::Pixel;
  fsIr.major = 3u;
  fsIr.minor = 0u;
  InputDecl in0{};
  in0.id = InputId{0u};
  in0.registerIndex = 0u;
  in0.locationIndex = texLoc;
  in0.semantic = InputSemantic::Texcoord;
  in0.usage = 5u;
  in0.usageIndex = 0u;
  in0.type = ValueType::f32Ty(4u);
  fsIr.inputs = {in0};
  OutputDecl out0{};
  out0.id = OutputId{0u};
  out0.semantic = OutputSemantic::Color;
  out0.type = ValueType::f32Ty(4u);
  fsIr.outputs = {out0};
  BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
  auto add = [&](ValueType ty, InstPayload p) -> ValueId {
    const u32 id = static_cast<u32>(fsIr.instructions.size());
    fsIr.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                              PrecisionHint::Full, false, std::move(p)});
    b0.instIndices.push_back(id);
    return ValueId{id};
  };
  const ValueId v0 = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId vx = add(ValueType::f32Ty(1u), ExtractLane{v0, 0u});
  const ValueId rx = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, vx});
  const ValueId one = add(ValueType::f32Ty(1u), ConstFloat{1.0f});
  const ValueId outV = add(ValueType::f32Ty(4u), ConstructVec{{rx, rx, rx, one}, 4u});
  (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
  b0.terminator = Return{};
  fsIr.blocks = {std::move(b0)};
  fsIr.structuredBody = {BlockNode{BlockId{0u}}};

  check(verifyIr(fsIr).has_value(), "guarded arcp rcp IR invalid");
  const auto vsAir = emitSsaIrToMetallib(vsIr);
  const auto fsRes = emitSsaIrToMetallibWithTrace(fsIr);
  check(vsAir.has_value() && fsRes.has_value(), "guarded arcp rcp AIR emit failed");
  check(fsRes->trace.traceV1Text.find("BINOP 4 ") != std::string::npos &&
            fsRes->trace.traceV1Text.find(" 16\n") != std::string::npos &&
            fsRes->trace.traceV1Text.find(" 31\n") == std::string::npos,
        "expected guarded rcp to emit fdiv with arcp-only flag 16 (no nnan/ninf 31)");

  id<MTLLibrary> vsLib = loadMetallib(device, vsAir->metallibBytes, "arcp-rcp VS");
  id<MTLLibrary> fsLib = loadMetallib(device, fsRes->emit.metallibBytes, "arcp-rcp FS");
  MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
  psoDesc.vertexFunction = [vsLib newFunctionWithName:@"vertexMain"];
  psoDesc.fragmentFunction = [fsLib newFunctionWithName:@"fragmentMain"];
  psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  vd.attributes[0].format = MTLVertexFormatFloat4;
  vd.attributes[0].offset = 0u;
  vd.attributes[0].bufferIndex = 1u;
  vd.attributes[1].format = MTLVertexFormatFloat4;
  vd.attributes[1].offset = 16u;
  vd.attributes[1].bufferIndex = 1u;
  vd.layouts[1].stride = 32u;
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  psoDesc.vertexDescriptor = vd;
  NSError* pErr = nil;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:psoDesc
                                                                          error:&pErr];
  check(pso != nil, "arcp-rcp PSO failed");
  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                         width:4
                                                        height:4
                                                     mipmapped:NO];
  rtDesc.usage = MTLTextureUsageRenderTarget;
  rtDesc.storageMode = MTLStorageModeShared;
  id<MTLTexture> rt = [device newTextureWithDescriptor:rtDesc];

  struct Vtx {
    float pos[4];
    float attr[4];
  };
  auto runDraw = [&](float x) -> float {
    const Vtx verts[3] = {
        {{-1.0f, -1.0f, 0.0f, 1.0f}, {x, 0.0f, 0.0f, 0.0f}},
        {{3.0f, -1.0f, 0.0f, 1.0f}, {x, 0.0f, 0.0f, 0.0f}},
        {{-1.0f, 3.0f, 0.0f, 1.0f}, {x, 0.0f, 0.0f, 0.0f}},
    };
    id<MTLBuffer> vbuf = [device newBufferWithBytes:verts
                                             length:sizeof(verts)
                                            options:MTLResourceStorageModeShared];
    id<MTLCommandQueue> q = [device newCommandQueue];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vbuf offset:0 atIndex:1];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "arcp-rcp draw CB failed");
    std::array<float, 4> px{};
    [rt getBytes:px.data()
        bytesPerRow:4 * sizeof(float) * 4
         fromRegion:MTLRegionMake2D(2, 2, 1, 1)
        mipmapLevel:0];
    return px[0];
  };

  constexpr float kFltMax = 3.402823466e+38f;
  const std::array<float, 8> xs = {0.0f, -0.0f, 1e-40f, -1e-40f, 2.0f, -4.0f, 1e-20f, 1e20f};
  for (float x : xs) {
    const float got = runDraw(x);
    check(std::isfinite(got), "guarded arcp rcp returned non-finite for x=" + std::to_string(x));
    if (x == 0.0f) {
      check(got == kFltMax, "guarded arcp rcp(±0.0) must be +FLT_MAX, got=" + std::to_string(got));
    } else if (std::fabs(x) == 1e-40f) {
      check(std::fabs(got) == kFltMax,
            "guarded arcp rcp(±1e-40) must clamp to ±FLT_MAX, got=" + std::to_string(got));
    } else {
      const float exp = 1.0f / x;
      check(std::fabs(got - exp) <= std::max(1e-5f, std::fabs(exp) * 1e-3f),
            "guarded arcp rcp mismatch for x=" + std::to_string(x) + " got=" + std::to_string(got) +
                " exp=" + std::to_string(exp));
    }
  }
}

void testFxcTruncMovaDirectFpToSiGpuParity(id<MTLDevice> device) {
  const std::vector<u32> vsWords = {
      makeVersionToken(true, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_END, 0u),
  };
  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x10bdull, vsWords),
                                                                 true, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);
  u32 texLoc = 0u;
  for (const auto& od : vsIr.outputs) {
    if (od.semantic == OutputSemantic::Texcoord) {
      texLoc = od.locationIndex;
      break;
    }
  }

  IrModule fsIr;
  fsIr.stage = D3DShaderStage::Pixel;
  fsIr.major = 3u;
  fsIr.minor = 0u;
  InputDecl in0{};
  in0.id = InputId{0u};
  in0.registerIndex = 0u;
  in0.locationIndex = texLoc;
  in0.semantic = InputSemantic::Texcoord;
  in0.usage = 5u;
  in0.usageIndex = 0u;
  in0.type = ValueType::f32Ty(4u);
  fsIr.inputs = {in0};
  OutputDecl out0{};
  out0.id = OutputId{0u};
  out0.semantic = OutputSemantic::Color;
  out0.type = ValueType::f32Ty(4u);
  fsIr.outputs = {out0};
  BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
  auto add = [&](ValueType ty, InstPayload p) -> ValueId {
    const u32 id = static_cast<u32>(fsIr.instructions.size());
    fsIr.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                              PrecisionHint::Full, false, std::move(p)});
    b0.instIndices.push_back(id);
    return ValueId{id};
  };
  const ValueId v0 = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  // Path A: 4-lane vector FXC trunc(v0) -> Round -> ExtractLane 0 -> FloatToInt
  const ValueId vFrc = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Frc, v0});
  const ValueId vNegFrc = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, vFrc});
  const ValueId vFlr = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, v0, vNegFrc});
  const ValueId vNz = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Slt, vNegFrc, vFrc});
  const ValueId vNegX = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, v0});
  const ValueId vLt0 = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Slt, v0, vNegX});
  const ValueId vTr = add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, vLt0, vNz, vFlr});
  const ValueId vRnd = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Round, vTr});
  const ValueId vS0 = add(ValueType::f32Ty(1u), ExtractLane{vRnd, 0u});
  const ValueId iA = add(ValueType::i32Ty(1u), UnaryOp{UnaryKind::FloatToInt, vS0});
  const ValueId fA = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::IntToFloat, iA});

  // Path B: Cross-lane swizzled FXC trunc(v0.y) matching vs_1mova.metal (commuted Add/Mad)
  const ValueId xVec = add(ValueType::f32Ty(4u), Swizzle{v0, {1u, 1u, 1u, 1u}, 4u});
  const ValueId sFrc = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Frc, xVec});
  const ValueId sFrcY = add(ValueType::f32Ty(4u), Swizzle{sFrc, {1u, 1u, 1u, 1u}, 4u});
  const ValueId sNegFrcY = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Neg,
                                                             add(ValueType::f32Ty(1u), ExtractLane{sFrc, 1u})});
  const ValueId sNegFrcVec =
      add(ValueType::f32Ty(4u), ConstructVec{{sNegFrcY, sNegFrcY, sNegFrcY, sNegFrcY}, 4u});
  const ValueId sFlr = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, sNegFrcVec, xVec});
  const ValueId sNz = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Slt, sNegFrcVec, sFrcY});
  const ValueId sNegX = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, xVec});
  const ValueId sLt0 = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Slt, xVec, sNegX});
  const ValueId sLt0X = add(ValueType::f32Ty(4u), Swizzle{sLt0, {0u, 0u, 0u, 0u}, 4u});
  const ValueId sNzY = add(ValueType::f32Ty(4u), Swizzle{sNz, {1u, 1u, 1u, 1u}, 4u});
  const ValueId sFlrZ = add(ValueType::f32Ty(4u), Swizzle{sFlr, {2u, 2u, 2u, 2u}, 4u});
  const ValueId sTr = add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, sNzY, sLt0X, sFlrZ});
  const ValueId sRnd = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Round, sTr});
  const ValueId sS0 = add(ValueType::f32Ty(1u), ExtractLane{sRnd, 0u});
  const ValueId iB = add(ValueType::i32Ty(1u), UnaryOp{UnaryKind::FloatToInt, sS0});
  const ValueId fB = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::IntToFloat, iB});

  const ValueId one = add(ValueType::f32Ty(1u), ConstFloat{1.0f});
  const ValueId outV = add(ValueType::f32Ty(4u), ConstructVec{{fA, fB, one, one}, 4u});
  (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
  b0.terminator = Return{};
  fsIr.blocks = {std::move(b0)};
  fsIr.structuredBody = {BlockNode{BlockId{0u}}};

  check(verifyIr(fsIr).has_value(), "FXC trunc MOVA IR invalid");
  const auto vsAir = emitSsaIrToMetallib(vsIr);
  const auto fsRes = emitSsaIrToMetallibWithTrace(fsIr);
  check(vsAir.has_value() && fsRes.has_value(), "FXC trunc MOVA AIR emit failed");

  // Neither `<resId> CAST <srcId> 4 ` (kCastFpToSi) may take the result of `CALL air.fast_round`.
  std::set<std::string> roundIds;
  std::istringstream iss(fsRes->trace.traceV1Text);
  std::string line;
  u32 fpToSiCount = 0u;
  while (std::getline(iss, line)) {
    std::istringstream ls(line);
    std::string resId, op;
    if (!(ls >> resId >> op)) continue;
    if (op == "CALL") {
      std::string callee;
      if ((ls >> callee) && callee.find("air.fast_round") != std::string::npos) {
        roundIds.insert(resId);
      }
    } else if (op == "CAST") {
      std::string srcId, castCode;
      if ((ls >> srcId >> castCode) && castCode == "4") {
        ++fpToSiCount;
        check(!roundIds.contains(srcId),
              "expected FXC trunc MOVA kCastFpToSi to bypass air.fast_round, line=" + line);
      }
    }
  }
  check(fpToSiCount == 2u,
        "expected 2 direct kCastFpToSi ops in FXC trunc MOVA test, got " +
            std::to_string(fpToSiCount));

  id<MTLLibrary> vsLib = loadMetallib(device, vsAir->metallibBytes, "fxc-trunc VS");
  id<MTLLibrary> fsLib = loadMetallib(device, fsRes->emit.metallibBytes, "fxc-trunc FS");
  MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
  psoDesc.vertexFunction = [vsLib newFunctionWithName:@"vertexMain"];
  psoDesc.fragmentFunction = [fsLib newFunctionWithName:@"fragmentMain"];
  psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  vd.attributes[0].format = MTLVertexFormatFloat4;
  vd.attributes[0].offset = 0u;
  vd.attributes[0].bufferIndex = 1u;
  vd.attributes[1].format = MTLVertexFormatFloat4;
  vd.attributes[1].offset = 16u;
  vd.attributes[1].bufferIndex = 1u;
  vd.layouts[1].stride = 32u;
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  psoDesc.vertexDescriptor = vd;
  NSError* pErr = nil;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:psoDesc
                                                                          error:&pErr];
  check(pso != nil, "fxc-trunc PSO failed");
  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                         width:4
                                                        height:4
                                                     mipmapped:NO];
  rtDesc.usage = MTLTextureUsageRenderTarget;
  rtDesc.storageMode = MTLStorageModeShared;
  id<MTLTexture> rt = [device newTextureWithDescriptor:rtDesc];

  struct Vtx {
    float pos[4];
    float attr[4];
  };
  auto runDraw = [&](float x) -> std::array<float, 4> {
    const Vtx verts[3] = {
        {{-1.0f, -1.0f, 0.0f, 1.0f}, {x, x, x, x}},
        {{3.0f, -1.0f, 0.0f, 1.0f}, {x, x, x, x}},
        {{-1.0f, 3.0f, 0.0f, 1.0f}, {x, x, x, x}},
    };
    id<MTLBuffer> vbuf = [device newBufferWithBytes:verts
                                             length:sizeof(verts)
                                            options:MTLResourceStorageModeShared];
    id<MTLCommandQueue> q = [device newCommandQueue];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vbuf offset:0 atIndex:1];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    check(cb.status == MTLCommandBufferStatusCompleted, "fxc-trunc draw CB failed");
    std::array<float, 4> px{};
    [rt getBytes:px.data()
        bytesPerRow:4 * sizeof(float) * 4
         fromRegion:MTLRegionMake2D(2, 2, 1, 1)
        mipmapLevel:0];
    return px;
  };

  const std::array<float, 9> xs = {-3.7f, -3.5f, -3.0f, -0.5f, -0.1f, 0.0f, 0.4f, 0.5f, 3.7f};
  for (float x : xs) {
    const auto px = runDraw(x);
    const float exp = static_cast<float>(static_cast<int>(x));
    check(px[0] == exp && px[1] == exp,
          "FXC trunc MOVA mismatch for x=" + std::to_string(x) + " got=(" +
              std::to_string(px[0]) + "," + std::to_string(px[1]) + ") exp=" +
              std::to_string(exp));
  }
}

void testFailClosedOnUnsupported() {
  IrModule invalid;
  const auto res = emitSsaIrToMetallib(invalid);
  check(!res.has_value() && !res.error().empty(),
        "invalid IrModule must fail closed with non-empty error");
}

}  // namespace

int main() {
  @autoreleasepool {
    try {
      testSha256NistVectors();
      testFailClosedOnUnsupported();

      id<MTLDevice> device = MTLCreateSystemDefaultDevice();
      if (!device) {
        std::cout << "dxmt9-shader-air-smoke-spec: SKIP (no Metal device)\n";
        return 77;
      }
      testMinimalPassthroughAndSolid(device);
      testAluConstBranchDiscard(device);
      testDemandedLaneNarrowingGpuParity(device);
      testRcpSqrtFastPathGpuParity(device);
      testSincosAndCmpFoldGpuParity(device);
      testPredicatedBoolAirCompileAndLoad(device);
      testRoundElisionAndBoolMaskCache(device);
      testNarrowedPhiAndPowNegHalfGpuParity(device);
      testTier1AndTier2RsqGpuParity(device);
      testGuardedArcpRcpGpuParity(device);
      testFxcTruncMovaDirectFpToSiGpuParity(device);
      std::cout << "dxmt9-shader-air-smoke-spec: PASS\n";
      return 0;
    } catch (const std::exception& e) {
      std::cerr << "dxmt9-shader-air-smoke-spec FAIL: " << e.what() << "\n";
      return 1;
    }
  }
}
