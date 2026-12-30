#include "dxmt9_trace_triggers.hpp"
#include "dxmt9_trace.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <unistd.h>

#if defined(__APPLE__)
#include <os/log.h>
#include <os/signpost.h>
#endif

namespace dxmt9::tracing {

std::atomic<bool> traceTriggersActive{false};

namespace {

constexpr uint64_t kNsPerMs = 1'000'000ull;
constexpr uint64_t kHitchNotifyThrottleNs = 100'000'000ull;
constexpr size_t kAsyncDispatchQueueCap = 64u;

// File-scope atomics keep read_hud_trace_status() lock-free and avoid lazily
// allocating TriggerCoordinatorState when tracing is completely disabled.
std::atomic<bool> hudTraceTouched{false};
std::atomic<bool> hudCaptureArmed{false};
std::atomic<bool> hudCaptureCollecting{false};
std::atomic<bool> hudCaptureFailed{false};
std::atomic<ExternalCaptureState> hudExternalState{ExternalCaptureState::Idle};
std::atomic<uint64_t> hudCaptureDurationMs{0u};
std::atomic<uint64_t> hudCaptureStartedNs{0u};
std::atomic<uint64_t> hudFireCount{0u};

struct PendingDispatchItem {
  bool is_hitch = false;
  TriggerFireRecord fire{};
  uint8_t hitch_cause = 0u;
  uint64_t hitch_interval_ns = 0u;
  uint64_t hitch_frame = 0u;
  uint64_t hitch_ts = 0u;
};

void emit_trigger_signpost(const TriggerFireRecord& fire) noexcept {
#if defined(__APPLE__)
  static os_log_t log = os_log_create("com.dxmt9.tracing", "trigger");
  if (log && os_signpost_enabled(log)) {
    os_signpost_event_emit(log, OS_SIGNPOST_ID_EXCLUSIVE, "dxmt9_trigger_fired",
                           "seq=%llu rule=%u kind=%{public}s frame=%llu observed=%llu",
                           static_cast<unsigned long long>(fire.fire_seq), fire.rule_id,
                           trigger_kind_name(fire.kind),
                           static_cast<unsigned long long>(fire.frame_ordinal),
                           static_cast<unsigned long long>(fire.observed_value));
  }
#else
  (void)fire;
#endif
}

struct TriggerCoordinatorState {
  std::mutex state_mutex;
  TriggerEvaluator evaluator{};
  bool has_last_fire = false;
  TriggerFireRecord last_fire{};
  uint64_t last_frame_ordinal = 0u;
  uint64_t fallback_hitch_ordinal = 0u;
  uint64_t last_hitch_notify_ns = 0u;

  std::atomic<FlightDumpHook> flight_dump_hook{nullptr};
  std::atomic<TriggerMetricsHook> metrics_hook{nullptr};
  std::mutex sink_mutex;
  ControlEventSink event_sink{};

  std::atomic<ExternalCaptureState> external_state{ExternalCaptureState::Idle};
  std::atomic<bool> capture_armed{false};
  std::atomic<bool> capture_collecting{false};
  std::atomic<bool> capture_failed{false};
  std::atomic<uint64_t> capture_generation{0u};
  std::atomic<uint32_t> capture_duration_ms{0u};
  std::atomic<uint64_t> capture_started_ns{0u};

  std::mutex meta_mutex;
  std::string capture_state_name{"Idle"};
  std::string last_pftrace_path{};
  std::string last_receipt_path{};

