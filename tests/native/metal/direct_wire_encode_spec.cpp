#include "direct_wire_reference.hpp"

#include <source_location>
#include "metal/abi/dxmt9_direct_wire_query_adapter.hpp"
#include "metal/tbdr/dxmt9_pass_store_elision.hpp"
#include "wire/d3d9_uma_const_ring.hpp"

#include <cassert>
#include <cstdlib>
#include <cstdio>
#include <new>

static std::size_t allocations = 0;
static bool countAllocations = false;
void* operator new(std::size_t size) {
  if (countAllocations) ++allocations;
  if (void* p = std::malloc(size ? size : 1)) return p;
  throw std::bad_alloc();
}
void* operator new[](std::size_t size) {
  return ::operator new(size);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}

using namespace dxmt9;
using namespace dxmt9::direct_wire;
using namespace dxmt9::direct_wire::test;
namespace {
unsigned checks = 0;
void require(bool value, std::source_location loc = std::source_location::current()) {
  ++checks;
  if (!value) {
    std::fprintf(stderr, "check %u failed at %s:%u\n", checks, loc.file_name(), loc.line());
    std::abort();
  }
}
template <class T>
std::vector<std::byte> bytes(const T& v) {
  std::vector<std::byte> out(sizeof(v));
  std::memcpy(out.data(), &v, sizeof(v));
  return out;
}
struct Section {
  unsigned kind, width, count;
  std::vector<std::byte> data;
};
template <class T>
Section section(unsigned kind, T value) {
  return {kind, sizeof(T), 1, bytes(value)};
}
std::vector<std::byte> draw(std::vector<Section> sections = {}, unsigned topology = 4) {
  std::sort(sections.begin(), sections.end(), [](auto& a, auto& b) { return a.kind < b.kind; });
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = topology;
  h.primitiveCount = 1;
  h.sectionCount = sections.size();
  h.sectionTableOffset = sizeof(h);
  h.sectionPayloadOffset = sizeof(h) + sections.size() * sizeof(D9CCommandChunkWireSectionDesc);
  auto out = bytes(h);
  out.resize(h.sectionPayloadOffset);
  for (unsigned i = 0; i < sections.size(); ++i) {
    auto& s = sections[i];
    while (out.size() % 4)
      out.push_back(std::byte{});
    D9CCommandChunkWireSectionDesc d{
        static_cast<std::uint16_t>(s.kind), static_cast<std::uint16_t>(s.width), s.count,
        static_cast<unsigned>(out.size()), static_cast<unsigned>(s.data.size())};
    std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
    out.insert(out.end(), s.data.begin(), s.data.end());
  }
  return out;
}
struct Builder {
  DirectWireSlabPool pool{1};
  ValidatedWireChunk chunk;
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<std::byte> arena;
  Builder() {
    chunk.chunkSeqId = 17;
    for (unsigned i = 0; i < 12; ++i) {
      DirectWireHandleRef ref;
      ref.handle = core::Handle{2 + i};
      chunk.handles.push_back(std::move(ref));
    }
  }
  ~Builder() {
    if (!chunk.slab.empty()) {
      require(chunk.slab.finishDecode());
      require(pool.release(std::move(chunk.slab)));
    }
  }
  void add(unsigned type, std::vector<std::byte> payload) {
    while (arena.size() % 8)
      arena.push_back(std::byte{});
    records.push_back({type, 0, static_cast<unsigned>(arena.size()),
                       static_cast<unsigned>(payload.size()), 0, 0, 0, 0});
    arena.insert(arena.end(), payload.begin(), payload.end());
    if (type == 21) {
      chunk.hasPresent = true;
      chunk.presentOrdinal = 9;
    }
  }
  void seal() {
    D9CCommandChunkWireHeader h{2,
                                48,
                                32,
                                16,
                                48,
                                static_cast<unsigned>(records.size()),
                                0,
                                0,
                                static_cast<unsigned>(48 + records.size() * 32),
                                static_cast<unsigned>(arena.size()),
                                0,
                                0};
    auto slab = pool.tryAcquire(h.payloadArenaOffset + arena.size());
    require(slab.has_value());
    chunk.slab = std::move(*slab);
    std::memcpy(chunk.slab.data(), &h, sizeof(h));
    std::memcpy(chunk.slab.data() + 48, records.data(), records.size() * 32);
    std::memcpy(chunk.slab.data() + h.payloadArenaOffset, arena.data(), arena.size());
    chunk.recordCount = records.size();
    chunk.handleCount = chunk.handles.size();
  }
  void bind() {
    add(28, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 0, 0}),
                  section(8, D9CCommandChunkWireDepthStencilBinding{1, 2})}));
  }
  void constant(unsigned bank, unsigned value) {
    auto p = bytes(D9CCommandChunkWireSetConst{0, 1});
    unsigned width = bank % 3 == 2 ? 4 : 16;
    p.resize(8 + width);
    for (unsigned i = 0; i < width; ++i)
      p[8 + i] = std::byte(value);
    add(14 + bank, p);
  }
  void clear(unsigned flags = 7, unsigned color = 123, bool partial = false) {
    auto p = bytes(D9CCommandChunkWireClear{flags, color, 0.25f, color, partial ? 1u : 0u,
                                            partial ? 24u : 0u});
    if (partial) p.resize(24 + sizeof(D9CRect));
    add(20, p);
  }
};
DirectEncodeChunkResult differential(Builder& b, DirectEncodeChunkOptions options = {},
                                     bool clipped = false) {
  SerialReferenceOracle reference;
  reference.clipped = clipped;
  reference.run(b.chunk);
  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  FakeMetalBackendOps fake;
  fake.clipped = clipped;
  auto result = encoder.encodeWireChunk(b.chunk, fake, options);
  require(result.succeeded && !result.terminalFailure);
  require(fake.semantic.observations == reference.semantic.observations);
  require(fake.tails == 1 && !fake.passOpen && fake.bindingsMatch);
  return result;
}
void coverage() {
  static_assert(!needsPassVisibility(false, false));
  static_assert(needsPassVisibility(false, true));
  static_assert(needsPassVisibility(true, false));
  static_assert(needsPassVisibility(true, true));
  static_assert(!mustAccumulateVisibility(0u));
  static_assert(mustAccumulateVisibility(1u));
  static_assert(mustAccumulateVisibility(511u));
  Builder b;
  b.bind();
  for (unsigned bank = 0; bank < 6; ++bank)
    b.constant(bank, bank + 1);
  for (unsigned type = 1; type <= 4; ++type)
    b.add(type, draw({}, 6));
  b.clear();
  b.clear(2, 456);
  b.add(22, bytes(D9CCommandChunkWireStretchRect{}));
  b.add(23, bytes(D9CCommandChunkWireColorFill{}));
  b.add(24, bytes(D9CCommandChunkWireUpdateTexture{}));
  b.add(25, bytes(D9CCommandChunkWireUpdateSurface{}));
  b.add(26, bytes(D9CCommandChunkWireQueryIssue{}));
  b.add(27, bytes(D9CCommandChunkWireReadback{}));
  b.add(29, bytes(D9CCommandChunkWireReszDepthResolve{}));
  b.add(30, bytes(D9CCommandChunkWireGenerateMipmaps{}));
  b.add(21, bytes(D9CCommandChunkWirePresent{}));
  b.seal();
  std::array<bool, 31> covered{};
  for (auto r : b.records)
    covered[r.type] = true;
  require(std::count(covered.begin(), covered.end(), true) == 21);
  for (auto policy : {MidChunkCommitPolicy::Off, MidChunkCommitPolicy::PerRenderPass,
                      MidChunkCommitPolicy::PerNRecords})
    differential(b, {policy, 2});
}
void constantVersions() {
  DirectEncodeState s;
  s.bindToCurrentThread();
  for (unsigned bank = 0; bank < 6; ++bank) {
    auto payload = bytes(D9CCommandChunkWireConstantRange{3, 1});
    payload.resize(payload.size() + (bank % 3 == 2 ? 4 : 16));
    s.stateDirty = DirectDirtyMask::None;
    s.constDirtyRanges = {};
    const auto vs = s.vsConstVersion, ps = s.psConstVersion;
    require(s.applyConstantRecord(14 + bank, payload));
    require(s.vsConstVersion == vs && s.psConstVersion == ps);
    require(s.stateDirty == DirectDirtyMask::None);
    require(s.constDirtyRanges[bank].maxDirtyReg == 0);
    payload.back() = std::byte{1};
    require(s.applyConstantRecord(14 + bank, payload));
    require(s.vsConstVersion == vs + (bank < 3));
    require(s.psConstVersion == ps + (bank >= 3));
    require(s.stateDirty ==
            static_cast<DirectDirtyMask>(static_cast<unsigned>(DirectDirtyMask::VsConstF) << bank));
    require(s.constDirtyRanges[bank].minDirtyReg == 3 && s.constDirtyRanges[bank].maxDirtyReg == 4);
    const auto dirty = s.stateDirty;
    require(s.applyConstantRecord(14 + bank, payload));
    require(s.stateDirty == dirty && s.vsConstVersion == vs + (bank < 3) &&
            s.psConstVersion == ps + (bank >= 3));
  }
  const auto generation = s.renderPassGeneration;
  s.onRenderPassOpened({}, {}, {});
  require(s.renderPassGeneration == generation + 1);
  s.onRenderPassClosed();
  require(s.renderPassGeneration == generation + 1);
  const auto vs = s.vsConstVersion, ps = s.psConstVersion;
  s.reset();
  require(s.renderPassGeneration == generation + 2);
  require(s.vsConstVersion == vs + 1 && s.psConstVersion == ps + 1);
}
void constantsAndFailure() {
  Builder b;
  b.bind();
  for (unsigned generation : {1u, 2u, 1u}) {
    for (unsigned bank = 0; bank < 6; ++bank)
      b.constant(bank, generation);
    b.add(1, draw());
    b.add(26, bytes(D9CCommandChunkWireQueryIssue{}));
  }
  b.seal();
  differential(b, {MidChunkCommitPolicy::PerNRecords, 1});
  differential(b, {MidChunkCommitPolicy::PerRenderPass, 1});
  FakeMetalBackendOps baseline;
  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  auto result = encoder.encodeWireChunk(b.chunk, baseline, {MidChunkCommitPolicy::PerNRecords, 1});
  require(result.succeeded);
  for (auto mask : baseline.drawDirty)
    require(mask == kAllEncoderDirtyBits);
  for (auto ranges : baseline.drawRanges)
    for (auto range : ranges)
      require(range.maxDirtyReg > 0);
  for (std::size_t fault = 0; fault < baseline.steps; ++fault) {
    DirectMetalEncoder failing;
    failing.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    fake.failAt = fault;
    auto r = failing.encodeWireChunk(b.chunk, fake, {MidChunkCommitPolicy::PerNRecords, 1});
    require(!r.succeeded && r.terminalFailure && fake.tails == 0);
    require(r.prefixDrained == (r.committedSubCbs != 0));
    require(fake.steps == fault + 1);
    require(!fake.passOpen);
  }
}
void clears() {
  for (unsigned barrier : {0u, 21u, 22u, 26u, 27u}) {
    Builder b;
    b.bind();
    b.clear(1, 3);
    b.clear(6, 7);
    b.clear(1, 9);
    if (barrier) b.add(barrier, std::vector<std::byte>(64));
    b.seal();
    auto r = differential(b);
    require(r.pendingClearsFused == 3 && r.pendingClearsFlushed == 1);
  }
  for (bool clipped : {false, true}) {
    Builder b;
    b.bind();
    b.clear(7, 3, !clipped);
    b.add(1, draw());
    b.seal();
    auto r = differential(b, {}, clipped);
    require(r.pendingClearsFused == 0);
  }
  Builder changed;
  changed.bind();
  changed.clear();
  changed.add(28, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 4, 0})}));
  changed.clear(1, 19);
  changed.seal();
  require(differential(changed).pendingClearsFlushed == 2);
}
void indexedRepeatFallback() {
  struct RepeatSpy final : FakeMetalBackendOps {
    IndexedRepeatResult response = IndexedRepeatResult::Declined;
    unsigned attempts = 0;
    IndexedRepeatResult tryRepeatIndexed(const DirectEncodeState&,
                                         const D9CCommandChunkWireDrawHeader&) override {
      ++attempts;
      return response;
    }
  };

  for (const auto reply :
       {IndexedRepeatResult::Encoded, IndexedRepeatResult::Declined, IndexedRepeatResult::Failed}) {
    Builder b;
    b.bind();
    b.add(2, draw());
    b.add(2, draw());
    b.add(2, draw());
    b.seal();
    RepeatSpy spy;
    spy.response = reply;
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    DirectEncodeChunkOptions options;
    const auto r = encoder.encodeWireChunk(b.chunk, spy, options);
    const bool failed = reply == IndexedRepeatResult::Failed;
    require(r.succeeded == !failed && r.terminalFailure == failed);
    require(spy.attempts == (failed ? 1u : 2u));
    require(r.encodedDraws == (failed ? 1u : 3u));
    require(spy.drawDirty.size() == (reply == IndexedRepeatResult::Declined ? 3u : 1u));
    require(spy.tails == (failed ? 0u : 1u));
  }

  for (const auto policy : {MidChunkCommitPolicy::Off, MidChunkCommitPolicy::PerNRecords,
                            MidChunkCommitPolicy::PerRenderPass}) {
    Builder b;
    b.bind();
    b.add(2, draw());
    b.constant(0, 7);
    b.add(2, draw());
    b.add(26, bytes(D9CCommandChunkWireQueryIssue{}));
    b.add(2, draw());
    b.add(28, draw());
    b.add(2, draw());
    b.clear();
    b.add(2, draw());
    b.add(2, draw({section(1, D9CCommandChunkWireRenderState{174, 1})}));
    if (policy != MidChunkCommitPolicy::Off) b.add(2, draw());
    b.seal();
    RepeatSpy spy;
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    DirectEncodeChunkOptions options;
    options.midChunkPolicy = policy;
    const auto r = encoder.encodeWireChunk(b.chunk, spy, options);
    require(r.succeeded && spy.attempts == 0u && r.encodedDraws == spy.drawDirty.size());
  }
}
void hazardAndUp() {
  Builder b;
  b.bind();
  b.add(1, draw());
  b.add(1, draw({section(2, D9CCommandChunkWireTextureBinding{0, 1, 1, 0})}));
  Section indices{24, 1, 6, std::vector<std::byte>(6, std::byte{3})};
  Section vertices{25, 1, 36, std::vector<std::byte>(36, std::byte{7})};
  b.add(3, draw({vertices}, 6));
  b.add(4, draw({indices, vertices}, 6));
  b.add(1, draw());
  b.seal();
  require(differential(b, {MidChunkCommitPolicy::Off, 0}).rawHazardSplits == 4);
  // Non-alias UP -> ordinary draws must restore transient bindings.
  Builder up;
  up.bind();
  up.add(3, draw({vertices}));
  up.add(1, draw());
  up.add(4, draw({indices, vertices}));
  up.add(2, draw());
  up.seal();
  FakeMetalBackendOps fake;
  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  require(encoder.encodeWireChunk(up.chunk, fake, {MidChunkCommitPolicy::Off, 0}).succeeded);
  require((fake.drawDirty[1] & DirectDirtyMask::Streams) != DirectDirtyMask::None);
  require((fake.drawDirty[3] & DirectDirtyMask::IndexBuffer) != DirectDirtyMask::None);
  differential(up);
}
void shaderAndAllocation() {
  Builder b;
  b.bind();
  b.add(1, draw());
  b.add(1, draw({section(4, D9CCommandChunkWireShaderBinding{0, 1, 7, 0})}));
  b.add(1, draw({section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44,
                                                           D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX})}));
  b.add(1, draw({section(5, D9CCommandChunkWireVertexInput{1, 1, 0, 7})}));
  b.seal();
  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  FakeMetalBackendOps fake;
  require(encoder.encodeWireChunk(b.chunk, fake, {MidChunkCommitPolicy::Off, 0}).succeeded);
  const auto mask = fake.drawDirty[1];
  require((mask & DirectDirtyMask::Pipeline) != DirectDirtyMask::None);
  for (auto bit : {DirectDirtyMask::Streams, DirectDirtyMask::Textures, DirectDirtyMask::Samplers,
                   DirectDirtyMask::VsConstF, DirectDirtyMask::PsConstB})
    require((mask & bit) == DirectDirtyMask::None);
  require((fake.drawDirty[2] & DirectDirtyMask::Streams) != DirectDirtyMask::None);
  require((fake.drawDirty[3] & DirectDirtyMask::Streams) != DirectDirtyMask::None);
  countAllocations = true;
  auto r = encoder.encodeWireChunk(b.chunk, fake, {MidChunkCommitPolicy::Off, 0});
  countAllocations = false;
  require(r.succeeded && allocations == 0);
  differential(b);
}
void sparseNoOpsAndTextureMask() {
  DirectEncodeState state;
  state.bindToCurrentThread();
  state.reset();
  const std::array<core::Handle, 2> handles{core::Handle{17}, core::Handle{19}};
  auto apply = [&](Section value) {
    const auto payload = draw({std::move(value)});
    require(state.applySparseSections(payload, std::span<const core::Handle>(handles)));
  };
  // Exhaust the A/B/A value grammar, checking the production sparse policy
  // rather than a separate model of its no-op and non-null-mask decisions.
  for (unsigned slot = 0; slot < core::kMaxTextures; ++slot) {
    for (unsigned index : {0u, 1u, 0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX}) {
      state.stateDirty = DirectDirtyMask::None;
      apply(section(2, D9CCommandChunkWireTextureBinding{slot, 1, index, 0}));
      require(state.nonNullTextureMask ==
              (index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX ? 0u : 1u << slot));
      state.stateDirty = DirectDirtyMask::None;
      apply(section(2, D9CCommandChunkWireTextureBinding{slot, 1, index, 0}));
      require(state.stateDirty == DirectDirtyMask::None);
    }
  }
  for (unsigned value : {0u, 1u, 0u}) {
    for (unsigned domain = 0; domain < 3; ++domain) {
      auto change = domain == 0 ? section(1, D9CCommandChunkWireRenderState{27, value})
                    : domain == 1
                        ? section(13, D9CDrawPacketTextureStageState{0, 1, value})
                        : section(14, D9CDrawPacketSamplerState{0, core::SAMP_SRGB_TEXTURE, value});
      const bool changedSrgb =
          domain == 2 && state.samplerStates[0][core::SAMP_SRGB_TEXTURE] != value;
      apply(change);
      if (changedSrgb)
        require((state.stateDirty & DirectDirtyMask::Textures) != DirectDirtyMask::None);
      state.stateDirty = DirectDirtyMask::None;
      apply(change);
      require(state.stateDirty == DirectDirtyMask::None);
    }
  }
  state.reset();
  require(state.nonNullTextureMask == 0);
}
void policies() {
  Builder b;
  b.bind();
  for (unsigned i = 0; i < 5; ++i)
    b.add(1, draw());
  b.seal();
  require(differential(b, {MidChunkCommitPolicy::Off, 1}).committedSubCbs == 1);
  require(differential(b, {MidChunkCommitPolicy::PerNRecords, 2}).committedSubCbs == 3);
  require(differential(b, {MidChunkCommitPolicy::PerNRecords, 0}).committedSubCbs == 1);
  Builder passes;
  passes.bind();
  for (unsigned i = 0; i < 5; ++i) {
    passes.add(1, draw());
    passes.add(26, bytes(D9CCommandChunkWireQueryIssue{}));
  }
  passes.seal();
  require(differential(passes, {MidChunkCommitPolicy::PerRenderPass, 2}).committedSubCbs == 3);
  FakeMetalBackendOps fake;
  fake.failAt = 3;
  fake.drainSucceeds = false;
  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  auto r = encoder.encodeWireChunk(b.chunk, fake, {MidChunkCommitPolicy::PerNRecords, 1});
  require(r.terminalFailure && !r.prefixDrained && r.committedSubCbs == 1 && !fake.tails);
}
void modelStateTraces() {
  // Replay the bounded distinguishing grammar from DirectWireStateRefinement:
  // A/B/A, each reopen cause, alias read, aspect merge, target switch, barrier,
  // partial clear, draw and clear-only tail. All masks/values are enumerated.
  for (unsigned boundary = 0; boundary < 4; ++boundary) {
    for (unsigned mask = 1; mask <= 7; ++mask) {
      for (unsigned value = 0; value < 2; ++value) {
        Builder b;
        b.bind();
        for (unsigned generation : {0u, 1u, 0u}) {
          b.constant(0, generation);
          b.add(1, draw());
        }
        if (boundary == 0)
          b.add(28, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 4, 0})}));
        else if (boundary >= 2)
          b.add(22, bytes(D9CCommandChunkWireStretchRect{}));
        b.add(1, draw());
        b.add(1, draw({section(
                     2, D9CCommandChunkWireTextureBinding{0, 1, boundary == 0 ? 5u : 1u, 0})}));
        b.clear(mask, value);
        b.clear(2, 1 - value);
        b.add(28, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 6, 0})}));
        b.clear(mask, value);
        b.add(27, bytes(D9CCommandChunkWireReadback{}));
        b.add(1, draw());
        b.clear(mask, value);
        b.clear(mask, value);
        b.clear(mask, 1 - value, true);
        b.add(1, draw());
        b.clear(mask, value);
        b.add(1, draw());
        b.clear(mask, value);
        b.seal();
        auto r = differential(
            b, {boundary == 1 ? MidChunkCommitPolicy::PerNRecords : MidChunkCommitPolicy::Off, 1});
        require(r.rawHazardSplits >= 1 || boundary == 1);
      }
    }
  }
}
void sparseDomains() {
  Builder b;
  D9CDrawPacketTransform transform{};
  transform.state = 256;
  transform.matrix.m[0] = 9;
  D9CLight light{};
  light.type = 1;
  b.add(28, draw({section(1, D9CCommandChunkWireRenderState{174, 1}),
                  section(2, D9CCommandChunkWireTextureBinding{3, 1, 8, 0}),
                  section(3, D9CCommandChunkWireStreamBinding{1, 1, 3, 8, 12, 1, 0}),
                  section(4, D9CCommandChunkWireShaderBinding{0, 1, 7, 0}),
                  section(5, D9CCommandChunkWireVertexInput{1, 0, 0x112,
                                                            D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX}),
                  section(6, D9CCommandChunkWireIndexBinding{1, 4}),
                  section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 0, 0}),
                  section(8, D9CCommandChunkWireDepthStencilBinding{1, 2}),
                  section(9, D9CViewport{0, 0, 64, 64, 0, 1}), section(10, D9CRect{1, 2, 30, 40}),
                  section(11, D9CMaterial{}),
                  section(12, D9CCommandChunkWireClipPlane{1, 0, {1, 2, 3, 4}}),
                  section(13, D9CDrawPacketTextureStageState{0, 1, 2}),
                  section(14, D9CDrawPacketSamplerState{2, 1, 3}), section(15, transform),
                  section(16, D9CCommandChunkWireLight{0, 0, light}),
                  section(17, D9CCommandChunkWireLightEnable{0, 1})}));
  b.add(1, draw());
  b.seal();
  differential(b);
}
void renderPassDiagnostics() {
  using Reason = SubpassFusionDiagReason;
  using Split = perf::EncoderSplitReason;
  // All combinations include overlapping blockers and live UMA ring presence.
  // The first applicable gate owns the raw edge exactly once.
  for (unsigned bits = 0; bits < 512; ++bits) {
    ChunkPassDag::DagEvent a{}, b{};
    a.firstSegmentRecordIndex = 0;
    a.endSegmentRecordIndex = 2;
    b.firstSegmentRecordIndex = (bits & 32) ? 3 : 2;
    b.endSegmentRecordIndex = 4;
    if (bits & 16) a.firstDrawRecordIndex = ChunkPassDag::kInvalidIndex;
    a.splitByPerN = (bits & 2) != 0;
    b.hitQuery = (bits & 4) != 0;
    a.hasSharedUp = (bits & 8) != 0;
    const unsigned limit = bits & 64 ? 3 : 4;
    const bool hasUmaRing = (bits & 256) != 0;
    const auto gate = subpassPairGate(a, b, limit, !(bits & 1), bits & 128, hasUmaRing);
    const auto expected = bits & 3                    ? Reason::PairBlockedChunk
                          : bits & 4                  ? Reason::PairBlockedQuery
                          : (bits & 8) && !hasUmaRing ? Reason::PairBlockedSharedUp
                          : bits & 112                ? Reason::PairBlockedSegment
                          : bits & 128                ? Reason::PairBlockedUpload
                                                      : Reason::PairReady;
    require(gate == expected);
  }
  {
    ChunkPassDag::DagEvent shEv{};
    shEv.kind = ChunkPassDag::EventKind::Pass;
    shEv.hasSharedUp = true;
    require(subpassReplayBlocker(std::span<const ChunkPassDag::DagEvent>(&shEv, 1u), false) ==
            Reason::PreflightUmaConstIslands);
    require(subpassReplayBlocker(std::span<const ChunkPassDag::DagEvent>(&shEv, 1u), true) ==
            Reason::None);
    require(!generated::tbdrAllowIslandHoistEx(false, true, false));
    require(!generated::tbdrAllowIslandHoistEx(false, false, true));
    require(generated::tbdrAllowIslandHoistEx(false, false, false));
  }

  struct Spy : FakeMetalBackendOps {
    std::array<std::uint64_t, static_cast<unsigned>(Reason::RejectPlannerOther) + 1u> counters{};
    std::vector<Split> reasons;
    bool supportsSubpassFusion() const noexcept override { return true; }
    void noteSubpassFusionDiag(Reason reason, std::uint64_t n) noexcept override {
      counters[static_cast<unsigned>(reason)] += n;
    }
    std::uint64_t count(Reason reason) const { return counters[static_cast<unsigned>(reason)]; }
    void closeRenderPassWithDiscard(std::uint8_t ds, std::uint8_t color, Split reason) override {
      require(passOpen);
      reasons.push_back(reason);
      FakeMetalBackendOps::closeRenderPassWithDiscard(ds, color, reason);
    }
  };
  // A prefix query anywhere in the island still forces scratch replay to decline
  // onto the serial path. A UMA constant bank descriptor declines when no UMA
  // ring is bound (`!hasUmaConstRing`), but enters scratch replay safely with
  // read-only ring access when the ring is bound.
  for (unsigned bits = 1u; bits < 16u; ++bits) {
    const bool query = (bits & 1u) != 0u;
    const bool bank = (bits & 14u) != 0u;
    const auto uma =
        section(D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK,
                D9CCommandChunkWireUmaConstBank{256u, 0u, 0u, d3d9::kUmaVsSubBankRegs, 0u});
    Builder candidate;
    candidate.bind();
    if (query) candidate.add(26, bytes(D9CCommandChunkWireQueryIssue{}));
    if (bits & 2u) candidate.add(28, draw({uma}));
    candidate.add(1, draw());
    if (bits & 4u) candidate.add(1, draw({uma}));
    candidate.add(1, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 4, 0}),
                           section(2, D9CCommandChunkWireTextureBinding{0, 1, 0, 0})}));
    candidate.add(1, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 6, 0}),
                           section(2, D9CCommandChunkWireTextureBinding{0, 1, 4, 0})}));
    if (bits & 8u) candidate.add(1, draw({uma}));
    candidate.seal();
    // Negative control: subpassReplayBlocker declines UMA islands when no ring is bound.
    if (!query && bank) {
      ChunkPassDag::DagEvent ev{};
      ev.hasUmaConstBank = true;
      require(subpassReplayBlocker(std::span<const ChunkPassDag::DagEvent>(&ev, 1u), false) ==
              Reason::PreflightUmaConstIslands);
      require(subpassReplayBlocker(std::span<const ChunkPassDag::DagEvent>(&ev, 1u), true) ==
              Reason::None);
    }
    // The reference uses zero constants. Supply the same bytes in the ring
    // and independently check that the real descriptor was applied.
    SerialReferenceOracle reference;
    reference.run(candidate.chunk);
    std::array<std::byte, 4096> ring{};
    for (bool observe : {false, true}) {
      DirectMetalEncoder encoder;
      encoder.state().bindToCurrentThread();
      encoder.state().setUmaConstRing(ring.data(), ring.size());
      Spy spy;
      spy.semantic.observations.reserve(8u);
      spy.reasons.reserve(4u);
      DirectEncodeChunkOptions options{};
      options.countersEnabled = observe;
      if (query) {
        // Warm once to allocate lazy scratch pools, then verify 0 post-warmup
        // allocations on query-island encode.
        const auto result = encoder.encodeWireChunk(candidate.chunk, spy, options);
        require(result.succeeded && spy.semantic.observations == reference.semantic.observations);
        require(spy.bindingsMatch && spy.tails == 1u);
        require(result.openedPasses == 3u && spy.reasons.size() == 3u);
        require(encoder.state().umaVsBanks[0].live == bank);
        if (bank) require(encoder.state().umaVsBanks[0].cursor == 256u);
        require(spy.count(Reason::IslandsAnalyzed) == observe);
        require(spy.count(Reason::DryRunFailedIslands) == observe);
        require(spy.count(Reason::PreflightQueryIslands) == observe);
        require(spy.count(Reason::PreflightUmaConstIslands) == 0u);
        require(spy.count(Reason::DryRunRecords) == 0u);
        require(spy.count(Reason::AttemptedPairs) == 0u);
        encoder.resetState();
        encoder.state().setUmaConstRing(ring.data(), ring.size());
        Spy spy2;
        spy2.semantic.observations.reserve(8u);
        spy2.reasons.reserve(4u);
        const auto before = allocations;
        countAllocations = true;
        const auto res2 = encoder.encodeWireChunk(candidate.chunk, spy2, options);
        countAllocations = false;
        require(res2.succeeded && allocations == before && spy2.bindingsMatch && spy2.tails == 1u);
      } else {
        // Warm once to allocate scratch/entry pools, then verify 0 post-warmup
        // allocations on UMA-const island replay.
        const auto warm = encoder.encodeWireChunk(candidate.chunk, spy, options);
        require(warm.succeeded && spy.semantic.observations == reference.semantic.observations);
        require(spy.bindingsMatch && spy.tails == 1u);
        require(warm.openedPasses == 3u && spy.reasons.size() == 3u);
        require(spy.count(Reason::IslandsAnalyzed) == observe);
        require(spy.count(Reason::DryRunFailedIslands) == 0u);
        require(spy.count(Reason::PreflightUmaConstIslands) == 0u);
        require(spy.count(Reason::AttemptedPairs) == (observe ? 2u : 0u));
        require(encoder.state().umaConstRingHighWater >= 256u);
        Spy spy2;
        spy2.semantic.observations.reserve(8u);
        spy2.reasons.reserve(4u);
        const auto before = allocations;
        countAllocations = true;
        const auto res2 = encoder.encodeWireChunk(candidate.chunk, spy2, options);
        countAllocations = false;
        require(res2.succeeded && allocations == before && spy2.bindingsMatch);
      }
    }
  }
  // Cursor zero is valid. A later inline write must materialize the bank
  // exactly once and preserve every other register through island replay.
  for (bool observe : {false, true}) {
    using Register = std::array<float, 4>;
    std::array<Register, d3d9::kUmaVsSubBankRegs> original{};
    for (unsigned i = 0; i < original.size(); ++i)
      original[i] = {i + 1.f, i + 2.f, i + 3.f, i + 4.f};
    std::array<std::byte, 4096> ring{};
    std::memcpy(ring.data(), original.data(), sizeof(original));
    Builder b;
    b.bind();
    b.add(
        1,
        draw({section(D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK,
                      D9CCommandChunkWireUmaConstBank{0u, 0u, 0u, d3d9::kUmaVsSubBankRegs, 0u})}));
    auto expected = original;
    expected[3] = {31.f, 32.f, 33.f, 34.f};
    auto patch = bytes(D9CCommandChunkWireConstantRange{3u, 1u});
    auto value = bytes(expected[3]);
    patch.insert(patch.end(), value.begin(), value.end());
    b.add(D9C_COMMAND_RECORD_SET_VS_CONST_F, std::move(patch));
    b.add(1, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 4, 0}),
                   section(2, D9CCommandChunkWireTextureBinding{0, 1, 0, 0})}));
    b.seal();
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    encoder.state().setUmaConstRing(ring.data(), ring.size());
    Spy spy;
    DirectEncodeChunkOptions options{};
    options.countersEnabled = observe;
    const auto result = encoder.encodeWireChunk(b.chunk, spy, options);
    require(result.succeeded && result.encodedDraws == 2u && spy.bindingsMatch);
    require(spy.count(Reason::PreflightUmaConstIslands) == 0u);
    require(spy.count(Reason::AttemptedPairs) == observe);
    require(!encoder.state().umaVsBanks[0].live);
    require(std::equal(expected.begin(), expected.end(), spy.bound.vsConstF.begin()));
    require(std::memcmp(ring.data(), original.data(), sizeof(original)) == 0);
  }
  // Consecutive passes have a real producer/consumer relationship. The
  // fake has no physical surface metadata, so the final planner must decline.
  for (const bool readback : {false, true}) {
    Builder b;
    b.bind();
    b.add(1, draw());
    b.add(1, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 4, 0}),
                   section(2, D9CCommandChunkWireTextureBinding{0, 1, 0, 0})}));
    if (readback) {
      b.add(27, bytes(D9CCommandChunkWireReadback{}));
      b.chunk.hasReadback = true;
    }
    b.seal();
    SerialReferenceOracle reference;
    reference.run(b.chunk);
    for (const bool counters : {false, true}) {
      DirectMetalEncoder encoder;
      encoder.state().bindToCurrentThread();
      Spy spy;
      DirectEncodeChunkOptions options;
      options.countersEnabled = counters;
      const auto result = encoder.encodeWireChunk(b.chunk, spy, options);
      require(result.succeeded && spy.semantic.observations == reference.semantic.observations);
      require(spy.reasons.size() == result.openedPasses && spy.reasons.size() == 2);
      require(spy.reasons.front() == Split::Hazard);
      require(spy.reasons.back() == (readback ? Split::Readback : Split::Final));
      if (!counters) {
        for (auto value : spy.counters)
          require(value == 0);
        continue;
      }
      require(spy.count(Reason::AdjacentPairs) == 1);
      require(spy.count(Reason::PairBlockedChunk) == readback);
      require(spy.count(Reason::PairReady) == !readback);
      require(spy.count(Reason::IslandsAnalyzed) == !readback);
      // In-order lazy window pre-filters ineligible surfaces (`resolveSubpassSurfaceMeta == false`)
      // in O(1) without entering dry-run replay.
      require(spy.count(Reason::DryRunRecords) == 0u);
      require(spy.count(Reason::AttemptedPairs) == !readback);
      require(spy.count(Reason::RejectSurfaceIneligible) == !readback);
      require(spy.count(Reason::AcceptedPairs) == 0);
    }
  }
  // Per-slot consumer shader pre-filter rejects producer-fed bad slots before
  // entering dry-run replay, without falsely rejecting unrelated bad slots.
  {
    struct SlotPreFilterSpy final : Spy {
      bool resolveSubpassSurfaceMeta(core::Handle h, SubpassSurfaceMeta& out) const override {
        if (!h) return false;
        out = {};
        out.handle = h.value;
        out.owningTex = resolveOwningTextureId(h);
        out.width = 64u;
        out.height = 64u;
        return true;
      }
      std::uint32_t resolveSampledTextureMaskForShaders(core::Handle, core::Handle,
                                                        std::uint32_t) override {
        return 0x3u;
      }
      FusionConsumerShaderPreInfo resolveShadersFusionConsumerPreInfo(
          core::Handle vs, core::Handle ps) const noexcept override {
        FusionConsumerShaderPreInfo info{};
        if (ps.value == 110u) {
          info.badPsCoordSlotMask = 1u << 1;  // s0 valid, s1 bad PS coord
        } else if (ps.value == 111u) {
          info.badPsCoordSlotMask = 1u << 0;  // s0 bad PS coord
        } else if (ps.value == 112u) {
          info.badPsCoordSlotMask = 0u;  // s0 valid
        } else if (ps.value == 113u && vs.value == 120u) {
          info.badVsSlotMask = 1u << 0;  // s0 valid Texcoord + bad VS, s1 valid VPos
        }
        return info;
      }
    };
    auto buildConsumerChunk = [](Builder& c, core::Handle vs, core::Handle ps,
                                 std::uint32_t prodTexSlot, std::uint32_t otherTexSlot,
                                 core::Handle secondPs = {}) {
      c.bind();
      // Pass 0 writes RT handle 2 (handle index 0).
      c.add(1, draw());
      // Pass 1 renders to RT handle 6 (index 4), binds producer tex (index 0) on prodTexSlot
      // and unrelated tex (index 1) on otherTexSlot.
      std::vector<Section> secs;
      secs.push_back(section(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
                             D9CCommandChunkWireRenderTargetBinding{0, 1, 4, 0}));
      const std::array<D9CCommandChunkWireTextureBinding, 2> texPair{{
          {prodTexSlot, 1, 0, 0},
          {otherTexSlot, 1, 6, 0},
      }};
      secs.push_back(Section{D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                             sizeof(D9CCommandChunkWireTextureBinding), 2u, bytes(texPair)});
      const std::uint32_t vsIdx = static_cast<std::uint32_t>(c.chunk.handles.size());
      c.chunk.handles.push_back({vs, 0, 0});
      const std::uint32_t psIdx = static_cast<std::uint32_t>(c.chunk.handles.size());
      c.chunk.handles.push_back({ps, 0, 0});
      c.chunk.handleCount = static_cast<std::uint32_t>(c.chunk.handles.size());
      const std::array<D9CCommandChunkWireShaderBinding, 2> shPair{{
          {0u, 1u, vsIdx, 0u},
          {1u, 1u, psIdx, 0u},
      }};
      secs.push_back(Section{D9C_COMMAND_CHUNK_SECTION_SHADER,
                             sizeof(D9CCommandChunkWireShaderBinding), 2u, bytes(shPair)});
      c.add(1, draw(std::move(secs)));
      if (secondPs) {
        const std::uint32_t ps2Idx = static_cast<std::uint32_t>(c.chunk.handles.size());
        c.chunk.handles.push_back({secondPs, 0, 0});
        c.chunk.handleCount = static_cast<std::uint32_t>(c.chunk.handles.size());
        c.add(1, draw({section(D9C_COMMAND_CHUNK_SECTION_SHADER,
                               D9CCommandChunkWireShaderBinding{1u, 1u, ps2Idx, 0u})}));
      }
      c.seal();
    };
    auto runCase = [](Builder& c, SlotPreFilterSpy& spy) {
      DirectMetalEncoder encoder;
      encoder.state().bindToCurrentThread();
      DirectEncodeChunkOptions options;
      options.countersEnabled = true;
      const auto res = encoder.encodeWireChunk(c.chunk, spy, options);
      require(res.succeeded);
    };
    // 1) Mixed PS (s0 valid, s1 bad PS coord), producer RT on s1 -> RejectPsCoord, 0 dry-run.
    {
      Builder c;
      buildConsumerChunk(c, core::Handle{101}, core::Handle{110}, 1u, 0u);
      SlotPreFilterSpy spy;
      runCase(c, spy);
      require(spy.count(Reason::AttemptedPairs) == 1u);
      require(spy.count(Reason::RejectPsCoord) == 1u);
      require(spy.count(Reason::DryRunRecords) == 0u);
    }
    // 2) Mixed PS (s0 valid, s1 bad PS coord), producer RT on s0 -> enters dry-run.
    {
      Builder c;
      buildConsumerChunk(c, core::Handle{101}, core::Handle{110}, 0u, 1u);
      SlotPreFilterSpy spy;
      runCase(c, spy);
      require(spy.count(Reason::DryRunRecords) > 0u);
    }
    // 3) Mixed PS (s0 Texcoord, s1 VPos) + bad VS: producer on s0 -> RejectVsNotPassthrough,
    //    producer on s1 -> enters dry-run.
    {
      Builder c0;
      buildConsumerChunk(c0, core::Handle{120}, core::Handle{113}, 0u, 1u);
      SlotPreFilterSpy spy0;
      runCase(c0, spy0);
      require(spy0.count(Reason::RejectVsNotPassthrough) == 1u);
      require(spy0.count(Reason::DryRunRecords) == 0u);

      Builder c1;
      buildConsumerChunk(c1, core::Handle{120}, core::Handle{113}, 1u, 0u);
      SlotPreFilterSpy spy1;
      runCase(c1, spy1);
      require(spy1.count(Reason::DryRunRecords) > 0u);
    }
    // 4) Multi-draw consumer: Draw 1 binds producer RT on s0 with valid ps112; Draw 2 switches
    //    to bad ps111 on same texture binding -> RejectPsCoord, 0 dry-run.
    {
      Builder c;
      buildConsumerChunk(c, core::Handle{101}, core::Handle{112}, 0u, 1u, core::Handle{111});
      SlotPreFilterSpy spy;
      runCase(c, spy);
      require(spy.count(Reason::AttemptedPairs) == 1u);
      require(spy.count(Reason::RejectPsCoord) == 1u);
      require(spy.count(Reason::DryRunRecords) == 0u);
    }
  }
  Builder b;
  b.bind();
  b.add(1, draw());
  b.add(1, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 4, 0})}));
  b.clear();
  b.add(1, draw());
  b.add(26, bytes(D9CCommandChunkWireQueryIssue{}));
  b.add(1, draw());
  b.add(22, bytes(D9CCommandChunkWireStretchRect{}));
  b.add(1, draw());
  b.add(23, bytes(D9CCommandChunkWireColorFill{}));
  b.add(1, draw());
  b.add(24, bytes(D9CCommandChunkWireUpdateTexture{}));
  b.add(1, draw());
  b.add(21, bytes(D9CCommandChunkWirePresent{}));
  b.seal();
  Spy spy;
  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  const auto result = encoder.encodeWireChunk(b.chunk, spy, {});
  require(result.succeeded && result.openedPasses == spy.reasons.size());
  require(spy.reasons == std::vector{Split::RenderTargetChange, Split::ClearBarrier, Split::Query,
                                     Split::StretchRect, Split::ColorFill, Split::SurfaceCopy,
                                     Split::Present});
}

