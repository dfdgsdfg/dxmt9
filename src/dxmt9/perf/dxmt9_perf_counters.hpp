#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace dxmt9::perf {

bool enabled();
void setHudMetricsEnabled(bool active) noexcept;
void setTriggerMetricsEnabled(bool active) noexcept;
bool triggerMetricsEnabled() noexcept;
bool hudOrTriggerMetricsEnabled() noexcept;
std::uint64_t exchangeRecentGpuCbPeakNs() noexcept;
std::uint64_t readColdAsyncPresentHitchCount() noexcept;

enum class PipelineKind : std::uint8_t {
  Draw,
  Fill,
  Stretch,
  Present,
};

enum class EncoderSplitReason : std::uint8_t {
  Final,
  RenderTargetChange,
  Hazard,
  ClearBarrier,
  SurfaceCopy,
  StretchRect,
  Readback,
  ColorFill,
  Present,
  PresentAcquire,
  TileMidPassIneligible,
  OrderedControl,
  Query,
  Upload,
  Island,
};

// R-BACK-2.10 / 2.27: chunk admit/reject + ring arena heap fallback
// counters. Aggregate values surface bridge backpressure and ring
// exhaustion that R-BACK-2.6/2.13 invariants assume bounded.
// One gated observation per raw direct-replay classification. The three
// payload axes intentionally remain separate so callers can compare raw,
// record, and wire-byte populations without reconstructing them.
void countStretchBlitCopy();
void countStretchRenderPass();
void countStretchFullscreen();
void countCommandBuffer();
void countGpuCommandBufferError();
void countMetalBuffer(std::size_t bytes);
void countPipelineBuild();
void countPipelineCacheHit(PipelineKind kind);
void countPipelineCacheMiss(PipelineKind kind);
void countPipelineBuild(PipelineKind kind);
void recordSourceLibraryEntryCount(std::uint64_t count);
enum class PsoCacheLookupDisposition : std::uint8_t {
  Hit,
  Miss,
  Stale,
};
enum class PsoCacheKeyAxis : std::uint8_t {
  SourceTuple,
  BackendIdentity,
  VertexSource,
  FragmentSource,
  VsoutShape,
  TextureMask,
  TextureTypes,
  SampledDepthShape,
  Fetch4Shape,
  X8Shape,
  SampleCount,
  ColorFormatShape,
  BlendShape,
  DepthStencilShape,
  ModeBits,
};
enum class PsoBackendIdentityAxis : std::uint8_t {
  VertexShader,
  PixelShader,
  ClipPlaneMask,
  VertexLayout,
  VertexElementLayout,
  Stream0Offset,
  ExtraStreamOffsets,
  Stream0Stride,
  ExtraStreamStrides,
  Fvf,
  DepthFormat,
  StencilFormat,
};
// These APIs are observation-only and are intended for the pipeline-cache
// implementation and the standalone key-cardinality observer. Every call is
// a cached gate plus relaxed atomics when diagnostics are enabled; the normal
// path does not allocate or construct a diagnostic payload.
bool psoCacheDiagnosticsEnabled();
void recordPsoCacheProbeLookup(PsoCacheLookupDisposition disposition) noexcept;
void recordPsoCacheFinalLookup(PsoCacheLookupDisposition disposition, bool hitAfterSource) noexcept;
void recordPsoCacheFinalInsertion() noexcept;
void recordPsoCacheSourceGeneration(bool success, std::uint64_t sourceBytes) noexcept;
void recordPsoCacheSourceLibraryLookup(bool hit, bool insertion) noexcept;
void recordPsoCacheDiagnosticTrackerOverflow() noexcept;
void recordPsoCacheDistinctKeyAxis(PsoCacheKeyAxis axis) noexcept;
void recordPsoBackendDistinctIdentityAxis(PsoBackendIdentityAxis axis) noexcept;
void recordPsoCacheFinalFanout(std::uint64_t fanout) noexcept;
void countPipelineBuildFailDraw();
void countPipelineBuildFailLibrary();
void countPipelineBuildFailFunction();
void countPipelineBuildFailPso();
void countPipelineAirPsoMslFallback();
void countPipelineAirPsoMslFallbackRecovered();
void countShaderVariantKeyHashCpuTime(std::uint64_t nanoseconds);
void countRenderPassBegin();
void countRenderPassEnd(EncoderSplitReason reason);
// Opt-in semantic classification of a batch snapshot-cache miss. These
// counters are intentionally separate from the reuse-probe history: this
// observer compares the previous lane snapshot with the rebuilt snapshot and
// reports which semantic dimensions changed, without affecting cache use.
// Extended skip-tracking for the seven bind classes that previously had
// no _skipped counter. Added 2026-06-05 per the present-pacing
// encode-budget attribution; the encoder calls these from each
// `set*Cached` lambda when the shadow check returns a hit.
// Per-command-buffer GPU time (MTL4CommitFeedback GPUEndTime - GPUStartTime)
// in nanoseconds. Driver-returned 0/non-monotonic values must be filtered at
// the call site.
void countGpuCommandBufferTime(std::uint64_t nanoseconds);
void countUniformVsConsts(std::size_t bytes);
void countUniformPsConsts(std::size_t bytes);
// Single encode-thread owner. Publish at chunk exit and before Present snapshots.
struct DrawCounters {
  std::uint64_t calls = 0, indexed = 0, expanded = 0, primitives = 0;
  std::uint64_t triangles = 0, vertices = 0, upVertexBytes = 0, upIndexBytes = 0;
  std::uint64_t repeatCandidates = 0, repeatNoStageIn = 0, repeatOverrides = 0, repeated = 0;
  std::uint64_t sharedUpCalls = 0, sharedUpBytes = 0;
  std::uint64_t psoMemoProbes = 0, psoMemoHits = 0;
  std::uint64_t flatDirectBinds = 0, flatHashBytes = 0, flatCacheHits = 0;
  std::uint64_t flatUploadBytes = 0, flatShadowBytes = 0, bankShadowBytes = 0;