  // Bounded Layer-2 async dispatch worker keeps heavy fire/hitch actions off
  // Present, Metal addPresentedHandler, and AF_UNIX poll() threads.
  std::mutex dispatch_mutex;
  std::condition_variable dispatch_cv;
  std::condition_variable dispatch_idle_cv;
  std::array<PendingDispatchItem, kAsyncDispatchQueueCap> dispatch_ring{};
  size_t dispatch_head = 0u;
  size_t dispatch_count = 0u;
  bool dispatch_running = false;
  bool dispatch_stop = false;
  bool dispatch_permanently_stopped = false;
  bool dispatch_busy = false;
  std::thread dispatch_thread;
  std::atomic<uint64_t> dispatch_drops{0u};
};

TriggerCoordinatorState& coordinator() {
  static TriggerCoordinatorState* state = new TriggerCoordinatorState();
  return *state;
}

void update_active_gate(TriggerCoordinatorState& st, bool has_rules) noexcept {
  traceTriggersActive.store(has_rules, std::memory_order_release);
  if (has_rules) {
    hudTraceTouched.store(true, std::memory_order_relaxed);
  }
  if (auto hook = st.metrics_hook.load(std::memory_order_acquire)) {
    hook(has_rules);
  }
}

ControlEventSink copy_event_sink(TriggerCoordinatorState& st) noexcept {
  std::lock_guard<std::mutex> lock(st.sink_mutex);
  return st.event_sink;
}

void dispatch_fire_actions_cold(TriggerCoordinatorState& st,
                                const TriggerFireRecord& fire) noexcept {
  if (fire.actions & trigger_action::kFlightDump) {
    if (auto hook = st.flight_dump_hook.load(std::memory_order_acquire)) {
      (void)hook(trigger_kind_name(fire.kind));
    }
  }
  if (fire.actions & trigger_action::kPerfettoStart) {
    (void)trigger_armed_session(fire.duration_ms, fire.fire_seq, fire.rule_id,
                                static_cast<uint8_t>(fire.kind));
  }
  if (fire.actions & trigger_action::kControlEvent) {
    const ControlEventSink sink = copy_event_sink(st);
    if (sink.on_trigger_fired) {
      sink.on_trigger_fired(fire);
    }
  }
}

void dispatch_worker_main(TriggerCoordinatorState& st) noexcept {
  for (;;) {
    PendingDispatchItem item{};
    {
      std::unique_lock<std::mutex> lock(st.dispatch_mutex);
      st.dispatch_cv.wait(lock, [&] { return st.dispatch_count > 0u || st.dispatch_stop; });
      if (st.dispatch_count == 0u && st.dispatch_stop) {
        st.dispatch_busy = false;
        st.dispatch_idle_cv.notify_all();
        return;
      }
      item = st.dispatch_ring[st.dispatch_head];
      st.dispatch_head = (st.dispatch_head + 1u) % kAsyncDispatchQueueCap;
      --st.dispatch_count;
      st.dispatch_busy = true;
    }
    if (item.is_hitch) {
      const ControlEventSink sink = copy_event_sink(st);
      if (sink.on_hitch_observed) {
        sink.on_hitch_observed(item.hitch_cause, item.hitch_interval_ns, item.hitch_frame,
                               item.hitch_ts);
      }
    } else {
      dispatch_fire_actions_cold(st, item.fire);
    }
    {
      std::lock_guard<std::mutex> lock(st.dispatch_mutex);
      st.dispatch_busy = false;
      if (st.dispatch_count == 0u) {
        st.dispatch_idle_cv.notify_all();
      }
    }
  }
}

void ensure_dispatch_worker_started(TriggerCoordinatorState& st) noexcept {
  std::lock_guard<std::mutex> lock(st.dispatch_mutex);
  if (st.dispatch_running || st.dispatch_permanently_stopped) return;
  st.dispatch_stop = false;
  st.dispatch_running = true;
  try {
    st.dispatch_thread = std::thread([&st] { dispatch_worker_main(st); });
  } catch (...) {
    st.dispatch_running = false;
  }
}

void enqueue_dispatch_item(TriggerCoordinatorState& st, const PendingDispatchItem& item) noexcept {
  bool need_notify = false;
  {
    std::lock_guard<std::mutex> lock(st.dispatch_mutex);
    if (!st.dispatch_running || st.dispatch_stop || st.dispatch_permanently_stopped) {
      st.dispatch_drops.fetch_add(1u, std::memory_order_relaxed);
      return;
    }
    if (st.dispatch_count >= kAsyncDispatchQueueCap) {
      st.dispatch_drops.fetch_add(1u, std::memory_order_relaxed);
      return;
    }
    const size_t tail = (st.dispatch_head + st.dispatch_count) % kAsyncDispatchQueueCap;
    st.dispatch_ring[tail] = item;
    ++st.dispatch_count;
    need_notify = true;
  }
  if (need_notify) {
    st.dispatch_cv.notify_one();
  }
}

void enqueue_fire_actions(TriggerCoordinatorState& st, const TriggerFireRecord& fire) noexcept {
  if (fire.actions & trigger_action::kOsSignpost) {
    emit_trigger_signpost(fire);
  }
  const uint32_t cold_mask =
      trigger_action::kFlightDump | trigger_action::kPerfettoStart | trigger_action::kControlEvent;
  if ((fire.actions & cold_mask) == 0u) return;
  PendingDispatchItem item{};
  item.is_hitch = false;
  item.fire = fire;
  enqueue_dispatch_item(st, item);
}

void on_session_trigger_spec(std::string_view trigger_spec) noexcept {
  std::array<TriggerRule, kMaxTriggerRules> parsed_rules{};
  size_t rule_count = 0u;
  if (parse_trigger_spec_string(trigger_spec, parsed_rules, rule_count)) {
    (void)arm_runtime_triggers(std::span<const TriggerRule>(parsed_rules.data(), rule_count));
  }
}

}  // namespace

void register_flight_dump_hook(FlightDumpHook hook) noexcept {
  coordinator().flight_dump_hook.store(hook, std::memory_order_release);
}

void register_trigger_metrics_hook(TriggerMetricsHook hook) noexcept {
  coordinator().metrics_hook.store(hook, std::memory_order_release);
}

void register_control_event_sink(const ControlEventSink& sink) noexcept {
  TriggerCoordinatorState& st = coordinator();
  std::lock_guard<std::mutex> lock(st.sink_mutex);
  st.event_sink = sink;
}

bool invoke_flight_dump_hook(const char* detail) noexcept {
  if (auto hook = coordinator().flight_dump_hook.load(std::memory_order_acquire)) {
    return hook(detail);
  }
  return false;
}

void ensure_trigger_session_observers() noexcept {
  register_capture_state_observer(&notify_capture_state_changed);
  register_trigger_spec_arm_observer(&on_session_trigger_spec);
}

void evaluate_present_triggers(const TriggerPresentSample& sample) noexcept {
  if (!triggers_active()) return;
  TriggerCoordinatorState& st = coordinator();
  std::array<TriggerFireRecord, kMaxTriggerRules> fires{};
  size_t count = 0u;
  uint64_t total_fires = 0u;
  {
    std::lock_guard<std::mutex> lock(st.state_mutex);
    st.last_frame_ordinal = sample.frame_ordinal;
    count = st.evaluator.evaluate_present(sample, fires);
    if (count > 0u) {
      st.has_last_fire = true;
      st.last_fire = fires[count - 1u];
      total_fires = st.evaluator.total_fires();
    }
  }
  if (count > 0u) {
    hudFireCount.store(total_fires, std::memory_order_relaxed);
    hudTraceTouched.store(true, std::memory_order_relaxed);
  }
  for (size_t i = 0u; i < count; ++i) {
    enqueue_fire_actions(st, fires[i]);
  }
}

void observe_present_hitch(uint8_t cause_code, uint64_t interval_ns,
                           uint64_t presented_ordinal) noexcept {
  if (!triggers_active() || cause_code == 0u) return;
  TriggerCoordinatorState& st = coordinator();
  const uint64_t ts = now_ns();
  std::array<TriggerFireRecord, kMaxTriggerRules> fires{};
  size_t count = 0u;
  uint64_t frame_ordinal = 0u;
  uint64_t total_fires = 0u;
  bool emit_hitch_event = false;
  {
    std::lock_guard<std::mutex> lock(st.state_mutex);
    frame_ordinal =
        presented_ordinal != 0u
            ? presented_ordinal
            : (st.last_frame_ordinal != 0u ? st.last_frame_ordinal : ++st.fallback_hitch_ordinal);
    count = st.evaluator.evaluate_hitch(cause_code, interval_ns, ts, frame_ordinal, fires);
    if (count > 0u) {
      st.has_last_fire = true;
      st.last_fire = fires[count - 1u];
      total_fires = st.evaluator.total_fires();
    }
    if (st.last_hitch_notify_ns == 0u ||
        (ts >= st.last_hitch_notify_ns && ts - st.last_hitch_notify_ns >= kHitchNotifyThrottleNs)) {
      st.last_hitch_notify_ns = ts;
      emit_hitch_event = true;
    }
  }
  if (count > 0u) {
    hudFireCount.store(total_fires, std::memory_order_relaxed);
    hudTraceTouched.store(true, std::memory_order_relaxed);
  }
  if (emit_hitch_event) {
    PendingDispatchItem item{};
    item.is_hitch = true;
    item.hitch_cause = cause_code;
    item.hitch_interval_ns = interval_ns;
    item.hitch_frame = frame_ordinal;
    item.hitch_ts = ts;
    enqueue_dispatch_item(st, item);
  }
  for (size_t i = 0u; i < count; ++i) {
    enqueue_fire_actions(st, fires[i]);
  }
}

bool arm_runtime_triggers(std::span<const TriggerRule> rules) noexcept {
  ensure_trigger_session_observers();
  TriggerCoordinatorState& st = coordinator();
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(st.state_mutex);
    st.evaluator.set_process_id(static_cast<uint32_t>(::getpid()));
    ok = st.evaluator.arm_rules(rules, now_ns());
  }
  if (ok) {
    ensure_dispatch_worker_started(st);
    update_active_gate(st, true);
  }
  return ok;
}

