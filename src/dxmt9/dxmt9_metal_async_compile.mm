#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_metal_async_compile.hpp"
#include "dxmt9_metal_direct.hpp"
#include "../winemetal/unix/winemetal_shader_compile_profile.hpp"

#include <cstdlib>
#include <cstring>
#include <dispatch/dispatch.h>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace dxmt9::metal_async {

namespace {

bool envFlag(const char* name) noexcept {
  const char* env = std::getenv(name);
  return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
}

std::mutex& binaryArchiveMutex() {
  static std::mutex m;
  return m;
}

// Per-MTLDevice cached Metal 4 MTL4Compiler (NS_SWIFT_SENDABLE / thread-safe).
// Retained for process lifetime alongside MTLDevice.
API_AVAILABLE(macos(26.0))
id<MTL4Compiler> getOrCreateMetal4Compiler(id<MTLDevice> mtlDevice) {
  if (!mtlDevice) {
    return nil;
  }
  static std::mutex compilerMutex;
  static std::unordered_map<const void*, id<MTL4Compiler>> compilers;
  const void* key = (__bridge const void*)mtlDevice;
  {
    std::lock_guard lock(compilerMutex);
    if (auto it = compilers.find(key); it != compilers.end()) {
      return it->second;
    }
  }
  MTL4CompilerDescriptor* desc = [[MTL4CompilerDescriptor alloc] init];
  desc.label = @"dxmt9.mtl4_compiler";
  NSError* err = nil;
  id<MTL4Compiler> created = [mtlDevice newCompilerWithDescriptor:desc error:&err];
  [desc release];
  if (!created) {
    return nil;
  }
  std::lock_guard lock(compilerMutex);
  auto [it, inserted] = compilers.emplace(key, created);
  if (!inserted) {
    [created release];
    return it->second;
  }
  return created;
}

MTLPixelFormat toMetalPixelFormat(enum WMTPixelFormat format) noexcept {
  return static_cast<MTLPixelFormat>(format & ~WMTPixelFormatCustomSwizzle);
}

MTLCompileOptions* newCompileOptions() {
  constexpr auto profile = dxmt9::shader::kCompileProfile;
  MTLCompileOptions* options = [MTLCompileOptions new];
  options.languageVersion = static_cast<MTLLanguageVersion>(profile.languageVersion);
  options.mathMode = static_cast<MTLMathMode>(profile.mathMode);
  options.mathFloatingPointFunctions =
      static_cast<MTLMathFloatingPointFunctions>(profile.mathFunctions);
  options.preserveInvariance = profile.preserveInvariance;
  return options;
}

MTLVertexFormat toMetalVertexFormat(shaders::VertexAttrMetalFormat fmt) noexcept {
  switch (fmt) {
    case shaders::VertexAttrMetalFormat::Float:
      return MTLVertexFormatFloat;
    case shaders::VertexAttrMetalFormat::Float2:
      return MTLVertexFormatFloat2;
    case shaders::VertexAttrMetalFormat::Float3:
      return MTLVertexFormatFloat3;
    case shaders::VertexAttrMetalFormat::Float4:
      return MTLVertexFormatFloat4;
    case shaders::VertexAttrMetalFormat::UChar4NormalizedBGRA:
      return MTLVertexFormatUChar4Normalized_BGRA;
    case shaders::VertexAttrMetalFormat::UChar4:
      return MTLVertexFormatUChar4;
    case shaders::VertexAttrMetalFormat::Short2:
      return MTLVertexFormatShort2;
    case shaders::VertexAttrMetalFormat::Short4:
      return MTLVertexFormatShort4;
    case shaders::VertexAttrMetalFormat::UChar4Normalized:
      return MTLVertexFormatUChar4Normalized;
    case shaders::VertexAttrMetalFormat::Short2Normalized:
      return MTLVertexFormatShort2Normalized;
    case shaders::VertexAttrMetalFormat::Short4Normalized:
      return MTLVertexFormatShort4Normalized;
    case shaders::VertexAttrMetalFormat::UShort2Normalized:
      return MTLVertexFormatUShort2Normalized;
    case shaders::VertexAttrMetalFormat::UShort4Normalized:
      return MTLVertexFormatUShort4Normalized;
    case shaders::VertexAttrMetalFormat::UInt:
      return MTLVertexFormatUInt;
    case shaders::VertexAttrMetalFormat::Int1010102Normalized:
      return MTLVertexFormatInt1010102Normalized;
    case shaders::VertexAttrMetalFormat::Half2:
      return MTLVertexFormatHalf2;
    case shaders::VertexAttrMetalFormat::Half4:
      return MTLVertexFormatHalf4;
    default:
      return MTLVertexFormatInvalid;
  }
}

MTLRenderPipelineDescriptor* newRenderPipelineDescriptor(
    const WMTRenderPipelineInfo& info, WMT::BinaryArchive archive,
    const shaders::VertexDescriptorSpec* vertexDescriptor = nullptr) {
  MTLRenderPipelineDescriptor* desc = [[MTLRenderPipelineDescriptor alloc] init];
  if (!desc) {
    return nil;
  }
  for (unsigned i = 0; i < 8u; ++i) {
    desc.colorAttachments[i].pixelFormat = toMetalPixelFormat(info.colors[i].pixel_format);
    desc.colorAttachments[i].blendingEnabled = info.colors[i].blending_enabled;
    desc.colorAttachments[i].writeMask = static_cast<MTLColorWriteMask>(info.colors[i].write_mask);
    desc.colorAttachments[i].alphaBlendOperation =
        static_cast<MTLBlendOperation>(info.colors[i].alpha_blend_operation);
    desc.colorAttachments[i].rgbBlendOperation =
        static_cast<MTLBlendOperation>(info.colors[i].rgb_blend_operation);
    desc.colorAttachments[i].sourceRGBBlendFactor =
        static_cast<MTLBlendFactor>(info.colors[i].src_rgb_blend_factor);
    desc.colorAttachments[i].sourceAlphaBlendFactor =
        static_cast<MTLBlendFactor>(info.colors[i].src_alpha_blend_factor);
    desc.colorAttachments[i].destinationRGBBlendFactor =
        static_cast<MTLBlendFactor>(info.colors[i].dst_rgb_blend_factor);
    desc.colorAttachments[i].destinationAlphaBlendFactor =
        static_cast<MTLBlendFactor>(info.colors[i].dst_alpha_blend_factor);
  }
  for (unsigned i = 0; i < 31u; ++i) {
    if (info.immutable_vertex_buffers & (1u << i)) {
      desc.vertexBuffers[i].mutability = MTLMutabilityImmutable;
    }
    if (info.immutable_fragment_buffers & (1u << i)) {
      desc.fragmentBuffers[i].mutability = MTLMutabilityImmutable;
    }
  }
  desc.depthAttachmentPixelFormat = toMetalPixelFormat(info.depth_pixel_format);
  desc.stencilAttachmentPixelFormat = toMetalPixelFormat(info.stencil_pixel_format);
  desc.alphaToCoverageEnabled = info.alpha_to_coverage_enabled;
  desc.rasterizationEnabled = info.rasterization_enabled;
  desc.rasterSampleCount = info.raster_sample_count;
  desc.inputPrimitiveTopology =
      static_cast<MTLPrimitiveTopologyClass>(info.input_primitive_topology);
  desc.tessellationPartitionMode =
      static_cast<MTLTessellationPartitionMode>(info.tessellation_partition_mode);
  desc.tessellationFactorStepFunction =
      static_cast<MTLTessellationFactorStepFunction>(info.tessellation_factor_step);
  desc.tessellationOutputWindingOrder =
      static_cast<MTLWinding>(info.tessellation_output_winding_order);
  desc.maxTessellationFactor = info.max_tessellation_factor;
  desc.vertexFunction = (__bridge id<MTLFunction>)(void*)info.vertex_function;
  desc.fragmentFunction = (__bridge id<MTLFunction>)(void*)info.fragment_function;
  if (vertexDescriptor && vertexDescriptor->attributeCount > 0u) {
    MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
    for (std::uint8_t i = 0; i < vertexDescriptor->attributeCount; ++i) {
      const auto& a = vertexDescriptor->attributes[i];
      MTLVertexAttributeDescriptor* ad = vd.attributes[a.attrIndex];
      ad.format = toMetalVertexFormat(a.format);
      ad.offset = a.offset;
      ad.bufferIndex = a.bufferIndex;
    }
    for (std::uint8_t i = 0; i < vertexDescriptor->layoutCount; ++i) {
      const auto& l = vertexDescriptor->layouts[i];
      MTLVertexBufferLayoutDescriptor* ld = vd.layouts[l.bufferIndex];
      ld.stride = (l.stride == 0u) ? MTLBufferLayoutStrideDynamic : l.stride;
      ld.stepFunction = (l.stepFunction == shaders::kVertexStepPerInstance)
                            ? MTLVertexStepFunctionPerInstance
                            : MTLVertexStepFunctionPerVertex;
      ld.stepRate = (l.stepFunction == shaders::kVertexStepPerInstance)
                        ? std::max<std::uint32_t>(1u, l.stepRate)
                        : 1u;
    }
    desc.vertexDescriptor = vd;
  }
  if (archive) {
    id<MTLBinaryArchive> mtlArchive = (__bridge id<MTLBinaryArchive>)(void*)archive.handle;
    if (mtlArchive) {
      desc.binaryArchives = @[ mtlArchive ];
    }
  }
  return desc;
}

struct AsyncLibContext {
  WMT::Reference<WMT::Device> device;
  std::function<void(WMT::Reference<WMT::Library>)> onDone;
};

struct AsyncPsoContext {
  WMT::Reference<WMT::Device> device;
  WMT::Reference<WMT::Function> vertexFunction;
  WMT::Reference<WMT::Function> fragmentFunction;
  WMT::Reference<WMT::BinaryArchive> archive;
  MTLRenderPipelineDescriptor* descriptor = nil;
  std::function<void(WMT::Reference<WMT::RenderPipelineState>, bool archiveHit)> onDone;

