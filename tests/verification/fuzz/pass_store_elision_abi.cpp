// SPDX-License-Identifier: LGPL-2.1-or-later
#include "pass_store_elision_abi.h"
#include "metal/tbdr/dxmt9_pass_store_elision.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

namespace dxmt9::ephyra_alloc {
thread_local bool measuring = false;
thread_local uint64_t allocations = 0;
}  // namespace dxmt9::ephyra_alloc

namespace {
using dxmt9::ephyra_alloc::allocations;
using dxmt9::ephyra_alloc::measuring;
}  // namespace

void* operator new(size_t n) {
  if (measuring) ++allocations;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n) {
  return ::operator new(n);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}
void* operator new(size_t n, std::align_val_t a) {
  if (measuring) ++allocations;
  void* p = nullptr;
  if (!posix_memalign(&p, static_cast<size_t>(a), n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n, std::align_val_t a) {
  return ::operator new(n, a);
}
void operator delete(void* p, std::align_val_t) noexcept {
  std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
  std::free(p);
}

namespace {
using namespace dxmt9;
using namespace dxmt9::direct_wire;

constexpr size_t kMaxRecords = 64;
constexpr size_t kMaxHandles = 16;
constexpr size_t kSlabCap = 32768;
constexpr uint32_t kPoisonVal = 0xDEADBEEFu;

// Symbolic handles: 0=Null, 1..2=RTs, 3..4=DSs, 5=OtherTex.
// Surface handle ID -> owning texture ID: DS3 & DS4 map to owners 30 & 40; RT1/RT2 to 10/20.
uint64_t owningTexId(core::Handle h) noexcept {
  if (!h.value) return 0u;
  return h.value * 10u;
}

template <class T>
void putObj(std::byte* dst, const T& v) noexcept {
  std::memcpy(dst, &v, sizeof(T));
}

template <class T>
T getObj(const std::byte* src) noexcept {
  T v{};
  std::memcpy(&v, src, sizeof(T));
  return v;
}

struct AttachmentMemory {
  // For each DS slot (0..2): [2 aspects: depth=0, stencil=1][2 regions: full=0, edge=1]
  std::array<std::array<std::array<uint32_t, 2>, 2>, 3> ds{};
  std::array<bool, 3> poisonDepth{};
  std::array<bool, 3> poisonStencil{};
};

struct ChunkBuilder {
  std::array<std::byte, kSlabCap> slab{};
  std::array<D9CCommandChunkWireRecordHeader, kMaxRecords> recs{};
  std::array<DirectWireHandleRef, kMaxHandles> handles{};
  uint32_t recCount = 0;
  uint32_t handleCount = 0;
  uint32_t payCursor = 0;

  // Handle table pre-populated with known surface handles 0..5.
  void reset() noexcept {
    recCount = 0;
    payCursor = 0;
    handleCount = 6;
    for (uint32_t i = 0; i < 6; ++i) {
      handles[i].handle = core::Handle{i};
    }
  }

  uint32_t payloadBase() const noexcept {
    return static_cast<uint32_t>(sizeof(D9CCommandChunkWireHeader) +
                                 kMaxRecords * sizeof(D9CCommandChunkWireRecordHeader) +
                                 kMaxHandles * sizeof(DirectWireHandleRef));
  }

  bool appendDrawOrState(uint32_t opcode, uint32_t sectionKind, const void* elem,
                         uint32_t elemSize) noexcept {
    if (recCount >= kMaxRecords) return false;
    while (payCursor % 4u)
      ++payCursor;
    D9CCommandChunkWireDrawHeader hdr{};
    hdr.primitiveType = 4u;
    hdr.primitiveCount = 1u;
    hdr.numVertices = 3u;
    hdr.stride = 12u;
    hdr.indexFormat = 101u;
    const uint32_t secCount = sectionKind ? 1u : 0u;
    hdr.sectionCount = secCount;
    hdr.sectionTableOffset = sizeof(hdr);
    hdr.sectionPayloadOffset = sizeof(hdr) + secCount * sizeof(D9CCommandChunkWireSectionDesc);
    const uint32_t recSize = hdr.sectionPayloadOffset + (secCount ? elemSize : 0u);
    if (payloadBase() + payCursor + recSize > kSlabCap) return false;
    std::byte* base = slab.data() + payloadBase() + payCursor;
    putObj(base, hdr);
    if (secCount) {
      D9CCommandChunkWireSectionDesc d{static_cast<uint16_t>(sectionKind),
                                       static_cast<uint16_t>(elemSize), 1u,
                                       hdr.sectionPayloadOffset, elemSize};
      putObj(base + hdr.sectionTableOffset, d);
      std::memcpy(base + hdr.sectionPayloadOffset, elem, elemSize);
    }
    recs[recCount++] =
        D9CCommandChunkWireRecordHeader{opcode, 0u, payCursor, recSize, 0u, 0u, 0u, 0u};
    payCursor += recSize;
    return true;
  }

  bool appendClear(uint32_t aspects, uint32_t rectCount, uint32_t val) noexcept {
    if (recCount >= kMaxRecords) return false;
    while (payCursor % 4u)
      ++payCursor;
    const uint32_t rectBytes = rectCount * sizeof(D9CRect);
    const uint32_t recSize = static_cast<uint32_t>(sizeof(D9CCommandChunkWireClear)) + rectBytes;
    if (payloadBase() + payCursor + recSize > kSlabCap) return false;
    D9CCommandChunkWireClear cl{};
    cl.flags = aspects;
    cl.colorARGB = val;
    cl.z = static_cast<float>(val);
    cl.stencil = val;
    cl.rectCount = rectCount;
    cl.rectOffset = sizeof(cl);
    std::byte* base = slab.data() + payloadBase() + payCursor;
    putObj(base, cl);
    for (uint32_t r = 0; r < rectCount; ++r) {
      D9CRect rc{0, 0, 16, 16};
      putObj(base + cl.rectOffset + r * sizeof(D9CRect), rc);
    }
    recs[recCount++] = D9CCommandChunkWireRecordHeader{
        D9C_COMMAND_RECORD_CLEAR, 0u, payCursor, recSize, 0u, 0u, 0u, 0u};
    payCursor += recSize;
    return true;
  }

  bool appendConst() noexcept {
    if (recCount >= kMaxRecords) return false;
    while (payCursor % 4u)
      ++payCursor;
    const uint32_t recSize = sizeof(D9CCommandChunkWireSetConst) + 16u;
    if (payloadBase() + payCursor + recSize > kSlabCap) return false;
    std::byte* base = slab.data() + payloadBase() + payCursor;
    std::memset(base, 0, recSize);
    D9CCommandChunkWireSetConst sc{0u, 1u};
    putObj(base, sc);
    recs[recCount++] = D9CCommandChunkWireRecordHeader{
        D9C_COMMAND_RECORD_SET_VS_CONST_F, 0u, payCursor, recSize, 0u, 0u, 0u, 0u};
    payCursor += recSize;
    return true;
  }

  bool appendQuery() noexcept {
    if (recCount >= kMaxRecords) return false;
    while (payCursor % 4u)
      ++payCursor;
    const uint32_t recSize = sizeof(D9CCommandChunkWireQueryIssue);
    if (payloadBase() + payCursor + recSize > kSlabCap) return false;
    std::byte* base = slab.data() + payloadBase() + payCursor;
    std::memset(base, 0, recSize);
    recs[recCount++] = D9CCommandChunkWireRecordHeader{
        D9C_COMMAND_RECORD_QUERY_ISSUE, 0u, payCursor, recSize, 0u, 0u, 0u, 0u};
    payCursor += recSize;
    return true;
  }

  void seal() noexcept {
    D9CCommandChunkWireHeader h{};
    h.version = 2u;
    h.headerSize = sizeof(h);
    h.recordHeaderSize = sizeof(D9CCommandChunkWireRecordHeader);
    h.handleEntrySize = sizeof(DirectWireHandleRef);
    h.recordTableOffset = sizeof(h);
    h.recordCount = recCount;
    h.handleTableOffset = sizeof(h) + kMaxRecords * sizeof(D9CCommandChunkWireRecordHeader);
    h.handleCount = handleCount;
    h.payloadArenaOffset = payloadBase();
    h.payloadArenaSize = payCursor;
    putObj(slab.data(), h);
    std::memcpy(slab.data() + h.recordTableOffset, recs.data(),
                recCount * sizeof(D9CCommandChunkWireRecordHeader));
  }
};

struct PassSim {
  AttachmentMemory mem{};
  bool passOpen = false;
  uint32_t openDsIdx = 0;
  uint8_t activeEagerDiscard = 0;
  std::array<std::array<uint32_t, 2>, 2> tile{};

  uint32_t slotForDs(core::Handle ds) const noexcept {
    if (ds.value == 3u) return 1u;
    if (ds.value == 4u) return 2u;
    return 0u;
  }

  bool open(core::Handle ds, uint8_t eagerDiscard) noexcept {
    const uint32_t idx = slotForDs(ds);
    if (idx && (mem.poisonDepth[idx] || mem.poisonStencil[idx])) {
      return false;
    }
    passOpen = true;
    openDsIdx = idx;
    activeEagerDiscard = eagerDiscard;
    tile = mem.ds[idx];
    return true;
  }

  void draw(uint32_t val) noexcept {
    if (!openDsIdx) return;
    tile[0][0] = val;
    tile[0][1] = val;
    tile[1][0] = val;
    tile[1][1] = val;
  }

  void close() noexcept {
    if (!passOpen) return;
    if (openDsIdx) {
      if (activeEagerDiscard & 2u) {
        mem.poisonDepth[openDsIdx] = true;
        mem.ds[openDsIdx][0] = {kPoisonVal, kPoisonVal};
      } else {
        mem.ds[openDsIdx][0] = tile[0];
        mem.poisonDepth[openDsIdx] = false;
      }
      if (activeEagerDiscard & 4u) {
        mem.poisonStencil[openDsIdx] = true;
        mem.ds[openDsIdx][1] = {kPoisonVal, kPoisonVal};
      } else {
        mem.ds[openDsIdx][1] = tile[1];
        mem.poisonStencil[openDsIdx] = false;
      }
    }
    passOpen = false;
    openDsIdx = 0;
    activeEagerDiscard = 0;
  }

  bool readDs(core::Handle ds) const noexcept {
    const uint32_t idx = slotForDs(ds);
    return !idx || (!mem.poisonDepth[idx] && !mem.poisonStencil[idx]);
  }

  void clearDs(core::Handle ds, uint32_t aspects, bool full, uint32_t val) noexcept {
    const uint32_t idx = slotForDs(ds);
    if (!idx) return;
    if (aspects & 2u) {
      if (full) {
        mem.ds[idx][0] = {val, val};
        mem.poisonDepth[idx] = false;
      } else {
        mem.ds[idx][0][0] = val;
      }
    }
    if (aspects & 4u) {
      if (full) {
        mem.ds[idx][1] = {val, val};
        mem.poisonStencil[idx] = false;
      } else {
        mem.ds[idx][1][0] = val;
      }
    }
  }
};

struct StateTrack {
  std::array<core::Handle, 4> rts{core::Handle{1}, {}, {}, {}};
  core::Handle ds{3u};
  std::array<core::Handle, 20> textures{};
  std::uint32_t nonNullTextureMask = 0u;
  D9CViewport viewport{0u, 0u, 64u, 64u, 0.0f, 1.0f};
  D9CRect scissor{0, 0, 64, 64};
  bool scissorEnabled = false;
  bool srgbWrite = false;
  bool openSrgbWrite = false;
  core::Handle openRtsDs{};
  std::array<core::Handle, 4> openRts{};
};

PendingClearEligibilityInput clearFactsFn(const std::array<core::Handle, 4>& rts, core::Handle ds,
                                          uint32_t clearFlags, const D9CViewport& vp,
                                          const D9CRect& sc, bool scEn) noexcept {
  (void)rts;
  PendingClearEligibilityInput f{};
  f.scissorEnabled = scEn;
  f.scissorCoversAttachment = (sc.left <= 0 && sc.top <= 0 && sc.right >= 64 && sc.bottom >= 64);
  f.viewportCoversAttachment = (vp.x == 0u && vp.y == 0u && vp.width >= 64u && vp.height >= 64u);
  f.requestedAspects = static_cast<uint8_t>(clearFlags & 7u);
  f.backingPresentAspects = ds.value ? static_cast<uint8_t>(1u | 2u | 4u) : 1u;
  f.preservesUnclearedAspects = true;
  return f;
}

bool simulateChunk(ChunkBuilder& b, PassSim& refSim, PassSim& sutSim, StateTrack& st, bool perN,
                   uint32_t perNCap, Dxmt9ElisionResult& res) noexcept {
  b.seal();
  ++res.chunks;
  const uint32_t payBase = b.payloadBase();
  const auto handles = std::span<const DirectWireHandleRef>(b.handles.data(), b.handleCount);
  const auto slabSpan = std::span<const std::byte>(b.slab.data(), payBase + b.payCursor);

  uint32_t recordsInWindow = 0;
  uint32_t pendingDrawVal = 1u;

  for (uint32_t i = 0; i < b.recCount; ++i) {
    const auto& rec = b.recs[i];
    const std::byte* pay = b.slab.data() + payBase + rec.payloadOffset;
    const auto opClass = classifyDirectWireOpcode(rec.type);
    const bool more = (i + 1u < b.recCount);

    if (opClass == DirectWireOpcodeClass::ConstantUpload) {
      continue;
    }

    if (opClass == DirectWireOpcodeClass::ApplyState || opClass == DirectWireOpcodeClass::Draw) {
      const auto dh = getObj<D9CCommandChunkWireDrawHeader>(pay);
      for (unsigned s = 0; s < dh.sectionCount; ++s) {
        const auto sd = getObj<D9CCommandChunkWireSectionDesc>(
            pay + dh.sectionTableOffset + s * sizeof(D9CCommandChunkWireSectionDesc));
        const std::byte* sb = pay + sd.payloadOffset;
        if (sd.kind == D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET) {
          const auto rt = getObj<D9CCommandChunkWireRenderTargetBinding>(sb);
          st.rts[rt.slot] = rt.valid ? b.handles[rt.handleIndex].handle : core::Handle{};
        } else if (sd.kind == D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL) {
          const auto ds = getObj<D9CCommandChunkWireDepthStencilBinding>(sb);
          if (ds.valid)
            st.ds = ds.handleIndex == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX
                        ? core::Handle{}
                        : b.handles[ds.handleIndex].handle;
        } else if (sd.kind == D9C_COMMAND_CHUNK_SECTION_TEXTURE) {
          const auto tx = getObj<D9CCommandChunkWireTextureBinding>(sb);
          if (tx.valid) {
            st.textures[tx.slot] = tx.handleIndex == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX
                                       ? core::Handle{}
                                       : b.handles[tx.handleIndex].handle;
            if (st.textures[tx.slot])
              st.nonNullTextureMask |= 1u << tx.slot;
            else
              st.nonNullTextureMask &= ~(1u << tx.slot);
          }
        } else if (sd.kind == D9C_COMMAND_CHUNK_SECTION_VIEWPORT) {
          st.viewport = getObj<D9CViewport>(sb);
        } else if (sd.kind == D9C_COMMAND_CHUNK_SECTION_SCISSOR) {
          st.scissor = getObj<D9CRect>(sb);
        } else if (sd.kind == D9C_COMMAND_CHUNK_SECTION_RENDER_STATE) {
          const auto rs = getObj<D9CCommandChunkWireRenderState>(sb);
          if (rs.state == core::RS_SCISSOR_TEST_ENABLE) st.scissorEnabled = (rs.value != 0u);
          if (rs.state == core::RS_SRGB_WRITE_ENABLE) st.srgbWrite = (rs.value != 0u);
        }
      }
      if (opClass == DirectWireOpcodeClass::Draw) {
        bool hazard = false;
        if (sutSim.passOpen) {
          for (auto tx : st.textures) {
            if (!tx) continue;
            hazard |= owningTexId(tx) == owningTexId(st.openRtsDs);
            for (auto rt : st.openRts)
              hazard |= owningTexId(tx) == owningTexId(rt);
          }
        }
        const bool attChanged = sutSim.passOpen && (st.openRts != st.rts || st.openRtsDs != st.ds ||
                                                    st.openSrgbWrite != st.srgbWrite);
        if (hazard || attChanged) {
          refSim.close();
          sutSim.close();
          if (hazard && !sutSim.readDs(st.ds)) return false;
        }
        if (!sutSim.passOpen) {
          uint8_t eager = 0u;
          if (st.ds && more) {
            const uint32_t perNRemaining =
                (perN && perNCap > recordsInWindow) ? (perNCap - recordsInWindow) : 0u;
            eager = predictEagerDsDiscardWithStatus(slabSpan, handles, b.recCount, i + 1u, st.rts,
                                                    st.ds, st.viewport, st.scissor,
                                                    st.scissorEnabled, st.srgbWrite, st.textures,
                                                    st.nonNullTextureMask, perN, perNRemaining,
                                                    false, owningTexId, owningTexId, clearFactsFn)
                        .discardMask;
          }
          if (!refSim.open(st.ds, 0u) || !sutSim.open(st.ds, eager)) return false;
          st.openRts = st.rts;
          st.openRtsDs = st.ds;
          st.openSrgbWrite = st.srgbWrite;
          ++res.passes;
          if (eager & 2u) ++res.eager_depth_discards;
          if (eager & 4u) ++res.eager_stencil_discards;
          if (st.ds && !more) ++res.boundary_kept;
          if (st.ds && eager == 0u && more) ++res.partial_kept;
        }
        pendingDrawVal = (pendingDrawVal * 3u + 1u) & 0xFFFFu;
        refSim.draw(pendingDrawVal);
        sutSim.draw(pendingDrawVal);
        ++res.draws;
        ++recordsInWindow;
        if (more && perN && perNCap && recordsInWindow >= perNCap) {
          refSim.close();
          sutSim.close();
          recordsInWindow = 0;
        }
      }
      continue;
    }

    if (opClass == DirectWireOpcodeClass::Clear) {
      const auto cl = getObj<D9CCommandChunkWireClear>(pay);
      refSim.close();
      sutSim.close();
      const auto f =
          clearFactsFn(st.rts, st.ds, cl.flags, st.viewport, st.scissor, st.scissorEnabled);
      const bool full = (cl.rectCount == 0u) && f.viewportCoversAttachment &&
                        (!f.scissorEnabled || f.scissorCoversAttachment);
      refSim.clearDs(st.ds, cl.flags, full, cl.stencil);
      sutSim.clearDs(st.ds, cl.flags, full, cl.stencil);
      if (!full) ++res.partial_kept;
      if (sutSim.mem.ds != refSim.mem.ds) return false;
      continue;
    }

    refSim.close();
    sutSim.close();
    if (sutSim.mem.ds != refSim.mem.ds) return false;
  }

  refSim.close();
  sutSim.close();
  return sutSim.mem.ds == refSim.mem.ds;
}
}  // namespace

extern "C" Dxmt9ElisionResult dxmt9_ephyra_pass_store_elision(const Dxmt9ElisionCommand* commands,
                                                              size_t count) {
  Dxmt9ElisionResult res{};
  if (count > 0 && commands == nullptr) {
    res.error = 1u;
    return res;
  }

  struct AllocGuard {
    bool prev;
    AllocGuard() : prev(measuring) {
      allocations = 0;
      measuring = true;
    }
    ~AllocGuard() { measuring = prev; }
  } guard;

  ChunkBuilder builder{};
  builder.reset();
  PassSim refSim{};
  PassSim sutSim{};
  StateTrack st{};
  bool pendingCommit = false;
  bool perN = false;
  uint32_t perNCap = 0u;

  for (size_t i = 0; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;
    auto fail = [&](uint32_t e) {
      res.error = e;
      res.failed_step = static_cast<uint32_t>(i);
      res.warm_heap_allocs = allocations;
      return res;
    };

    switch (cmd.op) {
      case 0u: {  // BindAttachments (rt, ds)
        const uint32_t rtIdx = 1u + (cmd.aux % 2u);
        const uint32_t dsIdx = (cmd.ds == 0u) ? 0u : (3u + ((cmd.ds - 1u) % 2u));
        const D9CCommandChunkWireRenderTargetBinding rtb{0u, 1u, rtIdx, 0u};
        const D9CCommandChunkWireDepthStencilBinding dsb{
            1u, dsIdx ? dsIdx : D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX};
        if (!builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, &rtb,
                                       sizeof(rtb)) ||
            !builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, &dsb,
                                       sizeof(dsb))) {
          return fail(1u);
        }
        pendingCommit = true;
        break;
      }
      case 1u: {  // Draw
        if (!builder.appendDrawOrState(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, 0u, nullptr, 0u)) {
          return fail(1u);
        }
        pendingCommit = true;
        break;
      }
      case 2u: {  // Clear
        const uint32_t rc = (cmd.rect_count > 1u) ? 1u : cmd.rect_count;
        const D9CViewport vp{0u, 0u, cmd.full_clip ? 64u : 32u, 64u, 0.0f, 1.0f};
        const D9CRect sc{0, 0, cmd.full_clip ? 64 : 32, 64};
        const D9CCommandChunkWireRenderState rs{core::RS_SCISSOR_TEST_ENABLE,
                                                cmd.scissor_en ? 1u : 0u};
        if (!builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_VIEWPORT, &vp, sizeof(vp)) ||
            !builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_SCISSOR, &sc, sizeof(sc)) ||
            !builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, &rs, sizeof(rs)) ||
            !builder.appendClear(cmd.aspects & 7u, rc, cmd.value ? cmd.value : 0x55u)) {
          return fail(1u);
        }
        pendingCommit = true;
        break;
      }
      case 3u: {  // ConstUpload
        if (!builder.appendConst()) return fail(1u);
        pendingCommit = true;
        break;
      }
      case 4u: {  // BindTexture (1/2 alias color, 3/4 alias DS, 5 unrelated, 0 unbinds)
        const uint32_t texIdx =
            (cmd.aux == 0u) ? D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX : (cmd.aux % 6u);
        const D9CCommandChunkWireTextureBinding tb{0u, 1u, texIdx, 0u};
        if (!builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_TEXTURE, &tb, sizeof(tb))) {
          return fail(1u);
        }
        pendingCommit = true;
        break;
      }
      case 5u: {  // MutateViewportScissor
        const D9CViewport vp{0u, 0u, cmd.full_clip ? 64u : 32u, 64u, 0.0f, 1.0f};
        const D9CRect sc{0, 0, cmd.full_clip ? 64 : 32, 64};
        const D9CCommandChunkWireRenderState rs{core::RS_SCISSOR_TEST_ENABLE,
                                                cmd.scissor_en ? 1u : 0u};
        if (!builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_VIEWPORT, &vp, sizeof(vp)) ||
            !builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_SCISSOR, &sc, sizeof(sc)) ||
            !builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, &rs, sizeof(rs))) {
          return fail(1u);
        }
        pendingCommit = true;
        break;
      }
      case 6u: {  // Query
        if (!builder.appendQuery()) return fail(1u);
        pendingCommit = true;
        break;
      }
      case 7u: {  // CommitChunk
        perN = (cmd.aux != 0u);
        perNCap = cmd.rect_count;
        if (!simulateChunk(builder, refSim, sutSim, st, perN, perNCap, res)) {
          return fail(2u);
        }
        builder.reset();
        pendingCommit = false;
        break;
      }
      case 8u: {  // SetSrgbWrite
        const D9CCommandChunkWireRenderState rs{core::RS_SRGB_WRITE_ENABLE, cmd.aux ? 1u : 0u};
        if (!builder.appendDrawOrState(D9C_COMMAND_RECORD_APPLY_STATE,
                                       D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, &rs, sizeof(rs)))
          return fail(1u);
        pendingCommit = true;
        break;
      }
      default:
        return fail(1u);
    }

    if (builder.recCount + 4u >= kMaxRecords) {
      if (!simulateChunk(builder, refSim, sutSim, st, perN, perNCap, res)) {
        return fail(2u);
      }
      builder.reset();
      pendingCommit = false;
    }
  }

  if (pendingCommit) {
    if (!simulateChunk(builder, refSim, sutSim, st, perN, perNCap, res)) {
      res.error = 2u;
      res.warm_heap_allocs = allocations;
      return res;
    }
  }

  res.warm_heap_allocs = allocations;
  return res;
}
