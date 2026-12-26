#include "log.hpp"
#include "util_diagnostic_report.hpp"

#include "config/config.hpp"
#include "util_string.hpp"

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace dxmt9::util {

namespace {

std::mutex& logNameMutex() {
  static std::mutex mutex;
  return mutex;
}

std::string& configuredExeNameOverride() {
  static std::string name;
  return name;
}

std::string executableBaseName() {
  {
    std::lock_guard lock(logNameMutex());
    if (!configuredExeNameOverride().empty()) {
      return configuredExeNameOverride();
    }
  }
#if defined(_WIN32)
  std::array<char, MAX_PATH> path{};
  const DWORD len = GetModuleFileNameA(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (len != 0) {
    return std::filesystem::path(std::string(path.data(), len)).stem().string();
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  (void)_NSGetExecutablePath(nullptr, &size);
  if (size != 0) {
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) == 0) {
      return std::filesystem::path(path.c_str()).stem().string();
    }
  }
#endif
  return "dxmt9";
}

std::string logFilePath() {
  static const std::string value = [] {
    const auto path = getenvString("DXMT9_LOG_PATH");
    if (path.empty() || path == "none") {
      return std::string();
    }
    const std::filesystem::path fsPath(path);
#if defined(_WIN32)
    const DWORD attrs = GetFileAttributesW(fsPath.c_str());
    const bool isDir =
        attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u;
    const bool isFile =
        attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u;
#else
    std::error_code ec;
    const bool isDir = std::filesystem::is_directory(fsPath, ec);
    const bool isFile = !isDir && std::filesystem::is_regular_file(fsPath, ec);
#endif
    const std::string resolved = resolveLogFileTarget(path, executableBaseName(), isDir, isFile);
    if (resolved.empty()) {
      return std::string();
    }
    const std::filesystem::path parent = std::filesystem::path(resolved).parent_path();
    if (!parent.empty()) {
      std::error_code createEc;
      std::filesystem::create_directories(parent, createEc);
      if (createEc) {
        std::fprintf(stderr, "[dxmt9] warn: failed to prepare log directory '%s'\n",
                     parent.string().c_str());
        return std::string();
      }
    }
    return resolved;
  }();
  return value;
}

std::ofstream& logFile() {
  static std::ofstream file = [] {
    const auto path = logFilePath();
    if (path.empty()) {
      return std::ofstream{};
    }
    std::ofstream out(path, std::ios::app);
    if (!out) {
      std::fprintf(stderr, "[dxmt9] warn: failed to open log file '%s'\n", path.c_str());
    }
    return out;
  }();
  return file;
}

void initializeLogSink() {
  static const bool initialized = [] {
    auto& file = logFile();
    (void)file;
    return true;
  }();
  (void)initialized;
}

std::mutex& logMutex() {
  static std::mutex mutex;
  return mutex;
}

const char* levelPrefix(LogLevel level) {
  switch (level) {
    case LogLevel::Trace:
      return "trace";
    case LogLevel::Debug:
      return "debug";
    case LogLevel::Info:
      return "info";
    case LogLevel::Warn:
      return "warn";
    case LogLevel::Error:
      return "error";
    case LogLevel::None:
      return "none";
  }
  return "info";
}

}  // namespace

void setLogExecutableBaseName(std::string_view name) noexcept {
  if (name.empty()) {
    return;
  }
  const std::string stem = std::filesystem::path(name).stem().string();
  if (stem.empty()) {
    return;
  }
  std::lock_guard lock(logNameMutex());
  configuredExeNameOverride() = stem;
}

std::string resolveLogFileTarget(std::string_view configuredPath, std::string_view exeStem,
                                 bool pathIsExistingDir, bool pathIsExistingFile) {
  if (configuredPath.empty() || configuredPath == "none") {
    return {};
  }
  const std::filesystem::path fsPath(configuredPath);
  const std::string safeStem = exeStem.empty() ? std::string("dxmt9") : std::string(exeStem);
  if (pathIsExistingDir) {
    return (fsPath / (safeStem + "_dxmt9.log")).string();
  }
  if (pathIsExistingFile) {
    return std::string(configuredPath);
  }
  const std::string ext = str::toLowerAscii(fsPath.extension().string());
  if (ext == ".log" || ext == ".txt") {
    return std::string(configuredPath);
  }
  return (fsPath / (safeStem + "_dxmt9.log")).string();
}

LogLevel configuredLogLevel() {
  static const LogLevel level = [] {
    const auto value = str::toLowerAscii(getenvString("DXMT9_LOG_LEVEL"));
    if (value == "trace") return LogLevel::Trace;
    if (value == "debug") return LogLevel::Debug;
    if (value == "info" || value.empty()) return LogLevel::Info;
    if (value == "warn") return LogLevel::Warn;
    if (value == "error") return LogLevel::Error;
    if (value == "none") return LogLevel::None;
    return LogLevel::Info;
  }();
  initializeLogSink();
  return level;
}

bool shouldLog(LogLevel level) {
  return level >= configuredLogLevel() && configuredLogLevel() != LogLevel::None;
}

static void logLineImpl(LogLevel level, const char* tag, const std::string& line, bool truncated,
                        bool writeLegacy, bool writeDiagnostic) {
  if (writeDiagnostic) diagnostics::report(tag ? tag : "dxmt9", line, truncated);
  if (!writeLegacy) return;
  std::lock_guard lock(logMutex());
  std::ostringstream out;
  out << '[' << (tag ? tag : "dxmt9") << "] " << levelPrefix(level) << ": " << line << '\n';
  const auto rendered = out.str();
  std::fputs(rendered.c_str(), stderr);
  std::fflush(stderr);
  auto& file = logFile();
  if (file) {
    file << rendered;
    file.flush();
  }
}

void logLine(LogLevel level, const char* tag, const std::string& line) {
  const bool writeLegacy = shouldLog(level);
  const bool writeDiagnostic = diagnostics::interested(tag ? tag : "dxmt9");
  if (writeLegacy || writeDiagnostic)
    logLineImpl(level, tag, line, false, writeLegacy, writeDiagnostic);
}

void vlogf(LogLevel level, const char* tag, const char* fmt, std::va_list args) {
  const bool writeLegacy = shouldLog(level);
  const bool writeDiagnostic = diagnostics::interested(tag ? tag : "dxmt9");
  if (!writeLegacy && !writeDiagnostic) return;
  std::array<char, 4096> buffer{};
  const int written = std::vsnprintf(buffer.data(), buffer.size(), fmt, args);
  if (written <= 0) {
    return;
  }
  logLineImpl(level, tag,
              std::string(buffer.data(), static_cast<std::size_t>(std::min<int>(
                                             written, static_cast<int>(buffer.size() - 1)))),
              written >= static_cast<int>(buffer.size()), writeLegacy, writeDiagnostic);
}

void logf(LogLevel level, const char* tag, const char* fmt, ...) {
  std::va_list args;
  va_start(args, fmt);
  vlogf(level, tag, fmt, args);
  va_end(args);
}

}  // namespace dxmt9::util
