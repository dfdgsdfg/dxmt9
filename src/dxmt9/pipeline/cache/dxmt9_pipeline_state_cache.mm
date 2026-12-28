#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache_internal.hpp"
#include "dxmt9/assert.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "pipeline/policy/dxmt9_async_pso_prefetch.hpp"
#include "pipeline/archive/dxmt9_shader_archive.hpp"
#include "pipeline/policy/dxmt9_shader_backend_adt.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "metal_base/generated/dxmt9_state_tables.generated.hpp"
#include "pipeline/archive/dxmt9_metal_async_compile.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_pso_cache_diagnostics.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <exception>
#include <future>
#include <limits>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dxmt9::pipeline {

using detail::compileRenderPipelineWithArchiveLookup;
using detail::getOrSubmitSourceLibraryLocked;
using detail::resolveArchiveForWorker;
using detail::submitPipelineBuild;

metal_base::MtlDepthStencilHandle Cache::depthStencilStateFor(metal_base::MtlDeviceRef& device,
                                                              const DepthStencilKey& key) {
  std::lock_guard lock(mutex);
  if (auto it = depth.find(key); it != depth.end()) {
    return it->second;
  }
  metal_base::DepthStencilDesc info{};
  info.depth_compare_function =
      static_cast<metal_base::CompareFunction>(convert::toCompareFunction(key.depthFunc));
  info.depth_write_enabled =
      convert::generated::depthCanWrite(/*hasDepth=*/true, key.depthEnable, key.depthWrite);
  auto applyFace = [](metal_base::StencilDesc& stencilInfo, const StencilFaceKey& face) {
    stencilInfo.enabled = face.enabled;
    stencilInfo.stencil_compare_function =
        static_cast<metal_base::CompareFunction>(convert::toCompareFunction(face.compareFunction));
    stencilInfo.stencil_fail_op = static_cast<metal_base::StencilOperation>(
        convert::toStencilOperation(face.failureOperation));
    stencilInfo.depth_fail_op = static_cast<metal_base::StencilOperation>(
        convert::toStencilOperation(face.depthFailureOperation));
    stencilInfo.depth_stencil_pass_op =
        static_cast<metal_base::StencilOperation>(convert::toStencilOperation(face.passOperation));
    stencilInfo.read_mask = static_cast<uint8_t>(face.readMask);
    stencilInfo.write_mask = static_cast<uint8_t>(face.writeMask);
  };
  if (key.front.enabled || key.back.enabled) {
    applyFace(info.front_stencil, key.front);
    applyFace(info.back_stencil, key.back.enabled ? key.back : key.front);
  }
  auto state = metal_direct::newDepthStencilStateDirect(device, info);
  auto [it, inserted] = depth.emplace(key, state);
  (void)inserted;
  return it->second;
}

