// End-to-end certified validation spec for Dxmt9TbdrValidator (`R-VERIF-12`, `R-BACK-46`).
// Validates real C++ outputs from:
//   1. `ChunkPassDag::runBackwardLiveness()` (`DAG_TRACE_V1`)
//   2. `planShadowPassHoist()` (`REORDER_TRACE_V1`)
//   3. `planMultiSubpassTbdrFusion()` (`FUSION_TRACE_V1`)
//   4. `analyzePixelShaderTileCoords()` (`PS_COORD_TRACE_V1`)
// against `dxmt9-tbdr-validator`, and confirms 12 live trace mutations fail closed (`REJECT`).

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

struct SimpleChunk {
  std::vector<D9CCommandChunkWireRecordHeader> recs;
  std::vector<DirectWireHandleRef> handles;
  std::vector<std::byte> payload;
  std::vector<std::byte> slab;

  SimpleChunk() {
    // 0: RT0 (h=2, ow=10), 1: RT0_tex (h=3, ow=10), 2: RT1 (h=4, ow=20), 3: DS0 (h=6, ow=30)
    handles = {
        {core::Handle{2u}},
        {core::Handle{3u}},
        {core::Handle{4u}},
        {core::Handle{6u}},
    };
  }

  void addRec(std::uint32_t opcode, const std::vector<std::byte>& pay) {
    while (payload.size() % 4u != 0u)
      payload.push_back(std::byte{});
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
    case 3u:
      return 10u;
    case 4u:
      return 20u;
    case 6u:
      return 30u;
    default:
      return 0u;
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
    case 0:
      v = client.validateDagTrace(trace);
      break;
    case 1:
      v = client.validateReorderTrace(trace);
      break;
    case 2:
      v = client.validateFusionTrace(trace);
      break;
    case 3:
      v = client.validatePsCoordTrace(trace);
      break;
    case 4:
      v = client.validateIslandComposeTrace(trace);
      break;
    case 5:
      v = client.validateEagerFallbackTrace(trace);
      break;
    case 6:
      v = client.validateGeomAlignTrace(trace);
      break;
    case 7:
      v = client.validateLoweringTrace(trace);
      break;
    default:
      fail("unknown kind");
  }
  check(v.valid, label + " expected VALID, got REJECT: " + v.reason);
}

