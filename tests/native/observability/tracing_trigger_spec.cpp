#include "tracing/dxmt9_trace.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"
#include "tracing/dxmt9_trace_control.hpp"
#include "tracing/dxmt9_trace_triggers.hpp"
#include "config/config.hpp"
#include "perf/dxmt9_perf_counters.hpp"

#include <CommonCrypto/CommonDigest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace dxmt9::tracing;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "tracing_trigger_spec FAIL: %s\n", msg);
    std::exit(1);
  }
}

std::atomic<uint32_t> flight_hook_calls{0u};
std::atomic<bool> metrics_hook_state{false};

bool test_flight_hook(const char*) noexcept {
  flight_hook_calls.fetch_add(1u, std::memory_order_relaxed);
  return true;
}

void test_metrics_hook(bool active) noexcept {
  metrics_hook_state.store(active, std::memory_order_relaxed);
}

struct TestClient {
  int fd = -1;
  std::string buf;

  explicit TestClient(const std::string& path) {
    fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    require(fd >= 0, "socket() failed");
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    require(path.size() < sizeof(addr.sun_path), "socket path too long");
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1u);
    int rc = ::connect(fd, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr));
    require(rc == 0, "connect() failed");
  }

  ~TestClient() {
    if (fd >= 0) ::close(fd);
  }

  std::string recv_line(int timeout_ms = 3000) {
    std::array<char, 4096> chunk{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
      const size_t nl = buf.find('\n');
      if (nl != std::string::npos) {
        std::string line = buf.substr(0u, nl);
        buf.erase(0u, nl + 1u);
        return line;
      }
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) return {};
      const int rem_ms = static_cast<int>(
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
      struct pollfd pfd{fd, POLLIN, 0};
      const int prc = ::poll(&pfd, 1, rem_ms > 0 ? rem_ms : 1);
      if (prc <= 0) continue;
      const ssize_t n = ::read(fd, chunk.data(), chunk.size());
      if (n <= 0) return {};
      buf.append(chunk.data(), static_cast<size_t>(n));
    }
  }

  std::string send_and_recv(const std::string& line) {
    const std::string wire = line + "\n";
    ssize_t sent = ::write(fd, wire.data(), wire.size());
    require(sent == static_cast<ssize_t>(wire.size()), "write() short");
    return recv_line();
  }
};

int connect_unix(const std::string& path) {
  int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  require(fd >= 0, "socket() failed");
  struct sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  require(path.size() < sizeof(addr.sun_path), "socket path too long");
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1u);
  int rc = ::connect(fd, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr));
  require(rc == 0, "connect() failed");
  return fd;
}

