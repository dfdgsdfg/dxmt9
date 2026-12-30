#include "dxmt9_trace_control.hpp"
#include "dxmt9_trace.hpp"
#include "dxmt9_trace_triggers.hpp"

#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <limits>
#include <map>
#include <mutex>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <variant>
#include <vector>

#ifndef DXMT9_HAS_PERFETTO
#define DXMT9_HAS_PERFETTO 0
#endif

namespace dxmt9::tracing {

namespace {

constexpr const char* kControlSchema = "dxmt9.trace.control.v1";
constexpr size_t kOutboundQueueMaxEvents = 64u;

bool parse_u64_strict(std::string_view sv, uint64_t& out) noexcept {
  if (sv.empty()) return false;
  uint64_t value = 0u;
  for (char c : sv) {
    if (c < '0' || c > '9') return false;
    const uint64_t digit = static_cast<uint64_t>(c - '0');
    if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10u) return false;
    value = value * 10u + digit;
  }
  out = value;
  return true;
}

std::string json_escape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8u);
  static constexpr char kHex[] = "0123456789abcdef";
  for (unsigned char c : text) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20u) {
          out += "\\u00";
          out.push_back(kHex[c >> 4]);
          out.push_back(kHex[c & 0x0Fu]);
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}

std::string actions_to_json(uint32_t actions) {
  std::string out = "[";
  bool first = true;
  auto push = [&](const char* name) {
    if (!first) out += ',';
    first = false;
    out += '"';
    out += name;
    out += '"';
  };
  if (actions & trigger_action::kPerfettoStart) push("perfetto");
  if (actions & trigger_action::kFlightDump) push("flight");
  if (actions & trigger_action::kOsSignpost) push("signpost");
  if (actions & trigger_action::kControlEvent) push("control");
  out += ']';
  return out;
}

std::string fire_record_to_json(const TriggerFireRecord& fire) {
  std::ostringstream out;
  out << "{\"fire_seq\":\"" << fire.fire_seq << "\",\"rule_id\":" << fire.rule_id << ",\"kind\":\""
      << trigger_kind_name(fire.kind)
      << "\",\"hitch_cause\":" << static_cast<uint32_t>(fire.hitch_cause)
      << ",\"host_monotonic_ns\":\"" << fire.host_monotonic_ns << "\",\"frame_ordinal\":\""
      << fire.frame_ordinal << "\",\"observed_value\":\"" << fire.observed_value
      << "\",\"threshold_value\":\"" << fire.threshold_value
      << "\",\"process_id\":" << fire.process_id << ",\"duration_ms\":" << fire.duration_ms
      << ",\"post_trigger_ms\":" << fire.post_trigger_ms
      << ",\"actions\":" << actions_to_json(fire.actions) << '}';
  return out.str();
}

std::string rule_to_json(const TriggerRule& rule) {
  std::ostringstream out;
  out << "{\"rule_id\":" << rule.rule_id << ",\"kind\":\"" << trigger_kind_name(rule.kind)
      << "\",\"metric_field\":\"" << trigger_metric_name(rule.metric_field)
      << "\",\"comparison_mode\":\"" << compare_mode_name(rule.comparison_mode)
      << "\",\"threshold\":\"" << rule.threshold
      << "\",\"consecutive_frames\":" << rule.consecutive_frames
      << ",\"duration_ms\":" << rule.duration_ms << ",\"post_trigger_ms\":" << rule.post_trigger_ms
      << ",\"cooldown_ms\":" << rule.cooldown_ms << ",\"max_fires\":" << rule.max_fires
      << ",\"actions\":" << actions_to_json(rule.actions) << '}';
  return out.str();
}

// Minimal self-contained JSON parser for bounded control-socket NDJSON requests.
struct JsonValue {
  using Array = std::vector<JsonValue>;
  using Object = std::map<std::string, JsonValue>;
  std::variant<std::nullptr_t, bool, uint64_t, std::string, Array, Object> data;
  bool is_number = false;
};

class MiniJsonParser {
public:
  explicit MiniJsonParser(std::string_view src) : src_(src) {}

