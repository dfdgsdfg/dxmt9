#pragma once

// Unix/Objective-C++ direct Metal helpers used by Darwin-only .mm backend files.
// Never include from headers reachable by Windows PE targets (src/d3d9/).

#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <objc/message.h>

#include <mach/mach.h>
#include <stdlib.h>

#include "dxmt9_objc_handle.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dispatch/dispatch.h>
#include <utility>

@interface MTLSharedTextureHandle (Dxmt9MachPortSPI)
- (instancetype)initWithMachPort:(mach_port_t)machPort;
- (mach_port_t)createMachPort;
@end

extern "C" kern_return_t bootstrap_register2(mach_port_t bp, const char* service_name,
                                             mach_port_t sp, uint64_t flags);
extern "C" kern_return_t bootstrap_look_up(mach_port_t bp, const char* service_name,
                                           mach_port_t* sp);

namespace dxmt9::metal_direct {

// RAII owner for +1 Objective-C allocations (NS/MTL descriptors, temporary buffers, async tasks).
template <typename ObjCType>
class ScopedObjC {
public:
  constexpr ScopedObjC() noexcept = default;
  constexpr ScopedObjC(std::nullptr_t) noexcept {}
  explicit ScopedObjC(ObjCType owned) noexcept : obj_(owned) {}
  ScopedObjC(const ScopedObjC&) = delete;
  ScopedObjC& operator=(const ScopedObjC&) = delete;
  ScopedObjC(ScopedObjC&& other) noexcept : obj_(other.release()) {}
  ScopedObjC& operator=(ScopedObjC&& other) noexcept {
    if (this != &other) {
      reset(other.release());
    }
    return *this;
  }
  ScopedObjC& operator=(std::nullptr_t) noexcept {
    reset();
    return *this;
  }
  ~ScopedObjC() noexcept { reset(); }

  static ScopedObjC retain(ObjCType unowned) noexcept {
    if (unowned) {
      [(id)unowned retain];
    }
    return ScopedObjC(unowned);
  }

  void reset(ObjCType owned = nil) noexcept {
    if (obj_) {
      [(id)obj_ release];
    }
    obj_ = owned;
  }

