#include "semantics_lean_diff_common.hpp"
#include "pe/d3d9_pe_state_shadow.hpp"
#include "pe/d3d9_pe_stateblock_value.hpp"
#include "wire/generated/d3d9_resource_copy_tables.generated.hpp"

namespace dxmt9::semantics_diff {

void testCoordSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> viewports = {
      {0, 0},     {0, 720},   {1280, 0},   {1, 1},       {2, 2},       {8, 6},       {320, 240},
      {640, 480}, {800, 600}, {1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160},
  };
  std::mt19937 rng(0x5EED1801u);
  for (int i = 0; i < 40; ++i) {
    viewports.emplace_back(1u + (rng() % 4096u), 1u + (rng() % 2160u));
  }

  std::vector<std::string> cmds;
  cmds.reserve(viewports.size() + 3 + 32);
  for (const auto& [w, h] : viewports) {
    cmds.push_back("HPF " + std::to_string(w) + " " + std::to_string(h));
  }
  for (std::uint32_t cull = 1; cull <= 3; ++cull) {
    cmds.push_back("CULL " + std::to_string(cull));
  }

  struct DepthCase {
    const char* lName;
    core::Format lFmt;
    const char* mName;
    metal_base::PixelFormat mFmt;
  };
  const std::array<std::pair<const char*, core::Format>, 8> logicalDepths{{
      {"D16", core::Format::D16},
      {"D24S8", core::Format::D24S8},
      {"D24X8", core::Format::D24X8},
      {"DF16", core::Format::DF16},
      {"DF24", core::Format::DF24},
      {"D32", core::Format::D32},
      {"D32F", core::Format::D32F_LOCKABLE},
      {"INTZ", core::Format::INTZ},
  }};
  const std::array<std::pair<const char*, metal_base::PixelFormat>, 4> metalDepths{{
      {"D16U", metal_base::PixelFormat::Depth16Unorm},
      {"D24S8", metal_base::PixelFormat::Depth24Unorm_Stencil8},
      {"D32F", metal_base::PixelFormat::Depth32Float},
      {"D32FS8", metal_base::PixelFormat::Depth32Float_Stencil8},
  }};
  std::vector<DepthCase> depthCases;
  for (const auto& [ln, lf] : logicalDepths) {
    for (const auto& [mn, mf] : metalDepths) {
      depthCases.push_back({ln, lf, mn, mf});
      cmds.push_back(std::string("DBIAS ") + ln + " " + mn);
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0;

  // 1a. halfPixelFixup across ALL 3 production paths: core::halfPixelFixup,
  //     draw_detail::progVsFixupConstants, draw_detail::ffpVertexConstants.
  direct_wire::DirectEncodeState st{};
  for (const auto& [w, h] : viewports) {
    long long fxNum = 0, fxDen = 1, fyNum = 0, fyDen = 1;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%lld %lld %lld %lld", &fxNum, &fxDen, &fyNum,
                         &fyDen),
             4);
    const double expFx = static_cast<double>(fxNum) / static_cast<double>(fxDen);
    const double expFy = static_cast<double>(fyNum) / static_cast<double>(fyDen);

    const core::Viewport vp{0, 0, w, h, 0.0f, 1.0f};
    const auto coreFixup = core::halfPixelFixup(vp);
    CHECK_NEAR(coreFixup[0], expFx, 1.0e-7);
    CHECK_NEAR(coreFixup[1], expFy, 1.0e-7);

    st.viewport = D9CViewport{0, 0, w, h, 0.0f, 1.0f};
    const auto progFixup = direct_wire::draw_detail::progVsFixupConstants(st);
    CHECK_NEAR(progFixup.halfPixelFixup[0], expFx, 1.0e-7);
    CHECK_NEAR(progFixup.halfPixelFixup[1], expFy, 1.0e-7);

    const auto ffpFixup = direct_wire::draw_detail::ffpVertexConstants(st);
    CHECK_NEAR(ffpFixup.halfPixelFixup[0], expFx, 1.0e-7);
    CHECK_NEAR(ffpFixup.halfPixelFixup[1], expFy, 1.0e-7);
  }

  // 1b. toCullMode
  for (std::uint32_t cull = 1; cull <= 3; ++cull) {
    unsigned expCull = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expCull), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toCullMode(cull)), expCull);
  }

  // 1c. toMetalDepthBiasConstant
  for (const auto& dc : depthCases) {
    unsigned long long expScale = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expScale), 1);
    for (float bias : {-0.001f, 0.0f, 0.00025f}) {
      const float actual = convert::toMetalDepthBiasConstant(bias, dc.lFmt, dc.mFmt);
      const float expected = bias * static_cast<float>(expScale);
      CHECK_NEAR(actual, expected, 1.0e-2);
    }
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// Priority 2 Differential: AlphaTest FsVolatile, Fog Resolution, Const Clamping
// ============================================================================