  void record(std::uint32_t type, std::uint32_t count, std::uint64_t vertexCount, bool isIndexed,
              bool isExpanded, std::size_t vertexBytes, std::size_t indexBytes) noexcept {
    ++calls;
    indexed += isIndexed;
    expanded += isExpanded;
    primitives += count;
    triangles += type > 2u ? count : 0u;
    vertices += vertexCount;
    upVertexBytes += vertexBytes;
    upIndexBytes += indexBytes;
  }
};

void publishDrawCounters(DrawCounters& delta);
void countD3D9BufferLock(std::uint64_t nanoseconds, std::uint64_t bytes,
                         std::uint64_t shadowAllocNanoseconds, std::uint64_t shadowCopyNanoseconds,
                         std::uint32_t d3dFlags, std::uint32_t usage, std::uint32_t pool,
                         bool fullResource, bool shadowCopy);
// dxmt9c_buffer_unlock attribution (present-pacing-bridge-crossing-decomposition.237:
// unmeasured 82.1us/call PE round-trip, 3x lock's, with two candidate owners —
// the wow64 shadow->native writeback memcpy and the core b->obj->unlock() call
// — that could not be separated from PE-side timing alone).
// nanoseconds times the whole call; writebackNanoseconds/writebackBytes time
// the shadow writeback memcpy (0/0 when no shadow writeback ran); coreNanoseconds
// times b->obj->unlock(); uploaded is !lastLockReadOnly at call time; shadowActive
// is b->wow64Lock.active on entry.
void countD3D9BufferUnlock(std::uint64_t nanoseconds, std::uint64_t writebackNanoseconds,
                           std::uint64_t coreNanoseconds, std::uint64_t writebackBytes,
                           bool uploaded, bool shadowActive);
