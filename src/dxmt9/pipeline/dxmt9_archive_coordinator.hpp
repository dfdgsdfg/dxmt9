#pragma once

// @formal-binding: domain=pipeline lean=Dxmt9Semantics.PsoCacheNonInterferenceSemantics tla=formal/tla/pipeline/ArchiveCompactionSafety.tla

#include "dxmt9/thread_safety.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dxmt9::pipeline {

struct DeltaArchiveEntry {
  std::string basePath;
  std::vector<metal_base::MtlArchiveHandle> deltas;
  bool compactionActive = false;
};

struct DeviceArchiveSlot {
  metal_base::MtlArchiveHandle loadedArchive;
  std::uint64_t entriesCompiled = 0u;
  std::uint32_t activeAsyncLoads = 0u;
};

// Single owner for shader-archive runtime metadata that previously lived across
// five process-global maps/atomics in dxmt9_archive_prewarm.mm and
// dxmt9_metal_async_compile.mm. Metal4CompilerBundle::SerializerGate stays
// strictly independent in dxmt9_metal_async_compile.mm.
class ArchiveCoordinator {
public:
  static ArchiveCoordinator& instance() noexcept;

  // Per-device async load lifecycle & compiled-entry accounting.
  void beginAsyncLoad(metal_base::MtlDeviceRef device) noexcept;
  void finishAsyncLoad(metal_base::MtlDeviceRef device,
                       metal_base::MtlArchiveHandle loaded) noexcept;
  void finishAsyncLoadWithoutAttach(metal_base::MtlDeviceRef device) noexcept;
  bool anyLoadInFlight() const noexcept;
  bool loadInFlightForDevice(metal_base::MtlDeviceRef device) const noexcept;
  void waitForInFlightLoad(std::uint32_t maxWaitMs) noexcept;
  metal_base::MtlArchiveHandle loadedArchiveForDevice(
      metal_base::MtlDeviceRef device) const noexcept;
  metal_base::MtlArchiveHandle takeLoadedArchiveForDevice(
      metal_base::MtlDeviceRef device) noexcept;
  void noteEntryCompiled(metal_base::MtlDeviceRef device = {}) noexcept;
  std::uint64_t entriesCompiledTotal() const noexcept;
  std::uint64_t entriesCompiledForDevice(metal_base::MtlDeviceRef device) const noexcept;

  // Multi-generation rolling `.delta.0..N` registry keyed by base MTL4Archive pointer.
  void registerDeltas(const void* basePtr, std::string basePath,
                      std::vector<metal_base::MtlArchiveHandle> deltas,
                      bool compactionActive) noexcept;
  std::vector<metal_base::MtlArchiveHandle> lookupDeltas(const void* basePtr) const noexcept;
  std::vector<metal_base::MtlArchiveHandle> takeDeltas(const void* basePtr) noexcept;
  std::vector<metal_base::MtlArchiveHandle> detachDeltasForBasePath(
      const std::string& basePath) noexcept;
  bool isCompactionActive(const void* basePtr) const noexcept;
  void clearCompactionActive(const void* basePtr) noexcept;

  // Per-session written delta-slot tracking (prevents milestone/shutdown overwrite).
  void clearSessionDeltaChoice(const std::string& basePath) noexcept;
  void markSessionDeltaSlotWritten(const std::string& basePath, std::uint32_t slot) noexcept;
  std::uint32_t writtenDeltaSlotMask(const std::string& basePath) const noexcept;
  std::pair<std::uint32_t, std::string> pickFreshSessionDeltaSlot(
      const std::string& basePath, std::uint32_t maxDeltaSlots) const noexcept;

  // Test-only isolated reset helper (safe when no background load threads run).
  void resetForTesting() noexcept;

private:
  ArchiveCoordinator() = default;

  mutable std::mutex mutex_;
  std::condition_variable loadCv_;
  std::uint32_t totalActiveAsyncLoads_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t globalEntriesCompiled_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::unordered_map<std::uint64_t, DeviceArchiveSlot> deviceSlots_
      DXMT9_GUARDED_BY(mutex_);
  std::unordered_map<const void*, DeltaArchiveEntry> deltaEntries_ DXMT9_GUARDED_BY(mutex_);
  std::unordered_map<std::string, std::uint32_t> writtenSlotMasks_ DXMT9_GUARDED_BY(mutex_);
};

}  // namespace dxmt9::pipeline
