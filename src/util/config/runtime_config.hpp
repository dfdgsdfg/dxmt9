#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dxmt9::util {

enum class FrameLimiterMode : std::uint8_t {
  Auto = 0,
  Metal = 1,
  Cpu = 2,
  Clock = 3,
};

enum class HudDetailMode : std::uint8_t {
  Minimal = 0,
  Full = 1,
};

enum class LowLatencyPacerMode : std::uint8_t {
  Off = 0,
  VsyncJit = 1,
  Ema = 2,
};

struct RuntimeConfig {
  std::uint32_t structSize = 0;
  std::int32_t presentInterval = -1;
  std::uint32_t maxFrameRate = 0;
  std::uint8_t frameLimiterMode = static_cast<std::uint8_t>(FrameLimiterMode::Auto);
  std::uint32_t maxFrameLatency = 0;
  bool handleAltTab = false;
  bool hud = true;
  std::uint8_t hudDetail = static_cast<std::uint8_t>(HudDetailMode::Minimal);
  std::uint32_t customVendorId = 0;
  std::uint32_t customDeviceId = 0;
  bool hasCustomVendorId = false;
  bool hasCustomDeviceId = false;
  bool hideNvidiaGpu = false;
  bool hideAmdGpu = false;
  bool hideIntelGpu = false;
  std::uint32_t maxAvailableMemoryMiB = 2048;
  std::uint8_t shaderModel = 3;
  bool dpiAware = true;
  bool deferSurfaceCreation = false;
  bool supportDFFormats = true;
  bool clearShaderCache = false;
  bool borderless = true;
  bool retinaMode = false;
  std::int32_t samplerAnisotropy = -1;
  float samplerLodBias = 0.0f;
  bool clampNegativeLodBias = false;
  bool metalFxSpatial = false;
  float metalFxSpatialFactor = 2.0f;
  bool hdr = false;
  float hdrPaperWhiteNits = 200.0f;
  float hdrMaxNits = 1000.0f;
  float presentClockHz = 0.0f;
  bool asyncPresent = false;
  std::uint8_t lowLatencyPacer = static_cast<std::uint8_t>(LowLatencyPacerMode::Off);
  char customDeviceDesc[128]{};
  char customDriver[128]{};
  char forceAspectRatio[32]{};
  char exeBasename[128]{};
  std::uint64_t exeFileSize = 0;
};

using EnvLookupFn = std::function<std::optional<std::string>(std::string_view)>;

// Pure parser and 5-tier precedence resolver (R-CFG-1.1..1.6):
//   1. Individual DXMT9_* env vars
//   2. DXMT9_CONFIG inline overrides
//   3. dxmt9.conf ([exeBasename] section, then global entries)
//   4. Built-in per-application profile
//   5. Hardcoded defaults
RuntimeConfig parseRuntimeConfig(std::string_view iniText, std::string_view inlineConfig,
                                 std::string_view exeBasename, const EnvLookupFn& envLookup,
                                 std::vector<std::string>* warnings = nullptr);

// Process-wide immutable snapshot resolved once on cold init (R-CFG-1.3).
const RuntimeConfig& runtimeConfig() noexcept;

// Installs the PE-resolved snapshot on the unix provider during cold handshake.
void setProcessRuntimeConfig(const RuntimeConfig& cfg) noexcept;

// Computes GetAvailableTextureMem() ceiling in bytes, clamping MiB to [64, 4095]
// to prevent 32-bit UINT overflow while preserving monotonic decrease (R-CORE-2.9).
std::uint32_t computeAvailableTextureMem(std::uint32_t maxAvailableMemoryMiB,
                                         std::uint64_t usedBytes) noexcept;

// F-CORE-3.3 admission gate for non-Ex D3DPOOL_DEFAULT texture allocations:
// rejects with D3DERR_OUTOFVIDEOMEMORY once usedBytes + allocBytes exceeds the
// clamped VRAM ceiling, while keeping D3D9Ex and non-DEFAULT pools unbounded.
bool allowsDefaultPoolVidmemAlloc(bool extended, bool isDefaultPool,
                                  std::uint32_t maxAvailableMemoryMiB, std::uint64_t usedBytes,
                                  std::uint64_t allocBytes) noexcept;

struct AspectRatio {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  constexpr bool valid() const noexcept { return width > 0 && height > 0; }
};

std::optional<AspectRatio> parseAspectRatio(std::string_view spec) noexcept;

}  // namespace dxmt9::util
