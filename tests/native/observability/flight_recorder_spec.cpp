#include "perf/dxmt9_flight_recorder.hpp"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void check(bool cond, const char* msg) {
  if (!cond) {
    throw TestFailure(msg);
  }
}

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const char* name) {
    path = std::filesystem::temp_directory_path() /
           (std::string(name) + "_" + std::to_string(static_cast<long>(::getpid())));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

std::string readFile(const std::filesystem::path& p) {
  std::ifstream in(p);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

struct ParsedEvent {
  std::uint64_t seq = 0u;
  std::string kind;
  std::int32_t code = 0;
  std::uint64_t arg0 = 0u;
  std::uint64_t arg1 = 0u;
  std::uint64_t arg2 = 0u;
};

std::vector<ParsedEvent> parseEvents(const std::string& content) {
  std::vector<ParsedEvent> events;
  std::istringstream in(content);
  std::string line;
  bool pastSep = false;
  static const std::regex kLineRe(
      R"(^seq=(\d+) ts_ns=(\d+) tid=0x([0-9a-f]+) kind=([A-Za-z]+) code=(-?\d+) arg0=0x([0-9a-f]+) arg1=0x([0-9a-f]+) arg2=0x([0-9a-f]+)$)");
  while (std::getline(in, line)) {
    if (line == "---") {
      pastSep = true;
      continue;
    }
    if (!pastSep || line.empty()) continue;
    std::smatch m;
    check(std::regex_match(line, m, kLineRe), "flight event line failed to match format");
    ParsedEvent ev{};
    ev.seq = std::stoull(m[1].str());
    ev.kind = m[4].str();
    ev.code = std::stoi(m[5].str());
    ev.arg0 = std::stoull(m[6].str(), nullptr, 16);
    ev.arg1 = std::stoull(m[7].str(), nullptr, 16);
    ev.arg2 = std::stoull(m[8].str(), nullptr, 16);
    events.push_back(std::move(ev));
  }
  return events;
}

void testBasicRecordingAndManualDump() {
  TempDir dir("dxmt9_flight_basic");
  dxmt9::flight::resetForTest();
  dxmt9::flight::configureForTest(dir.path.string(), "MyGame.exe", "0.2.2-test", true);

  dxmt9::flight::record(dxmt9::flight::EventKind::DeviceInit, 3u, 1u, 0u);
  dxmt9::flight::record(dxmt9::flight::EventKind::CommitSubmit, 0x10u, 2u, 1u, -7);
  dxmt9::flight::record(dxmt9::flight::EventKind::PresentHitch, 0x200030ull, 0x400050ull,
                        0x600070ull, 3);
  check(dxmt9::flight::dump(dxmt9::flight::DumpReason::Manual, "unit-check"),
        "manual dump must succeed");

  const std::filesystem::path file(dxmt9::flight::dumpFilePath());
  check(file.filename() == "mygame.flight", "dump filename must be sanitized exe + .flight");
  const std::string content = readFile(file);
  check(content.find("version=0.2.2-test\n") != std::string::npos, "missing version header");
  check(content.find("exe=mygame\n") != std::string::npos, "missing exe header");
  check(content.find("reason=manual\n") != std::string::npos, "missing reason header");
  check(content.find("detail=unit-check\n") != std::string::npos, "missing detail header");

  const auto events = parseEvents(content);
  check(events.size() == 3u, "expected 3 recorded events");
  check(events[0].seq == 1u && events[0].kind == "DeviceInit" && events[0].arg0 == 3u &&
            events[0].arg1 == 1u,
        "first event mismatch");
  check(events[1].seq == 2u && events[1].kind == "CommitSubmit" && events[1].code == -7 &&
            events[1].arg0 == 0x10u && events[1].arg1 == 2u && events[1].arg2 == 1u,
        "second event mismatch");
  check(events[2].seq == 3u && events[2].kind == "PresentHitch" && events[2].code == 3 &&
            events[2].arg0 == 0x200030ull && events[2].arg1 == 0x400050ull &&
            events[2].arg2 == 0x600070ull,
        "third event (PresentHitch) mismatch");
}

void testRingWraparound() {
  TempDir dir("dxmt9_flight_wrap");
  dxmt9::flight::resetForTest();
  dxmt9::flight::configureForTest(dir.path.string(), "Wrap.exe", "0.2.2", true);

  constexpr std::size_t kTotal = dxmt9::flight::kRingCapacity + 350u;
  for (std::size_t i = 0u; i < kTotal; ++i) {
    dxmt9::flight::record(dxmt9::flight::EventKind::Marker, static_cast<std::uint64_t>(i),
                          static_cast<std::uint64_t>(i * 2u), 0u);
  }
  check(dxmt9::flight::dump(dxmt9::flight::DumpReason::Manual, "wrap"), "wrap dump must succeed");
  const auto events = parseEvents(readFile(dxmt9::flight::dumpFilePath()));
  check(events.size() == dxmt9::flight::kRingCapacity,
        "wrapped dump must contain exactly kRingCapacity events");
  check(events.front().seq == 351u && events.back().seq == kTotal,
        "wrapped dump must retain latest sequence window");
  for (std::size_t i = 1u; i < events.size(); ++i) {
    check(events[i].seq == events[i - 1u].seq + 1u, "wrapped seq must strictly increase");
  }
}

void testConcurrentWritersAndDumper() {
  TempDir dir("dxmt9_flight_mt");
  dxmt9::flight::resetForTest();
  dxmt9::flight::configureForTest(dir.path.string(), "RaceApp.exe", "0.2.2", true);

  constexpr std::uint64_t kMask = 0x5a5a5a5aull;
  std::atomic<bool> done{false};
  std::vector<std::thread> writers;
  for (std::uint64_t t = 0u; t < 4u; ++t) {
    writers.emplace_back([t] {
      for (std::uint64_t i = 0u; i < 4000u; ++i) {
        const std::uint64_t v = (t << 32u) | i;
        dxmt9::flight::record(dxmt9::flight::EventKind::Marker, v, v ^ kMask, t);
      }
    });
  }
  std::thread dumper([&done] {
    while (!done.load(std::memory_order_acquire)) {
      (void)dxmt9::flight::dump(dxmt9::flight::DumpReason::Manual, "concurrent");
    }
  });
  for (auto& w : writers)
    w.join();
  done.store(true, std::memory_order_release);
  dumper.join();

  check(dxmt9::flight::dump(dxmt9::flight::DumpReason::Manual, "final"), "final dump failed");
  const auto events = parseEvents(readFile(dxmt9::flight::dumpFilePath()));
  check(!events.empty(), "expected non-empty concurrent flight dump");
  for (const auto& ev : events) {
    check(ev.arg1 == (ev.arg0 ^ kMask), "torn record detected in concurrent flight dump");
  }
}

void testDisabledAndThrottle() {
  TempDir dir("dxmt9_flight_throttle");
  dxmt9::flight::resetForTest();
  dxmt9::flight::configureForTest(dir.path.string(), "Quiet.exe", "0.2.2", false);
  dxmt9::flight::record(dxmt9::flight::EventKind::Marker, 1u, 2u, 3u);
  check(!dxmt9::flight::dump(dxmt9::flight::DumpReason::GpuError, "disabled"),
        "non-manual dump while disabled must return false");
  check(!std::filesystem::exists(dxmt9::flight::dumpFilePath()),
        "disabled dump must not create file");

  dxmt9::flight::resetForTest();
  dxmt9::flight::configureForTest(dir.path.string(), "Throttle.exe", "0.2.2", true);
  check(dxmt9::flight::dump(dxmt9::flight::DumpReason::GpuError, "first"),
        "first non-fatal dump must succeed");
  check(!dxmt9::flight::dump(dxmt9::flight::DumpReason::GpuError, "second"),
        "immediate second non-fatal dump must be throttled");
  check(dxmt9::flight::dump(dxmt9::flight::DumpReason::Manual, "manual-bypass"),
        "manual dump must bypass non-fatal throttle");
}

void testSigabrtCrashDump() {
  TempDir dir("dxmt9_flight_sigabrt");
  const std::filesystem::path expectedPath = dir.path / "crashapp.flight";
  const pid_t pid = ::fork();
  check(pid >= 0, "fork failed");
  if (pid == 0) {
    dxmt9::flight::resetForTest();
    dxmt9::flight::configureForTest(dir.path.string(), "CrashApp.exe", "0.2.2", true,
                                    /*installSignalHandler=*/true);
    dxmt9::flight::record(dxmt9::flight::EventKind::Marker, 0xdeadbeefull, 0x42u, 0u);
    std::abort();
  }
  int status = 0;
  check(::waitpid(pid, &status, 0) == pid, "waitpid failed");
  check(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, "child must terminate with SIGABRT");
  check(std::filesystem::exists(expectedPath), "SIGABRT handler must write crashapp.flight");
  const std::string content = readFile(expectedPath);
  check(content.find("reason=crash_signal\n") != std::string::npos,
        "crash dump must report reason=crash_signal");
  const auto events = parseEvents(content);
  bool sawMarker = false;
  bool sawCrash = false;
  for (const auto& ev : events) {
    if (ev.kind == "Marker" && ev.arg0 == 0xdeadbeefull && ev.arg1 == 0x42u) sawMarker = true;
    if (ev.kind == "CrashSignal" && ev.code == SIGABRT) sawCrash = true;
  }
  check(sawMarker && sawCrash, "crash dump must contain pre-abort marker and CrashSignal");
}

}  // namespace

int main() {
  try {
    testBasicRecordingAndManualDump();
    testRingWraparound();
    testConcurrentWritersAndDumper();
    testDisabledAndThrottle();
    testSigabrtCrashDump();
    dxmt9::flight::resetForTest();
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
