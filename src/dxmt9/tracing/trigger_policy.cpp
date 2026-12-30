#include "trigger_policy.hpp"

#include <cctype>
#include <cstdio>
#include <limits>

namespace dxmt9::tracing {

namespace {

constexpr uint64_t kNsPerMs = 1'000'000ull;

std::string trim_ascii(std::string_view sv) {
  size_t begin = 0u;
  size_t end = sv.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(sv[begin])))
    ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(sv[end - 1u])))
    --end;
  return std::string(sv.substr(begin, end - begin));
}

std::string to_lower_ascii(std::string_view sv) {
  std::string out(sv);
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

bool parse_u64_strict(std::string_view sv, uint64_t& out) noexcept {
  if (sv.empty()) return false;
  uint64_t value = 0u;
  for (char c : sv) {
    if (c < '0' || c > '9') return false;
    const uint64_t digit = static_cast<uint64_t>(c - '0');
    if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10u) return false;
    value = value * 10u + digit;
  }
  out = value;
  return true;
}

bool parse_u32_strict(std::string_view sv, uint32_t& out) noexcept {
  uint64_t value = 0u;
  if (!parse_u64_strict(sv, value) || value > std::numeric_limits<uint32_t>::max()) return false;
  out = static_cast<uint32_t>(value);
  return true;
}

// Locale-independent exact decimal parser (e.g. "16.7" with scale=1000 -> 16700).
bool parse_decimal_scaled(std::string_view sv, uint64_t scale, uint64_t& out) noexcept {
  if (sv.empty()) return false;
  const size_t dot = sv.find('.');
  if (dot == std::string_view::npos) {
    uint64_t whole = 0u;
    if (!parse_u64_strict(sv, whole) || whole > std::numeric_limits<uint64_t>::max() / scale) {
      return false;
    }
    out = whole * scale;
    return true;
  }
  const std::string_view int_part = sv.substr(0u, dot);
  const std::string_view frac_part = sv.substr(dot + 1u);
  if (int_part.empty() || frac_part.empty() || frac_part.find('.') != std::string_view::npos) {
    return false;
  }
  uint64_t whole = 0u;
  if (!parse_u64_strict(int_part, whole) || whole > std::numeric_limits<uint64_t>::max() / scale) {
    return false;
  }
  uint64_t frac_scaled = 0u;
  uint64_t div = scale;
  for (char c : frac_part) {
    if (c < '0' || c > '9') return false;
    if (div >= 10u) {
      div /= 10u;
      frac_scaled += static_cast<uint64_t>(c - '0') * div;
    }
  }
  const uint64_t base = whole * scale;
  if (base > std::numeric_limits<uint64_t>::max() - frac_scaled) return false;
  out = base + frac_scaled;
  return true;
}

bool parse_hitch_cause_mask(std::string_view cause, uint64_t& out_mask) noexcept {
  if (cause == "any" || cause.empty()) {
    out_mask = 0xFFu;
  } else if (cause == "pso_compile") {
    out_mask = 1u << 1;
  } else if (cause == "gpu_bound") {
    out_mask = 1u << 2;
  } else if (cause == "cpu_starved") {
    out_mask = 1u << 3;
  } else if (cause == "compositor_miss") {
    out_mask = 1u << 4;
  } else if (cause == "drawable_nil") {
    out_mask = 1u << 5;
  } else {
    return false;
  }
  return true;
}

}  // namespace

uint64_t TriggerEvaluator::read_metric(const TriggerPresentSample& sample,
                                       TriggerMetricField field) noexcept {
  switch (field) {
    case TriggerMetricField::DrawCalls:
      return sample.draw_calls;
    case TriggerMetricField::RenderPassBegin:
      return sample.render_pass_begin;
    case TriggerMetricField::CommandBuffers:
      return sample.command_buffers;
    case TriggerMetricField::PresentEncoded:
      return sample.present_encoded;
    case TriggerMetricField::PresentAcquireWaitNs:
      return sample.present_acquire_wait_ns;
    case TriggerMetricField::GpuCommandBufferTimeNs:
      return sample.gpu_cb_time_ns;
    case TriggerMetricField::GpuCommandBufferErrors:
      return sample.gpu_cb_errors;
    case TriggerMetricField::PipelineBuilds:
      return sample.pipeline_builds;
    case TriggerMetricField::AsyncPresentHitches:
      return sample.async_present_hitches;
    case TriggerMetricField::None:
      return 0u;
  }
  return 0u;
}

