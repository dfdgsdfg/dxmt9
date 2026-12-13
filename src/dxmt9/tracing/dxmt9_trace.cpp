#include "dxmt9_trace.hpp"
#include "observation_diagnostic_sink.hpp"
#include "observation_reservation.hpp"

#include "config.hpp"
#include "metrics.hpp"
#include "artifact.hpp"
#include "perfetto_export.hpp"
#include "relations.hpp"
#include "session_state.hpp"
#include "batch_transport.hpp"
#include "diagnostic_record.hpp"
#include "dxmt9_trace_bindings.hpp"
#include "dxmt9_trace_gpu.hpp"
#include "config/config.hpp"

#include <CommonCrypto/CommonDigest.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <memory>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <sstream>
#include <tuple>
#include <utility>
#include <vector>

#ifndef DXMT9_HAS_PERFETTO
#define DXMT9_HAS_PERFETTO 0
#endif

namespace dxmt9::tracing {

std::atomic<bool> traceEnabled{false};
std::atomic<bool> traceDetailEnabled{false};
std::atomic<uint64_t> traceOwnerRegistrationGeneration{0};

namespace {

constexpr uint32_t kMaxThreads = 256;
[[maybe_unused]] constexpr uint32_t kMaxEvents = 1'000'000;
[[maybe_unused]] constexpr uint32_t kMaxBytes = 128 * 1024 * 1024;
constexpr uint32_t kReportScratchEvents = 8192;
constexpr uint32_t kDeadlineMs = 30'000;
constexpr char kSdkRevision[] = "33a4fd07897a9a648664926ea27769278a19ff13";
constexpr char kSdkDigest[] =
    "01f81730839c1d833c4988fc2830ca9c9b0231b0476a4f9f87b5d63f80d77e69:"
    "33a93a2a1f02f3442b8384214d5bb466177fbbe75ba6324f09656b140d4efd19";

void report_start_rejection(const char* reason, const char* detail = nullptr) noexcept {
  std::fprintf(stderr, "dxmt9 tracing: session start rejected: %s%s%s\n",
               reason ? reason : "unknown reason", detail ? ": " : "", detail ? detail : "");
}

struct ThreadBuffer {
  TraceEvent* events = nullptr;
  uint32_t capacity = 0;
  uint32_t count = 0;
  uint64_t dropped = 0;
  uint64_t native_tid = 0;
  uint64_t incarnation = 0;
  uint64_t track_id = 0;
};

struct ThreadCache {
  const void* owner = nullptr;
  uint64_t generation = 0;
  uint32_t index = UINT32_MAX;
};
thread_local ThreadCache tls_cache;

struct ScopeEntry {
  std::atomic<uint8_t> state{0};  // free, initializing/ending, active
  std::atomic<uint64_t> token{0};
  uint64_t generation = 0;
  uint64_t track_id = 0;
  uint64_t work_id = 0;
  uint64_t owner_id = 0;
  uint64_t related_owner_id = 0;
  uint16_t end_event = 0;
  uint8_t category = 0;
};
constexpr uint32_t kMaxScopes = 65'536;
std::array<ScopeEntry, kMaxScopes> scope_entries{};
std::atomic<uint32_t> scope_cursor{0};

struct GpuLeaseEntry {
  std::atomic<uint8_t> state{0};
  std::atomic<uint64_t> generation{0};
  std::atomic<uint64_t> queue{0};
  std::atomic<uint64_t> work{0};
  std::atomic<uint64_t> commandBuffer{0};
};

struct Session {
  std::atomic<TraceState> state{TraceState::Idle};
  std::atomic<uint64_t> generation{0};
  // Closed bit, generation and active writer count share one atomic word so a
  // delayed emitter cannot increment after close and write into reused data.
  std::atomic<uint64_t> admission_gate{makeAdmissionGate(0, 0, true)};
  std::atomic<uint32_t> next_thread{0};
  std::atomic<uint64_t> source_order{0};
  std::atomic<uint64_t> total_dropped{0};
  // Session-local evidence that distinguishes observed GPU work from a
  // timestamp pair that was mapped and appended successfully.
  std::atomic<uint64_t> gpu_valid_samples{0};
  std::atomic<uint64_t> gpu_calibrated_samples{0};
  std::atomic<uint64_t> gpu_pending_callbacks{0};
  std::atomic<uint64_t> gpu_lost_capacity{0};
  std::atomic<uint64_t> gpu_invalid{0};
  std::atomic<uint64_t> gpu_stale{0};
  std::atomic<uint64_t> gpu_stage_samples{0};
  std::atomic<uint64_t> gpu_stage_resolved{0};
  std::atomic<uint64_t> gpu_stage_lost_capacity{0};
  std::atomic<uint64_t> gpu_stage_invalid{0};
  std::atomic<uint64_t> gpu_stage_stale{0};
  std::array<GpuLeaseEntry, trace::gpu::kMaxSamples> gpu_leases{};
  std::atomic<bool> gpu_active{false};
  std::atomic<uint64_t> gpu_device_generation{0};
  std::atomic<bool> storage_sealed{false};
  std::atomic<bool> finalizer_claimed{false};
  std::array<ThreadBuffer, kMaxThreads> threads{};
  std::unique_ptr<TraceEvent[]> storage;
  TraceEvent* diagnostic_events = nullptr;
  std::atomic<uint32_t> diagnostic_count{0};
  uint32_t diagnostic_capacity = 0;
  uint32_t max_events = 0;
  uint32_t max_bytes = 0;
  uint32_t max_threads = 0;
  bool gpu_requested = false;
  bool gpu_required = false;
  uint32_t gpu_capacity = 0;
  uint32_t category_mask = 0;
  bool gpu_calibration = false;
  std::atomic<trace::gpu::Level> gpu_level{trace::gpu::Level::CommandBuffer};
  bool gpu_initialized = false;
  bool gpu_attach_attempted = false;
  uint32_t delay_ms = 0;
  uint32_t duration_ms = 5000;
  std::atomic<uint32_t> deadline_ms{kDeadlineMs};
  uint32_t max_clock_error_ns = 1000;
  uint64_t started_ns = 0;
  uint64_t stopped_ns = 0;
  bool capture_started = false;
  uint32_t process_id = 0;
  std::string run_id, attempt_id, profile_id, question, config_sha256;
  std::string receipt_path, raw_path, pftrace_path, categories_json;
  std::string required_categories_json;
  std::vector<std::string> categories;
  std::vector<std::string> required_categories;
  std::vector<std::string> optional_collectors;
  std::mutex control;
  std::condition_variable condition;
  std::thread controller;
  std::atomic<bool> controller_done{true}, stop_requested{false};
  // 0 pending, 1 completion claimed, 2 caller deadline expired. Only the
  // controller writes receipts; a timed-out caller never reads live buffers.
  std::atomic<uint64_t> outcome{0};
  std::atomic<uint32_t> stop_waiters{0};
  std::atomic<uint64_t> completion_ns{0};
  uint64_t decision_deadline_ns = 0;
  bool asynchronous = false;