void deferredPasses() {
  DirectEncodeChunkOptions options;
  options.midChunkPolicy = MidChunkCommitPolicy::Off;
  options.deferEndOfChunkClose = true;
  // Exhaust the cross-chunk continuation / target switch / RAW / clear grammar.
  for (unsigned boundary = 0; boundary < 4; ++boundary) {
    Builder first;
    first.bind();
    first.add(1, draw());
    first.seal();
    Builder second;
    if (boundary == 1)
      second.add(28, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 4, 0})}));
    if (boundary == 2)
      second.add(28, draw({section(2, D9CCommandChunkWireTextureBinding{0, 1, 1, 0})}));
    if (boundary == 3) second.clear(1, 19, true);
    second.add(1, draw());
    second.seal();
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    auto a = encoder.encodeWireChunk(first.chunk, fake, options);
    require(a.succeeded && a.openedPasses == 1 && fake.passOpen && encoder.state().passOpen);
    const auto generation = encoder.state().renderPassGeneration;
    auto b = encoder.encodeWireChunk(second.chunk, fake, options);
    require(b.succeeded && b.openedPasses == (boundary != 0));
    require(b.rawHazardSplits == (boundary == 2));
    require(encoder.state().renderPassGeneration == generation + (boundary != 0));
    require(fake.passOpen && fake.bindingsMatch);
    require(encoder.finishDeferredPass(fake));
    require(!fake.passOpen && !encoder.state().passOpen);
    require(encoder.state().encoderDirty == kAllEncoderDirtyBits);
    const auto events = fake.events.size();
    require(encoder.finishDeferredPass(fake) && fake.events.size() == events);
  }
  Builder clear;
  clear.bind();
  clear.clear();
  clear.seal();
  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  FakeMetalBackendOps fake;
  auto result = encoder.encodeWireChunk(clear.chunk, fake, options);
  require(result.succeeded && result.openedPasses == 0 && encoder.state().pendingClear.aspects);
  fake.failAt = fake.steps;
  require(!encoder.finishDeferredPass(fake) && encoder.state().pendingClear.aspects);
  fake.failAt = std::numeric_limits<std::size_t>::max();
  require(encoder.finishDeferredPass(fake));
  require(fake.fusedOpens == 1 && !fake.passOpen && !encoder.state().pendingClear.aspects);

  Builder first;
  first.bind();
  first.add(1, draw());
  first.seal();
  require(encoder.encodeWireChunk(first.chunk, fake, options).succeeded);
  fake.closeRenderPass();
  encoder.noteExternalRenderPassClosed();
  require(!encoder.state().passOpen && encoder.state().encoderDirty == kAllEncoderDirtyBits);
  require(encoder.encodeWireChunk(first.chunk, fake, options).openedPasses == 1);
  require(encoder.finishDeferredPass(fake));
  for (bool present : {false, true}) {
    first.chunk.hasPresent = present;
    first.chunk.hasReadback = !present;
    require(encoder.encodeWireChunk(first.chunk, fake, options).succeeded);
    require(!fake.passOpen && !encoder.state().passOpen);
  }
}
void lifecycleNegativeTraces() {
  // Companion lifecycle model faults belong to ingress/queue/storage, not the
  // decoder. Pin rejection predicates here; owner tests exercise actual FIFO,
  // generation capture and slab transactions.
  require(!canReleaseWireSlabAfterDecode(false, true));                  // PrematureSlab
  require(!canExecuteDirectWireFifoItem(1, 2, false));                   // MutationReorder
  require(!canAdmitDirectWireIngress(true, false, true, false, false));  // StaleSnapshot
  require(!canRetireChunkCompletion(0, 17, true, false));                // SkipDrain
}
void sampledTextureHazardMask() {
  DirectEncodeChunkOptions options;
  options.midChunkPolicy = MidChunkCommitPolicy::Off;
  options.deferEndOfChunkClose = true;

  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  FakeMetalBackendOps fake;
  fake.sampledMaskOverride = 1u;  // Only s0 is sampled; s3 is unused.

  Builder first;
  first.bind();  // RT handle index 0 (core::Handle{2}), DS index 2 (core::Handle{4})
  std::vector<std::byte> texPair(2 * sizeof(D9CCommandChunkWireTextureBinding));
  const std::array<D9CCommandChunkWireTextureBinding, 2> bindings{{
      {0, 1, 8, 0},  // s0 -> handle 10 (no alias)
      {3, 1, 0, 0},  // s3 -> handle 2 (aliases active RT!)
  }};
  std::memcpy(texPair.data(), bindings.data(), texPair.size());
  first.add(28, draw({{2, sizeof(D9CCommandChunkWireTextureBinding), 2, texPair}}));
  first.add(1, draw());
  first.seal();
  const auto r1 = encoder.encodeWireChunk(first.chunk, fake, options);
  require(r1.succeeded && r1.openedPasses == 1 && r1.rawHazardSplits == 0);

  // Second draw keeps s3 bound to RT handle 2 while shader still only samples s0.
  Builder second;
  second.add(1, draw());
  second.seal();
  const auto r2 = encoder.encodeWireChunk(second.chunk, fake, options);
  require(r2.succeeded && r2.openedPasses == 0 && r2.rawHazardSplits == 0);

  // Third draw uses a shader that actually samples s3 -> must split and reopen!
  fake.sampledMaskOverride = (1u << 3);
  Builder third;
  third.add(1, draw());
  third.seal();
  const auto r3 = encoder.encodeWireChunk(third.chunk, fake, options);
  require(r3.succeeded && r3.openedPasses == 1 && r3.rawHazardSplits == 1);
  require(encoder.finishDeferredPass(fake));
}
void deferredDepthStencilStoreDiscard() {
  // 1) Exhaustive truth-table verification over all 1024 predicate combinations.
  for (unsigned dsMatch = 0; dsMatch < 2; ++dsMatch) {
    for (unsigned zeroRect = 0; zeroRect < 2; ++zeroRect) {
      for (unsigned vpCov = 0; vpCov < 2; ++vpCov) {
        for (unsigned scEn = 0; scEn < 2; ++scEn) {
          for (unsigned scCov = 0; scCov < 2; ++scCov) {
            for (unsigned pres = 0; pres < 2; ++pres) {
              for (unsigned req = 0; req < 8; ++req) {
                for (unsigned back = 0; back < 8; ++back) {
                  PendingClearEligibilityInput f{};
                  f.scissorEnabled = scEn != 0;
                  f.scissorCoversAttachment = scCov != 0;
                  f.viewportCoversAttachment = vpCov != 0;
                  f.requestedAspects = static_cast<std::uint8_t>(req);
                  f.backingPresentAspects = static_cast<std::uint8_t>(back);
                  f.preservesUnclearedAspects = pres != 0;
                  const std::uint64_t openDs = 4u;
                  const std::uint64_t boundDs = dsMatch ? 4u : 6u;
                  const std::uint32_t rectCount = zeroRect ? 0u : 1u;
                  const std::uint8_t expected =
                      (dsMatch && zeroRect && vpCov && (!scEn || scCov) && pres)
                          ? static_cast<std::uint8_t>((req & back) & (2u | 4u))
                          : 0u;
                  require(computePassCloseDiscardAspects(openDs, boundDs, f, rectCount) ==
                          expected);
                }
              }
            }
          }
        }
      }
    }
  }

  DirectEncodeChunkOptions options;
  options.midChunkPolicy = MidChunkCommitPolicy::Off;

  // 2) Draw(RT0, DS) -> FullClear(Z|S) -> Draw(RT0, DS): discards both D & S stores.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.bind();
    b.add(1, draw());
    b.clear(6u);
    b.add(1, draw());
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded && r.discardedDepthStores == 1 && r.discardedStencilStores == 1);
    require(fake.closeDiscards.size() == 2 && fake.closeDiscards[0] == 6u &&
            fake.closeDiscards[1] == 0u);
  }
  // 3) Draw(RT0, DS) -> FullClear(Z only): discards D only (stencil still Stored).
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.bind();
    b.add(1, draw());
    b.clear(2u);
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded && r.discardedDepthStores == 1 && r.discardedStencilStores == 0);
    require(fake.closeDiscards.size() == 2 && fake.closeDiscards[0] == 2u &&
            fake.closeDiscards[1] == 0u);
  }
  // 4) Partial rect clear or scissor-clipped clear -> must Store (discardAspects == 0).
  for (int mode = 0; mode < 2; ++mode) {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    fake.clipped = (mode == 1);
    Builder b;
    b.bind();
    b.add(1, draw());
    b.clear(6u, 0u, mode == 0);
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded && r.discardedDepthStores == 0 && r.discardedStencilStores == 0);
    require(fake.closeDiscards.size() == 1 && fake.closeDiscards[0] == 0u);
  }
  // 5) Draw(DS0) -> ApplyState(DS1) -> FullClear(DS1): DS0 not cleared, must Store!
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.bind();
    b.add(1, draw());
    b.add(28, draw({section(8, D9CCommandChunkWireDepthStencilBinding{1, 3})}));
    b.clear(6u);
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded && r.discardedDepthStores == 0 && r.discardedStencilStores == 0);
    require(fake.closeDiscards.size() == 2 && fake.closeDiscards[0] == 0u &&
            fake.closeDiscards[1] == 0u);
  }
  // 6) Draw(RT0, DS0) -> ApplyState(RT1, same DS0) -> FullClear(Z on DS0): discards Z!
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.bind();
    b.add(1, draw());
    b.add(28, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 4, 0})}));
    b.clear(2u);
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded && r.discardedDepthStores == 1 && r.discardedStencilStores == 0);
    require(fake.closeDiscards.size() == 2 && fake.closeDiscards[0] == 2u &&
            fake.closeDiscards[1] == 0u);
  }
  // 7) Draw(RT0, DS0) -> SurfaceOp(ColorFill RT0) -> FullClear(DS0):
  //    Targeted SurfaceOp tracks RT0 only, so unrelated DS0 can still discard before FullClear(DS0).
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.bind();
    b.add(1, draw());
    b.add(23, bytes(D9CCommandChunkWireColorFill{}));
    b.clear(6u);
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded && r.discardedDepthStores == 1 && r.discardedStencilStores == 1);
    require(fake.closeDiscards.size() == 2 && fake.closeDiscards[0] == 0u &&
            fake.closeDiscards[1] == 0u);
  }
}

