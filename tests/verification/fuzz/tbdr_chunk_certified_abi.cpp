// SPDX-License-Identifier: LGPL-2.1-or-later
#include "tbdr_chunk_certified_abi.h"

#include "dxmt9/core.hpp"
#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "metal/tbdr/dxmt9_pass_store_elision.hpp"
#include "metal/tbdr/dxmt9_tbdr_barrier_tracker.hpp"
#include "metal/tbdr/dxmt9_tbdr_lowering_trace.hpp"
#include "metal/tbdr/dxmt9_tbdr_ps_coord_proof.hpp"
#include "metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp"
#include "metal/tbdr/dxmt9_tbdr_validator_client.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "wire/device_c_chunk_schema.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

using namespace dxmt9;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::direct_wire;

struct Rng {
  std::uint64_t state;
  explicit Rng(std::uint64_t seed) noexcept : state(seed ? seed : 0x9e3779b97f4a7c15ull) {}
  std::uint64_t next() noexcept {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  }
  std::uint32_t nextU32(std::uint32_t bound) noexcept {
    return bound ? static_cast<std::uint32_t>(next() % bound) : 0u;
  }
};

std::mutex gValidatorMutex;
TbdrValidatorClient gValidator;

TbdrValidatorClient* ensureValidator() {
  std::lock_guard<std::mutex> lock(gValidatorMutex);
  if (gValidator.isRunning()) return &gValidator;
  std::vector<std::string> candidates;
  if (const char* env = std::getenv("DXMT9_TBDR_VALIDATOR_BIN")) {
    if (*env != '\0') candidates.emplace_back(env);
  }
  candidates.emplace_back("formal/lean/.lake/build/bin/dxmt9-tbdr-validator");
  candidates.emplace_back("../formal/lean/.lake/build/bin/dxmt9-tbdr-validator");
  candidates.emplace_back("../../formal/lean/.lake/build/bin/dxmt9-tbdr-validator");
  candidates.emplace_back("../../../formal/lean/.lake/build/bin/dxmt9-tbdr-validator");
  for (const auto& path : candidates) {
    if (::access(path.c_str(), X_OK) == 0) {
      std::string err;
      if (gValidator.start(path, &err)) {
        return &gValidator;
      }
    }
  }
  return nullptr;
}

template <class T>
std::vector<std::byte> toBytes(const T& v) {
  std::vector<std::byte> out(sizeof(T));
  std::memcpy(out.data(), &v, sizeof(T));
  return out;
}

struct Sec {
  unsigned kind;
  unsigned width;
  unsigned count;
  std::vector<std::byte> data;
};

template <class T>
Sec makeSec(unsigned kind, T val) {
  return {kind, sizeof(T), 1u, toBytes(val)};
}

std::vector<std::byte> makeDrawPayload(std::vector<Sec> secs) {
  std::sort(secs.begin(), secs.end(), [](const Sec& a, const Sec& b) { return a.kind < b.kind; });
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = 4u;
  h.primitiveCount = 1u;
  h.sectionCount = static_cast<std::uint32_t>(secs.size());
  h.sectionTableOffset = sizeof(h);
  h.sectionPayloadOffset =
      sizeof(h) + static_cast<std::uint32_t>(secs.size()) * sizeof(D9CCommandChunkWireSectionDesc);
  auto out = toBytes(h);
  out.resize(h.sectionPayloadOffset);
  for (std::size_t i = 0u; i < secs.size(); ++i) {
    while (out.size() % 4u != 0u)
      out.push_back(std::byte{});
    D9CCommandChunkWireSectionDesc d{static_cast<std::uint16_t>(secs[i].kind),
                                     static_cast<std::uint16_t>(secs[i].width), secs[i].count,
                                     static_cast<std::uint32_t>(out.size()),
                                     static_cast<std::uint32_t>(secs[i].data.size())};
    std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
    out.insert(out.end(), secs[i].data.begin(), secs[i].data.end());
  }
  return out;
}

// Handles: 0=RT0(h=2,ow=10), 1=RT0_tex(h=3,ow=10), 2=RT1(h=4,ow=20),
// 3=RT1_tex(h=5,ow=20), 4=DS0(h=6,ow=30), 5=DS0_tex(h=7,ow=30), 6=RT2(h=8,ow=40)
std::uint64_t mockOwning(core::Handle h) noexcept {
  switch (h.value) {
    case 2u:
    case 3u:
      return 10u;
    case 4u:
    case 5u:
      return 20u;
    case 6u:
    case 7u:
      return 30u;
    case 8u:
      return 40u;
    default:
      return 0u;
  }
}

struct FuzzChunk {
  std::vector<D9CCommandChunkWireRecordHeader> recs;
  std::vector<DirectWireHandleRef> handles;
  std::vector<std::byte> payload;
  std::vector<std::byte> slab;
  bool hasPresent = false;
  bool hasReadback = false;

  FuzzChunk() {
    for (std::uint64_t hv : {2u, 3u, 4u, 5u, 6u, 7u, 8u}) {
      DirectWireHandleRef ref{};
      ref.handle = core::Handle{hv};
      handles.push_back(ref);
    }
  }

  void addRec(std::uint32_t opcode, const std::vector<std::byte>& pay) {
    const std::size_t align = (opcode == D9C_COMMAND_RECORD_PRESENT) ? 8u : 4u;
    while (payload.size() % align != 0u)
      payload.push_back(std::byte{});
    D9CCommandChunkWireRecordHeader r{};
    r.type = opcode;
    r.payloadOffset = static_cast<std::uint32_t>(payload.size());
    r.payloadSize = static_cast<std::uint32_t>(pay.size());
    recs.push_back(r);
    payload.insert(payload.end(), pay.begin(), pay.end());
    if (opcode == D9C_COMMAND_RECORD_PRESENT) hasPresent = true;
    if (opcode == D9C_COMMAND_RECORD_READBACK) hasReadback = true;
  }

  void addRt(std::uint32_t slot, std::uint32_t hIdx) {
    D9CCommandChunkWireRenderTargetBinding rt{
        slot, (hIdx != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ? 1u : 0u, hIdx, 0u};
    addRec(D9C_COMMAND_RECORD_APPLY_STATE,
           makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, rt)}));
  }

  void addDs(std::uint32_t hIdx) {
    D9CCommandChunkWireDepthStencilBinding ds{
        (hIdx != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ? 1u : 0u, hIdx};
    addRec(D9C_COMMAND_RECORD_APPLY_STATE,
           makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, ds)}));
  }

  void addTex(std::uint32_t slot, std::uint32_t hIdx) {
    D9CCommandChunkWireTextureBinding tx{
        slot, (hIdx != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ? 1u : 0u, hIdx, 0u};
    addRec(D9C_COMMAND_RECORD_APPLY_STATE,
           makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_TEXTURE, tx)}));
  }

  void addRs(std::uint32_t st, std::uint32_t val) {
    D9CCommandChunkWireRenderState rs{st, val};
    addRec(D9C_COMMAND_RECORD_APPLY_STATE,
           makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, rs)}));
  }

  void addClear(std::uint32_t flags, bool partial) {
    D9CCommandChunkWireClear cl{};
    cl.flags = flags;
    cl.rectCount = partial ? 1u : 0u;
    cl.rectOffset = sizeof(cl);
    auto pay = toBytes(cl);
    if (partial) {
      const D9CRect rc{0, 0, 8, 8};
      const auto rb = toBytes(rc);
      pay.insert(pay.end(), rb.begin(), rb.end());
    }
    addRec(D9C_COMMAND_RECORD_CLEAR, pay);
  }

  void addDraw() { addRec(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeDrawPayload({})); }

  void addPresent(std::uint32_t srcIdx) {
    D9CCommandChunkWirePresent pr{};
    pr.hwnd = 1ull;
    pr.sourceHandleIndex = srcIdx;
    addRec(D9C_COMMAND_RECORD_PRESENT, toBytes(pr));
  }

  void addStretchRect(std::uint32_t srcIdx, std::uint32_t dstIdx, bool fullDst) {
    D9CCommandChunkWireStretchRect sr{};
    sr.srcHandleIndex = srcIdx;
    sr.dstHandleIndex = dstIdx;
    sr.hasDstRect = fullDst ? 0u : 1u;
    if (!fullDst) sr.dstRect = D9CRect{0, 0, 8, 8};
    addRec(D9C_COMMAND_RECORD_STRETCH_RECT, toBytes(sr));
  }

  void addQuery() {
    D9CCommandChunkWireQueryIssue q{};
    q.queryHandleIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
    q.flags = 1u;
    addRec(D9C_COMMAND_RECORD_QUERY_ISSUE, toBytes(q));
  }

  void seal() {
    const std::uint32_t recOff = sizeof(D9CCommandChunkWireHeader);
    const std::uint32_t hOff =
        recOff + static_cast<std::uint32_t>(recs.size() * sizeof(D9CCommandChunkWireRecordHeader));
    const std::uint32_t pOff =
        hOff + static_cast<std::uint32_t>(handles.size() * sizeof(DirectWireHandleRef));
    D9CCommandChunkWireHeader hdr{};
    hdr.version = 2u;
    hdr.headerSize = sizeof(hdr);
    hdr.recordHeaderSize = sizeof(D9CCommandChunkWireRecordHeader);
    hdr.handleEntrySize = sizeof(DirectWireHandleRef);
    hdr.recordTableOffset = recOff;
    hdr.recordCount = static_cast<std::uint32_t>(recs.size());
    hdr.handleTableOffset = hOff;
    hdr.handleCount = static_cast<std::uint32_t>(handles.size());
    hdr.payloadArenaOffset = pOff;
    hdr.payloadArenaSize = static_cast<std::uint32_t>(payload.size());
    slab.resize(pOff + payload.size());
    std::memcpy(slab.data(), &hdr, sizeof(hdr));
    std::memcpy(slab.data() + recOff, recs.data(),
                recs.size() * sizeof(D9CCommandChunkWireRecordHeader));
    std::memcpy(slab.data() + hOff, handles.data(), handles.size() * sizeof(DirectWireHandleRef));
    std::memcpy(slab.data() + pOff, payload.data(), payload.size());
  }
};

void populateChunk(FuzzChunk& ch, Rng& rng, std::uint32_t ops) {
  constexpr std::array<std::uint32_t, 3> kRts{0u, 2u, 6u};
  constexpr std::array<std::uint32_t, 3> kTex{1u, 3u, 5u};
  ch.addRt(0u, kRts[rng.nextU32(3u)]);
  if (rng.nextU32(2u) == 0u) ch.addDs(4u);
  for (std::uint32_t i = 0u; i < ops; ++i) {
    const std::uint32_t kind = rng.nextU32(10u);
    if (kind < 2u) {
      ch.addRt(0u, kRts[rng.nextU32(3u)]);
      if (rng.nextU32(3u) == 0u) ch.addRt(1u, kRts[rng.nextU32(3u)]);
    } else if (kind == 2u) {
      ch.addDs(rng.nextU32(2u) == 0u ? 4u : D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    } else if (kind == 3u) {
      ch.addRs(core::RS_Z_ENABLE, rng.nextU32(2u));
      ch.addRs(core::RS_Z_WRITE_ENABLE, rng.nextU32(2u));
    } else if (kind == 4u) {
      ch.addTex(0u, kTex[rng.nextU32(3u)]);
    } else if (kind == 5u) {
      ch.addClear(1u + rng.nextU32(7u), rng.nextU32(3u) == 0u);
    } else if (kind == 6u) {
      ch.addDraw();
    } else if (kind == 7u) {
      ch.addStretchRect(kTex[rng.nextU32(3u)], kRts[rng.nextU32(3u)], rng.nextU32(2u) == 0u);
    } else if (kind == 8u) {
      ch.addQuery();
    } else {
      ch.addPresent(kRts[rng.nextU32(3u)]);
    }
  }
  ch.addDraw();
  ch.seal();
}

std::uint32_t runDagMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  const std::uint32_t ops = std::clamp(cmd.op_count, 2u, 20u);
  FuzzChunk ch;
  populateChunk(ch, rng, ops);

  FuzzChunk la;
  std::vector<ChunkLookaheadView> laViews;
  if ((cmd.flags & 1u) != 0u) {
    populateChunk(la, rng, 3u + rng.nextU32(4u));
    ChunkLookaheadView v{};
    v.slab = la.slab;
    v.handles = la.handles;
    v.recordCount = static_cast<std::uint32_t>(la.recs.size());
    v.hasPresent = la.hasPresent;
    v.hasReadback = la.hasReadback;
    laViews.push_back(v);
  }

  DirectEncodeState init{};
  init.renderStates[core::RS_COLOR_WRITE_ENABLE] = 0xfu;
  init.renderStates[core::RS_COLOR_WRITE_ENABLE1] = 0xfu;
  init.renderStates[core::RS_COLOR_WRITE_ENABLE2] = 0xfu;
  init.renderStates[core::RS_COLOR_WRITE_ENABLE3] = 0xfu;
  const bool msaa = (cmd.flags & 2u) != 0u;
  const std::uint8_t cfDiscard = static_cast<std::uint8_t>((cmd.flags & 4u) != 0u ? 1u : 0u);
  auto clearFactsFn = [](const std::array<core::Handle, 4>& rts, core::Handle ds,
                         std::uint32_t flags, const D9CViewport&, const D9CRect&,
                         bool scissorEn) noexcept -> PendingClearEligibilityInput {
    PendingClearEligibilityInput f{};
    f.scissorEnabled = scissorEn;
    f.scissorCoversAttachment = !scissorEn;
    f.viewportCoversAttachment = true;
    f.requestedAspects = static_cast<std::uint8_t>(flags & 0x7u);
    f.backingPresentAspects = static_cast<std::uint8_t>((rts[0] ? 1u : 0u) | (ds ? (2u | 4u) : 0u));
    f.preservesUnclearedAspects = true;
    return f;
  };
  ChunkPassDag dag;
  const bool ok = dag.build(
      ch.slab, ch.handles, static_cast<std::uint32_t>(ch.recs.size()), init,
      /*omitUnusedDsPass=*/true, /*perNRecordsEnabled=*/false, /*perNMidChunkCap=*/0u,
      /*chunkEndCanDefer=*/(cmd.flags & 8u) != 0u, mockOwning, mockOwning,
      [](core::Handle, core::Handle, std::uint32_t) noexcept -> std::uint32_t { return 1u; },
      clearFactsFn, laViews, [msaa](core::Handle h) noexcept { return msaa && h.value == 2u; },
      [cfDiscard](core::Handle h) noexcept -> std::uint8_t {
        return (h.value == 4u) ? cfDiscard : 0u;
      },
      [](core::Handle) noexcept { return true; });
  if (!ok || !dag.valid()) return 0u;  // bounded capacity skip is valid

  auto* client = ensureValidator();
  if (!client) return 99u;
  const auto trace = serializeDagTraceV1(dag);
  const auto verdict = client->validateDagTrace(trace);
  if (!verdict.valid) return 10u;
  ++res.dag_certified;
  return 0u;
}

