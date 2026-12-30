// End-to-end certified cross-domain validation spec for `Dxmt9CrossValidator`
// (`R-VERIF-12`, `R-BACK-46`, `F-SHADER-3..5`).
// Composes real outputs from all 4 existing certified pipelines:
//   - D3DBC decoder/lowering (`LOWER_TRACE_V1`)
//   - Runtime ABI lowering (`ABI_TRACE_V1`)
//   - Direct AIR emitter (`TRACE_V1` + `SERIAL_IR` pre-ABI/post-ABI baseline)
//   - Runtime MSL emitter (`MSL_TRACE_V1`)
//   - TBDR lowering, PS tile-coord proof, and multi-subpass fusion traces
//     (`LOWERING_TRACE_V1`, `PS_COORD_TRACE_V1`, `FUSION_TRACE_V1`)
// Validates 7 full-pipeline positive scenarios and 12 live cross-domain trace
// mutations against `dxmt9-cross-validator`.

#include "dxmt9/core.hpp"
#include "dxmt9_shader_test_helpers.hpp"
#include "metal/tbdr/dxmt9_cross_validator_client.hpp"
#include "metal/tbdr/dxmt9_tbdr_lowering_trace.hpp"
#include "metal/tbdr/dxmt9_tbdr_ps_coord_proof.hpp"
#include "metal/tbdr/dxmt9_tbdr_shader_usage.hpp"
#include "metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp"
#include "metal/tbdr/dxmt9_tbdr_validator_client.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_trace.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace dxmt9::air;
using namespace dxmt9::core;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::direct_wire;
using namespace dxmt9::drawshader;
using namespace dxmt9::ir;

[[noreturn]] void fail(const std::string& msg) {
  std::fprintf(stderr, "shader_tbdr_cross_certified_spec FAILED: %s\n", msg.c_str());
  std::exit(1);
}

void check(bool cond, const std::string& msg) {
  if (!cond) fail(msg);
}

void replaceFirstOrFail(std::string& text, const std::string& from, const std::string& to,
                        const std::string& label) {
  const auto pos = text.find(from);
  check(pos != std::string::npos, "mutation anchor missing: " + label);
  text.replace(pos, from.size(), to);
}

void replaceFieldOnFirstPrefixLine(std::string& text, const std::string& prefix, std::size_t tokIdx,
                                   const std::string& newVal, const std::string& label) {
  std::size_t pos = 0u;
  while (pos < text.size()) {
    std::size_t end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    std::string_view line(text.data() + pos, end - pos);
    if (line.starts_with(prefix)) {
      std::size_t cur = 0u;
      std::size_t idx = 0u;
      while (cur < line.size()) {
        while (cur < line.size() && line[cur] == ' ')
          ++cur;
        const std::size_t start = cur;
        while (cur < line.size() && line[cur] != ' ')
          ++cur;
        if (idx == tokIdx) {
          text.replace(pos + start, cur - start, newVal);
          return;
        }
        ++idx;
      }
      fail("token index missing in " + label);
    }
    pos = (end < text.size()) ? end + 1u : end;
  }
  fail("line prefix missing: " + label);
}

// D3DBC encoding helpers.
constexpr u32 kCmpGt = 1u;
constexpr u32 kUsagePos = 0u;
constexpr u32 kUsageTexcoord = 5u;
constexpr u32 kPredFlagBit = 1u << 28;

constexpr u32 encodeRegType(u32 regType) {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}

constexpr u32 verTok(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}

constexpr u32 opTok(u32 opcode, u32 wordCount, u32 controls = 0u, bool predicated = false) {
  return (opcode & 0xffffu) | ((wordCount & 0xfu) << 24) | ((controls & 0xffu) << 16) |
         (predicated ? kPredFlagBit : 0u);
}

constexpr u32 dstTok(u32 regType, u32 index, u32 writeMask = 0xfu, u32 modifier = 0u) {
  return (1u << 31) | encodeRegType(regType) | ((modifier & 0xfu) << 20) |
         ((writeMask & 0xfu) << 16) | (index & 0x7ffu);
}

constexpr u32 srcTok(u32 regType, u32 index, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return (1u << 31) | encodeRegType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (index & 0x7ffu);
}

constexpr u32 labelTok(u32 index) {
  return (1u << 31) | encodeRegType(kD3DSPR_LABEL) | (index & 0x7ffu);
}

constexpr u32 dclTok(u32 usage, u32 usageIndex, bool sampler = false, u32 texType = 2u) {
  if (sampler) return (1u << 31) | (texType << 27);
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16);
}

constexpr u32 swz(u8 x, u8 y, u8 z, u8 w) {
  return static_cast<u32>(x & 3u) | (static_cast<u32>(y & 3u) << 2) |
         (static_cast<u32>(z & 3u) << 4) | (static_cast<u32>(w & 3u) << 6);
}

void pushDef(std::vector<u32>& w, u32 idx, float x, float y, float z, float ww) {
  w.push_back(opTok(kD3DSIO_DEF, 5u));
  w.push_back(dstTok(kD3DSPR_CONST, idx));
  w.push_back(std::bit_cast<u32>(x));
  w.push_back(std::bit_cast<u32>(y));
  w.push_back(std::bit_cast<u32>(z));
  w.push_back(std::bit_cast<u32>(ww));
}

ShaderRef makeShaderRef(std::uint64_t hash, const std::vector<u32>& words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  code.bytes.assign(first, last);
  code.hash = hash;
  return ShaderRef::makeBytecode(hash, std::move(code));
}

TbdrFullscreenWitness makeValidQuadWitness(std::uint32_t w, std::uint32_t h) {
  TbdrFullscreenWitness fw{};
  fw.valid = true;
  fw.alphaTestEnable = 0u;
  fw.alphaFunc = 8u;
  fw.stencilEnable = 0u;
  fw.stencilFunc = 8u;
  fw.twoSided = 0u;
  fw.stencilCcwFunc = 8u;
  fw.clipPlaneEnable = 0u;
  fw.fillMode = 3u;
  fw.cullMode = 1u;
  fw.zEnable = 0u;
  fw.zWriteEnable = 0u;
  fw.zFunc = 8u;
  fw.blendEnable = 0u;
  fw.srcBlend = 5u;
  fw.dstBlend = 6u;
  fw.blendOp = 1u;
  fw.sepAlpha = 0u;
  fw.srcBlendAlpha = 5u;
  fw.dstBlendAlpha = 6u;
  fw.blendOpAlpha = 1u;
  fw.cwe = {0xfu, 0xfu, 0xfu, 0xfu};
  fw.psUsesDiscard = false;
  fw.psWrittenMask = 1u;
  fw.vsPassThroughOrPosT = true;
  fw.hasDepth = false;
  fw.rtW = w;
  fw.rtH = h;
  fw.vpX = 0u;
  fw.vpY = 0u;
  fw.vpW = w;
  fw.vpH = h;
  fw.scEnable = 0u;
  fw.scLeft = 0;
  fw.scTop = 0;
  fw.scRight = static_cast<std::int32_t>(w);
  fw.scBottom = static_cast<std::int32_t>(h);
  fw.isStrip = true;
  const std::array<std::array<float, 2>, 4> quad{{
      {0.0f, 0.0f},
      {static_cast<float>(w), 0.0f},
      {0.0f, static_cast<float>(h)},
      {static_cast<float>(w), static_cast<float>(h)},
  }};
  check(populateTbdrWitnessPts(fw, quad), "populateTbdrWitnessPts failed");
  return fw;
}

ChunkPassDag::DagEvent makePassEv(std::uint64_t rt0, std::uint64_t ds0 = 0u,
                                  std::uint8_t pendClr = 0u,
                                  std::initializer_list<std::uint64_t> samp = {}) {
  ChunkPassDag::DagEvent ev{};
  ev.kind = ChunkPassDag::EventKind::Pass;
  if (rt0 != 0u) {
    ev.rtHandles[0] = rt0;
    ev.rtOwningTex[0] = rt0;
    ev.colorWrittenMask = 1u;
  }
  if (ds0 != 0u) {
    ev.dsHandle = ds0;
    ev.dsOwningTex = ds0;
    ev.usesDepth = true;
    ev.writesDepth = true;
  }
  ev.pendingClearAspects = pendClr;
  for (std::uint64_t s : samp) {
    ev.sampledTexIds[ev.sampledTexCount++] = s;
  }
  return ev;
}

struct CapturedShaderArtifacts {
  ShaderIR decoded{};
  TbdrShaderUsageFacts usage{};
  std::string serialIrText;
  std::string d3dbcTraceText;
  std::string optTraceText;
  std::string abiTraceText;
  std::string airTraceText;
  std::string mslTraceText;
  std::string psCoordTraceText;
};