void fallbackStoreLookaheadBounds() {
  // Call the physical-pass fallback directly so the DAG cannot satisfy the
  // assertions first. Only records after the opening draw count toward the cap.
  unsigned sampledLookups = 0u;
  const auto inspect = [&](const Builder& b, unsigned remaining = 0u, bool defer = false,
                           std::size_t trim = 0u, unsigned inherited = 0u) {
    const auto& chunk = b.chunk;
    sampledLookups = 0u;
    std::array<core::Handle, 20> textures{};
    if (inherited & (1u << 19u)) textures[19] = core::Handle{42u};
    auto owner = [](core::Handle h) { return h.value; };
    auto sampled = [&](core::Handle h) {
      ++sampledLookups;
      return h.value == 42u ? 2u : h.value;
    };
    return predictEagerDsDiscardWithStatus(
        {chunk.slab.data(), chunk.slab.size() - trim}, chunk.handles, chunk.recordCount, 1u,
        {core::Handle{2u}, {}, {}, {}}, core::Handle{4u}, {}, {}, false, false, textures, inherited,
        remaining != 0u, remaining, defer, owner, sampled,
        [](const auto&, core::Handle, unsigned flags, const auto&, const auto&, bool) {
          return PendingClearEligibilityInput{.viewportCoversAttachment = true,
                                              .requestedAspects = static_cast<std::uint8_t>(flags),
                                              .backingPresentAspects = 7u,
                                              .preservesUnclearedAspects = true};
        });
  };
  // A vertex sampler can alias RT0 via a different object. Skip the lookup
  // if the first draw never happens or the binding is replaced before it.
  for (const bool unbind : {false, true}) {
    for (const bool redraw : {false, true}) {
      Builder b;
      b.add(1, draw());
      if (unbind)
        b.add(28, draw({section(D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                                D9CCommandChunkWireTextureBinding{
                                    19u, 1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0u})}));
      if (redraw) b.add(1, draw());
      b.clear(6u);
      b.seal();
      const auto result = inspect(b, 0u, false, 0u, 1u << 19u);
      const bool sampledAlias = redraw && !unbind;
      require(sampledLookups == unsigned(sampledAlias));
      require(result.discardMask == (sampledAlias ? 0u : 6u) && !result.undecided);
      require(!inspect(b, 0u, true, 0u, 1u << 20u).discardMask && !sampledLookups);
    }
  }
  for (unsigned distance : {511u, 512u, 513u}) {
    Builder b;
    b.add(1, draw());
    for (unsigned i = 1; i < distance; ++i)
      b.constant(0, i);
    b.clear(6u);
    b.seal();
    const auto result = inspect(b);
    require(result.discardMask == (distance > 512u ? 0u : 6u));
    require(result.undecided == (distance > 512u));
  }
  {
    Builder b;
    b.add(1, draw());
    b.constant(0, 0);
    b.add(1, draw());
    b.clear(2u);
    b.seal();
    require(inspect(b, 3u).discardMask == 2u);
    for (unsigned n : {1u, 2u}) {
      const auto split = inspect(b, n, true);
      require(!split.discardMask && !split.undecided);
    }
    const auto truncated = inspect(b, 0u, true, 1u);
    require(!truncated.discardMask && !truncated.undecided);
  }
  for (bool query : {false, true}) {
    Builder b;
    b.add(1, draw());
    if (query) b.add(26, bytes(D9CCommandChunkWireQueryIssue{}));
    b.seal();
    for (bool defer : {false, true}) {
      const auto result = inspect(b, 0u, defer);
      require(!result.discardMask && result.undecided == (query || defer));
      require(!inspect(b, 1u, defer).undecided);
    }
  }
  {
    Builder b;
    b.add(1, draw());
    b.add(28, draw({section(D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                            D9CCommandChunkWireTextureBinding{0u, 1u, 99u, 0u})}));
    b.clear(6u);
    b.seal();
    const auto invalid = inspect(b, 0u, true);
    require(!invalid.discardMask && !invalid.undecided);
  }
}

