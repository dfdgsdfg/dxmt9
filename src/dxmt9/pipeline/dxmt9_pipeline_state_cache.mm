#include "dxmt9_pipeline_cache.hpp"
#include "dxmt9_pipeline_cache_internal.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9_archive_prewarm.hpp"
#include "dxmt9_async_pso_prefetch.hpp"
#include "dxmt9_shader_archive.hpp"
#include "dxmt9_shader_backend_adt.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "shader/dxmt9_draw_shader.hpp"
#include "shader/dxmt9_draw_state.hpp"
#include "shader/dxmt9_ffp_shaders.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "dxmt9_metal_async_compile.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_pso_cache_diagnostics.hpp"
#include "resources/dxmt9_resource_pool.hpp"
#include "shader/dxmt9_shader_air_emitter.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_runtime_abi.hpp"
#include "shader/dxmt9_shader_sources.hpp"
#include "shader/dxmt9_shader_ssa_ir.hpp"
#include "shader/dxmt9_shader_translator.hpp"
#include "shader/dxmt9_vs_const_banks.hpp"
#include "config/config.hpp"
#include "log/log.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <exception>
#include <future>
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
  info.depth_write_enabled = key.depthEnable && key.depthWrite;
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

metal_base::SamplerAddressMode resolveSamplerAddressMode(u32 value) {
  switch (value) {
    case 1u:
      return metal_base::SamplerAddressMode::Repeat;
    case 2u:
      return metal_base::SamplerAddressMode::MirrorRepeat;
    case 5u:
      return metal_base::SamplerAddressMode::MirrorClampToEdge;
    case 4u:
      return metal_base::SamplerAddressMode::ClampToBorderColor;
    case 3u:
    default:
      return metal_base::SamplerAddressMode::ClampToEdge;
  }
}

metal_base::SamplerBorderColor resolveSamplerBorderColor(u32 value) {
  switch (value) {
    case 0x00000000u:
      return metal_base::SamplerBorderColor::TransparentBlack;
    case 0xff000000u:
      return metal_base::SamplerBorderColor::OpaqueBlack;
    case 0xffffffffu:
      return metal_base::SamplerBorderColor::OpaqueWhite;
    default:
      return (value >> 24) == 0u ? metal_base::SamplerBorderColor::TransparentBlack
                                 : metal_base::SamplerBorderColor::OpaqueBlack;
  }
}

metal_base::SamplerMinMagFilter resolveSamplerMinMagFilter(u32 value) {
  // D3DTEXF_POINT is 1, LINEAR is 2, and ANISOTROPIC is 3. Metal controls
  // anisotropy separately through max_anisotroy, but still requires the
  // min/mag filter to be linear. Treat every supported value above POINT as
  // linear so D3DTEXF_ANISOTROPIC does not silently degrade to nearest.
  return value > 1u ? metal_base::SamplerMinMagFilter::Linear
                    : metal_base::SamplerMinMagFilter::Nearest;
}

