// SPDX-License-Identifier: LGPL-2.1-or-later
#include "perf/dxmt9_flight_recorder.hpp"

#include "config/config.hpp"
#include "log/log.hpp"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace dxmt9::flight {

namespace {

static_assert((kRingCapacity & (kRingCapacity - 1u)) == 0u, "kRingCapacity must be power of two");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
              "flight recorder requires lock-free 64-bit atomics");

inline constexpr std::uint64_t kNonFatalDumpThrottleNs = 1'000'000'000ull;

struct alignas(64) Slot {
  std::atomic<std::uint64_t> seq;
  std::atomic<std::uint64_t> timestampNs;
  std::atomic<std::uint64_t> tid;
  std::atomic<std::uint64_t> meta;
  std::atomic<std::uint64_t> arg0;
  std::atomic<std::uint64_t> arg1;
  std::atomic<std::uint64_t> arg2;
};

Slot gSlots[kRingCapacity]{};
std::atomic<std::uint64_t> gWriteSeq{0u};
std::atomic<std::uint64_t> gLastNonFatalDumpNs{0u};
std::atomic<std::uint64_t> gHangTimeoutMs{kDefaultHangTimeoutMs};
std::atomic<bool> gEnabled{false};
std::atomic<bool> gExitDumpRegistered{false};
std::atomic_flag gDumping = ATOMIC_FLAG_INIT;

std::mutex gInitMutex;
bool gInitialized = false;
bool gSignalInstalled = false;
struct sigaction gPrevSigabrt{};

char gDumpFilePath[512]{};
char gExeName[128]{};
char gVersionStr[64]{};

std::uint64_t monotonicNs() noexcept {
#if defined(__APPLE__)
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
  struct timespec ts{};
  ::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ull +
         static_cast<std::uint64_t>(ts.tv_nsec);
#endif
}

std::uint64_t currentTid() noexcept {
  thread_local std::uint64_t cachedTid = 0u;
  if (cachedTid == 0u) {
#if defined(__APPLE__)
    std::uint64_t tid = 0u;
    if (::pthread_threadid_np(nullptr, &tid) == 0 && tid != 0u) {
      cachedTid = tid;
    } else {
      cachedTid = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(::pthread_self()));
    }
#else
    cachedTid = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(::pthread_self()));
#endif
  }
  return cachedTid;
}

void copyBounded(char* dst, std::size_t dstSize, std::string_view src) noexcept {
  if (dstSize == 0u) return;
  const std::size_t n = src.size() < (dstSize - 1u) ? src.size() : (dstSize - 1u);
  if (n > 0u) {
    std::memcpy(dst, src.data(), n);
  }
  dst[n] = '\0';
}

void sanitizeExeName(std::string_view raw, char* dst, std::size_t dstSize) noexcept {
  if (dstSize == 0u) return;
  const auto slashPos = raw.find_last_of("/\\");
  if (slashPos != std::string_view::npos) {
    raw.remove_prefix(slashPos + 1u);
  }
  if (raw.size() >= 4u) {
    const std::string_view tail = raw.substr(raw.size() - 4u);
    if (tail[0] == '.' && std::tolower(static_cast<unsigned char>(tail[1])) == 'e' &&
        std::tolower(static_cast<unsigned char>(tail[2])) == 'x' &&
        std::tolower(static_cast<unsigned char>(tail[3])) == 'e') {
      raw.remove_suffix(4u);
    }
  }
  std::size_t out = 0u;
  for (char rawCh : raw) {
    if (out + 1u >= dstSize) break;
    const unsigned char ch = static_cast<unsigned char>(rawCh);
    if (std::isalnum(ch)) {
      dst[out++] = static_cast<char>(std::tolower(ch));
    } else if (ch == '-' || ch == '_') {
      dst[out++] = static_cast<char>(ch);
    } else if (ch == '.' || std::isspace(ch)) {
      if (out > 0u && dst[out - 1u] != '_') {
        dst[out++] = '_';
      }
    }
  }
  while (out > 0u && (dst[out - 1u] == '_' || dst[out - 1u] == '-')) {
    --out;
  }
  if (out == 0u) {
    copyBounded(dst, dstSize, "dxmt9");
    return;
  }
  dst[out] = '\0';
}

bool mkdirRecursive(const std::string& path) noexcept {
  if (path.empty()) return false;
  if (::mkdir(path.c_str(), 0755) == 0) return true;
  if (errno == EEXIST) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
  }
  if (errno != ENOENT) return false;
  const auto slash = path.find_last_of('/');
  if (slash == std::string::npos || slash == 0u) return false;
  if (!mkdirRecursive(path.substr(0u, slash))) return false;
  return ::mkdir(path.c_str(), 0755) == 0 || errno == EEXIST;
}

