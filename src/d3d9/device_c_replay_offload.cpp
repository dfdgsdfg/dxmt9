#include "dxmt9/dxmt9_trace_bindings.hpp"
// ReplayOffloadWorker: device-owned background thread draining the Task 2
// ReplayOffloadQueue. Kept in its own TU so device_c_common.hpp only needs a
// forward declaration of ReplayOffloadWorker for the D9CDevice member (the
// full definition here, plus D9CDevice's own destructor defined out-of-line
// in device_c_state.cpp, is what actually needs ReplayOffloadWorker
// complete).

#include "device_c_replay_offload.hpp"
#include "dxmt9/dxmt9_wait_trace.hpp"
#include "device_c_query_drain_observer.hpp"
#include "device_c_render_tape_runtime_identity_v3.hpp"
#include "device_c_render_tape_runtime_binding_v4.hpp"
#include "device_c_render_tape_runtime_replay_v4.hpp"

#include "device_c_common.hpp"
// Need the full dxmt9::Device type to call abortPresentOrdinalWaits() on
// the upperDevice shared_ptr from the fail-stop path below (mirrors the
// same include-for-the-same-reason comment in device_c_chunk_replay.cpp).
#include "dxmt9/dxmt9_device.hpp"
#include "dxmt9/copy_materialization_ledger.hpp"
#include "dxmt9/mutation_composition_observer.hpp"
#include "dxmt9/dxmt9_mutation_offload_predicates.hpp"
#include "dxmt9/dxmt9_perf_counters.hpp"

#include "dxmt9/assert.hpp"
#include "util/log/log.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <vector>

namespace dxmt9::d3d9 {

namespace {

constexpr std::size_t kRegionAlignment = alignof(std::uint64_t);

static_assert(alignof(D9CCommandChunkWireRecordHeader) <= kRegionAlignment);
static_assert(alignof(D9CCommandChunkWireHandleEntry) <= kRegionAlignment);
static_assert(sizeof(D9CCommandChunkWireRecordHeader) % kRegionAlignment == 0u);
static_assert(sizeof(D9CCommandChunkWireHandleEntry) % kRegionAlignment == 0u);

bool offloadReplayLifecycleObserverEnabled() noexcept {
  static const bool enabled = [] {
    const char* env = std::getenv("DXMT9_PERF_OFFLOAD_REPLAY_LIFECYCLE");
    return env && env[0] != '\0' && env[0] != '0';
  }();
  return enabled;
}

// The completion-gap observer consumes the immutable record mix, not the
// replay sink's mutable state. Keep this scan behind an explicit observer gate
// in addition to the perf gate: it is a diagnostic attribution pass and must
// not become a second record walk in ordinary perf measurements.
std::optional<dxmt9::core::metalqueue::NoEnqueueCommitChunkRecordShape>
summarizeReplayChunkRecordShape(const RawCommandChunk& raw) noexcept {
  if (!raw.preflightValidated) return std::nullopt;

  ImportedChunkView imported;
  const CommandChunkEnvelope envelope{
      .version = raw.wireVersion,
      .recordCount = raw.recordCount,
      .handleCount = raw.handleCount,
  };
  const bool importedOk = raw.segmentedTransport
      ? importPrevalidatedSegmentedCommandChunk(
            raw.wireHeader, raw.segmentedRegions.recordsBytes(),
            raw.segmentedRegions.handlesBytes(),
            raw.segmentedRegions.payloadBytes(), envelope, imported)
      : importPrevalidatedCommandChunk(
            std::span<const std::byte>(
                reinterpret_cast<const std::byte*>(raw.recordBlob.data()),
                raw.recordBlob.size()),
            envelope, imported);
  if (!importedOk) return std::nullopt;

  dxmt9::core::metalqueue::NoEnqueueCommitChunkRecordShape shape{
      .recordCount = imported.records.size()};
  for (const auto& record : imported.records) {
    switch (record.type) {
    case D9C_COMMAND_RECORD_DRAW_PRIMITIVE:
    case D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE:
    case D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP:
    case D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP:
      ++shape.drawRecords;
      break;
    case D9C_COMMAND_RECORD_SET_VS_CONST_F:
    case D9C_COMMAND_RECORD_SET_VS_CONST_I:
    case D9C_COMMAND_RECORD_SET_VS_CONST_B:
    case D9C_COMMAND_RECORD_SET_PS_CONST_F:
    case D9C_COMMAND_RECORD_SET_PS_CONST_I:
    case D9C_COMMAND_RECORD_SET_PS_CONST_B:
      ++shape.constRecords;
      break;
    case D9C_COMMAND_RECORD_APPLY_STATE:
      ++shape.applyStateRecords;
      break;
    case D9C_COMMAND_RECORD_CLEAR:
      ++shape.clearRecords;
      break;
    case D9C_COMMAND_RECORD_PRESENT:
      ++shape.presentRecords;
      break;
    case D9C_COMMAND_RECORD_STRETCH_RECT:
    case D9C_COMMAND_RECORD_COLOR_FILL:
    case D9C_COMMAND_RECORD_UPDATE_TEXTURE:
    case D9C_COMMAND_RECORD_UPDATE_SURFACE:
    case D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE:
    case D9C_COMMAND_RECORD_GENERATE_MIPMAPS:
      ++shape.surfaceRecords;
      break;
    case D9C_COMMAND_RECORD_QUERY_ISSUE:
    case D9C_COMMAND_RECORD_READBACK:
      ++shape.queryRecords;
      break;
    default:
      ++shape.otherRecords;
      break;
    }
  }
  return shape;
}

}  // namespace

SegmentedCommandChunkRegions::SegmentedCommandChunkRegions(
    SegmentedCommandChunkRegionPool* owner,
    std::vector<std::uint64_t>&& words, std::size_t capacityBytes,
    SegmentedCommandChunkRegionLayout layout) noexcept
    : owner_(owner), words_(std::move(words)), capacityBytes_(capacityBytes),
      layout_(layout) {}

SegmentedCommandChunkRegions::~SegmentedCommandChunkRegions() {
  reset();
}

SegmentedCommandChunkRegions::SegmentedCommandChunkRegions(
    SegmentedCommandChunkRegions&& other) noexcept
    : owner_(std::exchange(other.owner_, nullptr)),
      words_(std::move(other.words_)),
      capacityBytes_(std::exchange(other.capacityBytes_, 0u)),
      layout_(std::exchange(other.layout_, {})) {}

SegmentedCommandChunkRegions& SegmentedCommandChunkRegions::operator=(
    SegmentedCommandChunkRegions&& other) noexcept {
  if (this == &other) return *this;
  reset();
  owner_ = std::exchange(other.owner_, nullptr);
  words_ = std::move(other.words_);
  capacityBytes_ = std::exchange(other.capacityBytes_, 0u);
  layout_ = std::exchange(other.layout_, {});
  return *this;
}

void SegmentedCommandChunkRegions::reset() noexcept {
  if (owner_) {
    owner_->recycle(std::move(words_), capacityBytes_);
  }
  owner_ = nullptr;
  words_.clear();
  capacityBytes_ = 0u;
  layout_ = {};
}

std::span<std::byte> SegmentedCommandChunkRegions::bytesAt(
    std::size_t offset, std::size_t size) noexcept {
  if (!owner_ || offset > layout_.usedBytes ||
      size > layout_.usedBytes - offset) {
    return {};
  }
  auto* bytes = reinterpret_cast<std::byte*>(words_.data());
  return {bytes + offset, size};
}

std::span<const std::byte> SegmentedCommandChunkRegions::bytesAt(
    std::size_t offset, std::size_t size) const noexcept {
  if (!owner_ || offset > layout_.usedBytes ||
      size > layout_.usedBytes - offset) {
    return {};
  }
  const auto* bytes = reinterpret_cast<const std::byte*>(words_.data());
  return {bytes + offset, size};
}

std::span<std::byte> SegmentedCommandChunkRegions::recordsBytes() noexcept {
  return bytesAt(layout_.recordOffset, layout_.recordBytes);
}

std::span<std::byte> SegmentedCommandChunkRegions::handlesBytes() noexcept {
  return bytesAt(layout_.handleOffset, layout_.handleBytes);
}

std::span<std::byte> SegmentedCommandChunkRegions::payloadBytes() noexcept {
  return bytesAt(layout_.payloadOffset, layout_.payloadBytes);
}

std::span<const std::byte>
SegmentedCommandChunkRegions::recordsBytes() const noexcept {
  return bytesAt(layout_.recordOffset, layout_.recordBytes);
}

std::span<const std::byte>
SegmentedCommandChunkRegions::handlesBytes() const noexcept {
  return bytesAt(layout_.handleOffset, layout_.handleBytes);
}

std::span<const std::byte>
SegmentedCommandChunkRegions::payloadBytes() const noexcept {
  return bytesAt(layout_.payloadOffset, layout_.payloadBytes);
}

std::span<const D9CCommandChunkWireRecordHeader>
SegmentedCommandChunkRegions::records() const noexcept {
  const auto bytes = recordsBytes();
  return {reinterpret_cast<const D9CCommandChunkWireRecordHeader*>(bytes.data()),
          bytes.size() / sizeof(D9CCommandChunkWireRecordHeader)};
}

std::span<const D9CCommandChunkWireHandleEntry>
SegmentedCommandChunkRegions::handles() const noexcept {
  const auto bytes = handlesBytes();
  return {reinterpret_cast<const D9CCommandChunkWireHandleEntry*>(bytes.data()),
          bytes.size() / sizeof(D9CCommandChunkWireHandleEntry)};
}

std::optional<SegmentedCommandChunkRegionLayout>
SegmentedCommandChunkRegionPool::planLayout(
    std::size_t recordBytes, std::size_t handleBytes,
    std::size_t payloadBytes) noexcept {
  if (recordBytes == 0u ||
      recordBytes % sizeof(D9CCommandChunkWireRecordHeader) != 0u ||
      handleBytes % sizeof(D9CCommandChunkWireHandleEntry) != 0u ||
      recordBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES ||
      handleBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES - recordBytes ||
      payloadBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES - recordBytes -
                         handleBytes) {
    return std::nullopt;
  }
  const auto handleOffset = recordBytes;
  const auto payloadOffset = handleOffset + handleBytes;
  const auto usedBytes = payloadOffset + payloadBytes;
  if (handleOffset % alignof(D9CCommandChunkWireHandleEntry) != 0u ||
      payloadOffset % kRegionAlignment != 0u) {
    return std::nullopt;
  }
  return SegmentedCommandChunkRegionLayout{
      .recordOffset = 0u,
      .recordBytes = recordBytes,
      .handleOffset = handleOffset,
      .handleBytes = handleBytes,
      .payloadOffset = payloadOffset,
      .payloadBytes = payloadBytes,
      .usedBytes = usedBytes,
  };
}

std::size_t SegmentedCommandChunkRegionPool::bucketCapacityFor(
    std::size_t bytes) noexcept {
  if (bytes == 0u || bytes > kMaxBucketBytes) return 0u;
  std::size_t capacity = kMinBucketBytes;
  while (capacity < bytes) capacity <<= 1u;
  return capacity;
}

std::size_t SegmentedCommandChunkRegionPool::bucketIndexFor(
    std::size_t capacity) noexcept {
  std::size_t candidate = kMinBucketBytes;
  for (std::size_t index = 0u; index < kBucketCount; ++index) {
    if (candidate == capacity) return index;
    candidate <<= 1u;
  }
  return kBucketCount;
}

SegmentedCommandChunkRegions SegmentedCommandChunkRegionPool::acquire(
    std::size_t recordBytes, std::size_t handleBytes,
    std::size_t payloadBytes) {
  const auto layout = planLayout(recordBytes, handleBytes, payloadBytes);
  if (!layout) return {};
  const auto bucketCapacity = bucketCapacityFor(layout->usedBytes);
  const auto allocationBytes = bucketCapacity != 0u
      ? bucketCapacity
      : ((layout->usedBytes + kRegionAlignment - 1u) /
         kRegionAlignment) * kRegionAlignment;
  if (bucketCapacity != 0u) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (lock.owns_lock()) {
      const auto bucketIndex = bucketIndexFor(bucketCapacity);
      for (auto& slot : buckets_[bucketIndex]) {
        if (!slot) continue;
        auto block = std::move(*slot);
        slot.reset();
        cachedBytes_ -= block.capacityBytes;
        --cachedBlocks_;
        hitCount_.fetch_add(1u, std::memory_order_relaxed);
        return SegmentedCommandChunkRegions(
            this, std::move(block.words), block.capacityBytes, *layout);
      }
    }
  }

