#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace dxmt9::util {

inline std::string getenvString(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

inline std::optional<std::string> getenvOptionalString(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::optional<std::string>(value) : std::nullopt;
}

inline bool getenvFlag(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

inline bool getenvFlagDefault(const char* name, bool defaultValue) {
  const char* value = std::getenv(name);
  if (value == nullptr || value[0] == '\0') {
    return defaultValue;
  }
  return std::strcmp(value, "0") != 0;
}

inline bool getenvEquals(const char* name, std::string_view expected) {
  const char* value = std::getenv(name);
  return value != nullptr && expected == value;
}

inline std::optional<std::uint32_t> getenvU32(const char* name) {
  const char* value = std::getenv(name);
  if (!value || value[0] == '\0' || value[0] == '-') {
    return std::nullopt;
  }
  char* end = nullptr;
  const auto parsed = std::strtoul(value, &end, 10);
  if (!end || *end != '\0') {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(parsed);
}

inline std::optional<std::uint32_t> getenvU32Auto(const char* name) {
  const char* value = std::getenv(name);
  if (!value || value[0] == '\0' || value[0] == '-') {
    return std::nullopt;
  }
  char* end = nullptr;
  const auto parsed = std::strtoull(value, &end, 0);
  if (!end || *end != '\0') {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(parsed);
}

inline std::optional<std::uint64_t> getenvU64(const char* name) {
  const char* value = std::getenv(name);
  if (!value || value[0] == '\0' || value[0] == '-') {
    return std::nullopt;
  }
  char* end = nullptr;
  const auto parsed = std::strtoull(value, &end, 10);
  if (!end || *end != '\0') {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>(parsed);
}

inline std::optional<std::uint64_t> getenvU64Auto(const char* name) {
  const char* value = std::getenv(name);
  if (!value || value[0] == '\0' || value[0] == '-') {
    return std::nullopt;
  }
  char* end = nullptr;
  const auto parsed = std::strtoull(value, &end, 0);
  if (!end || *end != '\0') {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>(parsed);
}

}  // namespace dxmt9::util