namespace {

u32 samplerStateOr(const core::FlatStateSet<core::kMaxSamplerStates>& states, u32 state,
                   u32 fallback) {
  return core::flatStateOr(states, state, fallback);
}

metal_base::SamplerDesc makeSamplerInfo(const core::FlatStateSet<core::kMaxSamplerStates>& states,
                                        float lodMinClamp, bool depthCompare) {
  const auto minFilter = samplerStateOr(states, core::SAMP_MIN_FILTER, 0u);
  const auto magFilter = samplerStateOr(states, core::SAMP_MAG_FILTER, 0u);
  const auto mipFilter = samplerStateOr(states, core::SAMP_MIP_FILTER, 0u);
  const auto addressU = samplerStateOr(states, core::SAMP_ADDRESS_U, 1u);
  const auto addressV = samplerStateOr(states, core::SAMP_ADDRESS_V, 1u);
  const auto addressW = samplerStateOr(states, core::SAMP_ADDRESS_W, 1u);
  const auto borderColor = samplerStateOr(states, core::SAMP_BORDER_COLOR, 0u);
  const auto maxAnisotropy = samplerStateOr(states, core::SAMP_MAX_ANISOTROPY, 1u);
  const auto maxMipLevel = samplerStateOr(states, core::SAMP_MAX_MIP_LEVEL, 0u);
  const auto rawLodBias = samplerStateOr(states, core::SAMP_MIPMAP_LOD_BIAS, 0u);
  const bool isFetch4 = convert::generated::isFetch4Sentinel(rawLodBias);
  const std::int32_t overrideAniso = util::runtimeConfig().samplerAnisotropy;
  metal_base::SamplerDesc info{};
  info.min_filter = convert::toSamplerMinMagFilter(minFilter);
  info.mag_filter = convert::toSamplerMinMagFilter(magFilter);
  info.mip_filter = convert::toSamplerMipFilter(mipFilter);
  info.s_address_mode = convert::toSamplerAddressMode(addressU);
  info.t_address_mode = convert::toSamplerAddressMode(addressV);
  info.r_address_mode = convert::toSamplerAddressMode(addressW);
  if (info.s_address_mode == metal_base::SamplerAddressMode::ClampToBorderColor ||
      info.t_address_mode == metal_base::SamplerAddressMode::ClampToBorderColor ||
      info.r_address_mode == metal_base::SamplerAddressMode::ClampToBorderColor) {
    info.border_color = convert::toSamplerBorderColor(borderColor);
  }
  // Base-level selection (R-VERIF-24.3, Wine visual.c:4795 maxmip_test):
  // under MIPFILTER=NONE, MAXMIPLEVEL is ignored and SetLOD alone applies;
  // when SetLOD > 0, pin to Nearest with min == max so Metal honors lodMinClamp.
  const bool mipFilterNone = info.mip_filter == metal_base::SamplerMipFilter::NotMipmapped;
  const float rawLodMin =
      mipFilterNone ? lodMinClamp : std::max(lodMinClamp, static_cast<float>(maxMipLevel));
  info.lod_max_clamp = std::numeric_limits<float>::max();
  info.lod_min_clamp =
      std::isfinite(rawLodMin) ? std::clamp(rawLodMin, 0.0f, info.lod_max_clamp) : 0.0f;
  if (mipFilterNone && info.lod_min_clamp > 0.0f) {
    info.mip_filter = metal_base::SamplerMipFilter::Nearest;
    info.lod_max_clamp = info.lod_min_clamp;
  }
  info.max_anisotroy = convert::toEffectiveMaxAnisotropyWithOverride(
      minFilter, magFilter, maxAnisotropy, depthCompare, isFetch4, overrideAniso);
  if (depthCompare) {
    info.compare_function = metal_base::CompareFunction::LessEqual;
  }
  info.normalized_coords = true;
  info.support_argument_buffers = true;
  return info;
}

}  // namespace

metal_base::MtlSamplerHandle Cache::samplerStateFor(
    metal_base::MtlDeviceHandle device, const core::FlatStateSet<core::kMaxSamplerStates>& states,
    float lodMinClamp, bool depthCompare) {
  SamplerKey key{
      .states = states,
      .lodMinClampBits = std::bit_cast<u32>(lodMinClamp),
      .depthCompare = depthCompare,
  };
  std::lock_guard lock(mutex);
  if (auto it = sampler.find(key); it != sampler.end()) {
    return it->second;
  }
  auto info = makeSamplerInfo(states, lodMinClamp, depthCompare);
  DXMT9_ASSERT(device && "samplerStateFor called with stale/null Metal device handle");
  auto state = metal_direct::newSamplerStateDirect(device, info);
  sampler.emplace(std::move(key), state);
  return state;
}

