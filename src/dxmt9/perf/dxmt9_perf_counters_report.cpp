#include "dxmt9_perf_counters.hpp"
#include "../observations/diagnostic_sink.hpp"
#include "../observations/value_batch.hpp"

#include "dxmt9_perf_counters_internal.hpp"

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <iterator>
#include <string>

namespace dxmt9::perf::detail {
namespace {

// Data-driven counter table for the shutdown report. Each entry maps a stable
// counter key to either a Counters atomic field (UnsignedCount/Milliseconds/
// Hex64), a pair of fields (WidthByHeight), or a PercentileRing member with a
// percentile fraction (PercentileMs). Adding a new counter is now (1) add the
// Counters field + (2) one row here, in the position where the key should
// appear in the report stream. Order is load-bearing for the consumer: the
// runbook scripts parse the line in arrival order.
struct CounterEntry {
  enum class Kind : std::uint8_t {
    UnsignedCount,  // " key=%llu"
    Milliseconds,   // " key=%.3f" from a ns counter / 1e6
    Hex64,          // " key=0x%llx" for handle/hash values
    WidthByHeight,  // " key=%llux%llu" using both atomicField and field2
    PercentileMs,   // " key=%.3f" from PercentileRing::percentile(p) / 1e6
    // Historical boundary B2: bridge_commit_latency is still
    // reported in raw nanoseconds, but it now represents the whole
    // commit_chunk call wall time, not a raw ABI-only bridge cost.
    PercentileNs,  // " key=%llu" from PercentileRing::percentile(p)
  };

