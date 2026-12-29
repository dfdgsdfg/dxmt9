#pragma once

// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics tla=formal/tla/present/AsyncLatestFrameRing.tla
// Self-contained owner of the decoupled 5-slot latest-frame async present
// engine: AsyncLatestFrameRingState, AsyncPresentDeadlineController, private
// slot textures + residency bookkeeping, dedicated Metal 3 blit queue, and
// QOS_CLASS_USER_INTERACTIVE presenter thread (R-BACK-6.17).
//
// Layer boundary: Rank 1 (`present/async/`). Depends only on `present/policy/`
// and `metal_base/`; isolated from `present/hud/` and never depends upward on
// `present/wsi/`.

#include "dxmt9/thread_safety.hpp"
#include "metal_base/dxmt9_metal4_recording.hpp"
#include "metal_base/dxmt9_metal_types.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"
#include "present/policy/dxmt9_async_present_ring.hpp"
#include "present/policy/dxmt9_present_pacer.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace dxmt9 {

class AsyncPresenter {
public:
  struct AcquireSlotResult {
    bool ok = false;
    bool timedOut = false;
    std::shared_ptr<AsyncLatestFrameRingState> ring{};
    std::size_t slot = AsyncLatestFrameRingState::kInvalidSlot;
    std::uint64_t serial = 0u;
    std::uint64_t generation = 0u;
  };

  AsyncPresenter() = default;
  ~AsyncPresenter();

  AsyncPresenter(const AsyncPresenter&) = delete;
  AsyncPresenter& operator=(const AsyncPresenter&) = delete;

  bool isReadyFor(std::uint32_t width, std::uint32_t height,
                  metal_base::PixelFormat pixelFormat) const noexcept;
  void setDisplaySyncEnabled(bool enabled) noexcept;
  void setDisplayRefreshHz(double refreshHz) noexcept;
  bool barrierAndReset() noexcept;
  AcquireSlotResult acquireSlot(metal_base::MtlDeviceRef device, metal_base::MtlLayerRef layer,
                                std::uint32_t width, std::uint32_t height,
                                metal_base::PixelFormat pixelFormat,
                                metal4::Metal4LayerResidencyTarget& m4ctx);
  metal_base::MtlTextureHandle copySlotTexture(std::size_t slot) const noexcept;
  void shutdown() noexcept;

private:
  bool ensureResourcesLockedOut(metal_base::MtlDeviceRef device, metal_base::MtlLayerRef layer,
                                std::uint32_t width, std::uint32_t height,
                                metal_base::PixelFormat pixelFormat,
                                metal4::Metal4LayerResidencyTarget& m4ctx, bool* outTimedOut);
  void runLoop();

  std::shared_ptr<AsyncLatestFrameRingState> ring_{};
  std::shared_ptr<AsyncPresentDeadlineController> deadline_{};
  metal_base::MtlLayerRef layer_{};
  std::atomic<bool> displaySyncEnabled_{false};
  std::atomic<double> displayRefreshHz_{60.0};
  mutable std::mutex slotsMutex_{};
  std::array<metal_base::MtlTextureHandle, AsyncLatestFrameRingState::kSlotCount> slotTextures_
      DXMT9_GUARDED_BY(slotsMutex_){};
  uint32_t slotWidth_ DXMT9_GUARDED_BY(slotsMutex_) = 0u;
  uint32_t slotHeight_ DXMT9_GUARDED_BY(slotsMutex_) = 0u;
  uint32_t slotFormat_ DXMT9_GUARDED_BY(slotsMutex_) = 0u;
  metal_base::RetainedObjC<metal_base::MtlCommandQueueTag> presentQueue_{};
  metal4::Metal4LayerResidencyTarget* residencyOwner_ = nullptr;
  std::thread presentThread_{};
  bool threadStarted_ = false;
};

}  // namespace dxmt9
