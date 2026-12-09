#include "dxmt9_trace.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_append_diag.hpp"
#include "observations/perf_snapshot.hpp"

#include "dxmt9_perf_counters_internal.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>

namespace dxmt9::perf {

using detail::Counters;
using detail::counters;
using detail::load;


// --- Per-frame snapshot mode (opt-in) ---------------------------------------
// The cumulative `[dxmt9-perf]` line at process exit hides which frame caused
// a spike. When DXMT9_PERF_FRAME_SAMPLING=1 the encode-thread Present handler
// records a snapshot once per Present and prints a `[dxmt9-perf-frame]` line
// whose values are deltas vs the prior snapshot.
//
// Subset emitted per frame (~30 keys): all timing nanoseconds we already
// expose plus the major volume counters (submit_draw, submit_present,
// render_pass_begin/end, draw_calls/indexed/primitives/triangles/vertices,
// command_buffers, bind_pipeline, present_encoded). Keeps line length
// bounded; the cumulative report at exit still covers all 200+ keys.

bool frameSamplingEnabled() {
  static const bool value = []() {
    if (const char* v = std::getenv("DXMT9_PERF_FRAME_SAMPLING")) {
      return v[0] != '\0' && v[0] != '0';
    }
    return false;
  }();
  return value;
}
CounterSnapshot snapshot() {
  const Counters& c = counters();
  CounterSnapshot s;
  s.submitDraw = 0ull;
  s.submitClear = 0ull;
  s.submitStretch = 0ull;
  s.submitPresent = 0ull;
  s.submitFlush = 0ull;
  s.commandBuffers = load(c.commandBuffers);
  s.renderPassBegin = load(c.renderPassBegin);
  s.renderPassEnd = load(c.renderPassEnd);
  s.drawCalls = load(c.drawCalls);
  s.drawIndexedCalls = load(c.drawIndexedCalls);
  s.drawPrimitiveCount = load(c.drawPrimitiveCount);
  s.drawTriangleEstimate = load(c.drawTriangleEstimate);
  s.drawVertexCount = load(c.drawVertexCount);
  s.bindPipeline = load(c.bindPipeline);
  s.presentEncoded = load(c.presentEncoded);
  s.submitDrawCpuNs = 0ull;
  s.encodeChunkCalls = 0ull;
  s.encodeChunkCpuNs = 0ull;
  s.encodeDrawCpuNs = 0ull;
  s.encodeDrawPipelineLookupCpuNs = 0ull;
  s.encodeDrawUniformBuildCpuNs = 0ull;
  s.encodeDrawFvfDecodeCpuNs = 0ull;
  s.encodeDrawBindingPacketCpuNs = 0ull;
  s.encodeDrawBindingPacketPlanCpuNs = 0ull;
  s.encodeDrawBindingPacketPlanFragmentCpuNs =
      0ull;
  s.encodeDrawBindingPacketPlanVertexCpuNs =
      0ull;
  s.encodeDrawBindingPacketPlanExtraStreamCpuNs =
      0ull;
  s.encodeDrawBindingPacketPlanRasterCpuNs =
      0ull;
  s.encodeDrawBindingPacketCacheCpuNs = 0ull;
  s.encodeDrawBindingPacketTextureRecordCpuNs =
      0ull;
  s.encodeDrawArgbufSetupCpuNs = 0ull;
  s.encodeDrawArgbufOpenCpuNs = 0ull;
  s.encodeDrawArgbufCbufUpdateCpuNs = 0ull;
  s.encodeDrawStreamBindCpuNs = 0ull;
  s.encodeDrawIssueCpuNs = 0ull;
  s.encodeDrawStreamBindViewportCpuNs = 0ull;
  s.encodeDrawStreamBindFfpCpuNs = 0ull;
  s.encodeDrawStreamBindVsCpuNs = 0ull;
  s.encodeDrawStreamBindTextureCpuNs = 0ull;
  s.encodeDrawStreamBindIndexCpuNs = 0ull;
  s.encodeDrawFvfDecodeDeclCpuNs = 0ull;
  s.encodeDrawFvfDecodeBytesCpuNs = 0ull;
  s.encodeDrawFvfDecodeExpandedCpuNs = 0ull;
  s.encodeDrawUniformBuildMainCpuNs = 0ull;
  s.encodeDrawUniformBuildFfpCpuNs = 0ull;
  s.encodeDrawUniformBuildVsCpuNs = 0ull;
  s.encodeDrawPhaseSetupCpuNs = 0ull;
  s.encodeDrawPhaseArgbufUniformCpuNs = 0ull;
  s.encodeDrawPhaseStreamPrepCpuNs = 0ull;
  s.encodeDrawPhaseFfpVertexCpuNs = 0ull;
  s.encodeDrawPhaseVertexBindCpuNs = 0ull;
  s.encodeDrawPhaseBaseStateCpuNs = 0ull;
  s.encodeDrawPhaseTileFfpFallthroughCpuNs = 0ull;
  s.encodeDrawPhaseRemainderCpuNs = 0ull;
  s.transientUploadCpuNs = load(c.transientUploadCpuNs);
  s.commandBufferCreateCpuNs = 0ull;
  s.commandBufferCommitCpuNs = 0ull;
  s.completionWaitNs = 0ull;
  s.presentAcquireWaitNs = load(c.presentAcquireWaitNs);
  s.presentBoundaryWaitNs = 0ull;
  s.presentTokenWaitNs = load(c.presentTokenWaitNs);
  s.gpuCommandBufferTimeNs = load(c.gpuCommandBufferTimeNs);
  s.gpuCommandBufferTimeSamples = load(c.gpuCommandBufferTimeSamples);
  s.renderEncoderGpuTimeNs = 0ull;
  s.renderEncoderGpuTimeSamples = 0ull;
  s.renderEncoderGpuLastPassType = 0ull;
  s.renderEncoderGpuLastRt = 0ull;
  s.renderEncoderGpuLastDepth = 0ull;
  s.renderEncoderGpuLastPso = 0ull;
  s.gpuCommandBufferErrors = load(c.gpuCommandBufferErrors);
  s.subCommandBufferCommits = 0ull;
  return s;
}

void emitFrameDelta(std::uint64_t frameId,
                    const CounterSnapshot& prev,
                    const CounterSnapshot& curr) {
  using Clock = std::chrono::steady_clock;
  static thread_local Clock::time_point prevEmitTime{};
  const auto now = Clock::now();
  double wallMs = 0.0;
  if (prevEmitTime != Clock::time_point{}) {
    wallMs =
        std::chrono::duration<double, std::milli>(now - prevEmitTime).count();
  }
  prevEmitTime = now;
  const double fps = wallMs > 0.0 ? 1000.0 / wallMs : 0.0;

  auto delta = [](std::uint64_t a, std::uint64_t b) -> std::uint64_t {
    // Atomic loads are relaxed and the snapshot covers many counters,
    // so a later snapshot field could lag a prior one if a writer is
    // mid-update — clamp to 0 instead of wrapping.
    return b >= a ? b - a : 0ull;
  };
  if (::dxmt9::tracing::enabled()) {
    observations::project_frame(frameId, prev, curr);
    if (append_diag::mode()) (void)append_diag::snapshot();
    using namespace ::dxmt9::tracing;
    counter(Category::Encode, Metric::FrameDrawCalls, delta(prev.drawCalls, curr.drawCalls), 0, frameId);
    counter(Category::Encode, Metric::FrameCommandBuffers, delta(prev.commandBuffers, curr.commandBuffers), 0, frameId);
    counter(Category::Encode, Metric::FramePresentEncoded, delta(prev.presentEncoded, curr.presentEncoded), 0, frameId);
    counter(Category::Encode, Metric::FrameEncodeChunkElapsedNs, delta(prev.encodeChunkCpuNs, curr.encodeChunkCpuNs), 0, frameId);
    counter(Category::Encode, Metric::FrameEncodeDrawElapsedNs, delta(prev.encodeDrawCpuNs, curr.encodeDrawCpuNs), 0, frameId);
  }
  std::fprintf(
      stderr,
      "[dxmt9-perf-frame frame=%llu "
      "wall_ms=%.3f fps=%.3f "
      "submit_draw=%llu submit_clear=%llu submit_stretch=%llu "
      "submit_present=%llu submit_flush=%llu command_buffers=%llu "
      "render_pass_begin=%llu render_pass_end=%llu "
      "draw_calls=%llu draw_indexed=%llu draw_primitives=%llu "
      "draw_triangles=%llu draw_vertices=%llu bind_pipeline=%llu "
      "present_encoded=%llu "
      "submit_draw_cpu_ms=%.3f encode_chunk_calls=%llu "
      "encode_chunk_cpu_ms=%.3f encode_draw_cpu_ms=%.3f "
      "encode_draw_pipeline_lookup_cpu_ms=%.3f "
      "encode_draw_uniform_build_cpu_ms=%.3f "
      "encode_draw_fvf_decode_cpu_ms=%.3f "
      "encode_draw_binding_packet_cpu_ms=%.3f "
      "encode_draw_binding_packet_plan_cpu_ms=%.3f "
      "encode_draw_binding_packet_plan_fragment_cpu_ms=%.3f "
      "encode_draw_binding_packet_plan_vertex_cpu_ms=%.3f "
      "encode_draw_binding_packet_plan_extra_stream_cpu_ms=%.3f "
      "encode_draw_binding_packet_plan_raster_cpu_ms=%.3f "
      "encode_draw_binding_packet_cache_cpu_ms=%.3f "
      "encode_draw_binding_packet_texture_record_cpu_ms=%.3f "
      "encode_draw_argbuf_setup_cpu_ms=%.3f "
      "encode_draw_argbuf_open_cpu_ms=%.3f "
      "encode_draw_argbuf_cbuf_update_cpu_ms=%.3f "
      "encode_draw_stream_bind_cpu_ms=%.3f "
      "encode_draw_issue_cpu_ms=%.3f transient_upload_cpu_ms=%.3f "
      "command_buffer_create_cpu_ms=%.3f command_buffer_commit_cpu_ms=%.3f "
      "completion_wait_ms=%.3f present_acquire_wait_ms=%.3f "
      "present_boundary_wait_ms=%.3f present_token_wait_ms=%.3f "
      "gpu_command_buffer_time_ms=%.3f gpu_command_buffer_time_samples=%llu "
      "render_encoder_gpu_time_ms=%.3f render_encoder_gpu_time_samples=%llu "
      "gpu_command_buffer_errors=%llu sub_command_buffers=%llu]\n",
      static_cast<unsigned long long>(frameId),
      wallMs,
      fps,
      static_cast<unsigned long long>(delta(prev.submitDraw, curr.submitDraw)),
      static_cast<unsigned long long>(delta(prev.submitClear, curr.submitClear)),
      static_cast<unsigned long long>(delta(prev.submitStretch, curr.submitStretch)),
      static_cast<unsigned long long>(delta(prev.submitPresent, curr.submitPresent)),
      static_cast<unsigned long long>(delta(prev.submitFlush, curr.submitFlush)),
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
      static_cast<double>(delta(prev.submitDrawCpuNs, curr.submitDrawCpuNs)) / 1000000.0,
      static_cast<unsigned long long>(delta(prev.encodeChunkCalls, curr.encodeChunkCalls)),
      static_cast<double>(delta(prev.encodeChunkCpuNs, curr.encodeChunkCpuNs)) / 1000000.0,
      static_cast<double>(delta(prev.encodeDrawCpuNs, curr.encodeDrawCpuNs)) / 1000000.0,
      static_cast<double>(delta(prev.encodeDrawPipelineLookupCpuNs,
                                 curr.encodeDrawPipelineLookupCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawUniformBuildCpuNs,
                                 curr.encodeDrawUniformBuildCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawFvfDecodeCpuNs,
                                 curr.encodeDrawFvfDecodeCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawBindingPacketCpuNs,
                                 curr.encodeDrawBindingPacketCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawBindingPacketPlanCpuNs,
                                 curr.encodeDrawBindingPacketPlanCpuNs)) /
          1000000.0,
      static_cast<double>(
          delta(prev.encodeDrawBindingPacketPlanFragmentCpuNs,
                curr.encodeDrawBindingPacketPlanFragmentCpuNs)) /
          1000000.0,
      static_cast<double>(
          delta(prev.encodeDrawBindingPacketPlanVertexCpuNs,
                curr.encodeDrawBindingPacketPlanVertexCpuNs)) /
          1000000.0,
      static_cast<double>(
          delta(prev.encodeDrawBindingPacketPlanExtraStreamCpuNs,
                curr.encodeDrawBindingPacketPlanExtraStreamCpuNs)) /
          1000000.0,
      static_cast<double>(
          delta(prev.encodeDrawBindingPacketPlanRasterCpuNs,
                curr.encodeDrawBindingPacketPlanRasterCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawBindingPacketCacheCpuNs,
                                 curr.encodeDrawBindingPacketCacheCpuNs)) /
          1000000.0,
      static_cast<double>(
          delta(prev.encodeDrawBindingPacketTextureRecordCpuNs,
                curr.encodeDrawBindingPacketTextureRecordCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawArgbufSetupCpuNs,
                                 curr.encodeDrawArgbufSetupCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawArgbufOpenCpuNs,
                                 curr.encodeDrawArgbufOpenCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawArgbufCbufUpdateCpuNs,
                                 curr.encodeDrawArgbufCbufUpdateCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawStreamBindCpuNs,
                                 curr.encodeDrawStreamBindCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.encodeDrawIssueCpuNs, curr.encodeDrawIssueCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.transientUploadCpuNs, curr.transientUploadCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.commandBufferCreateCpuNs,
                                 curr.commandBufferCreateCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.commandBufferCommitCpuNs,
                                 curr.commandBufferCommitCpuNs)) /
          1000000.0,
      static_cast<double>(delta(prev.completionWaitNs, curr.completionWaitNs)) / 1000000.0,
      static_cast<double>(delta(prev.presentAcquireWaitNs, curr.presentAcquireWaitNs)) /
          1000000.0,
      static_cast<double>(delta(prev.presentBoundaryWaitNs, curr.presentBoundaryWaitNs)) /
          1000000.0,
      static_cast<double>(delta(prev.presentTokenWaitNs, curr.presentTokenWaitNs)) /
          1000000.0,
      static_cast<double>(delta(prev.gpuCommandBufferTimeNs, curr.gpuCommandBufferTimeNs)) /
          1000000.0,
      static_cast<unsigned long long>(
          delta(prev.gpuCommandBufferTimeSamples, curr.gpuCommandBufferTimeSamples)),
      static_cast<double>(delta(prev.renderEncoderGpuTimeNs, curr.renderEncoderGpuTimeNs)) /
          1000000.0,
      static_cast<unsigned long long>(
          delta(prev.renderEncoderGpuTimeSamples, curr.renderEncoderGpuTimeSamples)),
      static_cast<unsigned long long>(
          delta(prev.gpuCommandBufferErrors, curr.gpuCommandBufferErrors)),
      static_cast<unsigned long long>(
          delta(prev.subCommandBufferCommits, curr.subCommandBufferCommits)));
}

}  // namespace dxmt9::perf