  uint32_t transport_events = 0, requested_transport_events = 0;
  uint32_t batch_events = 0;
  uint32_t service_interval_ms = 0;
  BatchTransport<TraceEvent> transport;
  std::thread drain_worker;
  std::atomic<bool> drain_ready{false}, drain_done{true};
  std::atomic<bool> drain_close{false}, drain_failed{false};
  std::atomic<uint64_t> spool_events{0};
  std::string spool_path;
  int spool_fd = -1;
};

std::atomic<uint64_t> nextGpuObservationId{1};

Session& session() {
  // Intentionally retained for process lifetime so late writers cannot touch
  // destroyed diagnostic state during loader/process teardown.
  static Session* instance = new Session();
  return *instance;
}

uint64_t gpu_loss_total(const Session& s) noexcept {
  return s.gpu_lost_capacity.load(std::memory_order_relaxed) +
         s.gpu_invalid.load(std::memory_order_relaxed) +
         s.gpu_stale.load(std::memory_order_relaxed) +
         s.gpu_stage_lost_capacity.load(std::memory_order_relaxed) +
         s.gpu_stage_invalid.load(std::memory_order_relaxed) +
         s.gpu_stage_stale.load(std::memory_order_relaxed);
}

uint64_t native_tid() noexcept {
  uint64_t value = 0;
  (void)pthread_threadid_np(nullptr, &value);
  return value;
}

std::string escape_json(const std::string& value) {
  std::string out;
  out.reserve(value.size() + 8);
  for (unsigned char c : value) {
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(static_cast<char>(c));
    } else if (c < 0x20) {
      static constexpr char hex[] = "0123456789abcdef";
      out += "\\u00";
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 15]);
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

[[maybe_unused]] std::string json_array(const std::vector<std::string>& values) {
  std::string result = "[";
  for (size_t i = 0; i < values.size(); ++i) {
    if (i) result.push_back(',');
    result.push_back('"');
    result += escape_json(values[i]);
    result.push_back('"');
  }
  result.push_back(']');
  return result;
}

std::string sha256_file(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  CC_SHA256_CTX context;
  CC_SHA256_Init(&context);
  std::array<char, 65536> bytes{};
  while (input) {
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    const auto count = input.gcount();
    if (count > 0) CC_SHA256_Update(&context, bytes.data(), static_cast<CC_LONG>(count));
  }
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256_Final(digest, &context);
  static constexpr char hex[] = "0123456789abcdef";
  std::string out;
  out.reserve(CC_SHA256_DIGEST_LENGTH * 2);
  for (unsigned char c : digest) {
    out.push_back(hex[c >> 4]);
    out.push_back(hex[c & 15]);
  }
  return out;
}

uint32_t thread_slot(Session& s) {
  const uint64_t gen = s.generation.load(std::memory_order_acquire);
  if (tls_cache.owner == &s && tls_cache.generation == gen && tls_cache.index < s.max_threads)
    return tls_cache.index;
  const uint32_t index = s.next_thread.fetch_add(1, std::memory_order_relaxed);
  if (index >= s.max_threads) {
    s.total_dropped.fetch_add(1, std::memory_order_relaxed);
    return UINT32_MAX;
  }
  ThreadBuffer& buffer = s.threads[index];
  buffer.native_tid = native_tid();
  buffer.incarnation = gen;
  buffer.track_id = (gen << 32) | (static_cast<uint64_t>(index) + 1);
  tls_cache = {&s, gen, index};
  return index;
}

const char* category_name(uint8_t category) {
  static constexpr const char* names[] = {"import", "replay",     "queue", "encode", "wait",
                                          "submit", "completion", "pe",    "gpu",    "detail"};
  return category < std::size(names) ? names[category] : "unknown";
}

const char* phase_name(uint8_t phase) {
  switch (static_cast<Phase>(phase)) {
    case Phase::Instant:
      return "instant";
    case Phase::Begin:
      return "begin";
    case Phase::End:
      return "end";
    case Phase::Counter:
      return "counter";
  }
  return "instant";
}

const char* event_name(uint16_t event) {
  switch (static_cast<EventId>(event)) {
    case EventId::ImportBegin:
      return "import_begin";
    case EventId::ImportEnd:
      return "import_end";
    case EventId::ReplayBegin:
      return "replay_begin";
    case EventId::ReplayEnd:
      return "replay_end";
    case EventId::QueuePublish:
      return "queue_publish";
    case EventId::EncodeBegin:
      return "encode_begin";
    case EventId::EncodeEnd:
      return "encode_end";
    case EventId::WaitBegin:
      return "wait_begin";
    case EventId::WaitEnd:
      return "wait_end";
    case EventId::Submit:
      return "submit";
    case EventId::SubmitBegin:
      return "submit_begin";
    case EventId::Completion:
      return "completion";
    case EventId::ReplayPublish:
      return "replay_publish";
    case EventId::SubmitMember:
      return "submit_member";
    case EventId::CompletionDequeue:
      return "completion_dequeue";
    case EventId::Retire:
      return "retire";
    case EventId::RawReady:
      return "raw_ready";
    case EventId::DetailDraw:
      return "draw";
    case EventId::GpuCommandBufferBegin:
      return "gpu_command_buffer_begin";
    case EventId::GpuCommandBufferEnd:
      return "gpu_command_buffer_end";
    case EventId::QueryPollBegin:
      return "query_poll_begin";
    case EventId::QueryPollEnd:
      return "query_poll_end";
    case EventId::GpuStageBegin:
      return "gpu_stage_begin";
    case EventId::GpuStageEnd:
      return "gpu_stage_end";
    case EventId::ReplayDispatchBegin:
      return "replay_dispatch_begin";
    case EventId::ReplayDispatchEnd:
      return "replay_dispatch_end";
    case EventId::PeChunkCommitBegin:
      return "pe_chunk_commit_begin";
    case EventId::PeChunkCommitEnd:
      return "pe_chunk_commit_end";
    case EventId::PeClockCalibration:
      return "pe_clock_calibration";
    case EventId::Metric:
      return "metric";
    case EventId::Diagnostic:
      return "diagnostic";
    case EventId::DiagnosticEndpoint:
      return "diagnostic.endpoint";
    case EventId::RingWaitBegin:
      return "ring_wait_begin";
    case EventId::RingWaitEnd:
      return "ring_wait_end";
    case EventId::UploadWaitBegin:
      return "upload_wait_begin";
    case EventId::UploadWaitEnd:
      return "upload_wait_end";
    case EventId::PresentWaitBegin:
      return "present_wait_begin";
    case EventId::PresentWaitEnd:
      return "present_wait_end";
    case EventId::WorkerWaitBegin:
      return "worker_wait_begin";
    case EventId::WorkerWaitEnd:
      return "worker_wait_end";
    case EventId::ResourceWaitBegin:
      return "resource_wait_begin";
    case EventId::ResourceWaitEnd:
      return "resource_wait_end";
    case EventId::DrainWaitBegin:
      return "drain_wait_begin";
    case EventId::DrainWaitEnd:
      return "drain_wait_end";
    case EventId::DrawableWaitBegin:
      return "drawable_wait_begin";
    case EventId::DrawableWaitEnd:
      return "drawable_wait_end";
    case EventId::PresentPreAcquireWaitBegin:
      return "present_pre_acquire_wait_begin";
    case EventId::PresentPreAcquireWaitEnd:
      return "present_pre_acquire_wait_end";
    case EventId::PresentTokenWaitBegin:
      return "present_token_wait_begin";
    case EventId::PresentTokenWaitEnd:
      return "present_token_wait_end";
    case EventId::OffscreenAcquireWaitBegin:
      return "offscreen_acquire_wait_begin";
    case EventId::OffscreenAcquireWaitEnd:
      return "offscreen_acquire_wait_end";
    default:
      return "unknown";
  }
}

bool assign_gpu_tracks(std::vector<TraceEvent>& events, uint64_t generation,
                       std::chrono::steady_clock::time_point deadline) {
  using GroupKey = std::tuple<uint64_t, uint64_t, uint8_t>;
  using ScopeKey = std::tuple<uint64_t, uint64_t, uint8_t, uint64_t, uint64_t>;
  struct Interval {
    GroupKey group{};
    uint64_t begin = 0;
    uint64_t end = 0;
    uint64_t scope = 0;
    uint64_t work = 0;
    size_t color = 0;
    std::vector<size_t> members;
  };
  std::map<ScopeKey, Interval> intervals;
  std::set<uint64_t> occupied;
  for (const TraceEvent& event : events) {
    if (event.category != static_cast<uint8_t>(Category::Gpu) && event.track_id)
      occupied.insert(event.track_id);
  }
  const auto group_key = [](const TraceEvent& event) {
    const uint8_t kind = event.event_id == static_cast<uint16_t>(EventId::GpuStageBegin) ||
                                 event.event_id == static_cast<uint16_t>(EventId::GpuStageEnd)
                             ? 1u
                             : 0u;
    const uint64_t queue = event.lane_id ? event.lane_id : event.related_owner_id;
    return GroupKey{event.device_generation, queue, kind};
  };
  for (size_t i = 0; i < events.size(); ++i) {
    if ((i & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    TraceEvent& event = events[i];
    if (event.category != static_cast<uint8_t>(Category::Gpu)) continue;
    const GroupKey group = group_key(event);
    const auto [device, queue, kind] = group;
    const ScopeKey key{device, queue, kind, event.scope_id, event.work_id};
    const bool is_begin = event.phase == static_cast<uint8_t>(Phase::Begin);
    auto [it, inserted] = intervals.try_emplace(key);
    Interval& interval = it->second;
    if (inserted) {
      interval.group = group;
      interval.scope = event.scope_id;
      interval.work = event.work_id;
      interval.begin = event.timestamp_ns;
      interval.end = event.timestamp_ns;
    }
    if (is_begin) {
      interval.begin = event.timestamp_ns;
    } else {
      interval.end = event.timestamp_ns;
    }
    interval.members.push_back(i);
  }

  std::map<GroupKey, std::vector<Interval*>> by_group;
  for (auto& [key, interval] : intervals) {
    (void)key;
    by_group[interval.group].push_back(&interval);
  }
  std::map<std::pair<GroupKey, size_t>, uint64_t> track_by_lane;
  uint64_t serial = 1;
  for (auto& [group, lane_intervals] : by_group) {
    std::sort(lane_intervals.begin(), lane_intervals.end(),
              [](const Interval* left, const Interval* right) {
                return std::tie(left->begin, left->end, left->scope, left->work) <
                       std::tie(right->begin, right->end, right->scope, right->work);
              });
    std::vector<uint64_t> color_ends;
    size_t colored = 0;
    for (Interval* interval : lane_intervals) {
      if (((colored++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
      size_t color = 0;
      while (color < color_ends.size() && color_ends[color] > interval->begin)
        ++color;
      if (color == color_ends.size())
        color_ends.push_back(interval->end);
      else
        color_ends[color] = interval->end;
      interval->color = color;
      auto [track, inserted] = track_by_lane.try_emplace(std::make_pair(group, color), 0);
      if (inserted) {
        uint64_t candidate = (uint64_t{0xd9f9} << 48) | ((generation & 0xffffu) << 32) | serial++;
        while (!candidate || occupied.contains(candidate))
          ++candidate;
        occupied.insert(candidate);
        track->second = candidate;
      }
      for (size_t member : interval->members)
        events[member].track_id = track->second;
    }
  }
  return std::chrono::steady_clock::now() < deadline;
}

bool write_raw(Session& s, std::chrono::steady_clock::time_point deadline) {
  struct GuestIdentity {
    uint64_t process_id;
    uint64_t thread_id;
    uint64_t process_created;
    uint64_t thread_created;
  };
  std::ostringstream out;
  out << std::setprecision(17);
  const uint32_t pid = s.process_id;
  const uint32_t count = std::min(s.next_thread.load(), s.max_threads);
  const uint64_t generation = s.generation.load();
  std::vector<GuestIdentity> guestIdentities;
  std::vector<std::pair<uint64_t, uint64_t>> guestProcesses;
  std::vector<std::pair<uint64_t, uint64_t>> peHostThreads;
  std::set<std::tuple<uint64_t, uint64_t, uint64_t, uint64_t>> seenGuests;
  std::set<std::pair<uint64_t, uint64_t>> seenGuestProcesses;
  std::set<std::pair<uint64_t, uint64_t>> seenPeHostThreads;
  // PE batches use the admitted writer's native track. Do not redeclare that
  // track with a second, incompatible incarnation in the raw registry.
  for (uint32_t i = 0; i < count; ++i)
    seenPeHostThreads.emplace(s.threads[i].track_id, s.threads[i].native_tid);
  std::vector<TraceEvent> rawEvents;
  size_t rawEventCount = s.diagnostic_count.load();
  size_t scan = 0;
  for (uint32_t i = 0; i < count; ++i)
    rawEventCount += s.threads[i].count;
  rawEvents.reserve(rawEventCount);
  for (uint32_t i = 0; i < count; ++i) {
    const ThreadBuffer& t = s.threads[i];
    rawEvents.insert(rawEvents.end(), t.events, t.events + t.count);
  }
  rawEvents.insert(rawEvents.end(), s.diagnostic_events,
                   s.diagnostic_events + s.diagnostic_count.load());
  for (const auto& e : rawEvents) {
    if (((scan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    if (e.category != static_cast<uint8_t>(Category::Pe) &&
        !(e.guest_process_id && e.clock_frequency && e.source_timestamp)) continue;
    const std::pair<uint64_t, uint64_t> hostThread{e.track_id, e.thread_id};
    if (seenPeHostThreads.insert(hostThread).second) peHostThreads.push_back(hostThread);
    if (!e.guest_process_id || !e.guest_thread_id || !e.process_create_time100ns ||
        !e.thread_create_time100ns)
      continue;
    const GuestIdentity identity{e.guest_process_id, e.guest_thread_id, e.process_create_time100ns,
                                 e.thread_create_time100ns};
    if (seenGuests
            .emplace(identity.process_id, identity.thread_id, identity.process_created,
                     identity.thread_created)
            .second)
      guestIdentities.push_back(identity);
    const std::pair<uint64_t, uint64_t> guestProcess{identity.process_id, identity.process_created};
    if (seenGuestProcesses.insert(guestProcess).second) guestProcesses.push_back(guestProcess);
  }
  if (!assign_gpu_tracks(rawEvents, generation, deadline)) return false;
  const detail::RelationBuildResult relationBuild = detail::build_relations(rawEvents);
  out << "{\"schema\":\"dxmt9.trace.raw.v1\",\"run_id\":\"" << escape_json(s.run_id)
      << "\",\"attempt_id\":\"" << escape_json(s.attempt_id) << "\",\"profile_id\":\""
      << escape_json(s.profile_id) << "\",\"question\":\"" << escape_json(s.question)
      << "\",\"collector\":\"engine-perfetto\","
      << "\"acquisition_contract\":\"dxmt9.observation.v1\","
      << "\"config_sha256\":\"" << s.config_sha256 << "\",\"processes\":[{\"process_id\":\"" << pid
      << "\",\"pid\":" << pid << ",\"incarnation\":\"" << generation
      << "\",\"identity_quality\":\"qualified\"}";
  for (const auto& [guestPid, created] : guestProcesses) {
    out << ",{\"process_id\":\"guest:" << guestPid << ':' << created << "\",\"pid\":\"" << guestPid
        << "\",\"incarnation\":\"" << created
        << "\",\"identity_quality\":\"qualified\",\"pid_namespace\":\"guest\",\"guest_process_id\":"
           "\""
        << guestPid << "\",\"creation_time100ns\":\"" << created << "\"}";
  }
  out << "],\"threads\":[";
  bool firstTrackDescriptor = true;
  const auto startTrackDescriptor = [&] {
    if (!firstTrackDescriptor) out << ',';
    firstTrackDescriptor = false;
  };
  for (uint32_t i = 0; i < count; ++i) {
    startTrackDescriptor();
    const ThreadBuffer& t = s.threads[i];
    out << "{\"thread_id\":\"" << t.track_id << "\",\"native_tid\":\"" << t.native_tid
        << "\",\"track_id\":\"" << t.track_id << "\",\"incarnation\":\"" << t.incarnation
        << "\",\"process_id\":\"" << pid
        << "\",\"identity_quality\":\"qualified\",\"track_kind\":\"thread\"}";
  }
  std::set<uint64_t> gpuTracks;
  std::map<uint64_t, const TraceEvent*> gpuTrackEvents;
  for (const TraceEvent& event : rawEvents)
    if (event.category == static_cast<uint8_t>(Category::Gpu) && event.track_id) {
      gpuTracks.insert(event.track_id);
      gpuTrackEvents.try_emplace(event.track_id, &event);
    }
  for (uint64_t track : gpuTracks) {
    startTrackDescriptor();
    const TraceEvent& event = *gpuTrackEvents.at(track);
    const bool stage = event.event_id == static_cast<uint16_t>(EventId::GpuStageBegin) ||
                       event.event_id == static_cast<uint16_t>(EventId::GpuStageEnd);
    out << "{\"thread_id\":\"" << track << "\",\"native_tid\":null"
        << ",\"track_id\":\"" << track << "\",\"incarnation\":\"" << generation
        << "\",\"process_id\":\"" << pid
        << "\",\"identity_quality\":\"qualified\",\"track_kind\":\"gpu\""
        << ",\"device_generation\":\"" << event.device_generation << "\",\"queue_id\":\""
        << event.lane_id << "\",\"gpu_lane_kind\":\"" << (stage ? "stage" : "command_buffer")
        << "\"}";
  }
  for (const auto& [track, nativeTid] : peHostThreads) {
    startTrackDescriptor();
    out << "{\"thread_id\":\"" << track << "\",\"native_tid\":\"" << nativeTid
        << "\",\"track_id\":\"" << track << "\",\"incarnation\":\"host-thread:" << nativeTid
        << "\",\"process_id\":\"" << pid
        << "\",\"identity_quality\":\"qualified\",\"track_kind\":\"thread\"}";
  }
  for (const GuestIdentity& identity : guestIdentities) {
    startTrackDescriptor();
    const std::string guestProcess = "guest:" + std::to_string(identity.process_id) + ':' +
                                     std::to_string(identity.process_created);
    const std::string guestThread = "guest:" + std::to_string(identity.process_id) + ':' +
                                    std::to_string(identity.process_created) + ':' +
                                    std::to_string(identity.thread_id) + ':' +
                                    std::to_string(identity.thread_created);
    out << "{\"thread_id\":\"" << guestThread << "\",\"native_tid\":null,\"track_id\":\""
        << guestThread << "\",\"incarnation\":\"" << identity.thread_created
        << "\",\"process_id\":\"" << guestProcess
        << "\",\"identity_quality\":\"qualified\",\"tid_namespace\":\"guest\",\"guest_tid\":\""
        << identity.thread_id << "\"}";
  }
  uint64_t nativeCount = 0;
  uint64_t peCount = 0;
  uint64_t gpuCount = 0;
  size_t countScan = 0;
  for (const auto& e : rawEvents) {
    if (((countScan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    switch (static_cast<Category>(e.category)) {
      case Category::Pe:
        ++peCount;
        break;
      case Category::Gpu:
        ++gpuCount;
        break;
      default:
        ++nativeCount;
        break;
    }
  }
  const mach_timebase_info_data_t timebase = [] {
    mach_timebase_info_data_t value{};
    mach_timebase_info(&value);
    return value;
  }();
  const uint64_t resolutionNs =
      timebase.denom ? std::max<uint64_t>(1, (timebase.numer + timebase.denom - 1) / timebase.denom)
                     : 1;
  out << "],\"clocks\":[{\"clock_id\":\"3\",\"unit\":\"ns\","
         "\"kind\":\"monotonic\",\"api\":\"mach_absolute_time\","
         "\"source\":\"mach_absolute_time\",\"domain\":\"native-monotonic\","
         "\"resolution_ns\":\""
      << resolutionNs << "\",\"uncertainty_ns\":\"" << resolutionNs
      << "\",\"alignment\":\"qualified\"}";
  std::set<uint32_t> seenClockIds{0, 3};
  size_t clockScan = 0;
  for (const TraceEvent& e : rawEvents) {
    if (((clockScan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    if (!seenClockIds.insert(e.clock_id).second) continue;
    out << ",{\"clock_id\":\"" << e.clock_id << "\",\"unit\":\"ticks\","
        << "\"kind\":\"external_counter\",\"api\":\"external\","
        << "\"source\":\"external\",\"domain\":\"external-counter\","
        << "\"resolution_ns\":\"unknown\",\"uncertainty_ns\":\"" << e.uncertainty_ns
        << "\",\"frequency\":\"" << e.clock_frequency << "\",\"alignment\":\"unqualified\"}";
  }
  out << "],\"clock_calibrations\":[";
  bool firstCalibration = true;
  std::set<std::pair<uint64_t, uint64_t>> seenGpuCalibrations;
  size_t calibrationScan = 0;
  for (const TraceEvent& e : rawEvents) {
    if (((calibrationScan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline)
      return false;
    const bool peCalibration = e.event_id == static_cast<uint16_t>(EventId::PeClockCalibration);
    const bool pePointCalibration = e.calibration_id != 0 && e.guest_process_id &&
                                    e.clock_frequency && e.source_timestamp && !peCalibration;
    const bool gpuCalibration = e.event_id == static_cast<uint16_t>(EventId::GpuStageBegin) ||
                                e.event_id == static_cast<uint16_t>(EventId::GpuCommandBufferBegin);
    if (gpuCalibration && !e.calibration_id && e.calibration_scale == 0.0 &&
        e.calibration_offset == 0.0)
      continue;
    if (!peCalibration && !pePointCalibration && !gpuCalibration) continue;
    if (gpuCalibration) {
      if (!seenGpuCalibrations.emplace(e.source_clock_id, e.calibration_id).second) continue;
    }
    if (!firstCalibration) out << ',';
    firstCalibration = false;
    out << "{\"kind\":\"" << ((peCalibration || pePointCalibration) ? "qpc" : "gpu")
        << "\",\"mapping_kind\":\""
        << (pePointCalibration ? "point_bracket"
            : peCalibration ? "bracket"
                            : (e.event_id == static_cast<uint16_t>(EventId::GpuCommandBufferBegin)
                                   ? "host_api_identity"
                                   : "two_anchor"))
        << "\",\"calibration_id\":\"" << e.calibration_id << "\",\"source_order\":\"" << e.work_id
        << "\",\"source_clock_id\":\"" << e.source_clock_id << "\",\"source_ticks\":\""
        << e.source_timestamp << "\",\"source_before\":\""
        << (peCalibration ? e.arg0 : e.calibration_source_first) << "\",\"source_after\":\""
        << (peCalibration ? e.arg1 : e.calibration_source_second) << "\",\"host_ns\":\""
        << e.timestamp_ns << "\",\"host_clock_id\":\"" << e.clock_id << "\",\"host_before_ns\":\""
        << (peCalibration ? e.timestamp_ns : e.calibration_host_first_ns)
        << "\",\"host_after_ns\":\""
        << (peCalibration ? e.timestamp_ns : e.calibration_host_second_ns) << "\",\"frequency\":\""
        << e.clock_frequency << "\",\"scale\":\"" << e.calibration_scale << "\",\"offset_ns\":\""
        << e.calibration_offset << "\",\"valid_begin\":\""
        << (peCalibration ? e.arg0 : e.calibration_valid_begin) << "\",\"valid_end\":\""
        << (peCalibration ? e.arg1 : e.calibration_valid_end) << "\",\"error_ns\":\""
        << e.uncertainty_ns << '"';
    if (pePointCalibration) out << ",\"resolution_ns\":\"" << e.calibration_resolution_ns << '"';
    out << '}';
  }
  out << "],\"qualification_policy\":{\"max_clock_error_ns\":\"" << s.max_clock_error_ns << "\"},"
      << "\"window\":{\"start_ns\":\"" << s.started_ns << "\",\"end_ns\":\"" << s.stopped_ns
      << "\",\"clock_id\":\"3\""
      << ",\"closed\":true},\"loss\":{\"total\":\"" << (s.total_dropped.load() + gpu_loss_total(s))
      << "\"},\"coverage\":{"
         "\"native_engine\":{\"observed\":\""
      << nativeCount << "\",\"population\":\"" << nativeCount << "\"},"
      << "\"pe\":{\"observed\":\"" << peCount << "\",\"population\":\"" << peCount << "\"},"
      << "\"gpu\":{\"observed\":\"" << gpuCount << "\",\"population\":\"" << gpuCount
      << "\"}},\"relations\":[";
  for (size_t i = 0; i < relationBuild.relations.size(); ++i) {
    const detail::TraceRelation& relation = relationBuild.relations[i];
    if (i) out << ',';
    out << "{\"relation_id\":\"" << relation.relation_id << "\",\"source_event\":\""
        << relation.source_record << "\",\"target_event\":\"" << relation.target_record << '"';
    if (relation.evidence_record)
      out << ",\"evidence_record\":\"" << relation.evidence_record << '"';
    out << ",\"type\":\"" << detail::relation_type_name(relation.type)
        << "\",\"evidence\":\"observed_binding\",\"flow\":true}";
  }
  const detail::RelationDiagnostics& diagnostics = relationBuild.diagnostics;
  out << "],\"relation_requirements\":[";
  bool firstRelationRequirement = true;
  const auto addRelationRequirement = [&](bool applicable, const char* name) {
    if (!applicable) return;
    if (!firstRelationRequirement) out << ',';
    firstRelationRequirement = false;
    out << '"' << name << '"';
  };
  const auto categorySelected = [&](Category category) {
    return (s.category_mask & (uint32_t{1} << static_cast<uint8_t>(category))) != 0;
  };
  addRelationRequirement(categorySelected(Category::Replay) && categorySelected(Category::Queue),
                         "replay_queue");
  addRelationRequirement(categorySelected(Category::Queue) && categorySelected(Category::Encode),
                         "queue_encode");
  addRelationRequirement(categorySelected(Category::Encode) && categorySelected(Category::Submit),
                         "encode_submit");
  addRelationRequirement(categorySelected(Category::Submit) &&
                             categorySelected(Category::Completion),
                         "submit_completion");
  addRelationRequirement(s.gpu_requested && s.gpu_initialized, "submit_gpu");
  out << "],\"relation_diagnostics\":{\"unmatched_replay_publish\":\""
      << diagnostics.unmatched_replay_publish << "\",\"ambiguous_replay_publish\":\""
      << diagnostics.ambiguous_replay_publish << "\",\"unmatched_queue_publish\":\""
      << diagnostics.unmatched_queue_publish << "\",\"ambiguous_queue_publish\":\""
      << diagnostics.ambiguous_queue_publish << "\",\"unmatched_encode_begin\":\""
      << diagnostics.unmatched_encode_begin << "\",\"unmatched_submit_begin\":\""
      << diagnostics.unmatched_submit_begin << "\",\"ambiguous_submit_begin\":\""
      << diagnostics.ambiguous_submit_begin << "\",\"unmatched_submit_member\":\""
      << diagnostics.unmatched_submit_member << "\",\"ambiguous_submit_member\":\""
      << diagnostics.ambiguous_submit_member << "\",\"unmatched_gpu_command_buffer\":\""
      << diagnostics.unmatched_gpu_command_buffer << "\",\"ambiguous_gpu_command_buffer\":\""
      << diagnostics.ambiguous_gpu_command_buffer << "\",\"unmatched_completion_dequeue\":\""
      << diagnostics.unmatched_completion_dequeue << "\",\"ambiguous_completion_dequeue\":\""
      << diagnostics.ambiguous_completion_dequeue << "\",\"duplicate_source_records\":\""
      << diagnostics.duplicate_source_records << "\"}}\n";
  size_t eventScan = 0;
  for (const TraceEvent& e : rawEvents) {
    if (((eventScan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    out << "{\"event_id\":\"" << e.source_record
        << "\",\"collector\":\"engine-perfetto\",\"track_kind\":\""
        << (e.category == static_cast<uint8_t>(Category::Gpu) ? "gpu" : "thread") << "\","
        << "\"source_record\":\"" << e.source_record << "\",\"source_order\":\"" << e.source_record
        << "\",\"generation\":\"" << generation << "\",\"process_id\":\""
        << (e.process_id ? e.process_id : pid) << "\",\"thread_id\":\""
        << (e.track_id ? e.track_id : e.thread_id) << "\",\"native_tid\":";
    if (e.category == static_cast<uint8_t>(Category::Gpu))
      out << "null";
    else
      out << '"' << e.thread_id << '"';
    out << ",\"clock_id\":\"" << e.clock_id << "\",\"timestamp_ns\":\"" << e.timestamp_ns
        << "\",\"event_type\":" << e.event_id << ",\"category\":\"" << category_name(e.category)
        << "\",\"name\":\""
        << escape_json(e.diagnostic_schema[0] ? e.diagnostic_schema : event_name(e.event_id))
        << "\",\"phase\":\"" << phase_name(e.phase) << "\",\"scope_id\":\"" << e.scope_id
        << "\",\"work_ids\":[";
    if (e.work_id) out << '"' << e.work_id << '"';
    out << "],\"track_id\":\"" << (e.track_id ? e.track_id : e.thread_id) << "\",\"timestamp\":\""
        << e.timestamp_ns << "\",\"kind\":\"" << phase_name(e.phase) << "\",\"attrs\":{\"name\":\""
        << escape_json(e.diagnostic_schema[0] ? e.diagnostic_schema : event_name(e.event_id))
        << "\",\"category\":\"" << category_name(e.category) << "\",\"native_tid\":";
    if (e.category == static_cast<uint8_t>(Category::Gpu))
      out << "null";
    else
      out << '"' << e.thread_id << '"';
    out << ",\"observation_store\":\"observations.sqlite\""
        << ",\"arg0\":\"" << e.arg0 << "\",\"arg1\":\"" << e.arg1 << "\"";
    if (e.observation_kind)
      out << ",\"acquisition_version\":\"1\",\"observation_source\":\""
          << observations::source_name(e.observation_kind) << "\",\"observation_record\":\""
          << e.observation_record << "\",\"observation_timestamp_kind\":\""
          << observations::timestamp_kind(e.observation_kind, e.observation_mode) << "\"";
    if (e.observation_kind >= 3 && e.observation_kind <= 6) {
      const auto field = observations::field(e.observation_kind, e.observation_field);
      out << ",\"observation_field\":\"" << field.name << "\",\"observation_value\":\""
          << e.metric_value << "\",\"observation_unit\":\"" << field.unit
          << "\",\"observation_aggregation\":\"" << field.aggregation << "\",\"observer_mode\":\""
          << e.observation_mode << "\",\"timing_stride\":\"" << e.observation_stride << "\"";
    }
    if (e.diagnostic_parts) {
      out << ",\"diagnostic_schema\":\"" << escape_json(e.diagnostic_schema)
          << "\",\"diagnostic_display\":\""
          << escape_json(e.observation_mode >= 4
                             ? "typed-u64-le"
                             : observations::diagnostic_display(e.diagnostic_payload))
          << "\",\"diagnostic_payload\":\""
          << observations::diagnostic_hex(std::string_view(
                 e.diagnostic_payload,
                 e.observation_mode >= 4 ? e.diagnostic_size : std::strlen(e.diagnostic_payload)))
          << "\",\"diagnostic_part\":\"" << e.diagnostic_part << "\",\"diagnostic_parts\":\""
          << e.diagnostic_parts << "\",\"diagnostic_encoding\":\"" << e.observation_mode
          << "\",\"diagnostic_value\":\"" << e.metric_value << "\"";
      observations::expand_typed_fields(e, [&](const std::string& key, const std::string& value) {
        out << ",\"" << key << "\":\"" << value << "\"";
      });
    }
    if (e.phase == static_cast<uint8_t>(Phase::Counter))
      out << ",\"counter_value\":\"" << e.metric_value << "\",\"metric_id\":\"" << e.metric_id
          << "\",\"unit\":\"" << escape_json(metric_unit(e)) << "\",\"track_name\":\""
          << escape_json(metric_track_name(e)) << "\"";
    out << "},\"owner_id\":\"" << e.arg0 << "\",\"related_id\":\"" << e.arg1
        << "\",\"uncertainty_ns\":\"" << e.uncertainty_ns << "\",\"clock_frequency\":\""
        << e.clock_frequency << "\",\"source_clock_id\":\"" << e.source_clock_id
        << "\",\"calibration_id\":\"" << e.calibration_id << "\"";
    if (e.related_owner_id) out << ",\"relation_queue_identity\":\"" << e.related_owner_id << '"';
    uint64_t queueId = e.related_owner_id;
    switch (static_cast<EventId>(e.event_id)) {
      case EventId::QueuePublish:
      case EventId::EncodeBegin:
      case EventId::EncodeEnd:
      case EventId::SubmitBegin:
      case EventId::Submit:
      case EventId::SubmitMember:
      case EventId::Retire:
        if (!queueId) queueId = e.arg0;
        break;
      default:
        break;
    }
    if (queueId) out << ",\"queue_id\":\"" << queueId << '"';
    if (e.device_generation) out << ",\"device_generation\":\"" << e.device_generation << '"';
    if (e.lane_id) out << ",\"lane_id\":\"" << e.lane_id << '"';
    if (e.guest_process_id) out << ",\"guest_process_id\":\"" << e.guest_process_id << '"';
    if (e.guest_thread_id) out << ",\"guest_thread_id\":\"" << e.guest_thread_id << '"';
    if (e.process_create_time100ns)
      out << ",\"process_create_time100ns\":\"" << e.process_create_time100ns << '"';
    if (e.thread_create_time100ns)
      out << ",\"thread_create_time100ns\":\"" << e.thread_create_time100ns << '"';
    if (e.source_timestamp) out << ",\"source_timestamp\":\"" << e.source_timestamp << '"';
    if (e.calibration_scale != 0.0)
      out << ",\"calibration_scale\":\"" << e.calibration_scale << '"';
    if (e.calibration_offset != 0.0)
      out << ",\"calibration_offset\":\"" << e.calibration_offset << '"';
    if (e.calibration_resolution_ns)
      out << ",\"calibration_resolution_ns\":\"" << e.calibration_resolution_ns << '"';
    if (e.calibration_source_first || e.calibration_source_second || e.calibration_scale != 0.0 ||
        e.calibration_offset != 0.0) {
      out << ",\"calibration_source_first\":\"" << e.calibration_source_first
          << "\",\"calibration_host_first_ns\":\"" << e.calibration_host_first_ns
          << "\",\"calibration_source_second\":\"" << e.calibration_source_second
          << "\",\"calibration_host_second_ns\":\"" << e.calibration_host_second_ns
          << "\",\"calibration_valid_begin\":\"" << e.calibration_valid_begin
          << "\",\"calibration_valid_end\":\"" << e.calibration_valid_end << '"';
    }
    if (e.category == static_cast<uint8_t>(Category::Gpu)) {
      const bool commandBuffer =
          e.event_id == static_cast<uint16_t>(EventId::GpuCommandBufferBegin) ||
          e.event_id == static_cast<uint16_t>(EventId::GpuCommandBufferEnd);
      out << ",\"source_timestamp_unit\":\"" << (commandBuffer ? "ns" : "ticks") << '"';
      if (commandBuffer)
        out << ",\"source_api\":\"MTL4CommitFeedback::"
            << (e.phase == static_cast<uint8_t>(Phase::Begin) ? "GPUStartTime" : "GPUEndTime")
            << "\"";
      else
        out << ",\"source_api\":\"MTL4CounterHeap::timestamp "
            << (e.phase == static_cast<uint8_t>(Phase::Begin) ? "startOfVertex" : "endOfFragment")
            << "\"";
    }
    if (e.category == static_cast<uint8_t>(Category::Pe) ||
        (e.guest_process_id && e.clock_frequency && e.source_timestamp)) {
      out << ",\"source_timestamp_unit\":\"ticks\","
          << "\"source_api\":\"QueryPerformanceCounter\","
          << "\"native_observation\":{\"source_order\":\"" << e.work_id
          << "\",\"host_process_id\":\"" << (e.process_id ? e.process_id : pid)
          << "\",\"host_thread_id\":\"" << e.thread_id << "\"}";
    }
    const char* bindingKind = e.event_id == static_cast<uint16_t>(EventId::ReplayPublish)
                                  ? "raw_publication"
                                  : (e.event_id == static_cast<uint16_t>(EventId::SubmitMember)
                                         ? "completion_source_membership"
                                         : nullptr);
    if (bindingKind) {
      out << ",\"binding_kind\":\"" << bindingKind << '"';
    }
    out << "}\n";
  }
  const std::string text = out.str();
  if (std::chrono::steady_clock::now() >= deadline) return false;
  detail::AtomicArtifact artifact(s.raw_path);
  return artifact.open() && artifact.write(text) && artifact.commit();
}

bool publish_receipt(Session& s, const char* status, const char* flush_status,
                     uint64_t sdk_lost_packets = 0, uint64_t sdk_overwritten_bytes = 0,
                     uint64_t sdk_discarded_chunks = 0,
                     bool include_buffer_counts = true) noexcept {
  try {
    struct stat artifact_stat{};
    struct stat raw_stat{};
    const bool artifact_exists = stat(s.pftrace_path.c_str(), &artifact_stat) == 0;
    const bool raw_exists = stat(s.raw_path.c_str(), &raw_stat) == 0;
    const uint32_t thread_count =
        include_buffer_counts ? std::min(s.next_thread.load(), s.max_threads) : 0;
    std::array<uint64_t, static_cast<size_t>(Category::Count)> category_counts{};
    uint64_t event_count = 0;
    uint64_t event_drops = 0;
    if (include_buffer_counts) {
      for (uint32_t i = 0; i < thread_count; ++i) {
        const ThreadBuffer& t = s.threads[i];
        event_count += t.count;
        event_drops += t.dropped;
        for (uint32_t j = 0; j < t.count; ++j) {
          const uint8_t category = t.events[j].category;
          if (category < category_counts.size()) ++category_counts[category];
        }
      }
    }
    if (include_buffer_counts) {
      event_count += s.diagnostic_count.load();
      for (uint32_t i = 0; i < s.diagnostic_count.load(); ++i) {
        const auto category = s.diagnostic_events[i].category;
        if (category < category_counts.size()) ++category_counts[category];
      }
    }
    const trace::gpu::Counters gpuCounters{
        .selected = s.gpu_valid_samples.load(std::memory_order_relaxed),
        .completed = s.gpu_calibrated_samples.load(std::memory_order_relaxed),
        .lostCapacity = s.gpu_lost_capacity.load(std::memory_order_relaxed),
        .invalid = s.gpu_invalid.load(std::memory_order_relaxed),
        .stale = s.gpu_stale.load(std::memory_order_relaxed)};
    const trace::gpu::StageCounters stage{.selected = s.gpu_stage_samples.load(),
                                          .resolved = s.gpu_stage_resolved.load(),
                                          .lostCapacity = s.gpu_stage_lost_capacity.load(),
                                          .invalid = s.gpu_stage_invalid.load(),
                                          .stale = s.gpu_stage_stale.load()};
    const uint64_t gpu_valid_samples = s.gpu_valid_samples.load(std::memory_order_relaxed);
    const uint64_t gpu_calibrated_samples =
        s.gpu_calibrated_samples.load(std::memory_order_relaxed);
    const uint64_t gpu_loss = gpuCounters.lostCapacity + gpuCounters.invalid + gpuCounters.stale + stage.lostCapacity +
                              stage.invalid + stage.stale;
    const bool encoder_stage_requested =
        s.gpu_level.load(std::memory_order_acquire) == trace::gpu::Level::EncoderStage;
    const bool timing_samples_resolved = encoder_stage_requested
                                             ? stage.selected != 0 && stage.resolved != 0 && gpu_loss == 0
                                             : gpu_calibrated_samples != 0 && gpu_loss == 0;
    const char* metal_timing_status =
        s.gpu_initialized && timing_samples_resolved
            ? "complete"
            : ((gpu_valid_samples != 0 || stage.selected != 0 || gpu_loss != 0) ? "failed"
                                                                                : "unavailable");
    const uint64_t loss_total = s.total_dropped.load() + gpu_loss + sdk_lost_packets +
                                sdk_overwritten_bytes + sdk_discarded_chunks;
    std::vector<std::string> resolved;
    bool requiredCategoriesPresent = true;
    std::ostringstream applicability;
    applicability << '{';
    for (size_t i = 0; i < s.categories.size(); ++i) {
      const std::string& category = s.categories[i];
      uint64_t count = 0;
      if (category == "gpu")
        count = category_counts[static_cast<size_t>(Category::Gpu)];
      else if (category == "pe")
        count = category_counts[static_cast<size_t>(Category::Pe)];
      else if (category == "import")
        count = category_counts[static_cast<size_t>(Category::Import)];
      else if (category == "replay")
        count = category_counts[static_cast<size_t>(Category::Replay)];
      else if (category == "queue")
        count = category_counts[static_cast<size_t>(Category::Queue)];
      else if (category == "encode")
        count = category_counts[static_cast<size_t>(Category::Encode)];
      else if (category == "wait")
        count = category_counts[static_cast<size_t>(Category::Wait)];
      else if (category == "submit")
        count = category_counts[static_cast<size_t>(Category::Submit)];
      else if (category == "completion")
        count = category_counts[static_cast<size_t>(Category::Completion)];
      else if (category == "detail")
        count = category_counts[static_cast<size_t>(Category::Detail)];
      const bool required = std::find(s.required_categories.begin(), s.required_categories.end(),
                                      category) != s.required_categories.end();
      const bool required_missing = required && count == 0;
      requiredCategoriesPresent &= !required_missing;
      if (!required_missing) resolved.push_back(category);
      if (i) applicability << ',';
      applicability << '"' << escape_json(category) << "\":{\"status\":\""
                    << (required_missing ? "failed" : (count ? "observed" : "not_applicable"))
                    << "\",\"count\":" << count << '}';
    }
    applicability << '}';
    std::ostringstream optional;
    optional << '{';
    for (size_t i = 0; i < s.optional_collectors.size(); ++i) {
      if (i) optional << ',';
      const auto& collector = s.optional_collectors[i];
      const bool observed =
          collector == "metal-timing"
              ? timing_samples_resolved
              : (collector == "pe-events" ? category_counts[static_cast<size_t>(Category::Pe)] != 0
                                          : false);
      const char* collector_status = collector == "metal-timing"
                                         ? metal_timing_status
                                         : (observed ? "complete" : "unavailable");
      optional << '"' << escape_json(collector) << "\":{\"status\":\"" << collector_status << "\"}";
    }
    optional << '}';
    std::ostringstream out;
    out << "{\"schema\":\"dxmt9.trace.receipt.v1\",\"run_id\":\"" << escape_json(s.run_id)
        << "\",\"attempt_id\":\"" << escape_json(s.attempt_id) << "\",\"profile_id\":\""
        << escape_json(s.profile_id) << "\",\"config_sha256\":\"" << s.config_sha256
        << "\",\"status\":\"" << status << "\",\"started\":\"" << s.started_ns
        << "\",\"stopped\":\"" << s.stopped_ns
        << "\",\"acquisition_contract\":\"dxmt9.observation.v1\""
        << ",\"proof_required\":true,\"generation\":\"" << s.generation.load()
        << "\",\"completion_proof\":{\"path\":\""
        << escape_json(s.receipt_path + ".completion.json")
        << "\",\"required\":true,\"publication\":\"after-decision-outside-budget\"}"
        << ",\"window\":{\"closed\":true,\"mode\":\"duration\"}"
        << ",\"counts\":{\"engine_events\":";
    if (include_buffer_counts)
      out << '"' << event_count << '"';
    else
      out << "null";
    out << ",\"threads\":\"" << s.next_thread.load() << "\",\"pe_events\":";
    if (include_buffer_counts)
      out << '"' << category_counts[static_cast<size_t>(Category::Pe)] << '"';
    else
      out << "null";
    out << ",\"gpu_events\":";
    if (include_buffer_counts)
      out << '"' << category_counts[static_cast<size_t>(Category::Gpu)] << '"';
    else
      out << "null";
    struct stat spool_stat{};
    const bool spool_closed = s.asynchronous && s.drain_done.load(std::memory_order_acquire);
    const bool spool_exists = spool_closed && stat(s.spool_path.c_str(), &spool_stat) == 0;
    out << "},\"transport\":{\"mode\":\"" << (s.asynchronous ? "async" : "deferred")
        << "\",\"batch_events\":" << s.batch_events
        << ",\"service_interval_ms\":" << s.service_interval_ms
        << ",\"transport_events\":" << s.requested_transport_events
        << "},\"raw_spool_artifact\":{\"path\":\""
        << escape_json(s.asynchronous ? s.spool_path : "")
        << "\",\"bytes\":" << (spool_exists ? static_cast<uint64_t>(spool_stat.st_size) : 0)
        << ",\"sha256\":\"" << (spool_exists ? sha256_file(s.spool_path) : "")
        << "\"},\"drain\":{\"mode\":\"" << (s.asynchronous ? "async" : "deferred")
        << "\",\"topology\":\""
        << (s.asynchronous ? "producer-blocks-worker-binary-spool-canonical-export-after-close"
                           : "retained-events-canonical-export-after-close")
        << "\",\"batch_events\":" << s.batch_events
        << ",\"service_interval_ms\":" << s.service_interval_ms
        << ",\"transport_events\":" << s.transport_events << ",\"report_batch_capacity\":"
        << (s.asynchronous ? (s.transport_events - s.max_threads * 2 * s.batch_events) / 2
                           : s.diagnostic_capacity)
        << ",\"producer_notifications\":0,\"worker_done\":"
        << (s.drain_done.load(std::memory_order_acquire) ? "true" : "false") << ",\"spool_path\":\""
        << escape_json(s.asynchronous ? s.spool_path : "")
        << "\",\"spool_events\":" << s.spool_events.load(std::memory_order_relaxed)
        << ",\"spool_failed\":"
        << (s.drain_failed.load(std::memory_order_acquire) ? "true" : "false")
        << "},\"resource_bounds\":{\"report_scratch_bytes\":\""
        << uint64_t(kReportScratchEvents) * sizeof(TraceEvent)
        << "\",\"transport_storage_bytes\":\"" << uint64_t(s.transport_events) * sizeof(TraceEvent)
        << "\",\"event_storage_bytes\":\""
        << static_cast<uint64_t>(s.max_events) * sizeof(TraceEvent) << "\",\"sdk_buffer_bytes\":\""
        << s.max_bytes << "\",\"cold_event_copy_count\":\"2\",\"events_per_copy_max\":\""
        << s.max_events << "\",\"diagnostic_event_slots_max\":\"" << s.diagnostic_capacity
        << "\",\"thread_slots_max\":\"" << s.max_threads << "\",\"cold_auxiliary_items_max\":\""
        << s.max_events << "\"},\"loss\":{\"total\":\"" << loss_total << "\",\"event_overflow\":";
    if (include_buffer_counts)
      out << '"' << event_drops << '"';
    else
      out << "null";
    out << ",\"thread_overflow\":\"" << (s.next_thread.load() > s.max_threads ? 1 : 0)
        << "\",\"sdk_lost_packets\":";
    if (include_buffer_counts)
      out << '"' << sdk_lost_packets << '"';
    else
      out << "null";
    out << ",\"sdk_overwritten_bytes\":";
    if (include_buffer_counts)
      out << '"' << sdk_overwritten_bytes << '"';
    else
      out << "null";
    out << ",\"sdk_discarded_chunks\":";
    if (include_buffer_counts)
      out << '"' << sdk_discarded_chunks << '"';
    else
      out << "null";
    out << ",\"gpu_capacity\":\"" << (gpuCounters.lostCapacity + stage.lostCapacity)
        << "\",\"gpu_invalid\":\"" << (gpuCounters.invalid + stage.invalid) << "\",\"gpu_stale\":\""
        << (gpuCounters.stale + stage.stale) << "\"},\"categories_requested\":" << json_array(s.categories)
        << ",\"categories_resolved\":" << json_array(resolved)
        << ",\"applicability\":" << applicability.str()
        << ",\"collector_status\":{\"engine-perfetto\":{\"status\":\""
        << ((std::strcmp(status, "complete") == 0 && requiredCategoriesPresent) ? "complete"
                                                                                  : "failed")
        << "\"},\"metal-timing\":{\"status\":\"" << metal_timing_status
        << "\"}},\"optional_collectors\":" << optional.str()
        << ",\"sdk\":{\"enabled\":" << (DXMT9_HAS_PERFETTO ? "true" : "false") << ",\"revision\":\""
        << kSdkRevision << "\",\"digest\":\"" << kSdkDigest << "\",\"license\":\"Apache-2.0\"}"
        << ",\"gpu\":{\"requested\":" << (s.gpu_requested ? "true" : "false")
        << ",\"required\":" << (s.gpu_required ? "true" : "false")
        << ",\"attached\":" << (s.gpu_initialized ? "true" : "false") << ",\"status\":\""
        << (!s.gpu_requested
                ? "not_requested"
                : (s.gpu_initialized ? "attached"
                                     : (s.gpu_attach_attempted ? "unavailable" : "not_attached")))
        << "\"},\"flush\":{\"status\":\"" << flush_status << "\"}"
        << ",\"artifact\":{\"path\":\"" << escape_json(s.pftrace_path)
        << "\",\"bytes\":" << (artifact_exists ? static_cast<uint64_t>(artifact_stat.st_size) : 0)
        << ",\"sha256\":\"" << (artifact_exists ? sha256_file(s.pftrace_path) : "")
        << "\"},\"raw_artifact\":{\"path\":\"" << escape_json(s.raw_path)
        << "\",\"bytes\":" << (raw_exists ? static_cast<uint64_t>(raw_stat.st_size) : 0)
        << ",\"sha256\":\"" << (raw_exists ? sha256_file(s.raw_path) : "") << "\"}}\n";
    const std::string text = out.str();
    detail::AtomicArtifact artifact(s.receipt_path);
    return artifact.open() && artifact.write(text) && artifact.commit();
  } catch (...) {
    return false;
  }
}

// This worker owns the file and every consumer-owned block through a blocked
// write/fsync. Session itself is process-lifetime storage; timeout never joins
// or frees it. A subsequent arm requires worker quiescence first.
[[maybe_unused]] void drain_worker_main(Session& s) noexcept {
  s.drain_ready.store(true, std::memory_order_release);
  for (;;) {
    const bool closing = s.drain_close.load(std::memory_order_acquire) &&
                         admissionWriters(s.admission_gate.load(std::memory_order_acquire)) == 0;
    if (closing) s.transport.close_partials();
    s.transport.request_partials();
    s.transport.drain([&](std::span<const TraceEvent> events, uint64_t generation,
                          uint64_t) noexcept {
      const uint64_t count = s.spool_events.load(std::memory_order_relaxed);
      if (s.drain_failed.load(std::memory_order_relaxed)) {
        s.total_dropped.fetch_add(events.size(), std::memory_order_relaxed);
        return;
      }
      if (generation != s.generation.load(std::memory_order_relaxed) ||
          events.size() > s.max_events - std::min<uint64_t>(count, s.max_events)) {
        s.drain_failed.store(true, std::memory_order_release);
        s.total_dropped.fetch_add(events.size(), std::memory_order_relaxed);
        return;
      }
      if (!persistBatch(events, count, s.max_events, [&](const char* bytes, size_t size) noexcept {
            ssize_t written;
            do {
              written = ::write(s.spool_fd, bytes, size);
            } while (written < 0 && errno == EINTR);
            return written;
          })) {
        s.total_dropped.fetch_add(events.size(), std::memory_order_relaxed);
        s.drain_failed.store(true, std::memory_order_release);
        return;
      }
      s.spool_events.fetch_add(events.size(), std::memory_order_relaxed);
    });
    if (closing) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(s.service_interval_ms));
  }
  if (::fsync(s.spool_fd) != 0) s.drain_failed.store(true, std::memory_order_release);
  if (::close(s.spool_fd) != 0) s.drain_failed.store(true, std::memory_order_release);
  s.spool_fd = -1;
  s.drain_done.store(true, std::memory_order_release);
}

bool finish_async_drain(Session& s, std::chrono::steady_clock::time_point deadline) noexcept {
  s.drain_close.store(true, std::memory_order_release);
  while (!s.drain_done.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  if (!s.drain_done.load(std::memory_order_acquire)) return false;
  if (s.drain_worker.joinable()) s.drain_worker.join();
  if (s.drain_failed.load(std::memory_order_acquire)) return false;
  const uint64_t count = s.spool_events.load(std::memory_order_relaxed);
  if (count > s.max_events) return false;
  try {
    std::ifstream spool(s.spool_path, std::ios::binary);
    spool.read(reinterpret_cast<char*>(s.storage.get()), count * sizeof(TraceEvent));
    if (!spool || std::chrono::steady_clock::now() >= deadline) return false;
    for (auto& thread : s.threads)
      thread.count = 0;
    s.diagnostic_events = s.storage.get();
    s.diagnostic_capacity = s.max_events;
    s.diagnostic_count.store(static_cast<uint32_t>(count), std::memory_order_relaxed);
    return true;
  } catch (...) {
    return false;
  }
}

// Candidate receipt durability precedes the finite completion decision. The
// terminal proof publishes that already-decided result outside the decision
// budget. Consumers require both artifacts; an uninterruptible receipt commit
// past deadline can therefore never become qualified successful evidence.
void publish_completion_proof(Session& s) noexcept {
  try {
    const uint64_t completed = s.completion_ns.load(std::memory_order_acquire);
    const bool complete = (s.outcome.load(std::memory_order_acquire) & 3) == 1;
    std::ostringstream out;
    out << "{\"schema\":\"dxmt9.trace.completion.v1\",\"run_id\":\"" << escape_json(s.run_id)
        << "\",\"attempt_id\":\"" << escape_json(s.attempt_id) << "\",\"config_sha256\":\""
        << s.config_sha256 << "\",\"generation\":\"" << s.generation.load(std::memory_order_acquire)
        << "\",\"status\":\"" << (complete ? "complete" : "incomplete") << "\",\"completed_ns\":\""
        << completed << "\",\"deadline_ns\":\"" << s.decision_deadline_ns
        << "\",\"candidate_receipt_sha256\":\"" << sha256_file(s.receipt_path) << "\"}\n";
    const std::string bytes = out.str();
    detail::AtomicArtifact proof(s.receipt_path + ".completion.json");
    if (proof.open() && proof.write(bytes)) (void)proof.commit();
  } catch (...) {
    // A missing proof is unqualified evidence; never retry as another success.
  }
}

[[maybe_unused]] bool finalize(Session& s) noexcept {
  bool expected = false;
  if (!s.finalizer_claimed.compare_exchange_strong(expected, true)) return false;
  struct FinalOwnerGuard {
    Session& session;
    ~FinalOwnerGuard() {
      if (session.asynchronous) session.drain_close.store(true, std::memory_order_release);
      const uint64_t generation = session.generation.load(std::memory_order_acquire);
      uint64_t pending = generation << 2;
      session.outcome.compare_exchange_strong(pending, (generation << 2) | 2,
                                              std::memory_order_acq_rel);
      if (!session.completion_ns.load(std::memory_order_acquire))
        session.completion_ns.store(now_ns(), std::memory_order_release);
      session.condition.notify_all();
      publish_completion_proof(session);
    }
  } finalOwnerGuard{s};
  disable_owner_registration();
  s.stopped_ns = now_ns();
  s.decision_deadline_ns = s.stopped_ns + uint64_t(s.deadline_ms.load(std::memory_order_acquire)) * 1000000;
  s.gpu_active.store(false, std::memory_order_release);
  closeAdmission(s.admission_gate);
  s.state.store(TraceState::Closing, std::memory_order_release);
  traceEnabled.store(false, std::memory_order_release);
  traceDetailEnabled.store(false, std::memory_order_relaxed);
  s.state.store(TraceState::Draining, std::memory_order_release);
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(s.deadline_ms.load(std::memory_order_acquire));
  while (admissionWriters(s.admission_gate.load(std::memory_order_acquire)) &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  if (!maySeal(TraceState::Draining,
               admissionWriters(s.admission_gate.load(std::memory_order_acquire))) ||
      s.gpu_pending_callbacks.load(std::memory_order_acquire) != 0) {
    s.state.store(TraceState::Failed, std::memory_order_release);
    publish_receipt(s, "incomplete", "incomplete", 0, 0, 0, false);
    return false;
  }
  if (s.gpu_required && !s.gpu_initialized) {
    s.state.store(TraceState::Failed, std::memory_order_release);
    publish_receipt(s, "incomplete", "incomplete", 0, 0, 0, false);
    return false;
  }
  if (s.asynchronous && !finish_async_drain(s, deadline)) {
    s.state.store(TraceState::Failed, std::memory_order_release);
    publish_receipt(s, "incomplete", "incomplete", 0, 0, 0, false);
    return false;
  }
  s.storage_sealed.store(true, std::memory_order_release);

  try {
    const uint32_t count = std::min(s.next_thread.load(), s.max_threads);
    std::vector<TraceEvent> events;
    size_t total = s.diagnostic_count.load();
    for (uint32_t i = 0; i < count; ++i)
      total += s.threads[i].count;
    events.reserve(total);
    for (uint32_t i = 0; i < count; ++i) {
      const ThreadBuffer& t = s.threads[i];
      events.insert(events.end(), t.events, t.events + t.count);
    }
    events.insert(events.end(), s.diagnostic_events,
                  s.diagnostic_events + s.diagnostic_count.load());
    bool requiredCategoriesPresent = true;
    for (const std::string& required : s.required_categories) {
      const bool observed = std::any_of(events.begin(), events.end(), [&](const TraceEvent& event) {
        return event.category < static_cast<uint8_t>(Category::Count) &&
               required == category_name(event.category);
      });
      requiredCategoriesPresent &= observed;
    }
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) {
      if (a.timestamp_ns != b.timestamp_ns) return a.timestamp_ns < b.timestamp_ns;
      return a.source_record < b.source_record;
    });
    if (!assign_gpu_tracks(events, s.generation.load(std::memory_order_relaxed), deadline)) {
      s.state.store(TraceState::Failed, std::memory_order_release);
      publish_receipt(s, "incomplete", "incomplete", 0, 0, 0, false);
      return false;
    }
    s.state.store(TraceState::Finalizing, std::memory_order_release);
    const bool raw_ok = write_raw(s, deadline);
#if DXMT9_HAS_PERFETTO
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                               deadline - std::chrono::steady_clock::now())
                               .count();
    const uint32_t remaining_ms =
        remaining > 0 ? static_cast<uint32_t>(std::min<int64_t>(remaining, UINT32_MAX)) : 0;
    const detail::ExportResult export_result = detail::export_pftrace(
        events, s.pftrace_path.c_str(), kSdkRevision, s.max_bytes, remaining_ms);
    const bool trace_ok = export_result.success;
#else
    const detail::ExportResult export_result{};
    const bool trace_ok = false;
#endif
    const trace::gpu::Counters gpu_counters{
        .selected = s.gpu_valid_samples.load(std::memory_order_relaxed),
        .completed = s.gpu_calibrated_samples.load(std::memory_order_relaxed),
        .lostCapacity = s.gpu_lost_capacity.load(std::memory_order_relaxed),
        .invalid = s.gpu_invalid.load(std::memory_order_relaxed),
        .stale = s.gpu_stale.load(std::memory_order_relaxed)};
    const trace::gpu::StageCounters stage_counters{
        .selected = s.gpu_stage_samples.load(std::memory_order_relaxed),
        .resolved = s.gpu_stage_resolved.load(std::memory_order_relaxed),
        .lostCapacity = s.gpu_stage_lost_capacity.load(std::memory_order_relaxed),
        .invalid = s.gpu_stage_invalid.load(std::memory_order_relaxed),
        .stale = s.gpu_stage_stale.load(std::memory_order_relaxed)};
    const bool no_gpu_loss = gpu_counters.lostCapacity == 0 && gpu_counters.invalid == 0 &&
                             gpu_counters.stale == 0 && stage_counters.lostCapacity == 0 &&
                             stage_counters.invalid == 0 && stage_counters.stale == 0;
    const bool no_sdk_loss = export_result.lost_packets == 0 &&
                             export_result.overwritten_bytes == 0 &&
                             export_result.discarded_chunks == 0;
    bool ok = s.capture_started && raw_ok && trace_ok && requiredCategoriesPresent &&
              s.total_dropped.load() == 0 &&
              no_gpu_loss && no_sdk_loss;
    // This receipt is a candidate until the independently hashed terminal proof
    // confirms the completion decision after its durable commit returned.
    const bool receipt_ok = publish_receipt(
        s, ok ? "complete" : "incomplete", export_result.flush_complete ? "complete" : "incomplete",
        export_result.lost_packets, export_result.overwritten_bytes,
        export_result.discarded_chunks);
    const uint64_t completed = now_ns();
    s.completion_ns.store(completed, std::memory_order_release);
    ok = decideDiagnosticCompletion(s.outcome, ok, receipt_ok, completed, s.decision_deadline_ns,
                                    s.generation.load(std::memory_order_acquire));
    s.state.store(ok ? TraceState::Sealed : TraceState::Failed, std::memory_order_release);
    s.condition.notify_all();
    return ok;
  } catch (...) {
    s.state.store(TraceState::Failed, std::memory_order_release);
    s.stopped_ns = now_ns();
    publish_receipt(s, "incomplete", "failed", 0, 0, 0, false);
    return false;
  }
}

}  // namespace

uint64_t now_ns() noexcept {
  static mach_timebase_info_data_t scale = [] {
    mach_timebase_info_data_t value{};
    mach_timebase_info(&value);
    return value;
  }();
  const __uint128_t nanoseconds =
      (static_cast<__uint128_t>(mach_absolute_time()) * scale.numer) / scale.denom;
  return nanoseconds > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(nanoseconds);
}

uint64_t clock_resolution_ns() noexcept {
  static const uint64_t resolution = [] {
    mach_timebase_info_data_t scale{};
    if (mach_timebase_info(&scale) != KERN_SUCCESS || !scale.denom) return uint64_t{0};
    return (uint64_t{scale.numer} + scale.denom - 1) / scale.denom;
  }();
  return resolution;
}

uint64_t native_thread_id() noexcept {
  return native_tid();
}

namespace {

struct WriterLease {
  std::atomic<uint64_t>& gate;
  bool owns = true;
  ~WriterLease() {
    if (owns) releaseWriter(gate);
  }
};

void record_loss_for_generation(uint64_t generation, uint64_t count) noexcept;

bool emit_batch_for_generation(std::span<const TraceEvent> inputs, uint64_t requestedGeneration,
                               uint64_t lossCount = 0,
                               bool requireMatchingCategory = false,
                               bool alreadyAdmitted = false) noexcept {
  if (inputs.empty()) return true;
  Session& s = session();
  const TraceState state = s.state.load(std::memory_order_acquire);
  WriterLease writer{s.admission_gate, false};
  if (alreadyAdmitted) {
    if (!mayAppend(state, admissionGeneration(s.admission_gate.load(std::memory_order_acquire)),
                   requestedGeneration, s.storage_sealed.load(std::memory_order_acquire)))
      return false;
    writer.owns = false;
  } else if (!tryAcquireWriter(s.admission_gate, state, requestedGeneration)) {
    return false;
  } else {
    writer.owns = true;
  }
  if (s.generation.load(std::memory_order_relaxed) != requestedGeneration ||
      s.storage_sealed.load(std::memory_order_acquire)) {
    return false;
  }
  if (lossCount) s.total_dropped.fetch_add(lossCount, std::memory_order_relaxed);
  if (inputs.size() > s.max_events ||
      !std::all_of(inputs.begin(), inputs.end(),
                   [](const TraceEvent& event) { return validDiagnosticRecord(event); })) {
    s.total_dropped.fetch_add(inputs.size(), std::memory_order_relaxed);
    return false;
  }
  size_t accepted = 0;
  for (const TraceEvent& input : inputs) {
    if (input.category < static_cast<uint8_t>(Category::Count) &&
        (s.category_mask & (uint32_t{1} << input.category)))
      ++accepted;
  }
  if (accepted == 0) return !requireMatchingCategory;
  const uint32_t index = thread_slot(s);
  if (index == UINT32_MAX) return false;
  ThreadBuffer& thread = s.threads[index];
  const bool diagnostic =
      s.diagnostic_capacity && std::all_of(inputs.begin(), inputs.end(),
                                           [](const auto& e) { return e.observation_kind >= 3; });
  if (s.asynchronous) {
    const bool appended = s.transport.append(
        index, inputs, accepted > s.batch_events, requestedGeneration,
        [&](TraceEvent event) {
          if (!event.timestamp_ns) event.timestamp_ns = now_ns();
          if (!event.clock_id) event.clock_id = 3;
          if (!event.thread_id) event.thread_id = thread.native_tid;
          if (!event.track_id) event.track_id = thread.track_id;
          if (!event.process_id) event.process_id = s.process_id;
          if (!event.source_record)
            event.source_record = s.source_order.fetch_add(1, std::memory_order_relaxed) + 1;
          return event;
        },
        [&](const TraceEvent& event) {
          return event.category < static_cast<uint8_t>(Category::Count) &&
                 (s.category_mask & (uint32_t{1} << event.category));
        });
    if (!appended) {
      ++thread.dropped;
      s.total_dropped.fetch_add(accepted, std::memory_order_relaxed);
    }
    return appended;
  }
  uint32_t first = 0;
  if (diagnostic ? !observations::reserve(s.diagnostic_count, s.diagnostic_capacity,
                                          static_cast<uint32_t>(accepted), first)
                 : accepted > thread.capacity - thread.count) {
    ++thread.dropped;
    s.total_dropped.fetch_add(accepted, std::memory_order_relaxed);
    return false;
  }
  for (const TraceEvent& input : inputs) {
    if (input.category >= static_cast<uint8_t>(Category::Count) ||
        !(s.category_mask & (uint32_t{1} << input.category)))
      continue;
    TraceEvent event = input;
    if (!event.timestamp_ns) event.timestamp_ns = now_ns();
    if (!event.clock_id) event.clock_id = 3;
    if (!event.thread_id) event.thread_id = thread.native_tid;
    if (!event.track_id) event.track_id = thread.track_id;
    if (!event.process_id) event.process_id = s.process_id;
    if (!event.source_record)
      event.source_record = s.source_order.fetch_add(1, std::memory_order_relaxed) + 1;
    if (diagnostic)
      s.diagnostic_events[first++] = event;
    else
      thread.events[thread.count++] = event;
  }
  return true;
}

}  // namespace

bool prepare_and_start(const TraceConfig& config) noexcept {
  observations::install_diagnostic_consumer();
#if !DXMT9_HAS_PERFETTO
  (void)config;
  report_start_rejection("Perfetto SDK is disabled in this build");
  return false;
#else
  const std::string envPath = util::getenvString("DXMT9_TRACE_CONFIG");
  const std::string request_path = config.request_path ? config.request_path : envPath;
  if (request_path.empty()) {
    report_start_rejection("DXMT9_TRACE_CONFIG is unset");
    return false;
  }
  Session& s = session();
  std::unique_lock<std::mutex> lock(s.control);
  try {
    const TraceState old = s.state.load();
    if (old != TraceState::Idle && old != TraceState::Sealed && old != TraceState::Failed) {
      if (old != TraceState::Preparing) report_start_rejection("session is already active");
      return false;
    }
    if (admissionWriters(s.admission_gate.load(std::memory_order_acquire)) != 0) {
      report_start_rejection("session still has admitted writers");
      return false;
    }
    if (s.stop_waiters.load(std::memory_order_acquire) != 0 ||
        !mayRearmDiagnostic(s.controller_done.load(std::memory_order_acquire),
                            s.drain_done.load(std::memory_order_acquire),
                            admissionWriters(s.admission_gate.load(std::memory_order_acquire)))) {
      report_start_rejection("previous diagnostic drain still owns session storage");
      return false;
    }
    if (s.drain_worker.joinable()) s.drain_worker.join();
    s.state.store(TraceState::Preparing, std::memory_order_release);

    struct PreparationGuard {
      Session& session;
      ~PreparationGuard() {
        if (session.state.load(std::memory_order_acquire) == TraceState::Preparing)
          session.state.store(TraceState::Failed, std::memory_order_release);
      }
    } preparationGuard{s};
    std::thread previousController;
    if (s.controller.joinable()) previousController = std::move(s.controller);
    s.condition.notify_all();
    lock.unlock();
    if (previousController.joinable()) previousController.join();
    lock.lock();
    if (s.state.load(std::memory_order_acquire) != TraceState::Preparing ||
        admissionWriters(s.admission_gate.load(std::memory_order_acquire)) != 0) {
      report_start_rejection("session preparation was interrupted");
      return false;
    }
    auto parsedRes = parse_request(request_path);
    if (!parsedRes) {
      report_start_rejection("invalid trace request", parsedRes.error().c_str());
      return false;
    }
    const ParsedConfig& parsed = *parsedRes;
    s.run_id = parsed.run_id;
    s.attempt_id = parsed.attempt_id;
    s.profile_id = parsed.profile_id;
    s.question = parsed.question;
    s.config_sha256 = parsed.config_sha256;
    s.categories_json = json_array(parsed.categories);
    s.required_categories_json = json_array(parsed.required_categories);
    s.categories = parsed.categories;
    s.required_categories = parsed.required_categories;
    s.category_mask = 0;
    for (const auto& category : parsed.categories) {
      if (category == "import")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Import);
      else if (category == "replay")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Replay);
      else if (category == "queue")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Queue);
      else if (category == "encode")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Encode);
      else if (category == "wait")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Wait);
      else if (category == "submit")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Submit);
      else if (category == "completion")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Completion);
      else if (category == "pe")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Pe);
      else if (category == "gpu")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Gpu);
      else if (category == "detail")
        s.category_mask |= 1u << static_cast<uint8_t>(Category::Detail);
    }
    s.optional_collectors = parsed.optional_collectors;
    s.pftrace_path = config.pftrace_path ? config.pftrace_path : parsed.pftrace_path;
    s.receipt_path = config.receipt_path ? config.receipt_path : parsed.receipt_path;
    s.raw_path = config.raw_path ? config.raw_path : parsed.raw_path;
    s.max_bytes = std::min(parsed.max_bytes, kMaxBytes);
    s.asynchronous = parsed.drain_mode == "async";
    s.requested_transport_events = parsed.transport_events;
    s.transport_events = s.asynchronous ? parsed.transport_events : 0;
    s.batch_events = parsed.batch_events;
    s.service_interval_ms = parsed.service_interval_ms;
    s.max_events = std::min(parsed.max_events, kMaxEvents);

    s.max_events = std::min(s.max_events,
                            std::max(1u, s.max_bytes / static_cast<uint32_t>(sizeof(TraceEvent))));
    s.max_threads = std::min(kMaxThreads, std::max(1u, s.max_events));
    const uint64_t available_events = s.max_bytes / sizeof(TraceEvent);
    if (uint64_t(s.transport_events) + kReportScratchEvents >= available_events) {
      report_start_rejection("transport leaves no bounded canonical storage");
      return false;
    }
    s.max_events = std::min<uint32_t>(
        s.max_events,
        static_cast<uint32_t>(available_events - s.transport_events - kReportScratchEvents));
    s.deadline_ms = std::min(parsed.finalize_timeout_ms, kDeadlineMs);

    s.max_clock_error_ns = parsed.max_clock_error_ns;
    s.delay_ms = parsed.delay_ms;
    s.duration_ms = parsed.duration_ms;
    s.gpu_requested = parsed.gpu_requested;
    s.gpu_required = parsed.gpu_required;
    s.gpu_capacity = parsed.gpu_capacity;
    s.gpu_calibration = parsed.gpu_calibration;
    s.gpu_level.store(parsed.gpu_level == "encoder-stage" ? trace::gpu::Level::EncoderStage
                                                           : trace::gpu::Level::CommandBuffer,
                      std::memory_order_release);
    s.gpu_initialized = false;
    s.gpu_attach_attempted = false;
    s.gpu_active.store(false, std::memory_order_release);
    s.gpu_valid_samples.store(0, std::memory_order_relaxed);
    s.gpu_calibrated_samples.store(0, std::memory_order_relaxed);
    s.gpu_pending_callbacks.store(0, std::memory_order_relaxed);
    s.gpu_lost_capacity.store(0, std::memory_order_relaxed);
    s.gpu_invalid.store(0, std::memory_order_relaxed);
    s.gpu_stale.store(0, std::memory_order_relaxed);
    s.gpu_stage_samples.store(0, std::memory_order_relaxed);
    s.gpu_stage_resolved.store(0, std::memory_order_relaxed);
    s.gpu_stage_lost_capacity.store(0, std::memory_order_relaxed);
    s.gpu_stage_invalid.store(0, std::memory_order_relaxed);
    s.gpu_stage_stale.store(0, std::memory_order_relaxed);
    s.started_ns = 0;
    s.stopped_ns = 0;
    s.capture_started = false;
    if (s.max_events < s.max_threads || s.max_bytes < sizeof(TraceEvent)) {
      report_start_rejection("configured event storage limits are too small");
      return false;
    }
    try {
      s.storage = std::make_unique<TraceEvent[]>(s.max_events);
    } catch (...) {
      report_start_rejection("event storage allocation failed");
      return false;
    }
    // Cold diagnostic reports must not be capped to 1/256th of the session's
    // budget. Reserve half of the same allocation, never additional memory.
    s.diagnostic_capacity = s.max_events >= 4096 ? s.max_events / 2 : 0;
    s.diagnostic_count.store(0, std::memory_order_relaxed);
    const uint32_t threadEvents = s.max_events - s.diagnostic_capacity;
    const uint32_t base = threadEvents / s.max_threads;
    uint32_t offset = 0;
    for (uint32_t i = 0; i < s.max_threads; ++i) {
      ThreadBuffer& t = s.threads[i];
      t = {};
      t.events = s.storage.get() + offset;
      t.capacity = base + (i < threadEvents % s.max_threads ? 1 : 0);
      offset += t.capacity;
    }
    s.diagnostic_events = s.storage.get() + offset;
    s.process_id = static_cast<uint32_t>(getpid());
    const uint64_t previousGeneration = s.generation.load(std::memory_order_relaxed);
    if (previousGeneration >= kAdmissionGateGenerationMask) {
      report_start_rejection("session generation space exhausted");
      return false;
    }
    const uint64_t generation = previousGeneration + 1;
    if (s.asynchronous && !s.transport.configure(s.transport_events, s.batch_events, generation)) {
      report_start_rejection("transport budget must cover four batch blocks");
      return false;
    }
    if (s.asynchronous) s.max_threads = s.transport.producer_count();
    s.outcome.store(generation << 2, std::memory_order_release);
    s.generation.store(generation, std::memory_order_release);

    s.next_thread.store(0);
    s.source_order.store(0);
    s.total_dropped.store(0);
    s.storage_sealed.store(false);
    s.finalizer_claimed.store(false);
    s.drain_close.store(false, std::memory_order_relaxed);
    s.drain_failed.store(false, std::memory_order_relaxed);
    s.drain_ready.store(false, std::memory_order_relaxed);
    s.spool_events.store(0, std::memory_order_relaxed);
    if (s.asynchronous) {
      s.spool_path = s.raw_path + ".spool";
      s.spool_fd = ::open(s.spool_path.c_str(),
                          O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, S_IRUSR | S_IWUSR);
      if (s.spool_fd < 0) {
        report_start_rejection("exclusive binary spool creation failed");
        return false;
      }
      s.drain_done.store(false, std::memory_order_release);
      try {
        s.drain_worker = std::thread([&s] { drain_worker_main(s); });
      } catch (...) {
        ::close(s.spool_fd);
        s.spool_fd = -1;
        ::unlink(s.spool_path.c_str());
        s.drain_done.store(true, std::memory_order_release);
        report_start_rejection("diagnostic worker thread creation failed");
        return false;
      }
      const auto ready_deadline =
          std::chrono::steady_clock::now() +
          std::chrono::milliseconds(s.deadline_ms.load(std::memory_order_acquire));
      while (!s.drain_ready.load(std::memory_order_acquire) &&
             std::chrono::steady_clock::now() < ready_deadline)
        std::this_thread::yield();
      if (!s.drain_ready.load(std::memory_order_acquire)) {
        s.drain_close.store(true, std::memory_order_release);
        report_start_rejection("diagnostic worker readiness timed out");
        return false;
      }
    }
    enable_owner_registration(generation);

    s.state.store(TraceState::Armed, std::memory_order_release);
    traceDetailEnabled.store(false, std::memory_order_relaxed);
    const bool detail_enabled = std::find(parsed.categories.begin(), parsed.categories.end(),
                                          "detail") != parsed.categories.end();
    s.controller_done.store(false, std::memory_order_release);
    s.stop_requested.store(false, std::memory_order_relaxed);
    s.completion_ns.store(0, std::memory_order_relaxed);
    s.decision_deadline_ns = 0;
    try {
      s.controller = std::thread([&s, generation, detail_enabled] {
        struct Completion {
          Session& session;
          ~Completion() {
            session.controller_done.store(true, std::memory_order_release);
            session.condition.notify_all();
          }
        } completion{s};
        std::unique_lock<std::mutex> lock(s.control);
        s.condition.wait_for(lock, std::chrono::milliseconds(s.delay_ms),
                             [&] { return s.stop_requested.load(std::memory_order_acquire); });
        s.started_ns = now_ns();
        if (!s.stop_requested.load(std::memory_order_acquire)) {
          s.capture_started = true;
          s.state.store(TraceState::Collecting, std::memory_order_release);
          if (!openAdmission(s.admission_gate, generation)) {
            s.capture_started = false;
            lock.unlock();
            (void)finalize(s);
            return;
          }

          traceDetailEnabled.store(detail_enabled, std::memory_order_relaxed);
          traceEnabled.store(true, std::memory_order_release);
          const auto collectionEnd =
              std::chrono::steady_clock::now() + std::chrono::milliseconds(s.duration_ms);
          while (!s.stop_requested.load(std::memory_order_acquire)) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= collectionEnd) break;
            const auto interval =
                std::min(collectionEnd - now,
                         std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                             std::chrono::milliseconds(10)));
            if (s.condition.wait_for(lock, interval, [&] {
                  return s.stop_requested.load(std::memory_order_acquire);
                }))
              break;
          }
        }
        lock.unlock();
        (void)finalize(s);
      });
    } catch (...) {
      disable_owner_registration();
      s.drain_close.store(true, std::memory_order_release);
      s.controller_done.store(true, std::memory_order_release);
      report_start_rejection("controller thread creation failed");
      s.state.store(TraceState::Failed, std::memory_order_release);
      return false;
    }
    return true;
  } catch (...) {
    disable_owner_registration();
    s.drain_close.store(true, std::memory_order_release);
    report_start_rejection("exception while preparing trace session");
    traceEnabled.store(false, std::memory_order_release);
    traceDetailEnabled.store(false, std::memory_order_relaxed);
    s.state.store(TraceState::Failed, std::memory_order_release);
    return false;
  }
#endif
}

bool initialize_from_environment() noexcept {
  if (util::getenvString("DXMT9_TRACE_CONFIG").empty()) return false;
  Session& s = session();
  const TraceState state = s.state.load(std::memory_order_acquire);
  if (state == TraceState::Armed || state == TraceState::Collecting) return true;
  if (prepare_and_start()) return true;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kDeadlineMs);
  for (;;) {
    const TraceState after = s.state.load(std::memory_order_acquire);
    if (after == TraceState::Armed || after == TraceState::Collecting) return true;
    if (after != TraceState::Preparing || std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::yield();
  }
}

bool session_configured() noexcept {
  const TraceState state = session().state.load(std::memory_order_acquire);
  return state == TraceState::Armed || state == TraceState::Collecting;
}

bool attach_metal_device(uintptr_t device_handle) noexcept {
  if (!device_handle) return false;
  Session& s = session();
  std::lock_guard<std::mutex> lock(s.control);
  const TraceState state = s.state.load(std::memory_order_acquire);
  if (!s.gpu_requested || s.gpu_attach_attempted ||
      (state != TraceState::Armed && state != TraceState::Collecting)) {
    return false;
  }
  s.gpu_attach_attempted = true;
  s.gpu_initialized = true;
  s.gpu_device_generation.fetch_add(1u, std::memory_order_acq_rel);
  s.gpu_active.store(true, std::memory_order_release);
  return true;
}

bool gpu_enabled() noexcept {
  const Session& s = session();
  return enabled() && s.gpu_active.load(std::memory_order_acquire) &&
         (s.category_mask & (uint32_t{1} << static_cast<uint8_t>(Category::Gpu))) != 0u;
}

bool gpu_stage_enabled() noexcept {
  const Session& s = session();
  return gpu_enabled() &&
         s.gpu_level.load(std::memory_order_acquire) == trace::gpu::Level::EncoderStage;
}

uint64_t next_gpu_observation_id() noexcept {
  uint64_t id = nextGpuObservationId.fetch_add(1u, std::memory_order_relaxed);
  if (id == 0u) id = nextGpuObservationId.fetch_add(1u, std::memory_order_relaxed);
  return id;
}

uint64_t begin_gpu_command_buffer(uint64_t queue_owner, uint64_t work_id,
                                 uint64_t cb_id) noexcept {
  Session& s = session();
  if (!gpu_enabled()) return 0u;
  const uint64_t generation = captureAdmissionGeneration(s.admission_gate);
  if (!generation) return 0u;
  const TraceState state = s.state.load(std::memory_order_acquire);
  if (!tryAcquireWriter(s.admission_gate, state, generation)) return 0u;
  if (!gpu_enabled() || generation != s.generation.load(std::memory_order_acquire)) {
    releaseWriter(s.admission_gate);
    return 0u;
  }
  const uint64_t capacity = s.gpu_capacity
                                ? std::min<uint64_t>(s.gpu_capacity, trace::gpu::kMaxSamples)
                                : trace::gpu::kMaxSamples;
  uint64_t pending = s.gpu_pending_callbacks.load(std::memory_order_relaxed);
  while (pending < capacity) {
    if (s.gpu_pending_callbacks.compare_exchange_weak(pending, pending + 1u,
                                                      std::memory_order_acq_rel,
                                                      std::memory_order_relaxed)) {
      for (GpuLeaseEntry& entry : s.gpu_leases) {
        uint8_t free = 0u;
        if (!entry.state.compare_exchange_strong(free, 1u, std::memory_order_acq_rel,
                                                 std::memory_order_relaxed))
          continue;
        entry.generation.store(generation, std::memory_order_relaxed);
        entry.queue.store(queue_owner, std::memory_order_relaxed);
        entry.work.store(work_id, std::memory_order_relaxed);
        entry.commandBuffer.store(cb_id, std::memory_order_relaxed);
        entry.state.store(2u, std::memory_order_release);
        return generation;
      }
      s.gpu_pending_callbacks.fetch_sub(1u, std::memory_order_release);
      s.gpu_lost_capacity.fetch_add(1u, std::memory_order_relaxed);
      releaseWriter(s.admission_gate);
      return 0u;
    }
  }
  s.gpu_lost_capacity.fetch_add(1u, std::memory_order_relaxed);
  releaseWriter(s.admission_gate);
  return 0u;
}

void end_gpu_command_buffer(uint64_t generation, uint64_t queue_owner, uint64_t work_id,
                            uint64_t cb_id, double gpu_start_sec, double gpu_end_sec,
                            bool ok) noexcept {
  Session& s = session();
  if (!generation || generation != s.generation.load(std::memory_order_acquire)) {
    return;
  }
  GpuLeaseEntry* lease = nullptr;
  for (GpuLeaseEntry& candidate : s.gpu_leases) {
    if (candidate.state.load(std::memory_order_acquire) != 2u ||
        candidate.generation.load(std::memory_order_relaxed) != generation ||
        candidate.queue.load(std::memory_order_relaxed) != queue_owner ||
        candidate.work.load(std::memory_order_relaxed) != work_id ||
        candidate.commandBuffer.load(std::memory_order_relaxed) != cb_id)
      continue;
    uint8_t active = 2u;
    if (candidate.state.compare_exchange_strong(active, 3u, std::memory_order_acq_rel,
                                                std::memory_order_relaxed)) {
      if (candidate.generation.load(std::memory_order_relaxed) != generation ||
          candidate.queue.load(std::memory_order_relaxed) != queue_owner ||
          candidate.work.load(std::memory_order_relaxed) != work_id ||
          candidate.commandBuffer.load(std::memory_order_relaxed) != cb_id) {
        candidate.state.store(2u, std::memory_order_release);
        continue;
      }
      lease = &candidate;
      break;
    }
  }
  if (!lease) {
    // A duplicate can be delayed across rearm after the first generation check.
    // Attribute rejection only while holding admission for that generation.
    if (tryAcquireWriter(s.admission_gate, s.state.load(std::memory_order_acquire), generation)) {
      WriterLease writer{s.admission_gate};
      s.gpu_stale.fetch_add(1u, std::memory_order_relaxed);
    }
    return;
  }
  struct PendingRelease {
    Session& session;
    GpuLeaseEntry& lease;
    ~PendingRelease() {
      lease.state.store(0u, std::memory_order_release);
      session.gpu_pending_callbacks.fetch_sub(1u, std::memory_order_release);
      releaseWriter(session.admission_gate);
    }
  } release{s, *lease};
  TraceEvent completionDequeue{};
  completionDequeue.timestamp_ns = now_ns();
  completionDequeue.work_id = cb_id;
  completionDequeue.arg0 = queue_owner;
  completionDequeue.related_owner_id = queue_owner;
  completionDequeue.event_id = static_cast<uint16_t>(EventId::CompletionDequeue);
  completionDequeue.category = static_cast<uint8_t>(Category::Completion);
  completionDequeue.phase = static_cast<uint8_t>(Phase::Instant);
  (void)emit_batch_for_generation(std::span<const TraceEvent>(&completionDequeue, 1), generation,
                                  0u, false, true);
  if (!ok || !(gpu_start_sec > 0.0) || !(gpu_end_sec > gpu_start_sec)) {
    s.gpu_invalid.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  const long double startValue = static_cast<long double>(gpu_start_sec) * 1.0e9L;
  const long double endValue = static_cast<long double>(gpu_end_sec) * 1.0e9L;
  if (startValue > static_cast<long double>(UINT64_MAX) ||
      endValue > static_cast<long double>(UINT64_MAX)) {
    s.gpu_invalid.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  const uint64_t startNs = static_cast<uint64_t>(startValue);
  const uint64_t endNs = static_cast<uint64_t>(endValue);
  if (endNs <= startNs) {
    s.gpu_invalid.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  const uint64_t deviceGeneration = s.gpu_device_generation.load(std::memory_order_acquire);
  const uint64_t resolutionNs = clock_resolution_ns();
  TraceEvent pair[2]{};
  pair[0].timestamp_ns = startNs;
  pair[0].work_id = work_id;
  pair[0].scope_id = cb_id;
  pair[0].arg0 = cb_id;
  pair[0].related_owner_id = queue_owner;
  pair[0].device_generation = deviceGeneration;
  pair[0].lane_id = queue_owner;
  pair[0].source_timestamp = startNs;
  pair[0].source_clock_id = trace::gpu::kMachAbsoluteTimeClockId;
  pair[0].calibration_id = next_gpu_observation_id();
  pair[0].calibration_scale = 1.0;
  pair[0].calibration_offset = 0.0;
  pair[0].calibration_resolution_ns = resolutionNs;
  pair[0].calibration_source_first = startNs;
  pair[0].calibration_host_first_ns = startNs;
  pair[0].calibration_source_second = endNs;
  pair[0].calibration_host_second_ns = endNs;
  pair[0].calibration_valid_begin = startNs;
  pair[0].calibration_valid_end = endNs;
  pair[0].event_id = static_cast<uint16_t>(EventId::GpuCommandBufferBegin);
  pair[0].category = static_cast<uint8_t>(Category::Gpu);
  pair[0].phase = static_cast<uint8_t>(Phase::Begin);
  pair[1] = pair[0];
  pair[1].timestamp_ns = endNs;
  pair[1].source_timestamp = endNs;
  pair[1].event_id = static_cast<uint16_t>(EventId::GpuCommandBufferEnd);
  pair[1].phase = static_cast<uint8_t>(Phase::End);
  if (!emit_batch_for_generation(std::span<const TraceEvent>(pair, 2), generation, 0u, false,
                                true)) {
    s.gpu_lost_capacity.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  s.gpu_valid_samples.fetch_add(1u, std::memory_order_relaxed);
  s.gpu_calibrated_samples.fetch_add(1u, std::memory_order_relaxed);
}

void record_gpu_stage_boundary_sample(uint64_t generation, uint64_t queue_owner,
                                      uint64_t work_id, uint64_t cb_id, uint64_t stage_id,
                                      uint32_t stage_kind, uint64_t start_ticks,
                                      uint64_t end_ticks, bool ok,
                                      const trace::gpu::Calibration& calibration) noexcept {
  Session& s = session();
  if (!generation || generation != s.generation.load(std::memory_order_acquire)) {
    return;
  }
  bool admitted = false;
  for (const GpuLeaseEntry& lease : s.gpu_leases) {
    if (lease.state.load(std::memory_order_acquire) == 2u &&
        lease.generation.load(std::memory_order_relaxed) == generation &&
        lease.queue.load(std::memory_order_relaxed) == queue_owner &&
        lease.work.load(std::memory_order_relaxed) == work_id &&
        lease.commandBuffer.load(std::memory_order_relaxed) == cb_id &&
        lease.state.load(std::memory_order_acquire) == 2u) {
      admitted = true;
      break;
    }
  }
  if (!admitted) {
    if (tryAcquireWriter(s.admission_gate, s.state.load(std::memory_order_acquire), generation)) {
      WriterLease writer{s.admission_gate};
      s.gpu_stage_stale.fetch_add(1u, std::memory_order_relaxed);
    }
    return;
  }
  s.gpu_stage_samples.fetch_add(1u, std::memory_order_relaxed);
  if (!ok || !start_ticks || end_ticks <= start_ticks || !calibration.valid ||
      calibration.sourceClockId != trace::gpu::kMetalGpuCounterClockId ||
      calibration.hostClockId != trace::gpu::kMachAbsoluteTimeClockId ||
      start_ticks < calibration.validBegin || end_ticks > calibration.validEnd ||
      !std::isfinite(calibration.scale) || calibration.scale <= 0.0 ||
      !std::isfinite(calibration.offset)) {
    s.gpu_stage_invalid.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  const long double startMapped = static_cast<long double>(calibration.scale) * start_ticks +
                                  calibration.offset;
  const long double endMapped = static_cast<long double>(calibration.scale) * end_ticks +
                                calibration.offset;
  if (!(startMapped > 0.0L) || endMapped <= startMapped ||
      endMapped > static_cast<long double>(UINT64_MAX)) {
    s.gpu_stage_invalid.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  const uint64_t startNs = static_cast<uint64_t>(startMapped);
  const uint64_t endNs = static_cast<uint64_t>(endMapped);
  if (endNs <= startNs) {
    s.gpu_stage_invalid.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  TraceEvent pair[2]{};
  pair[0].timestamp_ns = startNs;
  pair[0].work_id = work_id;
  pair[0].scope_id = stage_id;
  pair[0].arg0 = cb_id;
  pair[0].arg1 = stage_kind;
  pair[0].related_owner_id = queue_owner;
  pair[0].device_generation = s.gpu_device_generation.load(std::memory_order_acquire);
  pair[0].lane_id = queue_owner;
  pair[0].source_timestamp = start_ticks;
  pair[0].source_clock_id = calibration.sourceClockId;
  pair[0].clock_frequency = calibration.sourceClockFrequency;
  pair[0].calibration_id = calibration.mappingId;
  pair[0].calibration_scale = calibration.scale;
  pair[0].calibration_offset = calibration.offset;
  pair[0].calibration_source_first = calibration.firstSourceObservation;
  pair[0].calibration_host_first_ns = calibration.firstHostObservationNs;
  pair[0].calibration_source_second = calibration.secondSourceObservation;
  pair[0].calibration_host_second_ns = calibration.secondHostObservationNs;
  pair[0].calibration_valid_begin = calibration.validBegin;
  pair[0].calibration_valid_end = calibration.validEnd;
  pair[0].calibration_resolution_ns = calibration.uncertaintyNs;
  pair[0].uncertainty_ns = calibration.uncertaintyNs;
  pair[0].event_id = static_cast<uint16_t>(EventId::GpuStageBegin);
  pair[0].category = static_cast<uint8_t>(Category::Gpu);
  pair[0].phase = static_cast<uint8_t>(Phase::Begin);
  pair[1] = pair[0];
  pair[1].timestamp_ns = endNs;
  pair[1].source_timestamp = end_ticks;
  pair[1].event_id = static_cast<uint16_t>(EventId::GpuStageEnd);
  pair[1].phase = static_cast<uint8_t>(Phase::End);
  if (!emit_batch_for_generation(std::span<const TraceEvent>(pair, 2), generation, 0u, false,
                                true)) {
    s.gpu_stage_lost_capacity.fetch_add(1u, std::memory_order_relaxed);
  } else {
    s.gpu_stage_resolved.fetch_add(1u, std::memory_order_relaxed);
  }
}

void record_gpu_command_buffer_sample(uint64_t queue_owner, uint64_t work_id, uint64_t cb_id,
                                      double gpu_start_sec, double gpu_end_sec,
                                      bool ok) noexcept {
  const uint64_t generation = begin_gpu_command_buffer(queue_owner, work_id, cb_id);
  if (generation)
    end_gpu_command_buffer(generation, queue_owner, work_id, cb_id, gpu_start_sec, gpu_end_sec,
                           ok);
}

void record_gpu_stage_boundary_sample(uint64_t queue_owner, uint64_t work_id, uint64_t cb_id,
                                      uint32_t stage_kind, uint64_t start_ticks,
                                      uint64_t end_ticks, bool ok) noexcept {
  (void)queue_owner;
  (void)work_id;
  (void)cb_id;
  (void)stage_kind;
  (void)start_ticks;
  (void)end_ticks;
  if (!ok || !gpu_enabled()) return;
  Session& s = session();
  const uint64_t generation = captureAdmissionGeneration(s.admission_gate);
  if (!generation) return;
  if (tryAcquireWriter(s.admission_gate, s.state.load(std::memory_order_acquire), generation)) {
    WriterLease writer{s.admission_gate};
    s.gpu_stage_invalid.fetch_add(1u, std::memory_order_relaxed);
  }
}

void counter(Category category, Metric metric, uint64_t value, uint64_t owner,
             uint64_t work) noexcept {
  if (value > static_cast<uint64_t>(INT64_MAX)) {
    record_loss(0);
    return;
  }
  TraceEvent ev{};
  ev.work_id = work;
  ev.arg0 = owner;
  ev.metric_value = value;
  ev.metric_id = static_cast<uint16_t>(metric);
  ev.event_id = static_cast<uint16_t>(EventId::Metric);
  ev.category = static_cast<uint8_t>(category);
  ev.phase = static_cast<uint8_t>(Phase::Counter);
  (void)emit(ev);
}

bool emit(const TraceEvent& input) noexcept {
  return emit_batch(std::span<const TraceEvent>(&input, 1));
}

bool emit_batch(std::span<const TraceEvent> inputs, uint64_t lossCount) noexcept {
  if (inputs.empty()) return true;
  Session& s = session();
  const uint64_t requestedGeneration = captureAdmissionGeneration(s.admission_gate);
  return requestedGeneration != 0 &&
         emit_batch_for_generation(inputs, requestedGeneration, lossCount);
}

bool emit_observation(const TraceEvent& event, uint64_t generation) noexcept {
  return emit_observations({&event, 1}, generation);
}

bool emit_observations(std::span<const TraceEvent> events, uint64_t generation) noexcept {
  return generation != 0 && emit_batch_for_generation(events, generation, 0, true);
}

uint64_t capture_generation() noexcept {
  return captureAdmissionGeneration(session().admission_gate);
}

bool emit_batch_captured(std::span<const TraceEvent> inputs, uint64_t generation,
                         uint64_t lossCount) noexcept {
  return generation != 0 && emit_batch_for_generation(inputs, generation, lossCount);
}

TraceScope::TraceScope(uint8_t category, uint16_t begin_event, uint16_t end_event,
                       uint64_t track_id, uint64_t work_id, uint64_t owner_id,
                       uint64_t related_owner_id) noexcept {
  if (!enabled()) return;
  Session& s = session();
  const uint64_t generation = captureAdmissionGeneration(s.admission_gate);
  if (!generation) return;
  uint32_t index = UINT32_MAX;
  const uint32_t start = scope_cursor.fetch_add(1, std::memory_order_relaxed);
  for (uint32_t attempt = 0; attempt < kMaxScopes; ++attempt) {
    const uint32_t candidate = (start + attempt) % kMaxScopes;
    uint8_t expected = 0;
    if (scope_entries[candidate].state.compare_exchange_strong(
            expected, 1, std::memory_order_acquire, std::memory_order_relaxed)) {
      index = candidate;
      break;
    }
  }
  if (index == UINT32_MAX) {
    record_loss_for_generation(generation, 1);
    return;
  }
  ScopeEntry& scope = scope_entries[index];
  uint64_t token = scope.token.fetch_add(1, std::memory_order_relaxed) + 1;
  if ((token & 0x0000ffffffffffffull) == 0) {
    token = scope.token.fetch_add(1, std::memory_order_relaxed) + 1;
  }
  scope.generation = generation;
  scope.track_id = track_id;
  scope.work_id = work_id;
  scope.owner_id = owner_id;
  scope.related_owner_id = related_owner_id;
  scope.end_event = end_event;
  scope.category = category;
  handle = ((token & 0x0000ffffffffffffull) << 16) | index;
  scope.state.store(2, std::memory_order_release);
  TraceEvent event{};
  event.timestamp_ns = now_ns();
  event.clock_id = 3;
  event.track_id = track_id;
  event.work_id = work_id;
  event.scope_id = handle;
  event.arg0 = owner_id;
  event.arg1 = related_owner_id;
  event.event_id = begin_event;
  event.category = category;
  event.phase = static_cast<uint8_t>(Phase::Begin);
  (void)emit_batch_for_generation(std::span<const TraceEvent>(&event, 1), generation);
}

TraceScope::TraceScope(TraceScope&& other) noexcept : handle(std::exchange(other.handle, 0)) {}

TraceScope& TraceScope::operator=(TraceScope&& other) noexcept {
  if (this != &other) {
    if (handle) end_scope(handle);
    handle = std::exchange(other.handle, 0);
  }
  return *this;
}

void end_scope(uint64_t handle) noexcept {
  if (!handle) return;
  const uint32_t index = static_cast<uint32_t>(handle & 0xffffu);
  const uint64_t token = handle >> 16;
  if (index >= kMaxScopes || token == 0) return;
  ScopeEntry& entry = scope_entries[index];
  uint8_t expected = 2;
  if (!entry.state.compare_exchange_strong(expected, 1, std::memory_order_acquire,
                                           std::memory_order_relaxed))
    return;
  const uint64_t currentToken = entry.token.load(std::memory_order_relaxed) & 0x0000ffffffffffffull;
  if (currentToken != token) {
    entry.state.store(2, std::memory_order_release);
    return;
  }
  ScopeEntry scope;
  scope.generation = entry.generation;
  scope.track_id = entry.track_id;
  scope.work_id = entry.work_id;
  scope.owner_id = entry.owner_id;
  scope.related_owner_id = entry.related_owner_id;
  scope.end_event = entry.end_event;
  scope.category = entry.category;
  const bool canEmit = enabled() && scope.generation == session().generation.load();
  if (!canEmit) {
    entry.state.store(0, std::memory_order_release);
    return;
  }
  TraceEvent event{};
  event.timestamp_ns = now_ns();
  event.clock_id = 3;
  event.track_id = scope.track_id;
  event.work_id = scope.work_id;
  event.scope_id = handle;
  event.arg0 = scope.owner_id;
  event.arg1 = scope.related_owner_id;
  event.event_id = scope.end_event;
  event.category = scope.category;
  event.phase = static_cast<uint8_t>(Phase::End);
  (void)emit_batch_for_generation(std::span<const TraceEvent>(&event, 1), scope.generation);
  entry.state.store(0, std::memory_order_release);
}

void record_loss(uint32_t, uint64_t count) noexcept {
  if (!count) return;
  record_loss_for_generation(capture_generation(), count);
}

namespace {

void record_loss_for_generation(uint64_t requestedGeneration, uint64_t count) noexcept {
  if (!count || !requestedGeneration) return;
  Session& s = session();
  if (!requestedGeneration) return;
  const TraceState state = s.state.load(std::memory_order_acquire);
  if (!tryAcquireWriter(s.admission_gate, state, requestedGeneration)) return;
  WriterLease writer{s.admission_gate};
  if (s.generation.load(std::memory_order_relaxed) == requestedGeneration &&
      !s.storage_sealed.load(std::memory_order_acquire))
    s.total_dropped.fetch_add(count, std::memory_order_relaxed);
}

}  // namespace

bool stop_and_finalize() noexcept {
  return stop_and_finalize(0);
}

bool stop_and_finalize(uint64_t expectedGeneration) noexcept {
  Session& s = session();
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(s.deadline_ms.load(std::memory_order_acquire));
  const uint64_t requested_generation =
      expectedGeneration ? expectedGeneration : s.generation.load(std::memory_order_acquire);
  std::unique_lock<std::mutex> lock(s.control, std::defer_lock);
  if (!lockDiagnosticBefore(lock, deadline)) {
    uint64_t pending = requested_generation << 2;
    s.outcome.compare_exchange_strong(pending, (requested_generation << 2) | 2,
                                      std::memory_order_acq_rel);
    return s.outcome.load(std::memory_order_acquire) == ((requested_generation << 2) | 1);
  }
  if (s.generation.load(std::memory_order_acquire) != requested_generation) return false;

  if (expectedGeneration && s.generation.load(std::memory_order_acquire) != expectedGeneration)
    return false;
  if (s.controller_done.load(std::memory_order_acquire))
    return s.state.load(std::memory_order_acquire) == TraceState::Sealed;
  const uint64_t stop_generation = s.generation.load(std::memory_order_acquire);
  // Registration under control prevents generation reuse while this caller
  // observes the outcome without reacquiring a potentially blocked mutex.
  s.stop_waiters.fetch_add(1, std::memory_order_acq_rel);
  struct StopWaiter {
    Session& session;
    ~StopWaiter() { session.stop_waiters.fetch_sub(1, std::memory_order_release); }
  } waiter{s};
  s.stop_requested.store(true, std::memory_order_release);
  lock.unlock();
  s.condition.notify_all();
  while ((s.outcome.load(std::memory_order_acquire) & 3) != 2 &&
         !s.controller_done.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  if (s.generation.load(std::memory_order_acquire) != stop_generation) return false;
  uint64_t pending = stop_generation << 2;
  s.outcome.compare_exchange_strong(pending, (stop_generation << 2) | 2, std::memory_order_acq_rel);
  return (s.outcome.load(std::memory_order_acquire) & 3) == 1;
}

}  // namespace dxmt9::tracing