void disarm_runtime_triggers() noexcept {
  TriggerCoordinatorState& st = coordinator();
  {
    std::lock_guard<std::mutex> lock(st.state_mutex);
    st.evaluator.disarm();
  }
  update_active_gate(st, false);
}

bool fire_manual_trigger(uint32_t duration_ms, uint32_t post_trigger_ms, uint32_t actions,
                         const char* reason) noexcept {
  (void)reason;
  ensure_trigger_session_observers();
  TriggerCoordinatorState& st = coordinator();
  TriggerFireRecord fire{};
  uint64_t total_fires = 0u;
  {
    std::lock_guard<std::mutex> lock(st.state_mutex);
    st.evaluator.set_process_id(static_cast<uint32_t>(::getpid()));
    if (!st.evaluator.fire_manual(now_ns(), st.last_frame_ordinal, duration_ms, post_trigger_ms,
                                  actions, fire)) {
      return false;
    }
    st.has_last_fire = true;
    st.last_fire = fire;
    total_fires = st.evaluator.total_fires();
  }
  hudFireCount.store(total_fires, std::memory_order_relaxed);
  hudTraceTouched.store(true, std::memory_order_relaxed);
  ensure_dispatch_worker_started(st);
  enqueue_fire_actions(st, fire);
  return true;
}

