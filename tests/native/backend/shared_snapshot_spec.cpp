#include "device_c_query_receipt_observer.hpp"
#include "../../../src/dxmt9/perf/perf_snapshot.hpp"
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace {
[[maybe_unused]] inline void requireCheck(bool cond, const char* expr, int line) noexcept {
  if (!cond) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, expr);
    std::abort();
  }
}
}  // namespace

#define require(...) requireCheck(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

// Counting sink proves adapters neither poll nor measure phase clocks again.
namespace dxmt9::tracing {
std::atomic<bool> traceEnabled{true};
static std::uint64_t generation = 7, clockReads = 0, losses = 0;
static bool selected = true;
static std::vector<TraceEvent> records;
std::uint64_t capture_generation() noexcept {
  return generation;
}
std::uint64_t now_ns() noexcept {
  ++clockReads;
  return 123456;
}
bool emit_observation(const TraceEvent& event, std::uint64_t captured) noexcept {
  if (captured != generation || !selected) return false;
  records.push_back(event);
  return true;
}
bool emit_observations(std::span<const TraceEvent> events, std::uint64_t captured) noexcept {
  if (captured != generation || !selected) return false;
  records.insert(records.end(), events.begin(), events.end());
  return true;
}
bool emit_batch_captured(std::span<const TraceEvent>, std::uint64_t captured,
                         std::uint64_t count) noexcept {
  if (captured != generation) return false;
  losses += count;
  return true;
}
}  // namespace dxmt9::tracing

int main() {
  using namespace dxmt9;
  using namespace tracing;

  namespace receipt = d3d9::query_receipt_diag;
  receipt::Sample r;
  r.timed = true;
  r.ns[0] = 53;
  r.route = receipt::Route::Handled;
  receipt::Totals rt;
  rt.add(r, 1, 0);
  records.clear();
  receipt::project(rt, 2);
  require(records.size() == std::size(observations::receipt_fields));
  require(records[0].metric_value == 1 && records[12].metric_value == 1);
  require(records[27].metric_value == 53 && records[32].metric_value == 53);

  perf::CounterSnapshot previous, current;
  previous.drawCalls = 3;
  current.drawCalls = 10;
  previous.commandBuffers = 4;
  current.commandBuffers = 2;
  current.gpuCommandBufferTimeNs = 123456;
  records.clear();
  observations::project_frame(123, previous, current);
  require(records.size() == std::size(observations::perf_fields));
  bool gpuTime = false, draw = false;
  for (const auto& e : records) {
    const auto f = observations::field(e.observation_kind, e.observation_field);
    if (std::string_view(f.name) == "draw_calls") {
      require(e.metric_value == 7);
      draw = true;
    }
    if (std::string_view(f.name) == "gpu_command_buffer_time_ns") {
      require(e.metric_value == 123456 && e.phase == std::uint8_t(Phase::Counter));
      gpuTime = true;
    }
    require(e.work_id == 123);
  }
  require(gpuTime && draw && records.back().metric_value == 1);

  const auto complete = [](observations::SnapshotSink& sink) {
    bool accepted = false;
    for (std::uint16_t i = 0; i < std::size(observations::backend_fields); ++i)
      accepted = sink.value(i, 1);
    return accepted;
  };
  observations::SnapshotSink old(observations::Source::QueryBackend, 2, 64);
  observations::SnapshotSink oldInvalid(observations::Source::QueryBackend, 2, 64);
  ++generation;
  records.clear();
  require(!complete(old) && records.empty());
  require(!oldInvalid.value(0, UINT64_MAX) && losses == 0);
  observations::SnapshotSink filtered(observations::Source::QueryBackend, 1, 0);
  selected = false;
  require(!complete(filtered) && records.empty());
  selected = true;
  observations::SnapshotSink numeric(observations::Source::QueryBackend, 1, 0);
  require(!numeric.value(0, UINT64_MAX) && losses == 1 && records.empty());
  observations::SnapshotSink invalidField(observations::Source::QueryBackend, 1, 0);
  require(!invalidField.value(UINT16_MAX, 1) && losses == 2);
  observations::SnapshotSink badSource(static_cast<observations::Source>(99), 0, 0);
  require(!badSource.value(0, 1));
  {
    observations::SnapshotSink partial(observations::Source::QueryBackend, 1, 0);
    require(partial.value(0, 1));
  }
  require(records.empty());
  records.clear();
  traceEnabled = false;
  const auto reads = clockReads;
  observations::SnapshotSink off(observations::Source::PerfFrame, 1, 0);
  require(!off.value(0, 1) && clockReads == reads && records.empty());
}
