#pragma once

// Pure C++23 D3DKMT shared-texture interoperability helpers matching DXMT's
// D3D11 SharedResourceData contract (112 bytes, Mach bootstrap port name +
// D3D11_TEXTURE2D_DESC1 + optional keyed mutex handle).
//
// Zero Metal / Objective-C / Mach headers: safe to include from PE DLL builds
// (32-bit x86 WoW64 and 64-bit x64) and native macOS unit tests alike.

#include <cstddef>
#include <cstdint>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#endif

namespace dxmt9::d3d9::pe {

inline constexpr std::uint32_t kDxmtResourceDimensionTexture2D = 3u;
inline constexpr std::size_t kDxmtMachPortNameCapacity = 54u;

struct DxmtD3d11SampleDesc {
  std::uint32_t count = 1u;
  std::uint32_t quality = 0u;
};

struct DxmtD3d11Texture2dDesc1 {
  std::uint32_t width = 0u;
  std::uint32_t height = 0u;
  std::uint32_t mipLevels = 1u;
  std::uint32_t arraySize = 1u;
  std::uint32_t format = 0u;  // DXGI_FORMAT
  DxmtD3d11SampleDesc sampleDesc{};
  std::uint32_t usage = 0u;
  std::uint32_t bindFlags = 0u;
  std::uint32_t cpuAccessFlags = 0u;
  std::uint32_t miscFlags = 0u;
  std::uint32_t textureLayout = 0u;
};

// Byte-exact layout matching DXMT's SharedResourceData in d3d11_texture_device.cpp.
struct DxmtSharedResourceData {
  char machPortName[kDxmtMachPortNameCapacity]{};
  std::uint8_t pad[2]{};
  std::uint32_t dimension = kDxmtResourceDimensionTexture2D;
  DxmtD3d11Texture2dDesc1 desc2d{};
  std::uint32_t mutexHandle = 0u;
};

static_assert(sizeof(DxmtD3d11Texture2dDesc1) == 48u,
              "DxmtD3d11Texture2dDesc1 must be 48 bytes (12 x uint32_t)");
static_assert(sizeof(DxmtSharedResourceData) == 112u,
              "DxmtSharedResourceData must be exactly 112 bytes for DXMT interop");
static_assert(alignof(DxmtSharedResourceData) == 4u,
              "DxmtSharedResourceData must have 4-byte alignment across x86/x64");
static_assert(offsetof(DxmtSharedResourceData, dimension) == 56u);
static_assert(offsetof(DxmtSharedResourceData, desc2d) == 60u);
static_assert(offsetof(DxmtSharedResourceData, mutexHandle) == 108u);

struct AdapterLuidPair {
  std::uint32_t lowPart = 0u;
  std::int32_t highPart = 0;
};

// Byte-swapped registry ID matching DXMT's DXGIAdapter::GetDesc LUID encoding.
constexpr AdapterLuidPair computeAdapterLuidFromRegistryId(std::uint64_t registryId) noexcept {
  const std::uint64_t raw = registryId != 0u ? registryId : 1u;
  const std::uint64_t swapped = __builtin_bswap64(raw);
  return AdapterLuidPair{
      .lowPart = static_cast<std::uint32_t>(swapped & 0xffffffffu),
      .highPart = static_cast<std::int32_t>(swapped >> 32),
  };
}

constexpr std::uint32_t d3d9FormatToDxgiFormat(std::uint32_t d3d9Fmt) noexcept {
  switch (d3d9Fmt) {
    case 21u:      // D3DFMT_A8R8G8B8
      return 87u;  // DXGI_FORMAT_B8G8R8A8_UNORM
    case 22u:      // D3DFMT_X8R8G8B8
      return 88u;  // DXGI_FORMAT_B8G8R8X8_UNORM
    case 28u:      // D3DFMT_A8
      return 65u;  // DXGI_FORMAT_A8_UNORM
    case 32u:      // D3DFMT_A8B8G8R8
    case 33u:      // D3DFMT_X8B8G8R8
      return 28u;  // DXGI_FORMAT_R8G8B8A8_UNORM
    case 35u:      // D3DFMT_A2R10G10B10
      return 24u;  // DXGI_FORMAT_R10G10B10A2_UNORM
    case 50u:      // D3DFMT_L8
      return 61u;  // DXGI_FORMAT_R8_UNORM
    case 75u:      // D3DFMT_D24S8
      return 45u;  // DXGI_FORMAT_D24_UNORM_S8_UINT
    case 80u:      // D3DFMT_D16
      return 55u;  // DXGI_FORMAT_D16_UNORM
    case 82u:      // D3DFMT_D32F_LOCKABLE
      return 40u;  // DXGI_FORMAT_D32_FLOAT
    case 111u:     // D3DFMT_R16F
      return 54u;  // DXGI_FORMAT_R16_FLOAT
    case 112u:     // D3DFMT_G16R16F
      return 34u;  // DXGI_FORMAT_R16G16_FLOAT
    case 113u:     // D3DFMT_A16B16G16R16F
      return 10u;  // DXGI_FORMAT_R16G16B16A16_FLOAT
    case 114u:     // D3DFMT_R32F
      return 41u;  // DXGI_FORMAT_R32_FLOAT
    case 115u:     // D3DFMT_G32R32F
      return 16u;  // DXGI_FORMAT_R32G32_FLOAT
    case 116u:     // D3DFMT_A32B32G32A32F
      return 2u;   // DXGI_FORMAT_R32G32B32A32_FLOAT
    default:
      return 0u;
  }
}

constexpr std::uint32_t dxgiFormatToD3d9Format(std::uint32_t dxgiFmt) noexcept {
  switch (dxgiFmt) {
    case 2u:        // DXGI_FORMAT_R32G32B32A32_FLOAT
      return 116u;  // D3DFMT_A32B32G32A32F
    case 10u:       // DXGI_FORMAT_R16G16B16A16_FLOAT
      return 113u;  // D3DFMT_A16B16G16R16F
    case 16u:       // DXGI_FORMAT_R32G32_FLOAT
      return 115u;  // D3DFMT_G32R32F
    case 24u:       // DXGI_FORMAT_R10G10B10A2_UNORM
      return 35u;   // D3DFMT_A2R10G10B10
    case 28u:       // DXGI_FORMAT_R8G8B8A8_UNORM
      return 32u;   // D3DFMT_A8B8G8R8
    case 34u:       // DXGI_FORMAT_R16G16_FLOAT
      return 112u;  // D3DFMT_G16R16F
    case 40u:       // DXGI_FORMAT_D32_FLOAT
      return 82u;   // D3DFMT_D32F_LOCKABLE
    case 41u:       // DXGI_FORMAT_R32_FLOAT
      return 114u;  // D3DFMT_R32F
    case 45u:       // DXGI_FORMAT_D24_UNORM_S8_UINT
      return 75u;   // D3DFMT_D24S8
    case 54u:       // DXGI_FORMAT_R16_FLOAT
      return 111u;  // D3DFMT_R16F
    case 55u:       // DXGI_FORMAT_D16_UNORM
      return 80u;   // D3DFMT_D16
    case 61u:       // DXGI_FORMAT_R8_UNORM
      return 50u;   // D3DFMT_L8
    case 65u:       // DXGI_FORMAT_A8_UNORM
      return 28u;   // D3DFMT_A8
    case 87u:       // DXGI_FORMAT_B8G8R8A8_UNORM
      return 21u;   // D3DFMT_A8R8G8B8
    case 88u:       // DXGI_FORMAT_B8G8R8X8_UNORM
      return 22u;   // D3DFMT_X8R8G8B8
    default:
      return 0u;
  }
}

#ifdef _WIN32

namespace d3dkmt_abi {

using D3DKMT_HANDLE = std::uint32_t;
using D3DGPU_VIRTUAL_ADDRESS = std::uint64_t;
using D3DDDI_VIDEO_PRESENT_SOURCE_ID = std::uint32_t;

struct D3DKMT_OPENADAPTERFROMLUID {
  LUID AdapterLuid;
  D3DKMT_HANDLE hAdapter;
};

struct D3DKMT_CLOSEADAPTER {
  D3DKMT_HANDLE hAdapter;
};

struct D3DKMT_CREATEDEVICEFLAGS {
  UINT LegacyMode : 1;
  UINT RequestVSync : 1;
  UINT DisableGpuTimeout : 1;
  UINT Reserved : 29;
};

struct D3DKMT_CREATEDEVICE {
  union {
    D3DKMT_HANDLE hAdapter;
    void* pAdapter;
  };
  D3DKMT_CREATEDEVICEFLAGS Flags;
  D3DKMT_HANDLE hDevice;
  void* pCommandBuffer;
  UINT CommandBufferSize;
  void* pAllocationList;
  UINT AllocationListSize;
  void* pPatchLocationList;
  UINT PatchLocationListSize;
};

struct D3DKMT_DESTROYDEVICE {
  D3DKMT_HANDLE hDevice;
};

struct D3DKMT_CREATESTANDARDALLOCATION {
  UINT Type;  // D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP = 1
  SIZE_T Size;
  UINT Flags;
};

struct D3DDDI_ALLOCATIONINFO2 {
  D3DKMT_HANDLE hAllocation;
  union {
    HANDLE hSection;
    const void* pSystemMem;
  };
  void* pPrivateDriverData;
  UINT PrivateDriverDataSize;
  D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
  UINT Flags;
  D3DGPU_VIRTUAL_ADDRESS GpuVirtualAddress;
  union {
    UINT Priority;
    ULONG_PTR Unused;
  };
  ULONG_PTR Reserved[5];
};

struct D3DKMT_CREATEALLOCATIONFLAGS {
  UINT CreateResource : 1;
  UINT CreateShared : 1;
  UINT NonSecure : 1;
  UINT CreateProtected : 1;
  UINT RestrictSharedAccess : 1;
  UINT ExistingSysMem : 1;
  UINT NtSecuritySharing : 1;
  UINT ReadOnly : 1;
  UINT CreateWriteCombined : 1;
  UINT CreateCached : 1;
  UINT SwapChainBackBuffer : 1;
  UINT CrossAdapter : 1;
  UINT OpenCrossAdapter : 1;
  UINT PartialSharedCreation : 1;
  UINT Zeroed : 1;
  UINT WriteWatch : 1;
  UINT StandardAllocation : 1;
  UINT ExistingSection : 1;
  UINT AllowNotZeroed : 1;
  UINT PhysicallyContiguous : 1;
  UINT Reserved : 12;
};

struct D3DKMT_CREATEALLOCATION {
  D3DKMT_HANDLE hDevice;
  D3DKMT_HANDLE hResource;
  D3DKMT_HANDLE hGlobalShare;
  const void* pPrivateRuntimeData;
  UINT PrivateRuntimeDataSize;
  union {
    D3DKMT_CREATESTANDARDALLOCATION* pStandardAllocation;
    const void* pPrivateDriverData;
  };
  UINT PrivateDriverDataSize;
  UINT NumAllocations;
  union {
    void* pAllocationInfo;
    D3DDDI_ALLOCATIONINFO2* pAllocationInfo2;
  };
  D3DKMT_CREATEALLOCATIONFLAGS Flags;
  HANDLE hPrivateRuntimeResourceHandle;
};

struct D3DKMT_QUERYRESOURCEINFO {
  D3DKMT_HANDLE hDevice;
  D3DKMT_HANDLE hGlobalShare;
  void* pPrivateRuntimeData;
  UINT PrivateRuntimeDataSize;
  UINT TotalPrivateDriverDataSize;
  UINT ResourcePrivateDriverDataSize;
  UINT NumAllocations;
};

struct D3DDDI_OPENALLOCATIONINFO2 {
  D3DKMT_HANDLE hAllocation;
  const void* pPrivateDriverData;
  UINT PrivateDriverDataSize;
  D3DGPU_VIRTUAL_ADDRESS GpuVirtualAddress;
  ULONG_PTR Reserved[6];
};

struct D3DKMT_OPENRESOURCE {
  D3DKMT_HANDLE hDevice;
  D3DKMT_HANDLE hGlobalShare;
  UINT NumAllocations;
  union {
    void* pOpenAllocationInfo;
    D3DDDI_OPENALLOCATIONINFO2* pOpenAllocationInfo2;
  };
  void* pPrivateRuntimeData;
  UINT PrivateRuntimeDataSize;
  void* pResourcePrivateDriverData;
  UINT ResourcePrivateDriverDataSize;
  void* pTotalPrivateDriverDataBuffer;
  UINT TotalPrivateDriverDataBufferSize;
  D3DKMT_HANDLE hResource;
};

struct D3DKMT_DESTROYALLOCATION {
  D3DKMT_HANDLE hDevice;
  D3DKMT_HANDLE hResource;
  const D3DKMT_HANDLE* phAllocationList;
  UINT AllocationCount;
};

using PFN_OpenAdapterFromLuid = LONG(WINAPI*)(D3DKMT_OPENADAPTERFROMLUID*);
using PFN_CloseAdapter = LONG(WINAPI*)(const D3DKMT_CLOSEADAPTER*);
using PFN_CreateDevice = LONG(WINAPI*)(D3DKMT_CREATEDEVICE*);
using PFN_DestroyDevice = LONG(WINAPI*)(const D3DKMT_DESTROYDEVICE*);
using PFN_CreateAllocation2 = LONG(WINAPI*)(D3DKMT_CREATEALLOCATION*);
using PFN_QueryResourceInfo = LONG(WINAPI*)(D3DKMT_QUERYRESOURCEINFO*);
using PFN_OpenResource2 = LONG(WINAPI*)(D3DKMT_OPENRESOURCE*);
using PFN_DestroyAllocation = LONG(WINAPI*)(const D3DKMT_DESTROYALLOCATION*);

struct D3dkmtFns {
  PFN_OpenAdapterFromLuid openAdapterFromLuid = nullptr;
  PFN_CloseAdapter closeAdapter = nullptr;
  PFN_CreateDevice createDevice = nullptr;
  PFN_DestroyDevice destroyDevice = nullptr;
  PFN_CreateAllocation2 createAllocation2 = nullptr;
  PFN_QueryResourceInfo queryResourceInfo = nullptr;
  PFN_OpenResource2 openResource2 = nullptr;
  PFN_DestroyAllocation destroyAllocation = nullptr;