bool TriggerEvaluator::compare_value(uint64_t observed, uint64_t threshold,
                                     TriggerCompareMode mode) noexcept {
  switch (mode) {
    case TriggerCompareMode::Gt:
    case TriggerCompareMode::DeltaGt:
    case TriggerCompareMode::RefreshBudgetRatioGt:
      return observed > threshold;
    case TriggerCompareMode::Ge:
    case TriggerCompareMode::DeltaGe:
      return observed >= threshold;
  }
  return false;
}

bool TriggerEvaluator::can_fire_now(const TriggerRule& rule, const RuleState& state,
                                    uint64_t now_ns) const noexcept {
  if (state.fires >= rule.max_fires) return false;
  if (state.fires > 0u && rule.cooldown_ms > 0u) {
    const uint64_t cooldown_ns = static_cast<uint64_t>(rule.cooldown_ms) * kNsPerMs;
    if (now_ns < state.last_fire_ns || (now_ns - state.last_fire_ns) < cooldown_ns) {
      return false;
    }
  }
  return true;
}

TriggerFireRecord TriggerEvaluator::make_fire(const TriggerRule& rule, uint8_t hitch_cause,
                                              uint64_t now_ns, uint64_t frame_ordinal,
                                              uint64_t observed_value) noexcept {
  TriggerFireRecord fire{};
  fire.fire_seq = next_fire_seq_++;
  fire.rule_id = rule.rule_id;
  fire.kind = rule.kind;
  fire.hitch_cause = hitch_cause;
  fire.host_monotonic_ns = now_ns;
  fire.frame_ordinal = frame_ordinal;
  fire.observed_value = observed_value;
  fire.threshold_value = rule.threshold;
  fire.process_id = process_id_;
  fire.duration_ms = rule.duration_ms;
  fire.post_trigger_ms = rule.post_trigger_ms;
  fire.actions = rule.actions;
  ++total_fires_;
  return fire;
}

bool TriggerEvaluator::arm_rules(std::span<const TriggerRule> rules, uint64_t now_ns) noexcept {
  if (rules.empty() || rules.size() > kMaxTriggerRules) return false;
  rule_count_ = rules.size();
  for (size_t i = 0u; i < rule_count_; ++i) {
    TriggerRule r = rules[i];
    if (r.rule_id == 0u) r.rule_id = static_cast<uint32_t>(i + 1u);
    if (r.consecutive_frames == 0u) r.consecutive_frames = 1u;
    if (r.max_fires == 0u) r.max_fires = 1u;
    if (r.actions == 0u) r.actions = trigger_action::kAll;
    rules_[i] = r;
    states_[i] = {};
  }
  armed_at_ns_ = now_ns;
  has_prev_sample_ = false;
  prev_sample_ = {};
  return true;
}

void TriggerEvaluator::disarm() noexcept {
  rule_count_ = 0u;
  states_ = {};
  has_prev_sample_ = false;
  prev_sample_ = {};
}