CapturedShaderArtifacts captureShaderArtifacts(const std::string& name, std::uint64_t hash,
                                               bool vertex, const std::vector<u32>& words,
                                               bool fusedTileS0ToColor1, bool captureSerialIr,
                                               bool withTexture0) {
  CapturedShaderArtifacts out{};
  const ShaderRef ref = makeShaderRef(hash, words);

  ShaderSourceContext baseCtx{};
  if (vertex) {
    baseCtx.vertexShader = ref;
  } else {
    baseCtx.pixelShader = ref;
  }
  baseCtx.fogActive = false;
  baseCtx.alphaTestActive = false;
  baseCtx.multisampleMaskActive = false;
  baseCtx.halfSampleSafeMask = 0u;
  if (withTexture0) {
    baseCtx.textures[0] = true;
    baseCtx.textureTypes[0] = TextureType::TwoD;
  }

  out.decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(ref, vertex, {});
  check(!out.decoded.instructions.empty(), name + ": decoded empty");
  out.usage = analyzeShaderUsageForTbdr(out.decoded, vertex);

  LowerTranslationTrace lowerTrace;
  IrModule baseIr = lowerD3dbcToSsaIrWithTrace(words, out.decoded, lowerTrace,
                                               /*strictFloatEmulation=*/false);
  check(!baseIr.hasUnsupportedLowering, name + ": lowering failed: " + baseIr.diagnostic);
  out.d3dbcTraceText = std::move(lowerTrace.lowerTraceV1Text);

  OptTranslationTrace optTrace;
  optimizeSsaIrWithTrace(baseIr, optTrace, {}, /*fastMath=*/true);
  out.optTraceText = std::move(optTrace.optTraceV1Text);

  if (captureSerialIr) {
    IrModule serialIr = baseIr;
    lowerRuntimeAbi(serialIr, &out.decoded, baseCtx);
    const auto serAir = emitSsaIrToMetallibWithTrace(
        serialIr, {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect});
    check(serAir.has_value(), name + ": serial AIR emit failed: " + (serAir ? "" : serAir.error()));
    out.serialIrText = extractPreIrSectionFromAirTrace(serAir->trace.traceV1Text);
    check(!out.serialIrText.empty(), name + ": extracted serial PRE_IR empty");
  }

  ShaderSourceContext targetCtx = baseCtx;
  if (fusedTileS0ToColor1) {
    targetCtx.fusedTileInputSamplers = {0u, 0xffu, 0xffu, 0xffu};
    targetCtx.fusedTileLogicalSlots = {1u, 0xffu, 0xffu, 0xffu};
  }

  IrModule targetIr = baseIr;
  AbiTranslationTrace abiTrace;
  lowerRuntimeAbiWithTrace(targetIr, &out.decoded, targetCtx, abiTrace, /*fastMath=*/true);
  out.abiTraceText = std::move(abiTrace.abiTraceV1Text);

  const auto airRes = emitSsaIrToMetallibWithTrace(
      targetIr, {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect});
  check(airRes.has_value(), name + ": AIR emit failed: " + (airRes ? "" : airRes.error()));
  out.airTraceText = airRes->trace.traceV1Text;

  const auto mslRes = tryEmitRuntimeMslWithTrace(targetIr, /*fastMath=*/true);
  check(mslRes.has_value(), name + ": MSL emit failed: " + (mslRes ? "" : mslRes.error()));
  out.mslTraceText = mslRes->trace.mslTraceV1Text;

  if (!vertex) {
    out.psCoordTraceText = serializePsCoordTraceV1(out.decoded, out.usage.psTileCoordProofs);
  }
  return out;
}

CrossShaderUsageClaim makeUsageClaim(const TbdrShaderUsageFacts& u, bool isVs,
                                     std::vector<std::pair<std::uint8_t, std::uint8_t>> fused = {},
                                     bool fragmentlessDepthOnly = false) {
  CrossShaderUsageClaim c{};
  c.isVs = isVs;
  c.samplerMask = u.samplerMask;
  c.psUsesDiscard = u.psUsesDiscard;
  c.psWritesDepth = u.psWritesDepth;
  c.psWrittenColorMask = u.psWrittenColorMask;
  c.vsIsDirectNdcPassThrough = u.vsIsDirectNdcPassThrough;
  c.vsPosTransformKind = static_cast<std::uint8_t>(u.vsPosTransform.kind);
  c.vsPosConstRegs = u.vsPosTransform.constRegs;
  c.vsPassthroughTexcoord = u.vsPassthroughTexcoord;
  c.fusedTilePairs = std::move(fused);
  c.fragmentlessDepthOnly = fragmentlessDepthOnly;
  return c;
}

