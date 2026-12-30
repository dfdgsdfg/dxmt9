#include "dxmt9_trace_internal.hpp"
#include "log/log.hpp"

namespace dxmt9::tracing {

using detail::assign_gpu_tracks;
using detail::category_name;
using detail::escape_json;
using detail::gpu_loss_total;
using detail::GpuLeaseEntry;
using detail::json_array;
using detail::kDeadlineMs;
using detail::kMaxBytes;
using detail::kMaxEvents;
using detail::kMaxThreads;
using detail::kReportScratchEvents;
using detail::kSdkDigest;
using detail::kSdkRevision;
using detail::native_tid;
using detail::publish_receipt;
using detail::Session;
using detail::sha256_file;
using detail::ThreadBuffer;
using detail::write_raw;

std::atomic<bool> traceEnabled{false};
std::atomic<bool> traceDetailEnabled{false};
std::atomic<uint64_t> traceOwnerRegistrationGeneration{0};

namespace {

std::atomic<CaptureStateObserver> capture_state_observer{nullptr};
std::atomic<TriggerSpecArmObserver> trigger_spec_arm_observer{nullptr};
struct ObserverDispatchState {
  std::mutex mutex;
  uint64_t last_emitted_seq = 0u;
  uint64_t last_observed_seq = 0u;
  const char* state_name = nullptr;
  uint64_t generation = 0u;
  bool collecting = false;
  uint32_t duration_ms = 0u;
  bool failed = false;
  std::string pftrace_path;
  std::string receipt_path;
};

ObserverDispatchState& observer_dispatch() {
  // Intentionally retained for process lifetime to match Session& session()
  // so atexit teardown cannot destroy synchronization state under exiting threads.
  static auto* instance = new ObserverDispatchState();
  return *instance;
}

uint64_t bump_state_seq(Session& s) noexcept {
  return s.state_seq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
}

void emit_capture_state_observer(uint64_t seq, const char* state_name, uint64_t generation,
                                 bool collecting, uint32_t duration_ms, bool failed,
                                 const char* pftrace_path = nullptr,
                                 const char* receipt_path = nullptr) noexcept {
  // Lock ordering invariant: never acquire s.control while holding observer_dispatch().mutex.
  ObserverDispatchState& disp = observer_dispatch();
  std::lock_guard<std::mutex> lock(disp.mutex);
  if (seq <= disp.last_observed_seq) return;
  disp.last_observed_seq = seq;
  disp.state_name = state_name;
  disp.generation = generation;
  disp.collecting = collecting;
  disp.duration_ms = duration_ms;
  disp.failed = failed;
  try {
    if (pftrace_path) {
      disp.pftrace_path = pftrace_path;
    } else {
      disp.pftrace_path.clear();
    }
    if (receipt_path) {
      disp.receipt_path = receipt_path;
    } else {
      disp.receipt_path.clear();
    }
  } catch (...) {
    disp.pftrace_path.clear();
    disp.receipt_path.clear();
  }
  auto obs = capture_state_observer.load(std::memory_order_acquire);
  if (!obs || seq <= disp.last_emitted_seq) return;
  disp.last_emitted_seq = seq;
  obs(state_name, generation, collecting, duration_ms, failed,
      disp.pftrace_path.empty() ? nullptr : disp.pftrace_path.c_str(),
      disp.receipt_path.empty() ? nullptr : disp.receipt_path.c_str());
}

void report_start_rejection(const char* reason, const char* detail = nullptr) noexcept {
  dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-tracing", "session start rejected: %s%s%s",
                    reason ? reason : "unknown reason", detail ? ": " : "", detail ? detail : "");
}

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

std::atomic<uint64_t> nextGpuObservationId{1};

Session& session() {
  // Intentionally retained for process lifetime so late writers cannot touch
  // destroyed diagnostic state during loader/process teardown.
  static Session* instance = new Session();
  return *instance;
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
      if (session.state.load(std::memory_order_acquire) != TraceState::Sealed ||
          !session.trigger_wait.load(std::memory_order_acquire) || detail::session_quarantined()) {
        disable_owner_registration();
      }
      session.condition.notify_all();
      publish_completion_proof(session);
    }
  } finalOwnerGuard{s};
  if (s.trigger_wait.load(std::memory_order_acquire) && !detail::session_quarantined()) {
    suspend_owner_registration_for_rearm();
  } else {
    disable_owner_registration();
  }
  s.stopped_ns = now_ns();
  s.decision_deadline_ns =
      s.stopped_ns + uint64_t(s.deadline_ms.load(std::memory_order_acquire)) * 1000000;
  s.gpu_active.store(false, std::memory_order_release);
  closeAdmission(s.admission_gate);
  s.state.store(TraceState::Closing, std::memory_order_release);
  emit_capture_state_observer(bump_state_seq(s), "Closing",
                              s.generation.load(std::memory_order_acquire), false, s.duration_ms,
                              false);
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
    emit_capture_state_observer(bump_state_seq(s), "Failed",
                                s.generation.load(std::memory_order_acquire), false, s.duration_ms,
                                true, s.pftrace_path.c_str(), s.receipt_path.c_str());
    publish_receipt(s, "incomplete", "incomplete", 0, 0, 0, false);
    return false;
  }
  if (s.gpu_required && !s.gpu_initialized) {
    s.state.store(TraceState::Failed, std::memory_order_release);
    emit_capture_state_observer(bump_state_seq(s), "Failed",
                                s.generation.load(std::memory_order_acquire), false, s.duration_ms,
                                true, s.pftrace_path.c_str(), s.receipt_path.c_str());
    publish_receipt(s, "incomplete", "incomplete", 0, 0, 0, false);
    return false;
  }
  if (s.asynchronous && !finish_async_drain(s, deadline)) {
    s.state.store(TraceState::Failed, std::memory_order_release);
    emit_capture_state_observer(bump_state_seq(s), "Failed",
                                s.generation.load(std::memory_order_acquire), false, s.duration_ms,
                                true, s.pftrace_path.c_str(), s.receipt_path.c_str());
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
      emit_capture_state_observer(
          bump_state_seq(s), "Failed", s.generation.load(std::memory_order_acquire), false,
          s.duration_ms, true, s.pftrace_path.c_str(), s.receipt_path.c_str());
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
    const bool waiting_unfired = s.trigger_wait.load(std::memory_order_acquire) &&
                                 !s.trigger_fired.load(std::memory_order_acquire) &&
                                 !s.capture_started;
    bool ok = s.capture_started && raw_ok && trace_ok && requiredCategoriesPresent &&
              s.total_dropped.load() == 0 && no_gpu_loss && no_sdk_loss;
    const char* receipt_status = ok ? "complete" : (waiting_unfired ? "not_fired" : "incomplete");
    // This receipt is a candidate until the independently hashed terminal proof
    // confirms the completion decision after its durable commit returned.
    const bool receipt_ok =
        publish_receipt(s, receipt_status, export_result.flush_complete ? "complete" : "incomplete",
                        export_result.lost_packets, export_result.overwritten_bytes,
                        export_result.discarded_chunks);
    const uint64_t completed = now_ns();
    s.completion_ns.store(completed, std::memory_order_release);
    ok = decideDiagnosticCompletion(s.outcome, ok, receipt_ok, completed, s.decision_deadline_ns,
                                    s.generation.load(std::memory_order_acquire));
    if (!ok || !s.trigger_wait.load(std::memory_order_acquire) || detail::session_quarantined()) {
      disable_owner_registration();
    }
    s.state.store(ok ? TraceState::Sealed : TraceState::Failed, std::memory_order_release);
    emit_capture_state_observer(bump_state_seq(s), ok ? "Sealed" : "Failed",
                                s.generation.load(std::memory_order_acquire), false, s.duration_ms,
                                !ok, s.pftrace_path.c_str(), s.receipt_path.c_str());
    s.condition.notify_all();
    return ok;
  } catch (...) {
    disable_owner_registration();
    s.state.store(TraceState::Failed, std::memory_order_release);
    emit_capture_state_observer(bump_state_seq(s), "Failed",
                                s.generation.load(std::memory_order_acquire), false, s.duration_ms,
                                true, s.pftrace_path.c_str(), s.receipt_path.c_str());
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
                               uint64_t lossCount = 0, bool requireMatchingCategory = false,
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

namespace {

struct InitialTriggerFire {
  bool fire_immediately = false;
  uint32_t duration_ms = 0u;
  uint64_t fire_seq = 0u;
  uint32_t rule_id = 0u;
  uint8_t kind = 0u;
};

bool prepare_and_start_impl(const TraceConfig& config, bool is_rearm,
                            const InitialTriggerFire& initial_fire = {}) noexcept {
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
    if (detail::session_quarantined()) {
      disable_owner_registration();
      report_start_rejection("session quarantined after timed-out Perfetto export");
      emit_capture_state_observer(bump_state_seq(s), "Quarantined",
                                  s.generation.load(std::memory_order_acquire), false,
                                  s.duration_ms, true);
      return false;
    }
    if (s.drain_worker.joinable()) s.drain_worker.join();
    s.state.store(TraceState::Preparing, std::memory_order_release);

    struct PreparationGuard {
      Session& session;
      ~PreparationGuard() {
        if (session.state.load(std::memory_order_acquire) == TraceState::Preparing) {
          disable_owner_registration();
          session.state.store(TraceState::Failed, std::memory_order_release);
        }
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
    auto parsedRes =
        parse_request(request_path, config.pftrace_path, config.receipt_path, config.raw_path);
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
    s.configured_control_socket = parsed.control_socket;
    s.pftrace_path = config.pftrace_path ? config.pftrace_path : parsed.pftrace_path;
    s.receipt_path = config.receipt_path ? config.receipt_path : parsed.receipt_path;
    s.raw_path = config.raw_path ? config.raw_path : parsed.raw_path;
    if (!is_rearm) {
      s.base_request_path = request_path;
      s.base_pftrace_path = s.pftrace_path;
      s.base_receipt_path = s.receipt_path;
      s.fire_attempt_counter = 0u;
    }
    s.trigger_wait.store(parsed.wait_for_trigger, std::memory_order_release);
    s.trigger_fired.store(false, std::memory_order_release);
    s.trigger_override_duration_ms = 0u;
    s.fired_trigger_seq = 0u;
    s.fired_trigger_rule_id = 0u;
    s.fired_trigger_kind = 0u;
    const std::string trigger_spec_to_arm =
        !is_rearm && !parsed.trigger_spec.empty() ? parsed.trigger_spec : std::string{};
    if (!is_rearm) {
      s.pending_trigger_spec = trigger_spec_to_arm;
    }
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
    if (is_rearm && s.attached_gpu_device != 0u && s.gpu_requested) {
      s.gpu_initialized = true;
      s.gpu_attach_attempted = true;
      s.gpu_device_generation.fetch_add(1u, std::memory_order_acq_rel);
      s.gpu_active.store(true, std::memory_order_release);
    } else {
      if (!is_rearm) {
        s.attached_gpu_device = 0u;
      }
      s.gpu_initialized = false;
      s.gpu_attach_attempted = false;
      s.gpu_active.store(false, std::memory_order_release);
    }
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
    if (is_rearm) {
      rebind_owners_to_generation(generation);
    } else {
      enable_owner_registration(generation);
    }

    s.state.store(TraceState::Armed, std::memory_order_release);
    if (initial_fire.fire_immediately && s.trigger_wait.load(std::memory_order_acquire)) {
      s.trigger_override_duration_ms = initial_fire.duration_ms;
      s.fired_trigger_seq = initial_fire.fire_seq;
      s.fired_trigger_rule_id = initial_fire.rule_id;
      s.fired_trigger_kind = initial_fire.kind;
      s.trigger_fired.store(true, std::memory_order_release);
    }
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
        bool should_collect = false;
        uint32_t effective_duration_ms = s.duration_ms;
        if (s.trigger_wait.load(std::memory_order_acquire)) {
          s.condition.wait(lock, [&] {
            return s.stop_requested.load(std::memory_order_acquire) ||
                   s.trigger_fired.load(std::memory_order_acquire);
          });
          should_collect = !s.stop_requested.load(std::memory_order_acquire) &&
                           s.trigger_fired.load(std::memory_order_acquire);
          if (s.trigger_override_duration_ms > 0u) {
            effective_duration_ms = std::min(s.trigger_override_duration_ms, 1'800'000u);
          }
        } else {
          s.condition.wait_for(lock, std::chrono::milliseconds(s.delay_ms),
                               [&] { return s.stop_requested.load(std::memory_order_acquire); });
          should_collect = !s.stop_requested.load(std::memory_order_acquire);
        }
        s.started_ns = now_ns();
        if (should_collect) {
          s.capture_started = true;
          s.state.store(TraceState::Collecting, std::memory_order_release);
          if (!openAdmission(s.admission_gate, generation)) {
            s.capture_started = false;
            lock.unlock();
            (void)finalize(s);
            return;
          }

          emit_capture_state_observer(bump_state_seq(s), "Collecting", generation, true,
                                      effective_duration_ms, false);
          traceDetailEnabled.store(detail_enabled, std::memory_order_relaxed);
          traceEnabled.store(true, std::memory_order_release);
          const auto collectionEnd =
              std::chrono::steady_clock::now() + std::chrono::milliseconds(effective_duration_ms);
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
    emit_capture_state_observer(bump_state_seq(s), "Armed", generation, false, s.duration_ms,
                                false);
    lock.unlock();
    if (!trigger_spec_to_arm.empty()) {
      if (auto obs = trigger_spec_arm_observer.load(std::memory_order_acquire)) {
        {
          std::lock_guard<std::mutex> clear_lock(s.control);
          if (s.pending_trigger_spec == trigger_spec_to_arm) {
            s.pending_trigger_spec.clear();
          }
        }
        obs(trigger_spec_to_arm);
      }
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

}  // namespace

bool prepare_and_start(const TraceConfig& config) noexcept {
  return prepare_and_start_impl(config, false);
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
  s.attached_gpu_device = device_handle;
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

uint64_t begin_gpu_command_buffer(uint64_t queue_owner, uint64_t work_id, uint64_t cb_id) noexcept {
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
    if (s.gpu_pending_callbacks.compare_exchange_weak(
            pending, pending + 1u, std::memory_order_acq_rel, std::memory_order_relaxed)) {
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

void record_gpu_stage_boundary_sample(uint64_t generation, uint64_t queue_owner, uint64_t work_id,
                                      uint64_t cb_id, uint64_t stage_id, uint32_t stage_kind,
                                      uint64_t start_ticks, uint64_t end_ticks, bool ok,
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
  const long double startMapped =
      static_cast<long double>(calibration.scale) * start_ticks + calibration.offset;
  const long double endMapped =
      static_cast<long double>(calibration.scale) * end_ticks + calibration.offset;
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

bool trigger_armed_session(uint32_t duration_ms, uint64_t fire_seq, uint32_t rule_id,
                           uint8_t kind) noexcept {
#if !DXMT9_HAS_PERFETTO
  (void)duration_ms;
  (void)fire_seq;
  (void)rule_id;
  (void)kind;
  return false;
#else
  Session& s = session();
  std::string base_req;
  std::string fire_pftrace;
  std::string fire_receipt;
  std::string fire_raw;
  {
    std::lock_guard<std::mutex> lock(s.control);
    const TraceState st = s.state.load(std::memory_order_acquire);
    if (st == TraceState::Armed) {
      if (!s.trigger_wait.load(std::memory_order_acquire)) {
        return false;
      }
      if (s.trigger_fired.exchange(true, std::memory_order_acq_rel)) {
        return false;
      }
      s.trigger_override_duration_ms = duration_ms;
      s.fired_trigger_seq = fire_seq;
      s.fired_trigger_rule_id = rule_id;
      s.fired_trigger_kind = kind;
      s.condition.notify_all();
      return true;
    }
    if (st != TraceState::Sealed || !s.trigger_wait.load(std::memory_order_acquire) ||
        s.base_request_path.empty() || detail::session_quarantined() ||
        !mayRearmDiagnostic(s.controller_done.load(std::memory_order_acquire),
                            s.drain_done.load(std::memory_order_acquire),
                            admissionWriters(s.admission_gate.load(std::memory_order_acquire)))) {
      if (detail::session_quarantined()) {
        disable_owner_registration();
        emit_capture_state_observer(bump_state_seq(s), "Quarantined",
                                    s.generation.load(std::memory_order_acquire), false,
                                    s.duration_ms, true);
      }
      return false;
    }
    const uint32_t idx = ++s.fire_attempt_counter;
    char suffix[32]{};
    std::snprintf(suffix, sizeof(suffix), ".fire-%03u", idx);
    auto with_suffix = [&](const std::string& base, const char* ext) {
      std::string stem = base;
      const size_t ext_len = std::strlen(ext);
      if (stem.size() >= ext_len && stem.compare(stem.size() - ext_len, ext_len, ext) == 0) {
        stem.resize(stem.size() - ext_len);
      }
      return stem + suffix + ext;
    };
    base_req = s.base_request_path;
    fire_pftrace = with_suffix(s.base_pftrace_path, ".pftrace");
    fire_receipt = with_suffix(s.base_receipt_path, ".json");
    fire_raw = fire_pftrace + ".raw.jsonl";
  }
  TraceConfig cfg{};
  cfg.request_path = base_req.c_str();
  cfg.pftrace_path = fire_pftrace.c_str();
  cfg.receipt_path = fire_receipt.c_str();
  cfg.raw_path = fire_raw.c_str();
  return prepare_and_start_impl(cfg, true,
                                InitialTriggerFire{true, duration_ms, fire_seq, rule_id, kind});
#endif
}

void register_capture_state_observer(CaptureStateObserver observer) noexcept {
  // Single lock under observer_dispatch().mutex (never acquires s.control)
  // eliminates torn snapshot reads and exchange-to-replay inversion windows.
  ObserverDispatchState& disp = observer_dispatch();
  std::lock_guard<std::mutex> obs_lock(disp.mutex);
  if (capture_state_observer.load(std::memory_order_acquire) == observer) return;
  capture_state_observer.store(observer, std::memory_order_release);
  disp.last_emitted_seq = 0u;
  if (!observer || disp.last_observed_seq == 0u || !disp.state_name) return;
  disp.last_emitted_seq = disp.last_observed_seq;
  observer(disp.state_name, disp.generation, disp.collecting, disp.duration_ms, disp.failed,
           disp.pftrace_path.empty() ? nullptr : disp.pftrace_path.c_str(),
           disp.receipt_path.empty() ? nullptr : disp.receipt_path.c_str());
}

std::string configured_control_socket_path() {
  Session& s = session();
  std::lock_guard<std::mutex> lock(s.control);
  return s.configured_control_socket;
}

void register_trigger_spec_arm_observer(TriggerSpecArmObserver observer) noexcept {
  const auto prev = trigger_spec_arm_observer.exchange(observer, std::memory_order_acq_rel);
  if (!observer || prev == observer) return;
  std::string pending;
  {
    Session& s = session();
    std::lock_guard<std::mutex> lock(s.control);
    if (s.state.load(std::memory_order_acquire) == TraceState::Armed &&
        !s.pending_trigger_spec.empty()) {
      pending = std::move(s.pending_trigger_spec);
      s.pending_trigger_spec.clear();
    }
  }
  if (!pending.empty()) {
    observer(pending);
  }
}

}  // namespace dxmt9::tracing
