#pragma once

// Internal declarations shared between dxmt9_trace.cpp and dxmt9_trace_writer.cpp.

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

namespace dxmt9::tracing::detail {

constexpr uint32_t kMaxThreads = 256;
[[maybe_unused]] constexpr uint32_t kMaxEvents = 1'000'000;
[[maybe_unused]] constexpr uint32_t kMaxBytes = 128 * 1024 * 1024;
constexpr uint32_t kReportScratchEvents = 8192;
constexpr uint32_t kDeadlineMs = 30'000;
constexpr char kSdkRevision[] = "33a4fd07897a9a648664926ea27769278a19ff13";
constexpr char kSdkDigest[] =
    "01f81730839c1d833c4988fc2830ca9c9b0231b0476a4f9f87b5d63f80d77e69:"
    "33a93a2a1f02f3442b8384214d5bb466177fbbe75ba6324f09656b140d4efd19";

struct ThreadBuffer {
  TraceEvent* events = nullptr;
  uint32_t capacity = 0;
  uint32_t count = 0;
  uint64_t dropped = 0;
  uint64_t native_tid = 0;
  uint64_t incarnation = 0;
  uint64_t track_id = 0;
};

struct GpuLeaseEntry {
  std::atomic<uint8_t> state{0};
  std::atomic<uint64_t> generation{0};
  std::atomic<uint64_t> queue{0};
  std::atomic<uint64_t> work{0};
  std::atomic<uint64_t> commandBuffer{0};
};

struct Session {
  std::atomic<TraceState> state{TraceState::Idle};
  std::atomic<uint64_t> state_seq{0};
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
  uintptr_t attached_gpu_device = 0u;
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
  std::atomic<bool> trigger_wait{false};
  std::atomic<bool> trigger_fired{false};
  uint32_t trigger_override_duration_ms = 0u;
  uint64_t fired_trigger_seq = 0u;
  uint32_t fired_trigger_rule_id = 0u;
  uint8_t fired_trigger_kind = 0u;
  std::string base_request_path;
  std::string base_pftrace_path;
  std::string base_receipt_path;
  std::string pending_trigger_spec;
  std::string configured_control_socket;
  uint32_t fire_attempt_counter = 0u;
};

uint64_t gpu_loss_total(const Session& s) noexcept;
uint64_t native_tid() noexcept;
std::string escape_json(const std::string& value);
std::string json_array(const std::vector<std::string>& values);
std::string sha256_file(const std::string& path);
const char* category_name(uint8_t category);
const char* phase_name(uint8_t phase);
const char* event_name(uint16_t event);
bool assign_gpu_tracks(std::vector<TraceEvent>& events, uint64_t generation,
                       std::chrono::steady_clock::time_point deadline);
bool write_raw(Session& s, std::chrono::steady_clock::time_point deadline);
bool publish_receipt(Session& s, const char* status, const char* flush_status,
                     uint64_t sdk_lost_packets = 0, uint64_t sdk_overwritten_bytes = 0,
                     uint64_t sdk_discarded_chunks = 0, bool include_buffer_counts = true) noexcept;

}  // namespace dxmt9::tracing::detail