  if (failNextAllocation_.exchange(false, std::memory_order_relaxed)) {
    throw std::bad_alloc();
  }
  std::vector<std::uint64_t> words;
  words.resize(allocationBytes / sizeof(std::uint64_t));
  allocationCount_.fetch_add(1u, std::memory_order_relaxed);
  return SegmentedCommandChunkRegions(
      this, std::move(words), allocationBytes, *layout);
}

void SegmentedCommandChunkRegionPool::recycle(
    std::vector<std::uint64_t>&& words,
    std::size_t capacityBytes) noexcept {
  if (words.empty() || capacityBytes == 0u) return;
  const auto bucketIndex = bucketIndexFor(capacityBytes);
  std::unique_lock lock(mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    evictionCount_.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  if (bucketIndex == kBucketCount ||
      cachedBytes_ > kMaxCachedBytes - capacityBytes) {
    evictionCount_.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  for (auto& slot : buckets_[bucketIndex]) {
    if (slot) continue;
    slot.emplace(CachedBlock{
        .words = std::move(words), .capacityBytes = capacityBytes});
    cachedBytes_ += capacityBytes;
    ++cachedBlocks_;
    return;
  }
  evictionCount_.fetch_add(1u, std::memory_order_relaxed);
}

std::size_t SegmentedCommandChunkRegionPool::allocationCountForTest()
    const noexcept {
  return allocationCount_.load(std::memory_order_relaxed);
}

std::size_t SegmentedCommandChunkRegionPool::hitCountForTest() const noexcept {
  return hitCount_.load(std::memory_order_relaxed);
}

std::size_t SegmentedCommandChunkRegionPool::evictionCountForTest()
    const noexcept {
  return evictionCount_.load(std::memory_order_relaxed);
}

std::size_t SegmentedCommandChunkRegionPool::cachedBytesForTest()
    const noexcept {
  std::lock_guard lock(mutex_);
  return cachedBytes_;
}

std::size_t SegmentedCommandChunkRegionPool::cachedBlocksForTest()
    const noexcept {
  std::lock_guard lock(mutex_);
  return cachedBlocks_;
}

namespace {

using MutationObserver =
    dxmt9::resources::mutation_observer::MutationCompositionObserver;

dxmt9::resources::mutation_observer::ResourceMutationIdentity
mutationObserverIdentity(const BufferMutationTask& task) noexcept {
  return {.resource = task.bufferHandle,
          .backingGeneration = task.lease.contentRevision,
          .sourceOrdinal = task.replaySeq};
}

// Same file-local RAII CPU-time scope pattern used across the codebase
// (e.g. src/d3d9/core_draw.cpp, src/dxmt9/dxmt9_command_queue.cpp): there is
// no shared dxmt9::perf::PerfScope type, each TU that needs one defines its
// own thin wrapper around a `count*(nanoseconds)` function pointer.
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

bool offloadCommitReplayEnabled() {
  // Engine default flipped to ON (R-BACK-2.51 promotion, 2026-07-10) after
  // the per-present boundary suppression + ordinal latency cap landed and
  // the offload-forced native spec variants went green. Explicit "0" is the
  // opt-out; any other value (or unset) enables the offload.
  static const bool enabled = [] {
    const char* value = std::getenv("DXMT9_OFFLOAD_COMMIT_REPLAY");
    if (!value || value[0] == '\0') {
      return true;
    }
    return !(value[0] == '0' && value[1] == '\0');
  }();
  return enabled;
}

namespace {

std::size_t offloadQueueSizeFromEnv(const char* name, std::size_t fallback) {
  const char* value = std::getenv(name);
  if (!value || value[0] == '\0') {
    return fallback;
  }
  char* end = nullptr;
  const unsigned long long parsed = std::strtoull(value, &end, 10);
  if (end == value || parsed == 0ull) {
    return fallback;
  }
  return static_cast<std::size_t>(parsed);
}

}  // namespace

std::size_t offloadQueueMaxChunks() {
  static const std::size_t chunks =
      offloadQueueSizeFromEnv("DXMT9_OFFLOAD_QUEUE_CHUNKS", 64u);
  return chunks;
}

std::size_t offloadQueueMaxBytes() {
  static const std::size_t bytes =
      offloadQueueSizeFromEnv("DXMT9_OFFLOAD_QUEUE_BYTES", 8u << 20);
  return bytes;
}

std::shared_ptr<ReplayDrainTarget>
ReplayDrainLedger::targetForCoreBuffer(std::uint64_t handleValue) {
  std::lock_guard lock(mutex_);
  if (handleValue != 0u) {
    const auto found = bufferTargets_.find(handleValue);
    if (found != bufferTargets_.end()) {
      if (auto target = found->second.lock()) {
        return target;
      }
      bufferTargets_.erase(found);
    }
  }
  auto target = std::make_shared<ReplayDrainTarget>();
  if (handleValue != 0u) {
    if (bufferTargets_.size() >= nextBufferTargetSweep_ - 1u) {
      std::erase_if(bufferTargets_, [](const auto& entry) {
        return entry.second.expired();
      });
      constexpr std::size_t kMinimumSweepThreshold = 64u;
      constexpr std::size_t kMaximumSize =
          std::numeric_limits<std::size_t>::max();
      nextBufferTargetSweep_ =
          bufferTargets_.size() >= (kMaximumSize / 2u) - 1u
              ? kMaximumSize
              : std::max(kMinimumSweepThreshold,
                         2u * (bufferTargets_.size() + 1u));
    }
    bufferTargets_[handleValue] = target;
  }
  return target;
}

ReplayDrainLedger::ReplayDrainLedger() {
  if (dxmt9::waittrace::enabled()) dxmt9::waittrace::registerOwner(this);
}

ReplayDrainReceipt ReplayDrainLedger::captureReceipt(
    std::shared_ptr<ReplayDrainTarget> target) const noexcept {
  if (!target) {
    return {};
  }
  std::lock_guard lock(mutex_);
  const auto capturedSequence = target->lastQueuedSeq;
  return ReplayDrainReceipt{
      .target = std::move(target),
      .capturedSequence = capturedSequence};
}

dxmt9::query::ReplayReceiptState ReplayDrainLedger::classifyReceiptLocked(
    const ReplayDrainReceipt& receipt) const noexcept {
  if (!receipt.target) {
    return dxmt9::query::ReplayReceiptState::Failed;
  }
  return dxmt9::query::classifyReplayReceipt(
      receipt.capturedSequence, receipt.target->lastQueuedSeq,
      receipt.target->lastReplayedSeq, terminal());
}

dxmt9::query::ReplayReceiptState ReplayDrainLedger::waitReceipt(
    const ReplayDrainReceipt& receipt) noexcept {
  auto traceScope = dxmt9::tracing::enabled()
      ? dxmt9::tracing::TraceScope(
            static_cast<uint8_t>(dxmt9::tracing::Category::Wait),
            static_cast<uint16_t>(dxmt9::tracing::EventId::WaitBegin),
            static_cast<uint16_t>(dxmt9::tracing::EventId::WaitEnd),
            0, receipt.capturedSequence, dxmt9::tracing::owner_id(this))
      : dxmt9::tracing::TraceScope{};
  if (!receipt.target) {
    return dxmt9::query::ReplayReceiptState::Failed;
  }
  if (dxmt9::waittrace::enabled() && dxmt9::waittrace::inWindow()) {
    dxmt9::waittrace::bindReceipt(this, receipt.target.get(), receipt.capturedSequence);
    return dxmt9::waittrace::observeWait(mutex_, cv_, this, receipt.target.get(),
        dxmt9::waittrace::Site::Receipt, [&] {
          const auto state = classifyReceiptLocked(receipt);
          return std::pair{state, dxmt9::waittrace::Snapshot{
              receipt.capturedSequence, receipt.target->lastQueuedSeq,
              receipt.target->lastReplayedSeq, static_cast<std::uint32_t>(state)}};
        }, [](auto state) {
          return state == dxmt9::query::ReplayReceiptState::Pending;
        });
  }
  std::unique_lock lock(mutex_);
  cv_.wait(lock, [&] {
    return classifyReceiptLocked(receipt) !=
           dxmt9::query::ReplayReceiptState::Pending;
  });
  return classifyReceiptLocked(receipt);
}

void ReplayDrainLedger::publishAcceptedLocked(RawCommandChunk& chunk) noexcept {
  chunk.replaySeq = nextSeq_++;
  for (auto* target : chunk.ledgerTargets) {
    if (target) {
      target->lastQueuedSeq = chunk.replaySeq;
    }
  }
  cv_.notify_all();
}

bool ReplayDrainLedger::publishInline(RawCommandChunk& chunk) noexcept {
  std::lock_guard lock(mutex_);
  if (!accepting_ || terminal()) {
    return false;
  }
  publishAcceptedLocked(chunk);
  return true;
}

void ReplayDrainLedger::publishMutationAcceptedLocked(
    BufferMutationTask& task) noexcept {
  if (auto* target = task.ledgerTarget.get()) {
    target->lastQueuedSeq = std::max(target->lastQueuedSeq, task.replaySeq);
  }
  cv_.notify_all();
}

void ReplayDrainLedger::publishStateBlockApplyAcceptedLocked(
    StateBlockApplyTask& task) noexcept {
  task.replaySeq = nextSeq_++;
  cv_.notify_all();
}

void ReplayDrainLedger::publishMutationReplayed(
    const BufferMutationTask& task) noexcept {
  std::lock_guard lock(mutex_);
  if (auto* target = task.ledgerTarget.get()) {
    target->lastReplayedSeq =
        std::max(target->lastReplayedSeq, task.replaySeq);
  }
  cv_.notify_all();
}

void ReplayDrainLedger::publishReplayed(
    const RawCommandChunk& chunk) noexcept {
  std::lock_guard lock(mutex_);
  for (auto* target : chunk.ledgerTargets) {
    if (target) {
      target->lastReplayedSeq = std::max(
          target->lastReplayedSeq, chunk.replaySeq);
    }
  }
  cv_.notify_all();
}

ReplayDrainResult ReplayDrainLedger::wait(
    ReplayDrainTarget& target) noexcept {
  if (dxmt9::waittrace::enabled() && dxmt9::waittrace::inWindow()) {
    const auto state = dxmt9::waittrace::observeWait(mutex_, cv_, this, &target,
        dxmt9::waittrace::Site::Resource, [&] {
          // 0=pending, 1=caught up, 2=stopped, 3=poisoned. Keep the
          // production terminal precedence and moving resource watermark.
          const unsigned state = poisoned_ ? 3u : stopping_ ? 2u :
              target.lastQueuedSeq <= target.lastReplayedSeq ? 1u : 0u;
          return std::pair{state, dxmt9::waittrace::Snapshot{
              target.lastQueuedSeq, target.lastQueuedSeq,
              target.lastReplayedSeq, state}};
        }, [](auto state) { return state == 0u; });
    return state == 3u ? ReplayDrainResult::Poisoned :
        state == 2u ? ReplayDrainResult::Stopped : ReplayDrainResult::CaughtUp;
  }
  std::unique_lock lock(mutex_);
  cv_.wait(lock, [&] {
    return poisoned_ || stopping_ ||
           target.lastQueuedSeq <= target.lastReplayedSeq;
  });
  if (poisoned_) {
    return ReplayDrainResult::Poisoned;
  }
  if (stopping_) {
    return ReplayDrainResult::Stopped;
  }
  return ReplayDrainResult::CaughtUp;
}

bool ReplayDrainLedger::pending(
    const ReplayDrainTarget& target) const noexcept {
  std::lock_guard lock(mutex_);
  return target.lastQueuedSeq > target.lastReplayedSeq;
}

void ReplayDrainLedger::stop() noexcept {
  auto expected = ReplayTerminalState::Running;
  terminalState_.compare_exchange_strong(
      expected, ReplayTerminalState::Stopped,
      std::memory_order_release, std::memory_order_relaxed);
  std::lock_guard lock(mutex_);
  accepting_ = false;
  stopping_ = true;
  cv_.notify_all();
}

void ReplayDrainLedger::publishFailure() noexcept {
  terminalState_.store(ReplayTerminalState::Failed,
                       std::memory_order_release);
  std::lock_guard lock(mutex_);
  cv_.notify_all();
}

void ReplayDrainLedger::poison() noexcept {
  publishFailure();
  std::lock_guard lock(mutex_);
  accepting_ = false;
  poisoned_ = true;
  cv_.notify_all();
}

ReplayTerminalState ReplayDrainLedger::terminalState() const noexcept {
  return terminalState_.load(std::memory_order_acquire);
}

bool ReplayDrainLedger::terminal() const noexcept {
  return terminalState() != ReplayTerminalState::Running;
}

bool ReplayDrainLedger::stopped() const noexcept {
  return terminalState() == ReplayTerminalState::Stopped;
}

bool ReplayDrainLedger::poisoned() const noexcept {
  return terminalState() == ReplayTerminalState::Failed;
}

void notePushBackpressureWait(std::uint64_t nanoseconds) {
  dxmt9::perf::countOffloadPushBackpressureWait();
  dxmt9::perf::countOffloadPushBackpressureWaitNs(nanoseconds);
}

void noteWorkerIdleWait(std::uint64_t nanoseconds) {
  dxmt9::perf::countOffloadWorkerIdleWaitNs(nanoseconds);
}

bool replayOffloadObservabilityEnabled() noexcept {
  return dxmt9::perf::enabled();
}

void notePushWaitEnter() {
  dxmt9::perf::enterOffloadPushWait();
}

void notePushWaitExit() {
  dxmt9::perf::exitOffloadPushWait();
}

void noteReplayInflightRaw(bool inFlight) {
  dxmt9::perf::recordOffloadReplayInflightRaw(inFlight);
}

bool prepareOffloadChunk(
    std::span<const std::byte> blob,
    const CommandChunkEnvelope& envelope,
    const WireObjectRegistry& registry,
    WireObjectRegistry::RetainFn retain,
    RawCommandChunk& out) noexcept {
  if (!out.recordBlob.empty() || out.segmentedRegions ||
      out.bridgeRawLedgerCharge ||
      !out.retainedWrappers.empty() || !out.resolvedObjects.empty()) {
    return false;
  }

  RawCommandChunk candidate;
  try {
    candidate.recordBlob.resize(blob.size());
    if (!blob.empty()) {
      auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
          dxmt9::core::CopyMaterializationOwner::Unix);
      std::optional<dxmt9::core::CopyMaterializationEvent> event;
      if (ledger) {
        event.emplace(
            ledger, dxmt9::core::CopyMaterializationClass::BridgeRawOwnership,
            blob.size());
      }
      std::memcpy(candidate.recordBlob.data(), blob.data(), blob.size());
    }
    candidate.resolvedObjects.resize(envelope.handleCount);
    candidate.retainedWrappers.resize(envelope.handleCount);
    candidate.ledgerTargets.reserve(envelope.handleCount);
    candidate.bufferSnapshots.reserve(envelope.handleCount);
  } catch (...) {
    return false;
  }

  ImportedChunkView view;
  const auto ownedBytes = std::span<const std::byte>(
      reinterpret_cast<const std::byte*>(candidate.recordBlob.data()),
      candidate.recordBlob.size());
  if (!validateCommandChunk(ownedBytes, envelope, &view).valid() ||
      !registry.resolveAndRetain(view.handles, candidate.resolvedObjects,
                                retain)) {
    return false;
  }

  for (std::size_t i = 0u; i < view.handles.size(); ++i) {
    candidate.retainedWrappers[i] = RetainedWireHandle{
        .kind = view.handles[i].kind,
        .ptr = candidate.resolvedObjects[i],
    };
  }
  candidate.wireVersion = D9C_COMMAND_CHUNK_VERSION;
  candidate.recordCount = envelope.recordCount;
  candidate.recordBytes = static_cast<std::uint32_t>(blob.size());
  candidate.handleCount = envelope.handleCount;
  candidate.producerIdentity = envelope.producerIdentity;
  candidate.preflightValidated = true;
  candidate.hasPresent = std::any_of(
      view.records.begin(), view.records.end(), [](const auto& record) {
        return record.type == D9C_COMMAND_RECORD_PRESENT;
      });
  if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
          dxmt9::core::CopyMaterializationOwner::Unix)) {
    candidate.bridgeRawLedgerCharge.retain(ledger,
                                            candidate.recordBlob.size());
  }
  out = std::move(candidate);
  return true;
}

