#pragma once

// Plain cached process-wide PE runtime knobs.
//
// Function-local `static const` variables inside hot COM methods emit an
// Itanium ABI guard byte check + cold `__cxa_guard_acquire` stub on every
// single `Set*`/`Draw*` entry (~15,500+ calls/frame on Rosetta 2). Resolving
// these flags once at device creation (with a cold one-time initializer for
// standalone native unit tests) reduces every hot check to a single byte/word
// load with zero guard overhead.

#include "config/config.hpp"
#include "d3d9_pe_query_stall.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace dxmt9::d3d9::pe {

struct PeHotKnobs {
  static constexpr std::uint32_t kDefaultMaxPendingCommandRecords = 2048u;
  static constexpr std::size_t kDefaultMaxPendingCommandBytes = 896u * 1024u;
  static constexpr std::uint32_t kAbsoluteMaxPendingCommandRecords = 4096u;
  static constexpr std::size_t kAbsoluteMaxPendingCommandBytes = 16u * 1024u * 1024u;

  bool debugLog = false;
  bool recorderChunkLog = false;
  bool recorderFaultsEnabled = false;
  PeQuerySubmissionPolicy querySubmission{};
  std::uint32_t maxPendingCommandRecords = kDefaultMaxPendingCommandRecords;
  std::size_t maxPendingCommandBytes = kDefaultMaxPendingCommandBytes;
  std::atomic<bool> initialized{false};
};

inline PeHotKnobs peHotKnobs{};

[[gnu::noinline]] inline void dxmt9PeInitHotKnobsSlow() noexcept {
  static std::mutex initMutex;
  std::lock_guard<std::mutex> lock(initMutex);
  if (peHotKnobs.initialized.load(std::memory_order_acquire)) {
    return;
  }
  peHotKnobs.querySubmission = PeQuerySubmissionPolicy::fromOverrides(
      dxmt9::util::getenvString("DXMT9_PE_EVENT_STALL_LATCH"),
      dxmt9::util::getenvString("DXMT9_PE_OCCLUSION_STALL_HINT"));
  peHotKnobs.recorderChunkLog = dxmt9::util::getenvFlag("DXMT9_PE_RECORDER_CHUNK_LOG");
  if (const auto faultOpt = dxmt9::util::getenvOptionalString("DXMT9_PE_RECORDER_FAULT")) {
    peHotKnobs.recorderFaultsEnabled = !faultOpt->empty();
  } else {
    peHotKnobs.recorderFaultsEnabled = false;
  }
  if (const auto maxRecs = dxmt9::util::getenvU32("DXMT9_PE_CHUNK_MAX_RECORDS");
      maxRecs && *maxRecs != 0u) {
    peHotKnobs.maxPendingCommandRecords =
        std::min<std::uint32_t>(*maxRecs, PeHotKnobs::kAbsoluteMaxPendingCommandRecords);
  }
  if (const auto maxBytes = dxmt9::util::getenvU64("DXMT9_PE_CHUNK_MAX_BYTES");
      maxBytes && *maxBytes != 0u) {
    peHotKnobs.maxPendingCommandBytes = std::min<std::size_t>(
        static_cast<std::size_t>(*maxBytes), PeHotKnobs::kAbsoluteMaxPendingCommandBytes);
  }
  peHotKnobs.initialized.store(true, std::memory_order_release);
}

inline void dxmt9PeEnsureHotKnobsInitialized() noexcept {
  if (__builtin_expect(!peHotKnobs.initialized.load(std::memory_order_acquire), 0)) {
    dxmt9PeInitHotKnobsSlow();
  }
}

inline void dxmt9PeSetHotDebugLogEnabled(bool enabled) noexcept {
  peHotKnobs.debugLog = enabled;
}

// Fast unchecked readers for hot `D3D9DeviceImpl` COM methods (the constructor
// always calls `dxmt9PeEnsureHotKnobsInitialized()` before any method runs).
inline bool dxmt9PeHotDebugLogEnabledDirect() noexcept {
  return peHotKnobs.debugLog;
}

inline bool dxmt9PeHotRecorderFaultsEnabledDirect() noexcept {
  return peHotKnobs.recorderFaultsEnabled;
}

inline std::uint32_t dxmt9PeHotMaxPendingCommandRecordsDirect() noexcept {
  return peHotKnobs.maxPendingCommandRecords;
}

inline std::size_t dxmt9PeHotMaxPendingCommandBytesDirect() noexcept {
  return peHotKnobs.maxPendingCommandBytes;
}

}  // namespace dxmt9::d3d9::pe