std::string resolveDumpDir() {
  if (const auto explicitDir = util::getenvOptionalString("DXMT9_FLIGHT_PATH");
      explicitDir && !explicitDir->empty()) {
    if (mkdirRecursive(*explicitDir)) {
      return *explicitDir;
    }
  }
  if (const auto home = util::getenvOptionalString("HOME"); home && !home->empty()) {
    std::string dir = *home;
    if (dir.back() == '/') dir.pop_back();
    dir.append("/Library/Logs/dxmt9");
    if (mkdirRecursive(dir)) {
      return dir;
    }
  }
  std::string fallback = "/tmp/dxmt9-flight";
  if (mkdirRecursive(fallback)) {
    return fallback;
  }
  return {};
}

void buildDumpFilePath(std::string_view dir, const char* exeName) noexcept {
  if (dir.empty() || !exeName || exeName[0] == '\0') {
    gDumpFilePath[0] = '\0';
    return;
  }
  std::string_view trimmed = dir;
  while (!trimmed.empty() && trimmed.back() == '/') {
    trimmed.remove_suffix(1u);
  }
  const std::string_view exe(exeName);
  constexpr std::string_view kSuffix = ".flight";
  const std::size_t total = trimmed.size() + 1u + exe.size() + kSuffix.size();
  if (total + 1u > sizeof(gDumpFilePath)) {
    gDumpFilePath[0] = '\0';
    return;
  }
  std::size_t pos = 0u;
  std::memcpy(gDumpFilePath + pos, trimmed.data(), trimmed.size());
  pos += trimmed.size();
  gDumpFilePath[pos++] = '/';
  std::memcpy(gDumpFilePath + pos, exe.data(), exe.size());
  pos += exe.size();
  std::memcpy(gDumpFilePath + pos, kSuffix.data(), kSuffix.size());
  pos += kSuffix.size();
  gDumpFilePath[pos] = '\0';
}

bool parseTimeoutMs(const char* env, std::uint64_t& outMs) noexcept {
  if (!env || env[0] == '\0' || !std::isdigit(static_cast<unsigned char>(env[0]))) {
    return false;
  }
  char* end = nullptr;
  errno = 0;
  const unsigned long long parsed = std::strtoull(env, &end, 10);
  if (end == env || errno == ERANGE || (end && *end != '\0')) {
    return false;
  }
  outMs = static_cast<std::uint64_t>(parsed);
  return true;
}

class SafeWriter {
public:
  explicit SafeWriter(int fd) noexcept : fd_(fd) {}

  void putChar(char c) noexcept {
    if (pos_ == sizeof(buf_)) {
      flush();
    }
    buf_[pos_++] = c;
  }

  void putStr(const char* s) noexcept {
    if (!s) return;
    while (*s != '\0') {
      putChar(*s++);
    }
  }

  void putDec(std::uint64_t v) noexcept {
    char tmp[24];
    std::size_t n = 0u;
    do {
      tmp[n++] = static_cast<char>('0' + (v % 10u));
      v /= 10u;
    } while (v != 0u && n < sizeof(tmp));
    while (n > 0u) {
      putChar(tmp[--n]);
    }
  }

  void putSignedDec(std::int32_t v) noexcept {
    if (v < 0) {
      putChar('-');
      const std::uint64_t mag = static_cast<std::uint64_t>(-static_cast<std::int64_t>(v));
      putDec(mag);
      return;
    }
    putDec(static_cast<std::uint64_t>(v));
  }

  void putHex(std::uint64_t v) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    putStr("0x");
    char tmp[16];
    std::size_t n = 0u;
    do {
      tmp[n++] = kHex[v & 0xfu];
      v >>= 4u;
    } while (v != 0u && n < sizeof(tmp));
    while (n > 0u) {
      putChar(tmp[--n]);
    }
  }

  void flush() noexcept {
    std::size_t written = 0u;
    while (written < pos_) {
      const ssize_t rc = ::write(fd_, buf_ + written, pos_ - written);
      if (rc > 0) {
        written += static_cast<std::size_t>(rc);
      } else if (rc < 0 && errno == EINTR) {
        continue;
      } else {
        break;
      }
    }
    pos_ = 0u;
  }

private:
  int fd_ = -1;
  std::size_t pos_ = 0u;
  char buf_[4096]{};
};

void onProcessExit() noexcept {
  (void)dump(DumpReason::ProcessExit, "atexit");
}