bool prepareSegmentedOffloadChunk(
    const D9CCommandChunkSegmentedTransportV1& transport,
    std::span<const std::byte> records, std::span<const std::byte> handles,
    std::span<const std::byte> payload,
    SegmentedCommandChunkRegionPool& regionPool,
    const WireObjectRegistry& registry,
    WireObjectRegistry::RetainFn retain, RawCommandChunk& out) noexcept {
  if (!out.recordBlob.empty() || out.segmentedRegions ||
      out.bridgeRawLedgerCharge ||
      !out.retainedWrappers.empty() || !out.resolvedObjects.empty()) {
    return false;
  }
  const auto descriptor = transport;
  const CommandChunkEnvelope envelope{
      .version = descriptor.header.version,
      .recordCount = descriptor.header.recordCount,
      .handleCount = descriptor.header.handleCount,
      .producerIdentity = descriptor.producerIdentity,
  };
  // Bound storage before allocation without walking borrowed semantic bodies.
  // Only the full owned-byte pass below authorizes retain/publication. A bad
  // body may incur speculative copy work, but cannot publish or retain credit.
  if (!validateSegmentedCommandChunkEnvelope(
           descriptor, records, handles, payload, envelope)
           .valid()) {
    return false;
  }
  RawCommandChunk candidate;
  try {
    candidate.segmentedRegions = regionPool.acquire(
        records.size(), handles.size(), payload.size());
    if (!candidate.segmentedRegions) return false;
    candidate.resolvedObjects.resize(envelope.handleCount);
    candidate.retainedWrappers.resize(envelope.handleCount);
    candidate.ledgerTargets.reserve(envelope.handleCount);
    candidate.bufferSnapshots.reserve(envelope.handleCount);
    auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
        dxmt9::core::CopyMaterializationOwner::Unix);
    std::optional<dxmt9::core::CopyMaterializationEvent> regionCopy;
    if (ledger) {
      regionCopy.emplace(
          ledger, dxmt9::core::CopyMaterializationClass::BridgeRawOwnership,
          records.size() + handles.size() + payload.size());
    }
    if (!records.empty()) {
      std::memcpy(candidate.segmentedRegions.recordsBytes().data(),
                  records.data(), records.size());
    }
    if (!handles.empty()) {
      std::memcpy(candidate.segmentedRegions.handlesBytes().data(),
                  handles.data(), handles.size());
    }
    if (!payload.empty()) {
      std::memcpy(candidate.segmentedRegions.payloadBytes().data(),
                  payload.data(), payload.size());
    }
  } catch (...) {
    return false;
  }
  const auto ownedRecords = candidate.segmentedRegions.recordsBytes();
  const auto ownedHandles = candidate.segmentedRegions.handlesBytes();
  const auto ownedPayload = candidate.segmentedRegions.payloadBytes();
  ImportedChunkView view;
  if (!validateSegmentedCommandChunk(descriptor, ownedRecords, ownedHandles,
                                     ownedPayload, envelope, &view)
           .valid() ||
      !registry.resolveAndRetain(view.handles, candidate.resolvedObjects,
                                 retain)) {
    return false;
  }
  for (std::size_t i = 0u; i < view.handles.size(); ++i) {
    candidate.retainedWrappers[i] = {
        .kind = view.handles[i].kind, .ptr = candidate.resolvedObjects[i]};
  }
  candidate.wireHeader = descriptor.header;
  candidate.segmentedTransport = true;
  candidate.wireVersion = envelope.version;
  candidate.recordCount = envelope.recordCount;
  candidate.handleCount = envelope.handleCount;
  candidate.producerIdentity = envelope.producerIdentity;
  candidate.recordBytes = candidate.wireHeader.payloadArenaOffset +
                          candidate.wireHeader.payloadArenaSize;
  candidate.preflightValidated = true;
  candidate.hasPresent = std::any_of(
      view.records.begin(), view.records.end(), [](const auto& record) {
        return record.type == D9C_COMMAND_RECORD_PRESENT;
      });
  candidate.renderTapeCaptureToken = descriptor.renderTapeCaptureToken;
  candidate.renderTapeEventOrdinal = descriptor.renderTapeEventOrdinal;
  if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
          dxmt9::core::CopyMaterializationOwner::Unix)) {
    candidate.bridgeRawLedgerCharge.retain(
        ledger, candidate.segmentedRegions.layout().usedBytes);
  }
  out = std::move(candidate);
  return true;
}