  bool parse(JsonValue& out) {
    if (!parse_val(out, 0u)) return false;
    skip_ws();
    return pos_ == src_.size();
  }

private:
  void skip_ws() {
    while (pos_ < src_.size() &&
           (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\n' || src_[pos_] == '\r')) {
      ++pos_;
    }
  }

  bool consume(char ch) {
    skip_ws();
    if (pos_ >= src_.size() || src_[pos_] != ch) return false;
    ++pos_;
    return true;
  }

  bool parse_str(std::string& out) {
    if (!consume('"')) return false;
    while (pos_ < src_.size()) {
      const unsigned char c = static_cast<unsigned char>(src_[pos_++]);
      if (c == '"') return true;
      if (c < 0x20u) return false;
      if (c != '\\') {
        out.push_back(static_cast<char>(c));
        continue;
      }
      if (pos_ >= src_.size()) return false;
      const char esc = src_[pos_++];
      switch (esc) {
        case '"':
        case '\\':
        case '/':
          out.push_back(esc);
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          auto read_unit = [&]() -> uint32_t {
            uint32_t unit = 0u;
            for (int i = 0; i < 4; ++i) {
              if (pos_ == src_.size()) return UINT32_MAX;
              const char h = src_[pos_++];
              unit <<= 4;
              if (h >= '0' && h <= '9') {
                unit |= static_cast<uint32_t>(h - '0');
              } else if (h >= 'a' && h <= 'f') {
                unit |= static_cast<uint32_t>(h - 'a' + 10);
              } else if (h >= 'A' && h <= 'F') {
                unit |= static_cast<uint32_t>(h - 'A' + 10);
              } else {
                return UINT32_MAX;
              }
            }
            return unit;
          };
          uint32_t cp = read_unit();
          if (cp == UINT32_MAX) return false;
          if (cp >= 0xd800u && cp <= 0xdbffu) {
            if (pos_ + 2u > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1u] != 'u') {
              return false;
            }
            pos_ += 2u;
            const uint32_t low = read_unit();
            if (low < 0xdc00u || low > 0xdfffu) return false;
            cp = 0x10000u + ((cp - 0xd800u) << 10) + (low - 0xdc00u);
          } else if (cp >= 0xdc00u && cp <= 0xdfffu) {
            return false;
          }
          if (cp <= 0x7fu) {
            out.push_back(static_cast<char>(cp));
          } else if (cp <= 0x7ffu) {
            out.push_back(static_cast<char>(0xc0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
          } else if (cp <= 0xffffu) {
            out.push_back(static_cast<char>(0xe0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
          } else {
            out.push_back(static_cast<char>(0xf0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
          }
          break;
        }
        default:
          return false;
      }
    }
    return false;
  }

  bool parse_val(JsonValue& out, unsigned depth) {
    if (depth > 16u) return false;
    skip_ws();
    if (pos_ >= src_.size()) return false;
    const char c = src_[pos_];
    if (c == '"') {
      std::string s;
      if (!parse_str(s)) return false;
      out.data = std::move(s);
      return true;
    }
    if (c == '{') {
      ++pos_;
      JsonValue::Object obj;
      skip_ws();
      if (consume('}')) {
        out.data = std::move(obj);
        return true;
      }
      for (;;) {
        std::string key;
        if (!parse_str(key) || !consume(':')) return false;
        JsonValue val;
        if (!parse_val(val, depth + 1u) || !obj.emplace(std::move(key), std::move(val)).second) {
          return false;
        }
        if (consume('}')) break;
        if (!consume(',')) return false;
      }
      out.data = std::move(obj);
      return true;
    }
    if (c == '[') {
      ++pos_;
      JsonValue::Array arr;
      skip_ws();
      if (consume(']')) {
        out.data = std::move(arr);
        return true;
      }
      for (;;) {
        JsonValue val;
        if (!parse_val(val, depth + 1u)) return false;
        arr.push_back(std::move(val));
        if (consume(']')) break;
        if (!consume(',')) return false;
      }
      out.data = std::move(arr);
      return true;
    }
    if (src_.substr(pos_, 4u) == "true") {
      pos_ += 4u;
      out.data = true;
      return true;
    }
    if (src_.substr(pos_, 5u) == "false") {
      pos_ += 5u;
      out.data = false;
      return true;
    }
    if (src_.substr(pos_, 4u) == "null") {
      pos_ += 4u;
      out.data = nullptr;
      return true;
    }
    const size_t start = pos_;
    if (c == '-') return false;
    while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9')
      ++pos_;
    if (pos_ == start) return false;
    uint64_t num = 0u;
    if (!parse_u64_strict(src_.substr(start, pos_ - start), num)) return false;
    out.data = num;
    out.is_number = true;
    return true;
  }

  std::string_view src_;
  size_t pos_ = 0u;
};

const JsonValue* json_get(const JsonValue::Object& obj, const char* key) {
  const auto it = obj.find(key);
  return it == obj.end() ? nullptr : &it->second;
}

bool json_str(const JsonValue::Object& obj, const char* key, std::string& out) {
  const JsonValue* v = json_get(obj, key);
  const auto* s = v ? std::get_if<std::string>(&v->data) : nullptr;
  if (!s) return false;
  out = *s;
  return true;
}

bool json_u64(const JsonValue::Object& obj, const char* key, uint64_t& out) {
  const JsonValue* v = json_get(obj, key);
  const auto* n = v ? std::get_if<uint64_t>(&v->data) : nullptr;
  if (!n) return false;
  out = *n;
  return true;
}

bool json_u32(const JsonValue::Object& obj, const char* key, uint32_t& out) {
  uint64_t tmp = 0u;
  if (!json_u64(obj, key, tmp) || tmp > std::numeric_limits<uint32_t>::max()) return false;
  out = static_cast<uint32_t>(tmp);
  return true;
}

struct ControlClientConn {
  uint64_t conn_id = 0u;
  int fd = -1;
  bool read_eof = false;
  uint32_t pending_async_responses = 0u;
  std::string in_buf;
  std::string out_buf;
  size_t out_offset = 0u;
};

struct PendingClientResponse {
  uint64_t conn_id = 0u;
  std::string line;
};

struct PendingStopWaiter {
  uint64_t conn_id = 0u;
  std::string id_json;
};

struct ControlServerState {
  std::atomic<uint64_t> event_drops{0u};
  std::atomic<bool> socket_failed{false};

  std::mutex meta_mutex;
  std::string exe_basename;
  std::string version_str;
  uint64_t process_start_id = 0u;

  std::mutex lifecycle_mutex;
  std::mutex server_mutex;
  bool server_running = false;
  bool server_stop_requested = false;
  int listen_fd = -1;
  int wake_read_fd = -1;
  int wake_write_fd = -1;
  dev_t bound_dev = 0;
  ino_t bound_ino = 0;
  bool has_bound_identity = false;
  std::string socket_path;
  std::thread server_thread;
  std::thread stop_worker;
  bool stop_worker_running = false;
  std::vector<PendingStopWaiter> stop_waiters;
  std::deque<std::string> outbound_events;
  std::deque<PendingClientResponse> pending_responses;

  bool init_once_done = false;
  bool atexit_registered = false;
};

ControlServerState& control_state() {
  static ControlServerState* state = new ControlServerState();
  return *state;
}

void wake_server_locked(ControlServerState& st) noexcept {
  if (st.wake_write_fd >= 0) {
    const char byte = 1;
    (void)::write(st.wake_write_fd, &byte, 1u);
  }
}

void enqueue_outbound_event(ControlServerState& st, std::string line) noexcept {
  std::lock_guard<std::mutex> lock(st.server_mutex);
  if (!st.server_running) return;
  if (st.outbound_events.size() >= kOutboundQueueMaxEvents) {
    st.event_drops.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  try {
    st.outbound_events.push_back(std::move(line));
  } catch (...) {
    st.event_drops.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  wake_server_locked(st);
}

void sink_trigger_fired(const TriggerFireRecord& fire) noexcept {
  ControlServerState& st = control_state();
  try {
    std::string line = std::string("{\"schema\":\"") + kControlSchema +
                       "\",\"type\":\"trigger_fired\",\"fire\":" + fire_record_to_json(fire) +
                       "}\n";
    enqueue_outbound_event(st, std::move(line));
  } catch (...) {
    st.event_drops.fetch_add(1u, std::memory_order_relaxed);
  }
}

void sink_capture_state_changed(const char* state_name, uint64_t generation, bool collecting,
                                uint32_t duration_ms, bool failed, const char* pftrace_path,
                                const char* receipt_path) noexcept {
  ControlServerState& st = control_state();
  try {
    std::ostringstream line;
    line << "{\"schema\":\"" << kControlSchema << "\",\"type\":\"capture_state_changed\","
         << "\"state\":\"" << json_escape(state_name ? state_name : "Unknown")
         << "\",\"generation\":\"" << generation
         << "\",\"collecting\":" << (collecting ? "true" : "false")
         << ",\"duration_ms\":" << duration_ms << ",\"failed\":" << (failed ? "true" : "false");
    if (pftrace_path && pftrace_path[0] != '\0') {
      line << ",\"pftrace_path\":\"" << json_escape(pftrace_path) << '"';
    }
    if (receipt_path && receipt_path[0] != '\0') {
      line << ",\"receipt_path\":\"" << json_escape(receipt_path) << '"';
    }
    line << "}\n";
    enqueue_outbound_event(st, line.str());
  } catch (...) {
    st.event_drops.fetch_add(1u, std::memory_order_relaxed);
  }
}

void sink_hitch_observed(uint8_t cause_code, uint64_t interval_ns, uint64_t frame_ordinal,
                         uint64_t host_monotonic_ns) noexcept {
  ControlServerState& st = control_state();
  try {
    std::ostringstream line;
    line << "{\"schema\":\"" << kControlSchema << "\",\"type\":\"hitch_observed\","
         << "\"hitch_cause\":" << static_cast<uint32_t>(cause_code) << ",\"interval_ns\":\""
         << interval_ns << "\",\"frame_ordinal\":\"" << frame_ordinal
         << "\",\"host_monotonic_ns\":\"" << host_monotonic_ns << "\"}\n";
    enqueue_outbound_event(st, line.str());
  } catch (...) {
    st.event_drops.fetch_add(1u, std::memory_order_relaxed);
  }
}

void register_control_sinks() noexcept {
  ControlEventSink sink{};
  sink.on_trigger_fired = &sink_trigger_fired;
  sink.on_capture_state_changed = &sink_capture_state_changed;
  sink.on_hitch_observed = &sink_hitch_observed;
  register_control_event_sink(sink);
  ensure_trigger_session_observers();
}

bool set_nonblocking_cloexec(int fd) noexcept {
  const int flags = ::fcntl(fd, F_GETFL, 0);
  if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return false;
  const int fd_flags = ::fcntl(fd, F_GETFD, 0);
  if (fd_flags < 0 || ::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC) < 0) return false;
  return true;
}

void set_socket_nosigpipe(int fd) noexcept {
#ifdef SO_NOSIGPIPE
  const int one = 1;
  (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
  (void)fd;
#endif
}

void set_pipe_nosigpipe(int fd) noexcept {
#ifdef F_SETNOSIGPIPE
  (void)::fcntl(fd, F_SETNOSIGPIPE, 1);
#else
  (void)fd;
#endif
}

bool is_live_unix_socket(const std::string& path) noexcept {
  struct sockaddr_un addr{};
  if (path.empty() || path.size() >= sizeof(addr.sun_path)) return false;
  const int probe = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (probe < 0) return true;  // Fail closed when unable to probe.
  if (!set_nonblocking_cloexec(probe)) {
    ::close(probe);
    return true;
  }
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1u);
  const int rc = ::connect(probe, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr));
  const int err = errno;
  ::close(probe);
  if (rc == 0) return true;
  if (err == ECONNREFUSED || err == ENOENT) return false;
  return true;  // EINPROGRESS, EAGAIN, EACCES, etc. -> treat as live/owned.
}

bool bind_unix_socket_safe(const std::string& path, int& out_fd, dev_t& out_dev, ino_t& out_ino,
                           bool& out_has_id) noexcept {
  out_fd = -1;
  out_dev = 0;
  out_ino = 0;
  out_has_id = false;
  struct sockaddr_un addr{};
  if (path.empty() || path.size() >= sizeof(addr.sun_path)) {
    util::logf(util::LogLevel::Warn, "dxmt9-tracing",
               "control socket path empty or exceeds sun_path limit (%zu bytes): %s",
               sizeof(addr.sun_path) - 1u, path.c_str());
    return false;
  }
  const size_t slash = path.find_last_of('/');
  if (slash != std::string::npos && slash > 0u) {
    const std::string parent = path.substr(0u, slash);
    struct stat parent_st{};
    if (::lstat(parent.c_str(), &parent_st) != 0 || !S_ISDIR(parent_st.st_mode) ||
        S_ISLNK(parent_st.st_mode)) {
      util::logf(util::LogLevel::Warn, "dxmt9-tracing",
                 "control socket parent is missing or a symlink: %s", parent.c_str());
      return false;
    }
  }
  struct stat existing_st{};
  if (::lstat(path.c_str(), &existing_st) == 0) {
    if (S_ISLNK(existing_st.st_mode)) {
      util::logf(util::LogLevel::Warn, "dxmt9-tracing",
                 "refusing symlink at control socket path: %s", path.c_str());
      return false;
    }
    if (!S_ISSOCK(existing_st.st_mode)) {
      util::logf(util::LogLevel::Warn, "dxmt9-tracing",
                 "refusing non-socket existing file at control socket path: %s", path.c_str());
      return false;
    }
    if (is_live_unix_socket(path)) {
      util::logf(util::LogLevel::Warn, "dxmt9-tracing",
                 "refusing to hijack live control socket: %s", path.c_str());
      return false;
    }
    (void)::unlink(path.c_str());
  }
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0 || !set_nonblocking_cloexec(fd)) {
    if (fd >= 0) ::close(fd);
    return false;
  }
  set_socket_nosigpipe(fd);
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1u);
  if (::bind(fd, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) != 0) {
    util::logf(util::LogLevel::Warn, "dxmt9-tracing", "control socket bind failed (%s): %s",
               path.c_str(), std::strerror(errno));
    ::close(fd);
    return false;
  }
  struct stat bound_st{};
  if (::lstat(path.c_str(), &bound_st) == 0 && S_ISSOCK(bound_st.st_mode)) {
    out_dev = bound_st.st_dev;
    out_ino = bound_st.st_ino;
    out_has_id = true;
  }
  if (::chmod(path.c_str(), 0600u) != 0 ||
      ::listen(fd, static_cast<int>(kMaxControlClients)) != 0) {
    util::logf(util::LogLevel::Warn, "dxmt9-tracing", "control socket chmod/listen failed: %s",
               std::strerror(errno));
    ::close(fd);
    if (out_has_id) {
      struct stat cur_st{};
      if (::lstat(path.c_str(), &cur_st) == 0 && cur_st.st_dev == out_dev &&
          cur_st.st_ino == out_ino) {
        (void)::unlink(path.c_str());
      }
    }
    out_has_id = false;
    return false;
  }
  out_fd = fd;
  return true;
}

void compact_client_output(ControlClientConn& client) noexcept {
  if (client.out_offset == 0u) return;
  if (client.out_offset == client.out_buf.size()) {
    client.out_buf.clear();
    client.out_offset = 0u;
  } else if (client.out_offset >= 4096u || client.out_offset * 2u >= client.out_buf.size()) {
    client.out_buf.erase(0u, client.out_offset);
    client.out_offset = 0u;
  }
}

bool queue_client_output(ControlClientConn& client, std::string_view line) noexcept {
  const size_t pending = client.out_buf.size() - client.out_offset;
  if (pending + line.size() > kMaxControlOutboundBytes) {
    return false;
  }
  try {
    compact_client_output(client);
    client.out_buf.append(line.data(), line.size());
    return true;
  } catch (...) {
    return false;
  }
}

std::string build_error_response(const std::string& id_json, std::string_view message) {
  return std::string("{\"schema\":\"") + kControlSchema +
         "\",\"type\":\"response\",\"id\":" + id_json + ",\"ok\":false,\"error\":\"" +
         json_escape(message) + "\"}\n";
}

std::string build_ok_response(const std::string& id_json, const std::string& body_fields_json) {
  std::string out = std::string("{\"schema\":\"") + kControlSchema +
                    "\",\"type\":\"response\",\"id\":" + id_json + ",\"ok\":true";
  if (!body_fields_json.empty()) {
    out += ',';
    out += body_fields_json;
  }
  out += "}\n";
  return out;
}

bool parse_rule_json_object(const JsonValue::Object& obj, uint32_t default_id, TriggerRule& out) {
  std::string kind_str;
  if (!json_str(obj, "kind", kind_str) || !parse_trigger_kind(kind_str, out.kind)) return false;
  out.rule_id = default_id;
  (void)json_u32(obj, "rule_id", out.rule_id);
  std::string metric_str;
  if (json_str(obj, "metric_field", metric_str) && !metric_str.empty() && metric_str != "none") {
    if (!parse_metric_field(metric_str, out.metric_field)) return false;
  }
  std::string cmp_str;
  if (json_str(obj, "comparison_mode", cmp_str) &&
      !parse_compare_mode(cmp_str, out.comparison_mode)) {
    return false;
  }
  if (const auto* thr = json_get(obj, "threshold")) {
    if (const auto* num = std::get_if<uint64_t>(&thr->data)) {
      out.threshold = *num;
    } else if (const auto* s = std::get_if<std::string>(&thr->data)) {
      if (!parse_u64_strict(*s, out.threshold)) return false;
    } else {
      return false;
    }
  }
  (void)json_u32(obj, "consecutive_frames", out.consecutive_frames);
  if (out.consecutive_frames == 0u) out.consecutive_frames = 1u;
  (void)json_u32(obj, "duration_ms", out.duration_ms);
  (void)json_u32(obj, "post_trigger_ms", out.post_trigger_ms);
  (void)json_u32(obj, "cooldown_ms", out.cooldown_ms);
  (void)json_u32(obj, "max_fires", out.max_fires);
  if (out.max_fires == 0u) out.max_fires = 1u;
  if (const auto* act = json_get(obj, "actions")) {
    if (const auto* num = std::get_if<uint64_t>(&act->data)) {
      out.actions = static_cast<uint32_t>(*num);
    } else if (const auto* arr = std::get_if<JsonValue::Array>(&act->data)) {
      uint32_t mask = 0u;
      for (const JsonValue& elem : *arr) {
        const auto* s = std::get_if<std::string>(&elem.data);
        if (!s) return false;
        uint32_t bit = 0u;
        if (!parse_actions_mask(*s, bit)) return false;
        mask |= bit;
      }
      out.actions = mask;
    } else {
      return false;
    }
  }
  return true;
}

std::string build_status_fields(ControlServerState& st) {
  const TriggerRuntimeSnapshot snap = read_trigger_runtime_snapshot();
  std::string sock_path;
  {
    std::lock_guard<std::mutex> lock(st.server_mutex);
    sock_path = st.socket_path;
  }
  std::ostringstream out;
  out << "\"triggers_active\":" << (snap.triggers_active ? "true" : "false") << ",\"fire_count\":\""
      << snap.fire_count << "\",\"dispatch_drops\":\"" << snap.dispatch_drops
      << "\",\"control_event_drops\":\"" << st.event_drops.load(std::memory_order_relaxed)
      << "\",\"control_socket_failed\":"
      << (st.socket_failed.load(std::memory_order_relaxed) ? "true" : "false")
      << ",\"socket_path\":\"" << json_escape(sock_path) << "\",\"capture_state\":\""
      << json_escape(snap.capture_state) << "\",\"capture_generation\":\""
      << snap.capture_generation << "\",\"capture_duration_ms\":" << snap.capture_duration_ms
      << ",\"external_state\":\"" << external_capture_state_name(snap.external_state)
      << "\",\"hud_status\":\"" << json_escape(snap.hud_status) << "\",\"pftrace_path\":\""
      << json_escape(snap.pftrace_path) << "\",\"receipt_path\":\""
      << json_escape(snap.receipt_path) << "\",\"rules\":[";
  for (size_t i = 0u; i < snap.rules.size(); ++i) {
    if (i > 0u) out << ',';
    out << rule_to_json(snap.rules[i]);
  }
  out << "],\"last_fire\":";
  if (snap.has_last_fire) {
    out << fire_record_to_json(snap.last_fire);
  } else {
    out << "null";
  }
  return out.str();
}

bool ensure_private_runtime_dir(const std::string& dir) noexcept {
  struct stat st{};
  if (::lstat(dir.c_str(), &st) == 0) {
    if (!S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) return false;
    if (st.st_uid != ::geteuid()) return false;
    if ((st.st_mode & 0777u) != 0700u && ::chmod(dir.c_str(), 0700u) != 0) return false;
    return true;
  }
  if (::mkdir(dir.c_str(), 0700u) != 0) {
    if (errno != EEXIST) return false;
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) {
      return false;
    }
  }
  return true;
}

std::string resolve_default_socket_path() {
  std::string runtime_dir = util::getenvString("DXMT9_TRACE_RUNTIME_DIR");
  if (runtime_dir.empty()) {
    runtime_dir = "/tmp/dxmt9-ctl-" + std::to_string(static_cast<unsigned long long>(::geteuid()));
  }
  if (!ensure_private_runtime_dir(runtime_dir)) {
    return {};
  }
  return runtime_dir + "/p" + std::to_string(static_cast<unsigned long long>(::getpid())) + ".sock";
}

void spawn_async_stop_capture(ControlServerState& st, uint64_t conn_id, std::string id_json) {
  std::unique_lock<std::mutex> lock(st.server_mutex);
  if (!st.server_running || st.server_stop_requested) {
    st.pending_responses.push_back(
        PendingClientResponse{conn_id, build_error_response(id_json, "control server stopping")});
    wake_server_locked(st);
    return;
  }
  try {
    st.stop_waiters.push_back(PendingStopWaiter{conn_id, std::move(id_json)});
  } catch (...) {
    st.pending_responses.push_back(
        PendingClientResponse{conn_id, build_error_response("null", "failed to queue stop")});
    wake_server_locked(st);
    return;
  }
  if (st.stop_worker_running) {
    return;
  }
  if (st.stop_worker.joinable()) {
    std::thread prev_worker = std::move(st.stop_worker);
    lock.unlock();
    prev_worker.join();
    lock.lock();
    if (!st.server_running || st.server_stop_requested || st.stop_waiters.empty()) {
      for (auto& w : st.stop_waiters) {
        st.pending_responses.push_back(PendingClientResponse{
            w.conn_id, build_error_response(w.id_json, "control server stopping")});
      }
      st.stop_waiters.clear();
      wake_server_locked(st);
      return;
    }
    if (st.stop_worker_running) {
      return;
    }
  }
  st.stop_worker_running = true;
  try {
    st.stop_worker = std::thread([&st]() noexcept {
      for (;;) {
        const bool ok = stop_and_finalize();
        std::vector<PendingStopWaiter> waiters;
        bool stop_more = false;
        {
          std::lock_guard<std::mutex> resp_lock(st.server_mutex);
          waiters.swap(st.stop_waiters);
          if (st.server_running) {
            for (auto& w : waiters) {
              try {
                std::string resp = build_ok_response(
                    w.id_json, std::string("\"stopped_complete\":") + (ok ? "true" : "false"));
                st.pending_responses.push_back(PendingClientResponse{w.conn_id, std::move(resp)});
              } catch (...) {
                st.event_drops.fetch_add(1u, std::memory_order_relaxed);
              }
            }
            if (!waiters.empty()) {
              wake_server_locked(st);
            }
          }
          if (st.server_stop_requested || !st.server_running || st.stop_waiters.empty()) {
            st.stop_worker_running = false;
            stop_more = true;
          }
        }
        if (stop_more) {
          return;
        }
      }
    });
  } catch (...) {
    st.stop_worker_running = false;
    std::vector<PendingStopWaiter> waiters;
    waiters.swap(st.stop_waiters);
    for (auto& w : waiters) {
      st.pending_responses.push_back(PendingClientResponse{
          w.conn_id, build_error_response(w.id_json, "failed to launch stop")});
    }
    wake_server_locked(st);
  }
}

std::string handle_control_line(ControlServerState& st, uint64_t conn_id, std::string_view line) {
  JsonValue root;
  MiniJsonParser parser(line);
  if (!parser.parse(root)) {
    return build_error_response("null", "malformed json");
  }
  const auto* obj = std::get_if<JsonValue::Object>(&root.data);
  if (!obj) {
    return build_error_response("null", "request must be a json object");
  }
  std::string id_json = "null";
  if (const auto* id_val = json_get(*obj, "id")) {
    if (const auto* n = std::get_if<uint64_t>(&id_val->data)) {
      id_json = std::to_string(*n);
    } else if (const auto* s = std::get_if<std::string>(&id_val->data)) {
      id_json = "\"" + json_escape(*s) + "\"";
    }
  }
  std::string req_type;
  if (!json_str(*obj, "type", req_type)) {
    return build_error_response(id_json, "missing request type");
  }
  if (req_type == "hello") {
    std::string exe;
    std::string version;
    uint64_t start_id = 0u;
    {
      std::lock_guard<std::mutex> lock(st.meta_mutex);
      exe = st.exe_basename;
      version = st.version_str;
      start_id = st.process_start_id;
    }
    std::string sock_path;
    {
      std::lock_guard<std::mutex> lock(st.server_mutex);
      sock_path = st.socket_path;
    }
    std::ostringstream fields;
    fields << "\"pid\":" << static_cast<uint64_t>(::getpid()) << ",\"process_start_id\":\""
           << start_id << "\",\"exe_basename\":\"" << json_escape(exe) << "\",\"version\":\""
           << json_escape(version) << "\",\"socket_path\":\"" << json_escape(sock_path)
           << "\",\"perfetto_compiled\":" << (DXMT9_HAS_PERFETTO ? "true" : "false")
           << ",\"max_rules\":" << kMaxTriggerRules << ",\"max_clients\":" << kMaxControlClients;
    return build_ok_response(id_json, fields.str());
  }
  if (req_type == "status") {
    return build_ok_response(id_json, build_status_fields(st));
  }
  if (req_type == "arm_triggers") {
    std::array<TriggerRule, kMaxTriggerRules> parsed{};
    size_t count = 0u;
    std::string rules_text;
    if (json_str(*obj, "rules_text", rules_text)) {
      if (!parse_trigger_spec_string(rules_text, parsed, count)) {
        return build_error_response(id_json, "invalid rules_text");
      }
    } else if (const auto* arr_val = json_get(*obj, "rules")) {
      const auto* arr = std::get_if<JsonValue::Array>(&arr_val->data);
      if (!arr || arr->empty() || arr->size() > kMaxTriggerRules) {
        return build_error_response(id_json, "rules must be an array of 1..8 objects");
      }
      for (size_t i = 0u; i < arr->size(); ++i) {
        const auto* item_obj = std::get_if<JsonValue::Object>(&(*arr)[i].data);
        if (!item_obj ||
            !parse_rule_json_object(*item_obj, static_cast<uint32_t>(i + 1u), parsed[i])) {
          return build_error_response(id_json, "invalid rule object");
        }
      }
      count = arr->size();
    } else {
      return build_error_response(id_json, "missing rules or rules_text");
    }
    if (!arm_runtime_triggers(std::span<const TriggerRule>(parsed.data(), count))) {
      return build_error_response(id_json, "failed to arm triggers");
    }
    return build_ok_response(id_json, "\"armed_count\":" + std::to_string(count));
  }
  if (req_type == "disarm_triggers") {
    disarm_runtime_triggers();
    return build_ok_response(id_json, "\"armed_count\":0");
  }
  if (req_type == "fire_now") {
    uint32_t duration_ms = 5000u;
    uint32_t post_trigger_ms = 1000u;
    uint32_t actions = trigger_action::kAll;
    std::string reason = "manual";
    (void)json_u32(*obj, "duration_ms", duration_ms);
    (void)json_u32(*obj, "post_trigger_ms", post_trigger_ms);
    (void)json_str(*obj, "reason", reason);
    if (const auto* act = json_get(*obj, "actions")) {
      if (const auto* num = std::get_if<uint64_t>(&act->data)) {
        actions = static_cast<uint32_t>(*num);
      } else if (const auto* arr = std::get_if<JsonValue::Array>(&act->data)) {
        uint32_t mask = 0u;
        for (const JsonValue& elem : *arr) {
          const auto* s = std::get_if<std::string>(&elem.data);
          if (!s) return build_error_response(id_json, "invalid actions element");
          uint32_t bit = 0u;
          if (!parse_actions_mask(*s, bit)) return build_error_response(id_json, "unknown action");
          mask |= bit;
        }
        actions = mask;
      } else {
        return build_error_response(id_json, "invalid actions");
      }
    }
    const bool fired = fire_manual_trigger(duration_ms, post_trigger_ms, actions, reason.c_str());
    return build_ok_response(id_json, std::string("\"fired\":") + (fired ? "true" : "false"));
  }
  if (req_type == "stop_capture") {
    spawn_async_stop_capture(st, conn_id, id_json);
    return {};
  }
  if (req_type == "dump_flight") {
    std::string label = "control_socket";
    (void)json_str(*obj, "label", label);
    const bool dumped = invoke_flight_dump_hook(label.c_str());
    return build_ok_response(id_json, std::string("\"dumped\":") + (dumped ? "true" : "false"));
  }
  if (req_type == "set_external_state") {
    std::string state_name;
    if (!json_str(*obj, "state", state_name)) {
      return build_error_response(id_json, "missing state");
    }
    ExternalCaptureState ext = ExternalCaptureState::Idle;
    if (!parse_external_state_name(state_name, ext)) {
      return build_error_response(id_json, "unknown external state");
    }
    set_external_capture_state(ext);
    return build_ok_response(
        id_json, "\"external_state\":\"" + std::string(external_capture_state_name(ext)) + "\"");
  }
  return build_error_response(id_json, "unknown command type");
}

void control_server_main(ControlServerState& st) noexcept {
  std::vector<ControlClientConn> clients;
  clients.reserve(kMaxControlClients);
  std::array<char, 4096> read_buf{};
  uint64_t next_conn_id = 1u;

  for (;;) {
    int listen_fd = -1;
    int wake_read_fd = -1;
    bool stopping = false;
    {
      std::lock_guard<std::mutex> lock(st.server_mutex);
      stopping = st.server_stop_requested;
      listen_fd = st.listen_fd;
      wake_read_fd = st.wake_read_fd;
      while (!st.pending_responses.empty()) {
        PendingClientResponse resp = std::move(st.pending_responses.front());
        st.pending_responses.pop_front();
        for (auto it = clients.begin(); it != clients.end(); ++it) {
          if (it->conn_id == resp.conn_id) {
            if (it->pending_async_responses > 0u) {
              --it->pending_async_responses;
            }
            if (!queue_client_output(*it, resp.line)) {
              st.event_drops.fetch_add(1u, std::memory_order_relaxed);
              ::close(it->fd);
              clients.erase(it);
            }
            break;
          }
        }
      }
      while (!st.outbound_events.empty()) {
        const std::string event_line = std::move(st.outbound_events.front());
        st.outbound_events.pop_front();
        for (auto it = clients.begin(); it != clients.end();) {
          if (!queue_client_output(*it, event_line)) {
            st.event_drops.fetch_add(1u, std::memory_order_relaxed);
            ::close(it->fd);
            it = clients.erase(it);
          } else {
            ++it;
          }
        }
      }
    }
    if (stopping) {
      const std::string exit_line =
          std::string("{\"schema\":\"") + kControlSchema + "\",\"type\":\"process_exiting\"}\n";
      for (auto& c : clients) {
        (void)queue_client_output(c, exit_line);
        const size_t rem = c.out_buf.size() - c.out_offset;
        if (rem > 0u) {
          (void)::write(c.fd, c.out_buf.data() + c.out_offset, rem);
        }
        ::close(c.fd);
      }
      clients.clear();
      return;
    }

    std::vector<struct pollfd> fds;
    fds.reserve(2u + clients.size());
    fds.push_back(pollfd{listen_fd, POLLIN, 0});
    fds.push_back(pollfd{wake_read_fd, POLLIN, 0});
    for (const auto& c : clients) {
      short ev = c.read_eof ? 0 : POLLIN;
      if (c.out_offset < c.out_buf.size()) ev |= POLLOUT;
      fds.push_back(pollfd{c.fd, ev, 0});
    }

    const int rc = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 100);
    if (rc < 0) {
      if (errno == EINTR) continue;
      break;
    }

    if (fds[1].revents & POLLIN) {
      std::array<char, 64> drain{};
      while (::read(wake_read_fd, drain.data(), drain.size()) > 0) {
      }
    }

    const size_t polled_client_count = clients.size();
    if (fds[0].revents & POLLIN) {
      for (;;) {
        const int client_fd = ::accept(listen_fd, nullptr, nullptr);
        if (client_fd < 0) break;
        if (clients.size() >= kMaxControlClients || !set_nonblocking_cloexec(client_fd)) {
          st.event_drops.fetch_add(1u, std::memory_order_relaxed);
          ::close(client_fd);
          continue;
        }
        set_socket_nosigpipe(client_fd);
        ControlClientConn conn{};
        conn.conn_id = next_conn_id++;
        conn.fd = client_fd;
        clients.push_back(std::move(conn));
      }
    }

    size_t remaining_polled = polled_client_count;
    size_t fd_idx = 2u;
    for (size_t i = 0u; i < remaining_polled;) {
      const short rev = fds[fd_idx++].revents;
      bool drop = (rev & (POLLERR | POLLNVAL)) != 0;
      if (!drop && !clients[i].read_eof && (rev & POLLIN)) {
        for (;;) {
          const ssize_t n = ::read(clients[i].fd, read_buf.data(), read_buf.size());
          if (n > 0) {
            clients[i].in_buf.append(read_buf.data(), static_cast<size_t>(n));
            if (clients[i].in_buf.size() > kMaxControlLineBytes + 1u) {
              drop = true;
              break;
            }
            size_t nl = std::string::npos;
            while ((nl = clients[i].in_buf.find('\n')) != std::string::npos) {
              if (nl > kMaxControlLineBytes) {
                drop = true;
                break;
              }
              const std::string line = clients[i].in_buf.substr(0u, nl);
              clients[i].in_buf.erase(0u, nl + 1u);
              if (line.empty()) continue;
              const std::string resp = handle_control_line(st, clients[i].conn_id, line);
              if (resp.empty()) {
                ++clients[i].pending_async_responses;
              } else if (!queue_client_output(clients[i], resp)) {
                drop = true;
                break;
              }
            }
            if (drop) break;
          } else if (n == 0) {
            clients[i].read_eof = true;
            break;
          } else {
            if (errno != EAGAIN && errno != EWOULDBLOCK) drop = true;
            break;
          }
        }
      }
      if (!drop && (rev & POLLHUP)) {
        clients[i].read_eof = true;
      }
      if (!drop && clients[i].out_offset < clients[i].out_buf.size()) {
        const size_t rem = clients[i].out_buf.size() - clients[i].out_offset;
        const ssize_t w =
            ::write(clients[i].fd, clients[i].out_buf.data() + clients[i].out_offset, rem);
        if (w > 0) {
          clients[i].out_offset += static_cast<size_t>(w);
          compact_client_output(clients[i]);
        } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
          drop = true;
        }
      }
      if (!drop && clients[i].read_eof && clients[i].pending_async_responses == 0u &&
          clients[i].out_offset >= clients[i].out_buf.size()) {
        drop = true;
      }
      if (drop) {
        ::close(clients[i].fd);
        clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(i));
        --remaining_polled;
      } else {
        ++i;
      }
    }
  }
}

