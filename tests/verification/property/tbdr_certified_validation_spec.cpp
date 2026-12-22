// End-to-end certified validation spec for Dxmt9TbdrValidator (`R-VERIF-12`, `R-BACK-46`).
// Validates real C++ outputs from:
//   1. `ChunkPassDag::runBackwardLiveness()` (`DAG_TRACE_V1`)
//   2. `planShadowPassHoist()` (`REORDER_TRACE_V1`)
//   3. `planMultiSubpassTbdrFusion()` (`FUSION_TRACE_V1`)
//   4. `analyzePixelShaderTileCoords()` (`PS_COORD_TRACE_V1`)
// against `dxmt9-tbdr-validator`, and confirms 12 live trace mutations fail closed (`REJECT`).

#include "dxmt9/core.hpp"
#include "metal/dxmt9_chunk_pass_dag.hpp"
#include "metal/dxmt9_direct_encode_state.hpp"
#include "metal/dxmt9_direct_wire_storage.hpp"
#include "metal/dxmt9_tbdr_ps_coord_proof.hpp"
#include "metal/dxmt9_tbdr_subpass_fusion.hpp"
#include "metal/dxmt9_tbdr_validator_client.hpp"
#include "shader/dxmt9_d3d9_bytecode.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "wire/device_c_chunk_schema.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace dxmt9;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::direct_wire;

[[noreturn]] void fail(const std::string& msg) {
  std::fprintf(stderr, "tbdr_certified_validation_spec FAILED: %s\n", msg.c_str());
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

// ── V2 chunk builder for ChunkPassDag positive tests ────────────────────────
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

struct SimpleChunk {
  std::vector<D9CCommandChunkWireRecordHeader> recs;
  std::vector<DirectWireHandleRef> handles;
  std::vector<std::byte> payload;
  std::vector<std::byte> slab;

  SimpleChunk() {
    // 0: RT0 (h=2, ow=10), 1: RT0_tex (h=3, ow=10), 2: RT1 (h=4, ow=20), 3: DS0 (h=6, ow=30)
    handles = {
        {core::Handle{2u}}, {core::Handle{3u}}, {core::Handle{4u}}, {core::Handle{6u}},
    };
  }

  void addRec(std::uint32_t opcode, const std::vector<std::byte>& pay) {
    while (payload.size() % 4u != 0u) payload.push_back(std::byte{});
    D9CCommandChunkWireRecordHeader r{};
    r.type = opcode;
    r.payloadOffset = static_cast<std::uint32_t>(payload.size());
    r.payloadSize = static_cast<std::uint32_t>(pay.size());
    recs.push_back(r);
    payload.insert(payload.end(), pay.begin(), pay.end());
  }

  void addRt(std::uint32_t slot, std::uint32_t handleIdx) {
    D9CCommandChunkWireRenderTargetBinding rt{};
    rt.slot = slot;
    rt.valid = (handleIdx != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ? 1u : 0u;
    rt.handleIndex = handleIdx;
    addRec(D9C_COMMAND_RECORD_APPLY_STATE,
           makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, rt)}));
  }

  void addDs(std::uint32_t handleIdx) {
    D9CCommandChunkWireDepthStencilBinding ds{};
    ds.valid = (handleIdx != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ? 1u : 0u;
    ds.handleIndex = handleIdx;
    addRec(D9C_COMMAND_RECORD_APPLY_STATE,
           makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, ds)}));
  }

  void addTex(std::uint32_t slot, std::uint32_t handleIdx) {
    D9CCommandChunkWireTextureBinding tex{};
    tex.slot = slot;
    tex.valid = (handleIdx != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ? 1u : 0u;
    tex.handleIndex = handleIdx;
    addRec(D9C_COMMAND_RECORD_APPLY_STATE,
           makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_TEXTURE, tex)}));
  }

  void addRs(std::uint32_t state, std::uint32_t val) {
    D9CCommandChunkWireRenderState rs{state, val};
    addRec(D9C_COMMAND_RECORD_APPLY_STATE,
           makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, rs)}));
  }

  void addClear(std::uint32_t flags) {
    D9CCommandChunkWireClear cl{};
    cl.flags = flags;
    cl.rectCount = 0u;
    cl.rectOffset = sizeof(cl);
    addRec(D9C_COMMAND_RECORD_CLEAR, toBytes(cl));
  }

  void addDraw() { addRec(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeDrawPayload({})); }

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