std::shared_future<metal_base::MtlRenderPipelineHandle> Cache::getOrBuildFillPipeline(
    metal_base::MtlDeviceHandle device, u32 pixelFormat, metal_base::MtlArchiveHandle* archive,
    u32 sampleCount) {
  const ShaderVariantKey key = detail::makeFillPipelineKey(pixelFormat, sampleCount);
  std::lock_guard lock(mutex);
  if (auto it = fill.find(key); it != fill.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Fill);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Fill);
  const u32 sampleCountVal = key.sampleCount;
  const u64 fillHash = shaders::makeHash("fill");
  const auto vsSrc = shaders::makeGenericVertexSource(fillHash);
  const auto fsSrc = shaders::makeFillFragmentSource(fillHash);
  auto vsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(vsSrc), vsSrc);
  auto fsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(fsSrc), fsSrc);
  metal_base::MtlArchiveHandle archiveSnapshot =
      (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
  const bool allowPrewarmArchive = archive != nullptr;
  auto shared = submitPipelineBuild([device, pixelFormat, sampleCountVal, archiveSnapshot,
                                     allowPrewarmArchive, vsLibFut, fsLibFut]() mutable {
    auto vsLib = vsLibFut.get();
    auto fsLib = fsLibFut.get();
    if (!vsLib || !fsLib) {
      return metal_base::MtlRenderPipelineHandle{};
    }
    metal_base::RenderPipelineDesc info{};
    info.colors[0].pixel_format = static_cast<metal_base::PixelFormat>(pixelFormat);
    info.colors[0].write_mask = std::to_underlying(metal_base::ColorWriteMask::All);
    info.rasterization_enabled = true;
    info.raster_sample_count = sampleCountVal;
    auto resolvedArchive = resolveArchiveForWorker(metal_base::MtlDeviceRef{device.handle},
                                                   std::move(archiveSnapshot), allowPrewarmArchive);
    metal_base::MtlArchiveRef archiveRef = resolvedArchive
                                               ? metal_base::MtlArchiveRef{resolvedArchive.handle}
                                               : metal_base::MtlArchiveRef{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Fill);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso,
            [NSString stringWithFormat:@"pso_fill_fmt%u_msaa%u", static_cast<unsigned>(pixelFormat),
                                       static_cast<unsigned>(sampleCountVal)]);
      }
    }
    return pso;
  });
  fill.emplace(key, Entry{shared});
  return shared;
}

std::shared_future<metal_base::MtlRenderPipelineHandle> Cache::getOrBuildDepthStencilClearPipeline(
    metal_base::MtlDeviceHandle device, u32 depthFormat, u32 stencilFormat, u32 sampleCount,
    bool writeDepth, bool writeStencil, metal_base::MtlArchiveHandle* archive) {
  const ShaderVariantKey key =
      detail::makeDepthStencilClearPipelineKey(0u, 0u, sampleCount, writeDepth, writeStencil);
  std::lock_guard lock(mutex);
  if (auto it = fill.find(key); it != fill.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Fill);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Fill);
  const u32 sampleCountVal = key.sampleCount;
  const auto vsSrc = shaders::makeGenericVertexSource(shaders::makeHash("depth_clear"));
  const auto fsSrc = shaders::makeDepthStencilClearFragmentSource(writeDepth, key.hash);
  auto vsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(vsSrc), vsSrc);
  auto fsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(fsSrc), fsSrc);
  metal_base::MtlArchiveHandle archiveSnapshot =
      (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
  const bool allowPrewarmArchive = archive != nullptr;
  auto shared = submitPipelineBuild([device, depthFormat, stencilFormat, sampleCountVal, vsLibFut,
                                     fsLibFut, archiveSnapshot, allowPrewarmArchive]() mutable {
    auto vsLib = vsLibFut.get();
    auto fsLib = fsLibFut.get();
    if (!vsLib || !fsLib) {
      return metal_base::MtlRenderPipelineHandle{};
    }
    metal_base::RenderPipelineDesc info{};
    info.raster_sample_count = sampleCountVal;
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(metal_base::MtlDeviceRef{device.handle},
                                                   std::move(archiveSnapshot), allowPrewarmArchive);
    metal_base::MtlArchiveRef archiveRef = resolvedArchive
                                               ? metal_base::MtlArchiveRef{resolvedArchive.handle}
                                               : metal_base::MtlArchiveRef{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Fill);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_depth_stencil_clear_d%u_s%u_msaa%u",
                                            static_cast<unsigned>(depthFormat),
                                            static_cast<unsigned>(stencilFormat),
                                            static_cast<unsigned>(sampleCountVal)]);
      }
    }
    return pso;
  });
  fill.emplace(key, Entry{shared});
  return shared;
}