void flush_trigger_dispatch_for_test() noexcept {
  if (!hudTraceTouched.load(std::memory_order_acquire)) return;
  TriggerCoordinatorState& st = coordinator();
  std::unique_lock<std::mutex> lock(st.dispatch_mutex);
  st.dispatch_idle_cv.wait(lock, [&] { return st.dispatch_count == 0u && !st.dispatch_busy; });
}

void shutdown_trigger_dispatch(bool permanent) noexcept {
  if (!permanent && !hudTraceTouched.load(std::memory_order_acquire)) return;
  TriggerCoordinatorState& st = coordinator();
  std::thread to_join;
  {
    std::lock_guard<std::mutex> lock(st.dispatch_mutex);
    if (permanent) {
      st.dispatch_permanently_stopped = true;
      st.dispatch_head = 0u;
      st.dispatch_count = 0u;
    }
    if (!st.dispatch_running || st.dispatch_stop) return;
    st.dispatch_stop = true;
    to_join = std::move(st.dispatch_thread);
  }
  st.dispatch_cv.notify_all();
  if (to_join.joinable()) to_join.join();
  {
    std::lock_guard<std::mutex> lock(st.dispatch_mutex);
    st.dispatch_running = false;
    st.dispatch_stop = false;
    st.dispatch_head = 0u;
    st.dispatch_count = 0u;
    st.dispatch_busy = false;
  }
}

void set_external_capture_state(ExternalCaptureState state) noexcept {
  hudExternalState.store(state, std::memory_order_release);
  if (state != ExternalCaptureState::Idle) {
    hudTraceTouched.store(true, std::memory_order_relaxed);
  }
  coordinator().external_state.store(state, std::memory_order_release);
}

void reset_trigger_state_for_test() noexcept {
  disarm_runtime_triggers();
  flush_trigger_dispatch_for_test();
  shutdown_trigger_dispatch(false);
  TriggerCoordinatorState& st = coordinator();
  {
    std::lock_guard<std::mutex> lock(st.dispatch_mutex);
    st.dispatch_permanently_stopped = false;
    st.dispatch_drops.store(0u, std::memory_order_relaxed);
  }
  st.external_state.store(ExternalCaptureState::Idle, std::memory_order_release);
  st.capture_armed.store(false, std::memory_order_release);
  st.capture_collecting.store(false, std::memory_order_release);
  st.capture_failed.store(false, std::memory_order_release);
  hudExternalState.store(ExternalCaptureState::Idle, std::memory_order_release);
  hudCaptureArmed.store(false, std::memory_order_release);
  hudCaptureCollecting.store(false, std::memory_order_release);
  hudCaptureFailed.store(false, std::memory_order_release);
  hudCaptureDurationMs.store(0u, std::memory_order_release);
  hudCaptureStartedNs.store(0u, std::memory_order_release);
  hudFireCount.store(0u, std::memory_order_release);
  hudTraceTouched.store(false, std::memory_order_release);
}