void eagerDepthStencilStoreElision() {
  DirectEncodeChunkOptions options;
  options.midChunkPolicy = MidChunkCommitPolicy::PerRenderPass;

  // 1) Draw(DS) -> Const -> FullClear(Z|S): openRenderPass receives eagerDiscard=6 once.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.bind();
    b.add(1, draw());
    b.add(14, bytes(D9CCommandChunkWireSetConst{0, 0}));
    b.clear(6u);
    b.add(1, draw());
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded && r.discardedDepthStores == 1 && r.discardedStencilStores == 1);
    require(fake.openEagerDiscards.size() == 2 && fake.openEagerDiscards[0] == 6u &&
            fake.openEagerDiscards[1] == 0u);
    require(allocations == 0);
  }
  // 2) Partial rect / scissor clip / DS switch / RAW hazard / chunk end -> eager=0.
  for (int scenario = 0; scenario < 5; ++scenario) {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    if (scenario == 1) fake.clipped = true;
    Builder b;
    b.bind();
    b.add(1, draw());
    if (scenario == 0)
      b.clear(6u, 0u, true);
    else if (scenario == 1)
      b.clear(6u);
    else if (scenario == 2) {
      b.add(28, draw({section(8, D9CCommandChunkWireDepthStencilBinding{1, 3})}));
      b.clear(6u);
    } else if (scenario == 3) {
      // Handle index 2 is DS0 in Builder; binding it as texture triggers RAW split.
      b.add(28, draw({section(2, D9CCommandChunkWireTextureBinding{0, 1, 2, 0})}));
      b.add(1, draw());
      b.clear(6u);
    }
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded);
    require(!fake.openEagerDiscards.empty() && fake.openEagerDiscards[0] == 0u);
  }
  // 3) PerNRecords split before Clear -> openRenderPass must NOT discard eagerly.
  {
    DirectEncodeChunkOptions perN;
    perN.midChunkPolicy = MidChunkCommitPolicy::PerNRecords;
    perN.midChunkCap = 1;
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.bind();
    b.add(1, draw());
    b.clear(6u);
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, perN);
    require(r.succeeded && !fake.openEagerDiscards.empty() && fake.openEagerDiscards[0] == 0u);
  }
  // 4) Passes with >64 draws (up to 512 lookahead) and RT-change ApplyState right before Clear still elide DS store.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.bind();
    for (unsigned i = 0; i < 80; ++i)
      b.add(1, draw());
    b.add(28, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 1, 0})}));
    b.clear(6u);
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded && r.discardedDepthStores == 1 && r.discardedStencilStores == 1);
    require(fake.openEagerDiscards.size() == 2 && fake.openEagerDiscards[0] == 6u &&
            fake.openEagerDiscards[1] == 0u);
  }
  // 5) RT switch followed by a Draw splits the pass -> first pass must NOT discard active
  //    depth eagerly (stencil bit 4 may be discarded when pass 2 has STENCILENABLE=0).
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.bind();
    b.add(1, draw());
    b.add(28, draw({section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, 1, 0})}));
    b.add(1, draw());
    b.clear(6u);
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded);
    require(fake.openEagerDiscards.size() == 3 && (fake.openEagerDiscards[0] & 2u) == 0u &&
            fake.openEagerDiscards[1] == 6u && fake.openEagerDiscards[2] == 0u);
  }
  // 6) Hybrid cross-chunk DS elision: Chunk1 Draw -> chunk end opens with deferDsStore=true
  //    (eagerDiscard=0), Chunk2 FullClear(Z|S) closes with DontCare (discard=6).
  {
    DirectEncodeChunkOptions deferred;
    deferred.midChunkPolicy = MidChunkCommitPolicy::Off;
    deferred.deferEndOfChunkClose = true;
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;

    Builder c1;
    c1.bind();
    c1.add(1, draw());
    c1.seal();
    const auto r1 = encoder.encodeWireChunk(c1.chunk, fake, deferred);
    require(r1.succeeded && fake.passOpen && encoder.state().passOpen);
    require(fake.openEagerDiscards.size() == 1 && fake.openEagerDiscards[0] == 0u);
    require(fake.openDeferredDsStores.size() == 1 && fake.openDeferredDsStores[0]);

    Builder c2;
    c2.clear(6u);
    c2.seal();
    const auto r2 = encoder.encodeWireChunk(c2.chunk, fake, deferred);
    require(r2.succeeded && r2.discardedDepthStores == 1 && r2.discardedStencilStores == 1);
    require(fake.closeDiscards.size() == 1 && fake.closeDiscards[0] == 6u);
    require(encoder.finishDeferredPass(fake));
  }
  // 7) Hybrid deferral when lookahead hits an in-pass Query or when deferEndOfChunkClose=false.
  {
    DirectEncodeChunkOptions nonDeferred;
    nonDeferred.midChunkPolicy = MidChunkCommitPolicy::Off;
    nonDeferred.deferEndOfChunkClose = false;
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;

    Builder c1;
    c1.bind();
    c1.add(1, draw());
    c1.seal();
    const auto r1 = encoder.encodeWireChunk(c1.chunk, fake, nonDeferred);
    require(r1.succeeded && !fake.passOpen);
    require(fake.openDeferredDsStores.size() == 1 && !fake.openDeferredDsStores[0]);

    Builder c2;
    c2.bind();
    c2.add(1, draw());
    c2.add(26, bytes(D9CCommandChunkWireQueryIssue{}));
    c2.clear(6u);
    c2.seal();
    const auto r2 = encoder.encodeWireChunk(c2.chunk, fake, nonDeferred);
    require(r2.succeeded && !fake.passOpen);
    require(fake.openEagerDiscards.size() == 3 && fake.openEagerDiscards[0] == 0u &&
            fake.openEagerDiscards[1] == 6u && fake.openEagerDiscards[2] == 0u);
    require(fake.openDeferredDsStores.size() == 3 && !fake.openDeferredDsStores[0] &&
            !fake.openDeferredDsStores[1] && !fake.openDeferredDsStores[2]);

    // 8) Draw -> Query -> Draw -> Clear(6u): Pass 0 defers across Query->Draw,
    //    and Pass 1 eagerly discards before Clear(6u).
    DirectMetalEncoder enc3;
    enc3.state().bindToCurrentThread();
    FakeMetalBackendOps fake3;
    Builder c3;
    c3.bind();
    c3.add(1, draw());
    c3.add(26, bytes(D9CCommandChunkWireQueryIssue{}));
    c3.add(1, draw());
    c3.clear(6u);
    c3.seal();
    const auto r3 = enc3.encodeWireChunk(c3.chunk, fake3, nonDeferred);
    require(r3.succeeded && !fake3.passOpen);
    require(fake3.openEagerDiscards.size() == 3 && (fake3.openEagerDiscards[0] & 2u) == 0u &&
            fake3.openEagerDiscards[1] == 6u && fake3.openEagerDiscards[2] == 0u);
    require(fake3.openDeferredDsStores.size() == 3 && fake3.openDeferredDsStores[0] &&
            !fake3.openDeferredDsStores[1] && !fake3.openDeferredDsStores[2]);
  }
}

