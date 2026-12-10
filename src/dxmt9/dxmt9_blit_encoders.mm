#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_blit_encoders.hpp"

#include "dxmt9/assert.hpp"
#include "dxmt9_command_queue.hpp"
#include "dxmt9_format_convert.hpp"
#include "dxmt9_metal_async_compile.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_metal_labels.hpp"
#include "dxmt9_perf_counters.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>

namespace dxmt9::encoders {

namespace {

bool submitMetal4AndWait(CommandQueue& queue, metal4::Metal4ActiveRecording& rec) noexcept {
  auto* m4 = queue.metal4();
  if (!m4 || !rec.valid()) return false;
  queue.commitResidencySetIfDirty();
  auto okFlag = std::make_shared<std::atomic<bool>>(false);
  const auto started = std::chrono::steady_clock::now();
  const std::uint64_t seq = m4->commitCommandBuffer(
      rec, NULL_OBJECT_HANDLE, 0.0,
      [okFlag](bool ok, double, double) { okFlag->store(ok, std::memory_order_release); });
  if (seq == 0u) return false;
  m4->waitForSeq(seq);
  perf::countSyncWait(
      static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - started)
                                     .count()));
  return okFlag->load(std::memory_order_acquire);
}

struct D24X8ConversionPipelines {
  WMT::Reference<WMT::Library> library;
  WMT::Reference<WMT::RenderPipelineState> read;
  WMT::Reference<WMT::RenderPipelineState> write;
  WMT::Reference<WMT::DepthStencilState> depthState;
};

D24X8ConversionPipelines makeD24X8ConversionPipelines(WMT::Reference<WMT::Device> device,
                                                      WMTPixelFormat physicalFormat) {
  static constexpr char kSource[] = R"msl(
#include <metal_stdlib>
using namespace metal;
struct VertexOut { float4 position [[position, invariant]]; };
vertex VertexOut dxmt9_d24x8_snapshot_vs(uint vertexId [[vertex_id]]) {
  const float2 p[3] = {
    float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0),
  };
  return VertexOut{float4(p[vertexId], 0.0, 1.0)};
}
fragment float dxmt9_d24x8_capture_fs(
    VertexOut in [[stage_in]], depth2d<float> source [[texture(0)]]) {
  return source.read(uint2(in.position.xy));
}
struct DepthOut { float depth [[depth(any)]]; };
fragment DepthOut dxmt9_d24x8_seed_fs(
    VertexOut in [[stage_in]], texture2d<float> source [[texture(0)]]) {
  return DepthOut{source.read(uint2(in.position.xy)).r};
}
)msl";
  D24X8ConversionPipelines result;
  @autoreleasepool {
    NSError* error = nil;
    id<MTLLibrary> lib = [metal_direct::mtlDevice(device)
        newLibraryWithSource:[NSString stringWithUTF8String:kSource]
                     options:nil
                       error:&error];
    result.library = metal_direct::adoptNewRetained<WMT::Library>(lib);
  }
  if (!result.library) return {};
  auto vertex = metal_direct::newFunctionDirect(result.library, "dxmt9_d24x8_snapshot_vs");
  auto capture = metal_direct::newFunctionDirect(result.library, "dxmt9_d24x8_capture_fs");
  auto seed = metal_direct::newFunctionDirect(result.library, "dxmt9_d24x8_seed_fs");
  if (!vertex || !capture || !seed) return {};

  WMTRenderPipelineInfo readInfo{};
  readInfo.vertex_function = vertex.handle;
  readInfo.fragment_function = capture.handle;
  readInfo.colors[0].pixel_format = WMTPixelFormatR32Float;
  readInfo.colors[0].write_mask = WMTColorWriteMaskAll;
  readInfo.rasterization_enabled = true;
  readInfo.raster_sample_count = 1;
  readInfo.max_tessellation_factor = 1;
  bool dummyHit = false;
  result.read = metal_async::compileRenderPipelineSync(device, readInfo, {}, dummyHit);

  WMTRenderPipelineInfo writeInfo{};
  writeInfo.vertex_function = vertex.handle;
  writeInfo.fragment_function = seed.handle;
  writeInfo.depth_pixel_format = physicalFormat;
  writeInfo.rasterization_enabled = true;
  writeInfo.raster_sample_count = 1;
  writeInfo.max_tessellation_factor = 1;
  result.write = metal_async::compileRenderPipelineSync(device, writeInfo, {}, dummyHit);

  WMTDepthStencilInfo depthInfo{};
  depthInfo.depth_compare_function = WMTCompareFunctionAlways;
  depthInfo.depth_write_enabled = true;
  result.depthState = metal_direct::newDepthStencilStateDirect(device, depthInfo);
  return result;
}