std::uint32_t runReorderMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  const std::uint32_t n = std::clamp(cmd.op_count, 2u, 14u);
  std::vector<ChunkPassDag::DagEvent> events;
  events.reserve(n);
  for (std::uint32_t i = 0u; i < n; ++i) {
    ChunkPassDag::DagEvent ev{};
    const std::uint32_t kind = (i == 1u && (cmd.aux & 1u) == 0u) ? 1u : rng.nextU32(5u);
    if (kind == 0u) {
      ev.kind = ChunkPassDag::EventKind::Pass;
      const std::uint64_t rt = 10u + 10u * rng.nextU32(3u);
      ev.rtHandles[0] = rt;
      ev.rtOwningTex[0] = rt;
      ev.colorWrittenMask = 1u;
      if (rng.nextU32(2u) == 0u) ev.pendingClearAspects = 1u;
      if (rng.nextU32(2u) == 0u)
        ev.sampledTexIds[ev.sampledTexCount++] = 10u + 10u * rng.nextU32(4u);
    } else if (kind == 1u) {
      // Pure depth-only shadow pass candidate
      ev.kind = ChunkPassDag::EventKind::Pass;
      const std::uint64_t ds = 40u + 10u * rng.nextU32(2u);
      ev.dsHandle = ds;
      ev.dsOwningTex = ds;
      ev.usesDepth = true;
      ev.writesDepth = true;
      ev.pendingClearAspects = 2u;
    } else if (kind == 2u) {
      ev.kind = ChunkPassDag::EventKind::Barrier;
    } else if (kind == 3u) {
      ev.kind = ChunkPassDag::EventKind::Pass;
      ev.rtHandles[0] = 10u;
      ev.rtOwningTex[0] = 10u;
      ev.colorWrittenMask = 1u;
      ev.hitQuery = true;
    } else {
      ev.kind = ChunkPassDag::EventKind::Pass;
      const std::uint64_t rt = 10u + 10u * rng.nextU32(2u);
      ev.rtHandles[0] = rt;
      ev.rtOwningTex[0] = rt;
      ev.colorWrittenMask = 1u;
      ev.sampledTexIds[ev.sampledTexCount++] = 40u;  // reads shadow map
    }
    events.push_back(ev);
  }
  const auto plan = planShadowPassHoist(events);
  if (!verifyPassReorderSafety(events, plan)) return 21u;
  auto* client = ensureValidator();
  if (!client) return 99u;
  const auto trace = serializeReorderTraceV1(events, plan);
  const auto verdict = client->validateReorderTrace(trace);
  if (!verdict.valid) return 20u;
  ++res.reorder_certified;
  res.reorder_hoisted += plan.hoistedPassCount;
  return 0u;
}

std::uint32_t runFusionMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  MultiSubpassFusionRequest req{};
  req.stageCount = static_cast<std::uint8_t>(std::clamp(cmd.op_count, 2u, 4u));
  const bool injectWar = (cmd.flags & 1u) != 0u;
  const bool injectLive = (cmd.flags & 2u) != 0u;
  const bool sharedDs = (cmd.flags & 4u) != 0u;
  const std::uint32_t w = (rng.nextU32(4u) == 0u) ? 640u : 1280u;
  const std::uint32_t h = (w == 640u) ? 360u : 720u;

  for (std::uint8_t sp = 0u; sp < req.stageCount; ++sp) {
    auto& st = req.stages[sp];
    st.pass.kind = ChunkPassDag::EventKind::Pass;
    const std::uint64_t outId = 10u + 10u * sp;
    st.pass.rtHandles[0] = outId;
    st.pass.rtOwningTex[0] = outId;
    st.pass.colorWrittenMask = 1u;
    const std::uint32_t rtW = (sp > 0u && rng.nextU32(8u) == 0u) ? 320u : w;
    const bool live = (sp + 1u == req.stageCount) ? true : (injectLive || rng.nextU32(3u) == 0u);
    st.rts[0] = {outId, outId, rtW, h, 1u, false, live};
    st.clearAspects = (sp == 0u) ? 1u : static_cast<std::uint8_t>(rng.nextU32(2u));
    st.pass.pendingClearAspects = st.clearAspects;
    if (sharedDs) {
      st.pass.dsHandle = 90u;
      st.pass.dsOwningTex = 90u;
      st.pass.usesDepth = true;
      st.pass.writesDepth = (sp == 0u);
    }
    if (sp == 0u && injectWar) {
      // Sample later stage's RT externally to trigger strict WAR alias rejection.
      st.pass.sampledTexIds[st.pass.sampledTexCount++] = 10u + 10u * (req.stageCount - 1u);
    }
    if (sp > 0u) {
      const std::uint64_t prevId = 10u + 10u * (sp - 1u);
      st.pass.sampledTexIds[st.pass.sampledTexCount++] = prevId;
      st.tileReadOwningIds[0] = prevId;
      st.tileReadCount = 1u;
      st.readsOnlyPixelAligned1To1 = (rng.nextU32(6u) != 0u);
      st.usesVertexSampleOnFused = (rng.nextU32(8u) == 0u);
      if (rng.nextU32(6u) == 0u && sharedDs) {
        st.pass.sampledTexIds[st.pass.sampledTexCount++] = 90u;
      }
    }
  }

  const auto plan = planMultiSubpassTbdrFusion(req);
  if (!verifyMultiSubpassFusionPlan(req, plan)) return 31u;
  auto* client = ensureValidator();
  if (!client) return 99u;
  const auto trace = serializeFusionTraceV1(req, plan);
  const auto verdict = client->validateFusionTrace(trace);
  if (!verdict.valid) return 30u;
  ++res.fusion_certified;
  if (plan.eligible && plan.elidedStorePhysicalMask != 0u) ++res.fusion_elided;
  if (!plan.eligible && plan.rejectedByWarAlias) ++res.fusion_war_rejected;
  return 0u;
}

constexpr u32 psVer(u32 maj, u32 min) {
  return 0xffff0000u | (maj << 8) | min;
}
constexpr u32 opTok(u32 op, u32 len = 0u, u32 ctrl = 0u) {
  return (op & 0xffffu) | ((ctrl & 0xffu) << 16) | ((len & 0xfu) << 24);
}
constexpr u32 dstTok(u32 regType, u32 regIdx, u32 wmask = 0xfu, u32 mod = 0u) {
  return 0x80000000u | (regIdx & 0x7ffu) | (((regType >> 3) & 0x3u) << 11) |
         ((wmask & 0xfu) << 16) | ((mod & 0xfu) << 20) | ((regType & 0x7u) << 28);
}
constexpr u32 srcTok(u32 regType, u32 regIdx, u32 swz = 0xe4u, u32 mod = 0u) {
  return 0x80000000u | (regIdx & 0x7ffu) | (((regType >> 3) & 0x3u) << 11) | ((swz & 0xffu) << 16) |
         ((mod & 0xfu) << 24) | ((regType & 0x7u) << 28);
}
constexpr u32 fBits(float v) {
  u32 u = 0u;
  std::memcpy(&u, &v, sizeof(u));
  return u;
}

std::uint32_t runPsCoordMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  const bool sm3 = (cmd.flags & 1u) != 0u;
  const std::uint32_t extra = std::clamp(cmd.op_count, 1u, 10u);
  std::vector<u32> toks;
  toks.push_back(psVer(sm3 ? 3u : 2u, 0u));

  // DCL s0 (2D or cube), optional s1 (2D)
  const bool cubeS0 = (rng.nextU32(5u) == 0u);
  toks.push_back(opTok(kD3DSIO_DCL, 2u));
  toks.push_back(cubeS0 ? 0xa0000000u : 0x90000000u);
  toks.push_back(dstTok(kD3DSPR_SAMPLER, 0u));
  toks.push_back(opTok(kD3DSIO_DCL, 2u));
  toks.push_back(0x90000000u);
  toks.push_back(dstTok(kD3DSPR_SAMPLER, 1u));

  // Declare texcoord input
  toks.push_back(opTok(kD3DSIO_DCL, 2u));
  toks.push_back(sm3 ? 0x80000005u : 0x80000000u);
  toks.push_back(dstTok(sm3 ? kD3DSPR_INPUT : kD3DSPR_TEXTURE, 0u, 0xfu));

  // DEF finite literal constants c0, c1
  constexpr std::array<float, 4> kLits{1.0f, 0.5f, 0.0f, -1.0f};
  toks.push_back(opTok(kD3DSIO_DEF, 5u));
  toks.push_back(dstTok(kD3DSPR_CONST, 0u));
  for (int c = 0; c < 4; ++c)
    toks.push_back(fBits(kLits[rng.nextU32(4u)]));
  toks.push_back(opTok(kD3DSIO_DEF, 5u));
  toks.push_back(dstTok(kD3DSPR_CONST, 1u));
  toks.push_back(fBits(1.0f / 1280.0f));
  toks.push_back(fBits(1.0f / 720.0f));
  toks.push_back(fBits(0.0f));
  toks.push_back(fBits(1.0f));

  const u32 tcTok = sm3 ? srcTok(kD3DSPR_INPUT, 0u) : srcTok(kD3DSPR_TEXTURE, 0u);
  u32 coordTok = tcTok;
  // Seed r0 from texcoord or vPos
  if (sm3 && rng.nextU32(3u) == 0u) {
    toks.push_back(opTok(kD3DSIO_MUL, 3u));
    toks.push_back(dstTok(kD3DSPR_TEMP, 0u, 0x3u));
    toks.push_back(srcTok(kD3DSPR_MISCTYPE, 0u));
    toks.push_back(srcTok(kD3DSPR_CONST, 1u));
    coordTok = srcTok(kD3DSPR_TEMP, 0u);
  } else {
    toks.push_back(opTok(kD3DSIO_MOV, 2u));
    toks.push_back(dstTok(kD3DSPR_TEMP, 0u, 0xfu));
    toks.push_back(tcTok);
    coordTok = srcTok(kD3DSPR_TEMP, 0u);
  }

  for (std::uint32_t i = 0u; i < extra; ++i) {
    const u32 kind = rng.nextU32(6u);
    if (kind == 0u) {
      toks.push_back(opTok(kD3DSIO_ADD, 3u));
      toks.push_back(dstTok(kD3DSPR_TEMP, 0u, 0x3u));
      toks.push_back(srcTok(kD3DSPR_TEMP, 0u));
      toks.push_back(srcTok(kD3DSPR_CONST, 1u));
    } else if (kind == 1u) {
      toks.push_back(opTok(kD3DSIO_SUB, 3u));
      toks.push_back(dstTok(kD3DSPR_TEMP, 0u, 0x3u));
      toks.push_back(srcTok(kD3DSPR_TEMP, 0u));
      toks.push_back(srcTok(kD3DSPR_CONST, 0u));
    } else if (kind == 2u) {
      toks.push_back(opTok(kD3DSIO_MUL, 3u));
      toks.push_back(dstTok(kD3DSPR_TEMP, 0u, 0x3u));
      toks.push_back(srcTok(kD3DSPR_TEMP, 0u));
      toks.push_back(srcTok(kD3DSPR_CONST, 0u));
    } else if (kind == 3u) {
      toks.push_back(opTok(kD3DSIO_MAD, 4u));
      toks.push_back(dstTok(kD3DSPR_TEMP, 0u, 0x3u));
      toks.push_back(srcTok(kD3DSPR_TEMP, 0u));
      toks.push_back(srcTok(kD3DSPR_CONST, 0u));
      toks.push_back(srcTok(kD3DSPR_CONST, 1u));
    } else if (kind == 4u) {
      toks.push_back(opTok(kD3DSIO_IF, 1u));
      toks.push_back(srcTok(kD3DSPR_CONSTBOOL, 0u));
      toks.push_back(opTok(kD3DSIO_ENDIF, 0u));
    } else {
      toks.push_back(opTok(kD3DSIO_MOV, 2u));
      toks.push_back(dstTok(kD3DSPR_TEMP, 0u, 0x3u));
      toks.push_back(srcTok(kD3DSPR_CONST, 2u));  // host const
    }
  }

  // Sample s0 using standard texld or texldp
  const u32 texCtrl = (rng.nextU32(4u) == 0u) ? kD3DSI_TEXLD_PROJECT : 0u;
  toks.push_back(opTok(kD3DSIO_TEX, 3u, texCtrl));
  toks.push_back(dstTok(kD3DSPR_TEMP, 1u));
  toks.push_back(coordTok);
  toks.push_back(srcTok(kD3DSPR_SAMPLER, 0u));

  // Optionally second tap on s0 (identical or mismatched)
  if (rng.nextU32(3u) == 0u) {
    toks.push_back(opTok(kD3DSIO_TEX, 3u, 0u));
    toks.push_back(dstTok(kD3DSPR_TEMP, 2u));
    toks.push_back(rng.nextU32(2u) == 0u ? coordTok : tcTok);
    toks.push_back(srcTok(kD3DSPR_SAMPLER, 0u));
  }

  // Clean direct tap on s1 to ensure proven proofs are hit frequently
  toks.push_back(opTok(kD3DSIO_TEX, 3u, 0u));
  toks.push_back(dstTok(kD3DSPR_TEMP, 3u));
  toks.push_back(tcTok);
  toks.push_back(srcTok(kD3DSPR_SAMPLER, 1u));

  toks.push_back(opTok(kD3DSIO_MOV, 2u));
  toks.push_back(dstTok(kD3DSPR_COLOROUT, 0u));
  toks.push_back(srcTok(kD3DSPR_TEMP, 1u));
  toks.push_back(0x0000ffffu);

  std::vector<core::u8> bytes(toks.size() * sizeof(u32));
  std::memcpy(bytes.data(), toks.data(), bytes.size());
  core::ShaderBytecode bc{};
  bc.bytes = std::move(bytes);
  bc.hash = cmd.seed;
  auto ref = core::ShaderRef::makeBytecode(cmd.seed, std::move(bc));
  const auto ir = dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(
      ref, /*vertex=*/false, dxmt9::drawshader::ShaderSourceContext{});
  if (ir.stage != D3DShaderStage::Pixel || ir.instructions.empty()) return 41u;

  const auto proofs = analyzePixelShaderTileCoords(ir);
  auto* client = ensureValidator();
  if (!client) return 99u;
  const auto trace = serializePsCoordTraceV1(ir, proofs);
  const auto verdict = client->validatePsCoordTrace(trace);
  if (!verdict.valid) return 40u;

  ++res.ps_coord_certified;
  for (std::size_t s = 0u; s < 2u; ++s) {
    if (proofs[s].isValid())
      ++res.ps_coord_proven;
    else
      ++res.ps_coord_disqualified;
  }
  return 0u;
}

