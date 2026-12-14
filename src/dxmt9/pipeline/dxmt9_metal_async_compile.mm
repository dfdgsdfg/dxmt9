#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_metal_async_compile.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "dxmt9_shader_compile_profile.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <dispatch/dispatch.h>
#include <limits>
#include <memory>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dxmt9::metal_async {

namespace {

bool regularFileExists(const std::string& path) noexcept {
  if (path.empty()) return false;
  struct stat st{};
  return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

MTLPixelFormat toMetalPixelFormat(metal_base::PixelFormat format) noexcept {
  return static_cast<MTLPixelFormat>(
      std::to_underlying(format & ~metal_base::PixelFormat::CustomSwizzle));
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

// Reader-writer gate separating concurrent MTL4Compiler jobs (readers) from
// MTL4PipelineDataSetSerializer::serializeAsArchiveAndFlushToURL: (writer).
// Concurrent compiles on the same MTL4Compiler are safe, but flushing the
// attached serializer while a compiler request is in flight causes a null
// dereference inside -[_MTLBinaryArchive newArchiverIdWithBinaryKey:...].
struct SerializerGate {
  std::mutex mutex;
  std::condition_variable cv;
  std::uint32_t activeReaders = 0;
  std::uint32_t waitingWriters = 0;
  bool writerActive = false;

  void acquireRead() {
    std::unique_lock lock(mutex);
    cv.wait(lock, [&]() { return !writerActive && waitingWriters == 0u; });
    ++activeReaders;
  }

  void releaseRead() {
    bool notify = false;
    {
      std::lock_guard lock(mutex);
      if (activeReaders > 0u) {
        --activeReaders;
      }
      notify = (activeReaders == 0u && waitingWriters > 0u);
    }
    if (notify) {
      cv.notify_all();
    }
  }

  void acquireWrite() {
    std::unique_lock lock(mutex);
    ++waitingWriters;
    cv.wait(lock, [&]() { return !writerActive && activeReaders == 0u; });
    --waitingWriters;
    writerActive = true;
  }

  void releaseWrite() {
    {
      std::lock_guard lock(mutex);
      writerActive = false;
    }
    cv.notify_all();
  }
};

struct SerializerReadGuard {
  SerializerGate& gate;
  explicit SerializerReadGuard(SerializerGate& g) : gate(g) { gate.acquireRead(); }
  ~SerializerReadGuard() { gate.releaseRead(); }
  SerializerReadGuard(const SerializerReadGuard&) = delete;
  SerializerReadGuard& operator=(const SerializerReadGuard&) = delete;
};

struct SerializerWriteGuard {
  SerializerGate& gate;
  explicit SerializerWriteGuard(SerializerGate& g) : gate(g) { gate.acquireWrite(); }
  ~SerializerWriteGuard() { gate.releaseWrite(); }
  SerializerWriteGuard(const SerializerWriteGuard&) = delete;
  SerializerWriteGuard& operator=(const SerializerWriteGuard&) = delete;
};

// Per-MTLDevice Metal 4 compiler + pipeline dataset serializer +
// shared trivial noop fragment library for depth-only rasterizing PSOs.
// Retained for process lifetime alongside MTLDevice.
struct API_AVAILABLE(macos(26.0)) Metal4CompilerBundle {
  id<MTL4Compiler> compiler = nil;
  id<MTL4PipelineDataSetSerializer> serializer = nil;
  id<MTLLibrary> noopFsLibrary = nil;
  SerializerGate serializerGate;

  ~Metal4CompilerBundle() {
    if (noopFsLibrary) [noopFsLibrary release];
    if (compiler) [compiler release];
    if (serializer) [serializer release];
  }
};

API_AVAILABLE(macos(26.0))
Metal4CompilerBundle* getOrCreateMetal4CompilerBundle(id<MTLDevice> mtlDevice) {
  if (!mtlDevice) {
    return nullptr;
  }
  static std::mutex bundleMutex;
  static std::unordered_map<const void*, Metal4CompilerBundle*> bundles;
  const void* key = metal_direct::objcConstRawPtr(mtlDevice);
  {
    std::lock_guard lock(bundleMutex);
    if (auto it = bundles.find(key); it != bundles.end()) {
      return it->second;
    }
  }
  MTL4PipelineDataSetSerializerDescriptor* serDesc =
      [[MTL4PipelineDataSetSerializerDescriptor alloc] init];
  serDesc.configuration = MTL4PipelineDataSetSerializerConfigurationCaptureBinaries;
  id<MTL4PipelineDataSetSerializer> serializer =
      [mtlDevice newPipelineDataSetSerializerWithDescriptor:serDesc];
  [serDesc release];

  MTL4CompilerDescriptor* compDesc = [[MTL4CompilerDescriptor alloc] init];
  compDesc.label = @"dxmt9.mtl4_compiler";
  compDesc.pipelineDataSetSerializer = serializer;
  NSError* err = nil;
  id<MTL4Compiler> compiler = [mtlDevice newCompilerWithDescriptor:compDesc error:&err];
  [compDesc release];
  if (!compiler) {
    if (serializer) [serializer release];
    return nullptr;
  }

  // Compile one shared trivial fragment function so depth-only rasterizing
  // passes satisfy Metal 4's non-nil fragmentFunctionDescriptor requirement
  // AND become 100% archive-eligible in MTL4Archive.
  id<MTLLibrary> noopLib = nil;
  {
    MTLCompileOptions* opts = newCompileOptions();
    MTL4LibraryDescriptor* libDesc = [[MTL4LibraryDescriptor alloc] init];
    libDesc.source = @"#include <metal_stdlib>\nfragment void dxmt9_noop_fs() {}\n";
    libDesc.options = opts;
    NSError* noopErr = nil;
    noopLib = [compiler newLibraryWithDescriptor:libDesc error:&noopErr];
    [libDesc release];
    [opts release];
  }

  auto bundle = std::make_unique<Metal4CompilerBundle>();
  bundle->compiler = compiler;
  bundle->serializer = serializer;
  bundle->noopFsLibrary = noopLib;
  std::lock_guard lock(bundleMutex);
  auto [it, inserted] = bundles.emplace(key, bundle.get());
  if (!inserted) {
    return it->second;
  }
  return bundle.release();
}

// Multi-generation companion delta archive registry: maps a base
// id<MTL4Archive> pointer to its companion delta archives loaded from
// `path + ".delta.0"` .. `".delta.3"`.
// Multi-gen deltas prevent a warm run with 1-2 late misses from clobbering
// prior warm sessions' delta archives.
constexpr std::uint32_t kMaxDeltaArchiveSlots = 4u;

API_AVAILABLE(macos(26.0))
std::mutex& deltaArchiveMutex() {
  static std::mutex m;
  return m;
}

API_AVAILABLE(macos(26.0))
std::unordered_map<const void*, std::vector<id<MTL4Archive>>>& deltaArchiveMap() {
  static std::unordered_map<const void*, std::vector<id<MTL4Archive>>> map;
  return map;
}

std::string deltaSlotPath(const std::string& basePath, std::uint32_t slot) {
  return basePath + ".delta." + std::to_string(slot);
}

// Picks one delta slot per (process, basePath) so milestone saves and shutdown
// save within the same session update the same slot without overwriting deltas
// produced by earlier warm sessions.
std::string sessionDeltaPathFor(const std::string& basePath) {
  static std::mutex sessionMutex;
  static std::unordered_map<std::string, std::string> chosenPaths;
  std::lock_guard lock(sessionMutex);
  if (auto it = chosenPaths.find(basePath); it != chosenPaths.end()) {
    return it->second;
  }
  std::uint32_t chosenSlot = 0u;
  bool foundEmpty = false;
  std::time_t oldestMtime = std::numeric_limits<std::time_t>::max();
  for (std::uint32_t slot = 0u; slot < kMaxDeltaArchiveSlots; ++slot) {
    const std::string candidate = deltaSlotPath(basePath, slot);
    struct stat st{};
    if (::stat(candidate.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
      chosenSlot = slot;
      foundEmpty = true;
      break;
    }
    if (st.st_mtime < oldestMtime) {
      oldestMtime = st.st_mtime;
      chosenSlot = slot;
    }
  }
  (void)foundEmpty;
  std::string result = deltaSlotPath(basePath, chosenSlot);
  chosenPaths.emplace(basePath, result);
  return result;
}

API_AVAILABLE(macos(26.0))
std::vector<id<MTL4Archive>> lookupDeltaArchives(id<MTL4Archive> base) {
  if (!base) return {};
  std::lock_guard lock(deltaArchiveMutex());
  if (auto it = deltaArchiveMap().find(metal_direct::objcConstRawPtr(base));
      it != deltaArchiveMap().end()) {
    return it->second;
  }
  return {};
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

API_AVAILABLE(macos(26.0))
MTL4FunctionDescriptor* makeMetal4FunctionDescriptor(id<MTLLibrary> lib, const std::string& name,
                                                     const Metal4FragmentConstants* fc = nullptr) {
  if (!lib || name.empty()) {
    return nil;
  }
  NSString* nsName = [NSString stringWithUTF8String:name.c_str()];
  if (!nsName) {
    return nil;
  }
  MTL4LibraryFunctionDescriptor* baseDesc = [[MTL4LibraryFunctionDescriptor alloc] init];
  baseDesc.library = lib;
  baseDesc.name = nsName;
  if (!fc || !fc->active) {
    return baseDesc;
  }
  MTLFunctionConstantValues* cv = [[MTLFunctionConstantValues alloc] init];
  const std::uint32_t alphaTest = fc->alphaTestFunc;
  const std::uint32_t fog = fc->fogConfig;
  [cv setConstantValue:&alphaTest type:MTLDataTypeUInt atIndex:1];
  [cv setConstantValue:&fog type:MTLDataTypeUInt atIndex:2];
  MTL4SpecializedFunctionDescriptor* specDesc = [[MTL4SpecializedFunctionDescriptor alloc] init];
  specDesc.functionDescriptor = baseDesc;
  specDesc.constantValues = cv;
  [baseDesc release];
  [cv release];
  return specDesc;
}

API_AVAILABLE(macos(26.0))
MTL4RenderPipelineDescriptor* newMetal4RenderPipelineDescriptor(
    Metal4CompilerBundle* bundle, const Metal4RenderStageFunctions& stages,
    const metal_base::RenderPipelineDesc& info,
    const shaders::VertexDescriptorSpec* vertexDescriptor = nullptr) {
  if (!bundle || !stages.vertexLibrary) {
    return nil;
  }
  MTL4RenderPipelineDescriptor* desc = [[MTL4RenderPipelineDescriptor alloc] init];
  if (!desc) {
    return nil;
  }
  for (unsigned i = 0; i < 8u; ++i) {
    MTL4RenderPipelineColorAttachmentDescriptor* ca = desc.colorAttachments[i];
    ca.pixelFormat = toMetalPixelFormat(info.colors[i].pixel_format);
    ca.blendingState =
        info.colors[i].blending_enabled ? MTL4BlendStateEnabled : MTL4BlendStateDisabled;
    ca.writeMask = static_cast<MTLColorWriteMask>(info.colors[i].write_mask);
    ca.alphaBlendOperation = static_cast<MTLBlendOperation>(info.colors[i].alpha_blend_operation);
    ca.rgbBlendOperation = static_cast<MTLBlendOperation>(info.colors[i].rgb_blend_operation);
    ca.sourceRGBBlendFactor = static_cast<MTLBlendFactor>(info.colors[i].src_rgb_blend_factor);
    ca.sourceAlphaBlendFactor = static_cast<MTLBlendFactor>(info.colors[i].src_alpha_blend_factor);
    ca.destinationRGBBlendFactor = static_cast<MTLBlendFactor>(info.colors[i].dst_rgb_blend_factor);
    ca.destinationAlphaBlendFactor =
        static_cast<MTLBlendFactor>(info.colors[i].dst_alpha_blend_factor);
  }
  desc.alphaToCoverageState = info.alpha_to_coverage_enabled ? MTL4AlphaToCoverageStateEnabled
                                                             : MTL4AlphaToCoverageStateDisabled;
  desc.rasterizationEnabled = info.rasterization_enabled ? YES : NO;
  desc.rasterSampleCount = std::max<NSUInteger>(1u, info.raster_sample_count);
  desc.inputPrimitiveTopology =
      static_cast<MTLPrimitiveTopologyClass>(info.input_primitive_topology);
  if (stages.colorAttachmentMappingInherited) {
    desc.colorAttachmentMappingState = MTL4LogicalToPhysicalColorAttachmentMappingStateInherited;
  }

  id<MTLLibrary> vsLib =
      metal_direct::mtlLibrary(metal_base::MtlLibraryRef{stages.vertexLibrary.handle});
  MTL4FunctionDescriptor* vsDesc = makeMetal4FunctionDescriptor(vsLib, stages.vertexName, nullptr);
  if (!vsDesc) {
    [desc release];
    return nil;
  }
  desc.vertexFunctionDescriptor = vsDesc;
  [vsDesc release];

  if (stages.fragmentLibrary) {
    id<MTLLibrary> fsLib =
        metal_direct::mtlLibrary(metal_base::MtlLibraryRef{stages.fragmentLibrary.handle});
    MTL4FunctionDescriptor* fsDesc =
        makeMetal4FunctionDescriptor(fsLib, stages.fragmentName, &stages.fragmentConstants);
    if (!fsDesc) {
      [desc release];
      return nil;
    }
    desc.fragmentFunctionDescriptor = fsDesc;
    [fsDesc release];
  } else if (info.rasterization_enabled && bundle->noopFsLibrary) {
    MTL4FunctionDescriptor* noopDesc =
        makeMetal4FunctionDescriptor(bundle->noopFsLibrary, "dxmt9_noop_fs", nullptr);
    if (!noopDesc) {
      [desc release];
      return nil;
    }
    desc.fragmentFunctionDescriptor = noopDesc;
    [noopDesc release];
  }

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
  return desc;
}

API_AVAILABLE(macos(26.0))
id<MTLRenderPipelineState> tryLookupMetal4Archive(metal_base::MtlArchiveRef archive,
                                                  MTL4RenderPipelineDescriptor* desc) {
  if (!archive || !desc) {
    return nil;
  }
  id<MTL4Archive> base = metal_direct::objcCast<id<MTL4Archive>>(archive.handle);
  if (!base) {
    return nil;
  }
  NSError* err = nil;
  id<MTLRenderPipelineState> pso = [base newRenderPipelineStateWithDescriptor:desc error:&err];
  if (pso) {
    return pso;
  }
  const auto deltas = lookupDeltaArchives(base);
  for (id<MTL4Archive> delta : deltas) {
    if (!delta) continue;
    NSError* deltaErr = nil;
    pso = [delta newRenderPipelineStateWithDescriptor:desc error:&deltaErr];
    if (pso) {
      return pso;
    }
  }
  return nil;
}

API_AVAILABLE(macos(26.0))
MTL4CompilerTaskOptions* makeTaskOptionsForArchive(metal_base::MtlArchiveRef archive) {
  if (!archive) {
    return nil;
  }
  id<MTL4Archive> base = metal_direct::objcCast<id<MTL4Archive>>(archive.handle);
  if (!base) {
    return nil;
  }
  MTL4CompilerTaskOptions* opts = [[MTL4CompilerTaskOptions alloc] init];
  const auto deltas = lookupDeltaArchives(base);
  if (!deltas.empty()) {
    NSMutableArray<id<MTL4Archive>>* archives =
        [NSMutableArray arrayWithCapacity:1u + deltas.size()];
    [archives addObject:base];
    for (id<MTL4Archive> delta : deltas) {
      if (delta) [archives addObject:delta];
    }
    opts.lookupArchives = archives;
  } else {
    opts.lookupArchives = @[ base ];
  }
  return opts;
}

struct AsyncLibContext {
  metal_base::MtlDeviceHandle device;
  NSString* nsSrc = nil;
  MTLCompileOptions* options = nil;
  void* libDesc = nil;
  void* task = nil;
  SerializerGate* serializerGate = nullptr;
  std::function<void(metal_base::MtlLibraryHandle)> onDone;

  void releaseReadOnce() {
    if (serializerGate) {
      SerializerGate* gate = serializerGate;
      serializerGate = nullptr;
      gate->releaseRead();
    }
  }

  ~AsyncLibContext() {
    releaseReadOnce();
    if (task) [(id)task release];
    if (libDesc) [(id)libDesc release];
    if (options) [options release];
    if (nsSrc) [nsSrc release];
  }
};

}  // namespace

bool useDirectAsyncMetalCompile() noexcept {
  static const bool enabled =
      !util::getenvFlag("DXMT9_SYNC_PSO_COMPILE") && !util::getenvFlag("MTL_CAPTURE_ENABLED") &&
      !util::getenvFlag("METAL_CAPTURE_ENABLED") &&
      !util::getenvFlag("DXMT9_TRACE_PIPELINE_BUILD") && !util::getenvFlag("DXMT9_TRACE_QUEUE") &&
      !util::getenvFlag("DXMT9_DUMP_SHADER_DIR");
  return enabled;
}

metal_base::MtlLibraryHandle compileLibrarySync(metal_base::MtlDeviceRef device,
                                                const std::string& source) {
  id<MTLDevice> mtlDevice = metal_direct::mtlDevice(device);
  if (!mtlDevice || source.empty()) {
    return {};
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      auto* bundle = getOrCreateMetal4CompilerBundle(mtlDevice);
      NSString* nsSrc = [[NSString alloc] initWithBytes:source.data()
                                                 length:source.size()
                                               encoding:NSUTF8StringEncoding];
      if (!bundle || !bundle->compiler || !nsSrc) {
        if (nsSrc) [nsSrc release];
        return {};
      }
      MTLCompileOptions* options = newCompileOptions();
      MTL4LibraryDescriptor* libDesc = [[MTL4LibraryDescriptor alloc] init];
      libDesc.source = nsSrc;
      libDesc.options = options;
      NSError* error = nil;
      id<MTLLibrary> lib = nil;
      {
        SerializerReadGuard readGuard(bundle->serializerGate);
        lib = [bundle->compiler newLibraryWithDescriptor:libDesc error:&error];
      }
      [libDesc release];
      [options release];
      [nsSrc release];
      return metal_direct::adoptNewRetained<metal_base::MtlLibraryHandle>(lib);
    }
  }
  return {};
}

void compileLibraryAsync(metal_base::MtlDeviceHandle device, std::string source,
                         std::function<void(metal_base::MtlLibraryHandle)> onDone) {
  if (!device || source.empty()) {
    if (onDone) onDone({});
    return;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> mtlDevice = metal_direct::mtlDevice(metal_base::MtlDeviceRef{device.handle});
      auto* bundle = getOrCreateMetal4CompilerBundle(mtlDevice);
      NSString* nsSrc = [[NSString alloc] initWithBytes:source.data()
                                                 length:source.size()
                                               encoding:NSUTF8StringEncoding];
      if (!bundle || !bundle->compiler || !nsSrc) {
        if (nsSrc) [nsSrc release];
        if (onDone) onDone({});
        return;
      }
      MTLCompileOptions* options = newCompileOptions();
      MTL4LibraryDescriptor* libDesc = [[MTL4LibraryDescriptor alloc] init];
      libDesc.source = nsSrc;
      libDesc.options = options;
      bundle->serializerGate.acquireRead();
      auto ownedCtx =
          std::make_unique<AsyncLibContext>(std::move(device), nsSrc, options, (void*)libDesc,
                                            nullptr, &bundle->serializerGate, std::move(onDone));
      AsyncLibContext* rawCtx = ownedCtx.release();
      id<MTL4CompilerTask> task = [bundle->compiler
          newLibraryWithDescriptor:libDesc
                 completionHandler:^(id<MTLLibrary> library, NSError* error) {
                   (void)error;
                   std::unique_ptr<AsyncLibContext> ctx(rawCtx);
                   metal_base::MtlLibraryHandle ref =
                       metal_direct::adoptAutoreleasedRetained<metal_base::MtlLibraryHandle>(
                           library);
                   ctx->releaseReadOnce();
                   if (ctx->onDone) {
                     ctx->onDone(std::move(ref));
                   }
                 }];
      if (task) {
        [task release];
      }
    }
    return;
  }
  if (onDone) onDone({});
}

std::expected<metal_base::MtlArchiveHandle, ArchiveLoadError> loadMetal4Archive(
    metal_base::MtlDeviceRef device, const std::string& path) {
  id<MTLDevice> mtlDevice = metal_direct::mtlDevice(device);
  if (!mtlDevice) {
    return std::unexpected(ArchiveLoadError{ArchiveLoadError::Kind::Unavailable, 0});
  }
  if (path.empty() || !regularFileExists(path)) {
    return std::unexpected(ArchiveLoadError{ArchiveLoadError::Kind::NotFound, 0});
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      NSString* nsPath = [NSString stringWithUTF8String:path.c_str()];
      NSURL* url = nsPath ? [NSURL fileURLWithPath:nsPath] : nil;
      if (!url) {
        return std::unexpected(ArchiveLoadError{ArchiveLoadError::Kind::Unavailable, 0});
      }
      NSError* err = nil;
      id<MTL4Archive> base = [mtlDevice newArchiveWithURL:url error:&err];
      if (!base) {
        const std::int64_t code = err ? static_cast<std::int64_t>(err.code) : 0;
        return std::unexpected(ArchiveLoadError{ArchiveLoadError::Kind::MetalError, code});
      }
      std::vector<id<MTL4Archive>> loadedDeltas;
      auto tryLoadDelta = [&](const std::string& deltaPath) {
        if (!regularFileExists(deltaPath)) return;
        NSString* nsDelta = [NSString stringWithUTF8String:deltaPath.c_str()];
        NSURL* deltaUrl = nsDelta ? [NSURL fileURLWithPath:nsDelta] : nil;
        if (!deltaUrl) return;
        NSError* deltaErr = nil;
        id<MTL4Archive> delta = [mtlDevice newArchiveWithURL:deltaUrl error:&deltaErr];
        if (delta) {
          loadedDeltas.push_back(delta);  // ownership transferred
        }
      };
      // Load all multi-generation rolling delta slots.
      for (std::uint32_t slot = 0u; slot < kMaxDeltaArchiveSlots; ++slot) {
        tryLoadDelta(deltaSlotPath(path, slot));
      }
      if (!loadedDeltas.empty()) {
        std::lock_guard lock(deltaArchiveMutex());
        auto& vec = deltaArchiveMap()[metal_direct::objcConstRawPtr(base)];
        for (id<MTL4Archive> prev : vec) {
          if (prev) [prev release];
        }
        vec = std::move(loadedDeltas);
      }
      return metal_direct::adoptNewRetained<metal_base::MtlArchiveHandle>(base);
    }
  }
  return std::unexpected(ArchiveLoadError{ArchiveLoadError::Kind::Unavailable, 0});
}

void releaseMetal4ArchiveDeltas(metal_base::MtlArchiveRef base) noexcept {
  if (!base) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    std::vector<id<MTL4Archive>> toRelease;
    {
      std::lock_guard lock(deltaArchiveMutex());
      auto& map = deltaArchiveMap();
      if (auto it =
              map.find(metal_direct::objcConstRawPtr(metal_direct::objcCast<id>(base.handle)));
          it != map.end()) {
        toRelease = std::move(it->second);
        map.erase(it);
      }
    }
    for (id<MTL4Archive> delta : toRelease) {
      if (delta) [delta release];
    }
  }
}

