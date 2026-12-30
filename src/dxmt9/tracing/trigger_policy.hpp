#pragma once

// @formal-binding: domain=tracing lean=Dxmt9Semantics.TracingHresultSemantics tla=formal/tla/tracing/TracingTriggerSidecar.tla

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace dxmt9::tracing {

inline constexpr uint32_t kMaxTriggerRules = 8u;

enum class TriggerKind : uint8_t {
  Manual = 0,
  ElapsedMs = 1,
  FrameOrdinal = 2,
  GpuTimeMs = 3,
  PresentHitch = 4,
  MetricThreshold = 5,
};

enum class TriggerMetricField : uint16_t {
  None = 0,
  DrawCalls = 1,
  RenderPassBegin = 2,
  CommandBuffers = 3,
  PresentEncoded = 4,
  PresentAcquireWaitNs = 5,
  GpuCommandBufferTimeNs = 6,
  GpuCommandBufferErrors = 7,
  PipelineBuilds = 8,
  AsyncPresentHitches = 9,
};

enum class TriggerCompareMode : uint8_t {
  Gt = 0,
  Ge = 1,
  DeltaGt = 2,
  DeltaGe = 3,
  RefreshBudgetRatioGt = 4,
};

namespace trigger_action {
inline constexpr uint32_t kPerfettoStart = 1u << 0;
inline constexpr uint32_t kFlightDump = 1u << 1;
inline constexpr uint32_t kOsSignpost = 1u << 2;
inline constexpr uint32_t kControlEvent = 1u << 3;
inline constexpr uint32_t kAll = kPerfettoStart | kFlightDump | kOsSignpost | kControlEvent;
}  // namespace trigger_action

enum class ExternalCaptureState : uint8_t {
  Idle = 0,
  ArmedWindow = 1,
  Recording = 2,
  Saving = 3,
  Saved = 4,
  Error = 5,
};

// Unit contract for TriggerRule::threshold:
// - ElapsedMs: milliseconds since arm_rules()
// - FrameOrdinal: encoded Present ordinal
// - GpuTimeMs: microseconds for Gt/Ge; permille of refresh period for RefreshBudgetRatioGt
// - PresentHitch: cause bitmask (0 or 0xFF matches any non-None cause; else (1u << cause))
// - MetricThreshold: raw uint64_t count or nanoseconds
struct TriggerRule {
  uint32_t rule_id = 0u;
  TriggerKind kind = TriggerKind::Manual;
  TriggerMetricField metric_field = TriggerMetricField::None;
  TriggerCompareMode comparison_mode = TriggerCompareMode::Ge;
  uint64_t threshold = 0u;
  uint32_t consecutive_frames = 1u;
  uint32_t duration_ms = 5000u;
  uint32_t post_trigger_ms = 1000u;
  uint32_t cooldown_ms = 0u;
  uint32_t max_fires = 1u;
  uint32_t actions = trigger_action::kAll;
};

struct TriggerFireRecord {
  uint64_t fire_seq = 0u;
  uint32_t rule_id = 0u;
  TriggerKind kind = TriggerKind::Manual;
  uint8_t hitch_cause = 0u;
  uint64_t host_monotonic_ns = 0u;
  uint64_t frame_ordinal = 0u;
  uint64_t observed_value = 0u;
  uint64_t threshold_value = 0u;
  uint32_t process_id = 0u;
  uint32_t duration_ms = 0u;
  uint32_t post_trigger_ms = 0u;
  uint32_t actions = 0u;
};

struct TriggerPresentSample {
  uint64_t now_ns = 0u;
  uint64_t frame_ordinal = 0u;
  uint64_t cb_gpu_peak_ns = 0u;
  uint32_t refresh_hz = 60u;
  uint64_t draw_calls = 0u;
  uint64_t render_pass_begin = 0u;
  uint64_t command_buffers = 0u;
  uint64_t present_encoded = 0u;
  uint64_t present_acquire_wait_ns = 0u;
  uint64_t gpu_cb_time_ns = 0u;
  uint64_t gpu_cb_errors = 0u;
  uint64_t pipeline_builds = 0u;
  uint64_t async_present_hitches = 0u;
};

struct HudTraceStatusSnapshot {
  bool active = false;
  bool armed = false;
  bool collecting = false;
  ExternalCaptureState external_state = ExternalCaptureState::Idle;
  uint64_t fire_count = 0u;
  uint32_t duration_ms = 0u;
  uint64_t elapsed_collecting_ms = 0u;
  bool last_failed = false;
};

// Pure deterministic trigger predicate evaluator with fixed preallocated rule
// storage and zero OS, socket, or Perfetto dependencies.
class TriggerEvaluator {
public:
  TriggerEvaluator() noexcept = default;

  bool arm_rules(std::span<const TriggerRule> rules, uint64_t now_ns) noexcept;
  void disarm() noexcept;

  size_t rule_count() const noexcept { return rule_count_; }
  std::span<const TriggerRule> rules() const noexcept {
    return std::span<const TriggerRule>(rules_.data(), rule_count_);
  }

  size_t evaluate_present(const TriggerPresentSample& sample,
                          std::span<TriggerFireRecord> out_fires) noexcept;
  size_t evaluate_hitch(uint8_t hitch_cause, uint64_t interval_ns, uint64_t now_ns,
                        uint64_t frame_ordinal, std::span<TriggerFireRecord> out_fires) noexcept;
  bool fire_manual(uint64_t now_ns, uint64_t frame_ordinal, uint32_t duration_ms,
                   uint32_t post_trigger_ms, uint32_t actions,
                   TriggerFireRecord& out_fire) noexcept;

  uint64_t total_fires() const noexcept { return total_fires_; }
  bool has_armed_rules() const noexcept { return rule_count_ > 0u; }
  uint32_t process_id() const noexcept { return process_id_; }
  void set_process_id(uint32_t pid) noexcept { process_id_ = pid; }

private:
  struct RuleState {
    uint32_t streak = 0u;
    uint32_t fires = 0u;
    uint64_t last_fire_ns = 0u;
    bool has_last_hitch_ordinal = false;
    uint64_t last_hitch_ordinal = 0u;
  };

  static uint64_t read_metric(const TriggerPresentSample& sample,
                              TriggerMetricField field) noexcept;
  static bool compare_value(uint64_t observed, uint64_t threshold,
                            TriggerCompareMode mode) noexcept;
  bool can_fire_now(const TriggerRule& rule, const RuleState& state,
                    uint64_t now_ns) const noexcept;
  TriggerFireRecord make_fire(const TriggerRule& rule, uint8_t hitch_cause, uint64_t now_ns,
                              uint64_t frame_ordinal, uint64_t observed_value) noexcept;

  std::array<TriggerRule, kMaxTriggerRules> rules_{};
  std::array<RuleState, kMaxTriggerRules> states_{};
  size_t rule_count_ = 0u;
  uint64_t armed_at_ns_ = 0u;
  uint64_t next_fire_seq_ = 1u;
  uint64_t total_fires_ = 0u;
  uint32_t process_id_ = 0u;
  bool has_prev_sample_ = false;
  TriggerPresentSample prev_sample_{};
};

// Semicolon-separated rule syntax parsed cold without floating-point locale quirks.
bool parse_trigger_spec_string(std::string_view spec,
                               std::array<TriggerRule, kMaxTriggerRules>& out_rules,
                               size_t& out_count) noexcept;

bool parse_trigger_kind(std::string_view name, TriggerKind& out) noexcept;
bool parse_metric_field(std::string_view name, TriggerMetricField& out) noexcept;
bool parse_compare_mode(std::string_view name, TriggerCompareMode& out) noexcept;
bool parse_actions_mask(std::string_view text, uint32_t& out_mask) noexcept;
bool parse_external_state_name(std::string_view name, ExternalCaptureState& out) noexcept;

const char* trigger_kind_name(TriggerKind kind) noexcept;
const char* trigger_metric_name(TriggerMetricField field) noexcept;
const char* compare_mode_name(TriggerCompareMode mode) noexcept;
const char* external_capture_state_name(ExternalCaptureState state) noexcept;
std::string format_hud_trace_status(const HudTraceStatusSnapshot& snap);

}  // namespace dxmt9::tracing