bool start_server_locked(ControlServerState& st, const std::string& path) noexcept {
  if (st.server_running) return true;
  int listen_fd = -1;
  dev_t bound_dev = 0;
  ino_t bound_ino = 0;
  bool has_bound_id = false;
  if (!bind_unix_socket_safe(path, listen_fd, bound_dev, bound_ino, has_bound_id)) {
    st.socket_failed.store(true, std::memory_order_relaxed);
    return false;
  }
  int wake_fds[2] = {-1, -1};
  if (::pipe(wake_fds) != 0 || !set_nonblocking_cloexec(wake_fds[0]) ||
      !set_nonblocking_cloexec(wake_fds[1])) {
    if (wake_fds[0] >= 0) ::close(wake_fds[0]);
    if (wake_fds[1] >= 0) ::close(wake_fds[1]);
    ::close(listen_fd);
    if (has_bound_id) {
      struct stat cur_st{};
      if (::lstat(path.c_str(), &cur_st) == 0 && cur_st.st_dev == bound_dev &&
          cur_st.st_ino == bound_ino) {
        (void)::unlink(path.c_str());
      }
    }
    return false;
  }
  set_pipe_nosigpipe(wake_fds[1]);
  st.listen_fd = listen_fd;
  st.wake_read_fd = wake_fds[0];
  st.wake_write_fd = wake_fds[1];
  st.bound_dev = bound_dev;
  st.bound_ino = bound_ino;
  st.has_bound_identity = has_bound_id;
  st.socket_path = path;
  st.server_stop_requested = false;
  st.server_running = true;
  try {
    st.server_thread = std::thread([&st] { control_server_main(st); });
  } catch (...) {
    st.server_running = false;
    ::close(st.listen_fd);
    ::close(st.wake_read_fd);
    ::close(st.wake_write_fd);
    st.listen_fd = -1;
    st.wake_read_fd = -1;
    st.wake_write_fd = -1;
    if (has_bound_id) {
      struct stat cur_st{};
      if (::lstat(path.c_str(), &cur_st) == 0 && cur_st.st_dev == bound_dev &&
          cur_st.st_ino == bound_ino) {
        (void)::unlink(path.c_str());
      }
    }
    st.has_bound_identity = false;
    st.socket_path.clear();
    return false;
  }
  return true;
}