metal_base::SamplerDesc makeSamplerInfo(const core::FlatStateSet<core::kMaxSamplerStates>& states,
                                        float lodMinClamp) {
  const auto minFilter = samplerStateOr(states, core::SAMP_MIN_FILTER, 0u);
  const auto magFilter = samplerStateOr(states, core::SAMP_MAG_FILTER, 0u);
  const auto mipFilter = samplerStateOr(states, core::SAMP_MIP_FILTER, 0u);
  const auto addressU = samplerStateOr(states, core::SAMP_ADDRESS_U, 1u);
  const auto addressV = samplerStateOr(states, core::SAMP_ADDRESS_V, 1u);
  const auto addressW = samplerStateOr(states, core::SAMP_ADDRESS_W, 1u);
  const auto borderColor = samplerStateOr(states, core::SAMP_BORDER_COLOR, 0u);
  const auto maxAnisotropy = samplerStateOr(states, core::SAMP_MAX_ANISOTROPY, 0u);
  const auto maxMipLevel = samplerStateOr(states, core::SAMP_MAX_MIP_LEVEL, 0u);
  metal_base::SamplerDesc info{};
  info.min_filter = resolveSamplerMinMagFilter(minFilter);
  info.mag_filter = resolveSamplerMinMagFilter(magFilter);
  switch (mipFilter) {
    case 2u:
      info.mip_filter = metal_base::SamplerMipFilter::Linear;
      break;
    case 1u:
      info.mip_filter = metal_base::SamplerMipFilter::Nearest;
      break;
    default:
      info.mip_filter = metal_base::SamplerMipFilter::NotMipmapped;
      break;
  }
  info.s_address_mode = resolveSamplerAddressMode(addressU);
  info.t_address_mode = resolveSamplerAddressMode(addressV);
  info.r_address_mode = resolveSamplerAddressMode(addressW);
  if (info.s_address_mode == metal_base::SamplerAddressMode::ClampToBorderColor ||
      info.t_address_mode == metal_base::SamplerAddressMode::ClampToBorderColor ||
      info.r_address_mode == metal_base::SamplerAddressMode::ClampToBorderColor) {
    info.border_color = resolveSamplerBorderColor(borderColor);
  }
  // See FlatStateSet sibling above: combine D3DSAMP_MAXMIPLEVEL with SetLOD
  // (encoded in `lodMinClamp`) as max — Wine d3d9 visual.c maxmip_test.
  // Base-level selection follows wined3d/stateblock.c (`mip_base_level`), which
  // the Wine visual.c maxmip_test pins: under MIPFILTER=NONE the base level is
  // SetLOD ALONE -- "with mipmapping disabled, the max mip level is ignored,
  // only level 0 is used" (visual.c:4795) -- and only with a real mip filter is
  // it max(MAXMIPLEVEL, SetLOD). Folding MAXMIPLEVEL in unconditionally makes
  // NONE + MAXMIPLEVEL=N sample level N where D3D9 samples level 0.
  const bool mipFilterNone = info.mip_filter == metal_base::SamplerMipFilter::NotMipmapped;
  info.lod_min_clamp =
      mipFilterNone ? lodMinClamp : std::max(lodMinClamp, static_cast<float>(maxMipLevel));
  info.lod_max_clamp = 1e9f;
  // The other half of the same knob problem: MIPFILTER=NONE means "do not filter
  // BETWEEN mips", SetLOD means "the most-detailed level is N", and
  // MTLSamplerMipFilterNotMipmapped expresses only the first -- Metal ignores
  // lodMinClamp there and always samples level 0. Pin to the single requested
  // level instead; nearest selection with min == max cannot filter between mips,
  // so both semantics hold. See specs/d3d9/gap.md 2026-08-02.
  if (mipFilterNone && info.lod_min_clamp > 0.0f) {
    info.mip_filter = metal_base::SamplerMipFilter::Nearest;
    info.lod_max_clamp = info.lod_min_clamp;
  }
  info.max_anisotroy = maxAnisotropy;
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
  auto info = makeSamplerInfo(states, lodMinClamp);
  if (depthCompare) {
    info.compare_function = metal_base::CompareFunction::LessEqual;
    info.max_anisotroy = 1;
  }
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
  const u64 stretchHash = shaders::makeHash("stretch");
  const auto vsSrc = shaders::makeTexturedVertexSource(stretchHash);
  const auto fsSrc = shaders::makeTexturedFragmentSource(stretchHash);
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
    metal_base::MtlDeviceHandle device, bool opaqueAlpha, metal_base::MtlArchiveHandle* archive) {
  metal_base::MtlArchiveHandle archiveSnapshot =
      (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
  const bool archiveEnabled = archive != nullptr;
  return submitPipelineBuild([device, opaqueAlpha, archiveSnapshot = std::move(archiveSnapshot),
                              archiveEnabled]() mutable {
    auto vsLib = shaders::makeLibrary(
        device, shaders::makeTexturedVertexSource(shaders::makeHash("present")));
    auto fsLib = shaders::makeLibrary(
        device, shaders::makeTexturedFragmentSource(
                    shaders::makeHash(opaqueAlpha ? "present-opaque" : "present"), opaqueAlpha));
    if (!vsLib || !fsLib) return metal_base::MtlRenderPipelineHandle{};
    metal_base::RenderPipelineDesc info{};
    info.raster_sample_count = 1;
    info.colors[0].pixel_format = metal_base::PixelFormat::BGRA8Unorm;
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
    metal_base::MtlDeviceHandle device, bool opaqueAlpha, metal_base::MtlArchiveHandle* archive) {
  metal_base::MtlArchiveHandle archiveSnapshot =
      (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
  const bool archiveEnabled = archive != nullptr;
  return submitPipelineBuild([device, opaqueAlpha, archiveSnapshot = std::move(archiveSnapshot),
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
    info.colors[0].pixel_format = metal_base::PixelFormat::BGRA8Unorm;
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

}  // namespace dxmt9::pipeline
