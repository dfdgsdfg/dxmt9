// Pins Buffer::unlock exact-range upload route selection for Default-pool +
// Dynamic + DISCARD writable unlocks and verifies NOOVERWRITE / Managed /
// plain / readonly routing is unaffected.

#include "core_spec_fixtures.hpp"
#include "provider/device_c_common.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::core::spec;

namespace {

// D3DUSAGE_DYNAMIC / D3DLOCK_DISCARD / D3DLOCK_NOOVERWRITE / D3DLOCK_READONLY
// raw bit values, matching lockFlagsToCore()'s constants in
// src/d3d9/provider/device_c_resources.cpp.
constexpr std::uint32_t kUsageDynamic = 0x00000200u;
constexpr std::uint32_t kLockDiscard = 0x00002000u;
constexpr std::uint32_t kLockNoOverwrite = 0x00001000u;
constexpr std::uint32_t kLockReadOnly = 0x00000010u;

// D3DPOOL_DEFAULT == 0, D3DPOOL_MANAGED == 1.
constexpr std::uint32_t kPoolDefault = 0u;
constexpr std::uint32_t kPoolManaged = 1u;

void testDiscardLockRoutingFollowsEnv() {
  using namespace dxmt9::com;

  auto backend = std::make_shared<RecordingBackend>();
  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION, backend);
  check(d3d != nullptr, "factory for DISCARD range routing");

  PresentParameters params{};
  params.backBufferWidth = 320;
  params.backBufferHeight = 240;
  params.windowed = true;
  auto* device = d3d->CreateDeviceEx(0, params, nullptr);
  check(device != nullptr, "device for DISCARD range routing");

  {
    D9CDevice cDevice(device->coreDevice().shared_from_this());
    auto* buffer = dxmt9c_device_create_vertex_buffer_shared(&cDevice, 256, kUsageDynamic, 0,
                                                             kPoolDefault, nullptr, nullptr);
    check(buffer != nullptr, "create Default+Dynamic buffer");

    void* data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 0, 256, &data, 0), D3D_OK, "initial full lock");
    std::memset(data, 0x5a, 256);
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "initial full unlock");
    checkEq(backend->bufferUploads.size(), size_t{1}, "initial lock always uses full upload");
    checkEq(backend->bufferRangeUploads.size(), size_t{0}, "initial lock enqueues no range upload");

    // D3DLOCK_DISCARD on a Default+Dynamic buffer zero-fills the whole
    // backing and always locks from offset 0 (Buffer::lock in
    // src/d3d9/core/core_buffer.cpp treats DISCARD as "rename the whole
    // buffer"), regardless of the offset requested here. A 32-byte
    // partial-size DISCARD lock is still meaningful: it exercises the
    // range path with lockedOffset_==0, lockedSize_==32 < desc.size==256.
    data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 64, 32, &data, kLockDiscard), D3D_OK,
            "Default+Dynamic DISCARD partial lock");
    std::memset(data, 0xa5, 32);
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "Default+Dynamic DISCARD partial unlock");

    checkEq(backend->bufferUploads.size(), size_t{1}, "DISCARD unlock does not add a full upload");
    checkEq(backend->bufferRangeUploads.size(), size_t{1},
            "DISCARD unlock enqueues one range upload");
    const auto& range = backend->bufferRangeUploads.back();
    checkEq(range.offset, std::uint64_t{0}, "DISCARD lock always resets to offset 0");
    checkEq(range.bytes.size(), size_t{32}, "DISCARD range upload preserves the lock size");
    check(std::all_of(range.bytes.begin(), range.bytes.end(),
                      [](std::uint8_t value) { return value == 0xa5u; }),
          "DISCARD range upload carries only the written bytes");

    checkEq(dxmt9c_buffer_release(buffer), 0u, "release DISCARD routing buffer");
  }
  checkEq(device->Release(), 0u, "release DISCARD routing device");
  checkEq(d3d->Release(), 0u, "release DISCARD routing factory");
}

