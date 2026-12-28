#include "semantics_lean_diff_common.hpp"
#include "shader/ir/dxmt9_ffp_ir_lower.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace dxmt9::semantics_diff {

void testShaderSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  struct AlphaCase {
    std::uint32_t en;
    std::uint32_t fn;
  };
  std::vector<AlphaCase> alphaCases;
  for (std::uint32_t en = 0; en <= 1; ++en) {
    for (std::uint32_t fn = 0; fn <= 9; ++fn) {
      alphaCases.push_back({en, fn});
      cmds.push_back("ALPHA_VOL " + std::to_string(en) + " " + std::to_string(fn));
    }
  }

  struct FogCase {
    std::uint32_t psMajor;
    std::uint32_t en;
    std::uint32_t tab;
    std::uint32_t vtx;
  };
  std::vector<FogCase> fogCases;
  for (std::uint32_t psMaj = 0; psMaj <= 3; ++psMaj) {
    for (std::uint32_t en = 0; en <= 1; ++en) {
      for (std::uint32_t tab = 0; tab <= 3; ++tab) {
        for (std::uint32_t vtx = 0; vtx <= 3; ++vtx) {
          fogCases.push_back({psMaj, en, tab, vtx});
          cmds.push_back("FOG_RES " + std::to_string(psMaj) + " " + std::to_string(en) + " " +
                         std::to_string(tab) + " " + std::to_string(vtx));
        }
      }
    }
  }

  // Relative def overlay & clamp checks
  struct ClampCase {
    std::uint32_t base;
    std::int32_t a0;
    std::uint32_t maxIdx;
  };
  const std::array<ClampCase, 8> clampCases{{
      {0, -100, 255},
      {17, -17, 255},
      {17, 0, 255},
      {17, 2, 255},
      {250, 20, 255},
      {200, 50, 223},
      {0, 0, 223},
      {223, -1, 223},
  }};
  for (const auto& cc : clampCases) {
    cmds.push_back("CLAMP " + std::to_string(cc.base) + " " + std::to_string(cc.a0) + " " +
                   std::to_string(cc.maxIdx));
    cmds.push_back("DEF_LOAD " + std::to_string(cc.base) + " " + std::to_string(cc.a0) + " " +
                   std::to_string(cc.maxIdx) + " 17 777 19 888 255 999");
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0;

  // 2a. makeFsVolatile + resolveFragmentAlphaTestMode
  std::array<std::uint32_t, 256> rawRs{};
  for (const auto& ac : alphaCases) {
    unsigned expVol = 0, expToken = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expVol, &expToken), 2);
    const auto vol = state::makeFsVolatile(ac.en, ac.fn, 128u);
    CHECK_EQ(vol.alphaTest, expVol);

    rawRs.fill(0u);
    rawRs[core::RS_ALPHA_TEST_ENABLE] = ac.en;
    rawRs[core::RS_ALPHA_FUNC] = ac.fn;
    CHECK_EQ(static_cast<unsigned>(state::resolveFragmentAlphaTestMode(rawRs)), expToken);
  }

  // 2b. resolveFragmentFog + resolveFragmentFogConfig + pixelShaderAllowsFfpFog
  for (const auto& fc : fogCases) {
    unsigned expEffMode = 0, expEffSrc = 0, expCfg = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &expEffMode, &expEffSrc, &expCfg),
             3);

    rawRs.fill(0u);
    rawRs[core::RS_FOG_ENABLE] = fc.en;
    rawRs[core::RS_FOG_TABLE_MODE] = fc.tab;
    rawRs[core::RS_FOG_FROM_VERTEX] = fc.vtx;
    CHECK_EQ(static_cast<unsigned>(state::resolveFragmentFogConfig(rawRs)), expCfg);

    core::FlatRenderStateSet flatRs{};
    std::array<core::FlatStateEntry, 3> ents{{
        {core::RS_FOG_ENABLE, fc.en},
        {core::RS_FOG_TABLE_MODE, fc.tab},
        {core::RS_FOG_FROM_VERTEX, fc.vtx},
    }};
    std::sort(ents.begin(), ents.end(),
              [](const core::FlatStateEntry& a, const core::FlatStateEntry& b) {
                return a.state < b.state;
              });
    for (std::size_t i = 0; i < ents.size(); ++i)
      flatRs.entries[i] = ents[i];
    flatRs.count = static_cast<std::uint32_t>(ents.size());
    const auto resolved = state::resolveFragmentFog(flatRs);

    core::ShaderRef psRef{};
    if (fc.psMajor > 0) {
      const std::uint32_t verTok = 0xffff0000u | (fc.psMajor << 8u);
      std::array<std::uint8_t, 4> bytes{};
      std::memcpy(bytes.data(), &verTok, sizeof(verTok));
      core::ShaderBytecode bc{};
      bc.bytes.assign(bytes.begin(), bytes.end());
      const std::uint64_t hash = static_cast<std::uint64_t>(verTok);
      bc.hash = hash;
      psRef = core::ShaderRef::makeBytecode(hash, std::move(bc));
    }
    const bool allowed = state::pixelShaderAllowsFfpFog(psRef);
    const std::uint32_t effMode = allowed ? resolved.fogMode : 0u;
    const std::uint32_t effSrc = allowed ? resolved.fogSource : 0u;
    CHECK_EQ(effMode, expEffMode);
    CHECK_EQ(effSrc, expEffSrc);
  }

  // 2c. Relative clamp and dual-backend def-overlay agreement
  for (const auto& cc : clampCases) {
    unsigned expIdx = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expIdx), 1);
    const std::int64_t raw = static_cast<std::int64_t>(cc.base) + cc.a0;
    const unsigned cppClamped = static_cast<unsigned>(
        std::clamp<std::int64_t>(raw, 0, static_cast<std::int64_t>(cc.maxIdx)));
    CHECK_EQ(cppClamped, expIdx);

    long long vf = 0, vb = 0, vm = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%lld %lld %lld", &vf, &vb, &vm), 3);
    CHECK_EQ(vf, vb);
    CHECK_EQ(vf, vm);
  }
  CHECK_EQ(idx, responses.size());

  // 2d. Representative SM3.0 VS->PS varying semantic linkage (R-VERIF-19.5):
  //     single-varying slice covering all 7 Sm3VaryingKinds and boundary indices
  //     (exhaustive 14x16 table is now @lean-extracted:), plus multi-input UE3 /
  //     overflow / missing-input combinations compared against Lean 4 oracle.
  struct VaryingQuery {
    std::uint8_t qUsage;
    std::uint8_t qIndex;
    std::vector<shaders::ExtraVaryingSemantic> live;
  };
  std::vector<VaryingQuery> vq;
  vq.reserve(100u);
  const std::array<shaders::ExtraVaryingSemantic, 16> singleSlice{{
      {0u, 0u},
      {0u, 1u},
      {4u, 0u},
      {5u, 0u},
      {5u, 7u},
      {5u, 8u},
      {5u, 15u},
      {9u, 0u},
      {10u, 0u},
      {10u, 1u},
      {10u, 2u},
      {10u, 15u},
      {11u, 0u},
      {11u, 1u},
      {3u, 0u},
      {13u, 15u},
  }};
  for (const auto& s : singleSlice) {
    vq.push_back({s.usage, s.usageIndex, {s}});
  }
  // Multi-varying UE3 FVertexFactoryInterpolants (two different declaration orders)
  const std::vector<shaders::ExtraVaryingSemantic> ue3A{
      {10u, 0u}, {10u, 1u}, {10u, 2u}, {6u, 0u}, {3u, 0u}, {5u, 8u}, {5u, 15u}, {11u, 0u},
  };
  const std::vector<shaders::ExtraVaryingSemantic> ue3B{
      {11u, 0u}, {3u, 0u}, {10u, 2u}, {5u, 15u}, {6u, 0u}, {10u, 1u}, {5u, 8u}, {10u, 0u},
  };
  for (const auto& p : ue3A) {
    vq.push_back({p.usage, p.usageIndex, ue3A});
    vq.push_back({p.usage, p.usageIndex, ue3B});
  }
  // Missing-input fallbacks against empty layout
  for (const auto& p : std::vector<shaders::ExtraVaryingSemantic>{{10u, 0u},
                                                                  {10u, 1u},
                                                                  {10u, 2u},
                                                                  {5u, 0u},
                                                                  {5u, 8u},
                                                                  {6u, 0u},
                                                                  {11u, 0u},
                                                                  {0u, 0u},
                                                                  {4u, 0u}}) {
    vq.push_back({p.usage, p.usageIndex, {}});
  }
  // 10-slot extra capacity + 11th overflow boundary (COLOR2..COLOR12)
  std::vector<shaders::ExtraVaryingSemantic> elevenExtra;
  for (std::uint8_t ci = 2u; ci <= 12u; ++ci) {
    elevenExtra.push_back({10u, ci});
  }
  for (std::uint8_t ci = 2u; ci <= 12u; ++ci) {
    vq.push_back({10u, ci, elevenExtra});
  }

  std::vector<std::string> sm3Cmds;
  sm3Cmds.reserve(vq.size());
  for (const auto& q : vq) {
    std::ostringstream oss;
    oss << "SM3_VARYING " << static_cast<unsigned>(q.qUsage) << ' '
        << static_cast<unsigned>(q.qIndex);
    for (const auto& p : q.live) {
      oss << ' ' << static_cast<unsigned>(p.usage) << ' ' << static_cast<unsigned>(p.usageIndex);
    }
    sm3Cmds.push_back(oss.str());
  }
  const auto sm3Responses = queryOracle(oraclePath, sm3Cmds, totalQueries);
  for (std::size_t qi = 0u; qi < vq.size(); ++qi) {
    unsigned expTk = 99, expTl = 99, expUk = 99, expUl = 99;
    int expTe = -99, expUe = -99;
    CHECK_EQ(std::sscanf(sm3Responses[qi].c_str(), "%u %u %d %u %u %d", &expTk, &expTl, &expTe,
                         &expUk, &expUl, &expUe),
             6);
    shaders::VSOutLayout live = shaders::positionOnlyVSOutLayout();
    for (const auto& p : vq[qi].live) {
      shaders::recordLiveSm3Varying(live, p.usage, p.usageIndex, 4u);
    }
    const shaders::VSOutLayout untrim = shaders::mergeUntrimmedVsOutLayout(live);
    const auto rt = shaders::resolveSm3VaryingSlot(live, vq[qi].qUsage, vq[qi].qIndex);
    const auto ru = shaders::resolveSm3VaryingSlot(untrim, vq[qi].qUsage, vq[qi].qIndex);
    CHECK_EQ(static_cast<unsigned>(rt.kind), expTk);
    CHECK_EQ(rt.locn, expTl);
    CHECK_EQ(rt.extraSlot, expTe);
    CHECK_EQ(static_cast<unsigned>(ru.kind), expUk);
    CHECK_EQ(ru.locn, expUl);
    CHECK_EQ(ru.extraSlot, expUe);
    if (rt.kind == shaders::ResolvedVaryingKind::LocnFloat4 ||
        rt.kind == shaders::ResolvedVaryingKind::LocnScalarF32) {
      CHECK(rt.locn < 30u);
      CHECK(rt.locn != shaders::kPointSize0LocationIndex);
      CHECK(rt.locn != shaders::kClipDistanceLocationIndex);
    }
  }
}

