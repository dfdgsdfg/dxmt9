/* src/winemetal/wine_unixlib_loader.hpp — Cold Wine unixlib loader adapter.
 *
 * Encapsulates raw Wine NtQueryVirtualMemory information classes, DOS-to-NT
 * path normalization, and builtin/by-name capability probing so
 * winemetal_bridge.cpp stays free of raw Wine loader details (specs/deploy/spec.md §6).
 */
#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>

#include "dxmt9/wineunixlib.h"
#include "log/log.hpp"
#include "util_dynamic_symbol.hpp"

#include <cstdint>
#include <string>

namespace dxmt9::winemetal {

enum class UnixlibLoaderCapability : std::uint32_t {
  None = 0u,
  BuiltinPairV1 = 1u << 0,
  ByNameV1 = 1u << 1,
};

[[nodiscard]] inline constexpr bool hasLoaderCapability(std::uint32_t caps,
                                                        UnixlibLoaderCapability cap) noexcept {
  return (caps & static_cast<std::uint32_t>(cap)) != 0u;
}

class WineUnixlibLoader {
public:
  using NtQueryVirtualMemoryFn = NTSTATUS(WINAPI*)(HANDLE process, const void* base_address,
                                                   ULONG info_class, void* buffer, SIZE_T size,
                                                   SIZE_T* result_size);
  using RtlDosPathNameToNtPathNameWithStatusFn = NTSTATUS(WINAPI*)(PCWSTR dos_name,
                                                                   UNICODE_STRING* nt_name,
                                                                   PWSTR* file_part, void* curdir);
  using RtlFreeUnicodeStringFn = void(WINAPI*)(UNICODE_STRING* string);

  std::uint32_t capabilities = 0u;

  static WineUnixlibLoader probe(HMODULE ntdll) noexcept {
    WineUnixlibLoader loader{};
    if (!ntdll) return loader;
    loader.ntQueryVirtualMemory_ = dxmt9::util::resolveModuleSymbol<NtQueryVirtualMemoryFn>(
        reinterpret_cast<void*>(ntdll), "NtQueryVirtualMemory");
    loader.rtlDosToNtPath_ =
        dxmt9::util::resolveModuleSymbol<RtlDosPathNameToNtPathNameWithStatusFn>(
            reinterpret_cast<void*>(ntdll), "RtlDosPathNameToNtPathName_U_WithStatus");
    loader.rtlFreeUnicodeString_ = dxmt9::util::resolveModuleSymbol<RtlFreeUnicodeStringFn>(
        reinterpret_cast<void*>(ntdll), "RtlFreeUnicodeString");
    if (loader.ntQueryVirtualMemory_) {
      loader.capabilities = static_cast<std::uint32_t>(UnixlibLoaderCapability::BuiltinPairV1) |
                            static_cast<std::uint32_t>(UnixlibLoaderCapability::ByNameV1);
    }
    return loader;
  }

  [[nodiscard]] bool available() const noexcept { return ntQueryVirtualMemory_ != nullptr; }

  NTSTATUS loadBuiltin(HMODULE module, unixlib_handle_t* outHandle) const noexcept {
    if (!outHandle) return DXMT9_STATUS_INVALID_PARAMETER;
    *outHandle = 0;
    if (!hasLoaderCapability(capabilities, UnixlibLoaderCapability::BuiltinPairV1) ||
        !ntQueryVirtualMemory_) {
      return DXMT9_STATUS_NOT_SUPPORTED;
    }
    // PE callers use the base info class. Wine's 32-bit WoW64 ntdll translates
    // it to the host-side WoW64 query and selects __wine_unix_call_wow64_funcs.
    unixlib_handle_t handle = 0;
    const NTSTATUS status =
        ntQueryVirtualMemory_(GetCurrentProcess(), reinterpret_cast<void*>(module),
                              kMemoryWineLoadUnixLib, &handle, sizeof(handle), nullptr);
    dxmt9::util::logf(dxmt9::util::LogLevel::Debug, "winemetal-bridge",
                      "builtin unixlib lookup: info=%lu status=0x%08lx handle=0x%llx",
                      static_cast<unsigned long>(kMemoryWineLoadUnixLib),
                      static_cast<unsigned long>(status), static_cast<unsigned long long>(handle));
    if (status != DXMT9_STATUS_SUCCESS || !handle) {
      return status == DXMT9_STATUS_SUCCESS ? DXMT9_STATUS_DLL_NOT_FOUND : status;
    }
    *outHandle = handle;
    return DXMT9_STATUS_SUCCESS;
  }