void stop_server(ControlServerState& st) noexcept {
  std::lock_guard<std::mutex> lifecycle_lock(st.lifecycle_mutex);
  std::thread thread_to_join;
  std::thread stop_worker_to_join;
  int listen_fd = -1;
  int wake_read_fd = -1;
  int wake_write_fd = -1;
  dev_t bound_dev = 0;
  ino_t bound_ino = 0;
  bool has_bound_id = false;
  std::string path;
  {
    std::lock_guard<std::mutex> lock(st.server_mutex);
    if (!st.server_running) return;
    st.server_stop_requested = true;
    wake_server_locked(st);
    thread_to_join = std::move(st.server_thread);
    stop_worker_to_join = std::move(st.stop_worker);
    st.stop_waiters.clear();
  }
  if (thread_to_join.joinable()) thread_to_join.join();
  if (stop_worker_to_join.joinable()) stop_worker_to_join.join();
  {
    std::lock_guard<std::mutex> lock(st.server_mutex);
    listen_fd = st.listen_fd;
    wake_read_fd = st.wake_read_fd;
    wake_write_fd = st.wake_write_fd;
    bound_dev = st.bound_dev;
    bound_ino = st.bound_ino;
    has_bound_id = st.has_bound_identity;
    path = std::move(st.socket_path);
    st.listen_fd = -1;
    st.wake_read_fd = -1;
    st.wake_write_fd = -1;
    st.has_bound_identity = false;
    st.server_running = false;
    st.server_stop_requested = false;
    st.stop_worker_running = false;
    st.stop_waiters.clear();
    st.outbound_events.clear();
    st.pending_responses.clear();
  }
  if (listen_fd >= 0) ::close(listen_fd);
  if (wake_read_fd >= 0) ::close(wake_read_fd);
  if (wake_write_fd >= 0) ::close(wake_write_fd);
  if (!path.empty() && has_bound_id) {
    struct stat cur_st{};
    if (::lstat(path.c_str(), &cur_st) == 0 && cur_st.st_dev == bound_dev &&
        cur_st.st_ino == bound_ino) {
      (void)::unlink(path.c_str());
    }
  }
}

}  // namespace