  ObjCType release() noexcept { return std::exchange(obj_, nil); }
  ObjCType get() const noexcept { return obj_; }
  explicit operator bool() const noexcept { return obj_ != nil; }

private:
  ObjCType obj_ = nil;
};

template <typename ObjCType>
inline ScopedObjC<ObjCType> adoptObjC(ObjCType owned) noexcept {
  return ScopedObjC<ObjCType>(owned);
}

template <typename ObjCType>
inline ObjCType objcCast(void* ptr) noexcept {
  return (__bridge ObjCType)ptr;
}

template <typename ObjCType>
inline ObjCType objcCast(obj_handle_t handle) noexcept {
  return (__bridge ObjCType) reinterpret_cast<void*>(static_cast<std::uintptr_t>(handle));
}

template <typename ObjCType, typename Tag>
inline ObjCType objcGet(const metal_base::RetainedObjC<Tag>& h) noexcept {
  return (__bridge ObjCType)h.get();
}

template <typename Tag, typename ObjCType>
inline metal_base::RetainedObjC<Tag> adoptRetainedObjC(ObjCType obj) noexcept {
  return metal_base::RetainedObjC<Tag>::adopt((__bridge void*)obj);
}

template <typename Tag, typename ObjCType>
inline metal_base::RetainedObjC<Tag> retainObjC(ObjCType obj) noexcept {
  return metal_base::RetainedObjC<Tag>::retain((__bridge void*)obj);
}

template <typename ObjCType>
inline void* objcRawPtr(ObjCType obj) noexcept {
  return (__bridge void*)obj;
}

template <typename ObjCType>
inline const void* objcConstRawPtr(ObjCType obj) noexcept {
  return (__bridge const void*)obj;
}

inline id<MTLDevice> mtlDevice(metal_base::MtlDeviceRef d) noexcept {
  return (__bridge id<MTLDevice>)d.ptr();
}

inline id<MTLBuffer> mtlBuffer(metal_base::MtlBufferRef b) noexcept {
  return (__bridge id<MTLBuffer>)b.ptr();
}

inline id<MTLTexture> mtlTexture(metal_base::MtlTextureRef t) noexcept {
  return (__bridge id<MTLTexture>)t.ptr();
}

inline id<MTLSamplerState> mtlSampler(metal_base::MtlSamplerRef s) noexcept {
  return (__bridge id<MTLSamplerState>)s.ptr();
}

inline id<MTLHeap> mtlHeap(metal_base::MtlHeapRef h) noexcept {
  return (__bridge id<MTLHeap>)h.ptr();
}

inline id<MTLEvent> mtlEvent(obj_handle_t h) noexcept {
  return (__bridge id<MTLEvent>)(void*)h;
}

inline id<MTLRenderPipelineState> mtlRenderPipeline(metal_base::MtlRenderPipelineRef pso) noexcept {
  return (__bridge id<MTLRenderPipelineState>)pso.ptr();
}

inline id<MTLDepthStencilState> mtlDepthStencil(metal_base::MtlDepthStencilRef dss) noexcept {
  return (__bridge id<MTLDepthStencilState>)dss.ptr();
}

inline id<MTLLibrary> mtlLibrary(metal_base::MtlLibraryRef lib) noexcept {
  return (__bridge id<MTLLibrary>)lib.ptr();
}

inline id<MTLSharedEvent> mtlSharedEvent(metal_base::MtlSharedEventRef ev) noexcept {
  return (__bridge id<MTLSharedEvent>)ev.ptr();
}

inline CAMetalLayer* mtlLayer(metal_base::MtlLayerRef layer) noexcept {
  return (__bridge CAMetalLayer*)layer.ptr();
}

inline id<CAMetalDrawable> mtlDrawable(metal_base::MtlDrawableRef drawable) noexcept {
  return (__bridge id<CAMetalDrawable>)drawable.ptr();
}

inline std::uint64_t bufferGpuAddress(metal_base::MtlBufferRef b) noexcept {
  return b.handle ? static_cast<std::uint64_t>([mtlBuffer(b) gpuAddress]) : 0u;
}

inline std::uint64_t textureGpuResourceId(metal_base::MtlTextureRef t) noexcept {
  return t.handle ? static_cast<std::uint64_t>([mtlTexture(t) gpuResourceID]._impl) : 0u;
}

inline std::uint64_t samplerGpuResourceId(metal_base::MtlSamplerRef s) noexcept {
  return s.handle ? static_cast<std::uint64_t>([mtlSampler(s) gpuResourceID]._impl) : 0u;
}

template <typename HandleType, typename ObjCType>
inline HandleType adoptAutoreleasedRetained(ObjCType obj) noexcept {
  if (!obj) {
    return HandleType{};
  }
  return HandleType::adoptPtr((__bridge void*)[obj retain]);
}

template <typename HandleType, typename ObjCType>
inline HandleType adoptNewRetained(ObjCType obj) noexcept {
  if (!obj) {
    return HandleType{};
  }
  return HandleType::adoptPtr((__bridge void*)obj);
}

inline MTLPixelFormat toMtlPixelFormat(metal_base::PixelFormat format) noexcept {
  return static_cast<MTLPixelFormat>(std::to_underlying(format) &
                                     ~std::to_underlying(metal_base::PixelFormat::CustomSwizzle));
}

inline MTLTextureDescriptor* newMtlTextureDescriptor(const metal_base::TextureDesc& info) noexcept {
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

inline metal_base::MtlBufferHandle newBufferDirect(metal_base::MtlDeviceRef device,
                                                   std::size_t length, MTLResourceOptions options,
                                                   void** outContents = nullptr) noexcept {
  if (!device) {
    if (outContents) *outContents = nullptr;
    return {};
  }
  id<MTLBuffer> buf =
      [mtlDevice(device) newBufferWithLength:static_cast<NSUInteger>(length) options:options];
  if (!buf) {
    if (outContents) *outContents = nullptr;
    return {};
  }
  if (outContents) {
    *outContents = ([buf storageMode] == MTLStorageModePrivate) ? nullptr : [buf contents];
  }
  return adoptNewRetained<metal_base::MtlBufferHandle>(buf);
}

inline metal_base::MtlBufferHandle newBufferWithBytesDirect(metal_base::MtlDeviceRef device,
                                                            const void* bytes, std::size_t length,
                                                            MTLResourceOptions options) noexcept {
  if (!device || !bytes) {
    return {};
  }
  id<MTLBuffer> buf = [mtlDevice(device) newBufferWithBytes:bytes
                                                     length:static_cast<NSUInteger>(length)
                                                    options:options];
  return adoptNewRetained<metal_base::MtlBufferHandle>(buf);
}

inline metal_base::MtlTextureHandle newTextureDirect(metal_base::MtlDeviceRef device,
                                                     const metal_base::TextureDesc& info) noexcept {
  if (!device) {
    return {};
  }
  MTLTextureDescriptor* desc = newMtlTextureDescriptor(info);
  if (!desc) {
    return {};
  }
  id<MTLTexture> tex = [mtlDevice(device) newTextureWithDescriptor:desc];
  [desc release];
  return adoptNewRetained<metal_base::MtlTextureHandle>(tex);
}

inline metal_base::MtlTextureHandle newSharedIoSurfaceTextureDirect(
    metal_base::MtlDeviceRef device, const metal_base::TextureDesc& info, uint32_t bytesPerElement,
    uint32_t& outIoSurfaceId) noexcept {
  outIoSurfaceId = 0u;
  if (!device || info.width == 0u || info.height == 0u || bytesPerElement == 0u ||
      info.mipmap_level_count != 1u || info.type != metal_base::TextureType::Type2D) {
    return {};
  }
  const uint64_t rawRow =
      static_cast<uint64_t>(info.width) * static_cast<uint64_t>(bytesPerElement);
  const uint64_t bytesPerRow = (rawRow + 15u) & ~uint64_t{15u};
  const uint64_t allocSize = bytesPerRow * static_cast<uint64_t>(info.height);
  if (bytesPerRow == 0u || allocSize == 0u || bytesPerRow > 0x7fffffffu ||
      allocSize > 0x7fffffffu) {
    return {};
  }
  @autoreleasepool {
    NSDictionary* props = @{
      (__bridge NSString*)kIOSurfaceWidth : @(info.width),
      (__bridge NSString*)kIOSurfaceHeight : @(info.height),
      (__bridge NSString*)kIOSurfaceBytesPerElement : @(bytesPerElement),
      (__bridge NSString*)kIOSurfaceBytesPerRow : @(bytesPerRow),
      (__bridge NSString*)kIOSurfaceAllocSize : @(allocSize),
      @"IOSurfaceIsGlobal" : @YES,
    };
    IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    if (!surface) {
      return {};
    }
    metal_base::TextureDesc sharedInfo = info;
    sharedInfo.options =
        static_cast<metal_base::ResourceOptions>(metal_base::ResourceOptions::StorageModeShared);
    MTLTextureDescriptor* desc = newMtlTextureDescriptor(sharedInfo);
    if (!desc) {
      CFRelease(surface);
      return {};
    }
    id<MTLTexture> tex =
        [mtlDevice(device) newTextureWithDescriptor:desc iosurface:surface plane:0];
    [desc release];
    if (tex) {
      outIoSurfaceId = IOSurfaceGetID(surface);
    }
    CFRelease(surface);
    return adoptNewRetained<metal_base::MtlTextureHandle>(tex);
  }
}

inline metal_base::MtlTextureHandle importIoSurfaceTextureDirect(
    metal_base::MtlDeviceRef device, const metal_base::TextureDesc& info,
    uint32_t ioSurfaceId) noexcept {
  if (!device || ioSurfaceId == 0u || info.width == 0u || info.height == 0u ||
      info.mipmap_level_count != 1u || info.type != metal_base::TextureType::Type2D) {
    return {};
  }
  IOSurfaceRef surface = IOSurfaceLookup(ioSurfaceId);
  if (!surface) {
    return {};
  }
  if (IOSurfaceGetWidth(surface) != info.width || IOSurfaceGetHeight(surface) != info.height) {
    CFRelease(surface);
    return {};
  }
  metal_base::TextureDesc sharedInfo = info;
  sharedInfo.options =
      static_cast<metal_base::ResourceOptions>(metal_base::ResourceOptions::StorageModeShared);
  MTLTextureDescriptor* desc = newMtlTextureDescriptor(sharedInfo);
  if (!desc) {
    CFRelease(surface);
    return {};
  }
  id<MTLTexture> tex = [mtlDevice(device) newTextureWithDescriptor:desc iosurface:surface plane:0];
  [desc release];
  CFRelease(surface);
  return adoptNewRetained<metal_base::MtlTextureHandle>(tex);
}

inline metal_base::MtlTextureHandle newSharedMachTextureDirect(metal_base::MtlDeviceRef device,
                                                               const metal_base::TextureDesc& info,
                                                               char outPortName[56],
                                                               mach_port_t& outMachPort) noexcept {
  outMachPort = MACH_PORT_NULL;
  if (outPortName) {
    outPortName[0] = '\0';
  }
  if (!device || !outPortName || info.width == 0u || info.height == 0u ||
      info.type != metal_base::TextureType::Type2D) {
    return {};
  }
  @autoreleasepool {
    metal_base::TextureDesc sharedInfo = info;
    sharedInfo.options = metal_base::ResourceOptions::StorageModePrivate;
    MTLTextureDescriptor* desc = newMtlTextureDescriptor(sharedInfo);
    if (!desc) {
      return {};
    }
    id<MTLTexture> tex = [mtlDevice(device) newSharedTextureWithDescriptor:desc];
    [desc release];
    if (!tex) {
      return {};
    }
    MTLSharedTextureHandle* handle = [tex newSharedTextureHandle];
    if (!handle) {
      [tex release];
      return {};
    }
    mach_port_t port = [handle createMachPort];
    [handle release];
    if (port == MACH_PORT_NULL) {
      [tex release];
      return {};
    }
    uint64_t rnd[2] = {};
    arc4random_buf(rnd, sizeof(rnd));
    std::snprintf(outPortName, 56, "DXMT_shared_resource_%016llx%016llx",
                  static_cast<unsigned long long>(rnd[0]), static_cast<unsigned long long>(rnd[1]));
    mach_port_t bp = MACH_PORT_NULL;
    if (task_get_bootstrap_port(mach_task_self(), &bp) != KERN_SUCCESS) {
      mach_port_deallocate(mach_task_self(), port);
      [tex release];
      outPortName[0] = '\0';
      return {};
    }
    const kern_return_t kr = bootstrap_register2(bp, outPortName, port, 0);
    mach_port_deallocate(mach_task_self(), bp);
    if (kr != KERN_SUCCESS) {
      mach_port_deallocate(mach_task_self(), port);
      [tex release];
      outPortName[0] = '\0';
      return {};
    }
    outMachPort = port;
    return adoptNewRetained<metal_base::MtlTextureHandle>(tex);
  }
}

inline metal_base::MtlTextureHandle importSharedMachTextureDirect(metal_base::MtlDeviceRef device,
                                                                  const char* portName) noexcept {
  if (!device || !portName || portName[0] == '\0') {
    return {};
  }
  mach_port_t bp = MACH_PORT_NULL;
  if (task_get_bootstrap_port(mach_task_self(), &bp) != KERN_SUCCESS) {
    return {};
  }
  mach_port_t port = MACH_PORT_NULL;
  const kern_return_t kr = bootstrap_look_up(bp, portName, &port);
  mach_port_deallocate(mach_task_self(), bp);
  if (kr != KERN_SUCCESS || port == MACH_PORT_NULL) {
    return {};
  }
  @autoreleasepool {
    MTLSharedTextureHandle* handle = [[MTLSharedTextureHandle alloc] initWithMachPort:port];
    if (!handle) {
      mach_port_deallocate(mach_task_self(), port);
      return {};
    }
    id<MTLTexture> tex = [mtlDevice(device) newSharedTextureWithHandle:handle];
    [handle release];
    mach_port_deallocate(mach_task_self(), port);
    return adoptNewRetained<metal_base::MtlTextureHandle>(tex);
  }
}

inline metal_base::MtlTextureHandle newTextureViewDirect(
    metal_base::MtlTextureRef parent, metal_base::PixelFormat format,
    metal_base::TextureType textureType, uint16_t levelStart, uint16_t levelCount,
    uint16_t sliceStart, uint16_t sliceCount, metal_base::TextureSwizzleChannels swizzle) noexcept {
  if (!parent) {
    return {};
  }
  MTLTextureSwizzleChannels mtlSwizzle = MTLTextureSwizzleChannelsMake(
      static_cast<MTLTextureSwizzle>(swizzle.r), static_cast<MTLTextureSwizzle>(swizzle.g),
      static_cast<MTLTextureSwizzle>(swizzle.b), static_cast<MTLTextureSwizzle>(swizzle.a));
  if (metal_base::hasFlag(format, metal_base::PixelFormat::RGB1Swizzle)) {
    mtlSwizzle.alpha = MTLTextureSwizzleOne;
  } else if (metal_base::hasFlag(format, metal_base::PixelFormat::R001Swizzle)) {
    mtlSwizzle = MTLTextureSwizzleChannelsMake(static_cast<MTLTextureSwizzle>(swizzle.r),
                                               MTLTextureSwizzleZero, MTLTextureSwizzleZero,
                                               MTLTextureSwizzleOne);
  } else if (metal_base::hasFlag(format, metal_base::PixelFormat::Swizzle0R01)) {
    mtlSwizzle = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleOne,
                                               static_cast<MTLTextureSwizzle>(swizzle.r),
                                               MTLTextureSwizzleOne, MTLTextureSwizzleOne);
  } else if (metal_base::hasFlag(format, metal_base::PixelFormat::GBARSwizzle)) {
    mtlSwizzle = MTLTextureSwizzleChannelsMake(
        static_cast<MTLTextureSwizzle>(swizzle.g), static_cast<MTLTextureSwizzle>(swizzle.b),
        static_cast<MTLTextureSwizzle>(swizzle.a), static_cast<MTLTextureSwizzle>(swizzle.r));
  }
  id<MTLTexture> view =
      [mtlTexture(parent) newTextureViewWithPixelFormat:toMtlPixelFormat(format)
                                            textureType:static_cast<MTLTextureType>(textureType)
                                                 levels:NSMakeRange(levelStart, levelCount)
                                                 slices:NSMakeRange(sliceStart, sliceCount)
                                                swizzle:mtlSwizzle];
  return adoptNewRetained<metal_base::MtlTextureHandle>(view);
}

inline metal_base::MtlSamplerHandle newSamplerStateDirect(
    metal_base::MtlDeviceRef device, const metal_base::SamplerDesc& info,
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
  // Metal 4 argument tables require sampler states with supportArgumentBuffers = YES.
  desc.lodAverage = info.lod_average;
  desc.supportArgumentBuffers = YES;
  id<MTLSamplerState> s = [mtlDevice(device) newSamplerStateWithDescriptor:desc];
  [desc release];
  if (!s) {
    if (outGpuId) *outGpuId = 0u;
    return {};
  }
  if (outGpuId) {
    *outGpuId = static_cast<std::uint64_t>([s gpuResourceID]._impl);
  }
  return adoptNewRetained<metal_base::MtlSamplerHandle>(s);
}

inline metal_base::MtlDepthStencilHandle newDepthStencilStateDirect(
    metal_base::MtlDeviceRef device, const metal_base::DepthStencilDesc& info) noexcept {
  if (!device) {
    return {};
  }
  auto desc = adoptObjC([[MTLDepthStencilDescriptor alloc] init]);
  if (!desc) {
    return {};
  }
  desc.get().depthCompareFunction = static_cast<MTLCompareFunction>(info.depth_compare_function);
  desc.get().depthWriteEnabled = info.depth_write_enabled;
  if (info.front_stencil.enabled) {
    desc.get().frontFaceStencil.depthStencilPassOperation =
        static_cast<MTLStencilOperation>(info.front_stencil.depth_stencil_pass_op);
    desc.get().frontFaceStencil.depthFailureOperation =
        static_cast<MTLStencilOperation>(info.front_stencil.depth_fail_op);
    desc.get().frontFaceStencil.stencilFailureOperation =
        static_cast<MTLStencilOperation>(info.front_stencil.stencil_fail_op);
    desc.get().frontFaceStencil.stencilCompareFunction =
        static_cast<MTLCompareFunction>(info.front_stencil.stencil_compare_function);
    desc.get().frontFaceStencil.writeMask = info.front_stencil.write_mask;
    desc.get().frontFaceStencil.readMask = info.front_stencil.read_mask;
  }
  if (info.back_stencil.enabled) {
    desc.get().backFaceStencil.depthStencilPassOperation =
        static_cast<MTLStencilOperation>(info.back_stencil.depth_stencil_pass_op);
    desc.get().backFaceStencil.depthFailureOperation =
        static_cast<MTLStencilOperation>(info.back_stencil.depth_fail_op);
    desc.get().backFaceStencil.stencilFailureOperation =
        static_cast<MTLStencilOperation>(info.back_stencil.stencil_fail_op);
    desc.get().backFaceStencil.stencilCompareFunction =
        static_cast<MTLCompareFunction>(info.back_stencil.stencil_compare_function);
    desc.get().backFaceStencil.writeMask = info.back_stencil.write_mask;
    desc.get().backFaceStencil.readMask = info.back_stencil.read_mask;
  }
  id<MTLDepthStencilState> ds = [mtlDevice(device) newDepthStencilStateWithDescriptor:desc.get()];
  return adoptNewRetained<metal_base::MtlDepthStencilHandle>(ds);
}

inline void setPipelineLabelDirect(metal_base::MtlRenderPipelineRef pso, NSString* label) noexcept {
  if (!pso.handle || !label) return;
  id obj = (__bridge id)pso.ptr();
  if ([obj respondsToSelector:@selector(setLabel:)]) {
    [obj setLabel:label];
  }
}

}  // namespace dxmt9::metal_direct