bool ReplayOffloadWorker::start(D9CDevice* device) noexcept {
  if (!device || owner_ || thread_.joinable()) return false;
  if (testOnlyFailStart_) {
    testOnlyFailStart_ = false;
    owner_ = nullptr;
    return false;
  }
  const bool tracingConfigured = dxmt9::tracing::session_configured();
  if (tracingConfigured) dxmt9::tracing::register_owner(&queue_);
  try {
    thread_ = std::thread([this, device] { run(device); });
  } catch (...) {
    if (tracingConfigured) dxmt9::tracing::unregister_owner(&queue_);
    owner_ = nullptr;
    return false;
  }
  owner_ = device;
  return true;
}

namespace {

// R-BACK-44.7 — release every item a teardown/fail-stop drain took out of the
// queue, in the FIFO order it took them. A chunk gives up its wrapper
// retention; a mutation task gives up its core-buffer retention and its ring
// entry's residency lease when its `unique_ptr` dies, so the only thing the
// drain owes is the counter that says the bytes were never published.
void releaseDrainedQueueItems(
    std::vector<ReplayQueueItem>& items,
    MutationObserver* observer = nullptr) {
  for (auto& item : items) {
    if (item.isMutation()) {
      dxmt9::perf::countOffloadBufferMutationDiscarded();
      if (observer) {
        observer->settleMutation(
            mutationObserverIdentity(*item.mutation),
            dxmt9::resources::mutation_observer::CompletionDisposition::Discarded);
      }
      item.mutation.reset();
      continue;
    }
    if (item.isStateBlockApply()) {
      item.stateBlockApply.reset();
      continue;
    }
    item.chunk.bufferSnapshots.clear();
    releaseRetainedWrappers(item.chunk);
  }
  items.clear();
}

}  // namespace

void ReplayOffloadWorker::stop() {
  if (owner_) {
    owner_->replayDrainLedger.stop();
  }
  queue_.stop();
  if (thread_.joinable()) {
    thread_.join();
  }
  // Defensive drain: by the time join() returns, run() has already fully
  // exited (including its own epilogue drain below), so this is
  // single-threaded and normally finds nothing left. Kept here in case a
  // future change manages to leave a chunk queued across a stop() that
  // did not go through the fail-stop path.
  std::vector<ReplayQueueItem> drained;
  queue_.drainRemaining(drained);
  releaseDrainedQueueItems(drained, owner_ ?
      owner_->mutationCompositionObserver.get() : nullptr);
  dxmt9::tracing::unregister_owner(&queue_);
}

void ReplayOffloadWorker::run(D9CDevice* device) {
  ReplayQueueItem item;
  while (queue_.pop(item)) {
    // Diagnostic join only: the FIFO owner and raw identity map to the same
    // incarnation used by receipt waits. Never infer this from an address.
    if (dxmt9::supply::enabled() && dxmt9::waittrace::enabled()) {
      const auto raw = item.isMutation() ? item.mutation->replaySeq :
          item.isStateBlockApply() ? item.stateBlockApply->replaySeq :
          item.chunk.replaySeq;
      dxmt9::supply::record(dxmt9::supply::Event::ReplayLedger, &queue_, raw,
          dxmt9::waittrace::ownerIdentity(&device->replayDrainLedger));
    }
    if (item.isStateBlockApply()) {
      auto& task = *item.stateBlockApply;
      int32_t hr = dxmt9::core::D3D_OK;
      try {
        hr = applyStateBlock_ ? applyStateBlock_(device, task)
                              : applyStateBlockApplyTask(device, task);
      } catch (const std::bad_alloc&) {
        hr = dxmt9::core::E_OUTOFMEMORY;
      } catch (...) {
        hr = dxmt9::core::D3DERR_INVALIDCALL;
      }
      if (hr < 0) {
        device->replayDrainLedger.publishFailure();
        failed_.store(true, std::memory_order_release);
        device->replayDrainLedger.poison();
        queue_.stop();
        if (auto* observer = device->mutationCompositionObserver.get())
          observer->observeGlobalBarrier(
              dxmt9::resources::mutation_observer::BarrierReason::Failure);
        if (!applyStateBlock_) {
          DXMT_ASSERT(false && "deferred state block apply failed");
        }
        if (failureHook_) {
          try {
            failureHook_(failureHookContext_);
          } catch (...) {
            // Test/diagnostic hooks cannot interrupt terminal settlement.
          }
        }
        if (device->iface) {
          if (auto upper = device->dev().upperDevice()) {
            upper->abortPresentOrdinalWaits();
          }
        }
        item.stateBlockApply.reset();
        queue_.markReplayDone();
        break;
      }
      item.stateBlockApply.reset();
      queue_.markReplayDone();
      continue;
    }
    if (item.isMutation()) {
      // R-BACK-44.3 — the mutation alternative of the same FIFO position. No
      // coalescing, reordering, or elision: one task, applied here, between
      // the replay of the chunk before it and the chunk after it.
      auto& task = *item.mutation;
      int32_t hr = dxmt9::core::D3D_OK;
      try {
        hr = applyMutation_ ? applyMutation_(device, task)
                            : applyBufferMutationTask(device, task);
      } catch (const std::bad_alloc&) {
        hr = dxmt9::core::E_OUTOFMEMORY;
      } catch (...) {
        hr = dxmt9::core::D3DERR_INVALIDCALL;
      }
      if (hr < 0) {
        // Same fail-stop discipline as a failed chunk replay: an application
        // failure is never a recoverable unlock result (R-BACK-44.7).
        device->replayDrainLedger.publishFailure();
        failed_.store(true, std::memory_order_release);
        device->replayDrainLedger.poison();
        queue_.stop();
        if (auto* observer = device->mutationCompositionObserver.get())
          observer->observeGlobalBarrier(
              dxmt9::resources::mutation_observer::BarrierReason::Failure);
        if (!applyMutation_) {
          DXMT_ASSERT(false && "deferred buffer mutation apply failed");
        }
        if (failureHook_) {
          try {
            failureHook_(failureHookContext_);
          } catch (...) {
            // A test/diagnostic hook cannot interrupt terminal settlement.
          }
        }
        if (device->iface) {
          if (auto upper = device->dev().upperDevice()) {
            upper->abortPresentOrdinalWaits();
          }
        }
        dxmt9::perf::countOffloadBufferMutationDiscarded();
        if (auto* observer = device->mutationCompositionObserver.get()) {
          observer->settleMutation(
              mutationObserverIdentity(task),
              dxmt9::resources::mutation_observer::CompletionDisposition::Failed);
        }
        item.mutation.reset();
        queue_.markReplayDone();
        break;
      }
      if (auto* observer = device->mutationCompositionObserver.get()) {
        observer->settleMutation(
            mutationObserverIdentity(task),
            dxmt9::resources::mutation_observer::CompletionDisposition::Completed);
      }
      device->replayDrainLedger.publishMutationReplayed(task);
      item.mutation.reset();
      queue_.markReplayDone();
      continue;
    }
    auto& chunk = item.chunk;
    // Acquire once at the actual popped raw boundary and retain through its
    // ledger ACK. Nested replayRawChunk scopes alias this driver's same raw;
    // no transaction terminal is manufactured from invokeReplay's result.
    std::optional<ScopedRenderTapeRuntimeReplayV4> runtimeReplayV4;
    if (chunk.renderTapeCaptureToken || chunk.renderTapeEventOrdinal) {
      if (auto owner = acquireRenderTapeRuntimeIdentityV4(device)) {
        const auto captureUpper = device->dev().upperDevice();
        runtimeReplayV4.emplace(std::move(owner), ReplayTransactionRawIdentity{
            chunk.renderTapeCaptureToken, chunk.renderTapeEventOrdinal, chunk.replaySeq, chunk.recordCount},
            /*requireLedgerAck=*/true, captureUpper
                ? captureUpper->queue().acquireTapeRuntimeCapture()
                : render::TapeRuntimeCaptureLease{});
      }
    }
    // Completion-gap attribution is anchored to the worker's FIFO replay
    // interval. Start/end are paired even when replay throws or returns a
    // failure. The lifecycle controller owns the outstanding interval so a
    // Present emitted inside replay is classified at its real publish edge;
    // immutable record shape is handed to the lifecycle controller up front;
    // it is reported at replay end, or at an inline Present publish edge.
    auto upper = (device && device->iface) ? device->dev().upperDevice()
                                           : nullptr;
    auto* lifecycleQueue = upper ? &upper->queue() : nullptr;
    const bool observeCompletionGap =
        lifecycleQueue && dxmt9::perf::enabled() &&
        offloadReplayLifecycleObserverEnabled();
    const auto replayShape = observeCompletionGap
        ? summarizeReplayChunkRecordShape(chunk)
        : std::optional<dxmt9::core::metalqueue::NoEnqueueCommitChunkRecordShape>{};
    std::chrono::steady_clock::time_point replayStart{};
    if (observeCompletionGap) {
      lifecycleQueue->noteCommitChunkReplayStartForCompletionGap(
          replayShape ? &*replayShape : nullptr);
      replayStart = std::chrono::steady_clock::now();
    }
    int32_t hr = dxmt9::core::D3D_OK;
    const auto invokeReplay = [&]() -> int32_t {
      return replay_ ? replay_(device, chunk) : replayRawChunk(device, chunk);
    };
    const auto invokeTracedReplay = [&]() -> int32_t {
      if (!dxmt9::tracing::enabled()) return invokeReplay();
      auto traceScope = dxmt9::tracing::TraceScope(
          static_cast<uint8_t>(dxmt9::tracing::Category::Replay),
          static_cast<uint16_t>(dxmt9::tracing::EventId::ReplayDispatchBegin),
          static_cast<uint16_t>(dxmt9::tracing::EventId::ReplayDispatchEnd),
          0, chunk.replaySeq, dxmt9::tracing::owner_id(device),
          dxmt9::tracing::owner_id(&queue_));
      return invokeReplay();
    };
    try {
      if (dxmt9::core::querydiag::enabled()) {
        dxmt9::core::querydiag::ScopedReplayRawOrdinal rawOrdinalScope(
            chunk.replaySeq);
        hr = invokeTracedReplay();
      } else {
        hr = invokeTracedReplay();
      }
    } catch (const std::bad_alloc&) {
      hr = dxmt9::core::E_OUTOFMEMORY;
    } catch (...) {
      hr = dxmt9::core::D3DERR_INVALIDCALL;
    }
    std::uint64_t replayNanoseconds = 0;
    if (observeCompletionGap) {
      replayNanoseconds = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - replayStart)
              .count());
      lifecycleQueue->noteCommitChunkReplayEndForCompletionGap(
          replayNanoseconds, hr >= 0);
    }
    if (hr < 0) {
      // Fail-stop is visible before any completion notification. A producer
      // linearized after poison() observes the same terminal state under the
      // queue -> ledger admission order and cannot enqueue a doomed chunk.
      device->replayDrainLedger.publishFailure();
      failed_.store(true, std::memory_order_release);
      device->replayDrainLedger.poison();
      if (runtimeReplayV4) (void)runtimeReplayV4->acknowledge(false);
      if (chunk.renderTapeCaptureToken &&
          !device->renderTapeRuntimeV4Selected.load(std::memory_order_acquire))
        observeRenderTapeRuntimeReplaySettlementV3(device, chunk, false);
      queue_.stop();
      if (auto* observer = device->mutationCompositionObserver.get())
        observer->observeGlobalBarrier(
            dxmt9::resources::mutation_observer::BarrierReason::Failure);
      if (!replay_) {
        DXMT_ASSERT(false && "deferred commit replay failed");
      }
      if (failureHook_) {
        try {
          failureHook_(failureHookContext_);
        } catch (...) {
          // A test/diagnostic hook cannot interrupt terminal ownership
          // settlement for the failed chunk or its queued successors.
        }
      }
      // Release-build safety net: abort any app thread waiting on an ordinal
      // this now-dead worker can never retire. Native failure-injection tests
      // construct a device without a provider interface, hence the null guard.
      if (device->iface) {
        if (auto upper = device->dev().upperDevice()) {
          upper->abortPresentOrdinalWaits();
        }
      }
      chunk.bufferSnapshots.clear();
      releaseRetainedWrappers(chunk);
      queue_.markReplayDone();
      break;
    }
    if (auto* observer = device->mutationCompositionObserver.get()) {
      // A chunk's captured backing/revision is the same identity consumed by
      // Render Tape replay. Mark use only after replay succeeds so a failed
      // chunk cannot falsely discharge a dead-generation observation.
      for (const auto& snapshot : chunk.bufferSnapshots) {
        const auto identity =
            dxmt9::resources::mutation_observer::ResourceMutationIdentity{
                .resource = snapshot.buffer.value,
                .backingGeneration = snapshot.snapshot.contentRevision != 0u
                                         ? snapshot.snapshot.contentRevision
                                         : 1u,
                .sourceOrdinal = chunk.replaySeq};
        observer->observeUse(
            identity,
            dxmt9::resources::mutation_observer::ObserverKind::GpuUse);
      }
      // Legacy/unsupported capture lanes still expose the canonical handle
      // set, but no immutable backing snapshot. Bind their use to the newest
      // observed generation for that logical resource; this keeps the
      // observer conservative without changing replay or fabricating a
      // concrete backing identity that Render Tape did not capture.
      if (chunk.bufferSnapshots.empty()) {
        for (const auto& entry : chunk.resourceEntries) {
          if (entry.kind != dxmt9::core::ChunkHandleKind::Buffer) continue;
          observer->observeUseForResource(
              entry.handle.value, chunk.replaySeq,
              dxmt9::resources::mutation_observer::ObserverKind::GpuUse);
        }
      }
    }
    device->replayDrainLedger.publishReplayed(chunk);
    if (runtimeReplayV4) (void)runtimeReplayV4->acknowledge(!device->replayDrainLedger.terminal());
    if (chunk.renderTapeCaptureToken &&
        !device->renderTapeRuntimeV4Selected.load(std::memory_order_acquire))
      observeRenderTapeRuntimeReplaySettlementV3(device, chunk, true);
    // Raw-entry backing leases are needed only until replay has consumed the
    // immutable table. Release them before the worker can idle on its next pop;
    // GPU reuse is protected from here by the normal per-draw seqId marks.
    chunk.bufferSnapshots.clear();
    // Raw entries hold wrapper references, and each wrapper shares ownership
    // of its core-buffer-identity ledger target. Publish completion before
    // releasing those references.
    releaseRetainedWrappers(chunk);
    queue_.markReplayDone();
  }
  // Drain epilogue: release retention for any items left queued when the loop
  // above exited. Reached either via a fail-stop `break` (the remaining queued
  // items were never popped, so their retained wrappers / core-buffer
  // retentions would otherwise leak) or via a normal stop()-with-empty-queue
  // exit (a no-op drain, since pop() keeps returning queued items after stop()
  // -- only returning false once stopped *and* empty, or blocked behind an
  // unresolved reservation -- so the loop above already consumed everything in
  // that case). Single-threaded: this is still the worker thread itself, and no
  // other thread calls pop()/markReplayDone() on this queue.
  std::vector<ReplayQueueItem> drained;
  queue_.drainRemaining(drained);
  releaseDrainedQueueItems(drained, device->mutationCompositionObserver.get());
}