size_t TriggerEvaluator::evaluate_present(const TriggerPresentSample& sample,
                                          std::span<TriggerFireRecord> out_fires) noexcept {
  size_t fired = 0u;
  const uint32_t hz = sample.refresh_hz > 0u ? sample.refresh_hz : 60u;
  const uint64_t budget_ns = 1'000'000'000ull / hz;
  for (size_t i = 0u; i < rule_count_; ++i) {
    const TriggerRule& rule = rules_[i];
    RuleState& state = states_[i];
    if (rule.kind == TriggerKind::Manual) continue;
    if (rule.kind == TriggerKind::PresentHitch) {
      if (!state.hitch_seen_since_present) {
        state.streak = 0u;
      }
      state.hitch_seen_since_present = false;
      continue;
    }
    if (!can_fire_now(rule, state, sample.now_ns)) {
      state.streak = 0u;
      continue;
    }
    bool matched = false;
    uint64_t observed = 0u;
    switch (rule.kind) {
      case TriggerKind::ElapsedMs: {
        const uint64_t elapsed_ns =
            sample.now_ns >= armed_at_ns_ ? (sample.now_ns - armed_at_ns_) : 0u;
        observed = elapsed_ns / kNsPerMs;
        matched = compare_value(observed, rule.threshold, rule.comparison_mode);
        break;
      }
      case TriggerKind::FrameOrdinal:
        observed = sample.frame_ordinal;
        matched = compare_value(observed, rule.threshold, rule.comparison_mode);
        break;
      case TriggerKind::GpuTimeMs:
        if (rule.comparison_mode == TriggerCompareMode::RefreshBudgetRatioGt) {
          const __uint128_t lhs = static_cast<__uint128_t>(sample.cb_gpu_peak_ns) * 1000u;
          const __uint128_t rhs = static_cast<__uint128_t>(budget_ns) * rule.threshold;
          observed = budget_ns > 0u ? static_cast<uint64_t>(lhs / budget_ns) : 0u;
          matched = lhs > rhs;
        } else {
          observed = sample.cb_gpu_peak_ns / 1000ull;
          matched = compare_value(observed, rule.threshold, rule.comparison_mode);
        }
        break;
      case TriggerKind::MetricThreshold: {
        const bool is_delta = rule.comparison_mode == TriggerCompareMode::DeltaGt ||
                              rule.comparison_mode == TriggerCompareMode::DeltaGe;
        const uint64_t curr = read_metric(sample, rule.metric_field);
        if (is_delta) {
          if (!has_prev_sample_) {
            matched = false;
            observed = 0u;
            break;
          }
          const uint64_t prev = read_metric(prev_sample_, rule.metric_field);
          observed = curr >= prev ? (curr - prev) : 0u;
        } else {
          observed = curr;
        }
        matched = compare_value(observed, rule.threshold, rule.comparison_mode);
        break;
      }
      case TriggerKind::Manual:
      case TriggerKind::PresentHitch:
        break;
    }
    if (matched) {
      if (state.streak < std::numeric_limits<uint32_t>::max()) ++state.streak;
      if (state.streak >= rule.consecutive_frames) {
        state.streak = 0u;
        ++state.fires;
        state.last_fire_ns = sample.now_ns;
        if (fired < out_fires.size()) {
          out_fires[fired++] = make_fire(rule, 0u, sample.now_ns, sample.frame_ordinal, observed);
        }
      }
    } else {
      state.streak = 0u;
    }
  }
  prev_sample_ = sample;
  has_prev_sample_ = true;
  return fired;
}

size_t TriggerEvaluator::evaluate_hitch(uint8_t hitch_cause, uint64_t interval_ns, uint64_t now_ns,
                                        uint64_t frame_ordinal,
                                        std::span<TriggerFireRecord> out_fires) noexcept {
  if (hitch_cause == 0u || hitch_cause >= 32u) return 0u;
  size_t fired = 0u;
  const uint64_t cause_bit = uint64_t{1} << hitch_cause;
  for (size_t i = 0u; i < rule_count_; ++i) {
    const TriggerRule& rule = rules_[i];
    RuleState& state = states_[i];
    if (rule.kind != TriggerKind::PresentHitch) continue;
    if (!can_fire_now(rule, state, now_ns)) continue;
    const bool mask_matches =
        rule.threshold == 0u || rule.threshold == 0xFFu || (rule.threshold & cause_bit) != 0u;
    if (!mask_matches) {
      state.streak = 0u;
      continue;
    }
    if (state.streak < std::numeric_limits<uint32_t>::max()) ++state.streak;
    state.hitch_seen_since_present = true;
    if (state.streak < rule.consecutive_frames) continue;
    state.streak = 0u;
    ++state.fires;
    state.last_fire_ns = now_ns;
    if (fired < out_fires.size()) {
      out_fires[fired++] = make_fire(rule, hitch_cause, now_ns, frame_ordinal, interval_ns);
    }
  }
  return fired;
}

bool TriggerEvaluator::fire_manual(uint64_t now_ns, uint64_t frame_ordinal, uint32_t duration_ms,
                                   uint32_t post_trigger_ms, uint32_t actions,
                                   TriggerFireRecord& out_fire) noexcept {
  TriggerRule synthetic{};
  synthetic.rule_id = 0u;
  synthetic.kind = TriggerKind::Manual;
  synthetic.duration_ms = duration_ms > 0u ? duration_ms : 5000u;
  synthetic.post_trigger_ms = post_trigger_ms;
  synthetic.actions = actions != 0u ? actions : trigger_action::kAll;
  out_fire = make_fire(synthetic, 0u, now_ns, frame_ordinal, 1u);
  return true;
}

