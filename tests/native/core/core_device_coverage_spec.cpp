#include "core_spec_fixtures.hpp"
#include "core_state_fixture.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::core::spec;

namespace {

void testRasterStateCoverage() {
  auto backend = std::make_shared<RecordingBackend>();
  BackendLimits limits{};
  limits.maxTextureSize = 4096;
  limits.maxColorAttachments = 4;
  limits.maxAnisotropy = 16;
  limits.supportsBgr10A2 = true;
  limits.supportsDepth32FloatStencil8 = true;

  Factory factory(limits, backend);
  PresentParameters params{};
  params.backBufferWidth = 16;
  params.backBufferHeight = 16;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.presentationInterval = PresentInterval::Immediate;
  params.deviceWindow = Handle{12};
  params.enableAutoDepthStencil = true;
  params.autoDepthStencilFormat = Format::D24S8;
  auto device = factory.createDevice(0, params);
  check(device != nullptr, "raster coverage device");
  auto depthStencil = device->swapChain()->depthStencilSurface();
  check(depthStencil != nullptr, "raster coverage depth stencil");

  const auto fixup = halfPixelFixup(Viewport{0, 0, 16, 16, 0.0f, 1.0f});
  checkNear(fixup[0], 1.0f / 16.0f, 1.0e-6f, "raster half-pixel x");
  checkNear(fixup[1], -1.0f / 16.0f, 1.0e-6f, "raster half-pixel y");

  DeviceState state;
  state.reset();
  checkEq(state.renderStates.valueOr(RS_CULL_MODE, 0u), static_cast<u32>(CullMode::Ccw),
          "raster cull state ccw default");
  checkEq(state.renderStates.valueOr(RS_Z_ENABLE, 0u), 1u, "raster depth enable default");
  checkEq(state.renderStates.valueOr(RS_Z_WRITE_ENABLE, 0u), 1u, "raster depth write default");
  checkEq(state.renderStates.valueOr(RS_Z_FUNC, 0u), static_cast<u32>(CompareFunc::LessEqual),
          "raster depth func default");
  state.viewport = {0, 0, 16, 16, 0.0f, 1.0f};
  state.renderStates.set(RS_CULL_MODE, static_cast<u32>(CullMode::Cw));
  checkEq(state.viewport.width, 16u, "raster viewport width");
  checkEq(state.viewport.height, 16u, "raster viewport height");
  checkEq(state.renderStates.valueOr(RS_CULL_MODE, 0u), static_cast<u32>(CullMode::Cw),
          "raster cull state cw");
}

void testCubeTextureSubresourceFlow() {
  auto backend = std::make_shared<RecordingBackend>();
  Factory factory(BackendLimits{}, backend);
  PresentParameters params{};
  params.backBufferWidth = 64;
  params.backBufferHeight = 64;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.deviceWindow = Handle{7};

  auto device = factory.createDevice(0, params);
  check(device != nullptr, "cube test device creation");

  auto cube = device->createTexture({8, 8, 1, 3, Format::A8R8G8B8, TextureType::Cube, Pool::Managed,
                                     UsageTexture | UsageRenderTarget});
  check(cube != nullptr, "cube texture creation");
  checkEq(cube->levelCount(), 3u, "cube mip level count");
  checkEq(cube->subresourceCount(), 18u, "cube subresource count");
  checkEq(cube->mipLevelForSubresource(5), 2u, "cube packed subresource mip");

  auto face1Mip2 = cube->surfaceLevel(5);
  check(face1Mip2 != nullptr, "cube face mip surface");
  checkEq(face1Mip2->desc().width, 2u, "cube face mip width");
  checkEq(face1Mip2->desc().height, 2u, "cube face mip height");
  check(!backend->textureSurfaces.empty(), "cube backend texture surface request");
  checkEq(backend->textureSurfaces.back().subresource, 5u, "cube backend packed subresource");
  checkEq(backend->textureSurfaces.back().desc.width, 2u, "cube backend mip width");
  checkEq(backend->textureSurfaces.back().desc.height, 2u, "cube backend mip height");

  face1Mip2->fillColor(nullptr, {1.0f, 1.0f, 0.0f, 1.0f});
  const std::array<u8, 4> yellowPixel = bgra(0x00, 0xff, 0xff, 0xff);
  checkBytes(std::span<const u8>(cube->levelBytes(5).data(), 4),
             std::span<const u8>(yellowPixel.data(), yellowPixel.size()), "cube face mip storage");
  check(!backend->textureUploads.empty(), "cube texture upload");
  const auto& upload = backend->textureUploads.back();
  checkEq(upload.level, 5u, "cube upload packed subresource");
  checkEq(upload.width, 2u, "cube upload width");
  checkEq(upload.height, 2u, "cube upload height");

  auto srcCube = device->createTexture(
      {2, 2, 1, 2, Format::A8R8G8B8, TextureType::Cube, Pool::Managed, UsageTexture});
  auto dstCube = device->createTexture(
      {2, 2, 1, 2, Format::A8R8G8B8, TextureType::Cube, Pool::Managed, UsageTexture});
  check(srcCube != nullptr && dstCube != nullptr, "cube update textures");
  auto srcFace4Mip1 = srcCube->surfaceLevel(4u * srcCube->levelCount() + 1u);
  check(srcFace4Mip1 != nullptr, "cube update source face/mip surface");
  srcFace4Mip1->fillColor(nullptr, {0.0f, 1.0f, 0.0f, 1.0f});
  checkEq(device->updateTexture(srcCube, dstCube), D3D_OK, "cube UpdateTexture");
  const std::array<u8, 4> greenPixel = bgra(0x00, 0xff, 0x00, 0xff);
  checkBytes(std::span<const u8>(dstCube->levelBytes(4u * dstCube->levelCount() + 1u).data(), 4),
             std::span<const u8>(greenPixel.data(), greenPixel.size()),
             "cube UpdateTexture copies packed face/mip subresource");

  auto genCube = device->createTexture(
      {2, 2, 1, 2, Format::A8R8G8B8, TextureType::Cube, Pool::Managed, UsageTexture});
  check(genCube != nullptr, "cube generate texture");
  auto genFace3Base = genCube->surfaceLevel(3u * genCube->levelCount());
  check(genFace3Base != nullptr, "cube generate base face surface");
  genFace3Base->fillColor(nullptr, {1.0f, 0.0f, 0.0f, 1.0f});
  checkEq(genCube->generateMipSubLevels(), D3D_OK, "cube GenerateMipSubLevels");
  const std::array<u8, 4> redPixel = bgra(0x00, 0x00, 0xff, 0xff);
  checkBytes(std::span<const u8>(genCube->levelBytes(3u * genCube->levelCount() + 1u).data(), 4),
             std::span<const u8>(redPixel.data(), redPixel.size()),
             "cube GenerateMipSubLevels writes packed face mip");

  auto invalid = cube->surfaceLevel(cube->subresourceCount());
  check(invalid == nullptr, "cube invalid subresource rejected");
}

void testAutogenUpdateTextureRegeneratesPhysicalMipPyramid() {
  auto backend = std::make_shared<RecordingBackend>();
  Factory factory(BackendLimits{}, backend);
  PresentParameters params{};
  params.backBufferWidth = 64;
  params.backBufferHeight = 64;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.deviceWindow = Handle{8};

  auto device = factory.createDevice(0, params);
  check(device != nullptr, "autogen update device creation");

  auto src = device->createTexture(
      {2, 2, 1, 1, Format::A8R8G8B8, TextureType::TwoD, Pool::Managed, UsageTexture});
  auto dst = device->createTexture({2, 2, 1, 2, Format::A8R8G8B8, TextureType::TwoD, Pool::Managed,
                                    UsageTexture | UsageAutoGenMipmap});
  check(src != nullptr && dst != nullptr, "autogen update textures");

  src->fillColor(0, nullptr, {1.0f, 0.0f, 0.0f, 1.0f});
  dst->fillColor(0, nullptr, {0.0f, 0.0f, 1.0f, 1.0f});

  checkEq(device->updateTexture(src, dst), D3D_OK, "autogen UpdateTexture");
  const std::array<u8, 4> untouchedPixel{};
  checkBytes(std::span<const u8>(dst->levelBytes(1).data(), 4),
             std::span<const u8>(untouchedPixel.data(), untouchedPixel.size()),
             "autogen UpdateTexture does not synthesize a CPU mip shadow");
  checkEq(backend->generatedMipmaps.size(), std::size_t{1},
          "autogen UpdateTexture requests one physical mip generation");
  checkEq(backend->generatedMipmaps.front().texture, dst->handle(),
          "autogen UpdateTexture generates the destination physical pyramid");
}

void testMultithreadedResourceRegistrySafety() {
  Factory factory(BackendLimits{}, nullptr);
  PresentParameters params{};
  params.backBufferWidth = 64;
  params.backBufferHeight = 64;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.deviceWindow = Handle{9};

  auto device = factory.createDevice(0, params);
  check(device != nullptr, "multithreaded registry device creation");

  constexpr int kThreads = 6;
  constexpr int kPerThread = 96;
  std::vector<std::vector<u64>> texHandlesPerThread(kThreads);
  std::vector<std::vector<u64>> bufHandlesPerThread(kThreads);
  std::vector<std::vector<u64>> surfHandlesPerThread(kThreads);
  std::vector<std::thread> workers;
  workers.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&, t]() {
      auto& seenTex = texHandlesPerThread[t];
      auto& seenBuf = bufHandlesPerThread[t];
      auto& seenSurf = surfHandlesPerThread[t];
      seenTex.reserve(kPerThread);
      seenBuf.reserve(kPerThread);
      seenSurf.reserve(kPerThread);
      for (int i = 0; i < kPerThread; ++i) {
        auto tex = device->createTexture(
            {16, 16, 1, 1, Format::A8R8G8B8, TextureType::TwoD, Pool::Managed, UsageTexture});
        auto buf = device->createBuffer(BufferDesc{64, Pool::Managed, 0});
        SurfaceDesc surfDesc{};
        surfDesc.width = 16;
        surfDesc.height = 16;
        surfDesc.format = Format::A8R8G8B8;
        surfDesc.pool = Pool::SystemMem;
        auto surf = device->createSurface(surfDesc);
        check(tex != nullptr && buf != nullptr && surf != nullptr,
              "multithreaded resource creation succeeds");
        check(tex->handle().value != 0 && buf->handle().value != 0 && surf->handle().value != 0,
              "multithreaded fallback handles are non-zero");
        seenTex.push_back(tex->handle().value);
        seenBuf.push_back(buf->handle().value);
        seenSurf.push_back(surf->handle().value);
      }
    });
  }
  for (auto& worker : workers) {
    worker.join();
  }
  // F-REC-1.3: verify every concurrently created resource received a unique
  // handle within its own handle kind namespace.
  auto assertUnique = [](const std::vector<std::vector<u64>>& perThread, const char* label) {
    std::vector<u64> all;
    for (const auto& v : perThread) {
      all.insert(all.end(), v.begin(), v.end());
    }
    std::sort(all.begin(), all.end());
    check(std::adjacent_find(all.begin(), all.end()) == all.end(), label);
  };
  assertUnique(texHandlesPerThread, "multithreaded texture handle allocation must never collide");
  assertUnique(bufHandlesPerThread, "multithreaded buffer handle allocation must never collide");
  assertUnique(surfHandlesPerThread, "multithreaded surface handle allocation must never collide");

  // F-REC-1.3 lock hierarchy: exercise concurrent render thread (state/draw)
  // and loader threads (createTexture + lockRect/unlockRect + createBuffer + lock/unlock)
  // under a shared recursive entry mutex mirroring D3DCREATE_MULTITHREADED.
  std::recursive_mutex peEntryMutex;
  std::atomic<bool> stopRender{false};
  std::thread renderThread([&]() {
    u32 iter = 0u;
    while (!stopRender.load(std::memory_order_acquire) || iter < 64u) {
      std::lock_guard<std::recursive_mutex> guard(peEntryMutex);
      auto sc = device->swapChain(0);
      auto bb = sc ? sc->backBuffer() : nullptr;
      auto q = device->createQuery(QueryType::Event);
      check(bb != nullptr && q != nullptr, "render thread swapChain/backBuffer/query succeed");
      ++iter;
    }
  });
  std::vector<std::thread> loaders;
  for (int l = 0; l < 3; ++l) {
    loaders.emplace_back([&, l]() {
      for (int i = 0; i < 48; ++i) {
        std::lock_guard<std::recursive_mutex> guard(peEntryMutex);
        auto tex = device->createTexture(
            {8, 8, 1, 1, Format::A8R8G8B8, TextureType::TwoD, Pool::Managed, UsageTexture});
        check(tex != nullptr, "loader createTexture succeeds under D3DCREATE_MULTITHREADED");
        const LockedRegion locked = tex->lockRect(0, nullptr, 0);
        check(locked.data != nullptr && locked.pitch >= 32, "loader lockRect valid pitch/bits");
        std::memset(locked.data, static_cast<int>(l + i), 32);
        tex->unlockRect(0);

        auto buf = device->createBuffer(BufferDesc{64, Pool::Managed, 0});
        check(buf != nullptr, "loader createBuffer succeeds");
        const LockedRegion mapped = buf->lock(0, 64, 0);
        check(mapped.data != nullptr, "loader buffer lock mapped non-null");
        std::memset(mapped.data, static_cast<int>(i), 64);
        buf->unlock();
      }
    });
  }
  for (auto& loader : loaders) {
    loader.join();
  }
  stopRender.store(true, std::memory_order_release);
  renderThread.join();
}