void testNoOverwriteRoutingUnaffectedByEnv() {
  using namespace dxmt9::com;

  auto backend = std::make_shared<RecordingBackend>();
  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION, backend);
  check(d3d != nullptr, "factory for NOOVERWRITE env-independence");

  PresentParameters params{};
  params.backBufferWidth = 320;
  params.backBufferHeight = 240;
  params.windowed = true;
  auto* device = d3d->CreateDeviceEx(0, params, nullptr);
  check(device != nullptr, "device for NOOVERWRITE env-independence");

  {
    D9CDevice cDevice(device->coreDevice().shared_from_this());
    auto* buffer = dxmt9c_device_create_vertex_buffer_shared(&cDevice, 256, kUsageDynamic, 0,
                                                             kPoolDefault, nullptr, nullptr);
    check(buffer != nullptr, "create Default+Dynamic buffer for NOOVERWRITE");

    void* data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 0, 256, &data, 0), D3D_OK,
            "NOOVERWRITE fixture initial full lock");
    std::memset(data, 0x11, 256);
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "NOOVERWRITE fixture initial full unlock");

    data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 96, 96, &data, kLockNoOverwrite), D3D_OK,
            "NOOVERWRITE range lock");
    std::memset(data, 0x22, 96);
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "NOOVERWRITE range unlock");

    checkEq(backend->bufferUploads.size(), size_t{1},
            "NOOVERWRITE never adds a full upload regardless of env");
    checkEq(backend->bufferRangeUploads.size(), size_t{1},
            "NOOVERWRITE always enqueues exactly one range upload");
    const auto& range = backend->bufferRangeUploads.back();
    checkEq(range.offset, std::uint64_t{96},
            "NOOVERWRITE preserves the lock offset regardless of env");
    checkEq(range.bytes.size(), size_t{96},
            "NOOVERWRITE preserves the lock size regardless of env");

    checkEq(dxmt9c_buffer_release(buffer), 0u, "release NOOVERWRITE env-independence buffer");
  }
  checkEq(device->Release(), 0u, "release NOOVERWRITE env-independence device");
  checkEq(d3d->Release(), 0u, "release NOOVERWRITE env-independence factory");
}

void testManagedDiscardRoutingUnaffectedByEnv() {
  using namespace dxmt9::com;

  auto backend = std::make_shared<RecordingBackend>();
  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION, backend);
  check(d3d != nullptr, "factory for Managed DISCARD env-independence");

  PresentParameters params{};
  params.backBufferWidth = 320;
  params.backBufferHeight = 240;
  params.windowed = true;
  auto* device = d3d->CreateDeviceEx(0, params, nullptr);
  check(device != nullptr, "device for Managed DISCARD env-independence");

  {
    D9CDevice cDevice(device->coreDevice().shared_from_this());
    // Managed buffers are never Dynamic in this fixture; DISCARD on Managed
    // must always take the full-shadow path regardless of the env.
    auto* buffer = dxmt9c_device_create_vertex_buffer_shared(&cDevice, 64, 0, 0, kPoolManaged,
                                                             nullptr, nullptr);
    check(buffer != nullptr, "create Managed buffer for DISCARD");

    void* data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 0, 64, &data, kLockDiscard), D3D_OK, "Managed DISCARD lock");
    std::memset(data, 0x33, 64);
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "Managed DISCARD unlock");

    checkEq(backend->bufferUploads.size(), size_t{1},
            "Managed DISCARD always uses the full-upload path");
    checkEq(backend->bufferRangeUploads.size(), size_t{0},
            "Managed DISCARD never enqueues a range upload");

    checkEq(dxmt9c_buffer_release(buffer), 0u, "release Managed DISCARD env-independence buffer");
  }
  checkEq(device->Release(), 0u, "release Managed DISCARD env-independence device");
  checkEq(d3d->Release(), 0u, "release Managed DISCARD env-independence factory");
}

void testPlainDefaultDiscardRoutingUnaffectedByEnv() {
  using namespace dxmt9::com;

  auto backend = std::make_shared<RecordingBackend>();
  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION, backend);
  check(d3d != nullptr, "factory for plain Default DISCARD env-independence");

  PresentParameters params{};
  params.backBufferWidth = 320;
  params.backBufferHeight = 240;
  params.windowed = true;
  auto* device = d3d->CreateDeviceEx(0, params, nullptr);
  check(device != nullptr, "device for plain Default DISCARD env-independence");

  {
    D9CDevice cDevice(device->coreDevice().shared_from_this());
    // Default pool without D3DUSAGE_DYNAMIC: discardRange requires Dynamic,
    // so this must always take the full-shadow path regardless of the env.
    auto* buffer = dxmt9c_device_create_vertex_buffer_shared(&cDevice, 64, 0, 0, kPoolDefault,
                                                             nullptr, nullptr);
    check(buffer != nullptr, "create plain Default buffer for DISCARD");

    void* data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 0, 64, &data, kLockDiscard), D3D_OK,
            "plain Default DISCARD lock");
    std::memset(data, 0x44, 64);
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "plain Default DISCARD unlock");

    checkEq(backend->bufferUploads.size(), size_t{1},
            "plain Default DISCARD always uses the full-upload path");
    checkEq(backend->bufferRangeUploads.size(), size_t{0},
            "plain Default DISCARD never enqueues a range upload");

    checkEq(dxmt9c_buffer_release(buffer), 0u,
            "release plain Default DISCARD env-independence buffer");
  }
  checkEq(device->Release(), 0u, "release plain Default DISCARD env-independence device");
  checkEq(d3d->Release(), 0u, "release plain Default DISCARD env-independence factory");
}