bool checkedD24X8Layout(std::uint32_t width, std::uint32_t height, std::uint32_t& pitch,
                        std::size_t& bytes) {
  if (width == 0u || height == 0u ||
      width > std::numeric_limits<std::uint32_t>::max() / sizeof(float)) {
    return false;
  }
  pitch = width * sizeof(float);
  if (height > std::numeric_limits<std::size_t>::max() / pitch) {
    return false;
  }
  bytes = static_cast<std::size_t>(pitch) * height;
  return bytes != 0u;
}

}  // namespace

std::optional<WMTScissorRect> clipClearRect(const core::Rect& rect, u32 width,
                                            u32 height) noexcept {
  const auto left = std::max<std::int64_t>(0, rect.left);
  const auto top = std::max<std::int64_t>(0, rect.top);
  const auto right = std::min<std::int64_t>(static_cast<std::int64_t>(width), rect.right);
  const auto bottom = std::min<std::int64_t>(static_cast<std::int64_t>(height), rect.bottom);
  if (right <= left || bottom <= top) {
    return std::nullopt;
  }
  return WMTScissorRect{static_cast<std::uint64_t>(left), static_cast<std::uint64_t>(top),
                        static_cast<std::uint64_t>(right - left),
                        static_cast<std::uint64_t>(bottom - top)};
}

bool readbackSurface(CommandQueue& queue, resources::Pool& pool, WMT::Reference<WMT::Device> device,
                     const core::BackendLimits& /*limits*/, const core::ReadbackDesc& desc,
                     core::ReadbackPixels& pixels) {
  using i32 = std::int32_t;
  auto* m4 = queue.metal4();
  if (!m4) return false;

  WMT::Reference<WMT::Texture> sourceTexture;
  core::Format format = core::Format::Unknown;
  core::Rect sourceRect{};
  u32 sourceLevel = desc.sourceLevel;
  u32 sourceSlice = 0u;
  {
    std::lock_guard lock(queue.mutex_);
    auto* surface = pool.findSurface(desc.source.value);
    if (!surface || !surface->texture) {
      return false;
    }
    sourceTexture = surface->resolveTexture ? surface->resolveTexture : surface->texture;
    format = surface->desc.format;
    sourceSlice = surface->slice;
    sourceRect = desc.sourceRect;
    if (sourceRect.right <= sourceRect.left || sourceRect.bottom <= sourceRect.top) {
      sourceRect.right = static_cast<i32>(surface->desc.width);
      sourceRect.bottom = static_cast<i32>(surface->desc.height);
    }
  }

  if (sourceRect.left < 0 || sourceRect.top < 0 || sourceRect.right <= sourceRect.left ||
      sourceRect.bottom <= sourceRect.top) {
    return false;
  }
  const u32 width = static_cast<u32>(sourceRect.right - sourceRect.left);
  const u32 height = static_cast<u32>(sourceRect.bottom - sourceRect.top);
  const u32 bpp = core::bytesPerPixel(format);
  if (!sourceTexture || bpp == 0 || width > std::numeric_limits<u32>::max() / bpp) {
    return false;
  }
  const u32 pitch = width * bpp;
  const std::uint64_t byteCount = static_cast<std::uint64_t>(pitch) * height;
  if (byteCount == 0u || byteCount > std::numeric_limits<std::size_t>::max()) {
    return false;
  }

  void* readbackPtr = nullptr;
  auto readbackBuf = metal_direct::newBufferDirect(device, static_cast<std::size_t>(byteCount),
                                                   MTLResourceStorageModeShared, &readbackPtr);
  if (!readbackBuf || !readbackPtr) {
    return false;
  }
  perf::countMetalBuffer(static_cast<std::size_t>(byteCount));

  (void)queue.flushInitializerUploads();

  ScopedResidencyPin pin(&queue.residencySet());
  pin.pin(sourceTexture.handle);
  pin.pin(readbackBuf.handle);

  auto rec = m4->beginCommandBuffer();
  if (!rec.valid()) return false;
  bool encoded = false;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)rec.commandBuffer;
      id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
      if (comp) {
        [comp barrierAfterQueueStages:MTLStageAll
                         beforeStages:MTLStageBlit
                    visibilityOptions:MTL4VisibilityOptionDevice];
        [comp copyFromTexture:metal_direct::mtlTexture(sourceTexture)
                         sourceSlice:sourceSlice
                         sourceLevel:sourceLevel
                        sourceOrigin:MTLOriginMake(static_cast<NSUInteger>(sourceRect.left),
                                                   static_cast<NSUInteger>(sourceRect.top), 0u)
                          sourceSize:MTLSizeMake(width, height, 1u)
                            toBuffer:metal_direct::mtlBuffer(readbackBuf)
                   destinationOffset:0u
              destinationBytesPerRow:pitch
            destinationBytesPerImage:byteCount];
        [comp endEncoding];
        encoded = true;
      }
    }
  }
  if (!encoded) {
    m4->abortCommandBuffer(rec);
    return false;
  }
  if (!submitMetal4AndWait(queue, rec)) {
    return false;
  }
  pixels.pitch = pitch;
  pixels.bytes.resize(static_cast<std::size_t>(byteCount));
  std::memcpy(pixels.bytes.data(), readbackPtr, pixels.bytes.size());
  return true;
}