std::uint32_t runStage1KernelsMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  const std::uint32_t steps = std::clamp(cmd.op_count, 8u, 128u);
  CbHazardTracker tracker;
  tracker.setFencePoolEnabled((cmd.flags & 1u) != 0u);
  std::uint32_t deferredMask = 0u;
  std::uint32_t suppressedMask = 0u;
  std::uint32_t writableMask = 0u;
  std::uint64_t execEpoch = 0u;
  std::uint64_t devVisEpoch = 0u;

  for (std::uint32_t i = 0u; i < steps; ++i) {
    const std::uint32_t dirty = rng.nextU32(1u << 20);
    const std::uint32_t sampled = rng.nextU32(1u << 20);
    const std::uint32_t activeFused = rng.nextU32(1u << 20);
    const std::uint32_t pendingSamp = rng.nextU32(1u << 20);
    const std::uint32_t effDirty = generated::tbdrEffectiveTexDirtyMask(dirty, deferredMask);
    const std::uint32_t effSamp = generated::tbdrEffectiveSampledMask(sampled, activeFused);
    if ((effDirty & generated::kTbdrAllTexSlotsMask) != effDirty) return 51u;
    const bool needSamp = generated::tbdrNeedSampledMask(effDirty, pendingSamp, deferredMask);
    if (effDirty == 0u && pendingSamp == 0u && deferredMask == 0u && needSamp) return 51u;

    const std::uint32_t consumed = generated::tbdrConsumeDeferredHazardSlots(deferredMask, effSamp);
    const std::uint32_t rem = generated::tbdrRemainingDeferredHazardMask(deferredMask, effSamp);
    if ((consumed | rem) != (deferredMask & generated::kTbdrAllTexSlotsMask)) return 52u;
    if ((consumed & rem) != 0u) return 53u;

    const bool defer = generated::tbdrShouldDeferTexHazard(false, true, true);
    if (defer) {
      deferredMask = (rem | (1u << rng.nextU32(20u))) & generated::kTbdrAllTexSlotsMask;
      suppressedMask = generated::tbdrSuppressUnusedAlias(false, false, true, false)
                           ? (suppressedMask | (1u << rng.nextU32(20u)))
                           : suppressedMask;
      writableMask |= (1u << rng.nextU32(20u));
    } else {
      deferredMask = rem;
    }

    if ((i & 7u) == 0u) {
      const std::uint32_t curReval = rng.nextU32(1u << 20);
      const std::uint32_t reval =
          generated::tbdrRevalidateMaskOnPassTransition(curReval, suppressedMask, writableMask);
      if (((curReval | suppressedMask | writableMask) & generated::kTbdrAllTexSlotsMask) != reval) {
        return 54u;
      }
      deferredMask = 0u;
    }

    // depthAliasGroupId equivalence class: distinct handles sharing groupId collapse.
    const std::uint64_t g = 100u + rng.nextU32(10u);
    const std::uint64_t a = generated::resolveSurfaceOwningTexId(1u, false, g, 2u, 0u, 0u);
    const std::uint64_t b = generated::resolveSampledTexOwningId(3u, g);
    if (a != g || b != g) return 55u;

    // WAR barrier must NEVER advance device visibility watermark.
    const std::uint64_t ep = static_cast<std::uint64_t>(i + 1u);
    const std::uint64_t nextExec =
        generated::tbdrNextWaitedExecEpoch(execEpoch, ep, true, true, true);
    const std::uint64_t nextVis =
        generated::tbdrNextWaitedDeviceVisEpoch(devVisEpoch, ep, true, true, true, false, false);
    if (nextVis != devVisEpoch) return 56u;
    if (nextExec < execEpoch) return 57u;
    execEpoch = nextExec;
    devVisEpoch = nextVis;

    const std::uint32_t mip = rng.nextU32(16u);
    const std::uint32_t slice = rng.nextU32(8u);
    const std::uint64_t sm = CbHazardTracker::subresourceMask(mip, slice);
    if ((slice >= 6u || mip >= 14u) && sm != generated::kTbdrAllSubresourcesMask) return 58u;
    (void)generated::tbdrFenceSlotForEpoch(ep);

    // D3D9-discard-only cross-frame discard policy invariants (R1/F1).
    const bool cfTbdr = (rng.nextU32(2u) != 0u);
    const bool cfDs = (rng.nextU32(2u) != 0u);
    const bool cfDisc = (rng.nextU32(2u) != 0u);
    const std::uint8_t cfMask = generated::d3d9CrossFrameDiscardMask(cfTbdr, cfDs, cfDisc);
    if ((cfMask & 1u) != 0u) return 59u;
    if ((!cfTbdr || !cfDs || !cfDisc) && cfMask != 0u) return 59u;
    if (cfTbdr && cfDs && cfDisc && cfMask != 6u) return 59u;
    ++res.stage1_kernel_checks;
  }
  return 0u;
}

std::uint32_t runEncodeStateMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  const std::uint32_t steps = std::clamp(cmd.op_count, 8u, 64u);
  DirectEncodeState src{};
  DirectEncodeState dst{};
  DirectConstBankRange range{};
  CbHazardTracker tracker;

  for (std::uint32_t i = 0u; i < steps; ++i) {
    // Track #1 compute coalescing invariants
    const std::uint64_t rawSub = (rng.nextU32(4u) == 0u) ? 0ull : (1ull << rng.nextU32(60u));
    const std::uint64_t effSub = generated::computeEffectiveSubresourceMask(rawSub);
    if (rawSub == 0ull && effSub != ~0ull) return 61u;
    const bool rawHit = (rng.nextU32(2u) != 0u);
    const bool warHit = (rng.nextU32(2u) != 0u);
    const std::uint8_t k = generated::computeIntraBarrierKind(rawHit, warHit);
    if (k == 1u && generated::computeClearWrittenAfterBarrier(k)) return 62u;
    if (k == 2u && (!generated::computeClearWrittenAfterBarrier(k) ||
                    !generated::computeClearReadAfterBarrier(k))) {
      return 63u;
    }

    // Track #2 cold-block version skip == full deep copy
    const std::uint32_t mut = rng.nextU32(6u);
    if (mut == 0u) {
      src.samplerStates[rng.nextU32(16u)][1] = rng.nextU32(8u);
      src.samplerBlockVersion = src.allocColdBlockVersion();
    } else if (mut == 1u) {
      src.textureStageStates[rng.nextU32(8u)][1] = rng.nextU32(8u);
      src.tssBlockVersion = src.allocColdBlockVersion();
    } else if (mut == 2u) {
      src.transforms[rng.nextU32(4u)].m[0] = static_cast<float>(rng.nextU32(100u));
      src.transformsBlockVersion = src.allocColdBlockVersion();
    } else if (mut == 3u) {
      src.material.diffuse.r = static_cast<float>(rng.nextU32(100u));
      src.ffpColdBlockVersion = src.allocColdBlockVersion();
    } else if (mut == 4u) {
      src.vsConstF[rng.nextU32(16u)][0] = static_cast<float>(rng.nextU32(100u));
      src.vsConstBlockVersion = src.allocColdBlockVersion();
    } else {
      src.psConstF[rng.nextU32(16u)][0] = static_cast<float>(rng.nextU32(100u));
      src.psConstBlockVersion = src.allocColdBlockVersion();
    }
    dst.copyLogicalStateFrom(src);
    DirectEncodeState fresh{};
    fresh.copyLogicalStateFrom(src);
    if (dst.samplerStates != fresh.samplerStates ||
        dst.textureStageStates != fresh.textureStageStates ||
        dst.transforms[0].m[0] != fresh.transforms[0].m[0] ||
        dst.material.diffuse.r != fresh.material.diffuse.r || dst.vsConstF != fresh.vsConstF ||
        dst.psConstF != fresh.psConstF) {
      return 64u;
    }

    const std::uint32_t stReg = rng.nextU32(200u);
    const std::uint32_t cnt = 1u + rng.nextU32(16u);
    range.include(stReg, cnt);
    if (!generated::umaFlatOverlayBoundsValid(range.minDirtyReg, range.maxDirtyReg, 256u * 16u)) {
      return 65u;
    }

    // Track #5 waterline + Memoryless/Residency hard constraints
    const std::uint64_t subSeq = static_cast<std::uint64_t>(i + 1u);
    const std::uint64_t doneSeq = static_cast<std::uint64_t>(rng.nextU32(i + 2u));
    tracker.onCommandBufferCommitted(subSeq, doneSeq);
    const bool isMl = (rng.nextU32(2u) != 0u);
    if (isMl && (pipeline::generated::surfaceShouldRegisterInResidency(true, isMl) ||
                 pipeline::generated::surfaceShouldCreatePrivateSrgbView(true, isMl))) {
      return 66u;
    }
    const std::uint64_t ret = rng.nextU32(32u);
    const std::uint64_t last = rng.nextU32(32u);
    if (pipeline::generated::surfacePromoteRetireSeq(ret, last) < last) return 67u;
    ++res.encode_state_diffs;
  }
  return 0u;
}

std::uint32_t runIslandComposeMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  const std::uint32_t islandLen = std::clamp(cmd.op_count, 2u, 8u);
  std::vector<ChunkPassDag::DagEvent> events(islandLen);
  std::vector<std::uint16_t> order(islandLen);
  for (std::uint32_t i = 0u; i < islandLen; ++i)
    order[i] = static_cast<std::uint16_t>(i);
  for (std::uint32_t i = islandLen; i > 1u; --i) {
    const std::uint32_t j = rng.nextU32(i);
    std::swap(order[i - 1u], order[j]);
  }
  const bool hasPrefixQ = (cmd.flags & 1u) != 0u;
  const bool hasUma = (cmd.flags & 2u) != 0u;
  const bool hasUmaRing = (cmd.flags & 4u) != 0u;
  if (hasPrefixQ) events[0].hasPrefixQuery = true;
  if (hasUma) events[islandLen - 1u].hasUmaConstBank = true;
  const auto blkReason = subpassReplayBlocker(events, hasUmaRing);
  const std::uint8_t blkOrd = (blkReason == SubpassFusionDiagReason::PreflightQueryIslands) ? 1u
                              : (blkReason == SubpassFusionDiagReason::PreflightUmaConstIslands)
                                  ? 2u
                                  : 0u;
  const bool passOpen = (rng.nextU32(2u) != 0u);
  const std::uint32_t openedPasses = rng.nextU32(2u);
  const bool hintsValid = (rng.nextU32(2u) != 0u);
  const std::uint8_t expDs = static_cast<std::uint8_t>(rng.nextU32(8u) & 6u);
  const std::uint8_t hintDs = static_cast<std::uint8_t>(rng.nextU32(8u) & 6u);
  const std::uint8_t pendDs = static_cast<std::uint8_t>(rng.nextU32(8u) & 6u);
  const std::uint8_t expCol = static_cast<std::uint8_t>(rng.nextU32(16u));
  const std::uint8_t hintCol = static_cast<std::uint8_t>(rng.nextU32(16u));
  const std::uint8_t pendCol = static_cast<std::uint8_t>(rng.nextU32(16u));

  const std::uint32_t pos = rng.nextU32(islandLen - 1u);
  const std::uint32_t maxChain = islandLen - pos;
  const std::uint32_t chainLen = 1u + rng.nextU32(maxChain);
  std::uint32_t candOrig = order[pos];
  for (std::uint32_t s = 1u; s < chainLen; ++s) {
    if (order[pos + s] > candOrig) {
      candOrig = order[pos + s];
    }
  }
  bool hasInvTail = false;
  for (std::uint32_t tp = pos + chainLen; tp < islandLen; ++tp) {
    if (order[tp] < candOrig) {
      hasInvTail = true;
      break;
    }
  }
  const std::uint8_t evDsDisc = static_cast<std::uint8_t>((rng.nextU32(4u)) << 1u);
  const std::uint32_t liveCount = 1u + rng.nextU32(3u);
  std::vector<std::uint8_t> baseLive(liveCount);
  std::vector<std::uint8_t> clmLive(liveCount);
  for (std::uint32_t k = 0u; k < liveCount; ++k) {
    baseLive[k] = static_cast<std::uint8_t>(rng.nextU32(2u));
    clmLive[k] = static_cast<std::uint8_t>((hasInvTail || baseLive[k] != 0u) ? 1u : 0u);
  }

  IslandComposeTraceInput in{};
  in.hasPrefixQuery = hasPrefixQ;
  in.hasUmaBank = hasUma;
  in.hasUmaRing = hasUmaRing;
  in.claimedBlockerOrd = blkOrd;
  in.passOpen = passOpen;
  in.openedPasses = openedPasses;
  in.hintsValid = hintsValid;
  in.explicitDs = expDs;
  in.hintDs = hintDs;
  in.pendingDs = pendDs;
  in.claimedDs =
      generated::carriedHintsCloseMask(passOpen, openedPasses, hintsValid, expDs, hintDs, pendDs);
  in.explicitColor = expCol;
  in.hintColor = hintCol;
  in.pendingColor = pendCol;
  in.claimedColor = generated::carriedHintsCloseMask(passOpen, openedPasses, hintsValid, expCol,
                                                     hintCol, pendCol);
  in.islandLen = islandLen;
  in.pos = pos;
  in.chainLen = chainLen;
  in.candOrig = candOrig;
  in.evDsDiscardMask = evDsDisc;
  in.order = order;
  in.baseLiveFlags = baseLive;
  in.claimedLiveFlags = clmLive;
  in.claimedHasInvertedTail = hasInvTail;
  in.claimedMergedDsDiscardMask = generated::mergedFusionDsDiscardMask(hasInvTail, evDsDisc);

  auto* client = ensureValidator();
  if (!client) return 99u;
  const auto trace = serializeIslandComposeTraceV1(in);
  const auto verdict = client->validateIslandComposeTrace(trace);
  if (!verdict.valid) return 70u;
  ++res.island_compose_certified;
  return 0u;
}

std::uint32_t runEagerFallbackMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  const std::uint32_t ops = std::clamp(cmd.op_count, 1u, 10u);
  const bool nullDs = (cmd.flags & 1u) != 0u;
  const bool perNEn = (cmd.flags & 2u) != 0u;
  const std::uint32_t perNRem = perNEn ? (1u + rng.nextU32(4u)) : 0u;
  const bool chunkEndCanDefer = (cmd.flags & 4u) != 0u;
  const bool vpCovers = (rng.nextU32(4u) != 0u);
  const bool scCovers = (rng.nextU32(4u) != 0u);
  const bool preserves = (rng.nextU32(4u) != 0u);
  bool scEnabled = (rng.nextU32(2u) != 0u);
  const bool initScEnabled = scEnabled;

  FuzzChunk ch;
  std::vector<std::uint8_t> steps;
  bool clearSeen = false;
  std::uint32_t clearRectCount = 0u;
  std::uint8_t clearReqAspects = 0u;
  std::uint32_t drawsIncludingCurrent = 1u;
  for (std::uint32_t i = 0u; i < ops; ++i) {
    if (perNEn && drawsIncludingCurrent >= perNRem) {
      ch.addDraw();
      steps.push_back(6u);
      break;
    }
    const std::uint32_t kind = rng.nextU32(6u);
    if (kind == 0u) {
      ch.addDraw();
      steps.push_back(1u);
      ++drawsIncludingCurrent;
    } else if (kind == 1u) {
      scEnabled = (rng.nextU32(2u) != 0u);
      ch.addRs(core::RS_SCISSOR_TEST_ENABLE, scEnabled ? 1u : 0u);
      steps.push_back(0u);
    } else if (kind == 2u) {
      ch.addQuery();
      steps.push_back(4u);
      break;
    } else if (kind == 3u) {
      const bool partial = (rng.nextU32(3u) == 0u);
      const std::uint32_t fl = 1u + rng.nextU32(7u);
      ch.addClear(fl, partial);
      steps.push_back(3u);
      clearSeen = true;
      clearRectCount = partial ? 1u : 0u;
      clearReqAspects = static_cast<std::uint8_t>(fl & 7u);
      break;
    } else if (kind == 4u) {
      ch.addTex(0u, 5u);  // alias openDs (h=6, ow=30 via h=7, ow=30)
      ch.addDraw();
      steps.push_back(0u);
      steps.push_back(2u);
      break;
    } else {
      ch.addStretchRect(1u, 0u, true);
      steps.push_back(5u);
      break;
    }
  }
  ch.seal();

  const std::array<core::Handle, 4> openRts{core::Handle{2u}, {}, {}, {}};
  const core::Handle openDs = nullDs ? core::Handle{} : core::Handle{6u};
  const D9CViewport vp{0u, 0u, 64u, 64u, 0.0f, 1.0f};
  const D9CRect sc{0, 0, 64, 64};
  bool capturedScEn = scEnabled;
  const auto pred = predictEagerDsDiscardWithStatus(
      ch.slab, ch.handles, static_cast<std::uint32_t>(ch.recs.size()), 0u, openRts, openDs, vp, sc,
      initScEnabled, false, {}, 0u, perNEn, perNRem, chunkEndCanDefer, mockOwning, mockOwning,
      [&](const std::array<core::Handle, 4>&, core::Handle, std::uint32_t flags, const D9CViewport&,
          const D9CRect&, bool scEn) noexcept {
        capturedScEn = scEn;
        PendingClearEligibilityInput f{};
        f.viewportCoversAttachment = vpCovers;
        f.scissorEnabled = scEn;
        f.scissorCoversAttachment = scCovers;
        f.preservesUnclearedAspects = preserves;
        f.requestedAspects = static_cast<std::uint8_t>(flags & 7u);
        f.backingPresentAspects = 7u;
        return f;
      });

  EagerFallbackTraceInput in{};
  in.openDs = openDs.value;
  in.perNBlocked = perNEn && perNRem <= 1u;
  in.chunkEndCanDefer = chunkEndCanDefer;
  in.reachedLookaheadEnd = false;
  in.clearSameNonNullDs = clearSeen && !nullDs;
  in.clearRectCount = clearRectCount;
  in.clearVpCovers = vpCovers;
  in.clearScEnabled = capturedScEn;
  in.clearScCovers = scCovers;
  in.clearPreservesUncleared = preserves;
  in.clearReqAspects = clearReqAspects;
  in.clearBackingAspects = 7u;
  in.steps = steps;
  in.claimedDiscardMask = pred.discardMask;
  in.claimedUndecided = pred.undecided;

  auto* client = ensureValidator();
  if (!client) return 99u;
  const auto trace = serializeEagerFallbackTraceV1(in);
  const auto verdict = client->validateEagerFallbackTrace(trace);
  if (!verdict.valid) return 80u;
  ++res.eager_fallback_certified;
  return 0u;
}