std::shared_future<metal_base::MtlRenderPipelineHandle> Cache::getOrBuildInPassClearPipeline(
    metal_base::MtlDeviceHandle device, const std::array<u32, 4>& colorFormats, u32 sampleCount,
    std::uint8_t colorWriteMask, bool writeDepth, bool writeStencil,
    metal_base::MtlArchiveHandle* archive) {
  const std::uint8_t cm = static_cast<std::uint8_t>(colorWriteMask & 0xfu);
  const ShaderVariantKey key = detail::makeInPassClearPipelineKey(colorFormats, sampleCount, cm,
                                                                  writeDepth, writeStencil);
  std::lock_guard lock(mutex);
  if (auto it = fill.find(key); it != fill.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Fill);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Fill);
  const u32 sampleCountVal = key.sampleCount;
  const auto vsSrc = shaders::makeGenericVertexSource(shaders::makeHash("in_pass_clear"));
  const auto fsSrc = shaders::makeInPassClearFragmentSource(cm, writeDepth, key.hash);
  auto vsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(vsSrc), vsSrc);
  auto fsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(fsSrc), fsSrc);
  metal_base::MtlArchiveHandle archiveSnapshot =
      (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
  const bool allowPrewarmArchive = archive != nullptr;
  auto shared = submitPipelineBuild([device, colorFormats, cm, writeDepth, writeStencil,
                                     sampleCountVal, vsLibFut, fsLibFut, archiveSnapshot,
                                     allowPrewarmArchive]() mutable {
    auto vsLib = vsLibFut.get();
    auto fsLib = fsLibFut.get();
    if (!vsLib || !fsLib) {
      return metal_base::MtlRenderPipelineHandle{};
    }
    metal_base::RenderPipelineDesc info{};
    for (std::size_t i = 0u; i < 4u; ++i) {
      if (colorFormats[i] == 0u) continue;
      info.colors[i].pixel_format = static_cast<metal_base::PixelFormat>(colorFormats[i]);
      info.colors[i].blending_enabled = false;
      info.colors[i].write_mask =
          (cm & (1u << i)) != 0u ? std::to_underlying(metal_base::ColorWriteMask::All) : 0u;
    }
    info.raster_sample_count = sampleCountVal;
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(metal_base::MtlDeviceRef{device.handle},
                                                   std::move(archiveSnapshot), allowPrewarmArchive);
    metal_base::MtlArchiveRef archiveRef = resolvedArchive
                                               ? metal_base::MtlArchiveRef{resolvedArchive.handle}
                                               : metal_base::MtlArchiveRef{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Fill);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_in_pass_clear_cm%u_d%u_s%u_msaa%u",
                                            static_cast<unsigned>(cm), writeDepth ? 1u : 0u,
                                            writeStencil ? 1u : 0u,
                                            static_cast<unsigned>(sampleCountVal)]);
      }
    }
    return pso;
  });
  fill.emplace(key, Entry{shared});
  return shared;
}