// R-BACK-44.2 — the Managed mutation-offload subset of the family above, so the
// synchronous half's shrink is attributable rather than inferred from the
// aggregate. `stagedBytes` is the exact dirty span copied into task-owned
// storage; `stageNanoseconds` times that copy plus the reservation;
// `rotateNanoseconds` times the synchronous logical backing rotation (step 2).
// A deferred unlock never reaches `uploadBufferData`, so it contributes to
// neither `d3d9_buffer_upload_full_*` nor `managed_buffer_upload_bytes`.
// R-BACK-44.2 step-1 failure: admitted class, reserve/stage rejected, nothing
// rotated, no lock state cleared, retryable HRESULT returned to the app.
// Buffer::unlock backend-call split (present-pacing-bridge-crossing-decomposition.237
// R-237.4: decomposes d3d9_buffer_unlock_core_ms, the b->obj->unlock() span above,
// into its three backend calls in src/d3d9/core/core_buffer.cpp). Full/range uploads are
// mutually exclusive per unlock (exact-range NOOVERWRITE takes the range path; every
// other upload takes the full path); unmap always runs. pool is the static_cast<u32>
// of dxmt9::core::Pool at call time; only Default/Managed get a byte-and-call split,
// matching the range path being Default-only by construction.
// R-237.5: `discard` distinguishes a DISCARD-admitted range upload
// (d3d9_buffer_upload_range_discard_calls / _bytes) without splitting the
// shared range timing.
void countD3D9BufferUploadFull(std::uint64_t nanoseconds, std::uint64_t bytes, std::uint32_t pool);
void countD3D9BufferUploadRange(std::uint64_t nanoseconds, std::uint64_t bytes, bool discard);
void countD3D9BufferUnmap(std::uint64_t nanoseconds);
// dxmt9c_surface_lock_rect attribution (state-churn-encode-append-decomposition.24/.26:
// 1.33 ms/call, 0.58 ms/present on GT2, confirmed NOT a drain-fence wait).
// coreNanoseconds times the s->obj->lockRect(...) call into core Surface/Texture
// lockRect; shadowNanoseconds times the whole wow64-pointer-shadow block
// (alloc-or-reuse + copyNativeToShadow) when the wow64 shadow path is taken (0
// on 64-bit or when the native pointer already fits 32 bits).
void countD3D9SurfaceLockRect(std::uint64_t coreNanoseconds, std::uint64_t shadowNanoseconds,
                              std::uint64_t bytes, bool discard);
// Micro-split of the surface shadow block above: alloc covers the
// releaseShadowLock + allocateLow4GB pair when the cached shadow was missing
// or too small; copy covers copyNativeToShadow on every shadowed lock.
void countSurfaceLockShadowAlloc(std::uint64_t nanoseconds, std::uint64_t bytes);
void countSurfaceLockShadowCopy(std::uint64_t nanoseconds, std::uint64_t bytes);
// dxmt9c_texture_lock_rect equivalent of the surface counters above; shares
// the same opcode family and cost shape (core lockRect call vs. wow64 shadow
// alloc/copy block).
void countD3D9TextureLockRect(std::uint64_t coreNanoseconds, std::uint64_t shadowNanoseconds,
                              std::uint64_t bytes, bool discard);
