#pragma once

// Unix/Objective-C++ direct Metal helpers used by Darwin-only .mm backend files.
// Never include from headers reachable by Windows PE targets (src/d3d9/).

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <objc/message.h>

#include "../winemetal/Metal.hpp"

namespace dxmt9::metal4 {
bool metal4Requested() noexcept;
}  // namespace dxmt9::metal4

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <dispatch/dispatch.h>

#ifndef DXMT9_UNSAFE_UNRETAINED
#if __has_feature(objc_arc)
#define DXMT9_UNSAFE_UNRETAINED __unsafe_unretained
#else
#define DXMT9_UNSAFE_UNRETAINED
#endif
#endif

namespace dxmt9::metal_direct {

inline id<MTLDevice> mtlDevice(WMT::Device d) noexcept {
  return (__bridge id<MTLDevice>)(void*)d.handle;
}

inline id<MTLCommandQueue> mtlCommandQueue(WMT::CommandQueue q) noexcept {
  return (__bridge id<MTLCommandQueue>)(void*)q.handle;
}

inline id<MTLCommandBuffer> mtlCommandBuffer(WMT::CommandBuffer cb) noexcept {
  return (__bridge id<MTLCommandBuffer>)(void*)cb.handle;
}

inline id<MTLBuffer> mtlBuffer(WMT::Buffer b) noexcept {
  return (__bridge id<MTLBuffer>)(void*)b.handle;
}

inline id<MTLTexture> mtlTexture(WMT::Texture t) noexcept {
  return (__bridge id<MTLTexture>)(void*)t.handle;
}

inline id<MTLSamplerState> mtlSampler(WMT::SamplerState s) noexcept {
  return (__bridge id<MTLSamplerState>)(void*)s.handle;
}

inline id<MTLHeap> mtlHeap(WMT::Heap h) noexcept {
  return (__bridge id<MTLHeap>)(void*)h.handle;
}

inline id<MTLEvent> mtlEvent(obj_handle_t h) noexcept {
  return (__bridge id<MTLEvent>)(void*)h;
}

inline id<MTLRenderCommandEncoder> mtlRenderEncoder(
    WMT::RenderCommandEncoder enc) noexcept {
  return (__bridge id<MTLRenderCommandEncoder>)(void*)enc.handle;
}

inline id<MTLBlitCommandEncoder> mtlBlitEncoder(
    WMT::BlitCommandEncoder enc) noexcept {
  return (__bridge id<MTLBlitCommandEncoder>)(void*)enc.handle;
}

inline id<MTLRenderPipelineState> mtlRenderPipeline(
    WMT::RenderPipelineState pso) noexcept {
  return (__bridge id<MTLRenderPipelineState>)(void*)pso.handle;
}

inline id<MTLDepthStencilState> mtlDepthStencil(
    WMT::DepthStencilState dss) noexcept {
  return (__bridge id<MTLDepthStencilState>)(void*)dss.handle;
}

inline id<MTLLibrary> mtlLibrary(WMT::Library lib) noexcept {
  return (__bridge id<MTLLibrary>)(void*)lib.handle;
}

inline id<MTLFunction> mtlFunction(WMT::Function fn) noexcept {
  return (__bridge id<MTLFunction>)(void*)fn.handle;
}

inline id<MTLBinaryArchive> mtlBinaryArchive(WMT::BinaryArchive arch) noexcept {
  return (__bridge id<MTLBinaryArchive>)(void*)arch.handle;
}

inline id<MTLSharedEvent> mtlSharedEvent(WMT::SharedEvent ev) noexcept {
  return (__bridge id<MTLSharedEvent>)(void*)ev.handle;
}

inline id<MTLResidencySet> mtlResidencySet(WMT::ResidencySet set) noexcept {
  return (__bridge id<MTLResidencySet>)(void*)set.handle;
}

inline CAMetalLayer* mtlLayer(WMT::MetalLayer layer) noexcept {
  return (__bridge CAMetalLayer*)(void*)layer.handle;
}

inline id<CAMetalDrawable> mtlDrawable(WMT::MetalDrawable drawable) noexcept {
  return (__bridge id<CAMetalDrawable>)(void*)drawable.handle;
}

inline std::uint64_t bufferGpuAddress(WMT::Buffer b) noexcept {
  return b.handle ? static_cast<std::uint64_t>([mtlBuffer(b) gpuAddress]) : 0u;
}

inline std::uint64_t textureGpuResourceId(WMT::Texture t) noexcept {
  return t.handle ? static_cast<std::uint64_t>([mtlTexture(t) gpuResourceID]._impl) : 0u;
}

inline std::uint64_t samplerGpuResourceId(WMT::SamplerState s) noexcept {
  return s.handle ? static_cast<std::uint64_t>([mtlSampler(s) gpuResourceID]._impl) : 0u;
}

template <typename WmtType, typename ObjCType>
inline WMT::Reference<WmtType> adoptAutoreleasedRetained(ObjCType obj) noexcept {
  if (!obj) {
    return WMT::Reference<WmtType>{};
  }
  return WMT::Reference<WmtType>(static_cast<obj_handle_t>(
      reinterpret_cast<std::uintptr_t>((__bridge void*)[obj retain])));
}

template <typename WmtType, typename ObjCType>
inline WMT::Reference<WmtType> adoptNewRetained(ObjCType obj) noexcept {
  if (!obj) {
    return WMT::Reference<WmtType>{};
  }
  return WMT::Reference<WmtType>(static_cast<obj_handle_t>(
      reinterpret_cast<std::uintptr_t>((__bridge void*)obj)));
}

inline void blitUseHeap(id<MTLBlitCommandEncoder> enc, id<MTLHeap> heap) noexcept {
  if (!enc || !heap) return;
  if ([enc respondsToSelector:@selector(useHeap:)]) {
    const auto fn = reinterpret_cast<void (*)(id, SEL, id)>(objc_msgSend);
    fn(enc, @selector(useHeap:), heap);
  }
}

// Writes Metal 3 tier-2 Direct Argument Buffer slots using direct ObjC calls
// (`gpuAddress` / `gpuResourceID`), bypassing cross-DSO WMT C thunks.
struct DirectArgbufWriterObjC {
  std::uint8_t* base = nullptr;