std::shared_future<metal_base::MtlRenderPipelineHandle> Cache::getOrBuildStretchPipeline(
    metal_base::MtlDeviceHandle device, const core::StretchRectDesc& stretch, u32 pixelFormat,
    metal_base::MtlArchiveHandle* archive) {
  const ShaderVariantKey key = detail::makeStretchPipelineKey(stretch, pixelFormat);
  std::lock_guard lock(mutex);
  if (auto it = this->stretch.find(key); it != this->stretch.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Stretch);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Stretch);
  const u32 sampleCountVal = key.sampleCount;
  const u64 stretchHash = shaders::makeHash("stretch") ^ key.psIdentityHash;
  const auto vsSrc = shaders::makeTexturedVertexSource(stretchHash);
  const auto fsSrc = [&]() {
    if (core::isYuvFormat(stretch.sourceFormat)) {
      return shaders::makeYuvStretchFragmentSource(stretchHash, stretch.sourceFormat,
                                                   stretch.linear);
    }
    if (const auto swz = convert::generated::lookupShaderReadSwizzle(stretch.sourceFormat);
        swz.has_value()) {
      return shaders::makeStretchFragmentSource(
          stretchHash, {static_cast<std::uint8_t>(swz->r), static_cast<std::uint8_t>(swz->g),
                        static_cast<std::uint8_t>(swz->b), static_cast<std::uint8_t>(swz->a)});
    }
    return shaders::makeTexturedFragmentSource(stretchHash);
  }();
  auto vsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(vsSrc), vsSrc);
  auto fsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(fsSrc), fsSrc);
  metal_base::MtlArchiveHandle archiveSnapshot =
      (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
  const bool allowPrewarmArchive = archive != nullptr;
  auto shared = submitPipelineBuild([device, sampleCountVal, pixelFormat, archiveSnapshot,
                                     allowPrewarmArchive, vsLibFut, fsLibFut]() mutable {
    auto vsLib = vsLibFut.get();
    auto fsLib = fsLibFut.get();
    if (!vsLib || !fsLib) return metal_base::MtlRenderPipelineHandle{};
    metal_base::RenderPipelineDesc info{};
    info.raster_sample_count = sampleCountVal;
    info.colors[0].pixel_format = static_cast<metal_base::PixelFormat>(pixelFormat);
    info.colors[0].write_mask = std::to_underlying(metal_base::ColorWriteMask::All);
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(metal_base::MtlDeviceRef{device.handle},
                                                   std::move(archiveSnapshot), allowPrewarmArchive);
    metal_base::MtlArchiveRef archiveRef = resolvedArchive
                                               ? metal_base::MtlArchiveRef{resolvedArchive.handle}
                                               : metal_base::MtlArchiveRef{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Stretch);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_stretch_fmt%u_msaa%u",
                                            static_cast<unsigned>(pixelFormat),
                                            static_cast<unsigned>(sampleCountVal)]);
      }
    }
    return pso;
  });
  this->stretch.emplace(key, Entry{shared});
  return shared;
}

std::shared_future<metal_base::MtlRenderPipelineHandle> buildPresentPipeline(
    metal_base::MtlDeviceHandle device, bool opaqueAlpha, metal_base::MtlArchiveHandle* archive,
    metal_base::PixelFormat dstPixelFormat) {
  metal_base::MtlArchiveHandle archiveSnapshot =
      (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
  const bool archiveEnabled = archive != nullptr;
  return submitPipelineBuild([device, opaqueAlpha, dstPixelFormat,
                              archiveSnapshot = std::move(archiveSnapshot),
                              archiveEnabled]() mutable {
    auto vsLib = shaders::makeLibrary(
        device, shaders::makeTexturedVertexSource(shaders::makeHash("present")));
    auto fsLib = shaders::makeLibrary(
        device, shaders::makeTexturedFragmentSource(
                    shaders::makeHash(opaqueAlpha ? "present-opaque" : "present"), opaqueAlpha));
    if (!vsLib || !fsLib) return metal_base::MtlRenderPipelineHandle{};
    metal_base::RenderPipelineDesc info{};
    info.raster_sample_count = 1;
    info.colors[0].pixel_format = dstPixelFormat;
    info.colors[0].write_mask = std::to_underlying(metal_base::ColorWriteMask::All);
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(metal_base::MtlDeviceRef{device.handle},
                                                   std::move(archiveSnapshot), archiveEnabled);
    metal_base::MtlArchiveRef archiveRef = resolvedArchive
                                               ? metal_base::MtlArchiveRef{resolvedArchive.handle}
                                               : metal_base::MtlArchiveRef{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Present);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_present_%s", opaqueAlpha ? "opaque" : "alpha"]);
      }
    }
    return pso;
  });
}

