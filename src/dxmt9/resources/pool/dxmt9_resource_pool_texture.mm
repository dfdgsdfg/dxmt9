// @formal-binding: domain=resources lean=Dxmt9Semantics.TexturePolicyPresentSemantics tla=formal/tla/resources/MemorylessResidencyPromotion.tla
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "resources/pool/dxmt9_resource_pool.hpp"
#include "resources/pool/dxmt9_resource_pool_internal.hpp"

#include "dxmt9/assert.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_queue.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "resources/policy/dxmt9_texture_upload_outcome.hpp"
#include "config/config.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"
#include "util_dynamic_symbol.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>
#include <sstream>
#include <vector>

#if defined(__APPLE__)
#include <mach/kern_return.h>
#include <mach/mach_init.h>
#include <mach/mach_vm.h>
#include <mach/vm_statistics.h>
#endif

namespace dxmt9::resources {

using detail::shouldLabelMetalResource;

namespace {
struct TextureSubresource {
  u32 mipLevel = 0;
  u32 slice = 0;
  bool valid = true;
};

TextureSubresource decodeTextureSubresource(const core::TextureDesc& desc, u32 subresource) {
  const u32 mipLevels = std::max(1u, desc.levels);
  if (desc.type == core::TextureType::Cube) {
    const u32 slice = subresource / mipLevels;
    if (slice >= 6u) {
      return {.mipLevel = 0, .slice = 0, .valid = false};
    }
    return {.mipLevel = subresource % mipLevels, .slice = slice, .valid = true};
  }
  if (subresource >= mipLevels) {
    return {.mipLevel = 0, .slice = 0, .valid = false};
  }
  return {.mipLevel = subresource, .slice = 0, .valid = true};
}

void traceTextureCreate(core::TextureHandle handle, const core::TextureDesc& desc,
                        bool hasMetalTexture, bool needsStagingBlit) {
  if (!core::metalqueue::queueTraceEnabled()) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-resource] texture create handle=0x" << std::hex << handle.value << std::dec
      << " size=" << desc.width << "x" << desc.height << "x" << desc.depth
      << " levels=" << desc.levels << " usage=0x" << std::hex << static_cast<u32>(desc.usage)
      << std::dec << " fmt=" << static_cast<u32>(desc.format)
      << " pool=" << static_cast<u32>(desc.pool) << " type=" << static_cast<u32>(desc.type)
      << " metal=" << (hasMetalTexture ? 1 : 0) << " staging_blit=" << (needsStagingBlit ? 1 : 0);
  core::metalqueue::emitTextureTraceLine(out.str());
}

void populateTextureShaderViewsAndSwizzle(
    metal_base::MtlTextureRef baseTex, const core::TextureDesc& desc,
    const convert::FormatMetalPolicy& formatPolicy, metal_base::TextureType infoType,
    std::uint16_t mipLevelCount, bool canShaderSample, bool canSrgbSample,
    metal_base::MtlTextureHandle& outShaderRead, metal_base::MtlTextureHandle& outSrgbShaderRead,
    std::uint8_t& outSuppressedReadSwizzle) {
  outSuppressedReadSwizzle = 0u;
  if (!baseTex) {
    return;
  }
  if (canShaderSample && formatPolicy.needsShaderReadView) {
    outShaderRead = metal_direct::newTextureViewDirect(
        baseTex, formatPolicy.pixelFormat, infoType, 0, mipLevelCount, 0,
        convert::toShaderReadViewSliceCount(desc.type), formatPolicy.shaderReadSwizzle);
  } else if (canShaderSample) {
    outSuppressedReadSwizzle = static_cast<std::uint8_t>(formatPolicy.suppressedSwizzle);
  }
  if (canSrgbSample && formatPolicy.supportsSrgbView) {
    outSrgbShaderRead = metal_direct::newTextureViewDirect(
        baseTex, formatPolicy.srgbPixelFormat, infoType, 0, mipLevelCount, 0,
        convert::toShaderReadViewSliceCount(desc.type),
        formatPolicy.needsShaderReadView
            ? formatPolicy.shaderReadSwizzle
            : metal_base::TextureSwizzleChannels{
                  metal_base::TextureSwizzle::Red, metal_base::TextureSwizzle::Green,
                  metal_base::TextureSwizzle::Blue, metal_base::TextureSwizzle::Alpha});
  }
}

void traceSurfaceCreate(core::SurfaceHandle handle, const core::SurfaceDesc& desc,
                        bool hasMetalTexture) {
  if (!core::metalqueue::queueTraceEnabled()) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-resource] surface create handle=0x" << std::hex << handle.value << std::dec
      << " size=" << desc.width << "x" << desc.height << " usage=0x" << std::hex
      << static_cast<u32>(desc.usage) << std::dec << " fmt=" << static_cast<u32>(desc.format)
      << " pool=" << static_cast<u32>(desc.pool)
      << " msaa=" << static_cast<u32>(desc.multiSampleType)
      << " metal=" << (hasMetalTexture ? 1 : 0);
  core::metalqueue::emitTextureTraceLine(out.str());
}

void traceSurfaceAlias(core::SurfaceHandle handle, core::TextureHandle texture, u32 subresource,
                       TextureSubresource decoded, const core::SurfaceDesc& desc,
                       bool usedParentTexture, bool hasMetalTexture) {
  if (!core::metalqueue::queueTraceEnabled()) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-resource] surface alias handle=0x" << std::hex << handle.value << " texture=0x"
      << texture.value << std::dec << " subresource=" << subresource << " mip=" << decoded.mipLevel
      << " slice=" << decoded.slice << " size=" << desc.width << "x" << desc.height << " usage=0x"
      << std::hex << static_cast<u32>(desc.usage) << std::dec
      << " fmt=" << static_cast<u32>(desc.format) << " parent=" << (usedParentTexture ? 1 : 0)
      << " metal=" << (hasMetalTexture ? 1 : 0);
  core::metalqueue::emitTextureTraceLine(out.str());
}

}  // namespace

bool is16BitDepthFormatForAlias(core::Format format) noexcept {
  return format == core::Format::D16 || format == core::Format::D16_LOCKABLE ||
         format == core::Format::DF16;
}

std::shared_ptr<DepthAliasBacking> Pool::acquireOrCreateDepthAliasBacking(
    metal_base::MtlDeviceRef device, const core::BackendLimits& limits, u32 width, u32 height,
    u8 bucket) {
  const u32 w = std::max(1u, width);
  const u32 h = std::max(1u, height);
  const DepthAliasKey key{w, h, bucket};
  std::lock_guard lock(depthAliasMutex_);
  if (const auto it = depthAliasRegistry_.find(key); it != depthAliasRegistry_.end()) {
    if (auto existing = it->second.lock()) {
      return existing;
    }
  }
  const bool is16 = bucket == static_cast<u8>(util::generated::DepthAliasBucket::Depth16);
  metal_base::TextureDesc info{};
  info.type = metal_base::TextureType::Type2D;
  info.pixel_format =
      is16 ? metal_base::PixelFormat::Depth16Unorm
           : (limits.supportsDepth32FloatStencil8 ? metal_base::PixelFormat::Depth32Float_Stencil8
                                                  : metal_base::PixelFormat::Depth24Unorm_Stencil8);
  info.width = w;
  info.height = h;
  info.depth = 1u;
  info.mipmap_level_count = 1u;
  info.sample_count = 1u;
  info.array_length = 1u;
  info.options = static_cast<metal_base::ResourceOptions>(
      metal_base::ResourceOptions::StorageModePrivate |
      metal_base::ResourceOptions::HazardTrackingModeUntracked);
  info.usage = static_cast<metal_base::TextureUsage>(metal_base::TextureUsage::RenderTarget |
                                                     metal_base::TextureUsage::ShaderRead);
  auto mtlTex = metal_direct::newTextureDirect(device, info);
  if (!mtlTex) {
    return nullptr;
  }
  auto backing = std::make_shared<DepthAliasBacking>();
  backing->texture = std::move(mtlTex);
  backing->aliasGroupId =
      (1ull << 62) | nextDepthAliasGroupId_.fetch_add(1u, std::memory_order_relaxed);
  depthAliasRegistry_[key] = backing;
  return backing;
}

