#pragma once

#include "pe/state/d3d9_pe_light_bank.hpp"
#include "pe/recorder/d3d9_pe_command_prefix.hpp"
#include "pe/recorder/d3d9_pe_semantic_owner.hpp"
#include "pe/recorder/d3d9_pe_query_stall.hpp"
#include "pe/abi/d3d9_pe_shader_const_meta.hpp"
#include "pe/lifetime/d3d9_pe_st_binding_pin.hpp"
#include "wire/d3d9_uma_const_ring.hpp"
#include "wire/d3d9_shared_upload_ring.hpp"
#include "dxmt9/device_c.h"
#include "dxmt9/thread_safety.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <unordered_map>
#include <vector>

enum class PeSemanticStagingFamily : std::uint8_t {
  None,
  Cold,
  Draw,
  Constant,
  SparsePlan,
};

// Hot producers overwrite only the fields their family can publish.  The
// inactive fields are cleared when the family frontier changes, so a reused
// generic input cannot retain direct refs or variable spans from the prior
// family.  Same-family calls overwrite every active field and need no 844-byte
// aggregate construction/copy.
inline void stagePeSemanticDrawInput(dxmt9::d3d9::pe::PeSemanticRecordInput& staged,
                                     PeSemanticStagingFamily& family, bool& valid,
                                     dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                                     std::uint32_t recordType,
                                     const D9CCommandChunkWireDrawHeader& draw,
                                     const dxmt9::d3d9::pe::SparseStateInput& sparse) noexcept {
  valid = false;
  if (family != PeSemanticStagingFamily::Draw) {
    staged.setConst = {};
    staged.clear = {};
    staged.present = {};
    staged.stretchRect = {};
    staged.colorFill = {};
    staged.updateSurface = {};
    staged.queryIssue = {};
    staged.updateFlags = 0u;
    staged.reszFlags = 0u;
    staged.mipmapFlags = 0u;
    staged.surface0 = {};
    staged.surface1 = {};
    staged.texture0 = {};
    staged.texture1 = {};
    staged.buffer0 = {};
    staged.buffer1 = {};
    staged.shader0 = {};
    staged.shader1 = {};
    staged.declaration = {};
    staged.query = {};
    staged.constantBytes = {};
    staged.clearRects = {};
  }
  staged.producer = producer;
  staged.recordType = recordType;
  staged.recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  staged.sourceOrdinal = 0u;
  staged.recordOrdinal = 0u;
  staged.draw = draw;
  staged.sparse = sparse;
  family = PeSemanticStagingFamily::Draw;
  valid = true;
}

inline void stagePeSemanticConstantInput(dxmt9::d3d9::pe::PeSemanticConstantRecordInput& staged,
                                         PeSemanticStagingFamily& family, bool& valid,
                                         dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                                         std::uint32_t recordType,
                                         const D9CCommandChunkWireSetConst& setConst,
                                         std::span<const std::byte> constantBytes) noexcept {
  valid = false;
  staged.producer = producer;
  staged.recordType = recordType;
  staged.recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  staged.sourceOrdinal = 0u;
  staged.recordOrdinal = 0u;
  staged.setConst = setConst;
  staged.constantBytes = constantBytes;
  family = PeSemanticStagingFamily::Constant;
  valid = true;
}