std::string buildFusedLoweringTrace() {
  TbdrLoweringTrace tr{};
  tr.liveOut = {{20u, 0u, 0u}};
  TbdrD3d9Op c1{};
  c1.kind = TbdrD3d9Op::Kind::Clear;
  c1.opId = 1u;
  c1.rts = {10u, 0u, 0u, 0u};
  c1.aspects = 1u;
  c1.fullCov = true;
  c1.cTag = 77u;
  tr.d3d9Ops.push_back(c1);
  TbdrD3d9Op d2{};
  d2.kind = TbdrD3d9Op::Kind::Draw;
  d2.opId = 2u;
  d2.rts = {20u, 0u, 0u, 0u};
  d2.colorWriteMask = 1u;
  d2.fullOverColorMask = 1u;
  d2.sampled = {{10u, 0u, 0u}};
  d2.fullscreenWitness = makeValidQuadWitness(64u, 64u);
  tr.d3d9Ops.push_back(d2);
  tr.recordOpenPass({{10u, 2u, 0u, 1u, 77u, false}, {20u, 0u, 1u, 0u, 0u, false}}, false, {},
                    {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
  tr.recordSetSubpassMap({1u, 0u, 255u, 255u, 255u, 255u, 255u, 255u}, {0u});
  tr.recordDraw(2u, {1u, false, false, false, false}, 1u, false, false, {}, {10u}, false,
                {{0u, 1u}}, true);
  tr.recordClosePass({0u, 1u}, 0u, 0u);
  return serializeLoweringTraceV1(tr);
}

std::string buildFusedPlanTrace(std::array<std::uint8_t, 8>& outSubpass1Lp) {
  MultiSubpassFusionRequest req{};
  req.stageCount = 2u;
  req.stages[0].pass = makePassEv(10u, 0u, 1u);
  req.stages[0].rts[0] = {10u, 10u, 64u, 64u, 1u, false, false};
  req.stages[1].pass = makePassEv(20u, 0u, 0u, {10u});
  req.stages[1].rts[0] = {20u, 20u, 64u, 64u, 1u, true, true};
  req.stages[1].tileReadOwningIds[0] = 10u;
  req.stages[1].tileReadCount = 1u;
  req.stages[1].readsOnlyPixelAligned1To1 = true;
  const auto plan = planMultiSubpassTbdrFusion(req);
  check(plan.eligible && plan.stageCount == 2u && plan.tileReadLogicalSlot[1][0] == 1u,
        "expected eligible 2-subpass fusion plan with tile slot 1");
  outSubpass1Lp = plan.logicalToPhysical[1];
  return serializeFusionTraceV1(req, plan);
}

std::string buildSinglePassLoweringTrace(bool fullOver, bool psUsesDiscard, bool psWritesDepth) {
  TbdrLoweringTrace tr{};
  tr.liveOut = {{10u, 0u, 0u}};
  if (psWritesDepth) {
    tr.liveOut.push_back({30u, 1u, 0u});
  }
  TbdrD3d9Op c1{};
  c1.kind = TbdrD3d9Op::Kind::Clear;
  c1.opId = 1u;
  c1.rts = {10u, 0u, 0u, 0u};
  c1.ds = psWritesDepth ? 30u : 0u;
  c1.aspects = psWritesDepth ? 3u : 1u;
  c1.fullCov = true;
  c1.cTag = 11u;
  c1.zTag = psWritesDepth ? 22u : 0u;
  tr.d3d9Ops.push_back(c1);

  TbdrD3d9Op d2{};
  d2.kind = TbdrD3d9Op::Kind::Draw;
  d2.opId = 2u;
  d2.rts = {10u, 0u, 0u, 0u};
  d2.ds = psWritesDepth ? 30u : 0u;
  d2.colorWriteMask = 1u;
  d2.writesDepth = psWritesDepth;
  d2.fullOverColorMask = fullOver ? 1u : 0u;
  if (fullOver) {
    d2.fullscreenWitness = makeValidQuadWitness(64u, 64u);
    d2.fullscreenWitness.psUsesDiscard = psUsesDiscard;
  }
  tr.d3d9Ops.push_back(d2);

  TbdrM4DsAttach ds{};
  if (psWritesDepth) {
    ds.texId = 30u;
    ds.hasDepth = true;
    ds.dLoad = 2u;
    ds.dStore = 1u;
    ds.dClearOp = 1u;
    ds.dClearTag = 22u;
  }
  tr.recordOpenPass({{10u, 2u, 1u, 1u, 11u, false}}, psWritesDepth, ds,
                    {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
  tr.recordDraw(2u, {1u, psWritesDepth, false, false, false}, fullOver ? 1u : 0u, false, false, {},
                {}, false, {}, true);
  tr.recordClosePass({1u}, psWritesDepth ? 1u : 0u, 0u);
  return serializeLoweringTraceV1(tr);
}

void verifyValid(CrossValidatorClient& client, const std::string& trace, const std::string& label) {
  const auto v = client.validateCrossTrace(trace);
  check(v.valid, label + " expected VALID, got REJECT: " + v.reason);
}

void verifyReject(CrossValidatorClient& client, const std::string& trace,
                  const std::string& label) {
  const auto v = client.validateCrossTrace(trace);
  check(!v.valid, label + " expected REJECT, got VALID");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    fail("usage: dxmt9-shader-tbdr-cross-certified-spec <path-to-dxmt9-cross-validator>");
  }

  CrossValidatorClient client;
  std::string err;
  check(client.start(argv[1], &err), "CrossValidatorClient::start failed: " + err);

  const std::string fusedLowering = buildFusedLoweringTrace();
  std::array<std::uint8_t, 8> subpass1Lp{};
  const std::string fusedPlan = buildFusedPlanTrace(subpass1Lp);

  // Scenario 1: SM2 PS fused 2-subpass (all 8 sections).
  std::string sm2FusedTrace;
  {
    const std::vector<u32> words = {
        verTok(false, 2u, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(0u, 0u, /*sampler=*/true, 2u),
        dstTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsageTexcoord, 0u),
        dstTok(kD3DSPR_TEXTURE, 0u, 0x3u),
        opTok(kD3DSIO_TEX, 3u),
        dstTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_TEXTURE, 0u),
        srcTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_TEMP, 0u),
        kD3DSIO_END,
    };
    const auto a = captureShaderArtifacts("sm2_fused_2sp", 0xC0010001ull, false, words,
                                          /*fusedTileS0ToColor1=*/true, /*captureSerialIr=*/true,
                                          /*withTexture0=*/true);
    check(a.usage.psTileCoordProofs[0].kind == PsSamplerTileCoordProof::Kind::TexcoordXY,
          "sm2_fused_2sp expected TexcoordXY proof");
    check((a.usage.samplerMask & 1u) != 0u, "sm2_fused_2sp expected sampler 0 live");
    CrossTraceInput in{};
    in.usageClaim = makeUsageClaim(a.usage, false, {{0u, 1u}});
    in.tbdrCtx = {
        .colorWriteMask = 1u,
        .fullOverColorMask = 1u,
        .fullOverDepth = false,
        .physColorCount = 2u,
        .logToPhys = subpass1Lp,
        .boundSampledTexMask = 1u,
        .extSampledMask = 0u,
        .hasDepthOrStencil = false,
        .tileReadPhys = {0u},
    };
    in.drawOpId = 2u;
    in.subpassIdx = 1u;
    in.serialIrText = a.serialIrText;
    in.d3dbcTraceText = a.d3dbcTraceText;
    in.optTraceText = a.optTraceText;
    in.abiTraceText = a.abiTraceText;
    in.airTraceText = a.airTraceText;
    in.mslTraceText = a.mslTraceText;
    in.loweringTraceText = fusedLowering;
    in.psCoordTraceText = a.psCoordTraceText;
    in.fusionTraceText = fusedPlan;
    sm2FusedTrace = serializeCrossTraceV1(in);
    verifyValid(client, sm2FusedTrace, "pos_1_sm2_ps_fused_2subpass_all8");
  }

  // Scenario 2: SM3 PS vPos fused 2-subpass (all 8 sections).
  {
    std::vector<u32> words = {
        verTok(false, 3u, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(0u, 0u, /*sampler=*/true, 2u),
        dstTok(kD3DSPR_SAMPLER, 0u),
    };
    pushDef(words, 0u, 1.0f / 640.0f, 1.0f / 360.0f, 0.0f, 0.0f);
    words.insert(words.end(), {
                                  opTok(kD3DSIO_MUL, 3u),
                                  dstTok(kD3DSPR_TEMP, 0u, 0x3u),
                                  srcTok(kD3DSPR_MISCTYPE, 0u),
                                  srcTok(kD3DSPR_CONST, 0u),
                                  opTok(kD3DSIO_TEX, 3u),
                                  dstTok(kD3DSPR_TEMP, 1u),
                                  srcTok(kD3DSPR_TEMP, 0u),
                                  srcTok(kD3DSPR_SAMPLER, 0u),
                                  opTok(kD3DSIO_MOV, 2u),
                                  dstTok(kD3DSPR_COLOROUT, 0u),
                                  srcTok(kD3DSPR_TEMP, 1u),
                                  kD3DSIO_END,
                              });
    const auto a = captureShaderArtifacts("sm3_vpos_fused_2sp", 0xC0010002ull, false, words,
                                          /*fusedTileS0ToColor1=*/true, /*captureSerialIr=*/true,
                                          /*withTexture0=*/true);
    check(a.usage.psTileCoordProofs[0].kind == PsSamplerTileCoordProof::Kind::VPos,
          "sm3_vpos_fused_2sp expected VPos proof");
    CrossTraceInput in{};
    in.usageClaim = makeUsageClaim(a.usage, false, {{0u, 1u}});
    in.tbdrCtx = {
        .colorWriteMask = 1u,
        .fullOverColorMask = 1u,
        .fullOverDepth = false,
        .physColorCount = 2u,
        .logToPhys = subpass1Lp,
        .boundSampledTexMask = 1u,
        .extSampledMask = 0u,
        .hasDepthOrStencil = false,
        .tileReadPhys = {0u},
    };
    in.drawOpId = 2u;
    in.subpassIdx = 1u;
    in.serialIrText = a.serialIrText;
    in.d3dbcTraceText = a.d3dbcTraceText;
    in.optTraceText = a.optTraceText;
    in.abiTraceText = a.abiTraceText;
    in.airTraceText = a.airTraceText;
    in.mslTraceText = a.mslTraceText;
    in.loweringTraceText = fusedLowering;
    in.psCoordTraceText = a.psCoordTraceText;
    in.fusionTraceText = fusedPlan;
    verifyValid(client, serializeCrossTraceV1(in), "pos_2_sm3_ps_vpos_fused_2subpass_all8");
  }

  // Scenario 3: SM2 opaque fullscreen overwrite PS with DFW witness.
  std::vector<u32> opaqueWords = {
      verTok(false, 2u, 0u),
      opTok(kD3DSIO_MOV, 2u),
      dstTok(kD3DSPR_COLOROUT, 0u),
      srcTok(kD3DSPR_CONST, 0u),
      kD3DSIO_END,
  };
  const auto opaqueArt = captureShaderArtifacts("sm2_opaque_fullover", 0xC0010003ull, false,
                                                opaqueWords, false, false, false);
  check(opaqueArt.usage.psWrittenColorMask == 1u && !opaqueArt.usage.psUsesDiscard &&
            !opaqueArt.usage.psWritesDepth,
        "sm2_opaque_fullover unexpected usage facts");
  {
    const std::string low = buildSinglePassLoweringTrace(true, false, false);
    CrossTraceInput in{};
    in.usageClaim = makeUsageClaim(opaqueArt.usage, false);
    in.tbdrCtx = {
        .colorWriteMask = 1u,
        .fullOverColorMask = 1u,
        .physColorCount = 1u,
        .logToPhys = {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u},
    };
    in.drawOpId = 2u;
    in.d3dbcTraceText = opaqueArt.d3dbcTraceText;
    in.optTraceText = opaqueArt.optTraceText;
    in.abiTraceText = opaqueArt.abiTraceText;
    in.airTraceText = opaqueArt.airTraceText;
    in.mslTraceText = opaqueArt.mslTraceText;
    in.loweringTraceText = low;
    verifyValid(client, serializeCrossTraceV1(in), "pos_3_sm2_opaque_fullover_dfw");
  }

  // Scenario 4: SM2 texkill discard PS.
  std::string texkillTrace;
  {
    const std::vector<u32> words = {
        verTok(false, 2u, 0u),      opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsageTexcoord, 0u), dstTok(kD3DSPR_TEXTURE, 0u),
        opTok(kD3DSIO_TEXKILL, 1u), dstTok(kD3DSPR_TEXTURE, 0u),
        opTok(kD3DSIO_MOV, 2u),     dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_CONST, 0u),  kD3DSIO_END,
    };
    const auto a =
        captureShaderArtifacts("sm2_texkill", 0xC0010004ull, false, words, false, false, false);
    check(a.usage.psUsesDiscard, "sm2_texkill expected psUsesDiscard");
    const std::string low = buildSinglePassLoweringTrace(false, true, false);
    CrossTraceInput in{};
    in.usageClaim = makeUsageClaim(a.usage, false);
    in.tbdrCtx = {
        .colorWriteMask = 1u,
        .fullOverColorMask = 0u,
        .physColorCount = 1u,
        .logToPhys = {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u},
    };
    in.drawOpId = 2u;
    in.d3dbcTraceText = a.d3dbcTraceText;
    in.optTraceText = a.optTraceText;
    in.abiTraceText = a.abiTraceText;
    in.airTraceText = a.airTraceText;
    in.mslTraceText = a.mslTraceText;
    in.loweringTraceText = low;
    texkillTrace = serializeCrossTraceV1(in);
    verifyValid(client, texkillTrace, "pos_4_sm2_texkill_discard");
  }

  // Scenario 5: SM2 oDepth writer PS.
  std::string oDepthTrace;
  {
    const std::vector<u32> words = {
        verTok(false, 2u, 0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_DEPTHOUT, 0u, 0x1u),
        srcTok(kD3DSPR_CONST, 0u, swz(0, 0, 0, 0)),
        kD3DSIO_END,
    };
    const auto a =
        captureShaderArtifacts("sm2_odepth", 0xC0010005ull, false, words, false, false, false);
    check(a.usage.psWritesDepth, "sm2_odepth expected psWritesDepth");
    const std::string low = buildSinglePassLoweringTrace(false, false, true);
    CrossTraceInput in{};
    in.usageClaim = makeUsageClaim(a.usage, false);
    in.tbdrCtx = {
        .colorWriteMask = 1u,
        .fullOverColorMask = 0u,
        .physColorCount = 1u,
        .logToPhys = {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u},
        .hasDepthOrStencil = true,
    };
    in.drawOpId = 2u;
    in.d3dbcTraceText = a.d3dbcTraceText;
    in.optTraceText = a.optTraceText;
    in.abiTraceText = a.abiTraceText;
    in.airTraceText = a.airTraceText;
    in.mslTraceText = a.mslTraceText;
    in.loweringTraceText = low;
    oDepthTrace = serializeCrossTraceV1(in);
    verifyValid(client, oDepthTrace, "pos_5_sm2_odepth_writer");
  }

  // Scenario 6: Predicated `(p0) mov oC0, c0` and post-RET `label l0; mov oC0, r0; ret`.
  std::string predPsTrace;
  {
    const std::vector<u32> predWords = {
        verTok(false, 3u, 0u),
        opTok(kD3DSIO_SETP, 3u, kCmpGt),
        dstTok(kD3DSPR_PREDICATE, 0u, 0x1u),
        srcTok(kD3DSPR_CONST, 0u),
        srcTok(kD3DSPR_CONST, 1u),
        opTok(kD3DSIO_MOV, 3u, 0u, /*predicated=*/true),
        dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_PREDICATE, 0u, 0xe4u),
        srcTok(kD3DSPR_CONST, 0u),
        kD3DSIO_END,
    };
    const auto a = captureShaderArtifacts("sm3_pred_oc0", 0xC0010006ull, false, predWords, false,
                                          false, false);
    check(a.usage.psWrittenColorMask == 0u, "sm3_pred_oc0 must report psWrittenColorMask == 0");
    CrossTraceInput in{};
    in.usageClaim = makeUsageClaim(a.usage, false);
    in.tbdrCtx = {.colorWriteMask = 1u, .physColorCount = 1u};
    in.d3dbcTraceText = a.d3dbcTraceText;
    in.optTraceText = a.optTraceText;
    in.abiTraceText = a.abiTraceText;
    in.airTraceText = a.airTraceText;
    in.mslTraceText = a.mslTraceText;
    predPsTrace = serializeCrossTraceV1(in);
    verifyValid(client, predPsTrace, "pos_6a_sm3_predicated_oc0");

    const std::vector<u32> postRetWords = {
        verTok(false, 3u, 0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        opTok(kD3DSIO_RET, 0u),
        opTok(kD3DSIO_LABEL, 1u),
        labelTok(0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_TEMP, 0u),
        opTok(kD3DSIO_RET, 0u),
        kD3DSIO_END,
    };
    const auto b = captureShaderArtifacts("sm3_post_ret_oc0", 0xC0010007ull, false, postRetWords,
                                          false, false, false);
    check(b.usage.psWrittenColorMask == 0u, "sm3_post_ret_oc0 must report psWrittenColorMask == 0");
    CrossTraceInput inB{};
    inB.usageClaim = makeUsageClaim(b.usage, false);
    inB.tbdrCtx = {.colorWriteMask = 1u, .physColorCount = 1u};
    inB.d3dbcTraceText = b.d3dbcTraceText;
    inB.optTraceText = b.optTraceText;
    inB.abiTraceText = b.abiTraceText;
    inB.airTraceText = b.airTraceText;
    inB.mslTraceText = b.mslTraceText;
    verifyValid(client, serializeCrossTraceV1(inB), "pos_6b_sm3_post_ret_subroutine_oc0");
  }

  // Scenario 7: VS direct NDC passthrough + non-passthrough VS + fragmentlessDepthOnly.
  std::string nonPassVsTrace;
  {
    const std::vector<u32> passWords = {
        verTok(true, 2u, 0u),        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsagePos, 0u),       dstTok(kD3DSPR_INPUT, 0u),
        opTok(kD3DSIO_DCL, 2u),      dclTok(kUsageTexcoord, 0u),
        dstTok(kD3DSPR_INPUT, 1u),   opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_RASTOUT, 0u), srcTok(kD3DSPR_INPUT, 0u),
        opTok(kD3DSIO_MOV, 2u),      dstTok(kD3DSPR_TEXCRDOUT, 0u),
        srcTok(kD3DSPR_INPUT, 1u),   kD3DSIO_END,
    };
    const auto vsPass =
        captureShaderArtifacts("vs2_ndc_pass", 0xC0010008ull, true, passWords, false, false, false);
    check(vsPass.usage.vsIsDirectNdcPassThrough && vsPass.usage.vsPassthroughTexcoord[0] == 0,
          "vs2_ndc_pass expected direct NDC passthrough + tc0 -> 0");
    CrossTraceInput inP{};
    inP.usageClaim = makeUsageClaim(vsPass.usage, true);
    inP.d3dbcTraceText = vsPass.d3dbcTraceText;
    inP.optTraceText = vsPass.optTraceText;
    inP.abiTraceText = vsPass.abiTraceText;
    inP.airTraceText = vsPass.airTraceText;
    inP.mslTraceText = vsPass.mslTraceText;
    verifyValid(client, serializeCrossTraceV1(inP), "pos_7a_vs2_direct_ndc_passthrough");

    const std::vector<u32> nonPassWords = {
        verTok(true, 2u, 0u),      opTok(kD3DSIO_DCL, 2u),    dclTok(kUsagePos, 0u),
        dstTok(kD3DSPR_INPUT, 0u), opTok(kD3DSIO_ADD, 3u),    dstTok(kD3DSPR_RASTOUT, 0u),
        srcTok(kD3DSPR_INPUT, 0u), srcTok(kD3DSPR_CONST, 0u), kD3DSIO_END,
    };
    const auto vsNon = captureShaderArtifacts("vs2_non_pass", 0xC0010009ull, true, nonPassWords,
                                              false, false, false);
    check(!vsNon.usage.vsIsDirectNdcPassThrough, "vs2_non_pass must not claim passthrough");
    CrossTraceInput inN{};
    inN.usageClaim = makeUsageClaim(vsNon.usage, true);
    inN.d3dbcTraceText = vsNon.d3dbcTraceText;
    inN.optTraceText = vsNon.optTraceText;
    inN.abiTraceText = vsNon.abiTraceText;
    inN.airTraceText = vsNon.airTraceText;
    inN.mslTraceText = vsNon.mslTraceText;
    nonPassVsTrace = serializeCrossTraceV1(inN);
    verifyValid(client, nonPassVsTrace, "pos_7b_vs2_non_passthrough");

    CrossTraceInput inF{};
    inF.usageClaim = makeUsageClaim(opaqueArt.usage, false, {}, /*fragmentlessDepthOnly=*/true);
    inF.tbdrCtx = {.colorWriteMask = 0u, .hasDepthOrStencil = true};
    inF.d3dbcTraceText = opaqueArt.d3dbcTraceText;
    inF.optTraceText = opaqueArt.optTraceText;
    inF.abiTraceText = opaqueArt.abiTraceText;
    inF.airTraceText = opaqueArt.airTraceText;
    inF.mslTraceText = opaqueArt.mslTraceText;
    verifyValid(client, serializeCrossTraceV1(inF), "pos_7c_fragmentless_depth_only");
  }

  // ── Constant-matrix affine VS position transforms (ColMajorMat4 / RowMajorMat4) ──
  {
    auto verifyVsBundle = [&](const std::string& label, std::uint64_t hash,
                              const std::vector<u32>& words) {
      const auto a = captureShaderArtifacts(label, hash, true, words, false, false, false);
      CrossTraceInput in{};
      in.usageClaim = makeUsageClaim(a.usage, true);
      in.d3dbcTraceText = a.d3dbcTraceText;
      in.optTraceText = a.optTraceText;
      in.abiTraceText = a.abiTraceText;
      in.airTraceText = a.airTraceText;
      in.mslTraceText = a.mslTraceText;
      return std::pair{a.usage, serializeCrossTraceV1(in)};
    };

    // vs_3_0 ColMajorMat4 (c1*v0.y + c0*v0.x + c2*v0.z + c3*v0.w) + o1.zw written before o1.xy.
    std::vector<u32> colWords = {
        verTok(true, 3u, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsagePos, 0u),
        dstTok(kD3DSPR_INPUT, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsageTexcoord, 0u),
        dstTok(kD3DSPR_INPUT, 1u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsagePos, 0u),
        dstTok(kD3DSPR_TEXCRDOUT, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsageTexcoord, 0u),
        dstTok(kD3DSPR_TEXCRDOUT, 1u),
        opTok(kD3DSIO_MUL, 3u),
        dstTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_CONST, 1u),
        srcTok(kD3DSPR_INPUT, 0u, swz(1, 1, 1, 1)),
        opTok(kD3DSIO_MAD, 4u),
        dstTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        srcTok(kD3DSPR_INPUT, 0u, swz(0, 0, 0, 0)),
        srcTok(kD3DSPR_TEMP, 0u),
        opTok(kD3DSIO_MAD, 4u),
        dstTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_CONST, 2u),
        srcTok(kD3DSPR_INPUT, 0u, swz(2, 2, 2, 2)),
        srcTok(kD3DSPR_TEMP, 0u),
        opTok(kD3DSIO_MAD, 4u),
        dstTok(kD3DSPR_TEXCRDOUT, 0u),
        srcTok(kD3DSPR_CONST, 3u),
        srcTok(kD3DSPR_INPUT, 0u, swz(3, 3, 3, 3)),
        srcTok(kD3DSPR_TEMP, 0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_TEXCRDOUT, 1u, 0xcu),
        srcTok(kD3DSPR_CONST, 4u, swz(0, 1, 0, 1)),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_TEXCRDOUT, 1u, 0x3u),
        srcTok(kD3DSPR_INPUT, 1u),
        kD3DSIO_END,
    };
    const auto [colUsage, colTrace] = verifyVsBundle("vs3_col_mat4", 0xC0010040ull, colWords);
    check(colUsage.vsPosTransform.kind == VsPosTransformKind::ColMajorMat4,
          "vs3_col_mat4 expected ColMajorMat4");
    check(colUsage.vsPosTransform.constRegs == std::array<std::uint16_t, 4>{0u, 1u, 2u, 3u},
          "vs3_col_mat4 expected constRegs {0,1,2,3}");
    check(colUsage.vsPassthroughTexcoord[0] == 0 && colUsage.vsPassthroughTexcoordZWMask == 0u,
          "vs3_col_mat4 expected tc0->0 and ZWMask==0");
    verifyValid(client, colTrace, "pos_vs3_col_mat4_zw_before_xy");
    auto badRegTrace = colTrace;
    replaceFieldOnFirstPrefixLine(badRegTrace, "VS_POS_XFORM ", 5u, "4",
                                  "mut_vs3_col_mat4_const_reg_mismatch");
    verifyReject(client, badRegTrace, "mut_vs3_col_mat4_const_reg_mismatch");

    // vs_2_0 RowMajorMat4 via dp4 x4 (c4..c7).
    const std::vector<u32> dp4Words = {
        verTok(true, 2u, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsagePos, 0u),
        dstTok(kD3DSPR_INPUT, 0u),
        opTok(kD3DSIO_DP4, 3u),
        dstTok(kD3DSPR_RASTOUT, 0u, 0x1u),
        srcTok(kD3DSPR_INPUT, 0u),
        srcTok(kD3DSPR_CONST, 4u),
        opTok(kD3DSIO_DP4, 3u),
        dstTok(kD3DSPR_RASTOUT, 0u, 0x2u),
        srcTok(kD3DSPR_INPUT, 0u),
        srcTok(kD3DSPR_CONST, 5u),
        opTok(kD3DSIO_DP4, 3u),
        dstTok(kD3DSPR_RASTOUT, 0u, 0x4u),
        srcTok(kD3DSPR_INPUT, 0u),
        srcTok(kD3DSPR_CONST, 6u),
        opTok(kD3DSIO_DP4, 3u),
        dstTok(kD3DSPR_RASTOUT, 0u, 0x8u),
        srcTok(kD3DSPR_INPUT, 0u),
        srcTok(kD3DSPR_CONST, 7u),
        kD3DSIO_END,
    };
    const auto [dp4Usage, dp4Trace] = verifyVsBundle("vs2_row_dp4", 0xC0010041ull, dp4Words);
    check(dp4Usage.vsPosTransform.kind == VsPosTransformKind::RowMajorMat4 &&
              dp4Usage.vsPosTransform.constRegs == std::array<std::uint16_t, 4>{4u, 5u, 6u, 7u},
          "vs2_row_dp4 expected RowMajorMat4 {4,5,6,7}");
    verifyValid(client, dp4Trace, "pos_vs2_row_dp4");

    // vs_2_0 RowMajorMat4 via m4x4 (c8..c11).
    const std::vector<u32> m4x4Words = {
        verTok(true, 2u, 0u),      opTok(kD3DSIO_DCL, 2u),    dclTok(kUsagePos, 0u),
        dstTok(kD3DSPR_INPUT, 0u), opTok(kD3DSIO_M4x4, 3u),   dstTok(kD3DSPR_RASTOUT, 0u),
        srcTok(kD3DSPR_INPUT, 0u), srcTok(kD3DSPR_CONST, 8u), kD3DSIO_END,
    };
    const auto [m4x4Usage, m4x4Trace] = verifyVsBundle("vs2_row_m4x4", 0xC0010042ull, m4x4Words);
    check(m4x4Usage.vsPosTransform.kind == VsPosTransformKind::RowMajorMat4 &&
              m4x4Usage.vsPosTransform.constRegs == std::array<std::uint16_t, 4>{8u, 9u, 10u, 11u},
          "vs2_row_m4x4 expected RowMajorMat4 {8,9,10,11}");
    verifyValid(client, m4x4Trace, "pos_vs2_row_m4x4");

    // Negative: DEF c0 override must disqualify ColMajorMat4.
    std::vector<u32> defWords = {verTok(true, 3u, 0u)};
    pushDef(defWords, 0u, 1.0f, 0.0f, 0.0f, 0.0f);
    defWords.insert(defWords.end(), colWords.begin() + 1, colWords.end());
    const auto [defUsage, defTrace] =
        verifyVsBundle("vs3_col_def_override", 0xC0010043ull, defWords);
    check(defUsage.vsPosTransform.kind == VsPosTransformKind::None,
          "vs3_col_def_override must fail closed");
    verifyValid(client, defTrace, "vs3_col_def_override_valid_none");
    auto defMut = defTrace;
    replaceFirstOrFail(defMut, "\nTBDR_CTX ", "\nVS_POS_XFORM 2 0 1 2 3\nTBDR_CTX ",
                       "mut_vs3_col_def_override_claim");
    verifyReject(client, defMut, "mut_vs3_col_def_override_claim");

    // Negative: missing axis (only 3 of 4 axes) must fail closed.
    const std::vector<u32> missWords = {
        verTok(true, 3u, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsagePos, 0u),
        dstTok(kD3DSPR_INPUT, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsagePos, 0u),
        dstTok(kD3DSPR_TEXCRDOUT, 0u),
        opTok(kD3DSIO_MUL, 3u),
        dstTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        srcTok(kD3DSPR_INPUT, 0u, swz(0, 0, 0, 0)),
        opTok(kD3DSIO_MAD, 4u),
        dstTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_CONST, 1u),
        srcTok(kD3DSPR_INPUT, 0u, swz(1, 1, 1, 1)),
        srcTok(kD3DSPR_TEMP, 0u),
        opTok(kD3DSIO_MAD, 4u),
        dstTok(kD3DSPR_TEXCRDOUT, 0u),
        srcTok(kD3DSPR_CONST, 2u),
        srcTok(kD3DSPR_INPUT, 0u, swz(2, 2, 2, 2)),
        srcTok(kD3DSPR_TEMP, 0u),
        kD3DSIO_END,
    };
    const auto [missUsage, missTrace] =
        verifyVsBundle("vs3_col_missing_axis", 0xC0010044ull, missWords);
    check(missUsage.vsPosTransform.kind == VsPosTransformKind::None,
          "vs3_col_missing_axis must fail closed");
    verifyValid(client, missTrace, "vs3_col_missing_axis_valid_none");
    auto missMut = missTrace;
    replaceFirstOrFail(missMut, "\nTBDR_CTX ", "\nVS_POS_XFORM 2 0 1 2 3\nTBDR_CTX ",
                       "mut_vs3_col_missing_axis_claim");
    verifyReject(client, missMut, "mut_vs3_col_missing_axis_claim");

    // ── FXC float4(v0.xyz, 1.0) MAD idiom (DirectNdcW1 = 4, RowMajorMat4W1 = 5) ──
    std::vector<u32> ndcW1Words = {verTok(true, 3u, 0u)};
    pushDef(ndcW1Words, 0u, 1.0f, 0.0f, 0.0f, 0.0f);
    ndcW1Words.insert(ndcW1Words.end(), {
                                            opTok(kD3DSIO_DCL, 2u),
                                            dclTok(kUsagePos, 0u),
                                            dstTok(kD3DSPR_INPUT, 0u),
                                            opTok(kD3DSIO_DCL, 2u),
                                            dclTok(kUsagePos, 0u),
                                            dstTok(kD3DSPR_TEXCRDOUT, 0u),
                                            opTok(kD3DSIO_MAD, 4u),
                                            dstTok(kD3DSPR_TEXCRDOUT, 0u),
                                            srcTok(kD3DSPR_INPUT, 0u, swz(0, 1, 2, 0)),
                                            srcTok(kD3DSPR_CONST, 0u, swz(0, 0, 0, 1)),
                                            srcTok(kD3DSPR_CONST, 0u, swz(1, 1, 1, 0)),
                                            kD3DSIO_END,
                                        });
    const auto [ndcW1Usage, ndcW1Trace] =
        verifyVsBundle("vs3_direct_ndc_w1", 0xC0010045ull, ndcW1Words);
    check(ndcW1Usage.vsPosTransform.kind == VsPosTransformKind::DirectNdcW1 &&
              !ndcW1Usage.vsIsDirectNdcPassThrough,
          "vs3_direct_ndc_w1 expected DirectNdcW1 and vsIsDirectNdcPassThrough=false");
    verifyValid(client, ndcW1Trace, "pos_vs3_direct_ndc_w1");

    std::vector<u32> rowW1Words = {verTok(true, 3u, 0u)};
    pushDef(rowW1Words, 4u, 1.0f, 0.0f, 0.0f, 0.0f);
    rowW1Words.insert(rowW1Words.end(), {
                                            opTok(kD3DSIO_DCL, 2u),
                                            dclTok(kUsagePos, 0u),
                                            dstTok(kD3DSPR_INPUT, 0u),
                                            opTok(kD3DSIO_DCL, 2u),
                                            dclTok(kUsagePos, 0u),
                                            dstTok(kD3DSPR_TEXCRDOUT, 0u),
                                            opTok(kD3DSIO_MAD, 4u),
                                            dstTok(kD3DSPR_TEMP, 0u),
                                            srcTok(kD3DSPR_INPUT, 0u, swz(0, 1, 2, 0)),
                                            srcTok(kD3DSPR_CONST, 4u, swz(0, 0, 0, 1)),
                                            srcTok(kD3DSPR_CONST, 4u, swz(1, 1, 1, 0)),
                                            opTok(kD3DSIO_DP4, 3u),
                                            dstTok(kD3DSPR_TEXCRDOUT, 0u, 0x1u),
                                            srcTok(kD3DSPR_TEMP, 0u),
                                            srcTok(kD3DSPR_CONST, 0u),
                                            opTok(kD3DSIO_DP4, 3u),
                                            dstTok(kD3DSPR_TEXCRDOUT, 0u, 0x2u),
                                            srcTok(kD3DSPR_TEMP, 0u),
                                            srcTok(kD3DSPR_CONST, 1u),
                                            opTok(kD3DSIO_DP4, 3u),
                                            dstTok(kD3DSPR_TEXCRDOUT, 0u, 0x4u),
                                            srcTok(kD3DSPR_TEMP, 0u),
                                            srcTok(kD3DSPR_CONST, 2u),
                                            opTok(kD3DSIO_DP4, 3u),
                                            dstTok(kD3DSPR_TEXCRDOUT, 0u, 0x8u),
                                            srcTok(kD3DSPR_TEMP, 0u),
                                            srcTok(kD3DSPR_CONST, 3u),
                                            kD3DSIO_END,
                                        });
    const auto [rowW1Usage, rowW1Trace] =
        verifyVsBundle("vs3_row_mat4_w1", 0xC0010046ull, rowW1Words);
    check(rowW1Usage.vsPosTransform.kind == VsPosTransformKind::RowMajorMat4W1 &&
              rowW1Usage.vsPosTransform.constRegs == std::array<std::uint16_t, 4>{0u, 1u, 2u, 3u},
          "vs3_row_mat4_w1 expected RowMajorMat4W1 {0,1,2,3}");
    verifyValid(client, rowW1Trace, "pos_vs3_row_mat4_w1");

    // Negative: wrong def constant bits must fail closed.
    std::vector<u32> badDefW1Words = {verTok(true, 3u, 0u)};
    pushDef(badDefW1Words, 0u, 0.5f, 0.0f, 0.0f, 0.0f);
    badDefW1Words.insert(badDefW1Words.end(), ndcW1Words.begin() + 7, ndcW1Words.end());
    const auto [badDefW1Usage, badDefW1Trace] =
        verifyVsBundle("vs3_direct_ndc_w1_bad_def", 0xC0010047ull, badDefW1Words);
    check(badDefW1Usage.vsPosTransform.kind == VsPosTransformKind::None,
          "vs3_direct_ndc_w1_bad_def must fail closed");
    verifyValid(client, badDefW1Trace, "vs3_direct_ndc_w1_bad_def_valid_none");
    auto badDefW1Mut = badDefW1Trace;
    replaceFirstOrFail(badDefW1Mut, "\nTBDR_CTX ", "\nVS_POS_XFORM 4 0 0 0 0\nTBDR_CTX ",
                       "mut_vs3_direct_ndc_w1_bad_def_claim");
    verifyReject(client, badDefW1Mut, "mut_vs3_direct_ndc_w1_bad_def_claim");

    // Negative: mixing v0 and r0 (w=1) across dp4 lanes must fail closed.
    std::vector<u32> mixW1Words = rowW1Words;
    mixW1Words[mixW1Words.size() - 3u] = srcTok(kD3DSPR_INPUT, 0u);
    const auto [mixW1Usage, mixW1Trace] =
        verifyVsBundle("vs3_row_mat4_w1_mixed", 0xC0010048ull, mixW1Words);
    check(mixW1Usage.vsPosTransform.kind == VsPosTransformKind::None,
          "vs3_row_mat4_w1_mixed must fail closed");
    verifyValid(client, mixW1Trace, "vs3_row_mat4_w1_mixed_valid_none");
    auto mixW1Mut = mixW1Trace;
    replaceFirstOrFail(mixW1Mut, "\nTBDR_CTX ", "\nVS_POS_XFORM 5 0 1 2 3\nTBDR_CTX ",
                       "mut_vs3_row_mat4_w1_mixed_claim");
    verifyReject(client, mixW1Mut, "mut_vs3_row_mat4_w1_mixed_claim");
  }

  // ── 12 live cross-domain trace mutations (all must REJECT) ───────────────
  {
    auto m1 = texkillTrace;
    replaceFieldOnFirstPrefixLine(m1, "USAGE ", 3u, "0", "mut_cross_hide_discard");
    verifyReject(client, m1, "mut_cross_hide_discard");

    auto m2 = texkillTrace;
    replaceFieldOnFirstPrefixLine(m2, "TBDR_CTX ", 2u, "1", "mut_cross_discard_with_fullover");
    verifyReject(client, m2, "mut_cross_discard_with_fullover");

    auto m3 = oDepthTrace;
    replaceFieldOnFirstPrefixLine(m3, "USAGE ", 4u, "0", "mut_cross_hide_depth_write");
    verifyReject(client, m3, "mut_cross_hide_depth_write");

    auto m4 = oDepthTrace;
    replaceFieldOnFirstPrefixLine(m4, "USAGE ", 7u, "1", "mut_cross_fragmentless_on_depth_write");
    replaceFieldOnFirstPrefixLine(m4, "TBDR_CTX ", 1u, "0", "mut_cross_fragmentless_cwm");
    verifyReject(client, m4, "mut_cross_fragmentless_on_depth_write");

    auto m5 = sm2FusedTrace;
    replaceFieldOnFirstPrefixLine(m5, "USAGE ", 2u, "0", "mut_cross_drop_live_sampler");
    verifyReject(client, m5, "mut_cross_drop_live_sampler");

    auto m6 = predPsTrace;
    replaceFieldOnFirstPrefixLine(m6, "USAGE ", 5u, "1", "mut_cross_false_ps_written_mask");
    verifyReject(client, m6, "mut_cross_false_ps_written_mask");

    auto m7 = nonPassVsTrace;
    replaceFieldOnFirstPrefixLine(m7, "USAGE ", 6u, "1", "mut_cross_false_vs_passthrough");
    verifyReject(client, m7, "mut_cross_false_vs_passthrough");

    auto m8 = sm2FusedTrace;
    const auto airPos = m8.find("BEGIN_AIR_TRACE\n");
    check(airPos != std::string::npos, "missing BEGIN_AIR_TRACE");
    const auto airTilePos = m8.find("PARAM TILE 1\n", airPos);
    check(airTilePos != std::string::npos, "missing AIR PARAM TILE 1");
    m8.replace(airTilePos, std::string_view("PARAM TILE 1\n").size(), "PARAM TILE 5\n");
    verifyReject(client, m8, "mut_cross_air_tile_slot_mismatch");

    auto m9 = sm2FusedTrace;
    const auto mslPos = m9.find("BEGIN_MSL\n");
    check(mslPos != std::string::npos, "missing BEGIN_MSL");
    const auto mslTilePos = m9.find("PARAM TILE 0 1\n", mslPos);
    check(mslTilePos != std::string::npos, "missing MSL PARAM TILE 0 1");
    m9.replace(mslTilePos, std::string_view("PARAM TILE 0 1\n").size(), "PARAM TILE 0 5\n");
    verifyReject(client, m9, "mut_cross_msl_tile_slot_mismatch");

    auto m10 = sm2FusedTrace;
    replaceFieldOnFirstPrefixLine(m10, "TBDR_CTX ", 6u, "255", "mut_cross_tbdr_unmapped_tile_slot");
    verifyReject(client, m10, "mut_cross_tbdr_unmapped_tile_slot");

    auto m11 = sm2FusedTrace;
    replaceFieldOnFirstPrefixLine(m11, "TBDR_CTX ", 5u, "0", "mut_cross_tbdr_alias_output_slot");
    verifyReject(client, m11, "mut_cross_tbdr_alias_output_slot");

    auto m12 = sm2FusedTrace;
    replaceFirstOrFail(m12, " 1 10 1 0 1\n", " 1 10 1 0 5\n",
                       "mut_cross_lowering_md2_shader_mismatch");
    verifyReject(client, m12, "mut_cross_lowering_md2_shader_mismatch");

    auto m13 = sm2FusedTrace;
    const auto mtlbPos = m13.find("MTLB_HEX ");
    check(mtlbPos != std::string::npos, "missing MTLB_HEX inside BEGIN_AIR_TRACE");
    const auto mtlbEnd = m13.find('\n', mtlbPos);
    check(mtlbEnd != std::string::npos, "missing newline after MTLB_HEX");
    m13.erase(mtlbPos, (mtlbEnd - mtlbPos) + 1u);
    verifyReject(client, m13, "mut_wave3b_cross_missing_mtlb_hex");

    auto m14 = sm2FusedTrace;
    const auto mtlbPos2 = m14.find("MTLB_HEX ");
    check(mtlbPos2 != std::string::npos, "missing MTLB_HEX for sha256 mutation");
    const auto hashHexPos = m14.find("48415348", mtlbPos2);  // ASCII "HASH" in hex
    check(hashHexPos != std::string::npos, "missing MTLB HASH tag in hex");
    const std::size_t flipPos = hashHexPos + 12u;  // skip "HASH" (8 hex) + len u16 (4 hex)
    check(flipPos < m14.size(), "MTLB HASH flip offset OOB");
    m14[flipPos] = (m14[flipPos] == '0') ? '1' : '0';
    verifyReject(client, m14, "mut_wave3b_cross_corrupted_mtlb_sha256");
  }

  // ── Extended VS control-flow / predicated rejection parity ──────────────
  {
    auto checkVsRejected = [&](const std::string& label, std::uint64_t hash,
                               const std::vector<u32>& words) {
      const auto a = captureShaderArtifacts(label, hash, true, words, false, false, false);
      check(!a.usage.vsIsDirectNdcPassThrough, label + ": expected vsIsDirectNdcPassThrough=false");
      CrossTraceInput in{};
      in.usageClaim = makeUsageClaim(a.usage, true);
      in.d3dbcTraceText = a.d3dbcTraceText;
      in.optTraceText = a.optTraceText;
      in.abiTraceText = a.abiTraceText;
      in.airTraceText = a.airTraceText;
      in.mslTraceText = a.mslTraceText;
      const std::string validTrace = serializeCrossTraceV1(in);
      verifyValid(client, validTrace, label + "_valid");
      auto mutated = validTrace;
      replaceFieldOnFirstPrefixLine(mutated, "USAGE ", 6u, "1", label + "_mut_true");
      verifyReject(client, mutated, label + "_mut_true");
    };

    // SM3 VS with subroutine CALL/RET/LABEL.
    checkVsRejected("vs3_label_ret", 0xC0010010ull,
                    {
                        verTok(true, 3u, 0u),
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_INPUT, 0u),
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        opTok(kD3DSIO_CALL, 1u),
                        labelTok(0u),
                        opTok(kD3DSIO_RET, 0u),
                        opTok(kD3DSIO_LABEL, 1u),
                        labelTok(0u),
                        opTok(kD3DSIO_MOV, 2u),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        srcTok(kD3DSPR_INPUT, 0u),
                        opTok(kD3DSIO_RET, 0u),
                        kD3DSIO_END,
                    });
    // SM3 VS with REP/BREAK/ENDREP.
    checkVsRejected("vs3_break", 0xC0010011ull,
                    {
                        verTok(true, 3u, 0u),
                        opTok(kD3DSIO_DEFI, 5u),
                        dstTok(kD3DSPR_CONSTINT, 0u),
                        1u,
                        0u,
                        0u,
                        0u,
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_INPUT, 0u),
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        opTok(kD3DSIO_MOV, 2u),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        srcTok(kD3DSPR_INPUT, 0u),
                        opTok(kD3DSIO_REP, 1u),
                        srcTok(kD3DSPR_CONSTINT, 0u),
                        opTok(kD3DSIO_BREAK, 0u),
                        opTok(kD3DSIO_ENDREP, 0u),
                        kD3DSIO_END,
                    });
    // SM3 VS with REP/BREAKC/ENDREP.
    checkVsRejected("vs3_breakc", 0xC0010012ull,
                    {
                        verTok(true, 3u, 0u),
                        opTok(kD3DSIO_DEFI, 5u),
                        dstTok(kD3DSPR_CONSTINT, 0u),
                        1u,
                        0u,
                        0u,
                        0u,
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_INPUT, 0u),
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        opTok(kD3DSIO_MOV, 2u),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        srcTok(kD3DSPR_INPUT, 0u),
                        opTok(kD3DSIO_REP, 1u),
                        srcTok(kD3DSPR_CONSTINT, 0u),
                        opTok(kD3DSIO_BREAKC, 2u, kCmpGt),
                        srcTok(kD3DSPR_CONST, 0u),
                        srcTok(kD3DSPR_CONST, 1u),
                        opTok(kD3DSIO_ENDREP, 0u),
                        kD3DSIO_END,
                    });
    // SM3 VS with REP/BREAKP/ENDREP.
    checkVsRejected("vs3_breakp", 0xC0010013ull,
                    {
                        verTok(true, 3u, 0u),
                        opTok(kD3DSIO_DEFI, 5u),
                        dstTok(kD3DSPR_CONSTINT, 0u),
                        1u,
                        0u,
                        0u,
                        0u,
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_INPUT, 0u),
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        opTok(kD3DSIO_SETP, 3u, kCmpGt),
                        dstTok(kD3DSPR_PREDICATE, 0u, 0x1u),
                        srcTok(kD3DSPR_CONST, 0u),
                        srcTok(kD3DSPR_CONST, 1u),
                        opTok(kD3DSIO_MOV, 2u),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        srcTok(kD3DSPR_INPUT, 0u),
                        opTok(kD3DSIO_REP, 1u),
                        srcTok(kD3DSPR_CONSTINT, 0u),
                        opTok(kD3DSIO_BREAKP, 1u),
                        srcTok(kD3DSPR_PREDICATE, 0u),
                        opTok(kD3DSIO_ENDREP, 0u),
                        kD3DSIO_END,
                    });
    // SM3 VS with predicated MOV oPos, v0.
    checkVsRejected("vs3_pred_mov", 0xC0010014ull,
                    {
                        verTok(true, 3u, 0u),
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_INPUT, 0u),
                        opTok(kD3DSIO_DCL, 2u),
                        dclTok(kUsagePos, 0u),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        opTok(kD3DSIO_SETP, 3u, kCmpGt),
                        dstTok(kD3DSPR_PREDICATE, 0u, 0x1u),
                        srcTok(kD3DSPR_CONST, 0u),
                        srcTok(kD3DSPR_CONST, 1u),
                        opTok(kD3DSIO_MOV, 3u, 0u, /*predicated=*/true),
                        dstTok(kD3DSPR_TEXCRDOUT, 0u),
                        srcTok(kD3DSPR_PREDICATE, 0u, 0xe4u),
                        srcTok(kD3DSPR_INPUT, 0u),
                        kD3DSIO_END,
                    });
  }

  // ── Extended PS DEFI/DEFB, LABEL, and top-level BREAK parity ────────────
  {
    const std::vector<u32> psMetaWords = {
        verTok(false, 3u, 0u),
        opTok(kD3DSIO_DEFI, 5u),
        dstTok(kD3DSPR_CONSTINT, 0u),
        1u,
        0u,
        0u,
        0u,
        opTok(kD3DSIO_DEFB, 2u),
        dstTok(kD3DSPR_CONSTBOOL, 0u),
        1u,
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        kD3DSIO_END,
    };
    const auto aMeta = captureShaderArtifacts("ps3_defi_defb", 0xC0010015ull, false, psMetaWords,
                                              false, false, false);
    check(aMeta.usage.psWrittenColorMask == 1u,
          "ps3_defi_defb must keep unconditional psWrittenColorMask == 1");
    CrossTraceInput inMeta{};
    inMeta.usageClaim = makeUsageClaim(aMeta.usage, false);
    inMeta.tbdrCtx = {.colorWriteMask = 1u, .physColorCount = 1u};
    inMeta.d3dbcTraceText = aMeta.d3dbcTraceText;
    inMeta.optTraceText = aMeta.optTraceText;
    inMeta.abiTraceText = aMeta.abiTraceText;
    inMeta.airTraceText = aMeta.airTraceText;
    inMeta.mslTraceText = aMeta.mslTraceText;
    verifyValid(client, serializeCrossTraceV1(inMeta), "ps3_defi_defb_valid");

    // Top-level LABEL before oC0 write stops unconditional mask scanning.
    const std::vector<u32> psLabelWords = {
        verTok(false, 3u, 0u),
        opTok(kD3DSIO_LABEL, 1u),
        labelTok(0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        opTok(kD3DSIO_RET, 0u),
        kD3DSIO_END,
    };
    const ShaderRef psLabelRef = makeShaderRef(0xC0010016ull, psLabelWords);
    const auto psLabelDec =
        dxmt9::translator::test::decodeD3DBytecodeForTest(psLabelRef, false, {});
    const auto psLabelUsage = analyzeShaderUsageForTbdr(psLabelDec, false);
    check(psLabelUsage.psWrittenColorMask == 0u,
          "ps3_label_before_oc0 must report psWrittenColorMask == 0");

    // Top-level BREAK before oC0 write stops unconditional mask scanning.
    const std::vector<u32> psBreakWords = {
        verTok(false, 3u, 0u),        opTok(kD3DSIO_BREAK, 0u),  opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_COLOROUT, 0u), srcTok(kD3DSPR_CONST, 0u), kD3DSIO_END,
    };
    const ShaderRef psBreakRef = makeShaderRef(0xC0010017ull, psBreakWords);
    const auto psBreakDec =
        dxmt9::translator::test::decodeD3DBytecodeForTest(psBreakRef, false, {});
    const auto psBreakUsage = analyzeShaderUsageForTbdr(psBreakDec, false);
    check(psBreakUsage.psWrittenColorMask == 0u,
          "ps3_top_level_break_before_oc0 must report psWrittenColorMask == 0");

    // Inlined PS subroutine (`CALL l0; RET; LABEL l0; MOV oC0, c0; RET`):
    // internal call markers keep `cfDepth == 1` so `oC0` write is not unconditional.
    const std::vector<u32> psCallWords = {
        verTok(false, 3u, 0u),
        opTok(kD3DSIO_CALL, 1u),
        labelTok(0u),
        opTok(kD3DSIO_RET, 0u),
        opTok(kD3DSIO_LABEL, 1u),
        labelTok(0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        opTok(kD3DSIO_RET, 0u),
        kD3DSIO_END,
    };
    const auto aCall = captureShaderArtifacts("ps3_inlined_call_oc0", 0xC0010018ull, false,
                                              psCallWords, false, false, false);
    check(aCall.usage.psWrittenColorMask == 0u,
          "ps3_inlined_call_oc0 must report psWrittenColorMask == 0");
    CrossTraceInput inCall{};
    inCall.usageClaim = makeUsageClaim(aCall.usage, false);
    inCall.tbdrCtx = {.colorWriteMask = 1u, .physColorCount = 1u};
    inCall.d3dbcTraceText = aCall.d3dbcTraceText;
    inCall.optTraceText = aCall.optTraceText;
    inCall.abiTraceText = aCall.abiTraceText;
    inCall.airTraceText = aCall.airTraceText;
    inCall.mslTraceText = aCall.mslTraceText;
    verifyValid(client, serializeCrossTraceV1(inCall), "ps3_inlined_call_oc0_valid");
  }

  // ── Fused SM3 TEXLDL canonicalization + pure-DCE compaction scenario ────
  {
    const std::vector<u32> texldlWords = {
        verTok(false, 3u, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(kUsageTexcoord, 0u),
        dstTok(kD3DSPR_INPUT, 0u),
        opTok(kD3DSIO_DCL, 2u),
        dclTok(0u, 0u, /*sampler=*/true, 2u),
        dstTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_TEMP, 0u, 0x3u),
        srcTok(kD3DSPR_INPUT, 0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_TEMP, 0u, 0xcu),
        srcTok(kD3DSPR_CONST, 1u),
        opTok(kD3DSIO_TEXLDL, 3u),
        dstTok(kD3DSPR_TEMP, 1u),
        srcTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_ADD, 3u),
        dstTok(kD3DSPR_TEMP, 1u),
        srcTok(kD3DSPR_TEMP, 1u),
        srcTok(kD3DSPR_CONST, 0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_TEMP, 1u),
        kD3DSIO_END,
    };
    const auto a = captureShaderArtifacts("sm3_texldl_fused", 0xC0010019ull, false, texldlWords,
                                          /*fusedTileS0ToColor1=*/true, /*captureSerialIr=*/true,
                                          /*withTexture0=*/true);
    CrossTraceInput in{};
    in.usageClaim = makeUsageClaim(a.usage, false, {{0u, 1u}});
    in.tbdrCtx = {
        .colorWriteMask = 1u,
        .fullOverColorMask = 1u,
        .fullOverDepth = false,
        .physColorCount = 2u,
        .logToPhys = subpass1Lp,
        .boundSampledTexMask = 1u,
        .extSampledMask = 0u,
        .hasDepthOrStencil = false,
        .tileReadPhys = {0u},
    };
    in.drawOpId = 2u;
    in.subpassIdx = 1u;
    in.serialIrText = a.serialIrText;
    in.d3dbcTraceText = a.d3dbcTraceText;
    in.optTraceText = a.optTraceText;
    in.abiTraceText = a.abiTraceText;
    in.airTraceText = a.airTraceText;
    in.mslTraceText = a.mslTraceText;
    in.loweringTraceText = fusedLowering;
    in.psCoordTraceText = a.psCoordTraceText;
    in.fusionTraceText = fusedPlan;
    verifyValid(client, serializeCrossTraceV1(in), "sm3_texldl_fused_canon_dce_valid");
  }

  // ── Runtime DXMT9_CERTIFY_CROSS API & stats check ───────────────────────
  {
    struct ScopedEnvVar {
      const char* name;
      std::string saved;
      bool had = false;
      explicit ScopedEnvVar(const char* n) : name(n) {
        if (const char* v = std::getenv(n)) {
          saved = v;
          had = true;
        }
      }
      ~ScopedEnvVar() {
        if (had) {
          ::setenv(name, saved.c_str(), 1);
        } else {
          ::unsetenv(name);
        }
      }
    };
    ScopedEnvVar savedMode("DXMT9_CERTIFY_CROSS");
    ScopedEnvVar savedPath("DXMT9_CERTIFY_CROSS_VALIDATOR");
    ::unsetenv("DXMT9_CERTIFY_CROSS");
    check(runtimeCrossCertifyMode() == RuntimeCrossCertifyMode::Off, "unset must be Off");
    ::setenv("DXMT9_CERTIFY_CROSS", "0", 1);
    check(runtimeCrossCertifyMode() == RuntimeCrossCertifyMode::Off, "0 must be Off");
    ::setenv("DXMT9_CERTIFY_CROSS", "1", 1);
    check(runtimeCrossCertifyMode() == RuntimeCrossCertifyMode::Log, "1 must be Log");
    ::setenv("DXMT9_CERTIFY_CROSS", "log", 1);
    check(runtimeCrossCertifyMode() == RuntimeCrossCertifyMode::Log, "log must be Log");
    ::setenv("DXMT9_CERTIFY_CROSS", "strict", 1);
    check(runtimeCrossCertifyMode() == RuntimeCrossCertifyMode::Strict, "strict must be Strict");
    ::setenv("DXMT9_CERTIFY_CROSS", "abort", 1);
    check(runtimeCrossCertifyMode() == RuntimeCrossCertifyMode::Strict, "abort must be Strict");
    ::setenv("DXMT9_CERTIFY_CROSS_VALIDATOR", argv[1], 1);
    check(resolveRuntimeCrossValidatorPath() == argv[1], "validator path env override");

    resetRuntimeCrossCertifyStatsForTest();
    const auto vOk = certifyRuntimeCrossTrace(sm2FusedTrace);
    check(vOk.valid, "runtime certifyRuntimeCrossTrace expected VALID");
    auto badTrace = sm2FusedTrace;
    replaceFieldOnFirstPrefixLine(badTrace, "USAGE ", 2u, "0", "runtime_api_reject");
    const auto vBad = certifyRuntimeCrossTrace(badTrace);
    check(!vBad.valid, "runtime certifyRuntimeCrossTrace expected REJECT");
    const auto st = runtimeCrossCertifyStats();
    check(st.validated == 1u && st.rejected == 1u && st.validatorErrors == 0u,
          "runtime cross certify stats mismatch");
  }

  // ── Wave 3A cross-stage linkage, drawOpId, and 1:1 psCoord mutations ────
  {
    auto noDrawRef = sm2FusedTrace;
    replaceFirstOrFail(noDrawRef, "DRAW_REF 2 1\n", "DRAW_REF - 1\n", "mut_missing_draw_op_id");
    verifyReject(client, noDrawRef, "mut_wave3a_missing_draw_op_id");

    // Mutate ABI trace postIr vs MSL ir linkage by swapping fused trace's MSL section with
    // opaqueArt's MSL section.
    auto unlinkedAbiMsl = sm2FusedTrace;
    const auto mslBegin = unlinkedAbiMsl.find("BEGIN_MSL\n");
    const auto mslEnd = unlinkedAbiMsl.find("END_MSL\n", mslBegin);
    check(mslBegin != std::string::npos && mslEnd != std::string::npos,
          "sm2FusedTrace missing BEGIN_MSL/END_MSL");
    unlinkedAbiMsl.replace(mslBegin, (mslEnd + std::string_view("END_MSL\n").size()) - mslBegin,
                           "BEGIN_MSL\n" + opaqueArt.mslTraceText + "END_MSL\n");
    verifyReject(client, unlinkedAbiMsl, "mut_wave3a_unlinked_abi_msl");

    // Mutate psCoordTrace proof scaleU from literal 1/1 to literal 2/1 -> non-1:1 rejected.
    auto badPsCoord = sm2FusedTrace;
    replaceFirstOrFail(badPsCoord, "C 0 1 0 0 1 0 0 1 1 ", "C 0 1 0 0 1 0 0 2 1 ",
                       "mut_non_1to1_ps_coord");
    verifyReject(client, badPsCoord, "mut_wave3a_non_1to1_ps_coord");
  }

  // ── F4: missing REQUIRE header or deleting any required section rejects ─
  {
    auto dropSection = [](std::string trace, const std::string& beginTag,
                          const std::string& endTag) {
      const auto b = trace.find(beginTag + "\n");
      check(b != std::string::npos, "section begin missing: " + beginTag);
      const auto e = trace.find(endTag + "\n", b);
      check(e != std::string::npos, "section end missing: " + endTag);
      trace.erase(b, (e + endTag.size() + 1u) - b);
      return trace;
    };
    const auto reqPos = sm2FusedTrace.find("REQUIRE ");
    check(reqPos != std::string::npos, "sm2FusedTrace must emit REQUIRE line");
    auto noRequire = sm2FusedTrace;
    noRequire.erase(reqPos, noRequire.find('\n', reqPos) - reqPos + 1u);
    verifyReject(client, noRequire, "mut_f4_missing_require_line");

    for (const auto& [bTag, eTag, label] :
         std::vector<std::tuple<const char*, const char*, const char*>>{
             {"BEGIN_D3DBC", "END_D3DBC", "mut_f4_drop_d3dbc"},
             {"BEGIN_ABI", "END_ABI", "mut_f4_drop_abi"},
             {"BEGIN_AIR_TRACE", "END_AIR_TRACE", "mut_f4_drop_air_trace"},
             {"BEGIN_MSL", "END_MSL", "mut_f4_drop_msl"},
             {"BEGIN_LOWERING", "END_LOWERING", "mut_f4_drop_lowering"},
             {"BEGIN_PS_COORD", "END_PS_COORD", "mut_f4_drop_ps_coord"},
             {"BEGIN_FUSION", "END_FUSION", "mut_f4_drop_fusion"},
         }) {
      verifyReject(client, dropSection(sm2FusedTrace, bTag, eTag), label);
    }

    resetRuntimeCrossCertifyStatsForTest();
    const auto st0 = runtimeCrossCertifyStats();
    check(st0.emissionFailures == 0u && st0.skippedEmpty == 0u,
          "resetRuntimeCrossCertifyStatsForTest must clear emissionFailures and skippedEmpty");

    // F4: duplicate/missing USAGE, missing TBDR_CTX, duplicate BEGIN_ABI must REJECT.
    const auto usagePos = sm2FusedTrace.find("USAGE ");
    check(usagePos != std::string::npos, "sm2FusedTrace must emit USAGE");
    const auto usageEnd = sm2FusedTrace.find('\n', usagePos);
    const std::string usageLine = sm2FusedTrace.substr(usagePos, usageEnd - usagePos + 1u);
    auto dupUsage = sm2FusedTrace;
    dupUsage.insert(usageEnd + 1u, usageLine);
    verifyReject(client, dupUsage, "mut_f4_dup_usage");
    auto noUsage = sm2FusedTrace;
    noUsage.erase(usagePos, usageEnd - usagePos + 1u);
    verifyReject(client, noUsage, "mut_f4_missing_usage");

    const auto tbdrPos = sm2FusedTrace.find("TBDR_CTX ");
    check(tbdrPos != std::string::npos, "sm2FusedTrace must emit TBDR_CTX");
    auto noTbdr = sm2FusedTrace;
    noTbdr.erase(tbdrPos, noTbdr.find('\n', tbdrPos) - tbdrPos + 1u);
    verifyReject(client, noTbdr, "mut_f4_missing_tbdr_ctx");

    const auto abiB = sm2FusedTrace.find("BEGIN_ABI\n");
    const auto abiE = sm2FusedTrace.find("END_ABI\n", abiB);
    check(abiB != std::string::npos && abiE != std::string::npos, "sm2FusedTrace must emit ABI");
    auto dupAbi = sm2FusedTrace;
    dupAbi.insert(abiE + std::string_view("END_ABI\n").size(),
                  sm2FusedTrace.substr(abiB, (abiE + std::string_view("END_ABI\n").size()) - abiB));
    verifyReject(client, dupAbi, "mut_f4_dup_abi");
  }

  client.close();
  std::puts(
      "shader_tbdr_cross_certified_spec OK (7+6 scenarios + 12+5+8 mutation rejects + runtime "
      "API)");
  return 0;
}
