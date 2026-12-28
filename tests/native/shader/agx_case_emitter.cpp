#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/ir/dxmt9_ffp_ir_lower.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::d3d9bc;

u32 encodeRegisterType(u32 regType) {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}

u32 makeVersionToken(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}

u32 makeInstructionToken(u32 opcode, u32 operandCount) {
  return (opcode & 0xffffu) | ((operandCount & 0xfu) << 24);
}

u32 makeDstToken(u32 regType, u32 regIndex, u32 writeMask = 0xfu, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 20) |
         ((writeMask & 0xfu) << 16) | (regIndex & 0x7ffu);
}

u32 makeSrcToken(u32 regType, u32 regIndex, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (regIndex & 0x7ffu);
}

u32 makeRelativeSrcToken(u32 regType, u32 regIndex, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return makeSrcToken(regType, regIndex, swizzle, modifier) | (1u << 13);
}

u32 makeSwizzle(u32 x, u32 y, u32 z, u32 w) {
  return (x & 0x3u) | ((y & 0x3u) << 2) | ((z & 0x3u) << 4) | ((w & 0x3u) << 6);
}

u32 makeDclSemanticToken(u32 usage, u32 usageIndex = 0u) {
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16);
}

u32 floatBits(float v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  return bits;
}

ShaderRef makeBytecodeShader(std::span<const u32> words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  code.bytes.assign(first, last);
  const u64 hash = hashBytes(std::as_bytes(words));
  code.hash = hash;
  return ShaderRef::makeBytecode(hash, std::move(code));
}