  ~AsyncPsoContext() {
    if (descriptor) {
      [descriptor release];
      descriptor = nil;
    }
  }
};

}  // namespace

bool useDirectAsyncMetalCompile() noexcept {
  static const bool enabled =
      !envFlag("DXMT9_SYNC_PSO_COMPILE") && !envFlag("MTL_CAPTURE_ENABLED") &&
      !envFlag("METAL_CAPTURE_ENABLED") && !envFlag("DXMT9_TRACE_PIPELINE_BUILD") &&
      !envFlag("DXMT_TRACE_QUEUE") && !envFlag("DXMT_DUMP_SHADER_DIR");
  return enabled;
}

WMT::Reference<WMT::Library> compileLibrarySync(WMT::Device device, const std::string& source) {
  id<MTLDevice> mtlDevice = metal_direct::mtlDevice(device);
  if (!mtlDevice || source.empty()) {
    return {};
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4Compiler> compiler = getOrCreateMetal4Compiler(mtlDevice);
      NSString* nsSrc = [[NSString alloc] initWithBytes:source.data()
                                                 length:source.size()
                                               encoding:NSUTF8StringEncoding];
      if (!compiler || !nsSrc) {
        if (nsSrc) [nsSrc release];
        return {};
      }
      MTLCompileOptions* options = newCompileOptions();
      MTL4LibraryDescriptor* libDesc = [[MTL4LibraryDescriptor alloc] init];
      libDesc.source = nsSrc;
      libDesc.options = options;
      NSError* error = nil;
      id<MTLLibrary> lib = [compiler newLibraryWithDescriptor:libDesc error:&error];
      [libDesc release];
      [options release];
      [nsSrc release];
      return metal_direct::adoptNewRetained<WMT::Library>(lib);
    }
  }
  return {};
}