void test_evaluator_predicates_and_hysteresis() {
  TriggerEvaluator eval;
  eval.set_process_id(42u);
  require(!eval.has_armed_rules(), "should start unarmed");

  // 1. GPU time > 16.7ms for 3 consecutive frames, reset on dip, cooldown 200ms, max_fires=2.
  TriggerRule gpu_rule{};
  gpu_rule.rule_id = 1u;
  gpu_rule.kind = TriggerKind::GpuTimeMs;
  gpu_rule.comparison_mode = TriggerCompareMode::Gt;
  gpu_rule.threshold = 16700u;
  gpu_rule.consecutive_frames = 3u;
  gpu_rule.cooldown_ms = 200u;
  gpu_rule.max_fires = 2u;
  require(eval.arm_rules(std::span<const TriggerRule>(&gpu_rule, 1u), 1'000'000'000ull),
          "arm gpu rule");

  std::array<TriggerFireRecord, kMaxTriggerRules> fires{};
  TriggerPresentSample s{};
  s.refresh_hz = 60u;

  s.now_ns = 1'016'000'000ull;
  s.frame_ordinal = 1u;
  s.cb_gpu_peak_ns = 18'000'000ull;
  require(eval.evaluate_present(s, fires) == 0u, "streak 1");
  s.now_ns = 1'032'000'000ull;
  s.frame_ordinal = 2u;
  require(eval.evaluate_present(s, fires) == 0u, "streak 2");
  // Dip resets hysteresis streak.
  s.now_ns = 1'048'000'000ull;
  s.frame_ordinal = 3u;
  s.cb_gpu_peak_ns = 10'000'000ull;
  require(eval.evaluate_present(s, fires) == 0u, "dip reset");
  // Three consecutive spikes now fire once.
  s.cb_gpu_peak_ns = 19'000'000ull;
  s.now_ns = 1'064'000'000ull;
  s.frame_ordinal = 4u;
  require(eval.evaluate_present(s, fires) == 0u, "post-dip 1");
  s.now_ns = 1'080'000'000ull;
  s.frame_ordinal = 5u;
  require(eval.evaluate_present(s, fires) == 0u, "post-dip 2");
  s.now_ns = 1'096'000'000ull;
  s.frame_ordinal = 6u;
  require(eval.evaluate_present(s, fires) == 1u, "post-dip fire 1");
  require(fires[0].rule_id == 1u, "rule id");
  require(fires[0].observed_value == 19000u, "observed us");
  require(fires[0].frame_ordinal == 6u, "frame ordinal");
  require(fires[0].process_id == 42u, "process id");

  // Inside cooldown window (200ms) -> must not fire.
  for (int i = 0; i < 4; ++i) {
    s.now_ns += 16'000'000ull;
    ++s.frame_ordinal;
    require(eval.evaluate_present(s, fires) == 0u, "cooldown blocks fire");
  }
  // After cooldown -> fires second time, then max_fires=2 stops further fires.
  s.now_ns = 1'350'000'000ull;
  require(eval.evaluate_present(s, fires) == 0u, "after cooldown 1");
  s.now_ns += 16'000'000ull;
  require(eval.evaluate_present(s, fires) == 0u, "after cooldown 2");
  s.now_ns += 16'000'000ull;
  require(eval.evaluate_present(s, fires) == 1u, "after cooldown fire 2");
  for (int i = 0; i < 6; ++i) {
    s.now_ns += 500'000'000ull;
    require(eval.evaluate_present(s, fires) == 0u, "max_fires cap");
  }
  require(eval.total_fires() == 2u, "total fires");

  // 2. RefreshBudgetRatioGt (1.0x at 120Hz => ~8.33ms budget), frame, elapsed_ms, delta metric, hitch.
  std::array<TriggerRule, kMaxTriggerRules> rules{};
  size_t count = 0u;
  const char* spec =
      "gpu_budget>1.0:frames=1:duration=2000; "
      "frame>=10:max_fires=1; "
      "elapsed_ms>=500:max_fires=1; "
      "metric.pipeline_builds>=5:mode=delta; "
      "hitch:cause=gpu_bound";
  require(parse_trigger_spec_string(spec, rules, count), "parse multi-rule spec");
  require(count == 5u, "5 rules parsed");
  require(eval.arm_rules(std::span<const TriggerRule>(rules.data(), count), 2'000'000'000ull),
          "arm multi rules");

  TriggerPresentSample m{};
  m.refresh_hz = 120u;
  m.now_ns = 2'010'000'000ull;
  m.frame_ordinal = 1u;
  m.cb_gpu_peak_ns = 9'000'000ull;  // > 8.33ms budget at 120Hz
  m.pipeline_builds = 10u;
  require(eval.evaluate_present(m, fires) == 1u, "gpu_budget fire");
  require(fires[0].kind == TriggerKind::GpuTimeMs, "kind gpu_time_ms");

  // Next sample tests delta pipeline_builds (+6 >= 5), frame>=10, elapsed_ms>=500.
  m.now_ns = 2'600'000'000ull;
  m.frame_ordinal = 10u;
  m.cb_gpu_peak_ns = 4'000'000ull;
  m.pipeline_builds = 16u;
  const size_t n = eval.evaluate_present(m, fires);
  require(n == 3u, "3 rules fire on sample 2");

  // Hitch matching: cpu_starved (3) ignored, gpu_bound (2) fires.
  require(eval.evaluate_hitch(3u, 20'000'000ull, 2'700'000'000ull, 11u, fires) == 0u,
          "wrong hitch ignored");
  require(eval.evaluate_hitch(2u, 25'000'000ull, 2'710'000'000ull, 12u, fires) == 1u,
          "gpu_bound hitch fires");
  require(fires[0].hitch_cause == 2u, "hitch cause recorded");

  // Deterministic presented-ordinal hitch consecutive_frames hysteresis:
  // interleaved evaluate_present never resets streak, duplicate ordinal never
  // double-counts, ordinal gap resets to 1, wrong cause resets to 0.
  require(parse_trigger_spec_string("hitch:cause=gpu_bound:frames=3", rules, count),
          "parse hitch consecutive_frames rule");
  require(eval.arm_rules(std::span<const TriggerRule>(rules.data(), count), 3'000'000'000ull),
          "arm hitch consecutive_frames");
  require(eval.evaluate_hitch(2u, 20'000'000ull, 3'010'000'000ull, 1u, fires) == 0u,
          "hitch streak 1 at ordinal 1");
  TriggerPresentSample no_hitch{};
  no_hitch.now_ns = 3'020'000'000ull;
  no_hitch.frame_ordinal = 2u;
  no_hitch.refresh_hz = 60u;
  require(eval.evaluate_present(no_hitch, fires) == 0u, "intervening present 1");
  require(eval.evaluate_hitch(2u, 20'000'000ull, 3'025'000'000ull, 1u, fires) == 0u,
          "duplicate ordinal 1 does not advance streak");
  require(eval.evaluate_hitch(2u, 20'000'000ull, 3'030'000'000ull, 2u, fires) == 0u,
          "consecutive ordinal 2 advances streak to 2");
  // Ordinal gap resets streak back to 1 (does not fire at 3).
  require(eval.evaluate_hitch(2u, 20'000'000ull, 3'040'000'000ull, 5u, fires) == 0u,
          "gap to ordinal 5 resets streak to 1");
  require(eval.evaluate_hitch(3u, 20'000'000ull, 3'045'000'000ull, 6u, fires) == 0u,
          "wrong hitch cause resets streak");
  require(eval.evaluate_hitch(2u, 20'000'000ull, 3'050'000'000ull, 10u, fires) == 0u,
          "post-wrong-cause ordinal 10 streak 1");
  require(eval.evaluate_hitch(2u, 20'000'000ull, 3'060'000'000ull, 11u, fires) == 0u,
          "post-wrong-cause ordinal 11 streak 2");
  require(eval.evaluate_hitch(2u, 20'000'000ull, 3'070'000'000ull, 12u, fires) == 1u,
          "3 consecutive presented-ordinal gpu_bound hitches fire");

  // Invalid specs fail closed.
  require(!parse_trigger_spec_string("", rules, count), "empty rejected");
  require(!parse_trigger_spec_string("gpu_ms>bad", rules, count), "bad decimal rejected");
  require(!parse_trigger_spec_string("unknown>5", rules, count), "unknown kind rejected");
  require(!parse_trigger_spec_string("frame>=1:frames=0", rules, count), "zero frames rejected");
  require(!parse_trigger_spec_string("metric.nope>=1", rules, count), "unknown metric rejected");
  // > 8 rules rejected.
  require(!parse_trigger_spec_string(
              "frame>=1;frame>=2;frame>=3;frame>=4;frame>=5;frame>=6;frame>=7;frame>=8;frame>=9",
              rules, count),
          "9 rules rejected");
}

void test_trigger_metrics_without_perf_counters() {
  using namespace dxmt9;
  require(!perf::enabled(), "DXMT9_PERF_COUNTERS must be unset in this test");
  const uint64_t before = perf::snapshot().presentEncoded;
  perf::setTriggerMetricsEnabled(true);
  require(perf::triggerMetricsEnabled(), "triggerMetricsEnabled true");
  require(perf::hudOrTriggerMetricsEnabled(), "hudOrTriggerMetricsEnabled true");
  perf::countPresentEncoded();
  perf::countGpuCommandBufferTime(20'000'000ull);
  require(perf::snapshot().presentEncoded == before + 1u,
          "presentEncoded incremented under trigger");
  require(perf::exchangeRecentGpuCbPeakNs() == 20'000'000ull, "gpu cb peak recorded under trigger");
  perf::setTriggerMetricsEnabled(false);
  require(!perf::triggerMetricsEnabled(), "triggerMetricsEnabled false after clear");
}

void test_hud_status_formatting() {
  HudTraceStatusSnapshot snap{};
  require(format_hud_trace_status(snap) == "IDLE", "IDLE");
  snap.armed = true;
  require(format_hud_trace_status(snap) == "ARMED", "ARMED");
  snap.external_state = ExternalCaptureState::ArmedWindow;
  require(format_hud_trace_status(snap) == "ARMED (WIN)", "ARMED (WIN)");
  snap.external_state = ExternalCaptureState::Recording;
  require(format_hud_trace_status(snap) == "XCTRACE REC", "XCTRACE REC");
  snap.external_state = ExternalCaptureState::Saving;
  require(format_hud_trace_status(snap) == "SAVING", "SAVING");
  snap.external_state = ExternalCaptureState::Idle;
  snap.collecting = true;
  snap.elapsed_collecting_ms = 2100u;
  snap.duration_ms = 5000u;
  require(format_hud_trace_status(snap) == "REC 2.1/5.0s", "REC");
  snap.collecting = false;
  snap.armed = false;
  snap.fire_count = 3u;
  require(format_hud_trace_status(snap) == "SAVED #3", "SAVED #3");
  snap.last_failed = true;
  require(format_hud_trace_status(snap) == "ERR", "ERR");
}

void test_control_socket_and_bounds() {
  flight_hook_calls.store(0u, std::memory_order_relaxed);
  register_flight_dump_hook(&test_flight_hook);
  register_trigger_metrics_hook(&test_metrics_hook);

  const std::string dir =
      "/tmp/dxmt9-ts-" + std::to_string(static_cast<unsigned long long>(::getpid()));
  std::filesystem::remove_all(dir);
  require(::mkdir(dir.c_str(), 0700) == 0, "mkdir runtime dir");
  const std::string sym_path = dir + "/sym.sock";
  const std::string target_dummy = dir + "/dummy";
  {
    std::ofstream f(target_dummy);
    f << "x";
  }
  require(::symlink(target_dummy.c_str(), sym_path.c_str()) == 0, "create symlink");
  // Symlink at socket path must be rejected.
  require(!start_control_server_for_test(sym_path), "symlink refused");
  stop_control_server_for_test();

  const std::string sock_path = dir + "/ctl.sock";
  require(start_control_server_for_test(sock_path, "fixture.exe"), "start control server");
  struct stat st{};
  require(::lstat(sock_path.c_str(), &st) == 0, "lstat socket");
  require((st.st_mode & 0777u) == 0600u, "socket mode 0600");

  {
    TestClient c1(sock_path);
    const std::string hello = c1.send_and_recv("{\"id\":1,\"type\":\"hello\"}");
    require(hello.find("\"ok\":true") != std::string::npos, "hello ok");
    require(hello.find("\"exe_basename\":\"fixture.exe\"") != std::string::npos, "hello exe");

    const std::string arm = c1.send_and_recv(
        "{\"id\":2,\"type\":\"arm_triggers\",\"rules_text\":\"frame>=5:duration=1200\"}");
    require(arm.find("\"armed_count\":1") != std::string::npos, "arm_triggers ok");
    require(triggers_active(), "triggers active");
    require(metrics_hook_state.load(std::memory_order_acquire), "metrics hook enabled");

    const std::string ext =
        c1.send_and_recv("{\"id\":3,\"type\":\"set_external_state\",\"state\":\"armed_window\"}");
    require(ext.find("\"armed_window\"") != std::string::npos, "external state resp");
    require(read_hud_trace_status().external_state == ExternalCaptureState::ArmedWindow,
            "external state stored");

    const std::string dump =
        c1.send_and_recv("{\"id\":4,\"type\":\"dump_flight\",\"label\":\"t\"}");
    require(dump.find("\"dumped\":true") != std::string::npos, "dump_flight resp");
    require(flight_hook_calls.load(std::memory_order_relaxed) == 1u, "flight hook called");

    // \uXXXX and UTF-16 surrogate pair escape decoding.
    const std::string unicode_dump = c1.send_and_recv(
        "{\"id\":10,\"type\":\"dump_flight\",\"label\":\"hi\\u0041\\ud83d\\ude00\"}");
    require(unicode_dump.find("\"ok\":true") != std::string::npos, "unicode escape ok");

    // Trigger push event via fire_now.
    const std::string fire_resp = c1.send_and_recv(
        "{\"id\":5,\"type\":\"fire_now\",\"duration_ms\":500,\"post_trigger_ms\":200,\"actions\":["
        "\"control\",\"signpost\"]}");
    require(fire_resp.find("\"fired\":true") != std::string::npos, "fire_now resp");
    flush_trigger_dispatch_for_test();
    const std::string ev = c1.recv_line();
    require(ev.find("\"type\":\"trigger_fired\"") != std::string::npos, "trigger_fired event");

    // Async stop_capture returns cleanly without blocking poll loop.
    const std::string stop_resp = c1.send_and_recv("{\"id\":11,\"type\":\"stop_capture\"}");
    require(stop_resp.find("\"ok\":true") != std::string::npos, "async stop_capture resp");

    // Coalesced multi-request stop_capture with half-close must retain client
    // until async stop response is written before EOF.
    {
      int sc1 = connect_unix(sock_path);
      int sc2 = connect_unix(sock_path);
      const char* req1 = "{\"id\":21,\"type\":\"stop_capture\"}\n";
      const char* req2 = "{\"id\":22,\"type\":\"stop_capture\"}\n";
      require(::write(sc1, req1, std::strlen(req1)) == static_cast<ssize_t>(std::strlen(req1)),
              "coalesced stop write 1");
      require(::shutdown(sc1, SHUT_WR) == 0, "coalesced stop half-close 1");
      require(::write(sc2, req2, std::strlen(req2)) == static_cast<ssize_t>(std::strlen(req2)),
              "coalesced stop write 2");
      require(::shutdown(sc2, SHUT_WR) == 0, "coalesced stop half-close 2");
      auto read_all = [](int fd) {
        std::string resp;
        std::array<char, 1024> tmp{};
        const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < dl) {
          struct pollfd pfd{fd, POLLIN, 0};
          if (::poll(&pfd, 1, 50) <= 0) continue;
          const ssize_t rn = ::read(fd, tmp.data(), tmp.size());
          if (rn <= 0) break;
          resp.append(tmp.data(), static_cast<size_t>(rn));
        }
        ::close(fd);
        return resp;
      };
      const std::string r1 = read_all(sc1);
      const std::string r2 = read_all(sc2);
      require(
          r1.find("\"id\":21") != std::string::npos && r1.find("\"ok\":true") != std::string::npos,
          "half-closed coalesced stop 1 received response");
      require(
          r2.find("\"id\":22") != std::string::npos && r2.find("\"ok\":true") != std::string::npos,
          "half-closed coalesced stop 2 received response");
    }

    // POLLHUP|POLLIN half-close: request sent then SHUT_WR must still receive full response.
    {
      int hc = connect_unix(sock_path);
      const char* req = "{\"id\":9,\"type\":\"hello\"}\n";
      const size_t req_len = std::strlen(req);
      require(::write(hc, req, req_len) == static_cast<ssize_t>(req_len), "half-close write");
      require(::shutdown(hc, SHUT_WR) == 0, "half-close shutdown(SHUT_WR)");
      std::string resp;
      std::array<char, 1024> tmp{};
      const auto hc_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (std::chrono::steady_clock::now() < hc_deadline) {
        struct pollfd pfd{hc, POLLIN, 0};
        if (::poll(&pfd, 1, 50) <= 0) continue;
        const ssize_t rn = ::read(hc, tmp.data(), tmp.size());
        if (rn <= 0) break;
        resp.append(tmp.data(), static_cast<size_t>(rn));
      }
      ::close(hc);
      require(resp.find("\"ok\":true") != std::string::npos, "half-close received ok response");
    }

    // Oversized line (> 16 KiB) disconnects offending client without hurting server.
    int bad = connect_unix(sock_path);
    const std::string huge(kMaxControlLineBytes + 64u, 'a');
    (void)::write(bad, huge.data(), huge.size());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ::close(bad);

    // Max 4 concurrent clients: 5th connection closes cleanly.
    int c2 = connect_unix(sock_path);
    int c3 = connect_unix(sock_path);
    int c4 = connect_unix(sock_path);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    int c5 = connect_unix(sock_path);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    struct pollfd p5{c5, POLLIN, 0};
    require(::poll(&p5, 1, 500) == 1, "5th client signaled");
    char probe = 0;
    const ssize_t pr = ::read(c5, &probe, 1u);
    require(pr == 0, "5th client closed");
    ::close(c5);
    ::close(c4);
    ::close(c3);
    ::close(c2);

    // Server still responsive on c1 and exposes dispatch_drops.
    const std::string st_resp = c1.send_and_recv("{\"id\":6,\"type\":\"status\"}");
    require(st_resp.find("\"ok\":true") != std::string::npos, "status ok");
    require(st_resp.find("\"dispatch_drops\":") != std::string::npos, "dispatch_drops in status");
    require(st_resp.find("\"ARMED (WIN)\"") != std::string::npos, "hud status in resp");

    // HUD collecting elapsed time stays bounded relative to start timestamp.
    notify_capture_state_changed("Collecting", 9u, true, 500u, false, nullptr, nullptr);
    const HudTraceStatusSnapshot hud_coll = read_hud_trace_status();
    require(hud_coll.collecting && hud_coll.elapsed_collecting_ms < 10000u,
            "HUD elapsed_collecting_ms bounded after Collecting publish");
    notify_capture_state_changed("Sealed", 9u, false, 500u, false, nullptr, nullptr);

    // Note: notify_capture_state_changed above enqueues a control event on c1;
    // drain push events until we read the response to id=7.
    const std::string wire7 = "{\"id\":7,\"type\":\"disarm_triggers\"}\n";
    require(::write(c1.fd, wire7.data(), wire7.size()) == static_cast<ssize_t>(wire7.size()),
            "write disarm_triggers");
    std::string disarm;
    for (int i = 0; i < 8; ++i) {
      disarm = c1.recv_line();
      if (disarm.find("\"id\":7") != std::string::npos) break;
    }
    require(disarm.find("\"armed_count\":0") != std::string::npos, "disarm ok");
    require(!triggers_active(), "triggers disarmed");
    require(!metrics_hook_state.load(std::memory_order_acquire), "metrics hook disabled");
  }
  stop_control_server_for_test();
  // Permanent dispatch shutdown latch rejects late manual fires until test reset.
  {
    reset_trigger_state_for_test();
    shutdown_trigger_dispatch(true);
    const uint64_t drops_before = read_trigger_runtime_snapshot().dispatch_drops;
    require(fire_manual_trigger(100u, 0u, trigger_action::kControlEvent, "post_shutdown"),
            "manual fire accepted while evaluator disarmed");
    const uint64_t drops_after = read_trigger_runtime_snapshot().dispatch_drops;
    require(drops_after > drops_before,
            "permanent shutdown latch drops dispatch without restarting worker");
    reset_trigger_state_for_test();
  }
  // Live socket non-hijack: second server refuses to unlink/replace an active socket.
  {
    const std::string other_sock = dir + "/other.sock";
    int other_srv = ::socket(AF_UNIX, SOCK_STREAM, 0);
    require(other_srv >= 0, "other socket()");
    struct sockaddr_un other_addr{};
    other_addr.sun_family = AF_UNIX;
    std::memcpy(other_addr.sun_path, other_sock.c_str(), other_sock.size() + 1u);
    require(::bind(other_srv, reinterpret_cast<const struct sockaddr*>(&other_addr),
                   sizeof(other_addr)) == 0,
            "bind other.sock");
    require(::listen(other_srv, 2) == 0, "listen other.sock");
    require(!start_control_server_for_test(other_sock), "refuse to hijack live socket");
    // Verify original live socket stays intact and connectable.
    int probe_fd = connect_unix(other_sock);
    ::close(probe_fd);
    ::close(other_srv);
    (void)::unlink(other_sock.c_str());
  }
  std::filesystem::remove_all(dir);
}

#if DXMT9_TEST_PERFETTO
std::string sha256_hex(const std::string& text) {
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256(text.data(), static_cast<CC_LONG>(text.size()), digest);
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(sizeof(digest) * 2u);
  for (unsigned char b : digest) {
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 0x0Fu]);
  }
  return out;
}

std::string json_esc_test(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 4u);
  for (char c : s) {
    if (c == '"' || c == '\\') out.push_back('\\');
    out.push_back(c);
  }
  return out;
}

std::string read_file_text(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void test_perfetto_trigger_wakeup() {
  ensure_trigger_session_observers();
  require(!trigger_armed_session(500u, 99u, 1u, static_cast<uint8_t>(TriggerKind::Manual)),
          "no armed session");

  const std::filesystem::path dir =
      std::filesystem::path("/tmp") /
      ("dxmt9-tp-" + std::to_string(static_cast<unsigned long long>(::getpid())));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::filesystem::path req_path = dir / "request.json";
  const std::filesystem::path pftrace_path = dir / "trace.pftrace";
  const std::filesystem::path receipt_path = dir / "receipt.json";
  const std::filesystem::path raw_path = dir / "trace.pftrace.raw.jsonl";

  const std::string canonical =
      std::string("{\"attempt_id\":\"a1\",\"categories\":[\"encode\"],") +
      "\"limits\":{\"finalize_timeout_ms\":5000,\"max_bytes\":16777216,\"max_events\":1024}," +
      "\"optional_collectors\":[],\"output\":{\"pftrace\":\"" +
      json_esc_test(pftrace_path.string()) + "\",\"receipt\":\"" +
      json_esc_test(receipt_path.string()) +
      "\"},\"profile_id\":\"timeline\",\"qualification_policy\":{\"max_clock_error_ns\":1000}," +
      "\"question\":\"trigger wakeup test\",\"required_categories\":[\"encode\"]," +
      "\"required_collectors\":[\"engine-perfetto\"],\"run_id\":\"r1\",\"schema\":\"dxmt9.trace."
      "request.v1\"," +
      "\"trigger_spec\":\"frame>=5:duration=150:max_fires=2\"," +
      "\"window\":{\"delay_ms\":0,\"duration_ms\":150,\"mode\":\"duration\"}}";
  const std::string digest = sha256_hex(canonical);
  const std::string with_digest =
      canonical.substr(0u, canonical.size() - 1u) + ",\"config_sha256\":\"" + digest + "\"}";
  {
    std::ofstream out(req_path, std::ios::binary);
    out << with_digest;
  }

  TraceConfig cfg{req_path.c_str(), receipt_path.c_str(), raw_path.c_str(), pftrace_path.c_str()};
  int dev1_owner = 0;
  int dev2_owner = 0;
  require(prepare_and_start(cfg), "prepare_and_start triggered session");
  register_owner(&dev1_owner);
  require(owner_id(&dev1_owner) != 0u, "dev1 owner registered while Armed");
  require(session_configured(), "session configured in Armed");
  require(!enabled(), "not collecting before trigger");
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  require(!enabled(), "still waiting for trigger after 40ms");

  // Fire #1 on frame 5.
  TriggerPresentSample s1{};
  s1.now_ns = now_ns();
  s1.frame_ordinal = 5u;
  s1.refresh_hz = 60u;
  evaluate_present_triggers(s1);

  const auto start_wait = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!enabled() && std::chrono::steady_clock::now() < start_wait) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  require(enabled(), "fire #1 woke Armed session into Collecting");
  TraceEvent ev{};
  ev.timestamp_ns = now_ns();
  ev.clock_id = 3u;
  ev.category = static_cast<uint8_t>(Category::Encode);
  ev.event_id = static_cast<uint16_t>(EventId::EncodeBegin);
  ev.phase = static_cast<uint8_t>(Phase::Instant);
  ev.work_id = 1u;
  require(emit(ev), "emit fire #1 encode event");

  const std::filesystem::path proof1 = dir / "receipt.json.completion.json";
  const auto end1 = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!std::filesystem::exists(proof1) && std::chrono::steady_clock::now() < end1) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  require(std::filesystem::exists(proof1), "fire #1 completion proof published");
  require(stop_and_finalize(), "fire #1 sealed cleanly");
  require(std::filesystem::exists(pftrace_path), "fire #1 pftrace exists");
  require(std::filesystem::exists(receipt_path), "fire #1 receipt exists");
  const std::string r1 = read_file_text(receipt_path);
  require(r1.find("\"trigger_fired\":true") != std::string::npos, "fire #1 trigger_fired true");
  require(r1.find("\"fired_trigger\"") != std::string::npos, "fire #1 fired_trigger metadata");

  // Device #2 created while Sealed must still be tracked and rebound on Fire #2 rearm.
  register_owner(&dev2_owner);
  require(owner_id(&dev2_owner) != 0u, "dev2 owner registered while Sealed");

  // Fire #2 on frame 6 -> rearms cleanly into .fire-001.* without overwriting Fire #1.
  TriggerPresentSample s2{};
  s2.now_ns = now_ns();
  s2.frame_ordinal = 6u;
  s2.refresh_hz = 60u;
  evaluate_present_triggers(s2);

  const auto start_wait2 = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!enabled() && std::chrono::steady_clock::now() < start_wait2) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  require(enabled(), "fire #2 rearmed and started Collecting");
  require(owner_id(&dev2_owner) != 0u, "dev2 owner remains valid after rearm");
  ev.timestamp_ns = now_ns();
  ev.work_id = 2u;
  ev.arg0 = owner_id(&dev2_owner);
  require(emit(ev), "emit fire #2 encode event from dev2");

  const std::filesystem::path pftrace2 = dir / "trace.fire-001.pftrace";
  const std::filesystem::path receipt2 = dir / "receipt.fire-001.json";
  const std::filesystem::path proof2 = dir / "receipt.fire-001.json.completion.json";
  const auto end2 = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!std::filesystem::exists(proof2) && std::chrono::steady_clock::now() < end2) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  require(std::filesystem::exists(proof2), "fire #2 completion proof published");
  require(stop_and_finalize(), "fire #2 sealed cleanly");
  require(std::filesystem::exists(pftrace2), "fire #2 pftrace exists");
  require(std::filesystem::exists(receipt2), "fire #2 receipt exists");
  require(read_file_text(receipt_path) == r1, "fire #1 receipt untouched");
  const std::string r2 = read_file_text(receipt2);
  require(r2.find("\"trigger_fired\":true") != std::string::npos, "fire #2 trigger_fired true");
  unregister_owner(&dev1_owner);
  unregister_owner(&dev2_owner);

  disarm_runtime_triggers();
  flush_trigger_dispatch_for_test();
  std::filesystem::remove_all(dir);
}

std::atomic<bool> replayed_armed_observer{false};

void test_replay_capture_observer(const char* state_name, uint64_t, bool, uint32_t, bool,
                                  const char*, const char*) noexcept {
  if (state_name && std::strcmp(state_name, "Armed") == 0) {
    replayed_armed_observer.store(true, std::memory_order_release);
  }
}

void test_perfetto_stage2_session_contracts() {
  ensure_trigger_session_observers();
  const std::filesystem::path dir =
      std::filesystem::path("/tmp") /
      ("dxmt9-tp2-" + std::to_string(static_cast<unsigned long long>(::getpid())));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);

  auto write_req = [&](const std::filesystem::path& req_path,
                       const std::filesystem::path& pftrace_path,
                       const std::filesystem::path& receipt_path, bool with_gpu,
                       const char* trigger_spec) {
    const std::string cats = with_gpu ? "[\"encode\",\"gpu\"]" : "[\"encode\"]";
    const std::string gpu_field =
        with_gpu
            ? "\"gpu_timing\":{\"calibration\":true,\"capacity\":32,\"level\":\"command-buffer\","
              "\"required\":false},"
            : "";
    const std::string opt_field = with_gpu ? "[\"metal-timing\"]" : "[]";
    const std::string canonical =
        std::string("{\"attempt_id\":\"a2\",\"categories\":") + cats + "," + gpu_field +
        "\"limits\":{\"finalize_timeout_ms\":5000,\"max_bytes\":16777216,\"max_events\":1024}," +
        "\"optional_collectors\":" + opt_field + ",\"output\":{\"pftrace\":\"" +
        json_esc_test(pftrace_path.string()) + "\",\"receipt\":\"" +
        json_esc_test(receipt_path.string()) +
        "\"},\"profile_id\":\"timeline\",\"qualification_policy\":{\"max_clock_error_ns\":1000}," +
        "\"question\":\"stage2 session contracts\",\"required_categories\":[\"encode\"]," +
        "\"required_collectors\":[\"engine-perfetto\"],\"run_id\":\"r2\",\"schema\":\"dxmt9.trace."
        "request.v1\",\"trigger_spec\":\"" +
        trigger_spec + "\",\"window\":{\"delay_ms\":0,\"duration_ms\":150,\"mode\":\"duration\"}}";
    const std::string digest = sha256_hex(canonical);
    const std::string with_digest =
        canonical.substr(0u, canonical.size() - 1u) + ",\"config_sha256\":\"" + digest + "\"}";
    std::ofstream out(req_path, std::ios::binary);
    out << with_digest;
  };

  // 1. Unfired stop receipt + initial "Armed" observer replay.
  {
    const auto req = dir / "unfired.json";
    const auto pf = dir / "unfired.pftrace";
    const auto rc = dir / "unfired.receipt.json";
    const auto raw = dir / "unfired.pftrace.raw.jsonl";
    write_req(req, pf, rc, false, "frame>=99999:duration=100:max_fires=1");
    TraceConfig cfg{req.c_str(), rc.c_str(), raw.c_str(), pf.c_str()};
    require(prepare_and_start(cfg), "unfired prepare_and_start");
    replayed_armed_observer.store(false, std::memory_order_release);
    register_capture_state_observer(&test_replay_capture_observer);
    require(replayed_armed_observer.load(std::memory_order_acquire), "initial Armed replayed");
    register_capture_state_observer(&notify_capture_state_changed);
    (void)stop_and_finalize();
    const std::string receipt_text = read_file_text(rc);
    require(receipt_text.find("\"status\":\"not_fired\"") != std::string::npos,
            "unfired receipt status not_fired");
    require(receipt_text.find("\"trigger_fired\":false") != std::string::npos,
            "unfired receipt trigger_fired false");
    disarm_runtime_triggers();
    flush_trigger_dispatch_for_test();
  }

  // 2. Concurrent Armed fire exclusion + GPU-enabled rearm + gen-2 unregister_owner cleanup.
  {
    const auto req = dir / "gpu.json";
    const auto pf = dir / "gpu.pftrace";
    const auto rc = dir / "gpu.receipt.json";
    const auto raw = dir / "gpu.pftrace.raw.jsonl";
    write_req(req, pf, rc, true, "frame>=1:duration=120:max_fires=2");
    TraceConfig cfg{req.c_str(), rc.c_str(), raw.c_str(), pf.c_str()};
    bool started = false;
    const auto start_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!started && std::chrono::steady_clock::now() < start_deadline) {
      started = prepare_and_start(cfg);
      if (!started) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(started, "gpu triggered prepare_and_start");
    require(attach_metal_device(0x1234u), "attach fake metal device handle");
    int dummy_owner = 0;
    register_owner(&dummy_owner);

    std::atomic<int> winners{0};
    std::atomic<bool> go{false};
    auto racer = [&](uint64_t fseq) {
      while (!go.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      if (trigger_armed_session(120u, fseq, 1u, static_cast<uint8_t>(TriggerKind::Manual))) {
        winners.fetch_add(1, std::memory_order_relaxed);
      }
    };
    std::thread t1(racer, 101u);
    std::thread t2(racer, 102u);
    go.store(true, std::memory_order_release);
    t1.join();
    t2.join();
    require(winners.load(std::memory_order_relaxed) == 1,
            "concurrent Armed fire allows exactly one winner");

    const auto start_wait = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!enabled() && std::chrono::steady_clock::now() < start_wait) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(enabled(), "gpu fire #1 collecting");
    require(gpu_enabled(), "gpu enabled on fire #1");
    TraceEvent enc_ev{};
    enc_ev.timestamp_ns = now_ns();
    enc_ev.clock_id = 3u;
    enc_ev.category = static_cast<uint8_t>(Category::Encode);
    enc_ev.event_id = static_cast<uint16_t>(EventId::EncodeBegin);
    enc_ev.phase = static_cast<uint8_t>(Phase::Instant);
    enc_ev.work_id = 10u;
    require(emit(enc_ev), "emit encode event for gpu fire #1");
    const std::filesystem::path proof1 = dir / "gpu.receipt.json.completion.json";
    const auto end1 = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!std::filesystem::exists(proof1) && std::chrono::steady_clock::now() < end1) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    require(stop_and_finalize(), "gpu fire #1 sealed");

    // Rearm into gen 2 while owner was registered on gen 1.
    require(trigger_armed_session(120u, 103u, 1u, static_cast<uint8_t>(TriggerKind::Manual)),
            "gpu fire #2 rearm");
    const auto start_wait2 = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!enabled() && std::chrono::steady_clock::now() < start_wait2) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(enabled(), "gpu fire #2 collecting");
    require(gpu_enabled(), "gpu_enabled preserved across rearm");
    enc_ev.timestamp_ns = now_ns();
    enc_ev.work_id = 11u;
    require(emit(enc_ev), "emit encode event for gpu fire #2");

    // unregister_owner from gen-1 registration must still finalize gen-2 session.
    unregister_owner(&dummy_owner);
    require(!enabled(), "unregister_owner finalized gen-2 session");
    disarm_runtime_triggers();
    flush_trigger_dispatch_for_test();
  }

  // 3. Timer-armed session (delay_ms > 0, no trigger_spec) must reject trigger_armed_session.
  {
    const auto req = dir / "timer.json";
    const auto pf = dir / "timer.pftrace";
    const auto rc = dir / "timer.receipt.json";
    const auto raw = dir / "timer.pftrace.raw.jsonl";
    const std::string canonical =
        std::string("{\"attempt_id\":\"a3\",\"categories\":[\"encode\"],") +
        "\"limits\":{\"finalize_timeout_ms\":5000,\"max_bytes\":16777216,\"max_events\":1024}," +
        "\"optional_collectors\":[],\"output\":{\"pftrace\":\"" + json_esc_test(pf.string()) +
        "\",\"receipt\":\"" + json_esc_test(rc.string()) +
        "\"},\"profile_id\":\"timeline\",\"qualification_policy\":{\"max_clock_error_ns\":1000}," +
        "\"question\":\"timer armed non-hijack\",\"required_categories\":[\"encode\"]," +
        "\"required_collectors\":[\"engine-perfetto\"],\"run_id\":\"r3\",\"schema\":\"dxmt9.trace."
        "request.v1\",\"window\":{\"delay_ms\":500,\"duration_ms\":100,\"mode\":\"duration\"}}";
    const std::string digest = sha256_hex(canonical);
    std::ofstream out(req, std::ios::binary);
    out << canonical.substr(0u, canonical.size() - 1u) << ",\"config_sha256\":\"" << digest
        << "\"}";
    out.close();
    TraceConfig cfg{req.c_str(), rc.c_str(), raw.c_str(), pf.c_str()};
    bool started = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!started && std::chrono::steady_clock::now() < deadline) {
      started = prepare_and_start(cfg);
      if (!started) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(started, "timer prepare_and_start");
    require(!trigger_armed_session(100u, 777u, 1u, static_cast<uint8_t>(TriggerKind::Manual)),
            "timer-armed session refuses trigger hijack");
    (void)stop_and_finalize();
    // Wait for completion proof before remove_all so late proof writes do not race cleanup.
    const std::filesystem::path timer_proof = dir / "timer.receipt.json.completion.json";
    const auto proof_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!std::filesystem::exists(timer_proof) &&
           std::chrono::steady_clock::now() < proof_deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    disarm_runtime_triggers();
    flush_trigger_dispatch_for_test();
  }

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}
#endif

}  // namespace

int main() {
  test_evaluator_predicates_and_hysteresis();
  test_trigger_metrics_without_perf_counters();
  test_hud_status_formatting();
  test_control_socket_and_bounds();
#if DXMT9_TEST_PERFETTO
  test_perfetto_trigger_wakeup();
  test_perfetto_stage2_session_contracts();
#endif
  std::puts("tracing_trigger_spec: ok");
  return 0;
}