core::TextureHandle Pool::createTexture(metal_base::MtlDeviceRef device,
                                        const core::BackendLimits& limits,
                                        const core::TextureDesc& desc) {
  const u32 maxTex = limits.maxTextureSize != 0u ? limits.maxTextureSize : 16384u;
  constexpr u32 kMaxVolumeExtent = 2048u;
  if (desc.type == core::TextureType::Volume) {
    if (desc.width == 0u || desc.height == 0u || desc.depth == 0u ||
        desc.width > kMaxVolumeExtent || desc.height > kMaxVolumeExtent ||
        desc.depth > kMaxVolumeExtent) {
      return {};
    }
  } else if (desc.width == 0u || desc.height == 0u || desc.width > maxTex || desc.height > maxTex) {
    return {};
  }
  TextureRecord record;
  record.desc = desc;
  record.directShape = computeDirectTextureShape(desc.type, desc.format);
  record.physicalMipLevels = physicalTextureMipLevelCount(desc, limits);
  if (desc.pool == core::Pool::SystemMem || desc.pool == core::Pool::Managed) {
    const u32 slices = desc.type == core::TextureType::Cube ? 6u : 1u;
    const u32 levels = std::max(1u, std::min(desc.levels, record.physicalMipLevels));
    auto tracker = std::make_shared<TextureDirtyTracker>();
    tracker->slices = slices;
    tracker->levels = levels;
    tracker->subresources.resize(static_cast<std::size_t>(slices) * levels);
    record.dirtyTracker = std::move(tracker);
  }
  // R-BACK-5.7 / R-BACK-5.10: every pool — including SYSTEMMEM and
  // SCRATCH — gets a Shared-mode Metal texture backing. SYSTEMMEM in
  // particular is the standard D3D9 staging path: app does
  // `CreateTexture(SYSTEMMEM)` → `LockRect/Unlock` → `UpdateTexture(sysmem,
  // default)`. UpdateTexture funnels into `submitSurfaceCopy`, which
  // does a GPU blit between two Metal textures and early-returns if
  // either side is null. Skipping the SYSTEMMEM Metal allocation here
  // (the previous behavior) silently dropped every UpdateTexture upload,
  // leaving the destination DEFAULT texture uninitialized — visible as
  // black/garbage triangles in conf-d3d9-triangle and equivalent SDK
  // samples. `toResourceOptions` already returns Shared for SYSTEMMEM,
  // so the storage mode is correct on both unified and discrete devices.
  {
    const auto formatPolicy = convert::toFormatMetalPolicy(desc, limits);
    metal_base::TextureDesc info{};
    info.type = convert::toTextureType(desc.type, false);
    info.pixel_format = formatPolicy.pixelFormat;
    info.width = std::max(1u, desc.width);
    info.height = std::max(1u, desc.height);
    info.depth = std::max(1u, desc.depth);
    info.mipmap_level_count = record.physicalMipLevels;
    info.sample_count = 1;
    info.array_length = 1;
    // R-BACK-5.7: On Metal 4 Apple Silicon UMA, MANAGED collapses directly to
    // Shared with no discrete staging copy.
    const auto baseStorage = convert::toResourceOptions(desc.pool, desc.usage);
    info.options =
        desc.shared ? baseStorage
                    : static_cast<metal_base::ResourceOptions>(
                          baseStorage | metal_base::ResourceOptions::HazardTrackingModeUntracked);
    info.usage = formatPolicy.usage;
    // R-BACK-14.* — heap-eligibility probe. The footprint estimate uses
    // bytesPerPixel + width*height*depth (compressed-format rows are
    // tiny in absolute terms — well under the 64 KB threshold either
    // way), giving a portable upper bound for the per-mip-0 footprint
    // without consulting Metal. classifyTexture rejects RT/DS, Dynamic,
    // and footprints above kHeapEligibilityFootprintBytes.
    const auto bpp = core::bytesPerPixel(desc.format);
    const auto footprint =
        static_cast<std::uint64_t>(bpp) * static_cast<std::uint64_t>(info.width) *
        static_cast<std::uint64_t>(info.height) * static_cast<std::uint64_t>(info.depth);
    if (convert::formatNeedsShaderReadSwizzle(desc.format) && !formatPolicy.needsShaderReadView &&
        ((desc.usage & core::UsageRenderTarget) != 0 ||
         (desc.usage & core::UsageDepthStencil) != 0)) {
      perf::countTexturePixelFormatViewSuppressedRt(footprint);
    }
    if (!desc.shared) {
      const auto aliasBucket = util::generated::classifyDepthAliasBucket(
          util::runtimeConfig().aliasSameSizeDepth,
          (desc.usage & core::UsageDepthStencil) != 0u && desc.type == core::TextureType::TwoD,
          desc.shared, 1u, record.physicalMipLevels, is16BitDepthFormatForAlias(desc.format));
      if (aliasBucket != util::generated::DepthAliasBucket::None) {
        if (auto backing = acquireOrCreateDepthAliasBacking(device, limits, desc.width, desc.height,
                                                            static_cast<u8>(aliasBucket))) {
          record.texture =
              metal_base::MtlTextureHandle(metal_base::MtlTextureRef{backing->texture.handle});
          record.depthAliasBacking = std::move(backing);
          record.depthAliasGroupId = record.depthAliasBacking->aliasGroupId;
        }
      }
    }
    if (!record.texture) {
      if (const auto family =
              heapManager_.classifyTexture(footprint, desc.pool, desc.usage, desc.shared)) {
        metal_base::MtlHeapRef heap{};
        auto heapTex = heapManager_.allocTexture(*family, info, heap);
        if (heapTex) {
          record.texture = std::move(heapTex);
          record.isHeapBacked = true;
          record.heap = heap;
        } else {
          perf::countHeapDirectFallback();
        }
      }
    }
    if (!record.texture && desc.shared && desc.type == core::TextureType::TwoD &&
        desc.pool == core::Pool::Default && record.physicalMipLevels == 1u &&
        !core::isCompressedFormat(desc.format) && bpp >= 2u && bpp <= 16u) {
      record.texture =
          metal_direct::newSharedIoSurfaceTextureDirect(device, info, bpp, record.ioSurfaceId);
    }
    if (!record.texture) {
      record.texture = metal_direct::newTextureDirect(device, info);
    }
    const bool canShaderSample = (desc.pool != core::Pool::Scratch);
    const bool canSrgbSample =
        (desc.pool != core::Pool::Scratch && desc.pool != core::Pool::SystemMem);
    populateTextureShaderViewsAndSwizzle(
        metal_base::MtlTextureRef{record.texture.handle}, desc, formatPolicy, info.type,
        info.mipmap_level_count, canShaderSample, canSrgbSample, record.shaderReadTexture,
        record.srgbShaderReadTexture, record.suppressedReadSwizzle);
    // Private textures reach the device via staging-blit upload; Shared
    // textures (including MANAGED on Apple Silicon UMA and IOSurface-backed
    // cross-process shared textures) use direct writes.
    record.needsStagingBlit = (record.ioSurfaceId == 0u) &&
                              (baseStorage == metal_base::ResourceOptions::StorageModePrivate);
    record.gpuResourceId =
        metal_direct::textureGpuResourceId(metal_base::MtlTextureRef{record.texture.handle});
    record.shaderReadGpuResourceId = metal_direct::textureGpuResourceId(
        metal_base::MtlTextureRef{record.shaderReadTexture.handle});
    record.srgbShaderReadGpuResourceId = metal_direct::textureGpuResourceId(
        metal_base::MtlTextureRef{record.srgbShaderReadTexture.handle});
  }
  const bool allocatedOnHeap = record.isHeapBacked;
  const obj_handle_t allocatedHeapHandle = record.heap.handle;
  const auto handle = textureArena_.insert(std::move(record));
  if (!handle) {
    if (allocatedOnHeap && allocatedHeapHandle != 0u) {
      heapManager_.releaseHeapMember(allocatedHeapHandle, 0);
    }
    return handle;
  }
  auto* stored = textureArena_.find(handle.value);
  if (shouldLabelMetalResource()) {
    @autoreleasepool {
      if (stored && stored->texture) {
        [metal_direct::mtlTexture(metal_base::MtlTextureRef{stored->texture.handle})
            setLabel:[NSString stringWithFormat:@"pool_tex_h0x%llx_fmt%u_%ux%ux%u_l%u",
                                                static_cast<unsigned long long>(handle.value),
                                                static_cast<unsigned>(desc.format),
                                                std::max(1u, desc.width), std::max(1u, desc.height),
                                                std::max(1u, desc.depth),
                                                stored->physicalMipLevels]];
      }
      if (stored && stored->shaderReadTexture) {
        [metal_direct::mtlTexture(metal_base::MtlTextureRef{stored->shaderReadTexture.handle})
            setLabel:[NSString stringWithFormat:@"pool_tex_shader_view_h0x%llx_fmt%u",
                                                static_cast<unsigned long long>(handle.value),
                                                static_cast<unsigned>(desc.format)]];
      }
      if (stored && stored->srgbShaderReadTexture) {
        [metal_direct::mtlTexture(metal_base::MtlTextureRef{stored->srgbShaderReadTexture.handle})
            setLabel:[NSString stringWithFormat:@"pool_tex_srgb_shader_view_h0x%llx_fmt%u",
                                                static_cast<unsigned long long>(handle.value),
                                                static_cast<unsigned>(desc.format)]];
      }
    }
  }
  // HeapManager::allocTexture already incremented liveMembers atomically under
  // HeapManager::mutex_; non-heap textures register directly in residencySet_.
  if (stored && !stored->isHeapBacked && stored->texture && residencySet_) {
    residencySet_->addAllocation(stored->texture.handle);
  }
  if (stored && residencySet_) {
    if (stored->shaderReadTexture) {
      residencySet_->addAllocation(stored->shaderReadTexture.handle);
    }
    if (stored->srgbShaderReadTexture) {
      residencySet_->addAllocation(stored->srgbShaderReadTexture.handle);
    }
  }
  traceTextureCreate(handle, desc, stored && stored->texture,
                     stored ? stored->needsStagingBlit : false);
  return handle;
}

bool Pool::exportSharedTexture(core::TextureHandle handle, SharedTextureBacking& out) const {
  return textureArena_.inspect(handle.value, [&](const TextureRecord& record) {
    out.texture = record.texture;
    out.shaderReadTexture = record.shaderReadTexture;
    out.srgbShaderReadTexture = record.srgbShaderReadTexture;
    out.ioSurfaceId = record.ioSurfaceId;
    out.suppressedReadSwizzle = record.suppressedReadSwizzle;
    out.needsStagingBlit = record.needsStagingBlit;
  });
}

u32 Pool::exportSharedTextureIoSurfaceId(core::TextureHandle handle) const {
  u32 id = 0u;
  (void)textureArena_.inspect(handle.value,
                              [&](const TextureRecord& record) { id = record.ioSurfaceId; });
  return id;
}

core::TextureHandle Pool::importSharedTextureFromIoSurfaceId(metal_base::MtlDeviceRef device,
                                                             const core::BackendLimits& limits,
                                                             const core::TextureDesc& desc,
                                                             u32 ioSurfaceId) {
  if (!device || ioSurfaceId == 0u || desc.type != core::TextureType::TwoD) {
    return {};
  }
  const auto formatPolicy = convert::toFormatMetalPolicy(desc, limits);
  metal_base::TextureDesc info{};
  info.type = convert::toTextureType(desc.type, false);
  info.pixel_format = formatPolicy.pixelFormat;
  info.width = std::max(1u, desc.width);
  info.height = std::max(1u, desc.height);
  info.depth = 1u;
  info.mipmap_level_count = 1u;
  info.sample_count = 1u;
  info.array_length = 1u;
  info.options = metal_base::ResourceOptions::StorageModeShared;
  info.usage = formatPolicy.usage;

  SharedTextureBacking backing{};
  backing.texture = metal_direct::importIoSurfaceTextureDirect(device, info, ioSurfaceId);
  if (!backing.texture) {
    return {};
  }
  backing.ioSurfaceId = ioSurfaceId;
  backing.needsStagingBlit = false;
  const bool canShaderSample = (desc.pool != core::Pool::Scratch);
  const bool canSrgbSample =
      (desc.pool != core::Pool::Scratch && desc.pool != core::Pool::SystemMem);
  populateTextureShaderViewsAndSwizzle(metal_base::MtlTextureRef{backing.texture.handle}, desc,
                                       formatPolicy, info.type, 1u, canShaderSample, canSrgbSample,
                                       backing.shaderReadTexture, backing.srgbShaderReadTexture,
                                       backing.suppressedReadSwizzle);
  return importSharedTexture(desc, backing);
}

core::TextureHandle Pool::createSharedMachTexture(metal_base::MtlDeviceRef device,
                                                  const core::BackendLimits& limits,
                                                  const core::TextureDesc& desc,
                                                  char outPortName[56]) {
  if (!device || !outPortName || desc.type != core::TextureType::TwoD) {
    return {};
  }
  const auto formatPolicy = convert::toFormatMetalPolicy(desc, limits);
  metal_base::TextureDesc info{};
  info.type = convert::toTextureType(desc.type, false);
  info.pixel_format = formatPolicy.pixelFormat;
  info.width = std::max(1u, desc.width);
  info.height = std::max(1u, desc.height);
  info.depth = 1u;
  info.mipmap_level_count = std::max<u8>(1u, static_cast<u8>(std::min<u32>(desc.levels, 255u)));
  info.sample_count = 1u;
  info.array_length = 1u;
  info.options = metal_base::ResourceOptions::StorageModePrivate;
  info.usage = formatPolicy.usage;

  mach_port_t machPort = MACH_PORT_NULL;
  metal_base::MtlTextureHandle tex =
      metal_direct::newSharedMachTextureDirect(device, info, outPortName, machPort);
  if (!tex) {
    return {};
  }
  SharedTextureBacking backing{};
  backing.texture = tex;
  backing.needsStagingBlit = true;
  const bool canShaderSample = (desc.pool != core::Pool::Scratch);
  const bool canSrgbSample =
      (desc.pool != core::Pool::Scratch && desc.pool != core::Pool::SystemMem);
  populateTextureShaderViewsAndSwizzle(
      metal_base::MtlTextureRef{backing.texture.handle}, desc, formatPolicy, info.type,
      info.mipmap_level_count, canShaderSample, canSrgbSample, backing.shaderReadTexture,
      backing.srgbShaderReadTexture, backing.suppressedReadSwizzle);
  const core::TextureHandle handle = importSharedTexture(desc, backing);
  if (!handle) {
    if (machPort != MACH_PORT_NULL) {
      mach_port_deallocate(mach_task_self(), machPort);
    }
    return {};
  }
  if (auto* stored = textureArena_.find(handle.value)) {
    stored->sharedMachPort = static_cast<u32>(machPort);
  }
  return handle;
}

