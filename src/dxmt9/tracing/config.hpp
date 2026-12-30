#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace dxmt9::tracing {

struct ParsedConfig {
  std::string run_id;
  std::string attempt_id;
  std::string profile_id;
  std::string question;
  std::string config_sha256;
  std::string pftrace_path;
  std::string receipt_path;
  std::string raw_path;
  std::vector<std::string> categories;
  std::vector<std::string> required_categories;
  std::vector<std::string> optional_collectors;
  uint32_t delay_ms = 0;
  uint32_t duration_ms = 0;
  uint32_t max_events = 0;
  uint32_t max_bytes = 0;
  uint32_t finalize_timeout_ms = 0;
  uint32_t max_clock_error_ns = 1000;
  std::string drain_mode = "deferred";
  uint32_t batch_events = 64;
  uint32_t service_interval_ms = 10;
  uint32_t transport_events = 16384;
  bool gpu_requested = false;
  bool gpu_required = false;
  uint32_t gpu_capacity = 0;
  std::string gpu_level = "command-buffer";
  bool gpu_calibration = false;
  bool wait_for_trigger = false;
  std::string trigger_spec;
  std::string control_socket;
};

// Parses and validates the bounded runner request. Rejects duplicate keys,
// malformed types, digest mismatch, path collisions, and existing outputs.
std::expected<ParsedConfig, std::string> parse_request(const std::string& request_path,
                                                       const char* override_pftrace = nullptr,
                                                       const char* override_receipt = nullptr,
                                                       const char* override_raw = nullptr) noexcept;

}  // namespace dxmt9::tracing
