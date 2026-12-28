#include "seed_loader.hpp"
#include "provider/wire/device_c_chunk_validate.hpp"
#include "direct_wire_reference.hpp"
#include "metal/state/dxmt9_direct_pso_memo.hpp"

#include <mach/mach_time.h>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <new>
#include <stdexcept>

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer) || \
    __has_feature(thread_sanitizer) || __has_feature(coverage_sanitizer)
#error "Benchmark timing must not be instrumented"
#endif
#endif

// Enabled only for the separate allocation-verification pass, never latency.
static bool countAllocations = false;
static std::size_t allocations = 0;
void* operator new(std::size_t n) {
  if (countAllocations) ++allocations;
  if (auto* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void* operator new[](std::size_t n) {
  return ::operator new(n);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}
void* operator new(std::size_t n, std::align_val_t alignment) {
  if (countAllocations) ++allocations;
  void* p = nullptr;
  if (posix_memalign(&p, static_cast<std::size_t>(alignment), n ? n : 1)) throw std::bad_alloc();
  return p;
}
void* operator new[](std::size_t n, std::align_val_t a) {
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
using namespace dxmt9::direct_wire::test;
using namespace dxmt9::d3d9;
volatile std::uint64_t consumed = 0;
void require(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
std::string quote(const std::string& text) {
  std::string out = "\"";
  for (unsigned char c : text) {
    if (c < 32) throw std::runtime_error("control character in provenance");
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + '"';
}

// Observer-off symbolic sink: no state hashing, observations or per-draw counters.
// It is not Metal execution; attachment aliases mirror the frozen fake backend.
class BenchNullBackendOps final : public DirectMetalBackendOps {
public:
  bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                      const PendingClearState*, ActivePassWriteTextures& writes, std::uint8_t = 0u,
                      bool = false) override {
    writes = {};
    for (auto rt : rts)
      if (rt) writes.owningTextures[writes.count++] = rt.value / 2;
    if (ds) writes.owningTextures[writes.count++] = ds.value / 2;
    return true;
  }
  void closeRenderPass() override {}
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
    return {0,
            false,
            true,
            true,
            static_cast<std::uint8_t>(flags),
            static_cast<std::uint8_t>((ds ? 6 : 0) | (rts[0] ? 1 : 0)),
            false,
            true};
  }
  bool flushDirtyBindingsAndDraw(DirectEncodeState& state, std::uint32_t,
                                 const D9CCommandChunkWireDrawHeader&,
                                 std::span<const DirectWireHandleRef>,
                                 std::span<const DirectWireBufferSnapshot>,
                                 const dxmt9::direct_wire::DirectUpData&) override {
    state.stateDirty = state.encoderDirty = DirectDirtyMask::None;
    state.dirtyStreamMask = 0;
    state.dirtyTextureMask = state.dirtySamplerMask = 0;
    for (auto& range : state.constDirtyRanges)
      range.clear();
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

struct LaneConfig {
  std::string name;
  std::string policyName;
  std::string passLoweringName;
  DirectEncodeChunkOptions options{};
  bool isSerial = false;
};

struct Runner {
  static constexpr std::uint32_t kUmaRingCap = 65536u;
  static const std::vector<std::byte>& deterministicUmaRing() {
    static const std::vector<std::byte> ring = [] {
      std::vector<std::byte> buf(kUmaRingCap);
      constexpr std::array<float, 4> kPattern{0.125f, 0.25f, 0.0625f, 1.0f};
      for (std::size_t off = 0u; off + sizeof(kPattern) <= buf.size(); off += sizeof(kPattern)) {
        std::memcpy(buf.data() + off, kPattern.data(), sizeof(kPattern));
      }
      return buf;
    }();
    return ring;
  }
  bench::Seed seed;
  DirectWireSlabPool pool{1};
  ValidatedWireChunk chunk;
  CommandChunkEnvelope envelope{};
  CommandChunkValidationScratch scratch;
  ImportedChunkView view;
  std::array<std::unique_ptr<DirectMetalEncoder>, 2> encoders;
  DirectEncodeState state;
  BenchNullBackendOps sink;
  SerialReferenceOracle serial;
  std::array<DirectEncodeChunkResult, 2> counters{};
  std::array<std::size_t, 2> warmAllocs{};
  std::array<LaneConfig, 2> lanes{};
  std::size_t laneCount = 0;

  explicit Runner(bench::Seed input, std::span<const LaneConfig> configuredLanes)
      : seed(std::move(input)) {
    require(!configuredLanes.empty() && configuredLanes.size() <= lanes.size(),
            "invalid lane count");
    laneCount = configuredLanes.size();
    for (std::size_t i = 0; i < laneCount; ++i)
      lanes[i] = configuredLanes[i];
    const auto h = wireLoad<D9CCommandChunkWireHeader>(seed.bytes.data());
    envelope.recordCount = h.recordCount;
    envelope.handleCount = h.handleCount;
    const auto validation = validateCommandChunk(seed.bytes, envelope, &view, scratch);
    if (!validation.valid())
      throw std::runtime_error("invalid V2 seed " + seed.seed_id + " status=" +
                               std::to_string(static_cast<unsigned>(validation.status)) +
                               " record=" + std::to_string(validation.failedRecordIndex));
    std::size_t draws = 0;
    for (std::size_t i = 0; i < view.records.size(); ++i)
      if (recordRule(view.record(i).header.type)->ruleFlags & RecordRuleDraw) ++draws;
    require(h.recordCount == seed.record_count && draws == seed.draw_count, "seed count mismatch");
    auto slab = pool.tryAcquire(seed.bytes.size());
    require(slab.has_value(), "slab acquisition failed");
    chunk.slab = std::move(*slab);
    std::memcpy(chunk.slab.data(), seed.bytes.data(), seed.bytes.size());
    chunk.handles.resize(h.handleCount);
    for (unsigned i = 0; i < h.handleCount; ++i) {
      const auto handle = wireLoad<D9CCommandChunkWireHandleEntry>(
          seed.bytes.data() + h.handleTableOffset + i * sizeof(D9CCommandChunkWireHandleEntry));
      require(handle.objectId <= UINT32_MAX, "synthetic handle out of range");
      chunk.handles[i].handle = core::Handle{static_cast<std::uint32_t>(handle.objectId)};
    }
    const auto& umaRing = deterministicUmaRing();
    state.bindToCurrentThread();
    state.setUmaConstRing(umaRing.data(), kUmaRingCap);
    serial.state.setUmaConstRing(umaRing.data(), kUmaRingCap);
    // Differential semantics are checked once per direct-wire option config,
    // entirely outside timing, starting from fresh state for each lane.
    for (std::size_t i = 0; i < laneCount; ++i) {
      encoders[i] = std::make_unique<DirectMetalEncoder>();
      encoders[i]->state().bindToCurrentThread();
      encoders[i]->state().setUmaConstRing(umaRing.data(), kUmaRingCap);
      if (lanes[i].isSerial) continue;
      auto preSerial = std::make_unique<SerialReferenceOracle>();
      preSerial->state.setUmaConstRing(umaRing.data(), kUmaRingCap);
      auto preEncoder = std::make_unique<DirectMetalEncoder>();
      preEncoder->state().bindToCurrentThread();
      preEncoder->state().setUmaConstRing(umaRing.data(), kUmaRingCap);
      FakeMetalBackendOps fake;
      preSerial->run(chunk);
      counters[i] = preEncoder->encodeWireChunk(chunk, fake, lanes[i].options);
      require(counters[i].succeeded && fake.bindingsMatch &&
                  fake.semantic.observations == preSerial->semantic.observations,
              "differential precheck failed");
    }
    // Preserve serial precheck counters if only serial was selected.
    if (laneCount == 1 && lanes[0].isSerial) {
      auto preSerial = std::make_unique<SerialReferenceOracle>();
      preSerial->state.setUmaConstRing(umaRing.data(), kUmaRingCap);
      auto preEncoder = std::make_unique<DirectMetalEncoder>();
      preEncoder->state().bindToCurrentThread();
      preEncoder->state().setUmaConstRing(umaRing.data(), kUmaRingCap);
      FakeMetalBackendOps fake;
      preSerial->run(chunk);
      counters[0] = preEncoder->encodeWireChunk(chunk, fake, lanes[0].options);
      require(counters[0].succeeded && fake.bindingsMatch &&
                  fake.semantic.observations == preSerial->semantic.observations,
              "differential precheck failed");
    }
  }
  void execute(const std::string& scenario, std::size_t laneIndex) {
    if (scenario == "v2_validate") {
      require(validateCommandChunk(seed.bytes, envelope, &view, scratch).valid(),
              "validation failed");
      consumed = view.records.size();
    } else if (scenario == "direct_state_apply") {
      const auto h = wireLoad<D9CCommandChunkWireHeader>(chunk.slab.data());
      for (unsigned i = 0; i < h.recordCount; ++i) {
        const auto r = wireLoad<D9CCommandChunkWireRecordHeader>(
            chunk.slab.data() + h.recordTableOffset + i * sizeof(D9CCommandChunkWireRecordHeader));
        std::span<const std::byte> p(chunk.slab.data() + h.payloadArenaOffset + r.payloadOffset,
                                     r.payloadSize);
        const auto kind = classifyDirectWireOpcode(r.type);
        if (kind == DirectWireOpcodeClass::ConstantUpload)
          require(state.applyConstantRecord(r.type, p), "constant apply failed");
        else if (kind == DirectWireOpcodeClass::Draw || kind == DirectWireOpcodeClass::ApplyState)
          require(state.applySparseSections(p, std::span<const DirectWireHandleRef>(chunk.handles)),
                  "sparse apply failed");
      }
      consumed = state.renderStates[7];
    } else if (lanes[laneIndex].isSerial) {
      serial.semantic.observations.clear();
      serial.run(chunk);
      consumed = serial.semantic.observations.back().contents;
    } else {
      const auto result =
          encoders[laneIndex]->encodeWireChunk(chunk, sink, lanes[laneIndex].options);
      require(result.succeeded, "encode failed");
      consumed = result.encodedDraws;
    }
  }
};
std::size_t number(const std::string& text, bool allowZero, std::size_t maxValue = 1000000) {
  require(!text.empty() && text.find_first_not_of("0123456789") == std::string::npos,
          "invalid count");
  const auto n = std::stoull(text);
  require(n <= maxValue && (allowZero || n), "count out of range");
  return n;
}
MidChunkCommitPolicy parsePolicy(const std::string& value) {
  if (value == "off") return MidChunkCommitPolicy::Off;
  if (value == "per-pass") return MidChunkCommitPolicy::PerRenderPass;
  if (value == "per-n") return MidChunkCommitPolicy::PerNRecords;
  throw std::runtime_error("invalid policy: " + value);
}
PassLoweringMode parsePassLowering(const std::string& value) {
  if (value == "tbdr") return PassLoweringMode::Tbdr;
  if (value == "conservative") return PassLoweringMode::Conservative;
  throw std::runtime_error("invalid pass-lowering mode: " + value);
}

// Synthesize a canonical 1,000-draw V2 seed for R-BENCH-2.1 draw-call throughput.
bench::Seed makeSyntheticDraw1000Seed() {
  constexpr std::uint32_t kDraws = 1000u;
  D9CCommandChunkWireDrawHeader drawHdr{};
  drawHdr.primitiveType = 4u;
  drawHdr.primitiveCount = 1u;
  drawHdr.sectionCount = 1u;
  drawHdr.sectionTableOffset = sizeof(drawHdr);
  drawHdr.sectionPayloadOffset = sizeof(drawHdr) + sizeof(D9CCommandChunkWireSectionDesc);
  std::vector<std::byte> drawPayload(drawHdr.sectionPayloadOffset +
                                     sizeof(D9CCommandChunkWireRenderState));
  std::memcpy(drawPayload.data(), &drawHdr, sizeof(drawHdr));
  D9CCommandChunkWireSectionDesc secDesc{
      D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, sizeof(D9CCommandChunkWireRenderState), 1u,
      drawHdr.sectionPayloadOffset,           sizeof(D9CCommandChunkWireRenderState),
  };
  std::memcpy(drawPayload.data() + drawHdr.sectionTableOffset, &secDesc, sizeof(secDesc));

  std::vector<D9CCommandChunkWireRecordHeader> recs;
  recs.reserve(kDraws);
  std::vector<std::byte> arena;
  arena.reserve(kDraws * drawPayload.size());
  for (std::uint32_t i = 0u; i < kDraws; ++i) {
    D9CCommandChunkWireRenderState rs{7u /*RS_Z_ENABLE*/, i & 1u};
    std::memcpy(drawPayload.data() + drawHdr.sectionPayloadOffset, &rs, sizeof(rs));
    recs.push_back(D9CCommandChunkWireRecordHeader{
        D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
        D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
        static_cast<std::uint32_t>(arena.size()),
        static_cast<std::uint32_t>(drawPayload.size()),
        0u,
        0u,
        0u,
        0u,
    });
    arena.insert(arena.end(), drawPayload.begin(), drawPayload.end());
  }

  D9CCommandChunkWireHeader hdr{
      D9C_COMMAND_CHUNK_WIRE_VERSION,
      D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE,
      D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE,
      D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE,
      D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE,
      kDraws,
      static_cast<std::uint32_t>(D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE +
                                 kDraws * D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE),
      0u,
      static_cast<std::uint32_t>(D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE +
                                 kDraws * D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE),
      static_cast<std::uint32_t>(arena.size()),
      0u,
      0u,
  };
  bench::Seed seed{};
  seed.seed_id = "synthetic_draw_1000";
  seed.sha256 = "synthetic-v2-draw-1000";
  seed.campaign_id = "synthetic";
  seed.source = "dxmt9-bench";
  seed.workload_class = "draw-1000-matrix";
  seed.path = "synthetic://draw_1000";
  seed.record_count = kDraws;
  seed.draw_count = kDraws;
  seed.bytes.resize(hdr.payloadArenaOffset + arena.size());
  std::memcpy(seed.bytes.data(), &hdr, sizeof(hdr));
  std::memcpy(seed.bytes.data() + hdr.recordTableOffset, recs.data(),
              recs.size() * sizeof(recs[0]));
  std::memcpy(seed.bytes.data() + hdr.payloadArenaOffset, arena.data(), arena.size());
  return seed;
}

// Run R-BENCH-2.2 PSO memo lookup hit/miss benchmark (75% hit / 25% miss across 1024 keys).
int runPsoMemoBenchmark(std::ostream& out, const mach_timebase_info_data_t& timebase,
                        std::size_t warmup, std::size_t iters, std::size_t rounds,
                        std::size_t batch) {
  constexpr std::size_t kLookupsPerIter = 1024u;
  constexpr std::size_t kResidentKeys = 192u;
  DirectPsoMemo memo;
  std::array<DirectPsoInputs, kLookupsPerIter> keys{};
  for (std::size_t i = 0u; i < kResidentKeys; ++i) {
    DirectPsoInputs key{};
    key.vs = core::Handle{100u + (i & 31u)};
    key.ps = core::Handle{200u + (i >> 5u)};
    key.context.formats[0] = 21u;
    key.context.stageIn = true;
    key.colorWrite[0] = 0xfu;
    DirectPsoReady val{};
    val.handle = 0x1000u + i;
    memo.insert(key, val);
  }
  for (std::size_t i = 0u; i < kLookupsPerIter; ++i) {
    DirectPsoInputs key{};
    if ((i & 3u) != 3u) {
      const std::size_t idx = i % kResidentKeys;
      key.vs = core::Handle{100u + (idx & 31u)};
      key.ps = core::Handle{200u + (idx >> 5u)};
    } else {
      key.vs = core::Handle{9000u + i};
      key.ps = core::Handle{9500u + (i & 63u)};
    }
    key.context.formats[0] = 21u;
    key.context.stageIn = true;
    key.colorWrite[0] = 0xfu;
    keys[i] = key;
  }

  auto runOnce = [&]() noexcept {
    std::uint64_t hits = 0u;
    for (const auto& k : keys) {
      if (const auto* found = memo.find(k)) {
        hits += found->handle;
      }
    }
    consumed = hits;
  };
  for (std::size_t i = 0u; i < warmup + 1u; ++i)
    runOnce();
  allocations = 0u;
  countAllocations = true;
  runOnce();
  countAllocations = false;
  const std::size_t warmAllocs = allocations;
  require(warmAllocs == 0u, "post-warmup pso_memo allocation");

  std::vector<double> samples(iters);
  for (std::size_t round = 0u; round < rounds; ++round) {
    for (std::size_t i = 0u; i < iters; ++i) {
      const auto start = mach_absolute_time();
      for (std::size_t b = 0u; b < batch; ++b)
        runOnce();
      const auto end = mach_absolute_time();
      samples[i] = double(end - start) * timebase.numer / timebase.denom;
      require(samples[i] > 0, "nonpositive timer sample");
    }
    const double totalLookups = double(kLookupsPerIter) * double(batch);
    for (std::size_t i = 0u; i < iters; ++i) {
      const double ns = samples[i];
      out << "{\"scenario\":\"pso_memo_hit_miss\",\"lane\":\"direct-wire\","
             "\"qualification\":\"observer-off-native-cpu\",\"seed_id\":\"synthetic_pso_memo_"
             "1024\","
             "\"round\":"
          << round << ",\"sample\":" << i << ",\"iterations\":" << batch << ",\"elapsed_ns\":" << ns
          << ",\"lookup_count\":" << kLookupsPerIter
          << ",\"lookups_per_sec\":" << totalLookups * 1e9 / ns
          << ",\"ns_per_lookup\":" << ns / totalLookups << ",\"post_warmup_allocs\":" << warmAllocs
          << "}\n";
    }
  }
  require(bool(out), "output failed");
  return 0;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    std::string manifest = DXMT9_BENCH_SOURCE_ROOT "/benchmarks/seeds/MANIFEST.toml";
    std::string selection, lane = "both", scenario = "direct_encode_chunk", output;
    std::string policy = "off", passLowering = "tbdr", compare = "none";
    bool laneExplicit = false, policyCapExplicit = false;
    std::size_t warmup = 100, iters = 100, rounds = 4, batch = 1, policyCap = 0;
    for (int i = 1; i < argc; ++i) {
      const std::string flag = argv[i];
      if (flag == "--help") {
        std::cout
            << "dxmt9-bench [--lane direct-wire|serial|both] [--scenario "
               "v2_validate|direct_state_apply|direct_encode_chunk|draw_1000|pso_memo_hit_miss]\n"
               "  [--manifest PATH] [--seed ID|PATH] [--batch N] [--warmup N] [--iters N] "
               "[--rounds N]\n"
               "  [--policy off|per-pass|per-n] [--policy-cap N] [--pass-lowering "
               "tbdr|conservative]\n"
               "  [--compare none|lowering|commit-policy] [--output JSONL]\n"
               "serial is diagnostic SerialReferenceOracle, NOT SerialFinalSlotThread. "
               "both/--compare runs ABBA rounds.\n";
        return 0;
      }
      require(i + 1 < argc, "missing option value");
      const std::string value = argv[++i];
      if (flag == "--lane" || flag == "--provider") {
        lane = value;
        laneExplicit = true;
      } else if (flag == "--scenario")
        scenario = value;
      else if (flag == "--manifest")
        manifest = value;
      else if (flag == "--seed")
        selection = value;
      else if (flag == "--output")
        output = value;
      else if (flag == "--warmup")
        warmup = number(value, true);
      else if (flag == "--iters")
        iters = number(value, false);
      else if (flag == "--rounds")
        rounds = number(value, false);
      else if (flag == "--batch")
        batch = number(value, false, 100000);
      else if (flag == "--policy")
        policy = value;
      else if (flag == "--policy-cap") {
        policyCap = number(value, true);
        policyCapExplicit = true;
      } else if (flag == "--pass-lowering")
        passLowering = value;
      else if (flag == "--compare")
        compare = value;
      else
        throw std::runtime_error("unknown option: " + flag);
    }
    require(lane == "serial" || lane == "direct-wire" || lane == "both", "invalid lane");
    require(scenario == "v2_validate" || scenario == "direct_state_apply" ||
                scenario == "direct_encode_chunk" || scenario == "draw_1000" ||
                scenario == "pso_memo_hit_miss",
            "invalid scenario");
    require(compare == "none" || compare == "lowering" || compare == "commit-policy",
            "invalid compare mode");
    const auto basePolicy = parsePolicy(policy);
    const auto baseLowering = parsePassLowering(passLowering);
    if (!policyCapExplicit) policyCap = (policy == "per-n" || policy == "per-pass") ? 256u : 0u;
    if (scenario == "pso_memo_hit_miss" && !laneExplicit) {
      lane = "direct-wire";
    }
    if (compare != "none") {
      require(!laneExplicit || lane == "direct-wire",
              "--compare cannot be combined with --lane serial or --lane both");
      require(scenario == "direct_encode_chunk",
              "--compare requires --scenario direct_encode_chunk");
      require(rounds % 4 == 0, "--compare requires a multiple of four rounds (ABBA)");
    } else {
      require(lane != "both" || rounds % 4 == 0, "both requires a multiple of four rounds (ABBA)");
    }

    std::vector<LaneConfig> laneConfigs;
    if (compare == "lowering") {
      DirectEncodeChunkOptions baseOpts{basePolicy, static_cast<std::uint32_t>(policyCap), false,
                                        false,      PassLoweringMode::Conservative,        {}};
      laneConfigs.push_back({"conservative", policy, "conservative", baseOpts, false});
      baseOpts.passLoweringMode = PassLoweringMode::Tbdr;
      laneConfigs.push_back({"tbdr", policy, "tbdr", baseOpts, false});
    } else if (compare == "commit-policy") {
      const auto perPassCap = policyCapExplicit ? static_cast<std::uint32_t>(policyCap) : 256u;
      DirectEncodeChunkOptions offOpts{
          MidChunkCommitPolicy::Off, 0u, false, false, baseLowering, {}};
      DirectEncodeChunkOptions perPassOpts{
          MidChunkCommitPolicy::PerRenderPass, perPassCap, false, false, baseLowering, {}};
      laneConfigs.push_back({"policy-off", "off", passLowering, offOpts, false});
      laneConfigs.push_back({"policy-per-pass", "per-pass", passLowering, perPassOpts, false});
    } else {
      DirectEncodeChunkOptions directOpts{
          basePolicy, static_cast<std::uint32_t>(policyCap), false, false, baseLowering, {}};
      if (lane == "both") {
        laneConfigs.push_back({"serial", policy, passLowering, directOpts, true});
        laneConfigs.push_back({"direct-wire", policy, passLowering, directOpts, false});
      } else {
        laneConfigs.push_back({lane, policy, passLowering, directOpts, lane == "serial"});
      }
    }

    mach_timebase_info_data_t timebase{};
    require(mach_timebase_info(&timebase) == KERN_SUCCESS && timebase.denom, "no mach timer");
    std::ofstream file;
    if (!output.empty()) {
      file.open(output);
      require(bool(file), "cannot open output");
    }
    std::ostream& out = output.empty() ? std::cout : file;
    out << std::setprecision(12);
    if (scenario == "pso_memo_hit_miss") {
      return runPsoMemoBenchmark(out, timebase, warmup, iters, rounds, batch);
    }
    std::vector<bench::Seed> seeds = (scenario == "draw_1000")
                                         ? std::vector<bench::Seed>{makeSyntheticDraw1000Seed()}
                                         : bench::loadSeeds(manifest, selection);
    const std::string execScenario = (scenario == "draw_1000") ? "direct_encode_chunk" : scenario;
    for (auto& seed : seeds) {
      require(seed.bytes.size() >= sizeof(D9CCommandChunkWireHeader), "short seed");
      Runner runner(std::move(seed), laneConfigs);
      for (std::size_t li = 0; li < runner.laneCount; ++li) {
        for (std::size_t i = 0; i < warmup + 1; ++i)
          runner.execute(execScenario, li);
        allocations = 0;
        countAllocations = true;
        runner.execute(execScenario, li);
        countAllocations = false;
        runner.warmAllocs[li] = allocations;
        require(runner.lanes[li].isSerial || allocations == 0, "post-warmup direct allocation");
      }
      std::vector<double> samples(iters);
      for (std::size_t round = 0; round < rounds; ++round) {
        const std::size_t li =
            (runner.laneCount == 1) ? 0u : ((round % 4 == 0 || round % 4 == 3) ? 0u : 1u);
        const auto& activeLane = runner.lanes[li];
        const auto& laneCounters = (runner.laneCount == 2 && activeLane.isSerial)
                                       ? runner.counters[1]
                                       : runner.counters[li];
        const char* qualification =
            (compare != "none") ? "observer-off-native-cpu-policy-abba"
                                : ((activeLane.isSerial && execScenario == "direct_encode_chunk")
                                       ? "diagnostic-unqualified-oracle"
                                       : "observer-off-native-cpu");
        for (std::size_t i = 0; i < iters; ++i) {
          const auto start = mach_absolute_time();
          for (std::size_t b = 0; b < batch; ++b)
            runner.execute(execScenario, li);
          const auto end = mach_absolute_time();
          samples[i] = double(end - start) * timebase.numer / timebase.denom;
          require(samples[i] > 0, "nonpositive timer sample");
        }
        const double totalRecords = double(runner.seed.record_count) * double(batch);
        const double totalDraws = double(runner.seed.draw_count) * double(batch);
        for (std::size_t i = 0; i < iters; ++i) {
          const double ns = samples[i];
          const auto& s = runner.seed;
          out << "{\"scenario\":" << quote(scenario) << ",\"lane\":" << quote(activeLane.name)
              << ",\"qualification\":" << quote(qualification)
              << ",\"policy\":" << quote(activeLane.policyName)
              << ",\"pass_lowering\":" << quote(activeLane.passLoweringName)
              << ",\"seed_id\":" << quote(s.seed_id) << ",\"seed_sha256\":" << quote(s.sha256)
              << ",\"campaign_id\":" << quote(s.campaign_id) << ",\"source\":" << quote(s.source)
              << ",\"workload_class\":" << quote(s.workload_class)
              << ",\"seed\":" << quote(s.path.string()) << ",\"round\":" << round
              << ",\"sample\":" << i << ",\"iterations\":" << batch << ",\"elapsed_ns\":" << ns
              << ",\"record_count\":" << s.record_count << ",\"draw_count\":" << s.draw_count
              << ",\"draws_per_sec\":" << totalDraws * 1e9 / ns
              << ",\"ns_per_record\":" << ns / totalRecords
              << ",\"ns_per_draw\":" << ns / totalDraws
              << ",\"post_warmup_allocs\":" << runner.warmAllocs[li]
              << ",\"opened_passes\":" << laneCounters.openedPasses
              << ",\"fused_clears\":" << laneCounters.pendingClearsFused
              << ",\"raw_hazard_splits\":" << laneCounters.rawHazardSplits
              << ",\"committed_sub_cbs\":" << laneCounters.committedSubCbs
              << ",\"discarded_color_stores\":" << laneCounters.discardedColorStores
              << ",\"discarded_depth_stores\":" << laneCounters.discardedDepthStores
              << ",\"discarded_stencil_stores\":" << laneCounters.discardedStencilStores
              << ",\"counter_scope\":\"separate-direct-fake-precheck\"}\n";
        }
      }
    }
    require(bool(out), "output failed");
    return 0;
  } catch (const std::exception& e) {
    countAllocations = false;
    std::cerr << "dxmt9-bench: " << e.what() << '\n';
    return 1;
  }
}
