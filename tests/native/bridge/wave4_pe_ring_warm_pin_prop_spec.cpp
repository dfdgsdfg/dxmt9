#include "pe/d3d9_pe_hot_child_header.hpp"
#include "pe/d3d9_pe_producer.hpp"
#include "pe/d3d9_pe_semantic_owner.hpp"
#include "pe/d3d9_pe_stateblock_transaction.hpp"
#include "provider/device_c_chunk_validate.hpp"
#include "provider/device_c_warm_pin_cache.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <vector>

struct RefCounter {
  std::uint32_t refs = 1u;
};
struct D9CSurface : RefCounter {};
struct D9CTexture : RefCounter {};
struct D9CBuffer : RefCounter {};
struct D9CShader : RefCounter {};
struct D9CVertexDecl : RefCounter {};
struct D9CQuery : RefCounter {};

extern "C" void dxmt9c_surface_addref(D9CSurface* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_surface_release(D9CSurface* p) {
  return --p->refs;
}
extern "C" void dxmt9c_texture_addref(D9CTexture* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_texture_release(D9CTexture* p) {
  return --p->refs;
}
extern "C" void dxmt9c_buffer_addref(D9CBuffer* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_buffer_release(D9CBuffer* p) {
  return --p->refs;
}
extern "C" void dxmt9c_shader_addref(D9CShader* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_shader_release(D9CShader* p) {
  return --p->refs;
}
extern "C" void dxmt9c_vdecl_addref(D9CVertexDecl* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_vdecl_release(D9CVertexDecl* p) {
  return --p->refs;
}
extern "C" void dxmt9c_query_addref(D9CQuery* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_query_release(D9CQuery* p) {
  return --p->refs;
}

namespace {

using namespace dxmt9::d3d9;
using namespace dxmt9::d3d9::pe;

unsigned gChecks = 0u;

void check(bool cond, const char* msg) {
  ++gChecks;
  if (!cond) {
    std::cerr << "FAIL: " << msg << '\n';
    std::exit(1);
  }
}

template <std::uint32_t Kind, typename T>
PeLocalObjectRef<Kind> localRef(T* obj, std::uint64_t objectId,
                                std::uint32_t generation = 1u) noexcept {
  PeLocalObjectRef<Kind> ref{};
  ref.identity = D9CWireObjectIdentity{
      .kind = Kind,
      .generation = generation,
      .objectId = objectId,
  };
  ref.object = obj;
  return ref;
}

D9CCommandChunkProducerIdentity makeTestProducerIdentity() noexcept {
  return D9CCommandChunkProducerIdentity{
      .firstEventOrdinal = 1u,
      .lastEventOrdinal = 2u,
      .firstSourceOrdinal = 1u,
      .lastSourceOrdinal = 2u,
  };
}

// ---------------------------------------------------------------------------
// Property 1: SplitFixed* shadow layout & live-vs-pending differential oracle
// ---------------------------------------------------------------------------
void testSplitFixedShadowProperty() {
  static_assert(sizeof(PeHotStateShadow) == 5952u);
  static_assert(sizeof(PendingRenderStateTableView) == sizeof(void*));
  static_assert(sizeof(PendingTssTableView) == sizeof(void*));
  static_assert(sizeof(PendingSamplerStateTableView) == sizeof(void*));
  static_assert(sizeof(PendingTypedTransformTableView) == sizeof(void*));

  PeHotStateShadow sut;
  std::array<std::uint32_t, kPeRenderStateSlots> refRs{};
  std::array<bool, kPeRenderStateSlots> refRsPend{};
  std::array<std::array<std::uint32_t, kPeTextureStageStateSlots>, kPeTextureStageSlots> refTss{};
  std::array<std::array<bool, kPeTextureStageStateSlots>, kPeTextureStageSlots> refTssPend{};
  std::array<std::array<std::uint32_t, kPeSamplerStateSlots>, kPeSamplerSlots> refSmp{};
  std::array<std::array<bool, kPeSamplerStateSlots>, kPeSamplerSlots> refSmpPend{};

  std::mt19937 rng(0x57A0DE55u);
  for (unsigned step = 0u; step < 500u; ++step) {
    const unsigned op = rng() % 5u;
    if (op == 0u) {
      const std::uint32_t state = static_cast<std::uint32_t>(rng() % 220u);
      const std::uint32_t val = static_cast<std::uint32_t>(rng());
      sut.transition().setRenderState(renderStateSlotKey(state), val);
      if (state < kPeRenderStateSlots) {
        refRs[state] = val;
        refRsPend[state] = true;
      }
    } else if (op == 1u) {
      const std::uint32_t stage = static_cast<std::uint32_t>(rng() % kPeTextureStageSlots);
      const std::uint32_t type = static_cast<std::uint32_t>(rng() % 34u);
      const std::uint32_t val = static_cast<std::uint32_t>(rng());
      sut.transition().setTextureStageState(textureStageIndexKey(stage),
                                            textureStageStateTypeKey(type), val);
      if (type < kPeTextureStageStateSlots) {
        refTss[stage][type] = val;
        refTssPend[stage][type] = true;
      }
    } else if (op == 2u) {
      const std::uint32_t smp = static_cast<std::uint32_t>(rng() % kPeFragmentSamplerSlots);
      const std::uint32_t type = 1u + static_cast<std::uint32_t>(rng() % 13u);
      const std::uint32_t val = static_cast<std::uint32_t>(rng());
      SamplerIndex smpKey;
      SamplerStateType typeKey;
      if (samplerIndexKey(smp, smpKey) && samplerStateTypeKey(type, typeKey)) {
        sut.transition().setSamplerState(smpKey, typeKey, val);
        refSmp[rawSlot(smpKey)][rawSlot(typeKey)] = val;
        refSmpPend[rawSlot(smpKey)][rawSlot(typeKey)] = true;
      }
    } else if (op == 3u) {
      D9CMatrix m{};
      m.m[0] = static_cast<float>((rng() % 100u) + 1u);
      m.m[15] = 1.0f;
      const std::uint32_t tfType = 256u + static_cast<std::uint32_t>(rng() % 8u);
      sut.transition().setTransform(transformStateKey(tfType), m);
    } else {
      auto c = sut.consume();
      c.acceptAllRenderStates();
      c.acceptAllTextureStageStates();
      c.acceptAllSamplerStates();
      c.acceptAllTransforms();
      refRsPend.fill(false);
      for (auto& row : refTssPend)
        row.fill(false);
      for (auto& row : refSmpPend)
        row.fill(false);
    }

    // Verify all pending render states read identically from single live backing.
    const auto pendRs = static_cast<const PeHotStateShadow&>(sut).pendingRenderStates();
    std::size_t rsSeen = 0u;
    pendRs.forEach([&](RenderStateSlot s, std::uint32_t v) noexcept {
      const std::uint32_t slot = rawSlot(s);
      check(slot < kPeRenderStateSlots && refRsPend[slot] && refRs[slot] == v,
            "SplitFixedStateTable value & pending mask match oracle");
      ++rsSeen;
    });
    const std::size_t refRsCount =
        static_cast<std::size_t>(std::count(refRsPend.begin(), refRsPend.end(), true));
    check(rsSeen == refRsCount, "SplitFixedStateTable pending count exact");
  }
}

// ---------------------------------------------------------------------------
// Property 2: DirectWireWarmPinCache 2,000-chunk no-UAF / no-leak / hit-rate
// ---------------------------------------------------------------------------
struct MockWarmObject {
  std::atomic<int> refs{1};
  std::uint64_t lastReferencedSeq = 0u;
  std::uint64_t objectId = 0u;
  std::uint32_t kind = D9C_CHUNK_HANDLE_KIND_TEXTURE;
  std::uint32_t generation = 1u;
  bool freed = false;
};

std::uint64_t gSimCompletedSeq = 0u;
bool gSimDrainActive = false;

void mockReleaseThunk(void* p) noexcept {
  auto* obj = static_cast<MockWarmObject*>(p);
  const int prev = obj->refs.fetch_sub(1, std::memory_order_acq_rel);
  check(prev >= 1, "MockWarmObject refcount underflow");
  if (prev == 1) {
    check(gSimDrainActive || obj->lastReferencedSeq <= gSimCompletedSeq,
          "Zero UAF: warm-pin object freed only after completedSeq >= lastUsed");
    obj->freed = true;
  }
}

dxmt9::direct_wire::DirectWireOwner::Release mockThunkFn(std::uint32_t kind) noexcept {
  return kind == D9C_CHUNK_HANDLE_KIND_TEXTURE ? &mockReleaseThunk : nullptr;
}

void testWarmPinCacheProperty() {
  constexpr std::size_t kPoolSize = 64u;
  std::vector<MockWarmObject> pool(kPoolSize);
  for (std::size_t i = 0u; i < kPoolSize; ++i) {
    pool[i].objectId = 0x100000000ull | (i + 1u);
    pool[i].refs.store(1, std::memory_order_relaxed);
  }

  gSimCompletedSeq = 0u;
  gSimDrainActive = false;
  DirectWireWarmPinCache cache;
  std::mt19937 rng(0xCA3E2000u);

  struct InFlightChunk {
    std::uint64_t seq = 0u;
    std::vector<dxmt9::direct_wire::DirectWireOwner> fallbackOwners;
    std::vector<MockWarmObject*> usedObjs;
  };
  std::vector<InFlightChunk> inFlight;

  std::vector<void*> resolvedObjects;
  std::vector<std::uint8_t> warmHit;
  std::vector<std::uint32_t> touchedSlots;
  std::vector<std::size_t> uniqueMissIdx;
  std::vector<std::size_t> missGroupIdx;
  std::vector<D9CCommandChunkWireHandleEntry> uniqueMissEntries;
  std::vector<void*> resolvedUnique;
  std::vector<std::uint8_t> attachFallback;

  constexpr std::uint64_t kTotalChunks = 2000u;
  for (std::uint64_t seq = 1u; seq <= kTotalChunks; ++seq) {
    // Advance GPU watermark with lag <= 6 so in-flight protection is stressed.
    if (seq > 6u && (rng() % 2u) == 0u) {
      gSimCompletedSeq = seq - 6u;
      inFlight.erase(
          std::remove_if(inFlight.begin(), inFlight.end(),
                         [](const InFlightChunk& c) { return c.seq <= gSimCompletedSeq; }),
          inFlight.end());
    }

    std::vector<D9CCommandChunkWireHandleEntry> handles;
    const std::size_t handleCount = 8u + (rng() % 12u);
    std::vector<MockWarmObject*> chunkObjs;
    for (std::size_t h = 0u; h < handleCount; ++h) {
      // 92% hot working set (first 24 objects) -> >95% steady-state hit rate
      // after warmup + intra-chunk duplicate stress.
      const std::size_t idx =
          (rng() % 100u) < 92u ? (rng() % 24u) : (24u + (rng() % (kPoolSize - 24u)));
      auto& obj = pool[idx];
      check(!obj.freed, "Referenced handle is alive at ingress");
      chunkObjs.push_back(&obj);
      handles.push_back(D9CCommandChunkWireHandleEntry{
          .kind = obj.kind,
          .generation = obj.generation,
          .objectId = obj.objectId,
      });
    }

    touchedSlots.clear();
    cache.lookupAndBeginCapture(handles, resolvedObjects, warmHit, touchedSlots, uniqueMissIdx,
                                missGroupIdx, uniqueMissEntries);
    if (!uniqueMissEntries.empty()) {
      resolvedUnique.resize(uniqueMissEntries.size());
      for (std::size_t m = 0u; m < uniqueMissEntries.size(); ++m) {
        const std::size_t poolIdx =
            static_cast<std::size_t>(uniqueMissEntries[m].objectId & 0xffffffffu) - 1u;
        pool[poolIdx].refs.fetch_add(1, std::memory_order_acq_rel);
        resolvedUnique[m] = &pool[poolIdx];
      }
      cache.insertMissesAndBeginCapture(handles, uniqueMissIdx, resolvedUnique, mockThunkFn,
                                        gSimCompletedSeq, resolvedObjects, warmHit, touchedSlots,
                                        missGroupIdx, attachFallback);
    } else {
      attachFallback.assign(handles.size(), 0u);
    }

    InFlightChunk chunkRec;
    chunkRec.seq = seq;
    chunkRec.usedObjs = chunkObjs;
    for (std::size_t i = 0u; i < handles.size(); ++i) {
      check(resolvedObjects[i] == chunkObjs[i], "Resolved object pointer matches");
      if (chunkRec.usedObjs[i]->lastReferencedSeq < seq) {
        chunkRec.usedObjs[i]->lastReferencedSeq = seq;
      }
      if (attachFallback[i] != 0u) {
        chunkRec.fallbackOwners.emplace_back(resolvedObjects[i], &mockReleaseThunk);
      }
    }
    {
      auto sortedSlots = touchedSlots;
      std::sort(sortedSlots.begin(), sortedSlots.end());
      check(std::adjacent_find(sortedSlots.begin(), sortedSlots.end()) == sortedSlots.end(),
            "WarmPinCache touchedSlots must be deduplicated per capture");
    }
    cache.finishCapture(touchedSlots, seq, true);
    inFlight.push_back(std::move(chunkRec));

    if ((seq % 25u) == 0u) {
      cache.sweepIdle(gSimCompletedSeq, 2u);
    }
  }

  gSimCompletedSeq = kTotalChunks;
  inFlight.clear();
  gSimDrainActive = true;
  cache.drainAll();

  const auto st = cache.stats();
  check(st.liveEntries == 0u, "WarmPinCache liveEntries == 0 after drainAll");
  const double hitRate = static_cast<double>(st.hits) / static_cast<double>(st.hits + st.misses);
  check(hitRate > 0.95, "WarmPinCache hit rate > 95% on hot working set");

  // Release initial pool ref -> all refcounts must return cleanly to 0.
  for (auto& obj : pool) {
    mockReleaseThunk(&obj);
    check(obj.freed && obj.refs.load(std::memory_order_relaxed) == 0,
          "No reference leak after drainAll");
  }
}

// ---------------------------------------------------------------------------
// Property 3: PayloadFirst + importPrevalidatedCommandChunk + COMMIT_SHARED_UPLOAD_RANGES
// ---------------------------------------------------------------------------
void testPayloadFirstAndPrevalidatedProperty() {
  using ProdOwner = PeSemanticBatchOwner<64u, 256u, (1u << 20u), 1024u, 2048u>;
  ProdOwner owner;
  alignas(16) std::array<std::byte, 65536u> ringSlot{};
  check(owner.attachDirectRingSlot(ringSlot.data(), ringSlot.size(), 3u),
        "attachDirectRingSlot succeeds on empty aligned owner");
  check(owner.hasDirectRingSlot() && owner.directRingSlotIndex() == 3u,
        "directRingSlotIndex matches attached slot");

  const std::array<D9CBufferRangeUpload, 3> ranges{{
      {.objectId = 0x101u,
       .generation = 1u,
       .dstOffset = 0u,
       .srcOffset = 0u,
       .size = 128u,
       .flags = D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE,
       .reserved = 0u},
      {.objectId = 0x102u,
       .generation = 1u,
       .dstOffset = 64u,
       .srcOffset = 128u,
       .size = 256u,
       .flags = D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD,
       .reserved = 0u},
      {.objectId = 0x103u,
       .generation = 1u,
       .dstOffset = 0u,
       .srcOffset = 384u,
       .size = 64u,
       .flags = D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE,
       .reserved = 0u},
  }};
  check(owner.tryAppendCommitSharedUploadRanges(ranges, 512u, 1u, 1u),
        "tryAppendCommitSharedUploadRanges admits into PayloadFirst slot");

  D9CCommandChunkWireDrawHeader dpHdr{};
  dpHdr.primitiveType = 4u;
  dpHdr.primitiveCount = 2u;
  check(owner.tryAppendZeroDeltaDrawRecord(PeSemanticProducerKind::DrawPrimitive,
                                           D9C_COMMAND_RECORD_DRAW_PRIMITIVE, dpHdr, 2u, 2u),
        "DrawPrimitive appends after CommitSharedUploadRanges");

  PeSemanticExactFixedEmission pfEmission{};
  check(owner.emitDirectRingSlot(pfEmission) && pfEmission.valid(),
        "emitDirectRingSlot seals in-place into ringSlot");
  check(pfEmission.wire.data() == ringSlot.data(),
        "emitDirectRingSlot emits zero-copy in-place at ringSlot base");
  check(pfEmission.header.payloadArenaOffset == 64u &&
            pfEmission.header.recordTableOffset >= 64u + pfEmission.header.payloadArenaSize,
        "PayloadFirst header layout puts payload at 64 before recordTable");

  CommandChunkEnvelope env{
      .version = D9C_COMMAND_CHUNK_VERSION,
      .recordCount = pfEmission.header.recordCount,
      .handleCount = pfEmission.header.handleCount,
      .producerIdentity = makeTestProducerIdentity(),
  };
  check(validatePayloadFirstCommandChunk(pfEmission.wire, env).valid(),
        "validatePayloadFirstCommandChunk accepts sealed ring slot");

  ImportedChunkView imported{};
  check(importPrevalidatedCommandChunk(pfEmission.wire, env, imported) &&
            imported.records.size() == 2u &&
            imported.records[0].type == D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES,
        "importPrevalidatedCommandChunk imports valid PayloadFirst chunk");

  // Hardened rejection checks on corrupted PayloadFirst blobs:
  std::vector<std::byte> bad(pfEmission.wire.begin(), pfEmission.wire.end());
  auto corruptHeader = [&](auto mutateFn, const char* reason) {
    std::vector<std::byte> copy = bad;
    D9CCommandChunkWireHeader h{};
    std::memcpy(&h, copy.data(), sizeof(h));
    mutateFn(h, copy);
    std::memcpy(copy.data(), &h, sizeof(h));
    ImportedChunkView out{};
    check(!importPrevalidatedCommandChunk(copy, env, out), reason);
  };
  corruptHeader(
      [](D9CCommandChunkWireHeader& h, auto&) { h.recordTableOffset = h.payloadArenaOffset; },
      "importPrevalidatedCommandChunk rejects overlapping record & payload regions");
  corruptHeader([](D9CCommandChunkWireHeader& h, auto&) { h.recordTableOffset = 16u; },
                "importPrevalidatedCommandChunk rejects region overlapping wire header");
  corruptHeader(
      [](D9CCommandChunkWireHeader& h, std::vector<std::byte>& copy) {
        auto* recs =
            reinterpret_cast<D9CCommandChunkWireRecordHeader*>(copy.data() + h.recordTableOffset);
        recs[0].payloadSize = h.payloadArenaSize + 4u;
      },
      "importPrevalidatedCommandChunk rejects OOB record payload slice");
  corruptHeader(
      [](D9CCommandChunkWireHeader& h, std::vector<std::byte>& copy) {
        auto* recs =
            reinterpret_cast<D9CCommandChunkWireRecordHeader*>(copy.data() + h.recordTableOffset);
        recs[0].handleCount = 1u;
      },
      "importPrevalidatedCommandChunk rejects OOB record handle slice");
  corruptHeader(
      [](D9CCommandChunkWireHeader& h, std::vector<std::byte>& copy) {
        auto* recs =
            reinterpret_cast<D9CCommandChunkWireRecordHeader*>(copy.data() + h.recordTableOffset);
        recs[0].type = 99u;
      },
      "importPrevalidatedCommandChunk rejects invalid opcode");

  check(owner.settle(false) && !owner.hasDirectRingSlot(),
        "settle clears directRingSlot attachment");
}

// ---------------------------------------------------------------------------
// Property 4: FFP & UP single-pass fast path differential vs SparseStatePlan
// ---------------------------------------------------------------------------
void testFfpAndUpSinglePassDifferential() {
  using ProdOwner = PeSemanticBatchOwner<64u, 256u, (1u << 20u), 1024u, 2048u>;
  D9CTexture tex0{};
  D9CBuffer vb0{};
  D9CVertexDecl decl0{};
  D9CSurface rt0{};
  const auto tex0Wire = localRef<D9C_CHUNK_HANDLE_KIND_TEXTURE>(&tex0, 0x7101u);
  const auto vb0Wire = localRef<D9C_CHUNK_HANDLE_KIND_BUFFER>(&vb0, 0x7201u);
  const auto decl0Wire = localRef<D9C_CHUNK_HANDLE_KIND_VERTEX_DECL>(&decl0, 0x7301u);
  const auto rt0Wire = localRef<D9C_CHUNK_HANDLE_KIND_SURFACE>(&rt0, 0x7401u);

  auto populateFfpAndBindings = [&](PeHotStateShadow& s, PeConstShadowBlock& c, PeBindingView& b) {
    b.textures[0] = tex0Wire;
    b.streams[0].buffer = vb0Wire;
    b.streams[0].stride = 16u;
    b.vdecl = decl0Wire;
    b.renderTargets[0] = rt0Wire;
    auto tr = s.transition();
    tr.setRenderState(renderStateSlotKey(7u), 1u);
    s.writer().pendingTextureMask() = 1u;
    s.writer().pendingVdecl() = true;
    s.writer().pendingRtMask() = 1u;

    D9CMaterial mat{};
    mat.diffuse.r = 1.0f;
    mat.diffuse.a = 1.0f;
    tr.setMaterial(mat);

    std::array<float, 4> cp0{0.0f, 1.0f, 0.0f, 0.5f};
    std::array<float, 4> cp2{1.0f, 0.0f, 0.0f, 0.25f};
    tr.setClipPlane(0u, cp0.data());
    tr.setClipPlane(2u, cp2.data());

    D9CMatrix world{};
    world.m[0] = world.m[5] = world.m[10] = world.m[15] = 1.0f;
    D9CMatrix view = world;
    view.m[14] = -5.0f;
    tr.setTransform(transformStateKey(256u), world);
    tr.setTransform(transformStateKey(2u), view);

    D9CLight light{};
    light.type = 3u;
    light.diffuse.r = 0.8f;
    tr.setLight(0u, light);
    tr.setLightEnable(0u, true);
    tr.setLightEnable(3u, false);

    c.vsConstF.values.assign(16u * 2u, 0x3fu);
    c.vsConstF.markDirtyRange(0u, 2u);
    c.vsConstF.dirtyStart = 0u;
    c.vsConstF.dirtyEnd = 2u;
  };

  auto appendRef = [&](ProdOwner& owner, PeHotStateShadow& shadow, PeConstShadowBlock& constants,
                       const PeBindingView& bindings, const PeDrawPayloads& payloads,
                       PeSemanticProducerKind prod, const PeDrawParams& p, std::uint64_t ord) {
    dxmt9::core::ThreadOwnershipToken ownerThread;
    ownerThread.bindToCurrentThread();
    std::recursive_mutex mutex;
    RecorderLockGuard guard(mutex, false);
    SparseStatePlan plan;
    const bool ok = guard.withCapability(ownerThread, 1u, [&](const auto& access) noexcept {
      PeChunkContext chunk{};
      if (!buildSparseStatePlan(access, shadow, constants, bindings, payloads, p, true, plan) ||
          (!plan.destination().chunkContextFinalized &&
           !finalizeSparseStatePlanChunkContext(access, chunk, plan))) {
        return false;
      }
      const auto acc =
          settleRecorderAppend({.phase = AppendSettlement::Prepared, .appendSucceeded = true});
      return owner.tryAppendSparseStatePlan(
          access, plan, prod, p.recordType, D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, ord, ord,
          [&]() noexcept { return acceptSparseStatePlan(access, shadow, constants, plan, acc); });
    });
    check(ok, "Reference SparseStatePlan FFP/UP append succeeded");
  };

  ProdOwner refOwner;
  ProdOwner fastOwner;
  PeHotStateShadow refShadow{}, fastShadow{};
  PeConstShadowBlock refConst{}, fastConst{};
  PeBindingView refBind{}, fastBind{};

  // Record 1: DrawPrimitiveUP with full FFP state + vertex tail
  std::array<std::uint8_t, 3 * 16> vtxBytes{};
  for (std::size_t i = 0u; i < vtxBytes.size(); ++i) {
    vtxBytes[i] = static_cast<std::uint8_t>(i * 3u + 1u);
  }
  PeDrawPayloads up1Payloads{};
  up1Payloads.upVertex = std::as_bytes(std::span<const std::uint8_t>(vtxBytes));

  PeDrawParams dpUp{
      .recordType = D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
      .primitiveType = 4u,
      .primitiveCount = 1u,
      .stride = 16u,
  };
  D9CCommandChunkWireDrawHeader dpUpHdr{};
  dpUpHdr.primitiveType = dpUp.primitiveType;
  dpUpHdr.primitiveCount = dpUp.primitiveCount;
  dpUpHdr.stride = dpUp.stride;

  populateFfpAndBindings(refShadow, refConst, refBind);
  populateFfpAndBindings(fastShadow, fastConst, fastBind);
  appendRef(refOwner, refShadow, refConst, refBind, up1Payloads,
            PeSemanticProducerKind::DrawPrimitiveUp, dpUp, 1u);
  ProdOwner::PeDirectSparseDrawReceipt receipt1{};
  check(fastOwner.tryAppendDirectSparseDrawRecord(
            PeSemanticProducerKind::DrawPrimitiveUp, dpUp.recordType, dpUpHdr, fastShadow,
            fastConst, fastBind, true, 0u, false, 0u, false, 1u, 1u, receipt1, up1Payloads) &&
            !fastShadow.hasPendingHotState() && !fastConst.anyDirty(),
        "Direct-sparse DrawPrimitiveUP + FFP admits in single pass");

  // Record 2: DrawIndexedPrimitiveUP with 16-bit index data + vertex data (needs 2-byte pad between!)
  std::array<std::uint16_t, 3> idxVals{0u, 1u, 2u};
  std::array<std::uint8_t, 4 * 16> vtx2Bytes{};
  for (std::size_t i = 0u; i < vtx2Bytes.size(); ++i) {
    vtx2Bytes[i] = static_cast<std::uint8_t>(i + 0x40u);
  }
  PeDrawPayloads up2Payloads{};
  up2Payloads.upIndex = std::as_bytes(std::span<const std::uint16_t>(idxVals));
  up2Payloads.upVertex = std::as_bytes(std::span<const std::uint8_t>(vtx2Bytes));
  PeDrawParams dipUp{
      .recordType = D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP,
      .primitiveType = 4u,
      .numVertices = 4u,
      .primitiveCount = 1u,
      .stride = 16u,
      .indexFormat = 101u,
  };
  D9CCommandChunkWireDrawHeader dipUpHdr{};
  dipUpHdr.primitiveType = dipUp.primitiveType;
  dipUpHdr.numVertices = dipUp.numVertices;
  dipUpHdr.primitiveCount = dipUp.primitiveCount;
  dipUpHdr.stride = dipUp.stride;
  dipUpHdr.indexFormat = dipUp.indexFormat;

  appendRef(refOwner, refShadow, refConst, refBind, up2Payloads,
            PeSemanticProducerKind::DrawIndexedPrimitiveUp, dipUp, 2u);
  ProdOwner::PeDirectSparseDrawReceipt receipt2{};
  check(fastOwner.tryAppendDirectSparseDrawRecord(
            PeSemanticProducerKind::DrawIndexedPrimitiveUp, dipUp.recordType, dipUpHdr, fastShadow,
            fastConst, fastBind, true, 0u, false, 0u, false, 2u, 2u, receipt2, up2Payloads),
        "Direct-sparse DrawIndexedPrimitiveUP admits in single pass");

  PeSemanticExactFixedEmission refExact{}, fastExact{};
  check(refOwner.emitExactFixed(refExact) && fastOwner.emitExactFixed(fastExact) &&
            refExact.wireBytes == fastExact.wireBytes &&
            std::equal(refExact.wire.begin(), refExact.wire.end(), fastExact.wire.begin()),
        "FFP + DrawPrimitiveUP + DrawIndexedPrimitiveUP match SparseStatePlan byte-for-byte");
}

// ---------------------------------------------------------------------------
// Property 5: Stages 1-3 PE Hot-Path Diet (pendingCategoryMask_, sized
// PeConstShadowBlock + single-scan PeConstDirtySummary, lazy StateBlockRecorded
// / transforms_, and PeHotChildHeader vtable-guarded inline bind & ref swap)
// ---------------------------------------------------------------------------
void testPeHotPathDietAndInlineBindProperty() {
  // 5A. Structural footprint assertions proving hot/cold separation.
  static_assert(sizeof(PeConstShadowBlock) < 9200u,
                "PeConstShadowBlock must use right-sized inline storage (<9.2 KB)");
  static_assert(sizeof(PeStateBlockTransactionState) < 1024u,
                "PeStateBlockTransactionState must heap-allocate cold ~50 KB StateBlockRecorded");

  // 5B. Randomized pendingCategoryMask_ exactness across Transition, partial
  //     Consumer accepts, lazy transforms_, and value copy/move.
  {
    PeHotStateShadow shadow;
    std::mt19937 rng(0x5A17C0DEu);
    for (int step = 0; step < 500; ++step) {
      const int op = static_cast<int>(rng() % 14);
      switch (op) {
        case 0:
          (void)shadow.transition().trySetRenderStateFast(
              renderStateSlotKey(static_cast<std::uint32_t>(rng() % 32u)),
              static_cast<std::uint32_t>(rng()), D9C_DRAW_PACKET_MAX_RENDER_STATES);
          break;
        case 1:
          (void)shadow.transition().trySetTextureStageStateFast(
              textureStageIndexKey(static_cast<std::uint32_t>(rng() % 4u)),
              textureStageStateTypeKey(1u + static_cast<std::uint32_t>(rng() % 10u)),
              static_cast<std::uint32_t>(rng()), D9C_DRAW_PACKET_MAX_TSS);
          break;
        case 2:
          (void)shadow.transition().trySetSamplerStateFast(
              SamplerIndex::fromRaw(static_cast<std::uint32_t>(rng() % 8u)),
              SamplerStateType::fromRaw(1u + static_cast<std::uint32_t>(rng() % 12u)),
              static_cast<std::uint32_t>(rng()), D9C_DRAW_PACKET_MAX_SAMPLER);
          break;
        case 3:
          shadow.transition().bindTexture(static_cast<std::uint32_t>(rng() % 8u), []() noexcept {});
          break;
        case 4:
          shadow.transition().bindRenderTarget(static_cast<std::uint32_t>(rng() % 4u),
                                               []() noexcept {});
          break;
        case 5: {
          D9CMatrix m = identityTransformMatrix();
          m.m[12] = static_cast<float>(step);
          shadow.transition().setTransform(transformStateKey(kD3dTsWorld), m);
          break;
        }
        case 6:
          shadow.transition().setViewport(D9CViewport{0u, 0u, 640u, 480u, 0.0f, 1.0f});
          break;
        case 7:
          shadow.consume().acceptRenderTarget(static_cast<std::uint32_t>(rng() % 4u));
          break;
        case 8:
          shadow.consume().acceptTexture(static_cast<std::uint32_t>(rng() % 8u));
          break;
        case 9:
          shadow.consume().acceptAllRenderStates();
          break;
        case 10:
          shadow.consume().acceptAllTextureStageStates();
          break;
        case 11:
          shadow.consume().acceptAllSamplerStates();
          break;
        case 12:
          shadow.consume().acceptAllTransforms();
          break;
        case 13:
          shadow.consume().clearPendingHotState();
          break;
      }
      check(shadow.pendingCategoryMask() == shadow.computeExactPendingCategoryMask(),
            "pendingCategoryMask_ must exactly equal recomputed pending category bits");
      check(shadow.hasPendingHotState() == (shadow.computeExactPendingCategoryMask() != 0u),
            "hasPendingHotState() matches exact category mask");
    }
    // Deep-copy preservation of lazy transforms_
    PeHotStateShadow copy = shadow;
    check(copy.pendingCategoryMask() == shadow.pendingCategoryMask(),
          "Copied PeHotStateShadow preserves pendingCategoryMask_");
  }

  // 5C. Sized PeConstShadowBlock + single-scan PeConstDirtySummary + UMA batch
  //     clear preserving dirty registers >= boundMaxConstF.
  {
    PeConstShadowBlock consts;
    std::array<float, 4> lowVal{1.0f, 2.0f, 3.0f, 4.0f};
    std::array<float, 4> highVal{5.0f, 6.0f, 7.0f, 8.0f};
    ValidatedConstWrite<16u>::withCheckedRange<256u>(
        4u, 1u, lowVal.data(), [&](const auto& w) { w.applyLive(consts.vsConstF); }, [] {}, [] {});
    ValidatedConstWrite<16u>::withCheckedRange<256u>(
        64u, 1u, highVal.data(), [&](const auto& w) { w.applyLive(consts.vsConstF); }, [] {},
        [] {});
    const auto summary = consts.computeDirtySummary(/*vsFloatLimit=*/32u, /*psFloatLimit=*/32u);
    check(summary.ranges[0].active && summary.ranges[0].start == 4u && summary.ranges[0].end == 5u,
          "Single-scan PeConstDirtySummary computes tight range strictly below limit");
    // Batch-clear bank [0..32) without losing dirty reg 64 >= limit!
    const bool needsRecompute = consts.vsConstF.clearDirtyBitsNoRecompute(0u, 32u);
    check(needsRecompute, "Clearing low range while high dirty exists requests recompute");
    consts.vsConstF.recomputeDirtyBounds();
    check(consts.vsConstF.dirty() && consts.vsConstF.dirtyStart == 64u &&
              consts.vsConstF.dirtyEnd == 65u,
          "UMA batch clear + recomputeDirtyBounds preserves dirty regs >= limit");
    // Verify copy preserves right-sized inline buffers
    PeConstShadowBlock constsCopy = consts;
    check(constsCopy.vsConstF.values == consts.vsConstF.values,
          "Copied PeConstShadowBlock preserves inline constant values");
  }

  // 5D. Lazy PeStateBlockTransactionState lifecycle & isIdle() single-branch.
  {
    PeStateBlockTransactionState tx;
    check(tx.isIdle() && tx.writeAllowed() && !tx.isRecording(), "Initial tx is Idle");
    auto noopRelease = [](auto) noexcept {};
    check(tx.beginAccepted(noopRelease), "BeginStateBlock lazily allocates StateBlockRecorded");
    check(!tx.isIdle() && tx.isRecording(), "Tx transitions to Recording");
    check(tx.withRecordingWriter(
              [](auto& w) noexcept { w.renderStates().set(renderStateSlotKey(7u), 123u); }),
          "Recording writer writes into lazily allocated StateBlockRecorded");
    std::uint32_t recordedVal = 0u;
    check(tx.recordedSnapshot().renderStates().get(renderStateSlotKey(7u), recordedVal) &&
              recordedVal == 123u,
          "Recorded snapshot exposes lazily written RS");
    tx.discardAll(noopRelease);
    check(!tx.isIdle() && !tx.writeAllowed(), "Teardown enters Terminal");
  }

  // 5E. PeHotChildHeader layout, vtable-guarded inline validation & non-virtual
  //     refcount swap (matching PeHotPathDietAndInlineBind.tla Contract 3).
  {
    struct MockComInterface {
      virtual ~MockComInterface() = default;
      virtual std::uint32_t AddRef() noexcept = 0;
      virtual std::uint32_t Release() noexcept = 0;
    };
    struct MockNativeChild final : public MockComInterface {
      PeHotShaderHeader hot_{};
      std::uint32_t* virtualReleaseCalls = nullptr;
      bool* destroyedFlag = nullptr;

      MockNativeChild(IDirect3DDevice9* dev, std::uint64_t objId, std::uint16_t maxConstF,
                      bool indexed, std::uint32_t* relCalls, bool* destroyed)
          : virtualReleaseCalls(relCalls), destroyedFlag(destroyed) {
        verifyHotChildLayout(static_cast<MockComInterface*>(this), &hot_);
        hot_.ownerDevice = dev;
        hot_.constMeta.maxConstF = maxConstF;
        hot_.constMeta.indexedFloat = indexed;
        hot_.constMeta.liveFloat[0] = 1u << 7u;
        hot_.kind = static_cast<std::uint8_t>(D9C_CHUNK_HANDLE_KIND_SHADER);
        hot_.wire.object = this;
        hot_.wire.identity = {
            .kind = D9C_CHUNK_HANDLE_KIND_SHADER,
            .generation = 1u,
            .objectId = objId,
        };
      }
      std::uint32_t AddRef() noexcept override { return hot_.addRef(); }
      std::uint32_t Release() noexcept override {
        if (virtualReleaseCalls) ++(*virtualReleaseCalls);
        const std::uint32_t r = hot_.decRef();
        if (r == 0u && destroyedFlag) *destroyedFlag = true;
        return r;
      }
    };
    struct MockForeignChild final : public MockComInterface {
      std::uint32_t AddRef() noexcept override { return 1u; }
      std::uint32_t Release() noexcept override { return 1u; }
    };

    std::atomic<const void*> testVtable{nullptr};
    auto* const fakeDevA = reinterpret_cast<IDirect3DDevice9*>(std::uintptr_t{0x1000u});
    auto* const fakeDevB = reinterpret_cast<IDirect3DDevice9*>(std::uintptr_t{0x2000u});
    std::uint32_t relCalls1 = 0u, relCalls2 = 0u;
    bool destroyed1 = false, destroyed2 = false;
    MockNativeChild obj1(fakeDevA, 101u, 48u, true, &relCalls1, &destroyed1);
    MockNativeChild obj2(fakeDevA, 102u, 16u, false, &relCalls2, &destroyed2);
    MockNativeChild wrongDev(fakeDevB, 103u, 8u, false, nullptr, nullptr);
    MockForeignChild foreign;

    publishHotChildVtable(testVtable, static_cast<MockComInterface*>(&obj1));
    // Foreign and wrong-device objects MUST fail fast validation!
    check(tryFastValidateHotChild(static_cast<MockComInterface*>(&foreign), testVtable, fakeDevA,
                                  D9C_CHUNK_HANDLE_KIND_SHADER) == nullptr,
          "Foreign COM wrapper must fail vtable-guarded fast validation");
    check(tryFastValidateHotChild(static_cast<MockComInterface*>(&wrongDev), testVtable, fakeDevA,
                                  D9C_CHUNK_HANDLE_KIND_SHADER) == nullptr,
          "Wrong-device wrapper must fail ownerDevice fast validation");

    auto* hdr1 = tryFastValidateHotChild(static_cast<MockComInterface*>(&obj1), testVtable,
                                         fakeDevA, D9C_CHUNK_HANDLE_KIND_SHADER);
    auto* hdr2 = tryFastValidateHotChild(static_cast<MockComInterface*>(&obj2), testVtable,
                                         fakeDevA, D9C_CHUNK_HANDLE_KIND_SHADER);
    check(hdr1 && hdr2, "valid shader hot headers");
    const auto& meta1 = static_cast<const PeHotShaderHeader*>(hdr1)->constMeta;
    const auto& meta2 = static_cast<const PeHotShaderHeader*>(hdr2)->constMeta;
    check(meta1.maxConstF == 48u && meta1.indexedFloat,
          "Fast validation reads shader constMeta in 1 pass");
    check(meta2.maxConstF == 16u && !meta2.indexedFloat && meta2.liveFloat[0] == (1u << 7u),
          "Fast validation reads the non-indexed shader live mask in 1 pass");

    MockComInterface* slot = nullptr;
    // Bind obj1: refs 1 -> 2, 0 virtual Release calls
    swapHotChildRef(slot, static_cast<MockComInterface*>(&obj1), hdr1, testVtable);
    check(slot == &obj1 && obj1.hot_.refs.load() == 2u && relCalls1 == 0u,
          "swapHotChildRef increments refs inline without virtual AddRef");
    // Swap to obj2 while app still holds obj1: obj1 refs 2 -> 1 with 0 virtual Release calls!
    swapHotChildRef(slot, static_cast<MockComInterface*>(&obj2), hdr2, testVtable);
    check(slot == &obj2 && obj1.hot_.refs.load() == 1u && relCalls1 == 0u &&
              obj2.hot_.refs.load() == 2u,
          "swapHotChildRef decrements refs > 1 inline with ZERO virtual Release calls");
    // App releases obj2 (refs 2 -> 1), then device unbinds obj2: MUST hit virtual Release (1 -> 0)!
    obj2.hot_.refs.store(1u);
    swapHotChildRef(slot, static_cast<MockComInterface*>(nullptr), nullptr, testVtable);
    check(slot == nullptr && obj2.hot_.refs.load() == 0u && relCalls2 == 1u && destroyed2,
          "swapHotChildRef invokes virtual Release when last ref drops 1 -> 0");
  }
}

}  // namespace

int main() {
  testSplitFixedShadowProperty();
  testWarmPinCacheProperty();
  testPayloadFirstAndPrevalidatedProperty();
  testFfpAndUpSinglePassDifferential();
  testPeHotPathDietAndInlineBindProperty();
  std::cout << "wave4_pe_ring_warm_pin_prop_spec passed (" << gChecks << " checks)\n";
  return 0;
}
