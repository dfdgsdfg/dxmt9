#include "seed_loader.hpp"
#include "provider/device_c_chunk_validate.hpp"
#include "direct_wire_reference.hpp"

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
                                 std::span<const std::byte>, std::span<const std::byte>) override {
    state.stateDirty = state.encoderDirty = DirectDirtyMask::None;
    state.dirtyStreamMask = 0;
    state.dirtyTextureMask = state.dirtySamplerMask = 0;
    for (auto& range : state.constDirtyRanges)
      range.clear();
    return true;
  }
  bool emitSurfaceOp(std::uint32_t, std::span<const std::byte>,
                     std::span<const DirectWireHandleRef>) override {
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

struct Runner {
  bench::Seed seed;
  DirectWireSlabPool pool{1};
  ValidatedWireChunk chunk;
  CommandChunkEnvelope envelope{};
  CommandChunkValidationScratch scratch;
  ImportedChunkView view;
  DirectMetalEncoder encoder;
  DirectEncodeState state;
  BenchNullBackendOps sink;
  SerialReferenceOracle serial;
  DirectEncodeChunkResult counters;
  std::array<std::size_t, 2> warmAllocs{};

  explicit Runner(bench::Seed input) : seed(std::move(input)) {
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
    encoder.state().bindToCurrentThread();
    state.bindToCurrentThread();
    // Differential semantics are checked once, entirely outside timing.
    FakeMetalBackendOps fake;
    serial.run(chunk);
    counters = encoder.encodeWireChunk(chunk, fake, {});
    require(counters.succeeded && fake.bindingsMatch &&
                fake.semantic.observations == serial.semantic.observations,
            "differential precheck failed");
    serial.semantic.observations.clear();
  }
  void execute(const std::string& scenario, const std::string& lane) {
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
          require(state.applySparseSections(p, std::span<const DirectWireHandleRef>(chunk.handles),
                                            false),
                  "sparse apply failed");
      }
      consumed = state.renderStates[7];
    } else if (lane == "serial") {
      serial.semantic.observations.clear();
      serial.run(chunk);
      consumed = serial.semantic.observations.back().contents;
    } else {
      const auto result = encoder.encodeWireChunk(chunk, sink, {});
      require(result.succeeded, "encode failed");
      consumed = result.encodedDraws;
    }
  }
};
std::size_t number(const std::string& text, bool allowZero) {
  require(!text.empty() && text.find_first_not_of("0123456789") == std::string::npos,
          "invalid count");
  const auto n = std::stoull(text);
  require(n <= 1000000 && (allowZero || n), "count out of range");
  return n;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    std::string manifest = DXMT9_BENCH_SOURCE_ROOT "/benchmarks/seeds/MANIFEST.toml";
    std::string selection, lane = "both", scenario = "direct_encode_chunk", output;
    std::size_t warmup = 100, iters = 100, rounds = 4;
    for (int i = 1; i < argc; ++i) {
      const std::string flag = argv[i];
      if (flag == "--help") {
        std::cout << "dxmt9-bench [--lane direct-wire|serial|both] [--scenario "
                     "v2_validate|direct_state_apply|direct_encode_chunk]\n"
                     "  [--manifest PATH] [--seed ID|PATH] [--warmup N] [--iters N] [--rounds N] "
                     "[--output JSONL]\n"
                     "serial is diagnostic SerialReferenceOracle, NOT SerialFinalSlotThread. both "
                     "runs ABBA rounds.\n";
        return 0;
      }
      require(i + 1 < argc, "missing option value");
      const std::string value = argv[++i];
      if (flag == "--lane" || flag == "--provider")
        lane = value;
      else if (flag == "--scenario")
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
      else
        throw std::runtime_error("unknown option: " + flag);
    }
    require(lane == "serial" || lane == "direct-wire" || lane == "both", "invalid lane");
    require(scenario == "v2_validate" || scenario == "direct_state_apply" ||
                scenario == "direct_encode_chunk",
            "invalid scenario");
    require(lane != "both" || rounds % 4 == 0, "both requires a multiple of four rounds (ABBA)");
    mach_timebase_info_data_t timebase{};
    require(mach_timebase_info(&timebase) == KERN_SUCCESS && timebase.denom, "no mach timer");
    std::ofstream file;
    if (!output.empty()) {
      file.open(output);
      require(bool(file), "cannot open output");
    }
    std::ostream& out = output.empty() ? std::cout : file;
    out << std::setprecision(12);
    for (auto& seed : bench::loadSeeds(manifest, selection)) {
      require(seed.bytes.size() >= sizeof(D9CCommandChunkWireHeader), "short seed");
      Runner runner(std::move(seed));
      std::vector<std::string> lanes = lane == "both"
                                           ? std::vector<std::string>{"serial", "direct-wire"}
                                           : std::vector<std::string>{lane};
      for (const auto& selected : lanes) {
        for (std::size_t i = 0; i < warmup + 1; ++i)
          runner.execute(scenario, selected);
        allocations = 0;
        countAllocations = true;
        runner.execute(scenario, selected);
        countAllocations = false;
        runner.warmAllocs[selected == "direct-wire" ? 1 : 0] = allocations;
        require(selected != "direct-wire" || allocations == 0, "post-warmup direct allocation");
      }
      std::vector<double> samples(iters);
      for (std::size_t round = 0; round < rounds; ++round) {
        const std::string selected =
            lane == "both" ? ((round % 4 == 0 || round % 4 == 3) ? "serial" : "direct-wire") : lane;
        for (std::size_t i = 0; i < iters; ++i) {
          const auto start = mach_absolute_time();
          runner.execute(scenario, selected);
          const auto end = mach_absolute_time();
          samples[i] = double(end - start) * timebase.numer / timebase.denom;
          require(samples[i] > 0, "nonpositive timer sample");
        }
        for (std::size_t i = 0; i < iters; ++i) {
          const double ns = samples[i];
          const auto& s = runner.seed;
          out << "{\"scenario\":" << quote(scenario) << ",\"lane\":" << quote(selected)
              << ",\"qualification\":"
              << quote(selected == "serial" && scenario == "direct_encode_chunk"
                           ? "diagnostic-unqualified-oracle"
                           : "observer-off-native-cpu")
              << ",\"seed_id\":" << quote(s.seed_id) << ",\"seed_sha256\":" << quote(s.sha256)
              << ",\"campaign_id\":" << quote(s.campaign_id) << ",\"source\":" << quote(s.source)
              << ",\"workload_class\":" << quote(s.workload_class)
              << ",\"seed\":" << quote(s.path.string()) << ",\"round\":" << round
              << ",\"sample\":" << i << ",\"iterations\":1,\"elapsed_ns\":" << ns
              << ",\"record_count\":" << s.record_count << ",\"draw_count\":" << s.draw_count
              << ",\"draws_per_sec\":" << s.draw_count * 1e9 / ns
              << ",\"ns_per_record\":" << ns / s.record_count
              << ",\"ns_per_draw\":" << ns / s.draw_count
              << ",\"post_warmup_allocs\":" << runner.warmAllocs[selected == "direct-wire" ? 1 : 0]
              << ",\"opened_passes\":" << runner.counters.openedPasses
              << ",\"fused_clears\":" << runner.counters.pendingClearsFused
              << ",\"raw_hazard_splits\":" << runner.counters.rawHazardSplits
              << ",\"committed_sub_cbs\":" << runner.counters.committedSubCbs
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
