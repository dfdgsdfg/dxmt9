#include "../../../src/dxmt9/metal/dxmt9_direct_encode_state.hpp"
#include "../../../src/dxmt9/metal/dxmt9_direct_binding_shadow.hpp"
#include "../../../src/d3d9/provider/device_c_chunk_schema.hpp"

#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

namespace {
bool countAllocations = false;
std::size_t allocations = 0;
}  // namespace
void* operator new(std::size_t size) {
  if (countAllocations) ++allocations;
  if (void* p = std::malloc(size ? size : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void* operator new[](std::size_t size) {
  return ::operator new(size);
}
void operator delete[](void* p) noexcept {
  ::operator delete(p);
}

using namespace dxmt9;
using namespace dxmt9::direct_wire;
namespace {
void check(bool value, int line) {
  if (!value) {
    std::fprintf(stderr, "check failed at %d\n", line);
    std::abort();
  }
}
#define CHECK(...) check((__VA_ARGS__), __LINE__)

template <class T>
void put(std::vector<std::byte>& bytes, std::size_t offset, const T& value) {
  std::memcpy(bytes.data() + offset, &value, sizeof(value));
}
struct Payload {
  std::vector<std::byte> bytes;
  explicit Payload(unsigned kind, std::span<const std::byte> data, unsigned count = 1) {
    const auto* rule = d3d9::sectionRule(kind);
    CHECK(rule);
    D9CCommandChunkWireDrawHeader header{};
    header.sectionCount = 1;
    header.sectionTableOffset = sizeof(header);
    header.sectionPayloadOffset = sizeof(header) + sizeof(D9CCommandChunkWireSectionDesc);
    D9CCommandChunkWireSectionDesc desc{static_cast<std::uint16_t>(kind), rule->elementSize, count,
                                        header.sectionPayloadOffset,
                                        static_cast<unsigned>(data.size())};
    bytes.resize(desc.payloadOffset + data.size());
    put(bytes, 0, header);
    put(bytes, header.sectionTableOffset, desc);
    std::memcpy(bytes.data() + desc.payloadOffset, data.data(), data.size());
  }
  template <class T>
  Payload(unsigned kind, const T& value) : Payload(kind, std::as_bytes(std::span(&value, 1))) {}
};
const std::array<core::Handle, 2> handles{{{0x100000001ull}, {0x200000002ull}}};
void clean(DirectEncodeState& state) {
  state.stateDirty = state.encoderDirty = DirectDirtyMask::None;
  state.dirtyStreamMask = 0;
  state.dirtyTextureMask = state.dirtySamplerMask = 0;
  for (auto& range : state.constDirtyRanges)
    range.clear();
}
bool dirty(const DirectEncodeState& state, DirectDirtyMask mask) {
  return (state.stateDirty & mask) == mask;
}
template <class T>
void apply(DirectEncodeState& state, unsigned kind, const T& value, DirectDirtyMask bits) {
  Payload payload(kind, value);
  clean(state);
  countAllocations = true;
  bool ok = state.applySparseSections(payload.bytes, handles, false);
  countAllocations = false;
  CHECK(ok && allocations == 0 && dirty(state, bits));
}
void defaults() {
  DirectEncodeState s;
  CHECK(s.renderStates[7] == 1 && s.renderStates[8] == 3 && s.renderStates[22] == 3);
  CHECK(s.renderStates[23] == 4 && s.renderStates[25] == 8);
  CHECK(s.renderStates[36] == 0 && s.renderStates[37] == std::bit_cast<unsigned>(1.0f));
  CHECK(s.renderStates[207] == 2 && s.renderStates[208] == 1);
  CHECK(s.renderStates[128] == 0 && s.renderStates[167] == 0 && s.renderStates[206] == 0);
  CHECK(s.renderStates[145] == 1 && s.renderStates[146] == 2 && s.renderStates[147] == 0);
  CHECK(s.renderStates[193] == 0xffffffff && s.renderStates[168] == 15);
  CHECK(s.renderStates[166] == std::bit_cast<unsigned>(64.0f));
  CHECK(s.material.diffuse.r == 1 && s.material.ambient.a == 1);
  CHECK(s.material.specular.r == 0 && s.material.power == 0);
  for (auto& sampler : s.samplerStates) {
    CHECK(sampler[1] == 1 && sampler[5] == 1 && sampler[6] == 1);
    CHECK(sampler[7] == 0 && sampler[10] == 1 && sampler[13] == 0);
  }
  for (unsigned i = 0; i < 8; ++i) {
    CHECK(s.textureStageStates[i][1] == (i ? 1u : 4u));
    CHECK(s.textureStageStates[i][4] == (i ? 1u : 2u));
    CHECK(s.textureStageStates[i][11] == i);
  }
  for (auto& matrix : s.transforms)
    for (unsigned i = 0; i < 16; ++i)
      CHECK(matrix.m[i] == (i % 5 == 0 ? 1.0f : 0.0f));
  for (auto& stream : s.streams)
    CHECK(!stream.handle && stream.frequency == 1);
  for (auto& reg : s.vsConstF)
    CHECK(reg == std::array<float, 4>{});
  for (auto& reg : s.psConstF)
    CHECK(reg == std::array<float, 4>{});
  CHECK(s.stateDirty == kAllEncoderDirtyBits && s.encoderDirty == kAllEncoderDirtyBits);
  CHECK(s.constDirtyRanges[0].maxDirtyReg == 256 && s.constDirtyRanges[3].maxDirtyReg == 224);
  CHECK(!s.passOpen && !s.pendingClear.aspects && s.viewport.maxZ == 1.0f);
}
void sections() {
  using D = DirectDirtyMask;
  DirectEncodeState s;
  apply(s, 1, D9CCommandChunkWireRenderState{57, 77}, D::StencilRef);
  CHECK(s.renderStates[57] == 77);
  apply(s, 2, D9CCommandChunkWireTextureBinding{19, 1, 1, 0}, D::Textures);
  CHECK(s.textures[19] == handles[1] && s.dirtyTextureMask == (1u << 19));
  apply(s, 3, D9CCommandChunkWireStreamBinding{15, 1, 0, 12, 24, 3, 0}, D::Streams);
  CHECK(s.streams[15].handle == handles[0] && s.streams[15].handleIndex == 0);
  CHECK(s.streams[15].offset == 12 && s.streams[15].stride == 24 && s.streams[15].frequency == 3);
  CHECK(s.dirtyStreamMask == 0x8000);
  apply(s, 4, D9CCommandChunkWireShaderBinding{0, 1, 0, 0}, D::Pipeline);
  apply(s, 4, D9CCommandChunkWireShaderBinding{1, 1, 1, 0}, D::Pipeline);
  CHECK(s.vertexShader == handles[0] && s.pixelShader == handles[1]);
  apply(s, 5, D9CCommandChunkWireVertexInput{1, 1, 0x112, 0}, D::Pipeline | D::Streams);
  CHECK(s.vertexDeclaration == handles[0] && s.fvf == 0x112);
  apply(s, 5, D9CCommandChunkWireVertexInput{1, 0, 0x224, 0xffffffff}, D::Pipeline);
  CHECK(!s.vertexDeclaration && s.fvf == 0x224);
  apply(s, 6, D9CCommandChunkWireIndexBinding{1, 1}, D::IndexBuffer);
  CHECK(s.indexBuffer == handles[1] && s.indexBufferIndex == 1);
  apply(s, 7, D9CCommandChunkWireRenderTargetBinding{3, 1, 1, 0}, D::RenderTargets);
  CHECK(s.renderTargets[3] == handles[1]);
  apply(s, 8, D9CCommandChunkWireDepthStencilBinding{1, 0}, D::RenderTargets);
  CHECK(s.depthStencil == handles[0]);
  D9CViewport viewport{2, 3, 640, 480, 0.1f, 0.9f};
  apply(s, 9, viewport, D::Viewport);
  CHECK(std::memcmp(&s.viewport, &viewport, sizeof(viewport)) == 0);
  apply(s, 10, D9CRect{1, 2, 300, 400}, D::Scissor);
  CHECK(s.scissorRect.right == 300);
  D9CMaterial material{};
  material.power = 9;
  apply(s, 11, material, D::FfpVs);
  CHECK(s.material.power == 9);
  apply(s, 12, D9CCommandChunkWireClipPlane{5, 0, {1, 2, 3, 4}}, D::FfpVs);
  CHECK(s.clipPlanes[5][3] == 4);
  apply(s, 13, D9CDrawPacketTextureStageState{7, 32, 42}, D::FfpPs);
  CHECK(s.textureStageStates[7][32] == 42);
  apply(s, 14, D9CDrawPacketSamplerState{19, 13, 9}, D::Samplers);
  CHECK(s.samplerStates[19][13] == 9 && s.dirtySamplerMask == (1u << 19));
  D9CDrawPacketTransform transform{};
  transform.state = 511;
  transform.matrix.m[0] = 8;
  apply(s, 15, transform, D::FfpVs);
  CHECK(s.transforms[511].m[0] == 8);
  D9CCommandChunkWireLight light{};
  light.slot = 7;
  light.light.type = 3;
  apply(s, 16, light, D::FfpVs);
  CHECK(s.lights[7].light.type == 3);
  apply(s, 17, D9CCommandChunkWireLightEnable{7, 1}, D::FfpVs);
  CHECK(s.lights[7].enabled);
  const std::array<std::byte, 4> up{};
  for (unsigned kind : {24u, 25u}) {
    Payload payload(kind, std::span<const std::byte>(up), 4);
    CHECK(s.applySparseSections(payload.bytes, handles, false));
  }
  apply(s, 2, D9CCommandChunkWireTextureBinding{19, 1, 0xffffffff, 0}, D::Textures);
  CHECK(!s.textures[19]);
  // valid=0 means absent/uninitialized, not a null binding (valid=1 + null).
  Payload absentTexture(2, D9CCommandChunkWireTextureBinding{0, 0, 0xffffffff, 0});
  s.textures[0] = handles[0];
  clean(s);
  CHECK(s.applySparseSections(absentTexture.bytes, handles, true));
  CHECK(s.textures[0] == handles[0] && s.stateDirty == D::None);
  Payload absentStream(3, D9CCommandChunkWireStreamBinding{15, 0, 0xffffffff, 0, 0, 0, 0});
  CHECK(s.applySparseSections(absentStream.bytes, handles, true));
  CHECK(s.streams[15].handle == handles[0] && s.streams[15].frequency == 3);
}
void constants() {
  DirectEncodeState s;
  const std::array<unsigned, 6> caps{256, 16, 16, 224, 16, 16};
  for (unsigned bank = 0; bank < 6; ++bank) {
    unsigned width = bank % 3 == 2 ? 4 : 16;
    std::vector<std::byte> data(8 + 2 * width, std::byte{0x11});
    put(data, 0, D9CCommandChunkWireConstantRange{caps[bank] - 2, 2});
    Payload payload(18 + bank, std::span<const std::byte>(data), 2);
    clean(s);
    CHECK(s.applySparseSections(payload.bytes, handles, false));
    CHECK(s.constDirtyRanges[bank].minDirtyReg == caps[bank] - 2);
    CHECK(s.constDirtyRanges[bank].maxDirtyReg == caps[bank]);
    CHECK((static_cast<unsigned>(s.stateDirty) & (1u << (12 + bank))) != 0);
    std::array<const void*, 6> files{s.vsConstF.data(), s.vsConstI.data(), s.vsConstB.data(),
                                     s.psConstF.data(), s.psConstI.data(), s.psConstB.data()};
    CHECK(std::memcmp(static_cast<const std::byte*>(files[bank]) + (caps[bank] - 2) * width,
                      data.data() + 8, 2 * width) == 0);
    put(data, 0, D9CCommandChunkWireSetConst{1, 2});
    CHECK(s.applyConstantRecord(14 + bank, data));
    CHECK(s.constDirtyRanges[bank].minDirtyReg == 1 &&
          s.constDirtyRanges[bank].maxDirtyReg == caps[bank]);
    CHECK(std::memcmp(static_cast<const std::byte*>(files[bank]) + width, data.data() + 8,
                      2 * width) == 0);
    put(data, 0, D9CCommandChunkWireSetConst{caps[bank] - 1, 2});
    CHECK(!s.applyConstantRecord(14 + bank, data));
    data.pop_back();
    CHECK(!s.applyConstantRecord(14 + bank, data));
  }
  CHECK(!s.applyConstantRecord(20, {}));
}
void transitions() {
  using D = DirectDirtyMask;
  DirectEncodeState s;
  for (unsigned value : {11u, 22u, 11u}) {
    apply(s, 1, D9CCommandChunkWireRenderState{57, value}, D::StencilRef);
    CHECK(s.renderStates[57] == value);
  }
  Payload snapshot(1, D9CCommandChunkWireRenderState{57, 11});
  clean(s);
  CHECK(s.applySparseSections(snapshot.bytes, handles, true) && !dirty(s, D::StencilRef));
  CHECK(s.samplerStates[0][1] == 1);  // absent state is not reset
  Payload changedSnapshot(1, D9CCommandChunkWireRenderState{57, 33});
  CHECK(s.applySparseSections(changedSnapshot.bytes, handles, true) && dirty(s, D::StencilRef) &&
        s.renderStates[57] == 33);
  CHECK(s.samplerStates[0][1] == 1);  // absent state is not reset
  apply(s, 1, D9CCommandChunkWireRenderState{57, 11}, D::StencilRef);
  clean(s);
  apply(s, 1, D9CCommandChunkWireRenderState{27, 1}, D::Pipeline);
  CHECK(!dirty(s, D::FfpVs) && !dirty(s, D::FfpPs) && !dirty(s, D::DrawVolatile));
  clean(s);
  apply(s, 1, D9CCommandChunkWireRenderState{24, 128}, D::Pipeline | D::FfpPs | D::DrawVolatile);
  CHECK(!dirty(s, D::FfpVs));
  clean(s);
  DirectBindingShadow shadow;
  CHECK(shadow.decideStencilRefBind(5));
  CHECK(!shadow.decideStencilRefBind(5));
  CHECK(shadow.decideStencilRefBind(9));
  CHECK(shadow.decideBlendColorBind(0x11223344u));
  CHECK(!shadow.decideBlendColorBind(0x11223344u));
  shadow.resetPass();
  CHECK(shadow.decideStencilRefBind(9));
  CHECK(shadow.decideBlendColorBind(0x11223344u));
  ActivePassWriteTextures writes{{0, 77, 88, 99, 100}, 5};
  s.onRenderPassOpened(s.renderTargets, s.depthStencil, writes);
  CHECK(s.encoderDirty == encoderDirtyAfterPassOpen() && s.stateDirty == D::None);
  CHECK(s.renderStates[57] == 11 && s.dirtyStreamMask == 0xffff && s.dirtyTextureMask == 0xfffff);
  CHECK(effectiveDrawDirtyMask(s.stateDirty, s.encoderDirty) == kAllEncoderDirtyBits);
  CHECK(s.checkActivePassRawHazard(0) && s.checkActivePassRawHazard(100));
  CHECK(!s.checkActivePassRawHazard(101));
  s.onRenderPassClosed();
  CHECK(!s.checkActivePassRawHazard(77));
  auto& p = s.pendingClear;
  PendingClearEligibilityInput input{0, false, false, true, 1, 7, false, true};
  D9CCommandChunkWireClear clear{1, 0xaabbccdd, 0.5f, 7, 0, 0};
  CHECK(p.coalesce(input, clear, s.renderTargets, s.depthStencil));
  clear.flags = input.requestedAspects = 2;
  CHECK(p.coalesce(input, clear, s.renderTargets, s.depthStencil));
  CHECK(p.aspects == 3 && p.colorARGB == 0xaabbccdd && p.z == 0.5f);
  clear.flags = input.requestedAspects = 4;
  CHECK(p.coalesce(input, clear, s.renderTargets, s.depthStencil));
  CHECK(p.aspects == 7 && p.stencil == 7);
  CHECK(!p.canCoalesce(input, s.renderTargets, handles[1]));
  input.activePassOpen = true;
  CHECK(!p.canCoalesce(input, s.renderTargets, s.depthStencil));
  input.activePassOpen = false;
  input.rectCount = 1;
  CHECK(!p.canCoalesce(input, s.renderTargets, s.depthStencil));
  for (auto reason :
       {PendingClearFlushReason::RenderTargetSwitch, PendingClearFlushReason::Barrier,
        PendingClearFlushReason::SurfaceOp, PendingClearFlushReason::Readback,
        PendingClearFlushReason::Present, PendingClearFlushReason::IncompatiblePartialClear,
        PendingClearFlushReason::ChunkEnd})
    CHECK(p.mustFlushBefore(reason));
  CHECK(!p.mustFlushBefore(PendingClearFlushReason::CompatibleClear));
  CHECK(!p.mustFlushBefore(PendingClearFlushReason::CompatibleDraw));
  CHECK(!p.mustFlushBefore(PendingClearFlushReason::ChunkEnd, false));
  s.reset();
  CHECK(!s.pendingClear.aspects && !s.passOpen && s.renderStates[57] == 0);
}
void malformed() {
  DirectEncodeState s;
  CHECK(!s.applySparseSections({}, handles, false));
  Payload badHandle(2, D9CCommandChunkWireTextureBinding{0, 1, 2, 0});
  CHECK(!s.applySparseSections(badHandle.bytes, handles, false));
  Payload badSlot(3, D9CCommandChunkWireStreamBinding{16, 1, 0, 0, 0, 1, 0});
  CHECK(!s.applySparseSections(badSlot.bytes, handles, false));
  Payload badSampler(14, D9CDrawPacketSamplerState{20, 1, 1});
  CHECK(!s.applySparseSections(badSampler.bytes, handles, false));
  Payload badTransform(15, D9CDrawPacketTransform{512, 0, {}});
  CHECK(!s.applySparseSections(badTransform.bytes, handles, false));
  Payload payload(1, D9CCommandChunkWireRenderState{57, 123});
  for (std::size_t length = 0; length < payload.bytes.size(); ++length)
    CHECK(!s.applySparseSections(std::span(payload.bytes).first(length), handles, false));
  auto original = payload.bytes;
  for (auto offset : {0xffffffffu, 0u, 1u}) {
    payload.bytes = original;
    put(payload.bytes, sizeof(D9CCommandChunkWireDrawHeader) + 8, offset);
    CHECK(!s.applySparseSections(payload.bytes, handles, false));
  }
  payload.bytes = original;
  put(payload.bytes, sizeof(D9CCommandChunkWireDrawHeader), std::uint16_t{26});
  CHECK(!s.applySparseSections(payload.bytes, handles, false));
  // Valid first section followed by an invalid second one: no partial mutation.
  auto multi = original;
  multi.resize(112);
  D9CCommandChunkWireDrawHeader header{};
  header.sectionCount = 2;
  header.sectionTableOffset = 56;
  header.sectionPayloadOffset = 88;
  put(multi, 0, header);
  put(multi, 56, D9CCommandChunkWireSectionDesc{1, 8, 1, 88, 8});
  put(multi, 72, D9CCommandChunkWireSectionDesc{2, 16, 1, 96, 16});
  put(multi, 88, D9CCommandChunkWireRenderState{57, 999});
  put(multi, 96, D9CCommandChunkWireTextureBinding{0, 1, 99, 0});
  clean(s);
  CHECK(!s.applySparseSections(multi, handles, false));
  CHECK(s.renderStates[57] == 0 && s.stateDirty == DirectDirtyMask::None);
}
}  // namespace
int main() {
  defaults();
  sections();
  constants();
  transitions();
  malformed();
  std::puts(
      "Direct wire state specs passed (all 25 sections, 6 constant banks, zero warm allocations).");
}