// Generic staging remains available to cold/oracle fixtures whose full input
// envelope is itself the authority. Production constant arming selects the
// narrow overload above.
inline void stagePeSemanticConstantInput(dxmt9::d3d9::pe::PeSemanticRecordInput& staged,
                                         PeSemanticStagingFamily& family, bool& valid,
                                         dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                                         std::uint32_t recordType,
                                         const D9CCommandChunkWireSetConst& setConst,
                                         std::span<const std::byte> constantBytes) noexcept {
  valid = false;
  if (family != PeSemanticStagingFamily::Constant) {
    staged.draw = {};
    staged.clear = {};
    staged.present = {};
    staged.stretchRect = {};
    staged.colorFill = {};
    staged.updateSurface = {};
    staged.queryIssue = {};
    staged.updateFlags = 0u;
    staged.reszFlags = 0u;
    staged.mipmapFlags = 0u;
    staged.surface0 = {};
    staged.surface1 = {};
    staged.texture0 = {};
    staged.texture1 = {};
    staged.buffer0 = {};
    staged.buffer1 = {};
    staged.shader0 = {};
    staged.shader1 = {};
    staged.declaration = {};
    staged.query = {};
    staged.sparse = {};
    staged.clearRects = {};
  }
  staged.producer = producer;
  staged.recordType = recordType;
  staged.recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  staged.sourceOrdinal = 0u;
  staged.recordOrdinal = 0u;
  staged.setConst = setConst;
  staged.constantBytes = constantBytes;
  family = PeSemanticStagingFamily::Constant;
  valid = true;
}

// Mandatory production final-wire ownership. Keep this state separate from
// optional diagnostics and capture owners: every negotiated PE device has one
// transaction, while observers remain nullable and cold.
using PeProductionSemanticBatchOwner =
    dxmt9::d3d9::pe::PeSemanticBatchOwner<4096u, 4096u, 5242880u, 4096u, 16384u>;

struct PeDeferredUnixReleaseEntry {
  std::uint32_t kind = 0u;
  void* ptr = nullptr;
  std::uint64_t requiredConsumerSeq = 0u;
};

inline void peReleaseUnixHandleNow(std::uint32_t kind, void* ptr) noexcept {
  if (!ptr) return;
  switch (kind) {
    case D9C_CHUNK_HANDLE_KIND_TEXTURE:
      dxmt9c_texture_release(static_cast<D9CTexture*>(ptr));
      break;
    case D9C_CHUNK_HANDLE_KIND_SURFACE:
      dxmt9c_surface_release(static_cast<D9CSurface*>(ptr));
      break;
    case D9C_CHUNK_HANDLE_KIND_BUFFER:
      dxmt9c_buffer_release(static_cast<D9CBuffer*>(ptr));
      break;
    case D9C_CHUNK_HANDLE_KIND_SHADER:
      dxmt9c_shader_release(static_cast<D9CShader*>(ptr));
      break;
    case D9C_CHUNK_HANDLE_KIND_VERTEX_DECL:
      dxmt9c_vdecl_release(static_cast<D9CVertexDecl*>(ptr));
      break;
    case D9C_CHUNK_HANDLE_KIND_QUERY:
      dxmt9c_query_release(static_cast<D9CQuery*>(ptr));
      break;
    default:
      break;
  }
}

struct PeProductionSemanticRecorderState {
  PeProductionSemanticRecorderState() {
    if (!owner.constructionSucceeded()) {
      throw std::bad_alloc();
    }
  }