bool captureCanonicalD24X8Depth(CommandQueue& queue, resources::Pool& pool,
                                WMT::Reference<WMT::Device> device,
                                const core::BackendLimits& limits, core::SurfaceHandle source,
                                core::CanonicalD24X8Depth& depth) {
  depth = {};
  auto* m4 = queue.metal4();
  if (!m4) return false;
  WMT::Reference<WMT::Texture> sourceTexture;
  core::SurfaceDesc desc{};
  {
    std::lock_guard lock(queue.mutex_);
    const auto* record = pool.findSurface(source.value);
    if (!record || !record->texture || record->resolveTexture) return false;
    desc = record->desc;
    sourceTexture = record->texture;
  }
  const auto physicalFormat = convert::toPixelFormat(core::Format::D24X8, limits);
  if (!device || desc.format != core::Format::D24X8 || !desc.depthStencil || desc.renderTarget ||
      desc.multiSampleType != core::MultiSampleType::None ||
      static_cast<WMTPixelFormat>([metal_direct::mtlTexture(sourceTexture) pixelFormat]) !=
          physicalFormat ||
      !canonicalD24X8PhysicalFormatSupported(physicalFormat)) {
    return false;
  }
  std::uint32_t pitch = 0u;
  std::size_t byteCount = 0u;
  if (!checkedD24X8Layout(desc.width, desc.height, pitch, byteCount)) return false;
  auto pipelines = makeD24X8ConversionPipelines(device, physicalFormat);
  if (!pipelines.read) return false;

  WMTTextureInfo canonicalInfo{};
  canonicalInfo.type = WMTTextureType2D;
  canonicalInfo.pixel_format = WMTPixelFormatR32Float;
  canonicalInfo.width = desc.width;
  canonicalInfo.height = desc.height;
  canonicalInfo.depth = 1u;
  canonicalInfo.mipmap_level_count = 1u;
  canonicalInfo.sample_count = 1u;
  canonicalInfo.array_length = 1u;
  canonicalInfo.options = WMTResourceStorageModePrivate;
  canonicalInfo.usage = WMTTextureUsageRenderTarget;
  auto canonical = metal_direct::newTextureDirect(device, canonicalInfo);
  void* bufferPtr = nullptr;
  auto buffer =
      metal_direct::newBufferDirect(device, byteCount, MTLResourceStorageModeShared, &bufferPtr);
  if (!canonical || !buffer || !bufferPtr) return false;

  void* rawTable = m4->createArgumentTable(0u, 1u, 0u);
  if (!rawTable) return false;

  ScopedResidencyPin pin(&queue.residencySet());
  pin.pin(sourceTexture.handle);
  pin.pin(canonical.handle);
  pin.pin(buffer.handle);

  auto rec = m4->beginCommandBuffer();
  if (!rec.valid()) {
    if (@available(macOS 26.0, *)) {
      [(__bridge id<MTL4ArgumentTable>)rawTable release];
    }
    return false;
  }
  bool encoded = false;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)rec.commandBuffer;
      id<MTL4ArgumentTable> fsTable = (__bridge id<MTL4ArgumentTable>)rawTable;
      MTL4RenderPassDescriptor* pass4 = [[MTL4RenderPassDescriptor alloc] init];
      pass4.colorAttachments[0].texture = metal_direct::mtlTexture(canonical);
      pass4.colorAttachments[0].loadAction = MTLLoadActionDontCare;
      pass4.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTL4RenderCommandEncoder> enc = cb4 ? [cb4 renderCommandEncoderWithDescriptor:pass4] : nil;
      [pass4 release];
      if (enc) {
        [enc barrierAfterQueueStages:MTLStageAll
                        beforeStages:MTLStageFragment
                   visibilityOptions:MTL4VisibilityOptionDevice];
        [fsTable setTexture:[metal_direct::mtlTexture(sourceTexture) gpuResourceID] atIndex:0];
        [enc setArgumentTable:fsTable atStages:MTLRenderStageFragment];
        [enc setRenderPipelineState:metal_direct::mtlRenderPipeline(pipelines.read)];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0u vertexCount:3u];
        [enc endEncoding];

        id<MTL4ComputeCommandEncoder> comp = [cb4 computeCommandEncoder];
        if (comp) {
          [comp barrierAfterQueueStages:MTLStageFragment
                           beforeStages:MTLStageBlit
                      visibilityOptions:MTL4VisibilityOptionDevice];
          [comp copyFromTexture:metal_direct::mtlTexture(canonical)
                           sourceSlice:0u
                           sourceLevel:0u
                          sourceOrigin:MTLOriginMake(0u, 0u, 0u)
                            sourceSize:MTLSizeMake(desc.width, desc.height, 1u)
                              toBuffer:metal_direct::mtlBuffer(buffer)
                     destinationOffset:0u
                destinationBytesPerRow:pitch
              destinationBytesPerImage:byteCount];
          [comp endEncoding];
          encoded = true;
        }
      }
    }
  }
  const bool ok = encoded ? submitMetal4AndWait(queue, rec) : (m4->abortCommandBuffer(rec), false);
  if (@available(macOS 26.0, *)) {
    [(__bridge id<MTL4ArgumentTable>)rawTable release];
  }
  if (!ok) return false;

  try {
    depth.bytes.resize(byteCount);
  } catch (...) {
    return false;
  }
  std::memcpy(depth.bytes.data(), bufferPtr, byteCount);
  depth.version = core::kCanonicalD24X8DepthVersion1;
  depth.width = desc.width;
  depth.height = desc.height;
  depth.pitch = pitch;
  depth.physicalFormat = static_cast<std::uint32_t>(physicalFormat);
  return true;
}

