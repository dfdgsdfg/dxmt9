#include "pipeline/archive/dxmt9_archive_coordinator.hpp"

#include <limits>
#include <sys/stat.h>

namespace dxmt9::pipeline {

namespace {

std::string deltaSlotPathFor(const std::string& basePath, std::uint32_t slot) {
  return basePath + ".delta." + std::to_string(slot);
}

}  // namespace

ArchiveCoordinator& ArchiveCoordinator::instance() noexcept {
  static ArchiveCoordinator coordinator;
  return coordinator;
}

void ArchiveCoordinator::beginAsyncLoad(metal_base::MtlDeviceRef device) noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  ++totalActiveAsyncLoads_;
  if (device) {
    auto& slot = deviceSlots_[device.handle];
    slot.loadedArchive.reset();
    ++slot.activeAsyncLoads;
  }
}

void ArchiveCoordinator::finishAsyncLoad(metal_base::MtlDeviceRef device,
                                         metal_base::MtlArchiveHandle loaded) noexcept {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (device) {
      auto& slot = deviceSlots_[device.handle];
      if (loaded) {
        slot.loadedArchive = std::move(loaded);
      } else {
        slot.loadedArchive.reset();
      }
      if (slot.activeAsyncLoads > 0u) {
        --slot.activeAsyncLoads;
      }
    }
    if (totalActiveAsyncLoads_ > 0u) {
      --totalActiveAsyncLoads_;
    }
  }
  loadCv_.notify_all();
}

void ArchiveCoordinator::finishAsyncLoadWithoutAttach(metal_base::MtlDeviceRef device) noexcept {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (device) {
      if (auto it = deviceSlots_.find(device.handle); it != deviceSlots_.end()) {
        if (it->second.activeAsyncLoads > 0u) {
          --it->second.activeAsyncLoads;
        }
      }
    }
    if (totalActiveAsyncLoads_ > 0u) {
      --totalActiveAsyncLoads_;
    }
  }
  loadCv_.notify_all();
}

bool ArchiveCoordinator::anyLoadInFlight() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return totalActiveAsyncLoads_ > 0u;
}

