// SPDX-License-Identifier: LGPL-2.1-or-later
#include "direct_state_abi.h"
#include "dxmt9/core_constants.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {
thread_local bool measuring = false;
thread_local std::uint64_t allocations = 0;
}  // namespace
// Test-library replacement operators: no production instrumentation. Both
// ordinary and over-aligned C++ allocation families are counted, including
// standard containers. Direct libc malloc is outside this C++ budget hook.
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
void* operator new(size_t n, std::align_val_t align) {
  if (measuring) ++allocations;
  void* p = nullptr;
  if (posix_memalign(&p, static_cast<size_t>(align), n ? n : 1) == 0) return p;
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
constexpr unsigned caps[] = {256, 16, 16, 224, 16, 16};
template <class T>
bool equal(const T& a, const T& b) {
  return std::memcmp(&a, &b, sizeof(T)) == 0;
}
// Independent serial interpreter: raw effective values only, no production
// state methods, dirty reducer, pending-clear predicate or hazard helper.
struct Serial {
  std::array<uint32_t, 256> rs{};
  D9CViewport vp{0, 0, 0, 0, 0, 1};
  D9CRect sc{};
  struct Stream {
    core::Handle handle{};
    uint32_t index = UINT32_MAX, offset = 0, stride = 0, frequency = 1;
  };
  std::array<Stream, 16> streams{};
  core::Handle ib{}, vs{}, ps{}, decl{}, ds{};
  uint32_t ibIndex = UINT32_MAX, fvf = 0;
  std::array<core::Handle, 20> textures{};
  std::array<core::Handle, 4> rts{};
  std::array<std::array<uint32_t, 14>, 20> samplers{};
  std::array<std::array<uint32_t, 33>, 8> tss{};
  std::array<D9CMatrix, 512> matrices{};
  D9CMaterial material{};
  std::array<D9CLight, 8> lights{};
  std::array<bool, 8> enabled{};
  std::array<std::array<float, 4>, 6> planes{};
  std::array<std::array<uint8_t, 4096>, 6> constants{};
  Serial() {
    // D3D9 reset specification, not a snapshot obtained from the SUT.
    const unsigned ones[] = {7,   14, 16, 136, 137, 141, 142, 161, 20,  145,
                             208, 53, 54, 55,  171, 186, 187, 188, 209, 173};
    for (auto i : ones)
      rs[i] = 1;
    for (auto i : {9, 19, 146, 207})
      rs[i] = 2;
    rs[8] = rs[22] = rs[172] = 3;
    rs[23] = 4;
    rs[25] = rs[56] = rs[189] = 8;
    for (auto i : {58, 59, 60, 162, 193})
      rs[i] = UINT32_MAX;
    for (auto i : {168, 190, 191, 192})
      rs[i] = 15;
    for (auto i : {37, 38, 154, 155, 158, 178, 179, 182})
      rs[i] = 0x3f800000;
    rs[166] = 0x42800000;
    for (auto& s : samplers)
      for (auto i : {1, 2, 3, 5, 6, 10})
        s[i] = 1;
    for (unsigned i = 0; i < 8; ++i) {
      auto& s = tss[i];
      s[1] = i ? 1 : 4;
      s[4] = i ? 1 : 2;
      s[2] = s[5] = 2;
      s[3] = s[6] = s[26] = s[27] = s[28] = 1;
      s[11] = i;
    }
    for (auto& m : matrices)
      for (unsigned i = 0; i < 16; ++i)
        m.m[i] = i % 5 == 0;
    material.diffuse = material.ambient = {1, 1, 1, 1};
  }
};
struct Session {
  DirectEncodeState sut, parity;
  Serial ref;
  Dxmt9DirectResult result{};
  uint32_t required = (1u << 21) - 1;
  bool open = false;
  std::array<uint64_t, 5> writers{};
  unsigned writerCount = 0;
  // Two pixels per aspect distinguish partial/scissored clears from full clears.
  using Image = std::array<std::array<uint32_t, 2>, 3>;
  std::array<Image, 64> actual{}, expected{};
  Session() {
    sut.bindToCurrentThread();
    parity.bindToCurrentThread();
    // Calibrate the hook rather than accepting a permanently-zero counter.
    allocations = 0;
    measuring = true;
    void* (*volatile allocate)(size_t) = &::operator new;
    void* p = allocate(17);
    measuring = false;
    ::operator delete(p);
    if (allocations != 1) fail(6);
  }
  void fail(unsigned e) {
    if (!result.error) {
      result.error = e;
      result.failed_step = result.steps;
    }
  }
  void paint(std::array<Image, 64>& images, unsigned aspects, uint32_t color, uint32_t depth,
             uint32_t stencil, bool partial, const std::array<core::Handle, 4>& rts,
             core::Handle ds) {
    for (unsigned aspect = 0; aspect < 3; ++aspect)
      if (aspects & (1u << aspect)) {
        for (unsigned target = 0; target < (aspect ? 1u : 4u); ++target) {
          auto id = aspect ? ds.value : rts[target].value;
          if (!id) continue;
          for (unsigned pixel = 0; pixel < (partial ? 1u : 2u); ++pixel)
            images[id % 64][aspect][pixel] = aspect == 0 ? color : aspect == 1 ? depth : stencil;
        }
      }
  }
  void flush() {
    auto& p = sut.pendingClear;
    paint(actual, p.aspects, p.colorARGB, std::bit_cast<uint32_t>(p.z), p.stencil, false,
          p.renderTargets, p.depthStencil);
    p.reset();
    if (actual != expected) fail(4);
  }
  bool matches(const DirectEncodeState& s) {
    bool ok = equal(s.renderStates, ref.rs) && equal(s.viewport, ref.vp) &&
              equal(s.scissorRect, ref.sc) && s.indexBuffer == ref.ib &&
              s.indexBufferIndex == ref.ibIndex && s.vertexShader == ref.vs &&
              s.pixelShader == ref.ps && s.vertexDeclaration == ref.decl && s.fvf == ref.fvf &&
              s.textures == ref.textures && s.renderTargets == ref.rts &&
              s.depthStencil == ref.ds && equal(s.samplerStates, ref.samplers) &&
              equal(s.textureStageStates, ref.tss) && equal(s.transforms, ref.matrices) &&
              equal(s.material, ref.material) && equal(s.clipPlanes, ref.planes);
    for (unsigned i = 0; i < 16; ++i) {
      auto& a = s.streams[i];
      auto& b = ref.streams[i];
      ok &= a.handle == b.handle && a.handleIndex == b.index && a.offset == b.offset &&
            a.stride == b.stride && a.frequency == b.frequency;
    }
    for (unsigned i = 0; i < 8; ++i)
      ok &= equal(s.lights[i].light, ref.lights[i]) && s.lights[i].enabled == ref.enabled[i];
    const void* files[] = {s.vsConstF.data(), s.vsConstI.data(), s.vsConstB.data(),
                           s.psConstF.data(), s.psConstI.data(), s.psConstB.data()};
    for (unsigned b = 0; b < 6; ++b)
      ok &= std::memcmp(files[b], ref.constants[b].data(), caps[b] * (b % 3 == 2 ? 4 : 16)) == 0;
    return ok;
  }
  void apply(Dxmt9DirectCommand c) {
    alignas(8) std::array<std::byte, 8192> wire{};
    std::array<core::Handle, 1> handles{core::Handle{c.value % 64}};
    auto* data = wire.data() + 72;
    unsigned size = 0, bank = 0, start = 0, count = 0;
    uint32_t dirty = 0;
    auto put = [&]<class T>(T v) {
      size = sizeof(T);
      std::memcpy(data, &v, size);
    };
    auto bit = [](DirectDirtyMask d) { return static_cast<uint32_t>(d); };
    using D = DirectDirtyMask;
    if (c.op == 2 || (c.kind >= 18 && c.kind <= 23)) {
      bank = c.op == 2 ? c.kind % 6 : c.kind - 18;
      start = c.slot % caps[bank];
      count = std::min(c.count, caps[bank] - start);
      unsigned width = bank % 3 == 2 ? 4 : 16;
      put(D9CCommandChunkWireConstantRange{start, count});
      for (unsigned i = 0; i < count * width; i += 4)
        std::memcpy(data + 8 + i, &c.value, 4);
      size += count * width;
      std::memcpy(ref.constants[bank].data() + start * width, data + 8, count * width);
      if (count) dirty = 1u << (12 + bank);
    } else {
      unsigned slot = c.slot;
      switch (c.kind) {
        case 1: {
          slot %= 256;
          put(D9CCommandChunkWireRenderState{slot, c.value});
          ref.rs[slot] = c.value;
          // Independent domain requirements, deliberately only necessary bits.
          if (slot == 57)
            dirty = bit(D::StencilRef);
          else if (slot == 193)
            dirty = bit(D::BlendFactor);
          else if (slot == 8 || slot == 22 || slot == 175 || slot == 195)
            dirty = bit(D::CullRasterizer);
          else if (slot == 174)
            dirty = bit(D::Scissor | D::CullRasterizer);
          else if (slot == 7 || slot == 14 || slot == 23 || (slot >= 52 && slot <= 56) ||
                   slot == 58 || slot == 59 || (slot >= 185 && slot <= 189))
            dirty = bit(D::DepthStencil);
          // Blend and color outputs affect pipeline selection. Alpha testing
          // and sample coverage additionally affect fragment inputs.
          else if (slot == core::RS_SRC_BLEND || slot == core::RS_DEST_BLEND ||
                   slot == core::RS_ALPHABLEND_ENABLE || slot == core::RS_BLEND_OP ||
                   slot == core::RS_COLOR_WRITE_ENABLE || slot == core::RS_SRGB_WRITE_ENABLE ||
                   (slot >= core::RS_COLOR_WRITE_ENABLE1 && slot <= core::RS_COLOR_WRITE_ENABLE3) ||
                   (slot >= core::RS_SEPARATE_ALPHA_BLEND_ENABLE &&
                    slot <= core::RS_BLEND_OP_ALPHA))
            dirty = bit(D::Pipeline);
          else if (slot == core::RS_ALPHA_TEST_ENABLE || slot == core::RS_ALPHA_REF ||
                   slot == core::RS_ALPHA_FUNC || slot == core::RS_MULTISAMPLE_MASK)
            dirty = bit(D::Pipeline | D::FfpPs | D::DrawVolatile);
          else
            dirty = bit(D::Pipeline | D::FfpVs | D::FfpPs | D::DrawVolatile);
          break;
        }
        case 2:
          slot %= 20;
          put(D9CCommandChunkWireTextureBinding{slot, 1, 0, 0});
          ref.textures[slot] = handles[0];
          dirty = bit(D::Textures);
          break;
        case 3:
          slot %= 16;
          put(D9CCommandChunkWireStreamBinding{slot, 1, 0, c.selector, c.value, 1, 0});
          ref.streams[slot] = {handles[0], 0, c.selector, c.value, 1};
          dirty = bit(D::Streams);
          break;
        case 4:
          slot %= 2;
          put(D9CCommandChunkWireShaderBinding{slot, 1, 0, 0});
          (slot ? ref.ps : ref.vs) = handles[0];
          dirty = bit(D::Pipeline);
          break;
        case 5:
          put(D9CCommandChunkWireVertexInput{1, c.selector % 2, c.value,
                                             c.selector % 2 ? 0u : UINT32_MAX});
          ref.fvf = c.value;
          ref.decl = c.selector % 2 ? handles[0] : core::Handle{};
          dirty = bit(D::Pipeline | D::Streams | D::FfpVs);
          break;
        case 6:
          put(D9CCommandChunkWireIndexBinding{1, 0});
          ref.ib = handles[0];
          ref.ibIndex = 0;
          dirty = bit(D::IndexBuffer);
          break;
        case 7:
          if (sut.pendingClear.aspects &&
              !sut.pendingClear.mustFlushBefore(PendingClearFlushReason::RenderTargetSwitch))
            fail(4);
          flush();
          slot %= 4;
          put(D9CCommandChunkWireRenderTargetBinding{slot, 1, 0, 0});
          ref.rts[slot] = handles[0];
          dirty = bit(D::RenderTargets);
          break;
        case 8:
          if (sut.pendingClear.aspects &&
              !sut.pendingClear.mustFlushBefore(PendingClearFlushReason::RenderTargetSwitch))
            fail(4);
          flush();
          put(D9CCommandChunkWireDepthStencilBinding{1, 0});
          ref.ds = handles[0];
          dirty = bit(D::RenderTargets);
          break;
        case 9:
          ref.vp = {c.slot, c.selector, c.value, 32, 0, 1};
          put(ref.vp);
          dirty = bit(D::Viewport);
          break;
        case 10:
          ref.sc = {0, 0, static_cast<int32_t>(c.value), 32};
          put(ref.sc);
          dirty = bit(D::Scissor);
          break;
        case 11:
          ref.material.power = std::bit_cast<float>(c.value);
          put(ref.material);
          dirty = bit(D::FfpVs);
          break;
        case 12: {
          slot %= 6;
          D9CCommandChunkWireClipPlane v{slot, 0, {}};
          for (unsigned i = 0; i < 4; ++i)
            v.values[i] = ref.planes[slot][i] = std::bit_cast<float>(c.value);
          put(v);
          dirty = bit(D::FfpVs);
          break;
        }
        case 13:
          slot %= 8;
          put(D9CDrawPacketTextureStageState{slot, c.selector % 33, c.value});
          ref.tss[slot][c.selector % 33] = c.value;
          dirty = bit(D::FfpVs | D::FfpPs | D::Pipeline);
          break;
        case 14:
          slot %= 20;
          put(D9CDrawPacketSamplerState{slot, c.selector % 14, c.value});
          ref.samplers[slot][c.selector % 14] = c.value;
          dirty = bit(D::Samplers);
          break;
        case 15: {
          slot = c.selector % 2 ? 2 + slot % 2 : 256 + slot % 256;
          auto& m = ref.matrices[slot];
          for (auto& f : m.m)
            f = std::bit_cast<float>(c.value);
          put(D9CDrawPacketTransform{slot, 0, m});
          dirty = bit(D::FfpVs);
          break;
        }
        case 16: {
          slot %= 8;
          ref.lights[slot].type = c.value;
          put(D9CCommandChunkWireLight{slot, 0, ref.lights[slot]});
          dirty = bit(D::FfpVs | D::Pipeline);
          break;
        }
        case 17:
          slot %= 8;
          ref.enabled[slot] = c.value % 2;
          put(D9CCommandChunkWireLightEnable{slot, c.value % 2});
          dirty = bit(D::FfpVs | D::Pipeline);
          break;
        default:
          fail(1);
          return;
      }
    }
    required |= 0u;
    const bool suppressedNoop =
        c.op == 1u &&
        ((c.kind == 1u && sut.renderStates[c.slot % 256u] == c.value) ||
         (c.kind == 2u && sut.textures[c.slot % 20u] == handles[0]) ||
         (c.kind == 4u && (((c.slot % 2u) ? sut.pixelShader : sut.vertexShader) == handles[0])) ||
         (c.kind == 5u && sut.fvf == c.value &&
          sut.vertexDeclaration == ((c.selector % 2u) ? handles[0] : core::Handle{})) ||
         (c.kind == 6u && sut.indexBuffer == handles[0] && sut.indexBufferIndex == 0u) ||
         (c.kind == 13u && sut.textureStageStates[c.slot % 8u][c.selector % 33u] == c.value) ||
         (c.kind == 14u && sut.samplerStates[c.slot % 20u][c.selector % 14u] == c.value));
    if (!suppressedNoop) required |= dirty;
    auto before = sut.constDirtyRanges;
    bool ok, other;
    // All wire preparation and reference work is outside the measured window.
    allocations = 0;
    measuring = true;
    if (c.op == 2) {
      ok = sut.applyConstantRecord(14 + bank, {data, size});
      other = parity.applyConstantRecord(14 + bank, {data, size});
    } else {
      D9CCommandChunkWireDrawHeader h{};
      h.sectionCount = 1;
      h.sectionTableOffset = 56;
      h.sectionPayloadOffset = 72;
      std::memcpy(wire.data(), &h, sizeof(h));
      D9CCommandChunkWireSectionDesc d{
          static_cast<uint16_t>(c.kind),
          static_cast<uint16_t>(c.kind >= 18 ? (bank % 3 == 2 ? 4 : 16) : size),
          c.kind >= 18 ? count : 1, 72, size};
      std::memcpy(wire.data() + 56, &d, sizeof(d));
      ok = sut.applySparseSections({wire.data(), 72 + size}, handles);
      other = parity.applySparseSections({wire.data(), 72 + size}, handles);
    }
    measuring = false;
    result.warm_heap_allocs += allocations;
    if (allocations) fail(6);
    if (!ok || !other) fail(1);
    if (count && (sut.constDirtyRanges[bank].minDirtyReg > start ||
                  sut.constDirtyRanges[bank].maxDirtyReg < start + count))
      fail(7);
    if (c.op == 1 && c.kind == 2 && !suppressedNoop &&
        !(sut.dirtyTextureMask & (1u << (c.slot % 20))))
      fail(3);
    if (c.op == 1 && c.kind == 3 && !(sut.dirtyStreamMask & (1u << (c.slot % 16)))) fail(3);
    if (c.op == 1 && c.kind == 14 && !suppressedNoop &&
        !(sut.dirtySamplerMask & (1u << (c.slot % 20))))
      fail(3);
    for (unsigned b = 0; b < 6; ++b) {
      auto a = before[b], z = sut.constDirtyRanges[b];
      if (a.maxDirtyReg && (z.minDirtyReg > a.minDirtyReg || z.maxDirtyReg < a.maxDirtyReg))
        fail(7);
    }
  }
  void step(Dxmt9DirectCommand c) {
    if (result.error) return;
    ++result.steps;
    switch (c.op) {
      case 0:
        flush();
        sut.reset();
        parity.reset();
        ref = Serial{};
        required = (1u << 21) - 1;
        open = false;
        break;
      case 1:
      case 2:
        apply(c);
        break;
      case 3: {
        unsigned aspects = c.kind & 7;
        if (!aspects) {
          fail(1);
          break;
        }
        bool partial = c.selector % 2;
        if (open) {
          sut.onRenderPassClosed();
          parity.onRenderPassClosed();
          open = false;
        }
        PendingClearEligibilityInput input{
            partial ? 1u : 0u, partial, false, true, static_cast<uint8_t>(aspects), 7, false, true};
        D9CCommandChunkWireClear clear{aspects, c.value,         std::bit_cast<float>(c.value),
                                       c.value, input.rectCount, 0};
        if (partial) {
          if (sut.pendingClear.coalesce(input, clear, ref.rts, ref.ds)) fail(4);
          if (sut.pendingClear.aspects &&
              !sut.pendingClear.mustFlushBefore(PendingClearFlushReason::IncompatiblePartialClear))
            fail(4);
          flush();
          paint(actual, aspects, c.value, c.value, c.value, true, ref.rts, ref.ds);
        } else if (!sut.pendingClear.coalesce(input, clear, ref.rts, ref.ds))
          fail(4);
        paint(expected, aspects, c.value, c.value, c.value, partial, ref.rts, ref.ds);
        break;
      }
      case 4: {
        auto reason = static_cast<PendingClearFlushReason>(c.slot % 9);
        bool wanted = sut.pendingClear.aspects && c.slot % 9 >= 2;
        if (sut.pendingClear.mustFlushBefore(reason) != wanted) fail(4);
        if (wanted) flush();
        break;
      }
      case 5: {
        flush();
        ActivePassWriteTextures writes{};
        writerCount = 0;
        for (auto rt : ref.rts)
          if (rt.value) writers[writerCount++] = rt.value / 4;
        if (ref.ds.value) writers[writerCount++] = ref.ds.value / 4;
        writes.count = writerCount;
        for (unsigned i = 0; i < writerCount; ++i)
          writes.owningTextures[i] = writers[i];
        sut.onRenderPassOpened(ref.rts, ref.ds, writes);
        parity.onRenderPassOpened(ref.rts, ref.ds, writes);
        open = true;
        required = (1u << 21) - 1;
        if (sut.dirtyStreamMask != 0xffff || sut.dirtyTextureMask != 0xfffff ||
            sut.dirtySamplerMask != 0xfffff)
          fail(3);
        for (unsigned b = 0; b < 6; ++b)
          if (sut.constDirtyRanges[b].minDirtyReg != 0 ||
              sut.constDirtyRanges[b].maxDirtyReg != caps[b])
            fail(3);
        break;
      }
      case 6:
        sut.onRenderPassClosed();
        parity.onRenderPassClosed();
        open = false;
        break;
      case 7: {
        flush();
        ++result.draws;
        if (!matches(sut) || !matches(parity)) fail(2);
        auto effective =
            static_cast<uint32_t>(effectiveDrawDirtyMask(sut.stateDirty, sut.encoderDirty));
        if ((effective & required) != required) fail(3);
        bool hazard = false;
        for (unsigned i = 0; open && i < writerCount; ++i)
          hazard |= writers[i] == c.slot / 4;
        if (sut.checkActivePassRawHazard(c.slot / 4) != hazard) fail(5);
        result.hazards += hazard;
        required = 0;
        sut.stateDirty = sut.encoderDirty = parity.stateDirty = parity.encoderDirty =
            DirectDirtyMask::None;
        sut.dirtyTextureMask = sut.dirtySamplerMask = sut.dirtyStreamMask = 0;
        parity.dirtyTextureMask = parity.dirtySamplerMask = parity.dirtyStreamMask = 0;
        for (auto& r : sut.constDirtyRanges)
          r.clear();
        for (auto& r : parity.constDirtyRanges)
          r.clear();
        break;
      }
      default:
        fail(1);
    }
  }
};
}  // namespace
extern "C" void* dxmt9_ephyra_direct_state_create() {
  return new Session;
}
extern "C" Dxmt9DirectResult dxmt9_ephyra_direct_state_step(void* p, Dxmt9DirectCommand c) {
  if (!p) return {0, 0, 0, 0, 1, 0};
  auto& s = *static_cast<Session*>(p);
  s.step(c);
  return s.result;
}
extern "C" void dxmt9_ephyra_direct_state_destroy(void* p) {
  delete static_cast<Session*>(p);
}
extern "C" Dxmt9DirectResult dxmt9_ephyra_direct_state(const Dxmt9DirectCommand* commands,
                                                       size_t n) {
  if (!commands && n) return {0, 0, 0, 0, 1, 0};
  Session session;
  for (size_t i = 0; i < n; ++i)
    session.step(commands[i]);
  session.flush();
  return session.result;
}