void testReadonlyDiscardUnlockUploadsNothingRegardlessOfEnv() {
  using namespace dxmt9::com;

  auto backend = std::make_shared<RecordingBackend>();
  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION, backend);
  check(d3d != nullptr, "factory for readonly DISCARD env-independence");

  PresentParameters params{};
  params.backBufferWidth = 320;
  params.backBufferHeight = 240;
  params.windowed = true;
  auto* device = d3d->CreateDeviceEx(0, params, nullptr);
  check(device != nullptr, "device for readonly DISCARD env-independence");

  {
    D9CDevice cDevice(device->coreDevice().shared_from_this());
    auto* buffer = dxmt9c_device_create_vertex_buffer_shared(&cDevice, 256, kUsageDynamic, 0,
                                                             kPoolDefault, nullptr, nullptr);
    check(buffer != nullptr, "create Default+Dynamic buffer for readonly");

    void* data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 0, 256, &data, 0), D3D_OK,
            "readonly fixture initial full lock");
    std::memset(data, 0x66, 256);
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "readonly fixture initial full unlock");
    const auto uploadsBeforeReadonly = backend->bufferUploads.size();
    const auto rangeUploadsBeforeReadonly = backend->bufferRangeUploads.size();

    data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 0, 256, &data, kLockReadOnly), D3D_OK, "readonly lock");
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "readonly unlock");

    checkEq(backend->bufferUploads.size(), uploadsBeforeReadonly,
            "readonly unlock uploads nothing regardless of env");
    checkEq(backend->bufferRangeUploads.size(), rangeUploadsBeforeReadonly,
            "readonly unlock enqueues no range upload regardless of env");

    checkEq(dxmt9c_buffer_release(buffer), 0u, "release readonly DISCARD env-independence buffer");
  }
  checkEq(device->Release(), 0u, "release readonly DISCARD env-independence device");
  checkEq(d3d->Release(), 0u, "release readonly DISCARD env-independence factory");
}

void testDirectUnlockRangeRoutesSliceWithoutTouchingStorage() {
  using namespace dxmt9::com;

  auto backend = std::make_shared<RecordingBackend>();
  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION, backend);
  check(d3d != nullptr, "factory for direct unlock range");

  PresentParameters params{};
  params.backBufferWidth = 320;
  params.backBufferHeight = 240;
  params.windowed = true;
  auto* device = d3d->CreateDeviceEx(0, params, nullptr);
  check(device != nullptr, "device for direct unlock range");

  {
    auto buf =
        device->coreDevice().createBuffer({256u, Pool::Default, UsageDynamic | UsageWriteOnly});
    check(buf != nullptr, "create Default+Dynamic+WriteOnly core buffer");
    auto region = buf->lock(64u, 32u, UsageNoOverwrite);
    check(region.data != nullptr, "lock NOOVERWRITE succeeds");
    check(buf->canDirectUnlockRange(32u),
          "canDirectUnlockRange accepts Default+Dynamic+WriteOnly NOOVERWRITE");
    check(!buf->canDirectUnlockRange(16u), "canDirectUnlockRange rejects mismatched size");
    std::array<std::uint8_t, 32u> patch{};
    patch.fill(0x7bu);
    buf->unlockDirectRange(patch);
    check(!buf->locked(), "unlockDirectRange clears locked state");
    checkEq(backend->bufferSliceUploads.size(), size_t{1},
            "unlockDirectRange calls uploadBufferDataSlice");
    checkEq(backend->bufferSliceUploads.back().offset, std::uint64_t{64},
            "unlockDirectRange preserves locked offset");
    checkEq(backend->bufferSliceUploads.back().bytes.size(), size_t{32},
            "unlockDirectRange preserves slice size");
    check(buf->bytes()[64] == 0u, "unlockDirectRange avoids copying back into core storage_");
  }
  checkEq(device->Release(), 0u, "release direct unlock range device");
  checkEq(d3d->Release(), 0u, "release direct unlock range factory");
}