core::TextureHandle Pool::importSharedMachTexture(metal_base::MtlDeviceRef device,
                                                  const core::BackendLimits& limits,
                                                  const core::TextureDesc& desc,
                                                  const char* portName) {
  if (!device || !portName || portName[0] == '\0' || desc.type != core::TextureType::TwoD) {
    return {};
  }
  const auto formatPolicy = convert::toFormatMetalPolicy(desc, limits);
  metal_base::MtlTextureHandle tex = metal_direct::importSharedMachTextureDirect(device, portName);
  if (!tex) {
    return {};
  }
  SharedTextureBacking backing{};
  backing.texture = tex;
  backing.needsStagingBlit = true;
  const auto infoType = convert::toTextureType(desc.type, false);
  const auto levelCount = static_cast<std::uint16_t>(std::max<u32>(1u, desc.levels));
  const bool canShaderSample = (desc.pool != core::Pool::Scratch);
  const bool canSrgbSample =
      (desc.pool != core::Pool::Scratch && desc.pool != core::Pool::SystemMem);
  populateTextureShaderViewsAndSwizzle(
      metal_base::MtlTextureRef{backing.texture.handle}, desc, formatPolicy, infoType, levelCount,
      canShaderSample, canSrgbSample, backing.shaderReadTexture, backing.srgbShaderReadTexture,
      backing.suppressedReadSwizzle);
  return importSharedTexture(desc, backing);
}

core::TextureHandle Pool::importSharedTexture(const core::TextureDesc& desc,
                                              const SharedTextureBacking& backing) {
  if (!backing.texture) {
    return {};
  }
  TextureRecord record;
  record.desc = desc;
  record.directShape = computeDirectTextureShape(desc.type, desc.format);
  record.physicalMipLevels = physicalTextureMipLevelCount(desc);
  if (desc.pool == core::Pool::SystemMem || desc.pool == core::Pool::Managed) {
    const u32 slices = desc.type == core::TextureType::Cube ? 6u : 1u;
    const u32 levels = std::max(1u, std::min(desc.levels, record.physicalMipLevels));
    auto tracker = std::make_shared<TextureDirtyTracker>();
    tracker->slices = slices;
    tracker->levels = levels;
    tracker->subresources.resize(static_cast<std::size_t>(slices) * levels);
    record.dirtyTracker = std::move(tracker);
  }
  record.ioSurfaceId = backing.ioSurfaceId;
  record.suppressedReadSwizzle = backing.suppressedReadSwizzle;
  record.texture = backing.texture;
  record.shaderReadTexture = backing.shaderReadTexture;
  record.srgbShaderReadTexture = backing.srgbShaderReadTexture;
  record.needsStagingBlit = backing.needsStagingBlit;
  record.gpuResourceId =
      metal_direct::textureGpuResourceId(metal_base::MtlTextureRef{record.texture.handle});
  record.shaderReadGpuResourceId = metal_direct::textureGpuResourceId(
      metal_base::MtlTextureRef{record.shaderReadTexture.handle});
  record.srgbShaderReadGpuResourceId = metal_direct::textureGpuResourceId(
      metal_base::MtlTextureRef{record.srgbShaderReadTexture.handle});
  const auto handle = textureArena_.insert(std::move(record));
  if (auto* stored = textureArena_.find(handle.value); stored && stored->texture) {
    @autoreleasepool {
      [metal_direct::mtlTexture(stored->texture)
          setLabel:[NSString stringWithFormat:@"pool_shared_tex_h0x%llx_fmt%u",
                                              static_cast<unsigned long long>(handle.value),
                                              static_cast<unsigned>(desc.format)]];
    }
    if (residencySet_) {
      residencySet_->addAllocation(stored->texture.handle);
      if (stored->shaderReadTexture) {
        residencySet_->addAllocation(stored->shaderReadTexture.handle);
      }
      if (stored->srgbShaderReadTexture) {
        residencySet_->addAllocation(stored->srgbShaderReadTexture.handle);
      }
    }
  }
  return handle;
}

core::SurfaceHandle Pool::createSurface(metal_base::MtlDeviceRef device,
                                        const core::BackendLimits& limits,
                                        const core::SurfaceDesc& desc) {
  const u32 maxTex = limits.maxTextureSize != 0u ? limits.maxTextureSize : 16384u;
  if (desc.format != core::Format::NullRt &&
      (desc.width == 0u || desc.height == 0u || desc.width > maxTex || desc.height > maxTex)) {
    return {};
  }
  SurfaceRecord record;
  record.desc = desc;
  // R-FORMAT-12: a D3DFMT_NULL render target is colorless — it has no
  // color storage. Allocate no Metal texture; the record exists only as a
  // zero-cost marker so SetRenderTarget can bind it and the DirectWire
  // render-pass builder (`dxmt9_direct_metal_pass.mm`) omits its color
  // attachment, leaving the bound depth/stencil as the effective target.
  if (desc.format == core::Format::NullRt) {
    const auto handle = surfaceArena_.insert(std::move(record));
    traceSurfaceCreate(handle, desc, /*hasTexture=*/false);
    return handle;
  }
  if (core::isYuvFormat(desc.format)) {
    const uint32_t w = std::max(1u, desc.width);
    const uint32_t h = std::max(1u, desc.height);
    const uint32_t cW = std::max(1u, (w + 1u) / 2u);
    const uint32_t cH = std::max(1u, (h + 1u) / 2u);
    metal_base::TextureDesc info{};
    info.type = metal_base::TextureType::Type2D;
    info.depth = 1;
    info.mipmap_level_count = 1;
    info.sample_count = 1;
    info.array_length = 1;
    info.options = static_cast<metal_base::ResourceOptions>(
        metal_base::ResourceOptions::StorageModeShared |
        metal_base::ResourceOptions::HazardTrackingModeUntracked);
    info.usage = metal_base::TextureUsage::ShaderRead;
    if (desc.format == core::Format::YV12) {
      info.pixel_format = metal_base::PixelFormat::R8Unorm;
      info.width = w;
      info.height = h;
      record.texture = metal_direct::newTextureDirect(device, info);
      info.width = cW;
      info.height = cH;
      record.planeTexture1 = metal_direct::newTextureDirect(device, info);  // V
      record.planeTexture2 = metal_direct::newTextureDirect(device, info);  // U
    } else if (desc.format == core::Format::NV12) {
      info.pixel_format = metal_base::PixelFormat::R8Unorm;
      info.width = w;
      info.height = h;
      record.texture = metal_direct::newTextureDirect(device, info);
      info.pixel_format = metal_base::PixelFormat::RG8Unorm;
      info.width = cW;
      info.height = cH;
      record.planeTexture1 = metal_direct::newTextureDirect(device, info);  // UV
    } else {
      // Packed 4:2:2 (YUY2 / UYVY): 2 pixels per RGBA8 texel.
      info.pixel_format = metal_base::PixelFormat::RGBA8Unorm;
      info.width = cW;
      info.height = h;
      record.texture = metal_direct::newTextureDirect(device, info);
    }
    record.undefinedAspectMask = 0u;
    const bool hasMetalTexture = static_cast<bool>(record.texture);
    const auto handle = surfaceArena_.insert(std::move(record));
    if (auto* stored = surfaceArena_.find(handle.value); stored && residencySet_) {
      if (stored->texture) residencySet_->addAllocation(stored->texture.handle);
      if (stored->planeTexture1) residencySet_->addAllocation(stored->planeTexture1.handle);
      if (stored->planeTexture2) residencySet_->addAllocation(stored->planeTexture2.handle);
    }
    traceSurfaceCreate(handle, desc, hasMetalTexture);
    return handle;
  }
  // Surfaces match the texture storage policy (R-BACK-5.7): every pool
  // gets a Metal texture so `submitSurfaceCopy` can blit between any
  // pair, including SYSTEMMEM-side staging surfaces. Storage mode comes
  // from `toResourceOptions` — Shared for SYSTEMMEM/SCRATCH on every
  // device, so a CPU-driven `replaceRegion` works on Lock/Unlock.
  {
    const auto formatPolicy = convert::toFormatMetalPolicy(desc, limits);
    const uint32_t sc = std::max(1u, core::sampleCount(desc.multiSampleType));
    metal_base::TextureDesc info{};
    info.type = convert::toTextureType(core::TextureType::TwoD,
                                       desc.multiSampleType != core::MultiSampleType::None);
    info.pixel_format = formatPolicy.pixelFormat;
    info.width = std::max(1u, desc.width);
    info.height = std::max(1u, desc.height);
    info.depth = 1;
    info.mipmap_level_count = 1;
    info.sample_count = sc;
    info.array_length = 1;
    // Standalone non-DS single-sample lockable surfaces (including lockable
    // Pool::Default render targets) use Shared storage so CPU uploadSurface
    // replaceRegion: stays coherent with GPU Blit/ColorFill/StretchRect.
    const auto baseStorage = (desc.lockable && !desc.depthStencil && sc == 1u)
                                 ? metal_base::ResourceOptions::StorageModeShared
                                 : convert::toResourceOptions(desc.pool, desc.usage);
    info.options =
        desc.shared ? baseStorage
                    : static_cast<metal_base::ResourceOptions>(
                          baseStorage | metal_base::ResourceOptions::HazardTrackingModeUntracked);
    info.usage = formatPolicy.usage;
    const bool tbdrOpts = allowTbdrSurfaceOpts();
    const auto aliasBucket = util::generated::classifyDepthAliasBucket(
        util::runtimeConfig().aliasSameSizeDepth, desc.depthStencil, desc.shared, sc, 1u,
        is16BitDepthFormatForAlias(desc.format));
    bool depthAliased = false;
    if (aliasBucket != util::generated::DepthAliasBucket::None) {
      if (auto backing = acquireOrCreateDepthAliasBacking(device, limits, desc.width, desc.height,
                                                          static_cast<u8>(aliasBucket))) {
        record.texture =
            metal_base::MtlTextureHandle(metal_base::MtlTextureRef{backing->texture.handle});
        record.depthAliasBacking = std::move(backing);
        record.depthAliasGroupId = record.depthAliasBacking->aliasGroupId;
        record.isMemoryless = false;
        record.desc.discardable = false;
        record.undefinedAspectMask = 0u;
        depthAliased = true;
      }
    }
    const bool eligibleMemoryless = pipeline::generated::surfaceEligibleForMemoryless(
        depthAliased, tbdrOpts, supportsApple3_, desc.discardable, desc.lockable, desc.shared,
        desc.depthStencil, sc > 1u, baseStorage == metal_base::ResourceOptions::StorageModePrivate);
    auto makeSurfaceSrgbView = [&](const metal_base::MtlTextureHandle& baseTex) {
      metal_base::TextureSwizzleChannels swizzle{
          metal_base::TextureSwizzle::Red, metal_base::TextureSwizzle::Green,
          metal_base::TextureSwizzle::Blue, metal_base::TextureSwizzle::Alpha};
      return metal_direct::newTextureViewDirect(
          metal_base::MtlTextureRef{baseTex.handle}, formatPolicy.srgbPixelFormat,
          static_cast<metal_base::TextureType>(
              [metal_direct::mtlTexture(metal_base::MtlTextureRef{baseTex.handle}) textureType]),
          0, 1, 0, 1, swizzle);
    };
    if (eligibleMemoryless) {
      metal_base::TextureDesc mlInfo = info;
      mlInfo.options = metal_base::ResourceOptions::StorageModeMemoryless |
                       metal_base::ResourceOptions::HazardTrackingModeUntracked;
      mlInfo.usage = metal_base::TextureUsage::RenderTarget;
      record.texture = metal_direct::newTextureDirect(device, mlInfo);
      if (record.texture) {
        record.isMemoryless = true;
        memorylessSurfacesCreated_.fetch_add(1u, std::memory_order_relaxed);
        // Metal forbids creating texture views from StorageModeMemoryless textures.
        // Allocate a sibling zero-DRAM memoryless texture with the sRGB pixel format
        // so MSAA sRGB passes stay Memoryless until a load/store forces promotion.
        if (formatPolicy.supportsSrgbView && !desc.depthStencil) {
          metal_base::TextureDesc mlSrgbInfo = mlInfo;
          mlSrgbInfo.pixel_format = formatPolicy.srgbPixelFormat;
          record.srgbTexture = metal_direct::newTextureDirect(device, mlSrgbInfo);
        }
      }
    }
    if (!record.texture) {
      record.texture = metal_direct::newTextureDirect(device, info);
      if (record.texture && pipeline::generated::surfaceShouldCreatePrivateSrgbView(
                                formatPolicy.supportsSrgbView, record.isMemoryless)) {
        record.srgbTexture = makeSurfaceSrgbView(record.texture);
      }
    }
    if (sc > 1u && !desc.depthStencil) {
      metal_base::TextureDesc resolveInfo = info;
      resolveInfo.sample_count = 1;
      resolveInfo.type = metal_base::TextureType::Type2D;
      resolveInfo.usage =
          static_cast<metal_base::TextureUsage>(pipeline::generated::promoteTextureUsageMask(
              static_cast<std::uint32_t>(metal_base::TextureUsage::ShaderRead |
                                         metal_base::TextureUsage::RenderTarget),
              formatPolicy.supportsSrgbView
                  ? static_cast<std::uint32_t>(metal_base::TextureUsage::PixelFormatView)
                  : 0u));
      record.resolveTexture = metal_direct::newTextureDirect(device, resolveInfo);
      if (record.resolveTexture && formatPolicy.supportsSrgbView) {
        record.srgbResolveTexture = makeSurfaceSrgbView(record.resolveTexture);
      }
    }
    record.undefinedAspectMask = pipeline::generated::surfaceUndefinedAspectMaskOnCreate(
        tbdrOpts, desc.shared, depthAliased);
  }
  const auto handle = surfaceArena_.insert(std::move(record));
  auto* stored = surfaceArena_.find(handle.value);
  if (stored) {
    if (shouldLabelMetalResource()) {
      @autoreleasepool {
        if (stored->texture) {
          [metal_direct::mtlTexture(metal_base::MtlTextureRef{stored->texture.handle})
              setLabel:[NSString
                           stringWithFormat:@"pool_rt_h0x%llx_fmt%u_%ux%u_msaa%u%s",
                                            static_cast<unsigned long long>(handle.value),
                                            static_cast<unsigned>(desc.format),
                                            std::max(1u, desc.width), std::max(1u, desc.height),
                                            std::max(1u, core::sampleCount(desc.multiSampleType)),
                                            stored->isMemoryless ? "_ml" : ""]];
        }
        if (stored->resolveTexture) {
          [metal_direct::mtlTexture(metal_base::MtlTextureRef{stored->resolveTexture.handle})
              setLabel:[NSString stringWithFormat:@"pool_rt_resolve_h0x%llx_fmt%u_%ux%u",
                                                  static_cast<unsigned long long>(handle.value),
                                                  static_cast<unsigned>(desc.format),
                                                  std::max(1u, desc.width),
                                                  std::max(1u, desc.height)]];
        }
      }
    }
    if (residencySet_) {
      if (pipeline::generated::surfaceShouldRegisterInResidency(static_cast<bool>(stored->texture),
                                                                stored->isMemoryless)) {
        residencySet_->addAllocation(stored->texture.handle);
      }
      if (pipeline::generated::surfaceShouldRegisterInResidency(
              static_cast<bool>(stored->srgbTexture), stored->isMemoryless)) {
        residencySet_->addAllocation(stored->srgbTexture.handle);
      }
      if (stored->resolveTexture) {
        residencySet_->addAllocation(stored->resolveTexture.handle);
      }
      if (stored->srgbResolveTexture) {
        residencySet_->addAllocation(stored->srgbResolveTexture.handle);
      }
      if (stored->planeTexture1) {
        residencySet_->addAllocation(stored->planeTexture1.handle);
      }
      if (stored->planeTexture2) {
        residencySet_->addAllocation(stored->planeTexture2.handle);
      }
    }
  }
  traceSurfaceCreate(handle, desc, stored && stored->texture);
  return handle;
}

