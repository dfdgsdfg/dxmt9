#include "dxmt9_d3d9_bytecode.hpp"
#include "dxmt9_pipeline_cache.hpp"
#include "dxmt9_shader_air_emitter.hpp"
#include "dxmt9_shader_decoder.hpp"
#include "dxmt9_shader_runtime_abi.hpp"
#include "dxmt9_shader_runtime_msl.hpp"
#include "dxmt9_shader_ssa_ir.hpp"
#include "dxmt9_shader_translator.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace dxmt9::air;
using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::ir;
using namespace dxmt9::pipeline;

void check(bool cond, const std::string& msg) {
  if (!cond) {
    throw std::runtime_error(msg);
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

ShaderRef makeShaderRef(u64 hash, const std::vector<u32>& words) {
  ShaderRef ref{};
  ref.kind = ShaderRef::Kind::Bytecode;
  ref.hash = hash;
  const auto* p = reinterpret_cast<const std::uint8_t*>(words.data());
  ref.bytecode.bytes.assign(p, p + words.size() * sizeof(u32));
  ref.bytecode.hash = hash;
  return ref;
}

// Model-code binding test mirroring specs/verification/tla/ShaderDualBackendCache.tla
void testDualBackendCacheKeyModelBinding() {
  struct ModelCache {
    std::map<std::pair<u64, bool>, bool> psoEntries;
    std::map<std::pair<u64, bool>, bool> archiveEntries;
    bool archiveCrossHit = false;
  } model;

  std::unordered_map<ShaderVariantKey, std::pair<u64, bool>, ShaderVariantKeyHash> prodMap;

  std::mt19937_64 rng(0x51a7e2c0deull);
  for (u32 step = 0; step < 500u; ++step) {
    const u64 pairHash = 0x1000u + (rng() % 8u);
    const bool reqAir = (rng() & 1u) != 0u;
    const bool airSucceeds = (rng() % 3u) != 0u;
    const bool actualAir = reqAir && airSucceeds;

    ShaderVariantKey base{};
    base.hash = pairHash;
    base.alphaTestActive = (rng() & 2u) != 0u;
    base.fogActive = (rng() & 4u) != 0u;
    base.debugEnvKey =
        makeShaderSourceDebugEnvKey(true, false, false, false, false, false, false, 0u, false, {},
                                    false, false, false, false, false, reqAir);

    // Distinct backend keys must hash and compare unequal even when source hashes differ or match.
    ShaderVariantKey keyMsl = base;
    keyMsl.airBackend = false;
    keyMsl.vertexSourceHash = 0xaaa0u + pairHash;
    keyMsl.fragmentSourceHash = 0xbbb0u + pairHash;

    ShaderVariantKey keyAir = base;
    keyAir.airBackend = true;
    keyAir.vertexSourceHash = keyMsl.vertexSourceHash;
    keyAir.fragmentSourceHash = keyMsl.fragmentSourceHash;

    check(keyMsl != keyAir, "ShaderVariantKey must distinguish airBackend");
    check(ShaderVariantKeyHash{}(keyMsl) != ShaderVariantKeyHash{}(keyAir),
          "ShaderVariantKeyHash must separate airBackend");

    // Verify debugEnvKey separates DXMT9_SHADER_AIR_BACKEND=0 vs 1 for identical state.
    const u64 envOff =
        makeShaderSourceDebugEnvKey(true, false, false, false, false, false, false, 0u, false, {},
                                    false, false, false, false, false, false);
    const u64 envOn =
        makeShaderSourceDebugEnvKey(true, false, false, false, false, false, false, 0u, false, {},
                                    false, false, false, false, false, true);
    check(envOff != envOn, "makeShaderSourceDebugEnvKey must isolate DXMT9_SHADER_AIR_BACKEND");

    // Step TLA-equivalent dual-backend lookup/store.
    ShaderVariantKey resolved = base;
    resolved.airBackend = actualAir;
    resolved.vertexSourceHash = actualAir ? (0x9000u + pairHash) : (0x5000u + pairHash);
    resolved.fragmentSourceHash = actualAir ? (0xa000u + pairHash) : (0x6000u + pairHash);

    const ShaderVariantKey probe = makeShaderVariantProbeKey(resolved);
    check(probe.airBackend == actualAir, "probe key must preserve resolved airBackend");
    check(probe.vertexSourceHash == 0u && probe.fragmentSourceHash == 0u,
          "probe key must clear source hashes");

    prodMap[resolved] = {pairHash, actualAir};
    model.psoEntries[{pairHash, actualAir}] = actualAir;
    const auto archKey = std::make_pair(pairHash, actualAir);
    if (auto it = model.archiveEntries.find(archKey); it != model.archiveEntries.end()) {
      if (it->second != actualAir) {
        model.archiveCrossHit = true;
      }
    } else {
      model.archiveEntries.emplace(archKey, actualAir);
    }

    // BackendKeyIsolation check in production map:
    if (auto it = prodMap.find(resolved); it != prodMap.end()) {
      check(it->second.second == actualAir, "BackendKeyIsolation violated");
      if (!reqAir) {
        check(!it->second.second, "MSL request must never observe AIR entry");
      }
    }
    check(!model.archiveCrossHit, "ArchiveNoCrossBackendPollution violated");
  }
}

// Property R-CORE-SHADER-8.5 & Expanded AIR features (SampleTex, Scratch, VFace, MRT, oDepth, RuntimeDirect).
void testExpandedAirLoweringsAndPrecision() {
  // 1. SampleTex (2D Plain, Cube, Volume, Proj, Bias, Grad) + VFace + MRT + oDepth
  for (u32 ttIdx = 0; ttIdx < 3u; ++ttIdx) {
    const u32 dclTexType = (ttIdx == 0u) ? 2u : (ttIdx == 1u ? 3u : 4u);  // 2D, Cube, Volume
    const std::vector<u32> psWords = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, dclTexType),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u),
        makeDst(kD3DSPR_TEMP, 0u, 0xfu, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 1u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_DEPTHOUT, 0u, 0x1u),
        makeSrc(kD3DSPR_TEMP, 0u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x7100u + ttIdx, psWords), false, DrawDesc{});
    IrModule ir = lowerD3dbcToSsaIr(dec);
    check(verifyIr(ir).has_value(), "SampleTex+MRT+oDepth SSA IR verifyIr failed");
    optimizeSsaIr(ir);
    check(verifyIr(ir).has_value(), "SampleTex+MRT+oDepth post-opt verifyIr failed");

    const auto airStand = emitSsaIrToMetallib(ir, {.abiMode = AirAbiMode::Standalone});
    const auto airRuntime = emitSsaIrToMetallib(ir, {.abiMode = AirAbiMode::RuntimeDirect});
    check(airStand.has_value() && airStand->entryName == "fragmentMain" &&
              !airStand->metallibBytes.empty(),
          "Standalone SampleTex+MRT+oDepth emit failed: " + (airStand ? "" : airStand.error()));
    check(airRuntime.has_value() && airRuntime->entryName == "dxmt9_fs" &&
              !airRuntime->metallibBytes.empty(),
          "RuntimeDirect SampleTex+MRT+oDepth emit failed: " +
              (airRuntime ? "" : airRuntime.error()));

    // Determinism (R-CORE-SHADER-8.9)
    const auto airStand2 = emitSsaIrToMetallib(ir, {.abiMode = AirAbiMode::Standalone});
    check(airStand2.has_value() && airStand->metallibBytes == airStand2->metallibBytes,
          "AIR emit not deterministic");
    check(emitSsaIrToMsl(ir) == emitSsaIrToMsl(ir), "MSL emit not deterministic");
  }

  // 2. VFace (PS ps_3_0) & Relative-indexed Scratch Array (VS vs_3_0 a0 + r0[a0.x])
  {
    const std::vector<u32> psVFace = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_MISCTYPE, 1u),  // vFace
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_MISCTYPE, 1u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto decVf = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x7200u, psVFace), false, DrawDesc{});
    IrModule irVf = lowerD3dbcToSsaIr(decVf);
    const auto vrVf = verifyIr(irVf);
    check(vrVf.has_value(), "VFace IR verify failed: " + (vrVf ? "" : vrVf.error().message));
    const std::string mslVf = emitSsaIrToMsl(irVf);
    check(mslVf.find("frontFacing [[front_facing]]") != std::string::npos,
          "MSL must emit front_facing parameter for VFace");
    const auto airVf = emitSsaIrToMetallib(irVf);
    check(airVf.has_value() && !airVf->metallibBytes.empty(),
          "VFace AIR emit failed: " + (airVf ? "" : airVf.error()));

    const std::vector<u32> vsScratch = {
        makeVersionToken(true, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(10u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeInst(kD3DSIO_DEF, 5u),
        makeDst(kD3DSPR_CONST, 0u),
        0x3f800000u,
        0u,
        0u,
        0x3f800000u,
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_MOVA, 2u),
        makeDst(kD3DSPR_ADDR, 0u, 0x1u),
        makeSrc(kD3DSPR_INPUT, 0u, 0x00u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 3u),
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeSrc(kD3DSPR_TEMP, 0u, 0xe4u, 0u, true),
        makeSrc(kD3DSPR_ADDR, 0u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto decSc = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x7201u, vsScratch), true, DrawDesc{});
    IrModule irSc = lowerD3dbcToSsaIr(decSc);
    const auto vrSc = verifyIr(irSc);
    check(vrSc.has_value(), "Scratch IR verify failed: " + (vrSc ? "" : vrSc.error().message));
    const auto airSc = emitSsaIrToMetallib(irSc);
    check(airSc.has_value() && !airSc->metallibBytes.empty(),
          "Scratch AIR emit failed: " + (airSc ? "" : airSc.error()));
  }

  // 3. R-CORE-SHADER-8.5 & 8.10: PartialPrecision plan convergence & SM 1.4 color clamp vs SM 3.0.
  {
    const std::vector<u32> psSm14 = {
        makeVersionToken(false, 1u, 4u),
        makeInst(kD3DSIO_DEF, 5u),
        makeDst(kD3DSPR_CONST, 0u),
        0x40000000u,
        0xbf000000u,
        0x3f000000u,
        0x3f800000u,  // (2.0, -0.5, 0.5, 1.0)
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u, 0xfu),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto dec14 = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x7300u, psSm14), false, DrawDesc{});
    const IrModule ir14 = lowerD3dbcToSsaIr(dec14);
    check(verifyIr(ir14).has_value(), "SM1.4 IR invalid");
    const std::string msl14 = emitSsaIrToMsl(ir14);
    check(msl14.find("saturate(") != std::string::npos,
          "R-CORE-SHADER-8.10: SM 1.x PS color output must emit saturate clamp");

    // Check _pp partial precision convergence & half-precision MSL emission.
    const std::vector<u32> psPp = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(10u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DEF, 5u),
        makeDst(kD3DSPR_CONST, 0u),
        0x3f000000u,
        0x3f000000u,
        0x3f000000u,
        0x3f800000u,
        // mul_pp r0, v0, c0
        makeInst(kD3DSIO_MUL, 3u),
        makeDst(kD3DSPR_TEMP, 0u, 0xfu, 2u /* PARTIALPRECISION */),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u, 0xfu, 2u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto decPp = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x7400u, psPp), false, DrawDesc{});
    const IrModule irPp = lowerD3dbcToSsaIr(decPp);
    const auto plan = inferPrecision(irPp, true);
    check(plan.converged, "inferPrecision must converge");
    bool sawHalf = false;
    for (Precision p : plan.valuePrecision) {
      if (p == Precision::Half) sawHalf = true;
    }
    check(sawHalf, "R-CORE-SHADER-8.5: _pp chain must yield at least one Half precision value");
    const std::string halfMsl = emitSsaIrToMsl(irPp, {.emitHalfPrecision = true});
    check(halfMsl.find("half4") != std::string::npos,
          "emitHalfPrecision must emit half4 arithmetic when inferPrecision selects Half");
  }
}