void handleAbortSignal(int sig, siginfo_t* info, void* /*uctx*/) noexcept {
  const std::uint64_t siCode = info ? static_cast<std::uint64_t>(info->si_code) : 0u;
  const std::uint64_t siAddr =
      info ? static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(info->si_addr)) : 0u;
  record(EventKind::CrashSignal, static_cast<std::uint64_t>(sig), siCode, siAddr, sig);
  (void)dump(DumpReason::CrashSignal, "sigabrt");
  ::sigaction(sig, &gPrevSigabrt, nullptr);
  ::raise(sig);
}

void installSigabrtHandlerLocked() noexcept {
  if (gSignalInstalled) return;
  struct sigaction sa{};
  sa.sa_sigaction = &handleAbortSignal;
  sa.sa_flags = SA_SIGINFO;
  sigemptyset(&sa.sa_mask);
  if (::sigaction(SIGABRT, &sa, &gPrevSigabrt) == 0) {
    gSignalInstalled = true;
  }
}

void restoreSigabrtHandlerLocked() noexcept {
  if (!gSignalInstalled) return;
  (void)::sigaction(SIGABRT, &gPrevSigabrt, nullptr);
  std::memset(&gPrevSigabrt, 0, sizeof(gPrevSigabrt));
  gSignalInstalled = false;
}

bool isThrottledReason(DumpReason reason) noexcept {
  switch (reason) {
    case DumpReason::GpuError:
    case DumpReason::GpuTimeout:
    case DumpReason::FailStop:
      return true;
    case DumpReason::Manual:
    case DumpReason::CrashSignal:
    case DumpReason::ProcessExit:
      return false;
  }
  return true;
}

struct CapturedEvent {
  std::uint64_t seq = 0u;
  std::uint64_t timestampNs = 0u;
  std::uint64_t tid = 0u;
  EventKind kind = EventKind::Marker;
  std::int32_t code = 0;
  std::uint64_t arg0 = 0u;
  std::uint64_t arg1 = 0u;
  std::uint64_t arg2 = 0u;
};

}  // namespace

const char* eventKindName(EventKind kind) noexcept {
  switch (kind) {
    case EventKind::DeviceInit:
      return "DeviceInit";
    case EventKind::DeviceDestroy:
      return "DeviceDestroy";
    case EventKind::CommitSubmit:
      return "CommitSubmit";
    case EventKind::CommitComplete:
      return "CommitComplete";
    case EventKind::CommitError:
      return "CommitError";
    case EventKind::PresentSubmit:
      return "PresentSubmit";
    case EventKind::PresentComplete:
      return "PresentComplete";
    case EventKind::WaitTimeout:
      return "WaitTimeout";
    case EventKind::FailStop:
      return "FailStop";
    case EventKind::PsoBuildFail:
      return "PsoBuildFail";
    case EventKind::AirPsoFallback:
      return "AirPsoFallback";
    case EventKind::WsiLayerAcquire:
      return "WsiLayerAcquire";
    case EventKind::ArchiveEvent:
      return "ArchiveEvent";
    case EventKind::CrashSignal:
      return "CrashSignal";
    case EventKind::Marker:
      return "Marker";
    case EventKind::PresentHitch:
      return "PresentHitch";
  }
  return "Unknown";
}

const char* dumpReasonName(DumpReason reason) noexcept {
  switch (reason) {
    case DumpReason::Manual:
      return "manual";
    case DumpReason::GpuError:
      return "gpu_error";
    case DumpReason::GpuTimeout:
      return "gpu_timeout";
    case DumpReason::FailStop:
      return "fail_stop";
    case DumpReason::CrashSignal:
      return "crash_signal";
    case DumpReason::ProcessExit:
      return "process_exit";
  }
  return "unknown";
}

