#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace dxmt9::tracing {

inline constexpr uint32_t kMaxControlClients = 4u;
inline constexpr size_t kMaxControlLineBytes = 16u * 1024u;
inline constexpr size_t kMaxControlOutboundBytes = 64u * 1024u;

// Cold Layer-3 control plane (dxmt9.trace.control.v1 over AF_UNIX NDJSON).
void initialize_triggers_and_control(std::string_view exe_basename = {},
                                     const char* version_str = nullptr) noexcept;
void shutdown_triggers_and_control() noexcept;

bool start_control_server_for_test(const std::string& socket_path,
                                   std::string_view exe_basename = "test.exe") noexcept;
void stop_control_server_for_test() noexcept;

uint64_t control_event_drops() noexcept;
std::string active_control_socket_path();

}  // namespace dxmt9::tracing