// Per-call-site attribution for the drain fence
// (DXMT9_PERF_DRAIN_FENCE_SITES). The aggregate counters say the producer
// blocks ~10.6 times per present for ~2.2ms total on GT2, but not which of the
// ~85 bridge entry points is doing it, which is what decides whether the fence
// can be narrowed. Recorded only when a drain actually blocks, so the cost is
// ~10 table probes per present, not one per bridge call.
//
// Buckets on the `site` POINTER, not its content: every caller passes a string
// literal, so identity comparison is exact and costs one compare. A site that
// overflows the table is folded into an overflow row rather than silently
// dropped -- a missing row would read as "this call never blocks".
namespace {

constexpr std::size_t kDrainSiteSlots = 48;

struct DrainSiteTable {
  std::mutex mutex;
  const char* names[kDrainSiteSlots]{};
  std::uint64_t counts[kDrainSiteSlots]{};
  std::uint64_t nanos[kDrainSiteSlots]{};
  std::size_t used = 0;
  std::uint64_t overflowCount = 0;
  std::uint64_t overflowNanos = 0;
};

DrainSiteTable& drainSiteTable() {
  static DrainSiteTable table;
  return table;
}

bool drainSiteAttributionEnabled() {
  static const bool enabled = [] {
    const char* env = std::getenv("DXMT9_PERF_DRAIN_FENCE_SITES");
    return env && env[0] != '\0' && env[0] != '0';
  }();
  return enabled;
}

// Class histogram of the locks that actually blocked. Flags and pool follow the
// same encoding the d3d9_buffer_lock_* counters use (pool 0=DEFAULT, 1=MANAGED,
// 2=SYSTEMMEM, 3=SCRATCH), so the blocked subset can be compared directly
// against the all-locks population without a second convention.
constexpr std::uint32_t kD3DLockReadOnly = 0x00000010u;
constexpr std::uint32_t kD3DLockNoOverwrite = 0x00001000u;
constexpr std::uint32_t kD3DLockDiscard = 0x00002000u;

struct BlockedLockClasses {
  std::mutex mutex;
  std::uint64_t readOnly = 0;
  std::uint64_t discard = 0;
  std::uint64_t noOverwrite = 0;
  std::uint64_t plain = 0;
  std::uint64_t pool[4]{};
  std::uint64_t poolOther = 0;
  std::uint64_t readOnlyNs = 0;
  std::uint64_t discardNs = 0;
  std::uint64_t noOverwriteNs = 0;
  std::uint64_t plainNs = 0;
};

struct DrainFenceModes {
  std::mutex mutex;
  std::uint64_t globalWait = 0;
  std::uint64_t scopedWait = 0;
  std::uint64_t scopedClear = 0;
  std::uint64_t scopedUnrelated = 0;
  std::uint64_t bypassDiscard = 0;
  std::uint64_t bypassNoOverwrite = 0;
  std::uint64_t terminal = 0;
  std::uint64_t globalWaitNs = 0;
  std::uint64_t scopedWaitNs = 0;
};

enum class DrainFenceMode {
  GlobalWait,
  ScopedWait,
  ScopedClear,
  ScopedUnrelated,
  BypassDiscard,
  BypassNoOverwrite,
  Terminal,
};

DrainFenceModes& drainFenceModes() {
  static DrainFenceModes modes;
  return modes;
}

void noteDrainFenceMode(DrainFenceMode mode,
                        std::uint64_t nanoseconds = 0) {
  if (!drainSiteAttributionEnabled()) {
    return;
  }
  auto& modes = drainFenceModes();
  std::lock_guard lock(modes.mutex);
  switch (mode) {
  case DrainFenceMode::GlobalWait:
    ++modes.globalWait;
    modes.globalWaitNs += nanoseconds;
    break;
  case DrainFenceMode::ScopedWait:
    ++modes.scopedWait;
    modes.scopedWaitNs += nanoseconds;
    break;
  case DrainFenceMode::ScopedClear:
    ++modes.scopedClear;
    break;
  case DrainFenceMode::ScopedUnrelated:
    ++modes.scopedUnrelated;
    break;
  case DrainFenceMode::BypassDiscard:
    ++modes.bypassDiscard;
    break;
  case DrainFenceMode::BypassNoOverwrite:
    ++modes.bypassNoOverwrite;
    break;
  case DrainFenceMode::Terminal:
    ++modes.terminal;
    break;
  }
}

BlockedLockClasses& blockedLockClasses() {
  static BlockedLockClasses classes;
  return classes;
}

void noteBlockedLockClass(std::uint32_t flags, std::uint32_t pool,
                          std::uint64_t nanoseconds) {
  auto& c = blockedLockClasses();
  std::lock_guard lock(c.mutex);
  const bool discard = (flags & kD3DLockDiscard) != 0;
  const bool noOverwrite = (flags & kD3DLockNoOverwrite) != 0;
  if ((flags & kD3DLockReadOnly) != 0) { ++c.readOnly; c.readOnlyNs += nanoseconds; }
  if (discard) { ++c.discard; c.discardNs += nanoseconds; }
  if (noOverwrite) { ++c.noOverwrite; c.noOverwriteNs += nanoseconds; }
  if (!discard && !noOverwrite) { ++c.plain; c.plainNs += nanoseconds; }
  if (pool < 4u) ++c.pool[pool]; else ++c.poolOther;
}

void noteDrainSite(const char* site, std::uint64_t nanoseconds) {
  auto& t = drainSiteTable();
  std::lock_guard lock(t.mutex);
  for (std::size_t i = 0; i < t.used; ++i) {
    if (t.names[i] == site) {
      ++t.counts[i];
      t.nanos[i] += nanoseconds;
      return;
    }
  }
  if (t.used < kDrainSiteSlots) {
    t.names[t.used] = site;
    t.counts[t.used] = 1;
    t.nanos[t.used] = nanoseconds;
    ++t.used;
    return;
  }
  ++t.overflowCount;
  t.overflowNanos += nanoseconds;
}

}  // namespace