void testStateFormatSemanticsDifferential(const std::string& oraclePath,
                                          std::uint64_t& totalQueries) {
  struct FmtEntry {
    const char* name;
    core::Format fmt;
  };
  const std::array<FmtEntry, 40> formats{{
      {"A8R8G8B8", core::Format::A8R8G8B8},
      {"X8R8G8B8", core::Format::X8R8G8B8},
      {"A8B8G8R8", core::Format::A8B8G8R8},
      {"X8B8G8R8", core::Format::X8B8G8R8},
      {"R5G6B5", core::Format::R5G6B5},
      {"A1R5G5B5", core::Format::A1R5G5B5},
      {"X1R5G5B5", core::Format::X1R5G5B5},
      {"A4R4G4B4", core::Format::A4R4G4B4},
      {"A8", core::Format::A8},
      {"R16F", core::Format::R16F},
      {"R32F", core::Format::R32F},
      {"G16R16F", core::Format::G16R16F},
      {"G32R32F", core::Format::G32R32F},
      {"G16R16", core::Format::G16R16},
      {"A16B16G16R16F", core::Format::A16B16G16R16F},
      {"A32B32G32R32F", core::Format::A32B32G32R32F},
      {"A16B16G16R16", core::Format::A16B16G16R16},
      {"Q16W16V16U16", core::Format::Q16W16V16U16},
      {"A2R10G10B10", core::Format::A2R10G10B10},
      {"A2B10G10R10", core::Format::A2B10G10R10},
      {"L8", core::Format::L8},
      {"L16", core::Format::L16},
      {"A8L8", core::Format::A8L8},
      {"V8U8", core::Format::V8U8},
      {"Q8W8V8U8", core::Format::Q8W8V8U8},
      {"V16U16", core::Format::V16U16},
      {"DXT1", core::Format::DXT1},
      {"DXT3", core::Format::DXT3},
      {"DXT5", core::Format::DXT5},
      {"ATI1", core::Format::ATI1},
      {"ATI2", core::Format::ATI2},
      {"D24S8", core::Format::D24S8},
      {"D24X8", core::Format::D24X8},
      {"D16", core::Format::D16},
      {"D32", core::Format::D32},
      {"D32F", core::Format::D32F_LOCKABLE},
      {"INTZ", core::Format::INTZ},
      {"DF16", core::Format::DF16},
      {"DF24", core::Format::DF24},
      {"D24FS8", core::Format::D24FS8},
  }};

  struct FmtQuery {
    core::Format fmt;
    bool d24;
    bool d32s8;
    bool isRt;
    bool supF;
    bool supX8;
  };
  std::vector<FmtQuery> fmtQueries;
  std::vector<std::string> cmds;

  for (const auto& fe : formats) {
    for (int d24 = 0; d24 <= 1; ++d24) {
      for (int d32s8 = 0; d32s8 <= 1; ++d32s8) {
        for (int isRt = 0; isRt <= 1; ++isRt) {
          for (int supF = 0; supF <= 1; ++supF) {
            for (int supX8 = 0; supX8 <= 1; ++supX8) {
              fmtQueries.push_back(
                  {fe.fmt, d24 != 0, d32s8 != 0, isRt != 0, supF != 0, supX8 != 0});
              cmds.push_back(std::string("FMT ") + fe.name + " " + std::to_string(d24) + " " +
                             std::to_string(d32s8) + " " + std::to_string(isRt) + " " +
                             std::to_string(supF) + " " + std::to_string(supX8));
            }
          }
        }
      }
    }
  }
  for (std::uint32_t c = 1; c <= 8; ++c)
    cmds.push_back("CMP " + std::to_string(c));
  for (std::uint32_t op = 1; op <= 5; ++op)
    cmds.push_back("BLEND_OP " + std::to_string(op));
  for (std::uint32_t f = 1; f <= 15; ++f) {
    cmds.push_back("BLEND_FAC " + std::to_string(f) + " 0");
    cmds.push_back("BLEND_FAC " + std::to_string(f) + " 1");
  }
  for (std::uint32_t src = 1; src <= 15; ++src) {
    for (std::uint32_t dst = 1; dst <= 15; ++dst) {
      cmds.push_back("BLEND_PAIR " + std::to_string(src) + " " + std::to_string(dst));
    }
  }
  for (std::uint32_t s = 1; s <= 8; ++s)
    cmds.push_back("STENCIL_OP " + std::to_string(s));
  for (std::uint32_t m = 0; m < 16; ++m)
    cmds.push_back("WMASK " + std::to_string(m));

  // 3g. Exhaustive 16 primary D3DLOCK_* subsets x 4 auxiliary flag subsets = 64 raw bitmasks
  std::vector<std::uint32_t> lockFlagCases;
  lockFlagCases.reserve(64);
  const std::array<std::uint32_t, 4> auxFlags{{
      0u,
      dxmt9::d3d9::kD3DLockNoSysLock,
      dxmt9::d3d9::kD3DLockNoDirtyUpdate,
      dxmt9::d3d9::kD3DLockNoSysLock | dxmt9::d3d9::kD3DLockNoDirtyUpdate,
  }};
  for (std::uint32_t aux : auxFlags) {
    for (std::uint32_t m = 0; m < 16; ++m) {
      std::uint32_t raw = aux;
      if ((m & 1u) != 0u) raw |= dxmt9::d3d9::kD3DLockReadOnly;
      if ((m & 2u) != 0u) raw |= dxmt9::d3d9::kD3DLockNoOverwrite;
      if ((m & 4u) != 0u) raw |= dxmt9::d3d9::kD3DLockDiscard;
      if ((m & 8u) != 0u) raw |= dxmt9::d3d9::kD3DLockDoNotWait;
      lockFlagCases.push_back(raw);
      cmds.push_back("LOCK_FLAGS " + std::to_string(raw));
    }
  }

  // 3h. Exhaustive 64 surface/texture/volume D3DLOCK_DISCARD policy states (R-VERIF-20.5)
  for (std::uint32_t idx = 0u; idx < 64u; ++idx) {
    const unsigned d = (idx & 1u) ? 1u : 0u;
    const unsigned r = (idx & 2u) ? 1u : 0u;
    const unsigned n = (idx & 4u) ? 1u : 0u;
    const unsigned p = (idx & 8u) ? 1u : 0u;
    const unsigned dyn = (idx & 16u) ? 1u : 0u;
    const unsigned full = (idx & 32u) ? 1u : 0u;
    cmds.push_back("SURFACE_LOCK_DISCARD " + std::to_string(d) + " " + std::to_string(r) + " " +
                   std::to_string(n) + " " + std::to_string(p) + " " + std::to_string(dyn) + " " +
                   std::to_string(full));
  }

  // 3i. Exhaustive 128 buffer D3DLOCK_* pool/usage/config sanitize states (R-VERIF-20.6)
  for (std::uint32_t idx = 0u; idx < 128u; ++idx) {
    cmds.push_back(
        "BUFFER_LOCK_SANITIZE " + std::to_string((idx & 1u) ? 1u : 0u) + " " +
        std::to_string((idx & 2u) ? 1u : 0u) + " " + std::to_string((idx & 4u) ? 1u : 0u) + " " +
        std::to_string((idx & 8u) ? 1u : 0u) + " " + std::to_string((idx & 16u) ? 1u : 0u) + " " +
        std::to_string((idx & 32u) ? 1u : 0u) + " " + std::to_string((idx & 64u) ? 1u : 0u));
  }

  // 3j. Exhaustive 8 texture/volume DEFAULT-pool lockability states (R-VERIF-20.7)
  for (std::uint32_t idx = 0u; idx < 8u; ++idx) {
    cmds.push_back("DEFAULT_TEX_LOCK " + std::to_string((idx & 1u) ? 1u : 0u) + " " +
                   std::to_string((idx & 2u) ? 1u : 0u) + " " +
                   std::to_string((idx & 4u) ? 1u : 0u));
  }

  // 3k. Exhaustive RT/DS bind-time validation (F-CORE-1.5)
  const std::array<std::uint32_t, 4> rtDsUsages{{0u, 0x1u, 0x2u, 0x3u}};
  for (std::uint32_t slot = 0u; slot <= 4u; ++slot) {
    for (unsigned hasSurf = 0u; hasSurf <= 1u; ++hasSurf) {
      for (std::uint32_t pool = 0u; pool <= 3u; ++pool) {
        for (std::uint32_t u : rtDsUsages) {
          cmds.push_back("RT_DS_BIND 0 " + std::to_string(slot) + " " + std::to_string(hasSurf) +
                         " " + std::to_string(pool) + " " + std::to_string(u));
        }
      }
    }
  }
  for (unsigned hasSurf = 0u; hasSurf <= 1u; ++hasSurf) {
    for (std::uint32_t pool = 0u; pool <= 3u; ++pool) {
      for (std::uint32_t u : rtDsUsages) {
        cmds.push_back("RT_DS_BIND 1 0 " + std::to_string(hasSurf) + " " + std::to_string(pool) +
                       " " + std::to_string(u));
      }
    }
  }

  // 3l. SetMaximumFrameLatency normalization (R-VERIF-39.5)
  for (std::uint32_t req = 0u; req <= 35u; ++req) {
    cmds.push_back("MAX_FRAME_LATENCY " + std::to_string(req));
  }

  // 3m. extraFrontbuffer BackBufferCount invariant (R-VERIF-39.4)
  for (std::uint32_t se = 0u; se <= 6u; ++se) {
    for (std::uint32_t cnt = 0u; cnt <= 4u; ++cnt) {
      for (unsigned extra = 0u; extra <= 1u; ++extra) {
        cmds.push_back("EXTRA_FRONTBUFFER " + std::to_string(se) + " " + std::to_string(cnt) + " " +
                       std::to_string(extra));
      }
    }
  }

  // 3n. Raw D3DFORMAT depth-stencil & stencil-aspect classifiers (R-VERIF-34.3)
  const std::array<std::uint32_t, 18> depthStencilCheckFmts{{
      0u,
      21u,
      22u,
      26u,
      70u,
      71u,
      73u,
      75u,
      77u,
      79u,
      80u,
      82u,
      83u,
      84u,
      0x36314644u,
      0x34324644u,
      0x5A544E49u,
      0x31545844u,
  }};
  for (std::uint32_t f : depthStencilCheckFmts) {
    cmds.push_back("D3D_DEPTH_STENCIL_FMT " + std::to_string(f));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0;

  // 3a. Exhaustive 40 formats x 32 limit/policy states = 1,280 checks
  for (const auto& q : fmtQueries) {
    unsigned expPf = 0, expSrgb = 0, swR = 0, swG = 0, swB = 0, swA = 0;
    unsigned hd = 0, hs = 0, nsw = 0, pfv = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u %u %u %u", &expPf,
                         &expSrgb, &swR, &swG, &swB, &swA, &hd, &hs, &nsw, &pfv),
             10);

    core::BackendLimits lim{};
    lim.supportsDepth24Stencil8 = q.d24;
    lim.supportsDepth32FloatStencil8 = q.d32s8;

    core::TextureDesc td{};
    td.format = q.fmt;
    td.usage = q.isRt ? core::UsageRenderTarget : 0u;
    const auto policy = convert::toFormatMetalPolicy(td, lim, q.supF, q.supX8);

    CHECK_EQ(static_cast<unsigned>(policy.pixelFormat), expPf);
    CHECK_EQ(static_cast<unsigned>(policy.srgbPixelFormat), expSrgb);
    CHECK_EQ(static_cast<unsigned>(policy.shaderReadSwizzle.r), swR);
    CHECK_EQ(static_cast<unsigned>(policy.shaderReadSwizzle.g), swG);
    CHECK_EQ(static_cast<unsigned>(policy.shaderReadSwizzle.b), swB);
    CHECK_EQ(static_cast<unsigned>(policy.shaderReadSwizzle.a), swA);
    CHECK_EQ(convert::formatHasDepthAspect(q.fmt) ? 1u : 0u, hd);
    CHECK_EQ(convert::formatHasStencilAspect(q.fmt) ? 1u : 0u, hs);
    CHECK_EQ(convert::formatNeedsShaderReadSwizzle(q.fmt) ? 1u : 0u, nsw);
    const bool hasPfv = (std::to_underlying(policy.usage) &
                         std::to_underlying(metal_base::TextureUsage::PixelFormatView)) != 0u;
    CHECK_EQ(hasPfv ? 1u : 0u, pfv);
  }

  // 3b. CompareFunction (1..8)
  for (std::uint32_t c = 1; c <= 8; ++c) {
    unsigned exp = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toCompareFunction(c)), exp);
  }

  // 3c. BlendOperation (1..5)
  for (std::uint32_t op = 1; op <= 5; ++op) {
    unsigned exp = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toBlendOperation(op)), exp);
  }

  // 3d. BlendFactor (1..15 x {RGB, Alpha})
  for (std::uint32_t f = 1; f <= 15; ++f) {
    for (int lane = 0; lane <= 1; ++lane) {
      unsigned exp = 99;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
      CHECK_EQ(static_cast<unsigned>(convert::toBlendFactor(f, lane != 0)), exp);
    }
  }

  // 3d-pair. Exhaustive 15x15 = 225 legacy BothSrcAlpha / BothInvSrcAlpha pairs
  for (std::uint32_t src = 1; src <= 15; ++src) {
    for (std::uint32_t dst = 1; dst <= 15; ++dst) {
      unsigned expSrc = 99, expDst = 99;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expSrc, &expDst), 2);
      std::uint32_t s = src;
      std::uint32_t d = dst;
      convert::resolveLegacyBothBlendPair(s, d);
      CHECK_EQ(s, expSrc);
      CHECK_EQ(d, expDst);
    }
  }

  // 3e. StencilOperation (1..8)
  for (std::uint32_t s = 1; s <= 8; ++s) {
    unsigned exp = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toStencilOperation(s)), exp);
  }

  // 3f. ColorWriteMask (0..15)
  for (std::uint32_t m = 0; m < 16; ++m) {
    unsigned exp = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toColorWriteMask(m)), exp);
  }

  // 3g. D3D9 buffer lock-flag bitmask normalization, PE hazard flush, and Unix
  //     core-flag translation (R-VERIF-20.4)
  for (std::uint32_t raw : lockFlagCases) {
    unsigned expNorm = 0, expIntent = 99, expFlush = 99, expCore = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &expNorm, &expIntent, &expFlush,
                         &expCore),
             4);
    CHECK_EQ(dxmt9::d3d9::normalizeD3d9LockFlags(raw), expNorm);
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::classifyD3d9BufferLock(raw)), expIntent);
    CHECK_EQ(dxmt9::d3d9::pe::bufferLockRequiresHazardFlush(raw) ? 1u : 0u, expFlush);
    CHECK_EQ(dxmt9::d3d9::d3d9LockFlagsToCoreMask(raw, core::UsageDiscard, core::UsageNoOverwrite,
                                                  core::UsageReadOnly),
             expCore);
  }

  // 3h. Surface/texture/volume D3DLOCK_DISCARD policy (R-VERIF-20.5)
  for (std::uint32_t i = 0u; i < 64u; ++i) {
    unsigned expReject = 99u, expClearDiscard = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expReject, &expClearDiscard), 2);
    const bool hasDiscard = (i & 1u) != 0u;
    const bool hasReadOnly = (i & 2u) != 0u;
    const bool hasNoOverwrite = (i & 4u) != 0u;
    const bool poolIsDefault = (i & 8u) != 0u;
    const bool isDynamic = (i & 16u) != 0u;
    const bool isFullExtent = (i & 32u) != 0u;
    std::uint32_t raw = dxmt9::d3d9::kD3DLockNoSysLock;
    if (hasDiscard) raw |= dxmt9::d3d9::kD3DLockDiscard;
    if (hasReadOnly) raw |= dxmt9::d3d9::kD3DLockReadOnly;
    if (hasNoOverwrite) raw |= dxmt9::d3d9::kD3DLockNoOverwrite;
    std::uint32_t outFlags = 0xdeadbeefu;
    const bool allowed = dxmt9::d3d9::sanitizeD3d9SurfaceLockFlags(raw, poolIsDefault, isDynamic,
                                                                   isFullExtent, outFlags);
    CHECK_EQ(allowed ? 0u : 1u, expReject);
    if (allowed) {
      std::uint32_t expectedFlags = dxmt9::d3d9::normalizeD3d9LockFlags(raw);
      if (expClearDiscard != 0u) {
        expectedFlags &= ~dxmt9::d3d9::kD3DLockDiscard;
      }
      CHECK_EQ(outFlags, expectedFlags);
    }
  }

  // 3i. Buffer D3DLOCK_* sanitization policy (R-VERIF-20.6)
  for (std::uint32_t i = 0u; i < 128u; ++i) {
    unsigned expClearMask = 0xdeadbeefu;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expClearMask), 1);
    std::uint32_t raw = dxmt9::d3d9::kD3DLockNoSysLock;
    if ((i & 1u) != 0u) raw |= dxmt9::d3d9::kD3DLockDiscard;
    if ((i & 2u) != 0u) raw |= dxmt9::d3d9::kD3DLockReadOnly;
    if ((i & 4u) != 0u) raw |= dxmt9::d3d9::kD3DLockNoOverwrite;
    if ((i & 8u) != 0u) raw |= dxmt9::d3d9::kD3DLockDoNotWait;
    const std::uint32_t actual = dxmt9::d3d9::sanitizeD3d9BufferLockFlags(
        raw, (i & 16u) != 0u, (i & 32u) != 0u, (i & 64u) != 0u);
    CHECK_EQ(actual, raw & ~expClearMask);
  }

  // 3j. Texture/volume DEFAULT-pool lockability gate (R-VERIF-20.7)
  for (std::uint32_t i = 0u; i < 8u; ++i) {
    unsigned expAllowed = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expAllowed), 1);
    const bool actual =
        dxmt9::d3d9::defaultPoolTextureLockAllowed((i & 1u) != 0u, (i & 2u) != 0u, (i & 4u) != 0u);
    CHECK_EQ(actual ? 1u : 0u, expAllowed);
  }

  // 3k. RT/DS bind-time validation (F-CORE-1.5)
  for (std::uint32_t slot = 0u; slot <= 4u; ++slot) {
    for (unsigned hasSurf = 0u; hasSurf <= 1u; ++hasSurf) {
      for (std::uint32_t pool = 0u; pool <= 3u; ++pool) {
        for (std::uint32_t u : rtDsUsages) {
          unsigned expOk = 99u;
          CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expOk), 1);
          CHECK_EQ(dxmt9::d3d9::generated::validateRenderTargetBind(slot, hasSurf != 0u, pool, u)
                       ? 1u
                       : 0u,
                   expOk);
        }
      }
    }
  }
  for (unsigned hasSurf = 0u; hasSurf <= 1u; ++hasSurf) {
    for (std::uint32_t pool = 0u; pool <= 3u; ++pool) {
      for (std::uint32_t u : rtDsUsages) {
        unsigned expOk = 99u;
        CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expOk), 1);
        CHECK_EQ(dxmt9::d3d9::generated::validateDepthStencilBind(hasSurf != 0u, pool, u) ? 1u : 0u,
                 expOk);
      }
    }
  }

  // 3l. SetMaximumFrameLatency normalization (R-VERIF-39.5)
  for (std::uint32_t req = 0u; req <= 35u; ++req) {
    unsigned expValid = 99u, expVal = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expValid, &expVal), 2);
    const auto actual = dxmt9::d3d9::generated::normalizeMaxFrameLatency(req);
    CHECK_EQ(actual.has_value() ? 1u : 0u, expValid);
    if (actual.has_value()) CHECK_EQ(*actual, expVal);
  }

  // 3m. extraFrontbuffer BackBufferCount invariant (R-VERIF-39.4)
  for (std::uint32_t se = 0u; se <= 6u; ++se) {
    for (std::uint32_t cnt = 0u; cnt <= 4u; ++cnt) {
      for (unsigned extra = 0u; extra <= 1u; ++extra) {
        unsigned expEff = 99u;
        CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expEff), 1);
        CHECK_EQ(dxmt9::d3d9::generated::effectiveBackBufferCountWithExtraFrontbuffer(se, cnt,
                                                                                      extra != 0u),
                 expEff);
      }
    }
  }

  // 3n. Raw D3DFORMAT depth-stencil & stencil-aspect classifiers (R-VERIF-34.3)
  for (std::uint32_t f : depthStencilCheckFmts) {
    unsigned expDepth = 99u, expStencil = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expDepth, &expStencil), 2);
    CHECK_EQ(dxmt9::d3d9::generated::isDepthStencilD3dFormat(f) ? 1u : 0u, expDepth);
    CHECK_EQ(dxmt9::d3d9::generated::hasStencilD3dFormat(f) ? 1u : 0u, expStencil);
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// Phase B Differential: Vertex Decl / Stream Step / Sampler / Copy / D3DBC
// ============================================================================

void testPhaseBSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;

  // B.1a: All 18 D3DDECLTYPE values (0..16 supported + 17 unsupported)
  for (std::uint32_t t = 0u; t <= 17u; ++t) {
    cmds.push_back("VTX_FMT " + std::to_string(t));
  }

  // B.1b: Stream-source stepping across stream 0 and stream 1 x all 4 flag combinations
  struct StreamStepCase {
    std::uint32_t stream;
    std::uint32_t freq;
  };
  std::vector<StreamStepCase> stepCases;
  for (std::uint32_t st : {0u, 1u, 3u}) {
    for (std::uint32_t fl = 0u; fl < 4u; ++fl) {
      const std::uint32_t freq = ((fl & 1u) ? core::kStreamSourceIndexedData : 0u) |
                                 ((fl & 2u) ? core::kStreamSourceInstanceData : 0u) | 4u;
      stepCases.push_back({st, freq});
      cmds.push_back("STREAM_STEP " + std::to_string(st) + " " + std::to_string(freq));
    }
  }

  // B.2: Sampler state translation across filter, address, border, aniso, mip/lod, depthCompare
  struct SamplerCase {
    std::uint32_t minF, magF, mipF, au, av, aw, border, aniso, maxMip, lod;
    bool dc;
  };
  const std::vector<SamplerCase> samplerCases{
      {1, 1, 0, 1, 2, 3, 0x00000000u, 16, 4, 0, false},
      {1, 1, 0, 4, 5, 3, 0xffffffffu, 0, 3, 2, false},
      {2, 2, 1, 3, 4, 1, 0xff000000u, 8, 2, 1, false},
      {3, 2, 2, 1, 1, 1, 0x00abcdefu, 0, 0, 0, false},
      {3, 2, 3, 2, 4, 5, 0xff123456u, 32, 3, 1, false},
      {2, 3, 3, 4, 3, 2, 0xffffffffu, 8, 1, 4, false},
      {3, 3, 2, 3, 3, 3, 0x00000000u, 16, 2, 0, true},
      {2, 2, 0, 3, 3, 3, 0x00000000u, 4, 5, 0, true},
  };
  for (const auto& sc : samplerCases) {
    cmds.push_back(
        "SAMPLER " + std::to_string(sc.minF) + " " + std::to_string(sc.magF) + " " +
        std::to_string(sc.mipF) + " " + std::to_string(sc.au) + " " + std::to_string(sc.av) + " " +
        std::to_string(sc.aw) + " " + std::to_string(sc.border) + " " + std::to_string(sc.aniso) +
        " " + std::to_string(sc.maxMip) + " " + std::to_string(sc.lod) + " " + (sc.dc ? "1" : "0"));
  }

  // B.3a: Exhaustive 4x4x4 = 64 copy-op pool compatibility + UMA storage mode
  for (std::uint32_t op = 0u; op < 4u; ++op) {
    for (std::uint32_t sp = 0u; sp < 4u; ++sp) {
      for (std::uint32_t dp = 0u; dp < 4u; ++dp) {
        cmds.push_back("COPY_POOL " + std::to_string(op) + " " + std::to_string(sp) + " " +
                       std::to_string(dp));
      }
    }
  }

  // B.3b: UpdateTexture mip-chain sub-level alignment cases
  struct UpdTexCase {
    std::uint32_t sw, sh, sd, sl, dw, dh, dd, dl;
  };
  const std::vector<UpdTexCase> updTexCases{
      {512, 512, 1, 10, 512, 512, 1, 10}, {128, 128, 1, 2, 512, 512, 1, 10},
      {64, 32, 1, 4, 256, 128, 1, 9},     {512, 512, 1, 10, 128, 128, 1, 3},
      {16, 16, 4, 3, 64, 64, 16, 7},      {100, 100, 1, 2, 512, 512, 1, 10},
      {128, 64, 1, 2, 64, 128, 1, 2},     {0, 64, 1, 1, 64, 64, 1, 1},
  };
  for (const auto& tc : updTexCases) {
    cmds.push_back("UPD_TEX_MIP " + std::to_string(tc.sw) + " " + std::to_string(tc.sh) + " " +
                   std::to_string(tc.sd) + " " + std::to_string(tc.sl) + " " +
                   std::to_string(tc.dw) + " " + std::to_string(tc.dh) + " " +
                   std::to_string(tc.dd) + " " + std::to_string(tc.dl));
  }

  // B.4: TEXKILL SM1 vs SM2/SM3 x all 16 writemasks
  for (std::uint32_t maj : {1u, 2u, 3u}) {
    for (std::uint32_t m = 0u; m < 16u; ++m) {
      cmds.push_back("TEXKILL_MASK " + std::to_string(maj) + " " + std::to_string(m));
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (std::uint32_t t = 0u; t <= 17u; ++t) {
    unsigned expAlign = 0, expSize = 0, expSup = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &expAlign, &expSize, &expSup), 3);
    const auto info = shaders::vertexFormatInfo(static_cast<std::uint8_t>(t));
    CHECK_EQ(static_cast<unsigned>(info.alignBytes), expAlign);
    CHECK_EQ(static_cast<unsigned>(info.byteSize), expSize);
    CHECK_EQ(info.supported ? 1u : 0u, expSup);
  }

  for (const auto& sc : stepCases) {
    unsigned expPv = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expPv), 1);
    CHECK_EQ(shaders::streamIsPerVertexStep(sc.stream, sc.freq) ? 1u : 0u, expPv);
  }

  for (const auto& sc : samplerCases) {
    unsigned eMin = 99, eMag = 99, eMip = 99, eAu = 99, eAv = 99, eAw = 99;
    unsigned eBrd = 99, eAniso = 99, eLodMin = 99, eMaxInf = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u %u %u %u", &eMin, &eMag,
                         &eMip, &eAu, &eAv, &eAw, &eBrd, &eAniso, &eLodMin, &eMaxInf),
             10);
    CHECK_EQ(static_cast<unsigned>(convert::toSamplerMinMagFilter(sc.minF)), eMin);
    CHECK_EQ(static_cast<unsigned>(convert::toSamplerMinMagFilter(sc.magF)), eMag);
    const auto au = convert::toSamplerAddressMode(sc.au);
    const auto av = convert::toSamplerAddressMode(sc.av);
    const auto aw = convert::toSamplerAddressMode(sc.aw);
    CHECK_EQ(static_cast<unsigned>(au), eAu);
    CHECK_EQ(static_cast<unsigned>(av), eAv);
    CHECK_EQ(static_cast<unsigned>(aw), eAw);
    const bool usesBorder = au == metal_base::SamplerAddressMode::ClampToBorderColor ||
                            av == metal_base::SamplerAddressMode::ClampToBorderColor ||
                            aw == metal_base::SamplerAddressMode::ClampToBorderColor;
    const auto brd = usesBorder ? convert::toSamplerBorderColor(sc.border)
                                : metal_base::SamplerBorderColor::TransparentBlack;
    CHECK_EQ(static_cast<unsigned>(brd), eBrd);
    CHECK_EQ(convert::toEffectiveMaxAnisotropy(sc.minF, sc.magF, sc.aniso, sc.dc), eAniso);
    auto mip = convert::toSamplerMipFilter(sc.mipF);
    const bool mipNone = mip == metal_base::SamplerMipFilter::NotMipmapped;
    const std::uint32_t lodMin = mipNone ? sc.lod : std::max(sc.lod, sc.maxMip);
    bool maxInf = true;
    if (mipNone && lodMin > 0u) {
      mip = metal_base::SamplerMipFilter::Nearest;
      maxInf = false;
    }
    CHECK_EQ(static_cast<unsigned>(mip), eMip);
    CHECK_EQ(lodMin, eLodMin);
    CHECK_EQ(maxInf ? 1u : 0u, eMaxInf);
  }

  for (std::uint32_t op = 0u; op < 4u; ++op) {
    for (std::uint32_t sp = 0u; sp < 4u; ++sp) {
      for (std::uint32_t dp = 0u; dp < 4u; ++dp) {
        unsigned expValid = 99, expSrcStor = 99, expDstStor = 99;
        CHECK_EQ(
            std::sscanf(responses[idx++].c_str(), "%u %u %u", &expValid, &expSrcStor, &expDstStor),
            3);
        CHECK_EQ(dxmt9::d3d9::generated::isCopyOpPoolPairValid(
                     static_cast<dxmt9::d3d9::generated::CopyOpKind>(op), sp, dp)
                     ? 1u
                     : 0u,
                 expValid);
        CHECK_EQ(static_cast<unsigned>(convert::toResourceOptions(static_cast<core::Pool>(sp), 0u)),
                 expSrcStor);
        CHECK_EQ(static_cast<unsigned>(convert::toResourceOptions(static_cast<core::Pool>(dp), 0u)),
                 expDstStor);
      }
    }
  }

  for (const auto& tc : updTexCases) {
    unsigned eValid = 99, eSrc = 99, eDst = 99, eCnt = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &eValid, &eSrc, &eDst, &eCnt), 4);
    const auto plan = dxmt9::d3d9::generated::resolveUpdateTextureMipPlan(
        tc.sw, tc.sh, tc.sd, tc.sl, tc.dw, tc.dh, tc.dd, tc.dl);
    CHECK_EQ(plan.has_value() ? 1u : 0u, eValid);
    if (plan) {
      CHECK_EQ(plan->srcBase, eSrc);
      CHECK_EQ(plan->dstBase, eDst);
      CHECK_EQ(plan->copyLevels, eCnt);
    }
  }

  for (std::uint32_t maj : {1u, 2u, 3u}) {
    for (std::uint32_t m = 0u; m < 16u; ++m) {
      unsigned expMask = 99;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expMask), 1);
      CHECK_EQ(static_cast<unsigned>(shaders::generated::effectiveTexkillMask(maj, m)), expMask);
    }
  }

  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-28 Differential: SSA Optimizer Reflected Tables
