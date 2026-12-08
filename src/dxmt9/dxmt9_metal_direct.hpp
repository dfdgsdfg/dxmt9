#pragma once

// Unix/Objective-C++ direct Metal helpers used by Darwin-only .mm backend files.
// Never include from headers reachable by Windows PE targets (src/d3d9/).

#import <Metal/Metal.h>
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

}  // namespace dxmt9::metal_direct