void init(std::string_view exeBasename, const char* versionStr) noexcept {
  try {
    std::lock_guard lock(gInitMutex);
    if (gInitialized) {
      if ((gExeName[0] == '\0' || std::strcmp(gExeName, "dxmt9") == 0) && !exeBasename.empty()) {
        sanitizeExeName(exeBasename, gExeName, sizeof(gExeName));
        const std::string dir = resolveDumpDir();
        buildDumpFilePath(dir, gExeName);
      }
      if (gVersionStr[0] == '\0' && versionStr) {
        copyBounded(gVersionStr, sizeof(gVersionStr), versionStr);
      }
      return;
    }

    bool enable = true;
    bool dumpOnExit = false;
    if (const auto flightEnv = util::getenvOptionalString("DXMT9_FLIGHT");
        flightEnv && !flightEnv->empty()) {
      std::string token;
      token.reserve(flightEnv->size());
      for (char c : *flightEnv) {
        token.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
      }
      if (token == "0" || token == "off" || token == "disabled") {
        enable = false;
      } else if (token == "exit") {
        dumpOnExit = true;
      }
    }

    std::uint64_t timeoutMs = kDefaultHangTimeoutMs;
    if (const auto timeoutEnv = util::getenvOptionalString("DXMT9_FLIGHT_TIMEOUT_MS");
        timeoutEnv && !timeoutEnv->empty()) {
      std::uint64_t parsed = 0u;
      if (parseTimeoutMs(timeoutEnv->c_str(), parsed)) {
        timeoutMs = parsed;
      }
    }
    gHangTimeoutMs.store(timeoutMs, std::memory_order_release);

    sanitizeExeName(exeBasename, gExeName, sizeof(gExeName));
    copyBounded(gVersionStr, sizeof(gVersionStr), versionStr ? versionStr : "unknown");

    if (enable) {
      const std::string dir = resolveDumpDir();
      buildDumpFilePath(dir, gExeName);
      if (gDumpFilePath[0] == '\0') {
        enable = false;
      }
    }

    gEnabled.store(enable, std::memory_order_release);
    if (enable && dumpOnExit && !gExitDumpRegistered.exchange(true, std::memory_order_acq_rel)) {
      (void)std::atexit(&onProcessExit);
    }
    if (enable && !util::getenvFlag("DXMT9_FLIGHT_NO_SIGNAL")) {
      installSigabrtHandlerLocked();
    }
    gInitialized = true;
  } catch (...) {
    gEnabled.store(false, std::memory_order_release);
  }
}