void logDrainFenceSites(std::uint64_t presents) {
  if (!drainSiteAttributionEnabled()) {
    return;
  }
  auto& t = drainSiteTable();
  std::lock_guard lock(t.mutex);
  const double p = presents ? static_cast<double>(presents) : 1.0;
  for (std::size_t i = 0; i < t.used; ++i) {
    dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-drain-site",
                      "site=%s waits=%llu waits_per_present=%.3f "
                      "ms_total=%.3f ms_per_present=%.4f us_per_wait=%.1f",
                      t.names[i] ? t.names[i] : "untagged",
                      static_cast<unsigned long long>(t.counts[i]),
                      static_cast<double>(t.counts[i]) / p,
                      static_cast<double>(t.nanos[i]) / 1.0e6,
                      static_cast<double>(t.nanos[i]) / 1.0e6 / p,
                      t.counts[i] ? static_cast<double>(t.nanos[i]) /
                                        static_cast<double>(t.counts[i]) / 1.0e3
                                  : 0.0);
  }
  {
    auto& modes = drainFenceModes();
    std::lock_guard lock(modes.mutex);
    if (modes.globalWait || modes.scopedWait || modes.scopedClear ||
        modes.scopedUnrelated || modes.bypassDiscard ||
        modes.bypassNoOverwrite || modes.terminal) {
      dxmt9::util::logf(
          dxmt9::util::LogLevel::Info, "dxmt9-drain-site",
          "fence_mode global_wait=%llu/%.3fms scoped_wait=%llu/%.3fms "
          "scoped_clear=%llu scoped_unrelated=%llu bypass_discard=%llu "
          "bypass_nooverwrite=%llu terminal=%llu",
          static_cast<unsigned long long>(modes.globalWait),
          modes.globalWaitNs / 1.0e6,
          static_cast<unsigned long long>(modes.scopedWait),
          modes.scopedWaitNs / 1.0e6,
          static_cast<unsigned long long>(modes.scopedClear),
          static_cast<unsigned long long>(modes.scopedUnrelated),
          static_cast<unsigned long long>(modes.bypassDiscard),
          static_cast<unsigned long long>(modes.bypassNoOverwrite),
          static_cast<unsigned long long>(modes.terminal));
    }
  }
  {
    auto& c = blockedLockClasses();
    std::lock_guard lock(c.mutex);
    if (c.readOnly || c.discard || c.noOverwrite || c.plain) {
      dxmt9::util::logf(
          dxmt9::util::LogLevel::Info, "dxmt9-drain-site",
          "blocked_lock_class readonly=%llu/%.3fms discard=%llu/%.3fms "
          "nooverwrite=%llu/%.3fms plain=%llu/%.3fms "
          "pool_default=%llu pool_managed=%llu pool_sysmem=%llu "
          "pool_scratch=%llu pool_other=%llu",
          static_cast<unsigned long long>(c.readOnly), c.readOnlyNs / 1.0e6,
          static_cast<unsigned long long>(c.discard), c.discardNs / 1.0e6,
          static_cast<unsigned long long>(c.noOverwrite), c.noOverwriteNs / 1.0e6,
          static_cast<unsigned long long>(c.plain), c.plainNs / 1.0e6,
          static_cast<unsigned long long>(c.pool[0]),
          static_cast<unsigned long long>(c.pool[1]),
          static_cast<unsigned long long>(c.pool[2]),
          static_cast<unsigned long long>(c.pool[3]),
          static_cast<unsigned long long>(c.poolOther));
    }
  }
  if (t.overflowCount) {
    dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-drain-site",
                      "site=<overflow> waits=%llu ms_total=%.3f "
                      "(raise kDrainSiteSlots)",
                      static_cast<unsigned long long>(t.overflowCount),
                      static_cast<double>(t.overflowNanos) / 1.0e6);
  }
}

bool drainDeferredReplay(D9CDevice* d, const char* site) {
  if (!d) {
    return true;
  }
  if (d->directWireEnabled) {
    const auto upper = d->dev().upperDevice();
    return upper && upper->drainDirectEncodeQueue();
  }
  if (d->replayDrainLedger.terminal()) {
    noteDrainFenceMode(DrainFenceMode::Terminal);
    return false;
  }
  if (!d->replayOffload) {
    return true;
  }
  auto& queue = d->replayOffload->queue();
  if (queue.depth() == 0) {
    return !queue.stopped() && !d->replayOffload->failed();
  }
  dxmt9::perf::countOffloadDrainFenceWait();
  const bool schedulingObservabilityEnabled =
      replayOffloadObservabilityEnabled();
  if (schedulingObservabilityEnabled) {
    dxmt9::perf::enterOffloadDrainWait();
  }
  const auto waitStart = std::chrono::steady_clock::now();
  queue.waitDrained();
  if (schedulingObservabilityEnabled) {
    dxmt9::perf::exitOffloadDrainWait();
  }
  const auto elapsed = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - waitStart).count());
  dxmt9::perf::countOffloadDrainFenceCpuTime(elapsed);
  noteDrainFenceMode(DrainFenceMode::GlobalWait, elapsed);
  if (drainSiteAttributionEnabled()) {
    noteDrainSite(site, elapsed);
  }
  const bool caughtUp = !queue.stopped() &&
                        !d->replayOffload->failed() &&
                        !d->replayDrainLedger.terminal();
  if (!caughtUp) {
    noteDrainFenceMode(DrainFenceMode::Terminal);
  }
  return caughtUp;
}

bool replayTerminal(D9CDevice* d) noexcept {
  if (d && d->directWireEnabled) {
    const auto upper = d->dev().upperDevice();
    if (!upper || !upper->directEncodeQueue()) return true;
    const auto progress = upper->directEncodeQueue()->progress();
    return progress.stopped || progress.failStop || d->replayDrainLedger.terminal();
  }
  return d && d->replayDrainLedger.terminal();
}

bool replayTerminal(D9CBuffer* b) noexcept {
  return replayTerminal(b ? b->device : nullptr);
}

bool replayTerminal(D9CSwapChain* s) noexcept {
  return replayTerminal(s ? s->owner : nullptr);
}

bool replayTerminal(D9CTexture* t) noexcept {
  return replayTerminal(t ? t->device : nullptr);
}

bool replayTerminal(D9CSurface* s) noexcept {
  return replayTerminal(s ? s->device : nullptr);
}

bool replayTerminal(D9CShader* s) noexcept {
  return replayTerminal(s ? s->device : nullptr);
}

bool replayTerminal(D9CVertexDecl* d) noexcept {
  return replayTerminal(d ? d->device : nullptr);
}

bool replayTerminal(D9CQuery* q) noexcept {
  return replayTerminal(q ? q->device : nullptr);
}

bool bufferLockClassBypassesReplay(const D9CBufferDesc& desc,
                                   std::uint32_t lockFlags,
                                   bool dynamicRenameEnabled) noexcept {
  constexpr std::uint32_t kD3DUsageDynamic = 0x00000200u;
  constexpr std::uint32_t kD3DPoolDefault = 0u;
  const bool noOverwrite = (lockFlags & kD3DLockNoOverwrite) != 0u;
  const bool validRename = dynamicRenameEnabled &&
      (lockFlags & kD3DLockDiscard) != 0u &&
      desc.pool == kD3DPoolDefault &&
      (desc.usage & kD3DUsageDynamic) != 0u;
  return noOverwrite || validRename;
}

bool drainDeferredReplayForBufferLock(D9CBuffer* b,
                                      std::uint32_t lockFlags) {
  if (b && b->device && b->device->directWireEnabled)
    return drainDeferredReplay(b->device, "direct-buffer-lock");
  if (!b || !b->device) {
    return true;
  }
  auto& ledger = b->device->replayDrainLedger;
  if (ledger.terminal()) {
    noteDrainFenceMode(DrainFenceMode::Terminal);
    drainDeferredReplay(b->device, "dxmt9c_buffer_lock_fallback");
    return false;
  }
  const auto upper = b->device->dev().upperDevice();
  const bool noOverwrite = (lockFlags & kD3DLockNoOverwrite) != 0u;
  const bool noWaitClass = bufferLockClassBypassesReplay(
      b->desc, lockFlags,
      upper && upper->dynamicBufferRenameEnabled());
  if (noWaitClass) {
    noteDrainFenceMode(noOverwrite ? DrainFenceMode::BypassNoOverwrite
                                   : DrainFenceMode::BypassDiscard);
    return true;
  }
  if (!ledger.pending(*b->replayDrainTarget)) {
    const bool unrelatedWork =
        b->device->replayOffload &&
        b->device->replayOffload->queue().depth() != 0u;
    noteDrainFenceMode(unrelatedWork ? DrainFenceMode::ScopedUnrelated
                                     : DrainFenceMode::ScopedClear);
    return true;
  }
  dxmt9::perf::countOffloadDrainFenceWait();
  const auto waitStart = std::chrono::steady_clock::now();
  const auto result = [&] {
    if (dxmt9::waittrace::enabled()) {
      dxmt9::waittrace::ContextScope scope({0, dxmt9::waittrace::Site::BufferLock});
      return ledger.wait(*b->replayDrainTarget);
    }
    return ledger.wait(*b->replayDrainTarget);
  }();
  const auto elapsed = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - waitStart).count());
  dxmt9::perf::countOffloadDrainFenceCpuTime(elapsed);
  noteDrainFenceMode(DrainFenceMode::ScopedWait, elapsed);
  if (drainSiteAttributionEnabled()) {
    noteDrainSite("dxmt9c_buffer_lock", elapsed);
    noteBlockedLockClass(lockFlags, b->desc.pool, elapsed);
  }
  if (result != ReplayDrainResult::CaughtUp) {
    noteDrainFenceMode(DrainFenceMode::Terminal);
    drainDeferredReplay(b->device, "dxmt9c_buffer_lock_fallback");
    return false;
  }
  return true;
}

bool managedMutationOffloadEnabled() noexcept {
  // Engine default ON since 2026-08-25: the R-BACK-44.8 gates passed (GT2
  // matched A/B +4.6% harmonic with exact mechanism conservation and zero
  // GPU errors, GT1/GT3/SFIV visual anchors, conserved CB/pass locality,
  // D3D9 conformance with the mode on). Explicit "0" selects the
  // byte-identical synchronous-upload rollback lane; admission still
  // requires the commit-replay offload worker to be active.
  static const bool enabled = [] {
    const char* value = std::getenv("DXMT9_MANAGED_MUTATION_OFFLOAD");
    if (!value || value[0] == '\0') {
      return true;
    }
    return !(value[0] == '0' && value[1] == '\0');
  }();
  return enabled;
}

bool admitsManagedMutationOffload(D9CBuffer* b) noexcept {
  // The mode conjunct is hoisted so the default path costs one cached bool and
  // never probes the buffer arena. The shared predicate below still evaluates
  // it, so the two spellings cannot drift.
  if (!managedMutationOffloadEnabled()) {
    return false;
  }
  if (!b || !b->obj || !b->device || !b->lastLockSucceeded) {
    return false;
  }
  // The core lock must still be open: the staged span is read out of the core
  // `storage_` using the LIVE lock extent, and lock-state clearing on every
  // layer is what R-BACK-44.2 defers until the task is committed.
  if (!b->obj->locked()) {
    return false;
  }
  const auto& upper = b->obj->backend();
  if (!upper) {
    return false;
  }
  auto* worker = b->device->replayOffload.get();
  const bool directActive = b->device->directWireEnabled &&
      upper->directEncodeQueue() && !upper->directEncodeQueue()->progress().stopped &&
      !upper->directEncodeQueue()->progress().failStop;
  const bool offloadReplayActive = directActive || (
      offloadCommitReplayEnabled() && worker != nullptr && !worker->failed() &&
      !worker->queue().stopped() && !b->device->replayDrainLedger.terminal());
  if (!offloadReplayActive) {
    return false;
  }
  return dxmt9::resources::mutation_offload::admitsManagedMutationOffload(
      managedMutationOffloadEnabled(), offloadReplayActive, b->desc.pool,
      b->lastLockFlags, upper->bufferHasVersionedBacking(b->obj->handle()));
}