  PeProductionSemanticBatchOwner owner{};
  dxmt9::d3d9::pe::PeLightBank lightBank_{};
  std::atomic<std::uint32_t> primaryPresentCount{0};
  std::atomic<std::int64_t> primaryPresentQpc{0};
  // Written once by an arm adapter and borrowed immutably by the append.
  // Draw/ApplyState and constants use family-specific adapters; destination-
  // dependent draw spans are projected into destinationSparse. Generic cold
  // controls may still assign the complete input value.
  dxmt9::d3d9::pe::PeSemanticRecordInput stagedInput{};
  dxmt9::d3d9::pe::PeSemanticConstantRecordInput stagedConstantInput{};
  dxmt9::d3d9::pe::SparseStatePlan stagedSparsePlan{};
  dxmt9::d3d9::pe::PeSemanticProducerKind stagedSparsePlanProducer =
      dxmt9::d3d9::pe::PeSemanticProducerKind::DrawPrimitive;
  dxmt9::d3d9::pe::SparseStateInput destinationSparse{};
  std::uint64_t sourceOrdinalHint = 0u;
  PeSemanticStagingFamily stagedFamily = PeSemanticStagingFamily::None;
  bool inputValid = false;
  std::uint16_t nonNullStreamMask = 0u;
  std::uint16_t chunkRetainedStreamMask = 0u;
  // Single-boundary trust masks: bit is 1 iff the live device slot holds a
  // pointer previously validated against its hot child vtable
  // (peTexture2DVtable / peVertexBufferVtable / pe{VertexShader,PixelShader,
  // IndexBuffer,VertexDecl}Vtable). Every non-fast write clears the bit so
  // `swapHotChildRefTrusted` may skip vtable re-checks on unbind.
  static constexpr std::uint8_t kFastSingleSlotVs = 1u << 0u;
  static constexpr std::uint8_t kFastSingleSlotPs = 1u << 1u;
  static constexpr std::uint8_t kFastSingleSlotIb = 1u << 2u;
  static constexpr std::uint8_t kFastSingleSlotVdecl = 1u << 3u;
  static_assert(D9C_DRAW_PACKET_MAX_TEXTURES <= 32u);
  std::uint32_t fastTextureSlotMask = 0u;
  std::uint16_t fastStreamSlotMask = 0u;
  std::uint8_t fastSingleSlotMask = 0u;
  bool chunkRetainedIndexBuffer = false;
  // Stable size-hint cadence is deliberately separate from exact semantic
  // payload bytes. Changing cadence is a locality policy, not a promotion
  // side effect.
  std::size_t cadenceBytes = 0u;
  const D9CSharedQueueProgress* sharedQueueProgress = nullptr;
  std::vector<D9CBufferRangeUpload> peStagedUploadRanges{};
  std::uint32_t peStagedActiveLocks = 0u;
  std::uint32_t implicitSwapChainCount = 1u;
  D9CSharedUploadRingHeader* sharedUploadRingHeader = nullptr;
  std::byte* sharedUploadRingData = nullptr;
  dxmt9::d3d9::SharedUploadRingAllocator sharedUploadRingAlloc{};
  bool sharedUploadRingChecked = false;
  bool sharedUploadRingActive = false;
  bool sharedUploadRingNeedsConsumerAdvance = false;
  D9CSharedConstRingHeader* sharedConstRingHeader = nullptr;
  std::byte* sharedConstRingData = nullptr;
  dxmt9::d3d9::UmaConstRingAllocator sharedConstRingAlloc{};
  bool sharedConstRingChecked = false;
  bool sharedConstRingActive = false;
  bool sharedConstRingFailStopped = false;
  dxmt9::d3d9::pe::PeStBindingPinCache stBindingPins{};
  std::atomic<D9CSharedCommandRingHeader*> sharedCommandRingHeader{nullptr};
  std::uint8_t* sharedCommandRingData = nullptr;
  std::uint32_t sharedCommandRingSlotCount = 0u;
  std::uint32_t sharedCommandRingSlotCapacity = 0u;
  std::uint64_t sharedCommandRingSeqToken = 0u;
  std::uint64_t lastQueryPublishedSeq = 0u;
  bool sharedCommandRingChecked = false;
  std::atomic<bool> sharedCommandRingActive{false};
  bool lastCommitUsedSharedCommandRing = false;
  bool chunkHasInStreamUploadCommit = false;
  std::vector<D9CWireObjectIdentity> openChunkStagedUploadBuffers{};
  bool openChunkStagedUploadOverflow = false;
  dxmt9::d3d9::pe::PeOcclusionHintBudget occlusionHintBudget{};
  dxmt9::d3d9::pe::PeCommandPrefixCadence prefixCadence{};
  bool chunkUsedPayloadFirst = false;
  bool inSyncUploadFlush = false;
  std::uint64_t presentEpochCounter = 0u;
  std::uint64_t wirePresentOrdinal = 0u;
  bool firstWriterAfterPresent = false;
  void* cursorHandle = nullptr;
  struct CommandStats {
    std::uint64_t prefixChecks = 0u;
    std::uint64_t prefixBusy = 0u;
    std::uint64_t prefixGrouped = 0u;
    std::uint64_t prefixCpuBound = 0u;
    std::uint64_t prefixPublications = 0u;
    std::uint64_t constBytesWritten = 0u;
    std::uint64_t constBytesReserved = 0u;
    std::uint64_t constBytesFiltered = 0u;
    std::uint64_t indexedFlatStages = 0u;
    std::uint64_t indexedFlatBytes = 0u;
    std::uint64_t indexedInlineStages = 0u;
    std::uint64_t indexedInlineBytes = 0u;
    std::uint64_t indexedInlineFullBytes = 0u;
    std::uint64_t indexedRingFallbacks = 0u;
    std::uint64_t sparseCapacityRetries = 0u;
    std::uint64_t upShared = 0u;
    std::uint64_t upInline = 0u;
    std::uint64_t subbankRingFallbacks = 0u;
  } commandStats;
  // Sample cumulative staging counters at Present to keep probes off the draw path.
  struct ProducerSample {
    std::uint64_t syncNs = 0u, paceNs = 0u, slotWaitNs = 0u;
    std::uint64_t syncCalls = 0u, paceCalls = 0u, slotWaits = 0u;
    std::uint64_t previousConstBytes = 0u, previousIndexedFallbacks = 0u,
                  previousSubbankFallbacks = 0u;
  } producerSample;
  IDirect3DSurface9* implicitDepthStencilSurface = nullptr;
  bool implicitDepthStencilAbsent = false;
  bool enableAutoDepthStencil = false;
  using ConstMeta = dxmt9::d3d9::pe::PeShaderConstMeta;
  ConstMeta boundVs = ConstMeta::unused();
  ConstMeta boundPs = ConstMeta::unused();
  std::unordered_map<std::uint32_t, D9CMatrix> coldTransforms{};
  std::unordered_map<std::uint32_t, D9CMatrix> recordedColdTransforms{};
  std::unordered_map<std::uint32_t, D9CLight> recordedExtendedLights{};
  std::unordered_map<std::uint32_t, std::uint32_t> recordedExtendedLightEnables{};
  // Seq-gated deferred Unix handle release queue (replaces per-chunk Unix
  // addref/release + 64-Present sync doorbell when SharedCommandRing is active).
  // `publishedOrOpenProducerSeq` is >= `sharedCommandRingSeqToken` (bumped to
  // `sharedCommandRingSeqToken + 1` while an uncommitted chunk holds records).
  std::atomic<std::uint64_t> publishedOrOpenProducerSeq{0u};
  std::atomic<std::uint32_t> deferredUnixReleaseCount{0u};
  std::mutex deferredReleaseMutex{};
  std::deque<PeDeferredUnixReleaseEntry> deferredUnixReleases
      DXMT9_GUARDED_BY(deferredReleaseMutex){};

