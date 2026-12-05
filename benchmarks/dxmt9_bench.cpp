#include "seed_loader.hpp"
#include "device_c_chunk_validate.hpp"

#include <mach/mach_time.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <sstream>
#include <stdexcept>

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(coverage_sanitizer)
#error "Benchmark timing must not be instrumented"
#endif
#endif

namespace {
using namespace dxmt9::d3d9;
using dxmt9::bench::Seed;
constexpr std::size_t drawsPerFrame = 1000;
volatile std::uint64_t consumed = 0;

std::string quote(const std::string& text) {
  std::ostringstream out;
  out << '"';
  for (unsigned char c : text) {
    if (c == '"' || c == '\\') out << '\\' << c;
    else if (c < 32) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << unsigned(c);
    else out << c;
  }
  return out.str() + '"';
}

struct Workload {
  std::string name;
  Seed seed;
  std::vector<std::byte> bytes;
  std::vector<std::byte> staging;
  CommandChunkEnvelope envelope;
  CommandChunkValidationScratch scratch;
  std::uint64_t draws = 0;
  std::uint64_t logicalOps = 0;

  void prepare() {
    if (bytes.size() < sizeof(D9CCommandChunkWireHeader)) throw std::runtime_error("short seed header");
    D9CCommandChunkWireHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    envelope.recordCount = header.recordCount;
    envelope.handleCount = header.handleCount;
    ImportedChunkView view;
    if (!validateCommandChunk(bytes, envelope, &view, scratch).valid())
      throw std::runtime_error("workload is not a canonical valid V2 chunk: " + name);
    staging.resize(bytes.size());
    for (std::size_t i = 0; i < view.records.size(); ++i) {
      const auto record = view.record(i);
      ++logicalOps;
      if (recordRule(record.header.type)->ruleFlags & RecordRuleDraw) ++draws;
      for (std::size_t j = 0; j < record.sections.size(); ++j)
        if (record.section(j).descriptor.kind == D9C_COMMAND_CHUNK_SECTION_RENDER_STATE)
          logicalOps += record.section(j).descriptor.count;
    }
    if (!draws) throw std::runtime_error("draw-normalized workload requires at least one draw");
  }