void compileLibraryAsync(WMT::Reference<WMT::Device> device, std::string source,
                         std::function<void(WMT::Reference<WMT::Library>)> onDone) {
  if (!device || source.empty()) {
    if (onDone) onDone({});
    return;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> mtlDevice = metal_direct::mtlDevice(WMT::Device{device.handle});
      id<MTL4Compiler> compiler = getOrCreateMetal4Compiler(mtlDevice);
      NSString* nsSrc = [[NSString alloc] initWithBytes:source.data()
                                                 length:source.size()
                                               encoding:NSUTF8StringEncoding];
      if (!compiler || !nsSrc) {
        if (nsSrc) [nsSrc release];
        if (onDone) onDone({});
        return;
      }
      MTLCompileOptions* options = newCompileOptions();
      MTL4LibraryDescriptor* libDesc = [[MTL4LibraryDescriptor alloc] init];
      libDesc.source = nsSrc;
      libDesc.options = options;
      auto* ctx = new AsyncLibContext{std::move(device), std::move(onDone)};
      (void)[compiler newLibraryWithDescriptor:libDesc
                             completionHandler:^(id<MTLLibrary> library, NSError* error) {
                               (void)error;
                               WMT::Reference<WMT::Library> ref =
                                   metal_direct::adoptAutoreleasedRetained<WMT::Library>(library);
                               if (ctx->onDone) {
                                 ctx->onDone(std::move(ref));
                               }
                               delete ctx;
                             }];
      [libDesc release];
      [options release];
      [nsSrc release];
    }
    return;
  }
  if (onDone) onDone({});
}