void verifyReject(TbdrValidatorClient& client, const std::string& trace, int kind,
                  const std::string& label) {
  TbdrValidatorVerdict v{};
  switch (kind) {
    case 0:
      v = client.validateDagTrace(trace);
      break;
    case 1:
      v = client.validateReorderTrace(trace);
      break;
    case 2:
      v = client.validateFusionTrace(trace);
      break;
    case 3:
      v = client.validatePsCoordTrace(trace);
      break;
    case 4:
      v = client.validateIslandComposeTrace(trace);
      break;
    case 5:
      v = client.validateEagerFallbackTrace(trace);
      break;
    case 6:
      v = client.validateGeomAlignTrace(trace);
      break;
    case 7:
      v = client.validateLoweringTrace(trace);
      break;
    default:
      fail("unknown kind");
  }
  check(!v.valid, label + " expected REJECT, got VALID");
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
  const std::array<std::array<float, 2>, 4> quad{{{0.0f, 0.0f},
                                                  {static_cast<float>(w), 0.0f},
                                                  {0.0f, static_cast<float>(h)},
                                                  {static_cast<float>(w), static_cast<float>(h)}}};
  check(populateTbdrWitnessPts(fw, quad), "populateTbdrWitnessPts failed for valid quad");
  return fw;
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
    check(
        dag.build(
            ch.slab, ch.handles, static_cast<std::uint32_t>(ch.recs.size()), init, true, false, 0u,
            false, mockOwning, mockOwning,
            [](core::Handle, core::Handle, std::uint32_t) noexcept -> std::uint32_t { return 0u; },
            clearFactsFn),
        "DAG second build failed");
    verifyValid(client, serializeDagTraceV1(dag), 0, "dag_overwrite_clear");
  }
  {
    SimpleChunk ch;
    ch.addRt(0u, 0u);  // Pass 0 writes RT0 (h=2, ow=10)
    ch.addDraw();
    ch.addRt(0u, 2u);  // Pass 1 writes scratch RT1 (h=4, ow=20) to split pass
    ch.addDraw();
    ch.addRt(0u, 0u);  // Pass 2 overwrites RT0 via full-overwrite draw (no clear!)
    ch.addDraw();
    ch.seal();
    DirectEncodeState init{};
    init.bindToCurrentThread();
    DirectEncodeState scratch{};
    scratch.bindToCurrentThread();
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
    std::uint32_t foCalls = 0u;
    auto foFn = [&](const DirectEncodeState&, std::uint32_t, const D9CCommandChunkWireDrawHeader&,
                    std::span<const DirectWireBufferSnapshot>, std::span<const std::byte>,
                    std::span<const std::byte>, const PendingClearState*) noexcept -> std::uint8_t {
      ++foCalls;
      return (foCalls == 3u) ? 1u : 0u;
    };
    check(dag.build(ch.slab, ch.handles, static_cast<std::uint32_t>(ch.recs.size()), init, true,
                    false, 0u, false, mockOwning, mockOwning,
                    [](core::Handle, core::Handle, std::uint32_t) noexcept -> std::uint32_t {
                      return 0u;
                    },
                    clearFactsFn, {}, nullptr, nullptr, nullptr, false, false, false, false,
                    nullptr, foFn, &scratch, {}),
          "DAG full-overwrite build failed");
    const std::string foTrace = serializeDagTraceV1(dag);
    check(foTrace.find("FO 1 0\n") != std::string::npos, "expected FO 1 0 line in DAG_TRACE_V1");
    check((dag.events()[0].hints.colorDiscardMask & 1u) != 0u,
          "expected Pass 0 RT0 store discarded by Pass 2 FO kill edge");
    verifyValid(client, foTrace, 0, "dag_full_overwrite_kills_prior_rt0");
    auto badFoTrace = foTrace;
    const auto foPos = badFoTrace.find("FO 1 0\n");
    check(foPos != std::string::npos, "FO 1 0 anchor missing");
    badFoTrace.erase(foPos, 7u);
    verifyReject(client, badFoTrace, 0, "dag_strip_fo_breaks_rt0_discard");
  }

  // ── 2. Reorder positive cases ─────────────────────────────────────────────
  std::string reorderGoodSample;
  {
    std::array<ChunkPassDag::DagEvent, 3> evs = {
        makePassEv(10u, 0u, 1u),         // main RT 10
        makePassEv(0u, 30u, 2u),         // independent shadow DS 30
        makePassEv(10u, 0u, 0u, {30u}),  // consumer reads DS 30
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

  // ── 2b. Certified schedule + coalesced group positive cases & 6 negative controls ─
  auto makeSchedPass = [](std::uint64_t rt0, std::uint64_t ds, std::uint8_t colWr,
                          std::vector<std::uint64_t> samp = {}, std::uint8_t pendClr = 0u,
                          bool useD = false, bool useS = false, bool wrD = false,
                          bool wrS = false, std::uint8_t colDisc = 0u,
                          std::uint8_t dsDisc = 0u) -> ChunkPassDag::DagEvent {
    auto ev = makePassEv(rt0, ds, pendClr);
    ev.colorWrittenMask = colWr;
    ev.usesDepth = useD;
    ev.usesStencil = useS;
    ev.writesDepth = wrD;
    ev.writesStencil = wrS;
    for (std::uint64_t s : samp) {
      ev.sampledTexIds[ev.sampledTexCount++] = s;
    }
    ev.hints.valid = true;
    ev.hints.colorDiscardMask = colDisc;
    ev.hints.dsDiscardMask = dsDisc;
    return ev;
  };
  {
    // 48 alternating independent color RT passes (FFXI s00050 shape) -> 2 coalesced groups.
    std::vector<ChunkPassDag::DagEvent> evs;
    evs.reserve(48u);
    for (std::uint32_t i = 0u; i < 24u; ++i) {
      evs.push_back(makeSchedPass(100u, 200u, 1u, {}, 0u, true, false, true, false));
      evs.push_back(makeSchedPass(300u, 0u, 1u));
    }
    const auto prop = proposeTbdrPassSchedule(evs, PassScheduleMode::Full, true);
    const auto cert = certifyPassSchedule(evs, prop, IslandSchedulePolicy{});
    check(cert.isReordered && cert.groupCount == 2u && cert.coalescedSplitCount == 46u,
          "expected 48 alternating passes certified into 2 coalesced groups");
    verifyValid(client, serializeCertifiedScheduleTraceV1(evs, cert), 1,
                "sched_alt_color_48_to_2");
  }
  {
    // Shadow hoist + main-pass coalescing.
    std::array<ChunkPassDag::DagEvent, 3> evs = {
        makeSchedPass(10u, 20u, 1u, {}, 0u, true, false, true, false),
        makeSchedPass(0u, 30u, 0u, {}, 2u, true, false, true, false),
        makeSchedPass(10u, 20u, 1u, {30u}, 0u, true, false, true, false),
    };
    const auto prop = proposeTbdrPassSchedule(evs, PassScheduleMode::Full, true);
    const auto cert = certifyPassSchedule(evs, prop, IslandSchedulePolicy{});
    check(cert.isReordered && cert.groupCount == 2u && cert.hoistedShadowPassCount == 1u,
          "expected shadow hoist + coalesced main group");
    verifyValid(client, serializeCertifiedScheduleTraceV1(evs, cert), 1,
                "sched_shadow_hoist_coalesce");
  }
  {
    // Producer->Consumer adjacency unlock: Write(10), Indep(30), Read(10)->Write(20).
    std::array<ChunkPassDag::DagEvent, 3> evs = {
        makeSchedPass(10u, 0u, 1u),
        makeSchedPass(30u, 0u, 1u),
        makeSchedPass(20u, 0u, 1u, {10u}),
    };
    const auto prop = proposeTbdrPassSchedule(evs, PassScheduleMode::Full, true);
    const auto cert = certifyPassSchedule(evs, prop, IslandSchedulePolicy{});
    check(cert.isReordered && cert.order[1] == 0u && cert.order[2] == 2u,
          "expected producer hoisted right before consumer");
    verifyValid(client, serializeCertifiedScheduleTraceV1(evs, cert), 1,
                "sched_fusion_adjacency_unlock");
  }
  {
    // Inverted-tail read-only DS discard suppression.
    std::array<ChunkPassDag::DagEvent, 2> evs = {
        makeSchedPass(10u, 30u, 1u, {}, 0u, true, false, false, false, 0u, 2u),
        makeSchedPass(20u, 30u, 1u, {}, 0u, true, false, false, false, 0u, 2u),
    };
    auto prop = makeIdentityReorderPlan(2u);
    prop.order[0] = 1u;
    prop.order[1] = 0u;
    const auto cert = certifyPassSchedule(evs, prop, IslandSchedulePolicy{});
    check(cert.isReordered && cert.groups[0].hasInvertedTail &&
              cert.groups[0].hints.dsDiscardMask == 0u,
          "expected inverted tail to suppress dsDiscardMask");
    const std::string goodInv = serializeCertifiedScheduleTraceV1(evs, cert);
    verifyValid(client, goodInv, 1, "sched_inverted_tail_ds_suppressed");

    // Negative control 1: keep dsDiscardMask=2 under inverted tail.
    auto badInv = goodInv;
    const auto gPos = badInv.find("G 0 1 1 1 1 0 0 0 0 0 0 0 ");
    check(gPos != std::string::npos, "expected G 0 1 line anchor");
    badInv.replace(gPos, 26u, "G 0 1 1 1 1 0 0 0 0 0 0 2 ");
    verifyReject(client, badInv, 1, "sched_neg_inverted_tail_keeps_ds_discard");
  }
  {
    // Negative control 2: use head colorDiscardMask=1 instead of tail's 0.
    std::array<ChunkPassDag::DagEvent, 2> evs = {
        makeSchedPass(10u, 0u, 1u, {}, 0u, false, false, false, false, 1u, 0u),
        makeSchedPass(10u, 0u, 1u, {}, 0u, false, false, false, false, 0u, 0u),
    };
    const auto cert = certifyPassSchedule(evs, makeIdentityReorderPlan(2u), IslandSchedulePolicy{});
    auto bad = serializeCertifiedScheduleTraceV1(evs, cert);
    const auto gPos = bad.find("G 0 2 1 1 0 0 0 0 0 0 0 ");
    check(gPos != std::string::npos, "expected G 0 2 head-discard anchor");
    bad.replace(gPos, 24u, "G 0 2 1 1 0 0 0 0 0 0 1 ");
    verifyReject(client, bad, 1, "sched_neg_uses_head_discard");
  }
  {
    // Negative control 3: drop member colorWrittenMask bit.
    std::array<ChunkPassDag::DagEvent, 2> evs = {
        makeSchedPass(10u, 0u, 1u),
        makeSchedPass(10u, 0u, 3u),
    };
    evs[0].rtHandles[1] = 11u;
    evs[0].rtOwningTex[1] = 11u;
    evs[1].rtHandles[1] = 11u;
    evs[1].rtOwningTex[1] = 11u;
    const auto cert = certifyPassSchedule(evs, makeIdentityReorderPlan(2u), IslandSchedulePolicy{});
    auto bad = serializeCertifiedScheduleTraceV1(evs, cert);
    const auto gPos = bad.find("G 0 2 1 3 ");
    check(gPos != std::string::npos, "expected G 0 2 colorWritten anchor");
    bad.replace(gPos, 10u, "G 0 2 1 1 ");
    verifyReject(client, bad, 1, "sched_neg_drops_member_color_written");
  }
  {
    // Negative control 4: coalesce across a pending clear on the second pass.
    std::array<ChunkPassDag::DagEvent, 2> evs = {
        makeSchedPass(10u, 0u, 1u),
        makeSchedPass(10u, 0u, 1u, {}, 1u),
    };
    const auto cert = certifyPassSchedule(evs, makeIdentityReorderPlan(2u), IslandSchedulePolicy{});
    check(cert.groupCount == 2u, "certifyPassSchedule must split on clear");
    std::string bad = "REORDER_TRACE_V1\n";
    const auto goodStr = serializeCertifiedScheduleTraceV1(evs, cert);
    const auto firstG = goodStr.find("G ");
    check(firstG != std::string::npos, "expected G lines");
    bad = goodStr.substr(0u, firstG) + "G 0 2 1 1 0 0 0 0 0 0 0 0 0 0 0 0\nREORDER_END 2 1\n";
    verifyReject(client, bad, 1, "sched_neg_coalesces_across_clear");
  }
  {
    // Negative control 5: coalesce self-RAW feedback (pass 1 samples RT written by pass 0).
    std::array<ChunkPassDag::DagEvent, 2> evs = {
        makeSchedPass(10u, 0u, 1u),
        makeSchedPass(10u, 0u, 1u, {10u}),
    };
    const auto cert = certifyPassSchedule(evs, makeIdentityReorderPlan(2u), IslandSchedulePolicy{});
    check(cert.groupCount == 2u, "certifyPassSchedule must split on self-RAW");
    const auto goodStr = serializeCertifiedScheduleTraceV1(evs, cert);
    const auto firstG = goodStr.find("G ");
    check(firstG != std::string::npos, "expected G lines");
    const std::string bad = goodStr.substr(0u, firstG) +
                            "G 0 2 1 1 0 0 0 0 0 0 0 0 0 0 0 1 10\nREORDER_END 2 1\n";
    verifyReject(client, bad, 1, "sched_neg_coalesces_self_raw");
  }
  {
    // Negative control 6: drop member writesStencil bit.
    std::array<ChunkPassDag::DagEvent, 2> evs = {
        makeSchedPass(10u, 30u, 1u, {}, 0u, false, true, false, false),
        makeSchedPass(10u, 30u, 1u, {}, 0u, false, true, false, true),
    };
    const auto cert = certifyPassSchedule(evs, makeIdentityReorderPlan(2u), IslandSchedulePolicy{});
    auto bad = serializeCertifiedScheduleTraceV1(evs, cert);
    const auto gPos = bad.find("G 0 2 1 1 0 1 0 1 ");
    check(gPos != std::string::npos, "expected G 0 2 stencilWrite anchor");
    bad.replace(gPos, 18u, "G 0 2 1 1 0 1 0 0 ");
    verifyReject(client, bad, 1, "sched_neg_drops_member_stencil_write");
  }
  {
    // Negative control 7: reorder across hasInPassClear via EX line.
    std::array<ChunkPassDag::DagEvent, 2> evs = {
        makeSchedPass(10u, 0u, 1u),
        makeSchedPass(20u, 0u, 1u),
    };
    evs[1].hasInPassClear = true;
    PassReorderPlan swap = makeIdentityReorderPlan(2u);
    swap.order[0] = 1u;
    swap.order[1] = 0u;
    const auto badStr = serializeReorderTraceV1(evs, swap);
    check(badStr.find("\nEX 1 ") != std::string::npos, "expected EX 1 line for hasInPassClear");
    verifyReject(client, badStr, 1, "sched_neg_crosses_in_pass_clear");
  }
  {
    // Negative control 8: coalesce distinct NullRt handles via EX line.
    std::array<ChunkPassDag::DagEvent, 2> evs{};
    evs[0].kind = ChunkPassDag::EventKind::Pass;
    evs[0].boundRtHandles[0] = 101u;
    evs[0].dsHandle = 30u;
    evs[0].dsOwningTex = 30u;
    evs[0].usesDepth = true;
    evs[0].hints.valid = true;
    evs[1] = evs[0];
    evs[1].boundRtHandles[0] = 102u;
    const auto cert = certifyPassSchedule(evs, makeIdentityReorderPlan(2u), IslandSchedulePolicy{});
    check(cert.groupCount == 2u, "certifyPassSchedule must keep distinct NullRt separate");
    const auto goodStr = serializeCertifiedScheduleTraceV1(evs, cert);
    check(goodStr.find("\nEX 0 101 0 0 0\n") != std::string::npos &&
              goodStr.find("\nEX 0 102 0 0 0\n") != std::string::npos,
          "expected EX lines for distinct NullRt handles");
    verifyValid(client, goodStr, 1, "sched_distinct_null_rt_separate");
    const auto firstG = goodStr.find("G ");
    check(firstG != std::string::npos, "expected G lines");
    const std::string bad =
        goodStr.substr(0u, firstG) + "G 0 2 1 0 1 0 0 0 0 0 0 0 0 0 0 0\nREORDER_END 2 1\n";
    verifyReject(client, bad, 1, "sched_neg_coalesces_distinct_null_rt");

    // A-H4 REORDER_END framing negative controls.
    const auto endPos = goodStr.find("REORDER_END ");
    check(endPos != std::string::npos, "expected REORDER_END terminator");
    verifyReject(client, goodStr.substr(0u, endPos), 1, "reorder_neg_truncated_no_end");
    const auto oPos = goodStr.find("O ");
    check(oPos != std::string::npos, "expected O line");
    const auto oEnd = goodStr.find('\n', oPos);
    const std::string oLine = goodStr.substr(oPos, oEnd - oPos + 1u);
    verifyReject(client, goodStr.substr(0u, oEnd + 1u) + oLine + goodStr.substr(oEnd + 1u), 1,
                 "reorder_neg_duplicate_order");
    verifyReject(client, goodStr + "G 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n", 1,
                 "reorder_neg_trailing_after_end");
    verifyReject(client, goodStr.substr(0u, endPos) + "REORDER_END 2 99\n", 1,
                 "reorder_neg_end_group_count_mismatch");
  }
  {
    // A-H1 regression: non-monotonic 3-stage fusion chain [0,3,1,2,4].
    const std::array<std::uint16_t, 5> order{0u, 3u, 1u, 2u, 4u};
    const std::array<std::uint8_t, 1> baseLive{0u};
    const std::array<std::uint8_t, 1> clmLive{1u};
    IslandComposeTraceInput in{};
    in.islandLen = 5u;
    in.pos = 0u;
    in.chainLen = 3u;
    in.candOrig = 3u;
    in.evDsDiscardMask = 2u;
    in.order = order;
    in.baseLiveFlags = baseLive;
    in.claimedLiveFlags = clmLive;
    in.claimedHasInvertedTail = true;
    in.claimedMergedDsDiscardMask = 0u;
    verifyValid(client, serializeIslandComposeTraceV1(in), 4,
                "island_non_monotonic_3stage_max_orig_valid");
    in.candOrig = 1u;
    in.claimedHasInvertedTail = false;
    in.claimedMergedDsDiscardMask = 2u;
    const std::array<std::uint8_t, 1> badLive{0u};
    in.claimedLiveFlags = badLive;
    verifyReject(client, serializeIslandComposeTraceV1(in), 4,
                 "island_non_monotonic_3stage_stale_tail_reject");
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
        opTok(kD3DSIO_DCL, 2u),
        0x90000000u,
        dstTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_DCL, 2u),
        0x80000000u,
        dstTok(kD3DSPR_TEXTURE, 0u, 0x3u),
        opTok(kD3DSIO_TEX, 3u),
        dstTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_TEXTURE, 0u),
        srcTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_MOV, 2u),
        dstTok(kD3DSPR_COLOROUT, 0u),
        srcTok(kD3DSPR_TEMP, 0u),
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
        opTok(kD3DSIO_DCL, 2u),
        0x90000000u,
        dstTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_DEF, 5u),
        dstTok(kD3DSPR_CONST, 0u),
        fBits(1.0f),
        fBits(1.0f),
        fBits(0.0f),
        fBits(0.0f),
        opTok(kD3DSIO_DEF, 5u),
        dstTok(kD3DSPR_CONST, 1u),
        fBits(0.5f / 1280.0f),
        fBits(0.5f / 720.0f),
        fBits(0.0f),
        fBits(0.0f),
        opTok(kD3DSIO_MAD, 4u),
        dstTok(kD3DSPR_TEMP, 0u, 0x3u),
        srcTok(kD3DSPR_TEXTURE, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        srcTok(kD3DSPR_CONST, 1u),
        opTok(kD3DSIO_TEX, 3u),
        dstTok(kD3DSPR_TEMP, 1u),
        srcTok(kD3DSPR_TEMP, 0u),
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
        opTok(kD3DSIO_DCL, 2u),
        0x90000000u,
        dstTok(kD3DSPR_SAMPLER, 0u),
        opTok(kD3DSIO_DEF, 5u),
        dstTok(kD3DSPR_CONST, 0u),
        fBits(1.0f / 640.0f),
        fBits(1.0f / 360.0f),
        fBits(0.0f),
        fBits(0.0f),
        opTok(kD3DSIO_MUL, 3u),
        dstTok(kD3DSPR_TEMP, 0u, 0x3u),
        srcTok(kD3DSPR_MISCTYPE, 0u),
        srcTok(kD3DSPR_CONST, 0u),
        opTok(kD3DSIO_TEX, 3u),
        dstTok(kD3DSPR_TEMP, 1u),
        srcTok(kD3DSPR_TEMP, 0u),
        srcTok(kD3DSPR_SAMPLER, 0u),
        0x0000ffffu,
    };
    const auto sh = decodeOrFail(sm3Vpos, "sm3_vpos");
    const auto proofs = analyzePixelShaderTileCoords(sh);
    check(proofs[0].kind == PsSamplerTileCoordProof::Kind::VPos, "expected VPos");
    verifyValid(client, serializePsCoordTraceV1(sh, proofs), 3, "ps_sm3_vpos");
  }

  // ── 4b. Track #1-#5 kernels + new certified validators positive cases ─────
  // Track #1: compute coalescing intra-barrier FSM
  check(generated::computeEffectiveSubresourceMask(0ull) == ~0ull, "zero submask -> all");
  check(generated::computeEffectiveSubresourceMask(0x4ull) == 0x4ull, "nonzero submask kept");
  check(generated::computeSubresourceOverlaps(10u, 10u, 0x2ull, 0x2ull), "subres overlap true");
  check(!generated::computeSubresourceOverlaps(10u, 10u, 0x2ull, 0x4ull), "subres disjoint false");
  check(!generated::computeSubresourceOverlaps(0u, 0u, ~0ull, ~0ull), "null id no overlap");
  check(generated::computeIntraBarrierKind(true, true) == 2u, "raw/waw wins over war");
  check(generated::computeIntraBarrierKind(false, true) == 1u, "war kind = 1");
  check(generated::computeIntraBarrierKind(false, false) == 0u, "none kind = 0");
  check(generated::computeClearWrittenAfterBarrier(2u) &&
            !generated::computeClearWrittenAfterBarrier(1u),
        "only raw/waw clears written set");
  check(generated::computeClearReadAfterBarrier(1u) &&
            generated::computeClearReadAfterBarrier(2u) &&
            !generated::computeClearReadAfterBarrier(0u),
        "war/raw clear read set");

  // Track #2: DirectEncodeState cold-block skip == full deep copy + range/clear kernels
  {
    DirectConstBankRange r{};
    r.include(8u, 4u);
    r.include(2u, 3u);
    check(r.minDirtyReg == 2u && r.maxDirtyReg == 12u, "constRangeInclude bounds");
    check(generated::umaFlatOverlayBoundsValid(2u, 12u, 256u * 16u), "umaFlat bounds valid");
    check(!generated::umaFlatOverlayBoundsValid(12u, 2u, 256u * 16u), "umaFlat inverted rejected");
    check(generated::pendingClearCanCoalesceTargets(0u, false, true), "empty clear coalesces");
    check(!generated::pendingClearCanCoalesceTargets(1u, false, true), "mismatch target rejected");
    check(generated::pendingClearCanCoalesceTargets(1u, true, true), "matching target coalesces");

    DirectEncodeState src{};
    DirectEncodeState dst{};
    src.samplerBlockVersion = src.allocColdBlockVersion();
    src.tssBlockVersion = src.allocColdBlockVersion();
    src.transformsBlockVersion = src.allocColdBlockVersion();
    src.ffpColdBlockVersion = src.allocColdBlockVersion();
    src.vsConstBlockVersion = src.allocColdBlockVersion();
    src.psConstBlockVersion = src.allocColdBlockVersion();
    src.samplerStates[0][1] = 3u;
    src.textureStageStates[0][1] = 7u;
    src.transforms[0].m[0] = 4.0f;
    src.material.diffuse.r = 0.5f;
    src.vsConstF[0][0] = 2.0f;
    src.psConstF[0][0] = 3.0f;
    dst.copyLogicalStateFrom(src);
    DirectEncodeState fresh{};
    fresh.copyLogicalStateFrom(src);
    check(dst.samplerStates == fresh.samplerStates &&
              dst.textureStageStates == fresh.textureStageStates &&
              dst.transforms[0].m[0] == fresh.transforms[0].m[0] &&
              dst.material.diffuse.r == fresh.material.diffuse.r &&
              dst.vsConstF[0][0] == fresh.vsConstF[0][0] &&
              dst.psConstF[0][0] == fresh.psConstF[0][0],
          "initial copyLogicalStateFrom matches fresh");
    // Second copy with identical cold block versions skips copies and stays exact.
    dst.copyLogicalStateFrom(src);
    check(dst.samplerStates == fresh.samplerStates &&
              dst.textureStageStates == fresh.textureStageStates &&
              dst.transforms[0].m[0] == fresh.transforms[0].m[0] &&
              dst.material.diffuse.r == fresh.material.diffuse.r &&
              dst.vsConstF[0][0] == fresh.vsConstF[0][0] &&
              dst.psConstF[0][0] == fresh.psConstF[0][0],
          "cold-block skip copyLogicalStateFrom matches fresh");
  }

  // Track #3: island replay blocker / carried hints / inverted tail
  std::string islandGoodSample;
  {
    std::array<ChunkPassDag::DagEvent, 2> isl{};
    isl[0].hasUmaConstBank = true;
    check(subpassReplayBlocker(isl, false) == SubpassFusionDiagReason::PreflightUmaConstIslands,
          "UMA without ring blocked");
    check(subpassReplayBlocker(isl, true) == SubpassFusionDiagReason::None, "UMA with ring ok");
    isl[1].hasPrefixQuery = true;
    check(subpassReplayBlocker(isl, true) == SubpassFusionDiagReason::PreflightQueryIslands,
          "query blocks island even with ring");

    const std::array<std::uint16_t, 3> order{2u, 1u, 0u};
    const std::array<std::uint8_t, 2> baseLive{0u, 1u};
    const std::array<std::uint8_t, 2> clmLive{1u, 1u};
    IslandComposeTraceInput in{};
    in.hasPrefixQuery = true;
    in.hasUmaBank = true;
    in.hasUmaRing = false;
    in.claimedBlockerOrd = 1u;
    in.passOpen = true;
    in.openedPasses = 0u;
    in.hintsValid = true;
    in.explicitDs = 0u;
    in.hintDs = 6u;
    in.pendingDs = 2u;
    in.claimedDs = generated::carriedHintsCloseMask(true, 0u, true, 0u, 6u, 2u);
    in.explicitColor = 1u;
    in.hintColor = 4u;
    in.pendingColor = 6u;
    in.claimedColor = generated::carriedHintsCloseMask(true, 0u, true, 1u, 4u, 6u);
    in.islandLen = 3u;
    in.pos = 0u;
    in.chainLen = 2u;
    in.candOrig = 2u;
    in.evDsDiscardMask = 6u;
    in.order = order;
    in.baseLiveFlags = baseLive;
    in.claimedLiveFlags = clmLive;
    in.claimedHasInvertedTail = true;
    in.claimedMergedDsDiscardMask = generated::mergedFusionDsDiscardMask(true, 6u);
    islandGoodSample = serializeIslandComposeTraceV1(in);
    verifyValid(client, islandGoodSample, 4, "island_compose_positive");
  }

  // Track #3b: eager fallback DS discard
  std::string eagerGoodSample;
  {
    SimpleChunk ch;
    ch.addClear(6u);
    ch.seal();
    const std::array<core::Handle, 4> openRts{core::Handle{2u}, {}, {}, {}};
    const core::Handle openDs{6u};
    const D9CViewport vp{0u, 0u, 64u, 64u, 0.0f, 1.0f};
    const D9CRect sc{0, 0, 64, 64};
    const auto pred = predictEagerDsDiscardWithStatus(
        ch.slab, ch.handles, static_cast<std::uint32_t>(ch.recs.size()), 0u, openRts, openDs, vp,
        sc, false, false, {}, 0u, false, 0u, false, mockOwning, mockOwning,
        [](const std::array<core::Handle, 4>&, core::Handle, std::uint32_t flags,
           const D9CViewport&, const D9CRect&, bool) noexcept {
          PendingClearEligibilityInput f{};
          f.viewportCoversAttachment = true;
          f.preservesUnclearedAspects = true;
          f.requestedAspects = static_cast<std::uint8_t>(flags & 7u);
          f.backingPresentAspects = 7u;
          return f;
        });
    check(pred.discardMask == 6u && !pred.undecided, "eager fallback discardMask == 6");
    const std::array<std::uint8_t, 1> steps{3u};
    EagerFallbackTraceInput in{};
    in.openDs = openDs.value;
    in.clearSameNonNullDs = true;
    in.clearRectCount = 0u;
    in.clearVpCovers = true;
    in.clearScEnabled = false;
    in.clearScCovers = false;
    in.clearPreservesUncleared = true;
    in.clearReqAspects = 6u;
    in.clearBackingAspects = 7u;
    in.steps = steps;
    in.claimedDiscardMask = pred.discardMask;
    in.claimedUndecided = pred.undecided;
    eagerGoodSample = serializeEagerFallbackTraceV1(in);
    verifyValid(client, eagerGoodSample, 5, "eager_fallback_positive");
  }

  // Track #4: geom align & opaque fullscreen overwrite
  std::string geomGoodSample;
  {
    const std::array<std::array<float, 2>, 4> quad{
        {{0.0f, 0.0f}, {64.0f, 0.0f}, {0.0f, 64.0f}, {64.0f, 64.0f}}};
    const bool aa = alphaTestIsAlwaysPass(0u, 5u);
    const bool bo = blendIsOpaqueOverwrite(0u, 5u, 6u, 1u, 0u, 2u, 1u, 1u);
    const auto ffpOrd = ffpStageTileInputTexcoordIndex(4u, 2u, 0u, false, false, 0u);
    const bool cov = isFullscreenRectCoveredByPixels(quad, true, 64u, 64u, 1u);
    check(aa && bo && ffpOrd.has_value() && *ffpOrd == 2 && cov, "geom align positive checks");
    GeomAlignTraceInput in{};
    in.alphaTestEnable = 0u;
    in.alphaFunc = 5u;
    in.claimedAlphaAlways = aa;
    in.blendEnable = 0u;
    in.srcBlend = 5u;
    in.dstBlend = 6u;
    in.blendOp = 1u;
    in.claimedBlendOpaque = bo;
    in.colorOp = 4u;
    in.texCoordIndex = 2u;
    in.claimedFfpTexcoordOrd = static_cast<std::uint8_t>(*ffpOrd);
    in.isTriangleStrip = true;
    in.rtWidth = 64u;
    in.rtHeight = 64u;
    in.cullMode = 1u;
    in.pts = quad;
    in.claimedCovered = cov;
    in.claimedOpaqueOverwrite = aa && bo && cov;
    geomGoodSample = serializeGeomAlignTraceV1(in);
    verifyValid(client, geomGoodSample, 6, "geom_align_positive");
  }

  // Track #5: waterline compaction & Memoryless/Residency hard constraints
  check(generated::cbWaterlineCanRetireCommitted(3u, 5u) &&
            !generated::cbWaterlineCanRetireCommitted(6u, 5u),
        "cb waterline retire check");
  check(generated::cbWaterlineAdvanceEpoch(2u, 7u) == 7u &&
            generated::cbWaterlineAdvanceEpoch(9u, 4u) == 9u,
        "cb waterline monotonic advance");
  check(pipeline::generated::surfaceEligibleForMemoryless(false, true, true, true, false, false,
                                                          true, false, true),
        "memoryless eligible DS");
  check(!pipeline::generated::surfaceEligibleForMemoryless(true, true, true, true, false, false,
                                                           true, false, true),
        "depth-aliased blocks memoryless");
  check(!pipeline::generated::surfaceShouldRegisterInResidency(true, true) &&
            pipeline::generated::surfaceShouldRegisterInResidency(true, false),
        "memoryless excluded from residency");
  check(!pipeline::generated::surfaceShouldCreatePrivateSrgbView(true, true) &&
            pipeline::generated::surfaceShouldCreatePrivateSrgbView(true, false),
        "memoryless forbids texture view");
  check(pipeline::generated::surfaceUndefinedAspectMaskOnCreate(true, false, false) == 7u &&
            pipeline::generated::surfaceUndefinedAspectMaskOnCreate(true, true, false) == 0u,
        "undefined aspect mask on create");
  check(pipeline::generated::surfacePromoteRetireSeq(3u, 9u) == 9u &&
            pipeline::generated::surfacePromoteRetireSeq(12u, 4u) == 12u,
        "promote retire seq max");

  // ── 5. 21 live trace mutations (3 per validator) — all must REJECT ───────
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
  {
    // Island compose mutations (3)
    auto i1 = islandGoodSample;
    replaceFirstOrFail(i1, "B 1 1 0 1", "B 1 1 0 2", "island_bad_blocker");
    verifyReject(client, i1, 4, "mut_island_bad_blocker");

    auto i2 = islandGoodSample;
    replaceFirstOrFail(i2, "I 3 0 2 2 6 1 0", "I 3 0 2 2 6 1 6", "island_bad_merged_ds");
    verifyReject(client, i2, 4, "mut_island_bad_merged_ds");

    auto i3 = islandGoodSample;
    replaceFirstOrFail(i3, "LC 1 1", "LC 0 1", "island_drops_live");
    verifyReject(client, i3, 4, "mut_island_drops_live");
  }
  {
    // Eager fallback mutations (3)
    auto e1 = eagerGoodSample;
    replaceFirstOrFail(e1, "H 6 0 0 0 6 0", "H 6 0 0 0 7 0", "eager_color_bit");
    verifyReject(client, e1, 5, "mut_eager_color_bit");

    auto e2 = eagerGoodSample;
    replaceFirstOrFail(e2, "H 6 0 0 0 6 0", "H 6 0 0 0 6 1", "eager_undecided_with_mask");
    verifyReject(client, e2, 5, "mut_eager_undecided_with_mask");

    auto e3 = eagerGoodSample;
    replaceFirstOrFail(e3, "S 3", "S 4", "eager_query_claims_clear");
    verifyReject(client, e3, 5, "mut_eager_query_claims_clear");
  }
  {
    // Geom align mutations (3)
    auto g1 = geomGoodSample;
    replaceFirstOrFail(g1, "A 0 5 1", "A 1 5 1", "geom_alpha_wrong");
    verifyReject(client, g1, 6, "mut_geom_alpha_wrong");

    auto g2 = geomGoodSample;
    replaceFirstOrFail(g2, "G 1 64 64 1 1 1", "G 1 64 64 2 1 1", "geom_culled_winding");
    verifyReject(client, g2, 6, "mut_geom_culled_winding");

    auto g3 = geomGoodSample;
    replaceFirstOrFail(g3, "P 64 1 0 1", "P 60 1 0 1", "geom_undersized");
    verifyReject(client, g3, 6, "mut_geom_undersized");
  }

  // ── 6. End-to-End Lowering Validator (`LOWERING_TRACE_V1`): 6 pos + 12 mut ─
  std::string lowCoalescedGood, lowReorderGood, lowFusionGood, lowMlMsaaGood, lowFenceBlitGood,
      lowDisjointSubresGood;
  {
    // (a) Coalesced clear + draw + store
    TbdrLoweringTrace tr{};
    tr.liveOut = {{10u, 0u, 0u}};
    TbdrD3d9Op c{};
    c.kind = TbdrD3d9Op::Kind::Clear;
    c.opId = 1u;
    c.rts = {10u, 0u, 0u, 0u};
    c.aspects = 1u;
    c.fullCov = true;
    c.cTag = 0xff112233u;
    tr.d3d9Ops.push_back(c);
    TbdrD3d9Op d{};
    d.kind = TbdrD3d9Op::Kind::Draw;
    d.opId = 2u;
    d.rts = {10u, 0u, 0u, 0u};
    d.colorWriteMask = 1u;
    tr.d3d9Ops.push_back(d);
    tr.recordOpenPass({{10u, 2u, 1u, 1u, 0xff112233u, false}}, false, {},
                      {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
    tr.recordDraw(2u, {1u, false, false, false, false}, 0u, false, false, {}, {}, false);
    tr.recordClosePass({1u}, 0u, 0u);
    lowCoalescedGood = serializeLoweringTraceV1(tr);
    verifyValid(client, lowCoalescedGood, 7, "lowering_coalesced_clear_draw");
  }
  {
    // (b) Shadow pass reorder with barrier before consumer
    TbdrLoweringTrace tr{};
    tr.liveOut = {{10u, 0u, 0u}, {20u, 0u, 0u}, {30u, 1u, 0u}};
    TbdrD3d9Op c1{};
    c1.kind = TbdrD3d9Op::Kind::Clear;
    c1.opId = 1u;
    c1.rts = {10u, 0u, 0u, 0u};
    c1.aspects = 1u;
    c1.fullCov = true;
    c1.cTag = 11u;
    tr.d3d9Ops.push_back(c1);
    TbdrD3d9Op c2{};
    c2.kind = TbdrD3d9Op::Kind::Clear;
    c2.opId = 2u;
    c2.ds = 30u;
    c2.aspects = 2u;
    c2.fullCov = true;
    c2.zTag = 22u;
    tr.d3d9Ops.push_back(c2);
    TbdrD3d9Op dr{};
    dr.kind = TbdrD3d9Op::Kind::Draw;
    dr.opId = 3u;
    dr.rts = {20u, 0u, 0u, 0u};
    dr.colorWriteMask = 1u;
    dr.fullOverColorMask = 1u;
    dr.sampled = {{30u, 1u, 0u}};
    dr.fullscreenWitness = makeValidQuadWitness(64u, 64u);
    tr.d3d9Ops.push_back(dr);

    TbdrM4DsAttach ds{};
    ds.texId = 30u;
    ds.hasDepth = true;
    ds.dLoad = 2u;
    ds.dStore = 1u;
    ds.dClearOp = 2u;
    ds.dClearTag = 22u;
    tr.recordOpenPass({}, true, ds, {255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
    tr.recordClosePass({}, 1u, 0u);
    tr.recordOpenPass({{10u, 2u, 1u, 1u, 11u, false}}, false, {},
                      {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
    tr.recordClosePass({1u}, 0u, 0u);
    tr.recordBarrier(4u, 4u, true);
    tr.recordOpenPass({{20u, 0u, 1u, 0u, 0u, false}}, false, {},
                      {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
    tr.recordDraw(3u, {1u, false, false, false, false}, 1u, false, false, {{30u, 1u, 0u}}, {},
                  false);
    tr.recordClosePass({1u}, 0u, 0u);
    lowReorderGood = serializeLoweringTraceV1(tr);
    verifyValid(client, lowReorderGood, 7, "lowering_shadow_reorder");
  }
  {
    // (c) Fused 2-subpass tile read with elided intermediate store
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
    tr.recordSetSubpassMap({1u, 255u, 255u, 255u, 0u, 255u, 255u, 255u}, {0u});
    tr.recordDraw(2u, {1u, false, false, false, false}, 1u, false, false, {}, {10u}, false,
                  {{0u, 4u}}, true);
    tr.recordClosePass({0u, 1u}, 0u, 0u);
    lowFusionGood = serializeLoweringTraceV1(tr);
    verifyValid(client, lowFusionGood, 7, "lowering_fused_subpass");
  }
  {
    // (d) Memoryless MSAA resolve-only + Present
    TbdrLoweringTrace tr{};
    tr.initMemoryless = {10u};
    tr.liveOut = {};
    TbdrD3d9Op c1{};
    c1.kind = TbdrD3d9Op::Kind::Clear;
    c1.opId = 1u;
    c1.rts = {10u, 0u, 0u, 0u};
    c1.aspects = 1u;
    c1.fullCov = true;
    c1.cTag = 55u;
    tr.d3d9Ops.push_back(c1);
    TbdrD3d9Op p{};
    p.kind = TbdrD3d9Op::Kind::Present;
    p.opId = 2u;
    p.srcTex = 10u;
    p.discardBb = true;
    tr.d3d9Ops.push_back(p);
    tr.recordOpenPass({{10u, 2u, 3u, 1u, 55u, true, 0u, 10u}}, false, {},
                      {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
    tr.recordClosePass({3u}, 0u, 0u);
    tr.recordBarrier(4u, 1u, true);
    tr.recordPresent(2u, 10u, 0u, true, false);
    lowMlMsaaGood = serializeLoweringTraceV1(tr);
    verifyValid(client, lowMlMsaaGood, 7, "lowering_memoryless_msaa_resolve_present");
  }
  {
    // (e) Multi-stage fence update/wait + computeBlit + readback
    TbdrLoweringTrace tr{};
    tr.liveOut = {{10u, 0u, 0u}, {20u, 0u, 0u}};
    TbdrD3d9Op c1{};
    c1.kind = TbdrD3d9Op::Kind::Clear;
    c1.opId = 1u;
    c1.rts = {10u, 0u, 0u, 0u};
    c1.aspects = 1u;
    c1.fullCov = true;
    c1.cTag = 9u;
    tr.d3d9Ops.push_back(c1);
    TbdrD3d9Op s{};
    s.kind = TbdrD3d9Op::Kind::SurfaceOp;
    s.opId = 2u;
    s.srcTex = 10u;
    s.dstTex = 20u;
    s.fullOver = true;
    tr.d3d9Ops.push_back(s);
    TbdrD3d9Op rb{};
    rb.kind = TbdrD3d9Op::Kind::Readback;
    rb.opId = 3u;
    rb.srcTex = 20u;
    tr.d3d9Ops.push_back(rb);
    tr.recordOpenPass({{10u, 2u, 1u, 1u, 9u, false}}, false, {},
                      {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
    tr.recordClosePass({1u}, 0u, 0u);
    tr.recordFenceUpdate(0u, 4u);
    tr.recordFenceWait(0u, 1u);
    tr.recordComputeBlit(2u, 10u, 0u, 20u, 0u, true, 0u, 1u);
    tr.recordBarrier(1u, 1u, true);
    tr.recordReadback(3u, 20u);
    lowFenceBlitGood = serializeLoweringTraceV1(tr);
    verifyValid(client, lowFenceBlitGood, 7, "lowering_fence_computeblit_readback");
  }
  {
    // (f) Disjoint mip 0 (subMask=1) and mip 1 (subMask=2) clears without barrier
    TbdrLoweringTrace tr{};
    tr.liveOut = {{10u, 0u, 0u}, {10u, 0u, 1u}};
    TbdrD3d9Op c1{};
    c1.kind = TbdrD3d9Op::Kind::Clear;
    c1.opId = 1u;
    c1.rts = {10u, 0u, 0u, 0u};
    c1.rtSubMasks = {1u, 0u, 0u, 0u};
    c1.aspects = 1u;
    c1.fullCov = true;
    c1.cTag = 11u;
    tr.d3d9Ops.push_back(c1);
    TbdrD3d9Op c2{};
    c2.kind = TbdrD3d9Op::Kind::Clear;
    c2.opId = 2u;
    c2.rts = {10u, 0u, 0u, 0u};
    c2.rtSubMasks = {2u, 0u, 0u, 0u};
    c2.aspects = 1u;
    c2.fullCov = true;
    c2.cTag = 22u;
    tr.d3d9Ops.push_back(c2);
    tr.recordOpenPass({{10u, 2u, 1u, 1u, 11u, false, 1u}}, false, {},
                      {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
    tr.recordClosePass({1u}, 0u, 0u);
    tr.recordOpenPass({{10u, 2u, 1u, 2u, 22u, false, 2u}}, false, {},
                      {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u});
    tr.recordClosePass({1u}, 0u, 0u);
    lowDisjointSubresGood = serializeLoweringTraceV1(tr);
    verifyValid(client, lowDisjointSubresGood, 7, "lowering_disjoint_subresources");
  }
  {
    // 12 live lowering mutations — all must REJECT
    auto l1 = lowCoalescedGood;
    replaceFirstOrFail(l1, "MC 10 2 1 1", "MC 10 2 0 1", "low_elide_live");
    verifyReject(client, l1, 7, "mut_low_elide_live");

    auto l2 = lowReorderGood;
    replaceFirstOrFail(l2, "MB 4 4 1\n", "", "low_drop_barrier");
    verifyReject(client, l2, 7, "mut_low_drop_barrier");

    auto l3 = lowFusionGood;
    replaceFirstOrFail(l3, "MS 8 1 255 255 255 0 255 255 255 1 0",
                       "MS 8 1 255 255 255 0 255 255 255 0", "low_bad_tile_phys");
    verifyReject(client, l3, 7, "mut_low_bad_tile_phys");

    auto l4 = lowMlMsaaGood;
    replaceFirstOrFail(l4, "MC 10 2 3 1", "MC 10 2 1 1", "low_ml_dram_store");
    verifyReject(client, l4, 7, "mut_low_ml_dram_store");

    auto l5 = lowFenceBlitGood;
    replaceFirstOrFail(l5, "MFW 0 1\n", "", "low_drop_fence_wait");
    verifyReject(client, l5, 7, "mut_low_drop_fence_wait");

    auto l6 = lowCoalescedGood;
    replaceFirstOrFail(l6, "MX 0 0 1 1\n", "", "low_leave_pass_open");
    verifyReject(client, l6, 7, "mut_low_leave_pass_open");

    auto l7 = lowReorderGood;
    const auto dfwStart = l7.find("DFW 3 ");
    check(dfwStart != std::string::npos, "mutation anchor missing: low_drop_dfw");
    const auto dfwEnd = l7.find('\n', dfwStart);
    check(dfwEnd != std::string::npos, "mutation newline missing: low_drop_dfw");
    l7.erase(dfwStart, dfwEnd - dfwStart + 1u);
    verifyReject(client, l7, 7, "mut_low_drop_dfw");

    auto l8 = lowReorderGood;
    replaceFirstOrFail(l8, " 67108864 ", " 33554432 ", "low_bad_dfw_geom");
    verifyReject(client, l8, 7, "mut_low_bad_dfw_geom");

    auto l9 = lowReorderGood;
    replaceFieldOnFirstPrefixLine(l9, "DFW 3 ", 14u, "1", "low_bad_dfw_blend");
    verifyReject(client, l9, 7, "mut_low_bad_dfw_blend");

    auto l10 = lowFusionGood;
    replaceFirstOrFail(l10, " 1 10 1 0 4\n", " 1 10 1 0 5\n", "low_bad_shader_tile_unmapped");
    verifyReject(client, l10, 7, "mut_low_bad_shader_tile_unmapped");

    auto l11 = lowFusionGood;
    replaceFirstOrFail(l11, " 1 10 1 0 4\n", " 1 10 1 0 0\n", "low_bad_shader_tile_alias_out");
    verifyReject(client, l11, 7, "mut_low_bad_shader_tile_alias_out");

    auto l12 = lowDisjointSubresGood;
    replaceFirstOrFail(l12, "MC 10 2 1 2 22 0 2 0 0 0\n", "MC 10 2 1 2 22 0 0 0 0 0\n",
                       "low_overlap_subres_waw");
    verifyReject(client, l12, 7, "mut_low_overlap_subres_waw");
  }

  // Runtime DXMT9_CERTIFY_TBDR gate & stats API check
  {
    resetRuntimeTbdrCertifyStatsForTest();
    ::unsetenv("DXMT9_CERTIFY_TBDR");
    check(runtimeTbdrCertifyMode() == RuntimeTbdrCertifyMode::Off, "unset -> Off");
    ::setenv("DXMT9_CERTIFY_TBDR", "log", 1);
    check(runtimeTbdrCertifyMode() == RuntimeTbdrCertifyMode::Log, "log -> Log");
    ::setenv("DXMT9_CERTIFY_TBDR", "strict", 1);
    check(runtimeTbdrCertifyMode() == RuntimeTbdrCertifyMode::Strict, "strict -> Strict");
    ::setenv("DXMT9_CERTIFY_TBDR_VALIDATOR", argv[1], 1);
    const auto v = certifyRuntimeTbdrLoweringTrace(lowCoalescedGood);
    check(v.valid, "certifyRuntimeTbdrLoweringTrace valid: " + v.reason);
    const auto st = runtimeTbdrCertifyStats();
    check(st.validated == 1u && st.rejected == 0u && st.validatorErrors == 0u,
          "runtimeTbdrCertifyStats expected 1/0/0");
    ::unsetenv("DXMT9_CERTIFY_TBDR");
    ::unsetenv("DXMT9_CERTIFY_TBDR_VALIDATOR");
  }

  // F4: header-only, truncated, and bad-count DAG/LOWERING traces must REJECT
  {
    verifyReject(client, "DAG_TRACE_V1\n", 0, "mut_f4_dag_header_only");
    auto dagTrunc = dagGoodSample;
    const auto dagEndPos = dagTrunc.find("DAG_END ");
    check(dagEndPos != std::string::npos, "dagGoodSample must emit DAG_END");
    dagTrunc.erase(dagEndPos);
    verifyReject(client, dagTrunc, 0, "mut_f4_dag_missing_end");
    auto dagBadCnt = dagGoodSample;
    replaceFirstOrFail(dagBadCnt, "DAG_END ", "DAG_END 999 ", "mut_f4_dag_bad_count");
    verifyReject(client, dagBadCnt, 0, "mut_f4_dag_bad_count");

    verifyReject(client, "LOWERING_TRACE_V1\n", 7, "mut_f4_lowering_header_only");
    auto lowTrunc = lowCoalescedGood;
    const auto lowEndPos = lowTrunc.find("LOWERING_END ");
    check(lowEndPos != std::string::npos, "lowCoalescedGood must emit LOWERING_END");
    lowTrunc.erase(lowEndPos);
    verifyReject(client, lowTrunc, 7, "mut_f4_lowering_missing_end");
    auto lowBadCnt = lowCoalescedGood;
    replaceFirstOrFail(lowBadCnt, "LOWERING_END ", "LOWERING_END 999 ",
                       "mut_f4_lowering_bad_count");
    verifyReject(client, lowBadCnt, 7, "mut_f4_lowering_bad_count");

    // F4: FUSION_TRACE_V1 framing (missing END_FUSION, dup P, unclosed stage S without E, trailing line).
    auto fusNoEnd = fusionGoodSample;
    const auto fusEndPos = fusNoEnd.find("END_FUSION ");
    check(fusEndPos != std::string::npos, "fusionGoodSample must emit END_FUSION");
    fusNoEnd.erase(fusEndPos);
    verifyReject(client, fusNoEnd, 2, "mut_f4_fusion_missing_end");
    auto fusBadCnt = fusionGoodSample;
    replaceFirstOrFail(fusBadCnt, "END_FUSION ", "END_FUSION 99 ", "mut_f4_fusion_bad_count");
    verifyReject(client, fusBadCnt, 2, "mut_f4_fusion_bad_count");
    auto fusDupP = fusionGoodSample;
    const auto pPos = fusDupP.find("P ");
    check(pPos != std::string::npos, "fusionGoodSample must emit P line");
    const auto pEnd = fusDupP.find('\n', pPos);
    fusDupP.insert(pEnd + 1u, fusDupP.substr(pPos, pEnd - pPos + 1u));
    verifyReject(client, fusDupP, 2, "mut_f4_fusion_dup_p");
    verifyReject(client, fusionGoodSample + "EXTRA 1\n", 2, "mut_f4_fusion_trailing");

    // F4: PS_COORD_TRACE_V1 framing (missing END_PS_COORD, missing C line, dup H, trailing line).
    auto psNoEnd = psGoodSample;
    const auto psEndPos = psNoEnd.find("END_PS_COORD ");
    check(psEndPos != std::string::npos, "psGoodSample must emit END_PS_COORD");
    psNoEnd.erase(psEndPos);
    verifyReject(client, psNoEnd, 3, "mut_f4_ps_coord_missing_end");
    auto psDropC = psGoodSample;
    const auto cPos = psDropC.find("C 15 ");
    check(cPos != std::string::npos, "psGoodSample must emit C 15");
    psDropC.erase(cPos, psDropC.find('\n', cPos) - cPos + 1u);
    verifyReject(client, psDropC, 3, "mut_f4_ps_coord_missing_c15");
    auto psDupH = psGoodSample;
    const auto hPos = psDupH.find("H ");
    check(hPos != std::string::npos, "psGoodSample must emit H line");
    const auto hEnd = psDupH.find('\n', hPos);
    psDupH.insert(hEnd + 1u, psDupH.substr(hPos, hEnd - hPos + 1u));
    verifyReject(client, psDupH, 3, "mut_f4_ps_coord_dup_h");
    verifyReject(client, psGoodSample + "EXTRA 1\n", 3, "mut_f4_ps_coord_trailing");

    // F12 / R2: clear-only MSAA target followed by MSAA resolve Present must keep pending clear live.
    const std::string r2Good =
        "DAG_TRACE_V1\n"
        "T 10 10 0\n"
        "E 5 10 0 0 0 10 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1 0 0 0 "
        "0 0 1 1 0\n"
        "E 3 0 0 0 0 0 0 0 0 0 0 10 10 0 0 0 0 0 0 1 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1 0 0 0 "
        "0 0 0 0 0\n"
        "DAG_END 1 2\n";
    verifyValid(client, r2Good, 0, "pos_r2_msaa_clear_only_resolve_keep");
    const std::string r2Drop =
        "DAG_TRACE_V1\n"
        "T 10 10 0\n"
        "E 5 10 0 0 0 10 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1 0 0 0 "
        "0 0 0 0 0\n"
        "E 3 0 0 0 0 0 0 0 0 0 0 10 10 0 0 0 0 0 0 1 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1 0 0 0 "
        "0 0 0 0 0\n"
        "DAG_END 1 2\n";
    verifyReject(client, r2Drop, 0, "mut_r2_msaa_clear_only_resolve_drop");
  }

  // R32 regression: discardable depth surfaces are recorded on Present and non-discardable excluded.
  {
    struct R32StubOps final : public DirectMetalBackendOps {
      bool openRenderPass(const std::array<core::Handle, 4>&, core::Handle,
                          const PendingClearState*, ActivePassWriteTextures&, std::uint8_t,
                          bool) override {
        return true;
      }
      void closeRenderPass() override {}
      bool emitImmediateClear(const D9CCommandChunkWireClear&, std::span<const D9CRect>,
                              const std::array<core::Handle, 4>&, core::Handle, const D9CViewport&,
                              const D9CRect&, bool) override {
        return true;
      }
      std::uint64_t resolveOwningTextureId(core::Handle h) const override { return h.value; }
      bool resolveSurfaceIsDiscardable(core::Handle h) const override { return h.value == 101u; }
      std::uint64_t resolveSurfaceSubresourceMask(core::Handle) const noexcept override {
        return 1u;
      }
      PendingClearEligibilityInput resolveAttachmentClearFacts(const std::array<core::Handle, 4>&,
                                                               core::Handle, std::uint32_t,
                                                               const D9CViewport&, const D9CRect&,
                                                               bool) const override {
        return {};
      }
      bool flushDirtyBindingsAndDraw(DirectEncodeState&, std::uint32_t,
                                     const D9CCommandChunkWireDrawHeader&,
                                     std::span<const DirectWireHandleRef>,
                                     std::span<const DirectWireBufferSnapshot>,
                                     const DirectUpData&) override {
        return true;
      }
      bool emitSurfaceOp(std::uint32_t, std::span<const std::byte>,
                         std::span<const DirectWireHandleRef>,
                         const DirectUpdateTextureDirtySnapshot*) override {
        return true;
      }
      bool emitQueryIssue(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                          std::uint64_t) override {
        return true;
      }
      bool emitReadback(std::span<const std::byte>, std::span<const DirectWireHandleRef>) override {
        return true;
      }
      bool emitPresentTail(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                           std::uint64_t, std::uint64_t) override {
        return true;
      }
      bool commitSubCommandBuffer(bool, std::uint64_t, bool, std::uint64_t) override {
        return true;
      }
      bool drainCommittedPrefixFence() override { return true; }
    };

    R32StubOps ops;
    TbdrLoweringSession session{};
    session.noteDiscardableSurface(core::Handle{101u}, ops);
    session.noteDiscardableSurface(core::Handle{202u}, ops);
    check(session.discardableOnPresentCandidates.size() == 2u,
          "R32 expected depth+stencil candidates for discardable surface 101");
    for (const auto& c : session.discardableOnPresentCandidates) {
      check(c.texId == 101u && (c.aspect == 1u || c.aspect == 2u) && c.subMask == 1u,
            "R32 unexpected discardable candidate");
    }
    session.reset();
    check(session.discardableOnPresentCandidates.empty(),
          "R32 session.reset() must clear discardableOnPresentCandidates");
  }

  // Wave 3 (W3.2): sRGB tile-read rejection in Lean LOWERING_TRACE_V1 and fusion planner/verifier.
  {
    auto makeSrgbTrace = [&](bool isSrgb) {
      TbdrLoweringTrace tr{};
      tr.liveOut.push_back({20u, 0u, 0u});
      tr.d3d9Ops.push_back(TbdrD3d9Op{
          .kind = TbdrD3d9Op::Kind::Clear,
          .opId = 1u,
          .rts = {10u, 0u, 0u, 0u},
          .aspects = 1u,
          .fullCov = true,
          .cTag = 7u,
      });
      tr.d3d9Ops.push_back(TbdrD3d9Op{
          .kind = TbdrD3d9Op::Kind::Draw,
          .opId = 2u,
          .rts = {20u, 0u, 0u, 0u},
          .colorWriteMask = 1u,
          .sampled = {{10u, 0u, 0u}},
      });
      TbdrMetal4Op openOp{.kind = TbdrMetal4Op::Kind::OpenPass};
      openOp.colors.push_back(TbdrM4ColorAttach{
          .texId = 10u,
          .loadAct = 2u,
          .storeAct = 0u,
          .clearOpId = 1u,
          .clearTag = 7u,
          .pixelFormat = isSrgb ? 81u : 80u,
          .isSrgb = isSrgb,
      });
      openOp.colors.push_back(TbdrM4ColorAttach{
          .texId = 20u,
          .loadAct = 1u,
          .storeAct = 1u,
          .pixelFormat = 80u,
          .isSrgb = false,
      });
      openOp.logToPhys = {0u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
      tr.metal4Ops.push_back(openOp);
      TbdrMetal4Op mapOp{.kind = TbdrMetal4Op::Kind::SetSubpassMap};
      mapOp.logToPhys = {1u, 255u, 255u, 255u, 0u, 255u, 255u, 255u};
      mapOp.tileReadPhys = {0u};
      tr.metal4Ops.push_back(mapOp);
      TbdrMetal4Op drawOp{.kind = TbdrMetal4Op::Kind::Draw, .opId = 2u, .colorWriteMask = 1u};
      drawOp.tileReads = {10u};
      drawOp.hasShaderTileInputs = true;
      drawOp.shaderTileInputs = {{0u, 4u}};
      tr.metal4Ops.push_back(drawOp);
      TbdrMetal4Op closeOp{.kind = TbdrMetal4Op::Kind::ClosePass};
      closeOp.finalColorStores = {0u, 1u};
      tr.metal4Ops.push_back(closeOp);
      return serializeLoweringTraceV1(tr);
    };
    const auto vAccept = client.validateLoweringTrace(makeSrgbTrace(false));
    check(vAccept.valid, "W3.2 non-sRGB fused tile-read must be accepted: " + vAccept.reason);
    const auto vReject = client.validateLoweringTrace(makeSrgbTrace(true));
    check(!vReject.valid && vReject.reason.find("sRGB") != std::string::npos,
          "W3.2 sRGB fused tile-read must be rejected for sRGB reason, got: " + vReject.reason);

    MultiSubpassFusionRequest req{};
    req.stageCount = 2u;
    req.stages[0].pass.kind = ChunkPassDag::EventKind::Pass;
    req.stages[0].pass.rtHandles = {10u, 0u, 0u, 0u};
    req.stages[0].pass.rtOwningTex = {10u, 0u, 0u, 0u};
    req.stages[0].rts[0] = {10u, 10u, 64u, 64u, 1u, true, false};
    req.stages[1].pass.kind = ChunkPassDag::EventKind::Pass;
    req.stages[1].pass.rtHandles = {20u, 0u, 0u, 0u};
    req.stages[1].pass.rtOwningTex = {20u, 0u, 0u, 0u};
    req.stages[1].pass.sampledTexIds[0] = 10u;
    req.stages[1].pass.sampledTexCount = 1u;
    req.stages[1].rts[0] = {20u, 20u, 64u, 64u, 1u, true, true};
    req.stages[1].tileReadOwningIds[0] = 10u;
    req.stages[1].tileReadCount = 1u;
    req.stages[1].readsOnlyPixelAligned1To1 = true;
    const auto goodPlan = planMultiSubpassTbdrFusion(req);
    check(goodPlan.eligible && verifyMultiSubpassFusionPlan(req, goodPlan),
          "W3.2 baseline fusion plan must succeed");
    req.stages[0].hasSrgbWrite = true;
    check(!planMultiSubpassTbdrFusion(req).eligible, "W3.2 planner must reject hasSrgbWrite stage");
    check(!verifyMultiSubpassFusionPlan(req, goodPlan),
          "W3.2 verifier must reject hasSrgbWrite stage");
  }

  // A-H4: End-to-end live DirectMetalEncoder -> onCertifiedPassSchedule -> dxmt9-tbdr-validator.
  {
    struct ScheduleCaptureFakeOps final : public DirectMetalBackendOps {
      std::vector<std::string> capturedTraces;
      std::uint64_t nextOwner(core::Handle h) const noexcept {
        switch (h.value) {
          case 10u:
            return 100u;
          case 11u:
            return 110u;
          case 12u:
            return 120u;
          case 13u:
            return 130u;
          default:
            return 0u;
        }
      }
      bool openRenderPass(const std::array<core::Handle, 4>&, core::Handle, const PendingClearState*,
                          ActivePassWriteTextures& writesOut, std::uint8_t, bool) override {
        writesOut.count = 0u;
        return true;
      }
      void closeRenderPass() override {}
      bool emitImmediateClear(const D9CCommandChunkWireClear&, std::span<const D9CRect>,
                              const std::array<core::Handle, 4>&, core::Handle, const D9CViewport&,
                              const D9CRect&, bool) override {
        return true;
      }
      std::uint64_t resolveOwningTextureId(core::Handle h) const override { return nextOwner(h); }
      PendingClearEligibilityInput resolveAttachmentClearFacts(const std::array<core::Handle, 4>& rts,
                                                               core::Handle ds,
                                                               std::uint32_t flags,
                                                               const D9CViewport&, const D9CRect&,
                                                               bool scissorEn) const override {
        PendingClearEligibilityInput f{};
        f.scissorEnabled = scissorEn;
        f.scissorCoversAttachment = !scissorEn;
        f.viewportCoversAttachment = true;
        f.requestedAspects = static_cast<std::uint8_t>(flags & 0x7u);
        f.backingPresentAspects =
            static_cast<std::uint8_t>((rts[0] ? 1u : 0u) | (ds ? (2u | 4u) : 0u));
        f.preservesUnclearedAspects = true;
        return f;
      }
      bool flushDirtyBindingsAndDraw(DirectEncodeState&, std::uint32_t,
                                     const D9CCommandChunkWireDrawHeader&,
                                     std::span<const DirectWireHandleRef>,
                                     std::span<const DirectWireBufferSnapshot>,
                                     const DirectUpData&) override {
        return true;
      }
      bool emitSurfaceOp(std::uint32_t, std::span<const std::byte>,
                         std::span<const DirectWireHandleRef>,
                         const DirectUpdateTextureDirtySnapshot*) override {
        return true;
      }
      bool emitQueryIssue(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                          std::uint64_t) override {
        return true;
      }
      bool emitReadback(std::span<const std::byte>, std::span<const DirectWireHandleRef>) override {
        return true;
      }
      bool emitPresentTail(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                           std::uint64_t, std::uint64_t) override {
        return true;
      }
      bool commitSubCommandBuffer(bool, std::uint64_t, bool, std::uint64_t) override { return true; }
      bool drainCommittedPrefixFence() override { return true; }
      void onCertifiedPassSchedule(std::span<const ChunkPassDag::DagEvent> events,
                                   const CertifiedPassSchedule& schedule) override {
        capturedTraces.push_back(serializeCertifiedScheduleTraceV1(events, schedule));
      }
    };

    auto encodeAndValidate = [&](const SimpleChunk& src, const char* label) {
      DirectWireSlabPool pool{1};
      auto slab = pool.tryAcquire(src.slab.size());
      check(slab.has_value(), std::string(label) + ": slab acquire");
      std::memcpy(slab->data(), src.slab.data(), src.slab.size());
      ValidatedWireChunk chunk{};
      chunk.slab = std::move(*slab);
      chunk.handles = src.handles;
      chunk.chunkSeqId = 99u;
      chunk.recordCount = static_cast<std::uint32_t>(src.recs.size());
      chunk.handleCount = static_cast<std::uint32_t>(src.handles.size());
      chunk.sectionsValidated = true;

      DirectMetalEncoder encoder{};
      ScheduleCaptureFakeOps ops{};
      DirectEncodeChunkOptions opts{};
      opts.passLoweringMode = PassLoweringMode::Tbdr;
      opts.traceLowering = true;
      const auto res = encoder.encodeWireChunk(chunk, ops, opts);
      check(res.succeeded, std::string(label) + ": encodeWireChunk failed");
      check(!ops.capturedTraces.empty(),
            std::string(label) + ": expected live onCertifiedPassSchedule capture");
      for (const auto& tr : ops.capturedTraces) {
        verifyValid(client, tr, 1, label);
      }
      check(chunk.slab.finishDecode() && pool.release(std::move(chunk.slab)),
            std::string(label) + ": slab release");
    };

    // Alternating independent color RTs: A1, B1, A2, B2.
    {
      SimpleChunk ch{};
      ch.handles.clear();
      for (std::uint32_t id : {10u, 11u}) {
        DirectWireHandleRef ref{};
        ref.handle = core::Handle{id};
        ch.handles.push_back(std::move(ref));
      }
      ch.addRt(0u, 0u);
      ch.addDraw();
      ch.addRt(0u, 1u);
      ch.addDraw();
      ch.addRt(0u, 0u);
      ch.addDraw();
      ch.addRt(0u, 1u);
      ch.addDraw();
      ch.seal();
      encodeAndValidate(ch, "live_onCertifiedPassSchedule_alt_color_rt");
    }

    // Shadow-hoist chunk: color A, shadow depth S (RT0 unbound via valid=1 + NULL handle), color A.
    {
      SimpleChunk ch{};
      ch.handles.clear();
      for (std::uint32_t id : {10u, 12u}) {
        DirectWireHandleRef ref{};
        ref.handle = core::Handle{id};
        ch.handles.push_back(std::move(ref));
      }
      auto setRt = [&](std::uint32_t handleIdx) {
        D9CCommandChunkWireRenderTargetBinding rt{};
        rt.slot = 0u;
        rt.valid = 1u;
        rt.handleIndex = handleIdx;
        ch.addRec(D9C_COMMAND_RECORD_APPLY_STATE,
                  makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, rt)}));
      };
      auto setDs = [&](std::uint32_t handleIdx) {
        D9CCommandChunkWireDepthStencilBinding ds{};
        ds.valid = 1u;
        ds.handleIndex = handleIdx;
        ch.addRec(D9C_COMMAND_RECORD_APPLY_STATE,
                  makeDrawPayload({makeSec(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, ds)}));
      };
      setRt(0u);
      setDs(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
      ch.addDraw();
      setRt(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
      setDs(1u);
      ch.addRs(core::RS_Z_ENABLE, 1u);
      ch.addRs(core::RS_Z_WRITE_ENABLE, 1u);
      ch.addDraw();
      setRt(0u);
      setDs(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
      ch.addDraw();
      ch.seal();
      encodeAndValidate(ch, "live_onCertifiedPassSchedule_shadow_hoist");
    }
  }

  client.close();
  std::puts("tbdr_certified_validation_spec OK (positive + 53 mutation rejects + live schedule)");
  return 0;
}