bool seedCanonicalD24X8Depth(CommandQueue& queue, resources::Pool& pool,
                             WMT::Reference<WMT::Device> device, const core::BackendLimits& limits,
                             core::SurfaceHandle destination,
                             const core::CanonicalD24X8Depth& depth) {
  auto* m4 = queue.metal4();
  if (!m4) return false;
  WMT::Reference<WMT::Texture> destinationTexture;
  core::SurfaceDesc desc{};
  {
    std::lock_guard lock(queue.mutex_);
    const auto* record = pool.findSurface(destination.value);
    if (!record || !record->texture || record->resolveTexture) return false;
    desc = record->desc;
    destinationTexture = record->texture;
  }
  const auto physicalFormat = convert::toPixelFormat(core::Format::D24X8, limits);
  std::uint32_t pitch = 0u;
  std::size_t byteCount = 0u;
  if (!device || desc.format != core::Format::D24X8 || !desc.depthStencil || desc.renderTarget ||
      desc.multiSampleType != core::MultiSampleType::None ||
      static_cast<WMTPixelFormat>([metal_direct::mtlTexture(destinationTexture) pixelFormat]) !=
          physicalFormat ||
      depth.version != core::kCanonicalD24X8DepthVersion1 || depth.width != desc.width ||
      depth.height != desc.height || !canonicalD24X8PhysicalFormatSupported(physicalFormat) ||
      !checkedD24X8Layout(desc.width, desc.height, pitch, byteCount) || depth.pitch != pitch ||
      depth.bytes.size() != byteCount) {
    return false;
  }
  auto pipelines = makeD24X8ConversionPipelines(device, physicalFormat);
  if (!pipelines.write || !pipelines.depthState) return false;
  WMTTextureInfo uploadInfo{};
  uploadInfo.type = WMTTextureType2D;
  uploadInfo.pixel_format = WMTPixelFormatR32Float;
  uploadInfo.width = desc.width;
  uploadInfo.height = desc.height;
  uploadInfo.depth = 1u;
  uploadInfo.mipmap_level_count = 1u;
  uploadInfo.sample_count = 1u;
  uploadInfo.array_length = 1u;
  uploadInfo.options = WMTResourceStorageModeShared;
  uploadInfo.usage = WMTTextureUsageShaderRead;
  auto upload = metal_direct::newTextureDirect(device, uploadInfo);
  if (!upload) return false;
  [metal_direct::mtlTexture(upload) replaceRegion:MTLRegionMake2D(0u, 0u, desc.width, desc.height)
                                      mipmapLevel:0u
                                        withBytes:depth.bytes.data()
                                      bytesPerRow:pitch];

  void* rawTable = m4->createArgumentTable(0u, 1u, 0u);
  if (!rawTable) return false;

  ScopedResidencyPin pin(&queue.residencySet());
  pin.pin(upload.handle);
  pin.pin(destinationTexture.handle);

  auto rec = m4->beginCommandBuffer();
  if (!rec.valid()) {
    if (@available(macOS 26.0, *)) {
      [(__bridge id<MTL4ArgumentTable>)rawTable release];
    }
    return false;
  }
  bool encoded = false;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)rec.commandBuffer;
      id<MTL4ArgumentTable> fsTable = (__bridge id<MTL4ArgumentTable>)rawTable;
      MTL4RenderPassDescriptor* pass4 = [[MTL4RenderPassDescriptor alloc] init];
      pass4.depthAttachment.texture = metal_direct::mtlTexture(destinationTexture);
      pass4.depthAttachment.loadAction = MTLLoadActionDontCare;
      pass4.depthAttachment.storeAction = MTLStoreActionStore;
      id<MTL4RenderCommandEncoder> enc = cb4 ? [cb4 renderCommandEncoderWithDescriptor:pass4] : nil;
      [pass4 release];
      if (enc) {
        [enc barrierAfterQueueStages:MTLStageAll
                        beforeStages:MTLStageFragment
                   visibilityOptions:MTL4VisibilityOptionDevice];
        [fsTable setTexture:[metal_direct::mtlTexture(upload) gpuResourceID] atIndex:0];
        [enc setArgumentTable:fsTable atStages:MTLRenderStageFragment];
        [enc setRenderPipelineState:metal_direct::mtlRenderPipeline(pipelines.write)];
        [enc setDepthStencilState:metal_direct::mtlDepthStencil(pipelines.depthState)];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0u vertexCount:3u];
        [enc endEncoding];
        encoded = true;
      }
    }
  }
  const bool ok = encoded ? submitMetal4AndWait(queue, rec) : (m4->abortCommandBuffer(rec), false);
  if (@available(macOS 26.0, *)) {
    [(__bridge id<MTL4ArgumentTable>)rawTable release];
  }
  return ok;
}

}  // namespace dxmt9::encoders