void compileRenderPipelineAsync(
    WMT::Reference<WMT::Device> device, WMT::Reference<WMT::Function> vertexFunction,
    WMT::Reference<WMT::Function> fragmentFunction, WMTRenderPipelineInfo info,
    WMT::Reference<WMT::BinaryArchive> archive,
    std::function<void(WMT::Reference<WMT::RenderPipelineState>, bool archiveHit)> onDone,
    std::optional<shaders::VertexDescriptorSpec> vertexDescriptor) {
  if (!device || !vertexFunction) {
    if (onDone) onDone({}, false);
    return;
  }
  @autoreleasepool {
    id<MTLDevice> mtlDevice = metal_direct::mtlDevice(WMT::Device{device.handle});
    info.vertex_function = vertexFunction.handle;
    info.fragment_function = fragmentFunction ? fragmentFunction.handle : NULL_OBJECT_HANDLE;
    const shaders::VertexDescriptorSpec* vdPtr =
        (vertexDescriptor && vertexDescriptor->attributeCount > 0u) ? &*vertexDescriptor : nullptr;
    const bool archiveEligible = bool(archive) && bool(fragmentFunction);
    MTLRenderPipelineDescriptor* desc = newRenderPipelineDescriptor(
        info, archiveEligible ? WMT::BinaryArchive{archive.handle} : WMT::BinaryArchive{}, vdPtr);
    if (!mtlDevice || !desc) {
      if (desc) [desc release];
      if (onDone) onDone({}, false);
      return;
    }

    if (archiveEligible) {
      NSError* hitError = nil;
      id<MTLRenderPipelineState> hitPso =
          [mtlDevice newRenderPipelineStateWithDescriptor:desc
                                                  options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                               reflection:nil
                                                    error:&hitError];
      if (hitPso) {
        auto ref = metal_direct::adoptNewRetained<WMT::RenderPipelineState>(hitPso);
        [desc release];
        if (onDone) {
          onDone(std::move(ref), true);
        }
        return;
      }
      desc.binaryArchives = nil;
    }

    auto* ctx = new AsyncPsoContext{
        std::move(device),
        std::move(vertexFunction),
        std::move(fragmentFunction),
        archiveEligible ? std::move(archive) : WMT::Reference<WMT::BinaryArchive>{},
        desc,
        std::move(onDone),
    };

    [mtlDevice
        newRenderPipelineStateWithDescriptor:desc
                                     options:MTLPipelineOptionNone
                           completionHandler:^(id<MTLRenderPipelineState> pso,
                                               MTLRenderPipelineReflection* reflection,
                                               NSError* error) {
                             (void)reflection;
                             (void)error;
                             const bool psoOk = (pso != nil);
                             auto ref =
                                 metal_direct::adoptAutoreleasedRetained<WMT::RenderPipelineState>(
                                     pso);
                             // Unblock the waiting draw thread BEFORE serializing into
                             // the binary archive so archive mutex contention never stalls
                             // PSO readiness.
                             if (ctx->onDone) {
                               ctx->onDone(std::move(ref), false);
                             }
                             if (psoOk && ctx->archive && ctx->descriptor.vertexFunction != nil &&
                                 ctx->descriptor.fragmentFunction != nil) {
                               NSError* archErr = nil;
                               std::lock_guard<std::mutex> archiveLock(binaryArchiveMutex());
                               id<MTLBinaryArchive> mtlArchive =
                                   (__bridge id<MTLBinaryArchive>)(void*)ctx->archive.handle;
                               [mtlArchive addRenderPipelineFunctionsWithDescriptor:ctx->descriptor
                                                                              error:&archErr];
                             }
                             delete ctx;
                           }];
  }
}