  // CPU-only extension seam: later live-provider executors receive these same
  // immutable bytes. No provider selection may silently alias this executor.
  std::uint64_t execute() {
    std::memcpy(staging.data(), bytes.data(), bytes.size());
    ImportedChunkView view;
    if (!validateCommandChunk(staging, envelope, &view, scratch).valid())
      throw std::runtime_error("validation failed during execution");
    std::uint64_t state = 0;
    for (std::size_t i = 0; i < view.records.size(); ++i) {
      const auto record = view.record(i);
      state += record.drawHeader.primitiveCount;
      for (std::size_t j = 0; j < record.sections.size(); ++j) {
        const auto section = record.section(j);
        if (section.descriptor.kind == D9C_COMMAND_CHUNK_SECTION_RENDER_STATE) {
          for (std::size_t k = 0; k < section.descriptor.count; ++k) {
            D9CCommandChunkWireRenderState rs{};
            std::memcpy(&rs, section.payload.data() + k * sizeof(rs), sizeof(rs));
            state = state * 33 + rs.state + rs.value;
          }
        }
      }
    }
    return state;
  }
};

Workload synthetic(bool changing) {
  Workload w;
  w.name = changing ? "draw_throughput_state_change" : "draw_throughput_identical";
  const std::uint32_t payloadSize = sizeof(D9CCommandChunkWireDrawHeader) +
      (changing ? sizeof(D9CCommandChunkWireSectionDesc) + sizeof(D9CCommandChunkWireRenderState) : 0);
  D9CCommandChunkWireHeader header{};
  header.version = D9C_COMMAND_CHUNK_WIRE_VERSION;
  header.headerSize = sizeof(header);
  header.recordHeaderSize = sizeof(D9CCommandChunkWireRecordHeader);
  header.handleEntrySize = sizeof(D9CCommandChunkWireHandleEntry);
  header.recordTableOffset = sizeof(header);
  header.recordCount = drawsPerFrame;
  header.handleTableOffset = sizeof(header) + drawsPerFrame * sizeof(D9CCommandChunkWireRecordHeader);
  header.payloadArenaOffset = header.handleTableOffset;
  header.payloadArenaSize = drawsPerFrame * payloadSize;
  w.bytes.resize(header.payloadArenaOffset + header.payloadArenaSize);
  std::memcpy(w.bytes.data(), &header, sizeof(header));
  for (std::uint32_t i = 0; i < drawsPerFrame; ++i) {
    D9CCommandChunkWireRecordHeader record{};
    record.type = D9C_COMMAND_RECORD_DRAW_PRIMITIVE;
    record.payloadOffset = i * payloadSize;
    record.payloadSize = payloadSize;
    std::memcpy(w.bytes.data() + header.recordTableOffset + i * sizeof(record), &record, sizeof(record));
    auto* payload = w.bytes.data() + header.payloadArenaOffset + record.payloadOffset;
    D9CCommandChunkWireDrawHeader draw{};
    draw.primitiveType = 4;
    draw.primitiveCount = 1;
    draw.sectionCount = changing ? 1 : 0;
    draw.sectionTableOffset = sizeof(draw);
    draw.sectionPayloadOffset = sizeof(draw) + draw.sectionCount * sizeof(D9CCommandChunkWireSectionDesc);
    std::memcpy(payload, &draw, sizeof(draw));
    if (changing) {
      D9CCommandChunkWireSectionDesc section{};
      section.kind = D9C_COMMAND_CHUNK_SECTION_RENDER_STATE;
      section.elementSize = sizeof(D9CCommandChunkWireRenderState);
      section.count = 1;
      section.payloadOffset = draw.sectionPayloadOffset;
      section.byteSize = section.elementSize;
      std::memcpy(payload + sizeof(draw), &section, sizeof(section));
      D9CCommandChunkWireRenderState rs{7, i % 2};
      std::memcpy(payload + section.payloadOffset, &rs, sizeof(rs));
    }
  }
  w.prepare();
  return w;
}

std::string counters(const Workload& w) {
  // One native chunk admission, not an observed Wine bridge transition.
  std::ostringstream out;
  out << "{\"d3d9_ops\":" << w.logicalOps
      << ",\"chunk_commits\":1,\"resource_ops\":0,\"surface_ops\":0,\"frame_waits\":0,"
         "\"compat_fallback_ops\":0,\"total_bridge_ops\":1}";
  return out.str();
}

std::string measure(Workload& w, std::size_t warmup, std::size_t iters,
                    const mach_timebase_info_data_t& timebase) {
  std::vector<double> samples(iters);
  for (std::size_t i = 0; i < warmup; ++i) consumed = w.execute();
  // Dedicated architectural pass; construct diagnostics only outside timing.
  consumed = w.execute();
  const auto counts = counters(w);
  for (std::size_t i = 0; i < iters; ++i) {
    const auto start = mach_absolute_time();
    const auto value = w.execute();
    const auto end = mach_absolute_time();
    consumed = value;
    samples[i] = static_cast<double>(end - start) * timebase.numer / timebase.denom;
    if (samples[i] <= 0) throw std::runtime_error("nonpositive timer sample");
  }
  const double mean = std::accumulate(samples.begin(), samples.end(), 0.0) / iters;
  std::sort(samples.begin(), samples.end());
  auto percentile = [&](double p) { return samples[static_cast<std::size_t>(std::ceil(p * iters)) - 1] / 1e6; };
  std::ostringstream out;
  out << std::setprecision(12) << "{\"value\":" << w.draws * 1e9 / mean
      << ",\"unit\":\"draws/sec\",\"p50_ms\":" << percentile(.50)
      << ",\"p95_ms\":" << percentile(.95) << ",\"p99_ms\":" << percentile(.99)
      << ",\"min_ms\":" << samples.front() / 1e6 << ",\"max_ms\":" << samples.back() / 1e6
      << ",\"mean_ms\":" << mean / 1e6 << ",\"ns_per_draw\":" << mean / w.draws
      << ",\"draws_per_iteration\":" << w.draws << ",\"iterations\":" << iters
      << ",\"provider_lane\":\"serial\",\"execution_scope\":\"native-v2-validation-decode-no-metal\","
         "\"counter_scope\":\"native-admission-budget-not-live-bridge\",\"counters\":" << counts;
  if (!w.seed.path.empty())
    out << ",\"seed\":" << quote(w.seed.path.string()) << ",\"seed_sha256\":" << quote(w.seed.sha256)
        << ",\"campaign_id\":" << quote(w.seed.campaign_id)
        << ",\"workload_class\":" << quote(w.seed.workload_class);
  return out.str() + '}';
}

std::size_t number(const std::string& value, bool zeroAllowed) {
  if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
    throw std::runtime_error("iteration count must be an unsigned integer");
  const auto n = std::stoull(value);
  if ((!zeroAllowed && n == 0) || n > 1000000) throw std::runtime_error("iteration count out of range (max 1000000)");
  return n;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    std::size_t warmup = 100, iters = 500;
    std::string output, selection, provider = "serial";
    std::string manifest = DXMT9_BENCH_SOURCE_ROOT "/tests/ephyra/MANIFEST.toml";
    for (int i = 1; i < argc; ++i) {
      const std::string flag = argv[i];
      if (i + 1 == argc) throw std::runtime_error("missing flag value: " + flag);
      const std::string value = argv[++i];
      if (flag == "--output") output = value;
      else if (flag == "--warmup") warmup = number(value, true);
      else if (flag == "--iters") iters = number(value, false);
      else if (flag == "--manifest") manifest = value;
      else if (flag == "--seed") selection = value;
      else if (flag == "--provider") provider = value;
      else throw std::runtime_error("unknown option: " + flag);
    }
    if (provider != "serial" && provider != "direct-wire" && provider != "both")
      throw std::runtime_error("provider must be serial, direct-wire or both");
    if (provider != "serial")
      throw std::runtime_error("direct-wire live provider timing is not implemented; refusing mislabeled differential evidence");
    auto seeds = dxmt9::bench::loadSeeds(manifest, selection);
    std::vector<Workload> workloads;
    workloads.push_back(synthetic(false));
    workloads.push_back(synthetic(true));
    for (auto& seed : seeds) {
      Workload w;
      w.name = "frozen_seed_" + seed.path.stem().string();
      for (const auto& prior : workloads)
        if (w.name == prior.name) throw std::runtime_error("duplicate workload name");
      w.bytes = seed.bytes;
      w.seed = std::move(seed);
      w.prepare();
      workloads.push_back(std::move(w));
    }
    mach_timebase_info_data_t timebase{};
    if (mach_timebase_info(&timebase) != KERN_SUCCESS || !timebase.denom)
      throw std::runtime_error("mach timebase unavailable");
    struct utsname machine{};
    if (uname(&machine)) throw std::runtime_error("machine identity unavailable");
    char model[256]{};
    std::size_t size = sizeof(model);
    if (sysctlbyname("machdep.cpu.brand_string", model, &size, nullptr, 0))
      std::strcpy(model, "Mac CPU/GPU class unknown");
    const auto now = std::time(nullptr);
    char date[32]{};
    std::strftime(date, sizeof(date), "%Y-%m-%d", std::gmtime(&now));
    std::ostringstream json;
    json << "{\n  \"stack\": \"dxmt9\",\n  \"date\": " << quote(date)
         << ",\n  \"machine\": " << quote(std::string(model) + " (" + machine.machine + ")")
         << ",\n  \"provider_lane\": \"serial\",\n  \"results\": {\n";
    for (std::size_t i = 0; i < workloads.size(); ++i) {
      if (i) json << ",\n";
      json << "    " << quote(workloads[i].name) << ": " << measure(workloads[i], warmup, iters, timebase);
    }
    json << ",\n    \"bridge_ops_per_1000_draws\": {\"value\":1,\"unit\":\"ops\"}\n  },\n"
         << "  \"counter_scope\": \"native-admission-budget-not-live-bridge\",\n  \"counters\": "
         << counters(workloads.front()) << "\n}\n";
    if (output.empty()) std::cout << json.str();
    else {
      std::ofstream file(output);
      if (!file || !(file << json.str())) throw std::runtime_error("cannot write output: " + output);
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "dxmt9-bench: " << error.what() << '\n';
    return 1;
  }
}