bool ArchiveCoordinator::loadInFlightForDevice(metal_base::MtlDeviceRef device) const noexcept {
  if (!device) {
    return anyLoadInFlight();
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (auto it = deviceSlots_.find(device.handle); it != deviceSlots_.end()) {
    return it->second.activeAsyncLoads > 0u;
  }
  return false;
}

void ArchiveCoordinator::waitForInFlightLoad(std::uint32_t maxWaitMs) noexcept {
  if (maxWaitMs == 0u) {
    return;
  }
  dxmt9::ScopedUniqueLock lock(mutex_);
  loadCv_.wait_for(lock.native(), std::chrono::milliseconds(maxWaitMs),
                   [this]() DXMT9_REQUIRES(mutex_) { return totalActiveAsyncLoads_ == 0u; });
}

metal_base::MtlArchiveHandle ArchiveCoordinator::loadedArchiveForDevice(
    metal_base::MtlDeviceRef device) const noexcept {
  if (!device) {
    return {};
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (auto it = deviceSlots_.find(device.handle);
      it != deviceSlots_.end() && it->second.loadedArchive) {
    return it->second.loadedArchive;
  }
  return {};
}

metal_base::MtlArchiveHandle ArchiveCoordinator::takeLoadedArchiveForDevice(
    metal_base::MtlDeviceRef device) noexcept {
  if (!device) {
    return {};
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (auto it = deviceSlots_.find(device.handle); it != deviceSlots_.end()) {
    auto taken = std::move(it->second.loadedArchive);
    it->second.loadedArchive.reset();
    return taken;
  }
  return {};
}

void ArchiveCoordinator::noteEntryCompiled(metal_base::MtlDeviceRef device) noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  ++globalEntriesCompiled_;
  if (device) {
    ++deviceSlots_[device.handle].entriesCompiled;
  }
}

std::uint64_t ArchiveCoordinator::entriesCompiledTotal() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return globalEntriesCompiled_;
}

std::uint64_t ArchiveCoordinator::entriesCompiledForDevice(
    metal_base::MtlDeviceRef device) const noexcept {
  if (!device) {
    return entriesCompiledTotal();
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (auto it = deviceSlots_.find(device.handle); it != deviceSlots_.end()) {
    return it->second.entriesCompiled;
  }
  return 0u;
}

void ArchiveCoordinator::registerDeltas(const void* basePtr, std::string basePath,
                                        std::vector<metal_base::MtlArchiveHandle> deltas,
                                        bool compactionActive) noexcept {
  if (!basePtr || (deltas.empty() && !compactionActive)) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  DeltaArchiveEntry entry{};
  entry.basePath = std::move(basePath);
  entry.deltas = std::move(deltas);
  entry.compactionActive = compactionActive;
  deltaEntries_[basePtr] = std::move(entry);
}

std::vector<metal_base::MtlArchiveHandle> ArchiveCoordinator::lookupDeltas(
    const void* basePtr) const noexcept {
  if (!basePtr) {
    return {};
  }
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<metal_base::MtlArchiveHandle> out;
  if (auto it = deltaEntries_.find(basePtr); it != deltaEntries_.end()) {
    out.reserve(it->second.deltas.size());
    for (const auto& d : it->second.deltas) {
      if (d) {
        out.push_back(d);
      }
    }
  }
  return out;
}

std::vector<metal_base::MtlArchiveHandle> ArchiveCoordinator::takeDeltas(
    const void* basePtr) noexcept {
  if (!basePtr) {
    return {};
  }
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<metal_base::MtlArchiveHandle> out;
  if (auto it = deltaEntries_.find(basePtr); it != deltaEntries_.end()) {
    out = std::move(it->second.deltas);
    deltaEntries_.erase(it);
  }
  return out;
}

std::vector<metal_base::MtlArchiveHandle> ArchiveCoordinator::detachDeltasForBasePath(
    const std::string& basePath) noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<metal_base::MtlArchiveHandle> detached;
  for (auto& [_, entry] : deltaEntries_) {
    if (entry.basePath == basePath) {
      detached.insert(detached.end(), std::make_move_iterator(entry.deltas.begin()),
                      std::make_move_iterator(entry.deltas.end()));
      entry.deltas.clear();
      entry.compactionActive = false;
    }
  }
  return detached;
}

bool ArchiveCoordinator::isCompactionActive(const void* basePtr) const noexcept {
  if (!basePtr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (auto it = deltaEntries_.find(basePtr); it != deltaEntries_.end()) {
    return it->second.compactionActive;
  }
  return false;
}

void ArchiveCoordinator::clearCompactionActive(const void* basePtr) noexcept {
  if (!basePtr) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (auto it = deltaEntries_.find(basePtr); it != deltaEntries_.end()) {
    it->second.compactionActive = false;
  }
}

void ArchiveCoordinator::clearSessionDeltaChoice(const std::string& basePath) noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  writtenSlotMasks_.erase(basePath);
}

void ArchiveCoordinator::markSessionDeltaSlotWritten(const std::string& basePath,
                                                     std::uint32_t slot) noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  writtenSlotMasks_[basePath] |= (std::uint32_t{1u} << slot);
}

std::uint32_t ArchiveCoordinator::writtenDeltaSlotMask(const std::string& basePath) const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  if (auto it = writtenSlotMasks_.find(basePath); it != writtenSlotMasks_.end()) {
    return it->second;
  }
  return 0u;
}

std::pair<std::uint32_t, std::string> ArchiveCoordinator::pickFreshSessionDeltaSlot(
    const std::string& basePath, std::uint32_t maxDeltaSlots) const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  const std::uint32_t writtenMask =
      writtenSlotMasks_.contains(basePath) ? writtenSlotMasks_.at(basePath) : 0u;
  auto pickPass = [&](bool skipWrittenInSession, std::uint32_t& outSlot) -> bool {
    bool foundCandidate = false;
    std::time_t oldestMtime = std::numeric_limits<std::time_t>::max();
    for (std::uint32_t slot = 0u; slot < maxDeltaSlots; ++slot) {
      if (skipWrittenInSession && ((writtenMask & (std::uint32_t{1u} << slot)) != 0u)) {
        continue;
      }
      const std::string candidate = deltaSlotPathFor(basePath, slot);
      struct stat st{};
      if (::stat(candidate.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        outSlot = slot;
        return true;
      }
      if (!foundCandidate || st.st_mtime < oldestMtime) {
        oldestMtime = st.st_mtime;
        outSlot = slot;
        foundCandidate = true;
      }
    }
    return foundCandidate;
  };
  std::uint32_t chosenSlot = 0u;
  if (!pickPass(/*skipWrittenInSession=*/true, chosenSlot)) {
    (void)pickPass(/*skipWrittenInSession=*/false, chosenSlot);
  }
  return {chosenSlot, deltaSlotPathFor(basePath, chosenSlot)};
}

void ArchiveCoordinator::resetForTesting() noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  totalActiveAsyncLoads_ = 0u;
  globalEntriesCompiled_ = 0u;
  deviceSlots_.clear();
  deltaEntries_.clear();
  writtenSlotMasks_.clear();
}

}  // namespace dxmt9::pipeline