void record(EventKind kind, std::uint64_t arg0, std::uint64_t arg1, std::uint64_t arg2,
            std::int32_t code) noexcept {
  if (!gEnabled.load(std::memory_order_relaxed)) {
    return;
  }
  const std::uint64_t s = gWriteSeq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
  Slot& slot = gSlots[(s - 1u) & (kRingCapacity - 1u)];
  const std::uint64_t meta = static_cast<std::uint64_t>(static_cast<std::uint16_t>(kind)) |
                             (static_cast<std::uint64_t>(static_cast<std::uint32_t>(code)) << 32u);
  slot.seq.store((s << 1u) | 1u, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  slot.timestampNs.store(monotonicNs(), std::memory_order_relaxed);
  slot.tid.store(currentTid(), std::memory_order_relaxed);
  slot.meta.store(meta, std::memory_order_relaxed);
  slot.arg0.store(arg0, std::memory_order_relaxed);
  slot.arg1.store(arg1, std::memory_order_relaxed);
  slot.arg2.store(arg2, std::memory_order_relaxed);
  slot.seq.store(s << 1u, std::memory_order_release);
}

bool dump(DumpReason reason, const char* detail) noexcept {
  if (!gEnabled.load(std::memory_order_acquire) && reason != DumpReason::Manual) {
    return false;
  }
  if (gDumpFilePath[0] == '\0') {
    return false;
  }

  if (isThrottledReason(reason)) {
    const std::uint64_t now = monotonicNs();
    std::uint64_t last = gLastNonFatalDumpNs.load(std::memory_order_acquire);
    while (true) {
      if (last != 0u && now >= last && (now - last) < kNonFatalDumpThrottleNs) {
        return false;
      }
      if (gLastNonFatalDumpNs.compare_exchange_weak(last, now, std::memory_order_acq_rel,
                                                    std::memory_order_acquire)) {
        break;
      }
    }
  }

  if (gDumping.test_and_set(std::memory_order_acquire)) {
    return false;
  }
  struct DumpGuard {
    ~DumpGuard() noexcept { gDumping.clear(std::memory_order_release); }
  } guard;

  const int fd = ::open(gDumpFilePath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    return false;
  }

  SafeWriter w(fd);
  const std::uint64_t head = gWriteSeq.load(std::memory_order_acquire);
  const std::uint64_t start = head > kRingCapacity ? (head - kRingCapacity + 1u) : 1u;

  w.putStr("# dxmt9 flight record\n");
  w.putStr("version=");
  w.putStr(gVersionStr[0] != '\0' ? gVersionStr : "unknown");
  w.putStr("\nexe=");
  w.putStr(gExeName[0] != '\0' ? gExeName : "dxmt9");
  w.putStr("\npid=");
  w.putDec(static_cast<std::uint64_t>(::getpid()));
  w.putStr("\nreason=");
  w.putStr(dumpReasonName(reason));
  if (detail && detail[0] != '\0') {
    w.putStr("\ndetail=");
    w.putStr(detail);
  }
  w.putStr("\nwrite_seq=");
  w.putDec(head);
  w.putStr("\n---\n");

  std::uint32_t eventCount = 0u;
  for (std::uint64_t s = start; s <= head; ++s) {
    const Slot& slot = gSlots[(s - 1u) & (kRingCapacity - 1u)];
    const std::uint64_t expected = s << 1u;
    const std::uint64_t s1 = slot.seq.load(std::memory_order_acquire);
    if (s1 != expected) {
      continue;
    }
    CapturedEvent ev{};
    ev.seq = s;
    ev.timestampNs = slot.timestampNs.load(std::memory_order_relaxed);
    ev.tid = slot.tid.load(std::memory_order_relaxed);
    const std::uint64_t meta = slot.meta.load(std::memory_order_relaxed);
    ev.arg0 = slot.arg0.load(std::memory_order_relaxed);
    ev.arg1 = slot.arg1.load(std::memory_order_relaxed);
    ev.arg2 = slot.arg2.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint64_t s2 = slot.seq.load(std::memory_order_relaxed);
    if (s2 != s1) {
      continue;
    }
    ev.kind = static_cast<EventKind>(meta & 0xffffu);
    ev.code = static_cast<std::int32_t>(static_cast<std::uint32_t>(meta >> 32u));

    w.putStr("seq=");
    w.putDec(ev.seq);
    w.putStr(" ts_ns=");
    w.putDec(ev.timestampNs);
    w.putStr(" tid=");
    w.putHex(ev.tid);
    w.putStr(" kind=");
    w.putStr(eventKindName(ev.kind));
    w.putStr(" code=");
    w.putSignedDec(ev.code);
    w.putStr(" arg0=");
    w.putHex(ev.arg0);
    w.putStr(" arg1=");
    w.putHex(ev.arg1);
    w.putStr(" arg2=");
    w.putHex(ev.arg2);
    w.putChar('\n');
    ++eventCount;
  }
  w.flush();
  ::close(fd);

  if (reason == DumpReason::CrashSignal) {
    SafeWriter err(STDERR_FILENO);
    err.putStr("[dxmt9-flight] wrote crash flight record: ");
    err.putStr(gDumpFilePath);
    err.putChar('\n');
    err.flush();
  } else {
    util::logf(util::LogLevel::Warn, "dxmt9-flight",
               "wrote flight record (%u events, reason=%s): %s", static_cast<unsigned>(eventCount),
               dumpReasonName(reason), gDumpFilePath);
  }
  return true;
}

std::uint64_t hangTimeoutMs() noexcept {
  return gHangTimeoutMs.load(std::memory_order_acquire);
}

const char* dumpFilePath() noexcept {
  return gDumpFilePath;
}

bool enabled() noexcept {
  return gEnabled.load(std::memory_order_acquire);
}

void configureForTest(std::string_view dumpDir, std::string_view exeName, const char* versionStr,
                      bool enable, bool installSignalHandler) noexcept {
  std::lock_guard lock(gInitMutex);
  sanitizeExeName(exeName, gExeName, sizeof(gExeName));
  copyBounded(gVersionStr, sizeof(gVersionStr), versionStr ? versionStr : "test");
  buildDumpFilePath(dumpDir, gExeName);
  gLastNonFatalDumpNs.store(0u, std::memory_order_release);
  gEnabled.store(enable, std::memory_order_release);
  gInitialized = true;
  if (installSignalHandler) {
    installSigabrtHandlerLocked();
  } else {
    restoreSigabrtHandlerLocked();
  }
}

void resetForTest() noexcept {
  std::lock_guard lock(gInitMutex);
  restoreSigabrtHandlerLocked();
  gEnabled.store(false, std::memory_order_release);
  gWriteSeq.store(0u, std::memory_order_release);
  gLastNonFatalDumpNs.store(0u, std::memory_order_release);
  gHangTimeoutMs.store(kDefaultHangTimeoutMs, std::memory_order_release);
  for (std::size_t i = 0u; i < kRingCapacity; ++i) {
    gSlots[i].seq.store(0u, std::memory_order_relaxed);
    gSlots[i].timestampNs.store(0u, std::memory_order_relaxed);
    gSlots[i].tid.store(0u, std::memory_order_relaxed);
    gSlots[i].meta.store(0u, std::memory_order_relaxed);
    gSlots[i].arg0.store(0u, std::memory_order_relaxed);
    gSlots[i].arg1.store(0u, std::memory_order_relaxed);
    gSlots[i].arg2.store(0u, std::memory_order_relaxed);
  }
  gDumpFilePath[0] = '\0';
  gExeName[0] = '\0';
  gVersionStr[0] = '\0';
  gInitialized = false;
}

}  // namespace dxmt9::flight