void initialize_triggers_and_control(std::string_view exe_basename,
                                     const char* version_str) noexcept {
  register_control_sinks();
  ControlServerState& st = control_state();
  {
    std::lock_guard<std::mutex> lock(st.meta_mutex);
    if (!exe_basename.empty()) st.exe_basename = std::string(exe_basename);
    if (version_str) st.version_str = version_str;
    if (st.process_start_id == 0u) st.process_start_id = now_ns();
  }
  bool should_register_exit = false;
  {
    std::lock_guard<std::mutex> lock(st.server_mutex);
    if (st.init_once_done) return;
    st.init_once_done = true;
    if (!st.atexit_registered) {
      st.atexit_registered = true;
      should_register_exit = true;
    }
  }
  if (should_register_exit) {
    std::atexit(&shutdown_triggers_and_control);
  }
  std::string trigger_env = util::getenvString("DXMT9_TRACE_TRIGGER");
  if (trigger_env.empty()) {
    if (auto cfg_trigger = util::lookupAuxiliaryConfigValue("dxmt9.trace.trigger", exe_basename)) {
      trigger_env = std::move(*cfg_trigger);
    }
  }
  if (!trigger_env.empty()) {
    std::array<TriggerRule, kMaxTriggerRules> parsed{};
    size_t count = 0u;
    if (parse_trigger_spec_string(trigger_env, parsed, count)) {
      (void)arm_runtime_triggers(std::span<const TriggerRule>(parsed.data(), count));
    } else {
      util::logf(util::LogLevel::Warn, "dxmt9-tracing", "invalid DXMT9_TRACE_TRIGGER ignored: %s",
                 trigger_env.c_str());
    }
  }
  std::string sock_path = util::getenvString("DXMT9_TRACE_CONTROL_SOCKET");
  if (sock_path.empty()) {
    sock_path = configured_control_socket_path();
  }
  if (sock_path.empty()) {
    if (auto cfg_sock =
            util::lookupAuxiliaryConfigValue("dxmt9.trace.controlSocket", exe_basename)) {
      sock_path = std::move(*cfg_sock);
    }
  }
  bool control_enabled = util::getenvFlag("DXMT9_TRACE_CONTROL");
  if (!control_enabled && sock_path.empty()) {
    if (auto cfg_ctl = util::lookupAuxiliaryConfigValue("dxmt9.trace.control", exe_basename)) {
      std::string lower;
      lower.reserve(cfg_ctl->size());
      for (char ch : *cfg_ctl) {
        lower.push_back(static_cast<char>((ch >= 'A' && ch <= 'Z') ? (ch - 'A' + 'a') : ch));
      }
      if (lower == "1" || lower == "true" || lower == "on" || lower == "yes") {
        control_enabled = true;
      } else if (lower == "0" || lower == "false" || lower == "off" || lower == "no" ||
                 lower.empty()) {
        control_enabled = false;
      }
    }
  }
  if (sock_path.empty() && control_enabled) {
    sock_path = resolve_default_socket_path();
  }
  if (!sock_path.empty()) {
    std::lock_guard<std::mutex> lock(st.server_mutex);
    (void)start_server_locked(st, sock_path);
  }
}