void dirtyConstFloatMaskTracking() {
  DirectEncodeState s;
  s.bindToCurrentThread();
  s.dirtyConstFloatMask[0] = {};
  std::vector<std::byte> regWrite(sizeof(D9CCommandChunkWireConstantRange) + 4u * 16u,
                                  std::byte{0});
  D9CCommandChunkWireConstantRange hdr{8u, 4u};
  std::memcpy(regWrite.data(), &hdr, sizeof(hdr));
  // Modify ONLY register 10 (index 2 inside range 8..11)
  regWrite[sizeof(hdr) + 2u * 16u] = std::byte{0x42};
  require(s.applyConstantRecord(D9C_COMMAND_RECORD_SET_VS_CONST_F, regWrite));
  require(s.dirtyConstFloatMask[0][0] == (1ull << 10u));
  // Repeat exact same bytes -> no bit should change
  s.dirtyConstFloatMask[0] = {};
  require(s.applyConstantRecord(D9C_COMMAND_RECORD_SET_VS_CONST_F, regWrite));
  require(s.dirtyConstFloatMask[0][0] == 0ull);
}
void omitUnusedDepthStencilPass() {
  struct OmitDsSpyOps final : public DirectMetalBackendOps {
    std::vector<core::Handle> openDepths;
    std::uint32_t draws = 0;
    std::uint32_t closes = 0;
    bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                        const PendingClearState*, ActivePassWriteTextures& writes,
                        std::uint8_t = 0u, bool = false) override {
      openDepths.push_back(ds);
      writes = {};
      for (auto rt : rts)
        if (rt) writes.owningTextures[writes.count++] = resolveOwningTextureId(rt);
      if (ds) writes.owningTextures[writes.count++] = resolveOwningTextureId(ds);
      return true;
    }
    void closeRenderPass() override { ++closes; }
    bool emitImmediateClear(const D9CCommandChunkWireClear&, std::span<const D9CRect>,
                            const std::array<core::Handle, 4>&, core::Handle, const D9CViewport&,
                            const D9CRect&, bool) override {
      return true;
    }
    std::uint64_t resolveOwningTextureId(core::Handle h) const override { return h.value / 2; }
    PendingClearEligibilityInput resolveAttachmentClearFacts(const std::array<core::Handle, 4>& rts,
                                                             core::Handle ds, std::uint32_t flags,
                                                             const D9CViewport&, const D9CRect&,
                                                             bool) const override {
      std::uint8_t backing = ds ? 6 : 0;
      for (auto rt : rts) {
        if (rt) {
          backing |= 1u;
          break;
        }
      }
      return {0, false, true, true, static_cast<std::uint8_t>(flags), backing, false, true};
    }
    bool flushDirtyBindingsAndDraw(DirectEncodeState& s, std::uint32_t,
                                   const D9CCommandChunkWireDrawHeader&,
                                   std::span<const DirectWireHandleRef>,
                                   std::span<const DirectWireBufferSnapshot>,
                                   const DirectUpData&) override {
      ++draws;
      s.stateDirty = s.encoderDirty = DirectDirtyMask::None;
      return true;
    }
    bool emitSurfaceOp(std::uint32_t, std::span<const std::byte>,
                       std::span<const DirectWireHandleRef>,
                       const DirectUpdateTextureDirtySnapshot* = nullptr) override {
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
  };

  DirectEncodeChunkOptions options;
  options.midChunkPolicy = MidChunkCommitPolicy::Off;
  auto rsPair = [](D9CCommandChunkWireRenderState a, D9CCommandChunkWireRenderState b) {
    const std::array<D9CCommandChunkWireRenderState, 2> pair{{a, b}};
    return Section{1, sizeof(D9CCommandChunkWireRenderState), 2, bytes(pair)};
  };

  // 1) Color clear + Z/stencil-disabled draws omit DS; enabling Z splits and
  //    attaches DS; disabling Z inside an already-open DS pass does NOT split.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    OmitDsSpyOps spy;
    Builder b;
    b.bind();
    b.clear(1u);
    b.add(28, draw({rsPair({7, 0}, {52, 0})}));
    b.add(1, draw());
    b.add(1, draw());
    b.add(28, draw({section(1, D9CCommandChunkWireRenderState{7, 1})}));
    b.add(1, draw());
    b.add(28, draw({section(1, D9CCommandChunkWireRenderState{7, 0})}));
    b.add(1, draw());
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, spy, options);
    require(r.succeeded && r.openedPasses == 2u && r.pendingClearsFused == 1u && spy.draws == 4u);
    require(spy.openDepths.size() == 2u);
    require(!spy.openDepths[0]);
    require(spy.openDepths[1] == core::Handle{4});
  }

  // 2) Standalone color-only clear omits DS when flushed.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    OmitDsSpyOps spy;
    Builder b;
    b.bind();
    b.clear(1u);
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, spy, options);
    require(r.succeeded && r.openedPasses == 1u);
    require(spy.openDepths.size() == 1u && !spy.openDepths[0]);
  }

  // 3) Pending Z clear forces DS attachment even if the following draw has Z_ENABLE=0.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    OmitDsSpyOps spy;
    Builder b;
    b.bind();
    b.clear(2u);
    b.add(28, draw({section(1, D9CCommandChunkWireRenderState{7, 0})}));
    b.add(1, draw());
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, spy, options);
    require(r.succeeded && r.openedPasses == 1u);
    require(spy.openDepths.size() == 1u && spy.openDepths[0] == core::Handle{4});
  }

  // 4) Depth-only pass (no bound color RT) with Z_ENABLE=0 & STENCIL_ENABLE=0:
  //    Under TBDR with no occlusion query, Gate 3 skips the dead draw entirely;
  //    under Conservative (or with an active occlusion query), DS stays attached.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    OmitDsSpyOps spy;
    Builder b;
    b.bind();
    b.add(28, draw({section(7,
                            D9CCommandChunkWireRenderTargetBinding{
                                0, 1, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0}),
                    rsPair({7, 0}, {52, 0})}));
    b.add(1, draw());
    b.seal();
    const auto r = encoder.encodeWireChunk(b.chunk, spy, options);
    require(r.succeeded && r.openedPasses == 0u && r.deadDrawsSkipped == 1u);
    require(spy.openDepths.empty());

    DirectMetalEncoder consEnc;
    consEnc.state().bindToCurrentThread();
    OmitDsSpyOps consSpy;
    DirectEncodeChunkOptions consOpts = options;
    consOpts.passLoweringMode = PassLoweringMode::Conservative;
    const auto rc = consEnc.encodeWireChunk(b.chunk, consSpy, consOpts);
    require(rc.succeeded && rc.openedPasses == 1u && rc.deadDrawsSkipped == 0u);
    require(consSpy.openDepths.size() == 1u && consSpy.openDepths[0] == core::Handle{4});
  }
}