  NTSTATUS loadByName(const UNICODE_STRING& name, const char* label, unixlib_module_t* outModule,
                      unixlib_handle_t* outHandle) const noexcept {
    if (!outModule || !outHandle) return DXMT9_STATUS_INVALID_PARAMETER;
    *outModule = 0;
    *outHandle = 0;
    if (!hasLoaderCapability(capabilities, UnixlibLoaderCapability::ByNameV1) ||
        !ntQueryVirtualMemory_) {
      return DXMT9_STATUS_NOT_SUPPORTED;
    }
    if (!name.Buffer) return DXMT9_STATUS_INVALID_PARAMETER;

    UINT64 result[2] = {};
    const NTSTATUS status = ntQueryVirtualMemory_(
        GetCurrentProcess(), &name, kMemoryWineLoadUnixLibByName, result, sizeof(result), nullptr);
    dxmt9::util::logf(
        dxmt9::util::LogLevel::Debug, "winemetal-bridge",
        "provider candidate[%s]: info=%lu name=%ls status=0x%08lx module=0x%llx handle=0x%llx",
        label ? label : "by-name", static_cast<unsigned long>(kMemoryWineLoadUnixLibByName),
        name.Buffer ? name.Buffer : L"(null)", static_cast<unsigned long>(status),
        static_cast<unsigned long long>(result[0]), static_cast<unsigned long long>(result[1]));
    if (status != DXMT9_STATUS_SUCCESS || !result[1]) {
      return status == DXMT9_STATUS_SUCCESS ? DXMT9_STATUS_DLL_NOT_FOUND : status;
    }
    *outModule = static_cast<unixlib_module_t>(result[0]);
    *outHandle = static_cast<unixlib_handle_t>(result[1]);
    return DXMT9_STATUS_SUCCESS;
  }

  NTSTATUS loadExplicitPath(const std::wstring& path, const char* label,
                            unixlib_module_t* outModule,
                            unixlib_handle_t* outHandle) const noexcept {
    if (path.empty()) return DXMT9_STATUS_DLL_NOT_FOUND;

    UNICODE_STRING ntName{};
    bool converted = false;
    if (rtlDosToNtPath_) {
      const NTSTATUS convertStatus = rtlDosToNtPath_(path.c_str(), &ntName, nullptr, nullptr);
      dxmt9::util::logf(dxmt9::util::LogLevel::Debug, "winemetal-bridge",
                        "provider candidate[%s]: path=%ls nt-convert-status=0x%08lx",
                        label ? label : "explicit", path.c_str(),
                        static_cast<unsigned long>(convertStatus));
      converted = (convertStatus == DXMT9_STATUS_SUCCESS);
    }
    if (!converted) {
      ntName = makeUnicodeString(path);
    }

    const NTSTATUS status = loadByName(ntName, label, outModule, outHandle);
    if (converted && rtlFreeUnicodeString_) {
      rtlFreeUnicodeString_(&ntName);
    }
    return status;
  }

  static UNICODE_STRING makeUnicodeString(const std::wstring& value) noexcept {
    UNICODE_STRING result{};
    const auto bytes = value.size() * sizeof(WCHAR);
    if (bytes > 0xfffc) return result;
    result.Length = static_cast<USHORT>(bytes);
    result.MaximumLength = static_cast<USHORT>(bytes + sizeof(WCHAR));
    result.Buffer = const_cast<WCHAR*>(value.c_str());
    return result;
  }

private:
  static constexpr ULONG kMemoryWineLoadUnixLib = 1000;
  static constexpr ULONG kMemoryWineLoadUnixLibByName = 1002;

  NtQueryVirtualMemoryFn ntQueryVirtualMemory_ = nullptr;
  RtlDosPathNameToNtPathNameWithStatusFn rtlDosToNtPath_ = nullptr;
  RtlFreeUnicodeStringFn rtlFreeUnicodeString_ = nullptr;
};

}  // namespace dxmt9::winemetal
