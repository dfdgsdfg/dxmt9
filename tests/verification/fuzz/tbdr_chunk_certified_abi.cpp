// SPDX-License-Identifier: LGPL-2.1-or-later
#include "tbdr_chunk_certified_abi.h"

#include "dxmt9/core.hpp"
#include "metal/dxmt9_chunk_pass_dag.hpp"
#include "metal/dxmt9_cross_frame_elision.hpp"
#include "metal/dxmt9_direct_encode_state.hpp"
#include "metal/dxmt9_direct_metal_encoder.hpp"
#include "metal/dxmt9_direct_wire_storage.hpp"
#include "metal/dxmt9_pass_store_elision.hpp"
#include "metal/dxmt9_tbdr_barrier_tracker.hpp"
#include "metal/dxmt9_tbdr_ps_coord_proof.hpp"
#include "metal/dxmt9_tbdr_subpass_fusion.hpp"
#include "metal/dxmt9_tbdr_validator_client.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "pipeline/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "shader/dxmt9_d3d9_bytecode.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "wire/device_c_chunk_schema.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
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
  std::sort(secs.begin(), secs.end(),
            [](const Sec& a, const Sec& b) { return a.kind < b.kind; });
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
    while (out.size() % 4u != 0u) out.push_back(std::byte{});
    D9CCommandChunkWireSectionDesc d{
        static_cast<std::uint16_t>(secs[i].kind), static_cast<std::uint16_t>(secs[i].width),
        secs[i].count, static_cast<std::uint32_t>(out.size()),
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
    case 3u: return 10u;
    case 4u:
    case 5u: return 20u;
    case 6u:
    case 7u: return 30u;
    case 8u: return 40u;
    default: return 0u;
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
    while (payload.size() % align != 0u) payload.push_back(std::byte{});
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
    f.backingPresentAspects =
        static_cast<std::uint8_t>((rts[0] ? 1u : 0u) | (ds ? (2u | 4u) : 0u));
    f.preservesUnclearedAspects = true;
    return f;
  };
  ChunkPassDag dag;
  const bool ok = dag.build(
      ch.slab, ch.handles, static_cast<std::uint32_t>(ch.recs.size()), init,
      /*omitUnusedDsPass=*/true, /*perNRecordsEnabled=*/false, /*perNMidChunkCap=*/0u,
      /*chunkEndCanDefer=*/(cmd.flags & 8u) != 0u, mockOwning, mockOwning,
      [](core::Handle, core::Handle, std::uint32_t) noexcept -> std::uint32_t { return 1u; },
      clearFactsFn, laViews,
      [msaa](core::Handle h) noexcept { return msaa && h.value == 2u; },
      [cfDiscard](core::Handle h) noexcept -> std::uint8_t { return (h.value == 4u) ? cfDiscard : 0u; },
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
      if (rng.nextU32(2u) == 0u) ev.sampledTexIds[ev.sampledTexCount++] = 10u + 10u * rng.nextU32(4u);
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
  return 0x80000000u | (regIdx & 0x7ffu) | (((regType >> 3) & 0x3u) << 11) | ((wmask & 0xfu) << 16) |
         ((mod & 0xfu) << 20) | ((regType & 0x7u) << 28);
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
  for (int c = 0; c < 4; ++c) toks.push_back(fBits(kLits[rng.nextU32(4u)]));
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
    if (proofs[s].isValid()) ++res.ps_coord_proven;
    else ++res.ps_coord_disqualified;
  }
  return 0u;
}

std::uint32_t runStage1KernelsMode(const Dxmt9TbdrChunkCommand& cmd, Dxmt9TbdrChunkResult& res) {
  Rng rng(cmd.seed);
  const std::uint32_t steps = std::clamp(cmd.op_count, 8u, 128u);
  CbHazardTracker tracker;
  tracker.setFencePoolEnabled((cmd.flags & 1u) != 0u);
  CrossFrameTransientLedger ledger;
  std::uint32_t deferredMask = 0u;
  std::uint32_t suppressedMask = 0u;
  std::uint32_t writableMask = 0u;
  std::uint64_t execEpoch = 0u;
  std::uint64_t devVisEpoch = 0u;

  for (std::uint32_t i = 0u; i < steps; ++i) {
    const std::uint32_t dirty = rng.nextU32(1u << 20);
    const std::uint32_t sampled = rng.nextU32(1u << 20);
    const std::uint32_t activeFused = rng.nextU32(1u << 20);
    const std::uint32_t activeWriteCount = rng.nextU32(4u);
    const std::uint32_t effDirty = generated::tbdrEffectiveTexDirtyMask(dirty, deferredMask);
    const std::uint32_t effSamp = generated::tbdrEffectiveSampledMask(sampled, activeFused);
    if ((effDirty & generated::kTbdrAllTexSlotsMask) != effDirty) return 51u;
    const bool needSamp =
        generated::tbdrNeedSampledMask(effDirty, activeWriteCount, deferredMask);
    if (effDirty == 0u && activeWriteCount == 0u && deferredMask == 0u && needSamp) return 51u;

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

    // CrossFrameTransientLedger sticky read-before-clear & reset invariants.
    const std::uint64_t texId = 1u + rng.nextU32(4u);
    const std::uint32_t act = rng.nextU32(4u);
    if (act == 0u) ledger.noteFullClear(texId, 1u);
    else if (act == 1u) ledger.noteReadOrLoad(texId, 1u);
    else if (act == 2u) ledger.noteFeedbackOrHazardRead(texId, 1u);
    else ledger.advanceFrame();

    if (act == 2u && ledger.eligibleDiscardMask(texId, true, true) != 0u) return 59u;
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
        dst.material.diffuse.r != fresh.material.diffuse.r ||
        dst.vsConstF != fresh.vsConstF || dst.psConstF != fresh.psConstF) {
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
  for (std::uint32_t i = 0u; i < islandLen; ++i) order[i] = static_cast<std::uint16_t>(i);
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
  const std::uint32_t candOrig = order[pos + chainLen - 1u];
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
    pts = {{0.0f, 0.0f},        {wf - inset, 0.0f}, {0.0f, hf},
           {wf - inset, 0.0f},  {wf - inset, hf},   {0.0f, hf}};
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
  const bool bo = blendIsOpaqueOverwrite(blendEn, srcBlend, dstBlend, blendOp, sepEn, srcA, dstA, opA);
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
  if (cov) ++res.geom_align_accepted;
  else ++res.geom_align_rejected;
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
      case 0u: err = runDagMode(cmd, res); break;
      case 1u: err = runReorderMode(cmd, res); break;
      case 2u: err = runFusionMode(cmd, res); break;
      case 3u: err = runPsCoordMode(cmd, res); break;
      case 4u: err = runStage1KernelsMode(cmd, res); break;
      case 5u: err = runEncodeStateMode(cmd, res); break;
      case 6u: err = runIslandComposeMode(cmd, res); break;
      case 7u: err = runEagerFallbackMode(cmd, res); break;
      case 8u: err = runGeomAlignMode(cmd, res); break;
      default: err = 1u; break;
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
