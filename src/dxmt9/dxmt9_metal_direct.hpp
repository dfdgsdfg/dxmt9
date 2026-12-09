#pragma once

// Unix/Objective-C++ direct Metal helpers used by Darwin-only .mm backend files.
// Never include from headers reachable by Windows PE targets (src/d3d9/).

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <objc/message.h>

#include "../winemetal/Metal.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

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

}  // namespace dxmt9::metal_direct
