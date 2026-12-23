#include "semantics_lean_diff_common.hpp"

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
      bc.hash = static_cast<std::uint64_t>(verTok);
      psRef = core::ShaderRef::makeBytecode(bc.hash, std::move(bc));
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
    std::uint32_t w, h;
  };
  const std::vector<ClearCase> clCases{
      {0, 0, 100, 100, 0u, 0, 0, 0, 0, 100u, 100u},
      {10, 10, 90, 90, 1u, 20, 5, 80, 120, 100u, 100u},
      {0, 0, 50, 50, 1u, 60, 60, 100, 100, 100u, 100u},
      {-10, -10, 200, 200, 0u, 0, 0, 0, 0, 64u, 48u},
  };
  for (const auto& c : clCases) {
    cmds.push_back("CLEAR_CLIP " + std::to_string(c.vl) + " " + std::to_string(c.vt) + " " +
                   std::to_string(c.vr) + " " + std::to_string(c.vb) + " " +
                   std::to_string(c.hasCr) + " " + std::to_string(c.cl) + " " +
                   std::to_string(c.ct) + " " + std::to_string(c.cr) + " " + std::to_string(c.cb) +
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
                                                              c.cl, c.ct, c.cr, c.cb, c.w, c.h);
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
