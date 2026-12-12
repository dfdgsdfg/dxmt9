#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/core.hpp"
#include "../../../src/dxmt9/shader/dxmt9_air_bitcode_writer.hpp"
#include "../../../src/dxmt9/shader/dxmt9_d3d9_bytecode.hpp"
#include "../../../src/dxmt9/shader/dxmt9_draw_shader.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_air_emitter.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_ssa_ir.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_translator.hpp"

#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <span>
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
  ShaderRef ref{};
  ref.kind = ShaderRef::Kind::Bytecode;
  ref.hash = hash;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  ref.bytecode.bytes.assign(first, last);
  ref.bytecode.hash = hash;
  return ref;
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
      std::cout << "dxmt9-shader-air-smoke-spec: PASS\n";
      return 0;
    } catch (const std::exception& e) {
      std::cerr << "dxmt9-shader-air-smoke-spec FAIL: " << e.what() << "\n";
      return 1;
    }
  }
}