metal_base::MtlRenderPipelineHandle compileRenderPipelineSync(
    metal_base::MtlDeviceRef device, const Metal4RenderStageFunctions& stages,
    const metal_base::RenderPipelineDesc& info, metal_base::MtlArchiveRef archive,
    bool& outArchiveHit, const shaders::VertexDescriptorSpec* vertexDescriptor) {
  outArchiveHit = false;
  if (!device || !stages.vertexLibrary) {
    return {};
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> mtlDevice = metal_direct::mtlDevice(device);
      auto* bundle = getOrCreateMetal4CompilerBundle(mtlDevice);
      MTL4RenderPipelineDescriptor* desc =
          newMetal4RenderPipelineDescriptor(bundle, stages, info, vertexDescriptor);
      if (!bundle || !bundle->compiler || !desc) {
        if (desc) [desc release];
        return {};
      }

      if (archive) {
        if (id<MTLRenderPipelineState> hitPso = tryLookupMetal4Archive(archive, desc)) {
          outArchiveHit = true;
          [desc release];
          return metal_direct::adoptNewRetained<metal_base::MtlRenderPipelineHandle>(hitPso);
        }
      }

      MTL4CompilerTaskOptions* taskOpts = archive ? makeTaskOptionsForArchive(archive) : nil;
      NSError* compileError = nil;
      id<MTLRenderPipelineState> compiledPso = nil;
      {
        SerializerReadGuard readGuard(bundle->serializerGate);
        compiledPso = [bundle->compiler newRenderPipelineStateWithDescriptor:desc
                                                         compilerTaskOptions:taskOpts
                                                                       error:&compileError];
      }
      if (!compiledPso && compileError) {
        NSString* errDesc = [compileError localizedDescription];
        util::logf(util::LogLevel::Error, "dxmt9-metal4-compiler", "render PSO compile failed: %s",
                   errDesc ? errDesc.UTF8String : "unknown");
      }
      if (taskOpts) [taskOpts release];
      [desc release];
      return metal_direct::adoptNewRetained<metal_base::MtlRenderPipelineHandle>(compiledPso);
    }
  }
  return {};
}