// Times the D3DLOCK_DISCARD zero-fill (`storage.bytes.assign(...)`) inside
// core Texture::lockRect (src/d3d9/core/core_texture.cpp). Texture::lockRect is
// the single non-palettized lockRect body shared by both
// dxmt9c_texture_lock_rect and dxmt9c_surface_lock_rect (the latter via
// Surface::lockRect's texture-container delegation), so this one counter
// pair attributes the fill cost regardless of which PE entry point locked
// the resource. It does NOT cover Surface's own standalone-backing discard
// fill (core_surface.cpp, non-texture-container surfaces such as plain
// render targets) — that is a separate storage class outside the scope of
// this task and remains uninstrumented.
void countTextureLockDiscardFillCpuTime(std::uint64_t nanoseconds, std::uint64_t bytes);
// Zero-copy UMA shared upload ring observability counters.
void noteUmaRingActive(bool active);
void countUmaRingBufZeroCopyHit();
void countUmaRingBufCopyFallback(std::uint64_t bytes, bool discard, bool unavailable);
void countDirectRing(std::uint64_t bytes, bool adaptive);
void countUmaRingTexUpload(std::uint64_t bytes, bool zeroCopy);
void countTexturePixelFormatViewSuppressedRt(std::uint64_t bytes);
// R-BACK-14.* — MTLHeap pooling counters.
void countHeapAlloc(std::uint64_t bytes);
void countHeapInstance();
void countHeapDirectFallback();
void countHeapFragmentationFailure();
void countHeapCompaction();
void countHeapAllocFailure();
// Wow64 shadow-lock low-4GB block pool (device_c_low4gb_pool.hpp,
// wired in device_c_marshal.cpp's acquireLow4GB/releaseLow4GB). A hit
// avoids the OS low-address-scan allocation entirely; a miss falls
// through to allocateLow4GB's slow path; an eviction is a release that
// could not be pooled (non-poolable size, bucket full, or over the
// pool's total-byte cap) and was freed directly instead.
void countSurfaceLockShadowPoolHit();
void countSurfaceLockShadowPoolMiss();
void countSurfaceLockShadowPoolEviction();
// R-BACK-13.* — Tile-Shader FFP counters.
// R-BACK-12.22~12.26 — Stage 2 Argbuf hybrid counters.
// D3DBC bytecode safe-rejection counters. The shader decoder
// (translateD3DBytecodeToShaderIR) treats malformed bytecode as input,
// not as an internal invariant violation: it returns an empty
// ShaderIR (which makes the upper translator emit a benign fallback
// MSL stub) and bumps one of the buckets below so a regression in a
// real workload surfaces in the `[dxmt9-perf]` line. Hot path stays
// allocation-free; logging is gated at trace level.
//   * truncated:           bytes < 4, mid-instruction truncation,
//                          or unterminated comment/rel-addr trailer
//   * unsupported_version: version DWORD is not vs/ps within the
//                          1.x-3.x supported range
//   * oob_register:        register index exceeds the spec maximum
//                          for its register file (e.g. cN >= 256,
//                          sN >= kMaxSamplers, rN >= 32)
//   * missing_end:         token stream ran out before kD3DSIO_END
//   * invalid_opcode:      decoder rejected an opcode whose operand
//                          count cannot be determined (catch-all for
//                          internal parser errors lifted out of
//                          std::runtime_error throws)
//   * tempfloat16_unsupported: a register operand encoded the SM3
//                          `D3DSPR_TEMPFLOAT16` (16) kind. dxmt9 has
//                          no fp16 lowering path so this rejects
//                          rather than silently misbinding as fp32.
//                          See specs/d3d9.plan.md §3 P1-2.
//   * label_unsupported:   a register operand encoded the SM3
//                          `D3DSPR_LABEL` (18) kind. Opcode-level
//                          LABEL / CALL / CALLNZ are already inlined
//                          by `inlineShaderSubroutines`; this bucket
//                          only fires for a register source/dest with
//                          the label kind, which has no MSL lowering.
//   * decl_usage_unsupported:  a vertex-declaration DCL usage code
//                          (D3DDECLUSAGE) is one of the six values
//                          dxmt9 cannot lower (TANGENT=6, BINORMAL=7,
//                          TESSFACTOR=8, FOG=11, DEPTH=12, SAMPLE=13).
//                          Single category counter — per-code
//                          inventory lives in specs/d3d9/gap_d3d9.md §A.4.
//   * decl_method_unsupported: a vertex-declaration DCL method code
//                          (D3DDECLMETHOD) is non-DEFAULT (PARTIALU=1,
//                          PARTIALV=2, CROSSUV=3, UV=4, LOOKUP=5,
//                          LOOKUPPRESAMPLED=6). dxmt9 only honors the
//                          DEFAULT (0) read path; the rest require
//                          tessellator stages with no Metal mapping.
//                          See specs/d3d9/gap_d3d9.md §A.5.
void countShaderDecoderRejectTruncated();
void countShaderDecoderRejectUnsupportedVersion();
void countShaderDecoderRejectOobRegister();
void countShaderDecoderRejectMissingEnd();
void countShaderDecoderRejectInvalidOpcode();
void countShaderDecoderRejectTempFloat16Unsupported();
void countShaderDecoderRejectLabelUnsupported();
void countShaderDecoderRejectDeclUsageUnsupported();
void countShaderDecoderRejectDeclMethodUnsupported();

