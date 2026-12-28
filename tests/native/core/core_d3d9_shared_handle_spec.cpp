// Pure value-level spec for the PE-side shared-handle / user-memory
// argument-validation helpers in src/d3d9/pe/d3d9_pe_device.cpp:
//   * validateSharedHandleForTexture       — CreateTexture / CreateCubeTexture
//                                             / CreateVolumeTexture
//   * validateSharedHandleForBuffer         — CreateVertexBuffer / CreateIndexBuffer
//   * validateSharedHandleForSurface        — CreateOffscreenPlainSurface(Ex)
//   * validateSharedHandleForDefaultSurface — CreateRenderTarget(Ex) /
//                                             CreateDepthStencilSurface(Ex)
//
// Why a value-level spec?  d3d9_pe_device.cpp is built only on the PE
// (Windows) side (it includes <windows.h> / <d3d9.h>) so native dxmt9-core-*
// tests cannot instantiate D3D9DeviceImpl directly.  The established pattern
// (core_d3d9_device_validation_spec.cpp, core_d3d9_gamma_ramp_spec.cpp) is to
// mirror the small, self-contained PE-side pure logic here and pin its
// observable contract.  The implementation file is the source of truth; any
// drift here or there is a regression.
//
// Behavioral oracle — Wine d3d9 (commit
// 6e073d28dee3af7f4c965daec94644e0f9f92727):
//   * dlls/d3d9/device.c d3d9_device_CreateTexture / CreateCubeTexture /
//     CreateVolumeTexture / CreateRenderTarget / CreateDepthStencilSurface /
//     CreateOffscreenPlainSurface / CreateVertexBuffer / CreateIndexBuffer.
//
// Wine contract, per resource class, for a non-NULL pSharedHandle:
//   non-extended device              -> E_NOTIMPL  (every class)
//   extended device:
//     Texture/Cube/Volume:
//       SYSTEMMEM + 1 mip (2D only)  -> S_OK   (caller memory aliased)
//       SYSTEMMEM + != 1 mip         -> D3DERR_INVALIDCALL
//       SYSTEMMEM (cube/volume)      -> D3DERR_INVALIDCALL (no alias scope)
//       SCRATCH / other non-DEFAULT  -> D3DERR_INVALIDCALL
//       DEFAULT                      -> S_OK   (provider create/open path)
//     Vertex/Index buffer:
//       non-DEFAULT pool             -> D3DERR_NOTAVAILABLE
//       DEFAULT                      -> S_OK   (provider create/open path)
//     Offscreen plain surface:
//       SYSTEMMEM                    -> S_OK   (caller memory aliased)
//       SCRATCH / other non-DEFAULT  -> D3DERR_INVALIDCALL
//       DEFAULT                      -> S_OK   (provider create/open path)
//     Render target / depth stencil (DEFAULT-pool only):
//       extended                     -> S_OK   (provider create/open path)
//
// PE conformance oracle functions (read, not modified) that encode these
// expectations:
//   * tests/conformance/d3d9/d3d9_conformance_resource.c:
//       test_shared_handle_policy     (non-Ex: 5 classes -> E_NOTIMPL, null out)
//       test_ex_shared_handle_policy  (Ex: SYSTEMMEM/SCRATCH cases)
//
// The crucial regression this spec guards: the extended + D3DPOOL_DEFAULT
// path must return S_OK, NOT the former placeholder E_NOTIMPL. The provider
// create/open behavior is exercised separately by core_device_com_spec;
// this value-level test only asserts PE validator HRESULT parity.

#include "core_spec_fixtures.hpp"
#include "pe/device/d3d9_pe_d3dkmt_shared.hpp"
#include "dxmt9/device_c.h"

#include <cstdint>

using namespace dxmt9::core::spec;

