#pragma once

#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "wire/d3d9_uma_const_ring.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

namespace dxmt9::direct_wire::test {

template <class T>
T wireLoad(const std::byte* bytes) {
  T value;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}
inline std::uint64_t digest(const void* data, std::size_t size,
                            std::uint64_t seed = 1469598103934665603ull) {
  const auto* bytes = static_cast<const unsigned char*>(data);
  for (std::size_t i = 0; i < size; ++i)
    seed = (seed ^ bytes[i]) * 1099511628211ull;
  return seed;
}
struct Observable {
  std::uint32_t type = 0;
  std::uint64_t state = 0, payload = 0, contents = 0;
  friend bool operator==(const Observable&, const Observable&) = default;
};
enum class BackendEvent {
  Open,
  Close,
  Clear,
  Draw,
  Surface,
  Query,
  Readback,
  Present,
  Prefix,
  Tail,
  Drain
};

template <std::uint32_t Stage>
auto effectiveUmaConstF(const DirectEncodeState& s) {
  auto copy = [&]() {
    if constexpr (Stage == 0u)
      return s.vsConstF;
    else
      return s.psConstF;
  }();
  if (s.umaFlat[Stage].live) {
    (void)s.copyUmaFlatTo(Stage, std::as_writable_bytes(std::span(copy)));
  }
  if (s.umaConstRingCpuData != nullptr && s.umaConstRingCapacity != 0u) {
    const std::uint32_t bankCount = d3d9::umaBankCount(Stage);
    for (std::uint32_t b = 0u; b < bankCount; ++b) {
      const auto& slot = [&]() -> const auto& {
        if constexpr (Stage == 0u)
          return s.umaVsBanks[b];
        else
          return s.umaPsBanks[b];
      }();
      if (slot.live && slot.physOffset <= s.umaConstRingCapacity &&
          slot.bytes <= s.umaConstRingCapacity - slot.physOffset) {
        std::memcpy(&copy[d3d9::umaBankStartReg(Stage, b)], s.umaConstRingCpuData + slot.physOffset,
                    slot.bytes);
      }
    }
  }
  return copy;
}

// Two symbolic regions distinguish full clears from partial/scissored clears.
// This is an attachment-content oracle, not a Metal pixel/float oracle.
struct SemanticRecorder {
  std::array<std::array<std::array<std::uint32_t, 2>, 3>, 64> memory{};
  std::vector<Observable> observations;
  SemanticRecorder() { observations.reserve(4096); }
  void clear(const D9CCommandChunkWireClear& c, const std::array<core::Handle, 4>& rts,
             core::Handle ds, bool clipped = false) {
    auto write = [&](core::Handle h, unsigned aspect, std::uint32_t value) {
      if (!h) return;
      auto& regions = memory[(h.value / 2) % memory.size()][aspect];
      regions[0] = value;
      if (!c.rectCount && !clipped) regions[1] = value;
    };
    if (c.flags & 1)
      for (auto rt : rts)
        write(rt, 0, c.colorARGB);
    if (c.flags & 2)
      write(ds, 1, wireLoad<std::uint32_t>(reinterpret_cast<const std::byte*>(&c.z)));
    if (c.flags & 4) write(ds, 2, c.stencil);
  }
  void event(std::uint32_t type, std::span<const std::byte> payload = {}, std::uint64_t state = 0) {
    observations.push_back({type, state, digest(payload.data(), payload.size()),
                            digest(memory.data(), sizeof(memory))});
  }
  void draw(const DirectEncodeState& s, const D9CCommandChunkWireDrawHeader& d,
            std::span<const std::byte> vertex, std::span<const std::byte> index) {
    std::uint64_t h = 1469598103934665603ull;
    auto add = [&](const auto& value) { h = digest(&value, sizeof(value), h); };
    add(s.renderStates);
    add(s.viewport);
    add(s.scissorRect);
    // Do not hash padding or chunk-relative handle indices.
    for (auto stream : s.streams) {
      add(stream.handle);
      add(stream.offset);
      add(stream.stride);
      add(stream.frequency);
    }
    add(s.indexBuffer);
    add(s.vertexShader);
    add(s.pixelShader);
    add(s.vertexDeclaration);
    add(s.fvf);
    add(s.textures);
    add(s.samplerStates);
    add(s.textureStageStates);
    add(s.transforms);
    add(s.material);
    add(s.clipPlanes);
    for (const auto& light : s.lights) {
      add(light.light);
      add(light.enabled);
    }
    add(s.renderTargets);
    add(s.depthStencil);
    add(effectiveUmaConstF<0u>(s));
    add(s.vsConstI);
    add(s.vsConstB);
    add(effectiveUmaConstF<1u>(s));
    add(s.psConstI);
    add(s.psConstB);
    add(d.primitiveType);
    add(d.baseVertex);
    add(d.minVertex);
    add(d.numVertices);
    add(d.startVertex);
    add(d.startIndex);
    add(d.primitiveCount);
    add(d.stride);
    add(d.indexFormat);
    h = digest(vertex.data(), vertex.size(), h);
    h = digest(index.data(), index.size(), h);
    event(1, {}, h);
  }
};

class FakeMetalBackendOps : public DirectMetalBackendOps {
public:
  SemanticRecorder semantic;
  std::vector<BackendEvent> events;
  std::vector<std::uint8_t> closeDiscards;
  std::vector<std::uint8_t> openEagerDiscards;
  std::vector<bool> openDeferredDsStores;
  std::vector<DirectDirtyMask> drawDirty;
  std::vector<std::array<DirectConstBankRange, 6>> drawRanges;
  std::size_t steps = 0, failAt = std::numeric_limits<std::size_t>::max();
  bool passOpen = false, drainSucceeds = true;
  unsigned tails = 0, prefixes = 0, fusedOpens = 0;
  DirectEncodeState bound;
  bool bindingsMatch = true;
  std::array<core::Handle, 4> passTargets{};
  core::Handle passDepth{};
  std::uint32_t sampledMaskOverride = 0xffffffffu;
  FakeMetalBackendOps() {
    events.reserve(16384);
    closeDiscards.reserve(4096);
    openEagerDiscards.reserve(4096);
    openDeferredDsStores.reserve(4096);
    drawDirty.reserve(4096);
    drawRanges.reserve(4096);
  }
  bool step(BackendEvent event) {
    events.push_back(event);
    return steps++ != failAt;
  }
  bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                      const PendingClearState* pending, ActivePassWriteTextures& writes,
                      std::uint8_t eagerDiscardAspects = 0u, bool deferDsStore = false) override {
    if (!step(BackendEvent::Open)) return false;
    openEagerDiscards.push_back(eagerDiscardAspects);
    openDeferredDsStores.push_back(deferDsStore);
    passOpen = true;
    passTargets = rts;
    passDepth = ds;
    bound.vsConstF = {};
    bound.vsConstI = {};
    bound.vsConstB = {};
    bound.psConstF = {};
    bound.psConstI = {};
    bound.psConstB = {};
    writes = {};
    for (auto rt : rts)
      if (rt) writes.owningTextures[writes.count++] = resolveOwningTextureId(rt);
    if (ds) writes.owningTextures[writes.count++] = resolveOwningTextureId(ds);
    if (pending) {
      ++fusedOpens;
      D9CCommandChunkWireClear c{
          pending->aspects, pending->colorARGB, pending->z, pending->stencil, 0, 0};
      semantic.clear(c, rts, ds);
    }
    return true;
  }
  void closeRenderPass() override {
    closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Final);
  }
  void closeRenderPassWithDiscard(std::uint8_t discardAspects, std::uint8_t colorDiscardMask,
                                  perf::EncoderSplitReason) override {
    (void)colorDiscardMask;
    events.push_back(BackendEvent::Close);
    closeDiscards.push_back(discardAspects);
    passOpen = false;
  }
  bool emitImmediateClear(const D9CCommandChunkWireClear& c, std::span<const D9CRect>,
                          const std::array<core::Handle, 4>& rts, core::Handle ds,
                          const D9CViewport&, const D9CRect&, bool) override {
    if (!step(BackendEvent::Clear)) return false;
    semantic.clear(c, rts, ds, clipped);
    return true;
  }
  // Adjacent surface/view IDs alias the same canonical owner.
  std::uint64_t resolveOwningTextureId(core::Handle h) const override { return h.value / 2; }
  std::uint32_t resolveSampledTextureMask(const DirectEncodeState&) override {
    return sampledMaskOverride;
  }
  bool clipped = false;
  PendingClearEligibilityInput resolveAttachmentClearFacts(const std::array<core::Handle, 4>& rts,
                                                           core::Handle ds, std::uint32_t flags,
                                                           const D9CViewport&, const D9CRect&,
                                                           bool) const override {
    std::uint8_t backing = ds ? 6 : 0;
    if (rts[0]) backing |= 1;
    return {0, clipped, !clipped, true, static_cast<std::uint8_t>(flags), backing, false, true};
  }
  bool flushDirtyBindingsAndDraw(DirectEncodeState& s, std::uint32_t,
                                 const D9CCommandChunkWireDrawHeader& d,
                                 std::span<const DirectWireHandleRef>,
                                 std::span<const DirectWireBufferSnapshot>,
                                 const DirectUpData& up) override {
    if (!step(BackendEvent::Draw)) return false;
    const auto dirty = effectiveDrawDirtyMask(s.stateDirty, s.encoderDirty);
    drawDirty.push_back(dirty);
    drawRanges.push_back(s.constDirtyRanges);
    const auto effVsF = effectiveUmaConstF<0u>(s);
    const auto effPsF = effectiveUmaConstF<1u>(s);
    if ((dirty & DirectDirtyMask::VsConstF) != DirectDirtyMask::None) bound.vsConstF = effVsF;
    if ((dirty & DirectDirtyMask::VsConstI) != DirectDirtyMask::None) bound.vsConstI = s.vsConstI;
    if ((dirty & DirectDirtyMask::VsConstB) != DirectDirtyMask::None) bound.vsConstB = s.vsConstB;
    if ((dirty & DirectDirtyMask::PsConstF) != DirectDirtyMask::None) bound.psConstF = effPsF;
    if ((dirty & DirectDirtyMask::PsConstI) != DirectDirtyMask::None) bound.psConstI = s.psConstI;
    if ((dirty & DirectDirtyMask::PsConstB) != DirectDirtyMask::None) bound.psConstB = s.psConstB;
    bindingsMatch = bindingsMatch && passOpen && passTargets == s.renderTargets &&
                    passDepth == s.depthStencil && bound.vsConstF == effVsF &&
                    bound.vsConstI == s.vsConstI && bound.vsConstB == s.vsConstB &&
                    bound.psConstF == effPsF && bound.psConstI == s.psConstI &&
                    bound.psConstB == s.psConstB;
    semantic.draw(s, d, up.vertex, up.index);
    s.stateDirty = s.encoderDirty = DirectDirtyMask::None;
    s.dirtyStreamMask = 0;
    s.dirtyTextureMask = s.dirtySamplerMask = 0;
    for (auto& range : s.constDirtyRanges)
      range.clear();
    return true;
  }
  bool emitSurfaceOp(std::uint32_t type, std::span<const std::byte> payload,
                     std::span<const DirectWireHandleRef>,
                     const DirectUpdateTextureDirtySnapshot* = nullptr) override {
    if (!step(BackendEvent::Surface)) return false;
    semantic.event(type, payload);
    return true;
  }
  bool emitQueryIssue(std::span<const std::byte> payload, std::span<const DirectWireHandleRef>,
                      std::uint64_t) override {
    if (!step(BackendEvent::Query)) return false;
    semantic.event(26, payload);
    return true;
  }
  bool emitReadback(std::span<const std::byte> payload,
                    std::span<const DirectWireHandleRef>) override {
    if (!step(BackendEvent::Readback)) return false;
    semantic.event(27, payload);
    return true;
  }
  bool emitPresentTail(std::span<const std::byte> payload, std::span<const DirectWireHandleRef>,
                       std::uint64_t, std::uint64_t) override {
    if (!step(BackendEvent::Present)) return false;
    semantic.event(21, payload);
    return true;
  }
  bool commitSubCommandBuffer(bool tail, std::uint64_t, bool, std::uint64_t) override {
    if (!step(tail ? BackendEvent::Tail : BackendEvent::Prefix)) return false;
    if (tail) {
      ++tails;
      semantic.event(0);
    } else
      ++prefixes;
    return true;
  }
  bool drainCommittedPrefixFence() override {
    events.push_back(BackendEvent::Drain);
    return drainSucceeds;
  }
};