std::uint32_t runGeomAlignMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  const std::uint32_t w = (rng.nextU32(2u) == 0u) ? 64u : 128u;
  const std::uint32_t h = (rng.nextU32(2u) == 0u) ? 64u : 96u;
  const std::uint32_t cull = rng.nextU32(4u);  // includes invalid 0
  const std::uint32_t shape = rng.nextU32(4u);
  const float wf = static_cast<float>(w);
  const float hf = static_cast<float>(h);
  const float inset = (rng.nextU32(2u) == 0u) ? 0.0f : 4.0f;

  std::vector<std::array<float, 2>> pts;
  bool isStrip = false;
  if (shape == 0u) {
    // 1-tri oversized fullscreen (CW in screen space)
    pts = {{0.0f, 0.0f}, {2.0f * wf - inset, 0.0f}, {0.0f, 2.0f * hf - inset}};
    if (rng.nextU32(2u) == 0u) std::swap(pts[1], pts[2]);
  } else if (shape == 1u) {
    // 2-tri TriangleStrip quad
    isStrip = true;
    pts = {{inset, 0.0f}, {wf - inset, 0.0f}, {inset, hf}, {wf - inset, hf}};
    if (rng.nextU32(2u) == 0u) std::swap(pts[1], pts[2]);
  } else if (shape == 2u) {
    // 2-tri TriangleList quad
    pts = {{0.0f, 0.0f},       {wf - inset, 0.0f}, {0.0f, hf},
           {wf - inset, 0.0f}, {wf - inset, hf},   {0.0f, hf}};
  } else {
    // Deliberately undersized or degenerate
    pts = {{0.0f, 0.0f}, {wf - 8.0f, 0.0f}, {0.0f, hf - 8.0f}};
  }

  const std::uint32_t alphaEn = rng.nextU32(2u);
  const std::uint32_t alphaFunc = 1u + rng.nextU32(8u);
  const std::uint32_t blendEn = rng.nextU32(2u);
  const std::uint32_t srcBlend = 1u + rng.nextU32(5u);
  const std::uint32_t dstBlend = 1u + rng.nextU32(5u);
  const std::uint32_t blendOp = 1u + rng.nextU32(2u);
  const std::uint32_t sepEn = rng.nextU32(2u);
  const std::uint32_t srcA = 1u + rng.nextU32(3u);
  const std::uint32_t dstA = 1u + rng.nextU32(3u);
  const std::uint32_t opA = 1u + rng.nextU32(2u);
  const std::uint32_t colorOp = (rng.nextU32(4u) == 0u) ? 22u : (1u + rng.nextU32(4u));
  const std::uint32_t tci = (rng.nextU32(4u) == 0u) ? 0x10000u : rng.nextU32(8u);
  const std::uint32_t ttf = (rng.nextU32(5u) == 0u) ? 2u : 0u;
  const bool ptSprite = (rng.nextU32(6u) == 0u);
  const bool progVs = (rng.nextU32(2u) != 0u);
  const std::uint32_t stage = rng.nextU32(10u);

  const bool aa = alphaTestIsAlwaysPass(alphaEn, alphaFunc);
  const bool bo =
      blendIsOpaqueOverwrite(blendEn, srcBlend, dstBlend, blendOp, sepEn, srcA, dstA, opA);
  const auto ffpOpt = ffpStageTileInputTexcoordIndex(colorOp, tci, ttf, ptSprite, progVs, stage);
  const bool cov = isFullscreenRectCoveredByPixels(pts, isStrip, w, h, cull);

  GeomAlignTraceInput in{};
  in.alphaTestEnable = alphaEn;
  in.alphaFunc = alphaFunc;
  in.claimedAlphaAlways = aa;
  in.blendEnable = blendEn;
  in.srcBlend = srcBlend;
  in.dstBlend = dstBlend;
  in.blendOp = blendOp;
  in.sepAlphaEnable = sepEn;
  in.srcBlendAlpha = srcA;
  in.dstBlendAlpha = dstA;
  in.blendOpAlpha = opA;
  in.claimedBlendOpaque = bo;
  in.colorOp = colorOp;
  in.texCoordIndex = tci;
  in.texTransformFlags = ttf;
  in.pointSpriteEnable = ptSprite;
  in.hasProgrammableVs = progVs;
  in.stage = stage;
  in.claimedFfpTexcoordOrd = ffpOpt.has_value() ? static_cast<std::uint8_t>(*ffpOpt) : 0xffu;
  in.isTriangleStrip = isStrip;
  in.rtWidth = w;
  in.rtHeight = h;
  in.cullMode = cull;
  in.pts = pts;
  in.claimedCovered = cov;
  in.claimedOpaqueOverwrite = aa && bo && cov;

  auto* client = ensureValidator();
  if (!client) return 99u;
  const auto trace = serializeGeomAlignTraceV1(in);
  const auto verdict = client->validateGeomAlignTrace(trace);
  if (!verdict.valid) return 90u;
  ++res.geom_align_certified;
  if (cov)
    ++res.geom_align_accepted;
  else
    ++res.geom_align_rejected;
  return 0u;
}

// ── Mode 9: End-to-End DirectMetalEncoder + LoweringValidator Certification ──

struct E2eSurfMeta {
  std::uint64_t owningId = 0u;
  std::uint32_t width = 64u;
  std::uint32_t height = 64u;
  bool isDepthStencil = false;
  bool hasDepth = false;
  bool hasStencil = false;
  bool isMsaa = false;
  bool isMemoryless = false;
  bool isDiscardable = false;
  std::uint8_t undefMask = 0u;
  std::uint64_t subMask = 0u;
};

class CertifyingFakeMetal4BackendOps final : public DirectMetalBackendOps {
public:
  struct HandleInfo {
    E2eSurfMeta meta{};
    bool isTexture = false;
    bool isQuery = false;
    bool isOcclusionQuery = false;
  };
  std::vector<std::pair<std::uint64_t, HandleInfo>> infos;
  CbHazardTracker tracker{};
  TbdrLoweringTrace* trace = nullptr;
  std::uint64_t activeOpId = 0u;
  bool passOpen = false;
  bool fusedActive = false;
  std::vector<std::uint64_t> activePhysColorIds;
  std::vector<std::uint64_t> activePhysColorHandles;
  std::vector<std::uint8_t> activePhysColorLogical;
  std::vector<std::uint8_t> activePhysColorEagerStore;
  std::uint8_t activeColorPendingMask = 0u;
  std::uint8_t activeColorResolveMask = 0u;
  std::uint64_t activeDsId = 0u;
  bool activeDsHasDepth = false;
  bool activeDsHasStencil = false;
  bool activeDepthPending = false;
  bool activeStencilPending = false;
  std::uint8_t activeDepthEagerStore = 0u;
  std::uint8_t activeStencilEagerStore = 0u;
  bool activeStencilUndefAtOpen = false;
  bool activePassWroteStencil = false;
  std::vector<std::uint64_t> activeReadIds;
  std::vector<std::uint64_t> activeWriteIds;
  std::vector<std::uint64_t> activeWriteSubMasks;
  std::vector<std::uint64_t> activeTileReadIds;
  std::vector<std::pair<std::uint8_t, std::uint8_t>> activeShaderTileInputs;
  std::uint32_t activeFusedSamplerMask = 0u;
  bool activeOcclusion = false;
  std::uint64_t stagedPresentOpId = 0u;
  std::uint64_t stagedPresentSrcId = 0u;
  std::uint64_t stagedPresentSrcSubMask = 0u;
  std::uint64_t stagedPresentAutoDs = 0u;
  bool stagedPresentDiscardBb = false;
  bool stagedPresentDiscardDs = false;
  bool stagedPresentPending = false;
  std::uint64_t elidedEvents = 0u;

  CertifyingFakeMetal4BackendOps() { tracker.setFencePoolEnabled(true); }