bool deferredAcceptFn(std::span<const std::byte> slab, std::uint32_t recordCount,
                      std::uint32_t handleCount, const D9CCommandChunkProducerIdentity&) noexcept {
  return slab.size() >= sizeof(D9CCommandChunkWireHeader) && recordCount == 1u &&
         handleCount == 12u;
}
bool deferredRejectFn(std::span<const std::byte>, std::uint32_t, std::uint32_t,
                      const D9CCommandChunkProducerIdentity&) noexcept {
  return false;
}

void deferredWorkerValidationHook() {
  DirectEncodeChunkOptions options{MidChunkCommitPolicy::Off, 0};
  // 1) sectionsValidated == false + accepting hook flips sectionsValidated and encodes.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.add(1, draw());
    b.seal();
    b.chunk.sectionsValidated = false;
    b.chunk.deferredValidateFn = &deferredAcceptFn;
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(r.succeeded && !r.terminalFailure && b.chunk.sectionsValidated &&
            !fake.semantic.observations.empty());
  }
  // 2) sectionsValidated == false + rejecting hook fails without emitting draw commands.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.add(1, draw());
    b.seal();
    b.chunk.sectionsValidated = false;
    b.chunk.deferredValidateFn = &deferredRejectFn;
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(!r.succeeded && r.terminalFailure && !b.chunk.sectionsValidated &&
            fake.semantic.observations.empty());
  }
  // 3) sectionsValidated == false + nullptr hook fails without emitting draw commands.
  {
    DirectMetalEncoder encoder;
    encoder.state().bindToCurrentThread();
    FakeMetalBackendOps fake;
    Builder b;
    b.add(1, draw());
    b.seal();
    b.chunk.sectionsValidated = false;
    b.chunk.deferredValidateFn = nullptr;
    const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
    require(!r.succeeded && r.terminalFailure && !b.chunk.sectionsValidated &&
            fake.semantic.observations.empty());
  }
}
}  // namespace
int main() {
  constantVersions();
  coverage();
  constantsAndFailure();
  clears();
  indexedRepeatFallback();
  hazardAndUp();
  shaderAndAllocation();
  sparseNoOpsAndTextureMask();
  renderPassDiagnostics();
  deferredPasses();
  lifecycleNegativeTraces();
  sampledTextureHazardMask();
  deferredDepthStencilStoreDiscard();
  fallbackStoreLookaheadBounds();
  eagerDepthStencilStoreElision();
  policies();
  modelStateTraces();
  sparseDomains();
  dirtyConstFloatMaskTracking();
  omitUnusedDepthStencilPass();
  deferredWorkerValidationHook();
  std::printf("%u checks passed; warm encode allocations: %zu\n", checks, allocations);
}