WMT::Reference<WMT::RenderPipelineState> compileRenderPipelineSync(
    WMT::Device device, const WMTRenderPipelineInfo& info, WMT::BinaryArchive archive,
    bool& outArchiveHit, const shaders::VertexDescriptorSpec* vertexDescriptor) {
  outArchiveHit = false;
  if (!device) {
    return {};
  }
  @autoreleasepool {
    id<MTLDevice> mtlDevice = metal_direct::mtlDevice(device);
    const bool archiveEligible = bool(archive) && info.fragment_function != NULL_OBJECT_HANDLE;
    MTLRenderPipelineDescriptor* desc = newRenderPipelineDescriptor(
        info, archiveEligible ? archive : WMT::BinaryArchive{}, vertexDescriptor);
    if (!mtlDevice || !desc) {
      if (desc) [desc release];
      return {};
    }

    if (archiveEligible) {
      NSError* hitError = nil;
      id<MTLRenderPipelineState> hitPso =
          [mtlDevice newRenderPipelineStateWithDescriptor:desc
                                                  options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                               reflection:nil
                                                    error:&hitError];
      if (hitPso) {
        outArchiveHit = true;
        [desc release];
        return metal_direct::adoptNewRetained<WMT::RenderPipelineState>(hitPso);
      }
      desc.binaryArchives = nil;
    }

    NSError* compileError = nil;
    id<MTLRenderPipelineState> compiledPso =
        [mtlDevice newRenderPipelineStateWithDescriptor:desc
                                                options:MTLPipelineOptionNone
                                             reflection:nil
                                                  error:&compileError];

    if (compiledPso && archiveEligible && desc.vertexFunction != nil &&
        desc.fragmentFunction != nil) {
      NSError* archErr = nil;
      std::lock_guard<std::mutex> archiveLock(binaryArchiveMutex());
      id<MTLBinaryArchive> mtlArchive = (__bridge id<MTLBinaryArchive>)(void*)archive.handle;
      [mtlArchive addRenderPipelineFunctionsWithDescriptor:desc error:&archErr];
    }
    [desc release];
    return metal_direct::adoptNewRetained<WMT::RenderPipelineState>(compiledPso);
  }
}

bool serializeBinaryArchive(WMT::BinaryArchive archive, const std::string& path,
                            std::string& errorOut) {
  errorOut.clear();
  if (!archive || path.empty()) {
    return false;
  }
  @autoreleasepool {
    NSString* nsPath = [NSString stringWithUTF8String:path.c_str()];
    NSURL* nsUrl = nsPath ? [NSURL fileURLWithPath:nsPath] : nil;
    id<MTLBinaryArchive> mtlArchive = (__bridge id<MTLBinaryArchive>)(void*)archive.handle;
    if (!nsUrl || !mtlArchive) {
      errorOut = "invalid archive or path";
      return false;
    }
    NSError* err = nil;
    bool ok = false;
    {
      std::lock_guard<std::mutex> archiveLock(binaryArchiveMutex());
      ok = [mtlArchive serializeToURL:nsUrl error:&err] == YES;
    }
    if (!ok) {
      errorOut =
          err && err.localizedDescription ? err.localizedDescription.UTF8String : "unknown error";
    }
    return ok;
  }
}

}  // namespace dxmt9::metal_async