std::uint64_t mockOwning(core::Handle h) noexcept {
  switch (h.value) {
    case 2u:
    case 3u: return 10u;
    case 4u: return 20u;
    case 6u: return 30u;
    default: return 0u;
  }
}

// ── D3D9 bytecode builder helpers ───────────────────────────────────────────
constexpr u32 psVer(u32 major, u32 minor) {
  return 0xffff0000u | (major << 8) | minor;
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

ShaderIR decodeOrFail(const std::vector<u32>& toks, const char* name) {
  std::vector<core::u8> bytes(toks.size() * sizeof(u32));
  std::memcpy(bytes.data(), toks.data(), bytes.size());
  core::ShaderBytecode bc{};
  bc.bytes = std::move(bytes);
  bc.hash = 1u;
  auto ref = core::ShaderRef::makeBytecode(1u, std::move(bc));
  auto ir = dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(
      ref, /*vertex=*/false, dxmt9::drawshader::ShaderSourceContext{});
  check(ir.stage == D3DShaderStage::Pixel && !ir.instructions.empty(),
        std::string("translateD3DBytecodeToShaderIR failed for ") + name);
  return ir;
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

void verifyValid(TbdrValidatorClient& client, const std::string& trace, int kind,
                 const std::string& label) {
  TbdrValidatorVerdict v{};
  switch (kind) {
    case 0: v = client.validateDagTrace(trace); break;
    case 1: v = client.validateReorderTrace(trace); break;
    case 2: v = client.validateFusionTrace(trace); break;
    case 3: v = client.validatePsCoordTrace(trace); break;
    default: fail("unknown kind");
  }
  check(v.valid, label + " expected VALID, got REJECT: " + v.reason);
}

void verifyReject(TbdrValidatorClient& client, const std::string& trace, int kind,
                  const std::string& label) {
  TbdrValidatorVerdict v{};
  switch (kind) {
    case 0: v = client.validateDagTrace(trace); break;
    case 1: v = client.validateReorderTrace(trace); break;
    case 2: v = client.validateFusionTrace(trace); break;
    case 3: v = client.validatePsCoordTrace(trace); break;
    default: fail("unknown kind");
  }
  check(!v.valid, label + " expected REJECT, got VALID");
}

void replaceFieldOnFirstPrefixLine(std::string& text, const std::string& prefix,
                                   std::size_t tokIdx, const std::string& newVal,
                                   const std::string& label) {
  std::size_t pos = 0u;
  while (pos < text.size()) {
    std::size_t end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    std::string_view line(text.data() + pos, end - pos);
    if (line.starts_with(prefix)) {
      std::size_t cur = 0u;
      std::size_t idx = 0u;
      while (cur < line.size()) {
        while (cur < line.size() && line[cur] == ' ') ++cur;
        const std::size_t start = cur;
        while (cur < line.size() && line[cur] != ' ') ++cur;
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

}  // namespace

int main(int argc, char** argv) {
  check(argc >= 2, "expected path to dxmt9-tbdr-validator binary");
  TbdrValidatorClient client;
  std::string err;
  check(client.start(argv[1], &err), "failed to start dxmt9-tbdr-validator: " + err);

  // ── 1. DAG Backward Liveness positive cases ───────────────────────────────
  std::string dagGoodSample;
  {
    SimpleChunk ch;
    ch.addRt(0u, 0u);
    ch.addDs(3u);
    ch.addRs(core::RS_Z_ENABLE, 1u);
    ch.addRs(core::RS_Z_WRITE_ENABLE, 1u);
    ch.addClear(7u);
    ch.addDraw();
    ch.addRt(0u, 2u);
    ch.addDs(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    ch.addTex(0u, 1u);  // samples RT0_tex (owner 10)
    ch.addClear(1u);
    ch.addDraw();
    ch.seal();

    DirectEncodeState init{};
    ChunkPassDag dag;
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
    const bool built = dag.build(
        ch.slab, ch.handles, static_cast<std::uint32_t>(ch.recs.size()), init,
        /*omitUnusedDsPass=*/true, /*perNRecordsEnabled=*/false, /*perNMidChunkCap=*/0u,
        /*chunkEndCanDefer=*/true, mockOwning, mockOwning,
        [](core::Handle, core::Handle, std::uint32_t) noexcept -> std::uint32_t { return 1u; },
        clearFactsFn);
    check(built && dag.valid(), "DAG build failed");
    dagGoodSample = serializeDagTraceV1(dag);
    verifyValid(client, dagGoodSample, 0, "dag_producer_consumer");
  }
  {
    SimpleChunk ch;
    ch.addRt(0u, 0u);
    ch.addClear(1u);
    ch.addDraw();
    ch.addClear(1u);
    ch.addDraw();
    ch.seal();
    DirectEncodeState init{};
    ChunkPassDag dag;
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
    check(dag.build(ch.slab, ch.handles, static_cast<std::uint32_t>(ch.recs.size()), init, true,
                    false, 0u, false, mockOwning, mockOwning,
                    [](core::Handle, core::Handle, std::uint32_t) noexcept -> std::uint32_t {
                      return 0u;
                    },
                    clearFactsFn),
          "DAG second build failed");
    verifyValid(client, serializeDagTraceV1(dag), 0, "dag_overwrite_clear");
  }

  // ── 2. Reorder positive cases ─────────────────────────────────────────────
  std::string reorderGoodSample;
  {
    std::array<ChunkPassDag::DagEvent, 3> evs = {
        makePassEv(10u, 0u, 1u),          // main RT 10
        makePassEv(0u, 30u, 2u),          // independent shadow DS 30
        makePassEv(10u, 0u, 0u, {30u}),   // consumer reads DS 30
    };
    const auto plan = planShadowPassHoist(evs);
    check(plan.hoistedPassCount == 1u, "expected shadow pass hoisted");
    reorderGoodSample = serializeReorderTraceV1(evs, plan);
    verifyValid(client, reorderGoodSample, 1, "reorder_shadow_hoist");
  }
  {
    std::array<ChunkPassDag::DagEvent, 2> evs = {
        makePassEv(10u, 0u, 1u),
        makePassEv(20u, 0u, 1u, {10u}),  // RAW dependency blocks reorder
    };
    const auto plan = planShadowPassHoist(evs);
    verifyValid(client, serializeReorderTraceV1(evs, plan), 1, "reorder_raw_blocked_identity");
  }

  // ── 3. Multi-subpass fusion positive cases ────────────────────────────────
  std::string fusionGoodSample;
  {
    MultiSubpassFusionRequest req{};
    req.stageCount = 2u;
    req.stages[0].pass = makePassEv(10u, 0u, 1u);
    req.stages[0].rts[0] = {10u, 10u, 1280u, 720u, 1u, false, false};
    req.stages[0].clearAspects = 1u;
    req.stages[1].pass = makePassEv(20u, 0u, 0u, {10u});
    req.stages[1].rts[0] = {20u, 20u, 1280u, 720u, 1u, true, true};
    req.stages[1].tileReadOwningIds[0] = 10u;
    req.stages[1].tileReadCount = 1u;
    req.stages[1].readsOnlyPixelAligned1To1 = true;

    const auto plan = planMultiSubpassTbdrFusion(req);
    check(plan.eligible && plan.elidedStorePhysicalMask == 1u, "expected store-eliding fusion");
    check(verifyMultiSubpassFusionPlan(req, plan),
          "verifyMultiSubpassFusionPlan failed on store-eliding 2sp");
    fusionGoodSample = serializeFusionTraceV1(req, plan);
    verifyValid(client, fusionGoodSample, 2, "fusion_store_eliding_2sp");

    // Store-keeping variant (intermediate RT live after chain)
    req.stages[0].rts[0].liveAfterConsumer = true;
    const auto planKeep = planMultiSubpassTbdrFusion(req);
    check(planKeep.eligible && planKeep.elidedStorePhysicalMask == 0u,
          "expected store-keeping fusion");
    check(verifyMultiSubpassFusionPlan(req, planKeep),
          "verifyMultiSubpassFusionPlan failed on store-keeping 2sp");
    verifyValid(client, serializeFusionTraceV1(req, planKeep), 2, "fusion_store_keeping_2sp");
  }
  {
    // 3-subpass G-Buffer -> Lighting (clear=1 on fresh RT1) -> ToneMap (case-27 regression)
    MultiSubpassFusionRequest req{};
    req.stageCount = 3u;
    req.stages[0].pass = makePassEv(10u, 0u, 1u);
    req.stages[0].rts[0] = {10u, 10u, 640u, 360u, 1u, false, false};
    req.stages[0].clearAspects = 1u;
    req.stages[1].pass = makePassEv(20u, 0u, 1u, {10u});
    req.stages[1].rts[0] = {20u, 20u, 640u, 360u, 1u, true, false};
    req.stages[1].tileReadOwningIds[0] = 10u;
    req.stages[1].tileReadCount = 1u;
    req.stages[1].readsOnlyPixelAligned1To1 = true;
    req.stages[1].clearAspects = 1u;
    req.stages[2].pass = makePassEv(30u, 0u, 0u, {20u});
    req.stages[2].rts[0] = {30u, 30u, 640u, 360u, 1u, true, true};
    req.stages[2].tileReadOwningIds[0] = 20u;
    req.stages[2].tileReadCount = 1u;
    req.stages[2].readsOnlyPixelAligned1To1 = true;
    const auto plan = planMultiSubpassTbdrFusion(req);
    check(plan.eligible && plan.elidedStorePhysicalMask == 3u, "expected 3sp fusion");
    check(verifyMultiSubpassFusionPlan(req, plan),
          "verifyMultiSubpassFusionPlan failed on 3sp clear=1 regression");
    verifyValid(client, serializeFusionTraceV1(req, plan), 2, "fusion_3sp");

    // Negative control: clearing an earlier-written output RT at slot 0 must still fail.
    auto badReq = req;
    badReq.stages[1].pass.rtHandles[0] = 10u;
    badReq.stages[1].pass.rtOwningTex[0] = 10u;
    badReq.stages[1].rts[0].handle = 10u;
    badReq.stages[1].rts[0].owningTex = 10u;
    auto badPlan = plan;
    badPlan.logicalToPhysical[1][0] = 0u;
    badPlan.logicalToPhysical[1][1] = kInvalidPhysicalAttachment;
    check(!verifyMultiSubpassFusionPlan(badReq, badPlan),
          "verifyMultiSubpassFusionPlan must reject mid-pass clear of earlier output RT");
  }
  {
    // WAR alias rejection
    MultiSubpassFusionRequest req{};
    req.stageCount = 2u;
    req.stages[0].pass = makePassEv(10u, 0u, 1u, {20u});
    req.stages[0].rts[0] = {10u, 10u, 640u, 360u, 1u, false, false};
    req.stages[0].clearAspects = 1u;
    req.stages[1].pass = makePassEv(20u, 0u, 0u, {10u});
    req.stages[1].rts[0] = {20u, 20u, 640u, 360u, 1u, true, true};
    req.stages[1].tileReadOwningIds[0] = 10u;
    req.stages[1].tileReadCount = 1u;
    req.stages[1].readsOnlyPixelAligned1To1 = true;
    const auto plan = planMultiSubpassTbdrFusion(req);
    check(!plan.eligible && plan.rejectedByWarAlias, "expected WAR alias reject");
    verifyValid(client, serializeFusionTraceV1(req, plan), 2, "fusion_war_reject");
  }

  // ── 4. PS Coord Proof positive cases ──────────────────────────────────────
  std::string psGoodSample;
  {
    // SM2: dcl_2d s0; dcl t0.xy; texld r0, t0, s0; mov oC0, r0; end
    const std::vector<u32> sm2Toks = {
        psVer(2u, 0u),
        opTok(kD3DSIO_DCL, 2u), 0x90000000u, dstTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_DCL, 2u), 0x80000000u, dstTok(kD3DSPR_TEXTURE, 0u, 0x3u),
        opTok(kD3DSIO_TEX, 3u), dstTok(kD3DSPR_TEMP, 0u), srcTok(kD3DSPR_TEXTURE, 0u),
        srcTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_MOV, 2u), dstTok(kD3DSPR_COLOROUT, 0u), srcTok(kD3DSPR_TEMP, 0u),
        0x0000ffffu,
    };
    const auto sh = decodeOrFail(sm2Toks, "sm2_direct_tc0");
    const auto proofs = analyzePixelShaderTileCoords(sh);
    check(proofs[0].kind == PsSamplerTileCoordProof::Kind::TexcoordXY, "expected TexcoordXY");
    psGoodSample = serializePsCoordTraceV1(sh, proofs);
    verifyValid(client, psGoodSample, 3, "ps_sm2_direct_tc0");
  }
  {
    // SM2 affine mad with def literals
    const std::vector<u32> sm2Mad = {
        psVer(2u, 0u),
        opTok(kD3DSIO_DCL, 2u), 0x90000000u, dstTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_DEF, 5u), dstTok(kD3DSPR_CONST, 0u), fBits(1.0f), fBits(1.0f), fBits(0.0f),
        fBits(0.0f),
        opTok(kD3DSIO_DEF, 5u), dstTok(kD3DSPR_CONST, 1u), fBits(0.5f / 1280.0f),
        fBits(0.5f / 720.0f), fBits(0.0f), fBits(0.0f),
        opTok(kD3DSIO_MAD, 4u), dstTok(kD3DSPR_TEMP, 0u, 0x3u), srcTok(kD3DSPR_TEXTURE, 0u),
        srcTok(kD3DSPR_CONST, 0u), srcTok(kD3DSPR_CONST, 1u),
        opTok(kD3DSIO_TEX, 3u), dstTok(kD3DSPR_TEMP, 1u), srcTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_SAMPLER, 0u),
        0x0000ffffu,
    };
    const auto sh = decodeOrFail(sm2Mad, "sm2_mad_def");
    const auto proofs = analyzePixelShaderTileCoords(sh);
    check(proofs[0].kind == PsSamplerTileCoordProof::Kind::TexcoordXY, "expected mad TexcoordXY");
    verifyValid(client, serializePsCoordTraceV1(sh, proofs), 3, "ps_sm2_mad_def");
  }
  {
    // SM3 VPOS affine sampling
    const std::vector<u32> sm3Vpos = {
        psVer(3u, 0u),
        opTok(kD3DSIO_DCL, 2u), 0x90000000u, dstTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_DEF, 5u), dstTok(kD3DSPR_CONST, 0u), fBits(1.0f / 640.0f),
        fBits(1.0f / 360.0f), fBits(0.0f), fBits(0.0f),
        opTok(kD3DSIO_MUL, 3u), dstTok(kD3DSPR_TEMP, 0u, 0x3u), srcTok(kD3DSPR_MISCTYPE, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        opTok(kD3DSIO_TEX, 3u), dstTok(kD3DSPR_TEMP, 1u), srcTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_SAMPLER, 0u),
        0x0000ffffu,
    };
    const auto sh = decodeOrFail(sm3Vpos, "sm3_vpos");
    const auto proofs = analyzePixelShaderTileCoords(sh);
    check(proofs[0].kind == PsSamplerTileCoordProof::Kind::VPos, "expected VPos");
    verifyValid(client, serializePsCoordTraceV1(sh, proofs), 3, "ps_sm3_vpos");
  }

  // ── 5. 12 live trace mutations (3 per validator) — all must REJECT ───────
  {
    // DAG mutations (3)
    auto m1 = dagGoodSample;
    replaceFirstOrFail(m1, "E 0 ", "E 9 ", "dag_bad_kind");
    verifyReject(client, m1, 0, "mut_dag_bad_kind");

    auto m2 = dagGoodSample;
    // Token 41 on the first Pass line (`E 0 `) is `claimedColorDiscardMask`.
    replaceFieldOnFirstPrefixLine(m2, "E 0 ", 41u, "1", "dag_false_color_discard");
    verifyReject(client, m2, 0, "mut_dag_false_color_discard");

    auto m3 = dagGoodSample;
    // Token 45 on the first Pass line (`E 0 `) is `claimedPostEventLiveColorBitset`.
    replaceFieldOnFirstPrefixLine(m3, "E 0 ", 45u, "99", "dag_wrong_post_live_bitset");
    verifyReject(client, m3, 0, "mut_dag_wrong_post_live_bitset");
  }
  {
    // Reorder mutations (3)
    auto r1 = reorderGoodSample;
    replaceFirstOrFail(r1, "O 1 0 2", "O 0 2 1", "reorder_swaps_raw");
    verifyReject(client, r1, 1, "mut_reorder_swaps_raw");

    auto r2 = reorderGoodSample;
    replaceFirstOrFail(r2, "O 1 0 2", "O 1 1 2", "reorder_dup_idx");
    verifyReject(client, r2, 1, "mut_reorder_dup_idx");

    auto r3 = reorderGoodSample;
    replaceFirstOrFail(r3, "O 1 0 2", "O 1 0", "reorder_short_len");
    verifyReject(client, r3, 1, "mut_reorder_short_len");
  }
  {
    // Fusion mutations (3)
    auto f1 = fusionGoodSample;
    replaceFirstOrFail(f1, "PL 0 1", "PL 1 1", "fusion_elides_live");
    verifyReject(client, f1, 2, "mut_fusion_elides_live");

    auto f2 = fusionGoodSample;
    replaceFirstOrFail(f2, "LP 1 1 0 ", "LP 1 0 0 ", "fusion_dup_logical");
    verifyReject(client, f2, 2, "mut_fusion_dup_logical");

    auto f3 = fusionGoodSample;
    replaceFirstOrFail(f3, "P 1 0 2 2 1 1", "P 1 0 2 2 1 3", "fusion_elides_unconsumed");
    verifyReject(client, f3, 2, "mut_fusion_elides_unconsumed");
  }
  {
    // PS coord mutations (3)
    auto p1 = psGoodSample;
    replaceFirstOrFail(p1, "C 0 1 0 0", "C 0 3 0 0", "ps_wrong_kind");
    verifyReject(client, p1, 3, "mut_ps_wrong_kind");

    auto p2 = psGoodSample;
    replaceFirstOrFail(p2, "C 0 1 0 0", "C 0 1 1 0", "ps_wrong_tc_index");
    verifyReject(client, p2, 3, "mut_ps_wrong_tc_index");

    auto p3 = psGoodSample;
    replaceFirstOrFail(p3, "C 1 0 0 0", "C 1 1 0 0", "ps_claims_unsampled");
    verifyReject(client, p3, 3, "mut_ps_claims_unsampled");
  }

  client.close();
  std::puts("tbdr_certified_validation_spec OK (positive + 12 mutation rejects)");
  return 0;
}
