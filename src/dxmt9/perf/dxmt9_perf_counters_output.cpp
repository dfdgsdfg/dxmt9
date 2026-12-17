#include "tracing/dxmt9_trace.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_perf_snapshot.hpp"
#include "dxmt9_present_work.hpp"

#include "config/config.hpp"
#include "dxmt9_perf_counters_internal.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>

namespace dxmt9::perf {

using detail::Counters;
using detail::counters;
using detail::load;

bool frameSamplingEnabled() {
  static const bool value = util::getenvFlag("DXMT9_PERF_FRAME_SAMPLING");
  return value;
}

void PresentWork::emitAndReset(std::uint64_t ordinal) noexcept {
  using U = unsigned long long;
  const auto& dq = dequeue;
  std::fprintf(
      stderr,
      "[dxmt9-perf-work frame=%llu chunks=%llu dequeue_ns=%llu encode_ns=%llu "
      "final_closes=%llu deferred_flushes=%llu timeout_flushes=%llu "
      "ring_slow=%llu ring_wraps=%llu ring_grows=%llu ring_ns=%llu "
      "allocator_waits=%llu allocator_ns=%llu flat_upload_bytes=%llu flat_shadow_bytes=%llu "
      "dq_calls=%llu dq_ready=%llu dq_direct=%llu dq_flush_requests=%llu "
      "dq_ingests=%llu dq_spins=%llu dq_idle_waits=%llu dq_deferred_waits=%llu "
      "dq_retry_waits=%llu dq_notifies=%llu dq_cv_timeouts=%llu "
      "dq_ready_ns=%llu dq_ingest_ns=%llu dq_spin_ns=%llu dq_lock_ns=%llu "
      "dq_idle_ns=%llu dq_deferred_ns=%llu dq_retry_ns=%llu "
      "dq_to_notify_ns=%llu dq_after_notify_ns=%llu dq_cv_timeout_ns=%llu "
      "lookahead_ingests=%llu lookahead_ingest_ns=%llu]\n",
      U(ordinal), U(chunks), U(dequeueNs), U(encodeNs), U(finalCloses), U(deferredFlushes),
      U(timeoutFlushes), U(ringSlow), U(ringWraps), U(ringGrows), U(ringNs), U(allocatorWaits),
      U(allocatorNs), U(flatUploadBytes), U(flatShadowBytes), U(dq.calls), U(dq.ready),
      U(dq.direct), U(dq.flushRequests), U(dq.ingests), U(dq.spins), U(dq.idleWaits),
      U(dq.deferredWaits), U(dq.retryWaits), U(dq.notifies), U(dq.cvTimeouts), U(dq.readyNs),
      U(dq.ingestNs), U(dq.spinNs), U(dq.lockNs), U(dq.idleNs), U(dq.deferredNs), U(dq.retryNs),
      U(dq.toNotifyNs), U(dq.afterNotifyNs), U(dq.cvTimeoutNs), U(dq.lookaheadIngests),
      U(dq.lookaheadIngestNs));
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