namespace {

// ---------------------------------------------------------------------------
// HRESULT / D3DPOOL mirrors.  We do not pull in <d3d9.h> (Win32-only header);
// the validators take primitive scalars precisely so they can be mirrored
// portably and pinned at value level.
// ---------------------------------------------------------------------------

constexpr int32_t kD3D_OK = 0;
constexpr int32_t kE_NOTIMPL = static_cast<int32_t>(0x80004001u);
constexpr int32_t kD3DERR_INVALIDCALL = static_cast<int32_t>(0x8876086cu);
constexpr int32_t kD3DERR_NOTAVAILABLE = static_cast<int32_t>(0x8876086au);

// D3DPOOL (<d3d9types.h>): DEFAULT=0, MANAGED=1, SYSTEMMEM=2, SCRATCH=3.
constexpr uint32_t kPoolDefault = 0u;
constexpr uint32_t kPoolManaged = 1u;
constexpr uint32_t kPoolSystemMem = 2u;
constexpr uint32_t kPoolScratch = 3u;

constexpr bool kHandle = true;     // pSharedHandle != NULL
constexpr bool kNoHandle = false;  // pSharedHandle == NULL

// ---------------------------------------------------------------------------
// Mirrors of the PE-side pure validators (src/d3d9/pe/d3d9_pe_device.cpp).
// Kept byte-for-byte equivalent in logic.
// ---------------------------------------------------------------------------

// Mirrors validateSharedHandleForTexture().  allowSystemMemUserMemory is true
// only for 2D textures (cube/volume pass false).
int32_t mirrorTexture(bool extended, bool hasHandle, uint32_t pool, uint32_t levels,
                      bool allowSystemMemUserMemory) {
  if (!hasHandle) return kD3D_OK;
  if (!extended) return kE_NOTIMPL;
  if (pool == kPoolSystemMem) {
    if (!allowSystemMemUserMemory) return kD3DERR_INVALIDCALL;
    if (levels != 1u) return kD3DERR_INVALIDCALL;
    return kD3D_OK;
  }
  if (pool != kPoolDefault) return kD3DERR_INVALIDCALL;
  return kD3D_OK;  // extended + DEFAULT: provider shared path is allowed.
}

// Mirrors validateSharedHandleForBuffer().
int32_t mirrorBuffer(bool extended, bool hasHandle, uint32_t pool) {
  if (!hasHandle) return kD3D_OK;
  if (!extended) return kE_NOTIMPL;
  if (pool != kPoolDefault) return kD3DERR_NOTAVAILABLE;
  return kD3D_OK;  // extended + DEFAULT: provider shared path is allowed.
}

// Mirrors validateSharedHandleForSurface().  allowSystemMemUserMemory is true
// for offscreen plain surfaces.
int32_t mirrorSurface(bool extended, bool hasHandle, uint32_t pool, bool allowSystemMemUserMemory) {
  if (!hasHandle) return kD3D_OK;
  if (!extended) return kE_NOTIMPL;
  if (pool == kPoolSystemMem) {
    if (!allowSystemMemUserMemory) return kD3DERR_INVALIDCALL;
    return kD3D_OK;
  }
  if (pool == kPoolScratch) return kD3DERR_INVALIDCALL;
  if (pool != kPoolDefault) return kD3DERR_INVALIDCALL;
  return kD3D_OK;  // extended + DEFAULT: provider shared path is allowed.
}

// Mirrors validateSharedHandleForDefaultSurface() (RT / DS are DEFAULT-only).
int32_t mirrorDefaultSurface(bool extended, bool hasHandle) {
  if (!hasHandle) return kD3D_OK;
  if (!extended) return kE_NOTIMPL;
  return kD3D_OK;  // extended: provider shared path is allowed.
}

// ---------------------------------------------------------------------------

void testNonExtendedAlwaysNotImpl() {
  // test_shared_handle_policy: every resource class with a non-NULL handle on
  // a NON-extended device returns E_NOTIMPL (out-pointer nulled at call site).
  // CreateTexture DEFAULT.
  checkEq(mirrorTexture(/*extended=*/false, kHandle, kPoolDefault, 1u, true), kE_NOTIMPL,
          "non-Ex CreateTexture DEFAULT + handle -> E_NOTIMPL");
  // CreateTexture SYSTEMMEM.
  checkEq(mirrorTexture(/*extended=*/false, kHandle, kPoolSystemMem, 1u, true), kE_NOTIMPL,
          "non-Ex CreateTexture SYSTEMMEM + handle -> E_NOTIMPL");
  // CreateOffscreenPlainSurface DEFAULT.
  checkEq(mirrorSurface(/*extended=*/false, kHandle, kPoolDefault, true), kE_NOTIMPL,
          "non-Ex CreateOffscreenPlainSurface + handle -> E_NOTIMPL");
  // CreateVertexBuffer DEFAULT.
  checkEq(mirrorBuffer(/*extended=*/false, kHandle, kPoolDefault), kE_NOTIMPL,
          "non-Ex CreateVertexBuffer DEFAULT + handle -> E_NOTIMPL");
  // CreateIndexBuffer DEFAULT.
  checkEq(mirrorBuffer(/*extended=*/false, kHandle, kPoolDefault), kE_NOTIMPL,
          "non-Ex CreateIndexBuffer DEFAULT + handle -> E_NOTIMPL");
  // RT / DS surfaces.
  checkEq(mirrorDefaultSurface(/*extended=*/false, kHandle), kE_NOTIMPL,
          "non-Ex CreateRenderTarget + handle -> E_NOTIMPL");
}

void testNullHandleAlwaysOk() {
  // A NULL pSharedHandle is always the normal create path -> S_OK, regardless
  // of extended/pool.  No class rejects the absence of a handle.
  checkEq(mirrorTexture(false, kNoHandle, kPoolManaged, 4u, true), kD3D_OK,
          "no handle -> texture create proceeds");
  checkEq(mirrorBuffer(false, kNoHandle, kPoolManaged), kD3D_OK,
          "no handle -> buffer create proceeds");
  checkEq(mirrorSurface(false, kNoHandle, kPoolScratch, true), kD3D_OK,
          "no handle -> surface create proceeds");
  checkEq(mirrorDefaultSurface(false, kNoHandle), kD3D_OK, "no handle -> RT/DS create proceeds");
}

void testExtendedTextureSystemMem() {
  // test_ex_shared_handle_policy: SYSTEMMEM 2D texture, exactly one mip ->
  // S_OK (caller memory aliased).
  checkEq(mirrorTexture(true, kHandle, kPoolSystemMem, 1u, /*alias=*/true), kD3D_OK,
          "Ex 2D texture SYSTEMMEM 1 mip + handle -> S_OK (aliased)");
  // 0 mips (auto) -> INVALIDCALL.
  checkEq(mirrorTexture(true, kHandle, kPoolSystemMem, 0u, true), kD3DERR_INVALIDCALL,
          "Ex 2D texture SYSTEMMEM auto-mip + handle -> INVALIDCALL");
  // > 1 mip -> INVALIDCALL.
  checkEq(mirrorTexture(true, kHandle, kPoolSystemMem, 4u, true), kD3DERR_INVALIDCALL,
          "Ex 2D texture SYSTEMMEM 4 mip + handle -> INVALIDCALL");
  // Cube/volume SYSTEMMEM (no alias scope) -> INVALIDCALL even at 1 mip.
  checkEq(mirrorTexture(true, kHandle, kPoolSystemMem, 1u, /*alias=*/false), kD3DERR_INVALIDCALL,
          "Ex cube/volume SYSTEMMEM + handle -> INVALIDCALL");
}

void testExtendedTextureScratchAndOther() {
  // SCRATCH -> INVALIDCALL.
  checkEq(mirrorTexture(true, kHandle, kPoolScratch, 1u, true), kD3DERR_INVALIDCALL,
          "Ex texture SCRATCH + handle -> INVALIDCALL");
  // MANAGED (non-DEFAULT, non-SYSTEMMEM) -> INVALIDCALL.
  checkEq(mirrorTexture(true, kHandle, kPoolManaged, 1u, true), kD3DERR_INVALIDCALL,
          "Ex texture MANAGED + handle -> INVALIDCALL");
}

void testExtendedDefaultPoolProceeds() {
  // THE regression guard: extended + DEFAULT + handle must be S_OK (Wine
  // proceeds to provider create/open handling, NOT the former placeholder
  // E_NOTIMPL.
  checkEq(mirrorTexture(true, kHandle, kPoolDefault, 1u, true), kD3D_OK,
          "Ex texture DEFAULT + handle -> S_OK (provider shared path)");
  checkEq(mirrorTexture(true, kHandle, kPoolDefault, 1u, false), kD3D_OK,
          "Ex cube/volume DEFAULT + handle -> S_OK (provider shared path)");
  checkEq(mirrorBuffer(true, kHandle, kPoolDefault), kD3D_OK,
          "Ex vertex/index buffer DEFAULT + handle -> S_OK (provider shared path)");
  checkEq(mirrorSurface(true, kHandle, kPoolDefault, true), kD3D_OK,
          "Ex offscreen surface DEFAULT + handle -> S_OK (provider shared path)");
  checkEq(mirrorDefaultSurface(true, kHandle), kD3D_OK,
          "Ex render target / depth stencil + handle -> S_OK (provider shared path)");
  // And confirm none of the DEFAULT cases is E_NOTIMPL anymore.
  check(mirrorTexture(true, kHandle, kPoolDefault, 1u, true) != kE_NOTIMPL,
        "Ex texture DEFAULT must not be E_NOTIMPL");
  check(mirrorBuffer(true, kHandle, kPoolDefault) != kE_NOTIMPL,
        "Ex buffer DEFAULT must not be E_NOTIMPL");
  check(mirrorSurface(true, kHandle, kPoolDefault, true) != kE_NOTIMPL,
        "Ex surface DEFAULT must not be E_NOTIMPL");
  check(mirrorDefaultSurface(true, kHandle) != kE_NOTIMPL,
        "Ex RT/DS DEFAULT must not be E_NOTIMPL");
}

void testExtendedBuffer() {
  // VB/IB non-DEFAULT pool -> NOTAVAILABLE (distinct from texture INVALIDCALL).
  checkEq(mirrorBuffer(true, kHandle, kPoolSystemMem), kD3DERR_NOTAVAILABLE,
          "Ex vertex/index buffer SYSTEMMEM + handle -> NOTAVAILABLE");
  checkEq(mirrorBuffer(true, kHandle, kPoolScratch), kD3DERR_NOTAVAILABLE,
          "Ex vertex/index buffer SCRATCH + handle -> NOTAVAILABLE");
  checkEq(mirrorBuffer(true, kHandle, kPoolManaged), kD3DERR_NOTAVAILABLE,
          "Ex vertex/index buffer MANAGED + handle -> NOTAVAILABLE");
}

void testExtendedOffscreenSurface() {
  // SYSTEMMEM -> S_OK (aliased).
  checkEq(mirrorSurface(true, kHandle, kPoolSystemMem, true), kD3D_OK,
          "Ex offscreen surface SYSTEMMEM + handle -> S_OK (aliased)");
  // SCRATCH -> INVALIDCALL.
  checkEq(mirrorSurface(true, kHandle, kPoolScratch, true), kD3DERR_INVALIDCALL,
          "Ex offscreen surface SCRATCH + handle -> INVALIDCALL");
  // MANAGED -> INVALIDCALL.
  checkEq(mirrorSurface(true, kHandle, kPoolManaged, true), kD3DERR_INVALIDCALL,
          "Ex offscreen surface MANAGED + handle -> INVALIDCALL");
}

void testDxmtSharedTextureInteropContract() {
  using namespace dxmt9::d3d9::pe;

  // Exact 112-byte SharedResourceData layout verified against DXMT.
  checkEq(sizeof(DxmtSharedResourceData), std::size_t{112u},
          "DxmtSharedResourceData must be 112 bytes");
  checkEq(sizeof(DxmtD3d11Texture2dDesc1), std::size_t{48u},
          "DxmtD3d11Texture2dDesc1 must be 48 bytes");
  checkEq(offsetof(DxmtSharedResourceData, dimension), std::size_t{56u},
          "dimension field offset must be 56");
  checkEq(offsetof(DxmtSharedResourceData, desc2d), std::size_t{60u},
          "desc2d field offset must be 60");
  checkEq(offsetof(DxmtSharedResourceData, mutexHandle), std::size_t{108u},
          "mutexHandle field offset must be 108");

  // D3D9 <-> DXGI format roundtrips for DXMT interop.
  checkEq(d3d9FormatToDxgiFormat(21u), 87u, "A8R8G8B8 -> B8G8R8A8_UNORM");
  checkEq(d3d9FormatToDxgiFormat(22u), 88u, "X8R8G8B8 -> B8G8R8X8_UNORM");
  checkEq(d3d9FormatToDxgiFormat(113u), 10u, "A16B16G16R16F -> R16G16B16A16_FLOAT");
  checkEq(dxgiFormatToD3d9Format(87u), 21u, "B8G8R8A8_UNORM -> A8R8G8B8");
  checkEq(dxgiFormatToD3d9Format(88u), 22u, "B8G8R8X8_UNORM -> X8R8G8B8");
  checkEq(dxgiFormatToD3d9Format(10u), 113u, "R16G16B16A16_FLOAT -> A16B16G16R16F");
  checkEq(d3d9FormatToDxgiFormat(0u), 0u, "UNKNOWN -> 0");

  // LUID encoding parity with DXMT: __builtin_bswap64(registryId).
  const uint64_t sampleRegistryId = 0x0123456789abcdefull;
  const auto luid = computeAdapterLuidFromRegistryId(sampleRegistryId);
  const uint64_t expectedSwapped = __builtin_bswap64(sampleRegistryId);
  checkEq(luid.lowPart, static_cast<uint32_t>(expectedSwapped & 0xffffffffu),
          "LUID LowPart must match __builtin_bswap64(registryId)");
  checkEq(luid.highPart, static_cast<int32_t>(expectedSwapped >> 32),
          "LUID HighPart must match __builtin_bswap64(registryId)");

  // Verify C ABI factory LUID matches the byte-swapped contract when Metal 4 is available.
  D9CFactory* factory = dxmt9c_factory_create();
  if (!factory) {
    std::cerr << "SKIP: dxmt9c_factory_create unavailable (no Metal 4 device); "
                 "skipped live LUID probe\n";
    return;
  }
  uint32_t lo = 0u;
  int32_t hi = 0;
  checkEq(dxmt9c_factory_get_adapter_luid(factory, 0u, &lo, &hi), kD3D_OK,
          "dxmt9c_factory_get_adapter_luid must succeed");
  const uint64_t reconstructedSwapped =
      static_cast<uint64_t>(lo) | (static_cast<uint64_t>(static_cast<uint32_t>(hi)) << 32);
  const uint64_t nativeRegistryId = __builtin_bswap64(reconstructedSwapped);
  check(nativeRegistryId != 0ull, "reconstructed registryId must be non-zero");
  dxmt9c_factory_release(factory);
}

}  // namespace

int main() {
  try {
    testNonExtendedAlwaysNotImpl();
    testNullHandleAlwaysOk();
    testExtendedTextureSystemMem();
    testExtendedTextureScratchAndOther();
    testExtendedDefaultPoolProceeds();
    testExtendedBuffer();
    testExtendedOffscreenSurface();
    testDxmtSharedTextureInteropContract();
  } catch (const TestFailure& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& error) {
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