// ============================================================================

void testStateBlockSemanticsDifferential(const std::string& oraclePath,
                                         std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  // 1) Exhaustive Fin 256 D3DRS_* scope
  for (unsigned k = 0u; k < 256u; ++k) {
    cmds.push_back("SB_RS_SCOPE " + std::to_string(k));
  }
  // 2) Exhaustive Fin 64 D3DTSS_* scope
  for (unsigned k = 0u; k < 64u; ++k) {
    cmds.push_back("SB_TSS_SCOPE " + std::to_string(k));
  }
  // 3) Exhaustive Fin 16 D3DSAMP_* scope
  for (unsigned k = 0u; k < 16u; ++k) {
    cmds.push_back("SB_SAMP_SCOPE " + std::to_string(k));
  }
  // 4) All 22 StateBlockCaptureCategory scopes
  for (unsigned c = 0u; c < 22u; ++c) {
    cmds.push_back("SB_CAT_SCOPE " + std::to_string(c));
  }
  // 5) Exhaustive Fin 256 default render states (autoDS = true, maxPointSize = 64.0f)
  const std::uint32_t kMaxPtBits = std::bit_cast<std::uint32_t>(64.0f);
  for (unsigned k = 0u; k < 256u; ++k) {
    cmds.push_back("SB_DEF_RS " + std::to_string(k) + " 1 " + std::to_string(kMaxPtBits));
  }
  // Also autoDS = false for D3DRS_ZENABLE (7)
  cmds.push_back("SB_DEF_RS 7 0 " + std::to_string(kMaxPtBits));
  // 6) Stage 0 and Stage 3 default TSS across keys 0..33
  for (unsigned st : {0u, 3u}) {
    for (unsigned k = 0u; k <= 33u; ++k) {
      cmds.push_back("SB_DEF_TSS " + std::to_string(st) + " " + std::to_string(k));
    }
  }
  // 7) Exhaustive Fin 16 default sampler states
  for (unsigned k = 0u; k < 16u; ++k) {
    cmds.push_back("SB_DEF_SAMP 0 " + std::to_string(k));
  }
  // 8) StateBlock capture/apply transition replay (F6: PeStateBlockValues)
  struct CaptureApplyCase {
    unsigned disp;
    unsigned key;
    unsigned capVal;
    unsigned mutVal;
  };
  const std::array<CaptureApplyCase, 5> capApplyCases{{
      {2u, 168u, 15u, 3u},  // D3DSBT_PIXELSTATE (2) tracks COLORWRITEENABLE (168)
      {2u, 137u, 1u, 0u},   // D3DSBT_PIXELSTATE (2) ignores LIGHTING (137)
      {3u, 137u, 1u, 0u},   // D3DSBT_VERTEXSTATE (3) tracks LIGHTING (137)
      {3u, 168u, 15u, 3u},  // D3DSBT_VERTEXSTATE (3) ignores COLORWRITEENABLE (168)
      {1u, 168u, 15u, 3u},  // D3DSBT_ALL (1) tracks all keys
  }};
  for (const auto& c : capApplyCases) {
    cmds.push_back("SB_CAPTURE_APPLY " + std::to_string(c.disp) + " " + std::to_string(c.key) +
                   " " + std::to_string(c.capVal) + " " + std::to_string(c.mutVal));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (unsigned k = 0u; k < 256u; ++k) {
    unsigned expScope = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expScope), 1);
    const bool px = stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, k);
    const bool vx = stateBlockRenderStateSelected(StateBlockCaptureDisposition::VertexState, k);
    const unsigned gotScope = (px ? 1u : 0u) | (vx ? 2u : 0u);
    CHECK_EQ(gotScope, expScope);
    CHECK_EQ(stateBlockRenderStateSelected(StateBlockCaptureDisposition::All, k) ? 1u : 0u, 1u);
  }
  for (unsigned k = 0u; k < 64u; ++k) {
    unsigned expScope = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expScope), 1);
    const bool px =
        stateBlockTextureStageStateSelected(StateBlockCaptureDisposition::PixelState, k);
    const bool vx =
        stateBlockTextureStageStateSelected(StateBlockCaptureDisposition::VertexState, k);
    CHECK_EQ(((px ? 1u : 0u) | (vx ? 2u : 0u)), expScope);
  }
  for (unsigned k = 0u; k < 16u; ++k) {
    unsigned expScope = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expScope), 1);
    const bool px = stateBlockSamplerStateSelected(StateBlockCaptureDisposition::PixelState, k);
    const bool vx = stateBlockSamplerStateSelected(StateBlockCaptureDisposition::VertexState, k);
    CHECK_EQ(((px ? 1u : 0u) | (vx ? 2u : 0u)), expScope);
  }
  for (unsigned c = 0u; c < 22u; ++c) {
    unsigned expScope = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expScope), 1);
    const auto cat = static_cast<StateBlockCaptureCategory>(c);
    const bool px =
        stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::PixelState, cat);
    const bool vx =
        stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::VertexState, cat);
    CHECK_EQ(((px ? 1u : 0u) | (vx ? 2u : 0u)), expScope);
  }
  for (unsigned k = 0u; k < 256u; ++k) {
    unsigned long long expVal = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expVal), 1);
    CHECK_EQ(dxmt9::d3d9::defaultRenderStateValue(k, true, 64.0f),
             static_cast<std::uint32_t>(expVal));
  }
  {
    unsigned long long expVal = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expVal), 1);
    CHECK_EQ(dxmt9::d3d9::defaultRenderStateValue(7u, false, 64.0f),
             static_cast<std::uint32_t>(expVal));
  }
  for (unsigned st : {0u, 3u}) {
    for (unsigned k = 0u; k <= 33u; ++k) {
      unsigned long long expVal = 0;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expVal), 1);
      CHECK_EQ(dxmt9::d3d9::defaultTextureStageStateValue(st, k),
               static_cast<std::uint32_t>(expVal));
    }
  }
  for (unsigned k = 0u; k < 16u; ++k) {
    unsigned long long expVal = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expVal), 1);
    CHECK_EQ(dxmt9::d3d9::defaultSamplerStateValue(0u, k), static_cast<std::uint32_t>(expVal));
  }
  // 8) SB_CAPTURE_APPLY tracking-selection + LiveShadow/StateBlockRecorded snapshot/apply parity
  //    (PE COM IDirect3DStateBlock9 wrapper orchestration lives in d3d9_pe_device_com_queries.cpp
  //    and d3d9_pe_device_com_cold.cpp).
  for (const auto& c : capApplyCases) {
    unsigned expRestored = 999u, expTracked = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expRestored, &expTracked), 2);
    const auto disp = c.disp == 2u   ? StateBlockCaptureDisposition::PixelState
                      : c.disp == 3u ? StateBlockCaptureDisposition::VertexState
                                     : StateBlockCaptureDisposition::All;
    const auto rsKey = renderStateSlotKey(c.key);
    PeHotStateShadow live{};
    StateBlockRecorded captured{};
    live.transition().setRenderState(rsKey, c.capVal);
    const auto capturePlan = planPeStateBlockValue(PeStateBlockValueEvent::CaptureAccepted);
    CHECK(capturePlan.valid() && capturePlan.refreshSnapshot() && !capturePlan.poison());
    const bool tracked = stateBlockRenderStateSelected(disp, c.key);
    if (tracked) {
      std::uint32_t snapVal = 0u;
      CHECK(live.snapshot().renderStateShadowTyped().get(rsKey, snapVal));
      captured.writer().renderStates().set(rsKey, snapVal);
    }
    live.transition().setRenderState(rsKey, c.mutVal);
    const auto applyPlan = planPeStateBlockValue(PeStateBlockValueEvent::ApplyAccepted);
    CHECK(applyPlan.valid() && applyPlan.publishLive() && !applyPlan.poison());
    std::uint32_t savedVal = 0u;
    if (captured.snapshot().renderStates().get(rsKey, savedVal)) {
      live.transition().setRenderState(rsKey, savedVal);
    }
    std::uint32_t restored = 999u;
    CHECK(live.snapshot().renderStateShadowTyped().get(rsKey, restored));
    CHECK_EQ(tracked ? 1u : 0u, expTracked);
    CHECK_EQ(restored, expRestored);
  }
  // Also verify TSS & sampler snapshot/apply selection parity across All/PixelState/VertexState.
  const auto tssStage0 = textureStageIndexKey(0u);
  SamplerIndex samp0{};
  CHECK(samplerIndexKey(0u, samp0));
  for (const auto disp : {StateBlockCaptureDisposition::All,
                          StateBlockCaptureDisposition::PixelState,
                          StateBlockCaptureDisposition::VertexState}) {
    for (unsigned key : {1u, 11u, 22u, 24u, 26u}) {
      const auto tssKey = textureStageStateTypeKey(key);
      PeHotStateShadow live{};
      StateBlockRecorded captured{};
      live.transition().setTextureStageState(tssStage0, tssKey, 0x11u);
      const bool tracked = stateBlockTextureStageStateSelected(disp, key);
      if (tracked) {
        std::uint32_t snapVal = 0u;
        CHECK(live.snapshot().tssShadowTyped().get(tssStage0, tssKey, snapVal));
        captured.writer().textureStageStates().set(tssStage0, tssKey, snapVal);
      }
      live.transition().setTextureStageState(tssStage0, tssKey, 0x22u);
      std::uint32_t savedVal = 0u;
      if (captured.snapshot().textureStageStates().get(tssStage0, tssKey, savedVal)) {
        live.transition().setTextureStageState(tssStage0, tssKey, savedVal);
      }
      std::uint32_t restored = 0u;
      CHECK(live.snapshot().tssShadowTyped().get(tssStage0, tssKey, restored));
      CHECK_EQ(restored, tracked ? 0x11u : 0x22u);
    }
    for (unsigned key : {1u, 5u, 11u, 13u}) {
      SamplerStateType sampKey{};
      CHECK(samplerStateTypeKey(key, sampKey));
      PeHotStateShadow live{};
      StateBlockRecorded captured{};
      live.transition().setSamplerState(samp0, sampKey, 0x33u);
      const bool tracked = stateBlockSamplerStateSelected(disp, key);
      if (tracked) {
        std::uint32_t snapVal = 0u;
        CHECK(live.snapshot().samplerStateShadowTyped().get(samp0, sampKey, snapVal));
        captured.writer().samplerStates().set(samp0, sampKey, snapVal);
      }
      live.transition().setSamplerState(samp0, sampKey, 0x44u);
      std::uint32_t savedVal = 0u;
      if (captured.snapshot().samplerStates().get(samp0, sampKey, savedVal)) {
        live.transition().setSamplerState(samp0, sampKey, savedVal);
      }
      std::uint32_t restored = 0u;
      CHECK(live.snapshot().samplerStateShadowTyped().get(samp0, sampKey, restored));
      CHECK_EQ(restored, tracked ? 0x33u : 0x44u);
    }
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-30 Differential: FVF Decoding & Primitive Topology Vertex Counts
// ============================================================================

void testFvfTopologySemanticsDifferential(const std::string& oraclePath,
                                          std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  const std::vector<std::uint32_t> fvfPosCases{
      0x0000u, 0x0002u, 0x0004u, 0x4002u, 0x4004u, 0x0006u,
      0x0008u, 0x000au, 0x000cu, 0x000eu, 0x4006u, 0x4012u,
  };
  for (std::uint32_t fvf : fvfPosCases) {
    cmds.push_back("FVF_POS " + std::to_string(fvf));
  }

  struct PrimCase {
    std::uint32_t pt;
    std::uint32_t n;
  };
  std::vector<PrimCase> primCases;
  for (std::uint32_t pt = 0u; pt <= 7u; ++pt) {
    for (std::uint32_t n : {0u, 1u, 2u, 5u, 1000u}) {
      primCases.push_back({pt, n});
      cmds.push_back("PRIM_VCOUNT " + std::to_string(pt) + " " + std::to_string(n));
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (std::uint32_t fvf : fvfPosCases) {
    unsigned eValid = 99, eDt = 99, eUse = 99, eBytes = 99, eBeta = 99, ePre = 99, eW = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u", &eValid, &eDt, &eUse,
                         &eBytes, &eBeta, &ePre, &eW),
             7);
    const auto pePos = dxmt9::d3d9::generated::lookupFvfPosition(fvf);
    const auto shPos = shaders::generated::lookupFvfPosition(fvf);
    CHECK_EQ(pePos.has_value() ? 1u : 0u, eValid);
    CHECK_EQ(shPos.has_value() ? 1u : 0u, eValid);
    if (pePos && shPos) {
      CHECK_EQ(static_cast<unsigned>(pePos->declType), eDt);
      CHECK_EQ(static_cast<unsigned>(pePos->usage), eUse);
      CHECK_EQ(static_cast<unsigned>(pePos->byteSize), eBytes);
      CHECK_EQ(static_cast<unsigned>(pePos->betaCount), eBeta);
      CHECK_EQ(pePos->pretransformed ? 1u : 0u, ePre);
      CHECK_EQ(pePos->hasW ? 1u : 0u, eW);
      CHECK_EQ(static_cast<unsigned>(shPos->byteSize), eBytes);
      CHECK_EQ(shPos->hasW ? 1u : 0u, eW);
    }
  }

  for (const auto& pc : primCases) {
    unsigned eValid = 99, eCount = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &eValid, &eCount), 2);
    const auto got = dxmt9::d3d9::generated::checkedPrimitiveVertexCount(pc.pt, pc.n);
    CHECK_EQ(got.has_value() ? 1u : 0u, eValid);
    if (got) {
      CHECK_EQ(*got, eCount);
    }
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-31 & R-VERIF-32 Differential: AIR Cache/FP16 Masks & FFP Lighting/Fog
// ============================================================================

void testDepthStencilFormatAndControlFlowDifferential(const std::string& oraclePath,
                                                      std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;

  // R-VERIF-33: DS_TWOSIDED (2 x 5 = 10)
  for (unsigned ts = 0u; ts < 2u; ++ts) {
    for (unsigned cm = 0u; cm <= 4u; ++cm) {
      cmds.push_back("DS_TWOSIDED " + std::to_string(ts) + " " + std::to_string(cm));
    }
  }
  // R-VERIF-33: DS_STENCIL_WRITE (key edge cases including op=0 Keep, cullMode=2 CW, wm=0)
  struct StencilWriteCase {
    unsigned en, wm, f, zf, p, ts, cull, cf, czf, cp;
  };
  const std::vector<StencilWriteCase> swCases{
      {0u, 255u, 3u, 3u, 3u, 1u, 1u, 3u, 3u, 3u},
      {1u, 0u, 3u, 3u, 3u, 1u, 1u, 3u, 3u, 3u},
      {1u, 256u, 3u, 3u, 3u, 1u, 1u, 3u, 3u, 3u},
      {1u, 255u, 1u, 1u, 1u, 0u, 1u, 3u, 3u, 3u},
      {1u, 255u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 3u},
      {1u, 255u, 1u, 1u, 1u, 1u, 2u, 1u, 1u, 3u},  // CW cull ignores CCW_STENCIL*!
      {1u, 255u, 1u, 1u, 1u, 1u, 3u, 1u, 1u, 3u},  // CCW cull ignores CCW_STENCIL*!
      {1u, 255u, 0u, 0u, 0u, 0u, 1u, 0u, 0u, 0u},  // invalid op 0 -> Keep (non-mutating)!
      {1u, 255u, 1u, 1u, 8u, 0u, 2u, 1u, 1u, 1u},
      {1u, 1u, 1u, 2u, 1u, 0u, 3u, 1u, 1u, 1u},
  };
  for (const auto& c : swCases) {
    cmds.push_back("DS_STENCIL_WRITE " + std::to_string(c.en) + " " + std::to_string(c.wm) + " " +
                   std::to_string(c.f) + " " + std::to_string(c.zf) + " " + std::to_string(c.p) +
                   " " + std::to_string(c.ts) + " " + std::to_string(c.cull) + " " +
                   std::to_string(c.cf) + " " + std::to_string(c.czf) + " " + std::to_string(c.cp));
  }
  // R-VERIF-33: DS_STENCIL_PASS
  struct StencilPassCase {
    unsigned en, fn, ts, cull, cfn;
  };
  const std::vector<StencilPassCase> spCases{
      {0u, 1u, 1u, 1u, 1u}, {1u, 8u, 0u, 1u, 1u}, {1u, 8u, 1u, 1u, 8u},
      {1u, 8u, 1u, 1u, 4u}, {1u, 8u, 1u, 2u, 4u}, {1u, 4u, 0u, 1u, 8u},
  };
  for (const auto& c : spCases) {
    cmds.push_back("DS_STENCIL_PASS " + std::to_string(c.en) + " " + std::to_string(c.fn) + " " +
                   std::to_string(c.ts) + " " + std::to_string(c.cull) + " " +
                   std::to_string(c.cfn));
  }

  // R-VERIF-34: FMT_UMA_LAYOUT + FMT_SUBRECT_OFF
  struct UmaCase {
    std::uint32_t fmt, w, h;
  };
  const std::vector<UmaCase> umaCases{
      {21u, 64u, 32u},        {22u, 13u, 7u},       {33u, 16u, 16u},        {23u, 17u, 9u},
      {24u, 16u, 16u},        {28u, 5u, 5u},        {113u, 8u, 4u},         {116u, 4u, 4u},
      {827611204u, 16u, 16u}, {827611204u, 5u, 5u}, {894720068u, 17u, 13u}, {826889281u, 8u, 8u},
      {843666497u, 12u, 12u}, {75u, 64u, 64u},      {21u, 0u, 16u},         {99999u, 16u, 16u},
  };
  for (const auto& c : umaCases) {
    cmds.push_back("FMT_UMA_LAYOUT " + std::to_string(c.fmt) + " " + std::to_string(c.w) + " " +
                   std::to_string(c.h));
  }
  struct SubrectCase {
    std::uint32_t fmt, w, h, left, top;
  };
  const std::vector<SubrectCase> subCases{
      {21u, 64u, 32u, 0u, 0u},          {21u, 64u, 32u, 7u, 5u}, {827611204u, 16u, 16u, 4u, 8u},
      {894720068u, 17u, 13u, 16u, 12u}, {116u, 8u, 8u, 7u, 7u},  {28u, 10u, 10u, 9u, 9u},
  };
  for (const auto& c : subCases) {
    cmds.push_back("FMT_SUBRECT_OFF " + std::to_string(c.fmt) + " " + std::to_string(c.w) + " " +
                   std::to_string(c.h) + " " + std::to_string(c.left) + " " +
                   std::to_string(c.top));
  }

  // R-VERIF-35: FMT_DEPTH_TEX & FMT_AUTOGEN_Q
  const std::vector<std::uint32_t> depthTexFmts{70u, 71u, 73u, 75u, 77u, 79u, 80u, 82u, 83u, 84u};
  for (std::uint32_t f : depthTexFmts) {
    cmds.push_back("FMT_DEPTH_TEX " + std::to_string(f));
  }
  for (unsigned dyn = 0u; dyn < 2u; ++dyn) {
    for (unsigned rt = 1u; rt <= 7u; ++rt) {
      cmds.push_back("FMT_AUTOGEN_Q " + std::to_string(dyn) + " " + std::to_string(rt));
    }
  }

  // R-VERIF-36: SH_LOOP_CLAMP & SH_CMP_FCMP
  const std::vector<std::int32_t> loopCounts{-100, -1, 0, 1, 42, 255, 256, 100000};
  for (std::int32_t rc : loopCounts) {
    cmds.push_back("SH_LOOP_CLAMP " + std::to_string(rc));
  }
  for (unsigned ctrl = 0u; ctrl < 16u; ++ctrl) {
    cmds.push_back("SH_CMP_FCMP " + std::to_string(ctrl));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (unsigned ts = 0u; ts < 2u; ++ts) {
    for (unsigned cm = 0u; cm <= 4u; ++cm) {
      unsigned exp = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
      CHECK_EQ(convert::generated::effectiveTwoSidedStencil(ts != 0u, cm) ? 1u : 0u, exp);
    }
  }
  for (const auto& c : swCases) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(convert::generated::drawWritesStencilState(c.en != 0u, c.wm, c.f, c.zf, c.p,
                                                        c.ts != 0u, c.cull, c.cf, c.czf, c.cp)
                 ? 1u
                 : 0u,
             exp);
    CHECK_EQ(direct_wire::drawWritesStencilState(c.en != 0u, c.wm, c.f, c.zf, c.p, c.ts != 0u, c.cf,
                                                 c.czf, c.cp, c.cull)
                 ? 1u
                 : 0u,
             exp);
  }
  for (const auto& c : spCases) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(
        convert::generated::stencilTestIsAlwaysPass(c.en != 0u, c.fn, c.ts != 0u, c.cull, c.cfn)
            ? 1u
            : 0u,
        exp);
  }
  for (const auto& c : umaCases) {
    unsigned eValid = 99u, ePitch = 0u, eBytes = 0u, eX8 = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &eValid, &ePitch, &eBytes, &eX8),
             4);
    const auto got = dxmt9::d3d9::generated::computeDirectUmaUploadLayout(c.fmt, c.w, c.h);
    CHECK_EQ(got.has_value() ? 1u : 0u, eValid);
    if (got) {
      CHECK_EQ(got->rowPitch, ePitch);
      CHECK_EQ(got->byteSize, eBytes);
      CHECK_EQ(got->needsX8AlphaFill ? 1u : 0u, eX8);
    }
  }
  for (const auto& c : subCases) {
    unsigned eValid = 99u;
    unsigned long long eOff = 0ull, eSz = 0ull;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %llu %llu", &eValid, &eOff, &eSz), 3);
    const auto info = dxmt9::d3d9::generated::lookupD3d9FormatLayout(c.fmt);
    CHECK_EQ(info.has_value() ? 1u : 0u, eValid);
    if (info) {
      const auto pitch =
          static_cast<std::uint32_t>(dxmt9::d3d9::generated::formatRowPitch64(*info, c.w));
      const auto rows = dxmt9::d3d9::generated::formatRowCount64(*info, c.h);
      const auto off = dxmt9::d3d9::generated::computeLockSubrectOffset(
          info->blockWidth, info->blockHeight, info->blockBytes, c.w, c.h, pitch, c.left, c.top);
      CHECK_EQ(off, static_cast<std::uint64_t>(eOff));
      CHECK_EQ(static_cast<std::uint64_t>(pitch) * rows, static_cast<std::uint64_t>(eSz));
    }
  }
  for (std::uint32_t f : depthTexFmts) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(dxmt9::d3d9::generated::isDepthAsTextureAllowed(f) ? 1u : 0u, exp);
  }
  for (unsigned dyn = 0u; dyn < 2u; ++dyn) {
    for (unsigned rt = 1u; rt <= 7u; ++rt) {
      unsigned exp = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
      CHECK_EQ(dxmt9::d3d9::generated::isAutogenQueryAllowed(dyn != 0u, rt) ? 1u : 0u, exp);
    }
  }
  for (std::int32_t rc : loopCounts) {
    unsigned exp = 999999u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(shaders::generated::clampD3d9LoopCount(rc)), exp);
  }
  for (unsigned ctrl = 0u; ctrl < 16u; ++ctrl) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(shaders::generated::d3dCompareControlToLlvmFcmp(ctrl), exp);
  }

  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-37..40 Differential: Skinning/Point, Rect/Blit, PresentParams, Matrix
// ============================================================================

}  // namespace dxmt9::semantics_diff