  const char* key;
  Kind kind;
  // Source — one of these three is non-null based on kind:
  //   UnsignedCount/Milliseconds/Hex64: atomicField
  //   WidthByHeight:                    atomicField + field2
  //   PercentileMs:                     ringField + percentile
  std::atomic<std::uint64_t> Counters::* atomicField;
  std::atomic<std::uint64_t> Counters::* field2;
  PercentileRing Counters::* ringField;
  double percentile;
};

// clang-format off
constexpr CounterEntry kCounterTable[] = {
    {"ring_arena_heap_fallback_count", CounterEntry::Kind::UnsignedCount, &Counters::ringArenaHeapFallbackCount, nullptr, nullptr, 0.0},
    {"ring_arena_heap_fallback_bytes", CounterEntry::Kind::UnsignedCount, &Counters::ringArenaHeapFallbackBytes, nullptr, nullptr, 0.0},
    {"ring_arena_heap_fallback_argbuf", CounterEntry::Kind::UnsignedCount, &Counters::ringArenaHeapFallbackCountArgbuf, nullptr, nullptr, 0.0},
    {"ring_arena_heap_fallback_lambda", CounterEntry::Kind::UnsignedCount, &Counters::ringArenaHeapFallbackCountLambda, nullptr, nullptr, 0.0},
    {"ring_arena_heap_fallback_staging", CounterEntry::Kind::UnsignedCount, &Counters::ringArenaHeapFallbackCountStaging, nullptr, nullptr, 0.0},
    {"ring_arena_heap_fallback_copytemp", CounterEntry::Kind::UnsignedCount, &Counters::ringArenaHeapFallbackCountCopyTemp, nullptr, nullptr, 0.0},
    {"stretch_copy", CounterEntry::Kind::UnsignedCount, &Counters::stretchBlitCopy, nullptr, nullptr, 0.0},
    {"stretch_pass", CounterEntry::Kind::UnsignedCount, &Counters::stretchRenderPass, nullptr, nullptr, 0.0},
    {"stretch_full", CounterEntry::Kind::UnsignedCount, &Counters::stretchFullscreen, nullptr, nullptr, 0.0},
    {"command_buffers", CounterEntry::Kind::UnsignedCount, &Counters::commandBuffers, nullptr, nullptr, 0.0},
    {"gpu_command_buffer_errors", CounterEntry::Kind::UnsignedCount, &Counters::gpuCommandBufferErrors, nullptr, nullptr, 0.0},
    {"metal_buffers", CounterEntry::Kind::UnsignedCount, &Counters::metalBuffers, nullptr, nullptr, 0.0},
    {"metal_buffer_bytes", CounterEntry::Kind::UnsignedCount, &Counters::metalBufferBytes, nullptr, nullptr, 0.0},
    {"pipeline_builds", CounterEntry::Kind::UnsignedCount, &Counters::pipelineBuilds, nullptr, nullptr, 0.0},
    {"pipeline_hit_draw", CounterEntry::Kind::UnsignedCount, &Counters::pipelineHitDraw, nullptr, nullptr, 0.0},
    {"pipeline_hit_fill", CounterEntry::Kind::UnsignedCount, &Counters::pipelineHitFill, nullptr, nullptr, 0.0},
    {"pipeline_hit_stretch", CounterEntry::Kind::UnsignedCount, &Counters::pipelineHitStretch, nullptr, nullptr, 0.0},
    {"pipeline_miss_draw", CounterEntry::Kind::UnsignedCount, &Counters::pipelineMissDraw, nullptr, nullptr, 0.0},
    {"pipeline_miss_fill", CounterEntry::Kind::UnsignedCount, &Counters::pipelineMissFill, nullptr, nullptr, 0.0},
    {"pipeline_miss_stretch", CounterEntry::Kind::UnsignedCount, &Counters::pipelineMissStretch, nullptr, nullptr, 0.0},
    {"pipeline_build_draw", CounterEntry::Kind::UnsignedCount, &Counters::pipelineBuildDraw, nullptr, nullptr, 0.0},
    {"pipeline_build_fill", CounterEntry::Kind::UnsignedCount, &Counters::pipelineBuildFill, nullptr, nullptr, 0.0},
    {"pipeline_build_stretch", CounterEntry::Kind::UnsignedCount, &Counters::pipelineBuildStretch, nullptr, nullptr, 0.0},
    {"pipeline_build_present", CounterEntry::Kind::UnsignedCount, &Counters::pipelineBuildPresent, nullptr, nullptr, 0.0},
    {"source_library_entries", CounterEntry::Kind::UnsignedCount, &Counters::sourceLibraryEntries, nullptr, nullptr, 0.0},
    {"source_library_entries_max", CounterEntry::Kind::UnsignedCount, &Counters::sourceLibraryEntriesMax, nullptr, nullptr, 0.0},
    {"pso_cache_probe_lookups", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheProbeLookups, nullptr, nullptr, 0.0},
    {"pso_cache_probe_hits", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheProbeHits, nullptr, nullptr, 0.0},
    {"pso_cache_probe_misses", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheProbeMisses, nullptr, nullptr, 0.0},
    {"pso_cache_probe_stale", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheProbeStale, nullptr, nullptr, 0.0},
    {"pso_cache_final_lookups", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheFinalLookups, nullptr, nullptr, 0.0},
    {"pso_cache_final_hits", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheFinalHits, nullptr, nullptr, 0.0},
    {"pso_cache_final_misses", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheFinalMisses, nullptr, nullptr, 0.0},
    {"pso_cache_final_insertions", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheFinalInsertions, nullptr, nullptr, 0.0},
    {"pso_cache_final_hits_after_source", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheFinalHitsAfterSource, nullptr, nullptr, 0.0},
    {"pso_cache_source_generation_attempts", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheSourceGenerationAttempts, nullptr, nullptr, 0.0},
    {"pso_cache_source_generation_success", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheSourceGenerationSuccess, nullptr, nullptr, 0.0},
    {"pso_cache_source_generation_failure", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheSourceGenerationFailure, nullptr, nullptr, 0.0},
    {"pso_cache_source_generation_bytes", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheSourceGenerationBytes, nullptr, nullptr, 0.0},
    {"pso_cache_source_library_lookups", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheSourceLibraryLookups, nullptr, nullptr, 0.0},
    {"pso_cache_source_library_hits", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheSourceLibraryHits, nullptr, nullptr, 0.0},
    {"pso_cache_source_library_misses", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheSourceLibraryMisses, nullptr, nullptr, 0.0},
    {"pso_cache_source_library_insertions", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheSourceLibraryInsertions, nullptr, nullptr, 0.0},
    {"pso_cache_diagnostic_tracker_overflow", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDiagnosticTrackerOverflow, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_source_tuples", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctSourceTuples, nullptr, nullptr, 0.0},
    {"pso_cache_max_final_fanout_per_source_tuple", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheMaxFinalFanoutPerSourceTuple, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_backend_identities", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctBackendIdentities, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_vertex_shader_identities", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctVertexShaderIdentities, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_pixel_shader_identities", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctPixelShaderIdentities, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_clip_plane_masks", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctClipPlaneMasks, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_vertex_layouts", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctVertexLayouts, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_vertex_element_layouts", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctVertexElementLayouts, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_stream0_offsets", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctStream0Offsets, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_extra_stream_offset_shapes", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctExtraStreamOffsetShapes, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_stream0_strides", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctStream0Strides, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_extra_stream_stride_shapes", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctExtraStreamStrideShapes, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_fvfs", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctFvfs, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_depth_formats", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctDepthFormats, nullptr, nullptr, 0.0},
    {"pso_backend_distinct_stencil_formats", CounterEntry::Kind::UnsignedCount, &Counters::psoBackendDistinctStencilFormats, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_vertex_sources", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctVertexSources, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_fragment_sources", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctFragmentSources, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_tile_sources", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctTileSources, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_vsout_shapes", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctVsoutShapes, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_texture_masks", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctTextureMasks, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_texture_types", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctTextureTypes, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_sampled_depth_shapes", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctSampledDepthShapes, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_fetch4_shapes", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctFetch4Shapes, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_x8_shapes", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctX8Shapes, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_sample_counts", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctSampleCounts, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_color_format_shapes", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctColorFormatShapes, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_blend_shapes", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctBlendShapes, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_depth_stencil_shapes", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctDepthStencilShapes, nullptr, nullptr, 0.0},
    {"pso_cache_distinct_mode_bits", CounterEntry::Kind::UnsignedCount, &Counters::psoCacheDistinctModeBits, nullptr, nullptr, 0.0},
    {"pipeline_build_fail_draw", CounterEntry::Kind::UnsignedCount, &Counters::pipelineBuildFailDraw, nullptr, nullptr, 0.0},
    {"pipeline_build_fail_library", CounterEntry::Kind::UnsignedCount, &Counters::pipelineBuildFailLibrary, nullptr, nullptr, 0.0},
    {"pipeline_build_fail_function", CounterEntry::Kind::UnsignedCount, &Counters::pipelineBuildFailFunction, nullptr, nullptr, 0.0},
    {"pipeline_build_fail_pso", CounterEntry::Kind::UnsignedCount, &Counters::pipelineBuildFailPso, nullptr, nullptr, 0.0},
    {"render_pass_begin", CounterEntry::Kind::UnsignedCount, &Counters::renderPassBegin, nullptr, nullptr, 0.0},
    {"render_pass_end", CounterEntry::Kind::UnsignedCount, &Counters::renderPassEnd, nullptr, nullptr, 0.0},
    {"render_split_final", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitFinal, nullptr, nullptr, 0.0},
    {"render_split_rt_change", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitRenderTargetChange, nullptr, nullptr, 0.0},
    {"render_split_hazard", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitHazard, nullptr, nullptr, 0.0},
    {"render_split_clear", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitClearBarrier, nullptr, nullptr, 0.0},
    {"render_split_surface_copy", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitSurfaceCopy, nullptr, nullptr, 0.0},
    {"render_split_stretch", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitStretchRect, nullptr, nullptr, 0.0},
    {"render_split_readback", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitReadback, nullptr, nullptr, 0.0},
    {"render_split_color_fill", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitColorFill, nullptr, nullptr, 0.0},
    {"render_split_present", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitPresent, nullptr, nullptr, 0.0},
    {"render_split_present_acquire", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitPresentAcquire, nullptr, nullptr, 0.0},
    {"render_split_tile_midpass", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitTileMidPassIneligible, nullptr, nullptr, 0.0},
    {"render_split_ordered_control", CounterEntry::Kind::UnsignedCount, &Counters::renderSplitOrderedControl, nullptr, nullptr, 0.0},
    {"draw_calls", CounterEntry::Kind::UnsignedCount, &Counters::drawCalls, nullptr, nullptr, 0.0},
    {"draw_indexed", CounterEntry::Kind::UnsignedCount, &Counters::drawIndexedCalls, nullptr, nullptr, 0.0},
    {"draw_expanded_indexed", CounterEntry::Kind::UnsignedCount, &Counters::drawExpandedIndexedCalls, nullptr, nullptr, 0.0},
    {"draw_primitives", CounterEntry::Kind::UnsignedCount, &Counters::drawPrimitiveCount, nullptr, nullptr, 0.0},
    {"draw_triangles", CounterEntry::Kind::UnsignedCount, &Counters::drawTriangleEstimate, nullptr, nullptr, 0.0},
    {"draw_vertices", CounterEntry::Kind::UnsignedCount, &Counters::drawVertexCount, nullptr, nullptr, 0.0},
    {"draw_up_vertex_bytes", CounterEntry::Kind::UnsignedCount, &Counters::drawUpVertexBytes, nullptr, nullptr, 0.0},
    {"draw_up_index_bytes", CounterEntry::Kind::UnsignedCount, &Counters::drawUpIndexBytes, nullptr, nullptr, 0.0},
    {"bind_texture", CounterEntry::Kind::UnsignedCount, &Counters::bindTexture, nullptr, nullptr, 0.0},
    {"bind_sampler", CounterEntry::Kind::UnsignedCount, &Counters::bindSampler, nullptr, nullptr, 0.0},
    {"bind_texture_skipped", CounterEntry::Kind::UnsignedCount, &Counters::bindTextureSkipped, nullptr, nullptr, 0.0},
    {"bind_sampler_skipped", CounterEntry::Kind::UnsignedCount, &Counters::bindSamplerSkipped, nullptr, nullptr, 0.0},
    {"bind_vertex_buffer", CounterEntry::Kind::UnsignedCount, &Counters::bindVertexBuffer, nullptr, nullptr, 0.0},
    {"bind_vertex_buffer_skipped", CounterEntry::Kind::UnsignedCount, &Counters::bindVertexBufferSkipped, nullptr, nullptr, 0.0},
    {"bind_index_buffer", CounterEntry::Kind::UnsignedCount, &Counters::bindIndexBuffer, nullptr, nullptr, 0.0},
    {"bind_index_buffer_skipped", CounterEntry::Kind::UnsignedCount, &Counters::bindIndexBufferSkipped, nullptr, nullptr, 0.0},
    {"bind_uniform_buffer", CounterEntry::Kind::UnsignedCount, &Counters::bindUniformBuffer, nullptr, nullptr, 0.0},
    {"bind_pipeline", CounterEntry::Kind::UnsignedCount, &Counters::bindPipeline, nullptr, nullptr, 0.0},
    {"bind_pipeline_skipped", CounterEntry::Kind::UnsignedCount, &Counters::bindPipelineSkipped, nullptr, nullptr, 0.0},
    {"bind_depth_state", CounterEntry::Kind::UnsignedCount, &Counters::bindDepthState, nullptr, nullptr, 0.0},
    {"bind_depth_state_skipped", CounterEntry::Kind::UnsignedCount, &Counters::bindDepthStateSkipped, nullptr, nullptr, 0.0},
    {"bind_viewport", CounterEntry::Kind::UnsignedCount, &Counters::bindViewport, nullptr, nullptr, 0.0},
    {"bind_viewport_skipped", CounterEntry::Kind::UnsignedCount, &Counters::bindViewportSkipped, nullptr, nullptr, 0.0},
    {"bind_scissor", CounterEntry::Kind::UnsignedCount, &Counters::bindScissor, nullptr, nullptr, 0.0},
    {"bind_scissor_skipped", CounterEntry::Kind::UnsignedCount, &Counters::bindScissorSkipped, nullptr, nullptr, 0.0},
    {"bind_rasterizer", CounterEntry::Kind::UnsignedCount, &Counters::bindRasterizer, nullptr, nullptr, 0.0},
    {"bind_rasterizer_skipped", CounterEntry::Kind::UnsignedCount, &Counters::bindRasterizerSkipped, nullptr, nullptr, 0.0},
    {"draw_geometry_samples", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometrySamples, nullptr, nullptr, 0.0},
    {"draw_geometry_ffp", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryFfp, nullptr, nullptr, 0.0},
    {"draw_geometry_vs", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryVs, nullptr, nullptr, 0.0},
    {"draw_geometry_indexed", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryIndexed, nullptr, nullptr, 0.0},
    {"draw_geometry_index16", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryIndex16, nullptr, nullptr, 0.0},
    {"draw_geometry_index32", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryIndex32, nullptr, nullptr, 0.0},
    {"draw_geometry_direct", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryDirect, nullptr, nullptr, 0.0},
    {"draw_geometry_up", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryUp, nullptr, nullptr, 0.0},
    {"draw_geometry_expanded", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryExpanded, nullptr, nullptr, 0.0},
    {"draw_geometry_nonzero_base_vertex", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryNonZeroBaseVertex, nullptr, nullptr, 0.0},
    {"draw_geometry_nonzero_start_index", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryNonZeroStartIndex, nullptr, nullptr, 0.0},
    {"draw_geometry_nonzero_stream0_offset", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryNonZeroStream0Offset, nullptr, nullptr, 0.0},
    {"draw_geometry_last_stream0_stride", CounterEntry::Kind::UnsignedCount, &Counters::drawGeometryLastStream0Stride, nullptr, nullptr, 0.0},
    {"draw_geometry_last_decl_hash", CounterEntry::Kind::Hex64, &Counters::drawGeometryLastVertexDeclHash, nullptr, nullptr, 0.0},
    {"gpu_command_buffer_time_ms", CounterEntry::Kind::Milliseconds, &Counters::gpuCommandBufferTimeNs, nullptr, nullptr, 0.0},
    {"gpu_command_buffer_time_max_ms", CounterEntry::Kind::Milliseconds, &Counters::gpuCommandBufferTimeMaxNs, nullptr, nullptr, 0.0},
    {"gpu_command_buffer_time_samples", CounterEntry::Kind::UnsignedCount, &Counters::gpuCommandBufferTimeSamples, nullptr, nullptr, 0.0},
    {"gpu_command_buffer_time_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::gpuCommandBufferTimeRing, 0.5},
    {"gpu_command_buffer_time_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::gpuCommandBufferTimeRing, 0.95},
    {"gpu_command_buffer_time_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::gpuCommandBufferTimeRing, 0.99},
    {"shader_variant_key_hash_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::shaderVariantKeyHashCpuNs, nullptr, nullptr, 0.0},
    {"shader_variant_key_hash_cpu_max_ms", CounterEntry::Kind::Milliseconds, &Counters::shaderVariantKeyHashCpuMaxNs, nullptr, nullptr, 0.0},
    {"shader_variant_key_hash_cpu_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::shaderVariantKeyHashCpuRing, 0.5},
    {"shader_variant_key_hash_cpu_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::shaderVariantKeyHashCpuRing, 0.95},
    {"shader_variant_key_hash_cpu_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::shaderVariantKeyHashCpuRing, 0.99},
    {"transient_upload_calls", CounterEntry::Kind::UnsignedCount, &Counters::transientUploadCalls, nullptr, nullptr, 0.0},
    {"transient_upload_bytes", CounterEntry::Kind::UnsignedCount, &Counters::transientUploadBytes, nullptr, nullptr, 0.0},
    {"transient_upload_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::transientUploadCpuNs, nullptr, nullptr, 0.0},
    {"transient_upload_cpu_max_ms", CounterEntry::Kind::Milliseconds, &Counters::transientUploadCpuMaxNs, nullptr, nullptr, 0.0},
    {"transient_upload_cpu_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::transientUploadCpuRing, 0.5},
    {"transient_upload_cpu_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::transientUploadCpuRing, 0.95},
    {"transient_upload_cpu_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::transientUploadCpuRing, 0.99},
    {"d3d9_buffer_lock_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferLockNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_max_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferLockMaxNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferLockRing, 0.5},
    {"d3d9_buffer_lock_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferLockRing, 0.95},
    {"d3d9_buffer_lock_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferLockRing, 0.99},
    {"d3d9_buffer_lock_bytes", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockBytes, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_discard", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockDiscard, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_nooverwrite", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockNoOverwrite, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_readonly", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockReadOnly, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_plain", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockPlain, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_full_resource", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockFullResource, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_shadow", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockShadow, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_shadow_bytes", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockShadowBytes, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_shadow_alloc_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferLockShadowAllocNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_shadow_alloc_max_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferLockShadowAllocMaxNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_shadow_alloc_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferLockShadowAllocRing, 0.5},
    {"d3d9_buffer_lock_shadow_alloc_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferLockShadowAllocRing, 0.95},
    {"d3d9_buffer_lock_shadow_alloc_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferLockShadowAllocRing, 0.99},
    {"d3d9_buffer_lock_shadow_copy_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferLockShadowCopyNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_shadow_copy_max_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferLockShadowCopyMaxNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_shadow_copy_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferLockShadowCopyRing, 0.5},
    {"d3d9_buffer_lock_shadow_copy_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferLockShadowCopyRing, 0.95},
    {"d3d9_buffer_lock_shadow_copy_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferLockShadowCopyRing, 0.99},
    {"d3d9_buffer_lock_default_pool", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockDefaultPool, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_managed_pool", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockManagedPool, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_systemmem_pool", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockSystemMemPool, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_scratch_pool", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockScratchPool, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_dynamic", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockDynamic, nullptr, nullptr, 0.0},
    {"d3d9_buffer_lock_writeonly", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferLockWriteOnly, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUnlockCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUnlockCpuNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_cpu_max_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUnlockCpuMaxNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_cpu_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferUnlockCpuRing, 0.5},
    {"d3d9_buffer_unlock_cpu_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferUnlockCpuRing, 0.95},
    {"d3d9_buffer_unlock_cpu_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::d3d9BufferUnlockCpuRing, 0.99},
    {"d3d9_buffer_unlock_writeback_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUnlockWritebackNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_writeback_max_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUnlockWritebackMaxNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_writeback_bytes", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUnlockWritebackBytes, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_core_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUnlockCoreNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_core_max_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUnlockCoreMaxNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_upload_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUnlockUploadCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_readonly_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUnlockReadonlyCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unlock_shadow_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUnlockShadowCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_full_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadFullCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_full_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUploadFullNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_full_max_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUploadFullMaxNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_full_bytes", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadFullBytes, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_full_default_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadFullDefaultCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_full_default_bytes", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadFullDefaultBytes, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_full_managed_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadFullManagedCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_full_managed_bytes", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadFullManagedBytes, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_range_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadRangeCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_range_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUploadRangeNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_range_max_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUploadRangeMaxNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_range_bytes", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadRangeBytes, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_range_discard_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadRangeDiscardCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_upload_range_discard_bytes", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUploadRangeDiscardBytes, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unmap_calls", CounterEntry::Kind::UnsignedCount, &Counters::d3d9BufferUnmapCalls, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unmap_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUnmapNs, nullptr, nullptr, 0.0},
    {"d3d9_buffer_unmap_max_ms", CounterEntry::Kind::Milliseconds, &Counters::d3d9BufferUnmapMaxNs, nullptr, nullptr, 0.0},
    {"surface_lock_rect_calls", CounterEntry::Kind::UnsignedCount, &Counters::surfaceLockRectCalls, nullptr, nullptr, 0.0},
    {"surface_lock_rect_core_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::surfaceLockRectCoreNs, nullptr, nullptr, 0.0},
    {"surface_lock_rect_shadow_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::surfaceLockRectShadowNs, nullptr, nullptr, 0.0},
    {"surface_lock_shadow_alloc_calls", CounterEntry::Kind::UnsignedCount, &Counters::surfaceLockShadowAllocCalls, nullptr, nullptr, 0.0},
    {"surface_lock_shadow_alloc_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::surfaceLockShadowAllocNs, nullptr, nullptr, 0.0},
    {"surface_lock_shadow_alloc_bytes", CounterEntry::Kind::UnsignedCount, &Counters::surfaceLockShadowAllocBytes, nullptr, nullptr, 0.0},
    {"surface_lock_shadow_copy_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::surfaceLockShadowCopyNs, nullptr, nullptr, 0.0},
    {"surface_lock_shadow_copy_bytes", CounterEntry::Kind::UnsignedCount, &Counters::surfaceLockShadowCopyBytes, nullptr, nullptr, 0.0},
    {"surface_lock_rect_discard_calls", CounterEntry::Kind::UnsignedCount, &Counters::surfaceLockRectDiscardCalls, nullptr, nullptr, 0.0},
    {"surface_lock_rect_bytes", CounterEntry::Kind::UnsignedCount, &Counters::surfaceLockRectBytes, nullptr, nullptr, 0.0},
    {"texture_lock_rect_calls", CounterEntry::Kind::UnsignedCount, &Counters::textureLockRectCalls, nullptr, nullptr, 0.0},
    {"texture_lock_rect_core_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::textureLockRectCoreNs, nullptr, nullptr, 0.0},
    {"texture_lock_rect_shadow_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::textureLockRectShadowNs, nullptr, nullptr, 0.0},
    {"texture_lock_rect_discard_calls", CounterEntry::Kind::UnsignedCount, &Counters::textureLockRectDiscardCalls, nullptr, nullptr, 0.0},
    {"texture_lock_rect_bytes", CounterEntry::Kind::UnsignedCount, &Counters::textureLockRectBytes, nullptr, nullptr, 0.0},
    {"texture_lock_discard_fill_cpu_ms", CounterEntry::Kind::Milliseconds, &Counters::textureLockDiscardFillNs, nullptr, nullptr, 0.0},
    {"texture_lock_discard_fill_bytes", CounterEntry::Kind::UnsignedCount, &Counters::textureLockDiscardFillBytes, nullptr, nullptr, 0.0},
    {"uniform_vs_consts_calls", CounterEntry::Kind::UnsignedCount, &Counters::uniformVsConstsCalls, nullptr, nullptr, 0.0},
    {"uniform_vs_consts_bytes", CounterEntry::Kind::UnsignedCount, &Counters::uniformVsConstsBytes, nullptr, nullptr, 0.0},
    {"uniform_ps_consts_calls", CounterEntry::Kind::UnsignedCount, &Counters::uniformPsConstsCalls, nullptr, nullptr, 0.0},
    {"uniform_ps_consts_bytes", CounterEntry::Kind::UnsignedCount, &Counters::uniformPsConstsBytes, nullptr, nullptr, 0.0},
    {"managed_texture_upload_blit_count", CounterEntry::Kind::UnsignedCount, &Counters::managedTextureUploadBlitCount, nullptr, nullptr, 0.0},
    {"managed_texture_upload_blit_bytes", CounterEntry::Kind::UnsignedCount, &Counters::managedTextureUploadBlitBytes, nullptr, nullptr, 0.0},
    {"uma_ring_active", CounterEntry::Kind::UnsignedCount, &Counters::umaRingActive, nullptr, nullptr, 0.0},
    {"uma_ring_buf_zero_copy_hits", CounterEntry::Kind::UnsignedCount, &Counters::umaRingBufZeroCopyHits, nullptr, nullptr, 0.0},
    {"uma_ring_buf_copy_fallbacks", CounterEntry::Kind::UnsignedCount, &Counters::umaRingBufCopyFallbacks, nullptr, nullptr, 0.0},
    {"uma_ring_tex_uploads", CounterEntry::Kind::UnsignedCount, &Counters::umaRingTexUploads, nullptr, nullptr, 0.0},
    {"uma_ring_tex_upload_bytes", CounterEntry::Kind::UnsignedCount, &Counters::umaRingTexUploadBytes, nullptr, nullptr, 0.0},
    {"uma_ring_tex_zero_copy_hits", CounterEntry::Kind::UnsignedCount, &Counters::umaRingTexZeroCopyHits, nullptr, nullptr, 0.0},
    {"texture_pixel_format_view_suppressed_rt_count", CounterEntry::Kind::UnsignedCount, &Counters::texturePixelFormatViewSuppressedRtCount, nullptr, nullptr, 0.0},
    {"texture_pixel_format_view_suppressed_rt_bytes", CounterEntry::Kind::UnsignedCount, &Counters::texturePixelFormatViewSuppressedRtBytes, nullptr, nullptr, 0.0},
    {"heap_alloc_count", CounterEntry::Kind::UnsignedCount, &Counters::heapAllocCount, nullptr, nullptr, 0.0},
    {"heap_bytes_allocated", CounterEntry::Kind::UnsignedCount, &Counters::heapBytesAllocated, nullptr, nullptr, 0.0},
    {"heap_instance_count", CounterEntry::Kind::UnsignedCount, &Counters::heapInstanceCount, nullptr, nullptr, 0.0},
    {"heap_direct_fallback_count", CounterEntry::Kind::UnsignedCount, &Counters::heapDirectFallbackCount, nullptr, nullptr, 0.0},
    {"heap_fragmentation_failure_count", CounterEntry::Kind::UnsignedCount, &Counters::heapFragmentationFailureCount, nullptr, nullptr, 0.0},
    {"heap_compaction_count", CounterEntry::Kind::UnsignedCount, &Counters::heapCompactionCount, nullptr, nullptr, 0.0},
    {"heap_alloc_failure_count", CounterEntry::Kind::UnsignedCount, &Counters::heapAllocFailureCount, nullptr, nullptr, 0.0},
    {"use_resource_calls", CounterEntry::Kind::UnsignedCount, &Counters::useResourceCalls, nullptr, nullptr, 0.0},
    {"surface_lock_shadow_pool_hits", CounterEntry::Kind::UnsignedCount, &Counters::surfaceLockShadowPoolHits, nullptr, nullptr, 0.0},
    {"surface_lock_shadow_pool_misses", CounterEntry::Kind::UnsignedCount, &Counters::surfaceLockShadowPoolMisses, nullptr, nullptr, 0.0},
    {"surface_lock_shadow_pool_evictions", CounterEntry::Kind::UnsignedCount, &Counters::surfaceLockShadowPoolEvictions, nullptr, nullptr, 0.0},
    {"prewarm_entries_loaded", CounterEntry::Kind::UnsignedCount, &Counters::prewarmEntriesLoaded, nullptr, nullptr, 0.0},
    {"prewarm_load_cpu_ns", CounterEntry::Kind::UnsignedCount, &Counters::prewarmLoadCpuNs, nullptr, nullptr, 0.0},
    {"prewarm_failure_corrupt", CounterEntry::Kind::UnsignedCount, &Counters::prewarmFailureCorrupt, nullptr, nullptr, 0.0},
    {"prewarm_failure_schema", CounterEntry::Kind::UnsignedCount, &Counters::prewarmFailureSchema, nullptr, nullptr, 0.0},
    {"prewarm_failure_lock_busy", CounterEntry::Kind::UnsignedCount, &Counters::prewarmFailureLockBusy, nullptr, nullptr, 0.0},
    {"prewarm_failure_missing", CounterEntry::Kind::UnsignedCount, &Counters::prewarmFailureMissing, nullptr, nullptr, 0.0},
    {"cold_compile_count_after_warm", CounterEntry::Kind::UnsignedCount, &Counters::coldCompileCountAfterWarm, nullptr, nullptr, 0.0},
    {"archive_bytes", CounterEntry::Kind::UnsignedCount, &Counters::archiveBytes, nullptr, nullptr, 0.0},
    {"prewarm_demoted_by_size", CounterEntry::Kind::UnsignedCount, &Counters::prewarmDemotedBySize, nullptr, nullptr, 0.0},
    {"prewarm_async_completion_cpu_ns", CounterEntry::Kind::UnsignedCount, &Counters::prewarmAsyncCompletionCpuNs, nullptr, nullptr, 0.0},
    {"prewarm_milestone_save_count", CounterEntry::Kind::UnsignedCount, &Counters::prewarmMilestoneSaveCount, nullptr, nullptr, 0.0},
    {"prewarm_save_skipped_debug_env_count", CounterEntry::Kind::UnsignedCount, &Counters::prewarmSaveSkippedDebugEnvCount, nullptr, nullptr, 0.0},
    {"shader_decoder_reject_truncated", CounterEntry::Kind::UnsignedCount, &Counters::shaderDecoderRejectTruncated, nullptr, nullptr, 0.0},
    {"shader_decoder_reject_unsupported_version", CounterEntry::Kind::UnsignedCount, &Counters::shaderDecoderRejectUnsupportedVersion, nullptr, nullptr, 0.0},
    {"shader_decoder_reject_oob_register", CounterEntry::Kind::UnsignedCount, &Counters::shaderDecoderRejectOobRegister, nullptr, nullptr, 0.0},
    {"shader_decoder_reject_missing_end", CounterEntry::Kind::UnsignedCount, &Counters::shaderDecoderRejectMissingEnd, nullptr, nullptr, 0.0},
    {"shader_decoder_reject_invalid_opcode", CounterEntry::Kind::UnsignedCount, &Counters::shaderDecoderRejectInvalidOpcode, nullptr, nullptr, 0.0},
    {"shader_decoder_reject_tempfloat16_unsupported", CounterEntry::Kind::UnsignedCount, &Counters::shaderDecoderRejectTempFloat16Unsupported, nullptr, nullptr, 0.0},
    {"shader_decoder_reject_label_unsupported", CounterEntry::Kind::UnsignedCount, &Counters::shaderDecoderRejectLabelUnsupported, nullptr, nullptr, 0.0},
    {"shader_decoder_reject_decl_usage_unsupported", CounterEntry::Kind::UnsignedCount, &Counters::shaderDecoderRejectDeclUsageUnsupported, nullptr, nullptr, 0.0},
    {"shader_decoder_reject_decl_method_unsupported", CounterEntry::Kind::UnsignedCount, &Counters::shaderDecoderRejectDeclMethodUnsupported, nullptr, nullptr, 0.0},
    {"render_pass_store_action_store", CounterEntry::Kind::UnsignedCount, &Counters::renderPassStoreActionStore, nullptr, nullptr, 0.0},
    {"render_pass_store_action_dontcare", CounterEntry::Kind::UnsignedCount, &Counters::renderPassStoreActionDontCare, nullptr, nullptr, 0.0},
    {"render_pass_store_action_resolve", CounterEntry::Kind::UnsignedCount, &Counters::renderPassStoreActionResolve, nullptr, nullptr, 0.0},
    {"render_pass_store_action_depth_store", CounterEntry::Kind::UnsignedCount, &Counters::renderPassStoreActionDepthStore, nullptr, nullptr, 0.0},
    {"render_pass_store_action_depth_dontcare", CounterEntry::Kind::UnsignedCount, &Counters::renderPassStoreActionDepthDontCare, nullptr, nullptr, 0.0},
    {"render_pass_store_action_stencil_store", CounterEntry::Kind::UnsignedCount, &Counters::renderPassStoreActionStencilStore, nullptr, nullptr, 0.0},
    {"render_pass_store_action_stencil_dontcare", CounterEntry::Kind::UnsignedCount, &Counters::renderPassStoreActionStencilDontCare, nullptr, nullptr, 0.0},
    // Historical boundary B2 — whole commit_chunk bridge-call latency in raw
    // nanoseconds. Sum + max + 3 percentiles.
    // Commit-replay offload path.
    {"sync_waits", CounterEntry::Kind::UnsignedCount, &Counters::syncWaits, nullptr, nullptr, 0.0},
    {"sync_wait_ms", CounterEntry::Kind::Milliseconds, &Counters::syncWaitNs, nullptr, nullptr, 0.0},
    {"sync_wait_max_ms", CounterEntry::Kind::Milliseconds, &Counters::syncWaitMaxNs, nullptr, nullptr, 0.0},
    {"sync_wait_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::syncWaitRing, 0.5},
    {"sync_wait_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::syncWaitRing, 0.95},
    {"sync_wait_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::syncWaitRing, 0.99},
    {"managed_buffer_uploads", CounterEntry::Kind::UnsignedCount, &Counters::managedBufferUploads, nullptr, nullptr, 0.0},
    {"managed_buffer_upload_bytes", CounterEntry::Kind::UnsignedCount, &Counters::managedBufferUploadBytes, nullptr, nullptr, 0.0},
    {"managed_buffer_backing_in_place", CounterEntry::Kind::UnsignedCount, &Counters::managedBufferBackingInPlace, nullptr, nullptr, 0.0},
    {"managed_buffer_backing_reuse", CounterEntry::Kind::UnsignedCount, &Counters::managedBufferBackingReuse, nullptr, nullptr, 0.0},
    {"managed_buffer_backing_fresh", CounterEntry::Kind::UnsignedCount, &Counters::managedBufferBackingFresh, nullptr, nullptr, 0.0},
    {"present_ordinal_boundary_waits", CounterEntry::Kind::UnsignedCount, &Counters::presentOrdinalBoundaryWaits, nullptr, nullptr, 0.0},
    {"present_ordinal_boundary_wait_ms", CounterEntry::Kind::Milliseconds, &Counters::presentOrdinalBoundaryWaitNs, nullptr, nullptr, 0.0},
    {"completed_present_ordinal", CounterEntry::Kind::UnsignedCount, &Counters::completedPresentOrdinal, nullptr, nullptr, 0.0},
    {"present_encoded", CounterEntry::Kind::UnsignedCount, &Counters::presentEncoded, nullptr, nullptr, 0.0},
    {"process_memory_samples", CounterEntry::Kind::UnsignedCount, &Counters::processMemorySamples, nullptr, nullptr, 0.0},
    {"process_memory_query_failures", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryQueryFailures, nullptr, nullptr, 0.0},
    {"process_memory_rss_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryRssBytes, nullptr, nullptr, 0.0},
    {"process_memory_rss_peak_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryRssPeakBytes, nullptr, nullptr, 0.0},
    {"process_memory_vm_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryVmBytes, nullptr, nullptr, 0.0},
    {"process_memory_vm_peak_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryVmPeakBytes, nullptr, nullptr, 0.0},
    {"process_memory_physical_footprint_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryPhysicalFootprintBytes, nullptr, nullptr, 0.0},
    {"process_memory_physical_footprint_peak_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryPhysicalFootprintPeakBytes, nullptr, nullptr, 0.0},
    {"process_memory_low4_mapped_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryLow4MappedBytes, nullptr, nullptr, 0.0},
    {"process_memory_low4_mapped_peak_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryLow4MappedPeakBytes, nullptr, nullptr, 0.0},
    {"process_memory_low4_largest_gap_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryLow4LargestGapBytes, nullptr, nullptr, 0.0},
    {"process_memory_low4_largest_gap_min_bytes", CounterEntry::Kind::UnsignedCount, &Counters::processMemoryLow4LargestGapMinBytes, nullptr, nullptr, 0.0},
    {"present_skipped", CounterEntry::Kind::UnsignedCount, &Counters::presentSkipped, nullptr, nullptr, 0.0},
    {"present_full", CounterEntry::Kind::UnsignedCount, &Counters::presentFullscreen, nullptr, nullptr, 0.0},
    {"present_source_checks", CounterEntry::Kind::UnsignedCount, &Counters::presentSourceChecks, nullptr, nullptr, 0.0},
    {"present_source_valid", CounterEntry::Kind::UnsignedCount, &Counters::presentSourceValid, nullptr, nullptr, 0.0},
    {"present_source_missing_surface", CounterEntry::Kind::UnsignedCount, &Counters::presentSourceMissingSurface, nullptr, nullptr, 0.0},
    {"present_source_missing_texture", CounterEntry::Kind::UnsignedCount, &Counters::presentSourceMissingTexture, nullptr, nullptr, 0.0},
    {"present_source_resolve", CounterEntry::Kind::UnsignedCount, &Counters::presentSourceResolve, nullptr, nullptr, 0.0},
    {"present_source_invalid_size", CounterEntry::Kind::UnsignedCount, &Counters::presentSourceInvalidSize, nullptr, nullptr, 0.0},
    {"present_source_handle", CounterEntry::Kind::Hex64, &Counters::presentSourceHandle, nullptr, nullptr, 0.0},
    {"present_source_texture", CounterEntry::Kind::Hex64, &Counters::presentSourceTextureHandle, nullptr, nullptr, 0.0},
    {"present_source_size", CounterEntry::Kind::WidthByHeight, &Counters::presentSourceWidth, &Counters::presentSourceHeight, nullptr, 0.0},
    {"present_source_fmt", CounterEntry::Kind::UnsignedCount, &Counters::presentSourceFormat, nullptr, nullptr, 0.0},
    {"present_source_samples", CounterEntry::Kind::UnsignedCount, &Counters::presentSourceSampleCount, nullptr, nullptr, 0.0},
    {"present_pass", CounterEntry::Kind::UnsignedCount, &Counters::presentPass, nullptr, nullptr, 0.0},
    {"present_src", CounterEntry::Kind::WidthByHeight, &Counters::presentPassSrcWidth, &Counters::presentPassSrcHeight, nullptr, 0.0},
    {"present_dst", CounterEntry::Kind::WidthByHeight, &Counters::presentPassDstWidth, &Counters::presentPassDstHeight, nullptr, 0.0},
    {"present_dst_max", CounterEntry::Kind::WidthByHeight, &Counters::presentPassDstMaxWidth, &Counters::presentPassDstMaxHeight, nullptr, 0.0},
    {"present_schedule_requested_sync", CounterEntry::Kind::UnsignedCount, &Counters::presentScheduleRequestedSync, nullptr, nullptr, 0.0},
    {"present_schedule_requested_immediate", CounterEntry::Kind::UnsignedCount, &Counters::presentScheduleRequestedImmediate, nullptr, nullptr, 0.0},
    {"present_schedule_after_minimum_duration", CounterEntry::Kind::UnsignedCount, &Counters::presentScheduleAfterMinimumDuration, nullptr, nullptr, 0.0},
    {"present_schedule_immediate", CounterEntry::Kind::UnsignedCount, &Counters::presentScheduleImmediate, nullptr, nullptr, 0.0},
    {"present_minimum_duration_ms", CounterEntry::Kind::Milliseconds, &Counters::presentMinimumDurationNs, nullptr, nullptr, 0.0},
    {"present_minimum_duration_max_ms", CounterEntry::Kind::Milliseconds, &Counters::presentMinimumDurationMaxNs, nullptr, nullptr, 0.0},
    {"present_acquire_waits", CounterEntry::Kind::UnsignedCount, &Counters::presentAcquireWaits, nullptr, nullptr, 0.0},
    {"present_acquire_wait_ms", CounterEntry::Kind::Milliseconds, &Counters::presentAcquireWaitNs, nullptr, nullptr, 0.0},
    {"present_acquire_wait_max_ms", CounterEntry::Kind::Milliseconds, &Counters::presentAcquireWaitMaxNs, nullptr, nullptr, 0.0},
    {"present_acquire_wait_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentAcquireWaitRing, 0.5},
    {"present_acquire_wait_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentAcquireWaitRing, 0.95},
    {"present_acquire_wait_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentAcquireWaitRing, 0.99},
    {"present_acquire_slow_waits", CounterEntry::Kind::UnsignedCount, &Counters::presentAcquireSlowWaits, nullptr, nullptr, 0.0},
    {"present_async_acquire_waits", CounterEntry::Kind::UnsignedCount, &Counters::presentAsyncAcquireWaits, nullptr, nullptr, 0.0},
    {"present_async_acquire_wait_ms", CounterEntry::Kind::Milliseconds, &Counters::presentAsyncAcquireWaitNs, nullptr, nullptr, 0.0},
    {"present_async_acquire_wait_max_ms", CounterEntry::Kind::Milliseconds, &Counters::presentAsyncAcquireWaitMaxNs, nullptr, nullptr, 0.0},
    {"present_async_acquire_wait_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentAsyncAcquireWaitRing, 0.5},
    {"present_async_acquire_wait_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentAsyncAcquireWaitRing, 0.95},
    {"present_async_acquire_wait_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentAsyncAcquireWaitRing, 0.99},
    {"present_async_acquire_slow_waits", CounterEntry::Kind::UnsignedCount, &Counters::presentAsyncAcquireSlowWaits, nullptr, nullptr, 0.0},
    {"present_token_waits", CounterEntry::Kind::UnsignedCount, &Counters::presentTokenWaits, nullptr, nullptr, 0.0},
    {"present_token_wait_ms", CounterEntry::Kind::Milliseconds, &Counters::presentTokenWaitNs, nullptr, nullptr, 0.0},
    {"present_token_wait_max_ms", CounterEntry::Kind::Milliseconds, &Counters::presentTokenWaitMaxNs, nullptr, nullptr, 0.0},
    {"present_token_wait_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentTokenWaitRing, 0.5},
    {"present_token_wait_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentTokenWaitRing, 0.95},
    {"present_token_wait_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentTokenWaitRing, 0.99},
    {"present_token_slow_waits", CounterEntry::Kind::UnsignedCount, &Counters::presentTokenSlowWaits, nullptr, nullptr, 0.0},
    {"present_preacquire_requests", CounterEntry::Kind::UnsignedCount, &Counters::presentPreAcquireRequests, nullptr, nullptr, 0.0},
    {"present_preacquire_hits", CounterEntry::Kind::UnsignedCount, &Counters::presentPreAcquireHits, nullptr, nullptr, 0.0},
    {"present_preacquire_misses", CounterEntry::Kind::UnsignedCount, &Counters::presentPreAcquireMisses, nullptr, nullptr, 0.0},
    {"present_preacquire_wait_ms", CounterEntry::Kind::Milliseconds, &Counters::presentPreAcquireWaitNs, nullptr, nullptr, 0.0},
    {"present_preacquire_wait_max_ms", CounterEntry::Kind::Milliseconds, &Counters::presentPreAcquireWaitMaxNs, nullptr, nullptr, 0.0},
    {"present_preacquire_wait_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentPreAcquireWaitRing, 0.5},
    {"present_preacquire_wait_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentPreAcquireWaitRing, 0.95},
    {"present_preacquire_wait_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentPreAcquireWaitRing, 0.99},
    {"present_set_props_waits", CounterEntry::Kind::UnsignedCount, &Counters::presentSetPropsWaits, nullptr, nullptr, 0.0},
    {"present_set_props_wait_ms", CounterEntry::Kind::Milliseconds, &Counters::presentSetPropsWaitNs, nullptr, nullptr, 0.0},
    {"present_set_props_wait_p50_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentSetPropsWaitRing, 0.5},
    {"present_set_props_wait_p95_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentSetPropsWaitRing, 0.95},
    {"present_set_props_wait_p99_ms", CounterEntry::Kind::PercentileMs, nullptr, nullptr, &Counters::presentSetPropsWaitRing, 0.99},
    // R-BACK-39.2 (Task B11, L1) — frame-graph observe-path counters.
};
// clang-format on

}  // namespace

void report() {
  if (!enabled()) {
    return;
  }
  const Counters& c = counters();
  std::string line;
  line.reserve(65536);
  line += "[dxmt9-perf]";
  const observations::DiagnosticContext reportContext;
  // Reserve the complete projection destination before loading counters. This
  // keeps the trace report all-or-nothing without changing legacy acquisition.
  observations::ValueBatch valueBatch(reportContext);
  for (const auto& e : kCounterTable) {
    // One load/evaluation feeds both exact native output and legacy formatting.
    const auto percentile = e.ringField ? (c.*e.ringField).observePercentile(e.percentile)
                                        : PercentileRing::Observation{};
    const auto acquired = e.atomicField ? load(c.*e.atomicField) : percentile.value;
    if (e.ringField) {
      char key[128]{};
      std::snprintf(key, sizeof(key), "%s.samples", e.key);
      valueBatch.value(observations::Source::PerfReport, key, percentile.samples,
                       "count:percentile-population");
    }
    const auto second = e.field2 ? load(c.*e.field2) : 0;
    const char* semantics =
        e.kind == CounterEntry::Kind::Milliseconds ? "ns:source-defined"
        : e.kind == CounterEntry::Kind::PercentileMs || e.kind == CounterEntry::Kind::PercentileNs
            ? "ns:percentile-ring"
        : e.kind == CounterEntry::Kind::Hex64         ? "id:latest"
        : e.kind == CounterEntry::Kind::WidthByHeight ? "pixels:latest"
                                                      : "integer:source-defined";
    valueBatch.value(observations::Source::PerfReport, e.key, acquired, semantics);
    if (e.field2) {
      char key[128]{};
      std::snprintf(key, sizeof(key), "%s.height", e.key);
      valueBatch.value(observations::Source::PerfReport, key, second, "pixels:latest");
    }
    char field[128]{};
    switch (e.kind) {
      case CounterEntry::Kind::UnsignedCount:
        std::snprintf(field, sizeof(field), " %s=%llu", e.key,
                      static_cast<unsigned long long>(acquired));
        break;
      case CounterEntry::Kind::Milliseconds:
        std::snprintf(field, sizeof(field), " %s=%.3f", e.key,
                      static_cast<double>(acquired) / 1000000.0);
        break;
      case CounterEntry::Kind::Hex64:
        std::snprintf(field, sizeof(field), " %s=0x%llx", e.key,
                      static_cast<unsigned long long>(acquired));
        break;
      case CounterEntry::Kind::WidthByHeight:
        std::snprintf(field, sizeof(field), " %s=%llux%llu", e.key,
                      static_cast<unsigned long long>(acquired),
                      static_cast<unsigned long long>(second));
        break;
      case CounterEntry::Kind::PercentileMs:
        std::snprintf(field, sizeof(field), " %s=%.3f", e.key,
                      static_cast<double>(acquired) / 1000000.0);
        break;
      case CounterEntry::Kind::PercentileNs:
        std::snprintf(field, sizeof(field), " %s=%llu", e.key,
                      static_cast<unsigned long long>(acquired));
        break;
    }
    line += field;
  }
  constexpr std::size_t kValueBatchRows = [&] {
    std::size_t count = 0;
    for (const auto& entry : kCounterTable) {
      count += 1u + (entry.ringField ? 1u : 0u) + (entry.field2 ? 1u : 0u);
    }
    return count;
  }();
  static_assert(kValueBatchRows <= observations::ValueBatch::capacity);
  valueBatch.commit();
  line += '\n';
  std::fwrite(line.data(), 1, line.size(), stderr);
  std::fflush(stderr);
}

}  // namespace dxmt9::perf::detail
