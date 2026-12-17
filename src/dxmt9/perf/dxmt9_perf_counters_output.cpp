#include "tracing/dxmt9_trace.hpp"
#include "observations/diagnostic_sink.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_perf_snapshot.hpp"
#include "dxmt9_present_work.hpp"

#include "config/config.hpp"
#include "dxmt9_perf_counters_internal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <string_view>

namespace dxmt9::perf {

namespace {
thread_local PresentWork* gCurrentPresentWork = nullptr;
}  // namespace

using detail::Counters;
using detail::counters;
using detail::load;

bool frameSamplingEnabled() {
  static const bool value = util::getenvFlag("DXMT9_PERF_FRAME_SAMPLING");
  return value;
}

PresentWork* currentPresentWork() noexcept {
  return gCurrentPresentWork;
}

PresentWork* swapCurrentPresentWork(PresentWork* next) noexcept {
  PresentWork* prev = gCurrentPresentWork;
  gCurrentPresentWork = next;
  return prev;
}

void PresentWork::emitAndReset(std::uint64_t ordinal) noexcept {
  using U = unsigned long long;
  std::array<char, 768> fields{};
  const int written = std::snprintf(
      fields.data(), fields.size(),
      "frame=%llu chunks=%llu dequeue_ns=%llu encode_ns=%llu "
      "final_closes=%llu deferred_flushes=%llu timeout_flushes=%llu "
      "ring_slow=%llu ring_wraps=%llu ring_grows=%llu ring_ns=%llu "
      "allocator_waits=%llu allocator_ns=%llu flat_upload_bytes=%llu flat_shadow_bytes=%llu",
      U(ordinal), U(chunks), U(dequeueNs), U(encodeNs), U(finalCloses), U(deferredFlushes),
      U(timeoutFlushes), U(ringSlow), U(ringWraps), U(ringGrows), U(ringNs), U(allocatorWaits),
      U(allocatorNs), U(flatUploadBytes), U(flatShadowBytes));
  if (written > 0) {
    const std::size_t len = std::min(static_cast<std::size_t>(written), fields.size() - 1);
    const std::string_view payload(fields.data(), len);
    std::fprintf(stderr, "[dxmt9-perf-work %.*s]\n", static_cast<int>(payload.size()),
                 payload.data());
    if (::dxmt9::tracing::enabled())
      (void)::dxmt9::observations::report(::dxmt9::observations::Source::PerfReport,
                                          "present-work-v1", payload);
  }
  *this = {};
}

CounterSnapshot snapshot() {
  const Counters& c = counters();
  CounterSnapshot s;
  s.commandBuffers = load(c.commandBuffers);
  s.renderPassBegin = load(c.renderPassBegin);
  s.renderPassEnd = load(c.renderPassEnd);
  s.drawCalls = load(c.drawCalls);
  s.drawIndexedCalls = load(c.drawIndexedCalls);
  s.drawPrimitiveCount = load(c.drawPrimitiveCount);
  s.drawTriangleEstimate = load(c.drawTriangleEstimate);
  s.drawVertexCount = load(c.drawVertexCount);
  s.bindPipeline = 0u;
  s.presentEncoded = load(c.presentEncoded);
  s.presentAcquireWaitNs = load(c.presentAcquireWaitNs);
  s.gpuCommandBufferTimeNs = load(c.gpuCommandBufferTimeNs);
  s.gpuCommandBufferTimeSamples = load(c.gpuCommandBufferTimeSamples);
  s.gpuCommandBufferErrors = load(c.gpuCommandBufferErrors);
  return s;
}

void emitFrameDelta(std::uint64_t frameId, const CounterSnapshot& prev,
                    const CounterSnapshot& curr) {
  using Clock = std::chrono::steady_clock;
  static thread_local Clock::time_point prevEmitTime{};
  const auto now = Clock::now();
  double wallMs = 0.0;
  if (prevEmitTime != Clock::time_point{}) {
    wallMs = std::chrono::duration<double, std::milli>(now - prevEmitTime).count();
  }
  prevEmitTime = now;
  const double fps = wallMs > 0.0 ? 1000.0 / wallMs : 0.0;

  auto delta = [](std::uint64_t a, std::uint64_t b) -> std::uint64_t {
    return b >= a ? b - a : 0ull;
  };
  if (::dxmt9::tracing::enabled()) {
    observations::project_frame(frameId, prev, curr);
    using namespace ::dxmt9::tracing;
    counter(Category::Encode, Metric::FrameDrawCalls, delta(prev.drawCalls, curr.drawCalls), 0,
            frameId);
    counter(Category::Encode, Metric::FrameCommandBuffers,
            delta(prev.commandBuffers, curr.commandBuffers), 0, frameId);
    counter(Category::Encode, Metric::FramePresentEncoded,
            delta(prev.presentEncoded, curr.presentEncoded), 0, frameId);
  }
  std::fprintf(
      stderr,
      "[dxmt9-perf-frame frame=%llu "
      "wall_ms=%.3f fps=%.3f "
      "command_buffers=%llu "
      "render_pass_begin=%llu render_pass_end=%llu "
      "draw_calls=%llu draw_indexed=%llu draw_primitives=%llu "
      "draw_triangles=%llu draw_vertices=%llu bind_pipeline=%llu "
      "present_encoded=%llu "
      "present_acquire_wait_ms=%.3f "
      "gpu_command_buffer_time_ms=%.3f gpu_command_buffer_time_samples=%llu "
      "gpu_command_buffer_errors=%llu]\n",
      static_cast<unsigned long long>(frameId), wallMs, fps,
      static_cast<unsigned long long>(delta(prev.commandBuffers, curr.commandBuffers)),
      static_cast<unsigned long long>(delta(prev.renderPassBegin, curr.renderPassBegin)),
      static_cast<unsigned long long>(delta(prev.renderPassEnd, curr.renderPassEnd)),
      static_cast<unsigned long long>(delta(prev.drawCalls, curr.drawCalls)),
      static_cast<unsigned long long>(delta(prev.drawIndexedCalls, curr.drawIndexedCalls)),
      static_cast<unsigned long long>(delta(prev.drawPrimitiveCount, curr.drawPrimitiveCount)),
      static_cast<unsigned long long>(delta(prev.drawTriangleEstimate, curr.drawTriangleEstimate)),
      static_cast<unsigned long long>(delta(prev.drawVertexCount, curr.drawVertexCount)),
      static_cast<unsigned long long>(delta(prev.bindPipeline, curr.bindPipeline)),
      static_cast<unsigned long long>(delta(prev.presentEncoded, curr.presentEncoded)),
      static_cast<double>(delta(prev.presentAcquireWaitNs, curr.presentAcquireWaitNs)) / 1000000.0,
      static_cast<double>(delta(prev.gpuCommandBufferTimeNs, curr.gpuCommandBufferTimeNs)) /
          1000000.0,
      static_cast<unsigned long long>(
          delta(prev.gpuCommandBufferTimeSamples, curr.gpuCommandBufferTimeSamples)),
      static_cast<unsigned long long>(
          delta(prev.gpuCommandBufferErrors, curr.gpuCommandBufferErrors)));
}

}  // namespace dxmt9::perf