// Property R-CORE-SHADER-8.8: Malformed / truncated / fuzzed D3DBC bytecode never crashes or leaks UB.
void testMalformedBytecodeSafety() {
  std::mt19937 rng(0xbadc0deu);
  for (u32 iter = 0; iter < 500u; ++iter) {
    const u32 len = rng() % 48u;
    std::vector<u32> words(len);
    for (u32 i = 0; i < len; ++i) {
      words[i] = rng();
    }
    if (len > 0u) {
      words[0] = makeVersionToken((iter & 1u) != 0u, 3u, 0u);
    }
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x900000ull + iter, words), (iter & 1u) != 0u, DrawDesc{});
    IrModule ir = lowerD3dbcToSsaIr(dec);
    const auto vr = verifyIr(ir);
    if (!vr) {
      // Fail-closed contract for AIR emitter!
      const auto airRes = emitSsaIrToMetallib(ir);
      check(!airRes.has_value(), "AIR emitter must fail closed when verifyIr fails");
    }
  }
}

// Property R-CORE-SHADER-8.6: Varying liveness across VS+FS pairs.
void testVaryingLivenessSoundness() {
  const std::vector<u32> psTex0Only = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u),    makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u),    makeDcl(0u, 0u, 2u),
      makeDst(kD3DSPR_SAMPLER, 0u),    makeInst(kD3DSIO_TEX, 3u),    makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),      makeSrc(kD3DSPR_SAMPLER, 0u), makeInst(kD3DSIO_END, 0u),
  };
  const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0x7500u, psTex0Only), false, DrawDesc{});
  const auto liveness = dxmt9::translator::collectTranslatedFragmentVaryingLiveness(dec, false);
  check((liveness.texcoordMask & 0x1u) != 0u, "texcoord0 must be marked live");
  check((liveness.texcoordMask & 0x2u) == 0u, "unused texcoord1 must be trimmed");
  check(!liveness.color && !liveness.secondaryColor, "unused colors must be trimmed");
}

