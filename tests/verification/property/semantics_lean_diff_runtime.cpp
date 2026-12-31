#include "semantics_lean_diff_common.hpp"
#include "wire/generated/d3d9_chunk_layout_tables.generated.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"
#include "wire/generated/d3d9_stateblock_tables.generated.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"

namespace dxmt9::semantics_diff {

void testAluResourceBlendAndDrawBoundsDifferential(const std::string& oraclePath,
                                                   std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;

  // F-SHADER-1: ALU_ADDR_ROUND & ALU_POW_GUARD
  for (unsigned maj = 0u; maj <= 4u; ++maj) {
    cmds.push_back("ALU_ADDR_ROUND " + std::to_string(maj));
  }
  for (unsigned h = 0u; h < 2u; ++h) {
    for (unsigned nz = 0u; nz < 2u; ++nz) {
      cmds.push_back("ALU_POW_GUARD " + std::to_string(h) + " " + std::to_string(nz));
    }
  }

  // F-CORE-1: RES_MIP_CNT, RES_AUTOGEN, RES_POOL_USAGE, RES_SHARED
  struct MipCase {
    std::uint32_t lv, us, w, h, d;
  };
  const std::vector<MipCase> mipCases{
      {0u, 0u, 64u, 64u, 1u},   {0u, 0x400u, 64u, 64u, 1u}, {1u, 0u, 64u, 64u, 1u},
      {7u, 0u, 64u, 64u, 1u},   {8u, 0u, 64u, 64u, 1u},     {0u, 0u, 0u, 64u, 1u},
      {0u, 0u, 128u, 32u, 16u}, {3u, 0u, 1u, 1u, 1u},
  };
  for (const auto& c : mipCases) {
    cmds.push_back("RES_MIP_CNT " + std::to_string(c.lv) + " " + std::to_string(c.us) + " " +
                   std::to_string(c.w) + " " + std::to_string(c.h) + " " + std::to_string(c.d));
  }
  struct AutoCase {
    std::uint32_t us, pl, lv;
    unsigned iv;
  };
  const std::vector<AutoCase> autoCases{
      {0u, 2u, 4u, 1u},     {0x400u, 0u, 0u, 0u}, {0x400u, 0u, 1u, 0u}, {0x400u, 0u, 2u, 0u},
      {0x400u, 1u, 0u, 0u}, {0x400u, 2u, 0u, 0u}, {0x400u, 3u, 0u, 0u}, {0x400u, 0u, 1u, 1u},
  };
  for (const auto& c : autoCases) {
    cmds.push_back("RES_AUTOGEN " + std::to_string(c.us) + " " + std::to_string(c.pl) + " " +
                   std::to_string(c.lv) + " " + std::to_string(c.iv));
  }
  const std::vector<std::uint32_t> poolUsages{0u, 1u, 2u, 0x200u, 0x201u};
  for (unsigned kind = 0u; kind < 8u; ++kind) {
    for (unsigned ext = 0u; ext < 2u; ++ext) {
      for (unsigned pool = 0u; pool <= 4u; ++pool) {
        for (std::uint32_t us : poolUsages) {
          cmds.push_back("RES_POOL_USAGE " + std::to_string(kind) + " " + std::to_string(ext) +
                         " " + std::to_string(pool) + " " + std::to_string(us));
        }
      }
    }
  }
  struct ShCase {
    unsigned kind, ext, hh, pool, lv;
  };
  const std::vector<ShCase> shCases{
      {0u, 0u, 0u, 0u, 1u}, {0u, 0u, 1u, 0u, 1u}, {0u, 1u, 1u, 0u, 1u}, {0u, 1u, 1u, 2u, 1u},
      {0u, 1u, 1u, 2u, 0u}, {0u, 1u, 1u, 2u, 2u}, {1u, 1u, 1u, 2u, 1u}, {2u, 1u, 1u, 2u, 1u},
      {3u, 1u, 1u, 0u, 1u}, {3u, 1u, 1u, 2u, 1u}, {4u, 0u, 1u, 0u, 1u}, {4u, 1u, 1u, 1u, 1u},
      {5u, 1u, 1u, 2u, 1u}, {5u, 1u, 1u, 3u, 1u}, {6u, 1u, 1u, 0u, 1u}, {7u, 0u, 1u, 0u, 1u},
  };
  for (const auto& c : shCases) {
    cmds.push_back("RES_SHARED " + std::to_string(c.kind) + " " + std::to_string(c.ext) + " " +
                   std::to_string(c.hh) + " " + std::to_string(c.pool) + " " +
                   std::to_string(c.lv));
  }

  // F-BACK-1: BLEND_KEY & MS_MASK_A2C
  struct BlendCase {
    std::uint32_t fmt, bl, sep, ro, ao, sr, dr, sa, da, wm;
  };
  const std::vector<BlendCase> blendCases{
      {0u, 1u, 1u, 2u, 3u, 5u, 6u, 7u, 8u, 0xffffffffu},
      {80u, 0u, 1u, 2u, 3u, 5u, 6u, 7u, 8u, 0xffffffffu},
      {80u, 1u, 0u, 1u, 3u, 12u, 1u, 2u, 1u, 0xfu},
      {80u, 1u, 1u, 1u, 2u, 12u, 1u, 2u, 1u, 0xffffffffu},
      {80u, 1u, 1u, 1u, 2u, 5u, 6u, 13u, 1u, 0x35u},
  };
  for (const auto& c : blendCases) {
    cmds.push_back("BLEND_KEY " + std::to_string(c.fmt) + " " + std::to_string(c.bl) + " " +
                   std::to_string(c.sep) + " " + std::to_string(c.ro) + " " + std::to_string(c.ao) +
                   " " + std::to_string(c.sr) + " " + std::to_string(c.dr) + " " +
                   std::to_string(c.sa) + " " + std::to_string(c.da) + " " + std::to_string(c.wm));
  }
  struct MsA2cCase {
    std::uint32_t sc, rm, ty, ps;
  };
  const std::vector<MsA2cCase> msCases{
      {1u, 0u, 0u, 0u},
      {4u, 0x5u, core::kFourCcAtoc, 0u},
      {4u, 0xfu, core::kFourCcA2M1, 0u},
      {4u, 0x1fu, 0u, core::kFourCcA2M1},
      {8u, 0x7fu, core::kFourCcA2M0, core::kFourCcA2M0},
      {32u, 0xffffffffu, 0u, 0u},
      {32u, 0xfffffffeu, 0u, 0u},
  };
  for (const auto& c : msCases) {
    cmds.push_back("MS_MASK_A2C " + std::to_string(c.sc) + " " + std::to_string(c.rm) + " " +
                   std::to_string(c.ty) + " " + std::to_string(c.ps));
  }

  // F-BACK-2: DRAW_BOUNDS
  struct DrawCase {
    std::uint32_t pr, fi;
    std::uint64_t ib;
    unsigned wd, ix;
    std::int32_t bv;
    std::uint32_t fr;
  };
  const std::vector<DrawCase> drawCases{
      {0u, 0u, 64u, 0u, 1u, 0, 1u},           {2u, 0u, 12u, 0u, 0u, -4, 0x40000008u},
      {2u, 0u, 12u, 0u, 1u, -4, 0x40000008u}, {2u, 0u, 24u, 1u, 1u, 10, 0x40000000u},
      {2u, 1u, 24u, 1u, 1u, 0, 0x80000002u},  {2u, 1u, 28u, 1u, 1u, 0, 1u},
  };
  for (const auto& c : drawCases) {
    cmds.push_back("DRAW_BOUNDS " + std::to_string(c.pr) + " " + std::to_string(c.fi) + " " +
                   std::to_string(c.ib) + " " + std::to_string(c.wd) + " " + std::to_string(c.ix) +
                   " " + std::to_string(c.bv) + " " + std::to_string(c.fr));
  }

  // F-CORE-2: DEV_LIFE (exhaustive 2 * 3 * 2 * 2 * 2 * 3 = 144 tuples)
  struct DevLifeCase {
    unsigned ex, ph, oc, ins, isb, pdc;
  };
  std::vector<DevLifeCase> lifeCases;
  for (unsigned ex = 0u; ex < 2u; ++ex) {
    for (unsigned ph = 0u; ph < 3u; ++ph) {
      for (unsigned oc = 0u; oc < 2u; ++oc) {
        for (unsigned ins = 0u; ins < 2u; ++ins) {
          for (unsigned isb = 0u; isb < 2u; ++isb) {
            for (const unsigned pdc : {0u, 1u, 3u}) {
              lifeCases.push_back({ex, ph, oc, ins, isb, pdc});
              cmds.push_back("DEV_LIFE " + std::to_string(ex) + " " + std::to_string(ph) + " " +
                             std::to_string(oc) + " " + std::to_string(ins) + " " +
                             std::to_string(isb) + " " + std::to_string(pdc));
            }
          }
        }
      }
    }
  }

  // F-QUERY-1: QRY_API (10 types * 3 phases * 5 issue-flag shapes = 150 differential queries)
  struct QryApiCase {
    unsigned qt, ph, ifl, pdn, sz, gfl, gr;
  };
  std::vector<QryApiCase> qryCases;
  for (const unsigned qt : {0u, 4u, 5u, 8u, 9u, 10u, 11u, 12u, 13u, 99u}) {
    for (unsigned ph = 0u; ph < 3u; ++ph) {
      for (const unsigned ifl : {0u, 1u, 2u, 3u, 4u}) {
        const unsigned pdn = (qt + ph + ifl) & 1u;
        const unsigned sz = (ifl == 0u) ? 0u : ((ifl == 1u) ? 2u : 16u);
        const unsigned gfl = (ifl >= 3u) ? 2u : (ifl & 1u);
        const unsigned gr = (ph + ifl) & 1u;
        qryCases.push_back({qt, ph, ifl, pdn, sz, gfl, gr});
        cmds.push_back("QRY_API " + std::to_string(qt) + " " + std::to_string(ph) + " " +
                       std::to_string(ifl) + " " + std::to_string(pdn) + " " + std::to_string(sz) +
                       " " + std::to_string(gfl) + " " + std::to_string(gr));
      }
    }
  }

  // F-CAPS-1: FAC_CAPS (2 adapters * 5 devTypes * 6 format pairs = 60 differential queries)
  struct FacCapsCase {
    unsigned ad, cnt, dt, af, bf, wn, rt, ds, sm;
  };
  std::vector<FacCapsCase> facCases;
  for (const unsigned ad : {0u, 1u}) {
    for (const unsigned dt : {0u, 1u, 2u, 3u, 5u}) {
      for (const auto& pair : std::array<std::pair<unsigned, unsigned>, 6>{
               {{22u, 21u}, {22u, 22u}, {21u, 23u}, {0u, 0u}, {75u, 22u}, {23u, 23u}}}) {
        const unsigned wn = (ad + dt + pair.first) & 1u;
        const unsigned rt = (pair.first == 0u) ? 0x4C4C554Eu : pair.first;
        const unsigned ds = (dt & 1u) ? 75u : 80u;
        const unsigned sm = (dt + pair.second) % 5u;
        facCases.push_back({ad, 1u, dt, pair.first, pair.second, wn, rt, ds, sm});
        cmds.push_back("FAC_CAPS " + std::to_string(ad) + " 1 " + std::to_string(dt) + " " +
                       std::to_string(pair.first) + " " + std::to_string(pair.second) + " " +
                       std::to_string(wn) + " " + std::to_string(rt) + " " + std::to_string(ds) +
                       " " + std::to_string(sm));
      }
    }
  }

  // F-SHADER-2: D3DBC_TEX (6 SampleKinds * 2 projected * 4 TexDims = 48 exhaustive tuples)
  struct D3dbcTexCase {
    std::uint32_t hdr;
    unsigned isVs, sk, prj, dim, isPx, opk, maj, ctl;
  };
  std::vector<D3dbcTexCase> d3dbcTexCases;
  const std::array<std::uint32_t, 6> hdrs{0xFFFE0101u, 0xFFFE0300u, 0xFFFF0200u,
                                          0xFFFF0000u, 0xFFFE0400u, 0x12340200u};
  for (unsigned sk = 0u; sk < 6u; ++sk) {
    for (unsigned prj = 0u; prj < 2u; ++prj) {
      for (unsigned dim = 0u; dim < 4u; ++dim) {
        const std::uint32_t hdr = hdrs[sk];
        const unsigned isVs = (sk + prj) & 1u;
        const unsigned isPx = (dim + prj) & 1u;
        const unsigned opk = (sk + dim) % 3u;
        const unsigned maj = 1u + ((sk + prj) % 3u);
        const unsigned ctl = (dim + prj) % 4u;
        d3dbcTexCases.push_back({hdr, isVs, sk, prj, dim, isPx, opk, maj, ctl});
        cmds.push_back("D3DBC_TEX " + std::to_string(hdr) + " " + std::to_string(isVs) + " " +
                       std::to_string(sk) + " " + std::to_string(prj) + " " + std::to_string(dim) +
                       " " + std::to_string(isPx) + " " + std::to_string(opk) + " " +
                       std::to_string(maj) + " " + std::to_string(ctl));
      }
    }
  }

  // F-BACK-3: TEX_HEAP_PRES (60 differential tuples covering usage lattice, present ADT, heap tiers)
  struct TexHeapPresCase {
    unsigned curU, reqU, appInt;
    int ovInt;
    unsigned dv, lds, hl;
    std::uint64_t fp;
    unsigned pool, usage, live;
    std::uint64_t lSeq, cSeq;
  };
  std::vector<TexHeapPresCase> thpCases;
  const std::array<unsigned, 5> usages{0u, 1u, 4u, 16u, 21u};
  const std::array<std::uint64_t, 4> fps{0u, 4096u, 32768u, 131072u};
  for (unsigned ai = 0u; ai < 3u; ++ai) {
    for (unsigned uIdx = 0u; uIdx < 5u; ++uIdx) {
      for (unsigned fIdx = 0u; fIdx < 4u; ++fIdx) {
        const unsigned curU = usages[uIdx];
        const unsigned reqU = usages[(uIdx + fIdx + 1u) % 5u];
        const int ovInt = static_cast<int>((ai + fIdx) % 4u) - 1;  // -1, 0, 1, 2
        const unsigned dv = (uIdx == 4u) ? 1u : 0u;
        const unsigned lds = (ai + uIdx) & 1u;
        const unsigned hl = (fIdx == 3u && ai == 2u) ? 1u : 0u;
        const unsigned pool = (uIdx + fIdx) % 4u;
        const unsigned heapUsage =
            (uIdx == 3u) ? dxmt9::core::UsageDynamic
                         : ((uIdx == 2u) ? dxmt9::core::UsageRenderTarget
                                         : ((uIdx == 1u) ? dxmt9::core::UsageDepthStencil
                                                         : dxmt9::core::UsageTexture));
        const unsigned live = (fIdx == 0u) ? 1u : 0u;
        const std::uint64_t lSeq = 2u + fIdx;
        const std::uint64_t cSeq = 3u + ai;
        thpCases.push_back(
            {curU, reqU, ai, ovInt, dv, lds, hl, fps[fIdx], pool, heapUsage, live, lSeq, cSeq});
        cmds.push_back("TEX_HEAP_PRES " + std::to_string(curU) + " " + std::to_string(reqU) + " " +
                       std::to_string(ai) + " " + std::to_string(ovInt) + " " + std::to_string(dv) +
                       " " + std::to_string(lds) + " " + std::to_string(hl) + " " +
                       std::to_string(fps[fIdx]) + " " + std::to_string(pool) + " " +
                       std::to_string(heapUsage) + " " + std::to_string(live) + " " +
                       std::to_string(lSeq) + " " + std::to_string(cSeq));
      }
    }
  }

  // F-WSI-1: WSI_LIFE (64 tuples covering all 2^5 adapter caps/headless + protocol/release states)
  struct WsiLifeCase {
    unsigned ux, ow, es, lg, ul, hl, prot;
    std::uint64_t hwnd, sTok, lTok;
    unsigned dc, q, ra, claims;
  };
  std::vector<WsiLifeCase> wsiCases;
  for (unsigned mask = 0u; mask < 64u; ++mask) {
    const unsigned ux = (mask >> 0) & 1u;
    const unsigned ow = (mask >> 1) & 1u;
    const unsigned es = (mask >> 2) & 1u;
    const unsigned lg = (mask >> 3) & 1u;
    const unsigned ul = (mask >> 4) & 1u;
    const unsigned hl = (mask >> 5) & 1u;
    const unsigned prot = mask % 5u;
    const std::uint64_t hwnd = (mask % 5u == 0u) ? 0u : 0x100u;
    const std::uint64_t sTok = ((mask / 2u) % 3u == 0u) ? 0u : 0x200u;
    const std::uint64_t lTok = ((mask / 4u) % 3u == 0u) ? 0u : 0x300u;
    const unsigned dc = (mask >> 1) & 1u;
    const unsigned q = (mask >> 2) & 1u;
    const unsigned ra = (mask >> 3) & 1u;
    const unsigned claims = mask % 4u;
    wsiCases.push_back({ux, ow, es, lg, ul, hl, prot, hwnd, sTok, lTok, dc, q, ra, claims});
    cmds.push_back("WSI_LIFE " + std::to_string(ux) + " " + std::to_string(ow) + " " +
                   std::to_string(es) + " " + std::to_string(lg) + " " + std::to_string(ul) + " " +
                   std::to_string(hl) + " " + std::to_string(prot) + " " + std::to_string(hwnd) +
                   " " + std::to_string(sTok) + " " + std::to_string(lTok) + " " +
                   std::to_string(dc) + " " + std::to_string(q) + " " + std::to_string(ra) + " " +
                   std::to_string(claims));
  }

  // F-CFG-1: CFG_PREC (32 exhaustive tier masks * namespaces/bounds = 32 differential queries)
  struct CfgPrecCase {
    std::string key;
    int pi;
    unsigned fps, lat, sm, mask;
  };
  std::vector<CfgPrecCase> cfgCases;
  const std::array<std::string, 4> cfgKeys{"d3d9.presentinterval", "dxmt9.borderless", "dxmt.hud",
                                           "unknown.key"};
  const std::array<int, 4> cfgPis{-2, -1, 4, 5};
  for (unsigned mask = 0u; mask < 32u; ++mask) {
    const std::string& key = cfgKeys[mask & 3u];
    const int pi = cfgPis[(mask >> 2) & 3u];
    const unsigned fps = (mask & 1u) ? 10000u : 10001u;
    const unsigned lat = (mask & 2u) ? 16u : 17u;
    const unsigned sm = mask % 5u;
    cfgCases.push_back({key, pi, fps, lat, sm, mask});
    const unsigned bh = (mask >> 0) & 1u;
    const unsigned gh = (mask >> 1) & 1u;
    const unsigned ah = (mask >> 2) & 1u;
    const unsigned ih = (mask >> 3) & 1u;
    const unsigned eh = (mask >> 4) & 1u;
    cmds.push_back("CFG_PREC " + key + " " + std::to_string(pi) + " " + std::to_string(fps) + " " +
                   std::to_string(lat) + " " + std::to_string(sm) + " " + std::to_string(bh) +
                   " 10 " + std::to_string(gh) + " 20 " + std::to_string(ah) + " 30 " +
                   std::to_string(ih) + " 40 " + std::to_string(eh) + " 50");
  }

  // F-BACK-4 & F-REC-1.1: PSO_ARCH_CACHE (32 tuples: clean + every single-bit diagnostic override *
  // MSL/AIR + snapshot cache epoch/hash/dirty matrix)
  struct PsoArchCacheCase {
    unsigned fm, air, eEp, cEp, eH, cH, dirty;
  };
  std::vector<PsoArchCacheCase> pacCases;
  for (unsigned i = 0u; i < 16u; ++i) {
    const unsigned fm = (i == 0u) ? 1u : ((i == 1u) ? 0u : (1u | (1u << (i - 1u))));
    for (unsigned air = 0u; air < 2u; ++air) {
      const unsigned eEp = 5u;
      const unsigned cEp = (i & 1u) ? 6u : 5u;
      const unsigned eH = 100u + i;
      const unsigned cH = (i & 2u) ? (101u + i) : eH;
      const unsigned dirty = (i & 4u) ? 1u : 0u;
      pacCases.push_back({fm, air, eEp, cEp, eH, cH, dirty});
      cmds.push_back("PSO_ARCH_CACHE " + std::to_string(fm) + " " + std::to_string(air) + " " +
                     std::to_string(eEp) + " " + std::to_string(cEp) + " " + std::to_string(eH) +
                     " " + std::to_string(cH) + " " + std::to_string(dirty));
    }
  }

  // F-CORE-3: COM_VRAM (12 packed states * 4 actions = 48 differential queries)
  struct ComVramCase {
    std::uint32_t packed;
    unsigned act, pool, imp;
    std::uint32_t mib;
    std::uint64_t used;
  };
  std::vector<ComVramCase> comVramCases;
  const std::array<std::uint32_t, 6> packedVals{0u, 1u, 2u, 0x7FFFFFFFu, 0x80000000u, 0x80000001u};
  const std::array<std::uint32_t, 6> mibVals{0u, 32u, 64u, 2048u, 4095u, 8192u};
  for (std::size_t pi = 0u; pi < packedVals.size(); ++pi) {
    for (unsigned act = 0u; act < 4u; ++act) {
      for (unsigned imp = 0u; imp < 2u; ++imp) {
        const unsigned pool = static_cast<unsigned>((pi + act) % 4u);
        const std::uint32_t mib = mibVals[(pi + act + imp) % mibVals.size()];
        const std::uint64_t used =
            (imp == 0u) ? (static_cast<std::uint64_t>(act) * 33554432ull) : 5000000000ull;
        comVramCases.push_back({packedVals[pi], act, pool, imp, mib, used});
        cmds.push_back("COM_VRAM " + std::to_string(packedVals[pi]) + " " + std::to_string(act) +
                       " " + std::to_string(pool) + " " + std::to_string(imp) + " " +
                       std::to_string(mib) + " " + std::to_string(used));
      }
    }
  }

  // F-BACK-5.1: FLAT_CODEC (32 tuples covering opcodes 0..24, 4B/8B alignment, OP_WRAP, producer
  // identity)
  struct FlatCodecCase {
    unsigned op, pb, rb, cb, cap, fe, le, fs, ls;
  };
  std::vector<FlatCodecCase> flatCodecCases;
  const std::array<unsigned, 8> ops{0u, 1u, 5u, 12u, 22u, 23u, 24u, 0xFFFFu};
  const std::array<unsigned, 4> pbs{0u, 2u, 4u, 8u};
  for (std::size_t oi = 0u; oi < ops.size(); ++oi) {
    for (std::size_t pi = 0u; pi < pbs.size(); ++pi) {
      const unsigned op = ops[oi];
      const unsigned pb = pbs[pi];
      const unsigned rb = (pi & 1u) ? 16u : 32u;
      const unsigned cb = (oi & 1u) ? 96u : 112u;
      const unsigned cap = 128u;
      const unsigned fe = (oi == 0u) ? 0u : 1u;
      const unsigned le = (oi == 0u) ? 0u : ((pi == 1u) ? 0u : 5u);
      const unsigned fs = (oi == 0u) ? 0u : 2u;
      const unsigned ls = (oi == 0u) ? 0u : ((pi == 3u) ? 1u : 6u);
      flatCodecCases.push_back({op, pb, rb, cb, cap, fe, le, fs, ls});
      cmds.push_back("FLAT_CODEC " + std::to_string(op) + " " + std::to_string(pb) + " " +
                     std::to_string(rb) + " " + std::to_string(cb) + " " + std::to_string(cap) +
                     " " + std::to_string(fe) + " " + std::to_string(le) + " " +
                     std::to_string(fs) + " " + std::to_string(ls));
    }
  }

  // F-REC-1.2 & F-BACK-5.2: CROSS_REFINE (36 tuples: 3 UpKinds * 2 admitted * 3 policies * 2
  // passBoundary)
  struct CrossRefineCase {
    unsigned uk, adm, pol, mr, pb, sub, rec, cap;
  };
  std::vector<CrossRefineCase> crCases;
  for (unsigned uk = 0u; uk < 3u; ++uk) {
    for (unsigned adm = 0u; adm < 2u; ++adm) {
      for (unsigned pol = 0u; pol < 3u; ++pol) {
        for (unsigned pb = 0u; pb < 2u; ++pb) {
          const unsigned mr = (uk + pb) & 1u;
          const unsigned sub = uk;
          const unsigned rec = 2u + adm + pb;
          const unsigned cap = (adm == 0u) ? 0u : 2u;
          crCases.push_back({uk, adm, pol, mr, pb, sub, rec, cap});
          cmds.push_back("CROSS_REFINE " + std::to_string(uk) + " " + std::to_string(adm) + " " +
                         std::to_string(pol) + " " + std::to_string(mr) + " " + std::to_string(pb) +
                         " " + std::to_string(sub) + " " + std::to_string(rec) + " " +
                         std::to_string(cap));
        }
      }
    }
  }

  // F-TRACE-1 & F-CORE-4.2: TRACE_HR (16 tuples covering all 12 known HRESULTs + unknown wire
  // codes + causal bracket + retention eviction)
  struct TraceHrCase {
    std::int64_t tsA, tsB, unc;
    unsigned rc, lo;
    std::uint32_t rawHr;
  };
  const std::vector<TraceHrCase> traceHrCases{
      {100, 105, 10, 0u, 0u, static_cast<std::uint32_t>(core::D3D_OK)},
      {100, 100, 0, 1u, 0u, static_cast<std::uint32_t>(core::S_FALSE)},
      {110, 105, 5, 0u, 1u, static_cast<std::uint32_t>(core::S_PRESENT_OCCLUDED)},
      {111, 105, 5, 1u, 1u, static_cast<std::uint32_t>(core::D3DERR_INVALIDCALL)},
      {50, 40, 10, 0u, 0u, static_cast<std::uint32_t>(core::D3DERR_NOTAVAILABLE)},
      {51, 40, 10, 2u, 0u, static_cast<std::uint32_t>(core::D3DERR_DEVICELOST)},
      {0, 0, 0, 0u, 0u, static_cast<std::uint32_t>(core::D3DERR_DEVICENOTRESET)},
      {10, 5, 0, 0u, 1u, static_cast<std::uint32_t>(core::D3DERR_NOTFOUND)},
      {100, 200, 1000, 0u, 0u, 0x8876017Cu},
      {200, 100, 50, 3u, 0u, static_cast<std::uint32_t>(core::E_OUTOFMEMORY)},
      {1000, 1000, 1000, 0u, 0u, static_cast<std::uint32_t>(core::E_NOTIMPL)},
      {1001, 1000, 0, 0u, 1u, 0x80004005u},
      {500, 500, 10, 0u, 0u, 0x0000DEADu},
      {500, 400, 10, 1u, 0u, 0x00000002u},
      {0, 10, 0, 0u, 0u, 0xFFFFFFFFu},
      {20, 10, 10, 0u, 0u, 0x12345678u},
  };
  for (const auto& c : traceHrCases) {
    cmds.push_back("TRACE_HR " + std::to_string(c.tsA) + " " + std::to_string(c.tsB) + " " +
                   std::to_string(c.unc) + " " + std::to_string(c.rc) + " " + std::to_string(c.lo) +
                   " " + std::to_string(c.rawHr));
  }

  // F-TRACE-2.1: TRACE_TRIG differential batch covering all 7 Lean-extracted trigger functions.
  struct TraceTrigCase {
    std::uint32_t hz, mode, fires, maxF, coolMs, matched, prevStr, consec, hasLast;
    std::uint64_t obs, thr, cbNs, nowNs, lastNs, lastOrd, curOrd;
  };
  std::vector<TraceTrigCase> traceTrigCases{
      {0u, 0u, 0u, 2u, 0u, 1u, 0u, 0u, 0u, 100u, 100u, 16'666'667u, 1000u, 0u, 0u, 1u},
      {60u, 1u, 1u, 2u, 200u, 1u, 1u, 2u, 1u, 100u, 100u, 16'666'667u, 200'000'000u, 0u, 5u, 5u},
      {120u, 4u, 1u, 2u, 200u, 1u, 1u, 3u, 1u, 900u, 1000u, 8'333'334u, 100u, 200u, 5u, 6u},
      {120u, 4u, 0u, 1u, 10u, 0u, 0xFFFFFFFFu, 2u, 1u, 0u, 1000u, 8'333'333u, 50u, 0u, 9u, 10u},
      {144u, 2u, 2u, 2u, 0u, 1u, 0xFFFFFFFFu, 1u, 1u, 5u, 4u, 1'000'000'000'000u, 99u, 99u, 10u,
       12u},
      {240u, 3u, 0u, 5u, 10u, 1u, 2u, 3u, 1u, 5u, 5u, 0u, 500u, 500u, 10u, 8u},
  };
  std::mt19937_64 trigRng(0xF7A2E201ULL);
  for (int i = 0; i < 64; ++i) {
    traceTrigCases.push_back(TraceTrigCase{
        .hz = static_cast<std::uint32_t>(trigRng() % 300u),
        .mode = static_cast<std::uint32_t>(trigRng() % 6u),
        .fires = static_cast<std::uint32_t>(trigRng() % 4u),
        .maxF = static_cast<std::uint32_t>(trigRng() % 4u),
        .coolMs = static_cast<std::uint32_t>(trigRng() % 500u),
        .matched = static_cast<std::uint32_t>(trigRng() & 1u),
        .prevStr = static_cast<std::uint32_t>(trigRng() % 6u),
        .consec = static_cast<std::uint32_t>(trigRng() % 5u),
        .hasLast = static_cast<std::uint32_t>(trigRng() & 1u),
        .obs = trigRng() % 50000u,
        .thr = trigRng() % 5000u,
        .cbNs = trigRng() % 100'000'000u,
        .nowNs = trigRng() % 1'000'000'000u,
        .lastNs = trigRng() % 1'000'000'000u,
        .lastOrd = trigRng() % 20u,
        .curOrd = trigRng() % 20u,
    });
  }
  for (const auto& c : traceTrigCases) {
    cmds.push_back("TRACE_TRIG " + std::to_string(c.hz) + " " + std::to_string(c.obs) + " " +
                   std::to_string(c.thr) + " " + std::to_string(c.mode) + " " +
                   std::to_string(c.cbNs) + " " + std::to_string(c.fires) + " " +
                   std::to_string(c.maxF) + " " + std::to_string(c.nowNs) + " " +
                   std::to_string(c.lastNs) + " " + std::to_string(c.coolMs) + " " +
                   std::to_string(c.matched) + " " + std::to_string(c.prevStr) + " " +
                   std::to_string(c.consec) + " " + std::to_string(c.hasLast) + " " +
                   std::to_string(c.lastOrd) + " " + std::to_string(c.curOrd));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (unsigned maj = 0u; maj <= 4u; ++maj) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(shaders::generated::resolveAddressRoundMode(maj)), exp);
  }
  for (unsigned h = 0u; h < 2u; ++h) {
    for (unsigned nz = 0u; nz < 2u; ++nz) {
      unsigned exp = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
      CHECK_EQ(shaders::generated::powExponentNeedsZeroGuard(h != 0u, nz != 0u) ? 1u : 0u, exp);
    }
  }
  for (const auto& c : mipCases) {
    unsigned eFull = 0u, eSeed = 0u, eValid = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &eFull, &eSeed, &eValid), 3);
    const std::uint32_t mn = std::min(c.w, std::min(c.h, c.d));
    const std::uint32_t mx = std::max(c.w, std::max(c.h, c.d));
    CHECK_EQ(dxmt9::d3d9::generated::fullMipLevelCount(mx), eFull);
    CHECK_EQ(dxmt9::d3d9::generated::seedTextureLevelCount(c.lv, c.us, c.w, c.h, c.d), eSeed);
    CHECK_EQ(dxmt9::d3d9::generated::validateTextureLevels(mn, mx, c.lv) ? 1u : 0u, eValid);
  }
  for (const auto& c : autoCases) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(dxmt9::d3d9::generated::validateAutogenTexture(c.us, c.pl, c.lv, c.iv != 0u) ? 1u : 0u,
             exp);
  }
  for (unsigned kind = 0u; kind < 8u; ++kind) {
    for (unsigned ext = 0u; ext < 2u; ++ext) {
      for (unsigned pool = 0u; pool <= 4u; ++pool) {
        for (std::uint32_t us : poolUsages) {
          unsigned exp = 99u;
          CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
          CHECK_EQ(dxmt9::d3d9::generated::validateResourcePoolAndUsage(
                       static_cast<dxmt9::d3d9::generated::ResourceKind>(kind), ext != 0u, pool, us)
                       ? 1u
                       : 0u,
                   exp);
        }
      }
    }
  }
  for (const auto& c : shCases) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::generated::validateSharedHandle(
                 static_cast<dxmt9::d3d9::generated::ResourceKind>(c.kind), c.ext != 0u, c.hh != 0u,
                 c.pool, c.lv)),
             exp);
  }
  for (const auto& c : blendCases) {
    unsigned eFmt = 0u, eBl = 0u, eRo = 0u, eAo = 0u, eSr = 0u, eDr = 0u, eSa = 0u, eDa = 0u,
             eWm = 0u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u %u %u", &eFmt, &eBl, &eRo,
                         &eAo, &eSr, &eDr, &eSa, &eDa, &eWm),
             9);
    const auto g = convert::generated::resolveBlendKey(c.fmt, c.bl != 0u, c.sep != 0u, c.ro, c.ao,
                                                       c.sr, c.dr, c.sa, c.da, c.wm);
    CHECK_EQ(g.pixelFormat, eFmt);
    CHECK_EQ(g.blendingEnabled ? 1u : 0u, eBl);
    CHECK_EQ(g.rgbBlendOperation, eRo);
    CHECK_EQ(g.alphaBlendOperation, eAo);
    CHECK_EQ(g.sourceRGBBlendFactor, eSr);
    CHECK_EQ(g.destinationRGBBlendFactor, eDr);
    CHECK_EQ(g.sourceAlphaBlendFactor, eSa);
    CHECK_EQ(g.destinationAlphaBlendFactor, eDa);
    CHECK_EQ(g.colorWriteMask, eWm);
    // Also verify production pipeline::detail::canonicalizeBlendAttachmentKey idempotence & mask.
    pipeline::BlendAttachmentKey prod{};
    prod.pixelFormat = g.pixelFormat;
    prod.blendingEnabled = g.blendingEnabled;
    prod.rgbBlendOperation = g.rgbBlendOperation;
    prod.alphaBlendOperation = g.alphaBlendOperation;
    prod.sourceRGBBlendFactor = g.sourceRGBBlendFactor;
    prod.destinationRGBBlendFactor = g.destinationRGBBlendFactor;
    prod.sourceAlphaBlendFactor = g.sourceAlphaBlendFactor;
    prod.destinationAlphaBlendFactor = g.destinationAlphaBlendFactor;
    prod.colorWriteMask = c.wm;
    const auto canon = pipeline::detail::canonicalizeBlendAttachmentKey(prod);
    CHECK_EQ(canon.colorWriteMask, eWm);
  }
  for (const auto& c : msCases) {
    unsigned eMs = 99u, eA2c = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &eMs, &eA2c), 2);
    CHECK_EQ(convert::generated::multisampleMaskActive(c.sc, c.rm) ? 1u : 0u, eMs);
    CHECK_EQ(convert::generated::alphaToCoverageEnabled(c.ty, c.ps) ? 1u : 0u, eA2c);
    CHECK_EQ(core::isAlphaToCoverageEnabled(c.ty, c.ps) ? 1u : 0u, eA2c);
  }
  for (const auto& c : drawCases) {
    unsigned eFit = 99u, eInst = 0u, eStg = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &eFit, &eInst, &eStg), 3);
    CHECK_EQ(direct_wire::indexedTrianglesFit(c.pr, c.fi, c.ib, c.wd != 0u) ? 1u : 0u, eFit);
    CHECK_EQ(direct_wire::generated::resolveDrawInstanceCount(c.ix != 0u, c.fr), eInst);
    CHECK_EQ(direct_wire::generated::stageInAllowedForDraw(c.ix != 0u, c.bv, c.fr) ? 1u : 0u, eStg);
  }
  for (const auto& c : lifeCases) {
    unsigned eCoop = 99u, eSt = 99u, eShr = 99u, eNins = 99u, ePblk = 99u, eFnr = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u", &eCoop, &eSt, &eShr, &eNins,
                         &ePblk, &eFnr),
             6);
    const auto phase = static_cast<dxmt9::d3d9::generated::DevicePhase>(c.ph);
    const bool isEx = c.ex != 0u;
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::generated::queryCooperativeLevel(isEx, phase)),
             eCoop);
    CHECK_EQ(
        static_cast<unsigned>(dxmt9::d3d9::generated::queryCheckDeviceState(phase, c.oc != 0u)),
        eSt);
    const auto step =
        dxmt9::d3d9::generated::stepSceneToggle(isEx, phase, c.ins != 0u, c.isb != 0u);
    CHECK_EQ(static_cast<unsigned>(step.outcome), eShr);
    CHECK_EQ(step.inScene ? 1u : 0u, eNins);
    CHECK_EQ(dxmt9::d3d9::generated::resetPoolDefaultBlocked(isEx, c.pdc) ? 1u : 0u, ePblk);
    CHECK_EQ(dxmt9::d3d9::generated::resetFailureEntersNotReset(isEx) ? 1u : 0u, eFnr);
  }
  for (const auto& c : qryCases) {
    unsigned eDsz = 99u, eIout = 99u, eNph = 99u, eGout = 99u, eCpy = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u", &eDsz, &eIout, &eNph, &eGout,
                         &eCpy),
             5);
    const std::uint32_t dsz = dxmt9::d3d9::generated::queryDataSize(c.qt);
    CHECK_EQ(dsz, eDsz);
    const auto phase = static_cast<dxmt9::d3d9::generated::QueryApiPhase>(c.ph);
    const auto step = dxmt9::d3d9::generated::stepQueryApi(c.qt, phase, c.ifl);
    CHECK_EQ(static_cast<unsigned>(step.outcome), eIout);
    CHECK_EQ(static_cast<unsigned>(step.nextPhase), eNph);
    const auto gd = dxmt9::d3d9::generated::classifyQueryGetData(phase, c.pdn != 0u, c.sz, dsz,
                                                                 c.gfl, c.gr != 0u);
    CHECK_EQ(static_cast<unsigned>(gd.outcome), eGout);
    CHECK_EQ(gd.copyBytes, eCpy);
    // F-QUERY-1.4: strict NoEarlyResult when both immediate knobs are off, and
    // non-EVENT / Building / invalid flags never complete immediately.
    CHECK(
        !dxmt9::d3d9::generated::queryAllowsImmediateCompletion(c.qt, phase, c.gfl, false, false));
    if (c.qt != 8u || phase != dxmt9::d3d9::generated::QueryApiPhase::Issued || c.gfl > 1u) {
      CHECK(
          !dxmt9::d3d9::generated::queryAllowsImmediateCompletion(c.qt, phase, c.gfl, true, true));
    }
  }
  // F-CFG-1.3 / F-CORE-5.1..5.3 / F-BACK-7.1: spot-check reflected compat helpers.
  {
    using namespace dxmt9::util::generated;
    CHECK_EQ(static_cast<unsigned>(resolveAppProfilePriority(
                 true, AppProfileId::Wow, AppProfileId::GtaIv, AppProfileId::Csgo,
                 AppProfileId::Halo2, AppProfileId::Postal2, AppProfileId::Fallout3)),
             static_cast<unsigned>(AppProfileId::None));
    CHECK_EQ(static_cast<unsigned>(resolveAppProfilePriority(
                 false, AppProfileId::None, AppProfileId::None, AppProfileId::None,
                 AppProfileId::Csgo, AppProfileId::Wow, AppProfileId::Halo2)),
             static_cast<unsigned>(AppProfileId::Csgo));
    CHECK_EQ(effectiveBufferLockSize(64u, 16u, 8u, false), 8u);
    CHECK_EQ(effectiveBufferLockSize(64u, 16u, 8u, true), 48u);
    CHECK_EQ(effectiveBufferLockSize(64u, 80u, 8u, true), 0u);
    CHECK(usesDrawTimeUpload(true, false, true, false));
    CHECK(!usesDrawTimeUpload(true, true, true, false));
    CHECK(!usesDrawTimeUpload(true, false, false, false));
    CHECK(!usesDrawTimeUpload(true, false, true, true));
    CHECK_EQ(static_cast<unsigned>(classifyDepthAliasBucket(true, true, false, 1u, 1u, true)),
             static_cast<unsigned>(DepthAliasBucket::Depth16));
    CHECK_EQ(static_cast<unsigned>(classifyDepthAliasBucket(true, true, false, 1u, 1u, false)),
             static_cast<unsigned>(DepthAliasBucket::Depth24Or32));
    CHECK_EQ(static_cast<unsigned>(classifyDepthAliasBucket(true, true, false, 4u, 1u, false)),
             static_cast<unsigned>(DepthAliasBucket::None));
    CHECK_EQ(static_cast<unsigned>(classifyDepthAliasBucket(true, true, true, 1u, 1u, false)),
             static_cast<unsigned>(DepthAliasBucket::None));
    CHECK(isValidMaxDisplayResolutions(32u) && !isValidMaxDisplayResolutions(1025u));
    CHECK_EQ(effectiveDisplayModeLimit(60u, 0u), 60u);
    CHECK_EQ(effectiveDisplayModeLimit(60u, 32u), 32u);
    // F-CFG-1.4: DXVK compatibility predicates.
    CHECK(!usesStrictFloatEmulation(FloatEmulationMode::Auto));
    CHECK(usesStrictFloatEmulation(FloatEmulationMode::Strict));
    CHECK(!usesStrictFloatEmulation(FloatEmulationMode::Off));
    CHECK(!viewportCoversAttachment(4u, 4u, 1272u, 712u, 1280u, 720u, false));
    CHECK(viewportCoversAttachment(4u, 4u, 1272u, 712u, 1280u, 720u, true));
    CHECK(resetBlockedWithPolicy(false, 2u, true));
    CHECK(!resetBlockedWithPolicy(false, 2u, false));
    CHECK(!resetBlockedWithPolicy(true, 2u, true));
    CHECK_EQ(effectiveBufferLockFlags(0x2000u | 0x10u, true), 0x2010u);
    CHECK_EQ(effectiveBufferLockFlags(0x2000u | 0x10u, false), 0x10u);
    CHECK_EQ(effectiveModeCapWithCompat(0u, false), 0u);
    CHECK_EQ(effectiveModeCapWithCompat(0u, true), 32u);
    CHECK_EQ(effectiveModeCapWithCompat(16u, true), 16u);
  }
  for (const auto& c : facCases) {
    unsigned eG = 99u, eCdt = 99u, eCds = 99u, eCcv = 99u, eVs20 = 99u, ePs20 = 99u;
    std::uint32_t eVs = 0u, ePs = 0u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %" SCNu32 " %" SCNu32 " %u %u", &eG,
                         &eCdt, &eCds, &eCcv, &eVs, &ePs, &eVs20, &ePs20),
             8);
    CHECK_EQ(static_cast<unsigned>(
                 dxmt9::d3d9::generated::validateFactoryAdapterAndDevType(c.ad, c.cnt, c.dt)),
             eG);
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::generated::checkDeviceTypePair(
                 c.ad, c.cnt, c.dt, c.af, c.bf, c.wn != 0u)),
             eCdt);
    CHECK_EQ(static_cast<unsigned>(
                 dxmt9::d3d9::generated::checkDepthStencilMatch(c.ad, c.cnt, c.dt, c.rt, c.ds)),
             eCds);
    CHECK_EQ(static_cast<unsigned>(
                 dxmt9::d3d9::generated::checkFormatConversion(c.ad, c.cnt, c.dt, c.af, c.bf)),
             eCcv);
    if (eG == 0u) {
      CHECK_EQ(core::dxmt9FormatPair_isDepthStencilCompatible(c.af, c.rt, c.ds) ? 0u : 2u, eCds);
      CHECK_EQ(core::dxmt9FormatPair_canConvert(c.af, c.bf) ? 0u : 2u, eCcv);
    }
    const auto sm = dxmt9::d3d9::generated::resolveShaderModelCaps(c.sm);
    CHECK_EQ(sm.vsVersion, eVs);
    CHECK_EQ(sm.psVersion, ePs);
    CHECK_EQ(sm.supportsVs20 ? 1u : 0u, eVs20);
    CHECK_EQ(sm.supportsPs20 ? 1u : 0u, ePs20);
  }
  for (const auto& c : d3dbcTexCases) {
    unsigned eHdr = 99u, eProj = 99u, eLanes = 99u, eStage = 99u, eCtrl = 99u;
    int eDsx = 0, eDsy = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %d %d", &eHdr, &eProj, &eLanes,
                         &eStage, &eCtrl, &eDsx, &eDsy),
             7);
    CHECK_EQ(dxmt9::d3d9::generated::validateD3dbcVersionHeader(c.hdr, c.isVs != 0u) ? 1u : 0u,
             eHdr);
    CHECK_EQ(shaders::generated::shouldProjectTextureCoord(c.sk == 1u, c.prj != 0u, c.dim == 1u)
                 ? 1u
                 : 0u,
             eProj);
    CHECK_EQ(shaders::generated::sampleCoordLaneCount(c.dim), eLanes);
    CHECK_EQ(shaders::generated::stageAllowsTexOp(c.isPx != 0u, c.opk) ? 1u : 0u, eStage);
    CHECK_EQ(static_cast<unsigned>(shaders::generated::resolveTexControlsOrdinal(c.maj, c.ctl)),
             eCtrl);
    CHECK_EQ(shaders::generated::kDsxScreenPolarity, eDsx);
    CHECK_EQ(shaders::generated::kDsyScreenPolarity, eDsy);
  }
  // F-SHADER-2.1 comment-skipping scan negative control (S.T.A.L.K.E.R. CoP DBUG payload).
  {
    const std::array<std::uint32_t, 7> stream{0xFFFE0300u, (2u << 16) | 0xFFFEu, 0xFFFFFFFFu,
                                              0x0000FFFFu, 0x00000001u,          0x0000FFFFu,
                                              0x00000000u};
    std::size_t endWords = 0u;
    CHECK_EQ(static_cast<unsigned>(
                 dxmt9::d3d9::scanShaderBytecodeForEnd(stream.data(), stream.size(), &endWords)),
             static_cast<unsigned>(dxmt9::d3d9::ShaderBytecodeScanResult::EndFound));
    CHECK_EQ(endWords, 6u);
  }
  for (const auto& c : thpCases) {
    unsigned ePm = 99u, eEff = 99u, eMode = 99u, eTf = 99u, eBf = 99u, eRc = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u", &ePm, &eEff, &eMode, &eTf,
                         &eBf, &eRc),
             6);
    CHECK_EQ(pipeline::generated::promoteTextureUsageMask(c.curU, c.reqU), ePm);
    CHECK_EQ(pipeline::generated::resolveEffectivePresentInterval(c.appInt, c.ovInt, c.dv != 0u),
             eEff);
    const auto mode = pipeline::generated::resolvePresentPacingMode(c.appInt, c.ovInt, c.dv != 0u,
                                                                    c.lds != 0u, c.hl != 0u);
    CHECK_EQ(static_cast<unsigned>(mode.kind), eMode);
    if (c.hl == 0u) {
      const auto pacing =
          resolvePresentPacing(static_cast<core::PresentInterval>(c.appInt), c.ovInt, c.dv != 0u,
                               c.lds != 0u, 0u, util::FrameLimiterMode::Auto, 60.0);
      CHECK_EQ(pacing.displaySyncEnabled ? 1u : 0u, (eMode == 2u) ? 1u : 0u);
    }
    CHECK_EQ(static_cast<unsigned>(
                 pipeline::generated::classifyTextureHeapFamily(c.fp, c.pool, c.usage)),
             eTf);
    CHECK_EQ(
        static_cast<unsigned>(pipeline::generated::classifyBufferHeapFamily(c.fp, c.pool, c.usage)),
        eBf);
    CHECK_EQ(pipeline::generated::heapEligibleForReclaim(c.live, c.lSeq, c.cSeq) ? 1u : 0u, eRc);
  }
  for (const auto& c : wsiCases) {
    unsigned eAd = 99u, eCp = 99u, eAdopt = 99u, eRest = 99u, eRel = 99u;
    unsigned eCv = 99u, eCrem = 99u, eCrh = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u %u", &eAd, &eCp, &eAdopt,
                         &eRest, &eRel, &eCv, &eCrem, &eCrh),
             8);
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::generated::selectWsiAdapter(
                 c.ux != 0u, c.ow != 0u, c.es != 0u, c.lg != 0u, c.hl != 0u)),
             eAd);
    CHECK_EQ(
        dxmt9::d3d9::generated::selectCurrentSurfaceProtocolOrd(c.es != 0u, c.lg != 0u, c.ow != 0u),
        eCp);
    CHECK_EQ(static_cast<unsigned>(
                 dxmt9::wsi::selectSurfaceProtocol(c.es != 0u, c.lg != 0u, c.ow != 0u)),
             eCp);
    dxmt9::wsi::SurfaceBindingState bs{};
    bs.protocol = static_cast<dxmt9::wsi::SurfaceProtocol>(c.prot);
    bs.hwnd = c.hwnd;
    bs.surfaceToken = c.sTok;
    bs.layerToken = c.lTok;
    bs.releaseAttempted = c.ra != 0u;
    CHECK_EQ(dxmt9::d3d9::generated::validWsiAdoptionCandidate(c.prot, c.hwnd, c.sTok, c.lTok,
                                                               c.ra != 0u)
                 ? 1u
                 : 0u,
             eAdopt);
    CHECK_EQ(dxmt9::wsi::validAdoptionCandidate(bs) ? 1u : 0u, eAdopt);
    CHECK_EQ(dxmt9::d3d9::generated::validWsiPresenterRestore(c.prot, c.hwnd, c.lTok) ? 1u : 0u,
             eRest);
    CHECK_EQ(dxmt9::wsi::validPresenterRestoreBinding(bs.protocol, c.hwnd, c.lTok) ? 1u : 0u,
             eRest);
    CHECK_EQ(dxmt9::d3d9::generated::canAttemptWsiWineRelease(c.prot, c.sTok, c.dc != 0u, c.q != 0u,
                                                              c.ra != 0u)
                 ? 1u
                 : 0u,
             eRel);
    CHECK_EQ(dxmt9::wsi::canAttemptWineRelease(bs, c.dc != 0u, c.q != 0u) ? 1u : 0u, eRel);
    const auto cl = dxmt9::wsi::releaseLegacyHostViewClaim(c.claims);
    CHECK_EQ(cl.valid ? 1u : 0u, eCv);
    CHECK_EQ(static_cast<unsigned>(cl.remainingClaims), eCrem);
    CHECK_EQ(cl.releaseHostView ? 1u : 0u, eCrh);
  }
  for (const auto& c : cfgCases) {
    unsigned eNs = 99u, eAcc = 99u, ePi = 99u, eFps = 99u, eLat = 99u, eSm = 99u, eRes = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u", &eNs, &eAcc, &ePi, &eFps,
                         &eLat, &eSm, &eRes),
             7);
    const auto ns = util::generated::classifyConfigKeyNamespace(c.key);
    CHECK_EQ(static_cast<unsigned>(ns), eNs);
    CHECK_EQ(util::generated::isAcceptedConfigNamespace(ns) ? 1u : 0u, eAcc);
    CHECK_EQ(util::generated::isValidPresentInterval(c.pi) ? 1u : 0u, ePi);
    CHECK_EQ(util::generated::isValidMaxFrameRate(c.fps) ? 1u : 0u, eFps);
    CHECK_EQ(util::generated::isValidMaxFrameLatency(c.lat) ? 1u : 0u, eLat);
    CHECK_EQ(util::generated::isValidShaderModel(c.sm) ? 1u : 0u, eSm);
    auto opt = [](bool has, unsigned v) -> std::optional<unsigned> {
      return has ? std::optional<unsigned>(v) : std::nullopt;
    };
    const unsigned resolved = util::generated::resolveFiveTierOption<unsigned>(
        99u, opt((c.mask & 1u) != 0u, 10u), opt((c.mask & 2u) != 0u, 20u),
        opt((c.mask & 4u) != 0u, 30u), opt((c.mask & 8u) != 0u, 40u),
        opt((c.mask & 16u) != 0u, 50u));
    CHECK_EQ(resolved, eRes);
  }
  // F-CFG-1 end-to-end check against parseRuntimeConfig: malformed inline entry preserves lower
  // tier, and dxmt.* key is cleanly rejected without mutating sibling keys.
  {
    std::vector<std::string> warns;
    const auto cfg = util::parseRuntimeConfig(
        "d3d9.presentInterval = 2\ndxmt.hud = false\n",
        "d3d9.presentInterval = 99; d3d9.maxFrameLatency = 4", "game.exe",
        [](std::string_view) { return std::nullopt; }, &warns);
    CHECK_EQ(cfg.presentInterval, 2);
    CHECK_EQ(cfg.maxFrameLatency, 4u);
    CHECK_EQ(cfg.hud, true);
    CHECK_EQ(warns.size() >= 2u, true);
  }
  for (const auto& c : pacCases) {
    unsigned eElig = 99u, eNs = 99u, eSv = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &eElig, &eNs, &eSv), 3);
    const bool elig = pipeline::generated::isProductionArchiveEligible(
        (c.fm & 1u) != 0u, (c.fm & 2u) != 0u, (c.fm & 4u) != 0u, (c.fm & 8u) != 0u,
        (c.fm & 16u) != 0u, (c.fm & 32u) != 0u, (c.fm & 64u) != 0u, (c.fm & 128u) != 0u,
        (c.fm & 256u) != 0u, (c.fm & 512u) != 0u, (c.fm & 1024u) != 0u, (c.fm & 2048u) != 0u,
        (c.fm & 4096u) != 0u);
    CHECK_EQ(elig ? 1u : 0u, eElig);
    CHECK_EQ(pipeline::generated::archiveBackendNamespace(c.air != 0u), eNs);
    CHECK_EQ(pipeline::generated::snapshotCacheEntryValid(c.eEp, c.cEp, c.eH, c.cH, c.dirty != 0u)
                 ? 1u
                 : 0u,
             eSv);
    // Verify makeShaderSourceDebugEnvKey separates MSL vs Direct AIR and every diagnostic override.
    const std::uint64_t defKey = pipeline::makeShaderSourceDebugEnvKey(
        true, false, false, false, false, false, false, false, std::string_view{}, false, false,
        false, false, c.air != 0u);
    const std::uint64_t curKey = pipeline::makeShaderSourceDebugEnvKey(
        (c.fm & 1u) != 0u, (c.fm & 2u) != 0u, (c.fm & 4u) != 0u, (c.fm & 8u) != 0u,
        (c.fm & 16u) != 0u, (c.fm & 32u) != 0u, (c.fm & 64u) != 0u, (c.fm & 128u) != 0u,
        (c.fm & 256u) != 0u ? std::string_view{"diag"} : std::string_view{}, (c.fm & 512u) != 0u,
        (c.fm & 1024u) != 0u, (c.fm & 2048u) != 0u, (c.fm & 4096u) != 0u, c.air != 0u);
    CHECK_EQ((curKey == defKey) ? 1u : 0u, eElig);
  }
  for (const auto& c : comVramCases) {
    std::uint32_t eNext = 0u, eExt = 0u, eAvail = 0u;
    unsigned eAcqP = 99u, eRelP = 99u, eDest = 99u, eVal = 99u, ePd = 99u;
    CHECK_EQ(
        std::sscanf(responses[idx++].c_str(), "%" SCNu32 " %" SCNu32 " %u %u %u %u %u %" SCNu32,
                    &eNext, &eExt, &eAcqP, &eRelP, &eDest, &eVal, &ePd, &eAvail),
        8);
    const auto tr = dxmt9::d3d9::pe::planCachedComTransition(
        c.packed, static_cast<dxmt9::d3d9::pe::CachedComAction>(c.act));
    CHECK_EQ(tr.next, eNext);
    CHECK_EQ(tr.externalRefs, eExt);
    CHECK_EQ(tr.acquireParents ? 1u : 0u, eAcqP);
    CHECK_EQ(tr.releaseParents ? 1u : 0u, eRelP);
    CHECK_EQ(tr.destroy ? 1u : 0u, eDest);
    CHECK_EQ(tr.valid ? 1u : 0u, eVal);
    CHECK_EQ(dxmt9::d3d9::generated::poolDefaultResetContribution(c.pool, c.imp != 0u), ePd);
    CHECK_EQ(util::computeAvailableTextureMem(c.mib, c.used), eAvail);
  }
  for (const auto& c : flatCodecCases) {
    std::uint64_t eFb = 0u;
    unsigned eHdr = 99u, eWrap = 99u, ePi = 99u;
    CHECK_EQ(
        std::sscanf(responses[idx++].c_str(), "%" SCNu64 " %u %u %u", &eFb, &eHdr, &eWrap, &ePi),
        4);
    const std::uint64_t fb = dxmt9::d3d9::generated::flatPacketFrameBytes(c.pb);
    CHECK_EQ(fb, eFb);
    CHECK_EQ(fb % 8u, 0u);
    CHECK_EQ(dxmt9::d3d9::generated::validateFlatRecordHeader(c.op, c.pb, c.rb) ? 1u : 0u, eHdr);
    const auto res = dxmt9::d3d9::generated::tryReserveMonotonicRing(c.cb, c.cb, c.cap, fb);
    CHECK(res.ok);
    CHECK_EQ(res.cursor != c.cb ? 1u : 0u, eWrap);
    D9CCommandChunkProducerIdentity pid{c.fe, c.le, c.fs, c.ls};
    CHECK_EQ(dxmt9::d3d9::commandChunkProducerIdentityImportable(pid) ? 1u : 0u, ePi);
  }
  for (const auto& c : crCases) {
    unsigned eS0 = 99u, eIb = 99u, eSpl = 99u, eRep = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &eS0, &eIb, &eSpl, &eRep), 4);
    CHECK_EQ(dxmt9::d3d9::generated::upPostDrawClearsStream0(static_cast<std::uint8_t>(c.uk),
                                                             c.adm != 0u)
                 ? 1u
                 : 0u,
             eS0);
    CHECK_EQ(dxmt9::d3d9::generated::upPostDrawClearsIndexBuffer(static_cast<std::uint8_t>(c.uk),
                                                                 c.adm != 0u)
                 ? 1u
                 : 0u,
             eIb);
    CHECK_EQ(direct_wire::generated::shouldSplitMidChunkSubCb(
                 static_cast<std::uint8_t>(c.pol), c.mr != 0u, c.pb != 0u, c.sub, c.rec, c.cap)
                 ? 1u
                 : 0u,
             eSpl);
    CHECK_EQ(direct_wire::generated::repeatIndexedAllowedForMidChunkPolicy(
                 static_cast<std::uint8_t>(c.pol))
                 ? 1u
                 : 0u,
             eRep);
  }
  for (const auto& c : traceHrCases) {
    unsigned eCa = 99u, eEv = 99u, eSt = 99u, eOk = 99u;
    std::uint32_t eHr = 0u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %" SCNu32 " %u", &eCa, &eEv, &eSt,
                         &eHr, &eOk),
             5);
    CHECK_EQ(dxmt9::tracing::generated::checkCausalBracket(c.tsA, c.tsB, c.unc) ? 1u : 0u, eCa);
    CHECK_EQ(dxmt9::tracing::generated::canEvictTraceArtifact(c.rc, c.lo != 0u) ? 1u : 0u, eEv);
    const auto st = dxmt9::d3d9::generated::decodeBridgeHresultFailClosed(c.rawHr);
    CHECK_EQ(static_cast<unsigned>(st), eSt);
    const std::uint32_t roundHr = dxmt9::d3d9::generated::wireStatusToHresult(st);
    CHECK_EQ(roundHr, eHr);
    CHECK_EQ(dxmt9::d3d9::generated::wireHresultSucceeded(roundHr) ? 1u : 0u, eOk);
  }
  for (const auto& c : traceTrigCases) {
    std::uint64_t eBudget = 0u;
    unsigned eCmp = 99u, eRatio = 99u, eCan = 99u, eShould = 99u;
    std::uint32_t eNext = 0u, eNextHitch = 0u;
    CHECK_EQ(
        std::sscanf(responses[idx++].c_str(), "%" SCNu64 " %u %u %u %" SCNu32 " %" SCNu32 " %u",
                    &eBudget, &eCmp, &eRatio, &eCan, &eNext, &eNextHitch, &eShould),
        7);
    const std::uint64_t budget = dxmt9::tracing::generated::triggerRefreshBudgetNs(c.hz);
    CHECK_EQ(budget, eBudget);
    CHECK_EQ(dxmt9::tracing::generated::triggerCompareValue(c.obs, c.thr,
                                                            static_cast<std::uint8_t>(c.mode))
                 ? 1u
                 : 0u,
             eCmp);
    CHECK_EQ(dxmt9::tracing::generated::triggerCompareRefreshBudgetRatio(c.cbNs, budget, c.thr)
                 ? 1u
                 : 0u,
             eRatio);
    CHECK_EQ(
        dxmt9::tracing::generated::triggerCanFireNow(c.fires, c.maxF, c.nowNs, c.lastNs, c.coolMs)
            ? 1u
            : 0u,
        eCan);
    const std::uint32_t next =
        dxmt9::tracing::generated::triggerNextStreak(c.matched != 0u, c.prevStr);
    CHECK_EQ(next, eNext);
    CHECK_EQ(dxmt9::tracing::generated::triggerNextHitchStreak(c.hasLast != 0u, c.lastOrd, c.curOrd,
                                                               c.prevStr),
             eNextHitch);
    CHECK_EQ(dxmt9::tracing::generated::triggerShouldFireOnStreak(next, c.consec) ? 1u : 0u,
             eShould);
  }

  CHECK_EQ(idx, responses.size());
}

void testTbdrPassKernelDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  struct Case {
    std::uint32_t rects;
    std::uint32_t scEn;
    std::uint32_t scCov;
    std::uint32_t vpCov;
    std::uint32_t req;
    std::uint32_t back;
    std::uint32_t act;
    std::uint32_t pres;
    std::uint32_t sameDs;
    std::uint32_t reason;
    std::uint32_t hasP;
    std::uint32_t presA;
    std::uint32_t hz;
    std::uint32_t wt;
    std::uint32_t isW;
  };
  std::vector<Case> cases;
  for (std::uint32_t rsn = 0u; rsn <= 8u; ++rsn) {
    for (std::uint32_t mask = 0u; mask < 16u; ++mask) {
      cases.push_back({
          (mask & 1u),
          (mask >> 1u) & 1u,
          (mask >> 2u) & 1u,
          1u,
          static_cast<std::uint32_t>(1u + (rsn % 7u)),
          static_cast<std::uint32_t>((mask & 8u) ? 7u : 5u),
          (mask >> 3u) & 1u,
          1u,
          (rsn % 2u),
          rsn,
          (mask & 2u) ? 1u : 0u,
          (mask & 4u) ? 1u : 0u,
          static_cast<std::uint32_t>(rsn + 2u),
          static_cast<std::uint32_t>((mask & 1u) ? (rsn + 3u) : rsn),
          (mask & 8u) ? 1u : 0u,
      });
    }
  }

  std::vector<std::string> cmds;
  cmds.reserve(cases.size());
  for (const auto& c : cases) {
    char buf[192];
    std::snprintf(buf, sizeof(buf), "TBDR_PASS %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u",
                  c.rects, c.scEn, c.scCov, c.vpCov, c.req, c.back, c.act, c.pres, c.sameDs,
                  c.reason, c.hasP, c.presA, c.hz, c.wt, c.isW);
    cmds.emplace_back(buf);
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  CHECK_EQ(responses.size(), cases.size());

  for (std::size_t i = 0u; i < cases.size(); ++i) {
    const auto& c = cases[i];
    unsigned eCo = 0u, eDm = 0u, eFl = 0u, eWt = 0u, eVis = 0u;
    CHECK_EQ(std::sscanf(responses[i].c_str(), "%u %u %u %u %u", &eCo, &eDm, &eFl, &eWt, &eVis), 5);
    const bool gotCo = dxmt9::direct_wire::generated::canCoalescePendingClear(
        c.rects, c.scEn != 0u, c.scCov != 0u, c.vpCov != 0u, static_cast<std::uint8_t>(c.req),
        static_cast<std::uint8_t>(c.back), c.act != 0u, c.pres != 0u);
    const std::uint8_t gotDm = dxmt9::direct_wire::generated::computePassCloseDiscardAspects(
        c.sameDs != 0u, c.vpCov != 0u, c.scEn != 0u, c.scCov != 0u, c.pres != 0u,
        static_cast<std::uint8_t>(c.req), static_cast<std::uint8_t>(c.back), c.rects);
    const bool gotFl = dxmt9::direct_wire::generated::mustFlushPendingClearBefore(
        static_cast<std::uint8_t>(c.reason), c.hasP != 0u, c.presA != 0u);
    const auto gotBr =
        dxmt9::direct_wire::generated::decideTbdrBarrierSync(c.hz, c.wt, c.isW != 0u);
    CHECK_EQ(gotCo ? 1u : 0u, eCo);
    CHECK_EQ(static_cast<unsigned>(gotDm), eDm);
    CHECK_EQ(gotFl ? 1u : 0u, eFl);
    CHECK_EQ(gotBr.waitNeeded ? 1u : 0u, eWt);
    CHECK_EQ(gotBr.needsDeviceVisibility ? 1u : 0u, eVis);
  }
}