int32_t applyStateBlockObject(
    D9CDevice* d,
    const std::shared_ptr<dxmt9::core::StateBlock>& stateBlock) {
  if (!d || !stateBlock) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  stateBlock->apply(d->dev());
  if (auto upper = d->dev().upperDevice()) {
    upper->queue().markPendingDirtyAll();
  }
  return dxmt9::core::D3D_OK;
}

int32_t applyStateBlockApplyTask(D9CDevice* d, StateBlockApplyTask& task) {
  return applyStateBlockObject(d, task.stateBlock);
}

int32_t enqueueStateBlockApply(D9CStateBlock* stateBlock) noexcept {
  if (!stateBlock || !stateBlock->device ||
      !stateBlock->obj || stateBlock->device->stateBlockRecording) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  D9CDevice* device = stateBlock->device;
  const auto directApply = [&]() noexcept {
    try {
      return applyStateBlockObject(device, stateBlock->obj);
    } catch (...) {
      // An entered direct apply with unknown effect must poison the same way
      // as an asynchronous worker failure; never let the noexcept bridge
      // terminate the process.
      device->replayDrainLedger.poison();
      return dxmt9::core::D3DERR_DEVICELOST;
    }
  };
  if (!offloadCommitReplayEnabled()) {
    return directApply();
  }
  if (device->replayDrainLedger.terminal()) {
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  const auto synchronousFallback = [&]() noexcept {
    try {
      if (!drainDeferredReplay(device, "dxmt9c_stateblock_apply_fallback")) {
        return dxmt9::core::D3DERR_DEVICELOST;
      }
      return directApply();
    } catch (...) {
      // StateBlock::apply may allocate while materializing a large snapshot.
      // An entered but throwing apply has unknown effect, so preserve the
      // fail-stop contract rather than allowing a noexcept bridge to terminate.
      device->replayDrainLedger.poison();
      return dxmt9::core::D3DERR_DEVICELOST;
    }
  };
  if (device->directWireEnabled) return synchronousFallback();
  try {
    if (!device->replayOffload) {
      auto worker = std::make_unique<ReplayOffloadWorker>();
      if (!worker->start(device)) {
        return synchronousFallback();
      }
      device->replayOffload = std::move(worker);
    }
    if (device->replayOffload->failed() ||
        device->replayOffload->queue().stopped()) {
      return dxmt9::core::D3DERR_DEVICELOST;
    }
    auto task = std::make_unique<StateBlockApplyTask>();
    task->stateBlock = stateBlock->obj;
    const auto disposition = device->replayOffload->queue().pushStateBlockApply(
        task, &device->replayDrainLedger);
    if (disposition == ReplayQueuePushDisposition::Accepted) {
      return dxmt9::core::D3D_OK;
    }
    if (disposition == ReplayQueuePushDisposition::EffectUnknown) {
      device->replayDrainLedger.poison();
      return dxmt9::core::D3DERR_DEVICELOST;
    }
    // No queue item was adopted. A bounded allocation/admission failure can
    // preserve the old synchronous semantics after prior FIFO work catches
    // up; a terminal queue cannot safely execute against a missing prefix.
    if (device->replayDrainLedger.terminal() ||
        device->replayOffload->failed() ||
        device->replayOffload->queue().stopped()) {
      return dxmt9::core::D3DERR_DEVICELOST;
    }
    return synchronousFallback();
  } catch (const std::bad_alloc&) {
    return synchronousFallback();
  } catch (...) {
    device->replayDrainLedger.poison();
    return dxmt9::core::D3DERR_DEVICELOST;
  }
}

int32_t applyBufferMutationTask(D9CDevice* d, BufferMutationTask& task) {
  if (!d || !task.coreBuffer || !task.lease.valid) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto& upper = task.coreBuffer->backend();
  if (!upper) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto start = std::chrono::steady_clock::now();
  const auto result = upper->applyManagedBufferMutation(
      task.coreBuffer->handle(), task.lease, task.lockedOffset,
      std::span<const std::uint8_t>(task.stagedBytes));
  if (!result.applied) {
    // The lease named a concrete ring entry; if it no longer names the same
    // allocation the staged bytes have nowhere correct to land, so this is a
    // fail-stop rather than a skip (R-BACK-44.7).
    DXMT_ASSERT(false && "leased buffer mutation backing no longer matches");
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  dxmt9::perf::countOffloadBufferMutationApplied(
      static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - start).count()),
      result.copyForwardBytes, result.patchBytes);
  return dxmt9::core::D3D_OK;
}

BufferMutationOffloadResult offloadManagedBufferMutation(
    D9CBuffer* b, std::uint64_t wow64WritebackNs) noexcept {
  if (b && b->obj && b->device && b->device->directWireEnabled) {
    const auto upper = b->obj->backend();
    if (!upper || !upper->directEncodeQueue()) return BufferMutationOffloadResult::NotAdmitted;
    try {
      auto owner = std::make_unique<BufferMutationTask>();
      owner->coreBuffer = b->obj;
      const auto bytes = b->obj->bytes();
      const auto offset = std::min<std::size_t>(b->obj->lockedOffset(), bytes.size());
      const auto length = std::min<std::size_t>(b->obj->lockedSize(), bytes.size() - offset);
      owner->lockedOffset = offset;
      if (length == 0 || length > dxmt9::direct_wire::DirectEncodeQueue::kDefaultMaxBytes)
        return BufferMutationOffloadResult::NotAdmitted;
      dxmt9::direct_wire::DirectManagedMutationTask task;
      task.buffer = b->obj->handle();
      task.offset = offset;
      task.size = length;
      task.stagedBytes.resize(length);
      std::memcpy(task.stagedBytes.data(), bytes.data() + offset, length);
      task.applyCtx = owner.get();
      task.applyFn = [](void* ctx, const dxmt9::direct_wire::DirectManagedMutationTask& direct) noexcept {
        auto* mutation = static_cast<BufferMutationTask*>(ctx);
        const auto runtime = mutation->coreBuffer->backend();
        return runtime && runtime->applyManagedBufferMutation(
            mutation->coreBuffer->handle(), mutation->lease, mutation->lockedOffset,
            std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(direct.stagedBytes.data()),
                direct.stagedBytes.size())).applied;
      };
      owner->lease = upper->rotateManagedBufferForMutation(b->obj->handle());
      if (!owner->lease.valid) return BufferMutationOffloadResult::RejectedPreEffect;
      task.residencyLease = dxmt9::direct_wire::DirectWireOwner(owner.release(),
          [](void* ctx) noexcept { delete static_cast<BufferMutationTask*>(ctx); });
      if (!upper->directEncodeQueue()->enqueueManagedMutation(std::move(task), true)) {
        b->device->replayDrainLedger.poison();
        upper->directEncodeQueue()->enterFailStop();
        // The caller's conservative fallback drain observes fail-stop and
        // returns DEVICELOST without copying or claiming a successful unlock.
        return BufferMutationOffloadResult::NotAdmitted;
      }
      return BufferMutationOffloadResult::Committed;
    } catch (...) { return BufferMutationOffloadResult::RejectedPreEffect; }
  }
  if (!b || !b->obj || !b->device || !b->device->replayOffload) {
    return BufferMutationOffloadResult::NotAdmitted;
  }
  const auto& upper = b->obj->backend();
  if (!upper) {
    return BufferMutationOffloadResult::NotAdmitted;
  }
  auto& queue = b->device->replayOffload->queue();
  auto& ledger = b->device->replayDrainLedger;

  // The exact dirty span, clamped to what both the core storage and the pool
  // record can actually hold. `storage_.size()` is never below `desc.size` for
  // a Managed buffer (constructed at that size; `lock` only ever grows it), so
  // in practice this clamps nothing — it exists so a malformed extent becomes a
  // shorter patch rather than an out-of-bounds read.
  const auto storage = b->obj->bytes();
  const auto logicalSize = static_cast<std::size_t>(b->obj->desc().size);
  const auto bounded = std::min(storage.size(), logicalSize);
  const auto offset =
      std::min(static_cast<std::size_t>(b->obj->lockedOffset()), bounded);
  const auto length = std::min(static_cast<std::size_t>(b->obj->lockedSize()),
                               bounded - offset);

  // Step 1: reserve first, so the FIFO ordinal is fixed before anything else
  // in this transaction happens, then stage into task-owned storage.
  const auto queueStart = std::chrono::steady_clock::now();
  const auto reservation = queue.reserveMutation(length, ledger);
  const auto queueNs = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - queueStart).count());
  if (!reservation.valid()) {
    dxmt9::perf::countD3D9BufferUnlockDeferredRejected();
    return BufferMutationOffloadResult::RejectedPreEffect;
  }
  const auto stageStart = std::chrono::steady_clock::now();
  std::unique_ptr<BufferMutationTask> task;
  try {
    task = std::make_unique<BufferMutationTask>();
    if (length != 0u) {
      auto* activeLedger = dxmt9::core::activeCopyMaterializationLedger(
          dxmt9::core::CopyMaterializationOwner::Unix);
      std::optional<dxmt9::core::CopyMaterializationEvent> stagingCopy;
      if (activeLedger) {
        stagingCopy.emplace(
            activeLedger,
            dxmt9::core::CopyMaterializationClass::MutationStaging, length);
      }
      task->stagedBytes.assign(storage.data() + offset,
                               storage.data() + offset + length);
      if (activeLedger) {
        activeLedger->recordMaterialization(
            dxmt9::core::CopyMaterializationClass::MutationStaging, length);
      }
    }
  } catch (...) {
    queue.releaseMutation(reservation);
    dxmt9::perf::countD3D9BufferUnlockDeferredRejected();
    return BufferMutationOffloadResult::RejectedPreEffect;
  }
  // R-BACK-44.2a's record lease: retaining the core buffer is what keeps the
  // pool record un-destroyed until the task is applied or discarded. Taken
  // here, in step 1, alongside the staging; the CONCRETE ring-entry lease can
  // only be known once step 2 has chosen the entry.
  task->coreBuffer = b->obj;
  task->ledgerTarget = b->replayDrainTarget;
  task->bufferHandle = b->obj->handle().value;
  task->lockedOffset = offset;
  const auto stageNs = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - stageStart).count());

  // Step 2: the logical rotation. All-or-nothing — an invalid lease means the
  // pool did not touch the record, so releasing the reservation restores the
  // pre-transaction state exactly.
  const auto rotateStart = std::chrono::steady_clock::now();
  task->lease = upper->rotateManagedBufferForMutation(b->obj->handle());
  const auto rotateNs = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - rotateStart).count());
  if (!task->lease.valid) {
    queue.releaseMutation(reservation);
    dxmt9::perf::countD3D9BufferUnlockDeferredRejected();
    return BufferMutationOffloadResult::RejectedPreEffect;
  }

  // Step 3: infallible commit at the reserved position + ledger publication.
  const auto stagedBytes =
      static_cast<std::uint64_t>(task->stagedBytes.size());
  auto* observer = b->device
      ? b->device->mutationCompositionObserver.get()
      : nullptr;
  std::uint64_t observerResource = 0u;
  std::uint64_t observerGeneration = 0u;
  std::uint64_t observerOrdinal = 0u;
  std::uint64_t observerOffset = 0u;
  if (observer) {
    observerResource = task->bufferHandle;
    observerGeneration = task->lease.contentRevision;
    observerOrdinal = reservation.replaySeq;
    observerOffset = task->lockedOffset;
  }
  const bool committed = queue.commitMutation(reservation, std::move(task), ledger);
  if (!committed) {
    // Only reachable when a teardown drain cleared the queue after this
    // reservation was taken; the task is dropped on the same terms every other
    // pending task on that path is (R-BACK-44.7).
    dxmt9::perf::countOffloadBufferMutationDiscarded();
  } else if (observer) {
    // Observation is deliberately after the infallible publish. A rejected
    // reservation or teardown discard is not a successful Unlock mutation.
    (void)observer->recordMutation({
        .identity =
            dxmt9::resources::mutation_observer::ResourceMutationIdentity{
                .resource = observerResource,
                .backingGeneration = observerGeneration,
                .sourceOrdinal = observerOrdinal},
        .sourceKind =
            dxmt9::resources::MutationSourceKind::DeferredMutation,
        .renderTapeIdentity =
            dxmt9::resources::mutation_observer::RenderTapeIdentity{
                .kind = b->wireIdentity.kind,
                .generation = b->wireIdentity.generation,
                .objectId = b->wireIdentity.objectId},
        .disposition = dxmt9::resources::mutation_observer::Disposition::Plain,
        .byteOffset = observerOffset,
        .byteSize = stagedBytes,
        .timing = dxmt9::resources::mutation_observer::MutationTiming{
            .wow64WritebackNs = wow64WritebackNs,
            .queueLockNs = queueNs,
            .backingRotationNs = rotateNs,
            .shadowCopyNs = stageNs},
        .successful = true,
        .completion = dxmt9::resources::mutation_observer::CompletionDisposition::Pending,
    });
  }
  dxmt9::perf::countD3D9BufferUnlockDeferred(stagedBytes, stageNs, rotateNs);
  return BufferMutationOffloadResult::Committed;
}