void shutdown_triggers_and_control() noexcept {
  ControlServerState& st = control_state();
  stop_server(st);
  disarm_runtime_triggers();
  shutdown_trigger_dispatch(/*permanent=*/true);
}

bool start_control_server_for_test(const std::string& socket_path,
                                   std::string_view exe_basename) noexcept {
  register_control_sinks();
  ControlServerState& st = control_state();
  {
    std::lock_guard<std::mutex> lock(st.meta_mutex);
    st.exe_basename = std::string(exe_basename);
    st.version_str = "test";
    if (st.process_start_id == 0u) st.process_start_id = now_ns();
  }
  st.socket_failed.store(false, std::memory_order_relaxed);
  std::lock_guard<std::mutex> lock(st.server_mutex);
  return start_server_locked(st, socket_path);
}

void stop_control_server_for_test() noexcept {
  ControlServerState& st = control_state();
  stop_server(st);
  reset_trigger_state_for_test();
  st.event_drops.store(0u, std::memory_order_relaxed);
}

uint64_t control_event_drops() noexcept {
  return control_state().event_drops.load(std::memory_order_relaxed);
}

std::string active_control_socket_path() {
  std::lock_guard<std::mutex> lock(control_state().server_mutex);
  return control_state().socket_path;
}

}  // namespace dxmt9::tracing
