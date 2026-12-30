#pragma once

// @formal-binding: domain=tracing tla=formal/tla/tracing/TracingTriggerSidecar.tla

#include "trigger_policy.hpp"

#include <atomic>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace dxmt9::tracing {

// Fast-path relaxed atomic gate checked once at Present/hitch boundaries.
extern std::atomic<bool> traceTriggersActive;
inline bool triggers_active() noexcept {
  return traceTriggersActive.load(std::memory_order_relaxed);
}

using FlightDumpHook = bool (*)(const char* detail) noexcept;
using TriggerMetricsHook = void (*)(bool active) noexcept;

// Cold sink callbacks keep the trigger coordinator strictly below the AF_UNIX
// control server (Layer 2 -> Layer 3 inversion without upward includes).
struct ControlEventSink {
  void (*on_trigger_fired)(const TriggerFireRecord& fire) noexcept = nullptr;
  void (*on_capture_state_changed)(const char* state_name, uint64_t generation, bool collecting,
                                   uint32_t duration_ms, bool failed, const char* pftrace_path,
                                   const char* receipt_path) noexcept = nullptr;
  void (*on_hitch_observed)(uint8_t cause_code, uint64_t interval_ns, uint64_t frame_ordinal,
                            uint64_t host_monotonic_ns) noexcept = nullptr;
};

struct TriggerRuntimeSnapshot {
  bool triggers_active = false;
  uint64_t fire_count = 0u;
  bool has_last_fire = false;
  TriggerFireRecord last_fire{};
  uint64_t dispatch_drops = 0u;
  std::vector<TriggerRule> rules{};
  std::string capture_state{"Idle"};
  uint64_t capture_generation = 0u;
  uint32_t capture_duration_ms = 0u;
  ExternalCaptureState external_state = ExternalCaptureState::Idle;
  std::string hud_status{"IDLE"};
  std::string pftrace_path{};
  std::string receipt_path{};
};

// Cold registration hooks keep dxmt9/tracing strictly below dxmt9/perf in the domain DAG.
void register_flight_dump_hook(FlightDumpHook hook) noexcept;
void register_trigger_metrics_hook(TriggerMetricsHook hook) noexcept;
void register_control_event_sink(const ControlEventSink& sink) noexcept;
bool invoke_flight_dump_hook(const char* detail) noexcept;

// Registers this coordinator's callbacks with dxmt9_trace (idempotent).
void ensure_trigger_session_observers() noexcept;

void evaluate_present_triggers(const TriggerPresentSample& sample) noexcept;
void observe_present_hitch(uint8_t cause_code, uint64_t interval_ns,
                           uint64_t presented_ordinal = 0u) noexcept;

bool arm_runtime_triggers(std::span<const TriggerRule> rules) noexcept;
void disarm_runtime_triggers() noexcept;
bool fire_manual_trigger(uint32_t duration_ms, uint32_t post_trigger_ms, uint32_t actions,
                         const char* reason = nullptr) noexcept;

void set_external_capture_state(ExternalCaptureState state) noexcept;
void reset_trigger_state_for_test() noexcept;
void flush_trigger_dispatch_for_test() noexcept;
void shutdown_trigger_dispatch(bool permanent = false) noexcept;
void notify_capture_state_changed(const char* state_name, uint64_t generation, bool collecting,
                                  uint32_t duration_ms, bool failed,
                                  const char* pftrace_path = nullptr,
                                  const char* receipt_path = nullptr) noexcept;

HudTraceStatusSnapshot read_hud_trace_status() noexcept;
TriggerRuntimeSnapshot read_trigger_runtime_snapshot() noexcept;

}  // namespace dxmt9::tracing