bool parse_trigger_kind(std::string_view name, TriggerKind& out) noexcept {
  if (name == "manual") {
    out = TriggerKind::Manual;
  } else if (name == "elapsed_ms") {
    out = TriggerKind::ElapsedMs;
  } else if (name == "frame_ordinal" || name == "frame") {
    out = TriggerKind::FrameOrdinal;
  } else if (name == "gpu_time_ms" || name == "gpu_ms") {
    out = TriggerKind::GpuTimeMs;
  } else if (name == "present_hitch" || name == "hitch") {
    out = TriggerKind::PresentHitch;
  } else if (name == "metric_threshold" || name == "metric") {
    out = TriggerKind::MetricThreshold;
  } else {
    return false;
  }
  return true;
}

bool parse_metric_field(std::string_view name, TriggerMetricField& out) noexcept {
  if (name == "draw_calls") {
    out = TriggerMetricField::DrawCalls;
  } else if (name == "render_pass_begin") {
    out = TriggerMetricField::RenderPassBegin;
  } else if (name == "command_buffers") {
    out = TriggerMetricField::CommandBuffers;
  } else if (name == "present_encoded") {
    out = TriggerMetricField::PresentEncoded;
  } else if (name == "present_acquire_wait_ns") {
    out = TriggerMetricField::PresentAcquireWaitNs;
  } else if (name == "gpu_cb_time_ns") {
    out = TriggerMetricField::GpuCommandBufferTimeNs;
  } else if (name == "gpu_cb_errors") {
    out = TriggerMetricField::GpuCommandBufferErrors;
  } else if (name == "pipeline_builds") {
    out = TriggerMetricField::PipelineBuilds;
  } else if (name == "async_present_hitches") {
    out = TriggerMetricField::AsyncPresentHitches;
  } else {
    return false;
  }
  return true;
}

bool parse_compare_mode(std::string_view name, TriggerCompareMode& out) noexcept {
  if (name == "gt") {
    out = TriggerCompareMode::Gt;
  } else if (name == "ge") {
    out = TriggerCompareMode::Ge;
  } else if (name == "delta_gt") {
    out = TriggerCompareMode::DeltaGt;
  } else if (name == "delta_ge") {
    out = TriggerCompareMode::DeltaGe;
  } else if (name == "refresh_budget_ratio_gt") {
    out = TriggerCompareMode::RefreshBudgetRatioGt;
  } else {
    return false;
  }
  return true;
}

bool parse_actions_mask(std::string_view text, uint32_t& out_mask) noexcept {
  if (text.empty()) return false;
  uint32_t mask = 0u;
  size_t pos = 0u;
  while (pos < text.size()) {
    const size_t comma = text.find(',', pos);
    const std::string_view token =
        comma == std::string_view::npos ? text.substr(pos) : text.substr(pos, comma - pos);
    if (token == "all") {
      mask |= trigger_action::kAll;
    } else if (token == "perfetto") {
      mask |= trigger_action::kPerfettoStart;
    } else if (token == "flight") {
      mask |= trigger_action::kFlightDump;
    } else if (token == "signpost") {
      mask |= trigger_action::kOsSignpost;
    } else if (token == "control") {
      mask |= trigger_action::kControlEvent;
    } else {
      return false;
    }
    if (comma == std::string_view::npos) break;
    pos = comma + 1u;
  }
  if (mask == 0u) return false;
  out_mask = mask;
  return true;
}

bool parse_external_state_name(std::string_view name, ExternalCaptureState& out) noexcept {
  if (name == "idle") {
    out = ExternalCaptureState::Idle;
  } else if (name == "armed_window") {
    out = ExternalCaptureState::ArmedWindow;
  } else if (name == "recording") {
    out = ExternalCaptureState::Recording;
  } else if (name == "saving") {
    out = ExternalCaptureState::Saving;
  } else if (name == "saved") {
    out = ExternalCaptureState::Saved;
  } else if (name == "error") {
    out = ExternalCaptureState::Error;
  } else {
    return false;
  }
  return true;
}