namespace test {
// Test-only seam: snapshot the `shader_decoder_reject_*` buckets in
// declaration order. Returned values are raw counter atoms — when
// `DXMT9_PERF_COUNTERS` is unset the count*() helpers no-op and the
// snapshot reads zero. Spec callers set the env var before invoking
// the decoder.
struct ShaderDecoderRejectSnapshot {
  std::uint64_t truncated = 0;
  std::uint64_t unsupportedVersion = 0;
  std::uint64_t oobRegister = 0;
  std::uint64_t missingEnd = 0;
  std::uint64_t invalidOpcode = 0;
  std::uint64_t tempFloat16Unsupported = 0;
  std::uint64_t labelUnsupported = 0;
  std::uint64_t declUsageUnsupported = 0;
  std::uint64_t declMethodUnsupported = 0;
};
ShaderDecoderRejectSnapshot snapshotShaderDecoderRejects();

// Effective Metal actions, sampled before and after a drained test queue.
struct DepthStoreSnapshot {
  std::uint64_t store = 0;
  std::uint64_t dontCare = 0;
  std::uint64_t querySplits = 0;
};
DepthStoreSnapshot snapshotDepthStores();

struct PipelineBuildFailSnapshot {
  std::uint64_t draw = 0;
  std::uint64_t library = 0;
  std::uint64_t function = 0;
  std::uint64_t pso = 0;
  std::uint64_t airPsoMslFallback = 0;
  std::uint64_t airPsoMslFallbackRecovered = 0;
};
PipelineBuildFailSnapshot snapshotPipelineBuildFailures();
}  // namespace test

