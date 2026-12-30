#pragma once

#include <atomic>
#include <cstdint>
#include <span>
#include <string_view>

namespace dxmt9::trace::gpu {
struct Calibration;
}

namespace dxmt9::tracing {

// Event and track names are resolved on the control/export path. These numeric
// identifiers keep event storage POD and prevent borrowed strings crossing
// the observation boundary.
enum class Category : uint8_t {
  Import = 0,
  Replay,
  Queue,
  Encode,
  Wait,
  Submit,
  Completion,
  Pe,
  Gpu,
  Detail,
  Count,
};

enum class EventId : uint16_t {
  ImportBegin = 1,
  ImportEnd,
  ReplayBegin,
  ReplayEnd,
  QueuePublish,
  EncodeBegin,
  EncodeEnd,
  WaitBegin,
  WaitEnd,
  Submit,
  Completion,
  ReplayPublish,
  SubmitMember,
  CompletionDequeue,
  Retire,
  RawReady,
  DetailDraw,
  GpuCommandBufferBegin = 18,
  GpuCommandBufferEnd = 19,
  QueryPollBegin = 20,
  QueryPollEnd = 21,
  GpuStageBegin = 22,
  GpuStageEnd = 23,
  ReplayDispatchBegin = 24,
  ReplayDispatchEnd = 25,
  SubmitBegin = 26,
  PeChunkCommitBegin = 32,
  PeChunkCommitEnd = 33,
  PeClockCalibration = 34,
  Metric = 35,
  Diagnostic = 36,
  DiagnosticEndpoint = 37,
  RingWaitBegin = 38,
  RingWaitEnd = 39,
  UploadWaitBegin = 40,
  UploadWaitEnd = 41,
  PresentWaitBegin = 42,
  PresentWaitEnd = 43,
  WorkerWaitBegin = 44,
  WorkerWaitEnd = 45,
  ResourceWaitBegin = 46,
  ResourceWaitEnd = 47,
  DrainWaitBegin = 48,
  DrainWaitEnd = 49,
  DrawableWaitBegin = 50,
  DrawableWaitEnd = 51,
  PresentPreAcquireWaitBegin = 52,
  PresentPreAcquireWaitEnd = 53,
  PresentTokenWaitBegin = 54,
  PresentTokenWaitEnd = 55,
  OffscreenAcquireWaitBegin = 56,
  OffscreenAcquireWaitEnd = 57,
  PresentHitch = 58,
};

enum class Phase : uint8_t { Instant, Begin, End, Counter };

// Numeric metric IDs are append-only; names/units are resolved after capture.
enum class Metric : uint16_t {
  QueueReady = 1,
  QueueInflight,
  QueueCompleted,
  FrameDrawCalls,
  FrameCommandBuffers,
  FramePresentEncoded,
  FrameEncodeChunkElapsedNs,
  FrameEncodeDrawElapsedNs,
  NativeThreadCpuNs,
  WaitMutexAcquireElapsedNs,
  WaitBodyElapsedNs,
  SnapshotCount,
  SnapshotElapsedNs,
  SnapshotIdentity,
  DiagnosticValue,
};

struct TraceEvent {
  uint64_t timestamp_ns;
  uint64_t track_id;
  uint64_t work_id;
  uint64_t scope_id;
  uint64_t source_record;
  uint64_t arg0;
  uint64_t arg1;
  // A second owner identity for typed cross-component bindings. Keep this
  // separate from arg1, whose meaning remains event-specific.
  uint64_t related_owner_id;
  uint64_t device_generation;
  uint64_t lane_id;
  uint64_t process_id;
  uint64_t thread_id;
  uint64_t guest_process_id;
  uint64_t guest_thread_id;
  uint64_t process_create_time100ns;
  uint64_t thread_create_time100ns;
  uint64_t clock_frequency;
  uint64_t uncertainty_ns;
  uint64_t source_timestamp;
  uint64_t source_clock_id;
  uint64_t calibration_id;
  double calibration_scale;
  double calibration_offset;
  uint64_t calibration_source_first;
  uint64_t calibration_host_first_ns;
  uint64_t calibration_source_second;
  uint64_t calibration_host_second_ns;
  uint64_t calibration_valid_begin;
  uint64_t calibration_valid_end;
  uint64_t calibration_resolution_ns;
  uint64_t observation_record;
  uint16_t observation_kind;
  uint16_t observation_field;
  uint16_t observation_mode;
  uint16_t observation_stride;
  uint64_t metric_value;
  uint16_t metric_id;
  uint32_t clock_id;
  uint16_t event_id;
  uint8_t category;
  uint8_t phase;
  // Bounded copied diagnostic output; included in the configured byte budget.
  char diagnostic_schema[128];
  char diagnostic_payload[192];
  uint16_t diagnostic_part;
  uint16_t diagnostic_parts;
  // Encoding 4 is binary little-endian uint64 fields, including embedded NUL.
  uint16_t diagnostic_size;
};

struct TraceConfig {
  const char* request_path = nullptr;
  const char* receipt_path = nullptr;
  const char* raw_path = nullptr;
  const char* pftrace_path = nullptr;
};

void end_scope(uint64_t handle) noexcept;

struct TraceScope {
  uint64_t handle = 0;