// ============================================================================
// Priority 3 Differential: Exhaustive Formats, Swizzles, Policy, Blend, Stencil
// ============================================================================

void testOptSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  // 1) All 8 SampleTex demanded coordinate mask combinations
  for (unsigned is3d = 0u; is3d < 2u; ++is3d) {
    for (unsigned cmpZ = 0u; cmpZ < 2u; ++cmpZ) {
      for (unsigned needW = 0u; needW < 2u; ++needW) {
        cmds.push_back("OPT_SAMPLE_MASK " + std::to_string(is3d) + " " + std::to_string(cmpZ) +
                       " " + std::to_string(needW));
      }
    }
  }
  // 2) Representative WriteMaskMerge shadow pairs (full predicate is @lean-extracted:)
  const std::array<std::pair<unsigned, unsigned>, 10> wmPairs{{
      {0u, 0u},
      {0u, 15u},
      {15u, 15u},
      {1u, 0u},
      {3u, 7u},
      {7u, 3u},
      {5u, 15u},
      {15u, 5u},
      {10u, 10u},
      {12u, 8u},
  }};
  for (const auto& [m1, m2] : wmPairs) {
    cmds.push_back("OPT_WM_SHADOW " + std::to_string(m1) + " " + std::to_string(m2));
  }
  // 3) Representative integer Pow strength-reduction classifier exponents
  const std::array<unsigned, 10> powExps{0u, 1u, 2u, 3u, 4u, 5u, 8u, 15u, 16u, 20u};
  for (unsigned k : powExps) {
    cmds.push_back("OPT_POW_KIND " + std::to_string(k));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (unsigned is3d = 0u; is3d < 2u; ++is3d) {
    for (unsigned cmpZ = 0u; cmpZ < 2u; ++cmpZ) {
      for (unsigned needW = 0u; needW < 2u; ++needW) {
        unsigned expMask = 99;
        CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expMask), 1);
        CHECK_EQ(static_cast<unsigned>(ir::generated::sampleTexDemandedCoordMask(
                     is3d != 0u, cmpZ != 0u, needW != 0u)),
                 expMask);
      }
    }
  }
  for (const auto& [m1, m2] : wmPairs) {
    unsigned expShadow = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expShadow), 1);
    CHECK_EQ(ir::generated::writeMaskShadowsInner(static_cast<std::uint8_t>(m1),
                                                  static_cast<std::uint8_t>(m2))
                 ? 1u
                 : 0u,
             expShadow);
  }
  for (unsigned k : powExps) {
    unsigned expKind = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expKind), 1);
    CHECK_EQ(static_cast<unsigned>(ir::generated::classifyPowStrengthReduce(k)), expKind);
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-29 Differential: StateBlock Partitions & D3D9 Default States
// ============================================================================