void testSm1FramingAndSwapChainRouteDifferential(const std::string& oraclePath,
                                                 std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;

  // 1. OPT_SAMPLE_EX: exhaustive over stage x major(1..3) x hasAbi x texType(0..3) x cmp x needsW
  struct OptExCase {
    unsigned isPx, major, hasAbi, tt, mayCmp, needsW;
  };
  std::vector<OptExCase> optCases;
  for (unsigned isPx = 0u; isPx < 2u; ++isPx) {
    for (unsigned major = 1u; major <= 3u; ++major) {
      for (unsigned hasAbi = 0u; hasAbi < 2u; ++hasAbi) {
        for (unsigned tt = 0u; tt < 4u; ++tt) {
          for (unsigned cmp = 0u; cmp < 2u; ++cmp) {
            for (unsigned nw = 0u; nw < 2u; ++nw) {
              optCases.push_back({isPx, major, hasAbi, tt, cmp, nw});
              cmds.push_back("OPT_SAMPLE_EX " + std::to_string(isPx) + " " + std::to_string(major) +
                             " " + std::to_string(hasAbi) + " " + std::to_string(tt) + " " +
                             std::to_string(cmp) + " " + std::to_string(nw));
            }
          }
        }
      }
    }
  }

  // 2. SM_EXPP_OUTSAT: exhaustive over stage x major(1..3) x OutputSemantic(0..9)
  struct ExppSatCase {
    unsigned isVs, major, sem;
  };
  std::vector<ExppSatCase> exppCases;
  for (unsigned isVs = 0u; isVs < 2u; ++isVs) {
    for (unsigned major = 1u; major <= 3u; ++major) {
      for (unsigned sem = 0u; sem <= 9u; ++sem) {
        exppCases.push_back({isVs, major, sem});
        cmds.push_back("SM_EXPP_OUTSAT " + std::to_string(isVs) + " " + std::to_string(major) +
                       " " + std::to_string(sem));
      }
    }
  }

  // 3. D3DBC_FRAME: representative opcodes across VS/PS, SM 1.1..3.0, instLen 0..5, opIdx 0..2
  struct FrameCase {
    std::uint32_t op, isVs, major, minor, instLen, opIdx;
  };
  const std::vector<std::uint32_t> probeOps{
      0u,  1u,  4u,  25u, 26u, 27u, 30u, 31u, 34u, 37u, 38u, 47u,     48u,     64u,     65u,
      66u, 67u, 76u, 78u, 81u, 87u, 89u, 93u, 94u, 95u, 96u, 0xfffdu, 0xfffeu, 0xffffu, 0x1234u,
  };
  const std::vector<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>> stages{
      {1u, 1u, 1u}, {0u, 1u, 1u}, {0u, 1u, 4u}, {1u, 2u, 0u}, {0u, 2u, 0u}, {0u, 3u, 0u},
  };
  std::vector<FrameCase> frameCases;
  for (std::uint32_t op : probeOps) {
    for (const auto& [isVs, maj, min] : stages) {
      for (std::uint32_t ilen : {0u, 2u, 3u, 5u}) {
        const std::uint32_t opIdx = (op + maj + ilen) % 3u;
        frameCases.push_back({op, isVs, maj, min, ilen, opIdx});
        cmds.push_back("D3DBC_FRAME " + std::to_string(op) + " " + std::to_string(isVs) + " " +
                       std::to_string(maj) + " " + std::to_string(min) + " " +
                       std::to_string(ilen) + " " + std::to_string(opIdx));
      }
    }
  }

  // 3b. D3DBC_LOWER: F-SHADER-5.1 tight-coupled token/kind/opcode/mask reflection
  struct D3dbcLowerCase {
    std::uint32_t tok, op, isVs, major, minor, rawType, ctrl, rawMask, rk, ri;
  };
  const std::vector<std::uint32_t> probeToks{
      0x80000000u, 0xa0e40001u, 0xa1552005u, 0xb0aa18ffu, 0xd0ff07ffu, 0x10000000u,
  };
  const std::vector<std::uint32_t> probeLowerOps{
      0u,  1u,  4u,  20u, 21u, 22u, 23u, 24u, 46u, 47u, 48u,
      64u, 66u, 67u, 68u, 76u, 81u, 85u, 89u, 93u, 94u, 95u,
  };
  std::vector<D3dbcLowerCase> d3dbcLowerCases;
  for (std::size_t i = 0u; i < probeLowerOps.size(); ++i) {
    const std::uint32_t op = probeLowerOps[i];
    const std::uint32_t tok = probeToks[i % probeToks.size()];
    const std::uint32_t isVs = static_cast<std::uint32_t>(i & 1u);
    const std::uint32_t maj = static_cast<std::uint32_t>(i % 5u);
    const std::uint32_t min = static_cast<std::uint32_t>(i % 2u);
    const std::uint32_t rt = static_cast<std::uint32_t>(i % 21u);
    const std::uint32_t ctrl = static_cast<std::uint32_t>(i % 8u);
    const std::uint32_t rmask = static_cast<std::uint32_t>((i * 3u) & 0xfu);
    const std::uint32_t rk = (i % 3u == 0u) ? 9u : ((i % 3u == 1u) ? 4u : 0u);
    const std::uint32_t ri = static_cast<std::uint32_t>(i % 3u);
    d3dbcLowerCases.push_back({tok, op, isVs, maj, min, rt, ctrl, rmask, rk, ri});
    cmds.push_back("D3DBC_LOWER " + std::to_string(tok) + " " + std::to_string(op) + " " +
                   std::to_string(isVs) + " " + std::to_string(maj) + " " + std::to_string(min) +
                   " " + std::to_string(rt) + " " + std::to_string(ctrl) + " " +
                   std::to_string(rmask) + " " + std::to_string(rk) + " " + std::to_string(ri));
  }

  // 4. SC_PRESENT_ROUTE: exhaustive 16 boolean combinations
  struct ScRouteCase {
    unsigned isPrim, hasRec, hasDirty, hasBb0;
  };
  std::vector<ScRouteCase> scCases;
  for (unsigned m = 0u; m < 16u; ++m) {
    const unsigned pr = (m >> 0u) & 1u;
    const unsigned rec = (m >> 1u) & 1u;
    const unsigned drt = (m >> 2u) & 1u;
    const unsigned bb0 = (m >> 3u) & 1u;
    scCases.push_back({pr, rec, drt, bb0});
    cmds.push_back("SC_PRESENT_ROUTE " + std::to_string(pr) + " " + std::to_string(rec) + " " +
                   std::to_string(drt) + " " + std::to_string(bb0));
  }

  // 5. COM_SUBRES: exhaustive (hasContainer, containerIsTexture, pool) matrix
  struct ComSubresCase {
    unsigned hasCont, isTex, pool;
  };
  std::vector<ComSubresCase> comSubresCases;
  for (unsigned hc = 0u; hc < 2u; ++hc) {
    for (unsigned it = 0u; it < 2u; ++it) {
      for (unsigned pl : {0u, 1u, 2u, 3u}) {
        comSubresCases.push_back({hc, it, pl});
        cmds.push_back("COM_SUBRES " + std::to_string(hc) + " " + std::to_string(it) + " " +
                       std::to_string(pl));
      }
    }
  }

  // 6. FFP_MSTREAM: multi-stream FFP decl classification, slot mapping & StageIn eligibility
  struct FfpMstreamCase {
    unsigned stream, usage, usageIdx, declType, nnMask, voMask, stride, freq;
  };
  std::vector<FfpMstreamCase> ffpMstreamCases;
  const unsigned testStreams[] = {0u, 1u, 2u, 7u, 15u, 16u};
  const std::pair<unsigned, unsigned> testUsages[] = {{0u, 0u},  {9u, 0u}, {3u, 0u}, {10u, 0u},
                                                      {10u, 1u}, {4u, 0u}, {1u, 0u}, {2u, 0u},
                                                      {5u, 0u},  {5u, 7u}, {5u, 8u}, {13u, 0u}};
  const unsigned testTypes[] = {0u, 1u, 2u, 3u, 4u, 5u, 6u};
  for (unsigned st : testStreams) {
    for (const auto& [us, ui] : testUsages) {
      for (unsigned dt : testTypes) {
        const unsigned bit = st < 16u ? (1u << st) : 0u;
        const unsigned nn = (dt & 1u) ? bit : 0x7u;
        const unsigned vo = (dt & 2u) ? bit : 0x7u;
        const unsigned strd = (dt == 6u) ? 6u : ((dt == 0u) ? 0u : 12u);
        const unsigned frq = (st == 1u && dt == 4u)   ? 0x80000000u
                             : (st == 2u && dt == 1u) ? 0x80000002u
                                                      : 1u;
        ffpMstreamCases.push_back({st, us, ui, dt, nn, vo, strd, frq});
        cmds.push_back("FFP_MSTREAM " + std::to_string(st) + " " + std::to_string(us) + " " +
                       std::to_string(ui) + " " + std::to_string(dt) + " " + std::to_string(nn) +
                       " " + std::to_string(vo) + " " + std::to_string(strd) + " " +
                       std::to_string(frq));
      }
    }
  }

  // 7. COM_DUAL: dual public/private COM lifetime & implicit swapchain/reset policy
  struct ComDualCase {
    std::uint32_t pub, priv;
    unsigned act, contIsDev, isPrim, scIdx, impCnt;
  };
  std::vector<ComDualCase> comDualCases;
  const std::uint32_t testDualVals[] = {0u, 1u, 2u, 0xFFFFFFFFu};
  for (std::uint32_t pb : testDualVals) {
    for (std::uint32_t pv : testDualVals) {
      for (unsigned act = 0u; act < 4u; ++act) {
        const unsigned cid = (act & 1u);
        const unsigned ipr = ((act >> 1u) & 1u);
        const unsigned sci = act;
        const unsigned imc = 1u;
        comDualCases.push_back({pb, pv, act, cid, ipr, sci, imc});
        cmds.push_back("COM_DUAL " + std::to_string(pb) + " " + std::to_string(pv) + " " +
                       std::to_string(act) + " " + std::to_string(cid) + " " + std::to_string(ipr) +
                       " " + std::to_string(sci) + " " + std::to_string(imc));
      }
    }
  }

  // 8. SAMPLER_OVR: R-BACK-3.23/3.24 forced anisotropy override + Fetch4 sentinel guard
  struct SamplerOvrCase {
    unsigned minF, magF, rawA, dc, f4, hasOvr, ovrLvl;
    std::uint32_t rawBias;
  };
  std::vector<SamplerOvrCase> samplerOvrCases;
  for (unsigned minF : {0u, 1u, 2u, 3u}) {
    for (unsigned magF : {1u, 2u, 3u}) {
      for (unsigned dc : {0u, 1u}) {
        for (unsigned f4 : {0u, 1u}) {
          const unsigned hasOvr = (minF + magF) & 1u;
          const unsigned ovrLvl = (minF == 2u) ? 16u : ((magF == 3u) ? 0u : 8u);
          const std::uint32_t rb =
              f4 ? (dc ? 0x31544547u : 0x34544547u) : ((minF == 3u) ? 0x3f800000u : 0u);
          samplerOvrCases.push_back({minF, magF, 4u, dc, f4, hasOvr, ovrLvl, rb});
          cmds.push_back("SAMPLER_OVR " + std::to_string(minF) + " " + std::to_string(magF) +
                         " 4 " + std::to_string(dc) + " " + std::to_string(f4) + " " +
                         std::to_string(hasOvr) + " " + std::to_string(ovrLvl) + " " +
                         std::to_string(rb));
        }
      }
    }
  }

  // 9. METALFX_SPATIAL: R-BACK-6.15 factor clamping, scaled dims & fallback eligibility
  struct MetalFxCase {
    unsigned en, hw, sw, sh, milli, maxDim, gm;
  };
  const std::vector<MetalFxCase> metalFxCases{
      {0u, 1u, 1280u, 720u, 2000u, 4096u, 0u}, {1u, 0u, 1280u, 720u, 2000u, 4096u, 0u},
      {1u, 1u, 1280u, 720u, 500u, 4096u, 0u},  {1u, 1u, 1280u, 720u, 1000u, 4096u, 0u},
      {1u, 1u, 1280u, 720u, 1500u, 4096u, 0u}, {1u, 1u, 1280u, 720u, 2000u, 4096u, 0u},
      {1u, 1u, 1280u, 720u, 5000u, 4096u, 0u}, {1u, 1u, 1280u, 720u, 2000u, 4096u, 1u},
      {1u, 1u, 0u, 720u, 2000u, 4096u, 0u},    {1u, 1u, 3840u, 2160u, 2000u, 3840u, 0u},
  };
  for (const auto& c : metalFxCases) {
    cmds.push_back("METALFX_SPATIAL " + std::to_string(c.en) + " " + std::to_string(c.hw) + " " +
                   std::to_string(c.sw) + " " + std::to_string(c.sh) + " " +
                   std::to_string(c.milli) + " " + std::to_string(c.maxDim) + " " +
                   std::to_string(c.gm));
  }

  // 10. PRESENT_HUD_POLICY: Track C (3.9) Present / Async Ring / WSI / macdrv / HUD SSOT
  struct PresentHudCase {
    unsigned hc, io, ed, fnf, efb, rd;
    std::uint64_t dd, fd;
    unsigned oa, sf, gm, ab, ua;
    std::uint64_t sw, sh, dw, dh, sfmt, dfmt, cw, ch, cfmt;
    unsigned hs0, hq;
    std::uint64_t nw, ls, mi, cr, pr, fr;
    unsigned he, eh;
    std::uint64_t hdl, hw, ltok;
  };
  const std::vector<PresentHudCase> presentHudCases{
      {1u,    0u,    1u,   0u,    1u,   5u,  0u,  720u,  1u,    1u,   0u,  1u,
       0u,    1280u, 720u, 1280u, 720u, 80u, 80u, 1280u, 720u,  80u,  1u,  1u,
       2000u, 1000u, 500u, 10u,   3u,   0u,  1u,  1u,    4096u, 100u, 200u},
      {0u,    0u,    1u,   1u,    1u,   0u,  1920u, 720u, 0u,    0u,   0u, 1u,
       0u,    1280u, 720u, 1280u, 720u, 80u, 80u,   640u, 480u,  80u,  1u, 1u,
       1200u, 1000u, 500u, 3u,    10u,  4u,  1u,    0u,   4099u, 100u, 0u},
      {1u,   1u,    1u,   0u,    0u,   2u,   0u,   0u,    0u,   1u,   1u,  1u,
       0u,   1280u, 720u, 1280u, 720u, 115u, 115u, 1280u, 720u, 115u, 0u,  0u,
       100u, 0u,    500u, 50u,   50u,  8u,   0u,   1u,    0u,   0u,   200u},
      {0u,   0u,    0u,   0u,   0u,   3u,  800u, 600u, 0u,      0u,  0u, 1u,
       0u,   800u,  600u, 800u, 600u, 80u, 80u,  800u, 600u,    80u, 1u, 1u,
       900u, 1000u, 100u, 100u, 0u,   1u,  1u,   1u,   0x1008u, 1u,  1u},
      {0u,   0u,   0u,   0u,   0u,  3u,  800u,          600u, 0u,  0u, 0u, 1u,   0u,
       800u, 600u, 800u, 600u, 80u, 80u, 800u,          600u, 80u, 1u, 1u, 900u, 1000u,
       100u, 100u, 0u,   1u,   1u,  1u,  0x00010020ull, 1u,   1u},
      {0u, 0u, 0u,   0u,    0u,   3u,   800u, 600u, 0u,   0u,   0u,
       1u, 0u, 800u, 600u,  800u, 600u, 80u,  80u,  800u, 600u, 80u,
       1u, 1u, 900u, 1000u, 100u, 100u, 0u,   1u,   1u,   1u,   0x600000010000ull,
       1u, 1u},
      {0u, 0u, 0u,   0u,    0u,   3u,   800u, 600u, 0u,   0u,   0u,
       1u, 0u, 800u, 600u,  800u, 600u, 80u,  80u,  800u, 600u, 80u,
       1u, 1u, 900u, 1000u, 100u, 100u, 0u,   1u,   1u,   1u,   0x8000000000000008ull,
       1u, 1u},
      {0u,    0u,    1u,   0u,    1u,   3u,  1280u, 720u,  0u,    0u,   0u,  1u,
       1u,    1280u, 720u, 1280u, 720u, 80u, 80u,   1280u, 720u,  80u,  1u,  1u,
       2000u, 1000u, 500u, 10u,   3u,   4u,  1u,    1u,    4096u, 100u, 200u},
      {0u,    0u,    1u,   0u,    1u,   3u,  1280u, 720u,  0u,    0u,   0u,  1u,
       0u,    1280u, 720u, 1280u, 720u, 80u, 80u,   1280u, 720u,  80u,  1u,  1u,
       2000u, 1000u, 500u, 10u,   3u,   4u,  1u,    1u,    4096u, 100u, 200u},
  };
  for (const auto& c : presentHudCases) {
    cmds.push_back(
        "PRESENT_HUD_POLICY " + std::to_string(c.hc) + " " + std::to_string(c.io) + " " +
        std::to_string(c.ed) + " " + std::to_string(c.fnf) + " " + std::to_string(c.efb) + " " +
        std::to_string(c.rd) + " " + std::to_string(c.dd) + " " + std::to_string(c.fd) + " " +
        std::to_string(c.oa) + " " + std::to_string(c.sf) + " " + std::to_string(c.gm) + " " +
        std::to_string(c.ab) + " " + std::to_string(c.ua) + " " + std::to_string(c.sw) + " " +
        std::to_string(c.sh) + " " + std::to_string(c.dw) + " " + std::to_string(c.dh) + " " +
        std::to_string(c.sfmt) + " " + std::to_string(c.dfmt) + " " + std::to_string(c.cw) + " " +
        std::to_string(c.ch) + " " + std::to_string(c.cfmt) + " " + std::to_string(c.hs0) + " " +
        std::to_string(c.hq) + " " + std::to_string(c.nw) + " " + std::to_string(c.ls) + " " +
        std::to_string(c.mi) + " " + std::to_string(c.cr) + " " + std::to_string(c.pr) + " " +
        std::to_string(c.fr) + " " + std::to_string(c.he) + " " + std::to_string(c.eh) + " " +
        std::to_string(c.hdl) + " " + std::to_string(c.hw) + " " + std::to_string(c.ltok));
  }

  struct PresentCbPacingCase {
    unsigned hasScene;
    unsigned canCoalesce;
    std::uint64_t ord;
    std::uint32_t maxInFlight;
  };
  const std::vector<PresentCbPacingCase> presentCbPacingCases{
      {0u, 0u, 0u, 2u}, {1u, 0u, 1u, 2u}, {1u, 1u, 2u, 2u},
      {0u, 1u, 3u, 2u}, {1u, 0u, 5u, 2u}, {1u, 1u, 10u, 0u},
  };
  for (const auto& c : presentCbPacingCases) {
    cmds.push_back("PRESENT_CB_PACING_POLICY " + std::to_string(c.hasScene) + " " +
                   std::to_string(c.canCoalesce) + " " + std::to_string(c.ord) + " " +
                   std::to_string(c.maxInFlight));
  }

  struct PresentDisplaySyncHudFpsCase {
    unsigned p, a, o, d;
    std::uint64_t frames, elapsedNs;
  };
  std::vector<PresentDisplaySyncHudFpsCase> presentDisplaySyncHudFpsCases;
  const std::pair<std::uint64_t, std::uint64_t> fpsPairs[] = {
      {0u, 0u},
      {18u, 0u},
      {0u, 300'000'000ull},
      {18u, 300'000'000ull},
      {25u, 300'000'000ull},
      {60u, 1'000'000'000ull},
      {18u, 3'600'000'000'000ull},
      {18u, 3'600'000'000'001ull},
      {99'999'999ull, 1'000'000'000ull},
  };
  for (unsigned mask = 0u; mask < 16u; ++mask) {
    const auto& fp = fpsPairs[mask % (sizeof(fpsPairs) / sizeof(fpsPairs[0]))];
    presentDisplaySyncHudFpsCases.push_back(
        {mask & 1u, (mask >> 1u) & 1u, (mask >> 2u) & 1u, (mask >> 3u) & 1u, fp.first, fp.second});
  }
  for (const auto& fp : fpsPairs) {
    presentDisplaySyncHudFpsCases.push_back({0u, 1u, 0u, 1u, fp.first, fp.second});
  }
  for (const auto& c : presentDisplaySyncHudFpsCases) {
    cmds.push_back("PRESENT_DISPLAY_SYNC_HUD_FPS " + std::to_string(c.p) + " " +
                   std::to_string(c.a) + " " + std::to_string(c.o) + " " + std::to_string(c.d) +
                   " " + std::to_string(c.frames) + " " + std::to_string(c.elapsedNs));
  }

  struct AsyncPresentDeadlineCase {
    std::uint64_t nowNs, lastPresentedNs, lastScheduledNs;
    std::uint64_t nomPeriodNs, curPeriodNs, obsDeltaNs;
    std::uint64_t curLeadNs, emaBlitNs;
    unsigned missed;
  };
  const std::vector<AsyncPresentDeadlineCase> asyncPresentDeadlineCases{
      // Unanchored bootstrap (60 Hz)
      {1'000'000'000ull, 0ull, 0ull, 16'666'666ull, 16'666'666ull, 0ull, 0ull, 0ull, 0u},
      // 60 Hz early completion -> sleepNs > 0
      {1'002'000'000ull, 1'000'000'000ull, 1'000'000'000ull, 16'666'666ull, 16'666'666ull,
       16'683'000ull, 3'000'000ull, 800'000ull, 0u},
      // 60 Hz inside deadline window -> sleepNs == 0
      {1'015'000'000ull, 1'000'000'000ull, 1'000'000'000ull, 16'666'666ull, 16'666'666ull,
       16'666'666ull, 3'000'000ull, 800'000ull, 0u},
      // 60 Hz missed deadline -> lead bumped
      {1'020'000'000ull, 1'000'000'000ull, 1'000'000'000ull, 16'666'666ull, 16'666'666ull,
       16'666'666ull, 4'000'000ull, 800'000ull, 1u},
      // 60 Hz 2x skipped-frame outlier -> effectivePeriod unchanged
      {1'035'000'000ull, 1'000'000'000ull, 1'000'000'000ull, 16'666'666ull, 16'666'666ull,
       33'333'332ull, 4'000'000ull, 800'000ull, 0u},
      // 120 Hz ProMotion steady-state
      {2'001'000'000ull, 2'000'000'000ull, 2'000'000'000ull, 8'333'333ull, 8'333'333ull,
       8'340'000ull, 0ull, 500'000ull, 0u},
      // 120 Hz ProMotion missed deadline
      {2'010'000'000ull, 2'000'000'000ull, 2'000'000'000ull, 8'333'333ull, 8'333'333ull,
       8'333'333ull, 5'500'000ull, 1'200'000ull, 1u},
      // 144 Hz high-refresh
      {3'001'000'000ull, 3'000'000'000ull, 3'000'000'000ull, 6'944'444ull, 6'944'444ull,
       6'944'444ull, 0ull, 400'000ull, 0u},
      // Zero nomPeriod safe guard
      {1'000'000ull, 0ull, 0ull, 0ull, 0ull, 0ull, 0ull, 0ull, 0u},
  };
  for (const auto& c : asyncPresentDeadlineCases) {
    cmds.push_back("ASYNC_PRESENT_DEADLINE " + std::to_string(c.nowNs) + " " +
                   std::to_string(c.lastPresentedNs) + " " + std::to_string(c.lastScheduledNs) +
                   " " + std::to_string(c.nomPeriodNs) + " " + std::to_string(c.curPeriodNs) + " " +
                   std::to_string(c.obsDeltaNs) + " " + std::to_string(c.curLeadNs) + " " +
                   std::to_string(c.emaBlitNs) + " " + std::to_string(c.missed));
  }

  struct AsyncPresentDeadlineMissCase {
    unsigned hadAnchor;
    std::uint64_t presentedTimeNs, targetVsyncNs, presentedDeltaNs, periodNs;
  };
  constexpr std::uint64_t kP60 = 16'666'666ull;
  constexpr std::uint64_t kP120 = 8'333'333ull;
  const std::vector<AsyncPresentDeadlineMissCase> asyncPresentDeadlineMissCases{
      // Unanchored bootstrap, zero period, zero target -> 0
      {0u, 1'033'333'332ull, 1'016'666'666ull, kP60 * 2u, kP60},
      {1u, 1'033'333'332ull, 1'016'666'666ull, kP60 * 2u, 0ull},
      {1u, 1'033'333'332ull, 0ull, kP60 * 2u, kP60},
      // Steady 60 Hz & 120 Hz WindowServer composited (pt = tgt + P, delta = P) -> 0
      {1u, 1'016'666'666ull + kP60, 1'016'666'666ull, kP60, kP60},
      {1u, 2'008'333'333ull + kP120, 2'008'333'333ull, kP120, kP120},
      // Steady 60 Hz mild jitter (delta = 20 ms <= 25 ms) -> 0
      {1u, 1'016'666'666ull + kP60, 1'016'666'666ull, 20'000'000ull, kP60},
      // Genuine 60 Hz direct slip (pt = tgt + P, delta = 2P) -> 1
      {1u, 1'016'666'666ull + kP60, 1'016'666'666ull, kP60 * 2u, kP60},
      // Genuine 60 Hz & 120 Hz composited slip (pt = tgt + 2P, delta = 2P) -> 1
      {1u, 1'016'666'666ull + kP60 * 2u, 1'016'666'666ull, kP60 * 2u, kP60},
      {1u, 2'008'333'333ull + kP120 * 2u, 2'008'333'333ull, kP120 * 2u, kP120},
      // CPU-starved direct on-target (pt = tgt, delta = 2P) -> 0
      {1u, 1'016'666'666ull, 1'016'666'666ull, kP60 * 2u, kP60},
  };
  for (const auto& c : asyncPresentDeadlineMissCases) {
    cmds.push_back("ASYNC_PRESENT_DEADLINE_MISS " + std::to_string(c.hadAnchor) + " " +
                   std::to_string(c.presentedTimeNs) + " " + std::to_string(c.targetVsyncNs) + " " +
                   std::to_string(c.presentedDeltaNs) + " " + std::to_string(c.periodNs));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (const auto& c : optCases) {
    unsigned eIs3d = 99u, eCm = 99u, eDm = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &eIs3d, &eCm, &eDm), 3);
    CHECK_EQ(ir::generated::effectiveSampleTexIs3d(c.isPx != 0u, c.major, c.hasAbi != 0u, c.tt)
                 ? 1u
                 : 0u,
             eIs3d);
    CHECK_EQ(static_cast<unsigned>(ir::generated::sampleTexDemandedCoordMaskEx(
                 c.isPx != 0u, c.major, c.hasAbi != 0u, c.tt, c.mayCmp != 0u, c.needsW != 0u)),
             eCm);
    CHECK_EQ(static_cast<unsigned>(ir::generated::sampleTexDemandedDerivMaskEx(
                 c.isPx != 0u, c.major, c.hasAbi != 0u, c.tt)),
             eDm);
  }

  for (const auto& c : exppCases) {
    unsigned eMode = 99u, eSat = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &eMode, &eSat), 2);
    CHECK_EQ(static_cast<unsigned>(shaders::generated::resolveExppLoweringMode(c.major)), eMode);
    CHECK_EQ(shaders::generated::shouldSaturateShaderOutput(c.isVs != 0u, c.major,
                                                            static_cast<std::uint8_t>(c.sem))
                 ? 1u
                 : 0u,
             eSat);
  }

  for (const auto& c : frameCases) {
    unsigned eF = 999u, eL = 999u, eR = 999u, eS = 999u, eHr = 99u, eIr = 99u;
    CHECK_EQ(
        std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u", &eF, &eL, &eR, &eS, &eHr, &eIr),
        6);
    CHECK_EQ(d3d9::generated::d3dbcFixedOperandCount(c.op).value_or(255u), eF);
    CHECK_EQ(d3d9::generated::d3dbcLegacyPixelOperandCount(c.op, c.isVs != 0u, c.major, c.minor)
                 .value_or(255u),
             eL);
    CHECK_EQ(d3d9::generated::d3dbcResolveLogicalOperandCount(c.op, c.isVs != 0u, c.major, c.minor,
                                                              c.instLen)
                 .value_or(255u),
             eR);
    CHECK_EQ(d3d9::generated::d3dbcResolveStreamSkipWords(c.op, c.isVs != 0u, c.major, c.minor,
                                                          c.instLen),
             eS);
    CHECK_EQ(d3d9::generated::d3dbcHasExplicitRelAddrToken(c.major) ? 1u : 0u, eHr);
    CHECK_EQ(d3d9::generated::d3dbcOperandIsRegister(c.op, c.opIdx) ? 1u : 0u, eIr);
  }

  for (const auto& c : d3dbcLowerCases) {
    unsigned eRt = 0, eRi = 0, eS0 = 0, eS1 = 0, eS2 = 0, eS3 = 0, eSm = 0, eDm = 0, eWm = 0;
    unsigned eRel = 0, eBc = 0, eVer = 0, eKind = 0, eWf = 0, eSsawf = 0, eMr = 0, eMd = 0;
    unsigned eTex = 0, eLtex = 0, eDcltt = 0, eCmp = 0, eEff = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(),
                         "%u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u", &eRt,
                         &eRi, &eS0, &eS1, &eS2, &eS3, &eSm, &eDm, &eWm, &eRel, &eBc, &eVer, &eKind,
                         &eWf, &eSsawf, &eMr, &eMd, &eTex, &eLtex, &eDcltt, &eCmp, &eEff),
             22);
    CHECK_EQ(d3d9::generated::d3dbcDecodeRegisterType(c.tok), eRt);
    CHECK_EQ(d3d9::generated::d3dbcDecodeRegisterIndex(c.tok), eRi);
    CHECK_EQ(d3d9::generated::d3dbcDecodeSwizzleLane(c.tok, 0u), eS0);
    CHECK_EQ(d3d9::generated::d3dbcDecodeSwizzleLane(c.tok, 1u), eS1);
    CHECK_EQ(d3d9::generated::d3dbcDecodeSwizzleLane(c.tok, 2u), eS2);
    CHECK_EQ(d3d9::generated::d3dbcDecodeSwizzleLane(c.tok, 3u), eS3);
    CHECK_EQ(d3d9::generated::d3dbcDecodeSourceModifier(c.tok), eSm);
    CHECK_EQ(d3d9::generated::d3dbcDecodeDestModifier(c.tok), eDm);
    CHECK_EQ(d3d9::generated::d3dbcDecodeWriteMask(c.tok), eWm);
    CHECK_EQ(d3d9::generated::d3dbcHasRelAddrBit(c.tok) ? 1u : 0u, eRel);
    CHECK_EQ(shaders::generated::d3dbcIsScalarBroadcastSwizzle(c.tok) ? 1u : 0u, eBc);
    CHECK_EQ(d3d9::generated::d3dbcDecodeVersionSupported(c.isVs != 0u, c.major, c.minor) ? 1u : 0u,
             eVer);
    CHECK_EQ(d3d9::generated::d3dbcDecodeRegisterKindOrd(c.rawType, c.isVs != 0u), eKind);
    CHECK_EQ(d3d9::generated::d3dbcOpcodeWritesFirstOperand(c.op) ? 1u : 0u, eWf);
    CHECK_EQ(shaders::generated::d3dbcSsaOpcodeWritesFirstOperand(c.op) ? 1u : 0u, eSsawf);
    CHECK_EQ(d3d9::generated::d3dbcMatrixConstantRows(c.op), eMr);
    CHECK_EQ(shaders::generated::d3dbcMatrixDotLanes(c.op), eMd);
    CHECK_EQ(d3d9::generated::d3dbcIsTextureSampleOpcode(c.op) ? 1u : 0u, eTex);
    CHECK_EQ(d3d9::generated::d3dbcIsLegacyTextureSampleOpcode(c.op) ? 1u : 0u, eLtex);
    CHECK_EQ(d3d9::generated::d3dbcDecodeDclTextureTypeOrd(c.tok), eDcltt);
    CHECK_EQ(shaders::generated::d3dbcCompareControlToBinOpOrd(c.ctrl), eCmp);
    CHECK_EQ(shaders::generated::d3dbcResolveEffectiveWriteMask(c.rawMask, c.rk, c.ri), eEff);
  }

  for (const auto& c : scCases) {
    unsigned eRt = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &eRt), 1);
    CHECK_EQ(static_cast<unsigned>(d3d9::generated::resolveSwapChainPresentRoute(
                 c.isPrim != 0u, c.hasRec != 0u, c.hasDirty != 0u, c.hasBb0 != 0u)),
             eRt);
  }

  for (const auto& c : comSubresCases) {
    unsigned eKind = 99u, eDel = 99u, eDev = 99u, ePd = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &eKind, &eDel, &eDev, &ePd), 4);
    const unsigned kind =
        d3d9::generated::classifySurfaceComOwnership(c.hasCont != 0u, c.isTex != 0u);
    CHECK_EQ(kind, eKind);
    CHECK_EQ(d3d9::generated::comSubresourceDelegatesRefcount(kind) ? 1u : 0u, eDel);
    CHECK_EQ(d3d9::generated::comSubresourceHoldsDeviceRef(kind) ? 1u : 0u, eDev);
    CHECK_EQ(d3d9::generated::comSubresourceTracksDefaultPool(kind, c.pool) ? 1u : 0u, ePd);
  }

  for (const auto& c : ffpMstreamCases) {
    unsigned eAc = 99u, eSlot = 99u, eCp = 99u, eElig = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &eAc, &eSlot, &eCp, &eElig), 4);
    CHECK_EQ(
        shaders::generated::classifyFfpDeclAttribute(c.stream, c.usage, c.usageIdx, c.declType),
        eAc);
    CHECK_EQ(shaders::generated::ffpStreamBufferSlot(c.stream), eSlot);
    CHECK_EQ(shaders::generated::ffpDeclTypeComponents(c.declType), eCp);
    CHECK_EQ(
        shaders::generated::ffpStageInStreamEligible(c.stream, c.nnMask, c.voMask, c.stride, c.freq)
            ? 1u
            : 0u,
        eElig);
  }

  for (const auto& c : comDualCases) {
    std::uint32_t eNextPub = 0u, eNextPriv = 0u;
    unsigned eAcqP = 99u, eRelP = 99u, eDest = 99u, eVal = 99u;
    unsigned eScPriv = 99u, eImpPd = 99u, eScPd = 99u, eIdxOk = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(),
                         "%" SCNu32 " %" SCNu32 " %u %u %u %u %u %u %u %u", &eNextPub, &eNextPriv,
                         &eAcqP, &eRelP, &eDest, &eVal, &eScPriv, &eImpPd, &eScPd, &eIdxOk),
             10);
    const auto tr = dxmt9::d3d9::pe::planDualComTransition(
        c.pub, c.priv, static_cast<dxmt9::d3d9::pe::DualComAction>(c.act));
    CHECK_EQ(tr.nextPublic, eNextPub);
    CHECK_EQ(tr.nextPrivate, eNextPriv);
    CHECK_EQ(tr.acquireParents ? 1u : 0u, eAcqP);
    CHECK_EQ(tr.releaseParents ? 1u : 0u, eRelP);
    CHECK_EQ(tr.destroy ? 1u : 0u, eDest);
    CHECK_EQ(tr.valid ? 1u : 0u, eVal);
    const unsigned bbKind = d3d9::generated::classifySurfaceComOwnership(true, false);
    CHECK_EQ(d3d9::generated::surfaceHoldsSwapChainPrivateRef(bbKind, c.contIsDev != 0u) ? 1u : 0u,
             eScPriv);
    CHECK_EQ(d3d9::generated::implicitSurfaceTracksResetPoolDefault(bbKind) ? 1u : 0u, eImpPd);
    CHECK_EQ(d3d9::generated::swapChainTracksResetPoolDefault(c.isPrim != 0u) ? 1u : 0u, eScPd);
    CHECK_EQ(d3d9::generated::implicitSwapChainIndexValid(c.scIdx, c.impCnt) ? 1u : 0u, eIdxOk);
  }

  for (const auto& c : samplerOvrCases) {
    unsigned eAniso = 99u, eSent = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &eAniso, &eSent), 2);
    CHECK_EQ(convert::generated::resolveEffectiveAnisotropyWithOverride(
                 c.minF, c.magF, c.rawA, c.dc != 0u, c.f4 != 0u, c.hasOvr != 0u, c.ovrLvl),
             eAniso);
    CHECK_EQ(convert::generated::isFetch4Sentinel(c.rawBias) ? 1u : 0u, eSent);
  }

  for (const auto& c : metalFxCases) {
    unsigned eCm = 0u, eDw = 0u, eDh = 0u, eEl = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &eCm, &eDw, &eDh, &eEl), 4);
    CHECK_EQ(d3d9::generated::clampMetalFxSpatialFactorMilli(c.milli), eCm);
    const std::uint32_t dw = d3d9::generated::computeMetalFxScaledDim(c.sw, c.milli, c.maxDim);
    const std::uint32_t dh = d3d9::generated::computeMetalFxScaledDim(c.sh, c.milli, c.maxDim);
    CHECK_EQ(dw, eDw);
    CHECK_EQ(dh, eDh);
    CHECK_EQ(d3d9::generated::metalFxSpatialEligible(c.en != 0u, c.hw != 0u, c.sw, c.sh, dw, dh,
                                                     c.gm != 0u)
                 ? 1u
                 : 0u,
             eEl);
  }

  for (const auto& c : presentHudCases) {
    unsigned eHdr = 99u, eLfmt = 0u, eFb = 99u, eMd = 0u, eSdr = 0u, eHpi = 0u;
    unsigned eBlit = 99u, eRealloc = 99u, eAsync = 99u, eRef = 99u, eAct = 99u;
    unsigned eObjc = 99u, eBrw = 99u;
    std::uint64_t eTd = 0u, eDel = 0u, eDiv = 0u;
    CHECK_EQ(
        std::sscanf(responses[idx++].c_str(),
                    "%u %u %u %u %" SCNu64 " %u %u %u %u %u %u %" SCNu64 " %" SCNu64 " %u %u %u",
                    &eHdr, &eLfmt, &eFb, &eMd, &eTd, &eSdr, &eHpi, &eBlit, &eRealloc, &eAsync,
                    &eRef, &eDel, &eDiv, &eAct, &eObjc, &eBrw),
        16);
    const bool hdrAct =
        pipeline::generated::resolvePresentHdrActive(c.hc != 0u, c.io != 0u, c.ed != 0u);
    CHECK_EQ(hdrAct ? 1u : 0u, eHdr);
    CHECK_EQ(pipeline::generated::resolvePresentLayerPixelFormat(hdrAct), eLfmt);
    const bool fbOnly =
        pipeline::generated::resolvePresentLayerFramebufferOnly(c.fnf != 0u, c.efb != 0u);
    CHECK_EQ(fbOnly ? 1u : 0u, eFb);
    CHECK_EQ(pipeline::generated::clampPresentMaxDrawableCount(c.rd), eMd);
    CHECK_EQ(pipeline::generated::resolvePresentTargetDim(c.dd, c.fd), eTd);
    CHECK_EQ(pipeline::generated::resolvePresentSdrPipelineIdx(c.oa != 0u, c.gm != 0u), eSdr);
    CHECK_EQ(pipeline::generated::resolvePresentHdrPipelineIdx(c.oa != 0u, c.sf != 0u, c.gm != 0u),
             eHpi);
    CHECK_EQ(pipeline::generated::presentBlitFastPathEligible(
                 c.ab != 0u, c.io != 0u, c.ua != 0u, hdrAct, fbOnly, c.gm != 0u, c.oa != 0u, true,
                 true, c.sw, c.sh, c.dw, c.dh, c.sfmt, c.dfmt)
                 ? 1u
                 : 0u,
             eBlit);
    CHECK_EQ(pipeline::generated::asyncPresentRingNeedsRealloc(
                 static_cast<std::uint32_t>(c.cw), static_cast<std::uint32_t>(c.ch),
                 static_cast<std::uint32_t>(c.cfmt), static_cast<std::uint32_t>(c.sw),
                 static_cast<std::uint32_t>(c.sh), static_cast<std::uint32_t>(c.sfmt), c.hs0 != 0u)
                 ? 1u
                 : 0u,
             eRealloc);
    CHECK_EQ(pipeline::generated::asyncPresentSlotBlitCompatible(true, true, c.hq != 0u, c.sw, c.sh,
                                                                 c.sfmt, c.dw, c.dh, c.dfmt)
                 ? 1u
                 : 0u,
             eAsync);
    CHECK_EQ(pipeline::generated::shouldRefreshHudNs(c.nw, c.ls, c.mi) ? 1u : 0u, eRef);
    CHECK_EQ(pipeline::generated::hudSaturatingDelta(c.cr, c.pr), eDel);
    CHECK_EQ(pipeline::generated::hudAvgDivisor(c.fr), eDiv);
    CHECK_EQ(pipeline::generated::hudShouldActivate(c.he != 0u, c.eh != 0u) ? 1u : 0u, eAct);
    CHECK_EQ(d3d9::generated::isPlausibleObjCHandle(c.hdl) ? 1u : 0u, eObjc);
    CHECK_EQ(d3d9::generated::canBorrowLayerToken(c.hw, c.ltok) ? 1u : 0u, eBrw);
  }

  for (const auto& c : presentCbPacingCases) {
    unsigned eSplit = 99u;
    std::uint64_t eTarget = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %" SCNu64, &eSplit, &eTarget), 2);
    CHECK_EQ(
        pipeline::generated::shouldSplitPresentCommandBuffer(c.hasScene != 0u, c.canCoalesce != 0u)
            ? 1u
            : 0u,
        eSplit);
    CHECK_EQ(pipeline::generated::workerGpuInFlightPresentTarget(c.ord, c.maxInFlight), eTarget);
  }

  for (const auto& c : presentDisplaySyncHudFpsCases) {
    unsigned eLds = 99u;
    std::uint64_t eFps = 0u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %" SCNu64, &eLds, &eFps), 2);
    CHECK_EQ(pipeline::generated::resolvePresentLayerDisplaySync(c.p != 0u, c.a != 0u, c.o != 0u,
                                                                 c.d != 0u)
                 ? 1u
                 : 0u,
             eLds);
    CHECK_EQ(pipeline::generated::hudActualFpsCenti(c.frames, c.elapsedNs), eFps);
  }

  for (const auto& c : asyncPresentDeadlineCases) {
    std::uint64_t eTarget = 0u, eSleep = 0u, eLead = 0u, ePeriod = 0u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64,
                         &eTarget, &eSleep, &eLead, &ePeriod),
             4);
    const std::uint64_t period =
        pipeline::generated::refineAsyncPresentPeriodNs(c.curPeriodNs, c.nomPeriodNs, c.obsDeltaNs);
    const std::uint64_t lead = pipeline::generated::stepAsyncPresentLeadNs(c.curLeadNs, c.emaBlitNs,
                                                                           period, c.missed != 0u);
    const std::uint64_t target = pipeline::generated::computeAsyncPresentTargetVsyncNs(
        c.nowNs, c.lastPresentedNs, c.lastScheduledNs, period);
    const std::uint64_t sleep =
        pipeline::generated::computeAsyncPresentSleepNs(c.nowNs, target, lead, period);
    CHECK_EQ(period, ePeriod);
    CHECK_EQ(lead, eLead);
    CHECK_EQ(target, eTarget);
    CHECK_EQ(sleep, eSleep);
  }

  for (const auto& c : asyncPresentDeadlineMissCases) {
    unsigned eMissed = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &eMissed), 1);
    const bool missed = pipeline::generated::detectAsyncPresentDeadlineMiss(
        c.hadAnchor != 0u, c.presentedTimeNs, c.targetVsyncNs, c.presentedDeltaNs, c.periodNs);
    CHECK_EQ(missed ? 1u : 0u, eMissed);
  }

  CHECK_EQ(idx, responses.size());

  // Wave 2 extracted Lean policy parity checks (zero oracle wire-format drift).
  for (unsigned mask = 0u; mask < 32u; ++mask) {
    const bool isEx = (mask & 1u) != 0u;
    const bool notReset = (mask & 2u) != 0u;
    const bool poisoned = (mask & 4u) != 0u;
    const bool queueTerminal = (mask & 8u) != 0u;
    const bool coreLost = (mask & 16u) != 0u;
    const auto got =
        d3d9::generated::deriveDevicePhase(isEx, notReset, poisoned, queueTerminal, coreLost);
    auto exp = d3d9::generated::DevicePhase::Active;
    if (coreLost) {
      exp = d3d9::generated::DevicePhase::Lost;
    } else if (queueTerminal || poisoned) {
      exp = isEx ? d3d9::generated::DevicePhase::Lost : d3d9::generated::DevicePhase::NotReset;
    } else if (notReset && !isEx) {
      exp = d3d9::generated::DevicePhase::NotReset;
    }
    CHECK_EQ(static_cast<unsigned>(got), static_cast<unsigned>(exp));
  }
  {
    using P = d3d9::generated::PeChunkCommitPhase;
    using E = d3d9::generated::PeChunkCommitEvent;
    const auto s1 = d3d9::generated::stepPeChunkCommit(P::Idle, E::BeginChunk);
    CHECK(s1.valid && s1.next == P::Collecting);
    const auto s2 = d3d9::generated::stepPeChunkCommit(P::Collecting, E::SealAccepted);
    CHECK(s2.valid && s2.next == P::Sealed);
    const auto s3 = d3d9::generated::stepPeChunkCommit(P::Sealed, E::BridgePreFailed);
    CHECK(s3.valid && s3.next == P::Retryable);
    const auto s4 = d3d9::generated::stepPeChunkCommit(P::Retryable, E::ReopenRetry);
    CHECK(s4.valid && s4.next == P::Collecting);
    const auto s5 = d3d9::generated::stepPeChunkCommit(P::Sealed, E::BridgeEffectUnknown);
    CHECK(s5.valid && s5.next == P::Poisoned);
    const auto s6 = d3d9::generated::stepPeChunkCommit(P::Poisoned, E::BeginChunk);
    CHECK(!s6.valid && s6.next == P::Poisoned);
    const auto s7 = d3d9::generated::stepPeChunkCommit(P::Poisoned, E::Discard);
    CHECK(s7.valid && s7.next == P::Idle);
  }
  {
    using pipeline::generated::ArchiveRemediationAction;
    CHECK(!pipeline::generated::shouldEnableSessionCompaction(false, 3u, 4u, 100ull, 4096ull));
    CHECK(pipeline::generated::shouldEnableSessionCompaction(false, 4u, 4u, 100ull, 4096ull));
    CHECK(!pipeline::generated::shouldEnableSessionCompaction(false, 1u, 4u, 4096ull, 4096ull));
    CHECK(pipeline::generated::shouldEnableSessionCompaction(false, 2u, 4u, 4096ull, 4096ull));
    CHECK(pipeline::generated::shouldEnableSessionCompaction(true, 0u, 4u, 0ull, 0ull));
    CHECK(!pipeline::generated::shouldCommitCompactedBase(true, 7ull, 8ull));
    CHECK(pipeline::generated::shouldCommitCompactedBase(true, 8ull, 8ull));
    CHECK_EQ(pipeline::generated::compactionMinCapturedForCommit(8ull, 100ull, 500ull, 0ull, 0ull,
                                                                 50ull),
             250ull);
    CHECK_EQ(
        pipeline::generated::compactionMinCapturedForCommit(8ull, 2ull, 2ull, 0ull, 0ull, 50ull),
        8ull);
    CHECK_EQ(pipeline::generated::compactionMinCapturedForCommit(8ull, 0ull, 0ull, 356000ull,
                                                                 896000ull, 50ull),
             13ull);
    CHECK_EQ(pipeline::generated::compactedBaseMinBytes(0ull, 0ull, 50ull), 0ull);
    CHECK_EQ(pipeline::generated::compactedBaseMinBytes(2460000ull, 0ull, 50ull), 1230000ull);
    CHECK_EQ(pipeline::generated::compactedBaseMinBytes(205808ull, 2097152ull, 50ull), 1048576ull);
    CHECK_EQ(pipeline::generated::compactedBaseMinBytes(100ull, 0ull, 0ull), 0ull);
    CHECK_EQ(pipeline::generated::compactedBaseMinBytes(100ull, 0ull, 100ull), 100ull);
    CHECK(!pipeline::generated::shouldPromoteCompactedBaseBytes(0ull, 0ull, 0ull, 50ull));
    CHECK(pipeline::generated::shouldPromoteCompactedBaseBytes(1ull, 0ull, 0ull, 50ull));
    CHECK(!pipeline::generated::shouldPromoteCompactedBaseBytes(49ull, 100ull, 0ull, 50ull));
    CHECK(pipeline::generated::shouldPromoteCompactedBaseBytes(50ull, 100ull, 0ull, 50ull));
    CHECK(
        !pipeline::generated::shouldPromoteCompactedBaseBytes(205808ull, 2460000ull, 0ull, 50ull));
    CHECK(!pipeline::generated::shouldPromoteCompactedBaseBytes(205808ull, 205808ull, 2097152ull,
                                                                50ull));
    CHECK(pipeline::generated::shouldPromoteCompactedBaseBytes(2100000ull, 205808ull, 2097152ull,
                                                               50ull));
    CHECK(!pipeline::generated::shouldMilestoneSave(true, 500ull, 1ull, 100ull, 0ull, 0ull, 300ull,
                                                    120ull, 50ull));
    CHECK(pipeline::generated::shouldMilestoneSave(false, 500ull, 1ull, 100ull, 0ull, 0ull, 300ull,
                                                   120ull, 50ull));
    CHECK(!pipeline::generated::shouldMilestoneSave(false, 500ull, 1ull, 100ull, 0ull, 2ull, 300ull,
                                                    120ull, 50ull));
    CHECK(pipeline::generated::classifyArchiveRemediation(false, false, false, false, false, 0u) ==
          ArchiveRemediationAction::None);
    CHECK(pipeline::generated::classifyArchiveRemediation(true, true, true, true, false, 0u) ==
          ArchiveRemediationAction::RenameCorrupt);
    CHECK(pipeline::generated::classifyArchiveRemediation(true, false, true, false, false, 0u) ==
          ArchiveRemediationAction::RenameOutdated);
    CHECK(pipeline::generated::classifyArchiveRemediation(true, false, false, false, true, 0u) ==
          ArchiveRemediationAction::WriteAbiStamp);
  }

  // Wave 3 (W3.1 + W3.2): extracted float-RT one-fill mask & unified pass engine kernels.
  {
    CHECK_EQ(shaders::generated::maskFloatRtOneFill16(0xffffffffu, 0x0001u), 0x3u);
    CHECK_EQ(shaders::generated::maskFloatRtOneFill16(0xffffffffu, 0x0009u), 0xc3u);
    CHECK_EQ(shaders::generated::maskFloatRtOneFill16(0xffffffffu, 0x8000u), 0xc0000000u);
    CHECK_EQ(shaders::generated::maskFloatRtOneFill16(0xffffffffu, 0x0000u), 0u);

    CHECK_EQ(direct_wire::generated::tbdrPassColorStripMask(false, true, 0xfu, 0u, 0u, true), 0u);
    CHECK_EQ(direct_wire::generated::tbdrPassColorStripMask(true, true, 0x3u, 0x0u, 0x0u, false),
             0x2u);
    CHECK_EQ(direct_wire::generated::tbdrPassColorStripMask(true, true, 0x3u, 0x2u, 0x0u, false),
             0x1u);
    CHECK_EQ(direct_wire::generated::tbdrPassColorStripMask(true, true, 0x3u, 0x0u, 0x0u, true),
             0x3u);
    CHECK(direct_wire::generated::tbdrCanElideUnwrittenStencil(true, true, false, true, false,
                                                               false));
    CHECK(!direct_wire::generated::tbdrCanElideUnwrittenStencil(true, true, false, true, false,
                                                                true));
    CHECK(direct_wire::generated::tbdrCanElideDeferredUnwrittenStencil(true, true, false));
    CHECK(!direct_wire::generated::tbdrCanElideDeferredUnwrittenStencil(true, true, true));

    CHECK_EQ(direct_wire::generated::tbdrResolveColorLoadActionOrd(true, true, false, false, false),
             2u);
    CHECK_EQ(direct_wire::generated::tbdrResolveColorLoadActionOrd(false, true, true, false, false),
             0u);
    CHECK_EQ(direct_wire::generated::tbdrResolveColorLoadActionOrd(false, false, true, true, false),
             1u);
    CHECK_EQ(direct_wire::generated::tbdrResolveColorStoreActionOrd(true, true, true), 2u);
    CHECK_EQ(direct_wire::generated::tbdrResolveColorStoreActionOrd(false, true, true), 3u);
    CHECK_EQ(direct_wire::generated::tbdrResolveColorStoreActionOrd(false, true, false), 4u);
    CHECK_EQ(direct_wire::generated::tbdrResolveColorStoreActionOrd(false, false, true), 0u);
    CHECK_EQ(direct_wire::generated::tbdrResolveColorStoreActionOrd(false, false, false), 1u);
    CHECK_EQ(direct_wire::generated::tbdrResolveDsLoadActionOrd(true, true, false), 2u);
    CHECK_EQ(direct_wire::generated::tbdrResolveDsLoadActionOrd(false, true, true), 0u);
    CHECK_EQ(direct_wire::generated::tbdrResolveDsLoadActionOrd(false, false, true), 1u);
    CHECK_EQ(direct_wire::generated::tbdrResolveDsStoreActionOrd(true, true), 2u);
    CHECK_EQ(direct_wire::generated::tbdrResolveDsStoreActionOrd(false, true), 0u);
    CHECK_EQ(direct_wire::generated::tbdrResolveDsStoreActionOrd(false, false), 1u);

    CHECK(!direct_wire::generated::tbdrAttachmentNeedsPrivateBacking(0u, 0u, false));
    CHECK(!direct_wire::generated::tbdrAttachmentNeedsPrivateBacking(0u, 3u, false));
    CHECK(direct_wire::generated::tbdrAttachmentNeedsPrivateBacking(1u, 0u, false));
    CHECK(direct_wire::generated::tbdrAttachmentNeedsPrivateBacking(0u, 1u, false));
    CHECK(direct_wire::generated::tbdrAttachmentNeedsPrivateBacking(0u, 2u, false));
    CHECK(direct_wire::generated::tbdrAttachmentNeedsPrivateBacking(0u, 4u, false));
    CHECK(direct_wire::generated::tbdrAttachmentNeedsPrivateBacking(0u, 0u, true));

    CHECK(!direct_wire::generated::tbdrDsWrittenInPass(true, true, false, true, false, false, true,
                                                       false, false, 0u, 0u));
    CHECK(direct_wire::generated::tbdrDsWrittenInPass(true, true, false, true, false, false, true,
                                                      false, false, 1u, 0u));
    CHECK(direct_wire::generated::tbdrDsWrittenInPass(true, false, true, true, false, true, true,
                                                      false, false, 0u, 0u));

    CHECK_EQ(
        direct_wire::generated::tbdrStateChangeDirtyBits(true, false, true, false, true, false),
        1u);
    CHECK_EQ(
        direct_wire::generated::tbdrStateChangeDirtyBits(false, true, false, false, true, false),
        2u);
    CHECK_EQ(
        direct_wire::generated::tbdrStateChangeDirtyBits(false, true, true, false, false, false),
        4u);
    CHECK_EQ(
        direct_wire::generated::tbdrStateChangeDirtyBits(false, true, false, false, false, false),
        6u);
  }
}