  void noteOpenChunkActivity() noexcept DXMT9_NONBLOCKING {
    const std::uint64_t next = sharedCommandRingSeqToken + 1u;
    if (publishedOrOpenProducerSeq.load(std::memory_order_relaxed) < next) {
      publishedOrOpenProducerSeq.store(next, std::memory_order_release);
    }
  }

  void syncPublishedProducerSeq() noexcept DXMT9_NONBLOCKING {
    publishedOrOpenProducerSeq.store(sharedCommandRingSeqToken, std::memory_order_release);
  }

  static bool releaseReady(const D9CSharedCommandRingHeader& header,
                           std::uint64_t required) noexcept DXMT9_NONBLOCKING {
    return required == 0u || __atomic_load_n(&header.consumerSeq, __ATOMIC_ACQUIRE) >= required ||
           __atomic_load_n(&header.failStop, __ATOMIC_ACQUIRE) != 0u;
  }

  void releaseUnixHandleDeferred(std::uint32_t kind, void* ptr) noexcept {
    if (!ptr) return;
    const bool active = sharedCommandRingActive.load(std::memory_order_acquire);
    auto* hdr = sharedCommandRingHeader.load(std::memory_order_acquire);
    if (!active || !hdr || !owner.externalDeferredReleaseEnabled()) {
      peReleaseUnixHandleNow(kind, ptr);
      return;
    }
    const std::uint64_t reqSeq = publishedOrOpenProducerSeq.load(std::memory_order_acquire);
    if (releaseReady(*hdr, reqSeq)) {
      peReleaseUnixHandleNow(kind, ptr);
      return;
    }
    std::vector<PeDeferredUnixReleaseEntry> readyToRelease;
    bool queued = false;
    {
      std::lock_guard lock(deferredReleaseMutex);
      try {
        deferredUnixReleases.push_back(PeDeferredUnixReleaseEntry{kind, ptr, reqSeq});
        queued = true;
      } catch (...) {
        queued = false;
      }
      if (queued) {
        const std::uint64_t cons2 = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
        while (!deferredUnixReleases.empty() &&
               deferredUnixReleases.front().requiredConsumerSeq <= cons2) {
          try {
            readyToRelease.push_back(deferredUnixReleases.front());
          } catch (...) {
            break;
          }
          deferredUnixReleases.pop_front();
        }
        deferredUnixReleaseCount.store(static_cast<std::uint32_t>(deferredUnixReleases.size()),
                                       std::memory_order_release);
      }
    }
    if (!queued) {
      peReleaseUnixHandleNow(kind, ptr);
      return;
    }
    for (const auto& entry : readyToRelease) {
      peReleaseUnixHandleNow(entry.kind, entry.ptr);
    }
  }