bool Pool::exportSharedSurface(core::SurfaceHandle handle, SharedSurfaceBacking& out) const {
  return surfaceArena_.inspect(handle.value, [&](const SurfaceRecord& record) {
    out.texture = record.texture;
    out.srgbTexture = record.srgbTexture;
    out.resolveTexture = record.resolveTexture;
    out.srgbResolveTexture = record.srgbResolveTexture;
  });
}

core::SurfaceHandle Pool::importSharedSurface(const core::SurfaceDesc& desc,
                                              const SharedSurfaceBacking& backing) {
  if (!backing.texture && desc.format != core::Format::NullRt) {
    return {};
  }
  SurfaceRecord record;
  record.desc = desc;
  record.texture = backing.texture;
  record.srgbTexture = backing.srgbTexture;
  record.resolveTexture = backing.resolveTexture;
  record.srgbResolveTexture = backing.srgbResolveTexture;
  const auto handle = surfaceArena_.insert(std::move(record));
  if (residencySet_) {
    if (auto* stored = surfaceArena_.find(handle.value)) {
      if (stored->texture) {
        residencySet_->addAllocation(stored->texture.handle);
      }
      if (stored->srgbTexture) {
        residencySet_->addAllocation(stored->srgbTexture.handle);
      }
      if (stored->resolveTexture) {
        residencySet_->addAllocation(stored->resolveTexture.handle);
      }
      if (stored->srgbResolveTexture) {
        residencySet_->addAllocation(stored->srgbResolveTexture.handle);
      }
      if (stored->planeTexture1) {
        residencySet_->addAllocation(stored->planeTexture1.handle);
      }
      if (stored->planeTexture2) {
        residencySet_->addAllocation(stored->planeTexture2.handle);
      }
    }
  }
  traceSurfaceCreate(handle, desc, static_cast<bool>(backing.texture));
  return handle;
}

core::SurfaceHandle Pool::createSurfaceForTexture(core::TextureHandle textureHandle, u32 level,
                                                  const core::SurfaceDesc& desc) {
  auto* textureRecord = findTexture(textureHandle.value);
  if (!textureRecord || !textureRecord->texture) {
    return {};
  }
  SurfaceRecord record;
  record.desc = desc;
  record.aliasTexture = textureHandle;
  record.depthAliasGroupId = textureRecord->depthAliasGroupId;
  record.depthAliasBacking = textureRecord->depthAliasBacking;
  if (record.depthAliasGroupId != 0u) {
    record.desc.discardable = false;
    record.undefinedAspectMask = 0u;
  }
  const auto subresource = decodeTextureSubresource(textureRecord->desc, level);
  if (!subresource.valid) {
    return {};
  }
  record.level = 0;
  record.slice = 0;
  record.parentLevel = subresource.mipLevel;
  record.parentSlice = subresource.slice;
  bool usedParentTexture = false;
  metal_base::MtlTextureRef parentTexture{textureRecord->texture.handle};
  if (textureRecord->desc.type != core::TextureType::Cube && subresource.mipLevel == 0 &&
      desc.width == textureRecord->desc.width && desc.height == textureRecord->desc.height) {
    record.texture = metal_base::MtlTextureHandle(parentTexture);
    usedParentTexture = true;
  } else {
    metal_base::TextureSwizzleChannels swizzle{
        metal_base::TextureSwizzle::Red, metal_base::TextureSwizzle::Green,
        metal_base::TextureSwizzle::Blue, metal_base::TextureSwizzle::Alpha};
    id<MTLTexture> parentMtl = metal_direct::mtlTexture(parentTexture);
    const auto parentType = static_cast<metal_base::TextureType>([parentMtl textureType]);
    const auto parentFormat = static_cast<metal_base::PixelFormat>([parentMtl pixelFormat]);
    const auto viewType = textureRecord->desc.type == core::TextureType::Cube
                              ? metal_base::TextureType::Type2D
                              : parentType;
    auto view =
        metal_direct::newTextureViewDirect(parentTexture, parentFormat, viewType,
                                           subresource.mipLevel, 1, subresource.slice, 1, swizzle);
    if (!view && textureRecord->desc.type == core::TextureType::Cube) {
      return {};
    }
    usedParentTexture = !view;
    record.texture =
        usedParentTexture ? metal_base::MtlTextureHandle(parentTexture) : std::move(view);
  }
  if (record.texture && desc.renderTarget) {
    id<MTLTexture> parentMtl = metal_direct::mtlTexture(parentTexture);
    const auto parentFormat = static_cast<metal_base::PixelFormat>([parentMtl pixelFormat]);
    const auto srgbFormat = convert::toSrgbPixelFormat(parentFormat);
    if (srgbFormat != parentFormat && ([parentMtl usage] & MTLTextureUsagePixelFormatView) != 0) {
      metal_base::TextureSwizzleChannels swizzle{
          metal_base::TextureSwizzle::Red, metal_base::TextureSwizzle::Green,
          metal_base::TextureSwizzle::Blue, metal_base::TextureSwizzle::Alpha};
      const auto parentType = static_cast<metal_base::TextureType>([parentMtl textureType]);
      const auto viewType = textureRecord->desc.type == core::TextureType::Cube
                                ? metal_base::TextureType::Type2D
                                : parentType;
      record.srgbTexture = metal_direct::newTextureViewDirect(parentTexture, srgbFormat, viewType,
                                                              subresource.mipLevel, 1,
                                                              subresource.slice, 1, swizzle);
    }
  }
  const auto handle = surfaceArena_.insert(std::move(record));
  const auto* stored = surfaceArena_.find(handle.value);
  if (residencySet_ && stored && stored->srgbTexture) {
    residencySet_->addAllocation(stored->srgbTexture.handle);
  }
  traceSurfaceAlias(handle, textureHandle, level, subresource, desc, usedParentTexture,
                    stored && stored->texture);
  return handle;
}