  constexpr TraceScope() noexcept = default;
  TraceScope(uint8_t category, uint16_t begin_event, uint16_t end_event, uint64_t track_id,
             uint64_t work_id, uint64_t owner_id = 0, uint64_t related_owner_id = 0) noexcept;
  TraceScope(const TraceScope&) = delete;
  TraceScope& operator=(const TraceScope&) = delete;
  TraceScope(TraceScope&& other) noexcept;
  TraceScope& operator=(TraceScope&& other) noexcept;
  ~TraceScope() {
    if (handle) end_scope(handle);
  }
};

// This is the sole hot-path gate. It is false for every SDK-free or
// runtime-disabled build and becomes true only after a session is armed.
extern std::atomic<bool> traceEnabled;
extern std::atomic<bool> traceDetailEnabled;
extern std::atomic<uint64_t> traceOwnerRegistrationGeneration;
bool session_configured() noexcept;
inline bool enabled() noexcept {
  return traceEnabled.load(std::memory_order_relaxed);
}
inline bool enabled_detail() noexcept {
  return traceDetailEnabled.load(std::memory_order_relaxed);
}
uint64_t now_ns() noexcept;
uint64_t clock_resolution_ns() noexcept;
uint64_t native_thread_id() noexcept;

// Control-path only. Reads and validates DXMT9_TRACE_CONFIG if paths are null,
// allocates all event/track storage, and starts process-lifetime collection.
bool prepare_and_start(const TraceConfig& config = {}) noexcept;
bool initialize_from_environment() noexcept;

// Cold integration point called once the Unix-side Metal device is available.
// The opaque handle is borrowed and is consumed only on the control path.
bool attach_metal_device(uintptr_t device_handle) noexcept;

// Reserve a bounded callback lease when the command buffer is submitted. The
// matching end call releases it after all attached stage samples are recorded.
uint64_t begin_gpu_command_buffer(uint64_t queue_owner, uint64_t work_id, uint64_t cb_id) noexcept;
void end_gpu_command_buffer(uint64_t generation, uint64_t queue_owner, uint64_t work_id,
                            uint64_t cb_id, double gpu_start_sec, double gpu_end_sec,
                            bool ok) noexcept;
bool gpu_enabled() noexcept;
bool gpu_stage_enabled() noexcept;
uint64_t next_gpu_observation_id() noexcept;

// Metal 4 MTL4CounterHeap stage-boundary GPU timeline sample kinds.
enum class GpuStageKind : uint32_t {
  RenderPass = 1,
  BlitCompute = 2,
  AuxRenderPass = 3,
  FusedSubpass = 4,
};

// Metal 4 MTL4CounterHeap stage-boundary GPU timeline sample
// (RenderPass / BlitCompute / AuxRenderPass / FusedSubpass).
// Lock-free fast-path no-op when GPU tracing is inactive; emits paired
// GpuStageBegin/End events on kMetalGpuCounterClockId when active.
void record_gpu_stage_boundary_sample(uint64_t generation, uint64_t queue_owner, uint64_t work_id,
                                      uint64_t cb_id, uint64_t stage_id, uint32_t stage_kind,
                                      uint64_t start_ticks, uint64_t end_ticks, bool ok,
                                      const trace::gpu::Calibration& calibration) noexcept;

// Emission consumes only POD values. No SDK call, lock, bridge operation or
// heap allocation occurs here. Callers should first test enabled().
bool emit(const TraceEvent& event) noexcept;
// Caller gates with enabled(); fixed-size batch, original observation time.
void counter(Category category, Metric metric, uint64_t value, uint64_t owner = 0,
             uint64_t work = 0) noexcept;
bool emit_batch(std::span<const TraceEvent> events, uint64_t loss_count = 0) noexcept;
// Capture this token at the start of a bounded external handler, then use the
// captured form when appending so a delayed old handler cannot target a rearm.
uint64_t capture_generation() noexcept;
// Returns true only if this observation's category was selected and appended.
bool emit_observation(const TraceEvent& event, uint64_t generation) noexcept;
// One bounded snapshot is admitted atomically under one writer lease.
bool emit_observations(std::span<const TraceEvent> events, uint64_t generation) noexcept;
bool emit_batch_captured(std::span<const TraceEvent> events, uint64_t generation,
                         uint64_t loss_count = 0) noexcept;

// Control-path only. Closes admission, waits for admitted writers until the
// configured deadline, writes raw evidence and a native Perfetto trace, then
// publishes a candidate receipt and decides completion within the deadline.
// True means the decision is complete; offline qualification additionally
// requires the matching durable completion proof, whose I/O may still be pending.
bool stop_and_finalize() noexcept;
bool stop_and_finalize(uint64_t expected_generation) noexcept;
std::string configured_control_socket_path();
// Wakes an Armed trigger-waiting session (or rearms a Sealed multi-fire session
// with unique per-fire output paths when mayRearmDiagnostic permits).
bool trigger_armed_session(uint32_t duration_ms, uint64_t fire_seq, uint32_t rule_id,
                           uint8_t kind) noexcept;

// Cold observer registration hooks keep dxmt9_trace strictly below the trigger
// coordinator and control plane (no upward includes inside Layer 1).
using CaptureStateObserver = void (*)(const char* state_name, uint64_t generation, bool collecting,
                                      uint32_t duration_ms, bool failed, const char* pftrace_path,
                                      const char* receipt_path) noexcept;
using TriggerSpecArmObserver = void (*)(std::string_view trigger_spec) noexcept;
void register_capture_state_observer(CaptureStateObserver observer) noexcept;
void register_trigger_spec_arm_observer(TriggerSpecArmObserver observer) noexcept;

void record_loss(uint32_t reason, uint64_t count = 1) noexcept;

}  // namespace dxmt9::tracing