std::expected<void, std::string> serializeMetal4Archive(metal_base::MtlDeviceRef device,
                                                        const std::string& path, bool writeDelta) {
  if (!device || path.empty()) {
    return std::unexpected(std::string("invalid device or archive path"));
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> mtlDevice = metal_direct::mtlDevice(device);
      auto* bundle = getOrCreateMetal4CompilerBundle(mtlDevice);
      if (!bundle || !bundle->serializer) {
        return std::unexpected(std::string("no MTL4PipelineDataSetSerializer"));
      }
      const std::string targetPath = writeDelta ? sessionDeltaPathFor(path) : path;
      NSString* nsPath = [NSString stringWithUTF8String:targetPath.c_str()];
      NSURL* nsUrl = nsPath ? [NSURL fileURLWithPath:nsPath] : nil;
      if (!nsUrl) {
        return std::unexpected(std::string("invalid archive URL"));
      }
      NSError* err = nil;
      BOOL ok = NO;
      {
        SerializerWriteGuard writeGuard(bundle->serializerGate);
        ok = [bundle->serializer serializeAsArchiveAndFlushToURL:nsUrl error:&err];
      }
      if (!ok) {
        return std::unexpected(err && err.localizedDescription
                                   ? std::string(err.localizedDescription.UTF8String)
                                   : std::string("unknown error"));
      }
      if (!writeDelta) {
        // Fresh base archive supersedes any older delta files.
        for (std::uint32_t slot = 0u; slot < kMaxDeltaArchiveSlots; ++slot) {
          (void)::unlink(deltaSlotPath(path, slot).c_str());
        }
      }
      return {};
    }
  }
  return std::unexpected(std::string("Metal 4 unavailable"));
}

}  // namespace dxmt9::metal_async