bool Pool::promoteMemorylessSurfaceToPrivate(metal_base::MtlDeviceRef device,
                                             const core::BackendLimits& limits, core::Handle handle,
                                             u64 retireSeqId) {
  bool promoted = false;
  surfaceArena_.update(handle.value, [&](SurfaceRecord& record) {
    if (!record.isMemoryless) {
      promoted = static_cast<bool>(record.texture);
      return;
    }
    const auto formatPolicy = convert::toFormatMetalPolicy(record.desc, limits);
    const uint32_t sc = std::max(1u, core::sampleCount(record.desc.multiSampleType));
    metal_base::TextureDesc info{};
    info.type = convert::toTextureType(core::TextureType::TwoD,
                                       record.desc.multiSampleType != core::MultiSampleType::None);
    info.pixel_format = formatPolicy.pixelFormat;
    info.width = std::max(1u, record.desc.width);
    info.height = std::max(1u, record.desc.height);
    info.depth = 1;
    info.mipmap_level_count = 1;
    info.sample_count = sc;
    info.array_length = 1;
    info.options = record.desc.shared
                       ? metal_base::ResourceOptions::StorageModePrivate
                       : static_cast<metal_base::ResourceOptions>(
                             metal_base::ResourceOptions::StorageModePrivate |
                             metal_base::ResourceOptions::HazardTrackingModeUntracked);
    info.usage = formatPolicy.usage;
    auto privTex = metal_direct::newTextureDirect(device, info);
    if (!privTex) {
      return;
    }
    metal_base::MtlTextureHandle privSrgb{};
    if (formatPolicy.supportsSrgbView) {
      metal_base::TextureSwizzleChannels swizzle{
          metal_base::TextureSwizzle::Red, metal_base::TextureSwizzle::Green,
          metal_base::TextureSwizzle::Blue, metal_base::TextureSwizzle::Alpha};
      privSrgb = metal_direct::newTextureViewDirect(
          metal_base::MtlTextureRef{privTex.handle}, formatPolicy.srgbPixelFormat,
          static_cast<metal_base::TextureType>(
              [metal_direct::mtlTexture(metal_base::MtlTextureRef{privTex.handle}) textureType]),
          0, 1, 0, 1, swizzle);
    }
    @autoreleasepool {
      [metal_direct::mtlTexture(metal_base::MtlTextureRef{privTex.handle})
          setLabel:[NSString stringWithFormat:@"pool_rt_h0x%llx_fmt%u_%ux%u_msaa%u_prom",
                                              static_cast<unsigned long long>(handle.value),
                                              static_cast<unsigned>(record.desc.format),
                                              std::max(1u, record.desc.width),
                                              std::max(1u, record.desc.height), sc]];
    }
    if (record.texture || record.srgbTexture) {
      const u64 retireSeq =
          pipeline::generated::surfacePromoteRetireSeq(retireSeqId, record.lastUsedSeqId.load());
      std::lock_guard lock(retiredTexturesMutex_);
      if (record.texture) {
        retiredTextures_.push_back(RetiredTexture{std::move(record.texture), retireSeq});
      }
      if (record.srgbTexture) {
        retiredTextures_.push_back(RetiredTexture{std::move(record.srgbTexture), retireSeq});
      }
      hasRetiredTextures_.store(true, std::memory_order_release);
    }
    record.texture = std::move(privTex);
    record.srgbTexture = std::move(privSrgb);
    record.isMemoryless = false;
    record.undefinedAspectMask.store(0x7u);
    if (residencySet_) {
      if (pipeline::generated::surfaceShouldRegisterInResidency(static_cast<bool>(record.texture),
                                                                record.isMemoryless)) {
        residencySet_->addAllocation(record.texture.handle);
      }
      if (pipeline::generated::surfaceShouldRegisterInResidency(
              static_cast<bool>(record.srgbTexture), record.isMemoryless)) {
        residencySet_->addAllocation(record.srgbTexture.handle);
      }
    }
    promoted = true;
  });
  return promoted;
}

void Pool::setSurfaceUndefinedAspectMask(core::Handle handle, std::uint8_t mask) noexcept {
  surfaceArena_.updateMetadataShared(handle.value, [mask](SurfaceRecord& record) {
    if (!record.aliasTexture && !record.desc.shared) {
      record.undefinedAspectMask.store(static_cast<std::uint8_t>(mask & 0xFu));
    }
  });
}

void Pool::updateSurfaceUndefinedAspectMask(core::Handle handle, std::uint8_t clearBits,
                                            std::uint8_t setBits) noexcept {
  const std::uint8_t effClear =
      static_cast<std::uint8_t>(clearBits | ((clearBits & 1u) != 0u ? 8u : 0u));
  surfaceArena_.updateMetadataShared(handle.value, [effClear, setBits](SurfaceRecord& record) {
    if (!record.aliasTexture && !record.desc.shared) {
      record.undefinedAspectMask.update(effClear, setBits);
    }
  });
}

bool Pool::readbackSharedTextureLevel(core::TextureHandle handle, u32 level, u32 width, u32 height,
                                      u32 depth, u32 pitch, u32 slicePitch,
                                      std::span<u8> dst) const {
  if (!handle || dst.empty() || pitch == 0) {
    return false;
  }
  core::TextureDesc desc{};
  metal_base::MtlTextureHandle textureRef{};
  bool needsStagingBlit = true;
  textureArena_.inspect(handle.value, [&](const TextureRecord& rec) {
    desc = rec.desc;
    textureRef = rec.texture;
    needsStagingBlit = rec.needsStagingBlit;
  });
  if (!textureRef || needsStagingBlit ||
      !textureUploadSubresourceValid(desc.type, desc.levels, level)) {
    return false;
  }
  const auto subresource = decodeTextureSubresource(desc, level);
  if (!subresource.valid) {
    return false;
  }
  const u32 mipWidth = std::max(1u, width);
  const u32 mipHeight = std::max(1u, height);
  const u32 mipDepth = std::max(1u, depth);
  const u32 rowCount = core::formatRowCount(desc.format, mipHeight);
  const u32 imagePitch = slicePitch != 0 ? slicePitch : pitch * rowCount;
  const std::size_t expectedBytes =
      static_cast<std::size_t>(imagePitch) * static_cast<std::size_t>(mipDepth);
  if (expectedBytes == 0 || dst.size() < expectedBytes) {
    return false;
  }
  const u32 readImagePitch = desc.type == core::TextureType::Volume ? imagePitch : 0u;
  const bool isLegacyExpanded =
      desc.format == core::Format::A4L4 || desc.format == core::Format::L6V5U5 ||
      desc.format == core::Format::X8L8V8U8 || desc.format == core::Format::CxV8U8;
  if (isLegacyExpanded) {
    auto halfBitsToFloat = [](std::uint16_t h) noexcept -> float {
      const std::uint32_t sign = (static_cast<std::uint32_t>(h & 0x8000u)) << 16u;
      std::uint32_t exp = (h >> 10u) & 0x1fu;
      std::uint32_t mant = h & 0x3ffu;
      if (exp == 0u) {
        if (mant == 0u) return std::bit_cast<float>(sign);
        exp = 127u - 14u;
        while ((mant & 0x400u) == 0u) {
          mant <<= 1u;
          --exp;
        }
        mant &= 0x3ffu;
        return std::bit_cast<float>(sign | (exp << 23u) | (mant << 13u));
      }
      if (exp == 31u) {
        return std::bit_cast<float>(sign | 0x7f800000u | (mant << 13u));
      }
      return std::bit_cast<float>(sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u));
    };
    const u32 metalBpp = desc.format == core::Format::A4L4 ? 2u : 8u;
    const u32 metalRowPitch = mipWidth * metalBpp;
    const u32 metalSlicePitch = metalRowPitch * mipHeight;
    const std::size_t metalTotal =
        static_cast<std::size_t>(metalSlicePitch) * static_cast<std::size_t>(mipDepth);
    std::vector<u8> tmp(metalTotal);
    [metal_direct::mtlTexture(metal_base::MtlTextureRef{textureRef.handle})
             getBytes:tmp.data()
          bytesPerRow:metalRowPitch
        bytesPerImage:(desc.type == core::TextureType::Volume ? metalSlicePitch : 0u)
           fromRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
          mipmapLevel:subresource.mipLevel
                slice:subresource.slice];
    for (u32 z = 0; z < mipDepth; ++z) {
      const u8* srcSlice = tmp.data() + static_cast<std::size_t>(z) * metalSlicePitch;
      u8* dstSlice = dst.data() + static_cast<std::size_t>(z) * imagePitch;
      for (u32 y = 0; y < mipHeight; ++y) {
        const u8* srcRow = srcSlice + static_cast<std::size_t>(y) * metalRowPitch;
        u8* dstRow = dstSlice + static_cast<std::size_t>(y) * pitch;
        if (desc.format == core::Format::A4L4) {
          for (u32 x = 0; x < mipWidth; ++x) {
            const u32 l4 = std::min(15u, (static_cast<u32>(srcRow[x * 2u]) + 8u) / 17u);
            const u32 a4 = std::min(15u, (static_cast<u32>(srcRow[x * 2u + 1u]) + 8u) / 17u);
            dstRow[x] = static_cast<u8>(l4 | (a4 << 4u));
          }
        } else if (desc.format == core::Format::L6V5U5) {
          for (u32 x = 0; x < mipWidth; ++x) {
            std::uint16_t h[4]{};
            std::memcpy(h, srcRow + static_cast<std::size_t>(x) * 8u, sizeof(h));
            const int u5 =
                std::clamp(static_cast<int>(std::lround(halfBitsToFloat(h[0]) * 15.0f)), -16, 15);
            const int v5 =
                std::clamp(static_cast<int>(std::lround(halfBitsToFloat(h[1]) * 15.0f)), -16, 15);
            const u32 l6 = static_cast<u32>(
                std::clamp(static_cast<int>(std::lround(halfBitsToFloat(h[2]) * 63.0f)), 0, 63));
            const std::uint16_t packed =
                static_cast<std::uint16_t>((static_cast<u32>(u5) & 0x1fu) |
                                           ((static_cast<u32>(v5) & 0x1fu) << 5u) | (l6 << 10u));
            std::memcpy(dstRow + static_cast<std::size_t>(x) * 2u, &packed, sizeof(packed));
          }
        } else if (desc.format == core::Format::X8L8V8U8) {
          for (u32 x = 0; x < mipWidth; ++x) {
            std::uint16_t h[4]{};
            std::memcpy(h, srcRow + static_cast<std::size_t>(x) * 8u, sizeof(h));
            const int u8v = std::clamp(
                static_cast<int>(std::lround(halfBitsToFloat(h[0]) * 127.0f)), -128, 127);
            const int v8v = std::clamp(
                static_cast<int>(std::lround(halfBitsToFloat(h[1]) * 127.0f)), -128, 127);
            const u8 l8v = static_cast<u8>(
                std::clamp(static_cast<int>(std::lround(halfBitsToFloat(h[2]) * 255.0f)), 0, 255));
            u8* p = dstRow + static_cast<std::size_t>(x) * 4u;
            p[0] = static_cast<u8>(static_cast<std::int8_t>(u8v));
            p[1] = static_cast<u8>(static_cast<std::int8_t>(v8v));
            p[2] = l8v;
            p[3] = 0xffu;
          }
        } else {
          for (u32 x = 0; x < mipWidth; ++x) {
            std::uint16_t h[4]{};
            std::memcpy(h, srcRow + static_cast<std::size_t>(x) * 8u, sizeof(h));
            const int u8v = std::clamp(
                static_cast<int>(std::lround(halfBitsToFloat(h[0]) * 127.0f)), -128, 127);
            const int v8v = std::clamp(
                static_cast<int>(std::lround(halfBitsToFloat(h[1]) * 127.0f)), -128, 127);
            u8* p = dstRow + static_cast<std::size_t>(x) * 2u;
            p[0] = static_cast<u8>(static_cast<std::int8_t>(u8v));
            p[1] = static_cast<u8>(static_cast<std::int8_t>(v8v));
          }
        }
      }
    }
    return true;
  }
  [metal_direct::mtlTexture(metal_base::MtlTextureRef{textureRef.handle})
           getBytes:dst.data()
        bytesPerRow:pitch
      bytesPerImage:readImagePitch
         fromRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
        mipmapLevel:subresource.mipLevel
              slice:subresource.slice];
  return true;
}