  void drainReadyDeferredUnixReleases() noexcept {
    if (deferredUnixReleaseCount.load(std::memory_order_acquire) == 0u) {
      return;
    }
    auto* hdr = sharedCommandRingHeader.load(std::memory_order_acquire);
    const std::uint64_t consSeq =
        hdr ? __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) : ~std::uint64_t{0u};
    const bool failed = hdr && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u;
    std::vector<PeDeferredUnixReleaseEntry> readyToRelease;
    {
      std::lock_guard lock(deferredReleaseMutex);
      while (!deferredUnixReleases.empty() &&
             (failed || deferredUnixReleases.front().requiredConsumerSeq <= consSeq)) {
        try {
          readyToRelease.push_back(deferredUnixReleases.front());
        } catch (...) {
          break;
        }
        deferredUnixReleases.pop_front();
      }
      deferredUnixReleaseCount.store(static_cast<std::uint32_t>(deferredUnixReleases.size()),
                                     std::memory_order_release);
    }
    for (const auto& entry : readyToRelease) {
      peReleaseUnixHandleNow(entry.kind, entry.ptr);
    }
  }

  void drainAllDeferredUnixReleases(D9CDevice* dev) noexcept {
    if (deferredUnixReleaseCount.load(std::memory_order_acquire) == 0u) {
      return;
    }
    const bool active = sharedCommandRingActive.load(std::memory_order_acquire);
    auto* hdr = sharedCommandRingHeader.load(std::memory_order_acquire);
    if (dev && active && hdr && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) == 0u) {
      const std::uint64_t prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
      if (__atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) < prod) {
        (void)dxmt9c_device_ring_doorbell(dev, D9C_SHARED_COMMAND_RING_DOORBELL_SYNC);
      }
    }
    std::deque<PeDeferredUnixReleaseEntry> all;
    {
      std::lock_guard lock(deferredReleaseMutex);
      all.swap(deferredUnixReleases);
      deferredUnixReleaseCount.store(0u, std::memory_order_release);
    }
    for (const auto& entry : all) {
      peReleaseUnixHandleNow(entry.kind, entry.ptr);
    }
  }
};