  explicit DirectArgbufWriterObjC(void* contents) noexcept
      : base(static_cast<std::uint8_t*>(contents)) {}

  void writeSlot(std::uint32_t slotIndex, std::uint64_t value) const noexcept {
    if (!base) return;
    std::memcpy(base + static_cast<std::size_t>(slotIndex) * sizeof(std::uint64_t),
                &value, sizeof(value));
  }

  void writeBuffer(std::uint32_t slotIndex, WMT::Buffer buffer,
                   std::uint64_t offset = 0) const noexcept {
    if (!buffer.handle) {
      writeSlot(slotIndex, 0u);
      return;
    }
    const std::uint64_t addr =
        static_cast<std::uint64_t>([mtlBuffer(buffer) gpuAddress]) + offset;
    writeSlot(slotIndex, addr);
  }

  void writeTexture(std::uint32_t slotIndex, WMT::Texture texture) const noexcept {
    if (!texture.handle) {
      writeSlot(slotIndex, 0u);
      return;
    }
    writeSlot(slotIndex, static_cast<std::uint64_t>(
                             [mtlTexture(texture) gpuResourceID]._impl));
  }

  void writeSampler(std::uint32_t slotIndex,
                    WMT::SamplerState sampler) const noexcept {
    if (!sampler.handle) {
      writeSlot(slotIndex, 0u);
      return;
    }
    writeSlot(slotIndex, static_cast<std::uint64_t>(
                             [mtlSampler(sampler) gpuResourceID]._impl));
  }
};

inline MTLPixelFormat toMtlPixelFormat(enum WMTPixelFormat format) noexcept {
  return static_cast<MTLPixelFormat>(format & ~WMTPixelFormatCustomSwizzle);
}

inline MTLTextureDescriptor* newMtlTextureDescriptor(
    const WMTTextureInfo& info) noexcept {
  MTLTextureDescriptor* desc = [[MTLTextureDescriptor alloc] init];
  if (!desc) {
    return nil;
  }
  desc.textureType = static_cast<MTLTextureType>(info.type);
  desc.pixelFormat = toMtlPixelFormat(info.pixel_format);
  desc.width = info.width;
  desc.height = info.height;
  desc.depth = info.depth;
  desc.arrayLength = info.array_length;
  desc.mipmapLevelCount = info.mipmap_level_count;
  desc.sampleCount = info.sample_count;
  desc.usage = static_cast<MTLTextureUsage>(info.usage);
  desc.resourceOptions = static_cast<MTLResourceOptions>(info.options);
  return desc;
}

inline WMT::Reference<WMT::Buffer> newBufferDirect(
    WMT::Device device,
    std::size_t length,
    MTLResourceOptions options,
    void** outContents = nullptr) noexcept {
  if (!device) {
    if (outContents) *outContents = nullptr;
    return {};
  }
  id<MTLBuffer> buf = [mtlDevice(device)
      newBufferWithLength:static_cast<NSUInteger>(length)
                  options:options];
  if (!buf) {
    if (outContents) *outContents = nullptr;
    return {};
  }
  if (outContents) {
    *outContents = ([buf storageMode] == MTLStorageModePrivate) ? nullptr : [buf contents];
  }
  return adoptNewRetained<WMT::Buffer>(buf);
}

inline WMT::Reference<WMT::Buffer> newBufferWithBytesDirect(
    WMT::Device device,
    const void* bytes,
    std::size_t length,
    MTLResourceOptions options) noexcept {
  if (!device || !bytes) {
    return {};
  }
  id<MTLBuffer> buf = [mtlDevice(device)
      newBufferWithBytes:bytes
                  length:static_cast<NSUInteger>(length)
                 options:options];
  return adoptNewRetained<WMT::Buffer>(buf);
}

inline WMT::Reference<WMT::Texture> newTextureDirect(
    WMT::Device device,
    const WMTTextureInfo& info) noexcept {
  if (!device) {
    return {};
  }
  MTLTextureDescriptor* desc = newMtlTextureDescriptor(info);
  if (!desc) {
    return {};
  }
  id<MTLTexture> tex = [mtlDevice(device) newTextureWithDescriptor:desc];
  [desc release];
  return adoptNewRetained<WMT::Texture>(tex);
}

inline WMT::Reference<WMT::Texture> newTextureViewDirect(
    WMT::Texture parent,
    enum WMTPixelFormat format,
    enum WMTTextureType textureType,
    uint16_t levelStart,
    uint16_t levelCount,
    uint16_t sliceStart,
    uint16_t sliceCount,
    struct WMTTextureSwizzleChannels swizzle) noexcept {
  if (!parent) {
    return {};
  }
  MTLTextureSwizzleChannels mtlSwizzle = MTLTextureSwizzleChannelsMake(
      static_cast<MTLTextureSwizzle>(swizzle.r),
      static_cast<MTLTextureSwizzle>(swizzle.g),
      static_cast<MTLTextureSwizzle>(swizzle.b),
      static_cast<MTLTextureSwizzle>(swizzle.a));
  if (format & WMTPixelFormatRGB1Swizzle) {
    mtlSwizzle.alpha = MTLTextureSwizzleOne;
  } else if (format & WMTPixelFormatR001Swizzle) {
    mtlSwizzle = MTLTextureSwizzleChannelsMake(
        static_cast<MTLTextureSwizzle>(swizzle.r),
        MTLTextureSwizzleZero, MTLTextureSwizzleZero, MTLTextureSwizzleOne);
  } else if (format & WMTPixelFormat0R01Swizzle) {
    mtlSwizzle = MTLTextureSwizzleChannelsMake(
        MTLTextureSwizzleOne, static_cast<MTLTextureSwizzle>(swizzle.r),
        MTLTextureSwizzleOne, MTLTextureSwizzleOne);
  } else if (format & WMTPixelFormatGBARSwizzle) {
    mtlSwizzle = MTLTextureSwizzleChannelsMake(
        static_cast<MTLTextureSwizzle>(swizzle.g),
        static_cast<MTLTextureSwizzle>(swizzle.b),
        static_cast<MTLTextureSwizzle>(swizzle.a),
        static_cast<MTLTextureSwizzle>(swizzle.r));
  }
  id<MTLTexture> view = [mtlTexture(parent)
      newTextureViewWithPixelFormat:toMtlPixelFormat(format)
                        textureType:static_cast<MTLTextureType>(textureType)
                             levels:NSMakeRange(levelStart, levelCount)
                             slices:NSMakeRange(sliceStart, sliceCount)
                            swizzle:mtlSwizzle];
  return adoptNewRetained<WMT::Texture>(view);
}

inline WMT::Reference<WMT::SamplerState> newSamplerStateDirect(
    WMT::Device device,
    const WMTSamplerInfo& info,
    std::uint64_t* outGpuId = nullptr) noexcept {
  if (!device) {
    if (outGpuId) *outGpuId = 0u;
    return {};
  }
  MTLSamplerDescriptor* desc = [[MTLSamplerDescriptor alloc] init];
  if (!desc) {
    if (outGpuId) *outGpuId = 0u;
    return {};
  }
  desc.minFilter = static_cast<MTLSamplerMinMagFilter>(info.min_filter);
  desc.magFilter = static_cast<MTLSamplerMinMagFilter>(info.mag_filter);
  desc.mipFilter = static_cast<MTLSamplerMipFilter>(info.mip_filter);
  desc.rAddressMode = static_cast<MTLSamplerAddressMode>(info.r_address_mode);
  desc.sAddressMode = static_cast<MTLSamplerAddressMode>(info.s_address_mode);
  desc.tAddressMode = static_cast<MTLSamplerAddressMode>(info.t_address_mode);
  desc.borderColor = static_cast<MTLSamplerBorderColor>(info.border_color);
  desc.compareFunction = static_cast<MTLCompareFunction>(info.compare_function);
  desc.lodMinClamp = info.lod_min_clamp;
  desc.lodMaxClamp = info.lod_max_clamp;
  desc.maxAnisotropy = static_cast<NSUInteger>(info.max_anisotroy);
  desc.normalizedCoordinates = info.normalized_coords;
  const bool supportArgbuf =
      info.support_argument_buffers || dxmt9::metal4::metal4Requested();
  desc.lodAverage = info.lod_average;
  desc.supportArgumentBuffers = supportArgbuf;
  id<MTLSamplerState> s = [mtlDevice(device) newSamplerStateWithDescriptor:desc];
  [desc release];
  if (!s) {
    if (outGpuId) *outGpuId = 0u;
    return {};
  }
  if (outGpuId) {
    *outGpuId = supportArgbuf
        ? static_cast<std::uint64_t>([s gpuResourceID]._impl) : 0u;
  }
  return adoptNewRetained<WMT::SamplerState>(s);
}

inline WMT::Reference<WMT::DepthStencilState> newDepthStencilStateDirect(
    WMT::Device device,
    const WMTDepthStencilInfo& info) noexcept {
  if (!device) {
    return {};
  }
  MTLDepthStencilDescriptor* desc = [[MTLDepthStencilDescriptor alloc] init];
  if (!desc) {
    return {};
  }
  desc.depthCompareFunction = static_cast<MTLCompareFunction>(info.depth_compare_function);
  desc.depthWriteEnabled = info.depth_write_enabled;
  if (info.front_stencil.enabled) {
    desc.frontFaceStencil.depthStencilPassOperation =
        static_cast<MTLStencilOperation>(info.front_stencil.depth_stencil_pass_op);
    desc.frontFaceStencil.depthFailureOperation =
        static_cast<MTLStencilOperation>(info.front_stencil.depth_fail_op);
    desc.frontFaceStencil.stencilFailureOperation =
        static_cast<MTLStencilOperation>(info.front_stencil.stencil_fail_op);
    desc.frontFaceStencil.stencilCompareFunction =
        static_cast<MTLCompareFunction>(info.front_stencil.stencil_compare_function);
    desc.frontFaceStencil.writeMask = info.front_stencil.write_mask;
    desc.frontFaceStencil.readMask = info.front_stencil.read_mask;
  }
  if (info.back_stencil.enabled) {
    desc.backFaceStencil.depthStencilPassOperation =
        static_cast<MTLStencilOperation>(info.back_stencil.depth_stencil_pass_op);
    desc.backFaceStencil.depthFailureOperation =
        static_cast<MTLStencilOperation>(info.back_stencil.depth_fail_op);
    desc.backFaceStencil.stencilFailureOperation =
        static_cast<MTLStencilOperation>(info.back_stencil.stencil_fail_op);
    desc.backFaceStencil.stencilCompareFunction =
        static_cast<MTLCompareFunction>(info.back_stencil.stencil_compare_function);
    desc.backFaceStencil.writeMask = info.back_stencil.write_mask;
    desc.backFaceStencil.readMask = info.back_stencil.read_mask;
  }
  id<MTLDepthStencilState> ds = [mtlDevice(device) newDepthStencilStateWithDescriptor:desc];
  [desc release];
  return adoptNewRetained<WMT::DepthStencilState>(ds);
}

struct FragmentFunctionConstants {
  std::uint32_t x8AlphaOneTextureMask = 0u;
  bool alphaTestActive = false;
  bool fogActive = false;
};

inline WMT::Reference<WMT::Function> newFunctionDirect(
    WMT::Library library,
    const char* name) noexcept {
  if (!library || !name) {
    return {};
  }
  @autoreleasepool {
    NSString* nsName = [NSString stringWithUTF8String:name];
    id<MTLFunction> fn = nsName ? [mtlLibrary(library) newFunctionWithName:nsName] : nil;
    return adoptNewRetained<WMT::Function>(fn);
  }
}

inline WMT::Reference<WMT::Function> newFunctionWithConstantsDirect(
    WMT::Library library,
    const char* name,
    const FragmentFunctionConstants& fc) noexcept {
  if (!library || !name) {
    return {};
  }
  @autoreleasepool {
    NSString* nsName = [NSString stringWithUTF8String:name];
    if (!nsName) {
      return {};
    }
    MTLFunctionConstantValues* cv = [[MTLFunctionConstantValues alloc] init];
    if (!cv) {
      return {};
    }
    const std::uint32_t x8Mask = fc.x8AlphaOneTextureMask;
    const bool alphaTest = fc.alphaTestActive;
    const bool fog = fc.fogActive;
    [cv setConstantValue:&x8Mask type:MTLDataTypeUInt atIndex:0];
    [cv setConstantValue:&alphaTest type:MTLDataTypeBool atIndex:1];
    [cv setConstantValue:&fog type:MTLDataTypeBool atIndex:2];
    NSError* error = nil;
    id<MTLFunction> fn = [mtlLibrary(library) newFunctionWithName:nsName
                                                   constantValues:cv
                                                            error:&error];
    [cv release];
    return adoptNewRetained<WMT::Function>(fn);
  }
}

inline WMT::Reference<WMT::RenderPipelineState> newTileRenderPipelineStateDirect(
    WMT::Device device,
    const WMTTileRenderPipelineDescriptor& descIn) noexcept {
  if (!device) {
    return {};
  }
  MTLTileRenderPipelineDescriptor* desc = [[MTLTileRenderPipelineDescriptor alloc] init];
  if (!desc) {
    return {};
  }
  desc.tileFunction = mtlFunction(WMT::Function{descIn.tile_function});
  desc.rasterSampleCount = descIn.raster_sample_count;
  desc.threadgroupSizeMatchesTileSize = descIn.threadgroup_size_matches_tile_size != 0;
  if (descIn.max_total_threads_per_threadgroup) {
    desc.maxTotalThreadsPerThreadgroup = descIn.max_total_threads_per_threadgroup;
  }
  uint32_t count = descIn.color_attachment_count;
  if (count > 8u) count = 8u;
  for (uint32_t i = 0; i < count; ++i) {
    desc.colorAttachments[i].pixelFormat =
        toMtlPixelFormat(descIn.color_attachment_pixel_formats[i]);
  }
  __block id<MTLRenderPipelineState> pso = nil;
  dispatch_semaphore_t sem = dispatch_semaphore_create(0);
  [mtlDevice(device)
      newRenderPipelineStateWithTileDescriptor:desc
                                       options:MTLPipelineOptionNone
                             completionHandler:^(id<MTLRenderPipelineState> pipelineState,
                                                 MTLRenderPipelineReflection* reflection,
                                                 NSError* error) {
                               (void)reflection;
                               (void)error;
                               pso = [pipelineState retain];
                               dispatch_semaphore_signal(sem);
                             }];
  dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
  dispatch_release(sem);
  [desc release];
  return adoptNewRetained<WMT::RenderPipelineState>(pso);
}

inline MTLRenderPassDescriptor* newMtlRenderPassDescriptor(
    const WMTRenderPassInfo& info) noexcept {
  MTLRenderPassDescriptor* desc = [[MTLRenderPassDescriptor alloc] init];
  if (!desc) {
    return nil;
  }
  for (unsigned i = 0; i < 8u; ++i) {
    desc.colorAttachments[i].clearColor = MTLClearColorMake(
        info.colors[i].clear_color.r, info.colors[i].clear_color.g,
        info.colors[i].clear_color.b, info.colors[i].clear_color.a);
    desc.colorAttachments[i].level = info.colors[i].level;
    desc.colorAttachments[i].slice = info.colors[i].slice;
    desc.colorAttachments[i].depthPlane = info.colors[i].depth_plane;
    desc.colorAttachments[i].texture = mtlTexture(WMT::Texture{info.colors[i].texture});
    desc.colorAttachments[i].loadAction = static_cast<MTLLoadAction>(info.colors[i].load_action);
    desc.colorAttachments[i].storeAction = static_cast<MTLStoreAction>(info.colors[i].store_action);
    desc.colorAttachments[i].resolveTexture =
        mtlTexture(WMT::Texture{info.colors[i].resolve_texture});
    desc.colorAttachments[i].resolveLevel = info.colors[i].resolve_level;
    desc.colorAttachments[i].resolveSlice = info.colors[i].resolve_slice;
    desc.colorAttachments[i].resolveDepthPlane = info.colors[i].resolve_depth_plane;
  }
  if (info.depth.texture) {
    desc.depthAttachment.clearDepth = info.depth.clear_depth;
    desc.depthAttachment.depthPlane = info.depth.depth_plane;
    desc.depthAttachment.level = info.depth.level;
    desc.depthAttachment.slice = info.depth.slice;
    desc.depthAttachment.texture = mtlTexture(WMT::Texture{info.depth.texture});
    desc.depthAttachment.loadAction = static_cast<MTLLoadAction>(info.depth.load_action);
    desc.depthAttachment.storeAction = static_cast<MTLStoreAction>(info.depth.store_action);
    if (info.depth.resolve_texture) {
      desc.depthAttachment.resolveTexture =
          mtlTexture(WMT::Texture{info.depth.resolve_texture});
      desc.depthAttachment.depthResolveFilter =
          static_cast<MTLMultisampleDepthResolveFilter>(info.depth.resolve_filter);
    }
  }
  if (info.stencil.texture) {
    desc.stencilAttachment.clearStencil = info.stencil.clear_stencil;
    desc.stencilAttachment.depthPlane = info.stencil.depth_plane;
    desc.stencilAttachment.level = info.stencil.level;
    desc.stencilAttachment.slice = info.stencil.slice;
    desc.stencilAttachment.texture = mtlTexture(WMT::Texture{info.stencil.texture});
    desc.stencilAttachment.loadAction = static_cast<MTLLoadAction>(info.stencil.load_action);
    desc.stencilAttachment.storeAction = static_cast<MTLStoreAction>(info.stencil.store_action);
  }
  desc.defaultRasterSampleCount = info.default_raster_sample_count;
  desc.renderTargetArrayLength = info.render_target_array_length;
  desc.renderTargetHeight = info.render_target_height;
  desc.renderTargetWidth = info.render_target_width;
  desc.visibilityResultBuffer = mtlBuffer(WMT::Buffer{info.visibility_buffer});
  const uint8_t sampleCount = std::min<uint8_t>(info.num_sample_buffer_attachments, 4u);
  for (uint8_t i = 0; i < sampleCount; ++i) {
    const auto& att = info.sample_buffer_attachments[i];
    if (!att.sample_buffer) continue;
    desc.sampleBufferAttachments[i].sampleBuffer =
        (__bridge id<MTLCounterSampleBuffer>)(void*)att.sample_buffer;
    desc.sampleBufferAttachments[i].startOfVertexSampleIndex =
        static_cast<NSUInteger>(att.start_of_encoder_sample_index);
    desc.sampleBufferAttachments[i].endOfVertexSampleIndex = MTLCounterDontSample;
    desc.sampleBufferAttachments[i].startOfFragmentSampleIndex = MTLCounterDontSample;
    desc.sampleBufferAttachments[i].endOfFragmentSampleIndex =
        static_cast<NSUInteger>(att.end_of_encoder_sample_index);
  }
  if (info.tile_width && info.tile_height) {
    desc.tileWidth = info.tile_width;
    desc.tileHeight = info.tile_height;
  }
  return desc;
}

inline void setPipelineLabelDirect(WMT::RenderPipelineState pso,
                                   NSString* label) noexcept {
  if (!pso.handle || !label) return;
  id obj = (__bridge id)(void*)pso.handle;
  if ([obj respondsToSelector:@selector(setLabel:)]) {
    [obj setLabel:label];
  }
}

inline id<MTLRenderCommandEncoder> renderCommandEncoderDirect(
    WMT::CommandBuffer cmd,
    const WMTRenderPassInfo& info) noexcept {
  if (!cmd) return nil;
  MTLRenderPassDescriptor* desc = newMtlRenderPassDescriptor(info);
  if (!desc) return nil;
  id<MTLRenderCommandEncoder> enc =
      [mtlCommandBuffer(cmd) renderCommandEncoderWithDescriptor:desc];
  [desc release];
  return enc;
}

}  // namespace dxmt9::metal_direct