// R-BACK-3.7 / 3.8 / 4.8 — MTL4Archive prewarming counters.
void countPrewarmEntriesLoaded(std::uint64_t entries);
void countPrewarmLoadCpuTime(std::uint64_t nanoseconds);
void countPrewarmFailureCorrupt();
void countPrewarmFailureSchema();
void countPrewarmFailureLockBusy();
void countPrewarmFailureMissing();
void countColdCompileAfterWarm();
void countArchiveBytes(std::uint64_t bytes);
// R-BACK-3.9 — Full prewarm demoted to lazy-equivalent behavior because
// the on-disk archive exceeded DXMT9_ARCHIVE_MAX_PREWARM_MB.
void countPrewarmDemotedBySize();
// R-BACK-3.9 — wall time (ns) of the whole async Full-load background
// thread, from spawn to archive attach + backfill drain. Broader than
// countPrewarmLoadCpuTime (which only covers the time inside run()'s
// locked classification/load span) — this is the end-to-end async op.
void countPrewarmAsyncCompletionCpuTime(std::uint64_t nanoseconds);
// R-BACK-3.10 — a bounded mid-session archive save actually ran.
void countPrewarmMilestoneSave();
// R-BACK-3.11 — an archive save (mid-session or shutdown) was skipped
// because this session's shader debug-env key was non-default.
void countPrewarmSaveSkippedDebugEnv();
// Render-pass load/store action histograms (R-BACK-15.10/15.11).
// `action` is the raw metal_base::LoadAction / metal_base::StoreAction enum value. Callers
// cast `static_cast<std::uint32_t>(load_action)`; we keep the API decoupled
// from winemetal.h so dxmt9_perf_counters.hpp stays lightweight.
void countRenderPassStoreActionColor(std::uint32_t action);
void countRenderPassStoreActionDepth(std::uint32_t action);
void countRenderPassStoreActionStencil(std::uint32_t action);
void countRenderPassLoadActionColorDontCare(bool fullscreenOverwrite);
void countRenderPassColorAttachmentStripped();
void countRenderPassUnwrittenStencilElided();
void countDeadDrawSkipped(std::uint64_t delta = 1u);
void countDeadClearPassCulled(std::uint64_t delta = 1u);
// Metal 4 TBDR Subpass Fusion diagnostic funnel (gated by DXMT9_PERF_COUNTERS=1).
enum class SubpassFusionDiagBucket : std::uint8_t {
  None = 0,
  FusedSubpasses,
  ElidedStores,
  AdjacentPairs,
  IslandsAnalyzed,
  ChunkSkipInStreamUpload,
  PairBlockedChunk,
  PairBlockedQuery,
  PairBlockedSharedUp,
  PairBlockedSegment,
  PairBlockedUpload,
  PairReady,
  PendingClearIslands,
  DryRunFailedIslands,
  PreflightQueryIslands,
  PreflightUmaConstIslands,
  DryRunRecords,
  AttemptedPairs,
  AcceptedPairs,
  RejectSizeMismatch,
  RejectDsMismatch,
  RejectComplexClear,
  RejectSurfaceIneligible,
  RejectNoPs,
  RejectViewport,
  RejectSrgb,
  RejectUnreadableBuffer,
  RejectPrimCount,
  RejectVsNotPassthrough,
  RejectPsCoord,
  RejectTexFormat,
  RejectVertexData,
  RejectMultiDrawMismatch,
  RejectWarAlias,
  RejectPlannerOther,
};
void countSubpassFusionDiag(SubpassFusionDiagBucket bucket, std::uint64_t delta = 1u);
// R-VERIF / command-chunk boundary B2 — wall-clock latency of one
// commit_chunk()
// DirectWire chunk-commit and wait attribution helpers.
// Sub-phase split of commit_chunk_phase_mark_cpu_ms itself, attributing the
// mark phase's ~56.5us/call (GT2, 62% of the sync half) to its three PE-side
// owners: the resolved-handle dedup loop, the upperDevice mark/capture call
// (which subsumes mark_lock's acquire wait), and the buffer-snapshot sort.
// dedup + core + sort do not sum exactly to the parent commit_chunk_phase_mark
// timer because the parent also covers persistResolvedResourcesAndCaptureBindings's
// own bookkeeping around them (raw.resourceEntries assignment, branch/return
// plumbing) — small relative to the three, but real.
// Per-call denominators so dedup/core/sort cost can be divided into a
// per-handle / per-buffer figure. Same env gate as the phase timers above.
// Opt-in bounded overlap ledger for the ingress handle walk versus the final
// slot publish scan. The normal path only evaluates its cached enable flag at
// the caller; no identity or storage is created while disabled.
// R-BACK-43.6 — frozen-ticket re-stamp observability. Called once per
// `restampIfTicketAdvancedLocked` with whether the ticket had moved, so
// `mark_ticket_restamp_fires / mark_ticket_restamp_checks` measures how often
// a concurrent publish really lands inside a lock-free mark window. Always on:
// two gated atomic adds on a path that already holds `CommandQueue::mutex_`.
// R-BACK-44.3 — one Managed buffer mutation task applied on the offload worker
// at its reserved FIFO position. `copyForwardBytes` is the untouched region
// copied from the pool CPU shadow into the leased backing; `patchBytes` is the
// staged dirty span written into both the leased backing and the shadow.
// R-BACK-44.7 — a queued mutation task released without application by a
// teardown/fail-stop drain. Its draws are discarded on the same paths.
void countSyncWait(std::uint64_t nanoseconds);
// R-BACK-5.11 — MANAGED buffer CPU-shadow upload/backing-version outcomes.
void countManagedBufferUpload(std::uint64_t bytes);
void countManagedBufferBackingInPlace();
void countManagedBufferBackingReuse();
void countManagedBufferBackingFresh();
// Commit-replay offload present-ordinal boundary (TLA+: PresentFrameLatency
// ordinal variant). Split into two calls (unlike countPresentBoundaryWait)
// to match CommandQueue::waitPresentOrdinalBoundary's pre-wait/post-wait
// call sites.
void countCompletedPresentOrdinal();
void countPresentOrdinalBoundaryWait();
void countPresentOrdinalBoundaryWaitNs(std::uint64_t nanoseconds);
// Incremented once per present retired in drainCompletedSequence, alongside
// presentCompletedSeqId — the ordinal counterpart consumed by
// waitPresentOrdinalBoundary.
void countPresentEncoded();
void countPresentSkipped();
void countPresentFullscreen();
void countPresentSourceResolved(bool hasSurface, bool hasTexture, bool hasResolveTexture,
                                bool invalidSize, std::uint32_t width, std::uint32_t height,
                                std::uint32_t format, std::uint32_t sampleCount,
                                std::uint64_t sourceHandle, std::uint64_t textureHandle);