// vs_2_0 combining a DEF literal at c199 with relative constant addressing
// c[a0.x + 0]. Directly tests H54/H55 DEF-overlay lowering without local-array
// stack spill.
std::vector<u32> makeVs20DefRelativeBytecode() {
  return {
      makeVersionToken(true, 2, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(dxmt9::ffp::kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_DEF, 5),
      makeDstToken(kD3DSPR_CONST, 199),
      floatBits(3.0f),
      floatBits(0.0f),
      floatBits(0.0f),
      floatBits(1.0f),
      makeInstructionToken(kD3DSIO_MOVA, 2),
      makeDstToken(kD3DSPR_ADDR, 0, 0x1u),
      makeSrcToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeRelativeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_ATTROUT, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      kD3DSIO_END,
  };
}

// vs_3_0 using scalar SINCOS + _sat ADD, testing 20425cf4 SFU/saturate
// lowering and scalarized temp/texcoord scratch.
std::vector<u32> makeVs30SincosSatBytecode() {
  return {
      makeVersionToken(true, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(dxmt9::ffp::kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(dxmt9::ffp::kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(dxmt9::ffp::kD3DDeclUsageColor, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeInstructionToken(kD3DSIO_SINCOS, 2),
      makeDstToken(kD3DSPR_TEMP, 0, 0x3u),
      makeSrcToken(kD3DSPR_INPUT, 0, makeSwizzle(0u, 0u, 0u, 0u)),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0, 0xfu, 0x1u),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeSrcToken(kD3DSPR_CONST, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs20SatMulAddBytecode() {
  return {
      makeVersionToken(false, 2, 0),
      makeInstructionToken(kD3DSIO_MAD, 4),
      makeDstToken(kD3DSPR_TEMP, 0, 0xfu, 0x1u),
      makeSrcToken(kD3DSPR_INPUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

bool buildCase(const char* caseId, DrawDesc* outDesc) {
  DrawDesc desc{};
  desc.vertexDecl.elements.push_back(
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat4, 0, dxmt9::ffp::kD3DDeclUsagePosition, 0});
  desc.vertexDecl.streams[0].stride = 16;

  if (std::strcmp(caseId, "dxmt9_vs20_def_relative_no_spill") == 0) {
    desc.vertexShader = makeBytecodeShader(makeVs20DefRelativeBytecode());
    desc.pixelShader = makeBytecodeShader(makePs20SatMulAddBytecode());
    desc.rs.values[RS_ALPHA_TEST_ENABLE] = 0u;
    desc.rs.values[RS_FOG_ENABLE] = 0u;
    *outDesc = desc;
    return true;
  }
  if (std::strcmp(caseId, "dxmt9_vs30_sincos_sat_opaque") == 0 ||
      std::strcmp(caseId, "dxmt9_vs30_sincos_sat_opaque_air") == 0) {
    desc.vertexShader = makeBytecodeShader(makeVs30SincosSatBytecode());
    desc.pixelShader = makeBytecodeShader(makePs20SatMulAddBytecode());
    desc.rs.values[RS_ALPHA_TEST_ENABLE] = 0u;
    desc.rs.values[RS_FOG_ENABLE] = 0u;
    *outDesc = desc;
    return true;
  }
  if (std::strcmp(caseId, "dxmt9_ps20_alphatest_sample_mask") == 0 ||
      std::strcmp(caseId, "dxmt9_ps20_alphatest_sample_mask_air") == 0) {
    desc.vertexShader = makeBytecodeShader(makeVs20DefRelativeBytecode());
    desc.pixelShader = makeBytecodeShader(makePs20SatMulAddBytecode());
    desc.rs.values[RS_ALPHA_TEST_ENABLE] = 1u;
    desc.rs.values[RS_ALPHA_FUNC] = 5u;  // D3DCMP_GREATER
    desc.rs.values[RS_FOG_ENABLE] = 0u;
    *outDesc = desc;
    return true;
  }
  if (std::strcmp(caseId, "dxmt9_ffp_opaque_earlyz") == 0 ||
      std::strcmp(caseId, "dxmt9_ffp_opaque_earlyz_air") == 0) {
    desc.vertexDecl.elements.clear();
    desc.vertexDecl.elements.push_back(VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat3, 0,
                                                     dxmt9::ffp::kD3DDeclUsagePosition, 0});
    desc.vertexDecl.elements.push_back(VertexElement{0, 12, dxmt9::ffp::kD3DDeclTypeD3DColor, 0,
                                                     dxmt9::ffp::kD3DDeclUsageColor, 0});
    desc.vertexDecl.streams[0].stride = 16;
    desc.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | dxmt9::ffp::kFvfDiffuse;

    FfpVertexKey vsKey{};
    vsKey.hash = 1u;
    FfpPixelKey psKey{};
    psKey.stages[0].colorOp = 2u;    // D3DTOP_SELECTARG1
    psKey.stages[0].colorArg1 = 0u;  // D3DTA_DIFFUSE
    psKey.stages[0].alphaOp = 2u;
    psKey.stages[0].alphaArg1 = 0u;
    psKey.hash = 1u;

    desc.vertexShader = ShaderRef::makeFfpVertex(vsKey.hash, vsKey);
    desc.pixelShader = ShaderRef::makeFfpPixel(psKey.hash, psKey);
    desc.rs.values[RS_ALPHA_TEST_ENABLE] = 0u;
    desc.rs.values[RS_FOG_ENABLE] = 0u;
    *outDesc = desc;
    return true;
  }
  return false;
}

bool writeTextFile(const char* path, const std::string& content) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  return out.good();
}

bool writeBinaryFile(const char* path, std::span<const u8> bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return false;
  }
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  return out.good();
}

std::expected<std::vector<u8>, std::string> emitAirMetallibForStage(
    const dxmt9::drawshader::ShaderSourceContext& context, const ShaderRef& shader, bool isVertex) {
  dxmt9::ir::IrModule irMod{};
  if (shader.isBytecode()) {
    const auto dec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(shader, isVertex, context);
    if (dec.instructions.empty()) {
      return std::unexpected("decoded D3DBC shader is empty");
    }
    irMod = dxmt9::ir::lowerD3dbcToSsaIr(dec);
    if (irMod.hasUnsupportedLowering) {
      return std::unexpected("unsupported D3DBC lowering: " + irMod.diagnostic);
    }
    dxmt9::ir::optimizeSsaIr(irMod);
    dxmt9::ir::lowerRuntimeAbi(irMod, &dec, context);
  } else if (isVertex) {
    auto lowered = dxmt9::ir::lowerFfpVertexToSsaIr(*shader.vertexKey(), context);
    if (!lowered) return std::unexpected("lowerFfpVertexToSsaIr returned nullopt");
    dxmt9::ir::optimizeSsaIr(*lowered);
    irMod = std::move(*lowered);
  } else {
    auto lowered = dxmt9::ir::lowerFfpPixelToSsaIr(*shader.pixelKey(), context);
    if (!lowered) return std::unexpected("lowerFfpPixelToSsaIr returned nullopt");
    dxmt9::ir::optimizeSsaIr(*lowered);
    irMod = std::move(*lowered);
  }
  if (auto vr = dxmt9::ir::verifyIr(irMod); !vr) {
    return std::unexpected("verifyIr failed: " + vr.error().message);
  }
  auto airRes = dxmt9::air::emitSsaIrToMetallib(irMod);
  if (!airRes) {
    return std::unexpected("emitSsaIrToMetallib failed: " + airRes.error());
  }
  return std::move(airRes->metallibBytes);
}

}  // namespace

int main(int argc, const char** argv) {
  static const char* const kCases[] = {
      "dxmt9_vs20_def_relative_no_spill", "dxmt9_vs30_sincos_sat_opaque",
      "dxmt9_ps20_alphatest_sample_mask", "dxmt9_ffp_opaque_earlyz",
      "dxmt9_vs30_sincos_sat_opaque_air", "dxmt9_ps20_alphatest_sample_mask_air",
      "dxmt9_ffp_opaque_earlyz_air",
  };

  bool listOnly = false;
  const char* caseId = nullptr;
  const char* vsOutPath = nullptr;
  const char* fsOutPath = nullptr;

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--list") == 0) {
      listOnly = true;
    } else if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
      caseId = argv[++i];
    } else if (std::strcmp(argv[i], "--vs-out") == 0 && i + 1 < argc) {
      vsOutPath = argv[++i];
    } else if (std::strcmp(argv[i], "--fs-out") == 0 && i + 1 < argc) {
      fsOutPath = argv[++i];
    } else {
      std::fprintf(stderr, "Usage: %s (--list | --case <id> --vs-out <path> --fs-out <path>)\n",
                   argv[0]);
      return 2;
    }
  }

  if (listOnly) {
    for (const char* id : kCases) {
      std::printf("%s\n", id);
    }
    return 0;
  }

  if (!caseId || !vsOutPath || !fsOutPath) {
    std::fprintf(stderr, "Missing --case, --vs-out, or --fs-out\n");
    return 2;
  }

  DrawDesc desc{};
  if (!buildCase(caseId, &desc)) {
    std::fprintf(stderr, "Unknown AGX case id: %s\n", caseId);
    return 1;
  }

  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.vsOutLayout = dxmt9::drawshader::resolveVSOutLayoutForShaderPair(context);

  const std::string_view caseView(caseId);
  if (caseView.size() > 4u && caseView.substr(caseView.size() - 4u) == "_air") {
    const auto vsAir = emitAirMetallibForStage(context, desc.vertexShader, true);
    const auto fsAir = emitAirMetallibForStage(context, desc.pixelShader, false);
    if (!vsAir || !fsAir) {
      std::fprintf(stderr, "Failed to emit Direct AIR metallib: %s\n",
                   (!vsAir ? vsAir.error() : fsAir.error()).c_str());
      return 1;
    }
    if (!writeBinaryFile(vsOutPath, *vsAir) || !writeBinaryFile(fsOutPath, *fsAir)) {
      std::fprintf(stderr, "Failed to write emitted Direct AIR metallib files\n");
      return 1;
    }
    std::printf(
        "{\"case_id\":\"%s\",\"vs_bytecode_hash\":\"0x%016llx\","
        "\"ps_bytecode_hash\":\"0x%016llx\",\"vs_bytes\":%zu,\"fs_bytes\":%zu}\n",
        caseId, static_cast<unsigned long long>(desc.vertexShader.hash),
        static_cast<unsigned long long>(desc.pixelShader.hash), vsAir->size(), fsAir->size());
    return 0;
  }

  const auto vsRes = dxmt9::drawshader::makeDrawShaderSource(context, true);
  const auto fsRes = dxmt9::drawshader::makeDrawShaderSource(context, false);
  if (!vsRes || !fsRes) {
    std::fprintf(stderr, "Failed to emit MSL source: %s\n",
                 (!vsRes ? vsRes.error() : fsRes.error()).c_str());
    return 1;
  }
  const std::string& vsSource = *vsRes;
  const std::string& fsSource = *fsRes;
  if (!writeTextFile(vsOutPath, vsSource) || !writeTextFile(fsOutPath, fsSource)) {
    std::fprintf(stderr, "Failed to write emitted MSL files\n");
    return 1;
  }

  std::printf(
      "{\"case_id\":\"%s\",\"vs_bytecode_hash\":\"0x%016llx\","
      "\"ps_bytecode_hash\":\"0x%016llx\",\"vs_bytes\":%zu,\"fs_bytes\":%zu}\n",
      caseId, static_cast<unsigned long long>(desc.vertexShader.hash),
      static_cast<unsigned long long>(desc.pixelShader.hash), vsSource.size(), fsSource.size());
  return 0;
}
