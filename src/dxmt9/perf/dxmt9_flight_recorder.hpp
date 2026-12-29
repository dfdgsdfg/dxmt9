// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace dxmt9::flight {

enum class EventKind : std::uint16_t {
  DeviceInit = 1,
  DeviceDestroy = 2,
  CommitSubmit = 3,
  CommitComplete = 4,
  CommitError = 5,
  PresentSubmit = 6,
  PresentComplete = 7,
  WaitTimeout = 8,
  FailStop = 9,
  PsoBuildFail = 10,
  AirPsoFallback = 11,
  WsiLayerAcquire = 12,
  ArchiveEvent = 13,
  CrashSignal = 14,
  Marker = 15,
  PresentHitch = 16,
};

enum class DumpReason : std::uint16_t {
  Manual = 0,
  GpuError = 1,
  GpuTimeout = 2,
  FailStop = 3,
  CrashSignal = 4,
  ProcessExit = 5,
};

inline constexpr std::size_t kRingCapacity = 2048u;
inline constexpr std::uint64_t kDefaultHangTimeoutMs = 10000u;

// Idempotent process-wide initialization. Reads DXMT9_FLIGHT,
// DXMT9_FLIGHT_PATH, DXMT9_FLIGHT_TIMEOUT_MS, and DXMT9_FLIGHT_NO_SIGNAL,
// prepares the dump directory/path up front so signal-time dumps allocate no
// memory, and installs a SIGABRT handler (leaving SIGSEGV/SIGBUS/SIGILL/SIGTRAP
// untouched for Wine SEH and FEX SMC traps).
void init(std::string_view exeBasename, const char* versionStr) noexcept;

// Lock-free, TSan-clean, async-signal-safe ring append. Fast-returns when
// recording is disabled.
void record(EventKind kind, std::uint64_t arg0 = 0u, std::uint64_t arg1 = 0u,
            std::uint64_t arg2 = 0u, std::int32_t code = 0) noexcept;

// Async-signal-safe dump of chronological ring contents to `<exe>.flight`.
// Non-fatal reasons (GpuError, GpuTimeout, FailStop) are throttled to at most
// once per second; Manual, CrashSignal, and ProcessExit always write.
bool dump(DumpReason reason, const char* detail = nullptr) noexcept;

std::uint64_t hangTimeoutMs() noexcept;
const char* dumpFilePath() noexcept;
bool enabled() noexcept;

const char* eventKindName(EventKind kind) noexcept;
const char* dumpReasonName(DumpReason reason) noexcept;

void configureForTest(std::string_view dumpDir, std::string_view exeName, const char* versionStr,
                      bool enabled, bool installSignalHandler = false) noexcept;
void resetForTest() noexcept;

}  // namespace dxmt9::flight