std::shared_future<metal_base::MtlRenderPipelineHandle> buildGammaApplyPresentPipeline(
    metal_base::MtlDeviceHandle device, bool opaqueAlpha, metal_base::MtlArchiveHandle* archive,
    metal_base::PixelFormat dstPixelFormat) {
  metal_base::MtlArchiveHandle archiveSnapshot =
      (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
  const bool archiveEnabled = archive != nullptr;
  return submitPipelineBuild([device, opaqueAlpha, dstPixelFormat,
                              archiveSnapshot = std::move(archiveSnapshot),
                              archiveEnabled]() mutable {
    auto vsLib = shaders::makeLibrary(
        device, shaders::makeTexturedVertexSource(shaders::makeHash("present-gamma")));
    auto fsLib = shaders::makeLibrary(
        device, shaders::makeGammaApplyFragmentSource(
                    shaders::makeHash(opaqueAlpha ? "present-gamma-opaque" : "present-gamma"),
                    opaqueAlpha));
    if (!vsLib || !fsLib) return metal_base::MtlRenderPipelineHandle{};
    metal_base::RenderPipelineDesc info{};
    info.raster_sample_count = 1;
    info.colors[0].pixel_format = dstPixelFormat;
    info.colors[0].write_mask = std::to_underlying(metal_base::ColorWriteMask::All);
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(metal_base::MtlDeviceRef{device.handle},
                                                   std::move(archiveSnapshot), archiveEnabled);
    metal_base::MtlArchiveRef archiveRef = resolvedArchive
                                               ? metal_base::MtlArchiveRef{resolvedArchive.handle}
                                               : metal_base::MtlArchiveRef{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Present);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso,
            [NSString stringWithFormat:@"pso_present_gamma_%s", opaqueAlpha ? "opaque" : "alpha"]);
      }
    }
    return pso;
  });
}

std::shared_future<metal_base::MtlRenderPipelineHandle> buildHdrPresentPipeline(
    metal_base::MtlDeviceHandle device, bool opaqueAlpha, bool sourceIsFloat, bool applyGamma,
    metal_base::MtlArchiveHandle* archive) {
  metal_base::MtlArchiveHandle archiveSnapshot =
      (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
  const bool archiveEnabled = archive != nullptr;
  return submitPipelineBuild([device, opaqueAlpha, sourceIsFloat, applyGamma,
                              archiveSnapshot = std::move(archiveSnapshot),
                              archiveEnabled]() mutable {
    const std::string tag = std::string("present-hdr") + (opaqueAlpha ? "-op" : "-al") +
                            (sourceIsFloat ? "-f" : "-u") + (applyGamma ? "-g" : "-n");
    const u64 variantHash = shaders::makeHash(tag);
    auto vsLib = shaders::makeLibrary(device, shaders::makeTexturedVertexSource(variantHash));
    auto fsLib = shaders::makeLibrary(
        device,
        shaders::makeHdrPresentFragmentSource(variantHash, opaqueAlpha, sourceIsFloat, applyGamma));
    if (!vsLib || !fsLib) return metal_base::MtlRenderPipelineHandle{};
    metal_base::RenderPipelineDesc info{};
    info.raster_sample_count = 1;
    info.colors[0].pixel_format = metal_base::PixelFormat::RGBA16Float;
    info.colors[0].write_mask = std::to_underlying(metal_base::ColorWriteMask::All);
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(metal_base::MtlDeviceRef{device.handle},
                                                   std::move(archiveSnapshot), archiveEnabled);
    metal_base::MtlArchiveRef archiveRef = resolvedArchive
                                               ? metal_base::MtlArchiveRef{resolvedArchive.handle}
                                               : metal_base::MtlArchiveRef{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Present);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithUTF8String:("pso_" + tag).c_str()]);
      }
    }
    return pso;
  });
}

}  // namespace dxmt9::pipeline