  bool complete() const noexcept {
    return openAdapterFromLuid && closeAdapter && createDevice && destroyDevice &&
           createAllocation2 && queryResourceInfo && openResource2 && destroyAllocation;
  }

  static const D3dkmtFns& get() noexcept {
    static const D3dkmtFns fns = []() noexcept {
      D3dkmtFns r{};
      HMODULE gdi = GetModuleHandleA("gdi32.dll");
      if (!gdi) gdi = LoadLibraryA("gdi32.dll");
      if (!gdi) return r;
      r.openAdapterFromLuid = reinterpret_cast<PFN_OpenAdapterFromLuid>(
          reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid")));
      r.closeAdapter = reinterpret_cast<PFN_CloseAdapter>(
          reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTCloseAdapter")));
      r.createDevice = reinterpret_cast<PFN_CreateDevice>(
          reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTCreateDevice")));
      r.destroyDevice = reinterpret_cast<PFN_DestroyDevice>(
          reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTDestroyDevice")));
      r.createAllocation2 = reinterpret_cast<PFN_CreateAllocation2>(
          reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTCreateAllocation2")));
      r.queryResourceInfo = reinterpret_cast<PFN_QueryResourceInfo>(
          reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTQueryResourceInfo")));
      r.openResource2 = reinterpret_cast<PFN_OpenResource2>(
          reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTOpenResource2")));
      r.destroyAllocation = reinterpret_cast<PFN_DestroyAllocation>(
          reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTDestroyAllocation")));
      return r;
    }();
    return fns;
  }
};

}  // namespace d3dkmt_abi

#endif  // _WIN32

class PeD3dkmtContext {
public:
  PeD3dkmtContext() noexcept = default;
  ~PeD3dkmtContext() noexcept { shutdown(); }

  PeD3dkmtContext(const PeD3dkmtContext&) = delete;
  PeD3dkmtContext& operator=(const PeD3dkmtContext&) = delete;

  bool ensureInitialized(std::uint32_t luidLow, std::int32_t luidHigh) noexcept {
#ifdef _WIN32
    if (device_ != 0u) return true;
    const auto& fns = d3dkmt_abi::D3dkmtFns::get();
    if (!fns.complete()) return false;
    d3dkmt_abi::D3DKMT_OPENADAPTERFROMLUID openAdapter{};
    openAdapter.AdapterLuid.LowPart = luidLow;
    openAdapter.AdapterLuid.HighPart = luidHigh;
    if (fns.openAdapterFromLuid(&openAdapter) != 0 || openAdapter.hAdapter == 0u) {
      return false;
    }
    d3dkmt_abi::D3DKMT_CREATEDEVICE createDev{};
    createDev.hAdapter = openAdapter.hAdapter;
    if (fns.createDevice(&createDev) != 0 || createDev.hDevice == 0u) {
      d3dkmt_abi::D3DKMT_CLOSEADAPTER closeAd{openAdapter.hAdapter};
      fns.closeAdapter(&closeAd);
      return false;
    }
    adapter_ = openAdapter.hAdapter;
    device_ = createDev.hDevice;
    return true;
#else
    (void)luidLow;
    (void)luidHigh;
    return false;
#endif
  }

  void shutdown() noexcept {
#ifdef _WIN32
    const auto& fns = d3dkmt_abi::D3dkmtFns::get();
    if (device_ != 0u && fns.destroyDevice) {
      d3dkmt_abi::D3DKMT_DESTROYDEVICE d{device_};
      fns.destroyDevice(&d);
      device_ = 0u;
    }
    if (adapter_ != 0u && fns.closeAdapter) {
      d3dkmt_abi::D3DKMT_CLOSEADAPTER c{adapter_};
      fns.closeAdapter(&c);
      adapter_ = 0u;
    }
#endif
  }

  bool exportSharedTexture2D(std::uint32_t width, std::uint32_t height, std::uint32_t levels,
                             std::uint32_t d3d9Usage, std::uint32_t d3d9Fmt,
                             const char machPortName[56], std::uint32_t& outGlobalShare,
                             std::uint32_t& outLocalResource) const noexcept {
    outGlobalShare = 0u;
    outLocalResource = 0u;
#ifdef _WIN32
    if (device_ == 0u || !machPortName || machPortName[0] == '\0') return false;
    const std::uint32_t dxgiFmt = d3d9FormatToDxgiFormat(d3d9Fmt);
    if (dxgiFmt == 0u) return false;
    const auto& fns = d3dkmt_abi::D3dkmtFns::get();
    if (!fns.complete()) return false;

    DxmtSharedResourceData runtimeData{};
    std::strncpy(runtimeData.machPortName, machPortName, kDxmtMachPortNameCapacity - 1u);
    runtimeData.machPortName[kDxmtMachPortNameCapacity - 1u] = '\0';
    runtimeData.dimension = kDxmtResourceDimensionTexture2D;
    runtimeData.desc2d.width = width;
    runtimeData.desc2d.height = height;
    runtimeData.desc2d.mipLevels = levels == 0u ? 1u : levels;
    runtimeData.desc2d.arraySize = 1u;
    runtimeData.desc2d.format = dxgiFmt;
    runtimeData.desc2d.sampleDesc = {1u, 0u};
    runtimeData.desc2d.usage = 0u;  // D3D11_USAGE_DEFAULT
    // D3D11_BIND_SHADER_RESOURCE (0x8) | optional RENDER_TARGET (0x20) / DEPTH_STENCIL (0x40)
    std::uint32_t bindFlags = 0x8u;
    if ((d3d9Usage & 0x1u) != 0u) bindFlags |= 0x20u;  // D3DUSAGE_RENDERTARGET
    if ((d3d9Usage & 0x2u) != 0u) bindFlags |= 0x40u;  // D3DUSAGE_DEPTHSTENCIL
    runtimeData.desc2d.bindFlags = bindFlags;
    runtimeData.desc2d.cpuAccessFlags = 0u;
    runtimeData.desc2d.miscFlags = 0x2u;  // D3D11_RESOURCE_MISC_SHARED
    runtimeData.desc2d.textureLayout = 0u;
    runtimeData.mutexHandle = 0u;

    d3dkmt_abi::D3DKMT_CREATESTANDARDALLOCATION stdAlloc{};
    stdAlloc.Type = 1u;  // D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP
    std::uint32_t dummySysMem = 0u;
    d3dkmt_abi::D3DDDI_ALLOCATIONINFO2 allocInfo{};
    allocInfo.pSystemMem = &dummySysMem;

    d3dkmt_abi::D3DKMT_CREATEALLOCATION create{};
    create.hDevice = device_;
    create.pPrivateRuntimeData = &runtimeData;
    create.PrivateRuntimeDataSize = sizeof(runtimeData);
    create.pStandardAllocation = &stdAlloc;
    create.NumAllocations = 1u;
    create.pAllocationInfo2 = &allocInfo;
    create.Flags.CreateResource = 1u;
    create.Flags.CreateShared = 1u;
    create.Flags.ExistingSysMem = 1u;
    create.Flags.StandardAllocation = 1u;
    if (fns.createAllocation2(&create) != 0 || create.hGlobalShare == 0u) {
      return false;
    }
    outGlobalShare = create.hGlobalShare;
    outLocalResource = create.hResource;
    return true;
#else
    (void)width;
    (void)height;
    (void)levels;
    (void)d3d9Usage;
    (void)d3d9Fmt;
    (void)machPortName;
    return false;
#endif
  }

  bool importSharedTexture2D(std::uint32_t globalShare, char outMachPortName[56],
                             DxmtD3d11Texture2dDesc1& outDesc) const noexcept {
    if (outMachPortName) outMachPortName[0] = '\0';
    outDesc = {};
#ifdef _WIN32
    if (device_ == 0u || globalShare == 0u || !outMachPortName) return false;
    const auto& fns = d3dkmt_abi::D3dkmtFns::get();
    if (!fns.complete()) return false;

    DxmtSharedResourceData runtimeData{};
    d3dkmt_abi::D3DKMT_QUERYRESOURCEINFO query{};
    query.hDevice = device_;
    query.hGlobalShare = globalShare;
    query.pPrivateRuntimeData = &runtimeData;
    query.PrivateRuntimeDataSize = sizeof(runtimeData);
    if (fns.queryResourceInfo(&query) != 0 ||
        query.PrivateRuntimeDataSize != sizeof(DxmtSharedResourceData)) {
      return false;
    }

    d3dkmt_abi::D3DDDI_OPENALLOCATIONINFO2 openAlloc{};
    d3dkmt_abi::D3DKMT_OPENRESOURCE open{};
    open.hDevice = device_;
    open.hGlobalShare = globalShare;
    open.NumAllocations = 1u;
    open.pOpenAllocationInfo2 = &openAlloc;
    open.pPrivateRuntimeData = &runtimeData;
    open.PrivateRuntimeDataSize = query.PrivateRuntimeDataSize;
    if (fns.openResource2(&open) != 0) {
      return false;
    }
    d3dkmt_abi::D3DKMT_DESTROYALLOCATION destroy{};
    destroy.hDevice = device_;
    destroy.hResource = open.hResource;
    fns.destroyAllocation(&destroy);

    if (runtimeData.dimension != kDxmtResourceDimensionTexture2D ||
        runtimeData.machPortName[0] == '\0') {
      return false;
    }
    std::memcpy(outMachPortName, runtimeData.machPortName, kDxmtMachPortNameCapacity);
    outMachPortName[kDxmtMachPortNameCapacity] = '\0';
    outDesc = runtimeData.desc2d;
    return true;
#else
    (void)globalShare;
    return false;
#endif
  }

  void destroyLocalResource(std::uint32_t localResource) const noexcept {
#ifdef _WIN32
    if (device_ == 0u || localResource == 0u) return;
    const auto& fns = d3dkmt_abi::D3dkmtFns::get();
    if (!fns.destroyAllocation) return;
    d3dkmt_abi::D3DKMT_DESTROYALLOCATION destroy{};
    destroy.hDevice = device_;
    destroy.hResource = localResource;
    fns.destroyAllocation(&destroy);
#else
    (void)localResource;
#endif
  }

private:
#ifdef _WIN32
  d3dkmt_abi::D3DKMT_HANDLE adapter_ = 0u;
  d3dkmt_abi::D3DKMT_HANDLE device_ = 0u;
#endif
};

}  // namespace dxmt9::d3d9::pe