  void registerHandle(std::uint64_t h, const HandleInfo& info) { infos.emplace_back(h, info); }
  HandleInfo* findInfo(std::uint64_t h) noexcept {
    for (auto& [k, v] : infos) {
      if (k == h) return &v;
    }
    return nullptr;
  }
  const HandleInfo* findInfo(std::uint64_t h) const noexcept {
    for (const auto& [k, v] : infos) {
      if (k == h) return &v;
    }
    return nullptr;
  }
  E2eSurfMeta* findSurfByOwner(std::uint64_t ownerId) noexcept {
    for (auto& [k, v] : infos) {
      if (!v.isTexture && !v.isQuery && v.meta.owningId == ownerId) return &v.meta;
    }
    return nullptr;
  }
  void emitBarrierPlan(const CbBarrierPlan& plan) {
    if (!trace || !plan.hasAnySync()) return;
    if (plan.waitNeeded) {
      trace->recordBarrier(plan.producerStages, plan.consumerStages, plan.needsDeviceVisibility);
    }
    for (std::uint8_t i = 0u; i < plan.fenceWaitCount; ++i) {
      trace->recordFenceWait(plan.fenceWaits[i].fenceSlot, plan.fenceWaits[i].consumerStages);
    }
  }
  void emitFenceUpdate(const CbFenceUpdate& upd) {
    if (trace && upd.updateNeeded) {
      trace->recordFenceUpdate(upd.fenceSlot, upd.producerStages);
    }
  }
  void noteActiveTraceOpId(std::uint64_t opId) noexcept override { activeOpId = opId; }
  std::uint64_t resolveOwningTextureId(core::Handle h) const override {
    const auto* info = findInfo(h.value);
    return info ? info->meta.owningId : 0u;
  }
  std::uint64_t resolveSampledTextureOwningId(core::Handle h) const override {
    return resolveOwningTextureId(h);
  }
  std::uint8_t resolveSampledTextureAspect(core::Handle h) const noexcept override {
    const auto* info = findInfo(h.value);
    return (info && info->meta.hasDepth) ? 1u : 0u;
  }
  std::uint8_t resolveSurfaceSupportedAspectMask(core::Handle h) const noexcept override {
    const auto* info = findInfo(h.value);
    if (!info) return 0u;
    if (!info->meta.isDepthStencil) return 1u;
    return static_cast<std::uint8_t>((info->meta.hasDepth ? 2u : 0u) |
                                     (info->meta.hasStencil ? 4u : 0u));
  }
  bool resolveSurfaceTraceState(core::Handle h, std::uint64_t& owningId, std::uint8_t& undefMask,
                                bool& isMemoryless, bool& isDepthStencil) const noexcept override {
    const auto* info = findInfo(h.value);
    if (!info || info->isTexture || info->isQuery) return false;
    owningId = info->meta.owningId;
    undefMask = info->meta.undefMask;
    isMemoryless = info->meta.isMemoryless;
    isDepthStencil = info->meta.isDepthStencil;
    return owningId != 0u;
  }
  bool resolveSurfaceRectIsFull(core::Handle h, bool hasRect,
                                const D9CRect& r) const noexcept override {
    if (!hasRect) return true;
    const auto* info = findInfo(h.value);
    if (!info) return false;
    return r.left == 0 && r.top == 0 && static_cast<std::uint32_t>(r.right) == info->meta.width &&
           static_cast<std::uint32_t>(r.bottom) == info->meta.height;
  }
  std::uint64_t resolveSurfaceSubresourceMask(core::Handle h) const noexcept override {
    const auto* info = findInfo(h.value);
    return info ? info->meta.subMask : 0u;
  }
  bool resolveQueryIsOcclusion(core::Handle q) const noexcept override {
    const auto* info = findInfo(q.value);
    return info && info->isQuery && info->isOcclusionQuery;
  }
  bool resolveSurfaceIsMsaa(core::Handle h) const override {
    const auto* info = findInfo(h.value);
    return info && info->meta.isMsaa;
  }
  bool resolveSurfaceIsDiscardable(core::Handle h) const override {
    const auto* info = findInfo(h.value);
    return info && info->meta.isDiscardable;
  }
  std::uint8_t resolveSurfaceCrossFrameDiscardMask(core::Handle h) const override {
    return resolveSurfaceIsDiscardable(h) ? static_cast<std::uint8_t>(6u) : 0u;
  }
  std::uint32_t resolveSampledTextureMask(const DirectEncodeState& state) override {
    return state.nonNullTextureMask;
  }
  std::uint32_t resolveSampledTextureMaskForShaders(core::Handle, core::Handle ps,
                                                    std::uint32_t) override {
    // PS handle 902 = consumer reading slot 0; 901 = shadow/opaque writer reading nothing.
    return (ps.value == 902u) ? 1u : 0u;
  }
  PendingClearEligibilityInput resolveAttachmentClearFacts(const std::array<core::Handle, 4>& rts,
                                                           core::Handle ds,
                                                           std::uint32_t clearFlags,
                                                           const D9CViewport& vp, const D9CRect& sc,
                                                           bool scEn) const override {
    PendingClearEligibilityInput f{};
    f.requestedAspects = static_cast<std::uint8_t>(clearFlags & 7u);
    std::uint32_t w = 64u, h = 64u;
    bool found = false;
    for (auto rt : rts) {
      if (const auto* info = findInfo(rt.value)) {
        f.backingPresentAspects |= 1u;
        w = info->meta.width;
        h = info->meta.height;
        found = true;
      }
    }
    if (const auto* info = findInfo(ds.value)) {
      if (info->meta.hasDepth) f.backingPresentAspects |= 2u;
      if (info->meta.hasStencil) f.backingPresentAspects |= 4u;
      if (!found) {
        w = info->meta.width;
        h = info->meta.height;
      }
    }
    f.viewportCoversAttachment = (vp.x == 0u && vp.y == 0u && vp.width >= w && vp.height >= h);
    f.scissorEnabled = scEn;
    f.scissorCoversAttachment =
        !scEn || (sc.left <= 0 && sc.top <= 0 &&
                  static_cast<std::int64_t>(sc.right) >= static_cast<std::int64_t>(w) &&
                  static_cast<std::int64_t>(sc.bottom) >= static_cast<std::int64_t>(h));
    f.preservesUnclearedAspects = true;
    return f;
  }
  bool supportsInPassQueries() const noexcept override { return true; }
  bool hasActiveOcclusionQuery() const noexcept override { return activeOcclusion; }
  bool supportsDeadClearElision() const noexcept override { return true; }
  bool preservesMetal4TablesOnPassOpen() const noexcept override { return true; }
  bool supportsSubpassFusion() const noexcept override { return true; }
  bool resolveSubpassSurfaceMeta(core::Handle surface, SubpassSurfaceMeta& out) const override {
    out = {};
    const auto* info = findInfo(surface.value);
    if (!info || info->isTexture || info->isQuery || info->meta.isDepthStencil ||
        info->meta.isMsaa || info->meta.subMask != 0u)
      return false;
    out = {surface.value, info->meta.owningId, info->meta.width, info->meta.height, 1u, false,
           false};
    return true;
  }
  SubpassDrawFusionCheck inspectSubpassDrawFusion(
      const DirectEncodeState& state, std::uint32_t, const D9CCommandChunkWireDrawHeader&,
      std::span<const DirectWireHandleRef>, std::span<const DirectWireBufferSnapshot>,
      std::span<const std::byte>, std::span<const std::byte>,
      std::span<const std::uint64_t> earlierWrittenOwningIds, std::uint32_t, std::uint32_t,
      std::span<const DirectInStreamUpload> = {}) override {
    SubpassDrawFusionCheck chk{};
    if (state.renderStates[core::RS_SRGB_WRITE_ENABLE] != 0u || !state.textures[0]) return chk;
    const std::uint64_t tid = resolveSampledTextureOwningId(state.textures[0]);
    for (std::uint64_t ew : earlierWrittenOwningIds) {
      if (ew == tid) {
        chk.eligible = true;
        chk.tileInputCount = 1u;
        chk.tileInputSamplers[0] = 0u;
        chk.tileInputOwningIds[0] = tid;
        return chk;
      }
    }
    return chk;
  }
  std::uint8_t computeFullscreenOpaqueOverwriteMask(
      const DirectEncodeState& s, std::uint32_t recordType, const D9CCommandChunkWireDrawHeader& dr,
      std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
      const PendingClearState* pendingClear,
      std::span<const DirectInStreamUpload> pendingUploads = {}) override {
    return computeFullscreenOpaqueOverwriteMaskWithWitness(s, recordType, dr, bufferSnapshots,
                                                           upVertexBytes, upIndexBytes,
                                                           pendingClear, nullptr, pendingUploads);
  }
  std::uint8_t computeFullscreenOpaqueOverwriteMaskWithWitness(
      const DirectEncodeState& s, std::uint32_t, const D9CCommandChunkWireDrawHeader& dr,
      std::span<const DirectWireBufferSnapshot>, std::span<const std::byte>,
      std::span<const std::byte>, const PendingClearState* pendingClear,
      TbdrFullscreenWitness* outWitness, std::span<const DirectInStreamUpload> = {}) override {
    if (outWitness) *outWitness = {};
    if (dr.flags != 0xf5u || !s.renderTargets[0]) return 0u;
    if (pendingClear && (pendingClear->aspects & 1u) != 0u) return 0u;
    const auto* info = findInfo(s.renderTargets[0].value);
    if (!info || info->isTexture || info->isQuery || info->meta.isDepthStencil) return 0u;
    const std::uint32_t rtW = info->meta.width;
    const std::uint32_t rtH = info->meta.height;
    if (rtW == 0u || rtH == 0u) return 0u;
    const std::uint32_t cullMode = s.renderStates[core::RS_CULL_MODE];
    const bool stateEligible = generated::tbdrDrawFullscreenStateEligible(
        s.renderStates[core::RS_ALPHA_TEST_ENABLE], s.renderStates[core::RS_ALPHA_FUNC],
        s.renderStates[core::RS_STENCIL_ENABLE], s.renderStates[core::RS_STENCIL_FUNC],
        s.renderStates[core::RS_TWO_SIDED_STENCIL_MODE], s.renderStates[core::RS_STENCIL_CCW_FUNC],
        cullMode, s.renderStates[core::RS_CLIP_PLANE_ENABLE], s.renderStates[core::RS_FILL_MODE],
        s.renderStates[core::RS_Z_ENABLE], s.renderStates[core::RS_Z_FUNC]);
    if (!stateEligible) return 0u;
    const bool blendOpaque = blendIsOpaqueOverwrite(
        s.renderStates[core::RS_ALPHABLEND_ENABLE], s.renderStates[core::RS_SRC_BLEND],
        s.renderStates[core::RS_DEST_BLEND], s.renderStates[core::RS_BLEND_OP],
        s.renderStates[core::RS_SEPARATE_ALPHA_BLEND_ENABLE],
        s.renderStates[core::RS_SRC_BLEND_ALPHA], s.renderStates[core::RS_DEST_BLEND_ALPHA],
        s.renderStates[core::RS_BLEND_OP_ALPHA]);
    if (!blendOpaque) return 0u;
    if (s.viewport.x != 0u || s.viewport.y != 0u || s.viewport.width < rtW ||
        s.viewport.height < rtH) {
      return 0u;
    }
    if (s.renderStates[core::RS_SCISSOR_TEST_ENABLE] != 0u &&
        (s.scissorRect.left > 0 || s.scissorRect.top > 0 ||
         s.scissorRect.right < static_cast<std::int32_t>(rtW) ||
         s.scissorRect.bottom < static_cast<std::int32_t>(rtH))) {
      return 0u;
    }
    const std::uint8_t colMask = generated::tbdrDrawFullscreenColorMask(
        stateEligible, blendOpaque, 1u, s.renderStates[core::RS_COLOR_WRITE_ENABLE],
        s.renderStates[core::RS_COLOR_WRITE_ENABLE1], s.renderStates[core::RS_COLOR_WRITE_ENABLE2],
        s.renderStates[core::RS_COLOR_WRITE_ENABLE3], 1u);
    if (colMask != 1u) return 0u;
    std::array<std::array<float, 2>, 4> quad{{{0.0f, 0.0f},
                                              {static_cast<float>(rtW), 0.0f},
                                              {0.0f, static_cast<float>(rtH)},
                                              {static_cast<float>(rtW), static_cast<float>(rtH)}}};
    if (cullMode == 2u) std::swap(quad[1], quad[2]);
    if (!isFullscreenRectCoveredByPixels(quad, true, rtW, rtH, cullMode)) return 0u;
    if (outWitness) {
      TbdrFullscreenWitness fw{};
      fw.alphaTestEnable = s.renderStates[core::RS_ALPHA_TEST_ENABLE];
      fw.alphaFunc = s.renderStates[core::RS_ALPHA_FUNC];
      fw.stencilEnable = s.renderStates[core::RS_STENCIL_ENABLE];
      fw.stencilFunc = s.renderStates[core::RS_STENCIL_FUNC];
      fw.twoSided = s.renderStates[core::RS_TWO_SIDED_STENCIL_MODE];
      fw.stencilCcwFunc = s.renderStates[core::RS_STENCIL_CCW_FUNC];
      fw.clipPlaneEnable = s.renderStates[core::RS_CLIP_PLANE_ENABLE];
      fw.fillMode = s.renderStates[core::RS_FILL_MODE];
      fw.cullMode = cullMode;
      fw.zEnable = s.renderStates[core::RS_Z_ENABLE];
      fw.zWriteEnable = s.renderStates[core::RS_Z_WRITE_ENABLE];
      fw.zFunc = s.renderStates[core::RS_Z_FUNC];
      fw.blendEnable = s.renderStates[core::RS_ALPHABLEND_ENABLE];
      fw.srcBlend = s.renderStates[core::RS_SRC_BLEND];
      fw.dstBlend = s.renderStates[core::RS_DEST_BLEND];
      fw.blendOp = s.renderStates[core::RS_BLEND_OP];
      fw.sepAlpha = s.renderStates[core::RS_SEPARATE_ALPHA_BLEND_ENABLE];
      fw.srcBlendAlpha = s.renderStates[core::RS_SRC_BLEND_ALPHA];
      fw.dstBlendAlpha = s.renderStates[core::RS_DEST_BLEND_ALPHA];
      fw.blendOpAlpha = s.renderStates[core::RS_BLEND_OP_ALPHA];
      fw.cwe = {s.renderStates[core::RS_COLOR_WRITE_ENABLE],
                s.renderStates[core::RS_COLOR_WRITE_ENABLE1],
                s.renderStates[core::RS_COLOR_WRITE_ENABLE2],
                s.renderStates[core::RS_COLOR_WRITE_ENABLE3]};
      fw.psUsesDiscard = false;
      fw.psWrittenMask = 1u;
      fw.vsPassThroughOrPosT = true;
      fw.hasDepth = false;
      fw.rtW = rtW;
      fw.rtH = rtH;
      fw.vpX = s.viewport.x;
      fw.vpY = s.viewport.y;
      fw.vpW = s.viewport.width;
      fw.vpH = s.viewport.height;
      fw.scEnable = s.renderStates[core::RS_SCISSOR_TEST_ENABLE];
      fw.scLeft = s.scissorRect.left;
      fw.scTop = s.scissorRect.top;
      fw.scRight = s.scissorRect.right;
      fw.scBottom = s.scissorRect.bottom;
      fw.isStrip = true;
      if (populateTbdrWitnessPts(fw, quad)) {
        fw.valid = true;
        *outWitness = fw;
      }
    }
    return 1u;
  }
  bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                      const PendingClearState* pendingClear, ActivePassWriteTextures& writesOut,
                      std::uint8_t eagerDiscardAspects, bool deferDsStore) override {
    PassDagHints h{};
    h.dsDiscardMask = eagerDiscardAspects;
    h.deferDsStore = deferDsStore;
    OpenedPassAttachments att{};
    return openRenderPassWithHints(rts, ds, pendingClear, writesOut, h, att);
  }
  bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                               const PendingClearState* pendingClear,
                               ActivePassWriteTextures& writesOut, const PassDagHints& hints,
                               OpenedPassAttachments& attached) override {
    writesOut = {};
    attached = {};
    if (passOpen) return false;
    std::uint8_t presentColorMask = 0u, clearedColorMask = 0u;
    for (std::size_t i = 0u; i < 4u; ++i) {
      if (!rts[i]) continue;
      const auto* info = findInfo(rts[i].value);
      if (!info) continue;
      presentColorMask |= static_cast<std::uint8_t>(1u << i);
      if (pendingClear && (pendingClear->aspects & 1u) != 0u &&
          pendingClear->renderTargets[i] == rts[i]) {
        clearedColorMask |= static_cast<std::uint8_t>(1u << i);
      }
    }
    const bool willHaveColor =
        ((presentColorMask & (hints.valid ? (hints.colorWrittenMask | clearedColorMask) : 0xfu)) !=
         0u);
    bool dsHasDepth = false, dsHasStencil = false, dsClearD = false, dsClearS = false;
    std::uint8_t dLoad = 1u, dStore = 1u, sLoad = 1u, sStore = 1u;
    activeDepthPending = activeStencilPending = activeStencilUndefAtOpen = false;
    activePassWroteStencil = false;
    activeDsId = 0u;
    if (ds) {
      auto* info = findInfo(ds.value);
      if (!info) return false;
      activeDsId = info->meta.owningId;
      const bool match = pendingClear && pendingClear->depthStencil == ds;
      const bool candClearD = match && (pendingClear->aspects & 2u) != 0u;
      const bool candClearS = match && (pendingClear->aspects & 4u) != 0u;
      const bool omitD =
          info->meta.hasDepth && hints.valid && !hints.passUsesDepth && !candClearD &&
          (willHaveColor || (info->meta.hasStencil && (hints.passUsesStencil || candClearS)));
      if (info->meta.hasDepth && !omitD) {
        dsHasDepth = true;
        dsClearD = candClearD;
        const bool eagerD = (hints.dsDiscardMask & 2u) != 0u;
        activeDepthPending = hints.deferDsStore && !eagerD;
        dLoad = dsClearD
                    ? 2u
                    : (((info->meta.undefMask & 2u) != 0u || hints.depthLoadDontCare) ? 0u : 1u);
        dStore = activeDepthPending ? 2u : (eagerD ? 0u : 1u);
        if (eagerD) ++elidedEvents;
        if (!activeDepthPending) {
          info->meta.undefMask =
              eagerD ? (info->meta.undefMask | 2u) : (info->meta.undefMask & ~2u);
        }
      }
      if (info->meta.hasStencil) {
        const bool omitS =
            hints.valid && !hints.passUsesStencil && !candClearS && (willHaveColor || dsHasDepth);
        if (!omitS) {
          dsHasStencil = true;
          dsClearS = candClearS;
          activeStencilUndefAtOpen = (info->meta.undefMask & 4u) != 0u;
          if (canElideUnwrittenStencil(true, activeStencilUndefAtOpen, dsClearS, hints.valid,
                                       hints.passWritesStencil, hints.openAtChunkEnd)) {
            sLoad = 0u;
            sStore = 0u;
            attached.unwrittenStencilElided = true;
            ++elidedEvents;
            info->meta.undefMask |= 4u;
          } else {
            const bool eagerS = (hints.dsDiscardMask & 4u) != 0u;
            activeStencilPending = hints.deferDsStore && !eagerS;
            sLoad = dsClearS ? 2u : (activeStencilUndefAtOpen ? 0u : 1u);
            sStore = activeStencilPending ? 2u : (eagerS ? 0u : 1u);
            if (eagerS) ++elidedEvents;
            if (!activeStencilPending) {
              info->meta.undefMask =
                  eagerS ? (info->meta.undefMask | 4u) : (info->meta.undefMask & ~4u);
            }
          }
        }
      }
      const bool dsNeedsPriv = (dsHasDepth && (dLoad == 1u || dStore != 0u)) ||
                               (dsHasStencil && (sLoad == 1u || sStore != 0u));
      if (info->meta.isMemoryless && dsNeedsPriv) {
        if (trace) trace->recordPromoteMemoryless(info->meta.owningId);
        info->meta.isMemoryless = false;
      }
      activePassWroteStencil = dsClearS;
      attached.depth = dsHasDepth;
      attached.stencil = dsHasStencil;
      attached.supportedDsMask = static_cast<std::uint8_t>((info->meta.hasDepth ? 2u : 0u) |
                                                           (info->meta.hasStencil ? 4u : 0u));
    }

    const std::uint8_t stripMask =
        computePassColorStripMask(true, hints.valid, presentColorMask, hints.colorWrittenMask,
                                  clearedColorMask, dsHasDepth || dsHasStencil);
    attached.omittedColorMask = stripMask;
    activePhysColorIds.clear();
    activePhysColorHandles.clear();
    activePhysColorLogical.clear();
    activePhysColorEagerStore.clear();
    activeWriteIds.clear();
    activeWriteSubMasks.clear();
    activeReadIds.clear();
    activeColorPendingMask = 0u;
    activeColorResolveMask = 0u;
    std::vector<TbdrM4ColorAttach> trColors;
    std::array<std::uint8_t, 8> lp{255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
    for (std::size_t i = 0u; i < 4u; ++i) {
      if ((presentColorMask & (1u << i)) == 0u || (stripMask & (1u << i)) != 0u) continue;
      auto* info = findInfo(rts[i].value);
      const bool clearing = (clearedColorMask & (1u << i)) != 0u;
      const bool discardC = (hints.colorDiscardMask & (1u << i)) != 0u;
      const bool deferC = !discardC && (!info->meta.isMsaa || !info->meta.isMemoryless) &&
                          ((hints.deferColorStoreMask & (1u << i)) != 0u);
      const bool allowDc =
          ((info->meta.undefMask & 1u) != 0u) || ((hints.colorLoadDontCareMask & (1u << i)) != 0u);
      const std::uint8_t cLoad = clearing ? 2u : (allowDc ? 0u : 1u);
      const std::uint8_t cStore =
          deferC ? 2u : (info->meta.isMsaa ? (discardC ? 3u : 1u) : (discardC ? 0u : 1u));
      if (discardC || cLoad == 0u) ++elidedEvents;
      const bool needPriv = (cLoad == 1u || cStore == 1u || cStore == 2u);
      if (info->meta.isMemoryless && needPriv) {
        if (trace) trace->recordPromoteMemoryless(info->meta.owningId);
        info->meta.isMemoryless = false;
      }
      if (info->meta.isMsaa) activeColorResolveMask |= static_cast<std::uint8_t>(1u << i);
      if (deferC) {
        activeColorPendingMask |= static_cast<std::uint8_t>(1u << i);
      } else {
        info->meta.undefMask = (cStore == 0u || cStore == 3u) ? (info->meta.undefMask | 1u)
                                                              : (info->meta.undefMask & ~1u);
      }
      const std::uint8_t pIdx = static_cast<std::uint8_t>(activePhysColorIds.size());
      lp[i] = pIdx;
      activePhysColorIds.push_back(info->meta.owningId);
      activePhysColorHandles.push_back(rts[i].value);
      activePhysColorLogical.push_back(static_cast<std::uint8_t>(i));
      activePhysColorEagerStore.push_back(cStore);
      activeWriteIds.push_back(info->meta.owningId);
      activeWriteSubMasks.push_back(info->meta.subMask ? info->meta.subMask
                                                       : CbHazardTracker::kAllSubresourcesMask);
      writesOut.owningTextures[writesOut.count++] = info->meta.owningId;
      trColors.push_back({info->meta.owningId, cLoad, cStore,
                          clearing && pendingClear ? pendingClear->colorClearOpId : 0u,
                          clearing && pendingClear ? pendingClear->colorARGB : 0u,
                          info->meta.isMemoryless, info->meta.subMask,
                          info->meta.isMsaa ? info->meta.owningId : 0u});
    }
    if (dsHasDepth || dsHasStencil) {
      if (writesOut.count < writesOut.owningTextures.size()) {
        writesOut.owningTextures[writesOut.count++] = activeDsId;
      }
      const bool dsWritten =
          dsClearD || dsClearS || !hints.valid || hints.passWritesDepth || hints.passWritesStencil;
      if (dsWritten) {
        const auto* dsInfo = findInfo(ds.value);
        activeWriteIds.push_back(activeDsId);
        activeWriteSubMasks.push_back((dsInfo && dsInfo->meta.subMask)
                                          ? dsInfo->meta.subMask
                                          : CbHazardTracker::kAllSubresourcesMask);
      } else {
        activeReadIds.push_back(activeDsId);
      }
    }
    for (std::uint8_t k = 0u; k < hints.sampledTexCount && k < hints.sampledTexIds.size(); ++k) {
      activeReadIds.push_back(hints.sampledTexIds[k]);
    }
    const auto plan = tracker.planRenderPass(activeWriteIds, activeReadIds,
                                             !hints.valid || hints.readsAllTextures,
                                             hints.hasVertexSampledTex, activeWriteSubMasks);
    emitBarrierPlan(plan);
    TbdrM4DsAttach trDs{};
    activeDsHasDepth = dsHasDepth;
    activeDsHasStencil = dsHasStencil;
    activeDepthEagerStore = dStore;
    activeStencilEagerStore = sStore;
    if (dsHasDepth || dsHasStencil) {
      const auto* info = findInfo(ds.value);
      trDs = {activeDsId,
              dsHasDepth,
              dLoad,
              dStore,
              dsClearD && pendingClear ? pendingClear->depthClearOpId : 0u,
              dsClearD && pendingClear ? std::bit_cast<std::uint32_t>(pendingClear->z) : 0u,
              dsHasStencil,
              sLoad,
              sStore,
              dsClearS && pendingClear ? pendingClear->stencilClearOpId : 0u,
              dsClearS && pendingClear ? (pendingClear->stencil & 0xffu) : 0u,
              info ? info->meta.isMemoryless : false,
              info ? info->meta.subMask : 0u};
    }
    if (trace) trace->recordOpenPass(std::move(trColors), dsHasDepth || dsHasStencil, trDs, lp);
    attached.eagerColorMask = hints.colorDiscardMask;
    attached.pendingColorMask = activeColorPendingMask;
    passOpen = true;
    fusedActive = false;
    activeTileReadIds.clear();
    activeShaderTileInputs.clear();
    activeFusedSamplerMask = 0u;
    return true;
  }
  bool openFusedSubpassRenderPass(
      const MultiSubpassFusionPlan& plan,
      const std::array<std::optional<PendingClearState>, kMaxFusedSubpasses>& stageClears,
      core::Handle sharedDs, const PassDagHints& mergedHints, ActivePassWriteTextures& writesOut,
      bool& outStencilAttached, bool* outDepthAttached) override {
    writesOut = {};
    outStencilAttached = false;
    if (outDepthAttached) *outDepthAttached = false;
    if (passOpen || !plan.eligible) return false;
    activePhysColorIds.clear();
    activePhysColorHandles.clear();
    activePhysColorLogical.clear();
    activePhysColorEagerStore.clear();
    activeWriteIds.clear();
    activeWriteSubMasks.clear();
    activeReadIds.clear();
    std::vector<TbdrM4ColorAttach> trColors;
    for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
      auto* info = findInfo(plan.physicalRtHandles[p]);
      if (!info) return false;
      bool clearing = false;
      std::uint32_t cTag = 0u;
      std::uint64_t cOp = 0u;
      for (std::uint8_t sp = 0u; sp < plan.stageCount; ++sp) {
        bool writtenHere = false;
        for (std::uint8_t l = 0u; l < 4u; ++l) {
          if (plan.logicalToPhysical[sp][l] == p) {
            writtenHere = true;
            if (stageClears[sp].has_value() && (stageClears[sp]->aspects & 1u) != 0u &&
                stageClears[sp]->renderTargets[l].value == plan.physicalRtHandles[p]) {
              clearing = true;
              cTag = stageClears[sp]->colorARGB;
              cOp = stageClears[sp]->colorClearOpId;
            }
            break;
          }
        }
        if (writtenHere) break;
      }
      const bool elided =
          ((plan.elidedStorePhysicalMask & (1u << p)) != 0u) || !plan.physicalLiveAfterChain[p];
      const bool allowDc = ((info->meta.undefMask & 1u) != 0u) ||
                           ((mergedHints.colorLoadDontCareMask & (1u << p)) != 0u);
      const std::uint8_t cLoad = clearing ? 2u : (allowDc ? 0u : 1u);
      const std::uint8_t cStore = elided ? 0u : 1u;
      if (elided) ++elidedEvents;
      if (info->meta.isMemoryless && (cLoad == 1u || cStore == 1u)) {
        if (trace) trace->recordPromoteMemoryless(info->meta.owningId);
        info->meta.isMemoryless = false;
      }
      info->meta.undefMask = elided ? (info->meta.undefMask | 1u) : (info->meta.undefMask & ~1u);
      activePhysColorIds.push_back(info->meta.owningId);
      activePhysColorHandles.push_back(plan.physicalRtHandles[p]);
      activePhysColorLogical.push_back(0u);
      activePhysColorEagerStore.push_back(cStore);
      activeWriteIds.push_back(info->meta.owningId);
      activeWriteSubMasks.push_back(info->meta.subMask ? info->meta.subMask
                                                       : CbHazardTracker::kAllSubresourcesMask);
      trColors.push_back({info->meta.owningId, cLoad, cStore, cOp, cTag, info->meta.isMemoryless,
                          info->meta.subMask});
    }
    for (std::uint8_t k = 0u; k < mergedHints.sampledTexCount; ++k) {
      const std::uint64_t tid = mergedHints.sampledTexIds[k];
      if (std::find(activePhysColorIds.begin(), activePhysColorIds.end(), tid) ==
          activePhysColorIds.end()) {
        activeReadIds.push_back(tid);
      }
    }
    activeDsId = 0u;
    activeDsHasDepth = activeDsHasStencil = false;
    activeDepthPending = activeStencilPending = false;
    TbdrM4DsAttach trDs{};
    if (sharedDs) {
      auto* info = findInfo(sharedDs.value);
      if (info) {
        activeDsId = info->meta.owningId;
        activeDsHasDepth = info->meta.hasDepth && mergedHints.passUsesDepth;
        activeDsHasStencil = info->meta.hasStencil && mergedHints.passUsesStencil;
        trDs.texId = activeDsId;
        trDs.hasDepth = activeDsHasDepth;
        trDs.hasStencil = activeDsHasStencil;
        trDs.subMask = info->meta.subMask;
        activeDepthEagerStore = (mergedHints.dsDiscardMask & 2u) ? 0u : 1u;
        activeStencilEagerStore = (mergedHints.dsDiscardMask & 4u) ? 0u : 1u;
        trDs.dStore = activeDepthEagerStore;
        trDs.sStore = activeStencilEagerStore;
        if (activeDsHasDepth || activeDsHasStencil) {
          activeWriteIds.push_back(activeDsId);
          activeWriteSubMasks.push_back(info->meta.subMask ? info->meta.subMask
                                                           : CbHazardTracker::kAllSubresourcesMask);
        }
      }
    }
    const auto bPlan =
        tracker.planRenderPass(activeWriteIds, activeReadIds, false, false, activeWriteSubMasks);
    emitBarrierPlan(bPlan);
    std::array<std::uint8_t, 8> lp{255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
    for (std::uint8_t l = 0u; l < 8u; ++l) {
      const std::uint8_t phys = plan.logicalToPhysical[0][l];
      lp[l] = (phys < plan.physicalColorCount) ? phys : 255u;
      if (l < 4u && phys < plan.physicalColorCount &&
          writesOut.count < writesOut.owningTextures.size()) {
        writesOut.owningTextures[writesOut.count++] = activePhysColorIds[phys];
      }
    }
    if (trace) {
      trace->recordOpenPass(std::move(trColors), activeDsHasDepth || activeDsHasStencil, trDs, lp);
    }
    passOpen = true;
    fusedActive = true;
    activeColorPendingMask = 0u;
    activeTileReadIds.clear();
    activeShaderTileInputs.clear();
    activeFusedSamplerMask = 0u;
    outStencilAttached = activeDsHasStencil;
    if (outDepthAttached) *outDepthAttached = activeDsHasDepth;
    return true;
  }
  bool advanceFusedSubpass(
      std::uint8_t sp, const MultiSubpassFusionPlan& plan, const std::array<core::Handle, 4>&,
      const std::array<std::uint8_t, kMaxTileReadsPerSubpass>& tileInputSamplers) override {
    std::array<std::uint8_t, 8> lp{255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
    for (std::uint8_t l = 0u; l < 8u; ++l) {
      const std::uint8_t phys = plan.logicalToPhysical[sp][l];
      lp[l] = (phys < plan.physicalColorCount) ? phys : 255u;
    }
    std::vector<std::uint8_t> tilePhys;
    activeTileReadIds.clear();
    activeShaderTileInputs.clear();
    activeFusedSamplerMask = 0u;
    for (std::uint8_t r = 0u; r < plan.tileReadCount[sp]; ++r) {
      const std::uint8_t logSlot = plan.tileReadLogicalSlot[sp][r];
      const std::uint8_t phys = plan.logicalToPhysical[sp][logSlot];
      if (std::find(tilePhys.begin(), tilePhys.end(), phys) == tilePhys.end()) {
        tilePhys.push_back(phys);
      }
      activeTileReadIds.push_back(plan.physicalOwningIds[phys]);
      activeShaderTileInputs.emplace_back(tileInputSamplers[r], logSlot);
      if (tileInputSamplers[r] < 20u) activeFusedSamplerMask |= (1u << tileInputSamplers[r]);
    }
    if (trace) trace->recordSetSubpassMap(lp, std::move(tilePhys));
    return true;
  }
  void closeRenderPass() override {
    closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Final);
  }
  void closeRenderPassWithDiscard(std::uint8_t discardAspects, std::uint8_t colorDiscardMask,
                                  perf::EncoderSplitReason) override {
    if (!passOpen) return;
    std::vector<std::uint8_t> finalColors(activePhysColorIds.size(), 0u);
    for (std::size_t p = 0u; p < activePhysColorIds.size(); ++p) {
      const std::uint8_t bit = static_cast<std::uint8_t>(1u << activePhysColorLogical[p]);
      if (!fusedActive && (activeColorPendingMask & bit) != 0u) {
        const bool discardC = (colorDiscardMask & bit) != 0u;
        const bool hasRes = (activeColorResolveMask & bit) != 0u;
        finalColors[p] = hasRes ? (discardC ? 3u : 1u) : (discardC ? 0u : 1u);
        if (discardC) ++elidedEvents;
        if (auto* info = findInfo(activePhysColorHandles[p])) {
          info->meta.undefMask =
              discardC ? (info->meta.undefMask | 1u) : (info->meta.undefMask & ~1u);
        }
      } else {
        finalColors[p] = activePhysColorEagerStore[p];
      }
    }
    std::uint8_t finalD = activeDepthEagerStore;
    if (!fusedActive && activeDepthPending) {
      const bool dDisc = (discardAspects & 2u) != 0u;
      finalD = dDisc ? 0u : 1u;
      if (dDisc) ++elidedEvents;
      if (auto* sm = findSurfByOwner(activeDsId)) {
        sm->undefMask = dDisc ? (sm->undefMask | 2u) : (sm->undefMask & ~2u);
      }
    }
    std::uint8_t finalS = activeStencilEagerStore;
    if (!fusedActive && activeStencilPending) {
      const bool unwr =
          canElideDeferredUnwrittenStencil(true, activeStencilUndefAtOpen, activePassWroteStencil);
      const bool sDisc = ((discardAspects & 4u) != 0u) || unwr;
      finalS = sDisc ? 0u : 1u;
      if (sDisc) ++elidedEvents;
      if (auto* sm = findSurfByOwner(activeDsId)) {
        sm->undefMask = sDisc ? (sm->undefMask | 4u) : (sm->undefMask & ~4u);
      }
    }
    if (trace) trace->recordClosePass(std::move(finalColors), finalD, finalS);
    const auto upd = tracker.recordRenderPass(activeWriteIds, activeReadIds, false, false, true,
                                              activeWriteSubMasks);
    emitFenceUpdate(upd);
    passOpen = false;
    fusedActive = false;
    activeTileReadIds.clear();
    activeShaderTileInputs.clear();
    activeFusedSamplerMask = 0u;
  }
  bool emitImmediateClear(const D9CCommandChunkWireClear& clear, std::span<const D9CRect> rects,
                          const std::array<core::Handle, 4>& rts, core::Handle ds,
                          const D9CViewport& vp, const D9CRect& sc, bool scEn) override {
    closeRenderPass();
    const auto facts = resolveAttachmentClearFacts(rts, ds, clear.flags, vp, sc, scEn);
    if (rects.empty() && canCoalescePendingClear(facts)) {
      PendingClearState pending{};
      pending.aspects = static_cast<std::uint8_t>(clear.flags & 7u);
      pending.colorARGB = clear.colorARGB;
      pending.z = clear.z;
      pending.stencil = clear.stencil;
      pending.colorClearOpId = activeOpId;
      pending.depthClearOpId = activeOpId;
      pending.stencilClearOpId = activeOpId;
      pending.renderTargets = rts;
      pending.depthStencil = ds;
      ActivePassWriteTextures writes{};
      PassDagHints h{};
      h.valid = true;
      h.colorWrittenMask = (pending.aspects & 1u) ? 0xfu : 0u;
      h.passUsesDepth = (pending.aspects & 2u) != 0u;
      h.passUsesStencil = (pending.aspects & 4u) != 0u;
      h.passWritesDepth = h.passUsesDepth;
      h.passWritesStencil = h.passUsesStencil;
      h.readsAllTextures = false;
      OpenedPassAttachments att{};
      if (!openRenderPassWithHints((pending.aspects & 1u) ? rts : std::array<core::Handle, 4>{},
                                   (pending.aspects & 6u) ? ds : core::Handle{}, &pending, writes,
                                   h, att))
        return false;
      closeRenderPass();
      return true;
    }
    if (clear.flags & 1u) {
      for (auto rt : rts) {
        auto* info = findInfo(rt.value);
        if (!info) continue;
        if (info->meta.isMemoryless) {
          if (trace) trace->recordPromoteMemoryless(info->meta.owningId);
          info->meta.isMemoryless = false;
        }
        const std::uint64_t wid = info->meta.owningId;
        emitBarrierPlan(tracker.planRenderPass({&wid, 1u}, {}, false, false));
        if (trace) {
          trace->recordOpenPass({{wid, 1u, 1u, 0u, 0u, false, info->meta.subMask}}, false, {},
                                {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
          trace->recordPartialClear(activeOpId, 1u, clear.colorARGB, 0u, 0u);
          trace->recordClosePass({1u}, 0u, 0u);
        }
        emitFenceUpdate(tracker.recordRenderPass({&wid, 1u}, {}, false, false, true));
        info->meta.undefMask &= ~1u;
      }
    }
    if (auto* info = findInfo(ds.value); info && info->meta.isDepthStencil) {
      const bool wD = info->meta.hasDepth && (clear.flags & 2u) != 0u;
      const bool wS = info->meta.hasStencil && (clear.flags & 4u) != 0u;
      if (wD || wS) {
        if (info->meta.isMemoryless) {
          if (trace) trace->recordPromoteMemoryless(info->meta.owningId);
          info->meta.isMemoryless = false;
        }
        const std::uint64_t wid = info->meta.owningId;
        emitBarrierPlan(tracker.planRenderPass({&wid, 1u}, {}, false, false));
        if (trace) {
          TbdrM4DsAttach trDs{};
          trDs.texId = wid;
          trDs.hasDepth = info->meta.hasDepth;
          trDs.dLoad = 1u;
          trDs.dStore = 1u;
          trDs.hasStencil = info->meta.hasStencil;
          trDs.sLoad = 1u;
          trDs.sStore = 1u;
          trDs.subMask = info->meta.subMask;
          trace->recordOpenPass({}, true, trDs, {255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
          trace->recordPartialClear(activeOpId,
                                    static_cast<std::uint8_t>((wD ? 2u : 0u) | (wS ? 4u : 0u)), 0u,
                                    std::bit_cast<std::uint32_t>(clear.z), clear.stencil & 0xffu);
          trace->recordClosePass({}, info->meta.hasDepth ? 1u : 0u,
                                 info->meta.hasStencil ? 1u : 0u);
        }
        emitFenceUpdate(tracker.recordRenderPass({&wid, 1u}, {}, false, false, true));
        if (wD) info->meta.undefMask &= ~2u;
        if (wS) info->meta.undefMask &= ~4u;
      }
    }
    return true;
  }
  bool flushDirtyBindingsAndDraw(DirectEncodeState& s, std::uint32_t recType,
                                 const D9CCommandChunkWireDrawHeader& dr,
                                 std::span<const DirectWireHandleRef>,
                                 std::span<const DirectWireBufferSnapshot> snaps,
                                 const DirectUpData& up) override {
    if (!passOpen) return false;
    if (s.viewport.width == 0u || s.viewport.height == 0u) return true;
    std::array<std::uint64_t, 4> rtIds{};
    for (std::size_t i = 0u; i < 4u; ++i) {
      rtIds[i] = s.renderTargets[i] ? resolveOwningTextureId(s.renderTargets[i]) : 0u;
    }
    const std::uint8_t attDs =
        static_cast<std::uint8_t>((activeDsHasDepth ? 2u : 0u) | (activeDsHasStencil ? 4u : 0u));
    const auto access = computeTracedDrawAccess(s, attDs, rtIds);
    if (access.writesStencil) activePassWroteStencil = true;
    const std::uint8_t fo =
        computeFullscreenOpaqueOverwriteMask(s, recType, dr, snaps, up.vertex, up.index, nullptr);
    std::vector<TbdrSubSampleRef> ext;
    std::uint32_t m = s.nonNullTextureMask & resolveSampledTextureMask(s);
    if (fusedActive) m &= ~activeFusedSamplerMask;
    while (m != 0u) {
      const unsigned slot = static_cast<unsigned>(std::countr_zero(m));
      m &= m - 1u;
      if (!s.textures[slot]) continue;
      const std::uint64_t tid = resolveSampledTextureOwningId(s.textures[slot]);
      if (tid == 0u) continue;
      emitBarrierPlan(tracker.planDrawSampledTexture(tid, slot >= 16u));
      tracker.recordActivePassSampledTexture(tid, slot >= 16u, true);
      ext.push_back({tid, resolveSampledTextureAspect(s.textures[slot]), 0u});
    }
    if (trace) {
      trace->recordDraw(activeOpId, access, static_cast<std::uint8_t>(fo & 0xfu),
                        (fo & 0x10u) != 0u, false, std::move(ext), activeTileReadIds,
                        activeOcclusion, activeShaderTileInputs, true);
    }
    return true;
  }
  bool emitSurfaceOp(std::uint32_t, std::span<const std::byte>,
                     std::span<const DirectWireHandleRef>,
                     const DirectUpdateTextureDirtySnapshot* = nullptr) override {
    return true;
  }
  bool emitQueryIssue(std::span<const std::byte> pay, std::span<const DirectWireHandleRef> handles,
                      std::uint64_t) override {
    if (pay.size() < sizeof(D9CCommandChunkWireQueryIssue)) return false;
    D9CCommandChunkWireQueryIssue q{};
    std::memcpy(&q, pay.data(), sizeof(q));
    if (q.queryHandleIndex < handles.size() &&
        resolveQueryIsOcclusion(handles[q.queryHandleIndex].handle)) {
      if (q.flags & 2u)
        activeOcclusion = true;
      else if (q.flags & 1u)
        activeOcclusion = false;
    }
    if (trace) trace->recordQuery(activeOpId);
    return true;
  }
  InPassQueryResult tryEmitInPassQueryIssue(std::span<const std::byte> pay,
                                            std::span<const DirectWireHandleRef> handles,
                                            std::uint64_t seq) override {
    return emitQueryIssue(pay, handles, seq) ? InPassQueryResult::Handled
                                             : InPassQueryResult::Failed;
  }
  bool emitReadback(std::span<const std::byte> pay,
                    std::span<const DirectWireHandleRef> handles) override {
    if (passOpen || pay.size() < sizeof(D9CCommandChunkWireReadback)) return false;
    D9CCommandChunkWireReadback rb{};
    std::memcpy(&rb, pay.data(), sizeof(rb));
    const core::Handle srcH = handles[rb.srcHandleIndex].handle;
    const std::uint64_t srcId = resolveOwningTextureId(srcH);
    const std::uint64_t srcSm = resolveSurfaceSubresourceMask(srcH);
    emitBarrierPlan(tracker.planBlit(srcId, 0u));
    if (trace) trace->recordReadback(activeOpId, srcId, tbdrFirstSubBit(srcSm), srcSm);
    return true;
  }
  bool emitPresentTail(std::span<const std::byte> pay, std::span<const DirectWireHandleRef> handles,
                       std::uint64_t, std::uint64_t) override {
    if (passOpen || pay.size() < sizeof(D9CCommandChunkWirePresent)) return false;
    D9CCommandChunkWirePresent pr{};
    std::memcpy(&pr, pay.data(), sizeof(pr));
    stagedPresentOpId = activeOpId;
    const core::Handle srcH = (pr.sourceHandleIndex < handles.size())
                                  ? handles[pr.sourceHandleIndex].handle
                                  : core::Handle{};
    stagedPresentSrcId = srcH ? resolveOwningTextureId(srcH) : 0u;
    stagedPresentSrcSubMask = srcH ? resolveSurfaceSubresourceMask(srcH) : 0u;
    stagedPresentPending = true;
    return true;
  }
  void notifyPresentDiscard(core::Handle autoDs, bool discardBb, bool discardDs) override {
    stagedPresentAutoDs = autoDs ? resolveOwningTextureId(autoDs) : 0u;
    stagedPresentDiscardBb = discardBb;
    stagedPresentDiscardDs = discardDs;
  }
  bool commitSubCommandBuffer(bool tail, std::uint64_t, bool, std::uint64_t) override {
    if (tail && stagedPresentPending) {
      if (stagedPresentSrcId != 0u) {
        emitBarrierPlan(tracker.planBlit(stagedPresentSrcId, 0u));
      }
      if (trace) {
        trace->recordPresent(stagedPresentOpId, stagedPresentSrcId, stagedPresentAutoDs,
                             stagedPresentDiscardBb, stagedPresentDiscardDs,
                             tbdrFirstSubBit(stagedPresentSrcSubMask), stagedPresentSrcSubMask);
      }
      stagedPresentPending = false;
    }
    return true;
  }
  bool drainCommittedPrefixFence() override { return true; }
};

struct E2eChunkBuilder {
  std::vector<D9CCommandChunkWireRecordHeader> recs;
  std::vector<DirectWireHandleRef> handles;
  std::vector<std::byte> payload;

  template <class T>
  static void pushPod(std::vector<std::byte>& dst, const T& val) {
    const std::size_t off = dst.size();
    dst.resize(off + sizeof(val));
    std::memcpy(dst.data() + off, &val, sizeof(val));
  }
  struct Sec {
    std::uint16_t kind;
    std::uint16_t width;
    std::uint32_t count;
    std::vector<std::byte> bytes;
  };
  template <class T>
  static Sec sec(std::uint16_t kind, const T& val) {
    Sec s{kind, static_cast<std::uint16_t>(sizeof(T)), 1u, {}};
    pushPod(s.bytes, val);
    return s;
  }
  void addRec(std::uint32_t op, const std::vector<std::byte>& pay) {
    while (payload.size() % 8u != 0u)
      payload.push_back(std::byte{});
    D9CCommandChunkWireRecordHeader r{};
    r.type = op;
    r.payloadOffset = static_cast<std::uint32_t>(payload.size());
    r.payloadSize = static_cast<std::uint32_t>(pay.size());
    recs.push_back(r);
    payload.insert(payload.end(), pay.begin(), pay.end());
  }
  void addStateOrDraw(bool isDraw, std::vector<Sec> secs, std::uint32_t flags = 0u) {
    std::sort(secs.begin(), secs.end(), [](const Sec& a, const Sec& b) { return a.kind < b.kind; });
    D9CCommandChunkWireDrawHeader h{};
    h.flags = flags;
    h.primitiveType = 4u;
    h.primitiveCount = 1u;
    h.sectionCount = static_cast<std::uint32_t>(secs.size());
    h.sectionTableOffset = sizeof(h);
    h.sectionPayloadOffset = static_cast<std::uint32_t>(
        sizeof(h) + secs.size() * sizeof(D9CCommandChunkWireSectionDesc));
    std::vector<std::byte> out;
    pushPod(out, h);
    out.resize(h.sectionPayloadOffset);
    for (std::size_t i = 0u; i < secs.size(); ++i) {
      while (out.size() % 4u != 0u)
        out.push_back(std::byte{});
      D9CCommandChunkWireSectionDesc d{secs[i].kind, secs[i].width, secs[i].count,
                                       static_cast<std::uint32_t>(out.size()),
                                       static_cast<std::uint32_t>(secs[i].bytes.size())};
      std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
      out.insert(out.end(), secs[i].bytes.begin(), secs[i].bytes.end());
    }
    addRec(isDraw ? D9C_COMMAND_RECORD_DRAW_PRIMITIVE : D9C_COMMAND_RECORD_APPLY_STATE, out);
  }
  void addClear(std::uint32_t flags, std::uint32_t argb, float z = 1.0f, std::uint32_t st = 0u,
                bool partial = false) {
    D9CCommandChunkWireClear cl{};
    cl.flags = flags;
    cl.colorARGB = argb;
    cl.z = z;
    cl.stencil = st;
    cl.rectCount = partial ? 1u : 0u;
    cl.rectOffset = sizeof(cl);
    std::vector<std::byte> pay;
    pushPod(pay, cl);
    if (partial) {
      D9CRect r{0, 0, 16, 16};
      pushPod(pay, r);
    }
    addRec(D9C_COMMAND_RECORD_CLEAR, pay);
  }
  std::vector<std::byte> finish() const {
    const std::uint32_t recOff = sizeof(D9CCommandChunkWireHeader);
    const std::uint32_t hOff =
        recOff + static_cast<std::uint32_t>(recs.size() * sizeof(D9CCommandChunkWireRecordHeader));
    const std::uint32_t pOff =
        hOff +
        static_cast<std::uint32_t>(handles.size() * D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE);
    D9CCommandChunkWireHeader hdr{};
    hdr.version = D9C_COMMAND_CHUNK_WIRE_VERSION;
    hdr.headerSize = sizeof(hdr);
    hdr.recordHeaderSize = sizeof(D9CCommandChunkWireRecordHeader);
    hdr.handleEntrySize = D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE;
    hdr.recordTableOffset = recOff;
    hdr.recordCount = static_cast<std::uint32_t>(recs.size());
    hdr.handleTableOffset = hOff;
    hdr.handleCount = static_cast<std::uint32_t>(handles.size());
    hdr.payloadArenaOffset = pOff;
    hdr.payloadArenaSize = static_cast<std::uint32_t>(payload.size());
    std::vector<std::byte> slab(pOff + payload.size());
    std::memcpy(slab.data(), &hdr, sizeof(hdr));
    if (!recs.empty()) {
      std::memcpy(slab.data() + recOff, recs.data(),
                  recs.size() * sizeof(D9CCommandChunkWireRecordHeader));
    }
    for (std::size_t i = 0u; i < handles.size(); ++i) {
      D9CCommandChunkWireHandleEntry entry{};
      entry.kind = handles[i].kind;
      entry.generation = handles[i].generation;
      entry.objectId = handles[i].objectId;
      std::memcpy(slab.data() + hOff + i * D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE, &entry,
                  sizeof(entry));
    }
    if (!payload.empty()) {
      std::memcpy(slab.data() + pOff, payload.data(), payload.size());
    }
    return slab;
  }
};

std::uint32_t runE2eLoweringMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  CertifyingFakeMetal4BackendOps ops{};
  // Handles: 0=RT0(10), 1=RT0_tex(10), 2=RT1(20), 3=RT1_tex(20), 4=DS0(30), 5=DS0_tex(30),
  //          6=RT2_MSAA_ML(40), 7=Q0(occ), 8=Q1(ev), 9=PS_opaque(901), 10=PS_cons(902)
  const bool useMlMsaa = ((cmd.flags & 8u) != 0u);
  const bool useShadowReorder = ((cmd.flags & 1u) != 0u) || ((cmd.seed & 3u) == 0u);
  const bool useFusion = ((cmd.flags & 2u) != 0u) || ((cmd.seed & 3u) == 1u);
  const bool useRuleHAndDeadDraw = ((cmd.flags & 4u) != 0u) || ((cmd.seed & 3u) == 2u);
  const bool usePresent = ((cmd.flags & 16u) != 0u);
  const bool useDisjointSubres = !useFusion && !useShadowReorder && !useMlMsaa &&
                                 (((cmd.aux & 3u) == 3u) || ((cmd.seed & 7u) == 7u));
  const bool usePartialClear = !useFusion && !useDisjointSubres && (rng.nextU32(4u) == 0u);

  ops.registerHandle(
      2u,
      {{10u, 64u, 64u, false, false, false, useMlMsaa, useMlMsaa, false, 1u}, false, false, false});
  ops.registerHandle(
      3u, {{10u, 64u, 64u, false, false, false, false, false, false, 0u}, true, false, false});
  ops.registerHandle(
      4u, {{20u, 64u, 64u, false, false, false, false, false, false, 1u}, false, false, false});
  ops.registerHandle(
      5u, {{20u, 64u, 64u, false, false, false, false, false, false, 0u}, true, false, false});
  ops.registerHandle(
      6u, {{30u, 64u, 64u, true, true, true, false, false, false, 6u}, false, false, false});
  ops.registerHandle(
      7u, {{30u, 64u, 64u, true, true, false, false, false, false, 0u}, true, false, false});
  ops.registerHandle(
      8u, {{50u, 64u, 64u, false, false, false, false, false, false, 1u}, false, false, false});
  ops.registerHandle(
      10u,
      {{60u, 64u, 64u, false, false, false, false, false, false, 1u, 1ull}, false, false, false});
  ops.registerHandle(
      11u,
      {{60u, 64u, 64u, false, false, false, false, false, false, 1u, 2ull}, false, false, false});
  ops.registerHandle(
      12u,
      {{60u, 64u, 64u, false, false, false, false, false, false, 0u, 0ull}, true, false, false});
  ops.registerHandle(901u, {{0u}, false, false, false});
  ops.registerHandle(902u, {{0u}, false, false, false});
  ops.registerHandle(950u, {{0u}, false, true, true});
  ops.registerHandle(951u, {{0u}, false, true, false});

  E2eChunkBuilder b{};
  b.handles = {
      {core::Handle{2u}, D9C_CHUNK_HANDLE_KIND_SURFACE, 2u, 1u},
      {core::Handle{3u}, D9C_CHUNK_HANDLE_KIND_TEXTURE, 3u, 1u},
      {core::Handle{4u}, D9C_CHUNK_HANDLE_KIND_SURFACE, 4u, 1u},
      {core::Handle{5u}, D9C_CHUNK_HANDLE_KIND_TEXTURE, 5u, 1u},
      {core::Handle{6u}, D9C_CHUNK_HANDLE_KIND_SURFACE, 6u, 1u},
      {core::Handle{7u}, D9C_CHUNK_HANDLE_KIND_TEXTURE, 7u, 1u},
      {core::Handle{8u}, D9C_CHUNK_HANDLE_KIND_SURFACE, 8u, 1u},
      {core::Handle{901u}, D9C_CHUNK_HANDLE_KIND_SHADER, 901u, 1u},
      {core::Handle{902u}, D9C_CHUNK_HANDLE_KIND_SHADER, 902u, 1u},
      {core::Handle{950u}, D9C_CHUNK_HANDLE_KIND_QUERY, 950u, 1u},
      {core::Handle{951u}, D9C_CHUNK_HANDLE_KIND_QUERY, 951u, 1u},
      {core::Handle{10u}, D9C_CHUNK_HANDLE_KIND_SURFACE, 10u, 1u},
      {core::Handle{11u}, D9C_CHUNK_HANDLE_KIND_SURFACE, 11u, 1u},
      {core::Handle{12u}, D9C_CHUNK_HANDLE_KIND_TEXTURE, 12u, 1u},
  };

  auto rtBind = [](std::uint32_t slot, std::uint32_t idx) {
    return E2eChunkBuilder::sec(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
                                D9CCommandChunkWireRenderTargetBinding{slot, 1u, idx, 0u});
  };
  auto dsBind = [](std::uint32_t idx) {
    return E2eChunkBuilder::sec(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
                                D9CCommandChunkWireDepthStencilBinding{1u, idx});
  };
  auto texBind = [](std::uint32_t slot, std::uint32_t idx) {
    return E2eChunkBuilder::sec(D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                                D9CCommandChunkWireTextureBinding{slot, 1u, idx, 0u});
  };
  auto rs = [](std::uint32_t state, std::uint32_t value) {
    return E2eChunkBuilder::sec(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
                                D9CCommandChunkWireRenderState{state, value});
  };
  auto psBind = [](std::uint32_t idx) {
    return E2eChunkBuilder::sec(D9C_COMMAND_CHUNK_SECTION_SHADER,
                                D9CCommandChunkWireShaderBinding{1u, 1u, idx, 0u});
  };

  if (useFusion && !useMlMsaa) {
    // Pass 1: Clear RT0 (handle 0) -> draw; Pass 2: Read RT0_tex (handle 1) -> write RT1 (handle 2)
    b.addStateOrDraw(false,
                     {rtBind(0u, 0u), dsBind(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX), psBind(7u),
                      rs(core::RS_Z_ENABLE, 0u), rs(core::RS_COLOR_WRITE_ENABLE, 0xfu),
                      rs(core::RS_SRGB_WRITE_ENABLE, 0u)});
    b.addClear(1u, 0xff224466u);
    b.addStateOrDraw(true, {}, 0xf5u);
    b.addStateOrDraw(false, {rtBind(0u, 2u), texBind(0u, 1u), psBind(8u)});
    b.addStateOrDraw(true, {}, 0xf5u);
  } else if (useShadowReorder) {
    // Color pass (RT0) -> Depth-only shadow pass (DS0) -> Consumer reading DS0_tex (RT1)
    b.addStateOrDraw(false,
                     {rtBind(0u, 0u), dsBind(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX), psBind(7u),
                      rs(core::RS_Z_ENABLE, 0u), rs(core::RS_COLOR_WRITE_ENABLE, 0xfu)});
    b.addClear(1u, 0xff102030u);
    b.addStateOrDraw(true, {}, 0xf5u);
    b.addStateOrDraw(false, {rtBind(0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX), dsBind(4u),
                             rs(core::RS_Z_ENABLE, 1u), rs(core::RS_Z_WRITE_ENABLE, 1u),
                             rs(core::RS_COLOR_WRITE_ENABLE, 0u)});
    b.addClear(2u, 0u, 1.0f);
    b.addStateOrDraw(true, {});
    b.addStateOrDraw(
        false, {rtBind(0u, 2u), dsBind(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX), texBind(0u, 5u),
                psBind(8u), rs(core::RS_Z_ENABLE, 0u), rs(core::RS_COLOR_WRITE_ENABLE, 0xfu)});
    b.addStateOrDraw(true, {}, 0xf5u);
  } else if (useDisjointSubres) {
    // Disjoint mip 0 (subMask=1) and mip 1 (subMask=2) on owning texture 60, then read all mips
    b.addStateOrDraw(false,
                     {rtBind(0u, 11u), dsBind(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX), psBind(7u),
                      rs(core::RS_Z_ENABLE, 0u), rs(core::RS_COLOR_WRITE_ENABLE, 0xfu)});
    b.addClear(1u, 0xff445566u);
    b.addStateOrDraw(true, {});
    b.addStateOrDraw(false, {rtBind(0u, 12u)});
    b.addClear(1u, 0xff778899u);
    b.addStateOrDraw(true, {});
    b.addStateOrDraw(false, {rtBind(0u, 2u), texBind(0u, 13u), psBind(8u)});
    b.addStateOrDraw(true, {});
  } else {
    b.addStateOrDraw(false,
                     {rtBind(0u, 0u), dsBind(4u), psBind(7u), rs(core::RS_Z_ENABLE, 1u),
                      rs(core::RS_Z_WRITE_ENABLE, 1u), rs(core::RS_COLOR_WRITE_ENABLE, 0xfu)});
    b.addClear(3u, 0xff335577u, 1.0f, 0u, usePartialClear);
    if (useRuleHAndDeadDraw) {
      b.addStateOrDraw(false, {rtBind(1u, 2u), rs(core::RS_COLOR_WRITE_ENABLE1, 0u)});
      b.addStateOrDraw(true,
                       {rs(core::RS_COLOR_WRITE_ENABLE, 0u), rs(core::RS_Z_WRITE_ENABLE, 0u)});
      b.addStateOrDraw(true,
                       {rs(core::RS_COLOR_WRITE_ENABLE, 0xfu), rs(core::RS_Z_WRITE_ENABLE, 1u)});
    } else {
      b.addStateOrDraw(true, {});
    }
  }
  if (usePresent && !useMlMsaa) {
    D9CCommandChunkWirePresent pr{};
    pr.sourceHandleIndex = 2u;  // RT1
    std::vector<std::byte> pp;
    E2eChunkBuilder::pushPod(pp, pr);
    b.addRec(D9C_COMMAND_RECORD_PRESENT, pp);
  } else if (useMlMsaa) {
    D9CCommandChunkWirePresent pr{};
    pr.sourceHandleIndex = 0u;  // RT0 MSAA ML
    std::vector<std::byte> pp;
    E2eChunkBuilder::pushPod(pp, pr);
    b.addRec(D9C_COMMAND_RECORD_PRESENT, pp);
  } else {
    D9CCommandChunkWireReadback rb{};
    rb.srcHandleIndex = 2u;
    rb.dstHandleIndex = 6u;
    std::vector<std::byte> rp;
    E2eChunkBuilder::pushPod(rp, rb);
    b.addRec(D9C_COMMAND_RECORD_READBACK, rp);
  }

  auto slabBytes = b.finish();
  DirectWireSlabPool pool(1u);
  DirectWireSlab slab;
  if (pool.tryAcquire(slabBytes.size(), slab) != SlabAcquireStatus::Acquired) return 91u;
  std::memcpy(slab.data(), slabBytes.data(), slabBytes.size());

  ValidatedWireChunk chunk{};
  chunk.slab = std::move(slab);
  chunk.handles = b.handles;
  chunk.chunkSeqId = 1u;
  chunk.presentOrdinal = 1u;
  chunk.hasPresent = usePresent || useMlMsaa;
  chunk.hasReadback = !chunk.hasPresent;
  chunk.recordCount = static_cast<std::uint32_t>(b.recs.size());
  chunk.handleCount = static_cast<std::uint32_t>(b.handles.size());
  chunk.sectionsValidated = true;

  DirectMetalEncoder encoder{};
  encoder.state().bindToCurrentThread();
  DirectEncodeDefaults defs{};
  defs.renderTarget0 = core::Handle{2u};
  defs.depthStencil = core::Handle{6u};
  defs.viewport = {0u, 0u, 64u, 64u, 0.0f, 1.0f};
  defs.scissorRect = {0, 0, 64, 64};
  defs.zEnable = true;
  defs.discardBackbufferOnPresent = true;
  defs.discardDepthStencilOnPresent = true;
  encoder.state().applyDefaults(defs);

  TbdrLoweringSession session{};
  session.snapshotInitialSurfaces(chunk, encoder.state(), ops);
  const std::uint64_t opIdBase = session.allocOpIdBase(chunk.recordCount);
  if (!extractD3d9ChunkOpsFromWire(chunk, encoder.state(), ops, opIdBase, session)) {
    (void)pool.release(std::move(chunk.slab));
    return 92u;
  }

  DirectEncodeChunkOptions encOpts{};
  encOpts.passLoweringMode = PassLoweringMode::Tbdr;
  encOpts.deferEndOfChunkClose = false;
  encOpts.traceLowering = true;
  encOpts.traceOpIdBase = opIdBase;
  ops.trace = &session.trace;
  const auto encRes = encoder.encodeWireChunk(chunk, ops, encOpts);
  ops.trace = nullptr;
  (void)pool.release(std::move(chunk.slab));
  if (!encRes.succeeded) return 93u;

  session.finalizeLiveOut();
  auto* client = ensureValidator();
  if (!client) return 99u;
  const std::string traceText = serializeLoweringTraceV1(session.trace);
  const auto verdict = client->validateLoweringTrace(traceText);
  if (!verdict.valid) return 94u;

  ++res.e2e_lowering_certified;
  if (encRes.hoistedShadowPasses > 0u) ++res.e2e_lowering_reordered;
  if (encRes.fusedSubpasses > 0u) ++res.e2e_lowering_fused;
  if (encRes.discardedColorStores > 0u || encRes.discardedDepthStores > 0u ||
      encRes.discardedStencilStores > 0u || encRes.elidedSubpassStores > 0u ||
      encRes.fullscreenOverwriteDontCareLoads > 0u || encRes.unwrittenStencilElided > 0u ||
      encRes.strippedColorAttachments > 0u || encRes.deadDrawsSkipped > 0u ||
      ops.elidedEvents > 0u) {
    ++res.e2e_lowering_elided;
  }
  return 0u;
}

}  // namespace

extern "C" Dxmt9TbdrChunkResult dxmt9_ephyra_tbdr_chunk_certified(
    const Dxmt9TbdrChunkCommand* commands, size_t count) {
  Dxmt9TbdrChunkResult res{};
  if (!commands && count > 0u) {
    res.error = 1u;
    return res;
  }
  for (size_t i = 0u; i < count; ++i) {
    const auto& cmd = commands[i];
    std::uint32_t err = 0u;
    switch (cmd.mode) {
      case 0u:
        err = runDagMode(cmd, res);
        break;
      case 1u:
        err = runReorderMode(cmd, res);
        break;
      case 2u:
        err = runFusionMode(cmd, res);
        break;
      case 3u:
        err = runPsCoordMode(cmd, res);
        break;
      case 4u:
        err = runStage1KernelsMode(cmd, res);
        break;
      case 5u:
        err = runEncodeStateMode(cmd, res);
        break;
      case 6u:
        err = runIslandComposeMode(cmd, res);
        break;
      case 7u:
        err = runEagerFallbackMode(cmd, res);
        break;
      case 8u:
        err = runGeomAlignMode(cmd, res);
        break;
      case 9u:
        err = runE2eLoweringMode(cmd, res);
        break;
      default:
        err = 1u;
        break;
    }
    if (err != 0u) {
      res.error = err;
      res.failed_step = static_cast<uint32_t>(i);
      return res;
    }
    ++res.cases_checked;
  }
  return res;
}