void testPeDirectRingLeaseDifferential(const std::string& oraclePath,
                                       std::uint64_t& totalQueries) {
  using d3d9::generated::PeDirectRingLeaseEvent;
  using d3d9::generated::PeDirectRingLeaseEventTag;
  using d3d9::generated::PeDirectRingLeaseState;
  using d3d9::generated::stepPeDirectRingLease;

  struct Case {
    PeDirectRingLeaseState st;
    PeDirectRingLeaseEvent ev;
  };
  std::vector<Case> cases;
  std::vector<std::string> cmds;

  const auto pushCase = [&](const PeDirectRingLeaseState& st, const PeDirectRingLeaseEvent& ev) {
    cases.push_back({st, ev});
    std::ostringstream oss;
    oss << "PE_DIRECT_RING_LEASE " << (st.probed ? 1 : 0) << " " << (st.enabled ? 1 : 0) << " "
        << (st.active ? 1 : 0) << " " << st.priorWritableLocks << " " << st.slabCount << " "
        << st.slabSize << " " << st.activeSlab << " " << st.activeSlabSwitchSeq << " "
        << static_cast<unsigned>(ev.tag) << " " << ev.slabCount << " " << ev.slabSize << " "
        << ev.requestedActiveSlab << " " << ev.minSize << " " << (ev.slabsValid ? 1 : 0) << " "
        << ev.prevSlotSeq << " " << ev.producerSeq << " "
        << (ev.openChunkReferencesBuffer ? 1 : 0) << " "
        << (ev.lastCommitUsedSharedRing ? 1 : 0) << " " << ev.newSlab << " " << ev.switchChunkSeq
        << " " << (ev.stampedOutgoing ? 1 : 0);
    cmds.push_back(oss.str());
  };

  // Exhaustive boundary sweep across all 6 EventTags.
  const std::array<std::uint32_t, 6> kSlabCounts{0u, 1u, 2u, 4u, 32u, 33u};
  const std::array<std::uint32_t, 5> kActiveSlabs{0u, 1u, 3u, 31u, 32u};
  const std::array<std::uint32_t, 7> kArgSlabs{0u, 1u, 2u, 3u, 31u, 32u, 64u};
  for (unsigned tag = 0u; tag < 6u; ++tag) {
    for (unsigned en = 0u; en < 2u; ++en) {
      for (unsigned act = 0u; act < 2u; ++act) {
        for (const std::uint32_t sc : kSlabCounts) {
          for (const std::uint32_t as : kActiveSlabs) {
            const PeDirectRingLeaseState st{
                .probed = (act != 0u),
                .enabled = (en != 0u),
                .active = (act != 0u),
                .priorWritableLocks = (en != 0u ? 1u : 0u),
                .slabCount = sc,
                .slabSize = 64u,
                .activeSlab = as,
                .activeSlabSwitchSeq = 10u,
            };
            const std::uint32_t argSlab = kArgSlabs[(tag + sc + as) % kArgSlabs.size()];
            const PeDirectRingLeaseEvent ev{
                .tag = static_cast<PeDirectRingLeaseEventTag>(tag),
                .slabCount = sc,
                .slabSize = (act != 0u) ? 64u : 63u,
                .requestedActiveSlab = argSlab,
                .minSize = 64u,
                .slabsValid = (en == 0u),
                .prevSlotSeq = 5u,
                .producerSeq = 10u,
                .openChunkReferencesBuffer = ((as & 1u) != 0u),
                .lastCommitUsedSharedRing = ((sc & 1u) == 0u),
                .newSlab = argSlab,
                .switchChunkSeq = 11u + as,
                .stampedOutgoing = ((as & 1u) != 0u),
            };
            pushCase(st, ev);
          }
        }
      }
    }
  }

  // Deterministic pseudo-random multi-step traces.
  std::mt19937_64 rng(0xD1E61EAFULL);
  for (int t = 0; t < 200; ++t) {
    PeDirectRingLeaseState st{
        .probed = (rng() & 1u) != 0u,
        .enabled = (rng() & 1u) != 0u,
        .active = (rng() & 1u) != 0u,
        .priorWritableLocks = static_cast<std::uint32_t>(rng() % 3u),
        .slabCount = kSlabCounts[rng() % kSlabCounts.size()],
        .slabSize = static_cast<std::uint32_t>(rng() % 256u),
        .activeSlab = kActiveSlabs[rng() % kActiveSlabs.size()],
        .activeSlabSwitchSeq = rng() % 40u,
    };
    const PeDirectRingLeaseEvent ev{
        .tag = static_cast<PeDirectRingLeaseEventTag>(rng() % 6u),
        .slabCount = kSlabCounts[rng() % kSlabCounts.size()],
        .slabSize = static_cast<std::uint32_t>(rng() % 256u),
        .requestedActiveSlab = kArgSlabs[rng() % kArgSlabs.size()],
        .minSize = static_cast<std::uint32_t>(rng() % 128u),
        .slabsValid = (rng() & 1u) != 0u,
        .prevSlotSeq = rng() % 40u,
        .producerSeq = rng() % 40u,
        .openChunkReferencesBuffer = (rng() & 1u) != 0u,
        .lastCommitUsedSharedRing = (rng() & 1u) != 0u,
        .newSlab = kArgSlabs[rng() % kArgSlabs.size()],
        .switchChunkSeq = rng() % 40u,
        .stampedOutgoing = (rng() & 1u) != 0u,
    };
    pushCase(st, ev);
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  CHECK_EQ(responses.size(), cases.size());
  for (std::size_t i = 0u; i < cases.size(); ++i) {
    const auto res = stepPeDirectRingLease(cases[i].st, cases[i].ev);
    const auto& n = res.next;
    const auto& e = res.effect;
    std::ostringstream local;
    local << (n.probed ? 1 : 0) << " " << (n.enabled ? 1 : 0) << " " << (n.active ? 1 : 0) << " "
          << n.priorWritableLocks << " " << n.slabCount << " " << n.slabSize << " " << n.activeSlab
          << " " << n.activeSlabSwitchSeq << " " << static_cast<unsigned>(e.tag) << " "
          << e.slabIndex << " " << e.stampSeq;
    CHECK_EQ(responses[i], local.str());
  }
}

void testTbdrClearTypedDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  using direct_wire::generated::canEmitInPassClearGuard;
  using direct_wire::generated::ClearLoweringInput;
  using direct_wire::generated::decideClearLoweringAction;
  using direct_wire::generated::InPassClearGuardInput;

  struct Case {
    InPassClearGuardInput gIn;
    ClearLoweringInput dIn;
  };
  std::vector<Case> cases;
  std::vector<std::string> cmds;

  const auto pushCase = [&](const InPassClearGuardInput& g, const ClearLoweringInput& d) {
    cases.push_back({g, d});
    std::ostringstream oss;
    oss << "TBDR_CLEAR_TYPED " << (g.tbdr ? 1 : 0) << " " << (g.passOpen ? 1 : 0) << " "
        << (g.fusedSubpassActive ? 1 : 0) << " " << (g.hasActiveOcclusion ? 1 : 0) << " "
        << (g.validAspectMask ? 1 : 0) << " " << (g.colorOk ? 1 : 0) << " " << (g.depthOk ? 1 : 0)
        << " " << (g.stencilOk ? 1 : 0) << " " << (g.noReadOnlyDsConflict ? 1 : 0) << " "
        << (g.noMixedSrgbConflict ? 1 : 0) << " " << (d.fullCover ? 1 : 0) << " "
        << (d.preservesUncleared ? 1 : 0) << " " << static_cast<unsigned>(d.requestedAspects) << " "
        << static_cast<unsigned>(d.backingPresentAspects) << " "
        << static_cast<unsigned>(d.openLiveAspects) << " " << (d.canInPassDraw ? 1 : 0);
    cmds.push_back(oss.str());
  };

  // Exhaustive 2^10 = 1024 combinations of InPassClearGuardInput.
  for (std::uint32_t mask = 0u; mask < 1024u; ++mask) {
    const InPassClearGuardInput g{
        .tbdr = (mask & (1u << 0)) != 0u,
        .passOpen = (mask & (1u << 1)) != 0u,
        .fusedSubpassActive = (mask & (1u << 2)) != 0u,
        .hasActiveOcclusion = (mask & (1u << 3)) != 0u,
        .validAspectMask = (mask & (1u << 4)) != 0u,
        .colorOk = (mask & (1u << 5)) != 0u,
        .depthOk = (mask & (1u << 6)) != 0u,
        .stencilOk = (mask & (1u << 7)) != 0u,
        .noReadOnlyDsConflict = (mask & (1u << 8)) != 0u,
        .noMixedSrgbConflict = (mask & (1u << 9)) != 0u,
    };
    const ClearLoweringInput d{
        .tbdr = g.tbdr,
        .passOpen = g.passOpen,
        .fullCover = g.colorOk,
        .preservesUncleared = g.depthOk,
        .requestedAspects = static_cast<std::uint8_t>((mask >> 5) & 7u),
        .backingPresentAspects = static_cast<std::uint8_t>((mask >> 2) & 7u),
        .openLiveAspects = static_cast<std::uint8_t>((mask >> 7) & 7u),
        .canInPassDraw = g.stencilOk,
    };
    pushCase(g, d);
  }

  // Dense boundary sweep over ClearLoweringInput aspect combinations (8^3 * 2^5 = 16384 -> sample
  // all full/preserves/canInPassDraw/open/tbdr with 0..7 requested, backing, openLive subset).
  for (unsigned tbdr = 0u; tbdr < 2u; ++tbdr) {
    for (unsigned passOpen = 0u; passOpen < 2u; ++passOpen) {
      for (unsigned canInPass = 0u; canInPass < 2u; ++canInPass) {
        for (unsigned req = 0u; req <= 7u; ++req) {
          for (unsigned back = 0u; back <= 7u; ++back) {
            const unsigned live = (req ^ back) & 7u;
            const bool fullCover = ((req + back) & 1u) != 0u;
            const bool preserves = ((req + live) & 1u) != 0u;
            const InPassClearGuardInput g{
                .tbdr = tbdr != 0u,
                .passOpen = passOpen != 0u,
                .fusedSubpassActive = false,
                .hasActiveOcclusion = false,
                .validAspectMask = (req != 0u),
                .colorOk = true,
                .depthOk = true,
                .stencilOk = true,
                .noReadOnlyDsConflict = true,
                .noMixedSrgbConflict = true,
            };
            const ClearLoweringInput d{
                .tbdr = tbdr != 0u,
                .passOpen = passOpen != 0u,
                .fullCover = fullCover,
                .preservesUncleared = preserves,
                .requestedAspects = static_cast<std::uint8_t>(req),
                .backingPresentAspects = static_cast<std::uint8_t>(back),
                .openLiveAspects = static_cast<std::uint8_t>(live),
                .canInPassDraw = canInPass != 0u,
            };
            pushCase(g, d);
          }
        }
      }
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  CHECK_EQ(responses.size(), cases.size());
  for (std::size_t i = 0u; i < cases.size(); ++i) {
    const bool g = canEmitInPassClearGuard(cases[i].gIn);
    const auto a = decideClearLoweringAction(cases[i].dIn);
    std::ostringstream local;
    local << (g ? 1 : 0) << " " << static_cast<unsigned>(a);
    CHECK_EQ(responses[i], local.str());
  }
}

}  // namespace dxmt9::semantics_diff
