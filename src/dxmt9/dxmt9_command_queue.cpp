#include "dxmt9_command_queue.hpp"
#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_direct_wire_draw_adapter.hpp"
#include "dxmt9_direct_wire_query_adapter.hpp"
#include "dxmt9_render_tape_attachment_restore.hpp"
#include "render/query_range_draw_append.hpp"
#include <stdexcept>
#include "dxmt9_wait_trace.hpp"
#include "dxmt9_cpu_supply_trace.hpp"
#include "dxmt9_prepared_encode_shadow.hpp"
#include "dxmt9_prepared_serial_reads.hpp"
#include "dxmt9_color_attachment_capture_observer.hpp"
#include "dxmt9_queue_mutex_diag.hpp"
#include "render/backend_factory.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/render_tape_capture_policy.hpp"
#include "dxmt9_archive_prewarm.hpp"
#include "dxmt9_debug_alloc_guard.hpp"
#include "dxmt9_debug_trace.hpp"
#include "dxmt9_device.hpp"
#include "dxmt9_direct_continuation.hpp"
#include "dxmt9_draw_payload_arithmetic.hpp"
#include "dxmt9_blit_encoders.hpp"
#include "dxmt9_compat.hpp"
#include "dxmt9_draw_encoder.hpp"
#include "dxmt9_render_tape_topology_scope.hpp"
#include "dxmt9_draw_state.hpp"
#include "dxmt9_ffp_shaders.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_pipeline_cache.hpp"
#include "dxmt9_presenter.hpp"
#include "dxmt9_queue.hpp"
#include "dxmt9_render_tape_emission_observer.hpp"
#include "dxmt9_query_policy.hpp"
#include "dxmt9_query_poll_observer.hpp"
#include "dxmt9_query_split_observer.hpp"
#include "dxmt9_resource_initializer.hpp"
#include "dxmt9_resource_mark_observer.hpp"
#include "dxmt9_publication_mark_cache.hpp"
#include "dxmt9_resource_pool.hpp"
#include "dxmt9_lock_scope_policy.hpp"
#include "dxmt9_ring_arena.hpp"
#include "dxmt9_upload_arena_lock_diag.hpp"
#include "framegraph/fg_builder.hpp"
#include "framegraph/fg_multi_source_planner.hpp"
#include "framegraph/fg_optimizer.hpp"
#include "util/log/log.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <type_traits>
#include <utility>
#include <vector>
#if defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#endif
namespace dxmt9 {
namespace {

template <typename Context, typename Fn>
decltype(auto) withDirectTapeEmission(Context& context, std::uint64_t queue, Fn&& fn) {
  if (auto* observer = render::activeTapeEmissionObserver) {
    const auto& ticket = context.ticket;
    return observer->withWriter({queue, ticket.id.index, ticket.id.generation,
        ticket.storage.generation}, 0u, std::forward<Fn>(fn));
  }
  return std::forward<Fn>(fn)();
}

template <typename Context, typename Fn>
decltype(auto) withArenaTapeEmission(Context& context, std::uint64_t queue, Fn&& fn) {
  if (auto* observer = render::activeTapeEmissionObserver) {
    const auto& reservation = context.batchMode
        ? context.batchReservations[context.activeSource] : context.reservation;
    std::size_t offset = 0u;
    // Previous blocks need not be sealed yet. Read actual constructed headers,
    // not their planned capacity or not-yet-published count cache.
    for (std::size_t segment = 0u; segment < context.activeSegment; ++segment) {
      const auto& builder = context.batchMode
          ? context.batchBuilders[context.activeSource][segment] : context.builders[segment];
      if (!builder || builder->commandCount() > SIZE_MAX - offset) {
        observer->fail();
        break;
      }
      offset += builder->commandCount();
    }
    const auto& ticket = reservation.ticket;
    return observer->withWriter({queue, ticket.id.index, ticket.id.generation,
        ticket.storage.generation}, offset, std::forward<Fn>(fn));
  }
  return std::forward<Fn>(fn)();
}

bool resourceMarkOverlapObserverEnabled() {
  static const bool enabled = [] {
    const char* env = std::getenv("DXMT9_PERF_RESOURCE_MARK_OVERLAP");
    return env && env[0] != '\0' && env[0] != '0';
  }();
  return enabled;
}

resources::ResourceMarkOverlapLedger& resourceMarkOverlapLedger() {
  static resources::ResourceMarkOverlapLedger ledger;
  return ledger;
}

void recordResourceMarkObservation(
    resources::ResourceMarkObservationPhase phase, std::uint64_t seqId,
    core::ChunkHandleEntry entry, std::uint64_t bufferBacking = 0) {
  const auto observation = resourceMarkOverlapLedger().observe(
      phase,
      resources::ResourceMarkObservationKey{
          .kind = entry.kind,
          .handle = entry.handle.value,
          .bufferBacking = bufferBacking,
      },
      seqId);
  if (phase == resources::ResourceMarkObservationPhase::Ingress) {
    perf::countResourceMarkOverlapIngress();
  } else {
    perf::countResourceMarkOverlapPublish();
  }
  if (observation.newIdentity) {
    perf::countResourceMarkOverlapUnique();
  }
  if (observation.samePhaseDuplicate) {
    if (phase == resources::ResourceMarkObservationPhase::Ingress) {
      perf::countResourceMarkOverlapIngressDuplicate();
    } else {
      perf::countResourceMarkOverlapPublishDuplicate();
    }
  }
  if (observation.covered) {
    perf::countResourceMarkOverlapCovered();
  }
  if (observation.stale) {
    perf::countResourceMarkOverlapStale();
  }
  if (observation.noIngress) {
    perf::countResourceMarkOverlapNoIngress();
  }
  if (observation.collisionProbes != 0) {
    perf::countResourceMarkOverlapCollisionProbes(
        observation.collisionProbes);
  }
  if (observation.overflow) {
    perf::countResourceMarkOverlapOverflow();
  }
}

void recordCpuReadyTapeStats(const core::CpuReadyTape& tape) {
  const auto& stats = tape.stats();
  perf::recordCpuReadyTapeStats(
      stats.residentSources, stats.residentPages, stats.readyFifoEntries,
      stats.admissionCloses, stats.admissionReopens, stats.wrapPaddingPages);
}

}  // namespace

// Per-call-site attribution for CommandQueue::mutex_ contention
// (DXMT9_PERF_QUEUE_MUTEX_SPLIT). GT2 measurement showed the producer's
// commit-time mark phase alone spends 38.7us/call (0.617ms/present) just
// ACQUIRING mutex_ (commit_chunk_phase_mark_lock_cpu_ms); mutex_ is shared
// by the game thread (mark/capture, ~16 calls/present), the replay offload
// worker (submit* et al., hundreds of calls/present), the encode thread, and
// GPU completion handlers. This diagnostic buckets both acquire-wait and
// hold duration by call site so a fix can be targeted instead of guessed.
//
// Follows the same discipline as the drain-fence-site sink
// (DXMT9_PERF_DRAIN_FENCE_SITES, src/d3d9/device_c_replay_offload.cpp):
// bucket on the `site` string-literal POINTER, never hash contents — every
// caller here passes a string literal, so identity comparison is exact and
// costs one compare. A site that overflows the fixed table folds into an
// overflow row instead of being silently dropped.
//
// Hold-time policy: many CommandQueue::mutex_ sites hand their
// std::unique_lock to a condition_variable::wait(), or to a helper
// (ensureWritingSlotUnlocked / maybeCommitDrawPayloadArenaUnlocked /
// maybeCommitDrawChunkUnlocked / QueueLifecycleController methods) that may
// unlock/relock it an unbounded number of times before returning. For those
// sites "hold time" has no single meaningful duration, so this guard
// records ONLY the acquire-wait for the very first lock() and skips hold
// accounting entirely (skipHold=true) rather than guess at a number. Sites
// whose entire critical section is a single unbroken RAII scope (no manual
// unlock()/lock(), no cv wait, no lock handed to another function) get full
// acquire-wait + hold accounting.
namespace {

// Raised 64 -> 96 alongside the SEGMENT-HOLD extension below: the acquire-side
// sites already used ~30 of the original 64 slots, and per-segment tagging
// (e.g. "run_finish_loop/dequeue", "run_finish_loop/retire",
// "run_encode_loop/dequeue") adds several more distinct site strings without
// removing any existing row.
constexpr std::size_t kQueueMutexSiteSlots = 96;

struct QueueMutexSiteTable {
  std::mutex tableMutex;
  const char* names[kQueueMutexSiteSlots]{};
  std::uint64_t acquires[kQueueMutexSiteSlots]{};
  std::uint64_t acquireWaitNanos[kQueueMutexSiteSlots]{};
  std::uint64_t holdSamples[kQueueMutexSiteSlots]{};
  std::uint64_t holdNanos[kQueueMutexSiteSlots]{};
  std::uint64_t maxHoldNanos[kQueueMutexSiteSlots]{};
  std::size_t used = 0;
  std::uint64_t overflowAcquires = 0;
  std::uint64_t overflowAcquireWaitNanos = 0;
};

QueueMutexSiteTable& queueMutexSiteTable() {
  static QueueMutexSiteTable table;
  return table;
}

}  // namespace

// queueMutexSplitEnabled() / noteQueueMutexSite() / queueMutexProbeNanos()
// have external (dxmt9::) linkage -- not anonymous-namespace-local -- because
// dxmt9_queue.cpp (QueueLifecycleController, a different translation unit)
// also needs to record SEGMENT-HOLD samples at the interior unlock/relock and
// cv-wait boundaries it owns. See dxmt9_queue_mutex_diag.hpp for the shared
// declarations and the QueueMutexSegmentScope/noteQueueMutexSegmentIfEnabled
// helpers built on top of these three primitives.
bool queueMutexSplitEnabled() {
  static const bool enabled = [] {
    const char* env = std::getenv("DXMT9_PERF_QUEUE_MUTEX_SPLIT");
    return env && env[0] != '\0' && env[0] != '0';
  }();
  return enabled;
}

void noteQueueMutexSite(const char* site, std::uint64_t acquireWaitNs,
                        bool haveHold, std::uint64_t holdNs) {
  auto& t = queueMutexSiteTable();
  std::lock_guard tableLock(t.tableMutex);
  for (std::size_t i = 0; i < t.used; ++i) {
    if (t.names[i] == site) {
      ++t.acquires[i];
      t.acquireWaitNanos[i] += acquireWaitNs;
      if (haveHold) {
        ++t.holdSamples[i];
        t.holdNanos[i] += holdNs;
        if (holdNs > t.maxHoldNanos[i]) t.maxHoldNanos[i] = holdNs;
      }
      return;
    }
  }
  if (t.used < kQueueMutexSiteSlots) {
    t.names[t.used] = site;
    t.acquires[t.used] = 1;
    t.acquireWaitNanos[t.used] = acquireWaitNs;
    if (haveHold) {
      t.holdSamples[t.used] = 1;
      t.holdNanos[t.used] = holdNs;
      t.maxHoldNanos[t.used] = holdNs;
    }
    ++t.used;
    return;
  }
  ++t.overflowAcquires;
  t.overflowAcquireWaitNanos += acquireWaitNs;
}

std::uint64_t queueMutexProbeNanos(std::chrono::steady_clock::duration d) {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(d).count());
}

namespace {

// Token produced immediately before a site's real std::lock_guard /
// std::unique_lock construction (or, for a std::defer_lock site, before its
// explicit lock() call). Deliberately a plain trivially-copyable struct, not
// a clock read wrapped in a branch every time: when the split is disabled
// `enabled` is false and no clock is ever touched, matching the "near-zero
// cost when off -- one branch per site, no clock" requirement.
struct QueueMutexBeginToken {
  bool enabled = false;
  std::chrono::steady_clock::time_point t0{};
};

QueueMutexBeginToken queueMutexProbeBegin() {
  if (!queueMutexSplitEnabled()) {
    return {};
  }
  return {true, std::chrono::steady_clock::now()};
}

// RAII probe placed immediately AFTER the site's real lock object has
// acquired the mutex (i.e. right after `std::lock_guard lock(mutex_);` /
// `std::unique_lock lock(mutex_);` / the explicit `lock.lock()` on a
// std::defer_lock site). It never touches mutex_ itself -- the real lock
// object still owns and releases it exactly as before.
//
// Declared textually AFTER the real lock in the same scope, this probe is
// destroyed BEFORE the real lock object at every scope exit (including
// early returns), by ordinary C++ reverse-construction-order destruction.
// So for a simple site (skipHold=false, no manual unlock()/lock(), no cv
// wait, lock never hand to another function) the probe's destructor fires
// an instant before the real unlock -- close enough to the true hold
// duration for contention triage. Sites that violate that assumption are
// marked skipHold=true at construction and this probe then records only the
// acquire-wait already captured at construction time.
class QueueMutexProbeScope {
 public:
  QueueMutexProbeScope(QueueMutexBeginToken begin, const void* mutex, const char* site,
                       bool skipHold = false)
      : site_(site), skipHold_(skipHold), enabled_(begin.enabled), mutex_(mutex) {
    // Only uninterrupted RAII critical sections qualify. Callers handing the
    // lock to lifecycle/CV helpers use the separately bracketed segments.
    if (!skipHold_ && supply::enabled()) {
      holdAttempt_ = supply::nextWaitAttempt();
      supply::record(supply::Event::QueueMutexHoldBegin, mutex_, holdAttempt_);
    }
    if (!enabled_) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    acquireWaitNs_ = queueMutexProbeNanos(now - begin.t0);
    holdStart_ = now;
  }

  QueueMutexProbeScope(const QueueMutexProbeScope&) = delete;
  QueueMutexProbeScope& operator=(const QueueMutexProbeScope&) = delete;

  ~QueueMutexProbeScope() {
    if (holdAttempt_) {
      supply::record(supply::Event::QueueMutexHoldEnd, mutex_, holdAttempt_,
                     queueMutexSiteId(site_));
    }
    if (!enabled_) {
      return;
    }
    if (skipHold_) {
      noteQueueMutexSite(site_, acquireWaitNs_, /*haveHold=*/false, 0);
    } else {
      const auto holdNs =
          queueMutexProbeNanos(std::chrono::steady_clock::now() - holdStart_);
      noteQueueMutexSite(site_, acquireWaitNs_, /*haveHold=*/true, holdNs);
    }
  }

 private:
  const char* site_;
  bool skipHold_;
  bool enabled_;
  const void* mutex_;
  std::uint64_t holdAttempt_ = 0;
  std::uint64_t acquireWaitNs_ = 0;
  std::chrono::steady_clock::time_point holdStart_{};
};

}  // namespace

void logQueueMutexSites(std::uint64_t presents) {
  if (!queueMutexSplitEnabled()) {
    return;
  }
  auto& t = queueMutexSiteTable();
  std::lock_guard tableLock(t.tableMutex);
  const double p = presents ? static_cast<double>(presents) : 1.0;
  for (std::size_t i = 0; i < t.used; ++i) {
    dxmt9::util::logf(
        dxmt9::util::LogLevel::Info, "dxmt9-queue-mutex",
        "site=%s acquires=%llu acquires_per_present=%.3f "
        "acquire_wait_ms=%.3f acquire_wait_ms_per_present=%.4f "
        "hold_ms=%.3f hold_samples=%llu max_hold_us=%.1f",
        t.names[i] ? t.names[i] : "untagged",
        static_cast<unsigned long long>(t.acquires[i]),
        static_cast<double>(t.acquires[i]) / p,
        static_cast<double>(t.acquireWaitNanos[i]) / 1.0e6,
        static_cast<double>(t.acquireWaitNanos[i]) / 1.0e6 / p,
        static_cast<double>(t.holdNanos[i]) / 1.0e6,
        static_cast<unsigned long long>(t.holdSamples[i]),
        t.holdSamples[i] ? static_cast<double>(t.maxHoldNanos[i]) / 1.0e3
                         : 0.0);
  }
  if (t.overflowAcquires) {
    dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-queue-mutex",
                      "site=<overflow> acquires=%llu acquire_wait_ms=%.3f "
                      "(raise kQueueMutexSiteSlots)",
                      static_cast<unsigned long long>(t.overflowAcquires),
                      static_cast<double>(t.overflowAcquireWaitNanos) / 1.0e6);
  }
}

namespace {
// Tiny helper that uploads a printf-formatted label to the bridge as an
// autoreleased NSString, then returns a non-owning WMT::String view. The
// NSString lives on the autoreleasepool of the encoding thread — long
// enough for the setLabel: selector to retain it, but never longer.
template <std::size_t Cap = 96>
WMT::String makeLabelStringFmt(const char* fmt, ...) {
  char buf[Cap];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  return WMT::String::string(buf, WMTUTF8StringEncoding);
}

std::atomic_uint64_t gCommandBufferLabelCounter{0};

[[noreturn]] void abortDceLookaheadPendingFailOpen(const char* reason) {
  std::fprintf(stderr,
               "[dxmt9-queue] fatal: encoded DCE lookahead prefix could not "
               "be finalized (%s)\n",
               reason ? reason : "unknown");
  std::abort();
}


RenderTapeCaptureActionMode renderTapeCaptureActionMode() {
  static const auto mode = [] {
    const char* env = std::getenv("DXMT9_RENDER_TAPE_CAPTURE");
    const bool requested = env && env[0] != '\0' && std::strcmp(env, "0") != 0;
    if (!requested) return RenderTapeCaptureActionMode::Disabled;
    const char* profile = std::getenv("DXMT9_RENDER_TAPE_ACTION_PROFILE");
    const auto selected = resolveRenderTapeCaptureActionMode(
        requested, profile ? profile : "");
    if (selected == RenderTapeCaptureActionMode::Invalid)
      util::logf(util::LogLevel::Warn, "dxmt9-queue",
                 "invalid Render Tape action profile; capture disabled, normal actions retained");
    return selected;
  }();
  return mode;
}

bool encodeSlotPsoPrefetchDisabled() {
  static const bool disabled = [] {
    const char* env = std::getenv("DXMT9_DISABLE_ENCODE_SLOT_PSO_PREFETCH");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return disabled;
}

bool encodeSlotPsoPrefetchEnabled() {
  return !encodeSlotPsoPrefetchDisabled();
}

void traceEncodeFnStage(const char* stage,
                        std::size_t slotIndex,
                        const core::ChunkSlot& slot) {
  if (!core::metalqueue::queueTraceEnabled()) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-encodefn]"
      << " stage=" << stage
      << " seq=" << static_cast<unsigned long long>(slot.seqId)
      << " slot=" << slotIndex
      << " commands=" << slot.commandCount()
      << " prefetch_sealed=" << (slot.prefetchedPipelinesSealed() ? 1 : 0);
  core::metalqueue::emitQueueTraceLine(out.str());
}

void tracePsoPrefetchStage(const char* stage,
                           const core::ChunkSlot& slot,
                           std::size_t commandIndex = std::numeric_limits<std::size_t>::max()) {
  if (!core::metalqueue::queueTraceEnabled()) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-pso-prefetch]"
      << " stage=" << stage
      << " seq=" << static_cast<unsigned long long>(slot.seqId)
      << " commands=" << slot.commandCount();
  if (commandIndex != std::numeric_limits<std::size_t>::max()) {
    out << " command=" << commandIndex;
  }
  core::metalqueue::emitQueueTraceLine(out.str());
}

bool encodeSlotPsoProbeKeyMemoDisabled() {
  static const bool disabled = [] {
    const char* env = std::getenv("DXMT9_DISABLE_ENCODE_SLOT_PSO_PROBE_KEY_MEMO");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return disabled;
}

bool encodeSlotPsoSemanticMemoDisabled() {
  static const bool disabled = [] {
    const char* env = std::getenv("DXMT9_DISABLE_ENCODE_SLOT_PSO_SEMANTIC_MEMO");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return disabled;
}

bool encodeSlotPsoSemanticSplitEnabled() {
  static const bool enabled = [] {
    const char* env =
        std::getenv("DXMT9_PERF_ENCODE_SLOT_PSO_SEMANTIC_SPLIT");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return enabled;
}

bool encodeSlotPsoSemanticMissSplitEnabled() {
  static const bool enabled = [] {
    const char* env =
        std::getenv("DXMT9_PERF_ENCODE_SLOT_PSO_SEMANTIC_MISS_SPLIT");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return enabled;
}

bool encodeSlotPsoResourceShapeOpportunityEnabled() {
  static const bool enabled = [] {
    const char* env =
        std::getenv("DXMT9_PERF_ENCODE_SLOT_PSO_RESOURCE_SHAPE_OPPORTUNITY");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return enabled;
}

bool encodeSlotPsoResourceShapeMemoEnabled() {
  static const bool enabled = [] {
    const char* disableEnv =
        std::getenv("DXMT9_DISABLE_ENCODE_SLOT_PSO_RESOURCE_SHAPE_MEMO");
    return !(disableEnv && disableEnv[0] != '\0' &&
             std::strcmp(disableEnv, "0") != 0);
  }();
  return enabled;
}

enum class QueueWorkerRole {
  Encode,
  Finish,
  Completion,
};

#if defined(__APPLE__)
struct QueueWorkerThreadProfile {
  const char* name;
  qos_class_t qos;
};

QueueWorkerThreadProfile queueWorkerThreadProfile(QueueWorkerRole role) noexcept {
  switch (role) {
    case QueueWorkerRole::Encode:
      return {.name = "dxmt9-encode", .qos = QOS_CLASS_USER_INITIATED};
    case QueueWorkerRole::Finish:
      return {.name = "dxmt9-finish", .qos = QOS_CLASS_DEFAULT};
    case QueueWorkerRole::Completion:
      return {.name = "dxmt9-completion", .qos = QOS_CLASS_UTILITY};
  }
  return {.name = "dxmt9-worker", .qos = QOS_CLASS_DEFAULT};
}
#endif

void configureQueueWorkerThread(QueueWorkerRole role) noexcept {
#if defined(__APPLE__)
  const auto profile = queueWorkerThreadProfile(role);
  pthread_setname_np(profile.name);
  (void)pthread_set_qos_class_self_np(profile.qos, 0);
#else
  (void)role;
#endif
}

std::function<void()> makeQueueWorkerLoop(QueueWorkerRole role,
                                          std::function<void()> loop) {
  return [role, loop = std::move(loop)]() mutable {
    configureQueueWorkerThread(role);
    loop();
  };
}

// R-BACK-3.7 / R-BACK-3.8 / R-BACK-4.8 — archive path resolution moved
// into archive_prewarm. The path now embeds the dxmt9 archive ABI
// version and the sanitized GPU family token so cross-process readers
// never observe an archive that was serialized against an incompatible
// emitter / variant-key encoding (design §6.1).
std::string resolveShaderCachePath(WMT::Device device) {
  const auto mode = archive_prewarm::resolveMode();
  return archive_prewarm::resolveArchivePath(device, mode);
}

bool surfaceAliasesTracedTexture(resources::Pool& pool, core::Handle handle) {
  const auto wanted = debug::traceTextureHandle();
  if (wanted == 0 || !handle) {
    return false;
  }
  const auto* surface = pool.findSurface(handle.value);
  return surface && surface->aliasTexture.value == wanted;
}

void traceTextureSurfaceOp(resources::Pool& pool, const char* op,
                           core::Handle a = {}, core::Handle b = {},
                           core::Handle c = {}) {
  if (!op ||
      (!surfaceAliasesTracedTexture(pool, a) &&
       !surfaceAliasesTracedTexture(pool, b) &&
       !surfaceAliasesTracedTexture(pool, c))) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-texture] surface-op " << op;
  if (a) out << " a=0x" << std::hex << a.value << std::dec;
  if (b) out << " b=0x" << std::hex << b.value << std::dec;
  if (c) out << " c=0x" << std::hex << c.value << std::dec;
  core::metalqueue::emitTextureTraceLine(out.str());
}

void traceTextureClear(resources::Pool& pool, const core::ClearDesc& desc) {
  bool tracesTexture = false;
  for (const auto& attachment : desc.colorAttachments) {
    tracesTexture = tracesTexture || surfaceAliasesTracedTexture(pool, attachment.handle);
  }
  tracesTexture = tracesTexture || surfaceAliasesTracedTexture(pool, desc.depthStencil.handle);
  if (!tracesTexture) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-texture] clear flags color=" << (desc.clearColor ? 1 : 0)
      << " depth=" << (desc.clearDepth ? 1 : 0)
      << " stencil=" << (desc.clearStencil ? 1 : 0)
      << " rgba=(" << desc.color.r << "," << desc.color.g << ","
      << desc.color.b << "," << desc.color.a << ")"
      << " depthValue=" << desc.depth
      << " stencilValue=" << desc.stencil
      << " rects=" << desc.rects.size();
  core::metalqueue::emitTextureTraceLine(out.str());
}

class PerfScope {
 public:
  explicit PerfScope(void (*record)(std::uint64_t)) : record_(record) {}
  ~PerfScope() {
    if (!record_) {
      return;
    }
    const auto elapsed = std::chrono::steady_clock::now() - started_;
    record_(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
  }

  PerfScope(const PerfScope&) = delete;
  PerfScope& operator=(const PerfScope&) = delete;

 private:
  void (*record_)(std::uint64_t) = nullptr;
  std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
};

}  // namespace

CommandQueue::CommandQueue(WMT::Device device, core::BackendLimits limits,
                           bool cpuReadySessionLaneEnabled,
                           bool /*renderTapePublisherCaptureEnabled*/,
                           render::RenderPartitionConfig renderPartitionConfig,
                           render::EncodeExecutionTopology
                               encodeExecutionTopology,
                           direct_wire::ExecutionLane executionLane)
    : executionLane_(executionLane),
      cpuReadyTape_(cpuReadySessionLaneEnabled
                        ? core::CpuReadyTapeConfig::queueSessionStreaming(
                              kCommandChunkCount)
                        : core::CpuReadyTapeConfig::queueCompatibility(
                              kCommandChunkCount)),
      device_(device),
      cpuReadySessionLaneEnabled_(cpuReadySessionLaneEnabled),
      cpuReadyEarlyPrefixLaneEnabled_(
          core::metalqueue::cpuReadyEarlyPrefixEnvEnabled(
              std::getenv("DXMT9_CPU_READY_TAPE"),
              std::getenv("DXMT9_CPU_READY_EARLY_PREFIX"))),
      renderPartitionConfig_(renderPartitionConfig),
      encodeExecutionTopology_(encodeExecutionTopology),
      limits_(limits),
      // R-BACK-3.9 — Mode::Full defers the archive load: shaderArchive_
      // starts default-constructed (empty, zero I/O) here and the real
      // load is kicked off asynchronously in the ctor body below. Lazy
      // and Disabled keep the original synchronous ctor call verbatim
      // ("device init behavior with DXMT9_PREWARM=disabled|lazy
      // unchanged"). The ternary only evaluates the selected branch, so
      // resolveShaderCachePath() (which itself calls resolveMode()) is
      // not invoked at all for Full mode.
      shaderArchive_(archive_prewarm::resolveMode() == archive_prewarm::Mode::Full
                         ? shaders::Archive()
                         : shaders::Archive(device, resolveShaderCachePath(device))) {
  const auto captureActionMode = renderTapeCaptureActionMode();
  initializeRenderTapeActionProfile(
      captureActionMode == RenderTapeCaptureActionMode::TapeExact);
  if (captureActionMode == RenderTapeCaptureActionMode::Normal)
    util::logf(util::LogLevel::Info, "dxmt9-queue",
               "Render Tape normal-action capture: diagnostic only, replay unqualified");
  if (!render::encodeExecutionTopologyValid(encodeExecutionTopology_) ||
      !render::encodeExecutionTopologyImplemented(
          encodeExecutionTopology_)) {
    util::logf(util::LogLevel::Error, "dxmt9-queue",
               "unsupported encode execution topology storage=%u placement=%u",
               static_cast<unsigned>(encodeExecutionTopology_.storage),
               static_cast<unsigned>(encodeExecutionTopology_.placement));
    return;
  }
  if (!device_) {
    return;
  }
  // R-BACK-3.7 / R-BACK-3.8 / R-BACK-3.9 — drive the prewarm step now that
  // the archive instance is constructed. Lazy/Disabled run the original
  // synchronous §6.1 failure-mode table (missing / lock_busy / entries /
  // bytes / load_ns counters), unchanged. Full mode instead begins the
  // async load: shaderArchive_ stays empty — pipeline-cache builders
  // already treat an empty archive as "compile fresh, no archive attach"
  // — until the background thread attaches it; archive-add side effects
  // that race the load are queued and replayed on attach
  // (dxmt9_pipeline_cache.cpp's submitPipelineBuild /
  // dxmt9_archive_prewarm.cpp's queueArchiveBackfill). Neither path
  // blocks queue init beyond a single bounded flock retry budget /
  // a stat() call.
  {
    const auto prewarmMode = archive_prewarm::resolveMode();
    if (prewarmMode == archive_prewarm::Mode::Full) {
      shaderArchive_.beginAsyncFullLoad(
          device, archive_prewarm::resolveArchivePath(device, prewarmMode));
    } else {
      archive_prewarm::run(device, shaderArchive_.path(), prewarmMode);
    }
    // R-BACK-3.11 — a non-default shader debug-env key (the
    // DXMT_DISABLE_*/DXMT_FORCE_*/DXMT9_PROBE_* classifier family) means
    // this session's compiled shader variants must not land in the
    // shared production archive. Gate save only; load above still
    // proceeds normally so a probe session still benefits from a warm
    // cache built by prior, non-diagnostic sessions.
    if (!pipeline::shaderSourceDebugEnvIsDefault()) {
      shaderArchive_.poisonSave();
    }
  }
  queue_ = device_.newCommandQueue(0);
  if (!queue_) {
    return;
  }
  queueView_ = WMT::CommandQueue{queue_.handle};
  // M1: name the queue so frame captures don't show a generic
  // <CAMetalQueue: 0x...>. deviceId is the underlying MTLDevice handle —
  // good enough to disambiguate multi-GPU configs in Xcode captures.
  queueView_.setLabel(makeLabelStringFmt("dxmt9-q-0x%llx",
      static_cast<unsigned long long>(device_.handle)));
  transientArena_.init(device_);

  // R-BACK-5.7: probe `MTLDevice.hasUnifiedMemory` ONCE at queue/device
  // init and cache the result on the resource pool. Per-resource code
  // (createTexture, stageTextureUpload, …) reads `pool_.hasUnifiedMemory_`
  // — never re-queries Metal — so the storage-mode and staging-blit
  // decisions stay one-shot per resource and consistent for that
  // resource's lifetime.
  pool_.setHasUnifiedMemory(device_.hasUnifiedMemory());
  // R-BACK-13.* — cache Apple3 GPU family support so the tile-shader FFP
  // selector can gate on a single bool. WMTGPUFamilyApple3 is the floor
  // for `MTLTileRenderPipelineDescriptor` and programmable blending.
  pool_.setSupportsApple3(device_.supportsFamily(WMTGPUFamilyApple3));
  // R-BACK-12.22 — Stage 2 argument-buffer hybrid capability gate. Enable
  // only when the device supports Tier-2 argbufs AND lives on Apple3+.
  // Probed once and cached on the pool so per-encoder selection is a
  // single bool read with no Metal traffic.
  // DXMT9_DISABLE_ARGBUF_HYBRID escape hatch: forces the gate off so a
  // suspected Stage 2 regression can be tested in isolation against the
  // Stage 1 baseline without rebuilding.
  {
    const auto tier = device_.argumentBuffersSupport();
    const bool tierOk = tier >= WMTArgumentBuffersTier2;
    const char* disableEnv = std::getenv("DXMT9_DISABLE_ARGBUF_HYBRID");
    const bool disabled =
        disableEnv && disableEnv[0] != '\0' && std::strcmp(disableEnv, "0") != 0;
    pool_.setArgbufHybridEnabled(!disabled && tierOk && pool_.supportsApple3());
  }
  // R-BACK-12.22 / 12.24 — build the queue-owned MTLArgumentEncoder when
  // the capability gate held. The encoder is shared across every render
  // pass on this queue; per-pass `openArgbuf` retargets it onto the
  // freshly reserved transient storage. When the gate failed, the
  // resource stays uninitialized and `openArgbuf` returns an empty
  // handle — the Stage 1 binding path then runs unchanged. Skip on a
  // sentinel-null device (test/fake-backend fixtures); ArgbufEncoderResource::init
  // tolerates a null handle but the gate above already short-circuits.
  if (pool_.argbufHybridEnabled() && device_) {
    argbufEncoderResource_.init(device_);
  }
  // R-BACK-12.22..12.26 (resource-array sub-mode) — opt-in second lane.
  // Build the 20-entry resource-array encoder ONLY when the constants-only
  // Stage 2 gate held AND the DXMT9_ARGBUF_RESOURCE_ARRAY env flag is set.
  // Default off: resourceArrayLaneActive_ stays false, the second encoder
  // stays uninitialized, and every Stage 2 pass uses the byte-identical
  // constants-only encoder. When on, the encoder thread selects this
  // encoder + the resource-array PSO bit per pass.
  resourceArrayLaneActive_ =
      pool_.argbufHybridEnabled() && shaders::argbufResourceArrayEnabled();
  if (resourceArrayLaneActive_ && device_) {
    resourceArrayEncoderResource_.initResourceArray(device_);
    // If the extended encoder failed to build (driver rejected the 20-entry
    // table), fall back to the constants-only lane rather than half-enable.
    if (!resourceArrayEncoderResource_.initialized()) {
      resourceArrayLaneActive_ = false;
    }
  }
  // R-BACK-14.* — bind the small-resource heap manager to the same
  // WMT::Device + unified-memory probe used by the pool's storage-mode
  // selectors. Init must run before initializer_ / encode loops because
  // the very first createTexture / createBuffer can reach the heap path.
  pool_.heapManager().init(device_, pool_.hasUnifiedMemory_);

  initializer_ = std::make_unique<resources::Initializer>(*this, pool_, device_);

  // PipelineLifecycleObserver is a bounded, opt-in owner-evidence sink.  It
  // is allocated before binding so every subsequent producer/import/replay
  // transition uses the same queue-owned observer and exact Tape locator.
  const char* pipelineObserverEnv = std::getenv(
      "DXMT9_PERF_PIPELINE_LIFECYCLE_OBSERVER");
  if (pipelineObserverEnv && pipelineObserverEnv[0] != '\0' &&
      pipelineObserverEnv[0] != '0') {
    pipelineLifecycleObserver_ =
        std::make_unique<dxmt9::queue::PipelineLifecycleObserver>(true, true);
  }

  // Bind queueLifecycle_ to our own state + a pool-based surface-compat
  // hook. CommandQueue is its own lifecycle root.
  bindSelfLifecycle([this](core::Handle h) -> std::uint32_t {
    if (!h) return 0;
    auto* surface = pool_.findSurface(h.value);
    if (!surface) return 0;
    return core::metalcompat::isFloatRenderTargetFormat(surface->desc.format)
        ? static_cast<std::uint32_t>(core::metalcompat::CompatFlagBits::CompatFlagFp16)
        : 0u;
  });

  // R-BACK-31.7 — construct the render backend before the worker threads
  // start, so backend_ is non-null the first time the encode loop runs.
  // With DXMT9_RENDER_MODE unset this resolves to the promoted
  // FrameGraphBackend passcoalesce lane. Explicit "traditional" retains the
  // source-order byte-identical rollback.
  backend_ = render::createBackendFromEnv();

  // The stable topology deliberately keeps representation and placement
  // separate: Replay constructs the queue-owned final ChunkSlot, then the
  // dedicated encode worker consumes that immutable slot. Threads block on
  // writeCv_ until the first submit; no race with DeviceImpl's still-
  // completing ctor because submits can only happen after CreateDXMT9Device
  // returns.
  DXMT_ASSERT(render::dedicatedEncodeWorkerCount(
                  encodeExecutionTopology_) == 1u);
  startThreads(
      [this] {
        if (executionLane_ == direct_wire::ExecutionLane::DirectWireEncode) {
          runDirectWireEncodeLoop();
          return;
        }
        auto encodeSingleSource = [this](
                                          const core::metalqueue::WorkerOwnedSourceSnapshot& workerSource,
                                          const core::metalqueue::GenerationQualifiedSourceBorrow& borrow)
            -> std::optional<core::metalqueue::QueueSubmissionRecord> {
              const auto source = workerSource.copyValue();
              std::optional<core::metalqueue::QueueSubmissionRecord> result;
              const bool visited = borrow.visitPayload(
                  [&](const core::metalqueue::SynchronousSourcePayloadBorrow&
                          payloadBorrow) {
                    const auto payload = payloadBorrow.checkedView();
                    const auto* legacySlot = payload.legacyPayload();
                    if (!legacySlot) {
                      auto ctx = makeEncodeContext();
                      encoders::EncodeChunkOptions options{};
                      options.partitionExecutionMode =
                          renderPartitionConfig_.resolved;
                      options.partitionSource = core::CpuReadyTape::SourceRef{
                          .id = source.sourceId,
                          .storage = source.storage,
                      };
                      if (tapeRuntimeObserverEndpoint_.enabled()) {
                        const auto lease = acquireTapeRuntimeCapture();
                        if (payload.commandCount() > UINT32_MAX) {
                          lease.visit([](render::TapeRuntimeCaptureAttachment& root) noexcept {
                            root.topology().fail();
                          });
                          result = backend_->onSourceReady(ctx, source.slotIndex, payload,
                              source.seqId, std::move(options));
                        } else {
                          const render::TapeTopologySourceRange range{options.partitionSource,
                              source.seqId, 0u, static_cast<std::uint32_t>(payload.commandCount())};
                          render::ScopedTapeTopologyInvocation topology(
                              render::retainTapeTopologyInvocation(lease, std::span(&range, 1u)));
                          result = backend_->onSourceReady(ctx, source.slotIndex, payload,
                              source.seqId, std::move(options));
                        }
                      } else {
                        result = backend_->onSourceReady(ctx, source.slotIndex, payload,
                            source.seqId, std::move(options));
                      }
                      return;
                    }
                    auto& slot = *const_cast<core::ChunkSlot*>(legacySlot);
                    const std::size_t slotIndex = source.slotIndex;
                    traceEncodeFnStage("entry", slotIndex, slot);
                    if (::dxmt9::supply::enabled())
                      ::dxmt9::supply::record(::dxmt9::supply::Event::EncodePrefetchBegin,
                                            &queueLifecycle_, source.seqId);
                    if (encodeSlotPsoPrefetchEnabled() &&
                        !slot.prefetchedPipelinesSealed()) {
                      traceEncodeFnStage("before-pso-prefetch", slotIndex, slot);
                      PerfScope scope(perf::countEncodeSlotPsoPrefetchCpuTime);
                      prefetchSlotPipelines(slot);
                      traceEncodeFnStage("after-pso-prefetch", slotIndex, slot);
                    }
                    if (::dxmt9::supply::enabled())
                      ::dxmt9::supply::record(::dxmt9::supply::Event::EncodePrefetchEnd,
                                            &queueLifecycle_, source.seqId);
                    traceEncodeFnStage("before-make-context", slotIndex, slot);
                    auto ctx = makeEncodeContext();
                    traceEncodeFnStage("after-make-context", slotIndex, slot);
                    traceEncodeFnStage("before-backend-onChunkReady", slotIndex, slot);
                    encoders::EncodeChunkOptions options{};
                    options.partitionExecutionMode =
                        renderPartitionConfig_.resolved;
                    options.partitionSource = core::CpuReadyTape::SourceRef{
                        .id = source.sourceId,
                        .storage = source.storage,
                    };
                    if (::dxmt9::supply::enabled())
                      ::dxmt9::supply::record(::dxmt9::supply::Event::EncodeBackendBegin,
                                            &queueLifecycle_, source.seqId,
                                            reinterpret_cast<std::uintptr_t>(backend_.get()));
                    if (tapeRuntimeObserverEndpoint_.enabled()) {
                      const render::TapeTopologySourceRange range{options.partitionSource,
                          source.seqId, 0u, static_cast<std::uint32_t>(slot.commandCount())};
                      render::ScopedTapeTopologyInvocation topology(
                          render::retainTapeTopologyInvocation(acquireTapeRuntimeCapture(),
                              std::span(&range, 1u)));
                      result = backend_->onChunkReady(ctx, slotIndex, slot, std::move(options));
                    } else {
                      result = backend_->onChunkReady(ctx, slotIndex, slot, std::move(options));
                    }
                    if (::dxmt9::supply::enabled())
                      ::dxmt9::supply::record(::dxmt9::supply::Event::EncodeBackendEnd,
                                            &queueLifecycle_, source.seqId);
                    traceEncodeFnStage(result.has_value()
                                           ? "after-backend-onChunkReady-submission"
                                           : "after-backend-onChunkReady-inline",
                                       slotIndex, slot);
                  });
              return visited ? std::move(result) : std::nullopt;
            };
        if (cpuReadySessionCoordinatorSelected()) {
          runCpuReadySessionEncodeLoop(
              [this](std::uint64_t) { allocators_.reclaim(completedSeqIdLocked()); });
          return;
        }
        if (backend_->wantsNextChunkLookahead()) {
          runDceChunkLookaheadEncodeLoop(
              [this](std::uint64_t) { allocators_.reclaim(completedSeqIdLocked()); });
          return;
        }
        runEncodeLoop(
            encodeSingleSource,
            [this](std::uint64_t) { allocators_.reclaim(completedSeqIdLocked()); });
      },
      [this] { runFinishLoop(); },
      [this] { runCompletionWatcherLoop(); });
}

CommandQueue::CommandQueue(InertTestQueueTag,
                           WMT::Reference<WMT::CommandQueue> queue,
                           core::BackendLimits limits)
    : cpuReadySessionLaneEnabled_(false),
      queue_(std::move(queue)),
      queueView_(queue_.handle),
      limits_(limits) {
  initializeRenderTapeActionProfile(false);
}

CommandQueue::CommandQueue(ArenaLeaseTestQueueTag,
                           core::BackendLimits limits,
                           WMT::Reference<WMT::CommandQueue> queue,
                           render::RenderPartitionConfig renderPartitionConfig,
                           bool exactRenderTapeActionProfile)
    : cpuReadyTape_(renderPartitionConfig.sourceIdentity.resolved ==
                            render::SourceIdentityMode::SegmentSerial
                        ? core::CpuReadyTapeConfig::queueCaptureStreaming(
                              kCommandChunkCount)
                        : core::CpuReadyTapeConfig::queueSessionStreaming(
                              kCommandChunkCount)),
      cpuReadySessionLaneEnabled_(false),
      renderPartitionConfig_(renderPartitionConfig),
      queue_(std::move(queue)), queueView_(queue_.handle), limits_(limits) {
  initializeRenderTapeActionProfile(exactRenderTapeActionProfile);
  bindSelfLifecycle([](core::Handle) -> std::uint32_t { return 0; });
  stop_ = false;
  wsiAdmissionStopped_.store(false, std::memory_order_release);
}

void CommandQueue::initializeRenderTapeActionProfile(bool exact) noexcept {
  std::lock_guard lock(renderTapeActionProfileMutex_);
  (void)renderTapeActionProfileHistory_.initialize(exact);
  renderTapeExactAttachmentPreservation_.store(
      renderTapeActionProfileHistory_.snapshot().currentProfile ==
          kRenderTapeActionProfileExact,
      std::memory_order_release);
}

void CommandQueue::setRenderTapeExactAttachmentPreservation(bool enabled) noexcept {
  std::lock_guard lock(renderTapeActionProfileMutex_);
  renderTapeActionProfileHistory_.set(enabled);
  renderTapeExactAttachmentPreservation_.store(enabled, std::memory_order_release);
}

RenderTapeActionProfileSnapshot
CommandQueue::renderTapeActionProfileSnapshot() const noexcept {
  std::lock_guard lock(renderTapeActionProfileMutex_);
  return renderTapeActionProfileHistory_.snapshot();
}

encoders::EncodeContext CommandQueue::makeEncodeContext() {
  // Snapshot + reset the chunk-import dirty accumulator. The dirty
  // bits and high-water counters move to the freshly-built
  // EncodeContext; the queue's pendingDirty_ resets to all-clean so the
  // next chunk's records start fresh. C2 still calls markAllDirty(...)
  // at encoder init per R-BACK-12.12 to fold in the implicit
  // "everything could have changed since last encode" semantic.
  // Note: device_ may be a sentinel-null handle for fake-backend test
  // fixtures (see tests/native/backend/resource_hazard_spec.cpp). The
  // real Metal-side dereference happens deep inside encoders::encodeChunk
  // / encoders::encodeDraw; assertion belongs there, not at context
  // creation.
  std::uint64_t transientCompletedSeqId = 0;
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "make_encode_context");
    transientCompletedSeqId = completedSeqIdLocked();
  }
  auto ctx = encoders::EncodeContext{
      device_, limits_, pool_, pipelineCache_, allocators_,
      &shaderArchive_.reference(), &shaderArchive_.path(),
      *this,
      consumePendingDirty(),
  };
  ctx.transientCompletedSeqId = transientCompletedSeqId;
  ctx.drawRecorder = testOnlyDrawRecorder_;
  ctx.replayObserver = replayObserver_;
  ctx.pipelineLifecycleObserver = pipelineLifecycleObserver_
      ? pipelineLifecycleObserver_->productionSink()
      : dxmt9::queue::PipelineLifecycleObserverSink{};
  return ctx;
}

void CommandQueue::prefetchSlotPipelines(core::ChunkSlot& slot) {
  perf::countEncodeSlotPsoPrefetchInvocation();
  DXMT_ASSERT(!slot.prefetchedPipelinesSealed() &&
              "prefetchSlotPipelines called after slot prefetch seal");
  tracePsoPrefetchStage("begin", slot);
  if (!device_) {
    slot.sealPrefetchedPipelines();
    tracePsoPrefetchStage("no-device-sealed", slot);
    return;
  }
  constexpr std::size_t beginCommand = 0;
  const auto commandCount = slot.commandCount();
  if (beginCommand >= commandCount) {
    slot.sealPrefetchedPipelines();
    tracePsoPrefetchStage("end-sealed", slot);
    return;
  }
  perf::countEncodeSlotPsoPrefetchCommands(
      static_cast<std::uint64_t>(commandCount - beginCommand));
  static constexpr std::size_t kDrawHandleReuseTableCapacity = 2048;
  static_assert((kDrawHandleReuseTableCapacity &
                 (kDrawHandleReuseTableCapacity - 1)) == 0,
                "draw handle reuse table capacity must be a power of two");
  static constexpr std::size_t kDrawProbeKeyMemoTableCapacity = 512;
  static_assert((kDrawProbeKeyMemoTableCapacity &
                 (kDrawProbeKeyMemoTableCapacity - 1)) == 0,
                "draw probe-key memo table capacity must be a power of two");
  static constexpr std::size_t kDrawSemanticMemoTableCapacity = 2048;
  static_assert((kDrawSemanticMemoTableCapacity &
                 (kDrawSemanticMemoTableCapacity - 1)) == 0,
                "draw semantic memo table capacity must be a power of two");
  static constexpr std::size_t kDrawResourceShapeMemoTableCapacity = 2048;
  static_assert((kDrawResourceShapeMemoTableCapacity &
                 (kDrawResourceShapeMemoTableCapacity - 1)) == 0,
                "draw resource-shape memo table capacity must be a power of two");
  struct DrawSemanticMemoKey {
    std::uint64_t fingerprint = 0;
    bool argbufHybridMode = false;
    bool argbufResourceArray = false;
    bool argbufDirectCbufMode = false;

    constexpr bool operator==(const DrawSemanticMemoKey&) const = default;
  };
  struct DrawSemanticMemoEntry {
    DrawSemanticMemoKey key{};
    const core::FlatDrawStateRecord* hot = nullptr;
    const core::DrawShaderLayoutContext* shaderLayout = nullptr;
    core::PsoHandle handle{};
    std::uint64_t epoch = 0;
  };
  struct DrawSemanticMemoLookup {
    core::PsoHandle handle{};
    std::size_t index = 0;
    bool hit = false;
    bool overflow = false;
  };
  struct DrawResourceShapeMemoEntry {
    DrawSemanticMemoKey key{};
    const core::FlatDrawStateRecord* hot = nullptr;
    const core::DrawShaderLayoutContext* shaderLayout = nullptr;
    pipeline::ShaderVariantKey probeKey{};
    core::PsoHandle handle{};
    std::uint64_t epoch = 0;
  };
  struct DrawResourceShapeMemoLookup {
    const DrawResourceShapeMemoEntry* entry = nullptr;
    std::size_t index = 0;
    bool hit = false;
    bool overflow = false;
  };
  struct DrawProbeKeyMemoEntry {
    pipeline::ShaderVariantKey probeKey{};
    DrawSemanticMemoKey semanticKey{};
    const core::FlatDrawStateRecord* hot = nullptr;
    const core::DrawShaderLayoutContext* shaderLayout = nullptr;
    core::PsoHandle handle{};
    std::uint64_t epoch = 0;
  };
  struct DrawProbeKeyMemoLookup {
    core::PsoHandle handle{};
    const DrawProbeKeyMemoEntry* entry = nullptr;
    std::size_t index = 0;
    bool hit = false;
    bool overflow = false;
  };
  struct DrawHandleReuseEntry {
    core::PsoHandle handle{};
    std::uint64_t epoch = 0;
  };
  static thread_local std::array<DrawHandleReuseEntry,
                                 kDrawHandleReuseTableCapacity>
      seenDrawPsoHandles{};
  static thread_local std::array<DrawSemanticMemoEntry,
                                 kDrawSemanticMemoTableCapacity>
      drawSemanticMemo{};
  static thread_local std::array<DrawProbeKeyMemoEntry,
                                 kDrawProbeKeyMemoTableCapacity>
      drawProbeKeyMemo{};
  static thread_local std::uint64_t drawPsoMemoNextEpoch = 0;
  std::uint64_t drawPsoMemoEpoch = ++drawPsoMemoNextEpoch;
  if (drawPsoMemoEpoch == 0) {
    for (auto& entry : seenDrawPsoHandles) {
      entry.epoch = 0;
    }
    for (auto& entry : drawSemanticMemo) {
      entry.epoch = 0;
    }
    for (auto& entry : drawProbeKeyMemo) {
      entry.epoch = 0;
    }
    drawPsoMemoEpoch = ++drawPsoMemoNextEpoch;
  }
  core::PsoHandle previousDrawPsoHandle{};
  bool hasPreviousDrawPsoHandle = false;
  const bool drawSemanticMemoEnabled = !encodeSlotPsoSemanticMemoDisabled();
  const bool drawProbeKeyMemoEnabled = !encodeSlotPsoProbeKeyMemoDisabled();
  const bool drawSemanticSplitEnabled =
      drawSemanticMemoEnabled && encodeSlotPsoSemanticSplitEnabled();
  const bool drawSemanticMissSplitEnabled =
      encodeSlotPsoSemanticMissSplitEnabled();
  const bool drawResourceShapeOpportunityEnabled =
      drawSemanticMemoEnabled && encodeSlotPsoResourceShapeOpportunityEnabled();
  const bool drawResourceShapeBehaviorEnabled =
      drawSemanticMemoEnabled && encodeSlotPsoResourceShapeMemoEnabled();
  const bool drawResourceShapeMemoEnabled =
      drawResourceShapeOpportunityEnabled || drawResourceShapeBehaviorEnabled;
  std::uint64_t drawResourceShapeMemoEpoch = 0;
  std::array<DrawResourceShapeMemoEntry,
             kDrawResourceShapeMemoTableCapacity>* drawResourceShapeMemo =
      nullptr;
  if (drawResourceShapeMemoEnabled) {
    static thread_local std::array<DrawResourceShapeMemoEntry,
                                   kDrawResourceShapeMemoTableCapacity>
        drawResourceShapeMemoScratch{};
    static thread_local std::uint64_t drawResourceShapeMemoNextEpoch = 0;
    drawResourceShapeMemo = &drawResourceShapeMemoScratch;
    drawResourceShapeMemoEpoch = ++drawResourceShapeMemoNextEpoch;
    if (drawResourceShapeMemoEpoch == 0) {
      for (auto& entry : drawResourceShapeMemoScratch) {
        entry.epoch = 0;
      }
      drawResourceShapeMemoEpoch = ++drawResourceShapeMemoNextEpoch;
    }
  }
  auto mixDrawSemanticHash = [](std::uint64_t seed, std::uint64_t value) {
    return seed ^ (value + 0x9e3779b97f4a7c15ull + (seed << 6u) +
                   (seed >> 2u));
  };
  auto mixDrawSemanticHandle =
      [mixDrawSemanticHash](std::uint64_t seed, core::Handle handle) {
    return mixDrawSemanticHash(seed, handle.value);
  };
  auto mixDrawSemanticAttachment =
      [mixDrawSemanticHash, mixDrawSemanticHandle](
          std::uint64_t seed, const core::RenderTargetAttachment& attachment) {
    seed = mixDrawSemanticHandle(seed, attachment.handle);
    seed = mixDrawSemanticHash(seed, attachment.level);
    seed = mixDrawSemanticHash(seed, attachment.sampleCount);
    return seed;
  };
  auto vertexDeclPsoShapeEqual =
      [](const core::VertexDeclSnapshot& lhs,
         const core::VertexDeclSnapshot& rhs) {
    if (lhs.fvf != rhs.fvf || !(lhs.elements == rhs.elements)) {
      return false;
    }
    for (std::size_t i = 0; i < core::kMaxStreams; ++i) {
      if (lhs.streams[i].stride != rhs.streams[i].stride) {
        return false;
      }
    }
    return true;
  };
  auto drawSemanticMemoEquivalent =
      [vertexDeclPsoShapeEqual](
          const DrawSemanticMemoEntry& entry,
          const DrawSemanticMemoKey& key,
          const core::FlatDrawStateRecord& hot,
          const core::DrawShaderLayoutContext& shaderLayout) {
    if (entry.key != key || !entry.hot || !entry.shaderLayout) {
      return false;
    }
    const auto& prevHot = *entry.hot;
    const auto& prevLayout = *entry.shaderLayout;
    const auto& prevKey = prevHot.key;
    const auto& currentKey = hot.key;
    return prevKey.fvf == currentKey.fvf &&
           prevKey.vertexElementCount == currentKey.vertexElementCount &&
           prevKey.vertexShaderKind == currentKey.vertexShaderKind &&
           prevKey.pixelShaderKind == currentKey.pixelShaderKind &&
           prevKey.vertexShaderHash == currentKey.vertexShaderHash &&
           prevKey.pixelShaderHash == currentKey.pixelShaderHash &&
           prevKey.renderStateHash == currentKey.renderStateHash &&
           prevKey.textureMask == currentKey.textureMask &&
           prevKey.samplerStateMask == currentKey.samplerStateMask &&
           prevKey.renderTargetMask == currentKey.renderTargetMask &&
           prevKey.clipPlaneMask == currentKey.clipPlaneMask &&
           prevKey.clipPlanesHash == currentKey.clipPlanesHash &&
           prevKey.textures == currentKey.textures &&
           prevKey.textureLods == currentKey.textureLods &&
           prevKey.textureStageStateHashes ==
               currentKey.textureStageStateHashes &&
           prevKey.samplerStateHashes == currentKey.samplerStateHashes &&
           prevKey.colorAttachments == currentKey.colorAttachments &&
           prevKey.depthStencil == currentKey.depthStencil &&
           prevLayout.vertexShader.kind == shaderLayout.vertexShader.kind &&
           prevLayout.vertexShader.hash == shaderLayout.vertexShader.hash &&
           prevLayout.vertexShader.bytecode.hash ==
               shaderLayout.vertexShader.bytecode.hash &&
           prevLayout.pixelShader.kind == shaderLayout.pixelShader.kind &&
           prevLayout.pixelShader.hash == shaderLayout.pixelShader.hash &&
           prevLayout.pixelShader.bytecode.hash ==
               shaderLayout.pixelShader.bytecode.hash &&
           prevLayout.vertexConstantUsage ==
               shaderLayout.vertexConstantUsage &&
           prevLayout.pixelConstantUsage == shaderLayout.pixelConstantUsage &&
           prevLayout.clipPlaneMask == shaderLayout.clipPlaneMask &&
           vertexDeclPsoShapeEqual(prevLayout.vertexDecl,
                                   shaderLayout.vertexDecl);
  };
  auto drawResourceShapeMemoEquivalent =
      [vertexDeclPsoShapeEqual](
          const DrawResourceShapeMemoEntry& entry,
          const DrawSemanticMemoKey& key,
          const core::FlatDrawStateRecord& hot,
          const core::DrawShaderLayoutContext& shaderLayout) {
    if (entry.key != key || !entry.hot || !entry.shaderLayout) {
      return false;
    }
    const auto& prevHot = *entry.hot;
    const auto& prevLayout = *entry.shaderLayout;
    const auto& prevKey = prevHot.key;
    const auto& currentKey = hot.key;
    return prevKey.fvf == currentKey.fvf &&
           prevKey.vertexElementCount == currentKey.vertexElementCount &&
           prevKey.vertexShaderKind == currentKey.vertexShaderKind &&
           prevKey.pixelShaderKind == currentKey.pixelShaderKind &&
           prevKey.vertexShaderHash == currentKey.vertexShaderHash &&
           prevKey.pixelShaderHash == currentKey.pixelShaderHash &&
           prevKey.renderStateHash == currentKey.renderStateHash &&
           prevKey.textureMask == currentKey.textureMask &&
           prevKey.samplerStateMask == currentKey.samplerStateMask &&
           prevKey.renderTargetMask == currentKey.renderTargetMask &&
           prevKey.clipPlaneMask == currentKey.clipPlaneMask &&
           prevKey.clipPlanesHash == currentKey.clipPlanesHash &&
           prevKey.textureLods == currentKey.textureLods &&
           prevKey.textureStageStateHashes ==
               currentKey.textureStageStateHashes &&
           prevKey.samplerStateHashes == currentKey.samplerStateHashes &&
           prevKey.colorAttachments == currentKey.colorAttachments &&
           prevKey.depthStencil == currentKey.depthStencil &&
           prevLayout.vertexShader.kind == shaderLayout.vertexShader.kind &&
           prevLayout.vertexShader.hash == shaderLayout.vertexShader.hash &&
           prevLayout.vertexShader.bytecode.hash ==
               shaderLayout.vertexShader.bytecode.hash &&
           prevLayout.pixelShader.kind == shaderLayout.pixelShader.kind &&
           prevLayout.pixelShader.hash == shaderLayout.pixelShader.hash &&
           prevLayout.pixelShader.bytecode.hash ==
               shaderLayout.pixelShader.bytecode.hash &&
           prevLayout.vertexConstantUsage ==
               shaderLayout.vertexConstantUsage &&
           prevLayout.pixelConstantUsage == shaderLayout.pixelConstantUsage &&
           prevLayout.clipPlaneMask == shaderLayout.clipPlaneMask &&
           vertexDeclPsoShapeEqual(prevLayout.vertexDecl,
                                   shaderLayout.vertexDecl);
  };
  auto makeDrawSemanticMemoKey =
      [mixDrawSemanticHash, mixDrawSemanticHandle,
       mixDrawSemanticAttachment](const core::FlatDrawStateView& drawState,
                                  bool argbufHybridMode,
                                  bool argbufResourceArray,
                                  bool argbufDirectCbufMode) {
    const auto& hot = *drawState.hot;
    const auto& key = hot.key;
    const auto& shaderLayout = drawState.shaderContext();
    std::uint64_t hash = 1469598103934665603ull;
    hash = mixDrawSemanticHash(hash, key.fvf);
    hash = mixDrawSemanticHash(hash, key.vertexElementCount);
    hash = mixDrawSemanticHash(hash, key.vertexDeclHash);
    hash = mixDrawSemanticHash(
        hash, ffp::hashVertexDeclaration(shaderLayout.vertexDecl));
    hash = mixDrawSemanticHash(
        hash, static_cast<std::uint64_t>(key.vertexShaderKind));
    hash = mixDrawSemanticHash(
        hash, static_cast<std::uint64_t>(key.pixelShaderKind));
    hash = mixDrawSemanticHash(hash, key.vertexShaderHash);
    hash = mixDrawSemanticHash(hash, key.pixelShaderHash);
    hash = mixDrawSemanticHash(hash, shaderLayout.vertexShader.bytecode.hash);
    hash = mixDrawSemanticHash(hash, shaderLayout.pixelShader.bytecode.hash);
    hash = mixDrawSemanticHash(hash, key.renderStateHash);
    hash = mixDrawSemanticHash(hash, key.textureMask);
    hash = mixDrawSemanticHash(hash, key.samplerStateMask);
    hash = mixDrawSemanticHash(hash, key.renderTargetMask);
    hash = mixDrawSemanticHash(hash, key.clipPlaneMask);
    hash = mixDrawSemanticHash(hash, key.clipPlanesHash);
    for (const auto texture : key.textures) {
      hash = mixDrawSemanticHandle(hash, texture);
    }
    for (const auto lod : key.textureLods) {
      hash = mixDrawSemanticHash(hash, lod);
    }
    for (const auto stageHash : key.textureStageStateHashes) {
      hash = mixDrawSemanticHash(hash, stageHash);
    }
    for (const auto samplerHash : key.samplerStateHashes) {
      hash = mixDrawSemanticHash(hash, samplerHash);
    }
    for (const auto attachment : key.colorAttachments) {
      hash = mixDrawSemanticAttachment(hash, attachment);
    }
    hash = mixDrawSemanticAttachment(hash, key.depthStencil);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.floatCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.intCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.boolCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.indexedFloat);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.indexedInt);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.indexedBool);
    hash = mixDrawSemanticHash(hash, shaderLayout.vertexConstantUsage.unknown);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.floatCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.intCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.boolCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.indexedFloat);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.indexedInt);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.indexedBool);
    hash = mixDrawSemanticHash(hash, shaderLayout.pixelConstantUsage.unknown);
    hash = mixDrawSemanticHash(hash, shaderLayout.clipPlaneMask);
    return DrawSemanticMemoKey{
        .fingerprint = hash,
        .argbufHybridMode = argbufHybridMode,
        .argbufResourceArray = argbufResourceArray,
        .argbufDirectCbufMode = argbufDirectCbufMode,
    };
  };
  auto makeDrawResourceShapeMemoKey =
      [mixDrawSemanticHash,
       mixDrawSemanticAttachment](const core::FlatDrawStateView& drawState,
                                  bool argbufHybridMode,
                                  bool argbufResourceArray,
                                  bool argbufDirectCbufMode) {
    const auto& hot = *drawState.hot;
    const auto& key = hot.key;
    const auto& shaderLayout = drawState.shaderContext();
    std::uint64_t hash = 1469598103934665603ull;
    hash = mixDrawSemanticHash(hash, key.fvf);
    hash = mixDrawSemanticHash(hash, key.vertexElementCount);
    hash = mixDrawSemanticHash(hash, key.vertexDeclHash);
    hash = mixDrawSemanticHash(
        hash, ffp::hashVertexDeclaration(shaderLayout.vertexDecl));
    hash = mixDrawSemanticHash(
        hash, static_cast<std::uint64_t>(key.vertexShaderKind));
    hash = mixDrawSemanticHash(
        hash, static_cast<std::uint64_t>(key.pixelShaderKind));
    hash = mixDrawSemanticHash(hash, key.vertexShaderHash);
    hash = mixDrawSemanticHash(hash, key.pixelShaderHash);
    hash = mixDrawSemanticHash(hash, shaderLayout.vertexShader.bytecode.hash);
    hash = mixDrawSemanticHash(hash, shaderLayout.pixelShader.bytecode.hash);
    hash = mixDrawSemanticHash(hash, key.renderStateHash);
    hash = mixDrawSemanticHash(hash, key.textureMask);
    hash = mixDrawSemanticHash(hash, key.samplerStateMask);
    hash = mixDrawSemanticHash(hash, key.renderTargetMask);
    hash = mixDrawSemanticHash(hash, key.clipPlaneMask);
    hash = mixDrawSemanticHash(hash, key.clipPlanesHash);
    for (const auto lod : key.textureLods) {
      hash = mixDrawSemanticHash(hash, lod);
    }
    for (const auto stageHash : key.textureStageStateHashes) {
      hash = mixDrawSemanticHash(hash, stageHash);
    }
    for (const auto samplerHash : key.samplerStateHashes) {
      hash = mixDrawSemanticHash(hash, samplerHash);
    }
    for (const auto attachment : key.colorAttachments) {
      hash = mixDrawSemanticAttachment(hash, attachment);
    }
    hash = mixDrawSemanticAttachment(hash, key.depthStencil);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.floatCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.intCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.boolCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.indexedFloat);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.indexedInt);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.vertexConstantUsage.indexedBool);
    hash = mixDrawSemanticHash(hash, shaderLayout.vertexConstantUsage.unknown);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.floatCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.intCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.boolCount);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.indexedFloat);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.indexedInt);
    hash = mixDrawSemanticHash(hash,
                               shaderLayout.pixelConstantUsage.indexedBool);
    hash = mixDrawSemanticHash(hash, shaderLayout.pixelConstantUsage.unknown);
    hash = mixDrawSemanticHash(hash, shaderLayout.clipPlaneMask);
    return DrawSemanticMemoKey{
        .fingerprint = hash,
        .argbufHybridMode = argbufHybridMode,
        .argbufResourceArray = argbufResourceArray,
        .argbufDirectCbufMode = argbufDirectCbufMode,
    };
  };
  auto hashDrawSemanticMemoKey = [](const DrawSemanticMemoKey& key) {
    auto hash = key.fingerprint;
    hash ^= key.argbufHybridMode ? 0x6a09e667f3bcc909ull : 0u;
    hash ^= key.argbufResourceArray ? 0xbb67ae8584caa73bull : 0u;
    hash ^= key.argbufDirectCbufMode ? 0x3c6ef372fe94f82bull : 0u;
    return static_cast<std::size_t>(hash);
  };
  auto probeDrawSemanticMemo =
      [drawPsoMemoEpoch, hashDrawSemanticMemoKey, drawSemanticMemoEquivalent](
          const DrawSemanticMemoKey& key,
          const core::FlatDrawStateRecord& hot,
          const core::DrawShaderLayoutContext& shaderLayout)
      -> DrawSemanticMemoLookup {
    std::size_t index =
        hashDrawSemanticMemoKey(key) & (kDrawSemanticMemoTableCapacity - 1);
    for (std::size_t probe = 0; probe < kDrawSemanticMemoTableCapacity;
         ++probe) {
      const auto& entry = drawSemanticMemo[index];
      if (entry.epoch != drawPsoMemoEpoch) {
        return DrawSemanticMemoLookup{.index = index};
      }
      if (drawSemanticMemoEquivalent(entry, key, hot, shaderLayout)) {
        return DrawSemanticMemoLookup{
            .handle = entry.handle,
            .index = index,
            .hit = true,
        };
      }
      index = (index + 1) & (kDrawSemanticMemoTableCapacity - 1);
    }
    return DrawSemanticMemoLookup{.overflow = true};
  };
  auto storeDrawSemanticMemo =
      [drawPsoMemoEpoch](
          const DrawSemanticMemoLookup& memo,
          const DrawSemanticMemoKey& key,
          const core::FlatDrawStateRecord& hot,
          const core::DrawShaderLayoutContext& shaderLayout,
          core::PsoHandle handle) {
    if (memo.hit || memo.overflow || !handle.valid()) {
      return;
    }
    auto& entry = drawSemanticMemo[memo.index];
    entry.key = key;
    entry.hot = &hot;
    entry.shaderLayout = &shaderLayout;
    entry.handle = handle;
    entry.epoch = drawPsoMemoEpoch;
  };
  auto probeDrawResourceShapeMemo =
      [drawResourceShapeMemo, drawResourceShapeMemoEpoch,
       hashDrawSemanticMemoKey,
       drawResourceShapeMemoEquivalent](
          const DrawSemanticMemoKey& key,
          const core::FlatDrawStateRecord& hot,
          const core::DrawShaderLayoutContext& shaderLayout)
      -> DrawResourceShapeMemoLookup {
    if (!drawResourceShapeMemo) {
      return DrawResourceShapeMemoLookup{};
    }
    std::size_t index =
        hashDrawSemanticMemoKey(key) &
        (kDrawResourceShapeMemoTableCapacity - 1);
    for (std::size_t probe = 0; probe < kDrawResourceShapeMemoTableCapacity;
         ++probe) {
      const auto& entry = (*drawResourceShapeMemo)[index];
      if (entry.epoch != drawResourceShapeMemoEpoch) {
        return DrawResourceShapeMemoLookup{.index = index};
      }
      if (drawResourceShapeMemoEquivalent(entry, key, hot, shaderLayout)) {
        return DrawResourceShapeMemoLookup{
            .entry = &entry,
            .index = index,
            .hit = true,
        };
      }
      index = (index + 1) & (kDrawResourceShapeMemoTableCapacity - 1);
    }
    return DrawResourceShapeMemoLookup{.overflow = true};
  };
  auto storeDrawResourceShapeMemo =
      [drawResourceShapeMemo, drawResourceShapeMemoEpoch](
          const DrawResourceShapeMemoLookup& memo,
          const DrawSemanticMemoKey& key,
          const core::FlatDrawStateRecord& hot,
          const core::DrawShaderLayoutContext& shaderLayout,
          const pipeline::ShaderVariantKey& probeKey,
          core::PsoHandle handle) {
    if (!drawResourceShapeMemo || memo.hit || memo.overflow || !handle.valid()) {
      return;
    }
    auto& entry = (*drawResourceShapeMemo)[memo.index];
    entry.key = key;
    entry.hot = &hot;
    entry.shaderLayout = &shaderLayout;
    entry.probeKey = probeKey;
    entry.handle = handle;
    entry.epoch = drawResourceShapeMemoEpoch;
    perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoStores();
  };
  auto probeDrawPsoKeyMemo =
      [drawPsoMemoEpoch](const pipeline::ShaderVariantKey& probeKey)
      -> DrawProbeKeyMemoLookup {
    std::size_t index =
        pipeline::ShaderVariantKeyHash{}(probeKey) &
        (kDrawProbeKeyMemoTableCapacity - 1);
    for (std::size_t probe = 0; probe < kDrawProbeKeyMemoTableCapacity;
         ++probe) {
      const auto& entry = drawProbeKeyMemo[index];
      if (entry.epoch != drawPsoMemoEpoch) {
        return DrawProbeKeyMemoLookup{.index = index};
      }
      if (entry.probeKey == probeKey) {
        return DrawProbeKeyMemoLookup{
            .handle = entry.handle,
            .entry = &entry,
            .index = index,
            .hit = true,
        };
      }
      index = (index + 1) & (kDrawProbeKeyMemoTableCapacity - 1);
    }
    return DrawProbeKeyMemoLookup{.overflow = true};
  };
  auto storeDrawPsoKeyMemo = [drawPsoMemoEpoch](
                                 const DrawProbeKeyMemoLookup& memo,
                                 const pipeline::ShaderVariantKey& probeKey,
                                 const DrawSemanticMemoKey& semanticKey,
                                 const core::FlatDrawStateRecord& hot,
                                 const core::DrawShaderLayoutContext& shaderLayout,
                                 core::PsoHandle handle) {
    if (memo.hit || memo.overflow || !handle.valid()) {
      return;
    }
    auto& entry = drawProbeKeyMemo[memo.index];
    entry.probeKey = probeKey;
    entry.semanticKey = semanticKey;
    entry.hot = &hot;
    entry.shaderLayout = &shaderLayout;
    entry.handle = handle;
    entry.epoch = drawPsoMemoEpoch;
  };
  auto recordDrawSemanticMissProbeKeyCollapse =
      [drawSemanticMissSplitEnabled, vertexDeclPsoShapeEqual](
          const DrawProbeKeyMemoEntry& entry,
          const DrawSemanticMemoKey& semanticKey,
          const core::FlatDrawStateRecord& hot,
          const core::DrawShaderLayoutContext& shaderLayout) {
    if (!drawSemanticMissSplitEnabled) {
      return;
    }
    perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyHits();
    if (!entry.hot || !entry.shaderLayout) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffUnknown();
      return;
    }

    std::uint32_t diffFieldCount = 0;
    bool textureHandleDiff = false;
    const auto& prevHot = *entry.hot;
    const auto& prevLayout = *entry.shaderLayout;
    const auto& prevKey = prevHot.key;
    const auto& currentKey = hot.key;

    if (entry.semanticKey.argbufHybridMode != semanticKey.argbufHybridMode ||
        entry.semanticKey.argbufResourceArray !=
            semanticKey.argbufResourceArray ||
        entry.semanticKey.argbufDirectCbufMode !=
            semanticKey.argbufDirectCbufMode) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffArgbufSelector();
      ++diffFieldCount;
    }
    if (prevKey.fvf != currentKey.fvf ||
        prevKey.vertexElementCount != currentKey.vertexElementCount ||
        prevKey.vertexDeclHash != currentKey.vertexDeclHash ||
        !vertexDeclPsoShapeEqual(prevLayout.vertexDecl,
                                 shaderLayout.vertexDecl)) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffVertexDecl();
      ++diffFieldCount;
    }
    if (prevKey.vertexShaderKind != currentKey.vertexShaderKind ||
        prevKey.pixelShaderKind != currentKey.pixelShaderKind ||
        prevKey.vertexShaderHash != currentKey.vertexShaderHash ||
        prevKey.pixelShaderHash != currentKey.pixelShaderHash ||
        prevLayout.vertexShader.kind != shaderLayout.vertexShader.kind ||
        prevLayout.vertexShader.hash != shaderLayout.vertexShader.hash ||
        prevLayout.vertexShader.bytecode.hash !=
            shaderLayout.vertexShader.bytecode.hash ||
        prevLayout.pixelShader.kind != shaderLayout.pixelShader.kind ||
        prevLayout.pixelShader.hash != shaderLayout.pixelShader.hash ||
        prevLayout.pixelShader.bytecode.hash !=
            shaderLayout.pixelShader.bytecode.hash) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffShader();
      ++diffFieldCount;
    }
    if (prevKey.renderStateHash != currentKey.renderStateHash) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffRenderState();
      ++diffFieldCount;
    }
    if (prevKey.textureMask != currentKey.textureMask ||
        prevKey.textures != currentKey.textures) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureHandles();
      textureHandleDiff = true;
      ++diffFieldCount;
    }
    if (prevKey.textureLods != currentKey.textureLods) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureLod();
      ++diffFieldCount;
    }
    if (prevKey.textureStageStateHashes !=
        currentKey.textureStageStateHashes) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureStage();
      ++diffFieldCount;
    }
    if (prevKey.samplerStateMask != currentKey.samplerStateMask ||
        prevKey.samplerStateHashes != currentKey.samplerStateHashes) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffSampler();
      ++diffFieldCount;
    }
    if (prevKey.renderTargetMask != currentKey.renderTargetMask ||
        prevKey.colorAttachments != currentKey.colorAttachments ||
        prevKey.depthStencil != currentKey.depthStencil) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffAttachment();
      ++diffFieldCount;
    }
    if (prevKey.clipPlaneMask != currentKey.clipPlaneMask ||
        prevKey.clipPlanesHash != currentKey.clipPlanesHash ||
        prevLayout.clipPlaneMask != shaderLayout.clipPlaneMask) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffClipPlane();
      ++diffFieldCount;
    }
    if (prevLayout.vertexConstantUsage != shaderLayout.vertexConstantUsage ||
        prevLayout.pixelConstantUsage != shaderLayout.pixelConstantUsage) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffConstantUsage();
      ++diffFieldCount;
    }
    if (diffFieldCount == 0) {
      if (entry.semanticKey == semanticKey) {
        perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeySameSemantic();
      } else {
        perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffHashOnly();
      }
      return;
    }
    if (diffFieldCount == 1) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffSingleField();
      if (textureHandleDiff) {
        perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureHandlesOnly();
      }
      return;
    }
    perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffMultiField();
    if (textureHandleDiff) {
      perf::countEncodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureHandlesWithOthers();
    }
  };
  auto recordDrawResourceShapeProbeMismatch =
      [](const pipeline::ShaderVariantKey& previous,
         const pipeline::ShaderVariantKey& current) {
    bool classified = false;
    if (previous.textureMask != current.textureMask) {
      perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoMismatchTextureMask();
      classified = true;
    }
    if (previous.textureTypes != current.textureTypes) {
      perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoMismatchTextureTypes();
      classified = true;
    }
    if (previous.x8AlphaOneTextureMask != current.x8AlphaOneTextureMask) {
      perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoMismatchX8Alpha();
      classified = true;
    }
    if (previous.sampleCount != current.sampleCount ||
        previous.colorFormats != current.colorFormats ||
        previous.blend != current.blend ||
        previous.depthFormat != current.depthFormat ||
        previous.stencilFormat != current.stencilFormat) {
      perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoMismatchAttachment();
      classified = true;
    }
    if (previous.samplerLodBias != current.samplerLodBias) {
      perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoMismatchSamplerLodBias();
      classified = true;
    }
    if (previous.vsOutLayoutKey != current.vsOutLayoutKey) {
      perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoMismatchVsOut();
      classified = true;
    }
    if (!classified) {
      perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoMismatchOther();
    }
  };
  auto recordDrawPsoHandleReuseOpportunity = [drawPsoMemoEpoch,
                                               &previousDrawPsoHandle,
                                               &hasPreviousDrawPsoHandle](
                                                  core::PsoHandle handle) {
    if (!handle.valid()) {
      return;
    }
    if (hasPreviousDrawPsoHandle) {
      perf::countEncodeSlotPsoPrefetchDrawHandleAdjacentCandidates();
      if (previousDrawPsoHandle == handle) {
        perf::countEncodeSlotPsoPrefetchDrawHandleAdjacentHits();
      }
    }

    const auto key =
        (static_cast<std::uint32_t>(handle.slot) << 16) |
        static_cast<std::uint32_t>(handle.generation);
    std::size_t index =
        (key * 2654435761u) & (kDrawHandleReuseTableCapacity - 1);
    for (std::size_t probe = 0; probe < kDrawHandleReuseTableCapacity;
         ++probe) {
      auto& seen = seenDrawPsoHandles[index];
      if (seen.epoch != drawPsoMemoEpoch) {
        seen.handle = handle;
        seen.epoch = drawPsoMemoEpoch;
        perf::countEncodeSlotPsoPrefetchDrawHandleSlotUnique();
        previousDrawPsoHandle = handle;
        hasPreviousDrawPsoHandle = true;
        return;
      }
      if (seen.handle == handle) {
        perf::countEncodeSlotPsoPrefetchDrawHandleSlotRepeatHits();
        previousDrawPsoHandle = handle;
        hasPreviousDrawPsoHandle = true;
        return;
      }
      index = (index + 1) & (kDrawHandleReuseTableCapacity - 1);
    }

    perf::countEncodeSlotPsoPrefetchDrawHandleSlotOverflow();
    previousDrawPsoHandle = handle;
    hasPreviousDrawPsoHandle = true;
  };
  for (std::size_t i = beginCommand; i < commandCount; ++i) {
    tracePsoPrefetchStage("command.begin", slot, i);
    const auto command = slot.commandAt(i);
    if (command.kind != core::MetalCommandKind::DrawRun ||
        !command.drawPsoSubview ||
        !command.drawPsoSubview->hasShaderContext ||
        !command.drawState.hot ||
        !command.drawState.hasShaderContext()) {
      tracePsoPrefetchStage("command.skip", slot, i);
      continue;
    }
    perf::countEncodeSlotPsoPrefetchCandidates();
    tracePsoPrefetchStage("draw.candidate", slot, i);

    // DrawPsoSubview is the PE/draw-run-side summary that proves this run has
    // PSO-bearing state. Final key completion still happens below because RT/DS
    // formats and tile/argbuf selectors are Metal-device/pool dependent.
    core::FlatDrawStateView drawState{};
    {
      PerfScope stageScope(perf::countEncodeSlotPsoPrefetchStateCopyCpuTime);
      drawState = command.drawState;
      if (!command.drawRunRecord) {
        continue;
      }
    }
    pipeline::DepthStencilLookup depthLookup{};
    {
      PerfScope stageScope(perf::countEncodeSlotPsoPrefetchDepthLookupCpuTime);
      depthLookup = pipelineCache_.depthStencilStateHandleFor(
          device_, state::makeDepthStencilKey(drawState));
    }
    slot.setDrawRunDepthStencilHandle(i, depthLookup.handle);
    pipeline::TileFfpSelection tileSelection{};
    {
      PerfScope stageScope(perf::countEncodeSlotPsoPrefetchTileSelectCpuTime);
      tileSelection =
          slot.occlusionScope
              ? pipeline::TileFfpSelection{
                    pipeline::TileFfpDecision::Portable,
                    pipeline::TileFfpFallbackReason::UnsupportedState}
              : pipeline::selectTileFfpForPass(drawState,
                                               pool_.supportsApple3());
    }
    const bool tileFfpMode =
        tileSelection.decision == pipeline::TileFfpDecision::Tile;
    if (tileFfpMode) {
      perf::countEncodeSlotPsoPrefetchTileCandidates();
      pipeline::DrawPipelineLookup baseLookup{};
      {
        PerfScope stageScope(
            perf::countEncodeSlotPsoPrefetchTileBaseLookupCpuTime);
        tracePsoPrefetchStage("tile.before-base-lookup", slot, i);
        baseLookup =
            pipelineCache_.getOrBuildTileFfpBaseColorPipelineHandleForState(
                device_, limits_, pool_, drawState, &shaderArchive_.reference(),
                &shaderArchive_.path());
        tracePsoPrefetchStage("tile.after-base-lookup", slot, i);
      }
      pipeline::DrawPipelineLookup tileLookup{};
      {
        PerfScope stageScope(
            perf::countEncodeSlotPsoPrefetchTileDrawLookupCpuTime);
        tracePsoPrefetchStage("tile.before-draw-lookup", slot, i);
        tileLookup = pipelineCache_.getOrBuildDrawPipelineHandleForState(
            device_, limits_, pool_, drawState, &shaderArchive_.reference(),
            &shaderArchive_.path(), /*tileFfpMode=*/true,
            /*argbufHybridMode=*/false, /*argbufResourceArray=*/false);
        tracePsoPrefetchStage("tile.after-draw-lookup", slot, i);
      }
      slot.setDrawRunPsoHandles(i, baseLookup.handle, tileLookup.handle);
      continue;
    }

    bool argbufHybridMode = false;
    {
      PerfScope stageScope(perf::countEncodeSlotPsoPrefetchArgbufSelectCpuTime);
      argbufHybridMode =
          pipeline::selectArgbufHybridForPass(drawState, pool_.argbufHybridEnabled()) ==
          pipeline::ArgbufHybridDecision::Stage2;
    }
    if (argbufHybridMode) {
      perf::countEncodeSlotPsoPrefetchArgbufStage2Candidates();
    }
    const bool argbufResourceArray =
        argbufHybridMode && resourceArrayLaneActive_ &&
        resourceArrayEncoderResource_.initialized();
    if (argbufResourceArray) {
      perf::countEncodeSlotPsoPrefetchArgbufResourceArrayCandidates();
    }
    const bool argbufDirectCbufMode =
        argbufHybridMode && !argbufResourceArray &&
        pipeline::argbufDirectCbufEnabled();
    DrawSemanticMemoKey semanticMemoKey{};
    {
      PerfScope stageScope(
          drawSemanticSplitEnabled
              ? perf::countEncodeSlotPsoPrefetchDrawSemanticKeyCpuTime
              : nullptr);
      semanticMemoKey =
          makeDrawSemanticMemoKey(drawState, argbufHybridMode,
                                  argbufResourceArray,
                                  argbufDirectCbufMode);
    }
    DrawSemanticMemoLookup semanticMemo{};
    if (drawSemanticMemoEnabled) {
      {
        PerfScope stageScope(
            drawSemanticSplitEnabled
                ? perf::countEncodeSlotPsoPrefetchDrawSemanticProbeCpuTime
                : nullptr);
        semanticMemo = probeDrawSemanticMemo(
            semanticMemoKey, *drawState.hot, drawState.shaderContext());
      }
      if (semanticMemo.hit) {
        perf::countEncodeSlotPsoPrefetchDrawSemanticMemoHits();
        recordDrawPsoHandleReuseOpportunity(semanticMemo.handle);
        slot.setDrawRunPsoHandles(i, semanticMemo.handle);
        continue;
      }
      if (semanticMemo.overflow) {
        perf::countEncodeSlotPsoPrefetchDrawSemanticMemoOverflow();
      } else {
        perf::countEncodeSlotPsoPrefetchDrawSemanticMemoMisses();
      }
    }
    DrawSemanticMemoKey resourceShapeMemoKey{};
    DrawResourceShapeMemoLookup resourceShapeMemo{};
    const bool resourceShapeOpportunityForDraw =
        drawResourceShapeMemoEnabled && drawSemanticMemoEnabled &&
        !semanticMemo.hit && !semanticMemo.overflow;
    if (resourceShapeOpportunityForDraw) {
      perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoCandidates();
      resourceShapeMemoKey =
          makeDrawResourceShapeMemoKey(drawState, argbufHybridMode,
                                       argbufResourceArray,
                                       argbufDirectCbufMode);
      resourceShapeMemo = probeDrawResourceShapeMemo(
          resourceShapeMemoKey, *drawState.hot, drawState.shaderContext());
      if (resourceShapeMemo.hit) {
        perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoHits();
      } else if (resourceShapeMemo.overflow) {
        perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoOverflow();
      } else {
        perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoMisses();
      }
      if (drawResourceShapeBehaviorEnabled &&
          !drawResourceShapeOpportunityEnabled && resourceShapeMemo.hit &&
          resourceShapeMemo.entry && resourceShapeMemo.entry->handle.valid()) {
        recordDrawPsoHandleReuseOpportunity(resourceShapeMemo.entry->handle);
        if (drawSemanticMemoEnabled) {
          PerfScope stageScope(
              drawSemanticSplitEnabled
                  ? perf::countEncodeSlotPsoPrefetchDrawSemanticStoreCpuTime
                  : nullptr);
          storeDrawSemanticMemo(semanticMemo, semanticMemoKey, *drawState.hot,
                                drawState.shaderContext(),
                                resourceShapeMemo.entry->handle);
        }
        slot.setDrawRunPsoHandles(i, resourceShapeMemo.entry->handle);
        continue;
      }
    }
    auto resolved = [&] {
      PerfScope stageScope(
          perf::countEncodeSlotPsoPrefetchDrawKeyResolveCpuTime);
      return pipelineCache_.resolveDrawPipelineState(
          limits_, pool_, drawState, /*tileFfpMode=*/false, argbufHybridMode,
          argbufResourceArray, argbufDirectCbufMode);
    }();
    const auto probeKey = pipeline::makeShaderVariantProbeKey(resolved.key);
    if (resourceShapeOpportunityForDraw && resourceShapeMemo.hit &&
        resourceShapeMemo.entry) {
      if (resourceShapeMemo.entry->probeKey == probeKey) {
        perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoValidatedHits();
      } else {
        perf::countEncodeSlotPsoPrefetchDrawResourceShapeMemoValidatedMisses();
        recordDrawResourceShapeProbeMismatch(resourceShapeMemo.entry->probeKey,
                                             probeKey);
      }
    }
    pipeline::DrawPipelineLookup lookup{};
    if (drawProbeKeyMemoEnabled) {
      const auto memo = probeDrawPsoKeyMemo(probeKey);
      if (memo.hit) {
        perf::countEncodeSlotPsoPrefetchDrawProbeKeyMemoHits();
        if (drawSemanticMemoEnabled && !semanticMemo.hit &&
            !semanticMemo.overflow && memo.entry) {
          recordDrawSemanticMissProbeKeyCollapse(
              *memo.entry, semanticMemoKey, *drawState.hot,
              drawState.shaderContext());
        }
        lookup.handle = memo.handle;
      } else {
        if (memo.overflow) {
          perf::countEncodeSlotPsoPrefetchDrawProbeKeyMemoOverflow();
        } else {
          perf::countEncodeSlotPsoPrefetchDrawProbeKeyMemoMisses();
        }
        {
          PerfScope stageScope(
              perf::countEncodeSlotPsoPrefetchDrawLookupCpuTime);
          tracePsoPrefetchStage("draw.before-lookup", slot, i);
          lookup = pipelineCache_.getOrBuildDrawPipelineHandle(
              device_, resolved.key, std::move(resolved.shaderSource),
              &shaderArchive_.reference(), &shaderArchive_.path());
          tracePsoPrefetchStage("draw.after-lookup", slot, i);
        }
        storeDrawPsoKeyMemo(memo, probeKey, semanticMemoKey, *drawState.hot,
                            drawState.shaderContext(), lookup.handle);
      }
    } else {
      {
        PerfScope stageScope(perf::countEncodeSlotPsoPrefetchDrawLookupCpuTime);
        tracePsoPrefetchStage("draw.before-lookup", slot, i);
        lookup = pipelineCache_.getOrBuildDrawPipelineHandle(
            device_, resolved.key, std::move(resolved.shaderSource),
            &shaderArchive_.reference(), &shaderArchive_.path());
        tracePsoPrefetchStage("draw.after-lookup", slot, i);
      }
    }
    if (drawSemanticMemoEnabled) {
      PerfScope stageScope(
          drawSemanticSplitEnabled
              ? perf::countEncodeSlotPsoPrefetchDrawSemanticStoreCpuTime
              : nullptr);
      storeDrawSemanticMemo(semanticMemo, semanticMemoKey, *drawState.hot,
                            drawState.shaderContext(), lookup.handle);
    }
    if (resourceShapeOpportunityForDraw) {
      storeDrawResourceShapeMemo(resourceShapeMemo, resourceShapeMemoKey,
                                 *drawState.hot, drawState.shaderContext(),
                                 probeKey, lookup.handle);
    }
    recordDrawPsoHandleReuseOpportunity(lookup.handle);
    slot.setDrawRunPsoHandles(i, lookup.handle);
    tracePsoPrefetchStage("draw.done", slot, i);
  }
  slot.sealPrefetchedPipelines();
  tracePsoPrefetchStage("end-sealed", slot);
}

uniform::DirtyState CommandQueue::consumePendingDirty() {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::DirtyState snapshot = pendingDirty_;
  pendingDirty_ = uniform::DirtyState{};
  return snapshot;
}

void CommandQueue::applyDirtyConstantSetVsF(std::uint32_t startReg, std::uint32_t count) {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyConstantSetVsF(pendingDirty_, startReg, count);
}

void CommandQueue::applyDirtyConstantSetVsI(std::uint32_t startReg, std::uint32_t count) {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyConstantSetVsI(pendingDirty_, startReg, count);
}

void CommandQueue::applyDirtyConstantSetVsB(std::uint32_t startReg, std::uint32_t count) {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyConstantSetVsB(pendingDirty_, startReg, count);
}

void CommandQueue::applyDirtyConstantSetPsF(std::uint32_t startReg, std::uint32_t count) {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyConstantSetPsF(pendingDirty_, startReg, count);
}

void CommandQueue::applyDirtyConstantSetPsI(std::uint32_t startReg, std::uint32_t count) {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyConstantSetPsI(pendingDirty_, startReg, count);
}

void CommandQueue::applyDirtyConstantSetPsB(std::uint32_t startReg, std::uint32_t count) {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyConstantSetPsB(pendingDirty_, startReg, count);
}

void CommandQueue::applyDirtyTransformChange() {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyTransformChange(pendingDirty_);
}

void CommandQueue::applyDirtyClipPlaneChange() {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyClipPlaneChange(pendingDirty_);
}

void CommandQueue::applyDirtyViewportChange() {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyViewportChange(pendingDirty_);
}

void CommandQueue::applyDirtyRenderStateFog() {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyRenderStateFog(pendingDirty_);
}

void CommandQueue::applyDirtyRenderStateAlpha() {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyRenderStateAlpha(pendingDirty_);
}

void CommandQueue::applyDirtyRenderStateTexFactor() {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyRenderStateTexFactor(pendingDirty_);
}

void CommandQueue::applyDirtyTextureStageConstant() {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::applyTextureStageConstant(pendingDirty_);
}

// R-BACK-15.4 / 15.5 / 15.6: touched color attachment set. Single-thread
// access (encoder thread); no mutex. Null/zero handles are no-ops on
// every entry-point so callers don't have to guard.
bool CommandQueue::isColorHandleTouched(core::Handle handle) const {
  if (!handle) return false;
  return touchedColorHandles_.find(handle.value) != touchedColorHandles_.end();
}

void CommandQueue::markColorHandleTouched(core::Handle handle) {
  if (!handle) return;
  touchedColorHandles_.insert(handle.value);
}

void CommandQueue::invalidateColorHandle(core::Handle handle) {
  if (!handle) return;
  touchedColorHandles_.erase(handle.value);
}

void CommandQueue::clearAllTouchedColorHandles() {
  touchedColorHandles_.clear();
}

bool CommandQueue::completeRenderTapeBackbufferSeed(
    core::Handle handle) noexcept {
  try {
    std::lock_guard lock(mutex_);
    // Borrowed Direct/Arena appends may mutate payloads without this mutex.
    // Establish the cold boundary before touching any writer or encoder state.
    if (!renderTapeBackbufferSeedBuildQuiescent(
            arenaAdmissionActive_.load(std::memory_order_relaxed),
            activeArenaBuild_.load(std::memory_order_relaxed) != nullptr,
            activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) != nullptr,
            arenaBuildContext_.has_value(),
            directChunkSlotBuildContext_.has_value())) return false;
    bool writingEmpty = !writingSlot_.has_value();
    if (writingSlot_ && *writingSlot_ < slots_.size()) {
      const auto* payload = slots_[*writingSlot_].payload;
      writingEmpty = payload && payload->commandsEmpty();
    }
    const auto next = nextSeqId_.load(std::memory_order_relaxed);
    // A submitted initializer may be empty yet failed. Poll its actual
    // completion receipts before composing terminal, since failure discovery
    // stops the queue through the ordinary initializer protocol.
    const auto uploads = initializer_ ? initializer_->queryProgressUnlocked()
        : resources::Initializer::QueryProgress{};
    RenderTapeBackbufferSeedCompletionState state{
        .seedTarget = handle,
        .currentBackbuffer = handle,
        .publishedSequence = lastCommittedSeqId_,
        .completedSequence = completedSeqIdLocked(),
        .initializerPublished = uploads.published,
        .initializerCompleted = uploads.completed,
        .inflightCount = inflightCount_,
        .exactAttachmentPreservation = renderTapeExactAttachmentPreservation(),
        .validSeedSurface = bool(handle),
        .producerQuiescent = writingEmpty && next != 0u &&
            lastCommittedSeqId_ == next - 1u,
        .initializerQuiescent = !initializer_ ||
            !initializer_->hasPendingUploadsUnlocked(),
        .initializerTrackingAvailable = query::asynchronousFencesEnabled(),
        .initializerFailed = uploads.failed,
        .terminal = stop_ ||
            arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
            queryPendingTerminal_.load(std::memory_order_relaxed) ||
            queueLifecycle_.queryCompletionFailed(),
    };
    // Do not read encoder-owned state at all until the same shared predicate
    // establishes quiescence. The provisional identity is not an admission.
    if (!renderTapeBackbufferSeedCompletionAllowed(state)) return false;
    state.currentBackbuffer = currentBackBuffer_;
    state.validSeedSurface = pool_.findSurface(handle.value) != nullptr;
    if (!renderTapeBackbufferSeedCompletionAllowed(state)) return false;
    // inflightCount==0 and real completion make this the sole owner until
    // the next publication. No producer writes the encoder-owned touch set.
    backBufferDiscardAfterPresent_ = false;
    return true;
  } catch (...) {
    return false;
  }
}

bool CommandQueue::restoreRenderTapeNormalAttachmentHistory(
    TapeAttachmentRestorePlan plan) noexcept {
  if (!plan.valid()) return false;
  try {
    std::lock_guard lock(mutex_);
    // Match capture's queue -> policy lock order, but retain both through
    // commit so a concurrent cold policy setter cannot invalidate admission.
    std::lock_guard policyLock(renderTapeActionProfileMutex_);
    const auto profile = renderTapeActionProfileHistory_.snapshot();
    const auto boundary = plan.boundary();
    if (!profile.valid || profile.constructionProfile != kRenderTapeActionProfileNormal ||
        profile.currentProfile != kRenderTapeActionProfileNormal || profile.revision != 0u ||
        tapeRuntimeObserver_ || boundary.queue != queryQueueIdentity_ ||
        !renderTapeBackbufferSeedBuildQuiescent(
            arenaAdmissionActive_.load(std::memory_order_relaxed),
            activeArenaBuild_.load(std::memory_order_relaxed) != nullptr,
            activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) != nullptr,
            arenaBuildContext_.has_value(), directChunkSlotBuildContext_.has_value()))
      return false;
    bool empty = !writingSlot_;
    if (writingSlot_ && *writingSlot_ < slots_.size()) {
      const auto* payload = slots_[*writingSlot_].payload;
      empty = payload && payload->commandsEmpty();
    }
    const auto uploads = initializer_ ? initializer_->queryProgressUnlocked()
        : resources::Initializer::QueryProgress{};
    if (boundary.published != lastCommittedSeqId_ ||
        boundary.initializerPublished != uploads.published ||
        !renderTapeCheckpointCompletionAllowed({
            .nextSequence = nextSeqId_.load(std::memory_order_relaxed),
            .publishedSequence = lastCommittedSeqId_,
            .completedSequence = completedSeqIdLocked(),
            .initializerPublished = uploads.published,
            .initializerCompleted = uploads.completed,
            .inflightCount = inflightCount_, .buildQuiescent = true, .writingEmpty = empty,
            .initializerPending = initializer_ && initializer_->hasPendingUploadsUnlocked(),
            .initializerTrackingAvailable = query::asynchronousFencesEnabled(),
            .initializerFailed = uploads.failed,
            .terminal = stop_ || arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
                queryPendingTerminal_.load(std::memory_order_relaxed) ||
                queueLifecycle_.queryCompletionFailed()})) return false;
    // Encoder-owned fields are read only after actual local completion.
    if (plan.current() != currentBackBuffer_.value) return false;
    for (const auto& row : plan.rows()) {
      const auto* surface = pool_.findSurface(row.handle);
      if (!surface || surface->destroyPending) return false;
    }
    // All fallible work remains off-state. Unmentioned local resources retain
    // their setup history; each relevant original row overrides seed effects.
    auto staged = touchedColorHandles_;
    for (const auto& row : plan.rows()) {
      if (row.touched) staged.insert(row.handle);
      else staged.erase(row.handle);
    }
    touchedColorHandles_.swap(staged);
    backBufferDiscardAfterPresent_ = plan.discard();
    return true;
  } catch (...) { return false; }
}

void CommandQueue::markPendingDirtyAll() {
  std::lock_guard<std::mutex> guard(dirtyMutex_);
  uniform::markAllDirty(pendingDirty_);
}

CommandQueue::~CommandQueue() {
  if (threadsStarted_ && executionLane_ == direct_wire::ExecutionLane::DirectWireEncode)
    drainDirectEncodeQueue();
  directEncodeQueue_.requestShutdown();
  if (threadsStarted_) {
    stopThreads();
  }
  direct_wire::unregisterDirectDrawResourceAdapter(*this);
  direct_wire::unregisterDirectQueryIssueAdapter(*this);
  direct_wire::unregisterDirectPresentDescAdapter(*this);
  direct_wire::clearDirectWireActiveOcclusionScope(*this);
  if (encoders::captureColorAttachmentObservationEnabled()) {
    encoders::forgetCaptureColorAttachmentOwner(
        reinterpret_cast<std::uintptr_t>(&pool_));
  }
  // The periodic rows are cumulative.  Emit only a non-empty tail so an
  // exact 60-present boundary is not reported twice (once periodically and
  // again during destruction).
  if (copyMaterializationReportPresents_ != 0u &&
      copyMaterializationReportPresents_ % 60u != 0u) {
    emitCopyMaterializationReport();
  }
  // Archive persist lives on dxmt9::shaders::Archive's dtor — not here.
}

void CommandQueue::uploadTextureLevel(core::TextureHandle handle,
                                        std::uint32_t level,
                                        std::uint32_t width,
                                        std::uint32_t height,
                                        std::uint32_t depth,
                                        std::uint32_t pitch,
                                        std::uint32_t slicePitch,
                                        std::span<const std::uint8_t> bytes) {
  if (initializer_) {
    initializer_->uploadTextureLevel(handle, level, width, height, depth, pitch,
                                     slicePitch, bytes);
  }
}

void CommandQueue::initializeTextureZero(core::TextureHandle handle) {
  if (initializer_) {
    initializer_->initializeTextureZero(handle);
  }
}

core::HResult CommandQueue::generateTextureMipSublevels(core::TextureHandle handle) {
  if (!handle || !queue_) {
    return core::D3DERR_INVALIDCALL;
  }

  const auto flushResult = flushInitializerUploads();
  if (flushResult.event && flushResult.value > 0) {
    WMT::SharedEvent{flushResult.event.handle}.waitUntilSignaledValue(
        flushResult.value, /*timeout-ms*/ 1000);
  }

  WMT::Reference<WMT::Texture> texture;
  WMT::Heap heap{};
  bool isHeapBacked = false;
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "generate_texture_mip_sublevels");
    auto* record = pool_.findTexture(handle.value);
    if (!record || !record->texture || record->physicalMipLevels <= 1) {
      return record ? core::D3D_OK : core::D3DERR_INVALIDCALL;
    }
    texture = record->texture;
    heap = record->heap;
    isHeapBacked = record->isHeapBacked;
  }

  auto commandBuffer = newCommandBuffer();
  if (!commandBuffer) {
    return core::D3DERR_INVALIDCALL;
  }
  auto blit = commandBuffer.blitCommandEncoder();
  if (!blit) {
    return core::D3DERR_INVALIDCALL;
  }
  if (isHeapBacked && heap.handle != 0) {
    blit.useHeap(heap);
    perf::countUseHeap();
  }
  blit.generateMipmaps(WMT::Texture{texture.handle});
  blit.endEncoding();
  commandBuffer.commit();
  const auto started = std::chrono::steady_clock::now();
  commandBuffer.waitUntilCompleted();
  const auto elapsed = std::chrono::steady_clock::now() - started;
  perf::countSyncWait(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
  return core::D3D_OK;
}

CommandQueue::InitializerFlush CommandQueue::flushInitializerUploads() {
  if (!initializer_) {
    return {};
  }
  auto result = initializer_->flushToWait();
  return {result.event, result.value, result.didFlush};
}

WMT::Reference<WMT::CommandBuffer> CommandQueue::newCommandBuffer() {
  if (!queue_) {
    return {};
  }
  PerfScope scope(perf::countCommandBufferCreateCpuTime);
  auto commandBuffer = queue_.commandBuffer();
  if (commandBuffer) {
    perf::countCommandBuffer();
    // M1: monotonic counter — newCommandBuffer is called from multiple
    // sites (chunk encode, transfers, present split). Mixing a sequence
    // ID would be more meaningful but it isn't available at this site.
    const auto id = gCommandBufferLabelCounter.fetch_add(1, std::memory_order_relaxed);
    WMT::CommandBuffer view{commandBuffer.handle};
    view.setLabel(makeLabelStringFmt("cb_seq_%llu",
        static_cast<unsigned long long>(id)));
  }
  return commandBuffer;
}

CommandQueue::TransientBufferSlice CommandQueue::uploadTransientBuffer(
    std::span<const std::byte> bytes,
    std::size_t alignment,
    std::uint64_t seqId) {
  std::uint64_t completedSeqId = 0;
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "upload_transient_buffer");
    completedSeqId = completedSeqIdLocked();
  }
  return uploadTransientBufferWithCompletedSeqId(
      bytes, alignment, seqId, completedSeqId);
}

CommandQueue::TransientBufferSlice
CommandQueue::uploadTransientBufferWithCompletedSeqId(
    std::span<const std::byte> bytes,
    std::size_t alignment,
    std::uint64_t seqId,
    std::uint64_t completedSeqId) {
  return transientArena_.uploadBuffer(bytes, alignment, seqId, completedSeqId);
}

std::vector<CommandQueue::TransientBufferSlice> CommandQueue::uploadTransientBufferBatch(
    std::span<const std::span<const std::byte>> payloads,
    std::size_t alignment,
    std::uint64_t seqId) {
  std::uint64_t completedSeqId = 0;
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "upload_transient_buffer_batch");
    completedSeqId = completedSeqIdLocked();
  }
  return uploadTransientBufferBatchWithCompletedSeqId(
      payloads, alignment, seqId, completedSeqId);
}

std::vector<CommandQueue::TransientBufferSlice>
CommandQueue::uploadTransientBufferBatchWithCompletedSeqId(
    std::span<const std::span<const std::byte>> payloads,
    std::size_t alignment,
    std::uint64_t seqId,
    std::uint64_t completedSeqId) {
  return transientArena_.uploadBufferBatch(payloads, alignment, seqId, completedSeqId);
}

void CommandQueue::retainSamplerForSeq(WMT::Reference<WMT::SamplerState> sampler,
                                       std::uint64_t seqId) {
  transientArena_.retainSamplerForSeq(std::move(sampler), seqId);
}

CommandQueue::TransientBufferReservation CommandQueue::reserveTransientBuffer(
    std::size_t size,
    std::size_t alignment,
    std::uint64_t seqId) {
  std::uint64_t completedSeqId = 0;
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "reserve_transient_buffer");
    completedSeqId = completedSeqIdLocked();
  }
  return reserveTransientBufferWithCompletedSeqId(
      size, alignment, seqId, completedSeqId);
}

CommandQueue::TransientBufferReservation
CommandQueue::reserveTransientBufferWithCompletedSeqId(
    std::size_t size,
    std::size_t alignment,
    std::uint64_t seqId,
    std::uint64_t completedSeqId) {
  return transientArena_.reserveBuffer(size, alignment, seqId, completedSeqId);
}

resources::ReorderedIndexBufferLookup CommandQueue::findReorderedIndexBuffer(
    core::Handle sourceHandle,
    resources::ReorderedIndexBufferCacheKey key,
    std::uint64_t seqId) {
  const auto qmxBegin = queueMutexProbeBegin();
  std::lock_guard lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "find_reordered_index_buffer");
  return pool_.findReorderedIndexBuffer(
      sourceHandle.value,
      key,
      seqId,
      completedSeqIdLocked());
}

bool CommandQueue::rememberRejectedReorderedIndexBuffer(
    core::Handle sourceHandle,
    resources::ReorderedIndexBufferCacheKey key,
    std::uint64_t seqId) {
  const auto qmxBegin = queueMutexProbeBegin();
  std::lock_guard lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "remember_rejected_reordered_index_buffer");
  return pool_.rememberRejectedReorderedIndexBuffer(
      sourceHandle.value,
      key,
      seqId,
      completedSeqIdLocked());
}

resources::ReorderedIndexBufferLookup CommandQueue::getOrCreateReorderedIndexBuffer(
    core::Handle sourceHandle,
    resources::ReorderedIndexBufferCacheKey key,
    std::span<const std::uint8_t> bytes,
    std::uint64_t seqId) {
  const auto qmxBegin = queueMutexProbeBegin();
  std::lock_guard lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "get_or_create_reordered_index_buffer");
  return pool_.getOrCreateReorderedIndexBuffer(
      device_,
      sourceHandle.value,
      key,
      bytes,
      seqId,
      completedSeqIdLocked());
}

void CommandQueue::startThreads(std::function<void()> encodeLoop,
                                 std::function<void()> finishLoop,
                                 std::function<void()> completionLoop) {
  if (threadsStarted_) {
    return;
  }
  stop_ = false;
  wsiAdmissionStopped_.store(false, std::memory_order_release);
  queueLifecycle_.resetPendingCompletionStop();
  encodeThread_ = std::thread(
      makeQueueWorkerLoop(QueueWorkerRole::Encode, std::move(encodeLoop)));
  finishThread_ = std::thread(
      makeQueueWorkerLoop(QueueWorkerRole::Finish, std::move(finishLoop)));
  completionThread_ = std::thread(
      makeQueueWorkerLoop(QueueWorkerRole::Completion, std::move(completionLoop)));
  threadsStarted_ = true;
}

void CommandQueue::stopThreads() {
  directEncodeQueue_.requestShutdown();
  if (!threadsStarted_) {
    return;
  }
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "stop_threads");
    requestSchedulingStopLocked();
  }
  if (encodeThread_.joinable()) encodeThread_.join();
  if (completionThread_.joinable()) completionThread_.join();
  if (finishThread_.joinable()) finishThread_.join();
  schedulingProgressWatchdog_.stop();
  threadsStarted_ = false;
}

// --- Chunk-ring submission (Step 3b migration from MetalBackendDevice) --

namespace {

core::ChunkSlot& currentSlotUnlocked(CommandQueue& q) {
  // TLA+: RingSafety — caller holds q.mutex_ and has ensured a writing slot.
  auto& control = q.slots_[*q.writingSlot_];
  auto* payload = q.cpuReadyTape_.resolveForWrite(
      core::CpuReadyPublicationTicket{
          .id = control.sourceId,
          .storage = control.storage,
      });
  DXMT_ASSERT(payload != nullptr && payload == control.payload);
  if (!payload || payload != control.payload) {
    // This helper's reference return cannot represent a stale locator. Stop
    // every producer/consumer surface and terminate before any release-build
    // dereference rather than returning an invalid reference.
    q.cpuReadyTape_.stopAdmission();
    q.queryPendingTerminal_.store(true, std::memory_order_release);
    q.stop_ = true;
    q.writeCv_.notify_all();
    q.encodeCv_.notify_all();
    q.finishCv_.notify_all();
    q.presentCompletedCv_.notify_all();
    std::terminate();
  }
  return *payload;
}

void ensureWritingSlotUnlocked(CommandQueue& q, std::unique_lock<std::mutex>& lock) {
  (void)q.queueLifecycle_.ensureWriterSlot(lock, kMaxQueuedChunks);
  // R-BACK-43.4/43.5 — acquisition point for the `worker-owned` writing slot.
  // Whoever just (re-)established the slot owns its contents until publish;
  // `ensureWriterSlot` may have released and re-taken `lock` internally, so
  // this is deliberately AFTER it returns. See CommandQueue::
  // writingSlotOwnership_ for the force-publish exception the assert side
  // admits through its lock witness.
  q.writingSlotOwnership_.bindToCurrentThread();
}

// TLA+: ProducerMarkReclaim!BeginMark / !WorkerBeginBatch — the seq ticket a
// mark stamps with. The load is lock-free by construction (see the
// memory-order argument on `CommandQueue::nextSeqId_`); callers that already
// hold `mutex_` get an exact value, callers that do not must pair it with the
// re-stamp protocol in `restampIfTicketAdvancedLocked` below.
std::uint64_t seqIdForMark(CommandQueue& q, std::uint64_t seqId) {
  return seqId == 0 ? q.markTicketAcquire() : seqId;
}

void markChunkResourcesWithExactSeq(
    resources::Pool& pool,
    std::span<const core::ChunkHandleEntry> entries,
    std::uint64_t seqId) {
  const bool observeMarks = resourceMarkOverlapObserverEnabled();
  for (const auto& entry : entries) {
    if (observeMarks) {
      recordResourceMarkObservation(
          resources::ResourceMarkObservationPhase::Ingress, seqId, entry);
    }
    switch (entry.kind) {
    case core::ChunkHandleKind::Texture:
      pool.markTextureUse(entry.handle, seqId);
      break;
    case core::ChunkHandleKind::Surface:
      pool.markSurfaceUse(entry.handle, seqId);
      break;
    case core::ChunkHandleKind::Buffer:
      pool.markBufferUse(entry.handle, seqId);
      break;
    case core::ChunkHandleKind::Shader:
    case core::ChunkHandleKind::VertexDecl:
      break;
    }
  }
}

// TLA+: ProducerMarkReclaim!WorkerRestamp — the re-stamp protocol that pairs
// with every lock-free ticket read.
//
// A mark loop that ran WITHOUT `CommandQueue::mutex_` stamped with a ticket
// that a concurrent publish (`SlotAdvance` in the model:
// `QueueLifecycleController::commitCurrentChunk`, reached from the producer's
// map-wait force-publish and the draw/payload chunk limits) may have raised
// meanwhile, leaving the stamps BELOW the seq the records will finally be
// published under. The caller of this helper holds `mutex_`, so the ticket is
// frozen — every writer of `nextSeqId_` needs the same mutex — which makes one
// re-read plus a conditional replay of the same stamp loop a fixed point
// rather than another race. `markStampUpper` is a monotone max, so replaying
// the loop can only raise a watermark.
//
// This generalizes `forceDrawResourceMarkingAfterSplit_`, which covers only
// the narrower case of a split the batch loop itself caused.
template <typename StampFn>
std::uint64_t restampIfTicketAdvancedLocked(CommandQueue& q,
                                            std::uint64_t markTicket,
                                            StampFn&& stamp) {
  const std::uint64_t frozenTicket = q.markTicketAcquire();
  const bool restamped = frozenTicket != markTicket;
  // R-BACK-43.6 observability: the window above is model-checked but was
  // unmeasured in the wild — nothing said how often a publish actually lands
  // inside a lock-free mark window. `fires/checks` is that rate. Two gated
  // atomic adds on a path that already holds `mutex_`.
  perf::countMarkTicketRestamp(restamped);
  if (restamped) {
    stamp(frozenTicket);
  }
  return frozenTicket;
}

std::uint64_t steadyClockNanoseconds() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count());
}

void noteCurrentSlotCommandAppendStartedUnlocked(CommandQueue& q) {
  if (!q.writingSlot_) {
    return;
  }
  const std::size_t slotIndex = *q.writingSlot_;
  if (slotIndex >= q.slotFirstCommandSteadyNs_.size()) {
    return;
  }
  if (!q.slots_[slotIndex].commandsEmpty()) {
    return;
  }
  if (q.slotFirstCommandSteadyNs_[slotIndex] == 0) {
    q.slotFirstCommandSteadyNs_[slotIndex] = steadyClockNanoseconds();
  }
}

std::uint64_t recordCurrentSlotPublishResidencyUnlocked(
    CommandQueue& q,
    perf::ChunkPublishReason reason) {
  if (!q.writingSlot_) {
    return 0;
  }
  const std::size_t slotIndex = *q.writingSlot_;
  if (slotIndex >= q.slotFirstCommandSteadyNs_.size()) {
    return 0;
  }
  const std::uint64_t started = q.slotFirstCommandSteadyNs_[slotIndex];
  q.slotFirstCommandSteadyNs_[slotIndex] = 0;
  if (started == 0) {
    return 0;
  }
  const std::uint64_t now = steadyClockNanoseconds();
  if (now >= started) {
    const std::uint64_t elapsed = now - started;
    perf::countChunkPublishSlotResidency(reason, elapsed);
    return elapsed;
  }
  return 0;
}

std::size_t drawChunkCommandLimit() {
  static const std::size_t limit = [] {
    const char* env = std::getenv("DXMT9_DRAW_CHUNK_COMMAND_LIMIT");
    if (!env || env[0] == '\0') {
      return std::size_t{0};
    }
    char* end = nullptr;
    const auto parsed = std::strtoull(env, &end, 10);
    if (end == env || parsed == 0) {
      return std::size_t{0};
    }
    if (parsed > std::numeric_limits<std::size_t>::max()) {
      return std::numeric_limits<std::size_t>::max();
    }
    return static_cast<std::size_t>(parsed);
  }();
  return limit;
}

std::size_t drawPayloadArenaLimitBytes() {
  static const std::size_t limit = [] {
    const char* env = std::getenv("DXMT9_CHUNK_DRAW_PAYLOAD_ARENA_LIMIT_BYTES");
    if (!env || env[0] == '\0') {
      return std::size_t{0};
    }
    char* end = nullptr;
    const auto parsed = std::strtoull(env, &end, 10);
    if (end == env || parsed == 0) {
      return std::size_t{0};
    }
    return static_cast<std::size_t>(parsed);
  }();
  return limit;
}

std::size_t drawRunPayloadBytes(
    std::span<const core::DrawParam> draws,
    std::span<const core::DrawParamPayloadView> payloads) {
  std::size_t bytes = 0;
  for (std::size_t i = 0; i < draws.size(); ++i) {
    const core::DrawParamPayloadView payload =
        i < payloads.size() ? payloads[i] : core::DrawParamPayloadView{};
    if (payload.userIndexData.size() >
        std::numeric_limits<std::size_t>::max() - payload.userVertexData.size()) {
      return std::numeric_limits<std::size_t>::max();
    }
    const std::size_t payloadBytes =
        payload.userVertexData.size() + payload.userIndexData.size();
    if (payload.bindingOverrideData.size() >
        std::numeric_limits<std::size_t>::max() - payloadBytes) {
      return std::numeric_limits<std::size_t>::max();
    }
    const std::size_t payloadAndBindingBytes =
        payloadBytes + payload.bindingOverrideData.size();
    if (payload.bindingSnapshotData.size() >
        std::numeric_limits<std::size_t>::max() - payloadAndBindingBytes) {
      return std::numeric_limits<std::size_t>::max();
    }
    const std::size_t totalPayloadBytes =
        payloadAndBindingBytes + payload.bindingSnapshotData.size();
    if (totalPayloadBytes > std::numeric_limits<std::size_t>::max() - bytes) {
      return std::numeric_limits<std::size_t>::max();
    }
    bytes += totalPayloadBytes;
  }
  return bytes;
}

struct DrawSubmitScratch {
  struct PreparedEntry {
    core::DrawRunBatchEntry entry{};
    std::size_t payloadBytes = 0;
  };
  std::vector<core::DrawBindingSnapshot> bindingSnapshots;
  std::vector<core::DrawParamPayloadView> snapshotPayloads;
  std::vector<PreparedEntry> preparedEntries;
  // Candidate-only immutable pair plan; never derived from a live Slot.
  std::vector<bool> preparedPairCompatible;
  std::vector<bool> segmentExtends;
  std::vector<core::Handle> segmentBufferHandles;
  std::vector<core::Handle> segmentTextureHandles;
  std::vector<core::Handle> segmentSurfaceHandles;
  bool inUse = false;
};

DrawSubmitScratch& drawSubmitScratch() {
  static thread_local DrawSubmitScratch scratch;
  return scratch;
}

class ScopedDrawSubmitScratchUse {
public:
  explicit ScopedDrawSubmitScratchUse(DrawSubmitScratch& scratch) noexcept
      : scratch_(scratch) {
    DXMT_ASSERT(!scratch_.inUse);
    scratch_.inUse = true;
  }

  ~ScopedDrawSubmitScratchUse() {
    scratch_.bindingSnapshots.clear();
    scratch_.snapshotPayloads.clear();
    scratch_.preparedEntries.clear();
    scratch_.preparedPairCompatible.clear();
    scratch_.segmentExtends.clear();
    scratch_.segmentBufferHandles.clear();
    scratch_.segmentTextureHandles.clear();
    scratch_.segmentSurfaceHandles.clear();
    scratch_.inUse = false;
  }

  ScopedDrawSubmitScratchUse(const ScopedDrawSubmitScratchUse&) = delete;
  ScopedDrawSubmitScratchUse& operator=(const ScopedDrawSubmitScratchUse&) = delete;

private:
  DrawSubmitScratch& scratch_;
};

core::DrawParamPayloadView drawPayloadAt(
    std::span<const core::DrawParamPayloadView> payloads,
    std::size_t index) noexcept {
  return index < payloads.size() ? payloads[index] : core::DrawParamPayloadView{};
}

bool copyDrawBindingOverride(std::span<const core::u8> bytes,
                             core::DrawBindingOverride& out) noexcept {
  if (bytes.size() != sizeof(core::DrawBindingOverride)) {
    out = {};
    return false;
  }
  std::memcpy(&out, bytes.data(), sizeof(out));
  return !core::drawBindingOverrideEmpty(out);
}

bool copyDrawBindingSnapshot(std::span<const core::u8> bytes,
                             core::DrawBindingSnapshot& out) noexcept {
  if (bytes.size() != sizeof(core::DrawBindingSnapshot)) {
    out = {};
    return false;
  }
  std::memcpy(&out, bytes.data(), sizeof(out));
  return !core::drawBindingSnapshotEmpty(out);
}

void addDynamicBufferSnapshots(
    resources::Pool& pool,
    const core::FlatDrawStateRecord& hot,
    const core::DrawParam& draw,
    const core::DrawParamPayloadView& payload,
    core::DrawBindingSnapshot& out,
    bool& addedSnapshots) {
  std::array<core::Handle, core::kMaxStreams> streamBuffers = hot.streamBuffers;
  std::array<core::u32, core::kMaxStreams> streamOffsets = hot.streamOffsets;
  std::array<core::u32, core::kMaxStreams> streamStrides = hot.streamStrides;
  core::Handle indexBuffer = hot.indexBuffer;
  core::IndexType indexType = draw.indexType;

  core::DrawBindingOverride existing{};
  copyDrawBindingOverride(payload.bindingOverrideData, existing);
  out = {};

  for (core::u32 stream = 0; stream < core::kMaxStreams; ++stream) {
    if ((existing.streamMask & (1u << stream)) == 0u) {
      continue;
    }
    streamBuffers[stream] = existing.streams[stream].buffer;
    streamOffsets[stream] = existing.streams[stream].offset;
    streamStrides[stream] = existing.streams[stream].stride;
  }
  if (existing.indexBufferValid) {
    indexBuffer = existing.indexBuffer;
    indexType = existing.indexType;
  }

  for (core::u32 stream = 0; stream < core::kMaxStreams; ++stream) {
    if (!streamBuffers[stream]) {
      continue;
    }
    const auto snapshot = pool.snapshotBufferBinding(streamBuffers[stream]);
    if (!snapshot.valid()) {
      continue;
    }
    out.streamMask |= 1u << stream;
    out.streams[stream].buffer = streamBuffers[stream];
    out.streams[stream].offset = streamOffsets[stream];
    out.streams[stream].stride = streamStrides[stream];
    out.streams[stream].snapshot = snapshot;
    addedSnapshots = true;
  }

  if (draw.indexed && indexBuffer) {
    const auto snapshot = pool.snapshotBufferBinding(indexBuffer);
    if (snapshot.valid()) {
      out.indexBuffer = indexBuffer;
      out.indexType = indexType;
      out.indexSnapshot = snapshot;
      out.indexSnapshotValid = true;
      addedSnapshots = true;
    }
  }
}

std::span<const core::DrawParamPayloadView> snapshotDrawRunBindingPayloads(
    resources::Pool& pool,
    const core::FlatDrawStateRecord& hot,
    std::span<const core::DrawParam> draws,
    std::span<const core::DrawParamPayloadView> payloads,
    std::vector<core::DrawBindingSnapshot>& bindingSnapshots,
    std::vector<core::DrawParamPayloadView>& snapshotPayloads,
    bool appendToScratch = false) {
  const std::size_t payloadStart = snapshotPayloads.size();
  if (!appendToScratch) {
    bindingSnapshots.clear();
    snapshotPayloads.clear();
  }
  bindingSnapshots.reserve(bindingSnapshots.size() + draws.size());
  snapshotPayloads.reserve(snapshotPayloads.size() + draws.size());

  bool anyPayloadChanged = false;
  for (std::size_t i = 0; i < draws.size(); ++i) {
    const auto payload = drawPayloadAt(payloads, i);
    if (!payload.bindingSnapshotData.empty()) {
      snapshotPayloads.push_back(payload);
      continue;
    }
    core::DrawBindingSnapshot snapshot{};
    bool addedSnapshots = false;
    addDynamicBufferSnapshots(pool, hot, draws[i], payload, snapshot, addedSnapshots);
    if (addedSnapshots) {
      bindingSnapshots.push_back(snapshot);
      snapshotPayloads.push_back(core::DrawParamPayloadView{
          .userVertexData = payload.userVertexData,
          .userIndexData = payload.userIndexData,
          .bindingOverrideData = payload.bindingOverrideData,
          .bindingSnapshotData = core::drawBindingSnapshotBytes(bindingSnapshots.back()),
      });
      anyPayloadChanged = true;
    } else {
      snapshotPayloads.push_back(payload);
    }
  }

  if (!anyPayloadChanged) {
    if (!appendToScratch) {
      bindingSnapshots.clear();
      snapshotPayloads.clear();
    } else {
      snapshotPayloads.resize(payloadStart);
    }
    return payloads;
  }
  return std::span<const core::DrawParamPayloadView>(
      snapshotPayloads.data() + payloadStart, draws.size());
}

void markDrawBindingOverrideResource(resources::Pool& pool,
                                     const core::DrawBindingOverride& binding,
                                     std::uint64_t seqId) {
  const bool observeMarks = resourceMarkOverlapObserverEnabled();
  for (std::uint32_t stream = 0; stream < core::kMaxStreams; ++stream) {
    if ((binding.streamMask & (1u << stream)) == 0) {
      continue;
    }
    if (observeMarks) {
      recordResourceMarkObservation(
          resources::ResourceMarkObservationPhase::Ingress, seqId,
          core::ChunkHandleEntry{
              .kind = core::ChunkHandleKind::Buffer,
              .handle = binding.streams[stream].buffer,
          });
    }
    pool.markBufferUse(binding.streams[stream].buffer, seqId);
  }
  if (binding.indexBufferValid) {
    if (observeMarks) {
      recordResourceMarkObservation(
          resources::ResourceMarkObservationPhase::Ingress, seqId,
          core::ChunkHandleEntry{
              .kind = core::ChunkHandleKind::Buffer,
              .handle = binding.indexBuffer,
          });
    }
    pool.markBufferUse(binding.indexBuffer, seqId);
  }
}

template <typename Mark>
void visitDrawBindingSnapshotResource(const core::DrawBindingSnapshot& binding,
                                      std::uint64_t seqId, Mark&& mark) {
  const bool observeMarks = resourceMarkOverlapObserverEnabled();
  for (std::uint32_t stream = 0; stream < core::kMaxStreams; ++stream) {
    if ((binding.streamMask & (1u << stream)) == 0) {
      continue;
    }
    if (observeMarks) {
      recordResourceMarkObservation(
          resources::ResourceMarkObservationPhase::Ingress, seqId,
          core::ChunkHandleEntry{
              .kind = core::ChunkHandleKind::Buffer,
              .handle = binding.streams[stream].buffer,
          },
          binding.streams[stream].snapshot.metalHandle);
    }
    mark(binding.streams[stream].buffer, binding.streams[stream].snapshot);
  }
  if (binding.indexSnapshotValid) {
    if (observeMarks) {
      recordResourceMarkObservation(
          resources::ResourceMarkObservationPhase::Ingress, seqId,
          core::ChunkHandleEntry{
              .kind = core::ChunkHandleKind::Buffer,
              .handle = binding.indexBuffer,
          },
          binding.indexSnapshot.metalHandle);
    }
    mark(binding.indexBuffer, binding.indexSnapshot);
  }
}

// R-BACK-SYNC-2: this capability owns only bounded concrete-backend stamps,
// not source/Slot storage. Its caller owns the retained resources and exact
// seq for the entire walk. Every logical mark is a flush fence.
class CapturedBufferMarkBatch {
public:
  CapturedBufferMarkBatch(resources::Pool& pool, std::uint64_t seqId)
      : pool_(pool), seqId_(seqId) {}

  void add(core::Handle handle, const core::DrawBufferBindingSnapshot& snapshot) {
    if (!handle || !snapshot.valid()) return;
    const resources::BufferUseStamp stamp{handle, snapshot.metalHandle};
    if (!pending_.append(stamp)) {
      flush();
      const bool accepted = pending_.append(stamp);
      DXMT_ASSERT(accepted);
      (void)accepted;
    }
  }

  void flush() {
    if (pending_.empty()) return;
    pool_.markBufferSnapshotUsesBatch(pending_, seqId_);
    pending_.clear();
  }

private:
  resources::Pool& pool_;
  const std::uint64_t seqId_;
  resources::BufferUseStampBatch pending_;
};

void markDrawBindingOverrideResources(
    resources::Pool& pool,
    std::span<const core::DrawParamPayloadView> payloads,
    std::uint64_t seqId) {
  for (const auto& payload : payloads) {
    if (payload.bindingOverrideData.size() == sizeof(core::DrawBindingOverride)) {
      core::DrawBindingOverride binding{};
      std::memcpy(&binding, payload.bindingOverrideData.data(), sizeof(binding));
      markDrawBindingOverrideResource(pool, binding, seqId);
    }
  }
}

void markDrawBindingSnapshotResources(
    std::span<const core::DrawParamPayloadView> payloads,
    std::uint64_t seqId,
    CapturedBufferMarkBatch& capturedBatch) {
  for (const auto& payload : payloads) {
    core::DrawBindingSnapshot snapshot{};
    if (copyDrawBindingSnapshot(payload.bindingSnapshotData, snapshot)) {
      visitDrawBindingSnapshotResource(
          snapshot, seqId, [&](core::Handle handle, const auto& binding) {
            capturedBatch.add(handle, binding);
          });
    }
  }
}

void markVisitedResource(resources::Pool& pool,
                         const core::SourceCommandResourceRef& resource,
                         std::uint64_t seqId) {
  const auto& entry = resource.entry;
  switch (entry.kind) {
  case core::ChunkHandleKind::Texture:
    pool.markTextureUse(entry.handle, seqId);
    break;
  case core::ChunkHandleKind::Surface:
    pool.markSurfaceUse(entry.handle, seqId);
    break;
  case core::ChunkHandleKind::Buffer:
    if (resource.hasBufferSnapshot) {
      pool.markBufferSnapshotUse(entry.handle, resource.bufferSnapshot, seqId);
    } else {
      pool.markBufferUse(entry.handle, seqId);
    }
    break;
  case core::ChunkHandleKind::Shader:
  case core::ChunkHandleKind::VertexDecl:
    break;
  }
}

void markArenaSourceResources(resources::Pool& pool,
                              const core::SourcePayloadView& payload,
                              std::uint64_t seqId,
                              std::size_t firstCommand = 0) {
  for (std::size_t i = firstCommand; i < payload.commandCount(); ++i) {
    const auto sourceCommand = payload.commandAt(i);
    visitSourceCommandResources(sourceCommand,
                                [&](const core::SourceCommandResourceRef& resource) {
                                  markVisitedResource(pool, resource, seqId);
                                });
  }
}

struct ArenaResourceRetainDigest {
  // Pool mark*Use is the runtime's retain operation: it raises the
  // seq-qualified last-use watermark that gates destruction/recycling. The
  // digest is minted only after those calls and is checked against the exact
  // closure replayed by the mark loop; it is not treated as an independent
  // ownership mechanism.
  std::uint64_t count = 0;
  std::uint64_t hash = 1469598103934665603ull;

  void add(core::ChunkHandleEntry entry) noexcept {
    constexpr std::uint64_t kPrime = 1099511628211ull;
    const auto mix = [&](std::uint64_t value) noexcept {
      hash ^= value;
      hash *= kPrime;
    };
    mix(static_cast<std::uint64_t>(entry.kind));
    mix(entry.handle.value);
    ++count;
  }

  void add(std::span<const core::ChunkHandleEntry> entries) noexcept {
    for (const auto entry : entries) add(entry);
  }

  // `firstCommand` must equal the first command index the mark loop walked.
  // The digest is evidence that marking happened over exactly that closure,
  // so a span that marks only its own commands must digest only its own
  // commands too.
  void add(const core::SourcePayloadView& payload,
           std::size_t firstCommand = 0) noexcept {
    for (std::size_t i = firstCommand; i < payload.commandCount(); ++i) {
      visitSourceCommandResources(
          payload.commandAt(i),
          [&](const core::SourceCommandResourceRef& resource) {
            add(resource.entry);
          });
    }
  }
};

bool validateArenaDrawAdmissionSnapshots(
    const resources::Pool& pool,
    const core::SourcePayloadView& payload) noexcept {
  const auto validateBinding = [&](core::Handle handle,
                                   const core::DrawBufferBindingSnapshot& value) {
    return pool.validateCapturedBufferSnapshot(handle, value) !=
           resources::CapturedBufferSnapshotStatus::Invalid;
  };

  for (std::size_t i = 0; i < payload.commandCount(); ++i) {
    const auto command = payload.commandAt(i).command;
    if (command.kind != core::MetalCommandKind::DrawRun ||
        !command.drawState.hot) {
      continue;
    }
    const auto& hot = *command.drawState.hot;
    const auto arena = core::drawRunPayloadBytes(command);
    for (const auto& param : command.drawParams) {
      core::DrawBindingOverride override{};
      const auto overrideBytes =
          core::drawRunPayloadBytes(param.bindingOverrideRange, arena);
      if (!overrideBytes.empty() &&
          !copyDrawBindingOverride(overrideBytes, override)) {
        return false;
      }
      core::DrawBindingSnapshot snapshot{};
      const auto snapshotBytes =
          core::drawRunPayloadBytes(param.bindingSnapshotRange, arena);
      if (!snapshotBytes.empty() &&
          !copyDrawBindingSnapshot(snapshotBytes, snapshot)) {
        return false;
      }

      const std::uint32_t streamMask = hot.streamMask | override.streamMask;
      for (std::uint32_t stream = 0; stream < core::kMaxStreams; ++stream) {
        if ((streamMask & (1u << stream)) == 0) {
          continue;
        }
        const core::Handle handle =
            (override.streamMask & (1u << stream)) != 0
                ? override.streams[stream].buffer
                : hot.streamBuffers[stream];
        const bool snapshotMatches =
            (snapshot.streamMask & (1u << stream)) != 0 &&
            snapshot.streams[stream].buffer == handle;
        if (!validateBinding(
                handle, snapshotMatches
                            ? snapshot.streams[stream].snapshot
                            : core::DrawBufferBindingSnapshot{})) {
          return false;
        }
      }

      if (!param.indexed) {
        continue;
      }
      const core::Handle indexBuffer = override.indexBufferValid
          ? override.indexBuffer
          : hot.indexBuffer;
      const bool snapshotMatches = snapshot.indexSnapshotValid &&
                                   snapshot.indexBuffer == indexBuffer;
      if (!validateBinding(
              indexBuffer, snapshotMatches
                               ? snapshot.indexSnapshot
                               : core::DrawBufferBindingSnapshot{})) {
        return false;
      }
    }
  }
  return true;
}

bool splitStretchChunk() {
  static const bool enabled = [] {
    const char* env = std::getenv("DXMT9_SPLIT_STRETCH_CHUNK");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return enabled;
}

// Boundary-wait policy — resolved once per process via
// dxmt9::resolveBoundaryPolicyFromEnv() (see dxmt9_presenter.hpp).
// The boundary enum collapses the previous trio of env-parsing
// lambdas (DXMT9_PRESENT_BOUNDARY_PRESENT_COMPLETION /
// DXMT9_PRESENT_BOUNDARY_COMPLETION / DXMT9_DISABLE_PRESENT_BOUNDARY)
// into a single switch — see resolveBoundaryPolicy() doc-comment for
// the priority ordering. AfterAcquire is observationally a no-op on
// the wait branch here; its effect lives in dxmt9_draw_encoder_chunk.mm,
// which also reads through resolveBoundaryPolicyFromEnv().
//
// capFrameLatencyToBackBuffers() / backBufferLatencyCap() /
// presentBoundaryLatency() / PresentBoundaryAction /
// resolvePresentBoundaryAction() / offloadCommitReplayEnabled() now live in
// dxmt9_command_queue.hpp (R-BACK-2.51) so the commit-replay offload's
// present-ordinal boundary (CommandQueue::waitPresentOrdinalBoundary) shares
// the exact same cap math and per-present decision truth table instead of
// duplicating them, and so both are unit-testable from
// present_ordinal_boundary_spec.cpp without a live queue.

std::uint64_t presentBoundaryTargetSeqId(std::uint64_t presentSeqId,
                                         std::uint32_t maxFrameLatency) {
  if (presentSeqId == 0) {
    return 0;
  }
  maxFrameLatency = std::clamp<std::uint32_t>(
      maxFrameLatency, 1u, kMaxQueuedChunks);
  if (presentSeqId <= maxFrameLatency) {
    return 0;
  }
  return presentSeqId - maxFrameLatency;
}

std::uint64_t deferredPresentBoundaryTargetSeqId(std::uint64_t presentSeqId,
                                                 std::uint32_t maxFrameLatency) {
  if (presentSeqId == std::numeric_limits<std::uint64_t>::max()) {
    return presentBoundaryTargetSeqId(presentSeqId, maxFrameLatency);
  }
  return presentBoundaryTargetSeqId(presentSeqId + 1, maxFrameLatency);
}

BoundaryPolicy presentBoundaryWaitPolicy(BoundaryPolicy policy) {
  if (policy == BoundaryPolicy::DeferredPresentCompletion) {
    return BoundaryPolicy::PresentCompletion;
  }
  return policy;
}

Presenter::AcquireParams makePresentAcquireParams(const core::SwapDesc& desc) {
  return Presenter::AcquireParams{
      .width = desc.width,
      .height = desc.height,
      .displaySyncEnabled = desc.displaySyncEnabled,
      .contentsScale = 1.0,
      .maxDrawableCount = kDefaultMetalDrawableCount,
  };
}

template<bool Deduplicate, typename AfterCommand>
void markSlotResourcesImpl(resources::Pool& pool, const core::ChunkSlot& slot,
                           AfterCommand&& afterCommand) {
  const bool observeMarks = resourceMarkOverlapObserverEnabled();
  std::conditional_t<Deduplicate, resources::PublicationMarkCache<>,
                     std::nullptr_t> cache{};
  CapturedBufferMarkBatch batch(pool, slot.seqId);
  for (std::size_t i = 0; i < slot.commandCount(); ++i) {
    const auto sourceCommand = core::SourcePayloadView(slot).commandAt(i);
    visitSourceCommandResources(
        sourceCommand, [&](const core::SourceCommandResourceRef& resource) {
          const auto& entry = resource.entry;
          if (observeMarks) {
            recordResourceMarkObservation(
                resources::ResourceMarkObservationPhase::PublishScan,
                slot.seqId, entry,
                entry.kind == core::ChunkHandleKind::Buffer &&
                        resource.hasBufferSnapshot
                    ? resource.bufferSnapshot.metalHandle
                    : 0);
          }
          if (entry.kind == core::ChunkHandleKind::Buffer &&
              resource.hasBufferSnapshot) {
            batch.add(entry.handle, resource.bufferSnapshot);
          } else {
            // Active-backing selection may change between marks. Do not
            // deduplicate it or move a captured stamp across this effect.
            batch.flush();
            if constexpr (Deduplicate) {
              if (!cache.shouldMark(entry)) return;
            }
            markVisitedResource(pool, resource, slot.seqId);
          }
        });
    // Do not defer across coordinator/command ownership boundaries.
    batch.flush();
    afterCommand(i, sourceCommand.command);
  }
}

template<typename AfterCommand>
void markSlotResourcesUnlocked(resources::Pool& pool, const core::ChunkSlot& slot,
                              AfterCommand&& afterCommand) {
  static const bool deduplicate = [] {
    const char* value = std::getenv("DXMT9_PUBLISH_RESOURCE_DEDUP");
    return value && value[0] && value[0] != '0';
  }();
  if (deduplicate) markSlotResourcesImpl<true>(pool, slot, afterCommand);
  else markSlotResourcesImpl<false>(pool, slot, afterCommand);
}

struct PresentPrePresentOpportunity {
  std::uint64_t commandCount = 0;
  std::uint64_t drawRunCount = 0;
  std::uint64_t drawItemCount = 0;
  std::uint64_t nonDrawCommandCount = 0;
  perf::ChunkPublishTailCommandKind tailKind =
      perf::ChunkPublishTailCommandKind::Empty;
  bool drawOnly = false;
  bool presentIsTail = false;

  bool valid() const noexcept {
    return commandCount != 0;
  }
};

perf::ChunkPublishTailCommandKind chunkPublishTailCommandKind(
    core::MetalCommandKind kind) {
  switch (kind) {
  case core::MetalCommandKind::DrawRun:
    return perf::ChunkPublishTailCommandKind::DrawRun;
  case core::MetalCommandKind::Clear:
    return perf::ChunkPublishTailCommandKind::Clear;
  case core::MetalCommandKind::SurfaceCopy:
    return perf::ChunkPublishTailCommandKind::SurfaceCopy;
  case core::MetalCommandKind::StretchRect:
    return perf::ChunkPublishTailCommandKind::StretchRect;
  case core::MetalCommandKind::Readback:
    return perf::ChunkPublishTailCommandKind::Readback;
  case core::MetalCommandKind::ColorFill:
    return perf::ChunkPublishTailCommandKind::ColorFill;
  case core::MetalCommandKind::DepthResolve:
    return perf::ChunkPublishTailCommandKind::DepthResolve;
  case core::MetalCommandKind::GenerateMipmaps:
    // This counter predates the dedicated ordered generation command; both
    // are coordinator-owned blit tails for the opportunity classifier.
    return perf::ChunkPublishTailCommandKind::SurfaceCopy;
  case core::MetalCommandKind::Present:
    return perf::ChunkPublishTailCommandKind::Present;
  }
  return perf::ChunkPublishTailCommandKind::Empty;
}

PresentPrePresentOpportunity analyzePresentPrePresentOpportunity(
    const core::ChunkSlot& slot) {
  PresentPrePresentOpportunity stats{};
  const auto commandCount = slot.commandHeaders.size();
  std::size_t firstPresent = commandCount;
  for (std::size_t i = 0; i < commandCount; ++i) {
    if (slot.commandHeaders[i].kind == core::MetalCommandKind::Present) {
      firstPresent = i;
      break;
    }
  }
  if (firstPresent == 0 || firstPresent == commandCount) {
    return stats;
  }

  stats.commandCount = firstPresent;
  stats.tailKind =
      chunkPublishTailCommandKind(slot.commandHeaders[firstPresent - 1].kind);
  stats.presentIsTail = (firstPresent + 1 == commandCount);
  for (std::size_t i = 0; i < firstPresent; ++i) {
    const auto& header = slot.commandHeaders[i];
    if (header.kind == core::MetalCommandKind::DrawRun) {
      ++stats.drawRunCount;
      const std::uint32_t drawRunIndex = header.payloadIndex.value;
      if (drawRunIndex < slot.drawRunRecords.size()) {
        stats.drawItemCount += slot.drawRunRecords[drawRunIndex].paramCount;
      }
    } else {
      ++stats.nonDrawCommandCount;
    }
  }
  stats.drawOnly = stats.nonDrawCommandCount == 0;
  return stats;
}

// Cold shadow only: ordinary publication caller, under the existing queue
// mutex. Includes a second final-command walk; never an execution certificate.
void observePreparedSlot(CommandQueue& q, resources::Pool& pool,
                         const core::ChunkSlot& slot) noexcept {
  if (!supply::windowActive() || !q.writingSlot_) return;
  const auto& control = q.slots_[*q.writingSlot_];
  if (control.payload != &slot || slot.commandCount() > UINT32_MAX) return;
  using namespace encoders;
  const PreparedSourceKey key{
      .source = {.id = control.sourceId, .storage = control.storage},
      .sequence = slot.seqId,
      .commandCount = static_cast<std::uint32_t>(slot.commandCount()),
  };
  const auto emit = [&](supply::Event event, std::uint64_t value = 0) {
    supply::record(event, &q, slot.seqId, value);
  };
  emit(supply::Event::PreparedBegin, key.commandCount);
  emit(supply::Event::PreparedSourceIndex, key.source.id.index);
  emit(supply::Event::PreparedSourceGeneration, key.source.id.generation);
  emit(supply::Event::PreparedStorageGeneration, key.source.storage.generation);
  emit(supply::Event::PreparedStoragePages,
       (static_cast<std::uint64_t>(key.source.storage.firstPage) << 32) |
           key.source.storage.pageCount);
  // Query scope was frozen at this publication edge. A rejection can skip
  // preparation, but acceptance does not freeze later session/Encode policy.
  const bool queryScoped = slot.occlusionScope && slot.occlusionScope->count != 0;
  const auto single = !queryScoped && key.commandCount == 1 ? slot.commandAt(0)
                                                           : core::MetalCommandView{};
  const auto screen = screenPreparedEncodeShadow(
      queryScoped, key.commandCount, single.kind, single.drawParams.size());
  emit(supply::Event::PreparedScreen, static_cast<std::uint64_t>(screen));
  if (screen != PreparedShadowScreen::Candidate) {
    emit(supply::Event::PreparedEnd);
    return;
  }
  {
    // Cold thread-local scratch is touched only after the observer gate and
    // screen. It retains bytes, never source authority or resource ownership.
    static thread_local PreparedEncodePlanWorkspace workspace;
    const bool reused = workspace.hasStorage();
    auto builder = workspace.acquire(key);
    emit(supply::Event::PreparedAllocated,
         !reused && builder.failure() == PreparedPlanFailure::None
             ? sizeof(PreparedEncodePlanStorage) : 0);
    emit(supply::Event::PreparedStorageCapacity,
         reused || builder.failure() == PreparedPlanFailure::None
             ? sizeof(PreparedEncodePlanStorage) : 0);
    std::uint32_t unresolved = 0;
    const auto resolve = [&](std::uint64_t raw, std::uint64_t& canonical) noexcept {
      const auto* surface = pool.findSurface(raw);
      canonical = surface && surface->aliasTexture ? surface->aliasTexture.value : raw;
      return canonical != 0;
    };
    const bool appended = builder.failure() == PreparedPlanFailure::None &&
        appendPreparedEncodeShadow(builder, core::SourcePayloadView(slot), key,
                                   resolve, unresolved);
    emit(supply::Event::PreparedAppended);
    auto owner = appended ? builder.seal() : PreparedEncodePlan{};
    emit(supply::Event::PreparedSealed);
    const auto* plan = owner.view(key);
    const auto failure = plan ? PreparedPlanFailure::None
        : !appended && builder.failure() == PreparedPlanFailure::None
            ? PreparedPlanFailure::InvalidSource : builder.failure();
    emit(supply::Event::PreparedStatus, static_cast<std::uint64_t>(failure));
    emit(supply::Event::PreparedIdentities, plan ? plan->identityCount : 0);
    emit(supply::Event::PreparedAccesses, plan ? plan->accessCount : 0);
    emit(supply::Event::PreparedRanges, plan ? plan->rangeCount : 0);
    emit(supply::Event::PreparedUnresolved, unresolved);
    if (failure == PreparedPlanFailure::Capacity) {
      emit(supply::Event::PreparedCardinalityBegin);
      const auto cardinality = measurePreparedShadowCardinality(
          core::SourcePayloadView(slot), key, resolve);
      emit(supply::Event::PreparedCardinalityStatus,
           static_cast<std::uint64_t>(cardinality.status));
      emit(supply::Event::PreparedCardinalityCommands, cardinality.commands);
      emit(supply::Event::PreparedCardinalityUnresolved, cardinality.unresolved);
      emit(supply::Event::PreparedCardinalityAccesses, cardinality.accesses);
      emit(supply::Event::PreparedCardinalityIdentities, cardinality.identities);
      emit(supply::Event::PreparedCardinalityEnd);
    }
    // All synchronous views end here. Failed prefixes are invalidated before
    // reuse just like sealed owners; no metadata is handed to Encode.
    workspace.recycle(std::move(owner));
    workspace.recycle(std::move(builder));
  }
  emit(supply::Event::PreparedEnd);
}

// Called under the writer mutex. Payload construction is private until this
// metadata suffix is frozen; refusal stops publication, never drops commands.
bool finishQueryRangePrefix(CommandQueue& q, core::ChunkSlot& slot) {
  if (!slot.queryRanges) return true;
  if (slot.commandCount() < slot.queryRanges->commands() ||
      slot.commandCount() > UINT32_MAX) return false;
  static const query::OcclusionScope empty{};
  const auto& scope = q.occlusionScopeLocked();
  return slot.queryRanges->append(slot.queryRanges->identity(),
      scope ? *scope : empty,
      static_cast<std::uint32_t>(slot.commandCount() - slot.queryRanges->commands()))
          == render::QueryRangeStatus::Accepted;
}

void prepareSlotForPublish(CommandQueue& q,
                           resources::Pool& pool,
                           core::ChunkSlot& slot,
                           perf::ChunkPublishReason reason) {
  slot.publishReason = reason;
  // The queue mutex is held by every commitCurrentChunk caller. Freeze query
  // membership at the same publication edge as seqId/resource retention;
  // replacing the queue scope later cannot relabel this source.
  slot.occlusionScope = q.occlusionScopeLocked();
  if (slot.queryRanges &&
      (!finishQueryRangePrefix(q, slot) ||
       !slot.queryRanges->seal(slot.queryRanges->identity())))
    throw std::runtime_error("query range publication witness drift");
  if (slot.queryRanges && !slot.occlusionScope) {
    // Source-level conservative query guard for PSO/tile prefetch and other
    // consumers that do not consume the range table. Actual draw membership
    // is selected by command index in Encode, never from this guard.
    for (const auto& range : slot.queryRanges->ranges()) {
      if (range.scope.slot) {
        slot.occlusionScope = {slot.queryRanges, slot.queryRanges->scope(
            slot.queryRanges->identity(), range.scope)};
        break;
      }
    }
  }
  const std::uint64_t residencyNs =
      recordCurrentSlotPublishResidencyUnlocked(q, reason);
  perf::countChunkPublishReason(reason, slot.commandCount());
  if (reason == perf::ChunkPublishReason::Present) {
    const auto stats = analyzePresentPrePresentOpportunity(slot);
    if (stats.valid()) {
      perf::countChunkPublishPresentPrePresentOpportunity(
          stats.commandCount, stats.drawRunCount, stats.drawItemCount,
          stats.nonDrawCommandCount, slot.drawPayloadArena.size(), residencyNs,
          stats.presentIsTail);
      perf::countChunkPublishPresentPrePresentOpportunityTail(stats.tailKind,
                                                              stats.drawOnly);
    }
  }
  PerfScope scope(perf::countPrepareSlotForPublishCpuTime);
  if (q.writingSlot_ && slot.commandCount() &&
      slot.commandCount() <= 1024 && !slot.drawRunRecords.empty() &&
      q.slots_[*q.writingSlot_].payload == &slot) {
    const auto buildPrepared = [&] {
      // The queue lock publishes this owner together with the final immutable
      // Slot. No diagnostic workspace can reclaim these bytes during Encode.
      const auto& control = q.slots_[*q.writingSlot_];
      const encoders::PreparedSourceKey key{
          .source = {.id = control.sourceId, .storage = control.storage},
          .sequence = slot.seqId,
          .commandCount = static_cast<std::uint32_t>(slot.commandCount()),
      };
      encoders::PreparedSerialReadsBuilder builder(key);
      {
        PerfScope stageScope(perf::countPrepareSlotResourceMarkCpuTime);
        markSlotResourcesUnlocked(pool, slot, [&](auto ordinal, const auto& command) {
          // Failure affects optional metadata only. Never skip the remaining
          // resource marks or publish a partial owner.
          builder.append(ordinal, command);
        });
      }
      slot.preparedEncodePlan = builder.seal();
    };
    static const bool timePrepared = [] {
      const auto* value = std::getenv("DXMT9_PREPARED_BUILD_TIMING");
      return value && std::strcmp(value, "1") == 0;
    }();
    if (timePrepared && perf::enabled()) {
      // Fused preparation INCLUDING resource marking, never a per-draw clock.
      // Report this scope separately from historical standalone-build timings.
      PerfScope preparedScope(perf::countPreparedSerialBuildTime);
      buildPrepared();
    } else {
      buildPrepared();
    }
  } else {
    PerfScope stageScope(perf::countPrepareSlotResourceMarkCpuTime);
    markSlotResourcesUnlocked(pool, slot, [](auto, const auto&) {});
  }
  if (supply::preparedObserveEnabled()) observePreparedSlot(q, pool, slot);
}

// R-BACK-2.104 empty-slot storage provisioning.
//
// `DXMT9_DIRECT_SLOT_HEADROOM_BYTES` is a decimal byte count and nothing else.
// Exactly `0` disables provisioning and restores byte-identical exact-fit
// reservation. A malformed value (a sign, whitespace, trailing characters, an
// out-of-range magnitude) keeps the disabled default rather than silently
// meaning something: `strtoull` wraps `-1` to `SIZE_MAX`, which is not a
// contract this knob offers. A positive value below one draw's price would
// make the byte ceiling zero -- neither the documented enabled behaviour nor
// the documented `0` rollback -- so it clamps up to
// `kDirectSlotMinHeadroomBytes` with one
// bounded warn.
struct DirectSlotHeadroomResolution {
  std::size_t maxBytes = 0;
  bool clamped = false;
  bool rejected = false;
};

DirectSlotHeadroomResolution resolveDirectSlotHeadroomBytes(
    const char* env) noexcept {
  DirectSlotHeadroomResolution result{};
  if (!env || env[0] == '\0') {
    return result;
  }
  // Digits only: no sign, no leading whitespace, no trailing characters.
  for (const char* c = env; *c != '\0'; ++c) {
    if (*c < '0' || *c > '9') {
      result.rejected = true;
      return result;
    }
  }
  errno = 0;
  char* end = nullptr;
  const auto parsed = std::strtoull(env, &end, 10);
  if (end == env || *end != '\0' || errno == ERANGE ||
      parsed > std::numeric_limits<std::size_t>::max()) {
    result.rejected = true;
    return result;
  }
  const auto value = static_cast<std::size_t>(parsed);
  if (value == 0) {
    result.maxBytes = 0;  // the explicit rollback lane
    return result;
  }
  if (value < core::kDirectSlotMinHeadroomBytes) {
    result.maxBytes = core::kDirectSlotMinHeadroomBytes;
    result.clamped = true;
    return result;
  }
  result.maxBytes = value;
  return result;
}

struct DirectSlotProvisionPolicy {
  core::DirectSlotProvisionBudget budget{};
  std::uint64_t aggregateBytes = 0;
};

const DirectSlotProvisionPolicy& directSlotProvisionPolicy() {
  static const DirectSlotProvisionPolicy policy = [] {
    const auto perPayload = resolveDirectSlotHeadroomBytes(
        std::getenv("DXMT9_DIRECT_SLOT_HEADROOM_BYTES"));
    const auto aggregate = resolveDirectSlotHeadroomBytes(
        std::getenv("DXMT9_DIRECT_SLOT_AGGREGATE_HEADROOM_BYTES"));
    if (perPayload.rejected) {
      dxmt9::util::logf(
          dxmt9::util::LogLevel::Warn, "dxmt9-queue",
          "DXMT9_DIRECT_SLOT_HEADROOM_BYTES is not a decimal byte count; "
          "using the disabled default %zu",
          perPayload.maxBytes);
    } else if (perPayload.clamped) {
      dxmt9::util::logf(
          dxmt9::util::LogLevel::Warn, "dxmt9-queue",
          "DXMT9_DIRECT_SLOT_HEADROOM_BYTES raised to %zu (one draw costs "
          "%zu bytes plus coordinator floors; use 0 for the exact-fit "
          "rollback lane)",
          perPayload.maxBytes, core::kDirectSlotWorstCaseBytesPerDraw);
    }
    if (aggregate.rejected) {
      dxmt9::util::logf(
          dxmt9::util::LogLevel::Warn, "dxmt9-queue",
          "DXMT9_DIRECT_SLOT_AGGREGATE_HEADROOM_BYTES is not a decimal byte "
          "count; disabling direct-slot provisioning");
    }
    DirectSlotProvisionPolicy value{};
    if (!perPayload.rejected && !aggregate.rejected &&
        perPayload.maxBytes != 0 && aggregate.maxBytes != 0) {
      value.budget.maxBytes = perPayload.maxBytes;
      value.aggregateBytes = aggregate.maxBytes;
    } else if (perPayload.maxBytes != 0) {
      dxmt9::util::logf(
          dxmt9::util::LogLevel::Warn, "dxmt9-queue",
          "positive DXMT9_DIRECT_SLOT_HEADROOM_BYTES requires an explicit "
          "positive DXMT9_DIRECT_SLOT_AGGREGATE_HEADROOM_BYTES; using exact "
          "fit");
    }
    return value;
  }();
  return policy;
}

bool maybeCommitDrawChunkUnlocked(
    CommandQueue& q,
    resources::Pool& pool,
    std::unique_lock<std::mutex>& lock) {
  const std::size_t limit = drawChunkCommandLimit();
  if (limit == 0 || !q.writingSlot_) {
    return false;
  }
  if (currentSlotUnlocked(q).commandCount() < limit) {
    return false;
  }
  const bool committed = q.queueLifecycle_.commitCurrentChunk(
      lock, kMaxQueuedChunks, [&q, &pool](core::ChunkSlot& slot) {
        prepareSlotForPublish(q, pool, slot,
                              perf::ChunkPublishReason::DrawLimit);
      });
  if (committed && q.skipDrawResourceMarking_) {
    q.forceDrawResourceMarkingAfterSplit_ = true;
  }
  return committed;
}

}  // namespace

void CommandQueue::setSkipDrawResourceMarking(bool skip) {
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "set_skip_draw_resource_marking");
  skipDrawResourceMarking_ = skip;
  forceDrawResourceMarkingAfterSplit_ = false;
}

void CommandQueue::noteCommitChunkEntryForCompletionGap() {
  queueLifecycle_.recordCompletionWaitCommitChunkEntry();
  queueLifecycle_.recordNoEnqueueWaitGapToCommitChunkEntry();
}

core::metalqueue::CpuReadySupplyObservationToken
CommandQueue::noteCpuReadySupplyReplayEntry(
    core::CpuReadyTape::PayloadKind sourceClass) {
  return queueLifecycle_.recordCpuReadySupplyReplayEntry(
      sourceClass, {}, {}, std::numeric_limits<std::uint32_t>::max(), 0u);
}

void CommandQueue::cancelCpuReadySupplyReplayEntry(
    core::CpuReadyTape::PayloadKind sourceClass,
    core::metalqueue::CpuReadySupplyObservationToken attemptToken) {
  queueLifecycle_.cancelCpuReadySupplyReplayEntry(sourceClass, attemptToken);
}

void CommandQueue::noteCommitChunkReplayStartForCompletionGap(
    const core::metalqueue::NoEnqueueCommitChunkRecordShape* shape) {
  queueLifecycle_.recordCompletionWaitCommitChunkReplayStart();
  queueLifecycle_.recordNoEnqueueWaitGapToCommitChunkReplayStart(shape);
}

void CommandQueue::noteCommitChunkReplayEndForCompletionGap(
    std::uint64_t replayNanoseconds, bool replaySucceeded) {
  queueLifecycle_.recordCompletionWaitCommitChunkReplayEnd(replayNanoseconds);
  queueLifecycle_.recordNoEnqueueWaitGapToCommitChunkReplayEnd(
      replaySucceeded);
}

void CommandQueue::noteCommitChunkRecordShapeForCompletionGap(
    const core::metalqueue::NoEnqueueCommitChunkRecordShape& shape) {
  queueLifecycle_.recordNoEnqueueCommitChunkRecordShapeBeforePublish(shape);
}

namespace {
// Splits the queue-side mark call's cost into "waiting for the queue mutex"
// and "marking". The distinction decides what the remaining commit_chunk
// cost IS: the body below is a short loop over unique handles, so if the
// ~19us this call costs per commit (state-churn-encode-append-decomposition.06)
// is the acquire, the producer is contending with the encode thread rather
// than doing work, and that is a different problem with a different fix.
// Same env gate as the other commit_chunk phases (PE-side
// commitChunkPhaseSplitEnabled() in device_c_chunk_replay.cpp); resolved once
// per TU since the two live on opposite sides of the PE/unix boundary.
bool markChunkPhaseSplitEnabled() {
  static const bool enabled = [] {
    const char* env = std::getenv("DXMT9_PERF_COMMIT_CHUNK_PHASE_SPLIT");
    return env && env[0] != '\0' && env[0] != '0';
  }();
  return enabled;
}
}  // namespace

void CommandQueue::markChunkResources(std::span<const core::ChunkHandleEntry> entries) {
  if (entries.empty()) {
    return;
  }
  // T2a — the stamp loop runs on the pool's documented arena-stamp exception
  // (`dxmt9_resource_pool.hpp`): `mark*Use` reaches only HandleArena-locked
  // slot metadata, so `CommandQueue::mutex_` is not what protects it. Safety
  // rests on the pin-ordering premise instead — the PE recorder retainer holds
  // a unix reference on every resource this chunk names for the whole of
  // `commit_chunk`, so none of them can be `destroyPending`, so none can be
  // reclaimed mid-mark. TLA+: ProducerMarkReclaim!StampMark under
  // `PinDiscipline = "Enforced"`.
  //
  // Single seqId snapshot for the whole bulk-mark — the importer is about to
  // emit Draw* records onto the same chunk, so all resources get pinned to the
  // chunk's nextSeqId together.
  const std::uint64_t markTicket = seqIdForMark(*this, 0);
  markChunkResourcesWithExactSeq(pool_, entries, markTicket);

  const bool phaseSplit = markChunkPhaseSplitEnabled();
  const auto lockWaitStart = phaseSplit ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "mark_chunk_resources");
  if (phaseSplit) {
    perf::countCommitChunkPhaseMarkLockCpuTime(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - lockWaitStart).count()));
  }
  // All that is left under the mutex is the frozen-ticket re-read; the
  // re-stamp itself is the rare branch. See restampIfTicketAdvancedLocked.
  (void)restampIfTicketAdvancedLocked(
      *this, markTicket, [this, entries](std::uint64_t frozenTicket) {
        markChunkResourcesWithExactSeq(pool_, entries, frozenTicket);
      });
}

core::ChunkBufferBindingCaptureResult
CommandQueue::markChunkResourcesAndCaptureBufferBindings(
    std::span<const core::ChunkHandleEntry> entries,
    std::vector<core::ChunkBufferBindingSnapshot>& snapshots) {
  snapshots.clear();
  snapshots.reserve(entries.size());
  if (entries.empty()) {
    return core::ChunkBufferBindingCaptureResult::Complete;
  }
  // T2a + T2b — this is the default (non-legacy) path most commits actually
  // take, and NEITHER of its two loops runs under `CommandQueue::mutex_` any
  // more. The stamp loop rides the pool's arena-stamp exception for the reason
  // spelled out in markChunkResources above. The binding capture rides the
  // same arena-lock clause: its read-set is protected by the buffer arena's
  // shared lock, and the only cross-actor obligation left — that the record
  // still exists — is discharged by the retainer pin, not by this mutex.
  // TLA+: ProducerMarkReclaim!CaptureRead, obligation
  // `NoCaptureAfterFree`, counterexample
  // `ProducerMarkReclaim.capture.counterexample.cfg`.
  //
  // Order is stamps-before-capture, not capture-before-stamps, and the
  // acquire below is placed to keep that literally true of BOTH stampings.
  // `markStampUpper` is a monotone max, so an early stamp can only be too LOW,
  // which is exactly what the frozen-ticket re-stamp under the lock repairs.
  // An early capture has no such repair: it would publish a backing snapshot
  // for a record whose watermark the commit has not raised yet. TLA+:
  // ProducerMarkReclaim!StampsPrecedeCapture.
  //
  // The capture needs NO re-stamp analog. It is a value copy of
  // producer-written fields; nothing it reads derives from the seq ticket and
  // nothing downstream compares the snapshot against `commitSeqId`, so there
  // is no quantity a concurrent `SlotAdvance` could make stale. The ticket
  // protocol below exists solely for the stamps.
  const std::uint64_t markTicket = seqIdForMark(*this, 0);
  markChunkResourcesWithExactSeq(pool_, entries, markTicket);

  {
    // The ONLY thing still inside the hold is the frozen-ticket re-read (one
    // acquire load) plus the rare re-stamp. The capture loop that used to run
    // here — 164 buffer probes per commit on GT2 — is now outside it. The
    // probe site keeps its name so the `DXMT9_PERF_QUEUE_MUTEX_SPLIT` row
    // stays comparable across the change; its HOLD time is what moved, not
    // its acquire count.
    //
    // Why the acquire itself stays: `seqIdForMark` READS `nextSeqId_`, it does
    // not reserve it, so the producer does not in fact own the seq its chunk
    // publishes under the way ProducerMarkReclaim!BeginMark models it. Until
    // the ticket is genuinely reserved, the re-stamp is the insurance that
    // makes the model's stronger premise safe to rely on. See gap.md.
    //
    // See markChunkResources above: same env-gated acquire/marking split,
    // which previously left commit_chunk_phase_mark_lock_cpu_ms at 0 on every
    // run.
    const bool phaseSplit = markChunkPhaseSplitEnabled();
    const auto lockWaitStart = phaseSplit ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    std::uint64_t waitAttempt = 0;
    if (supply::enabled()) {
      waitAttempt = supply::nextWaitAttempt();
      supply::record(supply::Event::MarkTicketWaitBegin, &mutex_,
                     waitAttempt, markTicket);
    }
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    if (waitAttempt) {
      supply::record(supply::Event::MarkTicketWaitEnd, &mutex_,
                     waitAttempt, markTicket);
    }
    QueueMutexProbeScope qmxScope(
        qmxBegin, &mutex_, "mark_chunk_resources_and_capture_buffer_bindings");
    if (phaseSplit) {
      perf::countCommitChunkPhaseMarkLockCpuTime(static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - lockWaitStart).count()));
    }
    (void)restampIfTicketAdvancedLocked(
        *this, markTicket, [this, entries](std::uint64_t frozenTicket) {
          markChunkResourcesWithExactSeq(pool_, entries, frozenTicket);
        });
    if (waitAttempt) {
      supply::record(supply::Event::MarkTicketHoldEnd, &mutex_,
                     waitAttempt, markTicket);
    }
  }

  return pool_.captureChunkBufferBindings(entries, snapshots);
}

core::ChunkBufferBindingCaptureResult
CommandQueue::captureChunkBufferBindings(
    std::span<const core::ChunkHandleEntry> entries,
    std::vector<core::ChunkBufferBindingSnapshot>& snapshots) {
  snapshots.clear();
  snapshots.reserve(entries.size());
  if (entries.empty()) {
    return core::ChunkBufferBindingCaptureResult::Complete;
  }
  // T2b — capture-only ingress, independent of CpuReadyTape planning.
  // Stamps are deferred to Replay. It took `mutex_` for nothing but the
  // capture loop, so with T2b the acquire disappears entirely rather than
  // shrinking: the `capture_chunk_buffer_bindings`
  // `DXMT9_PERF_QUEUE_MUTEX_SPLIT` row is expected to go to zero acquires.
  // The same retainer-pin and arena-lock obligations as the combined path
  // above apply — see `Pool::captureChunkBufferBindings`.
  //
  // Note this lane's ordering is NOT stamps-before-capture: it captures
  // without marking at all, because `resourcesMarkedBeforeReplay` is false
  // and Replay establishes final-use protection before releasing raw owners.
  // Direct publication uses its ticket; compatibility keeps its mark/repair
  // protocol. Mutation visibility fences remain separate obligations.
  return pool_.captureChunkBufferBindings(entries, snapshots);
}

void CommandQueue::submitDrawRun(core::CanonicalDrawState state,
                                 const core::DrawUniformPayload& uniforms,
                                 std::span<const core::DrawParam> draws,
                                 std::span<const core::DrawParamPayloadView> payloads) {
  core::DrawRunBatchEntry entry{
      .state = &state, .uniforms = &uniforms, .draws = draws,
      .payloads = payloads};
  (void)submitDrawRunBatch(
      std::span<const core::DrawRunBatchEntry>(&entry, 1u));
}

bool CommandQueue::submitDrawRunBatch(
    std::span<const core::DrawRunBatchEntry> entries) {
  if (entries.empty()) {
    // Preserve the old ingress contract: an unsupported draw-run call still
    // rejects an active Direct destination even when its span is empty.
    if (activeDirectChunkSlotBuild_.load(std::memory_order_acquire)) {
      (void)appendActiveDirectChunkSlot(
          [](DirectChunkSlotBuildContext&,
             core::TransactionalChunkSlotAssembler&) noexcept {
            return false;
          });
    }
    return !activeDirectChunkSlotBuild_.load(std::memory_order_acquire);
  }
  if (activeDirectChunkSlotBuild_.load(std::memory_order_acquire)) {
    (void)appendActiveDirectChunkSlot(
        [](DirectChunkSlotBuildContext&,
           core::TransactionalChunkSlotAssembler&) noexcept {
          return false;
        });
    return false;
  }
  std::size_t drawCount = 0;
  std::size_t inputRunCount = 0;
  for (const auto& entry : entries) {
    if (!entry.valid()) continue;
    if (drawCount > std::numeric_limits<std::size_t>::max() -
                       entry.draws.size()) {
      return false;
    }
    drawCount += entry.draws.size();
    ++inputRunCount;
  }
  if (drawCount == 0) return true;
  for (std::size_t i = 0; i < drawCount; ++i) perf::countSubmitDraw();
  PerfScope scope(perf::countSubmitDrawCpuTime);

  // An active Arena owns a private destination and must retain its existing
  // append path. It is never mixed with the ordinary compatibility batch.
  if (activeArenaBuild_.load(std::memory_order_acquire)) {
    bool handled = false;
    for (const auto& entry : entries) {
      if (!entry.valid()) continue;
      const auto result = appendActiveArenaDrawRun(
          *entry.state, *entry.uniforms, entry.draws, entry.payloads);
      if (result == ActiveArenaAppendResult::Inactive) {
        // Ownership must not change halfway through one batch. A mixed
        // destination would either duplicate or silently drop a prefix.
        if (handled) {
          arenaBuildPoisoned_.store(true, std::memory_order_release);
          return false;
        }
        break;
      }
      handled = true;
      if (result == ActiveArenaAppendResult::Failed) return false;
    }
    if (handled) return true;
  }
  // Counts ordinary queue-batch transactions only; the Arena-owned path
  // returns above before acquiring this compatibility-batch mutex.
  perf::countSubmitDrawRunBatchCall();
  append_diag::Scope appendBatchObservation(append_diag::Phase::Batch);
  perf::countSubmitDrawRunBatchInputRuns(inputRunCount);
  auto& scratch = drawSubmitScratch();
  ScopedDrawSubmitScratchUse scratchUse(scratch);
  scratch.bindingSnapshots.reserve(drawCount);
  scratch.snapshotPayloads.reserve(drawCount);
  // Per-draw-run hot entry. Heap-allocation invariant per
  // codebase_conventions.rules.md; debug-only guard, no-op unless
  // DXMT_DEBUG_NO_PER_DRAW_ALLOC=1 build flag and env are both set.
  DXMT_DEBUG_NO_HEAP_ALLOC_SCOPE("submitDrawRun");
  // R-BACK-SYNC-3: entries/payloads are immutable caller-owned borrows for
  // this synchronous call. No live backing, slot or sequence is read here.
  scratch.preparedEntries.clear();
  scratch.preparedEntries.reserve(entries.size());
  scratch.preparedPairCompatible.clear();
  scratch.preparedPairCompatible.reserve(entries.size());
  const core::DrawRunBatchEntry* previous = nullptr;
  for (const auto& source : entries) {
    if (!source.valid()) return false;
    PerfScope stageScope(perf::countSubmitDrawRunPayloadBytesCpuTime);
    scratch.preparedEntries.push_back({
        .entry = source,
        .payloadBytes = drawRunPayloadBytes(source.draws, source.payloads),
    });
    scratch.preparedPairCompatible.push_back(
        previous && core::drawStatesCompatibleForDrawRunBatch(
                        previous->state->hot, source.state->hot) &&
        core::shaderLayoutsCompatibleForDrawRunBatch(
            previous->state->shaderLayout, source.state->shaderLayout));
    previous = &source;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold: `lock` is handed by reference to ensureWritingSlotUnlocked /
  // maybeCommitDrawPayloadArenaUnlocked / maybeCommitDrawChunkUnlocked
  // below, which may unlock/relock it (via QueueLifecycleController, a
  // different file) an unbounded number of times before returning, so a
  // single "hold" duration would not be meaningful. Only the acquire-wait
  // for this initial lock is recorded.
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "submit_draw_run", /*skipHold=*/true);
  if (!preparedDrawBatchDestinationAvailable(
          stop_, activeArenaBuild_.load(std::memory_order_acquire),
          activeDirectChunkSlotBuild_.load(std::memory_order_acquire))) {
    return false;
  }
  for (std::size_t sourceIndex = 0; sourceIndex < entries.size(); ++sourceIndex) {
    const auto& source = entries[sourceIndex];
    if (!source.valid()) return false;
    std::span<const core::DrawParamPayloadView> effectivePayloads{};
    const std::size_t bindingSnapshotsBefore = scratch.bindingSnapshots.size();
    {
      PerfScope stageScope(perf::countSubmitDrawRunBindingSnapshotCpuTime);
      QueueMutexSegmentScope segment("compat_batch/binding_snapshot", &mutex_);
      effectivePayloads = snapshotDrawRunBindingPayloads(
          pool_, source.state->hot, source.draws, source.payloads,
          scratch.bindingSnapshots, scratch.snapshotPayloads,
          /*appendToScratch=*/true);
    }
    const std::size_t bindingSnapshotsAfter = scratch.bindingSnapshots.size();
    // Capture fills only previously empty snapshot fields. User vertex, index,
    // override and already-captured snapshot extents are unchanged, so the
    // exact final count is the prepared count plus this O(1) delta. The helper
    // preserves the initial overflow sentinel fail-closed.
    const std::size_t payloadBytes =
        detail::drawRunPayloadBytesAfterBindingSnapshotCapture(
            scratch.preparedEntries[sourceIndex].payloadBytes,
            bindingSnapshotsBefore, bindingSnapshotsAfter);
    const DrawSubmitScratch::PreparedEntry prepared{
        .entry = {.state = source.state,
                  .uniforms = source.uniforms,
                  .draws = source.draws,
                  .payloads = effectivePayloads},
        .payloadBytes = payloadBytes,
    };
    scratch.preparedEntries[sourceIndex] = prepared;
  }

  bool compatibleRunOpen = false;
  std::size_t segmentStart = 0;
  while (segmentStart < scratch.preparedEntries.size()) {
    {
      PerfScope stageScope(perf::countSubmitDrawRunSlotPrepareCpuTime);
      ensureWritingSlotUnlocked(*this, lock);
      if (stop_) return false;
    }
    auto& slot = currentSlotUnlocked(*this);
    std::size_t segmentEnd = segmentStart;
    std::size_t segmentDraws = 0;
    std::size_t segmentPayloadBytes = 0;
    std::size_t segmentRuns = 0;
    scratch.segmentExtends.clear();
    scratch.segmentExtends.reserve(scratch.preparedEntries.size() - segmentStart);
    while (segmentEnd < scratch.preparedEntries.size()) {
      const auto& prepared = scratch.preparedEntries[segmentEnd];
      const auto& entry = prepared.entry;
      const bool extends = segmentEnd == segmentStart
          ? compatibleRunOpen && slot.lastDrawRunCompatible(*entry.state)
          : scratch.preparedPairCompatible[segmentEnd];
      if (segmentDraws > std::numeric_limits<std::size_t>::max() -
                             entry.draws.size() ||
          segmentPayloadBytes > std::numeric_limits<std::size_t>::max() -
                                    prepared.payloadBytes) {
        return false;
      }
      const auto nextDraws = segmentDraws + entry.draws.size();
      const auto nextPayloadBytes = segmentPayloadBytes + prepared.payloadBytes;
      const auto nextRuns = segmentRuns + (extends ? 0u : 1u);
      const auto commandLimit = drawChunkCommandLimit();
      const auto payloadLimit = drawPayloadArenaLimitBytes();
      if ((commandLimit != 0 &&
           (nextRuns > commandLimit ||
            slot.commandCount() > commandLimit - nextRuns)) ||
          (payloadLimit != 0 &&
           (nextPayloadBytes > payloadLimit ||
            slot.drawPayloadArena.size() > payloadLimit - nextPayloadBytes)) ||
          !slot.canAppendDrawRunBatch(
              nextDraws, nextPayloadBytes, segmentEnd - segmentStart + 1u,
              /*appendState=*/false) ||
          !core::detail::chunkSlotCanAppendU32Range(
              slot.commandHeaders.size(), nextRuns) ||
          !core::detail::chunkSlotCanAppendU32Range(
              slot.drawRunRecords.size(), nextRuns) ||
          !core::detail::chunkSlotCanAppendU32Range(
              slot.drawPsoSubviews.size(), nextRuns) ||
          !core::detail::chunkSlotCanAppendU32Range(
              slot.drawHotStates.size(), nextRuns) ||
          !core::detail::chunkSlotCanAppendU32Range(
              slot.drawShaderLayouts.size(), nextRuns) ||
          !core::detail::chunkSlotCanAppendU32Range(
              slot.drawDebugSnapshots.size(), nextRuns)) {
        break;
      }
      segmentDraws = nextDraws;
      segmentPayloadBytes = nextPayloadBytes;
      segmentRuns = nextRuns;
      scratch.segmentExtends.push_back(extends);
      ++segmentEnd;
    }
    if (segmentEnd == segmentStart) {
      if (slot.commandsEmpty()) return false;
      const auto& blocked = scratch.preparedEntries[segmentStart];
      const auto payloadLimit = drawPayloadArenaLimitBytes();
      const bool payloadBlocked =
          payloadLimit != 0 &&
          (blocked.payloadBytes > payloadLimit ||
           slot.drawPayloadArena.size() >
               payloadLimit - std::min(payloadLimit, blocked.payloadBytes));
      const bool committed = queueLifecycle_.commitCurrentChunk(
          lock, kMaxQueuedChunks, [this, payloadBlocked](core::ChunkSlot& publishSlot) {
            prepareSlotForPublish(*this, pool_, publishSlot,
                                  payloadBlocked
                                      ? perf::ChunkPublishReason::PayloadLimit
                                      : perf::ChunkPublishReason::DrawLimit);
          });
      if (!committed) return false;
      if (payloadBlocked && skipDrawResourceMarking_) {
        forceDrawResourceMarkingAfterSplit_ = true;
      }
      compatibleRunOpen = false;
      continue;
    }

    const bool batchAppended = queueLifecycle_.mutateWritingPayload(slot, [&] {
      QueueMutexSegmentScope batchSegment("compat_batch/reserve_mark_append", &mutex_);
      if (!slot.reserveDrawRunBatchStorage(
              segmentDraws, segmentPayloadBytes, segmentRuns,
              segmentEnd - segmentStart, /*appendState=*/segmentRuns != 0u)) {
        return false;
      }
      perf::countSubmitDrawRunBatchSegment();

      {
        PerfScope stageScope(perf::countSubmitDrawRunResourceMarkCpuTime);
        QueueMutexSegmentScope segment("compat_batch/resource_mark", &mutex_);
        const std::uint64_t seqId = seqIdForMark(*this, 0);
        scratch.segmentBufferHandles.clear();
        scratch.segmentTextureHandles.clear();
        scratch.segmentSurfaceHandles.clear();
        scratch.segmentBufferHandles.reserve(
            (segmentEnd - segmentStart) * (core::kMaxStreams + 1u));
        scratch.segmentTextureHandles.reserve(
            (segmentEnd - segmentStart) * core::kMaxTextureStages);
        scratch.segmentSurfaceHandles.reserve(
            (segmentEnd - segmentStart) * (core::kMaxRenderTargets + 1u));
        CapturedBufferMarkBatch capturedBatch(pool_, seqId);
        for (std::size_t i = segmentStart; i < segmentEnd; ++i) {
          const auto& entry = scratch.preparedEntries[i].entry;
          const bool extends = scratch.segmentExtends[i - segmentStart];
          markDrawBindingSnapshotResources(entry.payloads, seqId,
                                           capturedBatch);
          if (!skipDrawResourceMarking_ || forceDrawResourceMarkingAfterSplit_) {
            if (!extends) {
              const auto& hot = entry.state->hot;
              if (hot.indexBuffer) scratch.segmentBufferHandles.push_back(hot.indexBuffer);
              for (const auto handle : hot.streamBuffers) {
                if (handle) scratch.segmentBufferHandles.push_back(handle);
              }
              for (const auto handle : hot.textures) {
                if (handle) scratch.segmentTextureHandles.push_back(handle);
              }
              for (const auto& attachment : hot.colorAttachments) {
                if (attachment.handle) scratch.segmentSurfaceHandles.push_back(attachment.handle);
              }
              if (hot.depthStencil.handle) {
                scratch.segmentSurfaceHandles.push_back(hot.depthStencil.handle);
              }
            }
            // The override marker can select the current backing. Drain all
            // captured stamps before entering that reference effect boundary.
            capturedBatch.flush();
            markDrawBindingOverrideResources(pool_, entry.payloads, seqId);
          }
        }
        capturedBatch.flush();
        if (!skipDrawResourceMarking_ || forceDrawResourceMarkingAfterSplit_) {
          const auto dedup = [](std::vector<core::Handle>& values) {
            std::sort(values.begin(), values.end(),
                      [](const core::Handle a, const core::Handle b) {
                        return a.value < b.value;
                      });
            values.erase(std::unique(values.begin(), values.end(),
                                     [](const core::Handle a, const core::Handle b) {
                                       return a.value == b.value;
                                     }),
                         values.end());
          };
          dedup(scratch.segmentBufferHandles);
          dedup(scratch.segmentTextureHandles);
          dedup(scratch.segmentSurfaceHandles);
          // These are the unique buffer/texture/surface handles passed to the
          // batch marker after per-segment deduplication. Per-draw snapshot and
          // override marks are intentionally outside this denominator.
          perf::countSubmitDrawRunBatchResourceMarkUniqueEntries(
              static_cast<std::uint64_t>(scratch.segmentBufferHandles.size()) +
              static_cast<std::uint64_t>(scratch.segmentTextureHandles.size()) +
              static_cast<std::uint64_t>(scratch.segmentSurfaceHandles.size()));
          if (resourceMarkOverlapObserverEnabled()) {
            for (const auto handle : scratch.segmentBufferHandles) {
              recordResourceMarkObservation(
                  resources::ResourceMarkObservationPhase::Ingress, seqId,
                  core::ChunkHandleEntry{
                      .kind = core::ChunkHandleKind::Buffer,
                      .handle = handle,
                  });
            }
            for (const auto handle : scratch.segmentTextureHandles) {
              recordResourceMarkObservation(
                  resources::ResourceMarkObservationPhase::Ingress, seqId,
                  core::ChunkHandleEntry{
                      .kind = core::ChunkHandleKind::Texture,
                      .handle = handle,
                  });
            }
            for (const auto handle : scratch.segmentSurfaceHandles) {
              recordResourceMarkObservation(
                  resources::ResourceMarkObservationPhase::Ingress, seqId,
                  core::ChunkHandleEntry{
                      .kind = core::ChunkHandleKind::Surface,
                      .handle = handle,
                  });
            }
          }
          pool_.markBufferUsesBatch(scratch.segmentBufferHandles, seqId);
          pool_.markTextureUsesBatch(scratch.segmentTextureHandles, seqId);
          pool_.markSurfaceUsesBatch(scratch.segmentSurfaceHandles, seqId);
        }
      }
      {
        PerfScope stageScope(perf::countSubmitDrawRunAppendCpuTime);
        QueueMutexSegmentScope segment("compat_batch/append", &mutex_);
        DXMT_ASSERT_OWNED_BY_OR_LOCKED(writingSlotOwnership_, lock.owns_lock());
        for (std::size_t i = segmentStart; i < segmentEnd; ++i) {
          const auto& entry = scratch.preparedEntries[i].entry;
          // Preflight derived this witness against the same Writing slot while
          // this mutex remained held. No command or split can interpose within
          // the reserved segment, so re-running the topology/state comparison
          // here would be redundant work rather than a stronger proof.
          const bool extends = scratch.segmentExtends[i - segmentStart];
          noteCurrentSlotCommandAppendStartedUnlocked(*this);
          auto& destination = currentSlotUnlocked(*this);
          const auto appendRanged = [&] {
            if (!finishQueryRangePrefix(*this, destination)) return false;
            static const query::OcclusionScope empty{};
            return render::appendQueryRangeDraw(*destination.queryRanges,
                destination.queryRanges->identity(), destination,
                occlusionScope_ ? *occlusionScope_ : empty, *entry.state,
                *entry.uniforms, entry.draws, entry.payloads)
                    == render::QueryRangeStatus::Accepted;
          };
          const bool appended = !extends && destination.queryRanges
              ? appendRanged() : extends
              ? currentSlotUnlocked(*this).appendCompatibleDrawRunEntryUnchecked(
                    *entry.state, *entry.uniforms, entry.draws, entry.payloads,
                    {}, /*alreadyReserved=*/true,
                    scratch.preparedEntries[i].payloadBytes)
              : currentSlotUnlocked(*this).appendDrawRun(
                    *entry.state, *entry.uniforms, entry.draws, entry.payloads,
                    {}, /*stampUniformHandle=*/true,
                    /*alreadyReserved=*/true,
                    scratch.preparedEntries[i].payloadBytes);
          if (!appended) {
            // A segment is preflighted and reserved before its first semantic
            // write. Failure here therefore means an internal witness drift,
            // and an earlier entry may already be resident in the Writing slot.
            // Stop the queue so that partial state can never be published.
            requestSchedulingStopLocked();
            return false;
          }
          if (!extends) perf::countSubmitDrawRunBatchEmittedRun();
          compatibleRunOpen = true;
          currentBackBuffer_ = entry.state->hot.colorAttachments[0].handle;
        }
      }
      return true;
    });
    if (!batchAppended) return false;
    {
      PerfScope stageScope(perf::countSubmitDrawRunChunkCommitCpuTime);
      if (maybeCommitDrawChunkUnlocked(*this, pool_, lock)) {
        compatibleRunOpen = false;
      }
    }
    segmentStart = segmentEnd;
  }
  return !stop_;
}


CommandQueue::CpuReadyArenaBuildLease::~CpuReadyArenaBuildLease() {
  abort();
}

CommandQueue::CpuReadyArenaFailureSnapshot
CommandQueue::peekCpuReadyArenaFailure() noexcept {
  std::lock_guard lock(mutex_);
  return lastCpuReadyArenaFailure_;
}

CommandQueue::CpuReadyArenaFailureSnapshot
CommandQueue::takeCpuReadyArenaFailure() noexcept {
  std::lock_guard lock(mutex_);
  const auto failure = lastCpuReadyArenaFailure_;
  lastCpuReadyArenaFailure_ = {};
  return failure;
}

CommandQueue::CpuReadyArenaBeginDiagnostic
CommandQueue::cpuReadyArenaBeginDiagnostic() noexcept {
  std::lock_guard lock(mutex_);
  return {.poisonOrigin = queueLifecycle_.firstPoisonOrigin()};
}

CommandQueue::CpuReadyArenaBuildLease::CpuReadyArenaBuildLease(
    CpuReadyArenaBuildLease&& other) noexcept
    : queue_(other.queue_),
      ticket_(other.ticket_),
      controlIndex_(other.controlIndex_), batch_(other.batch_) {
  other.queue_ = nullptr;
  other.ticket_ = {};
  other.controlIndex_ = std::numeric_limits<std::size_t>::max();
  other.batch_ = false;
}

CommandQueue::CpuReadyArenaBuildLease&
CommandQueue::CpuReadyArenaBuildLease::operator=(
    CpuReadyArenaBuildLease&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  abort();
  queue_ = other.queue_;
  ticket_ = other.ticket_;
  controlIndex_ = other.controlIndex_;
  batch_ = other.batch_;
  other.queue_ = nullptr;
  other.ticket_ = {};
  other.controlIndex_ = std::numeric_limits<std::size_t>::max();
  other.batch_ = false;
  return *this;
}

bool CommandQueue::CpuReadyArenaBuildLease::publish(
    std::span<const core::ChunkHandleEntry> resources,
    CpuReadyCaptureIdentity* captureIdentity) noexcept {
  if (!queue_) {
    return false;
  }
  auto* queue = queue_;
  const auto ticket = ticket_;
  const bool published = batch_
      ? queue->publishCpuReadyArenaBatch(ticket, resources, nullptr) ==
            CpuReadyArenaPublishStatus::Published
      : queue->publishCpuReadyArenaSource(
            ticket, controlIndex_, resources, captureIdentity);
  if (!published) {
    queue_ = nullptr;
    ticket_ = {};
    controlIndex_ = std::numeric_limits<std::size_t>::max();
    batch_ = false;
    return false;
  }
  queue_ = nullptr;
  ticket_ = {};
  controlIndex_ = std::numeric_limits<std::size_t>::max();
  batch_ = false;
  return true;
}

bool CommandQueue::CpuReadyArenaBuildLease::publishBatch(
    std::span<const core::ChunkHandleEntry> resources,
    CpuReadyCaptureIdentityBatch* captureIdentity) noexcept {
  return publishBatchWithStatus(resources, captureIdentity) ==
         CpuReadyArenaPublishStatus::Published;
}

CommandQueue::CpuReadyArenaPublishStatus
CommandQueue::CpuReadyArenaBuildLease::publishBatchWithStatus(
    std::span<const core::ChunkHandleEntry> resources,
    CpuReadyCaptureIdentityBatch* captureIdentity) noexcept {
  if (!queue_ || !batch_) {
    return CpuReadyArenaPublishStatus::FailStopped;
  }
  auto* queue = queue_;
  const auto ticket = ticket_;
  const auto status = queue->publishCpuReadyArenaBatch(
      ticket, resources, captureIdentity);
  queue_ = nullptr;
  ticket_ = {};
  controlIndex_ = std::numeric_limits<std::size_t>::max();
  batch_ = false;
  return status;
}

bool CommandQueue::CpuReadyArenaBuildLease::setCaptureSourceRanges(
    std::span<const std::uint32_t> firstRecords,
    std::span<const std::uint32_t> recordCounts) noexcept {
  if (!queue_ || !batch_ || firstRecords.size() != recordCounts.size()) {
    return false;
  }
  auto* context = queue_->activeArenaBuild_.load(std::memory_order_acquire);
  // Existing callers may arm command anchors before declaring the batch's
  // source ranges; production capture declares ranges first. Both are
  // pre-publication setup states. Declaration remains exactly once and is
  // rejected only after a prior range declaration; command anchors are
  // independently validated against the eventual ranges at publication.
  if (!context || context->reservation.ticket != ticket_ ||
      context->ownerThread != std::this_thread::get_id() ||
      context->captureSourceRangeCount != 0u ||
      firstRecords.size() != context->sourceCount) {
    return false;
  }
  std::uint64_t cursor = 0;
  for (std::size_t i = 0; i < firstRecords.size(); ++i) {
    if (recordCounts[i] == 0u || firstRecords[i] != cursor ||
        cursor > std::numeric_limits<std::uint32_t>::max() - recordCounts[i]) {
      context->noteFailure(CpuReadyArenaFailureClass::CaptureRanges, i, 0u);
      context->failed.store(true, std::memory_order_release);
      return false;
    }
    cursor += recordCounts[i];
  }
  context->captureSourceRangeCount = firstRecords.size();
  for (std::size_t i = 0; i < firstRecords.size(); ++i) {
    context->captureSourceFirstRecords[i] = firstRecords[i];
    context->captureSourceRecordCounts[i] = recordCounts[i];
  }
  context->captureRecordCount = static_cast<std::uint32_t>(cursor);
  return true;
}

bool CommandQueue::CpuReadyArenaBuildLease::abortForFallback() noexcept {
  if (!queue_) {
    return false;
  }
  bool rolledBack = false;
  if (batch_) {
    // A pre-effect retry must release reservations without poisoning the
    // queue; post-effect callers use the default fail-stop abort path.
    rolledBack = queue_->abortCpuReadyArenaBatch(ticket_, false) ==
                 CpuReadyArenaBatchAbortStatus::RolledBack;
  } else {
    queue_->abortCpuReadyArenaSource(ticket_, controlIndex_);
    // A single-source abort is the terminal fail-stop path.  Only a batch
    // lease has the transactional rollback contract needed by recursive
    // pre-effect fallback.
  }
  queue_ = nullptr;
  ticket_ = {};
  controlIndex_ = std::numeric_limits<std::size_t>::max();
  batch_ = false;
  return rolledBack;
}

bool CommandQueue::CpuReadyArenaBuildLease::beginCaptureIdentity(
    std::uint32_t recordCount) noexcept {
  if (!queue_ || recordCount == 0u) {
    return false;
  }
  auto* context = queue_->activeArenaBuild_.load(std::memory_order_acquire);
  // Batch capture predeclares its source ranges before replay so publication
  // can validate the complete event atomically.  That metadata owns the
  // expected record count, but it must not prevent this later call from
  // arming the per-command anchors used while replay builds the sources.
  const bool predeclaredBatchCapture =
      context && context->captureSourceRangeCount != 0u &&
      context->captureRecordCount == recordCount &&
      !context->captureIdentityBegun &&
      context->captureCommandAnchors.empty() &&
      context->captureNextRawRecords.empty();
  if (!context || context->reservation.ticket != ticket_ ||
      context->controlIndex != controlIndex_ ||
      context->ownerThread != std::this_thread::get_id() ||
      (context->captureEnabled() && !predeclaredBatchCapture) ||
      context->failed.load(std::memory_order_acquire)) {
    return false;
  }
  if (queue_->testOnlyForceNextCpuReadyArenaCaptureIdentityBeginFailure_) {
    queue_->testOnlyForceNextCpuReadyArenaCaptureIdentityBeginFailure_ = false;
    return false;
  }
  try {
    context->captureCommandAnchors.reserve(recordCount);
    context->captureNextRawRecords.reserve(recordCount);
  } catch (...) {
    return false;
  }
  context->captureIdentityBegun = true;
  context->captureRecordCount = recordCount;
  return true;
}

bool CommandQueue::CpuReadyArenaBuildLease::captureNextCommandRecord(
    std::uint32_t recordIndex) noexcept {
  const std::array records{recordIndex};
  return captureNextDrawRecords(records);
}

bool CommandQueue::CpuReadyArenaBuildLease::captureNextDrawRecords(
    std::span<const std::uint32_t> recordIndices) noexcept {
  if (!queue_) {
    return false;
  }
  auto* context = queue_->activeArenaBuild_.load(std::memory_order_acquire);
  return context && context->reservation.ticket == ticket_ &&
         context->controlIndex == controlIndex_ &&
         context->ownerThread == std::this_thread::get_id() &&
         context->captureIdentityBegun &&
         !context->failed.load(std::memory_order_acquire) &&
         context->setCaptureNextRawRecords(recordIndices);
}

bool CommandQueue::CpuReadyArenaBuildLease::selectSegment(
    std::size_t segmentIndex) noexcept {
  return queue_ && queue_->selectCpuReadyArenaSegment(
                       ticket_, controlIndex_, segmentIndex);
}

bool CommandQueue::CpuReadyArenaBuildLease::selectSourceSegment(
    std::size_t sourceIndex, std::size_t segmentIndex) noexcept {
  return queue_ && queue_->selectCpuReadyArenaSourceSegment(
                       ticket_, controlIndex_, sourceIndex, segmentIndex);
}

void CommandQueue::CpuReadyArenaBuildLease::abort(bool failStop) noexcept {
  if (!queue_) {
    return;
  }
  if (batch_) {
    queue_->abortCpuReadyArenaBatch(ticket_, failStop);
  } else {
    queue_->abortCpuReadyArenaSource(ticket_, controlIndex_);
  }
  queue_ = nullptr;
  ticket_ = {};
  controlIndex_ = std::numeric_limits<std::size_t>::max();
  batch_ = false;
}

CommandQueue::DirectChunkSlotReplayLease::~DirectChunkSlotReplayLease() {
  settle();
}

CommandQueue::DirectChunkSlotReplayLease::DirectChunkSlotReplayLease(
    DirectChunkSlotReplayLease&& other) noexcept
    : queue_(other.queue_), ticket_(other.ticket_),
      controlIndex_(other.controlIndex_), effectsStarted_(other.effectsStarted_),
      directPayload_(other.directPayload_),
      directAssembler_(other.directAssembler_),
      directContext_(other.directContext_),
      admissionWitness_(std::move(other.admissionWitness_)),
      ownerThread_(other.ownerThread_),
      directRangeAppendLive_(other.directRangeAppendLive_),
      admissionConsumed_(other.admissionConsumed_) {
  if (directRangeAppendLive_) {
    CommandQueue::armDirectReplayDrawAppender(directRangeAppender_, this);
  }
  other.disarm();
}

CommandQueue::DirectChunkSlotReplayLease&
CommandQueue::DirectChunkSlotReplayLease::operator=(
    DirectChunkSlotReplayLease&& other) noexcept {
  if (this == &other) return *this;
  settle();
  queue_ = other.queue_;
  ticket_ = other.ticket_;
  controlIndex_ = other.controlIndex_;
  effectsStarted_ = other.effectsStarted_;
  directPayload_ = other.directPayload_;
  directAssembler_ = other.directAssembler_;
  directContext_ = other.directContext_;
  admissionWitness_.~DirectSpanAdmissionWitness();
  new (&admissionWitness_)
      core::DirectSpanAdmissionWitness(std::move(other.admissionWitness_));
  ownerThread_ = other.ownerThread_;
  directRangeAppendLive_ = other.directRangeAppendLive_;
  admissionConsumed_ = other.admissionConsumed_;
  if (directRangeAppendLive_) {
    CommandQueue::armDirectReplayDrawAppender(directRangeAppender_, this);
  }
  other.disarm();
  return *this;
}

bool CommandQueue::DirectChunkSlotReplayLease::consumeAdmissionWitness()
    noexcept {
  if (admissionConsumed_) {
    return true;
  }
  if (!queue_ || !directPayload_ || !directContext_) {
    return false;
  }
  const auto capacityReceipt = directContext_->capacityReceipt;
  if (directContext_->capacityReceipt.qualified()) {
    const core::CpuReadyTape::SourceRef source{
        .id = ticket_.id, .storage = ticket_.storage};
    const auto payloadIndex = queue_->cpuReadyTape_.compatibilityPayloadIndex(source);
    if (!payloadIndex ||
        *payloadIndex != capacityReceipt.payloadIndex() ||
        *payloadIndex >= queue_->directSlotCapacityLedger_.entries.size()) {
      return false;
    }
    const auto& entry = queue_->directSlotCapacityLedger_.entries[*payloadIndex];
    if (entry.generation != capacityReceipt.generation() ||
        entry.retainedBytes != capacityReceipt.retainedBytes()) {
      return false;
    }
  }
  const core::DirectSpanAdmissionIdentity current{
      .destination = directPayload_,
      .storageAction = directContext_->admittedStorageAction,
      .rotatedBeforeAdmission = directContext_->rotatedBeforeAdmission,
      .capacityReceipt = capacityReceipt,
      .producerInterval = directContext_->producerInterval,
      .capacityEvidence = core::directSpanCapacityEvidence(
          *directPayload_, directContext_->admittedPlan),
      .rawOrdinal = ticket_.rawOrdinal,
      .spanOrdinal = directContext_->spanOrdinal,
      .sourceOrdinal = ticket_.sourceOrdinal,
      .seqId = ticket_.seqId,
      .buildGeneration = ticket_.buildGeneration,
      .sourceGeneration = ticket_.id.generation,
      .storageGeneration = ticket_.storage.generation,
      .sourceIndex = ticket_.id.index,
      .controlIndex = static_cast<std::uint32_t>(controlIndex_),
      .firstPage = ticket_.storage.firstPage,
      .pageCount = ticket_.storage.pageCount,
  };
  admissionConsumed_ = std::move(admissionWitness_).consume(
                           core::DirectSpanAdmissionWitness::FactoryIdentity(
                               queue_),
                           current) ==
      core::DirectSpanAdmissionConsume::Consumed;
  if (admissionConsumed_ && queue_->directLifecycleObservationEnabled_) {
    // The witness consumption is the single serialized admission handoff.
    // Emit the one cold semantic edge here, where admission is real, rather
    // than batching a speculative prefix in begin(). Rejected raws
    // never consume this witness and therefore are not claimed by this
    // admitted-source ledger.
    // beginDirectChunkSlotReplay holds the queue mutex while consuming this
    // witness, so use the lock-held helper for this first projection batch.
    observeLifecycleLocked(queue::DirectSourceAction::AdmitWitness, false);
  }
  return admissionConsumed_;
}

void CommandQueue::DirectChunkSlotReplayLease::emitLifecycleEvent(
    queue::DirectSourceAction action, bool hasPresent) noexcept {
  // Ledger-qualified admissions carry exact aggregate bytes. Exact-fit is an
  // explicit unqualified receipt, so its lifecycle projection carries one
  // indivisible qualitative credit rather than pretending allocator growth
  // observed after admission was pre-priced.
  // `continuation` is the admission's physical-owner bit: a same-raw span
  // and a cross-raw append both share the already-populated payload, while a
  // fresh empty slot (including a bounded rotation) owns the new credit.
  const bool physicalCreditOwner = !directContext_->continuation;
  const auto physicalCredit = directContext_->capacityReceipt.qualified()
      ? directContext_->capacityReceipt.retainedBytes()
      : 1u;
  queue_->queueLifecycle_.observeDirectLifecycleLocked(
      queue::DirectSourceLifecycleEvent{
          .identity = {
              .rawOrdinal = ticket_.rawOrdinal,
              .spanOrdinal = directContext_->spanOrdinal,
              .sourceOrdinal = ticket_.sourceOrdinal,
              .seqId = ticket_.seqId,
              .sourceGeneration = ticket_.id.generation,
              .storageGeneration = ticket_.storage.generation,
              .destinationSlot = static_cast<std::uint32_t>(controlIndex_),
              .sourceIndex = ticket_.id.index,
              .firstPage = ticket_.storage.firstPage,
              .pageCount = ticket_.storage.pageCount,
          },
          .action = action,
          .controlMode = directContext_->controlMode,
          .creditKind = directContext_->capacityReceipt.qualified()
              ? queue::DirectSourceCreditKind::RetainedBytes
              : queue::DirectSourceCreditKind::Qualitative,
          .schemaRevision = core::kDirectChunkSlotSchemaRevision,
          .witnessGeneration = ticket_.buildGeneration,
          .retainedCredit = physicalCreditOwner ? physicalCredit : 0u,
          .physicalCreditOwner = physicalCreditOwner,
          .hasPresent = hasPresent,
      },
      physicalCredit);
}

void CommandQueue::DirectChunkSlotReplayLease::observeLifecycleLocked(
    queue::DirectSourceAction action, bool hasPresent) noexcept {
  if (!queue_ || !directPayload_ || !directContext_) {
    return;
  }
  emitLifecycleEvent(action, hasPresent);
}

void CommandQueue::DirectChunkSlotReplayLease::observeLifecycleEnabled(
    queue::DirectSourceAction action, bool hasPresent) noexcept {
  if (!queue_ || !directPayload_ || !directContext_) {
    return;
  }
  // Replay and queue workers share the direct ledger. Serialize every
  // replay-side projection with queue terminal transitions; the disabled
  // path returned above remains a single cached-bit test with no lock/event.
  std::lock_guard lock(queue_->mutex_);
  observeLifecycleLocked(action, hasPresent);
}

void CommandQueue::DirectChunkSlotReplayLease::disarm() noexcept {
  queue_ = nullptr;
  ticket_ = {};
  controlIndex_ = std::numeric_limits<std::size_t>::max();
  effectsStarted_ = false;
  directPayload_ = nullptr;
  directAssembler_ = nullptr;
  directContext_ = nullptr;
  directRangeAppender_.disarm();
  ownerThread_ = {};
  directRangeAppendLive_ = false;
  admissionConsumed_ = false;
}

CommandQueue::DirectChunkSlotReplayStatus
CommandQueue::DirectChunkSlotReplayLease::commit(
    std::span<const core::ChunkHandleEntry> resources) noexcept {
  if (!queue_) return DirectChunkSlotReplayStatus::FailStopped;
  auto* queue = queue_;
  if (!consumeAdmissionWitness()) {
    (void)queue->abortDirectChunkSlotReplay(ticket_, controlIndex_, true);
    disarm();
    return DirectChunkSlotReplayStatus::FailStopped;
  }
  const auto status = queue->commitDirectChunkSlotReplay(
      ticket_, controlIndex_, resources);
  disarm();
  return status;
}

bool CommandQueue::DirectChunkSlotReplayLease::rollbackPreEffect() noexcept {
  if (!queue_ ||
      !queue::pipelineReplayFailureMayRollback(effectsStarted_)) {
    return false;
  }
  const bool admitted = consumeAdmissionWitness();
  if (admitted && queue_->directLifecycleObservationEnabled_) {
    observeLifecycleEnabled(queue::DirectSourceAction::RollbackPreEffect);
  }
  const bool rolledBack = queue_->abortDirectChunkSlotReplay(
      ticket_, controlIndex_, !admitted);
  disarm();
  return rolledBack;
}

void CommandQueue::DirectChunkSlotReplayLease::settle() noexcept {
  if (!queue_) return;
  const bool admitted = consumeAdmissionWitness();
  const bool failStop = !admitted ||
      !queue::pipelineReplayFailureMayRollback(effectsStarted_);
  if (admitted && queue_->directLifecycleObservationEnabled_) {
    observeLifecycleEnabled(
        failStop ? queue::DirectSourceAction::FailStop
                 : queue::DirectSourceAction::RollbackPreEffect);
  }
  (void)queue_->abortDirectChunkSlotReplay(
      ticket_, controlIndex_, failStop);
  disarm();
}

void CommandQueue::armDirectReplayDrawAppender(
    core::DirectReplayDrawAppendCapability& destination,
    void* state) noexcept {
  destination.arm(state, &CommandQueue::appendDirectChunkSlotDrawBorrowed);
}

CommandQueue::DirectChunkSlotReplayBeginResult
CommandQueue::beginDirectChunkSlotReplay(
    std::uint64_t rawOrdinal,
    const core::SourcePayloadCapacity& capacity,
    std::size_t plannedBytes,
    core::CpuReadyProducerIdentity producerIdentity,
    std::size_t rangeRecordCount,
    std::size_t rangeDrawCount,
    std::uint32_t spanOrdinal,
    bool finalSpan,
    bool allowRotation,
    queue::DirectSourceControlMode controlMode) noexcept {
  // Initial range lane uses the atomic compatibility appender only. Do not
  // allow a Direct continuation to bypass its membership transaction.
  if (query::scopeRangesEnabled()) return {};
  if (rawOrdinal == 0 || plannedBytes == 0 || capacity.commandHeaders == 0 ||
      !producerIdentity.importable() ||
      ((rangeRecordCount == 0) != (rangeDrawCount == 0)) ||
      rangeDrawCount > rangeRecordCount ||
      rangeRecordCount > std::numeric_limits<std::uint32_t>::max() ||
      rangeDrawCount > std::numeric_limits<std::uint32_t>::max()) {
    return {
        .status = DirectChunkSlotReplayStatus::LegacyUnsupported,
        .failureReason = DirectChunkSlotReplayFailureReason::InvalidArguments,
    };
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "begin_direct_chunkslot_replay", /*skipHold=*/true);
  if (stop_ || activeArenaBuild_.load(std::memory_order_acquire) ||
      activeDirectChunkSlotBuild_.load(std::memory_order_acquire) ||
      directChunkSlotBuildContext_) {
    return {
        .status = stop_ ? DirectChunkSlotReplayStatus::FailStopped
                        : DirectChunkSlotReplayStatus::LegacyPreEffectFailure,
        .failureReason = stop_
            ? DirectChunkSlotReplayFailureReason::QueueStopped
            : DirectChunkSlotReplayFailureReason::ActiveBuildConflict,
    };
  }
  // A capacity-rejected continuation must not degrade into ordinary
  // draw-by-draw compatibility replay: that would split one span's draws
  // across two representations. Publish the populated prefix once -- the same
  // boundary the queue already takes on its own draw/payload limits -- and
  // retry the identical exact plan against a fresh empty slot. The retry is
  // bounded to one rotation per begin so a plan larger than an empty slot can
  // ever hold cannot loop, and it happens strictly before any semantic effect
  // of the incoming span.
  std::size_t controlIndex = 0;
  core::SourcePayloadBlock* payload = nullptr;
  bool continuation = false;
  bool rotated = false;
  core::DirectSpanStorageAction admittedStorageAction =
      core::DirectSpanStorageAction::ExactFit;
  core::DirectSpanCapacityReceipt capacityReceipt =
      core::DirectSpanCapacityReceipt::exactFitUnqualified();
  const auto& provisionPolicy = directSlotProvisionPolicy();
  for (;;) {
    ensureWritingSlotUnlocked(*this, lock);
    if (!writingSlot_ || *writingSlot_ >= slots_.size()) {
      return {
          .status = stop_ ? DirectChunkSlotReplayStatus::FailStopped
                          : DirectChunkSlotReplayStatus::LegacyPreEffectFailure,
          .failureReason =
              stop_ ? DirectChunkSlotReplayFailureReason::QueueStopped
                    : DirectChunkSlotReplayFailureReason::WritingSlotUnavailable,
      };
    }
    controlIndex = *writingSlot_;
    auto& control = slots_[controlIndex];
    payload = cpuReadyTape_.resolveForWrite(
        core::CpuReadyPublicationTicket{
            .id = control.sourceId,
            .storage = control.storage,
        });
    if (control.state != core::ChunkSlot::State::Writing ||
        !payload || payload != control.payload) {
      return {
          .status = DirectChunkSlotReplayStatus::FailStopped,
          .failureReason =
              DirectChunkSlotReplayFailureReason::PayloadUnavailable,
      };
    }
    if (payload->commandsEmpty()) {
      continuation = false;
      const core::CpuReadyTape::SourceRef sourceRef{
          .id = control.sourceId, .storage = control.storage};
      // Everything below is gated on the budget, not merely written to be
      // semantically identical when it is off. `compatibilityPayloadIndex` is
      // a tape lookup and `directSlotCapacityLedgerQualifiesReuse` walks all
      // 31 vector capacities; the exact-fit lane's contract is that it does no
      // provisioning work at all, so it must not pay for either.
      const std::optional<std::size_t> payloadIndex =
          provisionPolicy.budget.enabled()
              ? cpuReadyTape_.compatibilityPayloadIndex(sourceRef)
              : std::nullopt;
      // R-BACK-2.105: the ledger entry may only be trusted to describe this
      // payload's current storage when it is identity-qualified. Everything
      // the reducer cannot see about the aggregate transaction is decided
      // here, once, and handed to it as one boolean.
      const bool reuseQualified = payloadIndex &&
          *payloadIndex < directSlotCapacityLedger_.entries.size() &&
          core::directSlotCapacityLedgerQualifiesReuse(
              directSlotCapacityLedger_.entries[*payloadIndex],
              directSlotCapacityLedger_.stagedBytes, *payload);
      if (payload->admissionCapacityReceipt.qualified() &&
          (!payloadIndex || !core::directSlotExactFallbackOwnerValid(
              directSlotCapacityLedger_, *payload, *payloadIndex))) {
        // Neither optional reprovision nor exact fallback may legitimize a
        // stale persisted receipt by observing and replacing it afterwards.
        requestSchedulingStopLocked();
        return {
            .status = DirectChunkSlotReplayStatus::FailStopped,
            .failureReason = DirectChunkSlotReplayFailureReason::StructuralRejected,
        };
      }
      // R-BACK-2.104: the one address-safe moment to give this slot storage
      // headroom. The shared reducer owns the decision; production, the native
      // truth table and the TLA binding all consume it.
      const auto storage = core::directSlotStorageTransition(
          *payload, capacity, provisionPolicy.budget,
          allowRotation && !rotated, reuseQualified);
      switch (storage.action) {
      case core::DirectSlotStorageAction::ProvisionEmpty: {
        bool provisioned = false;
        if (payloadIndex &&
            *payloadIndex < directSlotCapacityLedger_.entries.size()) {
          // Reconcile every persistent compatibility payload before charging
          // positive headroom.  A peer can have grown by exact-fit appends
          // while its reusable control shell was inactive; pricing only the
          // current payload would let that retained capacity evade the
          // aggregate lease.
          std::array<std::uint64_t,
                     core::kDirectSlotCapacityPayloadCount>
              actualRetainedBytes{};
          bool snapshotValid = directSlotCapacityLedger_.stagedBytes == 0 &&
              cpuReadyTape_.compatibilityPayloadCount() ==
                  actualRetainedBytes.size();
          for (std::size_t i = 0; snapshotValid &&
                               i < actualRetainedBytes.size(); ++i) {
            const auto actual =
                cpuReadyTape_.compatibilityPayloadRetainedBytes(i);
            if (!actual) {
              snapshotValid = false;
              break;
            }
            actualRetainedBytes[i] = *actual;
          }
          const auto requested = core::directSlotProvisionRetainedBytes(
              storage.provision);
          bool leaseAcquired = false;
          if (snapshotValid) {
            bool generationAdvanced = false;
            std::uint64_t reconciledRetainedBytes = 0;
            bool reconciliationAccepted = false;
            auto lease = core::LeaseHeld::tryAcquire(
                directSlotCapacityLedger_, *payload, actualRetainedBytes,
                *payloadIndex, provisionPolicy.aggregateBytes, requested,
                &generationAdvanced, &reconciledRetainedBytes,
                &reconciliationAccepted);
            if (reconciliationAccepted) {
              perf::recordDirectSlotCapacityLease(
                  reconciledRetainedBytes, 0, generationAdvanced, false);
            }
            if (lease.valid()) {
              leaseAcquired = true;
              perf::recordDirectSlotCapacityLease(
                  directSlotCapacityLedger_.retainedBytes,
                  directSlotCapacityLedger_.stagedBytes, false, false);
              {
                auto staged = core::StagedDirectSlot::create(
                    std::move(lease), storage.provision);
                if (staged.valid()) {
                  const auto receipt = std::move(staged).commit();
                  provisioned = static_cast<bool>(receipt);
                }
              }
              if (provisioned) {
                // "Provisioned" must mean "the assembler's reserve() is now a
                // no-op", not merely "an allocation happened". Without this the
                // empty arm has no structural or capacity check at all.
                DXMT_ASSERT(core::directSlotPhysicalCapacityCovers(
                                *payload, storage.provision) &&
                            "provisioning must completely cover its own plan");
              }
            } else {
              perf::countDirectSlotCapacityLeaseDenied();
            }
          } else {
            // A physical snapshot failure is the same fail-closed admission
            // result as the pre-refactor reducer path, and remains visible in
            // the existing denial counter.
            perf::countDirectSlotCapacityLeaseDenied();
          }
          if (leaseAcquired) {
            // LeaseHeld rolls back here if off-slot allocation or commit did
            // not complete; telemetry observes the settled ledger state.
            perf::recordDirectSlotCapacityLease(
                directSlotCapacityLedger_.retainedBytes,
                directSlotCapacityLedger_.stagedBytes, provisioned,
                !provisioned);
          }
        }
        if (provisioned) {
          admittedStorageAction = core::DirectSpanStorageAction::Provisioned;
          const auto& entry = directSlotCapacityLedger_.entries[*payloadIndex];
          capacityReceipt = core::DirectSpanCapacityReceipt::ledgerQualified(
              static_cast<std::uint32_t>(*payloadIndex), entry.generation,
              entry.retainedBytes);
          perf::countDirectChunkSlotSlotProvisioned();
          if (storage.sourceExceedsBudget) {
            // The source is its own budget: no adjacent source can share this
            // slot, so the next one is a genuine budget rotation.
            perf::countDirectChunkSlotSlotProvisionSourceExceedsBudget();
          }
        } else {
          perf::countDirectChunkSlotSlotProvisionFailed();
          if (payload->admissionCapacityReceipt.qualified()) {
            const auto recovered = core::recoverDirectSlotExactCapacity(
                directSlotCapacityLedger_, *payload,
                payloadIndex.value_or(core::kDirectSlotCapacityPayloadCount),
                capacity);
            perf::countDirectSlotExactFallback(recovered.accepted,
                recovered.action == core::DirectSlotExactFallbackAction::Reuse);
            perf::recordDirectSlotCapacityLease(
                directSlotCapacityLedger_.retainedBytes,
                directSlotCapacityLedger_.stagedBytes,
                recovered.accepted && recovered.action ==
                    core::DirectSlotExactFallbackAction::Replace, false);
            if (!recovered.accepted) {
              // A required allocation failure retains the old authority;
              // ordinary replay must not grow it behind that receipt. Stale
              // ownership is likewise terminal, never an unqualified retry.
              requestSchedulingStopLocked();
              return {
                  .status = DirectChunkSlotReplayStatus::FailStopped,
                  .failureReason = recovered.action ==
                          core::DirectSlotExactFallbackAction::Reject
                      ? DirectChunkSlotReplayFailureReason::StructuralRejected
                      : DirectChunkSlotReplayFailureReason::AssemblerRejected,
              };
            }
            capacityReceipt = recovered.receipt;
            admittedStorageAction = recovered.action ==
                    core::DirectSlotExactFallbackAction::Reuse
                ? core::DirectSpanStorageAction::ReusedExact
                : core::DirectSpanStorageAction::ReplacedExact;
          }
        }
        break;
      }
      case core::DirectSlotStorageAction::ReuseProvisionedEmpty: {
        // R-BACK-2.105. The reclaimed payload's retained capacity already
        // covers this plan in every physical dimension, so there is nothing
        // to allocate and nothing for the aggregate lease to settle: the
        // ledger entry still describes exactly these bytes. Skipping the
        // reconciliation snapshot, the staged credit and the capacity
        // generation advance is not an optimisation of the transaction, it is
        // the absence of a transaction.
        //
        // The one thing reclaim does destroy is the lookup families' logical
        // extent, restored here without allocating.
        const bool restored =
            core::restoreDirectSlotLookupTables(*payload, storage.provision);
        DXMT_ASSERT(restored &&
                    "reuse predicate must imply complete physical coverage");
        if (restored) {
          admittedStorageAction =
              core::DirectSpanStorageAction::ReusedProvisioned;
          const auto& entry = directSlotCapacityLedger_.entries[*payloadIndex];
          capacityReceipt = core::DirectSpanCapacityReceipt::ledgerQualified(
              static_cast<std::uint32_t>(*payloadIndex), entry.generation,
              entry.retainedBytes);
          perf::countDirectChunkSlotSlotProvisionReused();
          if (storage.sourceExceedsBudget) {
            perf::countDirectChunkSlotSlotProvisionSourceExceedsBudget();
          }
        } else {
          // Unreachable given the predicate. The restore may have changed
          // lookup logical extents before detecting drift, so continuing into
          // the assembler would violate failure atomicity in release builds.
          perf::countDirectChunkSlotSlotProvisionReuseRejected();
          requestSchedulingStopLocked();
          return {
              .status = DirectChunkSlotReplayStatus::FailStopped,
              .failureReason =
                  DirectChunkSlotReplayFailureReason::StorageRestoreRejected,
          };
        }
        break;
      }
      case core::DirectSlotStorageAction::ProvisionSkippedNonEmpty:
        perf::countDirectChunkSlotSlotProvisionSkippedNonEmpty();
        break;
      default:
        break;
      }
      break;
    }
    perf::countDirectChunkSlotContinuationAttempted();
    const core::CpuReadyTape::SourceRef sourceRef{
        .id = control.sourceId, .storage = control.storage};
    const auto currentProducerIdentity =
        cpuReadyTape_.inspectProducerIdentity(sourceRef);
    const auto spanWitness = cpuReadyTape_.inspectSpanWitness(sourceRef);
    if (!currentProducerIdentity || !spanWitness) {
      requestSchedulingStopLocked();
      return {
          .status = DirectChunkSlotReplayStatus::FailStopped,
          .failureReason =
              !currentProducerIdentity
                  ? DirectChunkSlotReplayFailureReason::ProducerIdentityMissing
                  : DirectChunkSlotReplayFailureReason::SpanWitnessMissing,
      };
    }
    // Two separate questions. A different raw extending this populated slot
    // still needs the unchanged closed-interval adjacency rule; the same raw
    // extending its own prefix with the next span needs the witness instead,
    // because every span carries the same raw-local closed interval. The
    // witness owns that interval separately from the slot-wide aggregate.
    const auto spanAdmission = core::compatibilitySpanAdmission(
        *spanWitness, rawOrdinal, spanOrdinal, producerIdentity);
    if (spanAdmission == core::CpuReadySpanAdmission::SameRawSpan) {
      perf::countReplaySpanSameRawAdmitted();
    } else if (spanAdmission != core::CpuReadySpanAdmission::CrossRaw) {
      // Duplicate, skipped, out-of-order, post-settlement, or a same raw
      // presenting a different interval. All are producer-ordering faults,
      // not capacity, so rotation cannot help and Legacy must own the span.
      perf::countReplaySpanSameRawRejected();
      perf::countDirectChunkSlotContinuationIdentityRejected();
      perf::countDirectChunkSlotContinuationPopulatedFallback();
      return {
          .status = DirectChunkSlotReplayStatus::LegacyPreEffectFailure,
          .failureReason =
              DirectChunkSlotReplayFailureReason::SpanAdmissionRejected,
          .spanAdmission = spanAdmission,
      };
    } else if (!core::compatibilityProducerIdentityAppendable(
                   *currentProducerIdentity, producerIdentity)) {
      perf::countDirectChunkSlotContinuationIdentityRejected();
      perf::countDirectChunkSlotContinuationPopulatedFallback();
      return {
          .status = DirectChunkSlotReplayStatus::LegacyPreEffectFailure,
          .failureReason =
              DirectChunkSlotReplayFailureReason::ProducerIdentityAppendRejected,
          .spanAdmission = spanAdmission,
      };
    }
    // The reducer owns rotate-vs-fallback. The single bounded rotation per
    // admission is lifecycle state it cannot see, so it is passed in; nothing
    // here re-derives the decision from `admission`.
    const auto storage = core::directSlotStorageTransition(
        *payload, capacity, provisionPolicy.budget,
        allowRotation && !rotated);
    if (storage.action == core::DirectSlotStorageAction::AppendInPlace) {
      continuation = true;
      admittedStorageAction = core::DirectSpanStorageAction::AppendInPlace;
      // A continuation shares the physical source's admission receipt. Read
      // the persisted value from the payload rather than re-deriving it from
      // the current budget mode; otherwise a qualified owner can silently
      // become an unqualified sibling when the budget is disabled.
      if (payload->admissionCapacityReceipt.qualified()) {
        const auto& receipt = payload->admissionCapacityReceipt;
        capacityReceipt = core::DirectSpanCapacityReceipt::ledgerQualified(
            receipt.payloadIndex(), receipt.generation(),
            receipt.retainedBytes());
      }
      perf::countDirectChunkSlotContinuationAdmitted();
      break;
    }
    if (storage.admission ==
        core::DirectContinuationAdmission::CapacityRejected) {
      perf::countDirectChunkSlotContinuationCapacityRejected();
      if (storage.action == core::DirectSlotStorageAction::Rotate) {
        rotated = true;
        if (queueLifecycle_.commitCurrentChunk(
                lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
                  prepareSlotForPublish(
                      *this, pool_, slot,
                      perf::ChunkPublishReason::DirectCapacityRotation);
                })) {
          perf::countDirectChunkSlotContinuationCapacityRotated();
          continue;
        }
      }
      perf::countDirectChunkSlotContinuationPopulatedFallback();
      return {
          .status = DirectChunkSlotReplayStatus::LegacyPreEffectFailure,
          .failureReason =
              DirectChunkSlotReplayFailureReason::RotationPublicationRejected,
          .publicationFailure = cpuReadyTape_.lastPublicationFailure(),
      };
    }
    perf::countDirectChunkSlotContinuationStructuralRejected();
    perf::countDirectChunkSlotContinuationPopulatedFallback();
    return {
        .status = DirectChunkSlotReplayStatus::LegacyPreEffectFailure,
        .failureReason = DirectChunkSlotReplayFailureReason::StructuralRejected,
    };
  }
  auto& control = slots_[controlIndex];
  if (nextDirectChunkSlotBuildGeneration_ == 0) {
    requestSchedulingStopLocked();
    return {
        .status = DirectChunkSlotReplayStatus::FailStopped,
        .failureReason =
            DirectChunkSlotReplayFailureReason::BuildGenerationUnavailable,
    };
  }
  const std::uint64_t seqId =
      nextSeqId_.load(std::memory_order_relaxed);
  const core::CpuReadyPublicationTicket ticket{
      .id = control.sourceId,
      .storage = control.storage,
      .rawOrdinal = rawOrdinal,
      .sourceOrdinal = seqId,
      .seqId = seqId,
      .buildGeneration = nextDirectChunkSlotBuildGeneration_++,
      .producerIdentity = producerIdentity,
  };
  directChunkSlotBuildContext_.emplace();
  auto& context = *directChunkSlotBuildContext_;
  context.ownerThread = std::this_thread::get_id();
  context.ticket = ticket;
  context.controlIndex = controlIndex;
  context.initialBackBuffer = currentBackBuffer_;
  context.pendingBackBuffer = currentBackBuffer_;
  context.continuation = continuation;
  context.expectedRangeRecordCount = rangeRecordCount;
  context.spanOrdinal = spanOrdinal;
  context.finalSpan = finalSpan;
  context.admittedStorageAction = admittedStorageAction;
  context.rotatedBeforeAdmission = rotated;
  context.capacityReceipt = capacityReceipt;
  if (!continuation) {
    if (payload->admissionCapacityReceipt.qualified() &&
        !capacityReceipt.qualified()) {
      // A stale qualified receipt is never downgraded to an exact-fit claim.
      // The old physical allocation remains provenance-bearing until a
      // matching qualified admission revalidates it.
      requestSchedulingStopLocked();
      directChunkSlotBuildContext_.reset();
      return {
          .status = DirectChunkSlotReplayStatus::FailStopped,
          .failureReason =
              DirectChunkSlotReplayFailureReason::StructuralRejected,
      };
    }
    payload->admissionCapacityReceipt =
        capacityReceipt.qualified()
            ? core::DetachedCapacityReceipt::ledgerQualified(
                  capacityReceipt.payloadIndex(), capacityReceipt.generation(),
                  capacityReceipt.retainedBytes())
            : core::DetachedCapacityReceipt::exactFitUnqualified();
  }
  context.producerInterval = {
      .kind = producerIdentity.absent()
          ? core::DirectSpanProducerIntervalKind::Unqualified
          : core::DirectSpanProducerIntervalKind::Qualified,
      .firstEventOrdinal = producerIdentity.firstEventOrdinal,
      .lastEventOrdinal = producerIdentity.lastEventOrdinal,
      .firstSourceOrdinal = producerIdentity.firstSourceOrdinal,
      .lastSourceOrdinal = producerIdentity.lastSourceOrdinal,
  };
  context.controlMode = controlMode;
  context.admittedPlan = capacity;
  context.assembler.emplace(*payload, capacity, rangeRecordCount,
                            rangeDrawCount);
  // Baseline AFTER the assembler constructor, which performs this span's
  // planned reserve. Sampling it before would make every normally reserved
  // span report post-reserve growth, which is the opposite of what
  // `replay_span_soa_growth_after_reserve` means: the counter targets zero and
  // exists to say that a *reservation was wrong*, i.e. that an append grew
  // final storage the plan had already sized. Only a growth beyond the planned
  // reserve may set it.
  context.admittedCapacityEvidence =
      core::directSpanCapacityEvidence(*payload, capacity);
  const bool bound = context.assembler->good() &&
      context.assembler->bindOuter(
          core::TransactionalChunkSlotAssembler::OuterBinding{
              .rawOrdinal = ticket.rawOrdinal,
              .sourceOrdinal = ticket.sourceOrdinal,
              .seqId = ticket.seqId,
              .buildGeneration = ticket.buildGeneration,
              .sourceGeneration = ticket.id.generation,
              .storageGeneration = ticket.storage.generation,
              .controlIndex = static_cast<std::uint32_t>(controlIndex),
              .firstPage = ticket.storage.firstPage,
              .pageCount = ticket.storage.pageCount,
              .segmentIndex = 0u,
              .segmentCount = 1u,
              .rangeRecordCount = static_cast<std::uint32_t>(rangeRecordCount),
              .rangeDrawCount = static_cast<std::uint32_t>(rangeDrawCount),
              .plannedBytes = plannedBytes,
          });
  if (!bound) {
    context.assembler->rollback();
    directChunkSlotBuildContext_.reset();
    return {
        .status = DirectChunkSlotReplayStatus::LegacyPreEffectFailure,
        .failureReason = DirectChunkSlotReplayFailureReason::AssemblerRejected,
    };
  }
  activeDirectChunkSlotBuild_.store(&context, std::memory_order_release);
  core::DirectSpanAdmissionIdentity admissionIdentity{
      .destination = payload,
      .storageAction = context.admittedStorageAction,
      .rotatedBeforeAdmission = context.rotatedBeforeAdmission,
      .capacityReceipt = context.capacityReceipt,
      .producerInterval = context.producerInterval,
      .capacityEvidence = context.admittedCapacityEvidence,
      .rawOrdinal = ticket.rawOrdinal,
      .spanOrdinal = spanOrdinal,
      .sourceOrdinal = ticket.sourceOrdinal,
      .seqId = ticket.seqId,
      .buildGeneration = ticket.buildGeneration,
      .sourceGeneration = ticket.id.generation,
      .storageGeneration = ticket.storage.generation,
      .sourceIndex = ticket.id.index,
      .controlIndex = static_cast<std::uint32_t>(controlIndex),
      .firstPage = ticket.storage.firstPage,
      .pageCount = ticket.storage.pageCount,
  };
  core::DirectSpanAdmissionWitness admissionWitness(
      core::DirectSpanAdmissionWitness::FactoryIdentity(this),
      admissionIdentity);
  DirectChunkSlotReplayLease lease(
      *this, ticket, controlIndex, payload,
      context.assembler ? &*context.assembler : nullptr, &context,
      std::move(admissionWitness));
  // Consume the one-shot admission proof at the exact pre-effect handoff.
  // Appends may legitimately grow exact-fit lookup storage, so re-validating
  // the admission snapshot after construction would confuse the authorized
  // storage action with an ABA/stale witness.
  if (!lease.consumeAdmissionWitness()) {
    context.assembler->rollback();
    activeDirectChunkSlotBuild_.store(nullptr, std::memory_order_release);
    directChunkSlotBuildContext_.reset();
    lease.disarm();
    return {
        .status = DirectChunkSlotReplayStatus::LegacyPreEffectFailure,
        .failureReason =
            DirectChunkSlotReplayFailureReason::StructuralRejected,
    };
  }
  return {
      .status = DirectChunkSlotReplayStatus::Ready,
      .lease = std::move(lease),
  };
}

bool CommandQueue::abortDirectChunkSlotReplay(
    core::CpuReadyPublicationTicket ticket, std::size_t controlIndex,
    bool failStop) noexcept {
  core::PresentId stashedPresentId{};
  bool removeStashedPresentToken = false;
  std::unique_lock lock(mutex_);
  auto* context = activeDirectChunkSlotBuild_.load(
      std::memory_order_acquire);
  if (!context || !directChunkSlotBuildContext_ ||
      &*directChunkSlotBuildContext_ != context ||
      context->ticket != ticket || context->controlIndex != controlIndex) {
    if (failStop) requestSchedulingStopLocked();
    return false;
  }
  bool destinationStillOwned = controlIndex < slots_.size() && writingSlot_ &&
      *writingSlot_ == controlIndex;
  if (destinationStillOwned) {
    const auto& control = slots_[controlIndex];
    destinationStillOwned =
        control.state == core::ChunkSlot::State::Writing &&
        control.sourceId == ticket.id && control.storage == ticket.storage &&
        cpuReadyTape_.resolveForWrite(core::CpuReadyPublicationTicket{
            .id = ticket.id,
            .storage = ticket.storage,
        }) == control.payload;
  }
  if (context->assembler) {
    if (failStop) {
      // Semantic effects already escaped the transaction. Retain the applied
      // prefix under the stopped queue owner; rolling it back would falsely
      // make the raw appear eligible for Legacy replay.
      context->assembler->abandonFailStop();
    } else if (destinationStillOwned) {
      context->assembler->rollback();
    } else {
      context->assembler->abandonFailStop();
      failStop = true;
    }
  }
  if (context->presentTokenStashed) {
    stashedPresentId = context->pendingPresentId;
    context->presentTokenStashed = false;
    removeStashedPresentToken = true;
  }
  activeDirectChunkSlotBuild_.store(nullptr, std::memory_order_release);
  directChunkSlotBuildContext_.reset();
  if (failStop) requestSchedulingStopLocked();
  lock.unlock();
  if (removeStashedPresentToken) {
    (void)takeDrawableToken(stashedPresentId);
  }
  return !failStop && destinationStillOwned;
}

CommandQueue::DirectChunkSlotReplayStatus
CommandQueue::commitDirectChunkSlotReplay(
    core::CpuReadyPublicationTicket ticket, std::size_t controlIndex,
    std::span<const core::ChunkHandleEntry> resources) noexcept {
  std::unique_lock lock(mutex_);
  auto* context = activeDirectChunkSlotBuild_.load(
      std::memory_order_acquire);
  if (!context || !directChunkSlotBuildContext_ ||
      &*directChunkSlotBuildContext_ != context ||
      context->ticket != ticket || context->controlIndex != controlIndex ||
      context->ownerThread != std::this_thread::get_id() ||
      context->failed || !context->assembler ||
      controlIndex >= slots_.size() || !writingSlot_ ||
      *writingSlot_ != controlIndex) {
    core::PresentId stashedPresentId{};
    const bool removeStashedPresentToken =
        context && context->presentTokenStashed;
    if (context) {
      if (removeStashedPresentToken) {
        stashedPresentId = context->pendingPresentId;
        context->presentTokenStashed = false;
      }
      if (context->assembler) context->assembler->abandonFailStop();
    }
    activeDirectChunkSlotBuild_.store(nullptr, std::memory_order_release);
    directChunkSlotBuildContext_.reset();
    requestSchedulingStopLocked();
    lock.unlock();
    if (removeStashedPresentToken) {
      (void)takeDrawableToken(stashedPresentId);
    }
    return DirectChunkSlotReplayStatus::FailStopped;
  }
  auto& control = slots_[controlIndex];
  auto* payload = cpuReadyTape_.resolveForWrite(
      core::CpuReadyPublicationTicket{
          .id = ticket.id,
          .storage = ticket.storage,
      });
  const bool hasPendingPresent = context->presentAppended;
  const auto pendingPresentDesc = context->pendingPresentDesc;
  const auto pendingPresentBoundaryPolicy =
      context->pendingPresentBoundaryPolicy;
  const auto emitDirect = [&](queue::DirectSourceAction action,
                              bool hasPresent = false) noexcept {
    const auto physicalCredit = context->capacityReceipt.qualified()
        ? context->capacityReceipt.retainedBytes()
        : 1u;
    queueLifecycle_.observeDirectLifecycleLocked(
        queue::DirectSourceLifecycleEvent{
            .identity = {
                .rawOrdinal = ticket.rawOrdinal,
                .spanOrdinal = context->spanOrdinal,
                .sourceOrdinal = ticket.sourceOrdinal,
                .seqId = ticket.seqId,
                .sourceGeneration = ticket.id.generation,
                .storageGeneration = ticket.storage.generation,
                .destinationSlot = static_cast<std::uint32_t>(controlIndex),
                .sourceIndex = ticket.id.index,
                .firstPage = ticket.storage.firstPage,
                .pageCount = ticket.storage.pageCount,
            },
            .action = action,
            .controlMode = context->controlMode,
            .creditKind = context->capacityReceipt.qualified()
                ? queue::DirectSourceCreditKind::RetainedBytes
                : queue::DirectSourceCreditKind::Qualitative,
            .schemaRevision = core::kDirectChunkSlotSchemaRevision,
            .witnessGeneration = ticket.buildGeneration,
            .retainedCredit = !context->continuation
                ? (context->capacityReceipt.qualified()
                       ? context->capacityReceipt.retainedBytes()
                       : 1u)
                : 0u,
            .physicalCreditOwner = !context->continuation,
            .hasPresent = hasPresent,
        },
        physicalCredit);
  };
  const auto observeDirect = [&](queue::DirectSourceAction action,
                                 bool hasPresent = false) noexcept {
    if (directLifecycleObservationEnabled_) emitDirect(action, hasPresent);
  };
  const auto failStop = [&]() noexcept {
    core::PresentId stashedPresentId{};
    const bool removeStashedPresentToken = context->presentTokenStashed;
    if (removeStashedPresentToken) {
      stashedPresentId = context->pendingPresentId;
      context->presentTokenStashed = false;
    }
    observeDirect(queue::DirectSourceAction::FailStop, hasPendingPresent);
    context->assembler->abandonFailStop();
    activeDirectChunkSlotBuild_.store(nullptr, std::memory_order_release);
    directChunkSlotBuildContext_.reset();
    requestSchedulingStopLocked();
    lock.unlock();
    if (removeStashedPresentToken) {
      (void)takeDrawableToken(stashedPresentId);
    }
    return DirectChunkSlotReplayStatus::FailStopped;
  };
  if (control.state != core::ChunkSlot::State::Writing ||
      control.sourceId != ticket.id || control.storage != ticket.storage ||
      payload != control.payload ||
      nextSeqId_.load(std::memory_order_relaxed) != ticket.seqId) {
    return failStop();
  }
  if (hasPendingPresent) {
    const auto append = [&] {
      return context->assembler->tryAppendPresent(core::PresentCommandRecord{
          .present = std::move(context->pendingPresentDesc),
          .presentSource = context->pendingPresentSource});
    };
    const bool appended = render::activeTapeEmissionObserver
        ? render::activeTapeEmissionObserver->withStagedPresent(
              {queryQueueIdentity_, ticket.id.index, ticket.id.generation,
               ticket.storage.generation}, append)
        : append();
    if (!appended) return failStop();
  }
  if (hasPendingPresent) {
    noteCurrentSlotCommandAppendStartedUnlocked(*this);
  }
  // replayResolvedChunk returns only after its loop consumed the immutable
  // imported range. The expected count is bound in OuterBinding and checked
  // by assembler::prepare once; no per-record queue lookup or synchronization
  // is allowed on this hot path.
  if (context->expectedRangeRecordCount != 0 &&
      !context->assembler->directRangeBuild()) {
    return failStop();
  }
  if (context->assembler->commandCount() != 0u) {
    noteCurrentSlotCommandAppendStartedUnlocked(*this);
  }
  // Private experimental build only. The default still executes the full
  // reference validator. The earlier commit gate proves active-context,
  // owning-thread, exact ticket and writing-destination identity; no writer
  // or unlock intervenes between this capability and its consumption.
#if defined(DXMT9_EXPERIMENT_PREFIX_PREPARE) && DXMT9_EXPERIMENT_PREFIX_PREPARE
  if (!context->assembler->outerBinding()) return failStop();
  auto prefixBinding = *context->assembler->outerBinding();
  // Derive live identity from the queue ticket, not from the claimant's
  // stored binding. Planning-only fields remain the immutable admission plan.
  prefixBinding.rawOrdinal = ticket.rawOrdinal;
  prefixBinding.sourceOrdinal = ticket.sourceOrdinal;
  prefixBinding.seqId = ticket.seqId;
  prefixBinding.buildGeneration = ticket.buildGeneration;
  prefixBinding.sourceGeneration = ticket.id.generation;
  prefixBinding.storageGeneration = ticket.storage.generation;
  prefixBinding.controlIndex = static_cast<std::uint32_t>(controlIndex);
  prefixBinding.firstPage = ticket.storage.firstPage;
  prefixBinding.pageCount = ticket.storage.pageCount;
  prefixBinding.segmentIndex = 0;
  prefixBinding.segmentCount = 1;
  const bool prepared = context->assembler->prepareOwnedSuffix(
      core::TransactionalChunkSlotAssembler::PrefixPrepareCapability(
          *context->assembler, *payload, prefixBinding));
#else
  const bool prepared = context->assembler->prepare();
#endif
  if (!prepared) {
    return failStop();
  }
  if (testOnlyForceNextDirectChunkSlotCommitFailure_) {
    testOnlyForceNextDirectChunkSlotCommitFailure_ = false;
    return failStop();
  }

  // The raw's handle closure is marked once per span, deliberately. Retention
  // is seq-qualified, and each span publishes under its own seqId, so marking
  // the closure only at the raw's first span would leave a resource a later
  // span uses carrying an earlier watermark -- the unsafe direction. Marking
  // a resource under a later seq only extends retention.
  {
    QueueMutexSegmentScope segment("direct_commit/raw_resource_mark", &mutex_);
    markChunkResourcesWithExactSeq(pool_, resources, ticket.seqId);
  }
  const core::SourcePayloadView payloadView(*payload);
  if (!payloadView.valid()) {
    return failStop();
  }
  // The command walk, by contrast, is exact-once: it starts at this
  // transaction's own command checkpoint, so a span never rescans the prefix
  // that earlier spans (or an earlier raw) already left in this slot. Without
  // the checkpoint this walk is quadratic in the raw's span count and
  // re-marks every earlier command under a later seq.
  const auto firstSpanCommand = context->assembler->directCommandCheckpoint();
  {
    QueueMutexSegmentScope segment("direct_commit/span_resource_mark", &mutex_);
    markArenaSourceResources(pool_, payloadView, ticket.seqId, firstSpanCommand);
  }
  // Every dimension is reserved once at admission and the per-append `fits`
  // predicate keeps writes inside it, so the destination must not have
  // reallocated. Reported rather than enforced: the transaction is already
  // consistent, and a non-zero row means a reservation was wrong.
  if (core::directSpanCapacityEvidence(*payload, context->admittedPlan) !=
      context->admittedCapacityEvidence) {
    perf::countReplaySpanSoaGrowthAfterReserve();
  }
  ArenaResourceRetainDigest retained;
  {
    QueueMutexSegmentScope segment("direct_commit/retain_digest", &mutex_);
    retained.add(resources);
    retained.add(payloadView, firstSpanCommand);
  }
  const auto& binding = *context->assembler->outerBinding();
  if (!context->assembler->bindCommitEvidence(
          core::ArenaCommitEvidence(
              core::ArenaLiveTransactionToken(context), ticket.rawOrdinal,
              ticket.sourceOrdinal, ticket.seqId, ticket.buildGeneration,
              ticket.id.generation, ticket.storage.generation,
              static_cast<std::uint32_t>(controlIndex),
              ticket.storage.firstPage, ticket.storage.pageCount, 0u, 1u,
              binding.plannedBytes, retained.count, retained.hash)) ||
      !context->assembler->commitEvidenceMatches(
          context, ticket.rawOrdinal, ticket.sourceOrdinal, ticket.seqId,
          ticket.buildGeneration, ticket.id.generation,
          ticket.storage.generation,
          static_cast<std::uint32_t>(controlIndex),
          ticket.storage.firstPage, ticket.storage.pageCount, 0u, 1u,
          binding.plannedBytes, retained.count, retained.hash) ||
      !context->assembler->commit()) {
    return failStop();
  }
  // Present the span identity, not just the interval. For span 0 (and every
  // historical whole-raw commit) this is the unchanged cross-raw extension;
  // for a later span of the same raw the witness admits the immediate
  // successor without advancing the interval, which the closed +1 rule
  // cannot express and must not be relaxed to.
    if (!cpuReadyTape_.extendCompatibilityProducerIdentity(
          core::CpuReadyPublicationTicket{
              .id = ticket.id,
              .storage = ticket.storage,
          },
          ticket.producerIdentity, ticket.rawOrdinal, context->spanOrdinal,
          context->finalSpan)) {
    return failStop();
  }
  if (context->updatesBackBuffer) {
    currentBackBuffer_ = context->pendingBackBuffer;
  }
  const bool hasPublishedPresent = hasPendingPresent;
  const auto publishedPresentDesc = pendingPresentDesc;
  const auto publishedPresentBoundaryPolicy = pendingPresentBoundaryPolicy;
  bool published = true;
  if (hasPublishedPresent) {
    const auto publicationIdentity =
        replaySourcePublicationCaptureActiveLocked()
            ? core::metalqueue::CompatibilityPublicationIdentity{}
            : core::metalqueue::CompatibilityPublicationIdentity{
                  .rawOrdinal = ticket.rawOrdinal,
                  .sourceOrdinal = ticket.sourceOrdinal,
              };
    published = queueLifecycle_.commitCurrentChunk(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::Present);
        },
        publicationIdentity,
        {}, /*suppressDirectLifecyclePublish=*/false);
  }
  if (!published) {
    return failStop();
  }
  context->presentTokenStashed = false;
  const bool continuationCommitted = context->continuation;
  activeDirectChunkSlotBuild_.store(nullptr, std::memory_order_release);
  directChunkSlotBuildContext_.reset();
  lock.unlock();
  writeCv_.notify_all();
  if (hasPublishedPresent) {
    if (publishedPresentBoundaryPolicy ==
        BoundaryPolicy::DeferredPresentCompletion) {
      PerfScope stageScope(perf::countSubmitPresentBoundaryCpuTime);
      drainDeferredPresentBoundary();
    }
    applyPublishedPresentBoundary(ticket.seqId, publishedPresentDesc,
                                  publishedPresentBoundaryPolicy);
    noteCopyMaterializationPublishedPresent();
  }
  if (continuationCommitted) {
    perf::countDirectChunkSlotContinuationCommitted();
  }
  return DirectChunkSlotReplayStatus::Committed;
}

CommandQueue::CpuReadyArenaBeginResult
CommandQueue::beginCpuReadyArenaSource(
    std::uint64_t rawOrdinal,
    const core::ArenaSourcePayloadLayout& layout,
    std::optional<core::metalqueue::CpuReadySupplyObservationToken>
        supplyAttempt,
    core::CpuReadyProducerIdentity producerIdentity) noexcept {
  if (rawOrdinal == 0 || !layout.valid() || !producerIdentity.importable()) {
    return {.status = CpuReadyArenaBeginStatus::Invalid};
  }
  for (std::size_t i = 0; i < layout.segmentCount; ++i) {
    if (layout.segments[i].layout.requiredBaseAlignment >
        core::kCpuReadyPageArenaAlignment) {
      return {.status = CpuReadyArenaBeginStatus::Invalid};
    }
  }
  if (layout.pageCount > cpuReadyTape_.config().values().maxPagesPerSource) {
    return {.status = CpuReadyArenaBeginStatus::Invalid};
  }
  if (arenaBuildPoisoned_.load(std::memory_order_acquire)) {
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  }

  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold: `lock` is later handed to queueLifecycle_.commitCurrentChunk()
  // (may unlock/relock), and this function also explicitly calls
  // lock.unlock() followed by more work before returning (see below), so a
  // single "hold" duration would not be meaningful.
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "begin_cpu_ready_arena_source", /*skipHold=*/true);
  if (testOnlyForceNextCpuReadyArenaCapacityFailure_) {
    testOnlyForceNextCpuReadyArenaCapacityFailure_ = false;
    return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
  }
  if (stop_) {
    return {.status = CpuReadyArenaBeginStatus::Stopped,
            .stopReason = CpuReadyArenaBeginStopReason::QueueAlreadyStopped};
  }
  if (wsiQuiescenceActive_.load(std::memory_order_relaxed)) {
    return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
  }
  if (arenaAdmissionActive_.load(std::memory_order_relaxed) ||
      arenaBuildContext_.has_value()) {
    return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
  }
  // Occlusion membership is carried by the compatibility ChunkSlot. Reject
  // Arena before flushing a writer or reserving Tape storage so replay can
  // take its pre-effect compatibility fallback without a pressure retry loop.
  if (occlusionScope_ || query::scopeRangesEnabled()) {
    return {.status = CpuReadyArenaBeginStatus::OcclusionScopeUnsupported};
  }
  if (writingSlot_ && cpuReadyEarlyPrefixPublishedThisFrame_) {
    return {.status = CpuReadyArenaBeginStatus::CompatibilityTailOwned};
  }
  if (writingSlot_) {
    (void)queueLifecycle_.commitCurrentChunk(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::SemanticBoundary);
        });
    if (testOnlyStopCpuReadyArenaAfterCompatibilityFlush_) {
      testOnlyStopCpuReadyArenaAfterCompatibilityFlush_ = false;
      queryPendingTerminal_.store(true, std::memory_order_release);
      stop_ = true;
    }
    if (stop_) {
      return {
          .status = CpuReadyArenaBeginStatus::Stopped,
          .stopReason =
              CpuReadyArenaBeginStopReason::CompatibilityFlushStopped};
    }
    if (writingSlot_) {
      return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
    }
  }
  if (writeIndex_ >= slots_.size()) {
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  }
  if (slots_[writeIndex_].state != core::ChunkSlot::State::Free) {
    return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
  }
  const auto probe = cpuReadyTape_.probeArenaReserve(layout);
  switch (probe) {
  case core::CpuReadyTape::ReserveProbe::Ready:
    break;
  case core::CpuReadyTape::ReserveProbe::TemporaryPressure:
    return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
  case core::CpuReadyTape::ReserveProbe::Stopped:
    return {
        .status = CpuReadyArenaBeginStatus::Stopped,
        .stopReason = CpuReadyArenaBeginStopReason::CpuReadyTapeAlreadyStopped};
  case core::CpuReadyTape::ReserveProbe::Corrupt:
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  case core::CpuReadyTape::ReserveProbe::InvalidRequest:
    return {.status = CpuReadyArenaBeginStatus::Invalid};
  }
  // `mutex_` is held here, so relaxed is exact — every writer needs it too.
  const std::uint64_t admittedSeqId =
      nextSeqId_.load(std::memory_order_relaxed);
  if (admittedSeqId == 0 ||
      admittedSeqId == std::numeric_limits<std::uint64_t>::max()) {
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  }

  const std::uint64_t seqId = admittedSeqId;
  const std::uint64_t buildGeneration = nextArenaBuildGeneration_++;
  const core::CpuReadyAdmissionIdentity identity{
      .rawOrdinal = rawOrdinal,
      .sourceOrdinal = seqId,
      .seqId = seqId,
      .buildGeneration = buildGeneration == 0 ? nextArenaBuildGeneration_++
                                             : buildGeneration,
      .producerIdentity = producerIdentity,
  };
  auto reservation = cpuReadyTape_.reserve(layout, identity);
  if (!reservation) {
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  }
  recordCpuReadyTapeStats(cpuReadyTape_);
  schedulingProgressWatchdog_.noteAccepted(seqId, false);

  const std::size_t controlIndex = writeIndex_;
  auto& control = slots_[controlIndex];
  control.state = core::ChunkSlot::State::Writing;
  control.seqId = 0;
  control.sourceId = reservation->id;
  control.storage = reservation->storage;
  control.payload = nullptr;
  if (pipelineLifecycleObservationEnabled_) {
    queueLifecycle_.recordPipelineSourceArrival(
        core::CpuReadyTape::PayloadKind::Arena,
        core::CpuReadyTape::SourceRef{.id = reservation->id,
                                      .storage = reservation->storage},
        identity, layout.usedBytes);
  }
  // Release, for the same reason as the publish increment in
  // QueueLifecycleController::commitCurrentChunk: a lock-free
  // `markTicketAcquire()` reader synchronizes with this store.
  nextSeqId_.store(admittedSeqId + 1, std::memory_order_release);
  arenaAdmissionActive_.store(true, std::memory_order_release);
  arenaBuildContext_.emplace(
      *reservation, controlIndex, layout, cpuReadyTape_, currentBackBuffer_);
  auto* context = &*arenaBuildContext_;
  if (context->failed.load(std::memory_order_relaxed)) {
    context->noteFailure(CpuReadyArenaFailureClass::BuilderInitialization);
    context->failed.store(true, std::memory_order_release);
    lock.unlock();
    abortCpuReadyArenaSource(reservation->ticket, controlIndex);
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  }
  if (!supplyAttempt.has_value() || supplyAttempt->valid()) {
    queueLifecycle_.recordCpuReadySupplyReplayEntry(
        core::CpuReadyTape::PayloadKind::Arena, reservation->id,
        reservation->storage, static_cast<std::uint32_t>(controlIndex), seqId,
        supplyAttempt.value_or(
            core::metalqueue::CpuReadySupplyObservationToken{}));
  }
  activeArenaBuild_.store(context, std::memory_order_release);
  lock.unlock();
  return {
      .status = CpuReadyArenaBeginStatus::Ready,
      .lease = CpuReadyArenaBuildLease(
          *this, reservation->ticket, controlIndex),
  };
}

CommandQueue::CpuReadyArenaBeginResult
CommandQueue::beginCpuReadyArenaSources(
    std::uint64_t rawOrdinal,
    std::span<const core::ArenaSourcePayloadLayout> layouts,
    std::optional<core::metalqueue::CpuReadySupplyObservationToken>
        supplyAttempt,
    core::CpuReadyProducerIdentity producerIdentity) noexcept {
  if (rawOrdinal == 0 || layouts.empty() ||
      layouts.size() > core::CpuReadyTape::kMaxArenaBatchSources ||
      !producerIdentity.importable()) {
    return {.status = CpuReadyArenaBeginStatus::Invalid};
  }
  for (const auto& layout : layouts) {
    if (!layout.valid() ||
        layout.pageCount > cpuReadyTape_.config().values().maxPagesPerSource) {
      return {.status = CpuReadyArenaBeginStatus::Invalid};
    }
  }
  if (arenaBuildPoisoned_.load(std::memory_order_acquire)) {
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "begin_cpu_ready_arena_batch", /*skipHold=*/true);
  if (testOnlyForceNextCpuReadyArenaCapacityFailure_) {
    testOnlyForceNextCpuReadyArenaCapacityFailure_ = false;
    return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
  }
  if (stop_) {
    return {.status = CpuReadyArenaBeginStatus::Stopped,
            .stopReason = CpuReadyArenaBeginStopReason::QueueAlreadyStopped};
  }
  if (wsiQuiescenceActive_.load(std::memory_order_relaxed)) {
    return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
  }
  if (arenaAdmissionActive_.load(std::memory_order_relaxed) ||
      arenaBuildContext_.has_value()) {
    return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
  }
  // See the single-source admission path above. This check deliberately
  // precedes all writer flushes and aggregate Tape reservations.
  if (occlusionScope_ || query::scopeRangesEnabled()) {
    return {.status = CpuReadyArenaBeginStatus::OcclusionScopeUnsupported};
  }
  if (writingSlot_ && cpuReadyEarlyPrefixPublishedThisFrame_) {
    return {.status = CpuReadyArenaBeginStatus::CompatibilityTailOwned};
  }
  if (writingSlot_) {
    (void)queueLifecycle_.commitCurrentChunk(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::SemanticBoundary);
        });
    if (testOnlyStopCpuReadyArenaAfterCompatibilityFlush_) {
      testOnlyStopCpuReadyArenaAfterCompatibilityFlush_ = false;
      queryPendingTerminal_.store(true, std::memory_order_release);
      stop_ = true;
    }
    if (stop_) {
      return {
          .status = CpuReadyArenaBeginStatus::Stopped,
          .stopReason =
              CpuReadyArenaBeginStopReason::CompatibilityFlushStopped};
    }
    if (writingSlot_) {
      return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
    }
  }
  if (writeIndex_ >= slots_.size() ||
      layouts.size() > slots_.size()) {
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  }
  if (!cpuReadyArenaControlSlotsFreeLocked(layouts.size())) {
    return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
  }
  std::array<std::size_t, core::CpuReadyTape::kMaxArenaBatchSources>
      controls{};
  for (std::size_t i = 0; i < layouts.size(); ++i) {
    controls[i] = (writeIndex_ + i) % slots_.size();
  }
  const std::uint64_t firstSeqId =
      nextSeqId_.load(std::memory_order_relaxed);
  std::uint64_t exclusiveSeqTail = 0;
  if (firstSeqId == 0 ||
      !core::CpuReadyTape::checkedExclusiveSeqTail(
          firstSeqId, layouts.size(), exclusiveSeqTail)) {
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  }
  const std::uint64_t generation = nextArenaBuildGeneration_++;
  const std::uint64_t buildGeneration = generation == 0
      ? nextArenaBuildGeneration_++
      : generation;
  auto batch = cpuReadyTape_.reserveArenaBatch(
      layouts, rawOrdinal, firstSeqId, firstSeqId, buildGeneration,
      producerIdentity);
  if (!batch) {
    // reserveArenaBatch performs one aggregate preflight over every source.
    // Do not probe layouts.front(): a later-source descriptor or allocator
    // failure must not be relabeled as recoverable pressure (or hidden as a
    // first-source success) when deciding whether the complete raw event may
    // take the v2 EventSerial fallback.
    recordCpuReadyTapeStats(cpuReadyTape_);
    switch (cpuReadyTape_.lastArenaBatchReserveFailure()) {
      case core::CpuReadyTape::ArenaBatchReserveFailure::TemporaryPressure:
        return {.status = CpuReadyArenaBeginStatus::TemporaryPressure};
      case core::CpuReadyTape::ArenaBatchReserveFailure::Recoverable:
        // The aggregate transaction rejected before exposing any Writing or
        // Ready entry; v2 EventSerial may retry the complete raw event.
        return {.status = CpuReadyArenaBeginStatus::RecoverableFailure};
      case core::CpuReadyTape::ArenaBatchReserveFailure::Stopped:
        return {
            .status = CpuReadyArenaBeginStatus::Stopped,
            .stopReason =
                CpuReadyArenaBeginStopReason::CpuReadyTapeAlreadyStopped};
      case core::CpuReadyTape::ArenaBatchReserveFailure::Invalid:
        return {.status = CpuReadyArenaBeginStatus::Invalid};
      case core::CpuReadyTape::ArenaBatchReserveFailure::Corrupt:
      case core::CpuReadyTape::ArenaBatchReserveFailure::None:
        return {.status = CpuReadyArenaBeginStatus::Corrupt};
    }
    return {.status = CpuReadyArenaBeginStatus::Corrupt};
  }
  for (std::size_t i = 0; i < layouts.size(); ++i) {
    auto& control = slots_[controls[i]];
    control.state = core::ChunkSlot::State::Writing;
    control.seqId = 0;
    control.sourceId = batch->reservations[i].id;
    control.storage = batch->reservations[i].storage;
    control.payload = nullptr;
    if (pipelineLifecycleObservationEnabled_) {
      queueLifecycle_.recordPipelineSourceArrival(
          core::CpuReadyTape::PayloadKind::Arena,
          core::CpuReadyTape::SourceRef{.id = control.sourceId,
                                        .storage = control.storage},
          core::CpuReadyAdmissionIdentity{
              .rawOrdinal = rawOrdinal,
              .sourceOrdinal = firstSeqId + i,
              .seqId = firstSeqId + i,
              .buildGeneration = buildGeneration,
              .producerIdentity = producerIdentity,
          },
          layouts[i].usedBytes);
    }
  }
  nextSeqId_.store(exclusiveSeqTail, std::memory_order_release);
  arenaAdmissionActive_.store(true, std::memory_order_release);
  arenaBuildContext_.emplace(*batch,
                             std::span(controls).first(layouts.size()),
                             layouts, cpuReadyTape_, currentBackBuffer_);
  auto* context = &*arenaBuildContext_;
  if (testOnlyForceNextCpuReadyArenaBuilderFailure_) {
    testOnlyForceNextCpuReadyArenaBuilderFailure_ = false;
    context->noteFailure(CpuReadyArenaFailureClass::InjectedBuilder,
                         context->activeSourceIndex(),
                         context->activeSegmentIndex(),
                         context->plannedActivePages(),
                         context->actualActiveCommands());
    context->failed.store(true, std::memory_order_release);
  }
  if (testOnlyForceNextCpuReadyArenaRollbackFailure_) {
    testOnlyForceNextCpuReadyArenaRollbackFailure_ = false;
    context->noteFailure(CpuReadyArenaFailureClass::InjectedRollback,
                         context->activeSourceIndex(),
                         context->activeSegmentIndex(),
                         context->plannedActivePages(),
                         context->actualActiveCommands());
    context->failed.store(true, std::memory_order_release);
    // Deliberately invalidate the guarded next-sequence tail proof.  This is
    // a native-only fault pin for the no-fallback rollback-failure branch.
    nextSeqId_.fetch_add(1, std::memory_order_acq_rel);
  }
  if (context->failed.load(std::memory_order_relaxed)) {
    context->noteFailure(CpuReadyArenaFailureClass::BuilderInitialization);
    context->failed.store(true, std::memory_order_release);
    lock.unlock();
    const auto abortStatus = abortCpuReadyArenaBatch(
        batch->reservations[0].ticket, /*failStop=*/false);
    return {.status = abortStatus == CpuReadyArenaBatchAbortStatus::RolledBack
                              ? CpuReadyArenaBeginStatus::RecoverableFailure
                              : CpuReadyArenaBeginStatus::Corrupt};
  }
  // SegmentSerial admission owns one contiguous progress obligation per
  // source.  Record every identity while the batch is still pre-effect; the
  // Present bit is deliberately deferred to publication because only the
  // final source can carry the event's Present tail.
  for (std::size_t i = 0; i < context->sourceCount; ++i) {
    schedulingProgressWatchdog_.noteAccepted(
        context->batchReservations[i].ticket.seqId, false);
    if (!supplyAttempt.has_value() || supplyAttempt->valid()) {
      queueLifecycle_.recordCpuReadySupplyReplayEntry(
          core::CpuReadyTape::PayloadKind::Arena,
          context->batchReservations[i].id,
          context->batchReservations[i].storage,
          static_cast<std::uint32_t>(context->batchControlIndices[i]),
          context->batchReservations[i].ticket.seqId,
          supplyAttempt.value_or(
              core::metalqueue::CpuReadySupplyObservationToken{}));
    }
  }
  activeArenaBuild_.store(context, std::memory_order_release);
  lock.unlock();
  return {.status = CpuReadyArenaBeginStatus::Ready,
          .lease = CpuReadyArenaBuildLease(
              *this, batch->reservations[0].ticket, controls[0], true)};
}

bool CommandQueue::waitForCpuReadyArenaAdmission(
    const core::ArenaSourcePayloadLayout& layout) noexcept {
  return waitForCpuReadyArenaAdmission(
      std::span<const core::ArenaSourcePayloadLayout>(&layout, 1u));
}

bool CommandQueue::cpuReadyArenaControlSlotsFreeLocked(
    std::size_t requiredSlots) const noexcept {
  if (writeIndex_ >= slots_.size() || requiredSlots == 0u ||
      requiredSlots > slots_.size()) {
    return false;
  }
  for (std::size_t i = 0; i < requiredSlots; ++i) {
    const std::size_t controlIndex = (writeIndex_ + i) % slots_.size();
    if (slots_[controlIndex].state != core::ChunkSlot::State::Free) {
      return false;
    }
  }
  return true;
}

bool CommandQueue::waitForCpuReadyArenaAdmission(
    std::span<const core::ArenaSourcePayloadLayout> layouts) noexcept {
  if (layouts.empty() ||
      layouts.size() > core::CpuReadyTape::kMaxArenaBatchSources) {
    return false;
  }
  const bool schedulingObservabilityEnabled = perf::enabled();
  if (schedulingObservabilityEnabled) {
    perf::enterCpuReadyArenaAdmissionWait();
    perf::recordOffloadReplayStage(perf::OffloadReplayStage::ArenaAdmission);
  }
  arenaAdmissionWaiterCount_.fetch_add(1, std::memory_order_acq_rel);
  const auto waitStarted = std::chrono::steady_clock::now();
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold ("-cv"): `lock` is handed to writeCv_.wait(lock) below, which
  // releases and reacquires the mutex an unbounded number of times while
  // parked, so only the acquire-wait for this initial lock is recorded.
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "wait_for_cpu_ready_arena_admission-cv", /*skipHold=*/true);
  if (testOnlySchedulingWaitObservationEnabled_) {
    ++testOnlyArenaAdmissionWaitEntries_;
    testOnlyArenaAdmissionPredicateEvaluations_ = 0;
    sessionReleaseCv_.notify_all();
  }
  // Wake a parked Tape-gated encode session for deterministic re-evaluation.
  // This live pressure observation carries no release fence.
  encodeCv_.notify_one();
  while (true) {
    const bool controlSlotsFree =
        cpuReadyArenaControlSlotsFreeLocked(layouts.size());
    bool reserveStillPressured = true;
    const bool wsiGateActive =
        wsiQuiescenceActive_.load(std::memory_order_acquire);
    if (!wsiGateActive &&
        !arenaAdmissionActive_.load(std::memory_order_relaxed) &&
        !arenaBuildContext_.has_value() && controlSlotsFree) {
      const auto reserveProbe = layouts.size() == 1u
          ? cpuReadyTape_.probeArenaReserve(layouts.front())
          : cpuReadyTape_.probeArenaBatchAdmission(layouts);
      reserveStillPressured = reserveProbe ==
          core::CpuReadyTape::ReserveProbe::TemporaryPressure;
      recordCpuReadyTapeStats(cpuReadyTape_);
    }
    if (testOnlySchedulingWaitObservationEnabled_) {
      ++testOnlyArenaAdmissionPredicateEvaluations_;
      sessionReleaseCv_.notify_all();
    }
    const auto action = render::classifyCpuReadyAdmissionGate({
        .stopped = stop_,
        .poisoned = arenaBuildPoisoned_.load(std::memory_order_acquire),
        .arenaBuildActive = wsiGateActive ||
            arenaAdmissionActive_.load(std::memory_order_relaxed),
        .arenaBuildContextPresent = arenaBuildContext_.has_value(),
        .controlSlotsFree = controlSlotsFree,
        .reserveStillPressured = reserveStillPressured,
    });
    if (action != render::CpuReadyAdmissionAction::Wait) {
      break;
    }
    writeCv_.wait(lock);
  }
  const bool admitted = !stop_ &&
      !wsiQuiescenceActive_.load(std::memory_order_acquire) &&
      !arenaBuildPoisoned_.load(std::memory_order_acquire);
  arenaAdmissionWaiterCount_.fetch_sub(1, std::memory_order_acq_rel);
  if (schedulingObservabilityEnabled) {
    perf::exitCpuReadyArenaAdmissionWait(admitted);
    perf::recordOffloadReplayStage(perf::OffloadReplayStage::Encode);
  }
  perf::countCpuReadyTapeAdmissionWait(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - waitStarted).count()));
  return admitted;
}

bool CommandQueue::selectCpuReadyArenaSegment(
    core::CpuReadyPublicationTicket ticket,
    std::size_t controlIndex,
    std::size_t segmentIndex) noexcept {
  auto* context = activeArenaBuild_.load(std::memory_order_acquire);
  if (!context || context->reservation.ticket != ticket ||
      context->controlIndex != controlIndex ||
      context->ownerThread != std::this_thread::get_id() ||
      context->failed.load(std::memory_order_acquire) ||
      context->publishing.load(std::memory_order_acquire) ||
      (!context->batchMode && segmentIndex >= context->layout.segmentCount) ||
      (!context->batchMode &&
       (segmentIndex != context->activeSegment &&
        segmentIndex != context->activeSegment + 1u)) ||
      (!context->batchMode && (!context->builders[segmentIndex] ||
                               !context->assemblers[segmentIndex]))) {
    if (context) {
      context->noteFailure(CpuReadyArenaFailureClass::SegmentSelection,
                           context->activeSourceIndex(), segmentIndex,
                           context->plannedActivePages(),
                           context->actualActiveCommands());
      context->failed.store(true, std::memory_order_release);
    }
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    return false;
  }
  if (!context->hasSelectedSegment && segmentIndex != 0u) {
    context->noteFailure(CpuReadyArenaFailureClass::SegmentSelection,
                         context->activeSourceIndex(), segmentIndex,
                         context->plannedActivePages(),
                         context->actualActiveCommands());
    context->failed.store(true, std::memory_order_release);
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    return false;
  }
  if (context->batchMode) {
    std::size_t source = 0;
    std::size_t local = segmentIndex;
    while (source < context->sourceCount &&
           local >= context->batchLayouts[source].segmentCount) {
      local -= context->batchLayouts[source].segmentCount;
      ++source;
    }
    const std::size_t previousGlobal =
        context->activeSource == 0 ? context->activeSegment
                                    : [&]() {
                                        std::size_t value = 0;
                                        for (std::size_t i = 0;
                                             i < context->activeSource; ++i) {
                                          value += context->batchLayouts[i]
                                                       .segmentCount;
                                        }
                                        return value + context->activeSegment;
                                      }();
    if (source >= context->sourceCount ||
        (context->hasSelectedSegment &&
         segmentIndex != previousGlobal &&
         segmentIndex != previousGlobal + 1u) ||
        !context->batchBuilders[source][local] ||
        !context->batchAssemblers[source][local]) {
      context->noteFailure(CpuReadyArenaFailureClass::SegmentSelection,
                           source, local, context->plannedActivePages(),
                           context->actualActiveCommands());
      context->failed.store(true, std::memory_order_release);
      arenaBuildPoisoned_.store(true, std::memory_order_release);
      return false;
    }
    context->activeSource = source;
    context->activeSegment = local;
    context->hasSelectedSegment = true;
    return true;
  }
  context->activeSegment = segmentIndex;
  context->hasSelectedSegment = true;
  return true;
}

bool CommandQueue::selectCpuReadyArenaSourceSegment(
    core::CpuReadyPublicationTicket ticket, std::size_t controlIndex,
    std::size_t sourceIndex, std::size_t segmentIndex) noexcept {
  auto* context = activeArenaBuild_.load(std::memory_order_acquire);
  if (!context || !context->batchMode || sourceIndex >= context->sourceCount ||
      segmentIndex >= context->batchLayouts[sourceIndex].segmentCount) {
    if (context) {
      context->noteFailure(CpuReadyArenaFailureClass::SegmentSelection,
                           sourceIndex, segmentIndex,
                           context->plannedActivePages(),
                           context->actualActiveCommands());
      context->failed.store(true, std::memory_order_release);
    }
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    return false;
  }
  if (!context->hasSelectedSegment) {
    if (sourceIndex != 0u || segmentIndex != 0u) {
      context->noteFailure(CpuReadyArenaFailureClass::SegmentSelection,
                           sourceIndex, segmentIndex,
                           context->plannedActivePages(),
                           context->actualActiveCommands());
      context->failed.store(true, std::memory_order_release);
      arenaBuildPoisoned_.store(true, std::memory_order_release);
      return false;
    }
  } else if (sourceIndex != context->activeSource &&
             !(sourceIndex == context->activeSource + 1u &&
               context->activeSegment + 1u ==
                   context->batchLayouts[context->activeSource].segmentCount &&
               segmentIndex == 0u)) {
    context->noteFailure(CpuReadyArenaFailureClass::SegmentSelection,
                         sourceIndex, segmentIndex,
                         context->plannedActivePages(),
                         context->actualActiveCommands());
    context->failed.store(true, std::memory_order_release);
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    return false;
  }
  if (sourceIndex == context->activeSource &&
      segmentIndex > context->activeSegment + 1u) {
    context->noteFailure(CpuReadyArenaFailureClass::SegmentSelection,
                         sourceIndex, segmentIndex,
                         context->plannedActivePages(),
                         context->actualActiveCommands());
    context->failed.store(true, std::memory_order_release);
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    return false;
  }
  std::size_t globalSegment = segmentIndex;
  for (std::size_t i = 0; i < sourceIndex; ++i) {
    globalSegment += context->batchLayouts[i].segmentCount;
  }
  return selectCpuReadyArenaSegment(ticket, controlIndex, globalSegment);
}

bool CommandQueue::ArenaBuildContext::setCaptureNextRawRecords(
    std::span<const std::uint32_t> records) noexcept {
  if (!captureEnabled() || records.empty() ||
      !captureNextRawRecords.empty()) {
    return false;
  }
  std::uint32_t previous = 0u;
  for (std::size_t i = 0; i < records.size(); ++i) {
    if (records[i] >= captureRecordCount ||
        (i != 0u && records[i] <= previous)) {
      return false;
    }
    previous = records[i];
  }
  try {
    captureNextRawRecords.assign(records.begin(), records.end());
  } catch (...) {
    return false;
  }
  return true;
}

bool CommandQueue::ArenaBuildContext::captureSingleCommand() noexcept {
  if (!captureEnabled()) {
    return true;
  }
  if (captureNextRawRecords.size() != 1u) {
    return false;
  }
  try {
    captureCommandAnchors.push_back(CaptureCommandAnchor{
        .firstRecord = captureNextRawRecords.front(),
        .lastRecord = captureNextRawRecords.front(),
    });
  } catch (...) {
    return false;
  }
  captureNextRawRecords.clear();
  return true;
}

bool CommandQueue::ArenaBuildContext::captureDrawCommand(
    std::size_t first, std::size_t count) noexcept {
  if (!captureEnabled()) {
    return true;
  }
  if (count == 0u || first > captureNextRawRecords.size() ||
      count > captureNextRawRecords.size() - first) {
    return false;
  }
  try {
    captureCommandAnchors.push_back(CaptureCommandAnchor{
        .firstRecord = captureNextRawRecords[first],
        .lastRecord = captureNextRawRecords[first + count - 1u],
    });
  } catch (...) {
    return false;
  }
  return true;
}

bool CommandQueue::ArenaBuildContext::captureDirectDraw(
    bool appendedCommand) noexcept {
  if (!captureEnabled()) {
    return true;
  }
  if (captureNextRawRecords.size() != 1u) {
    return false;
  }
  if (appendedCommand) {
    if (!captureDrawCommand(0u, 1u)) {
      return false;
    }
    captureNextRawRecords.clear();
    return true;
  }
  const auto record = captureNextRawRecords.front();
  if (captureCommandAnchors.empty() ||
      record <= captureCommandAnchors.back().lastRecord) {
    return false;
  }
  captureCommandAnchors.back().lastRecord = record;
  captureNextRawRecords.clear();
  return true;
}

CommandQueue::ActiveArenaAppendResult CommandQueue::rejectIfActiveArena()
    noexcept {
  if (!arenaAdmissionActive_.load(std::memory_order_acquire)) {
    return ActiveArenaAppendResult::Inactive;
  }
  auto* context = activeArenaBuild_.load(std::memory_order_acquire);
  if (context) {
    context->noteFailure(CpuReadyArenaFailureClass::ActiveArenaRejected,
                         context->activeSourceIndex(),
                         context->activeSegmentIndex(),
                         context->plannedActivePages(),
                         context->actualActiveCommands());
    context->failed.store(true, std::memory_order_release);
  }
  arenaBuildPoisoned_.store(true, std::memory_order_release);
  return ActiveArenaAppendResult::Failed;
}

void CommandQueue::rejectActiveCpuReadyArenaSource() noexcept {
  (void)rejectIfActiveArena();
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveArenaDrawRun(
    core::CanonicalDrawState& state,
    const core::DrawUniformPayload& uniforms,
    std::span<const core::DrawParam> draws,
    std::span<const core::DrawParamPayloadView> payloads) noexcept {
  return appendActiveArena([&](ArenaBuildContext& context) {
    auto* assembler = context.activeAssembler();
    if (draws.empty()) {
      return true;
    }
    const auto backBuffer = state.hot.colorAttachments[0].handle;
    for (std::size_t i = 0; i < draws.size(); ++i) {
      const core::DirectReplayDrawInput input{
          .hot = &state.hot,
          .shaderLayout = &state.shaderLayout,
          .uniforms = &uniforms,
          .debug = state.debug,
          .draw = draws[i],
          .payload = drawPayloadAt(payloads, i),
      };
      if (!assembler || !withArenaTapeEmission(context, queryQueueIdentity_,
              [&] { return assembler->tryAppendDirectDraw(input); })) {
        return false;
      }
    }
    if (!context.captureSingleCommand()) {
      return false;
    }
    context.pendingBackBuffer = backBuffer;
    context.updatesBackBuffer = true;
    return true;
  });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveArenaDirectReplayDraw(
    const core::DirectReplayDrawInput& input) noexcept {
  return appendActiveArena([&](ArenaBuildContext& context) {
    auto* assembler = context.activeAssembler();
    const auto commandCount = assembler ? assembler->commandCount() : 0u;
    if (!assembler || !withArenaTapeEmission(context, queryQueueIdentity_,
            [&] { return assembler->tryAppendDirectDraw(input); }) ||
        !context.captureDirectDraw(
            assembler->commandCount() != commandCount)) {
      return false;
    }
    context.pendingBackBuffer = input.hot->colorAttachments[0].handle;
    context.updatesBackBuffer = true;
    return true;
  });
}

CommandQueue::ActiveArenaAppendResult CommandQueue::appendActiveArenaClear(
    const core::ClearDesc& value) noexcept {
  return appendActiveArena([&](ArenaBuildContext& context) {
    auto* assembler = context.activeAssembler();
    if (!assembler || !withArenaTapeEmission(context, queryQueueIdentity_,
            [&] { return assembler->tryAppendClear(value); })) {
      return false;
    }
    if (!context.captureSingleCommand()) {
      return false;
    }
    if (value.colorAttachments[0].handle) {
      context.pendingBackBuffer = value.colorAttachments[0].handle;
      context.updatesBackBuffer = true;
    }
    return true;
  });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveArenaSurfaceCopy(
    const core::SurfaceCopyDesc& value) noexcept {
  return appendActiveArena([&](ArenaBuildContext& context) {
    auto* assembler = context.activeAssembler();
    if (!assembler || !withArenaTapeEmission(context, queryQueueIdentity_,
            [&] { return assembler->tryAppendSurfaceCopy(value); })) {
      return false;
    }
    if (!context.captureSingleCommand()) {
      return false;
    }
    context.pendingBackBuffer = value.destination;
    context.updatesBackBuffer = true;
    return true;
  });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveArenaStretchRect(
    const core::StretchRectDesc& value) noexcept {
  return appendActiveArena([&](ArenaBuildContext& context) {
    auto* assembler = context.activeAssembler();
    if (!assembler || !withArenaTapeEmission(context, queryQueueIdentity_,
            [&] { return assembler->tryAppendStretchRect(value); })) {
      return false;
    }
    if (!context.captureSingleCommand()) {
      return false;
    }
    context.pendingBackBuffer = value.destination;
    context.updatesBackBuffer = true;
    return true;
  });
}

CommandQueue::ActiveArenaAppendResult CommandQueue::appendActiveArenaColorFill(
    const core::ColorFillDesc& value) noexcept {
  return appendActiveArena([&](ArenaBuildContext& context) {
    auto* assembler = context.activeAssembler();
    if (!assembler || !withArenaTapeEmission(context, queryQueueIdentity_,
            [&] { return assembler->tryAppendColorFill(value); })) {
      return false;
    }
    if (!context.captureSingleCommand()) {
      return false;
    }
    context.pendingBackBuffer = value.destination;
    context.updatesBackBuffer = true;
    return true;
  });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveArenaDepthResolve(
    const core::DepthResolveDesc& value) noexcept {
  return appendActiveArena([&](ArenaBuildContext& context) {
    auto* assembler = context.activeAssembler();
    return assembler && withArenaTapeEmission(context, queryQueueIdentity_,
        [&] { return assembler->tryAppendDepthResolve(value); }) &&
           context.captureSingleCommand();
  });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveArenaGenerateMipmaps(
    const core::GenerateMipmapsDesc& value) noexcept {
  return appendActiveArena([&](ArenaBuildContext& context) {
    auto* assembler = context.activeAssembler();
    return assembler && withArenaTapeEmission(context, queryQueueIdentity_,
        [&] { return assembler->tryAppendGenerateMipmaps(value); }) &&
           context.captureSingleCommand();
  });
}

core::DirectReplayDrawDisposition
CommandQueue::appendDirectChunkSlotDrawBorrowed(
    void* state, const core::DirectReplayDrawInput& input) noexcept {
  auto* lease = static_cast<DirectChunkSlotReplayLease*>(state);
  if (!lease || !lease->queue_ || !lease->directRangeAppendLive_ ||
      !lease->directAssembler_ || !lease->directContext_ ||
      lease->ownerThread_ != std::this_thread::get_id() ||
      lease->directContext_->failed || !input.valid() ||
      !lease->directAssembler_->good()) {
    return core::DirectReplayDrawDisposition::AcceptedFailStop;
  }
  auto& assembler = *lease->directAssembler_;
  if (!withDirectTapeEmission(*lease->directContext_, lease->queue_->queryQueueIdentity_,
          [&] { return assembler.tryAppendDirectDraw(input); })) {
    lease->directContext_->failed = true;
    return core::DirectReplayDrawDisposition::AcceptedFailStop;
  }
  lease->directContext_->pendingBackBuffer =
      input.hot->colorAttachments[0].handle;
  lease->directContext_->updatesBackBuffer = true;
  // This callback intentionally does not touch queue timing/probe state: it
  // runs outside the queue lock and the direct range owns one pre-reserved
  // slot.
  return core::DirectReplayDrawDisposition::Appended;
}

core::DirectReplayDrawDisposition
CommandQueue::appendActiveDirectChunkSlotDraw(
    const core::DirectReplayDrawInput& input) noexcept {
  const auto result = appendActiveDirectChunkSlot(
      [&](DirectChunkSlotBuildContext& context,
          core::TransactionalChunkSlotAssembler& assembler) noexcept {
        const auto commandCount = assembler.commandCount();
        if (!withDirectTapeEmission(context, queryQueueIdentity_,
                [&] { return assembler.tryAppendDirectDraw(input); })) return false;
        context.pendingBackBuffer = input.hot->colorAttachments[0].handle;
        context.updatesBackBuffer = true;
        if (assembler.commandCount() != commandCount) {
          noteCurrentSlotCommandAppendStartedUnlocked(*this);
        }
        // The destination is still private. Resource-use watermarks are
        // publication effects and therefore belong to
        // commitDirectChunkSlotReplay(), which validates the exact ticket and
        // marks both the imported closure and the final payload view. Marking
        // here would survive rollback and contaminate a later compatibility
        // replay of the same raw source.
        return true;
      });
  switch (result) {
  case ActiveArenaAppendResult::Inactive:
    return core::DirectReplayDrawDisposition::LegacyUnsupported;
  case ActiveArenaAppendResult::Appended:
    return core::DirectReplayDrawDisposition::Appended;
  case ActiveArenaAppendResult::Failed:
    return core::DirectReplayDrawDisposition::AcceptedFailStop;
  }
  return core::DirectReplayDrawDisposition::AcceptedFailStop;
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveDirectChunkSlotClear(
    const core::ClearDesc& value) noexcept {
  // ClearDesc owns its nested rect vector. Make that ownership transfer
  // before the assembler reserves the destination so direct replay performs
  // no nested-vector allocation after reservation.
  if (!activeDirectChunkSlotBuild_.load(std::memory_order_acquire)) {
    return ActiveArenaAppendResult::Inactive;
  }
  core::ClearDesc owned;
  try {
    owned = value;
  } catch (...) {
    return appendActiveDirectChunkSlot(
        [](DirectChunkSlotBuildContext&,
           core::TransactionalChunkSlotAssembler&) noexcept {
          return false;
        });
  }
  // Borrowed path: the transaction's owning thread appends straight into the
  // queue-owned assembler with no mutex reacquisition and no queue timing
  // state. Publication-time effects -- resource marks, back-buffer promotion,
  // the slot command-append note -- stay in commitDirectChunkSlotReplay,
  // which already performs them once against the authenticated ticket.
  if (auto borrowed = borrowedDirectChunkSlotAppend()) {
    // Read the attachment before the move. ClearDesc moves only its nested
    // rect vector today, so reading it afterwards is currently correct, but a
    // future moved member behind colorAttachments would break that silently.
    const auto colorAttachment = owned.colorAttachments[0].handle;
    if (!withDirectTapeEmission(*borrowed.context, queryQueueIdentity_,
            [&] { return borrowed.assembler->tryAppendClear(std::move(owned)); })) {
      borrowed.poison();
      return ActiveArenaAppendResult::Failed;
    }
    if (colorAttachment) {
      borrowed.context->pendingBackBuffer = colorAttachment;
      borrowed.context->updatesBackBuffer = true;
    }
    return ActiveArenaAppendResult::Appended;
  }
  return appendActiveDirectChunkSlot(
      [this, owned = std::move(owned)](DirectChunkSlotBuildContext& context,
          core::TransactionalChunkSlotAssembler& assembler) mutable noexcept {
        const auto colorAttachment = owned.colorAttachments[0].handle;
        if (!withDirectTapeEmission(context, queryQueueIdentity_,
                [&] { return assembler.tryAppendClear(std::move(owned)); })) return false;
        noteCurrentSlotCommandAppendStartedUnlocked(*this);
        if (colorAttachment) {
          context.pendingBackBuffer = colorAttachment;
          context.updatesBackBuffer = true;
        }
        return true;
      });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveDirectChunkSlotSurfaceCopy(
    const core::SurfaceCopyDesc& value) noexcept {
  if (auto borrowed = borrowedDirectChunkSlotAppend()) {
    if (!withDirectTapeEmission(*borrowed.context, queryQueueIdentity_,
            [&] { return borrowed.assembler->tryAppendSurfaceCopy(value); })) {
      borrowed.poison();
      return ActiveArenaAppendResult::Failed;
    }
    borrowed.context->pendingBackBuffer = value.destination;
    borrowed.context->updatesBackBuffer = true;
    return ActiveArenaAppendResult::Appended;
  }
  return appendActiveDirectChunkSlot(
      [&](DirectChunkSlotBuildContext& context,
          core::TransactionalChunkSlotAssembler& assembler) noexcept {
        if (!withDirectTapeEmission(context, queryQueueIdentity_,
                [&] { return assembler.tryAppendSurfaceCopy(value); })) return false;
        noteCurrentSlotCommandAppendStartedUnlocked(*this);
        context.pendingBackBuffer = value.destination;
        context.updatesBackBuffer = true;
        return true;
      });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveDirectChunkSlotStretchRect(
    const core::StretchRectDesc& value) noexcept {
  if (auto borrowed = borrowedDirectChunkSlotAppend()) {
    if (!withDirectTapeEmission(*borrowed.context, queryQueueIdentity_,
            [&] { return borrowed.assembler->tryAppendStretchRect(value); })) {
      borrowed.poison();
      return ActiveArenaAppendResult::Failed;
    }
    borrowed.context->pendingBackBuffer = value.destination;
    borrowed.context->updatesBackBuffer = true;
    return ActiveArenaAppendResult::Appended;
  }
  return appendActiveDirectChunkSlot(
      [&](DirectChunkSlotBuildContext& context,
          core::TransactionalChunkSlotAssembler& assembler) noexcept {
        if (!withDirectTapeEmission(context, queryQueueIdentity_,
                [&] { return assembler.tryAppendStretchRect(value); })) return false;
        noteCurrentSlotCommandAppendStartedUnlocked(*this);
        context.pendingBackBuffer = value.destination;
        context.updatesBackBuffer = true;
        return true;
      });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveDirectChunkSlotColorFill(
    const core::ColorFillDesc& value) noexcept {
  if (auto borrowed = borrowedDirectChunkSlotAppend()) {
    if (!withDirectTapeEmission(*borrowed.context, queryQueueIdentity_,
            [&] { return borrowed.assembler->tryAppendColorFill(value); })) {
      borrowed.poison();
      return ActiveArenaAppendResult::Failed;
    }
    borrowed.context->pendingBackBuffer = value.destination;
    borrowed.context->updatesBackBuffer = true;
    return ActiveArenaAppendResult::Appended;
  }
  return appendActiveDirectChunkSlot(
      [&](DirectChunkSlotBuildContext& context,
          core::TransactionalChunkSlotAssembler& assembler) noexcept {
        if (!withDirectTapeEmission(context, queryQueueIdentity_,
                [&] { return assembler.tryAppendColorFill(value); })) return false;
        noteCurrentSlotCommandAppendStartedUnlocked(*this);
        context.pendingBackBuffer = value.destination;
        context.updatesBackBuffer = true;
        return true;
      });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveDirectChunkSlotDepthResolve(
    const core::DepthResolveDesc& value) noexcept {
  if (auto borrowed = borrowedDirectChunkSlotAppend()) {
    // The destination is the INTZ depth texture, not the present back buffer,
    // so the pending back buffer is deliberately untouched -- this mirrors
    // CommandQueue::submitDepthResolve.
    return withDirectTapeEmission(*borrowed.context, queryQueueIdentity_,
        [&] { return borrowed.assembler->tryAppendDepthResolve(value); })
               ? ActiveArenaAppendResult::Appended
               : (borrowed.poison(), ActiveArenaAppendResult::Failed);
  }
  return appendActiveDirectChunkSlot(
      [&](DirectChunkSlotBuildContext& context,
          core::TransactionalChunkSlotAssembler& assembler) noexcept {
        if (!withDirectTapeEmission(context, queryQueueIdentity_,
                [&] { return assembler.tryAppendDepthResolve(value); })) return false;
        noteCurrentSlotCommandAppendStartedUnlocked(*this);
        return true;
      });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveDirectChunkSlotGenerateMipmaps(
    const core::GenerateMipmapsDesc& value) noexcept {
  if (auto borrowed = borrowedDirectChunkSlotAppend()) {
    return withDirectTapeEmission(*borrowed.context, queryQueueIdentity_,
        [&] { return borrowed.assembler->tryAppendGenerateMipmaps(value); })
               ? ActiveArenaAppendResult::Appended
               : (borrowed.poison(), ActiveArenaAppendResult::Failed);
  }
  return appendActiveDirectChunkSlot(
      [&](DirectChunkSlotBuildContext& context,
          core::TransactionalChunkSlotAssembler& assembler) noexcept {
        if (!withDirectTapeEmission(context, queryQueueIdentity_,
                [&] { return assembler.tryAppendGenerateMipmaps(value); })) return false;
        noteCurrentSlotCommandAppendStartedUnlocked(*this);
        return true;
      });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::appendActiveDirectChunkSlotPresent(
    core::SwapDesc value, BoundaryPolicy boundaryPolicy,
    bool tokenStashed) noexcept {
  return appendActiveDirectChunkSlot(
      [this, value = std::move(value), boundaryPolicy,
       tokenStashed](DirectChunkSlotBuildContext& context,
                     core::TransactionalChunkSlotAssembler&) mutable noexcept {
        if (context.presentAppended) return false;
        const core::Handle fallback = context.updatesBackBuffer
            ? context.pendingBackBuffer
            : context.initialBackBuffer;
        const core::Handle sourceHandle =
            core::metalqueue::selectPresentSourceHandle(value, fallback);
        perf::countPresentSourceSelection(
            static_cast<bool>(value.sourceSurface),
            sourceHandle.value != 0 && sourceHandle == fallback);
        // The context owns token cleanup until commit publishes the slot.
        context.pendingPresentId = value.presentId;
        context.pendingPresentDesc = std::move(value);
        context.pendingPresentSource = sourceHandle;
        context.pendingPresentBoundaryPolicy = boundaryPolicy;
        context.presentAppended = true;
        context.presentTokenStashed = tokenStashed;
        if (auto* observer = render::activeTapeEmissionObserver)
          observer->stagePresent({queryQueueIdentity_, context.ticket.id.index,
              context.ticket.id.generation, context.ticket.storage.generation});
        return true;
      });
}

std::optional<std::uint64_t>
CommandQueue::validateActiveDirectChunkSlotPresent() noexcept {
  auto* context = activeDirectChunkSlotBuild_.load(
      std::memory_order_acquire);
  if (!context) return std::nullopt;
  std::lock_guard lock(mutex_);
  if (!directChunkSlotBuildContext_ ||
      &*directChunkSlotBuildContext_ != context ||
      context->ownerThread != std::this_thread::get_id() ||
      context->failed || !context->assembler || context->presentAppended ||
      context->controlIndex >= slots_.size() || !writingSlot_ ||
      *writingSlot_ != context->controlIndex) {
    if (directChunkSlotBuildContext_ &&
        &*directChunkSlotBuildContext_ == context) {
      context->failed = true;
    }
    return std::nullopt;
  }
  const auto& control = slots_[context->controlIndex];
  const auto* payload = cpuReadyTape_.resolveForWrite(
      core::CpuReadyPublicationTicket{
          .id = control.sourceId,
          .storage = control.storage,
      });
  if (control.state != core::ChunkSlot::State::Writing ||
      control.sourceId != context->ticket.id ||
      control.storage != context->ticket.storage ||
      payload != control.payload) {
    context->failed = true;
    return std::nullopt;
  }
  return context->ticket.seqId;
}

CommandQueue::ActiveArenaAppendResult CommandQueue::appendActiveArenaPresent(
    core::SwapDesc value, BoundaryPolicy boundaryPolicy,
    bool tokenStashed) noexcept {
  return appendActiveArena([&](ArenaBuildContext& context) {
    auto* builder = context.activeBuilder();
    if (!builder || context.presentAppended) {
      return false;
    }
    const core::Handle fallback = context.updatesBackBuffer
        ? context.pendingBackBuffer
        : context.initialBackBuffer;
    const core::Handle sourceHandle =
        core::metalqueue::selectPresentSourceHandle(value, fallback);
    perf::countPresentSourceSelection(
        static_cast<bool>(value.sourceSurface),
        sourceHandle.value != 0 && sourceHandle == fallback);

    // Record cleanup responsibility before the append: if capacity or command
    // validation fails, lease abort remains the single token-removal path.
    context.pendingPresentId = value.presentId;
    context.pendingPresentDesc = value;
    context.pendingPresentBoundaryPolicy = boundaryPolicy;
    context.presentAppended = true;
    context.presentTokenStashed = tokenStashed;
    return withArenaTapeEmission(context, queryQueueIdentity_, [&] {
      return builder->tryAppendPresentCommand(core::PresentCommandRecord{
          .present = std::move(value),
          .presentSource = sourceHandle,
      });
    }) && context.captureSingleCommand();
  });
}

CommandQueue::ActiveArenaAppendResult
CommandQueue::deferActiveArenaFlush() noexcept {
  return appendActiveArena([](ArenaBuildContext& context) {
    if (!context.presentAppended) {
      return false;
    }
    context.flushAfterPublication = true;
    return true;
  });
}

bool CommandQueue::publishCpuReadyArenaSource(
    core::CpuReadyPublicationTicket ticket,
    std::size_t controlIndex,
    std::span<const core::ChunkHandleEntry> resources,
    CpuReadyCaptureIdentity* captureIdentity) noexcept {
  auto* context = activeArenaBuild_.load(std::memory_order_acquire);
  if (!context || context->reservation.ticket != ticket ||
      context->ownerThread != std::this_thread::get_id() ||
      context->failed.load(std::memory_order_acquire) ||
      context->controlIndex != controlIndex ||
      context->activeSegment + 1u != context->layout.segmentCount) {
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    abortCpuReadyArenaSource(ticket, controlIndex);
    return false;
  }
  if (captureIdentity) {
    *captureIdentity = {};
  }
  for (std::size_t i = 0; i < context->layout.segmentCount; ++i) {
    if (!context->assemblers[i] || !context->assemblers[i]->prepare()) {
      arenaBuildPoisoned_.store(true, std::memory_order_release);
      abortCpuReadyArenaSource(ticket, controlIndex);
      return false;
    }
  }

  // Capture attribution is built from the exact immutable blocks owned by
  // this ticket after their builders publish, but before Ready visibility lets
  // the encode thread reorder or reclaim them. Failure invalidates only the
  // diagnostic sidecar; it never changes rendering or publication.
  CpuReadyCaptureIdentity captured{};
  bool capturedValid = captureIdentity == nullptr;
  if (captureIdentity && context->captureEnabled() &&
      context->captureNextRawRecords.empty()) {
    try {
      std::array<const core::ArenaSourcePayloadBlock*,
                 core::kMaxArenaSourcePayloadSegments> blocks{};
      for (std::size_t i = 0; i < context->layout.segmentCount; ++i) {
        blocks[i] = context->reservation.arenaPayloads[i];
      }
      core::ArenaSourcePayloadChain chain;
      capturedValid = chain.initialize(
          std::span(blocks).first(context->layout.segmentCount));
      const core::SourcePayloadView payload(chain);
      capturedValid = capturedValid && payload.valid() &&
          payload.commandCount() == context->captureCommandAnchors.size();
      framegraph::FrameGraph graph;
      if (capturedValid) {
        framegraph::buildFrameGraph(payload, ticket.sourceOrdinal, graph);
      }
      std::vector<std::uint32_t> commandPass;
      if (capturedValid) {
        commandPass.assign(payload.commandCount(),
                           std::numeric_limits<std::uint32_t>::max());
        for (std::size_t passIndex = 0; passIndex < graph.passes.size();
             ++passIndex) {
          const auto& pass = graph.passes[passIndex];
          if (pass.commands.first > graph.commands.size() ||
              pass.commands.count >
                  graph.commands.size() - pass.commands.first) {
            capturedValid = false;
            break;
          }
          for (std::size_t local = 0; local < pass.commands.count; ++local) {
            const auto commandIndex =
                graph.commands[pass.commands.first + local].command_index;
            if (commandIndex >= commandPass.size() ||
                commandPass[commandIndex] !=
                    std::numeric_limits<std::uint32_t>::max()) {
              capturedValid = false;
              break;
            }
            commandPass[commandIndex] = static_cast<std::uint32_t>(passIndex);
          }
          if (!capturedValid) {
            break;
          }
        }
        capturedValid = capturedValid && std::none_of(
            commandPass.begin(), commandPass.end(), [](std::uint32_t value) {
              return value == std::numeric_limits<std::uint32_t>::max();
            });
      }
      if (capturedValid) {
        captured.sourceOrdinal = ticket.sourceOrdinal;
        captured.seqId = ticket.seqId;
        captured.firstRecord = 0u;
        captured.recordCount = context->captureRecordCount;
        std::uint32_t nextRecord = 0u;
        for (std::size_t commandIndex = 0;
             commandIndex < context->captureCommandAnchors.size();
             ++commandIndex) {
          const auto& anchor = context->captureCommandAnchors[commandIndex];
          const auto passIndex = commandPass[commandIndex];
          const bool last =
              commandIndex + 1u == context->captureCommandAnchors.size();
          const std::uint32_t endRecord = last
              ? context->captureRecordCount
              : anchor.lastRecord + 1u;
          if (anchor.firstRecord < nextRecord ||
              anchor.lastRecord < anchor.firstRecord ||
              endRecord <= nextRecord ||
              endRecord > context->captureRecordCount ||
              passIndex >= graph.passes.size()) {
            capturedValid = false;
            break;
          }
          const std::uint32_t passKind =
              static_cast<std::uint32_t>(graph.passes[passIndex].kind) + 1u;
          if (!captured.ranges.empty() &&
              captured.ranges.back().dagPassIndex == passIndex &&
              captured.ranges.back().passKind == passKind &&
              captured.ranges.back().logicalPassId ==
                  static_cast<std::uint64_t>(passIndex) + 1u &&
              captured.ranges.back().firstRecord +
                      captured.ranges.back().recordCount ==
                  nextRecord) {
            captured.ranges.back().recordCount += endRecord - nextRecord;
          } else {
            captured.ranges.push_back(CpuReadyCapturePassRange{
                .firstRecord = nextRecord,
                .recordCount = endRecord - nextRecord,
                .dagPassIndex = passIndex,
                .passKind = passKind,
                .logicalPassId = static_cast<std::uint64_t>(passIndex) + 1u,
            });
          }
          nextRecord = endRecord;
        }
        capturedValid = capturedValid && nextRecord == captured.recordCount &&
                        captured.valid();
      }
    } catch (...) {
      capturedValid = false;
    }
  }

  // Phase 1 fixes the exact transaction and immutable published payload while
  // holding the scheduling mutex. `publishing` keeps every producer path out
  // until phase 3 seals or fail-stops this same capability.
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    // skipHold: two explicit lock.unlock() calls below are each followed by
    // more work (abortCpuReadyArenaSource()) before returning, so a single
    // "hold" duration measured from acquisition to this scope's exit would
    // overcount past the real unlock on those paths.
    QueueMutexProbeScope qmxScope(
        qmxBegin, &mutex_, "publish_cpu_ready_arena_source_phase1", /*skipHold=*/true);
    if (controlIndex >= slots_.size() || !arenaBuildContext_ ||
        &*arenaBuildContext_ != context ||
        activeArenaBuild_.load(std::memory_order_relaxed) != context ||
        context->reservation.ticket != ticket ||
        context->controlIndex != controlIndex ||
        context->failed.load(std::memory_order_acquire)) {
      lock.unlock();
      abortCpuReadyArenaSource(ticket, controlIndex);
      return false;
    }
    const auto& control = slots_[controlIndex];
    if (control.state != core::ChunkSlot::State::Writing ||
        control.sourceId != ticket.id || control.storage != ticket.storage) {
      lock.unlock();
      abortCpuReadyArenaSource(ticket, controlIndex);
      return false;
    }
    context->publishing.store(true, std::memory_order_release);
  }

  // Resource retention is deliberately outside the scheduling lock (§5.4).
  // The arena owner and view remain pinned by the active strict transaction.
  for (std::size_t i = 0; i < context->layout.segmentCount; ++i) {
    const core::SourcePayloadView payloadView(
        *context->reservation.arenaPayloads[i]);
    if (testOnlyForceNextCpuReadyArenaValidationFailure_) {
      testOnlyForceNextCpuReadyArenaValidationFailure_ = false;
      context->noteFailure(CpuReadyArenaFailureClass::Validation, 0u, i);
      arenaBuildPoisoned_.store(true, std::memory_order_release);
      abortCpuReadyArenaSource(ticket, controlIndex);
      return false;
    }
    if (!payloadView.valid() ||
        !validateArenaDrawAdmissionSnapshots(pool_, payloadView)) {
      context->noteFailure(CpuReadyArenaFailureClass::Validation, 0u, i);
      arenaBuildPoisoned_.store(true, std::memory_order_release);
      abortCpuReadyArenaSource(ticket, controlIndex);
      return false;
    }
  }
  markChunkResourcesWithExactSeq(pool_, resources, ticket.seqId);
  for (std::size_t i = 0; i < context->layout.segmentCount; ++i) {
    const core::SourcePayloadView payloadView(
        *context->reservation.arenaPayloads[i]);
    markArenaSourceResources(pool_, payloadView, ticket.seqId);
  }
  if (testOnlyForceNextCpuReadyArenaResourceRetainFailure_) {
    testOnlyForceNextCpuReadyArenaResourceRetainFailure_ = false;
    context->noteFailure(CpuReadyArenaFailureClass::ResourceRetain);
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    abortCpuReadyArenaSource(ticket, controlIndex);
    return false;
  }
  // Resource marks are issued once for the source-wide closure (plus each
  // segment's payload references), so every segment evidence carries the
  // same exact source-level retain claim rather than counting the base
  // resource entries once per physical segment.
  ArenaResourceRetainDigest retained;
  retained.add(resources);
  for (std::size_t i = 0; i < context->layout.segmentCount; ++i) {
    retained.add(core::SourcePayloadView(
        *context->reservation.arenaPayloads[i]));
  }
  for (std::size_t i = 0; i < context->layout.segmentCount; ++i) {
    const auto& segment = context->layout.segments[i];
    const auto& sourceTicket = context->reservation.ticket;
    if (!context->assemblers[i]->bindCommitEvidence(
        core::ArenaCommitEvidence(
                core::ArenaLiveTransactionToken(context),
                sourceTicket.rawOrdinal,
                sourceTicket.sourceOrdinal, sourceTicket.seqId,
                sourceTicket.buildGeneration, sourceTicket.id.generation,
                sourceTicket.storage.generation,
                static_cast<std::uint32_t>(context->controlIndex),
                sourceTicket.storage.firstPage, sourceTicket.storage.pageCount,
                static_cast<std::uint32_t>(i),
                static_cast<std::uint32_t>(context->layout.segmentCount),
                segment.layout.usedBytes, retained.count, retained.hash)) ||
        !context->assemblers[i]->commitEvidenceMatches(
            context, sourceTicket.rawOrdinal, sourceTicket.sourceOrdinal,
            sourceTicket.seqId, sourceTicket.buildGeneration,
            sourceTicket.id.generation, sourceTicket.storage.generation,
            static_cast<std::uint32_t>(context->controlIndex),
            sourceTicket.storage.firstPage, sourceTicket.storage.pageCount,
            static_cast<std::uint32_t>(i),
            static_cast<std::uint32_t>(context->layout.segmentCount),
            segment.layout.usedBytes, retained.count, retained.hash) ||
        !context->assemblers[i]->commit()) {
      context->noteFailure(CpuReadyArenaFailureClass::Publication, 0u, i);
      arenaBuildPoisoned_.store(true, std::memory_order_release);
      abortCpuReadyArenaSource(ticket, controlIndex);
      return false;
    }
  }

  // Phase 3 revalidates the same ticket/context/control after marking. No
  // writer can advance either ring while arenaAdmissionActive_ remains set.
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold: explicit lock.unlock() calls below (both the early-fail paths
  // and the success path) are each followed by more work before returning,
  // so a single "hold" duration would not be meaningful.
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "publish_cpu_ready_arena_source_phase3", /*skipHold=*/true);
  if (controlIndex >= slots_.size() || !arenaBuildContext_ ||
      &*arenaBuildContext_ != context ||
      activeArenaBuild_.load(std::memory_order_relaxed) != context ||
      context->reservation.ticket != ticket ||
      context->controlIndex != controlIndex ||
      !context->publishing.load(std::memory_order_acquire) ||
      context->failed.load(std::memory_order_acquire)) {
    lock.unlock();
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    abortCpuReadyArenaSource(ticket, controlIndex);
    return false;
  }
  auto& control = slots_[controlIndex];
  if (testOnlyForceNextCpuReadyArenaPublicationFailure_) {
    testOnlyForceNextCpuReadyArenaPublicationFailure_ = false;
    context->noteFailure(CpuReadyArenaFailureClass::Publication);
    lock.unlock();
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    abortCpuReadyArenaSource(ticket, controlIndex);
    return false;
  }
  if (control.state != core::ChunkSlot::State::Writing ||
      control.sourceId != ticket.id || control.storage != ticket.storage ||
      !cpuReadyTape_.sealAndPublish(ticket, controlIndex,
                                   context->layout.usedBytes)) {
    context->noteFailure(CpuReadyArenaFailureClass::Publication);
    lock.unlock();
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    abortCpuReadyArenaSource(ticket, controlIndex);
    return false;
  }
  queueLifecycle_.recordCpuReadySupplyPublished(
      core::CpuReadyTape::PayloadKind::Arena, ticket.id, ticket.storage,
      static_cast<std::uint32_t>(controlIndex), ticket.seqId);
  if (pipelineLifecycleObservationEnabled_) {
    queueLifecycle_.recordPipelineSourcePublication(
        core::CpuReadyTape::PayloadKind::Arena,
        core::CpuReadyTape::SourceRef{.id = ticket.id, .storage = ticket.storage},
        core::CpuReadyAdmissionIdentity{
            .rawOrdinal = ticket.rawOrdinal,
            .sourceOrdinal = ticket.sourceOrdinal,
            .seqId = ticket.seqId,
            .buildGeneration = ticket.buildGeneration,
            .producerIdentity = ticket.producerIdentity},
        context->layout.usedBytes);
  }
  control.seqId = ticket.seqId;
  control.state = core::ChunkSlot::State::Pending;
  if (tapeRuntimeObserver_)
    observeTapeRuntimePublicationLocked({.id = ticket.id, .storage = ticket.storage});
  if (captureIdentity && capturedValid &&
      encoders::captureColorAttachmentObservationEnabled()) {
    // The queue lock still excludes Ready consumption. Registering after the
    // replay-side identity ledger append would race the encode thread.
    encoders::recordCaptureColorAttachmentSource(
        reinterpret_cast<std::uintptr_t>(&pool_), ticket);
  }
  lastCommittedSeqId_ = ticket.seqId;
  ++inflightCount_;
  writeIndex_ = (controlIndex + 1) % slots_.size();
  if (context->updatesBackBuffer) {
    currentBackBuffer_ = context->pendingBackBuffer;
  }
  const bool hasPublishedPresent = context->presentAppended;
  const auto publishedPresentDesc = context->pendingPresentDesc;
  const auto publishedPresentBoundaryPolicy =
      context->pendingPresentBoundaryPolicy;
  const bool flushAfterPublication = context->flushAfterPublication;
  const auto nextQueuedRawOrdinalHint =
      context->nextQueuedRawOrdinalHint;
  // Ready publication transfers any stashed drawable token's cleanup
  // obligation from the build context to normal encoded-Present consumption.
  context->presentTokenStashed = false;
  activeArenaBuild_.store(nullptr, std::memory_order_release);
  arenaBuildContext_.reset();
  arenaAdmissionActive_.store(false, std::memory_order_release);
  advanceCpuReadyNextSourceIntentLocked(
      ticket.sourceOrdinal, ticket.seqId, 1u, nextQueuedRawOrdinalHint,
      hasPublishedPresent);
  recordCpuReadyTapeStats(cpuReadyTape_);
  queueLifecycle_.noteCpuReadyCapacityProgress();
  schedulingProgressWatchdog_.notePublished(ticket.seqId,
                                             hasPublishedPresent);
  lock.unlock();
  writeCv_.notify_all();
  if (hasPublishedPresent) {
    noteCopyMaterializationPublishedPresent();
    if (publishedPresentBoundaryPolicy ==
        BoundaryPolicy::DeferredPresentCompletion) {
      PerfScope stageScope(perf::countSubmitPresentBoundaryCpuTime);
      drainDeferredPresentBoundary();
    }
    applyPublishedPresentBoundary(ticket.seqId, publishedPresentDesc,
                                  publishedPresentBoundaryPolicy);
  }
  if (flushAfterPublication) {
    submitFlush();
  }
  if (captureIdentity && capturedValid) {
    *captureIdentity = std::move(captured);
  }
  return true;
}

CommandQueue::CpuReadyArenaPublishStatus
CommandQueue::publishCpuReadyArenaBatch(
    core::CpuReadyPublicationTicket ticket,
    std::span<const core::ChunkHandleEntry> resources,
    CpuReadyCaptureIdentityBatch* captureIdentity) noexcept {
  auto* context = activeArenaBuild_.load(std::memory_order_acquire);
  if (!context || !context->batchMode || context->reservation.ticket != ticket ||
      context->ownerThread != std::this_thread::get_id()) {
    abortCpuReadyArenaBatch(ticket);
    return CpuReadyArenaPublishStatus::FailStopped;
  }
  const auto rememberFailure = [&]() noexcept {
    std::lock_guard lock(mutex_);
    lastCpuReadyArenaFailure_ = context->firstFailure();
  };
  if (context->failed.load(std::memory_order_acquire)) {
    rememberFailure();
    const auto status = abortCpuReadyArenaBatch(ticket, false);
    return status == CpuReadyArenaBatchAbortStatus::RolledBack
               ? CpuReadyArenaPublishStatus::RecoverableFailure
               : CpuReadyArenaPublishStatus::FailStopped;
  }
  bool forcedPostSemanticFailure = false;
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    QueueMutexProbeScope qmxScope(
        qmxBegin, &mutex_, "publish_cpu_ready_arena_batch_phase1", /*skipHold=*/true);
    if (!arenaBuildContext_ || &*arenaBuildContext_ != context ||
        activeArenaBuild_.load(std::memory_order_relaxed) != context) {
      lock.unlock();
      abortCpuReadyArenaBatch(ticket);
      return CpuReadyArenaPublishStatus::FailStopped;
    }
    for (std::size_t i = 0; i < context->sourceCount; ++i) {
      const auto index = context->batchControlIndices[i];
      const auto& reservation = context->batchReservations[i];
      if (index >= slots_.size() ||
          slots_[index].state != core::ChunkSlot::State::Writing ||
          slots_[index].sourceId != reservation.id ||
          slots_[index].storage != reservation.storage) {
        lock.unlock();
        abortCpuReadyArenaBatch(ticket);
        return CpuReadyArenaPublishStatus::FailStopped;
      }
    }
    if (testOnlyForceNextCpuReadyArenaPostSemanticPublishFailure_) {
      testOnlyForceNextCpuReadyArenaPostSemanticPublishFailure_ = false;
      forcedPostSemanticFailure = true;
      context->noteFailure(CpuReadyArenaFailureClass::InjectedPostSemanticPublish,
                           context->activeSourceIndex(),
                           context->activeSegmentIndex(),
                           context->plannedActivePages(),
                           context->actualActiveCommands());
      context->failed.store(true, std::memory_order_release);
    }
    context->publishing.store(true, std::memory_order_release);
  }
  if (forcedPostSemanticFailure) {
    rememberFailure();
    const auto status = abortCpuReadyArenaBatch(ticket, false);
    return status == CpuReadyArenaBatchAbortStatus::RolledBack
               ? CpuReadyArenaPublishStatus::RecoverableFailure
               : CpuReadyArenaPublishStatus::FailStopped;
  }
  CpuReadyCaptureIdentityBatch captured{};
  bool payloadSealed = true;
  bool eventPlanValid = false;
  bool capturedValid = false;
  // These are deliberately owned by this call.  The planner and optional
  // capture sidecar both consume the same value-owned source views; no view
  // can outlive the pre-effect proof.
  std::vector<framegraph::MultiSourcePlanningSource> sources;
  std::vector<core::ArenaSourcePayloadChain> chains;
  std::uint32_t commandBase = 0;
  const auto rollbackPreEffect = [&](CpuReadyArenaFailureClass failureClass,
                                     std::size_t source =
                                         std::numeric_limits<std::size_t>::max(),
                                     std::size_t segment =
                                         std::numeric_limits<std::size_t>::max()) noexcept {
    if (source == std::numeric_limits<std::size_t>::max()) {
      source = context->activeSourceIndex();
    }
    if (segment == std::numeric_limits<std::size_t>::max()) {
      segment = context->activeSegmentIndex();
    }
    context->noteFailure(failureClass, source, segment,
                         context->plannedActivePages(),
                         context->actualActiveCommands());
    rememberFailure();
    const auto status = abortCpuReadyArenaBatch(ticket, false);
    return status == CpuReadyArenaBatchAbortStatus::RolledBack
               ? CpuReadyArenaPublishStatus::RecoverableFailure
               : CpuReadyArenaPublishStatus::FailStopped;
  };
  try {
    for (std::size_t source = 0; source < context->sourceCount; ++source) {
      const auto& layout = context->batchLayouts[source];
      for (std::size_t segment = 0; segment < layout.segmentCount;
           ++segment) {
        if (!context->batchAssemblers[source][segment] ||
            !context->batchAssemblers[source][segment]->prepare()) {
          context->noteFailure(CpuReadyArenaFailureClass::PayloadSeal,
                               source, segment,
                               context->plannedActivePages(),
                               context->actualActiveCommands());
          payloadSealed = false;
          break;
        }
      }
      if (!payloadSealed) break;
    }
    if (payloadSealed) {
      sources.resize(context->sourceCount);
      chains.resize(context->sourceCount);
      for (std::size_t source = 0; source < context->sourceCount; ++source) {
        std::array<const core::ArenaSourcePayloadBlock*,
                   core::kMaxArenaSourcePayloadSegments>
            blocks{};
        for (std::size_t segment = 0;
             segment < context->batchLayouts[source].segmentCount; ++segment) {
          blocks[segment] =
              context->batchReservations[source].arenaPayloads[segment];
        }
        if (!chains[source].initialize(std::span(blocks).first(
                context->batchLayouts[source].segmentCount))) {
          context->noteFailure(CpuReadyArenaFailureClass::PayloadSeal,
                               source, 0u, context->plannedActivePages(),
                               context->actualActiveCommands());
          payloadSealed = false;
          break;
        }
        sources[source].payload = core::SourcePayloadView(chains[source]);
        if (!sources[source].payload.valid() ||
            commandBase > std::numeric_limits<std::uint32_t>::max() -
                               sources[source].payload.commandCount()) {
          context->noteFailure(CpuReadyArenaFailureClass::PayloadSeal,
                               source, 0u, context->plannedActivePages(),
                               context->actualActiveCommands());
          payloadSealed = false;
          break;
        }
        commandBase += static_cast<std::uint32_t>(
            sources[source].payload.commandCount());
      }
      if (payloadSealed) {
        // SegmentSerial admission always gets the same event-wide proof,
        // regardless of whether an identity sidecar was requested.
        eventPlanValid = framegraph::planMultiSourcePassCoalesceReplay(
                             sources)
                             .valid();
        if (!eventPlanValid) {
          context->noteFailure(CpuReadyArenaFailureClass::Planner,
                               context->activeSourceIndex(),
                               context->activeSegmentIndex(),
                               context->plannedActivePages(),
                               context->actualActiveCommands());
        }
        if (testOnlyForceNextCpuReadyArenaPlannerInvalid_) {
          testOnlyForceNextCpuReadyArenaPlannerInvalid_ = false;
          eventPlanValid = false;
        }
        if (testOnlyObserveNextCpuReadyArenaPlanner_) {
          ++testOnlyCpuReadyArenaPlannerInvocationCount_;
          testOnlyCpuReadyArenaPlannerValid_ = eventPlanValid;
          testOnlyObserveNextCpuReadyArenaPlanner_ = false;
        }
      }
    }
    if (payloadSealed && eventPlanValid && captureIdentity &&
        context->captureSourceRangeCount == context->sourceCount &&
        context->captureRecordCount != 0u &&
        !context->captureCommandAnchors.empty() &&
        context->captureNextRawRecords.empty()) {
      capturedValid = true;
      framegraph::FrameGraph graph;
      capturedValid = capturedValid &&
          framegraph::buildMultiSourceFrameGraph(sources, graph);
      if (capturedValid) {
        // Use the same production pass-coalesce proof as replay planning.
        // Merely matching attachment fields at a source edge is not enough:
        // the optimizer also proves intervening hazards, semantic controls,
        // and flush boundaries before folding two PassNodes.
        framegraph::OptimizerOptions options{};
        options.passcoalesce = true;
        framegraph::OptimizerStats stats{};
        framegraph::runOptimizer(graph, options, nullptr, &stats);
      }
      std::vector<std::uint32_t> commandPass;
      std::vector<std::uint64_t> passIds;
      if (capturedValid) {
        commandPass.assign(commandBase,
                           std::numeric_limits<std::uint32_t>::max());
        passIds.resize(graph.passes.size());
        std::uint64_t nextPassId = 1u;
        for (std::size_t passIndex = 0; passIndex < graph.passes.size();
             ++passIndex) {
          const auto& pass = graph.passes[passIndex];
          if (pass.commands.first > graph.commands.size() ||
              pass.commands.count > graph.commands.size() - pass.commands.first) {
            capturedValid = false;
            break;
          }
          if (passIds[passIndex] == 0u) passIds[passIndex] = nextPassId++;
          for (std::size_t local = 0; local < pass.commands.count; ++local) {
            const auto command =
                graph.commands[pass.commands.first + local].command_index;
            if (command >= commandPass.size() || commandPass[command] !=
                                                     std::numeric_limits<std::uint32_t>::max()) {
              capturedValid = false;
              break;
            }
            commandPass[command] = static_cast<std::uint32_t>(passIndex);
          }
          if (!capturedValid) break;
        }
        capturedValid = capturedValid && std::none_of(
            commandPass.begin(), commandPass.end(), [](std::uint32_t value) {
              return value == std::numeric_limits<std::uint32_t>::max();
            });
      }
      if (capturedValid) {
        captured.segments.resize(context->sourceCount);
        std::size_t anchorIndex = 0;
        for (std::size_t source = 0; source < context->sourceCount; ++source) {
          const auto first = context->captureSourceFirstRecords[source];
          const auto count = context->captureSourceRecordCounts[source];
          const auto end = static_cast<std::uint64_t>(first) + count;
          auto& identity = captured.segments[source];
          identity.sourceOrdinal = context->batchReservations[source]
                                       .ticket.sourceOrdinal;
          identity.seqId = context->batchReservations[source].ticket.seqId;
          identity.firstRecord = first;
          identity.recordCount = count;
          std::uint32_t cursor = first;
          while (anchorIndex < context->captureCommandAnchors.size()) {
            const auto& anchor = context->captureCommandAnchors[anchorIndex];
            if (anchor.firstRecord < first) {
              ++anchorIndex;
              continue;
            }
            if (anchor.firstRecord >= end || anchor.lastRecord >= end ||
                anchor.lastRecord < anchor.firstRecord) break;
            const auto command = static_cast<std::uint32_t>(
                anchorIndex - std::size_t(0));
            if (command >= commandPass.size()) {
              capturedValid = false;
              break;
            }
            const auto passIndex = commandPass[command];
            if (passIndex >= graph.passes.size() ||
                anchor.firstRecord < cursor) {
              capturedValid = false;
              break;
            }
            // Each source owns a contiguous raw-record range.  Its final
            // command anchor must cover any trailing non-emitting records up
            // to that source boundary; using only the event's final anchor
            // here made a valid multi-source identity projection fail when a
            // source ended before the event's final command.
            const bool lastForSource =
                anchorIndex + 1u == context->captureCommandAnchors.size() ||
                context->captureCommandAnchors[anchorIndex + 1u]
                        .firstRecord >= end;
            const std::uint32_t endRecord = lastForSource
                ? static_cast<std::uint32_t>(end)
                : static_cast<std::uint32_t>(
                      std::min<std::uint64_t>(
                          end, static_cast<std::uint64_t>(anchor.lastRecord) + 1u));
            if (endRecord <= cursor) {
              capturedValid = false;
              break;
            }
            const auto passKind = static_cast<std::uint32_t>(
                graph.passes[passIndex].kind) + 1u;
            if (!identity.ranges.empty() &&
                identity.ranges.back().logicalPassId == passIds[passIndex] &&
                identity.ranges.back().dagPassIndex == passIndex &&
                identity.ranges.back().passKind == passKind &&
                identity.ranges.back().firstRecord +
                        identity.ranges.back().recordCount == cursor) {
              identity.ranges.back().recordCount += endRecord - cursor;
            } else {
              identity.ranges.push_back(CpuReadyCapturePassRange{
                  .firstRecord = cursor,
                  .recordCount = endRecord - cursor,
                  .dagPassIndex = static_cast<std::uint32_t>(passIndex),
                  .passKind = passKind,
                  .logicalPassId = passIds[passIndex],
              });
            }
            cursor = endRecord;
            ++anchorIndex;
          }
          if (cursor != end) capturedValid = false;
          if (!capturedValid) break;
        }
        capturedValid = capturedValid && captured.valid();
      }
    } else if (captureIdentity) {
      capturedValid = false;
    }
  } catch (...) {
    payloadSealed = false;
    capturedValid = false;
  }
  if (!payloadSealed || !eventPlanValid ||
      (captureIdentity && !capturedValid)) {
    return rollbackPreEffect(
        !payloadSealed ? CpuReadyArenaFailureClass::PayloadSeal
        : !eventPlanValid ? CpuReadyArenaFailureClass::Planner
                          : CpuReadyArenaFailureClass::CaptureProjection);
  }
  for (std::size_t source = 0; source < context->sourceCount; ++source) {
    for (std::size_t segment = 0;
         segment < context->batchLayouts[source].segmentCount; ++segment) {
      const core::SourcePayloadView payloadView(
          *context->batchReservations[source].arenaPayloads[segment]);
      if (testOnlyForceNextCpuReadyArenaValidationFailure_) {
        testOnlyForceNextCpuReadyArenaValidationFailure_ = false;
        return rollbackPreEffect(CpuReadyArenaFailureClass::Validation,
                                 source, segment);
      }
      if (!payloadView.valid() ||
          !validateArenaDrawAdmissionSnapshots(pool_, payloadView)) {
        return rollbackPreEffect(CpuReadyArenaFailureClass::SnapshotValidation,
                                 source, segment);
      }
    }
  }
  for (std::size_t source = 0; source < context->sourceCount; ++source) {
    markChunkResourcesWithExactSeq(
        pool_, resources, context->batchReservations[source].ticket.seqId);
    for (std::size_t segment = 0;
         segment < context->batchLayouts[source].segmentCount; ++segment) {
      markArenaSourceResources(
          pool_, core::SourcePayloadView(
                     *context->batchReservations[source].arenaPayloads[segment]),
          context->batchReservations[source].ticket.seqId);
    }
  }
  if (testOnlyForceNextCpuReadyArenaResourceRetainFailure_) {
    testOnlyForceNextCpuReadyArenaResourceRetainFailure_ = false;
    context->noteFailure(CpuReadyArenaFailureClass::ResourceRetain);
    rememberFailure();
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    (void)abortCpuReadyArenaBatch(ticket, /*failStop=*/true);
    return CpuReadyArenaPublishStatus::FailStopped;
  }
  for (std::size_t source = 0; source < context->sourceCount; ++source) {
    const auto& sourceTicket = context->batchReservations[source].ticket;
    ArenaResourceRetainDigest retained;
    retained.add(resources);
    for (std::size_t segment = 0;
         segment < context->batchLayouts[source].segmentCount; ++segment) {
      retained.add(core::SourcePayloadView(
          *context->batchReservations[source].arenaPayloads[segment]));
    }
    for (std::size_t segment = 0;
         segment < context->batchLayouts[source].segmentCount; ++segment) {
      const auto& segmentLayout =
          context->batchLayouts[source].segments[segment];
      auto& assembler = context->batchAssemblers[source][segment];
      if (!assembler ||
          !assembler->bindCommitEvidence(core::ArenaCommitEvidence(
              core::ArenaLiveTransactionToken(context),
              sourceTicket.rawOrdinal, sourceTicket.sourceOrdinal,
              sourceTicket.seqId, sourceTicket.buildGeneration,
              sourceTicket.id.generation, sourceTicket.storage.generation,
              static_cast<std::uint32_t>(
                  context->batchControlIndices[source]),
              sourceTicket.storage.firstPage, sourceTicket.storage.pageCount,
              static_cast<std::uint32_t>(segment),
              static_cast<std::uint32_t>(
                  context->batchLayouts[source].segmentCount),
              segmentLayout.layout.usedBytes, retained.count, retained.hash)) ||
          !assembler->commitEvidenceMatches(
              context, sourceTicket.rawOrdinal, sourceTicket.sourceOrdinal,
              sourceTicket.seqId, sourceTicket.buildGeneration,
              sourceTicket.id.generation, sourceTicket.storage.generation,
              static_cast<std::uint32_t>(
                  context->batchControlIndices[source]),
              sourceTicket.storage.firstPage, sourceTicket.storage.pageCount,
              static_cast<std::uint32_t>(segment),
              static_cast<std::uint32_t>(
                  context->batchLayouts[source].segmentCount),
              segmentLayout.layout.usedBytes, retained.count, retained.hash) ||
          !assembler->commit()) {
        context->noteFailure(CpuReadyArenaFailureClass::Publication, source,
                             segment);
        rememberFailure();
        arenaBuildPoisoned_.store(true, std::memory_order_release);
        (void)abortCpuReadyArenaBatch(ticket, /*failStop=*/true);
        return CpuReadyArenaPublishStatus::FailStopped;
      }
    }
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "publish_cpu_ready_arena_batch_phase3", /*skipHold=*/true);
  if (!arenaBuildContext_ || &*arenaBuildContext_ != context ||
      activeArenaBuild_.load(std::memory_order_relaxed) != context ||
      !context->publishing.load(std::memory_order_acquire) ||
      context->failed.load(std::memory_order_acquire)) {
    lock.unlock();
    abortCpuReadyArenaBatch(ticket);
    return CpuReadyArenaPublishStatus::FailStopped;
  }
  if (testOnlyForceNextCpuReadyArenaPublicationFailure_) {
    testOnlyForceNextCpuReadyArenaPublicationFailure_ = false;
    context->noteFailure(CpuReadyArenaFailureClass::Publication,
                         context->activeSourceIndex(),
                         context->activeSegmentIndex());
    lock.unlock();
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    (void)abortCpuReadyArenaBatch(ticket, /*failStop=*/true);
    return CpuReadyArenaPublishStatus::FailStopped;
  }
  std::array<std::size_t, core::CpuReadyTape::kMaxArenaBatchSources>
      controlIndices{};
  for (std::size_t i = 0; i < context->sourceCount; ++i) {
    controlIndices[i] = context->batchControlIndices[i];
  }
  if (!cpuReadyTape_.sealAndPublishArenaBatch(
          core::CpuReadyTape::ArenaBatchReservation{
              .reservations = context->batchReservations,
              .count = context->sourceCount},
          std::span(controlIndices).first(context->sourceCount))) {
    context->noteFailure(CpuReadyArenaFailureClass::Publication);
    lock.unlock();
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    abortCpuReadyArenaBatch(ticket);
    return CpuReadyArenaPublishStatus::FailStopped;
  }
  const std::size_t last = context->sourceCount - 1u;
  const std::uint64_t physicalBatchId =
      context->batchReservations.front().ticket.rawOrdinal != 0
          ? context->batchReservations.front().ticket.rawOrdinal
          : context->batchReservations.front().ticket.seqId;
  for (std::size_t i = 0; i < context->sourceCount; ++i) {
    auto& control = slots_[controlIndices[i]];
    control.seqId = context->batchReservations[i].ticket.seqId;
    control.state = core::ChunkSlot::State::Pending;
    if (tapeRuntimeObserver_)
      observeTapeRuntimePublicationLocked({
          .id = context->batchReservations[i].id,
          .storage = context->batchReservations[i].storage});
    if (captureIdentity && capturedValid &&
        encoders::captureColorAttachmentObservationEnabled()) {
      encoders::recordCaptureColorAttachmentSource(
          reinterpret_cast<std::uintptr_t>(&pool_),
          context->batchReservations[i].ticket);
    }
    queueLifecycle_.recordCpuReadySupplyPublished(
        core::CpuReadyTape::PayloadKind::Arena,
        context->batchReservations[i].id,
        context->batchReservations[i].storage,
        static_cast<std::uint32_t>(controlIndices[i]),
        context->batchReservations[i].ticket.seqId);
    if (pipelineLifecycleObservationEnabled_) {
      const auto& sourceTicket = context->batchReservations[i].ticket;
      queueLifecycle_.recordPipelineSourcePublication(
          core::CpuReadyTape::PayloadKind::Arena,
          core::CpuReadyTape::SourceRef{
              .id = sourceTicket.id, .storage = sourceTicket.storage},
          core::CpuReadyAdmissionIdentity{
              .rawOrdinal = sourceTicket.rawOrdinal,
              .sourceOrdinal = sourceTicket.sourceOrdinal,
              .seqId = sourceTicket.seqId,
              .buildGeneration = sourceTicket.buildGeneration,
              .producerIdentity = sourceTicket.producerIdentity},
          context->batchLayouts[i].usedBytes,
          physicalBatchId,
          static_cast<std::uint32_t>(i),
          static_cast<std::uint32_t>(context->sourceCount));
    }
  }
  lastCommittedSeqId_ = context->batchReservations[last].ticket.seqId;
  inflightCount_ += context->sourceCount;
  writeIndex_ = (controlIndices[last] + 1u) % slots_.size();
  if (context->updatesBackBuffer) {
    currentBackBuffer_ = context->pendingBackBuffer;
  }
  const bool hasPublishedPresent = context->presentAppended;
  const auto publishedSeq = context->batchReservations[last].ticket.seqId;
  const auto publishedSourceOrdinal =
      context->batchReservations[last].ticket.sourceOrdinal;
  const auto publishedSourceCount = context->batchReservations.size();
  const auto nextQueuedRawOrdinalHint =
      context->nextQueuedRawOrdinalHint;
  const auto presentDesc = context->pendingPresentDesc;
  const auto presentPolicy = context->pendingPresentBoundaryPolicy;
  const bool flushAfterPublication = context->flushAfterPublication;
  context->presentTokenStashed = false;
  // Keep progress conservation source-granular while preserving the event
  // boundary: only the final SegmentSerial source may publish Present.
  for (std::size_t i = 0; i < context->sourceCount; ++i) {
    schedulingProgressWatchdog_.notePublished(
        context->batchReservations[i].ticket.seqId,
        hasPublishedPresent && i + 1u == context->sourceCount);
  }
  activeArenaBuild_.store(nullptr, std::memory_order_release);
  arenaBuildContext_.reset();
  arenaAdmissionActive_.store(false, std::memory_order_release);
  advanceCpuReadyNextSourceIntentLocked(
      publishedSourceOrdinal, publishedSeq,
      publishedSourceCount, nextQueuedRawOrdinalHint,
      hasPublishedPresent);
  recordCpuReadyTapeStats(cpuReadyTape_);
  queueLifecycle_.noteCpuReadyCapacityProgress();
  lock.unlock();
  writeCv_.notify_all();
  if (hasPublishedPresent) {
    noteCopyMaterializationPublishedPresent();
    if (presentPolicy == BoundaryPolicy::DeferredPresentCompletion) {
      PerfScope stageScope(perf::countSubmitPresentBoundaryCpuTime);
      drainDeferredPresentBoundary();
    }
    applyPublishedPresentBoundary(publishedSeq, presentDesc, presentPolicy);
  }
  if (flushAfterPublication) {
    submitFlush();
  }
  if (captureIdentity && capturedValid) {
    *captureIdentity = std::move(captured);
  }
  return CpuReadyArenaPublishStatus::Published;
}

bool CommandQueue::waitForCpuReadyEventSettlement(
    std::uint64_t rawOrdinal, std::uint64_t buildGeneration,
    std::uint64_t firstSourceOrdinal, std::uint64_t tailSeqId,
    std::uint32_t sourceCount) noexcept {
  if (rawOrdinal == 0u || buildGeneration == 0u ||
      firstSourceOrdinal == 0u || tailSeqId == 0u || sourceCount == 0u) {
    return false;
  }
  std::unique_lock lock(mutex_);
  const auto settled = [&] {
    return queueLifecycle_.hasCompletedArenaGroupSettlement(
        rawOrdinal, buildGeneration, firstSourceOrdinal, tailSeqId,
        sourceCount);
  };
  finishCv_.wait(lock, [&] { return stop_ || settled(); });
  return settled();
}

CommandQueue::CpuReadyArenaBatchAbortStatus
CommandQueue::abortCpuReadyArenaBatch(
    core::CpuReadyPublicationTicket ticket, bool failStop) noexcept {
  std::array<std::optional<core::CpuReadyTape::DetachedArenaOwner>,
             core::CpuReadyTape::kMaxArenaBatchSources>
      owners{};
  std::size_t count = 0;
  bool rollbackFailed = false;
  bool detachFailed = false;
  bool finishFailed = false;
  std::array<std::size_t, core::CpuReadyTape::kMaxArenaBatchSources> controls{};
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "abort_cpu_ready_arena_batch_detach");
    if (!arenaBuildContext_ || !arenaBuildContext_->batchMode ||
        arenaBuildContext_->reservation.ticket != ticket) {
      return CpuReadyArenaBatchAbortStatus::NoActiveBatch;
    }
    auto& context = *arenaBuildContext_;
    count = context.sourceCount;
    for (std::size_t i = 0; i < count; ++i) {
      controls[i] = context.batchControlIndices[i];
    }
    activeArenaBuild_.store(nullptr, std::memory_order_release);
    context.noteFailure(CpuReadyArenaFailureClass::Abort,
                        context.activeSourceIndex(),
                        context.activeSegmentIndex(),
                        context.plannedActivePages(),
                        context.actualActiveCommands());
    context.failed.store(true, std::memory_order_release);
    for (std::size_t i = count; i != 0; --i) {
      auto detached = cpuReadyTape_.beginArenaAbort(
          context.batchReservations[i - 1].ticket);
      if (!detached) {
        detachFailed = true;
        break;
      }
      owners[i - 1].emplace(std::move(*detached));
    }
    if (failStop) {
      queryPendingTerminal_.store(true, std::memory_order_release);
      stop_ = true;
      cpuReadyTape_.stopAdmission();
      arenaBuildPoisoned_.store(true, std::memory_order_release);
    }
  }
  for (std::size_t i = count; i != 0; --i) {
    if (owners[i - 1]) {
      owners[i - 1]->destroy();
    }
  }
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "abort_cpu_ready_arena_batch_finish");
    if (arenaBuildContext_) {
      for (std::size_t i = count; i != 0; --i) {
        if (owners[i - 1]) {
          if (!cpuReadyTape_.finishArenaAbort(
              arenaBuildContext_->batchReservations[i - 1].ticket,
              std::move(*owners[i - 1]))) {
            finishFailed = true;
          }
        } else if (detachFailed) {
          finishFailed = true;
        }
        if (!detachFailed && !finishFailed && controls[i - 1] < slots_.size()) {
          slots_[controls[i - 1]] = {};
        }
      }
      rollbackFailed = detachFailed || finishFailed;
      if (!failStop && !rollbackFailed) {
        std::uint64_t nextSeqTail = 0;
        if (!core::CpuReadyTape::checkedExclusiveSeqTail(
                ticket.seqId, count, nextSeqTail) ||
            nextSeqId_.load(std::memory_order_acquire) != nextSeqTail) {
          rollbackFailed = true;
        }
      }
      if (!failStop && !rollbackFailed) {
        rollbackFailed = !cpuReadyTape_.restoreArenaBatchHighWaters(
            core::CpuReadyTape::ArenaBatchReservation{
                .reservations = arenaBuildContext_->batchReservations,
                .count = count,
                .rawHighWaterBefore =
                    arenaBuildContext_->batchRawHighWaterBefore,
                .sourceHighWaterBefore =
                    arenaBuildContext_->batchSourceHighWaterBefore,
                .seqHighWaterBefore =
                    arenaBuildContext_->batchSeqHighWaterBefore,
                .sourceTailBefore =
                    arenaBuildContext_->batchSourceTailBefore,
                .pageTailBefore = arenaBuildContext_->batchPageTailBefore,
                .residentCountBefore =
                    arenaBuildContext_->batchResidentCountBefore,
                .occupiedPagesBefore =
                    arenaBuildContext_->batchOccupiedPagesBefore,
                .readyCountBefore =
                    arenaBuildContext_->batchReadyCountBefore,
                .readyReservationsBefore =
                    arenaBuildContext_->batchReadyReservationsBefore,
            });
        if (!rollbackFailed) {
          nextSeqId_.store(ticket.seqId, std::memory_order_release);
        }
      }
      if (rollbackFailed && !failStop) {
        queryPendingTerminal_.store(true, std::memory_order_release);
        stop_ = true;
        cpuReadyTape_.stopAdmission();
        arenaBuildPoisoned_.store(true, std::memory_order_release);
      }
      arenaBuildContext_.reset();
    }
    arenaAdmissionActive_.store(false, std::memory_order_release);
    recordCpuReadyTapeStats(cpuReadyTape_);
  }
  if (failStop || rollbackFailed) {
    notifySchedulingTerminalWaiters(
        render::SchedulingTerminalDisposition::DeviceLoss);
    return rollbackFailed
               ? CpuReadyArenaBatchAbortStatus::RollbackFailed
               : CpuReadyArenaBatchAbortStatus::FailStopped;
  } else {
    writeCv_.notify_all();
    return CpuReadyArenaBatchAbortStatus::RolledBack;
  }
}

void CommandQueue::abortCpuReadyArenaSource(
    core::CpuReadyPublicationTicket ticket,
    std::size_t controlIndex) noexcept {
  core::PresentId stashedPresentId{};
  bool removeStashedPresentToken = false;
  auto owner = [&]() {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "abort_cpu_ready_arena_source_detach");
    auto detached = controlIndex < slots_.size()
        ? cpuReadyTape_.beginArenaAbort(ticket)
        : std::optional<core::CpuReadyTape::DetachedArenaOwner>{};
    if (controlIndex < slots_.size()) {
      if (arenaBuildContext_ &&
          arenaBuildContext_->reservation.ticket == ticket &&
          arenaBuildContext_->presentTokenStashed) {
        stashedPresentId = arenaBuildContext_->pendingPresentId;
        removeStashedPresentToken = true;
        arenaBuildContext_->presentTokenStashed = false;
      }
      activeArenaBuild_.store(nullptr, std::memory_order_release);
      arenaBuildContext_.reset();
    }
    queryPendingTerminal_.store(true, std::memory_order_release);
    stop_ = true;
    cpuReadyTape_.stopAdmission();
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    return detached;
  }();
  if (owner) {
    owner->destroy();
  }
  if (removeStashedPresentToken) {
    (void)takeDrawableToken(stashedPresentId);
  }
  {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "abort_cpu_ready_arena_source_finish");
    if (owner && cpuReadyTape_.finishArenaAbort(ticket, std::move(*owner)) &&
        controlIndex < slots_.size()) {
      slots_[controlIndex] = {};
      queueLifecycle_.noteCpuReadyCapacityProgress();
    }
    arenaAdmissionActive_.store(false, std::memory_order_release);
    recordCpuReadyTapeStats(cpuReadyTape_);
  }
  notifySchedulingTerminalWaiters(
      render::SchedulingTerminalDisposition::DeviceLoss);
}


core::DirectReplayDrawDisposition CommandQueue::submitDirectReplayDraw(
    const core::DirectReplayDrawInput& input) noexcept {
  perf::countSubmitDraw();
  const auto arena = appendActiveArenaDirectReplayDraw(input);
  if (arena == ActiveArenaAppendResult::Appended) {
    return core::DirectReplayDrawDisposition::Appended;
  }
  if (arena == ActiveArenaAppendResult::Failed) {
    return core::DirectReplayDrawDisposition::AcceptedFailStop;
  }
  return appendActiveDirectChunkSlotDraw(input);
}

void CommandQueue::submitClear(const core::ClearDesc& desc) {
  perf::countSubmitClear();
  if (appendActiveArenaClear(desc) != ActiveArenaAppendResult::Inactive) {
    return;
  }
  if (appendActiveDirectChunkSlotClear(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold: `lock` is handed to ensureWritingSlotUnlocked below, which may
  // unlock/relock it via QueueLifecycleController (a different file).
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "submit_clear", /*skipHold=*/true);
  ensureWritingSlotUnlocked(*this, lock);
  traceTextureClear(pool_, desc);
  for (const auto& attachment : desc.colorAttachments) {
    traceTextureSurfaceOp(pool_, "Clear", attachment.handle, desc.depthStencil.handle);
  }
  noteCurrentSlotCommandAppendStartedUnlocked(*this);
  auto& slot = currentSlotUnlocked(*this);
  if (!queueLifecycle_.mutateWritingPayload(slot, [&] {
        slot.appendClear(desc);
        return true;
      })) return;
  if (desc.colorAttachments[0].handle) {
    currentBackBuffer_ = desc.colorAttachments[0].handle;
  }
  pool_.markClearResources(desc, seqIdForMark(*this, 0));
}

void CommandQueue::submitSurfaceCopy(const core::SurfaceCopyDesc& desc) {
  if (appendActiveArenaSurfaceCopy(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  if (appendActiveDirectChunkSlotSurfaceCopy(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold: `lock` is handed to ensureWritingSlotUnlocked below, which may
  // unlock/relock it via QueueLifecycleController (a different file).
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "submit_surface_copy", /*skipHold=*/true);
  ensureWritingSlotUnlocked(*this, lock);
  traceTextureSurfaceOp(pool_, "SurfaceCopy", desc.source, desc.destination);
  noteCurrentSlotCommandAppendStartedUnlocked(*this);
  auto& slot = currentSlotUnlocked(*this);
  if (!queueLifecycle_.mutateWritingPayload(slot, [&] {
        slot.appendSurfaceCopy(desc);
        return true;
      })) return;
  currentBackBuffer_ = desc.destination;
  pool_.markSurfaceCopyResources(desc, seqIdForMark(*this, 0));
}

void CommandQueue::submitStretchRect(const core::StretchRectDesc& desc) {
  perf::countSubmitStretch();
  if (appendActiveArenaStretchRect(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  if (appendActiveDirectChunkSlotStretchRect(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold: `lock` is handed to queueLifecycle_.commitCurrentChunk() and
  // ensureWritingSlotUnlocked below, both of which may unlock/relock it via
  // QueueLifecycleController (a different file).
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "submit_stretch_rect", /*skipHold=*/true);
  if (splitStretchChunk()) {
    queueLifecycle_.commitCurrentChunk(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::StretchSplit);
        });
  }
  ensureWritingSlotUnlocked(*this, lock);
  traceTextureSurfaceOp(pool_, "StretchRect", desc.source, desc.destination);
  noteCurrentSlotCommandAppendStartedUnlocked(*this);
  auto& slot = currentSlotUnlocked(*this);
  if (!queueLifecycle_.mutateWritingPayload(slot, [&] {
        slot.appendStretchRect(desc);
        return true;
      })) return;
  currentBackBuffer_ = desc.destination;
  pool_.markStretchResources(desc, seqIdForMark(*this, 0));
  if (splitStretchChunk()) {
    queueLifecycle_.commitCurrentChunk(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::StretchSplit);
        });
  }
}

void CommandQueue::submitReadback(const core::ReadbackDesc& desc) {
  if (rejectIfActiveArena() != ActiveArenaAppendResult::Inactive) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::lock_guard lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "submit_readback");
  // Readback is satisfied synchronously in CommandQueue::readbackSurface.
  // Still mark resources so NoUseAfterFree remains meaningful.
  traceTextureSurfaceOp(pool_, "Readback", desc.source, desc.destination);
  pool_.markReadbackResources(desc, seqIdForMark(*this, 0));
}

void CommandQueue::submitColorFill(const core::ColorFillDesc& desc) {
  if (appendActiveArenaColorFill(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  if (appendActiveDirectChunkSlotColorFill(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold: `lock` is handed to ensureWritingSlotUnlocked below, which may
  // unlock/relock it via QueueLifecycleController (a different file).
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "submit_color_fill", /*skipHold=*/true);
  ensureWritingSlotUnlocked(*this, lock);
  traceTextureSurfaceOp(pool_, "ColorFill", desc.destination);
  noteCurrentSlotCommandAppendStartedUnlocked(*this);
  auto& slot = currentSlotUnlocked(*this);
  if (!queueLifecycle_.mutateWritingPayload(slot, [&] {
        slot.appendColorFill(desc);
        return true;
      })) return;
  currentBackBuffer_ = desc.destination;
  pool_.markColorFillResources(desc, seqIdForMark(*this, 0));
}

void CommandQueue::submitDepthResolve(const core::DepthResolveDesc& desc) {
  if (appendActiveArenaDepthResolve(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  if (appendActiveDirectChunkSlotDepthResolve(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  // R-FORMAT-11 — RESZ MSAA depth resolve. Fire-and-forget surface op:
  // append the command + mark both endpoints, mirroring submitColorFill.
  // The destination is the INTZ depth texture, not the present back buffer,
  // so currentBackBuffer_ is left untouched.
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold: `lock` is handed to ensureWritingSlotUnlocked below, which may
  // unlock/relock it via QueueLifecycleController (a different file).
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "submit_depth_resolve", /*skipHold=*/true);
  ensureWritingSlotUnlocked(*this, lock);
  traceTextureSurfaceOp(pool_, "DepthResolve", desc.msaaDepth, desc.intzDest);
  noteCurrentSlotCommandAppendStartedUnlocked(*this);
  auto& slot = currentSlotUnlocked(*this);
  if (!queueLifecycle_.mutateWritingPayload(slot, [&] {
        slot.appendDepthResolve(desc);
        return true;
      })) return;
  pool_.markDepthResolveResources(desc, seqIdForMark(*this, 0));
}

void CommandQueue::submitGenerateMipmaps(
    const core::GenerateMipmapsDesc& desc) {
  if (appendActiveArenaGenerateMipmaps(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  if (appendActiveDirectChunkSlotGenerateMipmaps(desc) !=
      ActiveArenaAppendResult::Inactive) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "submit_generate_mipmaps",
                                /*skipHold=*/true);
  ensureWritingSlotUnlocked(*this, lock);
  noteCurrentSlotCommandAppendStartedUnlocked(*this);
  auto& slot = currentSlotUnlocked(*this);
  if (!queueLifecycle_.mutateWritingPayload(slot, [&] {
        slot.appendGenerateMipmaps(desc);
        return true;
      })) return;
  pool_.markGenerateMipmapsResources(desc, seqIdForMark(*this, 0));
}

void CommandQueue::emitCopyMaterializationReport() const noexcept {
  const auto* ledger = core::activeCopyMaterializationLedger(
      core::CopyMaterializationOwner::Unix);
  if (!ledger) {
    return;
  }
  for (std::size_t i = 0;
       i < core::CopyMaterializationLedger::kClassCount; ++i) {
    const auto materializationClass =
        static_cast<core::CopyMaterializationClass>(i);
    const auto row = ledger->snapshot(materializationClass);
    if (!core::copyMaterializationSnapshotHasActivity(row)) {
      continue;
    }
    const auto descriptor =
        core::copyMaterializationDescriptor(materializationClass);
    util::logf(
        util::LogLevel::Info, "dxmt9-copy-materialization",
        "binary=unix owner=unix identity=%s classification=%s reason=%s "
        "copies=%llu copy_bytes=%llu copy_ns=%llu "
        "semantic=%llu semantic_bytes=%llu retained_bytes=%llu "
        "retained_peak=%llu",
        descriptor.identity, descriptor.classificationName,
        descriptor.ownershipAbiReason,
        static_cast<unsigned long long>(row.calls),
        static_cast<unsigned long long>(row.bytes),
        static_cast<unsigned long long>(row.inclusiveNanoseconds),
        static_cast<unsigned long long>(row.semanticCalls),
        static_cast<unsigned long long>(row.semanticBytes),
        static_cast<unsigned long long>(row.retainedBytes),
        static_cast<unsigned long long>(row.retainedBytesPeak));
  }
}

void CommandQueue::noteCopyMaterializationPublishedPresent() noexcept {
  if (!core::activeCopyMaterializationLedger(
          core::CopyMaterializationOwner::Unix)) {
    return;
  }
  ++copyMaterializationReportPresents_;
  if (copyMaterializationReportPresents_ % 60u == 0u) {
    emitCopyMaterializationReport();
  }
}

std::uint64_t CommandQueue::submitPresent(const core::SwapDesc& desc) {
  // Replay has already accepted/counts this Present ordinal before reaching
  // the queue. A replacement gate is transient pressure, not permission to
  // drop that ordinal: wait until the gate publishes the new binding. Only a
  // terminal queue stop rejects admission, paired with the ordinal wake path.
  if (!waitEnterWsiPresentUse()) {
    return 0;
  }
  auto leaveWsiUse = [this](void*) noexcept { leaveWsiPresentUse(); };
  std::unique_ptr<void, decltype(leaveWsiUse)> wsiUseScope(
      this, leaveWsiUse);

  // Cumulative per-site DXMT9_PERF_QUEUE_MUTEX_SPLIT emission, once every 60
  // presents. Periodic rather than at teardown, matching the drain-fence-site
  // sink (DXMT9_PERF_DRAIN_FENCE_SITES): 3DMark05 never releases the device,
  // so a destructor-emitted report would never fire. Gated on
  // queueMutexSplitEnabled() so the counter/branch cost is paid only when the
  // split is actually enabled.
  if (queueMutexSplitEnabled()) {
    static std::atomic<std::uint64_t> queueMutexSitePresentTally{0};
    const std::uint64_t presentOrdinal =
        queueMutexSitePresentTally.fetch_add(1, std::memory_order_relaxed) + 1;
    if (presentOrdinal % 60 == 0) {
      logQueueMutexSites(presentOrdinal);
    }
  }
  if (uploadArenaLockSplitEnabled()) {
    static std::atomic<std::uint64_t> uploadArenaPresentTally{0};
    const std::uint64_t snapshotOrdinal =
        uploadArenaPresentTally.fetch_add(1, std::memory_order_relaxed) + 1;
    if (snapshotOrdinal % 60u == 0u) {
      snapshotUploadArenaLockSites(snapshotOrdinal);
    }
  }
  const bool arenaPresentActive =
      arenaAdmissionActive_.load(std::memory_order_acquire);
  const bool directPresentActive =
      activeDirectChunkSlotBuild_.load(std::memory_order_acquire) != nullptr;
  std::uint64_t arenaPresentSeqId = 0;
  if (arenaPresentActive) {
    auto* context = activeArenaBuild_.load(std::memory_order_acquire);
    if (!context || context->ownerThread != std::this_thread::get_id() ||
        context->failed.load(std::memory_order_acquire) ||
        context->publishing.load(std::memory_order_acquire)) {
      // Validate the strict transaction before acquiring or stashing a
      // drawable token. A failed active build is the sole owner of abort-side
      // token cleanup, so no Presenter side effect may precede this check.
      (void)rejectIfActiveArena();
      return 0;
    }
    arenaPresentSeqId = context->reservation.ticket.seqId;
  }
  std::uint64_t directPresentSeqId = 0;
  if (directPresentActive) {
    const auto validatedSeqId = validateActiveDirectChunkSlotPresent();
    if (!validatedSeqId) {
      return 0;
    }
    directPresentSeqId = *validatedSeqId;
  }
  // TLA+: PresentFrameLatency / CommitPresent.
  perf::countSubmitPresent();
  PerfScope scope(perf::countSubmitPresentCpuTime);
  // R-BACK-3.10 — milestone-save decision only runs at present
  // boundaries (never per-draw). Cheap in the common case: a handful of
  // integer compares under a mutex; the actual serialize only fires at
  // most twice per process, off this thread (Archive::triggerSave spawns
  // a background thread).
  shaderArchive_.notePresent();
  const BoundaryPolicy boundaryPolicy = resolveBoundaryPolicyFromEnv();
  // R-BACK-2.51(g) — drainDeferredPresentBoundary() is a no-op when nothing
  // is deferred (deferredPresentBoundaryTargetSeqId_ == 0), so it is safe to
  // evaluate unconditionally here. It must NOT be gated on the global
  // offloadCommitReplayEnabled() flag: an earlier *unpaced* present in this
  // process (a direct COM caller, or one replayed by the synchronous
  // non-offload chunk path) may have deferred a target even while offload
  // is globally enabled for other (paced) presents.
  if (!arenaPresentActive && !directPresentActive &&
      boundaryPolicy == BoundaryPolicy::DeferredPresentCompletion) {
    PerfScope stageScope(perf::countSubmitPresentBoundaryCpuTime);
    drainDeferredPresentBoundary();
  }
  core::SwapDesc queuedDesc = desc;
  bool presentTokenStashed = false;
  // Resolve the queue-local Presenter binding once. Stale ids (swapchain
  // destroyed between snapshotSwapDesc and submitPresent) resolve to
  // nullptr; the legacy raw-pointer code already tolerated that path so
  // the rest of this function preserves the same control flow.
  Presenter* presenter = lookupPresenter(queuedDesc.presentId);
  if (presenter) {
    PerfScope stageScope(perf::countSubmitPresentAcquireCpuTime);
    switch (presenter->acquirePolicy()) {
      case AcquirePolicy::Async: {
        perf::countPresentAsyncAcquireRequest();
        auto token = presenter->beginAcquireDrawable(makePresentAcquireParams(queuedDesc));
        if (token) {
          perf::countPresentAsyncAcquireIssued();
          queuedDesc.drawableTokenRequired = true;
        } else {
          perf::countPresentAsyncAcquireFallback();
          queuedDesc.drawableTokenRequired = false;
        }
        presentTokenStashed = static_cast<bool>(token);
        stashDrawableToken(queuedDesc.presentId, std::move(token));
        break;
      }
      case AcquirePolicy::SyncOnSubmit: {
        if (!arenaPresentActive && !directPresentActive) {
          const auto qmxBegin = queueMutexProbeBegin();
          std::unique_lock lock(mutex_);
          // skipHold: `lock` is handed to queueLifecycle_.commitCurrentChunk()
          // below, which may unlock/relock it via QueueLifecycleController
          // (a different file).
          QueueMutexProbeScope qmxScope(
              qmxBegin, &mutex_, "submit_present_sync_on_submit", /*skipHold=*/true);
          // The early-prefix experiment already owns this exact Writing slot
          // as its reserved Present tail. Keep it intact across the blocking
          // acquire so the prefix cannot consume a second, unreserved
          // publication credit. Gate-off executes the historical call
          // unchanged.
          if (!cpuReadyEarlyPrefixPublishedThisFrame_) {
            queueLifecycle_.commitCurrentChunk(
                lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
                  prepareSlotForPublish(
                      *this, pool_, slot,
                      perf::ChunkPublishReason::PresentAcquire);
                });
          }
        }
        auto token = presenter->acquireDrawable(makePresentAcquireParams(queuedDesc));
        queuedDesc.drawableTokenRequired = true;
        presentTokenStashed = static_cast<bool>(token);
        stashDrawableToken(queuedDesc.presentId, std::move(token));
        break;
      }
      case AcquirePolicy::Sync:
      case AcquirePolicy::PreAcquire:
        // Sync acquires inline in encodeCommands; PreAcquire feeds the
        // prefetched-drawable cache from the encode thread.
        break;
    }
  }

  if (arenaPresentActive) {
    const auto appendResult = appendActiveArenaPresent(
        std::move(queuedDesc), boundaryPolicy, presentTokenStashed);
    if (appendResult == ActiveArenaAppendResult::Appended) {
      return arenaPresentSeqId;
    }
    return 0;
  }

  if (directPresentActive) {
    const auto appendResult = appendActiveDirectChunkSlotPresent(
        std::move(queuedDesc), boundaryPolicy, presentTokenStashed);
    if (appendResult == ActiveArenaAppendResult::Appended) {
      return directPresentSeqId;
    }
    if (presentTokenStashed) {
      (void)takeDrawableToken(desc.presentId);
    }
    return 0;
  }

  std::uint64_t presentSeqId = 0;
  bool published = false;
  {
    PerfScope stageScope(perf::countSubmitPresentCommitCpuTime);
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    // skipHold: `lock` is handed to queueLifecycle_.presentAndCommit() below,
    // which may unlock/relock it via QueueLifecycleController (a different
    // file).
    QueueMutexProbeScope qmxScope(
        qmxBegin, &mutex_, "submit_present_commit", /*skipHold=*/true);
    const core::Handle sourceHandle =
        core::metalqueue::selectPresentSourceHandle(queuedDesc, currentBackBuffer_);
    perf::countPresentSourceSelection(static_cast<bool>(queuedDesc.sourceSurface),
                                      sourceHandle.value != 0 &&
                                          sourceHandle.value == currentBackBuffer_.value);
    published = queueLifecycle_.presentAndCommit(
        lock, kMaxQueuedChunks, queuedDesc, sourceHandle,
        [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::Present);
        });
    if (published) {
      cpuReadyEarlyPrefixPublishedThisFrame_ = false;
    }
    presentSeqId = lastCommittedSeqId_;
  }
  if (!published) {
    return 0;
  }

  // R-BACK-2.51(g) — per-present decision, not a global offload-enabled
  // gate: only the specific present whose SwapDesc was marked
  // pacedByPresentOrdinal (set exclusively by the D3D9 chunk-replay path,
  // and only when dxmt9::d3d9::offloadCommitReplayEnabled() was on) skips
  // the inline boundary below. Any other present — a direct COM caller, or
  // one replayed by the synchronous non-offload chunk path — keeps
  // participating in the inline boundary even while
  // DXMT9_OFFLOAD_COMMIT_REPLAY is globally enabled for other presents in
  // this process.
  applyPublishedPresentBoundary(presentSeqId, queuedDesc, boundaryPolicy);
  noteCopyMaterializationPublishedPresent();
  return presentSeqId;
}

bool CommandQueue::publishEarlyCpuReadyPrefix(
    bool containsOrderedControl) noexcept {
  // Preserve the stable path's shape: gate-off does not take the queue mutex,
  // touch counters, inspect slot storage, or publish anything.
  if (!cpuReadyEarlyPrefixLaneEnabled_) {
    return false;
  }
  // The early-prefix lane can park a published compatibility head while its
  // successor is still Writing. GPU occlusion uses that exact boundary for
  // membership, so allowing the experiment while the provider is enabled can
  // leave session admission waiting for a scope-incompatible tail. Suppress
  // before taking the mutex or arming any successor hint; callers then take
  // the ordinary bounded replay route and never wait for an intent that will
  // not be created.
  if (query::metalOcclusionEnabled()) {
    return false;
  }
  perf::countCpuReadyEarlyPrefixCandidate();

  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "publish_early_cpu_ready_prefix", /*skipHold=*/true);

  const bool hasWriter = writingSlot_.has_value() &&
      *writingSlot_ < slots_.size();
  const auto* slot = hasWriter ? &slots_[*writingSlot_] : nullptr;
  const auto* payload = slot ? slot->payload : nullptr;
  const std::size_t successorIndex =
      slots_.empty() ? 0u : (writeIndex_ + 1u) % slots_.size();
  const core::metalqueue::CpuReadyEarlyPrefixSnapshot snapshot{
      .tapeEnabled = cpuReadySessionLaneEnabled_,
      .experimentEnabled = cpuReadyEarlyPrefixLaneEnabled_,
      .alreadyPublished = cpuReadyEarlyPrefixPublishedThisFrame_,
      .containsOrderedControl = containsOrderedControl,
      .compatibilityWritingSource = hasWriter && payload &&
          slot->state == core::ChunkSlot::State::Writing,
      .hasCommands = payload && !payload->commandsEmpty(),
      .hasPresent = payload && !payload->presentRecords.empty(),
      .activeStrictSource =
          arenaAdmissionActive_.load(std::memory_order_acquire) ||
          activeDirectChunkSlotBuild_.load(std::memory_order_acquire) != nullptr,
      .inflightCount = inflightCount_,
      .inflightLimit = kMaxQueuedChunks,
      .successorControlSlotFree = !slots_.empty() &&
          slots_[successorIndex].state == core::ChunkSlot::State::Free,
      .successorTapeCapacity = cpuReadyTape_.canReserve(),
  };
  const auto decision =
      core::metalqueue::decideCpuReadyEarlyPrefix(snapshot);
  using Decision = core::metalqueue::CpuReadyEarlyPrefixDecision;
  using Fallback = perf::CpuReadyEarlyPrefixFallback;
  switch (decision) {
  case Decision::Disabled:
    return false;
  case Decision::AlreadyPublished:
    perf::countCpuReadyEarlyPrefixFallback(Fallback::AlreadyPublished);
    return false;
  case Decision::NoTailCredit:
    perf::countCpuReadyEarlyPrefixFallback(Fallback::NoTailCredit);
    return false;
  case Decision::OrderedControl:
    perf::countCpuReadyEarlyPrefixFallback(Fallback::OrderedControl);
    return false;
  case Decision::Ineligible:
    perf::countCpuReadyEarlyPrefixFallback(Fallback::Ineligible);
    return false;
  case Decision::Capacity:
    perf::countCpuReadyEarlyPrefixFallback(Fallback::Capacity);
    return false;
  case Decision::Publish:
    break;
  }

  // kMaxQueuedChunks - 1 is a non-waiting proof because the pure policy just
  // established inflightCount_ below that bound while this mutex is held.
  const bool published = queueLifecycle_.commitCurrentChunk(
      lock, kMaxQueuedChunks - 1u,
      [this](core::ChunkSlot& publishedSlot) {
        prepareSlotForPublish(*this, pool_, publishedSlot,
                              perf::ChunkPublishReason::EarlyPrefix);
      });
  if (!published) {
    perf::countCpuReadyEarlyPrefixFallback(Fallback::Capacity);
    return false;
  }

  // The preflight proved both Tape and control-slot capacity. Acquiring the
  // tail now, under the same mutex and before returning to replay, turns that
  // credit into an actual unique Writing owner. Any disagreement is allocator
  // corruption after observable publication, so fail-stop rather than run an
  // unowned-tail experiment.
  if (!queueLifecycle_.ensureWriterSlot(lock, kMaxQueuedChunks)) {
    perf::countCpuReadyEarlyPrefixSessionJoinFailedPreEffect();
    queueLifecycle_.poisonTapeFailureLocked();
    return false;
  }
  cpuReadyEarlyPrefixPublishedThisFrame_ = true;
  perf::countCpuReadyEarlyPrefixPublished();
  perf::countCpuReadyEarlyPrefixTailReserved();
  return true;
}

void CommandQueue::applyPublishedPresentBoundary(
    std::uint64_t presentSeqId, const core::SwapDesc& desc,
    BoundaryPolicy boundaryPolicy) {
  DXMT_ASSERT(!desc.pacedByPresentOrdinal || offloadCommitReplayEnabled());
  switch (resolvePresentBoundaryAction(desc.pacedByPresentOrdinal,
                                       boundaryPolicy)) {
    case PresentBoundaryAction::SkipPacedByOffloadOrdinal:
      // dxmt9::Device::waitPresentOrdinalBoundary already paced this
      // present before submitPresent was called; applying the inline
      // seqId-based boundary here too would double-wait on the same
      // present token.
      perf::countPresentBoundarySkipped();
      break;
    case PresentBoundaryAction::Defer:
      perf::countPresentBoundaryApplied();
      deferPresentBoundary(presentSeqId, presentBoundaryLatency(desc));
      break;
    case PresentBoundaryAction::ApplyInline: {
      PerfScope stageScope(perf::countSubmitPresentBoundaryCpuTime);
      perf::countPresentBoundaryApplied();
      presentBoundary(presentSeqId, presentBoundaryLatency(desc));
      break;
    }
    case PresentBoundaryAction::SkipDisabled:
      perf::countPresentBoundarySkipped();
      break;
  }
}

void CommandQueue::presentBoundary(std::uint64_t presentSeqId, std::uint32_t maxFrameLatency) {
  // TLA+: PresentFrameLatency / BeginPresentWait + CommitPendingPresent.
  const std::uint64_t targetSeqId =
      presentBoundaryTargetSeqId(presentSeqId, maxFrameLatency);
  if (targetSeqId == 0) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold ("-cv"): `lock` is handed to one of the cv.wait(lock, ...) calls
  // below, which release and reacquire the mutex an unbounded number of
  // times while parked, so only the acquire-wait for this initial lock is
  // recorded.
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "present_boundary-cv", /*skipHold=*/true);
  // R-BACK / PresentFrameLatency — branch on the unified
  // BoundaryPolicy resolved once at process init. Disabled is
  // filtered earlier by resolvePresentBoundaryAction (only
  // ApplyInline/Defer reach presentBoundary/deferPresentBoundary) and
  // never reaches here; AfterAcquire shares the Default wait branch (the
  // position of notePresentDequeued is the only observable difference).
  const BoundaryPolicy policy =
      presentBoundaryWaitPolicy(resolveBoundaryPolicyFromEnv());
  const auto reachedBoundary = [&] {
    switch (policy) {
      case BoundaryPolicy::DeferredPresentCompletion:
      case BoundaryPolicy::PresentCompletion:
        return queue::presentTokenWaitSatisfied(
            presentCompletedSeqId_, targetSeqId, false, false);
      case BoundaryPolicy::Completion:
        return queue::queryGetDataPollSatisfied(completedSeqIdLocked(),
                                                targetSeqId);
      case BoundaryPolicy::Default:
      case BoundaryPolicy::AfterAcquire:
        return presentDequeuedSeqId_ >= targetSeqId;
      case BoundaryPolicy::Disabled:
        return true;
    }
    return true;
  };
  if (reachedBoundary()) {
    return;
  }
  const auto waitStarted = std::chrono::steady_clock::now();
  switch (policy) {
    case BoundaryPolicy::DeferredPresentCompletion:
    case BoundaryPolicy::PresentCompletion:
      presentCompletedCv_.wait(lock, [&] { return stop_ || reachedBoundary(); });
      break;
    case BoundaryPolicy::Completion:
      finishCv_.wait(lock, [&] { return stop_ || reachedBoundary(); });
      break;
    case BoundaryPolicy::Default:
    case BoundaryPolicy::AfterAcquire:
      presentDequeuedCv_.wait(lock, [&] { return stop_ || reachedBoundary(); });
      break;
    case BoundaryPolicy::Disabled:
      break;
  }
  const auto waitElapsed = std::chrono::steady_clock::now() - waitStarted;
  // TLA+: PresentFrameLatency / AppWaitReturnSafe
  DXMT_ASSERT(stop_ || reachedBoundary());
  // TLA+: PresentFrameLatency / PresentCompletionSafety
  DXMT_ASSERT(presentCompletedSeqId_ <= completedSeqIdLocked());
  perf::countPresentBoundaryWait(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(waitElapsed).count()));
}

void CommandQueue::deferPresentBoundary(std::uint64_t presentSeqId,
                                        std::uint32_t maxFrameLatency) {
  const std::uint64_t targetSeqId =
      deferredPresentBoundaryTargetSeqId(presentSeqId, maxFrameLatency);
  if (targetSeqId == 0) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::lock_guard lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "defer_present_boundary");
  deferredPresentBoundaryTargetSeqId_ =
      std::max(deferredPresentBoundaryTargetSeqId_, targetSeqId);
  perf::countPresentBoundaryDeferred();
}

void CommandQueue::drainDeferredPresentBoundary() {
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold ("-cv"): `lock` is handed to presentCompletedCv_.wait(lock, ...)
  // below, which releases and reacquires the mutex an unbounded number of
  // times while parked.
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "drain_deferred_present_boundary-cv", /*skipHold=*/true);
  const std::uint64_t targetSeqId = deferredPresentBoundaryTargetSeqId_;
  if (targetSeqId == 0) {
    return;
  }
  const auto reachedBoundary = [&] {
    return queue::presentTokenWaitSatisfied(
        presentCompletedSeqId_, targetSeqId, false, false);
  };
  if (reachedBoundary()) {
    deferredPresentBoundaryTargetSeqId_ = 0;
    return;
  }
  perf::countPresentBoundaryDeferredWait();
  const auto waitStarted = std::chrono::steady_clock::now();
  presentCompletedCv_.wait(lock, [&] { return stop_ || reachedBoundary(); });
  const auto waitElapsed = std::chrono::steady_clock::now() - waitStarted;
  DXMT_ASSERT(stop_ || reachedBoundary());
  DXMT_ASSERT(presentCompletedSeqId_ <= completedSeqIdLocked());
  if (reachedBoundary()) {
    deferredPresentBoundaryTargetSeqId_ = 0;
  }
  perf::countPresentBoundaryWait(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(waitElapsed).count()));
}

// Commit-replay offload present-ordinal boundary. Mirrors presentBoundary /
// deferPresentBoundary above, but paces on
// presentOrdinalGate_.completedOrdinal (a count of retired presents) rather
// than a chunk seqId, since the offload path's caller (src/d3d9) tracks its
// own present ordinal instead of a queue seqId.
// TLA+: PresentFrameLatency ordinal variant (WaitOrdinal /
// PresentOrdinalWaitIsomorphism in PresentFrameLatency.tla).
//
// The policy/target mapping itself is the pure planPresentOrdinalWait()
// (dxmt9_command_queue.hpp) so it is unit-testable without a live queue;
// the wait-state mechanics themselves are the pure PresentOrdinalGate
// (also dxmt9_command_queue.hpp, unit-tested by
// present_ordinal_boundary_spec.cpp); this method only owns the mutex +
// condition-variable mechanics around them.
//
// R-BACK-2.51(h) / R-BACK-6.10: `backBufferCount` and
// `displaySyncEnabled` are folded into the effective latency via the same
// resolvedPresentFrameLatency() helper presentBoundaryLatency() uses for the
// inline seqId-based boundary. The optional back-buffer cap and the
// Immediate-present low-latency default therefore apply identically regardless
// of which boundary mechanism paces a given present.
void CommandQueue::waitPresentOrdinalBoundary(std::uint64_t presentOrdinal,
                                              std::uint32_t maxFrameLatency,
                                              std::uint32_t backBufferCount,
                                              bool displaySyncEnabled) {
  const BoundaryPolicy policy = resolveBoundaryPolicyFromEnv();
  const std::uint32_t effectiveLatency = resolvedPresentFrameLatency(
      maxFrameLatency, backBufferCount, displaySyncEnabled,
      capFrameLatencyToBackBuffers());
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold ("-cv"): `lock` is handed to presentCompletedCv_.wait(lock, ...)
  // below, which releases and reacquires the mutex an unbounded number of
  // times while parked.
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "wait_present_ordinal_boundary-cv", /*skipHold=*/true);
  const PresentOrdinalWaitPlan plan = planPresentOrdinalWait(
      policy, presentOrdinal, effectiveLatency, presentOrdinalGate_.deferredTarget);
  // Ordinals are produced by the single app-thread commit path (strictly
  // increasing), so the stored deferred target only ever needs to move
  // forward — no reset-to-0 case exists here, unlike a completion
  // watermark that can be consumed and re-armed.
  presentOrdinalGate_.deferredTarget = plan.storedDeferredTarget;
  const std::uint64_t targetOrdinal = plan.waitTargetOrdinal;
  if (!presentOrdinalGate_.needsWait(targetOrdinal)) {
    // presentOrdinalGate_.aborted: a dead offload worker can never advance
    // completedOrdinal again (see abortPresentOrdinalWaits() doc), so
    // return immediately instead of counting/starting a wait that would
    // otherwise never be satisfied by real progress.
    return;
  }
  perf::countPresentOrdinalBoundaryWait();
  const auto waitStarted = std::chrono::steady_clock::now();
  presentCompletedCv_.wait(lock, [&] {
    return presentOrdinalGate_.waitDone(targetOrdinal, stop_);
  });
  DXMT_ASSERT(presentOrdinalGate_.waitDone(targetOrdinal, stop_));
  perf::countPresentOrdinalBoundaryWaitNs(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - waitStarted).count()));
}

void CommandQueue::abortPresentOrdinalWaits() {
  const auto qmxBegin = queueMutexProbeBegin();
  std::lock_guard lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "abort_present_ordinal_waits");
  presentOrdinalGate_.aborted = true;
  presentCompletedCv_.notify_all();
}

void CommandQueue::notePresentDequeued(std::uint64_t seqId) {
  const auto qmxBegin = queueMutexProbeBegin();
  std::lock_guard lock(mutex_);
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "note_present_dequeued");
  presentDequeuedSeqId_ = std::max(presentDequeuedSeqId_, seqId);
  presentDequeuedCv_.notify_all();
}

void CommandQueue::noteSchedulingPresentDisposition(
    std::uint64_t seqId, bool published) noexcept {
  schedulingProgressWatchdog_.notePresentDisposition(seqId, published);
}

std::optional<core::metalcapture::MetalCaptureRequest>
CommandQueue::metalCaptureForPresentChunk(std::uint64_t seqId) {
  return metalCapture_.maybeCapturePresentChunk(seqId);
}

std::optional<core::metalcapture::MetalCaptureRequest>
CommandQueue::metalCaptureForChunkBegin(std::uint64_t seqId) {
  return metalCapture_.maybeCaptureAtChunkBegin(seqId);
}

bool CommandQueue::metalCaptureEnabled() const noexcept {
  return metalCapture_.enabled();
}

CommandQueue::ReplaySourcePublicationCapture::
    ReplaySourcePublicationCapture(ReplaySourcePublicationCapture&& other)
    noexcept
    : queue_(other.queue_), generation_(other.generation_) {
  other.queue_ = nullptr;
  other.generation_ = 0;
}

CommandQueue::ReplaySourcePublicationCapture&
CommandQueue::ReplaySourcePublicationCapture::operator=(
    ReplaySourcePublicationCapture&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  if (queue_) {
    queue_->abandonReplaySourcePublicationCapture(generation_);
  }
  queue_ = other.queue_;
  generation_ = other.generation_;
  other.queue_ = nullptr;
  other.generation_ = 0;
  return *this;
}

CommandQueue::ReplaySourcePublicationCapture::~ReplaySourcePublicationCapture() {
  if (queue_) {
    queue_->abandonReplaySourcePublicationCapture(generation_);
  }
}

CommandQueue::ReplaySourcePublicationCaptureResult
CommandQueue::ReplaySourcePublicationCapture::finish() noexcept {
  if (!queue_) {
    return {};
  }
  CommandQueue* queue = queue_;
  const auto generation = generation_;
  queue_ = nullptr;
  generation_ = 0;
  return queue->finishReplaySourcePublicationCapture(generation);
}

std::optional<CommandQueue::ReplaySourcePublicationCapture>
CommandQueue::beginReplaySourcePublicationCapture(
    std::span<core::metalqueue::ReplaySourcePublicationReceipt> receipts)
    noexcept {
  try {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    QueueMutexProbeScope qmxScope(
        qmxBegin, &mutex_, "begin_replay_source_publication_capture");
    if (replaySourcePublicationCapture_.has_value() || stop_ ||
        arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
        arenaAdmissionActive_.load(std::memory_order_relaxed) ||
        activeArenaBuild_.load(std::memory_order_relaxed) ||
        activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) ||
        arenaBuildContext_) {
      return std::nullopt;
    }
    // Capture starts at a source boundary. A commandless writer is harmless
    // and remains the first source owner; a populated writer would make the
    // first receipt ambiguous because its publication predates the scope.
    if (writingSlot_) {
      if (*writingSlot_ >= slots_.size() || !slots_[*writingSlot_].payload ||
          !slots_[*writingSlot_].commandsEmpty()) {
        return std::nullopt;
      }
    }
    if (replaySourcePublicationCaptureGeneration_ >=
        std::numeric_limits<std::uint64_t>::max() - 1u) {
      return std::nullopt;
    }
    const auto generation = ++replaySourcePublicationCaptureGeneration_;
    replaySourcePublicationCapture_.emplace(
        ReplaySourcePublicationCaptureContext{
            .receipts = receipts,
            .count = 0,
            .overflow = false,
            .failed = false,
            .ownerThread = std::this_thread::get_id(),
            .generation = generation,
        });
    queueLifecycle_.setReplaySourcePublicationSink(
        core::metalqueue::ReplaySourcePublicationSink{
            .context = this,
            .fn = &CommandQueue::replaySourcePublicationCaptureObserver,
        });
    return ReplaySourcePublicationCapture(*this, generation);
  } catch (...) {
    return std::nullopt;
  }
}

void CommandQueue::replaySourcePublicationCaptureObserver(
    void* context,
    const core::metalqueue::ReplaySourcePublicationReceipt& receipt) noexcept {
  auto* queue = static_cast<CommandQueue*>(context);
  if (queue) {
    // QueueLifecycle invokes this synchronously after Tape Ready publication
    // while the scheduling mutex is held. Do not acquire another lock or call
    // any drain/worker callback from this cold sink.
    queue->recordReplaySourcePublicationLocked(receipt);
  }
}

void CommandQueue::recordReplaySourcePublicationLocked(
    const core::metalqueue::ReplaySourcePublicationReceipt& receipt) noexcept {
  auto& capture = replaySourcePublicationCapture_;
  if (!capture.has_value()) {
    return;
  }
  auto& context = *capture;
  if (context.ownerThread != std::this_thread::get_id()) {
    context.failed = true;
    return;
  }
  const auto metadata = cpuReadyTape_.sourceMetadata(
      receipt.source.id, receipt.source.storage,
      core::CpuReadyTape::State::Ready);
  const bool sourceMatchesSlot =
      receipt.controlIndex < slots_.size() &&
      core::CpuReadyTape::SourceRef{
          .id = slots_[receipt.controlIndex].sourceId,
          .storage = slots_[receipt.controlIndex].storage,
      } == receipt.source;
  if (!receipt.source.valid() || !metadata.has_value() ||
      *metadata != receipt.metadata || !receipt.metadata.valid() ||
      receipt.metadata.rawOrdinal != 0u ||
      receipt.metadata.sourceOrdinal != receipt.metadata.seqId ||
      !sourceMatchesSlot) {
    context.failed = true;
    return;
  }
  if (context.count != 0u &&
      receipt.metadata.seqId <=
          context.receipts[context.count - 1u].metadata.seqId) {
    context.failed = true;
    return;
  }
  if (context.count >= context.receipts.size()) {
    context.overflow = true;
    return;
  }
  context.receipts[context.count++] = receipt;
}

CommandQueue::ReplaySourcePublicationCaptureResult
CommandQueue::finishReplaySourcePublicationCapture(
    std::uint64_t generation) noexcept {
  try {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_,
                                  "finish_replay_source_publication_capture");
    if (!replaySourcePublicationCapture_.has_value() ||
        replaySourcePublicationCapture_->generation != generation) {
      return {};
    }
    auto& capture = *replaySourcePublicationCapture_;
    const bool ownerMatches =
        capture.ownerThread == std::this_thread::get_id();
    bool writerClean = true;
    if (writingSlot_) {
      if (*writingSlot_ >= slots_.size()) {
        writerClean = false;
      } else {
        const auto& writer = slots_[*writingSlot_];
        writerClean = writer.state == core::ChunkSlot::State::Writing &&
            writer.payload != nullptr && writer.commandsEmpty();
      }
    }
    const bool noActiveBuild =
        !arenaAdmissionActive_.load(std::memory_order_relaxed) &&
        !activeArenaBuild_.load(std::memory_order_relaxed) &&
        !activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) &&
        !arenaBuildContext_.has_value();
    const bool complete = !stop_ &&
        !arenaBuildPoisoned_.load(std::memory_order_relaxed) &&
        ownerMatches && writerClean && noActiveBuild && !capture.overflow &&
        !capture.failed;
    const auto count = capture.count;
    queueLifecycle_.setReplaySourcePublicationSink({});
    if (!complete) {
      requestSchedulingStopLocked();
    }
    replaySourcePublicationCapture_.reset();
    return {.complete = complete, .count = count};
  } catch (...) {
    return {};
  }
}

void CommandQueue::abandonReplaySourcePublicationCapture(
    std::uint64_t generation) noexcept {
  try {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(
        qmxBegin, &mutex_, "abandon_replay_source_publication_capture");
    if (!replaySourcePublicationCapture_.has_value() ||
        replaySourcePublicationCapture_->generation != generation) {
      return;
    }
    queueLifecycle_.setReplaySourcePublicationSink({});
    // An unfinished scope may have allowed an ordinary publication to escape
    // without the caller consuming its receipt. Fail closed even when count is
    // still zero; this scope is deliberately a cold harness boundary.
    requestSchedulingStopLocked();
    replaySourcePublicationCapture_.reset();
  } catch (...) {
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    wsiAdmissionStopped_.store(true, std::memory_order_release);
    writeCv_.notify_all();
    encodeCv_.notify_all();
    finishCv_.notify_all();
    presentCompletedCv_.notify_all();
    presentDequeuedCv_.notify_all();
  }
}

void CommandQueue::failStopReplaySourceExecution() noexcept {
  try {
    const auto qmxBegin = queueMutexProbeBegin();
    std::lock_guard lock(mutex_);
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_,
                                  "fail_stop_replay_source_execution");
    requestSchedulingStopLocked();
  } catch (...) {
    arenaBuildPoisoned_.store(true, std::memory_order_release);
    wsiAdmissionStopped_.store(true, std::memory_order_release);
    writeCv_.notify_all();
    encodeCv_.notify_all();
    finishCv_.notify_all();
    presentCompletedCv_.notify_all();
    presentDequeuedCv_.notify_all();
  }
}

std::optional<core::metalcapture::MetalCaptureRequest>
CommandQueue::notePresentChunkForCapture(std::uint64_t seqId) {
  return metalCapture_.maybePresentChunkClosesSession(seqId);
}

bool CommandQueue::hasCompletedPendingWork() {
  if (executionLane_ == direct_wire::ExecutionLane::DirectWireEncode) {
    const auto p = directEncodeQueue_.progress();
    return !p.failStop && !p.stopped && p.encodedOrdinal == p.lastAdmittedOrdinal &&
        p.completedSeqId == p.lastAdmittedSeqId && p.pendingCompletions == 0;
  }
  std::lock_guard lock(mutex_);
  if (writingSlot_) {
    if (*writingSlot_ >= slots_.size()) return false;
    const auto* payload = slots_[*writingSlot_].payload;
    if (!payload || !payload->commandsEmpty()) return false;
  }
  const auto next = nextSeqId_.load(std::memory_order_relaxed);
  return !stop_ && !arenaBuildPoisoned_.load(std::memory_order_relaxed) &&
      !arenaAdmissionActive_.load(std::memory_order_relaxed) &&
      !activeArenaBuild_.load(std::memory_order_relaxed) &&
      !activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) &&
      !arenaBuildContext_ && next != 0u &&
      completedSeqIdLocked() >= next - 1u;
}

std::optional<std::unique_lock<std::mutex>>
CommandQueue::beginRenderTapeCheckpoint() noexcept {
  try {
    std::unique_lock lock(mutex_);
    const auto quiescent = [&] {
      return renderTapeBackbufferSeedBuildQuiescent(
          arenaAdmissionActive_.load(std::memory_order_relaxed),
          activeArenaBuild_.load(std::memory_order_relaxed) != nullptr,
          activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) != nullptr,
          arenaBuildContext_.has_value(), directChunkSlotBuildContext_.has_value());
    };
    const auto terminal = [&] {
      return stop_ || arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
          queryPendingTerminal_.load(std::memory_order_relaxed) ||
          queueLifecycle_.queryCompletionFailed();
    };
    if (!quiescent() || terminal()) return std::nullopt;
    queueLifecycle_.flushAndWait(lock, kMaxQueuedChunks,
        [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot, perf::ChunkPublishReason::Flush);
        });
    // flushAndWait releases the lock. Re-establish writer ownership before
    // accessing the payload: borrowed appends do not hold this mutex.
    if (!quiescent() || terminal()) return std::nullopt;
    if (writingSlot_) {
      if (*writingSlot_ >= slots_.size()) return std::nullopt;
      const auto* payload = slots_[*writingSlot_].payload;
      if (!payload || !payload->commandsEmpty()) return std::nullopt;
    }
    // A newly staged texture upload need not have an ordinary writer. Publish
    // it explicitly and fence the same Metal queue used by Initializer. Do
    // not wait on a signal that an errored upload might never produce.
    if (initializer_) {
      const auto prefix = initializer_->publishQueryPrefixUnlocked();
      if (!prefix || terminal()) return std::nullopt;
      if (*prefix != 0u) {
        if (!query::asynchronousFencesEnabled()) return std::nullopt;
        auto fence = newCommandBuffer();
        if (!fence) return std::nullopt;
        fence.commit();
        const auto started = std::chrono::steady_clock::now();
        fence.waitUntilCompleted();
        perf::countSyncWait(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count()));
        if (fence.status() != WMTCommandBufferStatusCompleted) return std::nullopt;
      }
    }
    const auto uploads = initializer_ ? initializer_->queryProgressUnlocked()
        : resources::Initializer::QueryProgress{};
    const auto next = nextSeqId_.load(std::memory_order_relaxed);
    const bool complete = renderTapeCheckpointCompletionAllowed({
        .nextSequence = next,
        .publishedSequence = lastCommittedSeqId_,
        .completedSequence = completedSeqIdLocked(),
        .initializerPublished = uploads.published,
        .initializerCompleted = uploads.completed,
        .inflightCount = inflightCount_,
        .buildQuiescent = quiescent(),
        .writingEmpty = true,
        .initializerPending = initializer_ && initializer_->hasPendingUploadsUnlocked(),
        .initializerTrackingAvailable = query::asynchronousFencesEnabled(),
        .initializerFailed = uploads.failed,
        .terminal = terminal(),
    });
    if (!complete) return std::nullopt;
    return std::optional<std::unique_lock<std::mutex>>(std::move(lock));
  } catch (...) {
    return std::nullopt;
  }
}

std::uint64_t CommandQueue::allocateQueryQueueIdentity() noexcept {
  static std::atomic<std::uint64_t> next{1};
  auto value = next.load(std::memory_order_relaxed);
  while (value != std::numeric_limits<std::uint64_t>::max()) {
    if (next.compare_exchange_weak(value, value + 1,
                                  std::memory_order_relaxed)) return value;
  }
  return 0;  // Exhaustion fails closed, never wrap into another incarnation.
}

bool CommandQueue::installTapeRuntimeObserver(
    render::TapeRuntimeObserverSink sink,
    render::TapeRuntimeBaseline& baseline) noexcept {
  baseline = {};
  if (!sink) return false;
  try {
    std::lock_guard lock(mutex_);
    if (tapeRuntimeObserver_ || stop_ || !queryQueueIdentity_ ||
        arenaAdmissionActive_.load(std::memory_order_relaxed) ||
        activeArenaBuild_.load(std::memory_order_relaxed) ||
        activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) ||
        arenaBuildContext_ || directChunkSlotBuildContext_ ||
        inflightCount_ || completedSeqIdLocked() != lastCommittedSeqId_ ||
        (writingSlot_ && (!slots_[*writingSlot_].payload ||
                         !slots_[*writingSlot_].payload->commandsEmpty())))
      return false;
    const auto uploads = initializer_ ? initializer_->queryProgressUnlocked()
        : resources::Initializer::QueryProgress{};
    if (uploads.failed || uploads.published != uploads.completed ||
        (initializer_ && initializer_->hasPendingUploadsUnlocked())) return false;
    baseline = {queryQueueIdentity_, lastCommittedSeqId_, completedSeqIdLocked(),
                uploads.published, uploads.completed, cpuReadySessionLaneEnabled_};
    if (!tapeRuntimeObserverEndpoint_.attach(sink)) return false;
    tapeRuntimeObserver_ = sink;
    return true;
  } catch (...) { return false; }
}

std::optional<CommandQueue::RenderTapeArmState>
CommandQueue::inspectRenderTapeArmState() noexcept {
  try {
    std::lock_guard lock(mutex_);
    const bool quiescent = renderTapeBackbufferSeedBuildQuiescent(
        arenaAdmissionActive_.load(std::memory_order_relaxed),
        activeArenaBuild_.load(std::memory_order_relaxed) != nullptr,
        activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) != nullptr,
        arenaBuildContext_.has_value(), directChunkSlotBuildContext_.has_value());
    // Borrowed appenders do not hold mutex_. Do not read a payload until the
    // same cold-entry predicate used by checkpoint admission excludes them.
    bool writingEmpty = quiescent && !writingSlot_;
    if (quiescent && writingSlot_ && *writingSlot_ < slots_.size()) {
      const auto* payload = slots_[*writingSlot_].payload;
      writingEmpty = payload && payload->commandsEmpty();
    }
    return RenderTapeArmState{
        .checkpoint = {
            .nextSequence = nextSeqId_.load(std::memory_order_relaxed),
            .publishedSequence = lastCommittedSeqId_,
            .completedSequence = completedSeqIdLocked(),
            .inflightCount = inflightCount_,
            .buildQuiescent = quiescent,
            .writingEmpty = writingEmpty,
            .initializerPending = initializer_ && initializer_->hasPendingUploadsUnlocked(),
            .initializerTrackingAvailable = query::asynchronousFencesEnabled(),
            .terminal = stop_ || arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
                queryPendingTerminal_.load(std::memory_order_relaxed) ||
                queueLifecycle_.queryCompletionFailed(),
        },
        .initializerPresent = bool(initializer_),
        .initializerProgressAvailable = !initializer_,
    };
  } catch (...) { return std::nullopt; }
}

bool CommandQueue::installTapeRuntimeCapture(
    std::shared_ptr<render::TapeRuntimeCaptureAttachment> owner,
    render::TapeRuntimeBaseline& baseline,
    TapeAttachmentObservation* attachments) noexcept {
  baseline = {};
  if (!owner || !owner->edges().active()) return false;
  const auto sink = owner->sink();
  if (!sink) return false;
  try {
    std::lock_guard lock(mutex_);
    // Identical arm watermark to the legacy observer, with no publication or
    // synthetic fence. The retained arm additionally rejects terminal health.
    if (tapeRuntimeObserver_ || stop_ || !queryQueueIdentity_ ||
        queryPendingTerminal_.load(std::memory_order_relaxed) ||
        queueLifecycle_.queryCompletionFailed() ||
        arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
        arenaAdmissionActive_.load(std::memory_order_relaxed) ||
        activeArenaBuild_.load(std::memory_order_relaxed) ||
        activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) ||
        arenaBuildContext_ || directChunkSlotBuildContext_ ||
        inflightCount_ || completedSeqIdLocked() != lastCommittedSeqId_)
      return false;
    if (writingSlot_ && (*writingSlot_ >= slots_.size() ||
        !slots_[*writingSlot_].payload ||
        !slots_[*writingSlot_].payload->commandsEmpty())) return false;
    const auto uploads = initializer_ ? initializer_->queryProgressUnlocked()
        : resources::Initializer::QueryProgress{};
    if (uploads.failed || uploads.published != uploads.completed ||
        (initializer_ && initializer_->hasPendingUploadsUnlocked())) return false;
    if (attachments) {
      // Only the already-quiescent cold arm may read encoder-owned history.
      // Unknown/missing current identities cannot be reported as untouched.
      bool foundCurrent = !currentBackBuffer_;
      for (const auto& probe : attachments->probes) {
        if (!probe.handle) return false;
        foundCurrent |= probe.handle == currentBackBuffer_;
      }
      if (!foundCurrent) return false;
    }
    if (!tapeRuntimeObserverEndpoint_.attachRetained(owner)) return false;
    if (attachments) {
      for (auto& probe : attachments->probes) {
        probe.touched = isColorHandleTouched(probe.handle);
        probe.currentBackbuffer = probe.handle == currentBackBuffer_;
      }
      attachments->discard = backBufferDiscardAfterPresent_;
      attachments->hasCurrentBackbuffer = bool(currentBackBuffer_);
      attachments->actionProfile = renderTapeActionProfileSnapshot();
    }
    tapeRuntimeObserver_ = sink;
    baseline = {queryQueueIdentity_, lastCommittedSeqId_, completedSeqIdLocked(),
                uploads.published, uploads.completed, cpuReadySessionLaneEnabled_};
    return true;
  } catch (...) { return false; }
}

render::TapeRuntimeCaptureLease CommandQueue::acquireTapeRuntimeCapture() noexcept {
  return tapeRuntimeObserverEndpoint_.acquireCapture();
}

void CommandQueue::observeTapeRuntimeOrdinaryCoordinatorAdmission(
    const render::TapeRuntimeCaptureLease& expectedLease,
    render::TapeOrdinaryCoordinatorAdmission value) noexcept {
  try {
    std::lock_guard lock(mutex_);
    if (cpuReadySessionLaneEnabled_ || !queryQueueIdentity_ || !tapeRuntimeObserver_)
      return;
    const auto current = tapeRuntimeObserverEndpoint_.acquireCapture();
    if (!expectedLease.matches(current)) return;
    value.queue = queryQueueIdentity_;
    // A retired raw cannot borrow a replacement arm. The same retained lease
    // still passes short endpoint admission; lifetime alone grants no access.
    (void)expectedLease.dispatch({
        .edge = render::TapeRuntimeEdge::OrdinaryCoordinatorAdmission,
        .ordinaryAdmission = value});
  } catch (...) {
    // Diagnostics never alter the selected route, coordinator result or queue.
  }
}

bool CommandQueue::removeTapeRuntimeObserver(
    render::TapeRuntimeObserverSink sink) noexcept {
  try {
    {
      std::lock_guard lock(mutex_);
      if (!sink) return false;
      if (!tapeRuntimeObserver_) return true;
      if (!render::tapeRuntimeObserverMatches(tapeRuntimeObserver_, sink)) return false;
      tapeRuntimeObserver_ = {};
    }
    // An admitted short visit may still need the queue mutex. Clear producer
    // selection first, then close admission/join without holding that mutex.
    if (tapeRuntimeObserverEndpoint_.detach(sink)) return true;
    {
      std::lock_guard lock(mutex_);
      if (!tapeRuntimeObserver_) tapeRuntimeObserver_ = sink;
    }
    return false;
  } catch (...) { return false; }
}

bool CommandQueue::refreshTapeRuntimeCompletions(
    render::TapeRuntimeObserverSink sink) noexcept {
  try {
    std::lock_guard lock(mutex_);
    if (!render::tapeRuntimeObserverMatches(tapeRuntimeObserver_, sink) || stop_ ||
        arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
        queueLifecycle_.queryCompletionFailed()) return false;
    return !initializer_ || initializer_->refreshTapeRuntimeCompletionsUnlocked();
  } catch (...) { return false; }
}

void CommandQueue::revokeTapeRuntimeObserver(render::TapeRuntimeObserverSink sink) noexcept {
  {
    std::lock_guard lock(mutex_);
    if (render::tapeRuntimeObserverMatches(tapeRuntimeObserver_, sink))
      tapeRuntimeObserver_ = {};
  }
  tapeRuntimeObserverEndpoint_.revoke(sink);
}

void CommandQueue::observeTapeRuntimePublicationLocked(
    core::CpuReadyTape::SourceRef source) noexcept {
  const auto sink = tapeRuntimeObserver_;
  if (!sink) return;
  const auto metadata = cpuReadyTape_.sourceMetadata(
      source.id, source.storage, core::CpuReadyTape::State::Ready);
  const auto payload = cpuReadyTape_.resolveSourcePayload(
      source.id, source.storage, core::CpuReadyTape::State::Ready);
  std::size_t controlIndex = SIZE_MAX;
  for (std::size_t index = 0u; index < slots_.size(); ++index)
    if (slots_[index].sourceId == source.id && slots_[index].storage == source.storage)
      controlIndex = index;
  if (!metadata || !payload.valid()) {
    sink.fn(sink.context, {.edge = render::TapeRuntimeEdge::Failed});
    return;
  }
  sink.fn(sink.context, {
      .edge = render::TapeRuntimeEdge::Publish,
      .writer = {queryQueueIdentity_, source.id.index, source.id.generation,
                 source.storage.generation},
      .source = source, .metadata = *metadata, .payload = payload,
      .controlIndex = controlIndex, .sequence = metadata->seqId});
}

bool CommandQueue::setOcclusionScope(query::OcclusionScopeRef scope) noexcept {
  try {
    std::unique_lock lock(mutex_);
    if (!queryQueueIdentity_ || stop_ || queueLifecycle_.queryCompletionFailed() ||
        arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
        arenaAdmissionActive_.load(std::memory_order_relaxed) ||
        activeArenaBuild_.load(std::memory_order_relaxed) ||
        activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) ||
        arenaBuildContext_ || directChunkSlotBuildContext_) {
      return false;
    }

    bool hadCommands = false;
    if (writingSlot_) {
      if (*writingSlot_ >= slots_.size() || !slots_[*writingSlot_].payload) {
        return false;
      }
      hadCommands = !slots_[*writingSlot_].payload->commandsEmpty();
    }

    // Scope replacement is a source boundary. A populated writer must use
    // the ordinary publication path so it receives one seqId, its resource
    // marks, and the old scope snapshot. At the cap, request the same sticky
    // submission used by publishQueryEnd; commitCurrentChunk performs only
    // the existing bounded admission wait and never waits for this query.
    bool retainedRangeWriter = false;
    if (hadCommands && query::scopeRangesEnabled() &&
        (!slots_[*writingSlot_].payload->queryEndMarker ||
         slots_[*writingSlot_].payload->queryRanges)) {
      auto& writer = slots_[*writingSlot_];
      auto& payload = *writer.payload;
      if (!payload.queryRanges) {
        payload.queryRanges = std::make_shared<render::SlotQueryRanges>(
            query::WriterIdentity{queryQueueIdentity_, writer.sourceId.index,
                writer.sourceId.generation, writer.storage.generation}, UINT32_MAX);
      }
      if (!finishQueryRangePrefix(*this, payload)) {
        requestSchedulingStopLocked();
        return false;
      }
      retainedRangeWriter = !payload.queryRanges->mustPublishBeforeNextScope();
    }
    if (hadCommands && !retainedRangeWriter) {
      if (inflightCount_ >= kMaxQueuedChunks) {
        (void)queueLifecycle_.requestQuerySubmission(lastCommittedSeqId_);
      }
      if (!queueLifecycle_.commitCurrentChunk(
              lock, kMaxQueuedChunks,
              [this](core::ChunkSlot& slot) {
                prepareSlotForPublish(*this, pool_, slot,
                                      perf::ChunkPublishReason::SemanticBoundary);
              }) ||
          stop_ || arenaBuildPoisoned_.load(std::memory_order_relaxed)) {
        return false;
      }
    }

    // Do this only after actual publication succeeds. An empty compatibility
    // writer is intentionally left uncommitted, so no fake seqId is emitted.
    query::splitdiag::note(scope ? query::splitdiag::Kind::ScopeNonempty
                                : query::splitdiag::Kind::ScopeEmpty,
                          queryQueueIdentity_, lastCommittedSeqId_,
                          hadCommands && !retainedRangeWriter);
    if (::dxmt9::supply::enabled())
      ::dxmt9::supply::record(::dxmt9::supply::Event::ScopeBoundary,
          &queueLifecycle_, lastCommittedSeqId_,
          (std::uint64_t(hadCommands && !retainedRangeWriter) << 63) |
          (std::uint64_t(occlusionScope_ ? occlusionScope_->count : 0) << 32) |
              std::uint64_t(scope ? scope->count : 0));
    occlusionScope_ = std::move(scope);
    return true;
  } catch (...) {
    failStopReplaySourceExecution();
    return false;
  }
}

query::EndReceipt CommandQueue::publishQueryEnd() noexcept {
  try {
    std::unique_lock lock(mutex_);
    if (!queryQueueIdentity_ || stop_ || queueLifecycle_.queryCompletionFailed() ||
        arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
        arenaAdmissionActive_.load(std::memory_order_relaxed) ||
        activeArenaBuild_.load(std::memory_order_relaxed) ||
        activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) ||
        arenaBuildContext_) return {};
    std::uint64_t initializerPrefix = 0;
    if (initializer_) {
      const auto prefix = initializer_->publishQueryPrefixUnlocked();
      if (!prefix) {
        requestSchedulingStopLocked();
        return {};
      }
      initializerPrefix = *prefix;
    }
    bool hadCommands = false;
    std::uint32_t endCursor = 0u;
    if (writingSlot_) {
      if (*writingSlot_ >= slots_.size() || !slots_[*writingSlot_].payload)
        return {};
      hadCommands = !slots_[*writingSlot_].payload->commandsEmpty();
      if (slots_[*writingSlot_].payload->commandCount() > UINT32_MAX) return {};
      endCursor = static_cast<std::uint32_t>(
          slots_[*writingSlot_].payload->commandCount());
    }
    const auto observeEnd = [&](query::EndReceipt receipt) {
      if (tapeRuntimeObserver_ && receipt.valid()) {
        tapeRuntimeObserver_.fn(tapeRuntimeObserver_.context, {
            .edge = render::TapeRuntimeEdge::QueryEnd,
            .writer = receipt.marker ? receipt.marker->owner() : query::WriterIdentity{},
            .sequence = receipt.snapshot().sequence,
            .initializer = receipt.prefix.initializer,
            .commandIndex = endCursor});
      }
      return receipt;
    };
    if (hadCommands && query::scopeRangesEnabled() &&
        inflightCount_ < kMaxQueuedChunks) {
      auto& writer = slots_[*writingSlot_];
      auto& payload = *writer.payload;
      if (payload.queryRanges) {
        if (!finishQueryRangePrefix(*this, payload)) {
          requestSchedulingStopLocked();
          return {};
        }
        render::QueryRangeEndReceipt receipt;
        const bool shared = bool(payload.queryEndMarker);
        const auto status = payload.queryRanges->end(
            payload.queryRanges->identity(), initializerPrefix, receipt);
        if (status == render::QueryRangeStatus::Accepted) {
          payload.queryEndMarker = payload.queryRanges->marker();
          query::splitdiag::note(shared ? query::splitdiag::Kind::DeferredShared
                                       : query::splitdiag::Kind::DeferredNew,
                                queryQueueIdentity_, 0);
          return observeEnd(receipt.fence());
        }
        if (status != render::QueryRangeStatus::Capacity) {
          requestSchedulingStopLocked();
          return {};
        }
        // END capacity uses eager publication of this complete writer.
      }
    }
    // Admit a deferred writer only below the publication cap. Otherwise use
    // the eager Issue path (and its existing progress/backpressure protocol).
    // Until this writer publishes no later source can consume its credit.
    if (hadCommands && !slots_[*writingSlot_].payload->queryRanges &&
        query::coalesceEndsEnabled() &&
        inflightCount_ < kMaxQueuedChunks) {
      auto& writer = slots_[*writingSlot_];
      auto& marker = writer.payload->queryEndMarker;
      const query::WriterIdentity owner{queryQueueIdentity_, writer.sourceId.index,
          writer.sourceId.generation, writer.storage.generation};
      if (!owner.valid()) return {};
      const bool shared = bool(marker);
      if (!marker) marker = std::make_shared<query::EndMarker>(owner);
      if (marker->owner() != owner || marker->sequence()) return {};
      query::EndReceipt receipt{queryQueueIdentity_, 0, initializerPrefix};
      receipt.marker = marker;
      query::splitdiag::note(shared ? query::splitdiag::Kind::DeferredShared
                                   : query::splitdiag::Kind::DeferredNew,
                            queryQueueIdentity_, 0);
      return observeEnd(std::move(receipt));
    }
    // If Issue meets an inflight admission cap, older parked work must still
    // be allowed to submit. This is a progress request, never fake completion.
    if (inflightCount_ >= kMaxQueuedChunks) {
      query::splitdiag::note(query::splitdiag::Kind::EagerCapacity,
                            queryQueueIdentity_, lastCommittedSeqId_);
      (void)queueLifecycle_.requestQuerySubmission(lastCommittedSeqId_);
    }
    const bool published = queueLifecycle_.commitCurrentChunk(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::QueryEnd);
        });
    if (stop_ || arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
        (hadCommands && !published)) return {};
    // The prefix is fixed under the same lock as actual publication. Empty
    // ENDs share the preceding prefix; future appends cannot extend this fence.
    query::splitdiag::note(hadCommands ? query::splitdiag::Kind::EagerEnd
                                      : query::splitdiag::Kind::EmptyEnd,
                          queryQueueIdentity_, lastCommittedSeqId_);
    return observeEnd({queryQueueIdentity_, lastCommittedSeqId_, initializerPrefix});
  } catch (...) {
    failStopReplaySourceExecution();
    return {};
  }
}

query::Progress CommandQueue::queryProgress() noexcept {
  if (executionLane_ == direct_wire::ExecutionLane::DirectWireEncode) {
    const auto p = directEncodeQueue_.progress();
    return {queryQueueIdentity_, p.lastAdmittedSeqId, p.completedSeqId, p.failStop};
  }
  std::lock_guard lock(mutex_);
  const auto uploads = initializer_ ? initializer_->queryProgressUnlocked()
      : resources::Initializer::QueryProgress{};
  return {queryQueueIdentity_, lastCommittedSeqId_, completedSeqIdLocked(),
          stop_ || arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
              queueLifecycle_.queryCompletionFailed() || uploads.failed,
          uploads.published, uploads.completed};
}

query::Poll CommandQueue::pollQueryFence(const query::EndReceipt& receipt,
                                        bool flush) noexcept {
  if (query::coveredPendingEnabled()) {
    const auto covered = queryPendingCovered_.load(std::memory_order_acquire);
    const auto completed = completedSeqIdAcquire();
    const auto uploads = queryInitializerSucceeded_.load(std::memory_order_acquire);
    // Monotone terminal observations admit a control linearization point
    // during these reads. A concurrent failure may overlap the return;
    // success and initializer refresh ALWAYS take the locked path below.
    const bool terminal = queryPendingTerminal_.load(std::memory_order_acquire) ||
        arenaBuildPoisoned_.load(std::memory_order_acquire) ||
        queueLifecycle_.queryCompletionFailed();
    if (query::coveredPending(receipt.prefix, queryQueueIdentity_, covered,
                             completed, uploads, terminal, bool(receipt.marker))) {
      if (query::polldiag::mode()) {
        return query::polldiag::observe(flush, [] {
          query::polldiag::active->coveredPending = true;
          return query::Poll::Pending;
        });
      }
      return query::Poll::Pending;
    }
  }
  if (!query::polldiag::mode()) return pollQueryFenceImpl<false>(receipt, flush);
  return query::polldiag::observe(flush, [&] {
    return pollQueryFenceImpl<true>(receipt, flush);
  });
}

template<bool Observe>
query::Poll CommandQueue::pollQueryFenceImpl(const query::EndReceipt& receipt,
                                            bool flush) noexcept {
  namespace diag = query::polldiag;
  try {
    if (executionLane_ == direct_wire::ExecutionLane::DirectWireEncode) {
      // Direct receipts name the direct FIFO, never the legacy slot cursor.
      // FLUSH waits its single drain fence; it must not publish a legacy slot.
      if (flush && !drainDirectEncodeQueue()) return query::Poll::Failed;
      const auto p = directEncodeQueue_.progress();
      return query::classifyEnd(receipt, {queryQueueIdentity_,
          p.lastAdmittedSeqId, p.completedSeqId, p.failStop});
    }
    auto lock = waittrace::enabled() && waittrace::inWindow()
        ? waittrace::queryLock(mutex_, queryQueueIdentity_, receipt.prefix.sequence,
                              receipt.prefix.initializer, receipt.prefix.queue)
        : std::unique_lock<std::mutex>(mutex_);
    diag::mark<Observe>(diag::Phase::QueueWait);
    const auto uploads = initializer_ ? initializer_->queryProgressUnlocked()
        : resources::Initializer::QueryProgress{};
    const query::Progress progress{
        queryQueueIdentity_, lastCommittedSeqId_, completedSeqIdLocked(),
        stop_ || arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
            queueLifecycle_.queryCompletionFailed() || uploads.failed,
        uploads.published, uploads.completed};
    auto result = query::classifyEnd(receipt, progress);
    diag::mark<Observe>(diag::Phase::Classify);
    if (result != query::Poll::Pending || !flush) return result;
    if (receipt.marker && !receipt.marker->sequence()) {
      diag::marker<Observe>();
      if (arenaAdmissionActive_.load(std::memory_order_relaxed) ||
          activeArenaBuild_.load(std::memory_order_relaxed) ||
          activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) ||
          arenaBuildContext_) return query::Poll::Invalid;
      if (!writingSlot_ || *writingSlot_ >= slots_.size()) return query::Poll::Invalid;
      const auto& writer = slots_[*writingSlot_];
      const query::WriterIdentity owner{queryQueueIdentity_, writer.sourceId.index,
          writer.sourceId.generation, writer.storage.generation};
      if (!writer.payload || writer.payload->queryEndMarker != receipt.marker ||
          receipt.marker->owner() != owner || writer.payload->commandsEmpty())
        return query::Poll::Invalid;
      if (inflightCount_ >= kMaxQueuedChunks) {
        // A different source cannot pass an unpublished writer. Reject a
        // violated admission witness rather than silently dropping a FLUSH.
        requestSchedulingStopLocked();
        return query::Poll::Failed;
      }
      // Capacity is available while holding the writer mutex. No GPU wait or
      // speculative nextSeqId receipt is introduced by the poll.
      if (!queueLifecycle_.commitCurrentChunk(lock, kMaxQueuedChunks,
          [this](core::ChunkSlot& slot) {
            prepareSlotForPublish(*this, pool_, slot, perf::ChunkPublishReason::QueryPoll);
          }) || !receipt.marker->sequence() || stop_ ||
          arenaBuildPoisoned_.load(std::memory_order_relaxed)) return query::Poll::Failed;
      query::splitdiag::note(query::splitdiag::Kind::FlushPublish,
                            queryQueueIdentity_, receipt.marker->sequence());
    }
    diag::mark<Observe>(diag::Phase::Marker);
    const auto fence = receipt.snapshot();
    if (!queueLifecycle_.requestQuerySubmission(fence.sequence))
      return query::Poll::Failed;
    if (query::coveredPendingEnabled() && !receipt.marker && !progress.failed) {
      queryInitializerSucceeded_.store(std::max(
          queryInitializerSucceeded_.load(std::memory_order_relaxed),
          uploads.completed), std::memory_order_release);
      queryPendingCovered_.store(std::max(
          queryPendingCovered_.load(std::memory_order_relaxed), fence.sequence),
          std::memory_order_release);
    }
    // Publication/submission request never authorizes success. Re-poll the
    // actual completion frontiers on the next call.
    return query::Poll::Pending;
  } catch (...) {
    failStopReplaySourceExecution();
    return query::Poll::Failed;
  }
}

bool CommandQueue::publishReplayDiagnosticBoundary() noexcept {
  // Diagnostics count completed cut requests, including state-only no-ops.
  // Keep that receipt contract while sharing the actual publication seam.
  return publishReplaySourceBoundary().status !=
      ReplaySourceBoundaryStatus::Rejected;
}

CommandQueue::ReplaySourceBoundaryResult
CommandQueue::publishReplaySourceBoundary() noexcept {
  return publishReplaySourceBoundary(ReplaySourceBoundaryExpectation{});
}

CommandQueue::ReplaySourceBoundaryResult
CommandQueue::publishReplaySourceBoundary(
    ReplaySourceBoundaryExpectation expected) noexcept {
  ReplaySourceBoundaryResult result{};
  try {
    std::unique_lock lock(mutex_);
    if ((!expected.empty() && !expected.valid()) ||
        stop_ || arenaBuildPoisoned_.load(std::memory_order_relaxed) ||
        arenaAdmissionActive_.load(std::memory_order_relaxed) ||
        activeArenaBuild_.load(std::memory_order_relaxed) ||
        activeDirectChunkSlotBuild_.load(std::memory_order_relaxed) ||
        arenaBuildContext_) {
      return result;
    }
    if (!writingSlot_) {
      if (expected.empty()) {
        result.status = ReplaySourceBoundaryStatus::Empty;
      }
      return result;
    }
    if (*writingSlot_ >= slots_.size() || !slots_[*writingSlot_].payload) {
      return result;
    }
    const auto controlIndex = *writingSlot_;
    auto& slot = slots_[controlIndex];
    const core::CpuReadyTape::SourceRef currentSource{
        .id = slot.sourceId,
        .storage = slot.storage,
    };
    const auto nextSeqId = nextSeqId_.load(std::memory_order_relaxed);
    if (!currentSource.valid() || nextSeqId == 0u) {
      return result;
    }
    if (!expected.empty() &&
        (expected.source != currentSource || expected.seqId != nextSeqId)) {
      return result;
    }
    if (slot.commandsEmpty()) {
      result.status = ReplaySourceBoundaryStatus::Empty;
      return result;
    }

    bool captured = false;
    const bool published = queueLifecycle_.commitCurrentChunk(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& value) {
          prepareSlotForPublish(*this, pool_, value,
                                perf::ChunkPublishReason::Flush);
        }, core::metalqueue::CompatibilityPublicationIdentity{}, [&] {
          // commitCurrentChunk invokes this while the queue mutex is still
          // held, immediately after Tape sealAndPublish and before the slot
          // becomes visible to the encode worker. Read the exact published
          // metadata here; never infer it from sequence highwater.
          result.source = core::CpuReadyTape::SourceRef{
              .id = slot.sourceId,
              .storage = slot.storage,
          };
          result.metadata = cpuReadyTape_.sourceMetadata(
              result.source.id, result.source.storage,
              core::CpuReadyTape::State::Ready)
                                .value_or(core::CpuReadySourceMetadata{});
          captured = result.source == currentSource &&
              result.metadata.valid() && result.metadata.rawOrdinal == 0u &&
              result.metadata.seqId == nextSeqId &&
              result.metadata.sourceOrdinal == nextSeqId;
        });
    if (!published || !captured) {
      return {};
    }
    result.status = ReplaySourceBoundaryStatus::Published;
    result.controlIndex = controlIndex;
    return result;
  } catch (...) {
    return {};
  }
}

void CommandQueue::submitFlush() {
  if (executionLane_ == direct_wire::ExecutionLane::DirectWireEncode) {
    drainDirectEncodeQueue();
    return;
  }
  perf::countSubmitFlush();
  if (deferActiveArenaFlush() != ActiveArenaAppendResult::Inactive) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold: `lock` is handed to queueLifecycle_.flushAndWait() below, which
  // may unlock/relock it (and cv-wait) via QueueLifecycleController (a
  // different file).
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "submit_flush", /*skipHold=*/true);
  queueLifecycle_.flushAndWait(
      lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
        prepareSlotForPublish(*this, pool_, slot,
                              perf::ChunkPublishReason::Flush);
      });
}

wsi::QuiescenceDisposition CommandQueue::beginWsiQuiescence() noexcept {
  bool gateArmed = false;
  try {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    QueueMutexProbeScope qmxScope(
        qmxBegin, &mutex_, "begin_wsi_quiescence", /*skipHold=*/true);
    // beginCpuReadyArenaSource(s) publishes both flags while holding mutex_.
    // Checking them under that same lock pins the drained cold-entry
    // precondition: no deferred arena flush can masquerade as quiescence.
    if (arenaAdmissionActive_.load(std::memory_order_relaxed) ||
        activeArenaBuild_.load(std::memory_order_relaxed) ||
        arenaBuildContext_.has_value()) {
      return wsi::QuiescenceDisposition::ActiveArena;
    }
    if (stop_) {
      return wsi::QuiescenceDisposition::QueueStopped;
    }
    {
      // Lock order is queue mutex -> WSI mutex. Present admission releases
      // the WSI mutex before it can acquire the queue mutex.
      std::lock_guard wsiLock(wsiQuiescenceMutex_);
      if (wsiQuiescenceActive_.load(std::memory_order_relaxed)) {
        return wsi::QuiescenceDisposition::AlreadyActive;
      }
      wsiQuiescenceActive_.store(true, std::memory_order_release);
      gateArmed = true;
    }

    // A Present that entered before the gate may still be acquiring a drawable
    // or publishing its command. Let it retire its producer-side use before the
    // queue fence fixes the last sequence that can reference the old layer.
    lock.unlock();
    {
      std::unique_lock wsiLock(wsiQuiescenceMutex_);
      wsiQuiescenceCv_.wait(wsiLock, [this] {
        return wsiPresentUsers_.load(std::memory_order_acquire) == 0u;
      });
    }
    lock.lock();
    if (stop_) {
      endWsiQuiescence();
      return wsi::QuiescenceDisposition::QueueStopped;
    }
    queueLifecycle_.flushAndWait(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::Flush);
        });
    if (stop_) {
      endWsiQuiescence();
      return wsi::QuiescenceDisposition::QueueStopped;
    }
    return wsi::QuiescenceDisposition::Complete;
  } catch (...) {
    if (gateArmed) {
      endWsiQuiescence();
    }
    return wsi::QuiescenceDisposition::QueueStopped;
  }
}

wsi::QuiescenceDisposition CommandQueue::beginFinalWsiQuiescence() noexcept {
  bool gateArmed = false;
  try {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    QueueMutexProbeScope qmxScope(
        qmxBegin, &mutex_, "begin_final_wsi_quiescence", /*skipHold=*/true);

    for (;;) {
      {
        std::unique_lock wsiLock(wsiQuiescenceMutex_);
        if (wsiQuiescenceActive_.load(std::memory_order_relaxed)) {
          lock.unlock();
          wsiQuiescenceCv_.wait(wsiLock, [this] {
            return !wsiQuiescenceActive_.load(std::memory_order_acquire);
          });
          wsiLock.unlock();
          lock.lock();
          continue;
        }
        wsiQuiescenceActive_.store(true, std::memory_order_release);
        gateArmed = true;
      }

      if (arenaBuildContext_ &&
          arenaBuildContext_->ownerThread == std::this_thread::get_id()) {
        const bool batch = arenaBuildContext_->batchMode;
        const auto ticket = arenaBuildContext_->reservation.ticket;
        const auto controlIndex = arenaBuildContext_->controlIndex;
        lock.unlock();
        if (batch) {
          (void)abortCpuReadyArenaBatch(ticket, false);
        } else {
          // A single-source arena has no recoverable rollback operation. Its
          // terminal owner fail-stops and settles the reservation before the
          // stopped-worker join below; it never waits on itself.
          abortCpuReadyArenaSource(ticket, controlIndex);
        }
        lock.lock();
      }

      // Terminal release owns the obligation until transient arena ownership
      // is gone. The armed gate prevents a successor arena while writeCv_
      // releases the queue mutex.
      writeCv_.wait(lock, [this] {
        return stop_ ||
            (!arenaAdmissionActive_.load(std::memory_order_relaxed) &&
             !activeArenaBuild_.load(std::memory_order_relaxed) &&
             !arenaBuildContext_.has_value());
      });
      break;
    }

    lock.unlock();
    {
      std::unique_lock wsiLock(wsiQuiescenceMutex_);
      wsiQuiescenceCv_.wait(wsiLock, [this] {
        return wsiPresentUsers_.load(std::memory_order_acquire) == 0u;
      });
    }
    lock.lock();
    if (!stop_ && cpuReadySessionCoordinatorSelected()) {
      // Fix the final producer fence before posting the terminal release.
      // flushAndWait() alone cannot drain an already-published Ready suffix or
      // a parked EncodeSession: neither is represented by writingSlot_.  The
      // terminal event wakes the session coordinator, makes it consume every
      // source through this fixed sequence, and requires the carried session
      // to be submitted before acknowledgement.
      (void)queueLifecycle_.commitCurrentChunk(
          lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
            prepareSlotForPublish(*this, pool_, slot,
                                  perf::ChunkPublishReason::Flush);
          });
      const std::uint64_t terminalSeqId = lastCommittedSeqId_;
      closedPrefixCoordinator_.stop();
      const auto terminal = sessionReleaseState_.requestTerminal(
          core::metalqueue::SessionReleaseReason::Shutdown,
          /*fenceRawOrdinal=*/0u, terminalSeqId);
      if (!terminal.accepted()) {
        lock.unlock();
        endWsiQuiescence();
        return wsi::QuiescenceDisposition::QueueStopped;
      }
      encodeCv_.notify_all();
      sessionReleaseCv_.notify_all();
      sessionReleaseCv_.wait(lock, [this] {
        return stop_ || !sessionReleaseState_.terminalPending();
      });
      if (!stop_ && terminalSeqId != 0u) {
        queueLifecycle_.waitForSequence(lock, terminalSeqId);
      }
      if (!stop_) {
        // Sequence completion precedes finish-side Tape destruction.  WSI
        // teardown may release Presenter-owned resources only after both
        // timelines have retired the terminal prefix.
        writeCv_.wait(lock, [this] {
          return stop_ ||
              (cpuReadyTape_.readyEmpty() &&
               cpuReadyTape_.residentCount() == 0u);
        });
      }
    } else if (!stop_) {
      // Compatibility/identity delivery has no parked session owner.  Preserve
      // its historical writer-publish and sequence-wait contract exactly.
      queueLifecycle_.flushAndWait(
          lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
            prepareSlotForPublish(*this, pool_, slot,
                                  perf::ChunkPublishReason::Flush);
          });
    }
    const bool stopped = stop_;
    lock.unlock();
    if (stopped && threadsStarted_) {
      // A stopped queue cannot prove callback retirement with flushAndWait.
      // Joining all workers is the terminal equivalent before registry and
      // Presenter destruction.
      stopThreads();
    }
    return wsi::QuiescenceDisposition::Complete;
  } catch (...) {
    if (gateArmed) {
      endWsiQuiescence();
    }
    return wsi::QuiescenceDisposition::QueueStopped;
  }
}

void CommandQueue::endWsiQuiescence() noexcept {
  try {
    std::lock_guard wsiLock(wsiQuiescenceMutex_);
    wsiQuiescenceActive_.store(false, std::memory_order_release);
  } catch (...) {
    wsiQuiescenceActive_.store(false, std::memory_order_release);
  }
  wsiQuiescenceCv_.notify_all();
  writeCv_.notify_all();
}

bool CommandQueue::waitEnterWsiPresentUse() noexcept {
  try {
    std::unique_lock wsiLock(wsiQuiescenceMutex_);
    wsiQuiescenceCv_.wait(wsiLock, [this] {
      return !wsiQuiescenceActive_.load(std::memory_order_acquire) ||
             wsiAdmissionStopped_.load(std::memory_order_acquire);
    });
    if (wsiAdmissionStopped_.load(std::memory_order_acquire)) {
      return false;
    }
    wsiPresentUsers_.fetch_add(1u, std::memory_order_acq_rel);
    return true;
  } catch (...) {
    try {
      std::lock_guard lock(mutex_);
      presentOrdinalGate_.aborted = true;
      requestSchedulingStopLocked();
      presentCompletedCv_.notify_all();
    } catch (...) {
      wsiAdmissionStopped_.store(true, std::memory_order_release);
      wsiQuiescenceCv_.notify_all();
    }
    return false;
  }
}

void CommandQueue::leaveWsiPresentUse() noexcept {
  const auto previous =
      wsiPresentUsers_.fetch_sub(1u, std::memory_order_acq_rel);
  DXMT_ASSERT(previous != 0u);
  if (previous == 1u) {
    wsiQuiescenceCv_.notify_all();
  }
}

bool CommandQueue::releaseCpuReadySessionBeforeOrderedControl(
    core::metalqueue::SessionReleaseReason reason,
    core::metalqueue::SessionReleaseAction action,
    std::uint64_t fenceRawOrdinal,
    core::metalqueue::SessionReleaseWriter writer) {
  if (!cpuReadySessionLaneEnabled_) {
    return true;
  }

  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  // skipHold ("-cv"): `lock` is handed to queueLifecycle_.commitCurrentChunk()
  // and to two sessionReleaseCv_.wait(lock, ...) calls below, plus
  // queueLifecycle_.waitForSequence(); all may unlock/relock the mutex an
  // unbounded number of times.
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "release_cpu_ready_session-cv", /*skipHold=*/true);
  if (stop_) {
    return false;
  }
  if (!core::metalqueue::retainWriterForSessionRelease(
          writer, query::scopeRangesEnabled(), reason, action)) {
    (void)queueLifecycle_.commitCurrentChunk(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::SemanticBoundary);
        });
  }
  // Retained membership is a future range-consumer pass boundary, not a
  // published source. Release only the immutable already-published prefix;
  // keep the ordinary FIFO event. A qualified clean closed-prefix receipt may
  // acknowledge locally; all other requests wake the coordinator.
  const std::uint64_t fenceSeqId = lastCommittedSeqId_;

  core::metalqueue::SessionReleasePostResult posted{};
  while (!stop_) {
    posted = sessionReleaseState_.tryPostOrdered(
        reason, action, fenceRawOrdinal, fenceSeqId);
    if (posted.accepted()) {
      break;
    }
    if (posted.status !=
        core::metalqueue::SessionReleasePostStatus::Full) {
      return false;
    }
    sessionReleaseCv_.wait(lock, [this] {
      return stop_ || !sessionReleaseState_.orderedFull();
    });
  }
  if (stop_ || !posted.accepted()) {
    return false;
  }

  const std::uint64_t eventOrdinal = posted.snapshot.event.ordinal;
  if (supply::enabled()) {
    supply::record(supply::Event::SessionReleasePost, &sessionReleaseState_,
                   eventOrdinal, fenceSeqId);
    supply::record(supply::Event::SessionReleaseRaw, &sessionReleaseState_,
                   eventOrdinal, fenceRawOrdinal);
    supply::record(supply::Event::SessionReleasePolicy, &sessionReleaseState_,
                   eventOrdinal, std::uint64_t(reason) |
                       (std::uint64_t(action) << 8) |
                       (std::uint64_t(writer) << 16));
    supply::record(supply::Event::SessionReleaseQueue, &sessionReleaseState_,
                   eventOrdinal, queryQueueIdentity_);
  }
  bool reusedClose = false;
  if (core::metalqueue::retainWriterForSessionRelease(
          writer, query::scopeRangesEnabled(), reason, action) &&
      closedPrefixCoordinator_.hasReceiptFor(lastCommittedSeqId_)) {
    // Lock order is queue -> dirty. Dirty setters/consumePendingDirty never
    // acquire the queue lock while holding dirtyMutex_. Keep the clean check
    // and acknowledgement atomic with respect to dirty producers.
    std::lock_guard dirtyLock(dirtyMutex_);
    const auto& dirty = pendingDirty_;
    const bool contextClean = dirty.mask == 0 && dirty.maxChangedVsF == 0 &&
        dirty.maxChangedVsI == 0 && dirty.maxChangedVsB == 0 &&
        dirty.maxChangedPsF == 0 && dirty.maxChangedPsI == 0 && dirty.maxChangedPsB == 0;
    reusedClose = closedPrefixCoordinator_.tryAcknowledgeReuse(
        sessionReleaseState_, posted.snapshot, writer, true,
        lastCommittedSeqId_, sessionReleaseCoveredSeqId_, contextClean,
        sessionReleaseCoveredRawOrdinal_);
  }
  if (reusedClose) {
    if (supply::enabled())
      supply::record(supply::Event::SessionReleaseReuse, &sessionReleaseState_,
                     eventOrdinal, 0);
    sessionReleaseCv_.notify_all();
  } else {
    encodeCv_.notify_one();
    sessionReleaseCv_.wait(lock, [this, eventOrdinal] {
      return stop_ ||
             sessionReleaseState_.acknowledgedOrdinal() >= eventOrdinal;
    });
  }
  if (supply::enabled())
    supply::record(supply::Event::SessionReleaseReturn, &sessionReleaseState_,
                   eventOrdinal, stop_ ? 0 : 1);
  if (stop_) {
    return false;
  }
  if (action == core::metalqueue::SessionReleaseAction::SubmitAndWait &&
      fenceSeqId > completedSeqIdLocked()) {
    queueLifecycle_.waitForSequence(lock, fenceSeqId);
  }
  if (!stop_ && tapeRuntimeObserver_) {
    tapeRuntimeObserver_.fn(tapeRuntimeObserver_.context, {
        .edge = render::TapeRuntimeEdge::OrderedRelease,
        .release = posted.snapshot,
        .releaseWriter = writer});
  }
  return !stop_;
}

core::HResult CommandQueue::waitForVBlank() {
  submitFlush();
  return core::HResult{0};
}

void* CommandQueue::mapBuffer(core::BufferHandle handle, std::uint32_t flags) {
  // T2c — two lanes. The FAST lane (no visibility wait: NOOVERWRITE, MANAGED,
  // dynamic-rename DISCARD, or a buffer nothing has marked yet) takes no queue
  // mutex at all. The SLOW lane keeps today's locking exactly, including
  // re-reading `mapWaitSeqId` under the lock.
  const auto totalStart = std::chrono::steady_clock::now();

  // LANE SELECTOR, read with no lock. Read-set classification for
  // `Pool::mapWaitSeqId`, which is what licenses this (spec §2 / pool header
  // exception (3)):
  //   * `flags` — the caller's own argument.
  //   * `record.isManagedVersioned`, `record.isDynamicRename` —
  //     arena-protected flavor flags, initialized at create.
  //   * `record.lastUsedSeqId` — `arena-protected`, NOT `queue-shared`. It is
  //     read inside `bufferArena_.inspect`, i.e. under HandleArena's shared
  //     lock, and `CommandQueue::mutex_` has not protected it since T2a' put
  //     BOTH mark paths on the arena-stamp exception. Moving this read out of
  //     the queue mutex therefore does not change its race profile at all —
  //     it was already racing a concurrent worker stamp while the mutex was
  //     held, with the arena lock as the real serialization.
  //   * `dynamicBufferRenameEnabled()` — process-static env read.
  // Nothing in that set is `queue-shared`, so there is no state the queue
  // mutex was ordering here.
  std::uint64_t waitSeq = pool_.mapWaitSeqId(handle, flags);

  if (waitSeq == 0) {
    // FAST LANE. With `waitSeq == 0` both slow-lane branches are
    // unconditionally dead — `0 > lastCommittedSeqId_` is false for every
    // unsigned value, and `committedSequenceWaitTarget(0, _)` is 0, so
    // `0 > completedSeqId` is false too. Neither branch's `queue-shared`
    // operand can change that, which is why this lane can skip reading them
    // rather than having to prove a value.
    //
    // What remains is `finalizeBufferMap` (one `arena.update()` over
    // arena-protected ring state) and
    // the GPU watermark it needs, taken as an `owner-published` acquire load.
    // A stale-low watermark is the safe direction: it can only make the ring
    // fresh-allocate a backing it could have reused. TLA+:
    // ProducerMarkReclaim!MapFastRead / `MapReadSound`.
    const auto fastEnd = std::chrono::steady_clock::now();
    const auto elapsedNs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            fastEnd - totalStart).count());
    // Same counter call as the slow lane so `map_buffer_calls` and the
    // discard/nooverwrite/readonly/plain buckets stay conserving. Two terms
    // are 0 by construction, not by omission: there is no acquire, so
    // `map_buffer_mutex_wait_ms` contributes nothing — that drop IS the T2c
    // win, and reading it as missing data would be the wrong conclusion — and
    // this lane never waits on a sequence. The total is measured to the same
    // point as the slow lane's (entry → just before `finalizeBufferMap`).
    perf::countMapBufferWait(elapsedNs, 0, 0, flags, /*hasWaitSeq=*/false);
    return pool_.finalizeBufferMap(device_, handle, flags,
                                   completedSeqIdAcquire());
  }

  // SLOW LANE — Pool storage + queue's wait-for-sequence rule under one mutex,
  // unchanged from before T2c.
  const auto qmxBegin = queueMutexProbeBegin();
  std::unique_lock lock(mutex_);
  const auto lockAcquired = std::chrono::steady_clock::now();
  // skipHold: `lock` is handed to queueLifecycle_.commitCurrentChunk() and
  // queueLifecycle_.waitForSequence() below, both of which may unlock/relock
  // it via QueueLifecycleController (a different file).
  QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "map_buffer", /*skipHold=*/true);
  {
    // SEGMENT-HOLD: pool_.mapWaitSeqId() never touches `lock` -- this is
    // real, previously-invisible hold time between the outer skipHold=true
    // acquire probe and the first potential unlock/relock helper call below.
    QueueMutexSegmentScope qmxPreCommitSegment("map_buffer/pre_commit", &mutex_);
    // Re-read under the lock. The unlocked read above only SELECTED the lane;
    // the value the wait is computed from is taken at exactly the point it was
    // taken before T2c, so the slow lane's behaviour is byte-for-byte today's.
    // The re-read cannot send us back to the fast lane: `mapWaitSeqId` is
    // monotone in the monotone-max `lastUsedSeqId`, and the two flavor flags
    // are immutable after create.
    waitSeq = pool_.mapWaitSeqId(handle, flags);
  }
  const bool hasWaitSeq = waitSeq != 0;
  const auto waitStart = std::chrono::steady_clock::now();
  // Wine writeonly_vertex_buffer_readback_policy (#66): a Draw followed
  // by a Lock without an intervening Present must still observe the
  // draw on read. The drawn slot's seqId is set as soon as the draw is
  // appended to the current chunk, but the chunk hasn't been committed
  // to Metal yet — without committing, completedSeqId_ can never reach
  // waitSeq and the wait below would block forever. Drive the pending
  // chunk into the submit pipeline first.
  //
  // SEGMENT-HOLD: commitCurrentChunk() and waitForSequence() each own their
  // own interior segment-hold instrumentation (see dxmt9_queue.cpp) around
  // their respective cv waits, so no additional bracketing is added here --
  // wrapping this whole if/if pair would double-count hold time already
  // attributed to "commit_current_chunk/*" below.
  if (waitSeq > lastCommittedSeqId_) {
    queueLifecycle_.commitCurrentChunk(
        lock, kMaxQueuedChunks, [this](core::ChunkSlot& slot) {
          prepareSlotForPublish(*this, pool_, slot,
                                perf::ChunkPublishReason::MapWait);
        });
  }
  // Resource pre-marking may stamp the queue's next sequence even when the
  // replayed chunk emits no backend commands. An empty commit cannot publish
  // that sequence, so waiting for it would have no producer and never finish.
  const std::uint64_t waitTarget =
      core::metalqueue::committedSequenceWaitTarget(waitSeq,
                                                     lastCommittedSeqId_);
  if (waitTarget > completedSeqIdLocked()) {
    queueLifecycle_.waitForSequence(lock, waitTarget);
  }
  const auto waitEnd = std::chrono::steady_clock::now();
  void* result = nullptr;
  {
    // SEGMENT-HOLD: from here to return, `lock` is held continuously (no
    // further unlock/relock helper calls below) through the accounting call
    // and pool_.finalizeBufferMap() itself -- this closes out map_buffer's
    // previously entirely-invisible hold time.
    QueueMutexSegmentScope qmxFinalizeSegment("map_buffer/finalize", &mutex_);
    perf::countMapBufferWait(
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            waitEnd - totalStart).count()),
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            lockAcquired - totalStart).count()),
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            waitEnd - waitStart).count()),
        flags,
        hasWaitSeq);
    // R-BACK-5.8 — pass the GPU completion watermark and the device
    // reference so the rename ring can rotate / fresh-allocate on
    // DISCARD without blocking on prior completion. Non-DYNAMIC paths
    // ignore both arguments.
    result = pool_.finalizeBufferMap(device_, handle, flags,
                                     completedSeqIdLocked());
  }
  return result;
}

bool CommandQueue::readbackSurface(const core::ReadbackDesc& desc, core::ReadbackPixels& pixels) {
  return encoders::readbackSurface(*this, pool_, device_, limits_, desc, pixels);
}

bool CommandQueue::cpuReadySessionCoordinatorSelected() const noexcept {
  // Direct/Arena sources require the session coordinator's release protocol.
  // DCE lookahead is a compatibility-source worker and has no terminal-latch
  // consumer, so a Tape request takes priority over DCE until those protocols
  // are explicitly composed.
  return cpuReadySessionLaneEnabled_ && backend_;
}

bool CommandQueue::drainDirectEncodeQueue() {
  const bool encoded = directEncodeQueue_.waitDrained();
  auto fence = newCommandBuffer();
  if (!fence) return false;
  fence.commit();
  fence.waitUntilCompleted();
  std::unique_lock lock(mutex_);
  const auto target = directEncodeQueue_.progress().lastAdmittedSeqId;
  presentCompletedCv_.wait(lock, [&] {
    return completedSeqIdAcquire() >= target || queryPendingTerminal_.load();
  });
  return encoded && !directEncodeQueue_.progress().failStop &&
      fence.status() == WMTCommandBufferStatusCompleted;
}

void CommandQueue::completeDirectWireChunk(std::uint64_t seq, bool present,
    std::uint64_t ordinal, bool succeeded) {
  std::lock_guard lock(mutex_);
  if (!succeeded) {
    directEncodeQueue_.enterFailStop();
    queryPendingTerminal_.store(true, std::memory_order_release);
    presentOrdinalGate_.aborted = true;
  } else {
    const auto progress = directEncodeQueue_.progress();
    if (!directEncodeQueue_.advanceWaterlineAndRetire(seq,
        present ? seq : progress.presentCompletedSeqId)) return;
    completedSeqId_.store(seq, std::memory_order_release);
    if (present) {
      presentCompletedSeqId_ = seq;
      presentOrdinalGate_.completedOrdinal = ordinal;
    }
    pool_.reclaimCompleted(seq);
    transientArena_.reclaim(seq);
  }
  writeCv_.notify_all();
  finishCv_.notify_all();
  presentCompletedCv_.notify_all();
}

void CommandQueue::resetDirectEncodeState() {
  if (executionLane_ != direct_wire::ExecutionLane::DirectWireEncode) return;
  if (!drainDirectEncodeQueue()) return;
  direct_wire::clearDirectWireActiveOcclusionScope(*this);
  directEncodeResetPending_.store(true, std::memory_order_release);
}

void CommandQueue::runDirectWireEncodeLoop() {
  direct_wire::DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  direct_wire::MetalDirectBackendOps ops(*this);
  direct_wire::DirectQueueItem item;
  while (directEncodeQueue_.dequeueNext(item, true)) {
    if (directEncodeResetPending_.exchange(false, std::memory_order_acq_rel))
      encoder.resetState();
    bool succeeded = false;
    if (auto* mutation = std::get_if<direct_wire::DirectManagedMutationTask>(&item.payload)) {
      succeeded = mutation->applyFn && mutation->applyFn(mutation->applyCtx, *mutation);
    } else {
      auto& chunk = std::get<direct_wire::ValidatedWireChunk>(item.payload);
      direct_wire::DirectEncodeChunkOptions options;
      options.countersEnabled = perf::enabled();
      ops.beginChunk(chunk.chunkSeqId, options.countersEnabled, options.signpostsEnabled);
      const auto result = encoder.encodeWireChunk(chunk, ops, options);
      const auto seq = chunk.chunkSeqId;
      direct_wire::DirectWireCompletionRecord completion;
      succeeded = result.succeeded;
      const bool drained = succeeded || result.prefixDrained || ops.drainCommittedPrefixFence();
      if (!chunk.splitForCompletion(completion)) std::terminate();
      if (!succeeded) {
        completion.terminalFailure = true;
        completion.prefixDrained = drained;
      }
      if (!directEncodeQueue_.recordPendingCompletion(std::move(completion))) std::terminate();
      if (!succeeded && drained) {
        directEncodeQueue_.markFailedPrefixDrained(seq);
        directEncodeQueue_.advanceWaterlineAndRetire(
            directEncodeQueue_.progress().completedSeqId,
            directEncodeQueue_.progress().presentCompletedSeqId);
      }
    }
    if (!succeeded || !directEncodeQueue_.markItemEncoded(item.fifoOrdinal)) {
      completeDirectWireChunk(0, false, 0, false);
      return;
    }
  }
}

void CommandQueue::installDirectEncodeDispatch(DirectEncodeDispatch dispatch) {
  std::lock_guard lock(mutex_);
  directEncodeDispatch_ = std::move(dispatch);
}

void CommandQueue::runEncodeLoop(EncodeChunkFn encodeChunk, OnSubmittedFn onSubmitted) {
  if (executionLane_ == direct_wire::ExecutionLane::DirectWireEncode) {
    DirectEncodeDispatch dispatch;
    {
      std::lock_guard lock(mutex_);
      dispatch = directEncodeDispatch_;
    }
    if (!dispatch) {
      directEncodeQueue_.enterFailStop();
      return;
    }
    direct_wire::DirectQueueItem item;
    while (directEncodeQueue_.dequeueNext(item, true)) {
      bool encoded = false;
      try {
        encoded = dispatch(item);
      } catch (...) {
        // Dispatch owns post-effect prefix drain/completion transfer even on
        // failure; this queue must never retry effects or claim completion.
      }
      if (!encoded || !directEncodeQueue_.markItemEncoded(item.fifoOrdinal)) {
        directEncodeQueue_.enterFailStop();
        return;
      }
    }
    return;
  }
  while (true) {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    // skipHold: `lock` is handed to queueLifecycle_.runEncodeIteration()
    // below, which may unlock/relock it (and cv-wait) via
    // QueueLifecycleController (a different file). One acquire-wait sample
    // is recorded per loop iteration.
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "run_encode_loop", /*skipHold=*/true);
    if (!queueLifecycle_.runEncodeIteration(lock, encodeChunk, onSubmitted)) {
      return;
    }
  }
}

void CommandQueue::runDceChunkLookaheadEncodeLoop(
    OnSubmittedFn onSubmitted) {
  // TLA+: DceChunkLookahead. One held Encoding source plus the FIFO ready
  // queue refines HeldIsNext / ReadyIsFollowingPrefix; submitting current
  // before carrying next refines SubmittedPrefix. A prior validated proof may
  // place the ready-FIFO sample after a prefix of the optimized replay
  // permutation: that prefix is encoded into an unsubmitted EncodeSession,
  // while only the freshly selected successor can authorize omissions in the
  // appended suffix.
  using core::metalqueue::QueueSubmissionRecord;
  using core::metalqueue::ReadySlotSnapshot;
  using core::metalqueue::ResolvedPublishedSource;

  std::optional<ReadySlotSnapshot> held;
  while (true) {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    // skipHold: this loop body manually unlock()s/lock()s `lock` many times
    // (queueLifecycle_ calls, backend_->onSourceReady/onChunkReady, and the
    // post-commit callback drain), so only the acquire-wait for the lock
    // taken at the top of each loop iteration is recorded.
    QueueMutexProbeScope qmxScope(
        qmxBegin, &mutex_, "run_dce_chunk_lookahead_encode_loop", /*skipHold=*/true);
    if (!held.has_value()) {
      ReadySlotSnapshot source{};
      if (!queueLifecycle_.dequeueReadySlot(lock, source)) {
        return;
      }
      held = source;
    }

    ReadySlotSnapshot current = *held;
    held.reset();
    std::optional<encoders::EncodeContext> ctx;
    std::vector<std::uint32_t> predictedPrefix;
    bool encodedPrefix = false;
    std::optional<QueueSubmissionRecord> prefixSubmission;
    encoders::EncodeChunkSession prefixSession;
    {
      const ResolvedPublishedSource resolved =
          queueLifecycle_.resolveRepresentedSource(current);
      if (!resolved.valid()) {
        queueLifecycle_.poisonTapeFailureLocked();
        return;
      }
      if (!resolved.slot) {
        auto arenaCtx = makeEncodeContext();
        encoders::EncodeChunkOptions arenaOptions{};
        arenaOptions.partitionExecutionMode =
            renderPartitionConfig_.resolved;
        arenaOptions.partitionSource = resolved.source;
        lock.unlock();
        auto arenaSubmission = tapeRuntimeObserverEndpoint_.enabled()
            ? render::withTapeTopologyInvocation(acquireTapeRuntimeCapture(),
                {resolved.source, current.seqId, 0u,
                 static_cast<std::uint32_t>(resolved.payload.commandCount())}, [&] {
                  return backend_->onSourceReady(arenaCtx, current.slotIndex, resolved.payload,
                      current.seqId, std::move(arenaOptions));
                })
            : backend_->onSourceReady(arenaCtx, current.slotIndex, resolved.payload,
                current.seqId, std::move(arenaOptions));
        if (arenaSubmission.has_value() &&
            !arenaSubmission->commandBuffer) {
          arenaSubmission.reset();
        }
        lock.lock();
        if (arenaSubmission.has_value()) {
          if (!core::metalqueue::assignOrValidateSingleCompletionSource(
                  *arenaSubmission, current)) {
            abortDceLookaheadPendingFailOpen(
                "arena completion source retention failed");
          }
          if (tapeRuntimeObserverEndpoint_.enabled()) {
            const auto registered = core::metalqueue::completionSourceForReadySlot(current);
            render::registerTapeTopologyCompletionSources(acquireTapeRuntimeCapture(), std::span(&registered, 1u));
          }
          if (!queueLifecycle_.submitEncodedSubmission(lock,
                                                       *arenaSubmission)) {
            abortDceLookaheadPendingFailOpen(
                "arena submission preflight failed");
          }
          auto callbacks = std::move(arenaSubmission->postCommitCallbacks);
          lock.unlock();
          for (auto& callback : callbacks) {
            if (callback) {
              callback();
            }
          }
          lock.lock();
        } else {
          if (!queueLifecycle_.completeInlineChunk(
                  lock, current.slotIndex, current.seqId)) {
            return;
          }
          if (onSubmitted) {
            onSubmitted(current.seqId);
          }
        }
        continue;
      }
      auto& slot = *resolved.slot;
      lock.unlock();

      traceEncodeFnStage("entry", current.slotIndex, slot);
      traceEncodeFnStage("before-make-context", current.slotIndex, slot);
      ctx.emplace(makeEncodeContext());
      traceEncodeFnStage("after-make-context", current.slotIndex, slot);

      predictedPrefix =
          backend_->dceLookaheadReplayPrefix(*ctx, current.slotIndex, slot);
      if (encodeSlotPsoPrefetchEnabled() &&
          !slot.prefetchedPipelinesSealed()) {
        traceEncodeFnStage("before-pso-prefetch", current.slotIndex, slot);
        PerfScope scope(perf::countEncodeSlotPsoPrefetchCpuTime);
        prefetchSlotPipelines(const_cast<core::ChunkSlot&>(slot));
        traceEncodeFnStage("after-pso-prefetch", current.slotIndex, slot);
      }

      bool predictedPrefixValid =
          !predictedPrefix.empty() &&
          predictedPrefix.size() < slot.commandCount();
      std::vector<bool> predictedCommands(slot.commandCount(), false);
      for (const std::uint32_t commandIndex : predictedPrefix) {
        if (commandIndex >= slot.commandCount() ||
            predictedCommands[commandIndex] ||
            slot.commandHeaders[commandIndex].kind ==
                core::MetalCommandKind::Present) {
          predictedPrefixValid = false;
          break;
        }
        predictedCommands[commandIndex] = true;
      }
      if (!predictedPrefixValid) {
        predictedPrefix.clear();
      }

      if (!predictedPrefix.empty()) {
        prefixSession = encoders::makeEncodeChunkSession();
        encoders::EncodeChunkOptions prefixOptions{};
        prefixOptions.partitionExecutionMode =
            renderPartitionConfig_.resolved;
        prefixOptions.allowInjectedCommandBufferMidChunkCommits = true;
        prefixOptions.session = prefixSession.get();
        prefixOptions.deferSessionFinalization = true;
        prefixOptions.replayCommandPlanActive = true;
        prefixOptions.replayCommandOrder = predictedPrefix;
        prefixOptions.skipBackendPlanning = true;
        prefixOptions.partitionSource = resolved.source;
        traceEncodeFnStage("before-dce-lookahead-prefix",
                           current.slotIndex, slot);
        prefixSubmission = tapeRuntimeObserverEndpoint_.enabled()
            ? render::withTapeTopologyInvocation(acquireTapeRuntimeCapture(),
                {resolved.source, current.seqId, 0u, static_cast<std::uint32_t>(slot.commandCount())}, [&] {
                  return backend_->onChunkReady(*ctx, current.slotIndex, slot, std::move(prefixOptions));
                })
            : backend_->onChunkReady(*ctx, current.slotIndex, slot, std::move(prefixOptions));
        traceEncodeFnStage(prefixSubmission.has_value()
                               ? "after-dce-lookahead-prefix"
                               : "after-dce-lookahead-prefix-null",
                           current.slotIndex, slot);
        if (prefixSubmission.has_value() &&
            prefixSubmission->commandBuffer) {
          encodedPrefix = true;
          perf::countFramegraphDceLookaheadPrefix(predictedPrefix.size());
        } else {
          prefixSubmission.reset();
          prefixSession.reset();
          predictedPrefix.clear();
        }
      }
    }

    lock.lock();
    ReadySlotSnapshot next{};
    bool hasNext = false;
    const DceChunkLookaheadAction action =
        resolveDceChunkLookaheadAction(!cpuReadyTape_.readyEmpty());
    if (action == DceChunkLookaheadAction::UseReady) {
      hasNext = queueLifecycle_.dequeueReadySlot(lock, next);
      DXMT_ASSERT(hasNext);
      // TLA+: DceChunkLookahead / HeldIsNext.
      DXMT_ASSERT(!hasNext || next.seqId == current.seqId + 1u);
      perf::countFramegraphDceLookaheadSelected();
    } else {
      perf::countFramegraphDceLookaheadFailOpen();
    }

    std::array<ResolvedPublishedSource, 2> selected{};
    selected[0] = queueLifecycle_.resolveRepresentedSource(current);
    if (hasNext) {
      selected[1] = queueLifecycle_.resolveRepresentedSource(next);
    }
    const DceChunkLookaheadSourceAction sourceAction =
        resolveDceChunkLookaheadSourceAction(
            selected[0].valid(), selected[0].slot != nullptr, hasNext,
            selected[1].valid(), selected[1].slot != nullptr);
    if (sourceAction == DceChunkLookaheadSourceAction::Poison) {
      queueLifecycle_.poisonTapeFailureLocked();
      return;
    }
    encoders::EncodeChunkOptions options{};
    options.partitionExecutionMode = renderPartitionConfig_.resolved;
    options.partitionSource = selected[0].source;
    if (sourceAction ==
        DceChunkLookaheadSourceAction::EncodeCurrentExposeLegacyLookahead) {
      options.sessionLookaheadBorrows = nullptr;
    }
    if (encodedPrefix) {
      options.allowInjectedCommandBufferMidChunkCommits = true;
      options.commandBuffer = std::move(prefixSubmission->commandBuffer);
      options.session = prefixSession.get();
      options.sessionSource =
          core::metalqueue::completionSourceForReadySlot(current);
      options.replayCommandsAlreadyEncoded = predictedPrefix;
    }

    std::optional<QueueSubmissionRecord> submission;
    {
      const auto& slot = *selected[0].slot;
      if (sourceAction ==
          DceChunkLookaheadSourceAction::EncodeCurrentExposeLegacyLookahead) {
        const bool visited = queueLifecycle_.visitRepresentedSourceBorrows(
            lock,
            std::span<const ResolvedPublishedSource>(selected.data(),
                                                     hasNext ? 2u : 1u),
            [&](const core::metalqueue::SynchronousSourceBorrowBatch& sourceBorrows) noexcept {
              options.sessionLookaheadBorrows = &sourceBorrows;
              lock.unlock();
              try {
                traceEncodeFnStage("before-backend-onChunkReady",
                                   current.slotIndex, slot);
                submission = tapeRuntimeObserverEndpoint_.enabled()
                    ? render::withTapeTopologyInvocation(acquireTapeRuntimeCapture(),
                        {selected[0].source, current.seqId, 0u,
                         static_cast<std::uint32_t>(slot.commandCount())}, [&] {
                          return backend_->onChunkReady(*ctx, current.slotIndex, slot, std::move(options));
                        })
                    : backend_->onChunkReady(*ctx, current.slotIndex, slot, std::move(options));
                lock.lock();
                return true;
              } catch (...) {
                if (!lock.owns_lock()) {
                  lock.lock();
                }
                return false;
              }
            });
        if (!visited) {
          queueLifecycle_.poisonTapeFailureLocked();
          return;
        }
      } else {
        lock.unlock();
        traceEncodeFnStage("before-backend-onChunkReady",
                           current.slotIndex, slot);
        submission = tapeRuntimeObserverEndpoint_.enabled()
            ? render::withTapeTopologyInvocation(acquireTapeRuntimeCapture(),
                {selected[0].source, current.seqId, 0u,
                 static_cast<std::uint32_t>(slot.commandCount())}, [&] {
                  return backend_->onChunkReady(*ctx, current.slotIndex, slot, std::move(options));
                })
            : backend_->onChunkReady(*ctx, current.slotIndex, slot, std::move(options));
        lock.lock();
      }
      if (submission.has_value() && !submission->commandBuffer) {
        submission.reset();
      }
      if (encodedPrefix) {
        if (!submission.has_value()) {
          abortDceLookaheadPendingFailOpen(
              "suffix encode returned no command buffer");
        }
        const std::uint64_t prefixChainLength =
            std::max<std::uint64_t>(
                1u, prefixSubmission->commandBufferChainLength);
        const std::uint64_t suffixChainLength =
            std::max<std::uint64_t>(
                1u, submission->commandBufferChainLength);
        submission->commandBufferChainLength =
            prefixChainLength + suffixChainLength - 1u;
        if (!encoders::retainEncodeChunkSessionUntilSubmissionComplete(
                std::move(prefixSession), *submission)) {
          abortDceLookaheadPendingFailOpen("session retain failed");
        }
      }
      traceEncodeFnStage(submission.has_value()
                             ? "after-backend-onChunkReady-submission"
                             : "after-backend-onChunkReady-inline",
                         current.slotIndex, slot);
    }
    selected = {};
    lock.lock();

    if (submission.has_value()) {
      if (submission->fixedCompletionSources.empty()) {
        const std::array completionSources{
            core::metalqueue::completionSourceForReadySlot(current),
        };
        if (!submission->assignFixedCompletionSources(completionSources)) {
          abortDceLookaheadPendingFailOpen(
              "completion source retention failed");
        }
      }
      if (tapeRuntimeObserverEndpoint_.enabled()) {
        const auto registered = core::metalqueue::completionSourceForReadySlot(current);
        render::registerTapeTopologyCompletionSources(acquireTapeRuntimeCapture(), std::span(&registered, 1u));
      }
      if (!queueLifecycle_.submitEncodedSubmission(lock, *submission)) {
        abortDceLookaheadPendingFailOpen("submission preflight failed");
      }
      auto callbacks = std::move(submission->postCommitCallbacks);
      lock.unlock();
      for (auto& callback : callbacks) {
        if (callback) {
          callback();
        }
      }
      lock.lock();
    } else {
      if (!queueLifecycle_.completeInlineChunk(
              lock, current.slotIndex, current.seqId)) {
        return;
      }
      if (onSubmitted) {
        onSubmitted(current.seqId);
      }
    }

    if (hasNext) {
      held = next;
      // TLA+: DceChunkLookahead / BoundedHold.
      DXMT_ASSERT(held->sourceId.valid());
    }
  }
}

std::optional<core::metalqueue::QueueSubmissionRecord>
CommandQueue::encodeCpuReadySessionSource(
    const core::metalqueue::ResolvedPublishedSource& source,
    encoders::EncodeChunkOptions options) {
  if (tapeRuntimeObserverEndpoint_.enabled() && !render::activeTapeTopologyInvocation) {
    const auto lease = acquireTapeRuntimeCapture();
    if (source.payload.commandCount() > UINT32_MAX) {
      lease.visit([](render::TapeRuntimeCaptureAttachment& root) noexcept { root.topology().fail(); });
    } else {
      const render::TapeTopologySourceRange range{source.source, source.seqId, 0u,
          static_cast<std::uint32_t>(source.payload.commandCount())};
      render::ScopedTapeTopologyInvocation topology(render::retainTapeTopologyInvocation(
          lease, std::span(&range, 1u)));
      return encodeCpuReadySessionSource(source, std::move(options));
    }
  }
  options.partitionExecutionMode = renderPartitionConfig_.resolved;
  std::optional<core::metalqueue::QueueSubmissionRecord> submission;
  if (const auto* legacy = source.payload.legacyPayload()) {
    auto& slot = *legacy;
    traceEncodeFnStage("entry", source.slotIndex, slot);
    if (encodeSlotPsoPrefetchEnabled() &&
        !slot.prefetchedPipelinesSealed()) {
      PerfScope scope(perf::countEncodeSlotPsoPrefetchCpuTime);
      prefetchSlotPipelines(const_cast<core::ChunkSlot&>(slot));
    }
    auto ctx = makeEncodeContext();
    submission = backend_->onChunkReady(ctx, source.slotIndex, slot,
                                        std::move(options));
  } else {
    auto ctx = makeEncodeContext();
    submission = backend_->onSourceReady(ctx, source.slotIndex,
                                         source.payload, source.seqId,
                                         std::move(options));
  }
  if (submission.has_value() && !submission->commandBuffer &&
      !submission->testOnlyAllowNullCommandBuffer) {
    submission.reset();
  }
  return submission;
}

void CommandQueue::bindSelfLifecycle(ResolveSurfaceFlagsFn resolveSurfaceFlags) {
  pipelineLifecycleObservationEnabled_ =
      pipelineLifecycleObserver_ != nullptr ||
      schedulingProgressWatchdog_.enabled();
  pipelineLifecycleSink_ = pipelineLifecycleObserver_
      ? pipelineLifecycleObserver_->productionSink()
      : dxmt9::queue::PipelineLifecycleObserverSink{};
  directLifecycleObservationEnabled_ =
      pipelineLifecycleSink_.directFn != nullptr;
  queueLifecycle_.bindTrackedSubmissionState({
      .writingSlot = &writingSlot_,
      .writeIndex = &writeIndex_,
      .nextSeqId = &nextSeqId_,
      .completedSeqQueue = &completedSeqQueue_,
      .completedPresentSeqQueue = &completedPresentSeqQueue_,
      .completedArenaGroupSettlements =
          queueLifecycle_.completedArenaGroupSettlementLedger(),
      .inflightCount = &inflightCount_,
      .completedSeqId = &completedSeqId_,
      .presentCompletedSeqId = &presentCompletedSeqId_,
      .completedPresentOrdinal = &presentOrdinalGate_.completedOrdinal,
      .lastCommittedSeqId = &lastCommittedSeqId_,
      .queryQueueIdentity = queryQueueIdentity_,
      .slots = std::span<core::ChunkSlotControl>(slots_.data(), slots_.size()),
      .cpuReadyTape = &cpuReadyTape_,
      .directSlotCapacityLedger = &directSlotCapacityLedger_,
      .mutex = &mutex_,
      .writeCv = &writeCv_,
      .encodeCv = &encodeCv_,
      .finishCv = &finishCv_,
      .presentCompletedCv = &presentCompletedCv_,
      .presentDequeuedCv = &presentDequeuedCv_,
      .sessionReleaseCv = &sessionReleaseCv_,
      .stop = &stop_,
      .submissionDiagnostics = &submissionDiagnostics_,
      .schedulingProgressWatchdog = &schedulingProgressWatchdog_,
      .resolveSurfaceFlags = std::move(resolveSurfaceFlags),
      .pipelineLifecycleObserver = pipelineLifecycleSink_,
      .pipelineControlObserver = pipelineLifecycleObserver_
          ? pipelineLifecycleObserver_->productionControlSink()
          : dxmt9::queue::PipelineControlObserverSink{},
      .tapeRuntimeObserver = &tapeRuntimeObserverEndpoint_,
  });
}

bool CommandQueue::armCpuReadyNextSourceIntent(
    core::CpuReadyPublicationTicket predecessor,
    std::uint64_t nextRawOrdinal,
    bool predecessorHasPresent) noexcept {
  if (!cpuReadySessionLaneEnabled_ ||
      !predecessor.strictIdentityValid() ||
      predecessor.sourceOrdinal ==
          std::numeric_limits<std::uint64_t>::max() ||
      predecessor.seqId == std::numeric_limits<std::uint64_t>::max()) {
    return false;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::lock_guard lock(mutex_);
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "arm_cpu_ready_next_source_intent");
  if (stop_ || !arenaBuildContext_.has_value() ||
      arenaBuildContext_->reservation.ticket != predecessor ||
      arenaBuildContext_->batchMode || predecessorHasPresent ||
      nextRawOrdinal == 0 ||
      predecessor.seqId == 0 ||
      nextSeqId_.load(std::memory_order_relaxed) != predecessor.seqId + 1u) {
    return false;
  }
  arenaBuildContext_->nextQueuedRawOrdinalHint = nextRawOrdinal;
  return true;
}

void CommandQueue::cancelCpuReadyNextSourceIntent(
    std::uint64_t rawOrdinal) noexcept {
  if (rawOrdinal == 0) {
    return;
  }
  const auto qmxBegin = queueMutexProbeBegin();
  std::lock_guard lock(mutex_);
  QueueMutexProbeScope qmxScope(
      qmxBegin, &mutex_, "cancel_cpu_ready_next_source_intent");
  if (nextSourceIntent_.valid() &&
      nextSourceIntent_.rawOrdinal == rawOrdinal) {
    nextSourceIntent_ = {};
    perf::countCpuReadyNextSourceIntentCanceled();
    encodeCv_.notify_one();
  }
}

void CommandQueue::advanceCpuReadyNextSourceIntentLocked(
    std::uint64_t sourceOrdinal,
    std::uint64_t seqId,
    std::size_t publishedSourceCount,
    std::uint64_t nextRawOrdinal,
    bool hasPresent) noexcept {
  if (core::metalqueue::
          cpuReadyNextSourceIntentSatisfiedByPublishedSuffix(
              nextSourceIntent_, sourceOrdinal, seqId,
              publishedSourceCount)) {
    nextSourceIntent_ = {};
  }
  const auto plan = core::metalqueue::planCpuReadyNextSourceIntent(
      nextSourceIntentGeneration_, sourceOrdinal, seqId, nextRawOrdinal,
      hasPresent);
  if (!plan.armed) {
    return;
  }
  nextSourceIntent_ = plan.intent;
  nextSourceIntentGeneration_ = plan.generationHighWater;
  perf::countCpuReadyNextSourceIntentArmed();
}

void CommandQueue::noteInitializerPendingUploads() noexcept {
  encodeCv_.notify_all();
}

void CommandQueue::requestSchedulingStopLocked() noexcept {
  closedPrefixCoordinator_.stop();
  queryPendingTerminal_.store(true, std::memory_order_release);
  stop_ = true;
  wsiAdmissionStopped_.store(true, std::memory_order_release);
  wsiQuiescenceCv_.notify_all();
  cpuReadyTape_.stopAdmission();
  notifySchedulingTerminalWaiters(
      render::SchedulingTerminalDisposition::Stop);
}

void CommandQueue::observePipelineControl(
    ::dxmt9::queue::PipelineControl control,
    ::dxmt9::queue::PipelineDisposition disposition) noexcept {
  if (pipelineLifecycleObservationEnabled_) {
    queueLifecycle_.observePipelineControl(control, disposition);
  }
}

void CommandQueue::notifySchedulingTerminalWaiters(
    render::SchedulingTerminalDisposition disposition) noexcept {
  wsiAdmissionStopped_.store(true, std::memory_order_release);
  wsiQuiescenceCv_.notify_all();
  schedulingProgressWatchdog_.noteTerminal(
      disposition == render::SchedulingTerminalDisposition::DeviceLoss);
  const auto wake = render::planSchedulingTerminalWake(disposition);
  if (wake.wakes(render::SchedulingWakeWriter)) writeCv_.notify_all();
  if (wake.wakes(render::SchedulingWakeEncoder)) encodeCv_.notify_all();
  if (wake.wakes(render::SchedulingWakeFinish)) finishCv_.notify_all();
  if (wake.wakes(render::SchedulingWakePresentCompleted)) {
    presentCompletedCv_.notify_all();
  }
  if (wake.wakes(render::SchedulingWakePresentDequeued)) {
    presentDequeuedCv_.notify_all();
  }
  if (wake.wakes(render::SchedulingWakeSessionRelease)) {
    sessionReleaseCv_.notify_all();
  }
  if (wake.wakes(render::SchedulingWakePendingCompletion)) {
    queueLifecycle_.requestPendingCompletionStop();
  }
}

void CommandQueue::runFinishLoop() {
  while (true) {
    const auto qmxBegin = queueMutexProbeBegin();
    std::unique_lock lock(mutex_);
    // skipHold: `lock` is handed to queueLifecycle_.runFinishIteration()
    // below, which may unlock/relock it (and cv-wait) via
    // QueueLifecycleController (a different file). One acquire-wait sample
    // is recorded per loop iteration.
    QueueMutexProbeScope qmxScope(qmxBegin, &mutex_, "run_finish_loop", /*skipHold=*/true);
    if (!queueLifecycle_.runFinishIteration(lock, [this](std::uint64_t) {
          allocators_.reclaim(completedSeqIdLocked());
          pool_.reclaimCompleted(completedSeqIdLocked());
          transientArena_.reclaim(completedSeqIdLocked());
        })) {
      return;
    }
  }
}

void CommandQueue::runCompletionWatcherLoop() {
  while (queueLifecycle_.processOnePendingCompletion()) {
    // continue until processOnePendingCompletion returns false (stop)
  }
}

core::PresentId CommandQueue::registerPresenter(Presenter* presenter) noexcept {
  if (!presenter) {
    return {};
  }
  try {
    std::lock_guard lock(presenterRegistryMutex_);
    if (testOnlyFailNextPresenterRegistration_) {
      testOnlyFailNextPresenterRegistration_ = false;
      return {};
    }
    std::uint32_t slotIndex = 0;
    if (presenterFreeHead_ >= 0) {
      slotIndex = static_cast<std::uint32_t>(presenterFreeHead_);
      presenterFreeHead_ = presenterSlots_[slotIndex].nextFree;
      presenterSlots_[slotIndex].nextFree = -1;
    } else {
      slotIndex = static_cast<std::uint32_t>(presenterSlots_.size());
      presenterSlots_.emplace_back();
    }
    auto& slot = presenterSlots_[slotIndex];
    slot.presenter = presenter;
    slot.pendingToken.reset();
    // Generation is bumped on free; the current value is what the caller
    // observes for this allocation lifetime.
    return core::PresentId{encodePresentId(slotIndex, slot.generation)};
  } catch (...) {
    return {};
  }
}

void CommandQueue::unregisterPresenter(core::PresentId id) noexcept {
  if (!id) {
    return;
  }
  try {
    std::lock_guard lock(presenterRegistryMutex_);
    const std::uint32_t slotIndex = decodePresentIdSlot(id);
    if (slotIndex >= presenterSlots_.size()) {
      return;
    }
    auto& slot = presenterSlots_[slotIndex];
    if (slot.generation != decodePresentIdGeneration(id)) {
      return;
    }
    slot.presenter = nullptr;
    slot.pendingToken.reset();
    // Bump generation so any in-flight PresentId carrying the old value
    // resolves to nullptr in lookupPresenter — the encoder will skip the
    // present rather than reach into a destroyed Presenter.
    ++slot.generation;
    slot.nextFree = presenterFreeHead_;
    presenterFreeHead_ = static_cast<std::int32_t>(slotIndex);
  } catch (...) {
    // A synchronization-runtime failure cannot escape a cold C ABI teardown.
    // No slot state was changed if mutex acquisition failed.
  }
}

Presenter* CommandQueue::lookupPresenter(core::PresentId id) const {
  if (!id) {
    return nullptr;
  }
  std::lock_guard lock(presenterRegistryMutex_);
  const std::uint32_t slotIndex = decodePresentIdSlot(id);
  if (slotIndex >= presenterSlots_.size()) {
    return nullptr;
  }
  const auto& slot = presenterSlots_[slotIndex];
  if (slot.generation != decodePresentIdGeneration(id)) {
    return nullptr;
  }
  return slot.presenter;
}

void CommandQueue::stashDrawableToken(core::PresentId id,
                                       std::shared_ptr<PresentDrawableToken> token) {
  if (!id) {
    return;
  }
  std::lock_guard lock(presenterRegistryMutex_);
  const std::uint32_t slotIndex = decodePresentIdSlot(id);
  if (slotIndex >= presenterSlots_.size()) {
    return;
  }
  auto& slot = presenterSlots_[slotIndex];
  if (slot.generation != decodePresentIdGeneration(id)) {
    return;
  }
  // Async and sync-on-submit acquisition both use a null token as their
  // normal fallback result. That is not a StashToken transition.
  if (!token) {
    DXMT_ASSERT(!slot.pendingToken.occupied());
    return;
  }
  // TLA+: DrawableToken!StashToken. Never overwrite a token that has not
  // reached the single-use Take transition.
  const bool stashed = slot.pendingToken.stash(std::move(token));
  DXMT_ASSERT(stashed);
  if (!stashed) return;
}

std::shared_ptr<PresentDrawableToken>
CommandQueue::takeDrawableToken(core::PresentId id) {
  if (!id) {
    return {};
  }
  std::lock_guard lock(presenterRegistryMutex_);
  const std::uint32_t slotIndex = decodePresentIdSlot(id);
  if (slotIndex >= presenterSlots_.size()) {
    return {};
  }
  auto& slot = presenterSlots_[slotIndex];
  if (slot.generation != decodePresentIdGeneration(id)) {
    return {};
  }
  // TLA+: DrawableToken!Take / NoUseAfterTake.
  return slot.pendingToken.take();
}

}  // namespace dxmt9