Pool::NormalizedTextureUpload Pool::normalizeTextureUploadBytes(
    core::Format format, u32 width, u32 height, u32 depth, u32 pitch, u32 slicePitch,
    std::span<const std::uint8_t> bytes, std::vector<std::uint8_t>& scratch) {
  const u32 effectiveSlicePitch =
      slicePitch != 0u ? slicePitch : pitch * core::formatRowCount(format, height);
  NormalizedTextureUpload unchanged{bytes, pitch, effectiveSlicePitch, 0u};
  if (bytes.empty()) {
    return unchanged;
  }
  auto floatToHalfBits = [](float f) noexcept -> std::uint16_t {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(f);
    const std::uint32_t sign = (bits >> 16u) & 0x8000u;
    std::int32_t exp = static_cast<std::int32_t>((bits >> 23u) & 0xffu) - 127 + 15;
    std::uint32_t mant = bits & 0x7fffffu;
    if (exp <= 0) {
      if (exp < -10) return static_cast<std::uint16_t>(sign);
      mant |= 0x800000u;
      const std::uint32_t shift = static_cast<std::uint32_t>(14 - exp);
      const std::uint32_t roundBit = (mant >> (shift - 1u)) & 1u;
      return static_cast<std::uint16_t>(sign | ((mant >> shift) + roundBit));
    }
    if (exp >= 31) {
      if (exp == 143 && mant != 0u) return static_cast<std::uint16_t>(sign | 0x7e00u);
      return static_cast<std::uint16_t>(sign | 0x7c00u);
    }
    const std::uint32_t roundBit = (mant >> 12u) & 1u;
    std::uint32_t half = sign | (static_cast<std::uint32_t>(exp) << 10u) | (mant >> 13u);
    return static_cast<std::uint16_t>(half + roundBit);
  };
  switch (format) {
    case core::Format::X8R8G8B8:
    case core::Format::X8B8G8R8: {
      const std::size_t rowBytes = static_cast<std::size_t>(pitch);
      const std::size_t imageBytes = static_cast<std::size_t>(effectiveSlicePitch);
      const std::size_t expected = imageBytes * static_cast<std::size_t>(depth);
      if (expected == 0 || bytes.size() < expected) {
        return unchanged;
      }
      scratch.assign(bytes.begin(), bytes.begin() + expected);
      for (u32 z = 0; z < depth; ++z) {
        auto* slice = scratch.data() + static_cast<std::size_t>(z) * imageBytes;
        for (u32 y = 0; y < height; ++y) {
          std::uint8_t* row = slice + static_cast<std::size_t>(y) * rowBytes;
          for (u32 x = 0; x < width; ++x) {
            row[static_cast<std::size_t>(x) * 4 + 3] = 0xffu;
          }
        }
      }
      return {scratch, pitch, effectiveSlicePitch, 0u};
    }
    case core::Format::X1R5G5B5: {
      const std::size_t rowBytes = static_cast<std::size_t>(pitch);
      const std::size_t imageBytes = static_cast<std::size_t>(effectiveSlicePitch);
      const std::size_t expected = imageBytes * static_cast<std::size_t>(depth);
      if (expected == 0 || bytes.size() < expected) {
        return unchanged;
      }
      scratch.assign(bytes.begin(), bytes.begin() + expected);
      for (u32 z = 0; z < depth; ++z) {
        auto* slice = scratch.data() + static_cast<std::size_t>(z) * imageBytes;
        for (u32 y = 0; y < height; ++y) {
          auto* row =
              reinterpret_cast<std::uint16_t*>(slice + static_cast<std::size_t>(y) * rowBytes);
          for (u32 x = 0; x < width; ++x) {
            row[x] |= 0x8000u;
          }
        }
      }
      return {scratch, pitch, effectiveSlicePitch, 0u};
    }
    case core::Format::A4L4: {
      const u32 mipW = std::max(1u, width);
      const u32 mipH = std::max(1u, height);
      const u32 mipD = std::max(1u, depth);
      const u32 dstPitch = mipW * 2u;
      const u32 dstSlicePitch = dstPitch * mipH;
      scratch.assign(static_cast<std::size_t>(dstSlicePitch) * mipD, 0u);
      for (u32 z = 0; z < mipD; ++z) {
        const std::size_t srcSliceOff = static_cast<std::size_t>(z) * effectiveSlicePitch;
        u8* dstSlice = scratch.data() + static_cast<std::size_t>(z) * dstSlicePitch;
        for (u32 y = 0; y < mipH; ++y) {
          const std::size_t srcRowOff = srcSliceOff + static_cast<std::size_t>(y) * pitch;
          u8* dstRow = dstSlice + static_cast<std::size_t>(y) * dstPitch;
          for (u32 x = 0; x < mipW; ++x) {
            if (srcRowOff + x >= bytes.size()) break;
            const u8 v = bytes[srcRowOff + x];
            dstRow[x * 2u] = static_cast<u8>((v & 0xfu) * 17u);
            dstRow[x * 2u + 1u] = static_cast<u8>(((v >> 4u) & 0xfu) * 17u);
          }
        }
      }
      return {scratch, dstPitch, dstSlicePitch, 2u};
    }
    case core::Format::L6V5U5:
    case core::Format::X8L8V8U8:
    case core::Format::CxV8U8: {
      const u32 mipW = std::max(1u, width);
      const u32 mipH = std::max(1u, height);
      const u32 mipD = std::max(1u, depth);
      const u32 srcBpp = format == core::Format::X8L8V8U8 ? 4u : 2u;
      const u32 dstPitch = mipW * 8u;
      const u32 dstSlicePitch = dstPitch * mipH;
      scratch.assign(static_cast<std::size_t>(dstSlicePitch) * mipD, 0u);
      const std::uint16_t oneHalf = floatToHalfBits(1.0f);
      for (u32 z = 0; z < mipD; ++z) {
        const std::size_t srcSliceOff = static_cast<std::size_t>(z) * effectiveSlicePitch;
        u8* dstSlice = scratch.data() + static_cast<std::size_t>(z) * dstSlicePitch;
        for (u32 y = 0; y < mipH; ++y) {
          const std::size_t srcRowOff = srcSliceOff + static_cast<std::size_t>(y) * pitch;
          u8* dstRow = dstSlice + static_cast<std::size_t>(y) * dstPitch;
          for (u32 x = 0; x < mipW; ++x) {
            const std::size_t pxOff = srcRowOff + static_cast<std::size_t>(x) * srcBpp;
            if (pxOff + srcBpp > bytes.size()) break;
            float r = 0.0f;
            float g = 0.0f;
            float b = 0.0f;
            if (format == core::Format::L6V5U5) {
              std::uint16_t v = 0u;
              std::memcpy(&v, bytes.data() + pxOff, sizeof(v));
              const int u5 = static_cast<std::int8_t>(static_cast<u8>(v << 3u)) >> 3;
              const int v5 = static_cast<std::int8_t>(static_cast<u8>((v >> 5u) << 3u)) >> 3;
              const u32 l6 = (v >> 10u) & 0x3fu;
              r = std::max(-1.0f, static_cast<float>(u5) / 15.0f);
              g = std::max(-1.0f, static_cast<float>(v5) / 15.0f);
              b = static_cast<float>(l6) / 63.0f;
            } else if (format == core::Format::X8L8V8U8) {
              r = std::max(-1.0f,
                           static_cast<float>(static_cast<std::int8_t>(bytes[pxOff])) / 127.0f);
              g = std::max(
                  -1.0f, static_cast<float>(static_cast<std::int8_t>(bytes[pxOff + 1u])) / 127.0f);
              b = static_cast<float>(bytes[pxOff + 2u]) / 255.0f;
            } else {
              r = std::max(-1.0f,
                           static_cast<float>(static_cast<std::int8_t>(bytes[pxOff])) / 127.0f);
              g = std::max(
                  -1.0f, static_cast<float>(static_cast<std::int8_t>(bytes[pxOff + 1u])) / 127.0f);
              b = std::sqrt(std::max(0.0f, 1.0f - r * r - g * g));
            }
            const std::uint16_t outPx[4]{floatToHalfBits(r), floatToHalfBits(g), floatToHalfBits(b),
                                         oneHalf};
            std::memcpy(dstRow + static_cast<std::size_t>(x) * 8u, outPx, sizeof(outPx));
          }
        }
      }
      return {scratch, dstPitch, dstSlicePitch, 8u};
    }
    default:
      return unchanged;
  }
}

Pool::InlineTextureUploadTarget Pool::inspectTextureForInlineUpload(core::TextureHandle handle,
                                                                    u32 level) const {
  InlineTextureUploadTarget out{};
  textureArena_.inspect(handle.value, [&](const TextureRecord& rec) {
    out.destinationPresent = true;
    out.physicalBackingPresent = static_cast<bool>(rec.texture);
    out.desc = rec.desc;
    out.texture = rec.texture;
    out.lastUsedSeqId = rec.lastUsedSeqId;
    out.needsStagingBlit = rec.needsStagingBlit;
    out.isHeapBacked = rec.isHeapBacked;
    out.heap = rec.heap;
  });
  if (!out.destinationPresent || !out.physicalBackingPresent) {
    return out;
  }
  out.subresourceValid = textureUploadSubresourceValid(out.desc.type, out.desc.levels, level);
  if (!out.subresourceValid) {
    return out;
  }
  const auto subresource = decodeTextureSubresource(out.desc, level);
  if (!subresource.valid) {
    out.subresourceValid = false;
    return out;
  }
  out.mipLevel = subresource.mipLevel;
  out.slice = subresource.slice;
  return out;
}