bool parse_trigger_spec_string(std::string_view spec,
                               std::array<TriggerRule, kMaxTriggerRules>& out_rules,
                               size_t& out_count) noexcept {
  out_count = 0u;
  try {
    size_t pos = 0u;
    while (pos <= spec.size()) {
      const size_t semi = spec.find(';', pos);
      const std::string raw = trim_ascii(
          semi == std::string_view::npos ? spec.substr(pos) : spec.substr(pos, semi - pos));
      if (!raw.empty()) {
        if (out_count >= kMaxTriggerRules) return false;
        TriggerRule rule{};
        rule.rule_id = static_cast<uint32_t>(out_count + 1u);
        size_t part_pos = 0u;
        bool head_parsed = false;
        bool is_metric_rule = false;
        std::string metric_mode = "delta";
        while (part_pos <= raw.size()) {
          const size_t colon = raw.find(':', part_pos);
          const std::string part = to_lower_ascii(
              trim_ascii(colon == std::string_view::npos
                             ? std::string_view(raw).substr(part_pos)
                             : std::string_view(raw).substr(part_pos, colon - part_pos)));
          if (part.empty()) return false;
          if (!head_parsed) {
            head_parsed = true;
            if (part == "manual") {
              rule.kind = TriggerKind::Manual;
            } else if (part == "hitch") {
              rule.kind = TriggerKind::PresentHitch;
              rule.threshold = 0xFFu;
            } else {
              size_t op_pos = part.find(">=");
              bool ge = true;
              size_t op_len = 2u;
              if (op_pos == std::string::npos) {
                op_pos = part.find('>');
                ge = false;
                op_len = 1u;
              }
              if (op_pos == std::string::npos) return false;
              const std::string_view lhs = std::string_view(part).substr(0u, op_pos);
              const std::string_view rhs = std::string_view(part).substr(op_pos + op_len);
              if (lhs == "gpu_ms") {
                rule.kind = TriggerKind::GpuTimeMs;
                rule.comparison_mode = ge ? TriggerCompareMode::Ge : TriggerCompareMode::Gt;
                if (!parse_decimal_scaled(rhs, 1000u, rule.threshold)) return false;
              } else if (lhs == "gpu_budget") {
                rule.kind = TriggerKind::GpuTimeMs;
                rule.comparison_mode = TriggerCompareMode::RefreshBudgetRatioGt;
                if (!parse_decimal_scaled(rhs, 1000u, rule.threshold)) return false;
              } else if (lhs == "frame") {
                rule.kind = TriggerKind::FrameOrdinal;
                rule.comparison_mode = ge ? TriggerCompareMode::Ge : TriggerCompareMode::Gt;
                if (!parse_u64_strict(rhs, rule.threshold)) return false;
              } else if (lhs == "elapsed_ms") {
                rule.kind = TriggerKind::ElapsedMs;
                rule.comparison_mode = ge ? TriggerCompareMode::Ge : TriggerCompareMode::Gt;
                if (!parse_u64_strict(rhs, rule.threshold)) return false;
              } else if (lhs.starts_with("metric.")) {
                is_metric_rule = true;
                rule.kind = TriggerKind::MetricThreshold;
                if (!parse_metric_field(lhs.substr(7u), rule.metric_field)) return false;
                rule.comparison_mode =
                    ge ? TriggerCompareMode::DeltaGe : TriggerCompareMode::DeltaGt;
                if (!parse_u64_strict(rhs, rule.threshold)) return false;
              } else {
                return false;
              }
            }
          } else {
            const size_t eq = part.find('=');
            if (eq == std::string::npos) return false;
            const std::string_view key = std::string_view(part).substr(0u, eq);
            const std::string_view val = std::string_view(part).substr(eq + 1u);
            if (key == "frames") {
              if (!parse_u32_strict(val, rule.consecutive_frames) ||
                  rule.consecutive_frames == 0u) {
                return false;
              }
            } else if (key == "duration") {
              if (!parse_u32_strict(val, rule.duration_ms) || rule.duration_ms == 0u) return false;
            } else if (key == "post_ms") {
              if (!parse_u32_strict(val, rule.post_trigger_ms)) return false;
            } else if (key == "cooldown") {
              if (!parse_u32_strict(val, rule.cooldown_ms)) return false;
            } else if (key == "max_fires") {
              if (!parse_u32_strict(val, rule.max_fires) || rule.max_fires == 0u) return false;
            } else if (key == "id") {
              if (!parse_u32_strict(val, rule.rule_id) || rule.rule_id == 0u) return false;
            } else if (key == "actions") {
              if (!parse_actions_mask(val, rule.actions)) return false;
            } else if (key == "cause" && rule.kind == TriggerKind::PresentHitch) {
              if (!parse_hitch_cause_mask(val, rule.threshold)) return false;
            } else if (key == "mode" && is_metric_rule) {
              if (val != "delta" && val != "cumulative") return false;
              metric_mode = std::string(val);
            } else {
              return false;
            }
          }
          if (colon == std::string::npos) break;
          part_pos = colon + 1u;
        }
        if (is_metric_rule) {
          const bool is_ge = rule.comparison_mode == TriggerCompareMode::Ge ||
                             rule.comparison_mode == TriggerCompareMode::DeltaGe;
          if (metric_mode == "cumulative") {
            rule.comparison_mode = is_ge ? TriggerCompareMode::Ge : TriggerCompareMode::Gt;
          } else {
            rule.comparison_mode =
                is_ge ? TriggerCompareMode::DeltaGe : TriggerCompareMode::DeltaGt;
          }
        }
        out_rules[out_count++] = rule;
      }
      if (semi == std::string_view::npos) break;
      pos = semi + 1u;
    }
    return out_count > 0u;
  } catch (...) {
    out_count = 0u;
    return false;
  }
}