void testAirCacheAndFfpLightingDifferential(const std::string& oraclePath,
                                            std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  std::mt19937 rng(0x3132c0deu);

  struct HalfCase {
    std::uint16_t rawHalf, depth, shadow, fetch4, decl;
  };
  std::vector<HalfCase> halfCases{
      {0xffffu, 0x0001u, 0x0002u, 0x0004u, 0x00ffu},
      {0x00ffu, 0x0000u, 0x0000u, 0x0000u, 0x000fu},
      {0x00ffu, 0x00ffu, 0x0000u, 0x0000u, 0xffffu},
      {0x0000u, 0xffffu, 0xffffu, 0xffffu, 0xffffu},
  };
  for (int i = 0; i < 4; ++i) {
    halfCases.push_back({
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
    });
  }
  for (const auto& c : halfCases) {
    cmds.push_back("AIR_HALF_MASK " + std::to_string(c.rawHalf) + " " + std::to_string(c.depth) +
                   " " + std::to_string(c.shadow) + " " + std::to_string(c.fetch4) + " " +
                   std::to_string(c.decl));
  }

  struct DepthCase {
    std::uint16_t depth, shadow, sampled;
  };
  std::vector<DepthCase> depthCases{
      {0x0000u, 0x0001u, 0x0003u},
      {0x0004u, 0x0002u, 0x0007u},
      {0xffffu, 0x0000u, 0x0000u},
      {0x0001u, 0x0008u, 0xffffu},
  };
  for (int i = 0; i < 4; ++i) {
    depthCases.push_back({
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
    });
  }
  for (const auto& c : depthCases) {
    cmds.push_back("AIR_DEPTH_MASK " + std::to_string(c.depth) + " " + std::to_string(c.shadow) +
                   " " + std::to_string(c.sampled));
  }

  struct FlagCase {
    bool useFc, fcFog, alpha, fog, sA, sF, lod, bank, ms, fw, fdw, ps, flat;
  };
  std::vector<FlagCase> flagCases;
  for (unsigned m = 0u; m < 16u; ++m) {
    flagCases.push_back({(m & 1u) != 0u, (m & 2u) != 0u, (m & 4u) != 0u, (m & 8u) != 0u, false,
                         false, false, false, false, false, false, false, false});
  }
  for (unsigned bit = 0u; bit < 9u; ++bit) {
    flagCases.push_back({true, false, true, true, bit == 0u, bit == 1u, bit == 2u, bit == 3u,
                         bit == 4u, bit == 5u, bit == 6u, bit == 7u, bit == 8u});
  }
  for (const auto& c : flagCases) {
    cmds.push_back("AIR_PIXEL_FLAGS " + std::to_string(c.useFc ? 1 : 0) + " " +
                   std::to_string(c.fcFog ? 1 : 0) + " " + std::to_string(c.alpha ? 1 : 0) + " " +
                   std::to_string(c.fog ? 1 : 0) + " " + std::to_string(c.sA ? 1 : 0) + " " +
                   std::to_string(c.sF ? 1 : 0) + " " + std::to_string(c.lod ? 1 : 0) + " " +
                   std::to_string(c.bank ? 1 : 0) + " " + std::to_string(c.ms ? 1 : 0) + " " +
                   std::to_string(c.fw ? 1 : 0) + " " + std::to_string(c.fdw ? 1 : 0) + " " +
                   std::to_string(c.ps ? 1 : 0) + " " + std::to_string(c.flat ? 1 : 0));
  }

  for (unsigned cv = 0u; cv < 2u; ++cv) {
    for (unsigned rs = 0u; rs <= 4u; ++rs) {
      cmds.push_back("FFP_MAT_SRC " + std::to_string(cv) + " " + std::to_string(rs));
    }
  }
  for (unsigned cv = 0u; cv < 2u; ++cv) {
    for (unsigned hd = 0u; hd < 2u; ++hd) {
      for (unsigned hs = 0u; hs < 2u; ++hs) {
        for (unsigned rs = 0u; rs <= 4u; ++rs) {
          cmds.push_back("FFP_MAT_SRC_LAYOUT " + std::to_string(cv) + " " + std::to_string(hd) +
                         " " + std::to_string(hs) + " " + std::to_string(rs));
        }
      }
    }
  }

  for (unsigned en = 0u; en < 2u; ++en) {
    for (unsigned tm = 0u; tm <= 4u; ++tm) {
      for (unsigned vm = 0u; vm <= 4u; ++vm) {
        cmds.push_back("FFP_FOG_SEL " + std::to_string(en) + " " + std::to_string(tm) + " " +
                       std::to_string(vm));
      }
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (const auto& c : halfCases) {
    unsigned expMask = 0xffffffffu;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expMask), 1);
    const std::uint16_t got = shaders::generated::normalizeHalfSampleSafeMask(
        c.rawHalf, c.depth, c.shadow, c.fetch4, c.decl);
    CHECK_EQ(static_cast<unsigned>(got), expMask);
    drawshader::ShaderSourceContext ctx{};
    ctx.halfSampleSafeMask = c.rawHalf;
    ctx.sampledDepthTextureMask = c.depth;
    ctx.shadowCompareMask = c.shadow;
    ctx.fetch4SamplerMask = c.fetch4;
    const auto axes = ir::makeAirSamplerCacheAxes(ctx, c.decl, c.decl, false);
    CHECK_EQ(static_cast<unsigned>(axes.halfSampleSafeMask), expMask);
  }

  for (const auto& c : depthCases) {
    unsigned expMask = 0xffffffffu;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expMask), 1);
    const std::uint16_t got =
        shaders::generated::normalizeSampledDepthMask(c.depth, c.shadow, c.sampled);
    CHECK_EQ(static_cast<unsigned>(got), expMask);
    drawshader::ShaderSourceContext ctx{};
    ctx.sampledDepthTextureMask = c.depth;
    ctx.shadowCompareMask = c.shadow;
    const auto axes = ir::makeAirSamplerCacheAxes(ctx, c.sampled, c.sampled, false);
    CHECK_EQ(static_cast<unsigned>(axes.sampledDepthTextureMask), expMask);
  }

  for (const auto& c : flagCases) {
    unsigned long long expBits = ~0ull;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expBits), 1);
    const std::uint64_t got =
        shaders::generated::encodePixelAirFlagBits(c.useFc, c.fcFog, c.alpha, c.fog, c.sA, c.sF,
                                                   c.lod, c.bank, c.ms, c.fw, c.fdw, c.ps, c.flat);
    CHECK_EQ(got, static_cast<std::uint64_t>(expBits));
  }
  // Explicit regression check for the R-VERIF-31 cache-collision fix:
  // useFunctionConstants=true, fcFogEligible=false MUST distinguish fogActive=false vs true.
  CHECK(shaders::generated::encodePixelAirFlagBits(true, false, false, false, false, false, false,
                                                   false, false, false, false, false, false) !=
        shaders::generated::encodePixelAirFlagBits(true, false, false, true, false, false, false,
                                                   false, false, false, false, false, false));
  CHECK(shaders::generated::encodePixelAirFlagBits(false, false, false, false, false, false, false,
                                                   false, false, false, false, false, false) !=
        shaders::generated::encodePixelAirFlagBits(false, false, false, false, false, false, false,
                                                   false, false, false, false, false, true));

  for (unsigned cv = 0u; cv < 2u; ++cv) {
    for (unsigned rs = 0u; rs <= 4u; ++rs) {
      unsigned expSrc = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expSrc), 1);
      CHECK_EQ(static_cast<unsigned>(shaders::generated::resolveMaterialSource(cv != 0u, rs)),
               expSrc);
    }
  }
  for (unsigned cv = 0u; cv < 2u; ++cv) {
    for (unsigned hd = 0u; hd < 2u; ++hd) {
      for (unsigned hs = 0u; hs < 2u; ++hs) {
        for (unsigned rs = 0u; rs <= 4u; ++rs) {
          unsigned expSrc = 99u;
          CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expSrc), 1);
          const auto direct =
              shaders::generated::resolveMaterialSourceForLayout(cv != 0u, hd != 0u, hs != 0u, rs);
          CHECK_EQ(static_cast<unsigned>(direct), expSrc);
          // 2-stage composition equivalence (vertexKey -> shader codegen).
          const auto staged = shaders::generated::resolveMaterialSourceForLayout(
              true, hd != 0u, hs != 0u,
              static_cast<unsigned>(shaders::generated::resolveMaterialSource(cv != 0u, rs)));
          CHECK_EQ(static_cast<unsigned>(staged), expSrc);
        }
      }
    }
  }

  for (unsigned en = 0u; en < 2u; ++en) {
    for (unsigned tm = 0u; tm <= 4u; ++tm) {
      for (unsigned vm = 0u; vm <= 4u; ++vm) {
        unsigned expMode = 99u, expSource = 99u;
        CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expMode, &expSource), 2);
        const auto sel = shaders::generated::resolveFfpFogSelection(en != 0u, tm, vm);
        unsigned gotMode = 99u, gotSource = 99u;
        if (std::holds_alternative<shaders::generated::FfpFogDisabled>(sel)) {
          gotMode = 0u;
          gotSource = 0u;
        } else if (const auto* tf = std::get_if<shaders::generated::FfpTableFog>(&sel)) {
          gotMode = static_cast<unsigned>(tf->mode);
          gotSource = 0u;
        } else if (const auto* vf = std::get_if<shaders::generated::FfpVertexFog>(&sel)) {
          gotMode = static_cast<unsigned>(vf->mode);
          gotSource = 1u;
        }
        CHECK_EQ(gotMode, expMode);
        CHECK_EQ(gotSource, expSource);

        direct_wire::DirectEncodeState state{};
        state.renderStates[core::RS_FOG_ENABLE] = en;
        state.renderStates[core::RS_FOG_TABLE_MODE] = tm;
        state.renderStates[core::RS_FOG_FROM_VERTEX] = vm;
        const auto psConsts = direct_wire::draw_detail::ffpPixelConstants(state);
        CHECK_EQ(psConsts.fogMode, expMode);
        CHECK_EQ(psConsts.fogSource, expSource);
      }
    }
  }

  // R2: perspective vs orthogonal/unset projection selects W-fog (fogSource=2) vs Z-fog (0).
  {
    direct_wire::DirectEncodeState state{};
    state.renderStates[core::RS_FOG_ENABLE] = 1u;
    state.renderStates[core::RS_FOG_TABLE_MODE] = static_cast<std::uint32_t>(core::FogMode::Linear);
    auto& proj = state.transforms[direct_wire::DirectEncodeState::kTransformProjection];
    proj.m[0] = 1.0f;
    proj.m[5] = 1.0f;
    proj.m[10] = 1000.0f / 999.0f;
    proj.m[11] = 1.0f;
    proj.m[14] = -1000.0f / 999.0f;
    proj.m[15] = 0.0f;
    const auto perspConsts = direct_wire::draw_detail::ffpPixelConstants(state, false);
    CHECK_EQ(perspConsts.fogMode, static_cast<std::uint32_t>(core::FogMode::Linear));
    CHECK_EQ(perspConsts.fogSource, 2u);
    const auto preTransConsts = direct_wire::draw_detail::ffpPixelConstants(state, true);
    CHECK_EQ(preTransConsts.fogSource, 0u);

    proj = {};
    proj.m[0] = 1.0f;
    proj.m[5] = 1.0f;
    proj.m[10] = 1.0f;
    proj.m[15] = 1.0f;
    const auto orthoConsts = direct_wire::draw_detail::ffpPixelConstants(state, false);
    CHECK_EQ(orthoConsts.fogSource, 0u);
  }

  // F8: Exhaustive projection-aware fog source (FFP_FOG_SRC) + linear fog (FFP_LINEAR_FOG)
  // across ALL 4 C++ sites:
  //   1) `ir::lowerFfpPixelToSsaIr` (dxmt9_ffp_ir_lower.cpp)
  //   2) `ir::lowerRuntimeAbi` `emitFogTail` (dxmt9_shader_runtime_abi.cpp)
  //   3) `shaders::makeShaderPreludeSource` `dxmt9_compute_fog_factor` (dxmt9_shader_sources.cpp)
  //   4) `ffp::makeFfpPixelSource` fc-specialized linear fog (dxmt9_ffp_shaders.cpp)
  {
    std::vector<std::string> f8Cmds;
    for (unsigned en = 0u; en < 2u; ++en) {
      for (unsigned tm = 0u; tm <= 4u; ++tm) {
        for (unsigned vm = 0u; vm <= 4u; ++vm) {
          for (unsigned pt = 0u; pt < 2u; ++pt) {
            for (unsigned oo = 0u; oo < 2u; ++oo) {
              f8Cmds.push_back("FFP_FOG_SRC " + std::to_string(en) + " " + std::to_string(tm) +
                               " " + std::to_string(vm) + " " + std::to_string(pt) + " " +
                               std::to_string(oo));
            }
          }
        }
      }
    }
    struct LinFogCase {
      std::int64_t dN;
      std::uint64_t dD;
      std::int64_t sN;
      std::uint64_t sD;
      std::int64_t eN;
      std::uint64_t eD;
    };
    const std::array<LinFogCase, 10> linCases{{
        {0, 1, 0, 1, 1, 1},                            // normal start
        {1, 2, 0, 1, 1, 1},                            // normal mid
        {1, 1, 0, 1, 1, 1},                            // normal end
        {-1, 2, 0, 1, 1, 1},                           // normal clamp high -> 1
        {2, 1, 0, 1, 1, 1},                            // normal clamp low -> 0
        {1, 4, 1, 1, 0, 1},                            // inverted start > end
        {3, 4, 1, 1, 0, 1},                            // inverted start > end
        {1, 4, 1, 2, 1, 2},                            // degenerate start == end, d < end -> 1
        {1, 2, 1, 2, 1, 2},                            // degenerate start == end, d == end -> 0
        {1, 2, 5000000, 10000000, 5000001, 10000000},  // sub-epsilon |span| = 1e-7 < 1e-6
    }};
    for (const auto& lc : linCases) {
      f8Cmds.push_back("FFP_LINEAR_FOG " + std::to_string(lc.dN) + " " + std::to_string(lc.dD) +
                       " " + std::to_string(lc.sN) + " " + std::to_string(lc.sD) + " " +
                       std::to_string(lc.eN) + " " + std::to_string(lc.eD));
    }
    const auto f8Res = queryOracle(oraclePath, f8Cmds, totalQueries);
    std::size_t f8Idx = 0u;
    for (unsigned en = 0u; en < 2u; ++en) {
      for (unsigned tm = 0u; tm <= 4u; ++tm) {
        for (unsigned vm = 0u; vm <= 4u; ++vm) {
          for (unsigned pt = 0u; pt < 2u; ++pt) {
            for (unsigned oo = 0u; oo < 2u; ++oo) {
              unsigned expMode = 99u, expSource = 99u;
              CHECK_EQ(std::sscanf(f8Res[f8Idx++].c_str(), "%u %u", &expMode, &expSource), 2);
              direct_wire::DirectEncodeState state{};
              state.renderStates[core::RS_FOG_ENABLE] = en;
              state.renderStates[core::RS_FOG_TABLE_MODE] = tm;
              state.renderStates[core::RS_FOG_FROM_VERTEX] = vm;
              auto& proj = state.transforms[direct_wire::DirectEncodeState::kTransformProjection];
              proj = {};
              proj.m[0] = 1.0f;
              proj.m[5] = 1.0f;
              if (oo != 0u) {
                proj.m[10] = 1.0f;
                proj.m[15] = 1.0f;
              } else {
                proj.m[10] = 1000.0f / 999.0f;
                proj.m[11] = 1.0f;
                proj.m[14] = -1000.0f / 999.0f;
                proj.m[15] = 0.0f;
              }
              const auto psConsts = direct_wire::draw_detail::ffpPixelConstants(state, pt != 0u);
              CHECK_EQ(psConsts.fogMode, expMode);
              CHECK_EQ(psConsts.fogSource, expSource);
              CHECK_EQ(shaders::generated::resolveFfpFogSourceWithProj(en != 0u, tm, vm, pt != 0u,
                                                                       oo != 0u),
                       expSource);
            }
          }
        }
      }
    }

    // Minimal pure-C++ SSA IR interpreter for the lowered linear-fog subgraph.
    auto evalLinearFogIr = [](const ir::IrModule& mod, float fogDepth, float fogStart,
                              float fogEnd) -> float {
      struct Val {
        std::array<float, 4> f{};
        std::array<std::uint32_t, 4> u{};
        std::array<bool, 4> b{};
      };
      std::unordered_map<std::uint32_t, Val> env;
      auto getV = [&](ir::ValueId id) -> const Val& {
        auto it = env.find(id.id);
        CHECK(it != env.end());
        return it->second;
      };
      float outR = -1.0f;
      bool sawOut = false;
      for (const auto& blk : mod.blocks) {
        for (std::uint32_t vid : blk.instIndices) {
          const auto& inst = mod.instructions[vid];
          Val v{};
          if (const auto* cf = std::get_if<ir::ConstFloat>(&inst.payload)) {
            v.f.fill(cf->value);
          } else if (const auto* cf4 = std::get_if<ir::ConstFloat4>(&inst.payload)) {
            v.f = cf4->value;
          } else if (const auto* cu = std::get_if<ir::ConstUInt>(&inst.payload)) {
            v.u.fill(cu->value);
          } else if (const auto* cb = std::get_if<ir::ConstBool>(&inst.payload)) {
            v.b.fill(cb->value);
          } else if (const auto* li = std::get_if<ir::LoadInput>(&inst.payload)) {
            const auto sem = mod.inputs[li->input.id].semantic;
            if (sem == ir::InputSemantic::Position || sem == ir::InputSemantic::VPos) {
              v.f = {0.0f, 0.0f, fogDepth, 1.0f};
            } else {
              v.f = {1.0f, 1.0f, 1.0f, 1.0f};
            }
          } else if (const auto* lfc = std::get_if<ir::LoadFunctionConstant>(&inst.payload)) {
            v.u.fill(lfc->id == ir::FunctionConstantId::FogEnable ? 3u : 0u);
          } else if (const auto* lu = std::get_if<ir::LoadRuntimeUniform>(&inst.payload)) {
            switch (lu->field) {
              case ir::RuntimeUniformField::FfpPsFogMode:
                v.u.fill(3u);
                break;
              case ir::RuntimeUniformField::FfpPsFogSource:
                v.u.fill(0u);
                break;
              case ir::RuntimeUniformField::FfpPsFogStart:
                v.f.fill(fogStart);
                break;
              case ir::RuntimeUniformField::FfpPsFogEnd:
                v.f.fill(fogEnd);
                break;
              case ir::RuntimeUniformField::FfpPsFogDensity:
                v.f.fill(0.0f);
                break;
              case ir::RuntimeUniformField::FfpPsFogColor:
                v.f = {0.0f, 0.0f, 0.0f, 0.0f};
                break;
              case ir::RuntimeUniformField::FfpPsTextureFactor:
                v.f = {1.0f, 1.0f, 1.0f, 1.0f};
                break;
              default:
                v.f.fill(1.0f);
                break;
            }
          } else if (const auto* un = std::get_if<ir::UnaryOp>(&inst.payload)) {
            const Val& s = getV(un->src);
            for (std::size_t lane = 0u; lane < 4u; ++lane) {
              switch (un->op) {
                case ir::UnaryKind::Neg:
                  v.f[lane] = -s.f[lane];
                  break;
                case ir::UnaryKind::Abs:
                  v.f[lane] = std::fabs(s.f[lane]);
                  break;
                case ir::UnaryKind::Exp:
                  v.f[lane] = std::exp(s.f[lane]);
                  break;
                case ir::UnaryKind::Saturate:
                  v.f[lane] = std::clamp(s.f[lane], 0.0f, 1.0f);
                  break;
                case ir::UnaryKind::Not:
                  v.b[lane] = !s.b[lane];
                  break;
                default:
                  v.f[lane] = s.f[lane];
                  break;
              }
            }
          } else if (const auto* bi = std::get_if<ir::BinaryOp>(&inst.payload)) {
            const Val& l = getV(bi->lhs);
            const Val& r = getV(bi->rhs);
            for (std::size_t lane = 0u; lane < 4u; ++lane) {
              switch (bi->op) {
                case ir::BinaryKind::Add:
                  v.f[lane] = l.f[lane] + r.f[lane];
                  break;
                case ir::BinaryKind::Sub:
                  v.f[lane] = l.f[lane] - r.f[lane];
                  break;
                case ir::BinaryKind::Mul:
                  v.f[lane] = l.f[lane] * r.f[lane];
                  break;
                case ir::BinaryKind::Div:
                  v.f[lane] = l.f[lane] / r.f[lane];
                  break;
                case ir::BinaryKind::Max:
                  v.f[lane] = std::max(l.f[lane], r.f[lane]);
                  break;
                case ir::BinaryKind::Lt:
                  v.b[lane] = l.f[lane] < r.f[lane];
                  break;
                case ir::BinaryKind::Gt:
                  v.b[lane] = l.f[lane] > r.f[lane];
                  break;
                case ir::BinaryKind::Ge:
                  if (mod.instructions[bi->lhs.id].type.scalar == ir::ScalarType::UInt32) {
                    v.b[lane] = (l.u[lane] >= r.u[lane]);
                  } else {
                    v.b[lane] = (l.f[lane] >= r.f[lane]);
                  }
                  break;
                case ir::BinaryKind::Le:
                  if (mod.instructions[bi->lhs.id].type.scalar == ir::ScalarType::UInt32) {
                    v.b[lane] = (l.u[lane] <= r.u[lane]);
                  } else {
                    v.b[lane] = (l.f[lane] <= r.f[lane]);
                  }
                  break;
                case ir::BinaryKind::Eq:
                  if (mod.instructions[bi->lhs.id].type.scalar == ir::ScalarType::UInt32) {
                    v.b[lane] = (l.u[lane] == r.u[lane]);
                  } else {
                    v.b[lane] = (l.f[lane] == r.f[lane]);
                  }
                  break;
                case ir::BinaryKind::Ne:
                  v.b[lane] = (l.u[lane] != r.u[lane]);
                  break;
                case ir::BinaryKind::And:
                  v.b[lane] = l.b[lane] && r.b[lane];
                  break;
                case ir::BinaryKind::Or:
                  v.b[lane] = l.b[lane] || r.b[lane];
                  break;
                default:
                  break;
              }
            }
          } else if (const auto* ter = std::get_if<ir::TernaryOp>(&inst.payload)) {
            const Val& a = getV(ter->a);
            const Val& b = getV(ter->b);
            const Val& c = getV(ter->c);
            for (std::size_t lane = 0u; lane < 4u; ++lane) {
              if (ter->op == ir::TernaryKind::Select) {
                v.f[lane] = a.b[lane] ? b.f[lane] : c.f[lane];
                v.u[lane] = a.b[lane] ? b.u[lane] : c.u[lane];
                v.b[lane] = a.b[lane] ? b.b[lane] : c.b[lane];
              } else if (ter->op == ir::TernaryKind::Lrp) {
                v.f[lane] = c.f[lane] + a.f[lane] * (b.f[lane] - c.f[lane]);
              } else if (ter->op == ir::TernaryKind::Mad) {
                v.f[lane] = a.f[lane] * b.f[lane] + c.f[lane];
              }
            }
          } else if (const auto* sw = std::get_if<ir::Swizzle>(&inst.payload)) {
            const Val& s = getV(sw->src);
            for (std::size_t lane = 0u; lane < sw->outLanes && lane < 4u; ++lane) {
              const std::size_t srcLane = sw->lanes[lane];
              v.f[lane] = s.f[srcLane];
              v.u[lane] = s.u[srcLane];
              v.b[lane] = s.b[srcLane];
            }
          } else if (const auto* wm = std::get_if<ir::WriteMaskMerge>(&inst.payload)) {
            const Val& base = getV(wm->base);
            const Val& val = getV(wm->value);
            for (std::size_t lane = 0u; lane < 4u; ++lane) {
              const bool takeVal = ((wm->mask >> lane) & 1u) != 0u;
              v.f[lane] = takeVal ? val.f[lane] : base.f[lane];
              v.u[lane] = takeVal ? val.u[lane] : base.u[lane];
              v.b[lane] = takeVal ? val.b[lane] : base.b[lane];
            }
          } else if (const auto* el = std::get_if<ir::ExtractLane>(&inst.payload)) {
            const Val& s = getV(el->src);
            v.f.fill(s.f[el->lane]);
            v.u.fill(s.u[el->lane]);
            v.b.fill(s.b[el->lane]);
          } else if (const auto* cv = std::get_if<ir::ConstructVec>(&inst.payload)) {
            for (std::size_t lane = 0u; lane < cv->count && lane < 4u; ++lane) {
              v.f[lane] = getV(cv->elems[lane]).f[0];
            }
          } else if (const auto* st = std::get_if<ir::StoreOutput>(&inst.payload)) {
            if (mod.outputs[st->output.id].semantic == ir::OutputSemantic::Color &&
                mod.outputs[st->output.id].registerIndex == 0u) {
              outR = getV(st->value).f[0];
              sawOut = true;
            }
          }
          env[vid] = v;
        }
      }
      CHECK(sawOut);
      return outR;
    };

    // Lower FFP pixel shader with fog enabled (color0 = diffuse=(1,1,1,1), fogColor=0).
    core::FfpPixelKey ffpKey{};
    ffpKey.fogMode = core::FogMode::Linear;
    drawshader::ShaderSourceContext ffpCtx{};
    ffpCtx.fogActive = true;
    const auto ffpIrOpt = ir::lowerFfpPixelToSsaIr(ffpKey, ffpCtx);
    CHECK(ffpIrOpt.has_value());

    // Lower minimal programmable PS with fog tail (`emitFogTail`).
    ir::IrModule progMod{};
    progMod.stage = d3d9bc::D3DShaderStage::Pixel;
    progMod.major = 2u;
    progMod.minor = 0u;
    const ir::OutputId c0Out{0u};
    progMod.outputs.push_back(
        {c0Out, 0u, 0u, ir::OutputSemantic::Color, 0u, 0u, ir::ValueType::f32Ty(4u)});
    ir::BasicBlock entry{};
    entry.id = ir::BlockId{0u};
    const ir::ValueId white{0u};
    progMod.instructions.push_back({white, ir::ValueType::f32Ty(4u), ir::PrecisionHint::Full, false,
                                    ir::ConstFloat4{{1.0f, 1.0f, 1.0f, 1.0f}}});
    const ir::ValueId store{1u};
    progMod.instructions.push_back({store, ir::ValueType::voidTy(), ir::PrecisionHint::Full, false,
                                    ir::StoreOutput{c0Out, white}});
    entry.instIndices = {white.id, store.id};
    progMod.blocks.push_back(std::move(entry));
    drawshader::ShaderSourceContext progCtx{};
    progCtx.fogActive = true;
    ir::lowerRuntimeAbi(progMod, nullptr, progCtx, /*fastMath=*/true);

    // Check both MSL source generators contain the matching linear-fog formula.
    const std::string preludeMsl = shaders::makeShaderPrelude(shaders::ShaderPreludeOptions{});
    CHECK(preludeMsl.find("fabs(span) < 1.0e-6f ? (fogDepth < fogEnd ? 1.0f : 0.0f)") !=
          std::string::npos);
    CHECK(preludeMsl.find("saturate((fogEnd - fogDepth) / span)") != std::string::npos);
    const std::string ffpMsl = ffp::makeFfpPixelSource(ffpKey, ffpCtx);
    CHECK(ffpMsl.find("ffpPs.fogColor") != std::string::npos);
    CHECK(ffpMsl.find("ffpPs.fogStart") != std::string::npos);
    CHECK(ffpMsl.find("ffpPs.fogEnd") != std::string::npos);
    drawshader::ShaderSourceContext ffpCtxFc = ffpCtx;
    ffpCtxFc.useFunctionConstants = true;
    const std::string ffpMslFc = ffp::makeFfpPixelSource(ffpKey, ffpCtxFc);
    CHECK(ffpMslFc.find("dxmt9_fc_fog") != std::string::npos);
    CHECK(ffpMslFc.find("ffpPs.fogStart") != std::string::npos);
    CHECK(ffpMslFc.find("ffpPs.fogEnd") != std::string::npos);

    for (const auto& lc : linCases) {
      long long expN = 0;
      unsigned long long expD = 1;
      CHECK_EQ(std::sscanf(f8Res[f8Idx++].c_str(), "%lld %llu", &expN, &expD), 2);
      const float expF = static_cast<float>(static_cast<double>(expN) / static_cast<double>(expD));
      const float d = static_cast<float>(static_cast<double>(lc.dN) / static_cast<double>(lc.dD));
      const float s = static_cast<float>(static_cast<double>(lc.sN) / static_cast<double>(lc.sD));
      const float e = static_cast<float>(static_cast<double>(lc.eN) / static_cast<double>(lc.eD));

      // Site 1: dxmt9_ffp_ir_lower.cpp
      const float gotFfpIr = evalLinearFogIr(*ffpIrOpt, d, s, e);
      // Site 2: dxmt9_shader_runtime_abi.cpp
      const float gotAbiIr = evalLinearFogIr(progMod, d, s, e);
      // Site 3/4: dxmt9_shader_sources.cpp / dxmt9_ffp_shaders.cpp float32 expression
      const float span = e - s;
      const float gotMsl = std::fabs(span) < 1.0e-6f ? (d < e ? 1.0f : 0.0f)
                                                     : std::clamp((e - d) / span, 0.0f, 1.0f);

      CHECK(std::fabs(gotFfpIr - expF) <= 1.0e-5f);
      CHECK(std::fabs(gotAbiIr - expF) <= 1.0e-5f);
      CHECK(std::fabs(gotMsl - expF) <= 1.0e-5f);
    }
    CHECK_EQ(f8Idx, f8Res.size());
  }

  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-33..36 Differential: Depth/Stencil, Format Layout/Caps & Shader CF
