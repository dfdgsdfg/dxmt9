#include "pe/resources/d3d9_pe_subresource_lock.hpp"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

constexpr std::int32_t kD3dOk = 0;
constexpr std::int32_t kD3dErrInvalidCall = static_cast<std::int32_t>(0x8876086Cu);
constexpr std::int32_t kD3dErrDeviceLost = static_cast<std::int32_t>(0x88760868u);
constexpr std::uint32_t kPoolDefault = 0u;
constexpr std::uint32_t kPoolManaged = 1u;
constexpr std::uint32_t kPoolSystemMem = 2u;
constexpr std::uint32_t kUsageDynamic = 0x200u;
constexpr std::uint32_t kLockReadOnly = 0x10u;
constexpr std::uint32_t kLockDiscard = 0x2000u;
constexpr std::uint32_t kLockNoOverwrite = 0x1000u;
constexpr std::uint32_t kLockNoDirtyUpdate = 0x8000u;

using namespace dxmt9::d3d9::generated;
using namespace dxmt9::d3d9::pe;

void check(bool cond, std::string_view msg) {
  if (!cond) throw std::runtime_error(std::string(msg));
}

void testRejectNonIdleAndDcTransitions() {
  PeSubresourceLockSlot slot{};
  PeTextureUmaSyncState sync{};
  std::int32_t pitch = 0;
  void* bits = nullptr;
  int dummy = 42;
  const PeSubresourceLockParams baseParams{
      .kind = PeSubresourceKind::Texture2D,
      .hasWireObject = true,
      .haveDesc = true,
      .pool = kPoolManaged,
      .isFullExtent = true,
      .defaultPoolAllowed = true,
      .allowUmaFastPath = true,
  };
  for (SubresourceLockTag tag :
       {SubresourceLockTag::BridgeLocked, SubresourceLockTag::UmaLocked,
        SubresourceLockTag::UserMemoryLocked, SubresourceLockTag::DcActive}) {
    slot.state = tag;
    const auto hr = executePeSubresourceLock(
        slot, sync, baseParams, pitch, bits,
        [](std::uint32_t, std::int32_t&, void*&, PeUmaTexLockSlot&) { return true; },
        [](PeSubresourceFlushKind) { return kD3dOk; },
        [&](std::uint32_t, std::int32_t& p, void*& b) {
          p = 16;
          b = &dummy;
          return kD3dOk;
        });
    check(hr == kD3dErrInvalidCall, "non-idle lock must reject");
  }

  // DC entered on top of BridgeLocked must restore BridgeLocked on leaveDc().
  slot.transitionTo(SubresourceLockTag::BridgeLocked, 0u, &dummy);
  slot.enterDc();
  check(slot.isDcActive() && slot.isBusy(), "dc active after enterDc");
  const auto unlockWhileDc = executePeSubresourceUnlock(
      slot, sync, {.kind = PeSubresourceKind::StandaloneSurface, .isLevel0 = true},
      [](const PeUmaTexLockSlot&) { return kD3dOk; }, [] { return std::uint64_t{1u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dOk; }, [] {});
  check(unlockWhileDc == kD3dErrInvalidCall, "unlock during DcActive must reject");
  slot.leaveDc();
  check(slot.state == SubresourceLockTag::BridgeLocked, "leaveDc restores BridgeLocked");
  slot.transitionToIdle();
  slot.enterDc();
  slot.leaveDc();
  check(slot.state == SubresourceLockTag::Idle, "leaveDc restores Idle");
}

void testInitialManagedReadonlyRule() {
  check(applyInitialManagedLockRule(PeSubresourceKind::Texture2D, true, false, true, kPoolManaged,
                                    kLockReadOnly, true) == 0u,
        "2D unwritten full managed readonly becomes writable");
  check(applyInitialManagedLockRule(PeSubresourceKind::Texture2DSurface, true, false, true,
                                    kPoolManaged, kLockReadOnly, true) == 0u,
        "2D surface unwritten full managed readonly becomes writable");
  check(applyInitialManagedLockRule(PeSubresourceKind::Texture2D, true, true, true, kPoolManaged,
                                    kLockReadOnly, true) == kLockReadOnly,
        "already-written 2D stays readonly");
  check(applyInitialManagedLockRule(PeSubresourceKind::CubeFace, true, false, true, kPoolManaged,
                                    kLockReadOnly, true) == kLockReadOnly,
        "cube face stays readonly");
  check(applyInitialManagedLockRule(PeSubresourceKind::CubeSurface, true, false, true, kPoolManaged,
                                    kLockReadOnly, true) == kLockReadOnly,
        "cube surface stays readonly");
  check(applyInitialManagedLockRule(PeSubresourceKind::StandaloneSurface, true, false, true,
                                    kPoolManaged, kLockReadOnly, true) == kLockReadOnly,
        "standalone surface stays readonly");
}

void testUmaEligibilityAndFallback() {
  PeSubresourceLockSlot slot{};
  PeTextureUmaSyncState sync{};
  std::int32_t pitch = 0;
  void* bits = nullptr;
  int umaBuf = 1;
  int bridgeBuf = 2;

  const PeSubresourceLockParams params{
      .kind = PeSubresourceKind::Texture2D,
      .hasWireObject = true,
      .haveDesc = true,
      .pool = kPoolManaged,
      .isFullExtent = true,
      .sanitizedFlags = 0u,
      .defaultPoolAllowed = true,
      .allowUmaFastPath = true,
  };
  // Fresh unwritten full managed writable lock -> UMA fast path.
  auto hr = executePeSubresourceLock(
      slot, sync, params, pitch, bits,
      [&](std::uint32_t, std::int32_t& p, void*& b, PeUmaTexLockSlot& s) {
        p = 64;
        b = &umaBuf;
        s.ringPtr = &umaBuf;
        return true;
      },
      [](PeSubresourceFlushKind) { return kD3dOk; },
      [&](std::uint32_t, std::int32_t& p, void*& b) {
        p = 32;
        b = &bridgeBuf;
        return kD3dOk;
      });
  check(hr == kD3dOk && slot.isUmaLocked() && bits == &umaBuf, "fresh lock takes UMA");

  // UMA commit failure resets slot cleanly to Idle (no stale lockBits/lockFlags).
  bool autogenMarked = false;
  hr = executePeSubresourceUnlock(
      slot, sync, {.kind = PeSubresourceKind::Texture2D, .isLevel0 = true, .pool = kPoolManaged},
      [](const PeUmaTexLockSlot&) { return kD3dErrDeviceLost; }, [] { return std::uint64_t{7u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dOk; },
      [&] { autogenMarked = true; });
  check(hr == kD3dErrDeviceLost, "UMA commit failure propagates");
  check(slot.state == SubresourceLockTag::Idle && slot.lockBits == nullptr && slot.lockFlags == 0u,
        "UMA commit failure clears slot to Idle");
  check(slot.written && !autogenMarked && !sync.hasPendingUmaUpload,
        "UMA commit failure keeps written=true, no autogen dirty, no pending seq");

  // Written non-discard lock skips UMA and takes Bridge.
  bool umaTried = false;
  PeSubresourceFlushKind seenFlush = PeSubresourceFlushKind::None;
  sync.hasPendingUmaUpload = true;
  sync.lastUmaUploadSeq = 10u;
  hr = executePeSubresourceLock(
      slot, sync, params, pitch, bits,
      [&](std::uint32_t, std::int32_t&, void*&, PeUmaTexLockSlot&) {
        umaTried = true;
        return true;
      },
      [&](PeSubresourceFlushKind fk) {
        seenFlush = fk;
        return kD3dOk;
      },
      [&](std::uint32_t, std::int32_t& p, void*& b) {
        p = 32;
        b = &bridgeBuf;
        return kD3dOk;
      });
  check(hr == kD3dOk && !umaTried && slot.state == SubresourceLockTag::BridgeLocked,
        "written non-discard skips UMA");
  check(seenFlush == PeSubresourceFlushKind::FullRecorderFlush && !sync.hasPendingUmaUpload,
        "pending UMA triggers full flush and clears pending flag");

  // Written discard lock tries UMA, and when tryUma fails falls back to Bridge using Lean flush.
  slot.transitionToIdle();
  sync.hasPendingUmaUpload = true;
  sync.lastUmaUploadSeq = 5u;
  seenFlush = PeSubresourceFlushKind::None;
  PeSubresourceLockParams discardParams = params;
  discardParams.sanitizedFlags = kLockDiscard;
  discardParams.umaUploadCompleted = true;
  hr = executePeSubresourceLock(
      slot, sync, discardParams, pitch, bits,
      [&](std::uint32_t, std::int32_t&, void*&, PeUmaTexLockSlot&) {
        umaTried = true;
        return false;
      },
      [&](PeSubresourceFlushKind fk) {
        seenFlush = fk;
        return kD3dOk;
      },
      [&](std::uint32_t, std::int32_t& p, void*& b) {
        p = 32;
        b = &bridgeBuf;
        return kD3dOk;
      });
  check(hr == kD3dOk && umaTried && seenFlush == PeSubresourceFlushKind::TextureHazardFlush &&
            !sync.hasPendingUmaUpload,
        "UMA fallback after completed seq uses texture hazard flush and clears pending");
}

void testCubeReadonlyAutogenAndRedundantUnlock() {
  PeSubresourceLockSlot slot{};
  PeTextureUmaSyncState sync{};
  int dummy = 0;
  bool dirty = false;

  // Regression: Cube READONLY UnlockRect must NOT mark autogen dirty.
  slot.transitionTo(SubresourceLockTag::BridgeLocked, kLockReadOnly, &dummy);
  auto hr = executePeSubresourceUnlock(
      slot, sync, {.kind = PeSubresourceKind::CubeFace, .isLevel0 = true, .pool = kPoolManaged},
      [](const PeUmaTexLockSlot&) { return kD3dOk; }, [] { return std::uint64_t{1u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dOk; }, [&] { dirty = true; });
  check(hr == kD3dOk && !dirty && slot.state == SubresourceLockTag::Idle,
        "cube readonly unlock must not mark autogen dirty");

  // Writable level-0 Cube UnlockRect MUST mark autogen dirty.
  slot.transitionTo(SubresourceLockTag::BridgeLocked, 0u, &dummy);
  hr = executePeSubresourceUnlock(
      slot, sync, {.kind = PeSubresourceKind::CubeFace, .isLevel0 = true, .pool = kPoolManaged},
      [](const PeUmaTexLockSlot&) { return kD3dOk; }, [] { return std::uint64_t{1u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dOk; }, [&] { dirty = true; });
  check(hr == kD3dOk && dirty, "cube writable level-0 unlock marks autogen dirty");

  // 2D textures/surfaces accept redundant bridge INVALIDCALL as S_OK; cube/standalone reject.
  hr = executePeSubresourceUnlock(
      slot, sync,
      {.kind = PeSubresourceKind::Texture2DSurface,
       .isLevel0 = true,
       .pool = kPoolManaged,
       .useSurfaceHazardFlush = true},
      [](const PeUmaTexLockSlot&) { return kD3dOk; }, [] { return std::uint64_t{1u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dErrInvalidCall; }, [] {});
  check(hr == kD3dOk, "2D surface redundant unlock returns S_OK");

  hr = executePeSubresourceUnlock(
      slot, sync, {.kind = PeSubresourceKind::Texture2D, .isLevel0 = true, .pool = kPoolManaged},
      [](const PeUmaTexLockSlot&) { return kD3dOk; }, [] { return std::uint64_t{1u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dErrInvalidCall; }, [] {});
  check(hr == kD3dOk, "2D texture idle redundant unlock returns S_OK");

  slot.transitionTo(SubresourceLockTag::BridgeLocked, 0u, &dummy);
  hr = executePeSubresourceUnlock(
      slot, sync, {.kind = PeSubresourceKind::Texture2D, .isLevel0 = true, .pool = kPoolManaged},
      [](const PeUmaTexLockSlot&) { return kD3dOk; }, [] { return std::uint64_t{1u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dErrInvalidCall; }, [] {});
  check(hr == kD3dOk, "2D texture bridge-locked redundant unlock returns S_OK");
  slot.transitionToIdle();

  hr = executePeSubresourceUnlock(
      slot, sync, {.kind = PeSubresourceKind::CubeFace, .isLevel0 = true, .pool = kPoolManaged},
      [](const PeUmaTexLockSlot&) { return kD3dOk; }, [] { return std::uint64_t{1u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dErrInvalidCall; }, [] {});
  check(hr == kD3dErrInvalidCall, "cube face redundant unlock returns INVALIDCALL");

  hr = executePeSubresourceUnlock(
      slot, sync,
      {.kind = PeSubresourceKind::CubeSurface,
       .isLevel0 = true,
       .pool = kPoolManaged,
       .useSurfaceHazardFlush = true},
      [](const PeUmaTexLockSlot&) { return kD3dOk; }, [] { return std::uint64_t{1u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dErrInvalidCall; }, [] {});
  check(hr == kD3dErrInvalidCall, "cube surface redundant unlock returns INVALIDCALL");

  hr = executePeSubresourceUnlock(
      slot, sync,
      {.kind = PeSubresourceKind::StandaloneSurface,
       .isLevel0 = true,
       .pool = kPoolSystemMem,
       .useSurfaceHazardFlush = true},
      [](const PeUmaTexLockSlot&) { return kD3dOk; }, [] { return std::uint64_t{1u}; },
      [](PeSubresourceFlushKind) { return kD3dOk; }, [] { return kD3dErrInvalidCall; }, [] {});
  check(hr == kD3dErrInvalidCall, "standalone surface redundant unlock returns INVALIDCALL");
}

void testProviderHelpersAndModes() {
  check(!planProviderBufferUnlockDrain(ProviderBufferLockMode::DrawTimeUpload, false, false,
                                       kPoolDefault, 0u, 0u, false),
        "DTU never drains");
  check(!planProviderBufferUnlockDrain(ProviderBufferLockMode::DirectUmaManaged, false, false,
                                       kPoolManaged, 0u, 0u, false),
        "DirectUmaManaged never drains");
  check(!planProviderBufferUnlockDrain(ProviderBufferLockMode::ManagedPartialPatch, false, false,
                                       kPoolManaged, 0u, 0u, false),
        "ManagedPartialPatch never drains");
  check(planProviderBufferUnlockDrain(ProviderBufferLockMode::CoreBacked, false, false,
                                      kPoolDefault, 0u, 0u, true),
        "failed core lock drains");
  check(!planProviderBufferUnlockDrain(ProviderBufferLockMode::CoreBacked, true, false,
                                       kPoolDefault, kUsageDynamic, kLockDiscard, true),
        "default dynamic discard with backend skips drain");
  check(!planProviderBufferUnlockDrain(ProviderBufferLockMode::CoreBacked, true, false,
                                       kPoolDefault, kUsageDynamic, kLockNoOverwrite, false),
        "default nooverwrite skips drain");
  check(planProviderBufferUnlockDrain(ProviderBufferLockMode::CoreBacked, true, false, kPoolManaged,
                                      0u, 0u, true),
        "core managed writable drains");

  check(planProviderBufferReadSource(ProviderBufferLockMode::DrawTimeUpload, kPoolDefault, 0u,
                                     false, false) == ProviderBufferReadSource::DrawTimeUpload,
        "read source DTU");
  check(planProviderBufferReadSource(ProviderBufferLockMode::ManagedPartialPatch, kPoolManaged, 0u,
                                     false, false) == ProviderBufferReadSource::ManagedPartialPatch,
        "read source partial patch");
  check(planProviderBufferReadSource(ProviderBufferLockMode::DirectUmaManaged, kPoolManaged, 0u,
                                     false, false) == ProviderBufferReadSource::DirectUmaManaged,
        "read source direct UMA");
  check(planProviderBufferReadSource(ProviderBufferLockMode::None, kPoolManaged, 0u, false,
                                     false) == ProviderBufferReadSource::ManagedGpuReadback,
        "read source managed GPU readback");
  check(
      planProviderBufferReadSource(ProviderBufferLockMode::None, kPoolDefault, kUsageDynamic, false,
                                   false) == ProviderBufferReadSource::DynamicSeedAndStorage,
      "read source dynamic seed");
  check(planProviderBufferReadSource(ProviderBufferLockMode::CoreBacked, kPoolDefault, 0u, true,
                                     true) == ProviderBufferReadSource::CoreStorageOrTempLock,
        "read source core storage");

  check(isWriteDirtySubresourceLock(0u), "writable lock dirties");
  check(!isWriteDirtySubresourceLock(kLockReadOnly), "readonly lock does not dirty");
  check(!isWriteDirtySubresourceLock(kLockNoDirtyUpdate), "no-dirty-update does not dirty");
  check(
      subresourceSliceForLevel(true, 11u, 4u) == 2u && subresourceMipForLevel(true, 11u, 4u) == 3u,
      "cube slice/mip decode");
  check(
      subresourceSliceForLevel(false, 5u, 4u) == 0u && subresourceMipForLevel(false, 5u, 4u) == 5u,
      "non-cube slice/mip decode");
  check(canUseDeferredSubresourceBacking(true, false, true, true, false, false, false, false, true,
                                         false, false, false, true),
        "deferred backing happy path");
  check(!canUseDeferredSubresourceBacking(true, false, true, true, false, false, false, false, true,
                                          false, false, false, false),
        "deferred backing requires shadow");
}

}  // namespace

int main() {
  try {
    testRejectNonIdleAndDcTransitions();
    testInitialManagedReadonlyRule();
    testUmaEligibilityAndFallback();
    testCubeReadonlyAutogenAndRedundantUnlock();
    testProviderHelpersAndModes();
    std::cout << "PASS: pe_subresource_lock_fsm_spec\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << "\n";
    return 1;
  }
}