bool drainDeferredReplayForBufferUnlock(D9CBuffer* b) {
  if (b && b->device && b->device->directWireEnabled) {
    b->mutationOffloadPlanned = admitsManagedMutationOffload(b);
    return b->mutationOffloadPlanned || drainDeferredReplay(b->device, "direct-buffer-unlock");
  }
  if (!b || !b->device) {
    return true;
  }
  auto& ledger = b->device->replayDrainLedger;
  if (ledger.terminal()) {
    b->mutationOffloadPlanned = false;
    noteDrainFenceMode(DrainFenceMode::Terminal);
    drainDeferredReplay(b->device, "dxmt9c_buffer_unlock_fallback");
    return false;
  }
  // R-BACK-2.51(d)(iv) / R-BACK-44.5: a Managed plain writable unlock in
  // offload mode substitutes ordered FIFO-mutation admission for the
  // pre-mutation wait. The decision is taken ONCE, here, and handed to the
  // provider entry through the wrapper, so the fence and the unlock body can
  // never disagree about which path this call is on.
  b->mutationOffloadPlanned = admitsManagedMutationOffload(b);
  if (b->mutationOffloadPlanned) {
    return true;
  }
  const bool noOverwrite =
      (b->lastLockFlags & kD3DLockNoOverwrite) != 0u;
  const auto upper = b->device->dev().upperDevice();
  const bool noWaitClass =
      b->lastLockSucceeded && bufferLockClassBypassesReplay(
          b->desc, b->lastLockFlags,
          upper && upper->dynamicBufferRenameEnabled());
  // In offload mode the class bypass is additionally conditional on this
  // buffer having no pending target work — but ONLY for Managed-pool
  // buffers. A Managed NOOVERWRITE unlock takes the bypass unconditionally
  // today and then performs a FULL synchronous upload (`exactNoOverwrite`
  // requires DEFAULT), which would race a queued mutation task and lose.
  // Mutation tasks exist only for Managed buffers (admission requires the
  // Managed pool), so a Default-pool NOOVERWRITE unlock keeps its
  // unconditional bypass: its target's pending window reflects chunk work
  // only, which the range upload never raced. The first cut of this probe
  // omitted the pool check and turned ~30k/run Default NOOVERWRITE bypasses
  // into ~1ms waits (GT2 `+2.30ms/present` at `dxmt9c_buffer_unlock`,
  // measured 2026-08-25). The probe stays mode-gated, so the rollback path
  // is byte-identical.
  constexpr std::uint32_t kD3DPoolManaged = 1u;
  const bool managedMutationHazard =
      b->desc.pool == kD3DPoolManaged &&
      managedMutationOffloadEnabled() &&
      ledger.pending(*b->replayDrainTarget);
  if (noWaitClass && !managedMutationHazard) {
    noteDrainFenceMode(noOverwrite ? DrainFenceMode::BypassNoOverwrite
                                   : DrainFenceMode::BypassDiscard);
    return true;
  }
  if (!ledger.pending(*b->replayDrainTarget)) {
    const bool unrelatedWork =
        b->device->replayOffload &&
        b->device->replayOffload->queue().depth() != 0u;
    noteDrainFenceMode(unrelatedWork ? DrainFenceMode::ScopedUnrelated
                                     : DrainFenceMode::ScopedClear);
    return true;
  }
  dxmt9::perf::countOffloadDrainFenceWait();
  const auto waitStart = std::chrono::steady_clock::now();
  const auto result = [&] {
    if (dxmt9::waittrace::enabled()) {
      dxmt9::waittrace::ContextScope scope({0, dxmt9::waittrace::Site::BufferUnlock});
      return ledger.wait(*b->replayDrainTarget);
    }
    return ledger.wait(*b->replayDrainTarget);
  }();
  const auto elapsed = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - waitStart).count());
  dxmt9::perf::countOffloadDrainFenceCpuTime(elapsed);
  noteDrainFenceMode(DrainFenceMode::ScopedWait, elapsed);
  if (drainSiteAttributionEnabled()) {
    noteDrainSite("dxmt9c_buffer_unlock", elapsed);
  }
  if (result != ReplayDrainResult::CaughtUp) {
    noteDrainFenceMode(DrainFenceMode::Terminal);
    drainDeferredReplay(b->device, "dxmt9c_buffer_unlock_fallback");
    return false;
  }
  return true;
}

bool drainDeferredReplay(D9CBuffer* b, const char* site) {
  if (!b) {
    return true;
  }
  return drainDeferredReplay(b->device, site);
}

bool drainDeferredReplay(D9CSwapChain* s, const char* site) {
  if (!s) {
    return true;
  }
  return drainDeferredReplay(s->owner, site);
}

bool drainDeferredReplay(D9CTexture* t, const char* site) {
  if (!t) {
    return true;
  }
  return drainDeferredReplay(t->device, site);
}

bool drainDeferredReplay(D9CSurface* s, const char* site) {
  if (!s) {
    return true;
  }
  return drainDeferredReplay(s->device, site);
}

bool drainDeferredReplay(D9CQuery* q, const char* site) {
  constexpr const char* kGetDataSite = "dxmt9c_query_get_data";
  const bool observe = query_drain_diag::enabled() && site &&
                       std::strcmp(site, kGetDataSite) == 0;
  if (!observe) return drainDeferredReplay(q ? q->device : nullptr, site);

  // The only query state sampled here is the immutable core identity. Current
  // issue/fence values are captured by core::querydiag::issue on its owning
  // thread and are never read from q across this drain boundary.
  const auto identity = q && q->obj ? q->obj->identity() : 0u;
  const auto beforeEnd =
      dxmt9::core::querydiag::ledger().endSnapshot(identity);
  query_drain_diag::QueueSnapshot beforeQueue{};
  if (q && q->device && q->device->replayOffload) {
    q->device->replayOffload->queue().visitDiagnostic(
        [&](const ReplayQueueDiagnosticSnapshot& snapshot) {
          beforeQueue = query_drain_diag::QueueSnapshot{
              snapshot.queuedCount, snapshot.frontOrdinal,
              snapshot.backOrdinal, snapshot.frontOrdinalKnown,
              snapshot.backOrdinalKnown, snapshot.frontPlaceholder,
              snapshot.backPlaceholder, snapshot.unknownOrdinal,
              snapshot.inFlight};
        });
  }
  const auto drainStart = query_drain_diag::nowNs();
  const bool drained = drainDeferredReplay(q ? q->device : nullptr, site);
  const auto drainEnd = query_drain_diag::nowNs();
  const auto afterEnd =
      dxmt9::core::querydiag::ledger().endSnapshot(identity);
  query_drain_diag::QueueSnapshot afterQueue{};
  if (q && q->device && q->device->replayOffload) {
    q->device->replayOffload->queue().visitDiagnostic(
        [&](const ReplayQueueDiagnosticSnapshot& snapshot) {
          afterQueue = query_drain_diag::QueueSnapshot{
              snapshot.queuedCount, snapshot.frontOrdinal,
              snapshot.backOrdinal, snapshot.frontOrdinalKnown,
              snapshot.backOrdinalKnown, snapshot.frontPlaceholder,
              snapshot.backPlaceholder, snapshot.unknownOrdinal,
              snapshot.inFlight};
        });
  }
  const auto* after = afterEnd ? &*afterEnd : nullptr;
  const bool queuedTailBeforeDrain = after && after->rawOrdinal != 0 &&
      query_drain_diag::queueHasTailAfter(beforeQueue, after->rawOrdinal);
  const bool queuedTailAfterDrainOnly = after && after->rawOrdinal != 0 &&
      !queuedTailBeforeDrain &&
      query_drain_diag::queueHasTailAfter(afterQueue, after->rawOrdinal);
  const bool unknownInflight = beforeQueue.inFlight || afterQueue.inFlight;
  query_drain_diag::ledger().record({
      identity,
      query_drain_diag::classifyRecords(
          identity, beforeEnd ? &*beforeEnd : nullptr,
          afterEnd ? &*afterEnd : nullptr, beforeQueue, afterQueue, drained),
      beforeEnd.value_or(query_drain_diag::EndRecord{}),
      afterEnd.value_or(query_drain_diag::EndRecord{}),
      beforeQueue,
      afterQueue,
      drainEnd >= drainStart ? drainEnd - drainStart : 0u,
      drained,
      queuedTailBeforeDrain,
      queuedTailAfterDrainOnly,
      unknownInflight});
  return drained;
}

bool drainDeferredReplay(D9CStateBlock* sb, const char* site) {
  if (!sb) {
    return true;
  }
  return drainDeferredReplay(sb->device, site);
}

}  // namespace dxmt9::d3d9