// ============================================================================

void testSkinningRectPresentAndTransformDifferential(const std::string& oraclePath,
                                                     std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;

  // R-VERIF-37: SKIN_PLAN & SKIN_UPLOAD & PT_SPRITE & PT_SCALE
  const std::vector<std::uint32_t> vbModes{0u, 1u, 2u, 3u, 4u, 256u};
  for (std::uint32_t vb : vbModes) {
    for (unsigned ie = 0u; ie < 2u; ++ie) {
      cmds.push_back("SKIN_UPLOAD " + std::to_string(vb) + " " + std::to_string(ie));
      for (unsigned hw = 0u; hw < 2u; ++hw) {
        for (unsigned hi = 0u; hi < 2u; ++hi) {
          cmds.push_back("SKIN_PLAN " + std::to_string(vb) + " " + std::to_string(ie) + " " +
                         std::to_string(hw) + " " + std::to_string(hi));
        }
      }
    }
  }
  for (unsigned a = 0u; a < 2u; ++a) {
    for (unsigned b = 0u; b < 2u; ++b) {
      cmds.push_back("PT_SPRITE " + std::to_string(a) + " " + std::to_string(b));
      cmds.push_back("PT_SCALE " + std::to_string(a) + " " + std::to_string(b));
    }
  }

  // R-VERIF-38: SCISSOR_CLAMP, CLEAR_CLIP, STRETCH_PATH
  struct ScissorCase {
    unsigned en;
    std::int64_t l, t, r, b;
    std::uint32_t w, h;
  };
  const std::vector<ScissorCase> scCases{
      {0u, 10, 20, 30, 40, 100u, 80u},  {1u, -5, 10, 999, 50, 100u, 100u},
      {1u, 50, 50, 10, 10, 100u, 100u}, {1u, 120, 120, 200, 200, 100u, 100u},
      {1u, 0, 0, 64, 32, 64u, 32u},     {1u, -100, -100, -10, -10, 64u, 32u},
  };
  for (const auto& c : scCases) {
    cmds.push_back("SCISSOR_CLAMP " + std::to_string(c.en) + " " + std::to_string(c.l) + " " +
                   std::to_string(c.t) + " " + std::to_string(c.r) + " " + std::to_string(c.b) +
                   " " + std::to_string(c.w) + " " + std::to_string(c.h));
  }
  struct ClearCase {
    std::int64_t vl, vt, vr, vb;
    unsigned hasCr;
    std::int64_t cl, ct, cr, cb;
    unsigned scEn;
    std::int64_t sl, st, sr, sb;
    std::uint32_t w, h;
  };
  const std::vector<ClearCase> clCases{
      {0, 0, 100, 100, 0u, 0, 0, 0, 0, 0u, 0, 0, 0, 0, 100u, 100u},
      {10, 10, 90, 90, 1u, 20, 5, 80, 120, 0u, 0, 0, 0, 0, 100u, 100u},
      {0, 0, 50, 50, 1u, 60, 60, 100, 100, 0u, 0, 0, 0, 0, 100u, 100u},
      {-10, -10, 200, 200, 0u, 0, 0, 0, 0, 0u, 0, 0, 0, 0, 64u, 48u},
      // A26: D3D9 Clear honors D3DRS_SCISSORTESTENABLE.
      {0, 0, 64, 64, 0u, 0, 0, 0, 0, 1u, 20, 20, 24, 24, 64u, 64u},
      {0, 0, 64, 64, 1u, 0, 0, 32, 32, 1u, 16, 16, 48, 48, 64u, 64u},
      {0, 0, 30, 30, 0u, 0, 0, 0, 0, 1u, 40, 40, 60, 60, 64u, 64u},
      {0, 0, 64, 64, 0u, 0, 0, 0, 0, 1u, -8, -8, 80, 80, 64u, 64u},
      {0, 0, 64, 64, 0u, 0, 0, 0, 0, 0u, 20, 20, 24, 24, 64u, 64u},
  };
  for (const auto& c : clCases) {
    cmds.push_back("CLEAR_CLIP " + std::to_string(c.vl) + " " + std::to_string(c.vt) + " " +
                   std::to_string(c.vr) + " " + std::to_string(c.vb) + " " +
                   std::to_string(c.hasCr) + " " + std::to_string(c.cl) + " " +
                   std::to_string(c.ct) + " " + std::to_string(c.cr) + " " + std::to_string(c.cb) +
                   " " + std::to_string(c.scEn) + " " + std::to_string(c.sl) + " " +
                   std::to_string(c.st) + " " + std::to_string(c.sr) + " " + std::to_string(c.sb) +
                   " " + std::to_string(c.w) + " " + std::to_string(c.h));
  }
  struct StretchCase {
    unsigned sD, dD, cm, sW, sH, dW, dH, sR, dR, sS, dS;
  };
  const std::vector<StretchCase> stCases{
      {0u, 0u, 1u, 64u, 64u, 64u, 64u, 0u, 0u, 1u, 1u},
      {0u, 0u, 1u, 64u, 64u, 32u, 32u, 0u, 0u, 1u, 1u},
      {1u, 1u, 1u, 64u, 64u, 64u, 64u, 0u, 0u, 1u, 1u},
      {1u, 1u, 1u, 64u, 64u, 32u, 32u, 0u, 0u, 1u, 1u},
      {0u, 0u, 1u, 64u, 64u, 64u, 64u, 0u, 0u, 4u, 1u},
      {0u, 0u, 1u, 64u, 64u, 64u, 64u, 1u, 0u, 4u, 1u},
      {0u, 0u, 1u, 0u, 64u, 64u, 64u, 0u, 0u, 1u, 1u},
  };
  for (const auto& c : stCases) {
    cmds.push_back("STRETCH_PATH " + std::to_string(c.sD) + " " + std::to_string(c.dD) + " " +
                   std::to_string(c.cm) + " " + std::to_string(c.sW) + " " + std::to_string(c.sH) +
                   " " + std::to_string(c.dW) + " " + std::to_string(c.dH) + " " +
                   std::to_string(c.sR) + " " + std::to_string(c.dR) + " " + std::to_string(c.sS) +
                   " " + std::to_string(c.dS));
  }

  // R-VERIF-39: PP_VALID & RESETEX_MODE
  struct PpCase {
    std::uint32_t sw, bb, iv, mt, mq;
    unsigned ex;
  };
  const std::vector<PpCase> ppCases{
      {1u, 1u, 1u, 0u, 0u, 0u},  {5u, 1u, 1u, 0u, 0u, 0u}, {5u, 1u, 1u, 0u, 0u, 1u},
      {4u, 1u, 1u, 0u, 0u, 1u},  {1u, 4u, 1u, 0u, 0u, 0u}, {1u, 30u, 1u, 0u, 0u, 1u},
      {1u, 31u, 1u, 0u, 0u, 1u}, {3u, 2u, 1u, 0u, 0u, 0u}, {3u, 1u, 0x80000000u, 0u, 0u, 0u},
      {1u, 1u, 3u, 0u, 0u, 0u},  {2u, 1u, 1u, 2u, 0u, 0u}, {1u, 1u, 1u, 2u, 0u, 0u},
      {1u, 1u, 1u, 0u, 1u, 0u},
  };
  for (const auto& c : ppCases) {
    cmds.push_back("PP_VALID " + std::to_string(c.sw) + " " + std::to_string(c.bb) + " " +
                   std::to_string(c.iv) + " " + std::to_string(c.mt) + " " + std::to_string(c.mq) +
                   " " + std::to_string(c.ex));
  }
  struct RxCase {
    unsigned win, hm, ms, es, mw, mh, pw, ph;
  };
  const std::vector<RxCase> rxCases{
      {1u, 0u, 0u, 24u, 0u, 0u, 800u, 600u},      {1u, 1u, 24u, 24u, 800u, 600u, 800u, 600u},
      {0u, 0u, 0u, 24u, 0u, 0u, 800u, 600u},      {0u, 1u, 24u, 24u, 800u, 600u, 800u, 600u},
      {0u, 1u, 20u, 24u, 800u, 600u, 800u, 600u}, {0u, 1u, 24u, 24u, 640u, 480u, 800u, 600u},
  };
  for (const auto& c : rxCases) {
    cmds.push_back("RESETEX_MODE " + std::to_string(c.win) + " " + std::to_string(c.hm) + " " +
                   std::to_string(c.ms) + " " + std::to_string(c.es) + " " + std::to_string(c.mw) +
                   " " + std::to_string(c.mh) + " " + std::to_string(c.pw) + " " +
                   std::to_string(c.ph));
  }

  // R-VERIF-40: MAT_MULT_XFORM
  const std::vector<std::pair<int, int>> matCases{{10, 2}, {-5, 3}, {7, 1}, {0, 4}};
  for (const auto& [tx, sx] : matCases) {
    cmds.push_back("MAT_MULT_XFORM " + std::to_string(tx) + " " + std::to_string(sx));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (std::uint32_t vb : vbModes) {
    for (unsigned ie = 0u; ie < 2u; ++ie) {
      unsigned expUp = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expUp), 1);
      CHECK_EQ(shaders::generated::blendMatrixUploadCount(vb, ie != 0u), expUp);
      for (unsigned hw = 0u; hw < 2u; ++hw) {
        for (unsigned hi = 0u; hi < 2u; ++hi) {
          unsigned eKind = 99u, eWc = 99u, eIx = 99u;
          CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &eKind, &eWc, &eIx), 3);
          const auto plan =
              shaders::generated::resolveVertexBlendPlan(vb, ie != 0u, hw != 0u, hi != 0u);
          unsigned gKind = 99u, gWc = 0u, gIx = 0u;
          if (std::holds_alternative<shaders::generated::VertexBlendDisabled>(plan)) {
            gKind = 0u;
          } else if (std::holds_alternative<shaders::generated::VertexBlendIndexedRigid>(plan)) {
            gKind = 1u;
            gIx = 1u;
          } else if (const auto* w = std::get_if<shaders::generated::VertexBlendWeighted>(&plan)) {
            gKind = 2u;
            gWc = w->weightCount;
            gIx = w->indexed ? 1u : 0u;
          }
          CHECK_EQ(gKind, eKind);
          CHECK_EQ(gWc, eWc);
          CHECK_EQ(gIx, eIx);
        }
      }
    }
  }
  for (unsigned a = 0u; a < 2u; ++a) {
    for (unsigned b = 0u; b < 2u; ++b) {
      unsigned expSp = 99u, expSc = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expSp), 1);
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expSc), 1);
      CHECK_EQ(shaders::generated::pointSpriteActive(a != 0u, b != 0u) ? 1u : 0u, expSp);
      CHECK_EQ(shaders::generated::pointScaleActive(a != 0u, b != 0u) ? 1u : 0u, expSc);
    }
  }
  for (const auto& c : scCases) {
    unsigned long long ex = 0, ey = 0, ew = 0, eh = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu %llu %llu %llu", &ex, &ey, &ew, &eh), 4);
    const auto got =
        convert::generated::clampMetalScissorRect(c.en != 0u, c.l, c.t, c.r, c.b, c.w, c.h);
    CHECK_EQ(got.x, ex);
    CHECK_EQ(got.y, ey);
    CHECK_EQ(got.width, ew);
    CHECK_EQ(got.height, eh);
  }
  for (const auto& c : clCases) {
    unsigned eOk = 99u;
    unsigned long long ex = 0, ey = 0, ew = 0, eh = 0;
    CHECK_EQ(
        std::sscanf(responses[idx++].c_str(), "%u %llu %llu %llu %llu", &eOk, &ex, &ey, &ew, &eh),
        5);
    const auto got = convert::generated::computeClearClipRect(c.vl, c.vt, c.vr, c.vb, c.hasCr != 0u,
                                                              c.cl, c.ct, c.cr, c.cb, c.scEn != 0u,
                                                              c.sl, c.st, c.sr, c.sb, c.w, c.h);
    CHECK_EQ(got.has_value() ? 1u : 0u, eOk);
    if (got) {
      CHECK_EQ(got->x, ex);
      CHECK_EQ(got->y, ey);
      CHECK_EQ(got->width, ew);
      CHECK_EQ(got->height, eh);
    }
  }
  for (const auto& c : stCases) {
    unsigned ePath = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &ePath), 1);
    const auto got =
        convert::generated::classifyStretchRectPath(c.sD != 0u, c.dD != 0u, c.cm != 0u, c.sW, c.sH,
                                                    c.dW, c.dH, c.sR != 0u, c.dR != 0u, c.sS, c.dS);
    CHECK_EQ(static_cast<unsigned>(got), ePath);
  }
  for (const auto& c : ppCases) {
    unsigned eRes = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &eRes), 1);
    const auto got =
        dxmt9::d3d9::generated::validatePresentParameters(c.sw, c.bb, c.iv, c.mt, c.mq, c.ex != 0u);
    CHECK_EQ(static_cast<unsigned>(got), eRes);
  }
  for (const auto& c : rxCases) {
    unsigned eOk = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &eOk), 1);
    CHECK_EQ(dxmt9::d3d9::generated::validateResetExMode(c.win != 0u, c.hm != 0u, c.ms, c.es, c.mw,
                                                         c.mh, c.pw, c.ph)
                 ? 1u
                 : 0u,
             eOk);
  }
  for (const auto& [tx, sx] : matCases) {
    int eVx = 0, eR3x = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%d %d", &eVx, &eR3x), 2);
    const float cur[16] = {
        1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, static_cast<float>(tx),
        0.f, 0.f, 1.f};
    const float arg[16] = {static_cast<float>(sx),
                           0.f,
                           0.f,
                           0.f,
                           0.f,
                           static_cast<float>(sx),
                           0.f,
                           0.f,
                           0.f,
                           0.f,
                           static_cast<float>(sx),
                           0.f,
                           0.f,
                           0.f,
                           0.f,
                           1.f};
    float out[16]{};
    dxmt9::d3d9::generated::multiplyTransformRowMajor(cur, arg, out);
    const int gVx = static_cast<int>(out[0] + out[12]);
    const int gR3x = static_cast<int>(out[12]);
    CHECK_EQ(gVx, eVx);
    CHECK_EQ(gR3x, eR3x);
  }

  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// Domain-owned formal contracts: F-SHADER-1, F-CORE-1, F-BACK-1, F-BACK-2
// ============================================================================

}  // namespace dxmt9::semantics_diff
