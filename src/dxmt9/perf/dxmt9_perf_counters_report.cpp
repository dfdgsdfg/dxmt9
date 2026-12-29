#include "dxmt9_perf_counters.hpp"
#include "observations/diagnostic_sink.hpp"
#include "observations/value_batch.hpp"

#include "dxmt9_perf_counters_internal.hpp"
#include "util_overloaded.hpp"

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <iterator>
#include <string>
#include <variant>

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
  struct UnsignedCount {
    std::atomic<std::uint64_t> Counters::* field;
  };
  struct Milliseconds {
    std::atomic<std::uint64_t> Counters::* field;
  };
  struct Hex64 {
    std::atomic<std::uint64_t> Counters::* field;
  };
  struct WidthByHeight {
    std::atomic<std::uint64_t> Counters::* width;
    std::atomic<std::uint64_t> Counters::* height;
  };
  struct PercentileMs {
    PercentileRing Counters::* ring;
    double percentile;
  };
  using Source = std::variant<UnsignedCount, Milliseconds, Hex64, WidthByHeight, PercentileMs>;

  const char* key;
  Source source;
};

// clang-format off
constexpr CounterEntry kCounterTable[] = {
    {"stretch_copy", CounterEntry::UnsignedCount{&Counters::stretchBlitCopy}},
    {"stretch_pass", CounterEntry::UnsignedCount{&Counters::stretchRenderPass}},
    {"stretch_full", CounterEntry::UnsignedCount{&Counters::stretchFullscreen}},
    {"command_buffers", CounterEntry::UnsignedCount{&Counters::commandBuffers}},
    {"gpu_command_buffer_errors", CounterEntry::UnsignedCount{&Counters::gpuCommandBufferErrors}},
    {"metal_buffers", CounterEntry::UnsignedCount{&Counters::metalBuffers}},
    {"metal_buffer_bytes", CounterEntry::UnsignedCount{&Counters::metalBufferBytes}},
    {"pipeline_builds", CounterEntry::UnsignedCount{&Counters::pipelineBuilds}},
    {"pipeline_hit_draw", CounterEntry::UnsignedCount{&Counters::pipelineHitDraw}},
    {"pipeline_hit_fill", CounterEntry::UnsignedCount{&Counters::pipelineHitFill}},
    {"pipeline_hit_stretch", CounterEntry::UnsignedCount{&Counters::pipelineHitStretch}},
    {"pipeline_miss_draw", CounterEntry::UnsignedCount{&Counters::pipelineMissDraw}},
    {"pipeline_miss_fill", CounterEntry::UnsignedCount{&Counters::pipelineMissFill}},
    {"pipeline_miss_stretch", CounterEntry::UnsignedCount{&Counters::pipelineMissStretch}},
    {"pipeline_build_draw", CounterEntry::UnsignedCount{&Counters::pipelineBuildDraw}},
    {"pipeline_build_fill", CounterEntry::UnsignedCount{&Counters::pipelineBuildFill}},
    {"pipeline_build_stretch", CounterEntry::UnsignedCount{&Counters::pipelineBuildStretch}},
    {"pipeline_build_present", CounterEntry::UnsignedCount{&Counters::pipelineBuildPresent}},
    {"source_library_entries", CounterEntry::UnsignedCount{&Counters::sourceLibraryEntries}},
    {"source_library_entries_max", CounterEntry::UnsignedCount{&Counters::sourceLibraryEntriesMax}},
    {"pso_cache_probe_lookups", CounterEntry::UnsignedCount{&Counters::psoCacheProbeLookups}},
    {"pso_cache_probe_hits", CounterEntry::UnsignedCount{&Counters::psoCacheProbeHits}},
    {"pso_cache_probe_misses", CounterEntry::UnsignedCount{&Counters::psoCacheProbeMisses}},
    {"pso_cache_probe_stale", CounterEntry::UnsignedCount{&Counters::psoCacheProbeStale}},
    {"pso_cache_final_lookups", CounterEntry::UnsignedCount{&Counters::psoCacheFinalLookups}},
    {"pso_cache_final_hits", CounterEntry::UnsignedCount{&Counters::psoCacheFinalHits}},
    {"pso_cache_final_misses", CounterEntry::UnsignedCount{&Counters::psoCacheFinalMisses}},
    {"pso_cache_final_insertions", CounterEntry::UnsignedCount{&Counters::psoCacheFinalInsertions}},
    {"pso_cache_final_hits_after_source", CounterEntry::UnsignedCount{&Counters::psoCacheFinalHitsAfterSource}},
    {"pso_cache_source_generation_attempts", CounterEntry::UnsignedCount{&Counters::psoCacheSourceGenerationAttempts}},
    {"pso_cache_source_generation_success", CounterEntry::UnsignedCount{&Counters::psoCacheSourceGenerationSuccess}},
    {"pso_cache_source_generation_failure", CounterEntry::UnsignedCount{&Counters::psoCacheSourceGenerationFailure}},
    {"pso_cache_source_generation_bytes", CounterEntry::UnsignedCount{&Counters::psoCacheSourceGenerationBytes}},
    {"pso_cache_source_library_lookups", CounterEntry::UnsignedCount{&Counters::psoCacheSourceLibraryLookups}},
    {"pso_cache_source_library_hits", CounterEntry::UnsignedCount{&Counters::psoCacheSourceLibraryHits}},
    {"pso_cache_source_library_misses", CounterEntry::UnsignedCount{&Counters::psoCacheSourceLibraryMisses}},
    {"pso_cache_source_library_insertions", CounterEntry::UnsignedCount{&Counters::psoCacheSourceLibraryInsertions}},
    {"pso_cache_diagnostic_tracker_overflow", CounterEntry::UnsignedCount{&Counters::psoCacheDiagnosticTrackerOverflow}},
    {"pso_cache_distinct_source_tuples", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctSourceTuples}},
    {"pso_cache_max_final_fanout_per_source_tuple", CounterEntry::UnsignedCount{&Counters::psoCacheMaxFinalFanoutPerSourceTuple}},
    {"pso_cache_distinct_backend_identities", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctBackendIdentities}},
    {"pso_backend_distinct_vertex_shader_identities", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctVertexShaderIdentities}},
    {"pso_backend_distinct_pixel_shader_identities", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctPixelShaderIdentities}},
    {"pso_backend_distinct_clip_plane_masks", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctClipPlaneMasks}},
    {"pso_backend_distinct_vertex_layouts", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctVertexLayouts}},
    {"pso_backend_distinct_vertex_element_layouts", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctVertexElementLayouts}},
    {"pso_backend_distinct_stream0_offsets", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctStream0Offsets}},
    {"pso_backend_distinct_extra_stream_offset_shapes", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctExtraStreamOffsetShapes}},
    {"pso_backend_distinct_stream0_strides", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctStream0Strides}},
    {"pso_backend_distinct_extra_stream_stride_shapes", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctExtraStreamStrideShapes}},
    {"pso_backend_distinct_fvfs", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctFvfs}},
    {"pso_backend_distinct_depth_formats", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctDepthFormats}},
    {"pso_backend_distinct_stencil_formats", CounterEntry::UnsignedCount{&Counters::psoBackendDistinctStencilFormats}},
    {"pso_cache_distinct_vertex_sources", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctVertexSources}},
    {"pso_cache_distinct_fragment_sources", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctFragmentSources}},
    {"pso_cache_distinct_vsout_shapes", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctVsoutShapes}},
    {"pso_cache_distinct_texture_masks", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctTextureMasks}},
    {"pso_cache_distinct_texture_types", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctTextureTypes}},
    {"pso_cache_distinct_sampled_depth_shapes", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctSampledDepthShapes}},
    {"pso_cache_distinct_fetch4_shapes", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctFetch4Shapes}},
    {"pso_cache_distinct_x8_shapes", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctX8Shapes}},
    {"pso_cache_distinct_sample_counts", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctSampleCounts}},
    {"pso_cache_distinct_color_format_shapes", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctColorFormatShapes}},
    {"pso_cache_distinct_blend_shapes", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctBlendShapes}},
    {"pso_cache_distinct_depth_stencil_shapes", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctDepthStencilShapes}},
    {"pso_cache_distinct_mode_bits", CounterEntry::UnsignedCount{&Counters::psoCacheDistinctModeBits}},
    {"pipeline_build_fail_draw", CounterEntry::UnsignedCount{&Counters::pipelineBuildFailDraw}},
    {"pipeline_build_fail_library", CounterEntry::UnsignedCount{&Counters::pipelineBuildFailLibrary}},
    {"pipeline_build_fail_function", CounterEntry::UnsignedCount{&Counters::pipelineBuildFailFunction}},
    {"pipeline_build_fail_pso", CounterEntry::UnsignedCount{&Counters::pipelineBuildFailPso}},
    {"pipeline_air_pso_msl_fallback",
     CounterEntry::UnsignedCount{&Counters::pipelineAirPsoMslFallback}},
    {"pipeline_air_pso_msl_fallback_recovered",
     CounterEntry::UnsignedCount{&Counters::pipelineAirPsoMslFallbackRecovered}},
    {"render_pass_begin", CounterEntry::UnsignedCount{&Counters::renderPassBegin}},
    {"render_pass_end", CounterEntry::UnsignedCount{&Counters::renderPassEnd}},
    {"render_split_final", CounterEntry::UnsignedCount{&Counters::renderSplitFinal}},
    {"render_split_rt_change", CounterEntry::UnsignedCount{&Counters::renderSplitRenderTargetChange}},
    {"render_split_hazard", CounterEntry::UnsignedCount{&Counters::renderSplitHazard}},
    {"render_split_clear", CounterEntry::UnsignedCount{&Counters::renderSplitClearBarrier}},
    {"render_split_surface_copy", CounterEntry::UnsignedCount{&Counters::renderSplitSurfaceCopy}},
    {"render_split_stretch", CounterEntry::UnsignedCount{&Counters::renderSplitStretchRect}},
    {"render_split_readback", CounterEntry::UnsignedCount{&Counters::renderSplitReadback}},
    {"render_split_color_fill", CounterEntry::UnsignedCount{&Counters::renderSplitColorFill}},
    {"render_split_present", CounterEntry::UnsignedCount{&Counters::renderSplitPresent}},
    {"render_split_present_acquire", CounterEntry::UnsignedCount{&Counters::renderSplitPresentAcquire}},
    {"render_split_tile_midpass", CounterEntry::UnsignedCount{&Counters::renderSplitTileMidPassIneligible}},
    {"render_split_ordered_control", CounterEntry::UnsignedCount{&Counters::renderSplitOrderedControl}},
    {"render_split_query", CounterEntry::UnsignedCount{&Counters::renderSplitQuery}},
    {"render_split_upload", CounterEntry::UnsignedCount{&Counters::renderSplitUpload}},
    {"render_split_island", CounterEntry::UnsignedCount{&Counters::renderSplitIsland}},
    {"draw_calls", CounterEntry::UnsignedCount{&Counters::drawCalls}},
    {"draw_repeat_candidates", CounterEntry::UnsignedCount{&Counters::drawRepeatCandidates}},
    {"draw_repeat_no_stage_in", CounterEntry::UnsignedCount{&Counters::drawRepeatNoStageIn}},
    {"draw_repeat_overrides", CounterEntry::UnsignedCount{&Counters::drawRepeatOverrides}},
    {"draw_repeated_indexed", CounterEntry::UnsignedCount{&Counters::drawRepeatedIndexed}},
    {"draw_shared_up_calls", CounterEntry::UnsignedCount{&Counters::drawSharedUpCalls}},
    {"draw_shared_up_bytes", CounterEntry::UnsignedCount{&Counters::drawSharedUpBytes}},
    {"pso_memo_probes", CounterEntry::UnsignedCount{&Counters::psoMemoProbes}},
    {"pso_memo_hits", CounterEntry::UnsignedCount{&Counters::psoMemoHits}},
    {"const_flat_direct_binds", CounterEntry::UnsignedCount{&Counters::flatDirectBinds}},
    {"const_flat_hash_bytes", CounterEntry::UnsignedCount{&Counters::flatHashBytes}},
    {"const_flat_cache_hits", CounterEntry::UnsignedCount{&Counters::flatCacheHits}},
    {"const_flat_upload_bytes", CounterEntry::UnsignedCount{&Counters::flatUploadBytes}},
    {"const_flat_shadow_bytes", CounterEntry::UnsignedCount{&Counters::flatShadowBytes}},
    {"const_bank_shadow_bytes", CounterEntry::UnsignedCount{&Counters::bankShadowBytes}},
    {"draw_indexed", CounterEntry::UnsignedCount{&Counters::drawIndexedCalls}},
    {"draw_expanded_indexed", CounterEntry::UnsignedCount{&Counters::drawExpandedIndexedCalls}},
    {"draw_primitives", CounterEntry::UnsignedCount{&Counters::drawPrimitiveCount}},
    {"draw_triangles", CounterEntry::UnsignedCount{&Counters::drawTriangleEstimate}},
    {"draw_vertices", CounterEntry::UnsignedCount{&Counters::drawVertexCount}},
    {"draw_up_vertex_bytes", CounterEntry::UnsignedCount{&Counters::drawUpVertexBytes}},
    {"draw_up_index_bytes", CounterEntry::UnsignedCount{&Counters::drawUpIndexBytes}},
    {"gpu_command_buffer_time_ms", CounterEntry::Milliseconds{&Counters::gpuCommandBufferTimeNs}},
    {"gpu_command_buffer_time_max_ms", CounterEntry::Milliseconds{&Counters::gpuCommandBufferTimeMaxNs}},
    {"gpu_command_buffer_time_samples", CounterEntry::UnsignedCount{&Counters::gpuCommandBufferTimeSamples}},
    {"gpu_command_buffer_time_p50_ms", CounterEntry::PercentileMs{&Counters::gpuCommandBufferTimeRing, 0.5}},
    {"gpu_command_buffer_time_p95_ms", CounterEntry::PercentileMs{&Counters::gpuCommandBufferTimeRing, 0.95}},
    {"gpu_command_buffer_time_p99_ms", CounterEntry::PercentileMs{&Counters::gpuCommandBufferTimeRing, 0.99}},
    {"shader_variant_key_hash_cpu_ms", CounterEntry::Milliseconds{&Counters::shaderVariantKeyHashCpuNs}},
    {"shader_variant_key_hash_cpu_max_ms", CounterEntry::Milliseconds{&Counters::shaderVariantKeyHashCpuMaxNs}},
    {"shader_variant_key_hash_cpu_p50_ms", CounterEntry::PercentileMs{&Counters::shaderVariantKeyHashCpuRing, 0.5}},
    {"shader_variant_key_hash_cpu_p95_ms", CounterEntry::PercentileMs{&Counters::shaderVariantKeyHashCpuRing, 0.95}},
    {"shader_variant_key_hash_cpu_p99_ms", CounterEntry::PercentileMs{&Counters::shaderVariantKeyHashCpuRing, 0.99}},
    {"d3d9_buffer_lock_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockCalls}},
    {"d3d9_buffer_lock_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferLockNs}},
    {"d3d9_buffer_lock_max_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferLockMaxNs}},
    {"d3d9_buffer_lock_p50_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferLockRing, 0.5}},
    {"d3d9_buffer_lock_p95_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferLockRing, 0.95}},
    {"d3d9_buffer_lock_p99_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferLockRing, 0.99}},
    {"d3d9_buffer_lock_bytes", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockBytes}},
    {"d3d9_buffer_lock_discard", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockDiscard}},
    {"d3d9_buffer_lock_nooverwrite", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockNoOverwrite}},
    {"d3d9_buffer_lock_readonly", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockReadOnly}},
    {"d3d9_buffer_lock_plain", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockPlain}},
    {"d3d9_buffer_lock_full_resource", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockFullResource}},
    {"d3d9_buffer_lock_shadow", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockShadow}},
    {"d3d9_buffer_lock_shadow_bytes", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockShadowBytes}},
    {"d3d9_buffer_lock_shadow_alloc_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferLockShadowAllocNs}},
    {"d3d9_buffer_lock_shadow_alloc_max_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferLockShadowAllocMaxNs}},
    {"d3d9_buffer_lock_shadow_alloc_p50_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferLockShadowAllocRing, 0.5}},
    {"d3d9_buffer_lock_shadow_alloc_p95_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferLockShadowAllocRing, 0.95}},
    {"d3d9_buffer_lock_shadow_alloc_p99_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferLockShadowAllocRing, 0.99}},
    {"d3d9_buffer_lock_shadow_copy_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferLockShadowCopyNs}},
    {"d3d9_buffer_lock_shadow_copy_max_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferLockShadowCopyMaxNs}},
    {"d3d9_buffer_lock_shadow_copy_p50_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferLockShadowCopyRing, 0.5}},
    {"d3d9_buffer_lock_shadow_copy_p95_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferLockShadowCopyRing, 0.95}},
    {"d3d9_buffer_lock_shadow_copy_p99_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferLockShadowCopyRing, 0.99}},
    {"d3d9_buffer_lock_default_pool", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockDefaultPool}},
    {"d3d9_buffer_lock_managed_pool", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockManagedPool}},
    {"d3d9_buffer_lock_systemmem_pool", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockSystemMemPool}},
    {"d3d9_buffer_lock_scratch_pool", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockScratchPool}},
    {"d3d9_buffer_lock_dynamic", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockDynamic}},
    {"d3d9_buffer_lock_writeonly", CounterEntry::UnsignedCount{&Counters::d3d9BufferLockWriteOnly}},
    {"d3d9_buffer_unlock_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUnlockCalls}},
    {"d3d9_buffer_unlock_cpu_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUnlockCpuNs}},
    {"d3d9_buffer_unlock_cpu_max_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUnlockCpuMaxNs}},
    {"d3d9_buffer_unlock_cpu_p50_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferUnlockCpuRing, 0.5}},
    {"d3d9_buffer_unlock_cpu_p95_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferUnlockCpuRing, 0.95}},
    {"d3d9_buffer_unlock_cpu_p99_ms", CounterEntry::PercentileMs{&Counters::d3d9BufferUnlockCpuRing, 0.99}},
    {"d3d9_buffer_unlock_writeback_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUnlockWritebackNs}},
    {"d3d9_buffer_unlock_writeback_max_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUnlockWritebackMaxNs}},
    {"d3d9_buffer_unlock_writeback_bytes", CounterEntry::UnsignedCount{&Counters::d3d9BufferUnlockWritebackBytes}},
    {"d3d9_buffer_unlock_core_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUnlockCoreNs}},
    {"d3d9_buffer_unlock_core_max_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUnlockCoreMaxNs}},
    {"d3d9_buffer_unlock_upload_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUnlockUploadCalls}},
    {"d3d9_buffer_unlock_readonly_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUnlockReadonlyCalls}},
    {"d3d9_buffer_unlock_shadow_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUnlockShadowCalls}},
    {"d3d9_buffer_upload_full_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadFullCalls}},
    {"d3d9_buffer_upload_full_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUploadFullNs}},
    {"d3d9_buffer_upload_full_max_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUploadFullMaxNs}},
    {"d3d9_buffer_upload_full_bytes", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadFullBytes}},
    {"d3d9_buffer_upload_full_default_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadFullDefaultCalls}},
    {"d3d9_buffer_upload_full_default_bytes", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadFullDefaultBytes}},
    {"d3d9_buffer_upload_full_managed_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadFullManagedCalls}},
    {"d3d9_buffer_upload_full_managed_bytes", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadFullManagedBytes}},
    {"d3d9_buffer_upload_range_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadRangeCalls}},
    {"d3d9_buffer_upload_range_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUploadRangeNs}},
    {"d3d9_buffer_upload_range_max_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUploadRangeMaxNs}},
    {"d3d9_buffer_upload_range_bytes", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadRangeBytes}},
    {"d3d9_buffer_upload_range_discard_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadRangeDiscardCalls}},
    {"d3d9_buffer_upload_range_discard_bytes", CounterEntry::UnsignedCount{&Counters::d3d9BufferUploadRangeDiscardBytes}},
    {"d3d9_buffer_unmap_calls", CounterEntry::UnsignedCount{&Counters::d3d9BufferUnmapCalls}},
    {"d3d9_buffer_unmap_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUnmapNs}},
    {"d3d9_buffer_unmap_max_ms", CounterEntry::Milliseconds{&Counters::d3d9BufferUnmapMaxNs}},
    {"surface_lock_rect_calls", CounterEntry::UnsignedCount{&Counters::surfaceLockRectCalls}},
    {"surface_lock_rect_core_cpu_ms", CounterEntry::Milliseconds{&Counters::surfaceLockRectCoreNs}},
    {"surface_lock_rect_shadow_cpu_ms", CounterEntry::Milliseconds{&Counters::surfaceLockRectShadowNs}},
    {"surface_lock_shadow_alloc_calls", CounterEntry::UnsignedCount{&Counters::surfaceLockShadowAllocCalls}},
    {"surface_lock_shadow_alloc_cpu_ms", CounterEntry::Milliseconds{&Counters::surfaceLockShadowAllocNs}},
    {"surface_lock_shadow_alloc_bytes", CounterEntry::UnsignedCount{&Counters::surfaceLockShadowAllocBytes}},
    {"surface_lock_shadow_copy_cpu_ms", CounterEntry::Milliseconds{&Counters::surfaceLockShadowCopyNs}},
    {"surface_lock_shadow_copy_bytes", CounterEntry::UnsignedCount{&Counters::surfaceLockShadowCopyBytes}},
    {"surface_lock_rect_discard_calls", CounterEntry::UnsignedCount{&Counters::surfaceLockRectDiscardCalls}},
    {"surface_lock_rect_bytes", CounterEntry::UnsignedCount{&Counters::surfaceLockRectBytes}},
    {"texture_lock_rect_calls", CounterEntry::UnsignedCount{&Counters::textureLockRectCalls}},
    {"texture_lock_rect_core_cpu_ms", CounterEntry::Milliseconds{&Counters::textureLockRectCoreNs}},
    {"texture_lock_rect_shadow_cpu_ms", CounterEntry::Milliseconds{&Counters::textureLockRectShadowNs}},
    {"texture_lock_rect_discard_calls", CounterEntry::UnsignedCount{&Counters::textureLockRectDiscardCalls}},
    {"texture_lock_rect_bytes", CounterEntry::UnsignedCount{&Counters::textureLockRectBytes}},
    {"texture_lock_discard_fill_cpu_ms", CounterEntry::Milliseconds{&Counters::textureLockDiscardFillNs}},
    {"texture_lock_discard_fill_bytes", CounterEntry::UnsignedCount{&Counters::textureLockDiscardFillBytes}},
    {"uniform_vs_consts_calls", CounterEntry::UnsignedCount{&Counters::uniformVsConstsCalls}},
    {"uniform_vs_consts_bytes", CounterEntry::UnsignedCount{&Counters::uniformVsConstsBytes}},
    {"uniform_ps_consts_calls", CounterEntry::UnsignedCount{&Counters::uniformPsConstsCalls}},
    {"uniform_ps_consts_bytes", CounterEntry::UnsignedCount{&Counters::uniformPsConstsBytes}},
    {"uma_ring_active", CounterEntry::UnsignedCount{&Counters::umaRingActive}},
    {"uma_ring_buf_zero_copy_hits", CounterEntry::UnsignedCount{&Counters::umaRingBufZeroCopyHits}},
    {"uma_ring_buf_copy_fallbacks", CounterEntry::UnsignedCount{&Counters::umaRingBufCopyFallbacks}},
    {"uma_ring_buf_copy_bytes", CounterEntry::UnsignedCount{&Counters::umaRingBufCopyBytes}},
    {"uma_ring_buf_discard_copy_bytes", CounterEntry::UnsignedCount{&Counters::umaRingBufDiscardCopyBytes}},
    {"uma_ring_buf_append_copy_bytes", CounterEntry::UnsignedCount{&Counters::umaRingBufAppendCopyBytes}},
    {"uma_ring_buf_unavailable_bytes", CounterEntry::UnsignedCount{&Counters::umaRingBufUnavailableBytes}},
    {"direct_ring_allocated_bytes", CounterEntry::UnsignedCount{&Counters::directRingAllocatedBytes}},
    {"direct_ring_adaptive", CounterEntry::UnsignedCount{&Counters::directRingAdaptive}},
    {"uma_ring_tex_uploads", CounterEntry::UnsignedCount{&Counters::umaRingTexUploads}},
    {"uma_ring_tex_upload_bytes", CounterEntry::UnsignedCount{&Counters::umaRingTexUploadBytes}},
    {"uma_ring_tex_zero_copy_hits", CounterEntry::UnsignedCount{&Counters::umaRingTexZeroCopyHits}},
    {"texture_pixel_format_view_suppressed_rt_count", CounterEntry::UnsignedCount{&Counters::texturePixelFormatViewSuppressedRtCount}},
    {"texture_pixel_format_view_suppressed_rt_bytes", CounterEntry::UnsignedCount{&Counters::texturePixelFormatViewSuppressedRtBytes}},
    {"heap_alloc_count", CounterEntry::UnsignedCount{&Counters::heapAllocCount}},
    {"heap_bytes_allocated", CounterEntry::UnsignedCount{&Counters::heapBytesAllocated}},
    {"heap_instance_count", CounterEntry::UnsignedCount{&Counters::heapInstanceCount}},
    {"heap_direct_fallback_count", CounterEntry::UnsignedCount{&Counters::heapDirectFallbackCount}},
    {"heap_fragmentation_failure_count", CounterEntry::UnsignedCount{&Counters::heapFragmentationFailureCount}},
    {"heap_compaction_count", CounterEntry::UnsignedCount{&Counters::heapCompactionCount}},
    {"heap_alloc_failure_count", CounterEntry::UnsignedCount{&Counters::heapAllocFailureCount}},
    {"surface_lock_shadow_pool_hits", CounterEntry::UnsignedCount{&Counters::surfaceLockShadowPoolHits}},
    {"surface_lock_shadow_pool_misses", CounterEntry::UnsignedCount{&Counters::surfaceLockShadowPoolMisses}},
    {"surface_lock_shadow_pool_evictions", CounterEntry::UnsignedCount{&Counters::surfaceLockShadowPoolEvictions}},
    {"prewarm_entries_loaded", CounterEntry::UnsignedCount{&Counters::prewarmEntriesLoaded}},
    {"prewarm_load_cpu_ns", CounterEntry::UnsignedCount{&Counters::prewarmLoadCpuNs}},
    {"prewarm_failure_corrupt", CounterEntry::UnsignedCount{&Counters::prewarmFailureCorrupt}},
    {"prewarm_failure_schema", CounterEntry::UnsignedCount{&Counters::prewarmFailureSchema}},
    {"prewarm_failure_lock_busy", CounterEntry::UnsignedCount{&Counters::prewarmFailureLockBusy}},
    {"prewarm_failure_missing", CounterEntry::UnsignedCount{&Counters::prewarmFailureMissing}},
    {"cold_compile_count_after_warm", CounterEntry::UnsignedCount{&Counters::coldCompileCountAfterWarm}},
    {"archive_bytes", CounterEntry::UnsignedCount{&Counters::archiveBytes}},
    {"prewarm_demoted_by_size", CounterEntry::UnsignedCount{&Counters::prewarmDemotedBySize}},
    {"prewarm_async_completion_cpu_ns", CounterEntry::UnsignedCount{&Counters::prewarmAsyncCompletionCpuNs}},
    {"prewarm_milestone_save_count", CounterEntry::UnsignedCount{&Counters::prewarmMilestoneSaveCount}},
    {"prewarm_save_skipped_debug_env_count", CounterEntry::UnsignedCount{&Counters::prewarmSaveSkippedDebugEnvCount}},
    {"shader_decoder_reject_truncated", CounterEntry::UnsignedCount{&Counters::shaderDecoderRejectTruncated}},
    {"shader_decoder_reject_unsupported_version", CounterEntry::UnsignedCount{&Counters::shaderDecoderRejectUnsupportedVersion}},
    {"shader_decoder_reject_oob_register", CounterEntry::UnsignedCount{&Counters::shaderDecoderRejectOobRegister}},
    {"shader_decoder_reject_missing_end", CounterEntry::UnsignedCount{&Counters::shaderDecoderRejectMissingEnd}},
    {"shader_decoder_reject_invalid_opcode", CounterEntry::UnsignedCount{&Counters::shaderDecoderRejectInvalidOpcode}},
    {"shader_decoder_reject_tempfloat16_unsupported", CounterEntry::UnsignedCount{&Counters::shaderDecoderRejectTempFloat16Unsupported}},
    {"shader_decoder_reject_label_unsupported", CounterEntry::UnsignedCount{&Counters::shaderDecoderRejectLabelUnsupported}},
    {"shader_decoder_reject_decl_usage_unsupported", CounterEntry::UnsignedCount{&Counters::shaderDecoderRejectDeclUsageUnsupported}},
    {"shader_decoder_reject_decl_method_unsupported", CounterEntry::UnsignedCount{&Counters::shaderDecoderRejectDeclMethodUnsupported}},
    {"render_pass_store_action_store", CounterEntry::UnsignedCount{&Counters::renderPassStoreActionStore}},
    {"render_pass_store_action_dontcare", CounterEntry::UnsignedCount{&Counters::renderPassStoreActionDontCare}},
    {"render_pass_store_action_resolve", CounterEntry::UnsignedCount{&Counters::renderPassStoreActionResolve}},
    {"render_pass_store_action_depth_store", CounterEntry::UnsignedCount{&Counters::renderPassStoreActionDepthStore}},
    {"render_pass_store_action_depth_dontcare", CounterEntry::UnsignedCount{&Counters::renderPassStoreActionDepthDontCare}},
    {"render_pass_store_action_stencil_store", CounterEntry::UnsignedCount{&Counters::renderPassStoreActionStencilStore}},
    {"render_pass_store_action_stencil_dontcare", CounterEntry::UnsignedCount{&Counters::renderPassStoreActionStencilDontCare}},
    {"render_pass_load_action_dontcare", CounterEntry::UnsignedCount{&Counters::renderPassLoadActionDontCare}},
    {"render_pass_fullscreen_overwrite_dontcare", CounterEntry::UnsignedCount{&Counters::renderPassFullscreenOverwriteDontCare}},
    {"render_pass_color_attachment_stripped", CounterEntry::UnsignedCount{&Counters::renderPassColorAttachmentStripped}},
    {"render_pass_unwritten_stencil_elided", CounterEntry::UnsignedCount{&Counters::renderPassUnwrittenStencilElided}},
    {"dead_draws_skipped", CounterEntry::UnsignedCount{&Counters::deadDrawsSkipped}},
    {"dead_clear_passes_culled", CounterEntry::UnsignedCount{&Counters::deadClearPassesCulled}},
    {"subpass_fusion_fused_subpasses", CounterEntry::UnsignedCount{&Counters::subpassFusionFusedSubpasses}},
    {"subpass_fusion_elided_stores", CounterEntry::UnsignedCount{&Counters::subpassFusionElidedStores}},
    {"subpass_fusion_adjacent_pairs", CounterEntry::UnsignedCount{&Counters::subpassFusionAdjacentPairs}},
    {"subpass_fusion_islands_analyzed", CounterEntry::UnsignedCount{&Counters::subpassFusionIslandsAnalyzed}},
    {"subpass_fusion_chunk_skip_instream_upload", CounterEntry::UnsignedCount{&Counters::subpassFusionChunkSkipInStreamUpload}},
    {"subpass_fusion_pair_blocked_chunk", CounterEntry::UnsignedCount{&Counters::subpassFusionPairBlockedChunk}},
    {"subpass_fusion_pair_blocked_query", CounterEntry::UnsignedCount{&Counters::subpassFusionPairBlockedQuery}},
    {"subpass_fusion_pair_blocked_shared_up", CounterEntry::UnsignedCount{&Counters::subpassFusionPairBlockedSharedUp}},
    {"subpass_fusion_pair_blocked_segment", CounterEntry::UnsignedCount{&Counters::subpassFusionPairBlockedSegment}},
    {"subpass_fusion_pair_blocked_upload", CounterEntry::UnsignedCount{&Counters::subpassFusionPairBlockedUpload}},
    {"subpass_fusion_pair_ready", CounterEntry::UnsignedCount{&Counters::subpassFusionPairReady}},
    {"subpass_fusion_pending_clear_islands", CounterEntry::UnsignedCount{&Counters::subpassFusionPendingClearIslands}},
    {"subpass_fusion_dry_run_failed_islands", CounterEntry::UnsignedCount{&Counters::subpassFusionDryRunFailedIslands}},
    {"subpass_fusion_preflight_query_islands", CounterEntry::UnsignedCount{&Counters::subpassFusionPreflightQueryIslands}},
    {"subpass_fusion_preflight_uma_const_islands", CounterEntry::UnsignedCount{&Counters::subpassFusionPreflightUmaConstIslands}},
    {"subpass_fusion_dry_run_records", CounterEntry::UnsignedCount{&Counters::subpassFusionDryRunRecords}},
    {"subpass_fusion_attempted_pairs", CounterEntry::UnsignedCount{&Counters::subpassFusionAttemptedPairs}},
    {"subpass_fusion_accepted_pairs", CounterEntry::UnsignedCount{&Counters::subpassFusionAcceptedPairs}},
    {"subpass_fusion_reject_size_mismatch", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectSizeMismatch}},
    {"subpass_fusion_reject_ds_mismatch", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectDsMismatch}},
    {"subpass_fusion_reject_complex_clear", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectComplexClear}},
    {"subpass_fusion_reject_surface_ineligible", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectSurfaceIneligible}},
    {"subpass_fusion_reject_no_ps", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectNoPs}},
    {"subpass_fusion_reject_viewport", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectViewport}},
    {"subpass_fusion_reject_srgb", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectSrgb}},
    {"subpass_fusion_reject_unreadable_buffer", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectUnreadableBuffer}},
    {"subpass_fusion_reject_prim_count", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectPrimCount}},
    {"subpass_fusion_reject_vs_not_passthrough", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectVsNotPassthrough}},
    {"subpass_fusion_reject_ps_coord", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectPsCoord}},
    {"subpass_fusion_reject_tex_format", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectTexFormat}},
    {"subpass_fusion_reject_vertex_data", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectVertexData}},
    {"subpass_fusion_reject_multi_draw_mismatch", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectMultiDrawMismatch}},
    {"subpass_fusion_reject_war_alias", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectWarAlias}},
    {"subpass_fusion_reject_planner_other", CounterEntry::UnsignedCount{&Counters::subpassFusionRejectPlannerOther}},
    // Historical boundary B2 — whole commit_chunk bridge-call latency in raw
    // nanoseconds. Sum + max + 3 percentiles.
    // Commit-replay offload path.
    {"sync_waits", CounterEntry::UnsignedCount{&Counters::syncWaits}},
    {"sync_wait_ms", CounterEntry::Milliseconds{&Counters::syncWaitNs}},
    {"sync_wait_max_ms", CounterEntry::Milliseconds{&Counters::syncWaitMaxNs}},
    {"sync_wait_p50_ms", CounterEntry::PercentileMs{&Counters::syncWaitRing, 0.5}},
    {"sync_wait_p95_ms", CounterEntry::PercentileMs{&Counters::syncWaitRing, 0.95}},
    {"sync_wait_p99_ms", CounterEntry::PercentileMs{&Counters::syncWaitRing, 0.99}},
    {"managed_buffer_uploads", CounterEntry::UnsignedCount{&Counters::managedBufferUploads}},
    {"managed_buffer_upload_bytes", CounterEntry::UnsignedCount{&Counters::managedBufferUploadBytes}},
    {"managed_buffer_backing_in_place", CounterEntry::UnsignedCount{&Counters::managedBufferBackingInPlace}},
    {"managed_buffer_backing_reuse", CounterEntry::UnsignedCount{&Counters::managedBufferBackingReuse}},
    {"managed_buffer_backing_fresh", CounterEntry::UnsignedCount{&Counters::managedBufferBackingFresh}},
    {"present_ordinal_boundary_waits", CounterEntry::UnsignedCount{&Counters::presentOrdinalBoundaryWaits}},
    {"present_ordinal_boundary_wait_ms", CounterEntry::Milliseconds{&Counters::presentOrdinalBoundaryWaitNs}},
    {"completed_present_ordinal", CounterEntry::UnsignedCount{&Counters::completedPresentOrdinal}},
    {"present_encoded", CounterEntry::UnsignedCount{&Counters::presentEncoded}},
    {"process_memory_samples", CounterEntry::UnsignedCount{&Counters::processMemorySamples}},
    {"process_memory_query_failures", CounterEntry::UnsignedCount{&Counters::processMemoryQueryFailures}},
    {"process_memory_rss_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryRssBytes}},
    {"process_memory_rss_peak_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryRssPeakBytes}},
    {"process_memory_vm_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryVmBytes}},
    {"process_memory_vm_peak_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryVmPeakBytes}},
    {"process_memory_physical_footprint_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryPhysicalFootprintBytes}},
    {"process_memory_physical_footprint_peak_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryPhysicalFootprintPeakBytes}},
    {"process_memory_low4_mapped_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryLow4MappedBytes}},
    {"process_memory_low4_mapped_peak_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryLow4MappedPeakBytes}},
    {"process_memory_low4_largest_gap_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryLow4LargestGapBytes}},
    {"process_memory_low4_largest_gap_min_bytes", CounterEntry::UnsignedCount{&Counters::processMemoryLow4LargestGapMinBytes}},
    {"present_skipped", CounterEntry::UnsignedCount{&Counters::presentSkipped}},
    {"present_full", CounterEntry::UnsignedCount{&Counters::presentFullscreen}},
    {"present_source_checks", CounterEntry::UnsignedCount{&Counters::presentSourceChecks}},
    {"present_source_valid", CounterEntry::UnsignedCount{&Counters::presentSourceValid}},
    {"present_source_missing_surface", CounterEntry::UnsignedCount{&Counters::presentSourceMissingSurface}},
    {"present_source_missing_texture", CounterEntry::UnsignedCount{&Counters::presentSourceMissingTexture}},
    {"present_source_resolve", CounterEntry::UnsignedCount{&Counters::presentSourceResolve}},
    {"present_source_invalid_size", CounterEntry::UnsignedCount{&Counters::presentSourceInvalidSize}},
    {"present_source_handle", CounterEntry::Hex64{&Counters::presentSourceHandle}},
    {"present_source_texture", CounterEntry::Hex64{&Counters::presentSourceTextureHandle}},
    {"present_source_size", CounterEntry::WidthByHeight{&Counters::presentSourceWidth, &Counters::presentSourceHeight}},
    {"present_source_fmt", CounterEntry::UnsignedCount{&Counters::presentSourceFormat}},
    {"present_source_samples", CounterEntry::UnsignedCount{&Counters::presentSourceSampleCount}},
    {"present_pass", CounterEntry::UnsignedCount{&Counters::presentPass}},
    {"present_src", CounterEntry::WidthByHeight{&Counters::presentPassSrcWidth, &Counters::presentPassSrcHeight}},
    {"present_dst", CounterEntry::WidthByHeight{&Counters::presentPassDstWidth, &Counters::presentPassDstHeight}},
    {"present_dst_max", CounterEntry::WidthByHeight{&Counters::presentPassDstMaxWidth, &Counters::presentPassDstMaxHeight}},
    {"present_schedule_requested_sync", CounterEntry::UnsignedCount{&Counters::presentScheduleRequestedSync}},
    {"present_schedule_requested_immediate", CounterEntry::UnsignedCount{&Counters::presentScheduleRequestedImmediate}},
    {"present_schedule_after_minimum_duration", CounterEntry::UnsignedCount{&Counters::presentScheduleAfterMinimumDuration}},
    {"present_schedule_immediate", CounterEntry::UnsignedCount{&Counters::presentScheduleImmediate}},
    {"present_minimum_duration_ms", CounterEntry::Milliseconds{&Counters::presentMinimumDurationNs}},
    {"present_minimum_duration_max_ms", CounterEntry::Milliseconds{&Counters::presentMinimumDurationMaxNs}},
    {"present_acquire_waits", CounterEntry::UnsignedCount{&Counters::presentAcquireWaits}},
    {"present_acquire_wait_ms", CounterEntry::Milliseconds{&Counters::presentAcquireWaitNs}},
    {"present_acquire_wait_max_ms", CounterEntry::Milliseconds{&Counters::presentAcquireWaitMaxNs}},
    {"present_acquire_wait_p50_ms", CounterEntry::PercentileMs{&Counters::presentAcquireWaitRing, 0.5}},
    {"present_acquire_wait_p95_ms", CounterEntry::PercentileMs{&Counters::presentAcquireWaitRing, 0.95}},
    {"present_acquire_wait_p99_ms", CounterEntry::PercentileMs{&Counters::presentAcquireWaitRing, 0.99}},
    {"present_acquire_slow_waits", CounterEntry::UnsignedCount{&Counters::presentAcquireSlowWaits}},
    {"present_preacquire_requests", CounterEntry::UnsignedCount{&Counters::presentPreAcquireRequests}},
    {"present_preacquire_hits", CounterEntry::UnsignedCount{&Counters::presentPreAcquireHits}},
    {"present_preacquire_misses", CounterEntry::UnsignedCount{&Counters::presentPreAcquireMisses}},
    {"present_preacquire_wait_ms", CounterEntry::Milliseconds{&Counters::presentPreAcquireWaitNs}},
    {"present_preacquire_wait_max_ms", CounterEntry::Milliseconds{&Counters::presentPreAcquireWaitMaxNs}},
    {"present_preacquire_wait_p50_ms", CounterEntry::PercentileMs{&Counters::presentPreAcquireWaitRing, 0.5}},
    {"present_preacquire_wait_p95_ms", CounterEntry::PercentileMs{&Counters::presentPreAcquireWaitRing, 0.95}},
    {"present_preacquire_wait_p99_ms", CounterEntry::PercentileMs{&Counters::presentPreAcquireWaitRing, 0.99}},
    {"present_set_props_waits", CounterEntry::UnsignedCount{&Counters::presentSetPropsWaits}},
    {"present_set_props_wait_ms", CounterEntry::Milliseconds{&Counters::presentSetPropsWaitNs}},
    {"present_set_props_wait_p50_ms", CounterEntry::PercentileMs{&Counters::presentSetPropsWaitRing, 0.5}},
    {"present_set_props_wait_p95_ms", CounterEntry::PercentileMs{&Counters::presentSetPropsWaitRing, 0.95}},
    {"present_set_props_wait_p99_ms", CounterEntry::PercentileMs{&Counters::presentSetPropsWaitRing, 0.99}},
    {"async_present_hitches", CounterEntry::UnsignedCount{&Counters::asyncPresentHitches}},
    {"async_present_hitch_pso_compile", CounterEntry::UnsignedCount{&Counters::asyncPresentHitchPsoCompile}},
    {"async_present_hitch_gpu_bound", CounterEntry::UnsignedCount{&Counters::asyncPresentHitchGpuBound}},
    {"async_present_hitch_cpu_starved", CounterEntry::UnsignedCount{&Counters::asyncPresentHitchCpuStarved}},
    {"async_present_hitch_compositor_miss", CounterEntry::UnsignedCount{&Counters::asyncPresentHitchCompositorMiss}},
    {"async_present_hitch_drawable_nil", CounterEntry::UnsignedCount{&Counters::asyncPresentHitchDrawableNil}},
    {"async_present_hitch_max_interval_ms", CounterEntry::Milliseconds{&Counters::asyncPresentHitchMaxIntervalNs}},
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
    char field[128]{};
    std::visit(
        util::Overloaded{
            [&](CounterEntry::UnsignedCount src) {
              const auto v = load(c.*src.field);
              valueBatch.value(observations::Source::PerfReport, e.key, v,
                               "integer:source-defined");
              std::snprintf(field, sizeof(field), " %s=%llu", e.key,
                            static_cast<unsigned long long>(v));
            },
            [&](CounterEntry::Milliseconds src) {
              const auto v = load(c.*src.field);
              valueBatch.value(observations::Source::PerfReport, e.key, v, "ns:source-defined");
              std::snprintf(field, sizeof(field), " %s=%.3f", e.key,
                            static_cast<double>(v) / 1000000.0);
            },
            [&](CounterEntry::Hex64 src) {
              const auto v = load(c.*src.field);
              valueBatch.value(observations::Source::PerfReport, e.key, v, "id:latest");
              std::snprintf(field, sizeof(field), " %s=0x%llx", e.key,
                            static_cast<unsigned long long>(v));
            },
            [&](CounterEntry::WidthByHeight src) {
              const auto w = load(c.*src.width);
              const auto h = load(c.*src.height);
              valueBatch.value(observations::Source::PerfReport, e.key, w, "pixels:latest");
              char hKey[128]{};
              std::snprintf(hKey, sizeof(hKey), "%s.height", e.key);
              valueBatch.value(observations::Source::PerfReport, hKey, h, "pixels:latest");
              std::snprintf(field, sizeof(field), " %s=%llux%llu", e.key,
                            static_cast<unsigned long long>(w), static_cast<unsigned long long>(h));
            },
            [&](CounterEntry::PercentileMs src) {
              const auto obs = (c.*src.ring).observePercentile(src.percentile);
              char sKey[128]{};
              std::snprintf(sKey, sizeof(sKey), "%s.samples", e.key);
              valueBatch.value(observations::Source::PerfReport, sKey, obs.samples,
                               "count:percentile-population");
              valueBatch.value(observations::Source::PerfReport, e.key, obs.value,
                               "ns:percentile-ring");
              std::snprintf(field, sizeof(field), " %s=%.3f", e.key,
                            static_cast<double>(obs.value) / 1000000.0);
            },
        },
        e.source);
    line += field;
  }
  constexpr std::size_t kValueBatchRows = [&] {
    std::size_t count = 0;
    for (const auto& entry : kCounterTable) {
      count += std::visit(util::Overloaded{
                              [](CounterEntry::UnsignedCount) -> std::size_t { return 1u; },
                              [](CounterEntry::Milliseconds) -> std::size_t { return 1u; },
                              [](CounterEntry::Hex64) -> std::size_t { return 1u; },
                              [](CounterEntry::WidthByHeight) -> std::size_t { return 2u; },
                              [](CounterEntry::PercentileMs) -> std::size_t { return 2u; },
                          },
                          entry.source);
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