// Clean-room serial interpretation: no DirectMetalEncoder, pass cache, dirty
// predicates, state applier or pending-clear policy. Register and sparse writes
// are ordinary assignments, clears execute immediately, draws observe full state.
class SerialReferenceOracle {
public:
  DirectEncodeState state;
  SemanticRecorder semantic;
  bool clipped = false;
  void constants(unsigned bank, const std::byte* bytes) {
    const auto range = wireLoad<D9CCommandChunkWireConstantRange>(bytes);
    const unsigned width = bank % 3 == 2 ? 4 : 16;
    std::array<void*, 6> files{state.vsConstF.data(), state.vsConstI.data(), state.vsConstB.data(),
                               state.psConstF.data(), state.psConstI.data(), state.psConstB.data()};
    std::memcpy(static_cast<std::byte*>(files[bank]) + range.startRegister * width,
                bytes + sizeof(range), range.registerCount * width);
  }
  void run(const ValidatedWireChunk& chunk) {
    const auto* bytes = chunk.slab.data();
    auto header = wireLoad<D9CCommandChunkWireHeader>(bytes);
    auto handle = [&](unsigned index) {
      return index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX ? core::Handle{}
                                                          : chunk.handles[index].handle;
    };
    for (unsigned recordIndex = 0; recordIndex < header.recordCount; ++recordIndex) {
      auto record = wireLoad<D9CCommandChunkWireRecordHeader>(
          bytes + header.recordTableOffset + recordIndex * sizeof(D9CCommandChunkWireRecordHeader));
      const auto* p = bytes + header.payloadArenaOffset + record.payloadOffset;
      if (record.type >= 14 && record.type <= 19) {
        constants(record.type - 14, p);
        continue;
      }
      if (record.type <= 4 || record.type == 28) {
        auto d = wireLoad<D9CCommandChunkWireDrawHeader>(p);
        std::span<const std::byte> vertex, index;
        for (unsigned j = 0; j < d.sectionCount; ++j) {
          auto desc = wireLoad<D9CCommandChunkWireSectionDesc>(
              p + d.sectionTableOffset + j * sizeof(D9CCommandChunkWireSectionDesc));
          const auto* data = p + desc.payloadOffset;
          if (desc.kind >= 18 && desc.kind <= 23) {
            constants(desc.kind - 18, data);
            continue;
          }
          if (desc.kind == 24) {
            index = {data, desc.byteSize};
            continue;
          }
          if (desc.kind == 25) {
            vertex = {data, desc.byteSize};
            continue;
          }
          for (unsigned k = 0; k < desc.count; ++k) {
            const auto* e = data + k * desc.elementSize;
            switch (desc.kind) {
              case 1: {
                auto v = wireLoad<D9CCommandChunkWireRenderState>(e);
                state.renderStates[v.state] = v.value;
                break;
              }
              case 2: {
                auto v = wireLoad<D9CCommandChunkWireTextureBinding>(e);
                if (v.valid) state.textures[v.slot] = handle(v.handleIndex);
                break;
              }
              case 3: {
                auto v = wireLoad<D9CCommandChunkWireStreamBinding>(e);
                if (v.valid)
                  state.streams[v.slot] = {handle(v.handleIndex), v.handleIndex, v.offset, v.stride,
                                           v.frequency};
                break;
              }
              case 4: {
                auto v = wireLoad<D9CCommandChunkWireShaderBinding>(e);
                if (v.valid)
                  (v.stage ? state.pixelShader : state.vertexShader) = handle(v.handleIndex);
                break;
              }
              case 5: {
                auto v = wireLoad<D9CCommandChunkWireVertexInput>(e);
                if (v.valid) {
                  state.fvf = v.value;
                  state.vertexDeclaration = handle(v.handleIndex);
                }
                break;
              }
              case 6: {
                auto v = wireLoad<D9CCommandChunkWireIndexBinding>(e);
                if (v.valid) state.indexBuffer = handle(v.handleIndex);
                break;
              }
              case 7: {
                auto v = wireLoad<D9CCommandChunkWireRenderTargetBinding>(e);
                if (v.valid) state.renderTargets[v.slot] = handle(v.handleIndex);
                break;
              }
              case 8: {
                auto v = wireLoad<D9CCommandChunkWireDepthStencilBinding>(e);
                if (v.valid) state.depthStencil = handle(v.handleIndex);
                break;
              }
              case 9:
                state.viewport = wireLoad<D9CViewport>(e);
                break;
              case 10:
                state.scissorRect = wireLoad<D9CRect>(e);
                break;
              case 11:
                state.material = wireLoad<D9CMaterial>(e);
                break;
              case 12: {
                auto v = wireLoad<D9CCommandChunkWireClipPlane>(e);
                std::copy_n(v.values, 4, state.clipPlanes[v.slot].begin());
                break;
              }
              case 13: {
                auto v = wireLoad<D9CDrawPacketTextureStageState>(e);
                state.textureStageStates[v.stage][v.type] = v.value;
                break;
              }
              case 14: {
                auto v = wireLoad<D9CDrawPacketSamplerState>(e);
                state.samplerStates[v.sampler][v.type] = v.value;
                break;
              }
              case 15: {
                auto v = wireLoad<D9CDrawPacketTransform>(e);
                state.transforms[v.state] = v.matrix;
                break;
              }
              case 16: {
                auto v = wireLoad<D9CCommandChunkWireLight>(e);
                state.lights[v.slot].light = v.light;
                break;
              }
              case 17: {
                auto v = wireLoad<D9CCommandChunkWireLightEnable>(e);
                state.lights[v.slot].enabled = v.enabled != 0;
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK: {
                auto v = wireLoad<D9CCommandChunkWireUmaConstBank>(e);
                if (state.umaConstRingCpuData &&
                    d3d9::umaConstRingCapacityValid(state.umaConstRingCapacity) &&
                    d3d9::umaBankValid(v.stage, v.bank, v.regCount)) {
                  const std::uint32_t physOff =
                      static_cast<std::uint32_t>(v.ringCursor & (state.umaConstRingCapacity - 1u));
                  const std::uint32_t startReg = d3d9::umaBankStartReg(v.stage, v.bank);
                  const std::uint32_t bytes = static_cast<std::uint32_t>(v.regCount) * 16u;
                  if (physOff <= state.umaConstRingCapacity &&
                      bytes <= state.umaConstRingCapacity - physOff) {
                    auto* dst = (v.stage == 0u) ? state.vsConstF[startReg].data()
                                                : state.psConstF[startReg].data();
                    std::memcpy(dst, state.umaConstRingCpuData + physOff, bytes);
                  }
                }
                break;
              }
            }
          }
        }
        if (record.type != 28) semantic.draw(state, d, vertex, index);
      } else if (record.type == 20) {
        semantic.clear(wireLoad<D9CCommandChunkWireClear>(p), state.renderTargets,
                       state.depthStencil, clipped);
      } else
        semantic.event(record.type, {p, record.payloadSize});
    }
    semantic.event(0);
  }
};

}  // namespace dxmt9::direct_wire::test