void testDiscardPlusNoOverwritePreservesOffsetAndRoutesNoOverwrite() {
  using namespace dxmt9::com;

  auto backend = std::make_shared<RecordingBackend>();
  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION, backend);
  check(d3d != nullptr, "factory for DISCARD|NOOVERWRITE precedence");

  PresentParameters params{};
  params.backBufferWidth = 320;
  params.backBufferHeight = 240;
  params.windowed = true;
  auto* device = d3d->CreateDeviceEx(0, params, nullptr);
  check(device != nullptr, "device for DISCARD|NOOVERWRITE precedence");

  {
    D9CDevice cDevice(device->coreDevice().shared_from_this());
    auto* buffer = dxmt9c_device_create_vertex_buffer_shared(&cDevice, 256, kUsageDynamic, 0,
                                                             kPoolDefault, nullptr, nullptr);
    check(buffer != nullptr, "create Default+Dynamic buffer for DISCARD|NOOVERWRITE");

    void* data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 0, 256, &data, 0), D3D_OK,
            "DISCARD|NOOVERWRITE fixture initial full lock");
    std::memset(data, 0x11, 256);
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK,
            "DISCARD|NOOVERWRITE fixture initial full unlock");

    // Unigine Heaven 4.0 locks dynamic particle/cloud VBs with 0x3000
    // (D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE). NOOVERWRITE dominates DISCARD:
    // offset 96 must be preserved (never reset to 0) and [0..96) untouched.
    data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 96, 32, &data, kLockDiscard | kLockNoOverwrite), D3D_OK,
            "DISCARD|NOOVERWRITE lock at offset 96");
    std::memset(data, 0x77, 32);
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "DISCARD|NOOVERWRITE unlock");

    checkEq(backend->bufferUploads.size(), size_t{1},
            "DISCARD|NOOVERWRITE never adds a full upload");
    checkEq(backend->bufferRangeUploads.size(), size_t{1},
            "DISCARD|NOOVERWRITE enqueues one range upload");
    const auto& range = backend->bufferRangeUploads.back();
    checkEq(range.offset, std::uint64_t{96},
            "DISCARD|NOOVERWRITE preserves lock offset 96 instead of resetting to 0");
    checkEq(range.bytes.size(), size_t{32}, "DISCARD|NOOVERWRITE preserves lock size");
    check(std::all_of(range.bytes.begin(), range.bytes.end(),
                      [](std::uint8_t value) { return value == 0x77u; }),
          "DISCARD|NOOVERWRITE range upload carries written bytes");

    // Verify [0..96) was preserved by reading it back via READONLY | DISCARD.
    data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 0, 96, &data, kLockReadOnly | kLockDiscard), D3D_OK,
            "READONLY|DISCARD lock preserves prior [0..96) range");
    const auto* prefix = static_cast<const std::uint8_t*>(data);
    check(std::all_of(prefix, prefix + 96, [](std::uint8_t value) { return value == 0x11u; }),
          "prefix [0..96) remains intact after DISCARD|NOOVERWRITE and READONLY|DISCARD");
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "READONLY|DISCARD unlock");
    checkEq(backend->bufferUploads.size(), size_t{1}, "READONLY|DISCARD uploads nothing");
    checkEq(backend->bufferRangeUploads.size(), size_t{1},
            "READONLY|DISCARD enqueues no range upload");

    // Verify READONLY | DISCARD at non-zero offset preserves offset 96 too.
    data = nullptr;
    checkEq(dxmt9c_buffer_lock(buffer, 96, 32, &data, kLockReadOnly | kLockDiscard), D3D_OK,
            "READONLY|DISCARD lock at offset 96");
    const auto* slice = static_cast<const std::uint8_t*>(data);
    check(std::all_of(slice, slice + 32, [](std::uint8_t value) { return value == 0x77u; }),
          "READONLY|DISCARD at offset 96 reads back offset 96 bytes, not offset 0");
    checkEq(dxmt9c_buffer_unlock(buffer), D3D_OK, "READONLY|DISCARD offset 96 unlock");

    checkEq(dxmt9c_buffer_release(buffer), 0u, "release DISCARD|NOOVERWRITE buffer");
  }
  checkEq(device->Release(), 0u, "release DISCARD|NOOVERWRITE device");
  checkEq(d3d->Release(), 0u, "release DISCARD|NOOVERWRITE factory");
}

}  // namespace

int main() {
  try {
    testDiscardLockRoutingFollowsEnv();
    testNoOverwriteRoutingUnaffectedByEnv();
    testManagedDiscardRoutingUnaffectedByEnv();
    testPlainDefaultDiscardRoutingUnaffectedByEnv();
    testReadonlyDiscardUnlockUploadsNothingRegardlessOfEnv();
    testDirectUnlockRangeRoutesSliceWithoutTouchingStorage();
    testDiscardPlusNoOverwritePreservesOffsetAndRoutesNoOverwrite();
  } catch (const TestFailure& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& error) {
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