void notify_capture_state_changed(const char* state_name, uint64_t generation, bool collecting,
                                  uint32_t duration_ms, bool failed, const char* pftrace_path,
                                  const char* receipt_path) noexcept {
  TriggerCoordinatorState& st = coordinator();
  const bool armed = state_name && std::strcmp(state_name, "Armed") == 0;
  if (collecting) {
    const uint64_t start = now_ns();
    st.capture_started_ns.store(start, std::memory_order_release);
    hudCaptureStartedNs.store(start, std::memory_order_release);
  }
  st.capture_armed.store(armed, std::memory_order_release);
  st.capture_failed.store(failed, std::memory_order_release);
  st.capture_generation.store(generation, std::memory_order_release);
  st.capture_duration_ms.store(duration_ms, std::memory_order_release);
  hudCaptureArmed.store(armed, std::memory_order_release);
  hudCaptureFailed.store(failed, std::memory_order_release);
  hudCaptureDurationMs.store(duration_ms, std::memory_order_release);
  // Publish collecting last with release ordering so HUD readers observing
  // collecting=true with acquire ordering always see the matching start timestamp.
  st.capture_collecting.store(collecting, std::memory_order_release);
  hudCaptureCollecting.store(collecting, std::memory_order_release);
  hudTraceTouched.store(true, std::memory_order_relaxed);
  try {
    std::lock_guard<std::mutex> lock(st.meta_mutex);
    st.capture_state_name = state_name ? state_name : "Unknown";
    if (pftrace_path) st.last_pftrace_path = pftrace_path;
    if (receipt_path) st.last_receipt_path = receipt_path;
  } catch (...) {
    // Metadata updates are diagnostic-only.
  }
  const ControlEventSink sink = copy_event_sink(st);
  if (sink.on_capture_state_changed) {
    sink.on_capture_state_changed(state_name, generation, collecting, duration_ms, failed,
                                  pftrace_path, receipt_path);
  }
}

HudTraceStatusSnapshot read_hud_trace_status() noexcept {
  HudTraceStatusSnapshot snap{};
  if (!hudTraceTouched.load(std::memory_order_relaxed) && !triggers_active()) {
    return snap;
  }
  snap.armed = triggers_active() || hudCaptureArmed.load(std::memory_order_relaxed);
  snap.collecting = hudCaptureCollecting.load(std::memory_order_acquire);
  snap.external_state = hudExternalState.load(std::memory_order_relaxed);
  snap.last_failed = hudCaptureFailed.load(std::memory_order_relaxed);
  snap.duration_ms = static_cast<uint32_t>(hudCaptureDurationMs.load(std::memory_order_relaxed));
  if (snap.collecting) {
    const uint64_t started = hudCaptureStartedNs.load(std::memory_order_acquire);
    const uint64_t now = now_ns();
    snap.elapsed_collecting_ms = (started > 0u && now >= started) ? (now - started) / kNsPerMs : 0u;
  }
  snap.fire_count = hudFireCount.load(std::memory_order_relaxed);
  snap.active = snap.armed || snap.collecting || snap.last_failed ||
                snap.external_state != ExternalCaptureState::Idle || snap.fire_count > 0u;
  return snap;
}

TriggerRuntimeSnapshot read_trigger_runtime_snapshot() noexcept {
  TriggerCoordinatorState& st = coordinator();
  TriggerRuntimeSnapshot snap{};
  snap.triggers_active = triggers_active();
  snap.dispatch_drops = st.dispatch_drops.load(std::memory_order_relaxed);
  snap.external_state = st.external_state.load(std::memory_order_relaxed);
  snap.capture_generation = st.capture_generation.load(std::memory_order_relaxed);
  snap.capture_duration_ms = st.capture_duration_ms.load(std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(st.state_mutex);
    const auto span = st.evaluator.rules();
    snap.rules.assign(span.begin(), span.end());
    snap.fire_count = st.evaluator.total_fires();
    snap.has_last_fire = st.has_last_fire;
    snap.last_fire = st.last_fire;
  }
  {
    std::lock_guard<std::mutex> lock(st.meta_mutex);
    snap.capture_state = st.capture_state_name;
    snap.pftrace_path = st.last_pftrace_path;
    snap.receipt_path = st.last_receipt_path;
  }
  snap.hud_status = format_hud_trace_status(read_hud_trace_status());
  return snap;
}

}  // namespace dxmt9::tracing