void countPresentPass(std::uint32_t sourceWidth, std::uint32_t sourceHeight,
                      std::uint64_t targetWidth, std::uint64_t targetHeight);
void countPresentSchedule(bool requestedDisplaySync, double minimumPresentDuration);
void countPresentAcquireWait(std::uint64_t nanoseconds);
void countPresentPreAcquireRequest();
void countPresentPreAcquireHit();
void countPresentPreAcquireMiss();
void countPresentPreAcquireWait(std::uint64_t nanoseconds);
void countPresentSetPropsWait(std::uint64_t nanoseconds);
void countAsyncPresentHitch(std::uint8_t causeCode, std::uint64_t intervalNs) noexcept;
std::uint64_t readColdPipelineBuildCount() noexcept;

// Per-frame snapshot mode (opt-in via DXMT9_PERF_FRAME_SAMPLING=1).
//
// Default off → callers pay only one bool check at the trigger point.
// When enabled, the encode-thread Present handler takes a snapshot at
// each Present and emits a `[dxmt9-perf-frame frame=N ...]` line whose
// values are deltas vs the previous snapshot. The focused subset
// (~30 keys: timing nanoseconds + major volume counters) keeps the
// per-frame line length bounded; the cumulative `[dxmt9-perf]` report
// at exit still covers everything.
//
// CounterSnapshot is a POD copy of the subset, suitable for
// `static thread_local` storage at the trigger site.
struct CounterSnapshot {
  std::uint64_t commandBuffers = 0;
  std::uint64_t renderPassBegin = 0;
  std::uint64_t renderPassEnd = 0;
  std::uint64_t drawCalls = 0;
  std::uint64_t drawIndexedCalls = 0;
  std::uint64_t drawPrimitiveCount = 0;
  std::uint64_t drawTriangleEstimate = 0;
  std::uint64_t drawVertexCount = 0;
  std::uint64_t bindPipeline = 0;
  std::uint64_t presentEncoded = 0;
  std::uint64_t presentAcquireWaitNs = 0;
  std::uint64_t gpuCommandBufferTimeNs = 0;
  std::uint64_t gpuCommandBufferTimeSamples = 0;
  std::uint64_t gpuCommandBufferErrors = 0;
};

bool frameSamplingEnabled();
CounterSnapshot snapshot();
void emitFrameDelta(std::uint64_t frameId, const CounterSnapshot& prev,
                    const CounterSnapshot& curr);
std::array<std::uint64_t, 2> readUniformUploadBytes() noexcept;
std::array<std::uint64_t, 6> readCommandStreamStats() noexcept;
std::array<std::uint64_t, 2> readPsoMemoStats() noexcept;
std::array<std::uint64_t, 4> readFlatConstStats() noexcept;
std::array<std::uint64_t, 3> readRenderPassAndGpuStats() noexcept;
std::array<std::uint64_t, 3> readManagedBufferUploadStats() noexcept;
std::uint64_t readMetalBufferCount() noexcept;

}  // namespace dxmt9::perf