const char* trigger_kind_name(TriggerKind kind) noexcept {
  switch (kind) {
    case TriggerKind::Manual:
      return "manual";
    case TriggerKind::ElapsedMs:
      return "elapsed_ms";
    case TriggerKind::FrameOrdinal:
      return "frame_ordinal";
    case TriggerKind::GpuTimeMs:
      return "gpu_time_ms";
    case TriggerKind::PresentHitch:
      return "present_hitch";
    case TriggerKind::MetricThreshold:
      return "metric_threshold";
  }
  return "unknown";
}

const char* trigger_metric_name(TriggerMetricField field) noexcept {
  switch (field) {
    case TriggerMetricField::None:
      return "none";
    case TriggerMetricField::DrawCalls:
      return "draw_calls";
    case TriggerMetricField::RenderPassBegin:
      return "render_pass_begin";
    case TriggerMetricField::CommandBuffers:
      return "command_buffers";
    case TriggerMetricField::PresentEncoded:
      return "present_encoded";
    case TriggerMetricField::PresentAcquireWaitNs:
      return "present_acquire_wait_ns";
    case TriggerMetricField::GpuCommandBufferTimeNs:
      return "gpu_cb_time_ns";
    case TriggerMetricField::GpuCommandBufferErrors:
      return "gpu_cb_errors";
    case TriggerMetricField::PipelineBuilds:
      return "pipeline_builds";
    case TriggerMetricField::AsyncPresentHitches:
      return "async_present_hitches";
  }
  return "none";
}

const char* compare_mode_name(TriggerCompareMode mode) noexcept {
  switch (mode) {
    case TriggerCompareMode::Gt:
      return "gt";
    case TriggerCompareMode::Ge:
      return "ge";
    case TriggerCompareMode::DeltaGt:
      return "delta_gt";
    case TriggerCompareMode::DeltaGe:
      return "delta_ge";
    case TriggerCompareMode::RefreshBudgetRatioGt:
      return "refresh_budget_ratio_gt";
  }
  return "ge";
}

const char* external_capture_state_name(ExternalCaptureState state) noexcept {
  switch (state) {
    case ExternalCaptureState::Idle:
      return "idle";
    case ExternalCaptureState::ArmedWindow:
      return "armed_window";
    case ExternalCaptureState::Recording:
      return "recording";
    case ExternalCaptureState::Saving:
      return "saving";
    case ExternalCaptureState::Saved:
      return "saved";
    case ExternalCaptureState::Error:
      return "error";
  }
  return "idle";
}

std::string format_hud_trace_status(const HudTraceStatusSnapshot& snap) {
  if (snap.external_state == ExternalCaptureState::Error || snap.last_failed) {
    return "ERR";
  }
  if (snap.external_state == ExternalCaptureState::Saving) {
    return "SAVING";
  }
  if (snap.external_state == ExternalCaptureState::Recording) {
    return "XCTRACE REC";
  }
  if (snap.collecting) {
    char buf[48]{};
    const double elapsed_sec = static_cast<double>(snap.elapsed_collecting_ms) / 1000.0;
    const double total_sec = static_cast<double>(snap.duration_ms) / 1000.0;
    std::snprintf(buf, sizeof(buf), "REC %.1f/%.1fs", elapsed_sec, total_sec);
    return std::string(buf);
  }
  if (snap.external_state == ExternalCaptureState::ArmedWindow) {
    return "ARMED (WIN)";
  }
  if (snap.external_state == ExternalCaptureState::Saved && snap.fire_count > 0u) {
    return "SAVED #" + std::to_string(snap.fire_count);
  }
  if (snap.armed) {
    return "ARMED";
  }
  if (snap.fire_count > 0u) {
    return "SAVED #" + std::to_string(snap.fire_count);
  }
  return "IDLE";
}

}  // namespace dxmt9::tracing