Pool::TextureUploadStageResult Pool::stageTextureUploadWithOutcome(
    metal_base::MtlDeviceRef device, core::TextureHandle handle, u32 level, u32 width, u32 height,
    u32 depth, u32 pitch, u32 slicePitch, const std::uint8_t* bytes, std::size_t byteCount,
    bool forceStagingBlit) {
  TextureUploadStageResult result{};
  core::TextureDesc desc{};
  metal_base::MtlTextureHandle textureRef{};
  bool needsStagingBlit = false;
  bool isHeapBacked = false;
  metal_base::MtlHeapRef heap{};
  textureArena_.inspect(handle.value, [&](const TextureRecord& rec) {
    result.destinationPresent = true;
    result.physicalBackingPresent = static_cast<bool>(rec.texture);
    desc = rec.desc;
    textureRef = rec.texture;
    needsStagingBlit = rec.needsStagingBlit;
    isHeapBacked = rec.isHeapBacked;
    heap = rec.heap;
  });
  result.stagingRequired = needsStagingBlit || forceStagingBlit;
  result.subresourceValid =
      result.destinationPresent && textureUploadSubresourceValid(desc.type, desc.levels, level);
  if (!result.destinationPresent || !result.physicalBackingPresent || !result.subresourceValid ||
      byteCount == 0) {
    return result;
  }

  thread_local std::vector<u8> tlsScratch;
  const auto normalized = normalizeTextureUploadBytes(desc.format, width, height, depth, pitch,
                                                      slicePitch, {bytes, byteCount}, tlsScratch);

  const auto subresource = decodeTextureSubresource(desc, level);
  if (!subresource.valid) {
    result.subresourceValid = false;
    return result;
  }
  metal_base::MtlTextureRef texture{textureRef.handle};
  const u32 mipLevel = subresource.mipLevel;
  const u32 slice = subresource.slice;
  const u32 mipWidth = std::max(1u, width);
  const u32 mipHeight = std::max(1u, height);
  const u32 mipDepth = std::max(1u, depth);
  const u32 uploadRowPitch = normalized.rowPitch;
  const u32 imagePitch = normalized.slicePitch;
  const u32 uploadImagePitch = desc.type == core::TextureType::Volume ? imagePitch : 0u;

  if (!needsStagingBlit && !forceStagingBlit) {
    [metal_direct::mtlTexture(texture)
        replaceRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
          mipmapLevel:mipLevel
                slice:slice
            withBytes:normalized.bytes.data()
          bytesPerRow:uploadRowPitch
        bytesPerImage:uploadImagePitch];
    return result;
  }

  id<MTLTexture> destMtlTex = metal_direct::mtlTexture(texture);
  StagingCopy out;
  out.destTexture = textureRef;
  out.destHandle = handle;
  // TLA+: ResourceLifetime!StageInitializerUpload / NoUseAfterFree.
  // The initializer upload is outside the chunk seqId timeline, so its
  // retained destination is the production owner represented by
  // initializerState = "Pending" in the model.
  DXMT9_ASSERT(lifetime::pendingInitializerReferenceSafe(true, out.destTexture.handle != 0));
  out.mipLevel = mipLevel;
  out.slice = slice;
  out.width = mipWidth;
  out.height = mipHeight;
  out.depth = mipDepth;
  out.destIsHeapBacked = isHeapBacked;
  out.destHeap = heap;

  // Prefer zero-swizzle UMA StorageModeShared MTLBuffer staging + GPU
  // copyFromBuffer:toTexture: for all non-depth-stencil formats (eliminating
  // transient MTLTexture allocation and CPU replaceRegion layout swizzling).
  const auto dstFmt = static_cast<metal_base::PixelFormat>([destMtlTex pixelFormat]);
  const bool isDepthOrStencil = dstFmt == metal_base::PixelFormat::Depth16Unorm ||
                                dstFmt == metal_base::PixelFormat::Depth32Float ||
                                dstFmt == metal_base::PixelFormat::Stencil8 ||
                                dstFmt == metal_base::PixelFormat::Depth24Unorm_Stencil8 ||
                                dstFmt == metal_base::PixelFormat::Depth32Float_Stencil8 ||
                                dstFmt == metal_base::PixelFormat::X24_Stencil8 ||
                                dstFmt == metal_base::PixelFormat::X32_Stencil8;
  const bool canUseUmaBufferStaging = !isDepthOrStencil && uploadRowPitch != 0u;
  if (canUseUmaBufferStaging) {
    const std::size_t rowCount = core::formatRowCount(desc.format, mipHeight);
    const std::size_t requiredBytes = (desc.type == core::TextureType::Volume)
                                          ? static_cast<std::size_t>(imagePitch) * mipDepth
                                          : static_cast<std::size_t>(uploadRowPitch) * rowCount;
    const std::size_t allocBytes = std::max(requiredBytes, normalized.bytes.size());
    void* bufPtr = nullptr;
    auto stagingBuf = metal_direct::newBufferDirect(
        device, allocBytes, MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked,
        &bufPtr);
    if (stagingBuf && bufPtr) {
      perf::countMetalBuffer(allocBytes);
      const std::size_t copyBytes = std::min(normalized.bytes.size(), allocBytes);
      if (copyBytes != 0u) {
        std::memcpy(bufPtr, normalized.bytes.data(), copyBytes);
      }
      if (copyBytes < allocBytes) {
        std::memset(static_cast<std::uint8_t*>(bufPtr) + copyBytes, 0, allocBytes - copyBytes);
      }
      out.stagingBuffer = std::move(stagingBuf);
      out.stagingBytesPerRow = uploadRowPitch;
      out.stagingBytesPerImage = uploadImagePitch;
      result.staging = std::move(out);
      return result;
    }
  }

  metal_base::TextureDesc stagingInfo{};
  stagingInfo.type = desc.type == core::TextureType::Volume ? metal_base::TextureType::Type3D
                                                            : metal_base::TextureType::Type2D;
  stagingInfo.pixel_format = static_cast<metal_base::PixelFormat>([destMtlTex pixelFormat]);
  stagingInfo.width = mipWidth;
  stagingInfo.height = mipHeight;
  stagingInfo.depth = mipDepth;
  stagingInfo.mipmap_level_count = 1;
  stagingInfo.sample_count = 1;
  stagingInfo.array_length = 1;
  stagingInfo.options = static_cast<metal_base::ResourceOptions>(
      metal_base::ResourceOptions::StorageModeShared |
      metal_base::ResourceOptions::HazardTrackingModeUntracked);
  stagingInfo.usage = metal_base::TextureUsage::ShaderRead;
  auto stagingTexture = metal_direct::newTextureDirect(device, stagingInfo);
  if (!stagingTexture) {
    return result;
  }
  id<MTLTexture> stagingMtlTex =
      metal_direct::mtlTexture(metal_base::MtlTextureRef{stagingTexture.handle});
  if (dxmt9::util::shouldLog(dxmt9::util::LogLevel::Debug)) {
    @autoreleasepool {
      [stagingMtlTex
          setLabel:[NSString stringWithFormat:@"pool_staging_h0x%llx_l%u_%ux%u",
                                              static_cast<unsigned long long>(textureRef.handle),
                                              mipLevel, mipWidth, mipHeight]];
    }
  }
  {
    [stagingMtlTex replaceRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
                     mipmapLevel:0
                           slice:0
                       withBytes:normalized.bytes.data()
                     bytesPerRow:uploadRowPitch
                   bytesPerImage:uploadImagePitch];
  }
  out.stagingTexture = std::move(stagingTexture);
  result.staging = std::move(out);
  return result;
}

void Pool::uploadSurface(core::SurfaceHandle handle, const void* data, u32 rowPitch,
                         std::size_t byteSize) {
  if (!handle || !data || byteSize == 0u || rowPitch == 0u) {
    return;
  }
  core::SurfaceDesc desc{};
  metal_base::MtlTextureHandle plane0{};
  metal_base::MtlTextureHandle plane1{};
  metal_base::MtlTextureHandle plane2{};
  const bool found = surfaceArena_.inspect(handle.value, [&](const SurfaceRecord& record) {
    desc = record.desc;
    plane0 = record.texture;
    plane1 = record.planeTexture1;
    plane2 = record.planeTexture2;
  });
  if (!found || !plane0) {
    return;
  }
  const auto* src = static_cast<const std::uint8_t*>(data);
  const std::uint32_t w = std::max(1u, desc.width);
  const std::uint32_t h = std::max(1u, desc.height);
  if (desc.format == core::Format::YV12) {
    const std::size_t yBytes = static_cast<std::size_t>(rowPitch) * h;
    const std::uint32_t cW = std::max(1u, (w + 1u) / 2u);
    const std::uint32_t cH = std::max(1u, (h + 1u) / 2u);
    const std::uint32_t cPitch = rowPitch / 2u;
    const std::size_t cBytes = static_cast<std::size_t>(cPitch) * cH;
    if (byteSize < yBytes + 2u * cBytes || cPitch < cW) {
      return;
    }
    id<MTLTexture> yTex = metal_direct::mtlTexture(metal_base::MtlTextureRef{plane0.handle});
    if ([yTex storageMode] == MTLStorageModeShared) {
      [yTex replaceRegion:MTLRegionMake2D(0, 0, w, h)
              mipmapLevel:0
                withBytes:src
              bytesPerRow:rowPitch];
    }
    if (plane1) {
      id<MTLTexture> vTex = metal_direct::mtlTexture(metal_base::MtlTextureRef{plane1.handle});
      if ([vTex storageMode] == MTLStorageModeShared) {
        [vTex replaceRegion:MTLRegionMake2D(0, 0, cW, cH)
                mipmapLevel:0
                  withBytes:src + yBytes
                bytesPerRow:cPitch];
      }
    }
    if (plane2) {
      id<MTLTexture> uTex = metal_direct::mtlTexture(metal_base::MtlTextureRef{plane2.handle});
      if ([uTex storageMode] == MTLStorageModeShared) {
        [uTex replaceRegion:MTLRegionMake2D(0, 0, cW, cH)
                mipmapLevel:0
                  withBytes:src + yBytes + cBytes
                bytesPerRow:cPitch];
      }
    }
    return;
  }
  if (desc.format == core::Format::NV12) {
    const std::size_t yBytes = static_cast<std::size_t>(rowPitch) * h;
    const std::uint32_t cW = std::max(1u, (w + 1u) / 2u);
    const std::uint32_t cH = std::max(1u, (h + 1u) / 2u);
    const std::size_t uvBytes = static_cast<std::size_t>(rowPitch) * cH;
    if (byteSize < yBytes + uvBytes || rowPitch < cW * 2u) {
      return;
    }
    id<MTLTexture> yTex = metal_direct::mtlTexture(metal_base::MtlTextureRef{plane0.handle});
    if ([yTex storageMode] == MTLStorageModeShared) {
      [yTex replaceRegion:MTLRegionMake2D(0, 0, w, h)
              mipmapLevel:0
                withBytes:src
              bytesPerRow:rowPitch];
    }
    if (plane1) {
      id<MTLTexture> uvTex = metal_direct::mtlTexture(metal_base::MtlTextureRef{plane1.handle});
      if ([uvTex storageMode] == MTLStorageModeShared) {
        [uvTex replaceRegion:MTLRegionMake2D(0, 0, cW, cH)
                 mipmapLevel:0
                   withBytes:src + yBytes
                 bytesPerRow:rowPitch];
      }
    }
    return;
  }
  if (core::isPackedYuvFormat(desc.format)) {
    const std::uint32_t packedW = std::max(1u, (w + 1u) / 2u);
    if (byteSize < static_cast<std::size_t>(rowPitch) * h || rowPitch < packedW * 4u) {
      return;
    }
    id<MTLTexture> tex = metal_direct::mtlTexture(metal_base::MtlTextureRef{plane0.handle});
    if ([tex storageMode] == MTLStorageModeShared) {
      [tex replaceRegion:MTLRegionMake2D(0, 0, packedW, h)
             mipmapLevel:0
               withBytes:src
             bytesPerRow:rowPitch];
    }
    return;
  }
  id<MTLTexture> tex = metal_direct::mtlTexture(metal_base::MtlTextureRef{plane0.handle});
  const std::uint32_t rows = std::max(1u, core::formatRowCount(desc.format, h));
  if ([tex storageMode] == MTLStorageModeShared &&
      byteSize >= static_cast<std::size_t>(rowPitch) * rows) {
    thread_local std::vector<u8> tlsSurfScratch;
    const auto normalized =
        normalizeTextureUploadBytes(desc.format, w, h, 1u, rowPitch, static_cast<u32>(byteSize),
                                    {src, byteSize}, tlsSurfScratch);
    [tex replaceRegion:MTLRegionMake2D(0, 0, w, h)
           mipmapLevel:0
             withBytes:normalized.bytes.data()
           bytesPerRow:normalized.rowPitch];
    updateSurfaceUndefinedAspectMask(handle, 1u, 0u);
  }
}

void Pool::markTextureUse(core::Handle handle, u64 seqId) {
  if (!handle) return;
  textureArena_.updateMetadataShared(
      handle.value, [seqId](TextureRecord& rec) { rec.lastUsedSeqId.stampUpper(seqId); });
}

void Pool::addTextureDirtyBox(core::Handle handle, u32 slice, u32 level, bool hasBox, u32 left,
                              u32 top, u32 front, u32 right, u32 bottom, u32 back) noexcept {
  if (!handle) return;
  textureArena_.inspect(handle.value, [&](const TextureRecord& rec) {
    if (!rec.dirtyTracker) return;
    const u32 mipW = std::max(1u, rec.desc.width >> std::min(level, 31u));
    const u32 mipH = std::max(1u, rec.desc.height >> std::min(level, 31u));
    const u32 mipD = std::max(1u, rec.desc.depth >> std::min(level, 31u));
    rec.dirtyTracker->mark(slice, level, mipW, mipH, mipD, hasBox, left, top, front, right, bottom,
                           back);
  });
}

bool Pool::takeTextureDirtySnapshot(core::Handle handle, TextureDirtySnapshot& out) noexcept {
  if (!handle) return false;
  bool captured = false;
  textureArena_.inspect(handle.value, [&](const TextureRecord& rec) {
    if (!rec.dirtyTracker) return;
    try {
      std::lock_guard lock(rec.dirtyTracker->mutex);
      out.allDirty = rec.dirtyTracker->allDirty;
      out.slices = rec.dirtyTracker->slices;
      out.levels = rec.dirtyTracker->levels;
      out.subresources = rec.dirtyTracker->subresources;
      rec.dirtyTracker->allDirty = false;
      for (auto& d : rec.dirtyTracker->subresources)
        d.clear();
      captured = true;
    } catch (...) {
      captured = false;
    }
  });
  return captured;
}

