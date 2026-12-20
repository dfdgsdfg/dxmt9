#pragma once

// Zero-regex, PE-safe data-driven D3D9 application compatibility catalog
// combining dxmt9's core profiles with DXVK's D3D9 compatibility database.
// All matching uses lowercase ASCII equality / substring checks and optional
// Steam AppIDs — Steam is never required.

#include "runtime_config.hpp"

#include <cstdint>
#include <string_view>

namespace dxmt9::util {

struct AppProfileEntry {
  const char* id = nullptr;
  const char* const* exeNames = nullptr;
  std::uint8_t exeCount = 0;
  const char* parentDirContains = nullptr;
  std::uint32_t steamAppId = 0;
  std::uint32_t steamAppIdAlt = 0;
  void (*apply)(RuntimeConfig&) noexcept = nullptr;
};

// Looks up a profile by canonical slug or alias (case-insensitive).
const AppProfileEntry* findAppProfileById(std::string_view name) noexcept;

// Looks up a profile by optional Steam AppID (returns nullptr if appId == 0).
const AppProfileEntry* findAppProfileBySteamAppId(std::uint32_t appId) noexcept;

// Looks up a profile by lowercase executable basename and lowercase parent
// directory name (parentDirLower disambiguates generic exes like launcher.exe).
const AppProfileEntry* findAppProfileByExe(std::string_view exeLower,
                                           std::string_view parentDirLower) noexcept;

// Returns total number of catalog entries (used by diagnostics/tests).
std::size_t appProfileCatalogCount() noexcept;

}  // namespace dxmt9::util