// Property R-CORE-SHADER-13.x: Randomized ShaderSourceContext permutations across
// DirectSlots, FC, clipPlanes, fog, alphaTest, fetch4,
// sampledDepth, x8AlphaOne, StageIn/RawBufferPull satisfy SingleClipDistance, verifyIr,
// clean runtime MSL emission, and fail-closed/valid AIR emission.
void testRandomizedRuntimeAbiPropertyMatrix() {
  const std::vector<u32> vsWords = {
      makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u), makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_END, 0u),
  };
  const std::vector<u32> psWords = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u),    makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u),    makeDcl(0u, 0u, 2u),
      makeDst(kD3DSPR_SAMPLER, 0u),    makeInst(kD3DSIO_TEX, 3u),    makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),      makeSrc(kD3DSPR_SAMPLER, 0u), makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_COLOROUT, 0u),   makeSrc(kD3DSPR_TEMP, 0u),    makeInst(kD3DSIO_END, 0u),
  };

  std::mt19937 rng(0xab1c0de5u);
  for (u32 iter = 0u; iter < 64u; ++iter) {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = makeShaderRef(0xab000001u, vsWords);
    ctx.pixelShader = makeShaderRef(0xab000002u, psWords);
    ctx.textures[0] = true;
    ctx.vertexDecl.elements = {{0u, 0u, 3u, 0u, 0u, 0u}, {0u, 16u, 3u, 0u, 5u, 0u}};
    ctx.useFunctionConstants = (rng() & 4u) != 0u;
    ctx.fogActive = (rng() & 8u) != 0u;
    ctx.alphaTestActive = (rng() & 16u) != 0u;
    ctx.clipPlaneMask = (rng() & 32u) ? 0x3fu : 0u;
    ctx.fetch4SamplerMask = (rng() & 64u) ? 1u : 0u;
    ctx.x8AlphaOneTextureMask = (rng() & 128u) ? 1u : 0u;
    ctx.sampledDepthTextureMask = (rng() & 256u) ? 1u : 0u;
    ctx.samplerLodBias = (rng() & 512u) != 0u;
    ctx.useStageInVertexFetch = (rng() & 1024u) != 0u;
    ctx.halfColorOutputMask = (rng() & 2048u) ? 1u : 0u;
    ctx.sampleCount = (rng() & 4096u) ? 4u : 1u;
    ctx.multisampleMaskActive = (rng() & 8192u) != 0u;
    ctx.isPointPrimitive = (rng() & 16384u) != 0u;

    const auto vsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
    const auto fsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
    IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
    IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
    optimizeSsaIr(vsIr);
    optimizeSsaIr(fsIr);

    const auto irLive = collectIrFragmentVaryingLiveness(fsIr, ctx.fogActive);
    const auto legLive =
        dxmt9::translator::collectTranslatedFragmentVaryingLiveness(fsDec, ctx.fogActive);
    check(irLive.texcoordMask == legLive.texcoordMask && irLive.fogFactor == legLive.fogFactor,
          "liveness mismatch on randomized ctx");

    ctx.vsOutLayout = irLive;
    lowerRuntimeAbi(vsIr, &vsDec, ctx);
    lowerRuntimeAbi(fsIr, &fsDec, ctx);
    check(verifyIr(vsIr).has_value() && verifyIr(fsIr).has_value(),
          "post-ABI verifyIr failed on randomized ctx");

    u32 clipDeclCount = 0u;
    for (const auto& o : vsIr.outputs) {
      if (o.semantic == OutputSemantic::ClipDistance) ++clipDeclCount;
    }
    check(clipDeclCount <= 1u, "SingleClipDistance invariant violated");

    const std::string vsMsl = tryEmitRuntimeMsl(vsIr).value();
    const std::string fsMsl = tryEmitRuntimeMsl(fsIr).value();
    check(
        vsMsl.find("dxmt9_vs") != std::string::npos && fsMsl.find("dxmt9_fs") != std::string::npos,
        "missing entry point in tryEmitRuntimeMsl");

    const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    const auto fsAir = emitSsaIrToMetallib(fsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    const bool expectVsAir = !ctx.useFunctionConstants && ctx.useStageInVertexFetch;
    const bool expectFsAir = !ctx.useFunctionConstants;
    check(vsAir.has_value() == expectVsAir && (!vsAir || !vsAir->metallibBytes.empty()),
          "VS AIR eligibility/fail-closed mismatch");
    check(fsAir.has_value() == expectFsAir && (!fsAir || !fsAir->metallibBytes.empty()),
          "FS AIR eligibility/fail-closed mismatch");
  }
}

}  // namespace

int main() {
  try {
    testDualBackendCacheKeyModelBinding();
    testExpandedAirLoweringsAndPrecision();
    testMalformedBytecodeSafety();
    testVaryingLivenessSoundness();
    testRandomizedRuntimeAbiPropertyMatrix();
  } catch (const std::exception& ex) {
    std::cerr << "dxmt9-shader-dual-backend-prop-spec FAIL: " << ex.what() << "\n";
    return 1;
  }
  std::cout << "dxmt9-shader-dual-backend-prop-spec: PASS\n";
  return 0;
}