void testPartialFillColorAndPackedYuvBlockGeometry() {
  // Partial fillColor must never clobber pixel (0,0) outside the target rect.
  Factory factory(BackendLimits{}, nullptr);
  PresentParameters params{};
  params.backBufferWidth = 16;
  params.backBufferHeight = 16;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.deviceWindow = Handle{11};
  auto device = factory.createDevice(0, params);
  SurfaceDesc sd{};
  sd.width = 4;
  sd.height = 4;
  sd.format = Format::A8R8G8B8;
  sd.pool = Pool::SystemMem;
  auto surf = device->createSurface(sd);
  surf->fillColor(nullptr, ColorRGBA{0.0f, 0.0f, 1.0f, 1.0f});
  const Rect sub{2, 2, 4, 4};
  surf->fillColor(&sub, ColorRGBA{1.0f, 0.0f, 0.0f, 1.0f});
  const LockedRegion locked = surf->lockRect(nullptr, 0);
  check(locked.data != nullptr && locked.pitch >= 16u, "locked surface valid");
  const auto* base = static_cast<const u8*>(locked.data);
  // Pixel (0,0) in A8R8G8B8 little-endian (B,G,R,A) must remain pure blue (255,0,0,255).
  check(base[0] == 255u && base[1] == 0u && base[2] == 0u && base[3] == 255u,
        "partial fillColor must not clobber pixel (0,0) outside rect");
  // Pixel (2,2) must be red (0,0,255,255).
  const auto* p22 = base + static_cast<size_t>(2u) * locked.pitch + 8u;
  check(p22[0] == 0u && p22[1] == 0u && p22[2] == 255u && p22[3] == 255u,
        "partial fillColor must fill pixels inside rect");
  surf->unlockRect();

  // Packed YUV block geometry must match Lean FormatLayoutSemantics (2x1@4B).
  check(formatBlockWidth(Format::YUY2) == 2u && formatBlockBytes(Format::YUY2) == 4u,
        "YUY2 block geometry must be 2x1 @ 4 bytes");
  check(formatBlockWidth(Format::UYVY) == 2u && formatBlockBytes(Format::UYVY) == 4u,
        "UYVY block geometry must be 2x1 @ 4 bytes");

  // A36: COPY/FLIP/DISCARD must succeed with MultiSampleType::None (mapped to 0
  // for the 0-based generated validator), and COPY/FLIP must reject MSAA > None.
  for (u32 swapEffect : {1u, 2u, 3u}) {
    PresentParameters pp{};
    pp.backBufferWidth = 16;
    pp.backBufferHeight = 16;
    pp.backBufferFormat = Format::A8R8G8B8;
    pp.backBufferCount = 1;
    pp.swapEffect = swapEffect;
    pp.multiSampleType = MultiSampleType::None;
    pp.windowed = true;
    pp.deviceWindow = Handle{12u + swapEffect};
    check(factory.createDevice(0, pp) != nullptr,
          "A36: SwapEffect with MultiSampleType::None must succeed");
    if (swapEffect != 1u) {
      pp.multiSampleType = MultiSampleType::Two;
      check(factory.createDevice(0, pp) == nullptr,
            "A36: COPY/FLIP with MultiSampleType::Two must be rejected");
      pp.multiSampleType = MultiSampleType::Four;
      check(factory.createDevice(0, pp) == nullptr,
            "A36: COPY/FLIP with MultiSampleType::Four must be rejected");
    }
  }
}

}  // namespace

int main() {
  try {
    testRasterStateCoverage();
    testCubeTextureSubresourceFlow();
    testAutogenUpdateTextureRegeneratesPhysicalMipPyramid();
    testMultithreadedResourceRegistrySafety();
    testPartialFillColorAndPackedYuvBlockGeometry();
  } catch (const TestFailure& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& error) {
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
