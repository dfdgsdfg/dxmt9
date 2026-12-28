/* src/winemetal/winemetal_bridge.cpp — PE bridge bootstrap for the single
 * winemetal_dxmt9.so unixlib path.
 *
 * winemetal_dxmt9.so is the single unixlib root. It hosts the Metal runtime
 * provider, shader-service handlers, and generated device_c runtime thunks.
 * This PE bridge resolves Wine's unix-call dispatcher and forwards all
 * winemetal_dxmt9.dll exports into the paired builtin unixlib table.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include "config/config.hpp"
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cwchar>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#ifndef DXMT9_BRIDGE_PERF_COUNTERS
#define DXMT9_BRIDGE_PERF_COUNTERS 1
#endif

#if DXMT9_BRIDGE_PERF_COUNTERS
#include <array>
#include <chrono>
#endif

#include "util_dynamic_symbol.hpp"
#include "log/log.hpp"
#include "dxmt9/wineunixlib.h"
#include "dxmt9_bridge_ops.generated.h"
#include "wine_unixlib_loader.hpp"

namespace {

using WineUnixCallDispatcherVar = NTSTATUS(WINAPI*)(unixlib_handle_t handle, unsigned int code,
                                                    void* args);

enum class BridgeLocatorMode {
  Builtin,
  AppLocal,
};

extern "C" IMAGE_DOS_HEADER __ImageBase;

HMODULE bridgeModuleHandle() {
  HMODULE module = nullptr;
  if (GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(&bridgeModuleHandle), &module) &&
      module) {
    return module;
  }
  return reinterpret_cast<HMODULE>(&__ImageBase);
}

#if DXMT9_BRIDGE_PERF_COUNTERS
using dxmt9::bridge::BridgeClass;
using dxmt9::bridge::BridgeDetail;
#endif  // DXMT9_BRIDGE_PERF_COUNTERS

struct BridgeState {
  std::once_flag initialized;
  std::atomic<bool> ready{false};
  const WCHAR* module_name = L"winemetal_dxmt9.so";
#if defined(DXMT9_WINE_BUILTIN_DLL)
  BridgeLocatorMode locator_mode = BridgeLocatorMode::Builtin;
#else
  BridgeLocatorMode locator_mode = BridgeLocatorMode::AppLocal;
#endif
  HMODULE ntdll = nullptr;
  WineUnixCallDispatcherVar dispatcher = nullptr;
  dxmt9::winemetal::WineUnixlibLoader loader{};
  unixlib_module_t module = 0;
  unixlib_handle_t handle = 0;
  NTSTATUS status = DXMT9_STATUS_NOT_SUPPORTED;
  bool trace_enabled = false;
#if DXMT9_BRIDGE_PERF_COUNTERS
  bool record_perf = false;
#endif
};

#if DXMT9_BRIDGE_PERF_COUNTERS
// Plain 64-bit counters serialized under a single cold SRWLOCK so 32-bit i686
// PE builds emit zero `cmpxchg8b` / inline `lock` loops in winemetal_dxmt9.dll.
struct BridgePerfBucket {
  std::uint64_t calls = 0;
  std::uint64_t ns = 0;
  std::uint64_t maxNs = 0;
};

struct BridgePerfCounters {
  SRWLOCK lock = SRWLOCK_INIT;
  BridgePerfBucket total{};
  std::array<BridgePerfBucket, static_cast<std::size_t>(BridgeClass::Count)> classes{};
  std::array<BridgePerfBucket, static_cast<std::size_t>(BridgeDetail::Count)> details{};
  // Per-opcode buckets (generated enum size). Reported as the top rows by
  // total ns so a single hot opcode — e.g. a per-draw resource crossing —
  // is identifiable without class/detail guesswork.
  std::array<BridgePerfBucket,
             static_cast<std::size_t>(dxmt9::bridge::BridgeOpcode::dxmt9c_bridge_op_count)>
      opcodes{};
};
#endif  // DXMT9_BRIDGE_PERF_COUNTERS

BridgeState& winemetalUnixBridgeState() {
  static BridgeState state{};
  return state;
}

#if DXMT9_BRIDGE_PERF_COUNTERS
BridgePerfCounters& bridgePerfCounters() {
  static BridgePerfCounters value{};
  return value;
}

bool bridgePerfEnabledFlag() {
  static const bool value = dxmt9::util::getenvFlag("DXMT9_PERF_COUNTERS");
  return value;
}

const char* bridgeClassName(BridgeClass klass) {
  switch (klass) {
    case BridgeClass::Factory:
      return "factory";
    case BridgeClass::Lifecycle:
      return "lifecycle";
    case BridgeClass::State:
      return "state";
    case BridgeClass::Draw:
      return "draw";
    case BridgeClass::Surface:
      return "surface";
    case BridgeClass::Present:
      return "present";
    case BridgeClass::FrameWait:
      return "frame_wait";
    case BridgeClass::Resource:
      return "resource";
    case BridgeClass::Shader:
      return "shader";
    case BridgeClass::Query:
      return "query";
    case BridgeClass::Other:
      return "other";
    case BridgeClass::Count:
      break;
  }
  return "unknown";
}

const char* bridgeDetailName(BridgeDetail detail) {
  switch (detail) {
    case BridgeDetail::CommitChunk:
      return "commit_chunk";
    case BridgeDetail::Present:
      return "present_call";
    case BridgeDetail::SwapchainPresent:
      return "swapchain_present";
    case BridgeDetail::ResourceCreate:
      return "resource_create";
    case BridgeDetail::ResourceLock:
      return "resource_lock";
    case BridgeDetail::ResourceUnlock:
      return "resource_unlock";
    case BridgeDetail::QueryGetData:
      return "query_get_data";
    case BridgeDetail::FrameWait:
      return "frame_wait_call";
    case BridgeDetail::None:
    case BridgeDetail::Count:
      break;
  }
  return "unknown";
}

void addBridgePerfLocked(BridgePerfBucket& bucket, std::uint64_t nanoseconds) noexcept {
  bucket.calls += 1u;
  bucket.ns += nanoseconds;
  if (nanoseconds > bucket.maxNs) {
    bucket.maxNs = nanoseconds;
  }
}

void reportBridgePerfCounters() {
  if (!bridgePerfEnabledFlag()) {
    return;
  }

  BridgePerfCounters& counters = bridgePerfCounters();
  AcquireSRWLockExclusive(&counters.lock);
  const auto printBucket = [&](const char* name, const BridgePerfBucket& bucket) {
    std::fprintf(stderr, " bridge_%s=%llu bridge_%s_ms=%.3f bridge_%s_max_ms=%.3f", name,
                 static_cast<unsigned long long>(bucket.calls), name,
                 static_cast<double>(bucket.ns) / 1000000.0, name,
                 static_cast<double>(bucket.maxNs) / 1000000.0);
  };

  std::fprintf(stderr,
               "[dxmt9-bridge-perf] bridge_total=%llu bridge_total_ms=%.3f "
               "bridge_total_max_ms=%.3f",
               static_cast<unsigned long long>(counters.total.calls),
               static_cast<double>(counters.total.ns) / 1000000.0,
               static_cast<double>(counters.total.maxNs) / 1000000.0);

  for (std::size_t i = 0; i < static_cast<std::size_t>(BridgeClass::Count); ++i) {
    printBucket(bridgeClassName(static_cast<BridgeClass>(i)), counters.classes[i]);
  }
  for (std::size_t i = 0; i < static_cast<std::size_t>(BridgeDetail::Count); ++i) {
    const auto detail = static_cast<BridgeDetail>(i);
    if (detail == BridgeDetail::None) continue;
    printBucket(bridgeDetailName(detail), counters.details[i]);
  }
  std::fprintf(stderr, "\n");

  // Top opcodes by accumulated ns, one line so log scrapers can key on it.
  constexpr std::size_t kTopOpcodes = 12;
  std::array<std::size_t, kTopOpcodes> top{};
  std::size_t topCount = 0;
  for (std::size_t code = 0; code < counters.opcodes.size(); ++code) {
    const std::uint64_t ns = counters.opcodes[code].ns;
    if (ns == 0) {
      continue;
    }
    std::size_t insert = topCount < kTopOpcodes ? topCount : kTopOpcodes;
    while (insert > 0 && counters.opcodes[top[insert - 1]].ns < ns) {
      if (insert < kTopOpcodes) {
        top[insert] = top[insert - 1];
      }
      --insert;
    }
    if (insert < kTopOpcodes) {
      top[insert] = code;
      if (topCount < kTopOpcodes) {
        ++topCount;
      }
    }
  }
  std::fprintf(stderr, "[dxmt9-bridge-perf-opcodes]");
  for (std::size_t i = 0; i < topCount; ++i) {
    const std::size_t code = top[i];
    std::fprintf(stderr, " %s=%llu/%.3fms",
                 dxmt9::bridge::bridgeOpcodeName(static_cast<unsigned int>(code)),
                 static_cast<unsigned long long>(counters.opcodes[code].calls),
                 static_cast<double>(counters.opcodes[code].ns) / 1000000.0);
  }
  std::fprintf(stderr, "\n");
  ReleaseSRWLockExclusive(&counters.lock);
}

void ensureBridgePerfRegistered() {
  static const bool registered = [] {
    if (bridgePerfEnabledFlag()) {
      std::atexit(reportBridgePerfCounters);
    }
    return true;
  }();
  (void)registered;
}

__attribute__((noinline, cold)) void recordBridgePerf(unsigned int code,
                                                      std::uint64_t nanoseconds) {
  ensureBridgePerfRegistered();
  if (!bridgePerfEnabledFlag()) {
    return;
  }

  BridgePerfCounters& counters = bridgePerfCounters();
  AcquireSRWLockExclusive(&counters.lock);
  addBridgePerfLocked(counters.total, nanoseconds);

  const BridgeClass klass = dxmt9::bridge::classifyBridgeOpcodeClass(code);
  addBridgePerfLocked(counters.classes[static_cast<std::size_t>(klass)], nanoseconds);

  const BridgeDetail detail = dxmt9::bridge::classifyBridgeOpcodeDetail(code);
  if (detail != BridgeDetail::None) {
    addBridgePerfLocked(counters.details[static_cast<std::size_t>(detail)], nanoseconds);
  }
  if (code < static_cast<unsigned int>(dxmt9::bridge::BridgeOpcode::dxmt9c_bridge_op_count)) {
    addBridgePerfLocked(counters.opcodes[code], nanoseconds);
  }
  ReleaseSRWLockExclusive(&counters.lock);
}
#endif  // DXMT9_BRIDGE_PERF_COUNTERS

void bridgeDebugLog(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Debug, "winemetal-bridge", fmt, args);
  va_end(args);
}

void bridgeTraceLog(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Trace, "winemetal-bridge", fmt, args);
  va_end(args);
}

NTSTATUS initializeBuiltinProvider(BridgeState& state) {
  if (!state.dispatcher || !state.loader.available()) {
    return DXMT9_STATUS_NOT_SUPPORTED;
  }
  unixlib_handle_t handle = 0;
  const NTSTATUS status = state.loader.loadBuiltin(bridgeModuleHandle(), &handle);
  if (status != DXMT9_STATUS_SUCCESS) {
    return status;
  }
  state.handle = handle;
  state.module = 0;
  return DXMT9_STATUS_SUCCESS;
}

bool runtimeProviderFallbackAllowed() {
  return dxmt9::util::getenvFlag("DXMT9_ALLOW_RUNTIME_PROVIDER_FALLBACK");
}

std::wstring getEnvironmentString(const WCHAR* name) {
  const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
  if (!required) {
    return {};
  }
  std::vector<WCHAR> buffer(required);
  const DWORD length = GetEnvironmentVariableW(name, buffer.data(), required);
  if (!length || length >= required) {
    return {};
  }
  return std::wstring(buffer.data(), length);
}

std::wstring moduleSiblingPath(HMODULE module, const WCHAR* leaf) {
  constexpr DWORD kBufferLength = 32768;
  WCHAR buffer[kBufferLength] = {};
  const DWORD length = GetModuleFileNameW(module, buffer, kBufferLength);
  if (!length || length >= kBufferLength) {
    return {};
  }

  std::wstring path(buffer, length);
  const auto slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) {
    return leaf;
  }
  path.resize(slash + 1);
  path += leaf;
  return path;
}

NTSTATUS loadAppLocalUnixlib(BridgeState& state) {
  if (!state.dispatcher || !state.loader.available()) {
    return DXMT9_STATUS_NOT_SUPPORTED;
  }
  NTSTATUS last_status = DXMT9_STATUS_DLL_NOT_FOUND;

  const std::wstring env_path = getEnvironmentString(L"DXMT9_WINEMETAL_SO");
  if (!env_path.empty()) {
    last_status = state.loader.loadExplicitPath(env_path, "env", &state.module, &state.handle);
    if (last_status == DXMT9_STATUS_SUCCESS) {
      return last_status;
    }
  }

  const std::wstring module_path = moduleSiblingPath(bridgeModuleHandle(), L"winemetal_dxmt9.so");
  last_status =
      state.loader.loadExplicitPath(module_path, "module-dir", &state.module, &state.handle);
  if (last_status == DXMT9_STATUS_SUCCESS) {
    return last_status;
  }

  const std::wstring exe_path = moduleSiblingPath(nullptr, L"winemetal_dxmt9.so");
  last_status = state.loader.loadExplicitPath(exe_path, "exe-dir", &state.module, &state.handle);
  if (last_status == DXMT9_STATUS_SUCCESS) {
    return last_status;
  }

  if (runtimeProviderFallbackAllowed()) {
    const std::wstring name = L"winemetal_dxmt9.so";
    const UNICODE_STRING unixlib_name =
        dxmt9::winemetal::WineUnixlibLoader::makeUnicodeString(name);
    last_status =
        state.loader.loadByName(unixlib_name, "runtime-by-name", &state.module, &state.handle);
    if (last_status == DXMT9_STATUS_SUCCESS) {
      return last_status;
    }
  } else {
    bridgeDebugLog(
        "provider candidate[runtime-by-name]: skipped; DXMT9_ALLOW_RUNTIME_PROVIDER_FALLBACK is "
        "not set");
  }

  return last_status;
}

void initializeBridgeState(BridgeState& state) {
  state.ntdll = GetModuleHandleW(L"ntdll.dll");
  bridgeDebugLog("initialize(%ls): ntdll=%p", state.module_name, state.ntdll);
  if (!state.ntdll) {
    state.status = DXMT9_STATUS_DLL_NOT_FOUND;
    return;
  }

  const auto dispatcher_export = dxmt9::util::resolveModuleSymbol<void*>(
      reinterpret_cast<void*>(state.ntdll), "__wine_unix_call_dispatcher");
  bridgeDebugLog("initialize(%ls): dispatcher export=%p", state.module_name, dispatcher_export);
  if (dispatcher_export) {
    state.dispatcher = *reinterpret_cast<WineUnixCallDispatcherVar*>(dispatcher_export);
    bridgeDebugLog("initialize(%ls): dispatcher=%p", state.module_name,
                   reinterpret_cast<void*>(state.dispatcher));
  }

  state.loader = dxmt9::winemetal::WineUnixlibLoader::probe(state.ntdll);
  if (!state.dispatcher || !state.loader.available()) {
    state.status = DXMT9_STATUS_NOT_SUPPORTED;
    bridgeDebugLog("initialize(%ls): missing dispatcher=%p or WineUnixlibLoader capabilities=0x%x",
                   state.module_name, reinterpret_cast<void*>(state.dispatcher),
                   static_cast<unsigned>(state.loader.capabilities));
    return;
  }

  if (state.locator_mode == BridgeLocatorMode::Builtin) {
    state.status = initializeBuiltinProvider(state);
    if (state.status == DXMT9_STATUS_SUCCESS) {
      bridgeDebugLog("initialize(%ls): builtin provider handle=0x%llx dispatcher=%p",
                     state.module_name, static_cast<unsigned long long>(state.handle),
                     reinterpret_cast<void*>(state.dispatcher));
      return;
    }
    bridgeDebugLog(
        "initialize(%ls): builtin lookup failed status=0x%08lx; trying app-local candidates",
        state.module_name, static_cast<unsigned long>(state.status));
  }

  state.status = loadAppLocalUnixlib(state);
  bridgeDebugLog("initialize(%ls): final status=0x%08lx module=0x%llx handle=0x%llx dispatcher=%p",
                 state.module_name, static_cast<unsigned long>(state.status),
                 static_cast<unsigned long long>(state.module),
                 static_cast<unsigned long long>(state.handle),
                 reinterpret_cast<void*>(state.dispatcher));
}

void initializeWinemetalUnixBridge() {
  auto& state = winemetalUnixBridgeState();
  state.trace_enabled = dxmt9::util::shouldLog(dxmt9::util::LogLevel::Trace);
#if DXMT9_BRIDGE_PERF_COUNTERS
  state.record_perf = bridgePerfEnabledFlag();
#endif
  initializeBridgeState(state);
}

NTSTATUS ensureBridgeReady(BridgeState& state, void (*initializer)()) {
  if (state.ready.load(std::memory_order_acquire)) [[likely]] {
    return state.status;
  }
  std::call_once(state.initialized, [&]() {
    initializer();
    state.ready.store(true, std::memory_order_release);
  });
  return state.status;
}

__attribute__((noinline, cold)) NTSTATUS winemetalUnixCallSlow(BridgeState& state,
                                                               unsigned int code, void* args) {
  const NTSTATUS status = ensureBridgeReady(state, initializeWinemetalUnixBridge);
  if (status != DXMT9_STATUS_SUCCESS) {
    bridgeDebugLog("dxmt9_winemetal_unix_call: bridge not ready status=0x%08lx",
                   static_cast<unsigned long>(status));
    return status;
  }
  if (state.trace_enabled) [[unlikely]] {
    bridgeTraceLog("dxmt9_winemetal_unix_call: handle=0x%llx code=%u dispatcher=%p",
                   static_cast<unsigned long long>(state.handle), code,
                   reinterpret_cast<void*>(state.dispatcher));
  }
#if DXMT9_BRIDGE_PERF_COUNTERS
  const bool record_perf = state.record_perf;
  const auto start =
      record_perf ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  const NTSTATUS call_status = state.dispatcher(state.handle, code, args);
  if (record_perf) [[unlikely]] {
    const auto end = std::chrono::steady_clock::now();
    const auto nanoseconds = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
    recordBridgePerf(code, nanoseconds);
  }
#else
  const NTSTATUS call_status = state.dispatcher(state.handle, code, args);
#endif  // DXMT9_BRIDGE_PERF_COUNTERS
  if (call_status != DXMT9_STATUS_SUCCESS) {
    bridgeDebugLog("dxmt9_winemetal_unix_call: code=%u args=%p status=0x%08lx", code, args,
                   static_cast<unsigned long>(call_status));
  }
  return call_status;
}

}  // namespace

extern "C" NTSTATUS dxmt9_winemetal_unix_call(unsigned int code, void* args) {
  auto& state = winemetalUnixBridgeState();
#if DXMT9_BRIDGE_PERF_COUNTERS
  const bool fast_eligible = state.ready.load(std::memory_order_acquire) &&
                             state.status == DXMT9_STATUS_SUCCESS && !state.trace_enabled &&
                             !state.record_perf;
#else
  const bool fast_eligible = state.ready.load(std::memory_order_acquire) &&
                             state.status == DXMT9_STATUS_SUCCESS && !state.trace_enabled;
#endif
  if (fast_eligible) [[likely]] {
    const NTSTATUS call_status = state.dispatcher(state.handle, code, args);
    if (call_status == DXMT9_STATUS_SUCCESS) [[likely]] {
      return DXMT9_STATUS_SUCCESS;
    }
    bridgeDebugLog("dxmt9_winemetal_unix_call: code=%u args=%p status=0x%08lx", code, args,
                   static_cast<unsigned long>(call_status));
    return call_status;
  }
  return winemetalUnixCallSlow(state, code, args);
}