void Pool::mergeTextureDirtySnapshot(core::Handle handle,
                                     const TextureDirtySnapshot& snap) noexcept {
  if (!handle) return;
  textureArena_.inspect(handle.value, [&](const TextureRecord& rec) {
    if (!rec.dirtyTracker) return;
    std::lock_guard lock(rec.dirtyTracker->mutex);
    if (snap.allDirty) {
      rec.dirtyTracker->allDirty = true;
      return;
    }
    const u32 slices = std::min(snap.slices, rec.dirtyTracker->slices);
    const u32 levels = std::min(snap.levels, rec.dirtyTracker->levels);
    for (u32 s = 0u; s < slices; ++s) {
      for (u32 l = 0u; l < levels; ++l) {
        const std::size_t srcIdx = static_cast<std::size_t>(s) * snap.levels + l;
        if (srcIdx >= snap.subresources.size()) continue;
        const u32 mipW = std::max(1u, rec.desc.width >> std::min(l, 31u));
        const u32 mipH = std::max(1u, rec.desc.height >> std::min(l, 31u));
        const u32 mipD = std::max(1u, rec.desc.depth >> std::min(l, 31u));
        for (const auto& b : snap.subresources[srcIdx].boxes) {
          if (!b.dirty) continue;
          rec.dirtyTracker->markLocked(s, l, mipW, mipH, mipD, true, b.left, b.top, b.front,
                                       b.right, b.bottom, b.back);
        }
      }
    }
  });
}

void Pool::markSurfaceUse(core::Handle handle, u64 seqId) {
  if (!handle) return;
  core::Handle aliasTex{};
  surfaceArena_.updateMetadataShared(handle.value, [seqId, &aliasTex](SurfaceRecord& rec) {
    rec.lastUsedSeqId.stampUpper(seqId);
    aliasTex = rec.aliasTexture;
  });
  if (aliasTex) {
    markTextureUse(aliasTex, seqId);
  }
}

u64 Pool::textureLastUsedSeqId(core::Handle handle) const noexcept {
  if (!handle) return 0;
  u64 seq = 0;
  textureArena_.inspect(handle.value,
                        [&seq](const TextureRecord& rec) { seq = rec.lastUsedSeqId; });
  return seq;
}

u64 Pool::surfaceLastUsedSeqId(core::Handle handle) const noexcept {
  if (!handle) return 0;
  u64 seq = 0;
  core::Handle aliasTex{};
  surfaceArena_.inspect(handle.value, [&seq, &aliasTex](const SurfaceRecord& rec) {
    seq = rec.lastUsedSeqId;
    aliasTex = rec.aliasTexture;
  });
  return aliasTex ? std::max(seq, textureLastUsedSeqId(aliasTex)) : seq;
}

void Pool::markTextureUsesBatch(std::span<const core::Handle> handles, u64 seqId) {
  textureArena_.updateManyMetadataShared(
      handles, [seqId](TextureRecord& rec) { rec.lastUsedSeqId.stampUpper(seqId); });
}

void Pool::markSurfaceUsesBatch(std::span<const core::Handle> handles, u64 seqId) {
  if (handles.empty()) {
    return;
  }
  std::array<core::Handle, 64> stackAliases{};
  std::size_t stackCount = 0u;
  std::vector<core::Handle> overflowAliases;
  surfaceArena_.updateManyMetadataShared(
      handles, [seqId, &stackAliases, &stackCount, &overflowAliases](SurfaceRecord& rec) {
        rec.lastUsedSeqId.stampUpper(seqId);
        if (rec.aliasTexture) {
          if (stackCount < stackAliases.size()) {
            stackAliases[stackCount++] = rec.aliasTexture;
          } else {
            overflowAliases.push_back(rec.aliasTexture);
          }
        }
      });
  if (stackCount != 0u) {
    markTextureUsesBatch({stackAliases.data(), stackCount}, seqId);
  }
  if (!overflowAliases.empty()) {
    markTextureUsesBatch(overflowAliases, seqId);
  }
}

bool Pool::expandPalettizedTextureLevelOnGpu(metal_base::MtlDeviceRef device, void* rawCommandQueue,
                                             metal_base::MtlTextureRef dstTexture,
                                             std::uint32_t level, std::uint32_t slice,
                                             std::uint32_t width, std::uint32_t height,
                                             std::uint32_t depth, bool isA8P8,
                                             std::span<const std::uint8_t> indices,
                                             std::span<const std::uint32_t, 256> paletteArgb) {
  if (!device || !rawCommandQueue || !dstTexture || width == 0u || height == 0u || depth == 0u) {
    return false;
  }
  const std::size_t bpp = isA8P8 ? 2u : 1u;
  const std::size_t expectedBytes = static_cast<std::size_t>(width) * height * depth * bpp;
  if (indices.size() < expectedBytes) {
    return false;
  }
  @autoreleasepool {
    id<MTLDevice> dev = metal_direct::mtlDevice(device);
    id<MTLCommandQueue> q = metal_direct::objcCast<id<MTLCommandQueue>>(rawCommandQueue);
    id<MTLTexture> rawDst = metal_direct::mtlTexture(dstTexture);
    if (!dev || !q || !rawDst || (rawDst.usage & MTLTextureUsageShaderWrite) == 0u) {
      return false;
    }
    const MTLTextureType ttype = rawDst.textureType;
    const bool is3d = (ttype == MTLTextureType3D);
    const bool isSliced = (ttype == MTLTextureType2DArray || ttype == MTLTextureTypeCube ||
                           ttype == MTLTextureTypeCubeArray);
    metal_direct::ScopedObjC<id<MTLTexture>> ownedDstView;
    const bool needView = !is3d && !(level == 0u && slice == 0u && !isSliced);
    if (needView) {
      ownedDstView = metal_direct::adoptObjC([rawDst
          newTextureViewWithPixelFormat:rawDst.pixelFormat
                            textureType:MTLTextureType2D
                                 levels:NSMakeRange(level, 1u)
                                 slices:NSMakeRange(isSliced ? slice : 0u, 1u)]);
    }
    id<MTLTexture> dstView = needView ? ownedDstView.get() : rawDst;
    if (!dstView) {
      return false;
    }
    static std::mutex sP8Mutex;
    static std::unordered_map<std::uintptr_t, metal_direct::ScopedObjC<id<MTLComputePipelineState>>>
        sP8Pso2d;
    static std::unordered_map<std::uintptr_t, metal_direct::ScopedObjC<id<MTLComputePipelineState>>>
        sP8Pso3d;
    id<MTLComputePipelineState> pso = nil;
    {
      std::lock_guard lock(sP8Mutex);
      auto& cache = is3d ? sP8Pso3d : sP8Pso2d;
      const auto key = reinterpret_cast<std::uintptr_t>(metal_direct::objcRawPtr(dev));
      if (auto it = cache.find(key); it != cache.end()) {
        pso = it->second.get();
      } else {
        NSString* src = @R"(
          #include <metal_stdlib>
          using namespace metal;
          struct P8ExpandParams {
            uint width;
            uint height;
            uint depth;
            uint isA8P8;
          };
          static inline float4 dxmt9_p8_eval(uint gidX, uint gidY, uint gidZ,
                                             device const uchar* indices,
                                             constant uint* palette,
                                             constant P8ExpandParams& p) {
            const uint texel = (gidZ * p.height + gidY) * p.width + gidX;
            const uint bpp = p.isA8P8 != 0u ? 2u : 1u;
            const uint off = texel * bpp;
            const uint idx = uint(indices[off]);
            const uint argb = palette[idx];
            const float b = float(argb & 0xffu) * (1.0f / 255.0f);
            const float g = float((argb >> 8u) & 0xffu) * (1.0f / 255.0f);
            const float r = float((argb >> 16u) & 0xffu) * (1.0f / 255.0f);
            const uint aByte = p.isA8P8 != 0u ? uint(indices[off + 1u]) : ((argb >> 24u) & 0xffu);
            const float a = float(aByte) * (1.0f / 255.0f);
            return float4(r, g, b, a);
          }
          kernel void dxmt9_p8_expand_2d(device const uchar* indices [[buffer(0)]],
                                         constant uint* palette [[buffer(1)]],
                                         constant P8ExpandParams& p [[buffer(2)]],
                                         texture2d<float, access::write> dst [[texture(0)]],
                                         uint2 gid [[thread_position_in_grid]]) {
            if (gid.x >= p.width || gid.y >= p.height) return;
            dst.write(dxmt9_p8_eval(gid.x, gid.y, 0u, indices, palette, p), gid);
          }
          kernel void dxmt9_p8_expand_3d(device const uchar* indices [[buffer(0)]],
                                         constant uint* palette [[buffer(1)]],
                                         constant P8ExpandParams& p [[buffer(2)]],
                                         texture3d<float, access::write> dst [[texture(0)]],
                                         uint3 gid [[thread_position_in_grid]]) {
            if (gid.x >= p.width || gid.y >= p.height || gid.z >= p.depth) return;
            dst.write(dxmt9_p8_eval(gid.x, gid.y, gid.z, indices, palette, p), gid);
          }
        )";
        NSError* err = nil;
        auto lib = metal_direct::adoptObjC([dev newLibraryWithSource:src options:nil error:&err]);
        if (!lib) {
          return false;
        }
        auto fn = metal_direct::adoptObjC(
            [lib.get() newFunctionWithName:is3d ? @"dxmt9_p8_expand_3d" : @"dxmt9_p8_expand_2d"]);
        if (!fn) {
          return false;
        }
        auto ownedPso = metal_direct::adoptObjC([dev newComputePipelineStateWithFunction:fn.get()
                                                                                   error:&err]);
        if (!ownedPso) {
          return false;
        }
        pso = ownedPso.get();
        cache.emplace(key, std::move(ownedPso));
      }
    }
    auto idxBuf = metal_direct::adoptObjC([dev newBufferWithBytes:indices.data()
                                                           length:expectedBytes
                                                          options:MTLResourceStorageModeShared]);
    auto palBuf = metal_direct::adoptObjC([dev newBufferWithBytes:paletteArgb.data()
                                                           length:256u * sizeof(std::uint32_t)
                                                          options:MTLResourceStorageModeShared]);
    if (!idxBuf || !palBuf) {
      return false;
    }
    struct P8ExpandParams {
      std::uint32_t width;
      std::uint32_t height;
      std::uint32_t depth;
      std::uint32_t isA8P8;
    } params{width, height, is3d ? depth : 1u, isA8P8 ? 1u : 0u};
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    if (!cb || !enc) {
      return false;
    }
    [enc setComputePipelineState:pso];
    [enc setBuffer:idxBuf.get() offset:0u atIndex:0u];
    [enc setBuffer:palBuf.get() offset:0u atIndex:1u];
    [enc setBytes:&params length:sizeof(params) atIndex:2u];
    [enc setTexture:dstView atIndex:0u];
    const MTLSize grid = MTLSizeMake(width, height, is3d ? depth : 1u);
    const MTLSize tg =
        MTLSizeMake(std::min<NSUInteger>(width, 8u), std::min<NSUInteger>(height, 8u),
                    is3d ? std::min<NSUInteger>(depth, 4u) : 1u);
    [enc dispatchThreads:grid threadsPerThreadgroup:tg];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    return cb.status == MTLCommandBufferStatusCompleted;
  }
}

}  // namespace dxmt9::resources
