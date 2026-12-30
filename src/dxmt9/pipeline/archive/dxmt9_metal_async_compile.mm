#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "pipeline/archive/dxmt9_metal_async_compile.hpp"
#include "dxmt9/thread_safety.hpp"
#include "pipeline/archive/dxmt9_archive_coordinator.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "pipeline/policy/dxmt9_shader_compile_profile.hpp"
#include "config/config.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <condition_variable>
#include <cstdio>
#include <fcntl.h>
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

std::string archiveMetaPath(const std::string& archiveFilePath) {
  return archiveFilePath + ".meta";
}

bool computeFileSizeAndFnv1a64(const std::string& filePath, std::uint64_t& outSize,
                               std::uint64_t& outHash,
                               std::array<std::uint8_t, 8>& outHeader) noexcept {
  outSize = 0u;
  outHash = 14695981039346656037ull;
  outHeader.fill(0u);
  const int fd = ::open(filePath.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  std::array<std::uint8_t, 65536u> buf{};
  std::size_t headerCaptured = 0u;
  for (;;) {
    const ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      ::close(fd);
      return false;
    }
    if (n == 0) break;
    const auto count = static_cast<std::size_t>(n);
    if (headerCaptured < outHeader.size()) {
      const std::size_t toCopy = std::min(outHeader.size() - headerCaptured, count);
      std::memcpy(outHeader.data() + headerCaptured, buf.data(), toCopy);
      headerCaptured += toCopy;
    }
    for (std::size_t i = 0u; i < count; ++i) {
      outHash ^= static_cast<std::uint64_t>(buf[i]);
      outHash *= 1099511628211ull;
    }
    outSize += count;
  }
  ::close(fd);
  return true;
}

void writeArchiveIntegritySidecar(const std::string& archiveFilePath,
                                  std::uint64_t psoCount = 0u) noexcept {
  static std::atomic<std::uint64_t> sMetaTempSeq{0u};
  std::uint64_t size = 0u;
  std::uint64_t hash = 0u;
  std::array<std::uint8_t, 8> header{};
  if (!computeFileSizeAndFnv1a64(archiveFilePath, size, hash, header) || size < 64u) {
    return;
  }
  const std::string metaPath = archiveMetaPath(archiveFilePath);
  const std::string tmpPath = metaPath + ".tmp." + std::to_string(::getpid()) + "." +
                              std::to_string(sMetaTempSeq.fetch_add(1u, std::memory_order_relaxed));
  FILE* fp = std::fopen(tmpPath.c_str(), "w");
  if (!fp) return;
  const int wrote =
      std::fprintf(fp, "v1 %" PRIu64 " %016" PRIx64 " %" PRIu64 "\n", size, hash, psoCount);
  const int flushed = std::fflush(fp);
  std::fclose(fp);
  if (wrote > 0 && flushed == 0 && ::rename(tmpPath.c_str(), metaPath.c_str()) == 0) {
    return;
  }
  (void)::unlink(tmpPath.c_str());
}

MTLPixelFormat toMetalPixelFormat(metal_base::PixelFormat format) noexcept {
  return static_cast<MTLPixelFormat>(
      std::to_underlying(format & ~metal_base::PixelFormat::CustomSwizzle));
}

metal_direct::ScopedObjC<MTLCompileOptions*> newCompileOptions() {
  constexpr auto profile = dxmt9::shader::kCompileProfile;
  auto options = metal_direct::adoptObjC([MTLCompileOptions new]);
  options.get().languageVersion = static_cast<MTLLanguageVersion>(profile.languageVersion);
  const bool strictFloat = util::generated::usesStrictFloatEmulation(
      static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation));
  options.get().mathMode =
      strictFloat ? MTLMathModeSafe : static_cast<MTLMathMode>(profile.mathMode);
  options.get().mathFloatingPointFunctions =
      static_cast<MTLMathFloatingPointFunctions>(profile.mathFunctions);
  options.get().preserveInvariance = profile.preserveInvariance;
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
  std::uint32_t activeReaders DXMT9_GUARDED_BY(mutex) = 0;
  std::uint32_t waitingWriters DXMT9_GUARDED_BY(mutex) = 0;
  bool writerActive DXMT9_GUARDED_BY(mutex) = false;

  void acquireRead() {
    ScopedUniqueLock lock(mutex);
    cv.wait(lock.native(),
            [&]() DXMT9_REQUIRES(mutex) { return !writerActive && waitingWriters == 0u; });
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
    ScopedUniqueLock lock(mutex);
    ++waitingWriters;
    cv.wait(lock.native(),
            [&]() DXMT9_REQUIRES(mutex) { return !writerActive && activeReaders == 0u; });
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
  metal_direct::ScopedObjC<id<MTL4Compiler>> compiler;
  metal_direct::ScopedObjC<id<MTL4PipelineDataSetSerializer>> serializer;
  metal_direct::ScopedObjC<id<MTLLibrary>> noopFsLibrary;
  SerializerGate serializerGate;
  std::atomic<std::uint64_t> capturedPipelines{0u};
  std::atomic<std::uint64_t> lastFlushedCaptured{0u};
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
  auto serDesc = metal_direct::adoptObjC([[MTL4PipelineDataSetSerializerDescriptor alloc] init]);
  serDesc.get().configuration = MTL4PipelineDataSetSerializerConfigurationCaptureBinaries;
  auto serializer =
      metal_direct::adoptObjC([mtlDevice newPipelineDataSetSerializerWithDescriptor:serDesc.get()]);

  auto compDesc = metal_direct::adoptObjC([[MTL4CompilerDescriptor alloc] init]);
  compDesc.get().label = @"dxmt9.mtl4_compiler";
  compDesc.get().pipelineDataSetSerializer = serializer.get();
  NSError* err = nil;
  auto compiler = metal_direct::adoptObjC([mtlDevice newCompilerWithDescriptor:compDesc.get()
                                                                         error:&err]);
  if (!compiler) {
    return nullptr;
  }

  // Compile one shared trivial fragment function so depth-only rasterizing
  // passes satisfy Metal 4's non-nil fragmentFunctionDescriptor requirement
  // AND become 100% archive-eligible in MTL4Archive.
  metal_direct::ScopedObjC<id<MTLLibrary>> noopLib;
  {
    auto opts = newCompileOptions();
    auto libDesc = metal_direct::adoptObjC([[MTL4LibraryDescriptor alloc] init]);
    libDesc.get().source = @"#include <metal_stdlib>\nfragment void dxmt9_noop_fs() {}\n";
    libDesc.get().options = opts.get();
    NSError* noopErr = nil;
    noopLib = metal_direct::adoptObjC([compiler.get() newLibraryWithDescriptor:libDesc.get()
                                                                         error:&noopErr]);
  }

  auto bundle = std::make_unique<Metal4CompilerBundle>();
  bundle->compiler = std::move(compiler);
  bundle->serializer = std::move(serializer);
  bundle->noopFsLibrary = std::move(noopLib);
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
constexpr std::uint32_t kMaxDeltaArchiveSlots = archive_prewarm::kMaxDeltaArchiveSlots;

std::string deltaSlotPath(const std::string& basePath, std::uint32_t slot) {
  return basePath + ".delta." + std::to_string(slot);
}

std::uint64_t regularFileSize(const std::string& path) noexcept {
  if (path.empty()) return 0u;
  struct stat st{};
  if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
    return 0u;
  }
  return static_cast<std::uint64_t>(st.st_size);
}

void clearSessionDeltaChoice(const std::string& basePath) {
  pipeline::ArchiveCoordinator::instance().clearSessionDeltaChoice(basePath);
}

void markSessionDeltaSlotWritten(const std::string& basePath, std::uint32_t slot) {
  pipeline::ArchiveCoordinator::instance().markSessionDeltaSlotWritten(basePath, slot);
}

std::pair<std::uint32_t, std::string> pickFreshSessionDeltaSlot(const std::string& basePath) {
  return pipeline::ArchiveCoordinator::instance().pickFreshSessionDeltaSlot(basePath,
                                                                            kMaxDeltaArchiveSlots);
}

API_AVAILABLE(macos(26.0))
std::vector<metal_direct::ScopedObjC<id<MTL4Archive>>> lookupDeltaArchives(id<MTL4Archive> base) {
  if (!base) return {};
  const auto handles =
      pipeline::ArchiveCoordinator::instance().lookupDeltas(metal_direct::objcConstRawPtr(base));
  std::vector<metal_direct::ScopedObjC<id<MTL4Archive>>> out;
  out.reserve(handles.size());
  for (const auto& h : handles) {
    if (id<MTL4Archive> arc = metal_direct::objcCast<id<MTL4Archive>>(h.handle)) {
      out.push_back(metal_direct::ScopedObjC<id<MTL4Archive>>::retain(arc));
    }
  }
  return out;
}

API_AVAILABLE(macos(26.0))
bool isCompactionActiveForBase(id<MTL4Archive> base) {
  return base && pipeline::ArchiveCoordinator::instance().isCompactionActive(
                     metal_direct::objcConstRawPtr(base));
}

void clearCompactionActiveForBase(id<MTL4Archive> base) {
  if (base) {
    pipeline::ArchiveCoordinator::instance().clearCompactionActive(
        metal_direct::objcConstRawPtr(base));
  }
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
metal_direct::ScopedObjC<MTL4FunctionDescriptor*> makeMetal4FunctionDescriptor(
    id<MTLLibrary> lib, const std::string& name, const Metal4FragmentConstants* fc = nullptr) {
  if (!lib || name.empty()) {
    return {};
  }
  NSString* nsName = [NSString stringWithUTF8String:name.c_str()];
  if (!nsName) {
    return {};
  }
  auto baseDesc = metal_direct::adoptObjC([[MTL4LibraryFunctionDescriptor alloc] init]);
  baseDesc.get().library = lib;
  baseDesc.get().name = nsName;
  if (!fc || !fc->active) {
    return metal_direct::ScopedObjC<MTL4FunctionDescriptor*>(baseDesc.release());
  }
  auto cv = metal_direct::adoptObjC([[MTLFunctionConstantValues alloc] init]);
  const std::uint32_t alphaTest = fc->alphaTestFunc;
  const std::uint32_t fog = fc->fogConfig;
  [cv.get() setConstantValue:&alphaTest type:MTLDataTypeUInt atIndex:1];
  [cv.get() setConstantValue:&fog type:MTLDataTypeUInt atIndex:2];
  auto specDesc = metal_direct::adoptObjC([[MTL4SpecializedFunctionDescriptor alloc] init]);
  specDesc.get().functionDescriptor = baseDesc.get();
  specDesc.get().constantValues = cv.get();
  return metal_direct::ScopedObjC<MTL4FunctionDescriptor*>(specDesc.release());
}

API_AVAILABLE(macos(26.0))
metal_direct::ScopedObjC<MTL4RenderPipelineDescriptor*> newMetal4RenderPipelineDescriptor(
    Metal4CompilerBundle* bundle, const Metal4RenderStageFunctions& stages,
    const metal_base::RenderPipelineDesc& info,
    const shaders::VertexDescriptorSpec* vertexDescriptor = nullptr) {
  if (!bundle || !stages.vertexLibrary) {
    return {};
  }
  auto desc = metal_direct::adoptObjC([[MTL4RenderPipelineDescriptor alloc] init]);
  if (!desc) {
    return {};
  }
  for (unsigned i = 0; i < 8u; ++i) {
    MTL4RenderPipelineColorAttachmentDescriptor* ca = desc.get().colorAttachments[i];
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
  desc.get().alphaToCoverageState = info.alpha_to_coverage_enabled
                                        ? MTL4AlphaToCoverageStateEnabled
                                        : MTL4AlphaToCoverageStateDisabled;
  desc.get().rasterizationEnabled = info.rasterization_enabled ? YES : NO;
  desc.get().rasterSampleCount = std::max<NSUInteger>(1u, info.raster_sample_count);
  desc.get().inputPrimitiveTopology =
      static_cast<MTLPrimitiveTopologyClass>(info.input_primitive_topology);
  if (stages.colorAttachmentMappingInherited) {
    desc.get().colorAttachmentMappingState =
        MTL4LogicalToPhysicalColorAttachmentMappingStateInherited;
  }

  id<MTLLibrary> vsLib =
      metal_direct::mtlLibrary(metal_base::MtlLibraryRef{stages.vertexLibrary.handle});
  auto vsDesc = makeMetal4FunctionDescriptor(vsLib, stages.vertexName, nullptr);
  if (!vsDesc) {
    return {};
  }
  desc.get().vertexFunctionDescriptor = vsDesc.get();

  if (stages.fragmentLibrary) {
    id<MTLLibrary> fsLib =
        metal_direct::mtlLibrary(metal_base::MtlLibraryRef{stages.fragmentLibrary.handle});
    auto fsDesc =
        makeMetal4FunctionDescriptor(fsLib, stages.fragmentName, &stages.fragmentConstants);
    if (!fsDesc) {
      return {};
    }
    desc.get().fragmentFunctionDescriptor = fsDesc.get();
  } else if (info.rasterization_enabled && bundle->noopFsLibrary) {
    auto noopDesc =
        makeMetal4FunctionDescriptor(bundle->noopFsLibrary.get(), "dxmt9_noop_fs", nullptr);
    if (!noopDesc) {
      return {};
    }
    desc.get().fragmentFunctionDescriptor = noopDesc.get();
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
    desc.get().vertexDescriptor = vd;
  }
  return desc;
}

API_AVAILABLE(macos(26.0))
metal_direct::ScopedObjC<MTL4MeshRenderPipelineDescriptor*> newMetal4MeshRenderPipelineDescriptor(
    Metal4CompilerBundle* bundle, const Metal4RenderStageFunctions& stages,
    const metal_base::RenderPipelineDesc& info) {
  if (!bundle || !stages.vertexLibrary) {
    return {};
  }
  auto desc = metal_direct::adoptObjC([[MTL4MeshRenderPipelineDescriptor alloc] init]);
  if (!desc) {
    return {};
  }
  for (unsigned i = 0; i < 8u; ++i) {
    MTL4RenderPipelineColorAttachmentDescriptor* ca = desc.get().colorAttachments[i];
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
  desc.get().alphaToCoverageState = info.alpha_to_coverage_enabled
                                        ? MTL4AlphaToCoverageStateEnabled
                                        : MTL4AlphaToCoverageStateDisabled;
  desc.get().rasterizationEnabled = info.rasterization_enabled ? YES : NO;
  desc.get().rasterSampleCount = std::max<NSUInteger>(1u, info.raster_sample_count);
  if (stages.colorAttachmentMappingInherited) {
    desc.get().colorAttachmentMappingState =
        MTL4LogicalToPhysicalColorAttachmentMappingStateInherited;
  }
  id<MTLLibrary> meshLib =
      metal_direct::mtlLibrary(metal_base::MtlLibraryRef{stages.vertexLibrary.handle});
  auto meshDesc = makeMetal4FunctionDescriptor(meshLib, stages.vertexName, nullptr);
  if (!meshDesc) {
    return {};
  }
  desc.get().meshFunctionDescriptor = meshDesc.get();
  if (stages.fragmentLibrary) {
    id<MTLLibrary> fsLib =
        metal_direct::mtlLibrary(metal_base::MtlLibraryRef{stages.fragmentLibrary.handle});
    auto fsDesc =
        makeMetal4FunctionDescriptor(fsLib, stages.fragmentName, &stages.fragmentConstants);
    if (!fsDesc) {
      return {};
    }
    desc.get().fragmentFunctionDescriptor = fsDesc.get();
  } else if (info.rasterization_enabled && bundle->noopFsLibrary) {
    auto noopDesc =
        makeMetal4FunctionDescriptor(bundle->noopFsLibrary.get(), "dxmt9_noop_fs", nullptr);
    if (!noopDesc) {
      return {};
    }
    desc.get().fragmentFunctionDescriptor = noopDesc.get();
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
  id<MTLRenderPipelineState> pso = nil;
  bool caughtException = false;
  @try {
    NSError* err = nil;
    pso = [base newRenderPipelineStateWithDescriptor:desc error:&err];
    if (pso) {
      return pso;
    }
    const auto deltas = lookupDeltaArchives(base);
    for (const auto& deltaRef : deltas) {
      id<MTL4Archive> delta = deltaRef.get();
      if (!delta) continue;
      NSError* deltaErr = nil;
      pso = [delta newRenderPipelineStateWithDescriptor:desc error:&deltaErr];
      if (pso) {
        return pso;
      }
    }
  } @catch (NSException* ex) {
    caughtException = true;
    util::logf(util::LogLevel::Warn, "dxmt9-metal4-compiler",
               "archive lookup raised exception (%s); releasing delta archives",
               ex && ex.reason ? ex.reason.UTF8String : "unknown");
  }
  if (caughtException) {
    releaseMetal4ArchiveDeltas(archive);
  }
  return nil;
}

API_AVAILABLE(macos(26.0))
metal_direct::ScopedObjC<MTL4CompilerTaskOptions*> makeTaskOptionsForArchive(
    metal_base::MtlArchiveRef archive) {
  if (!archive) {
    return {};
  }
  id<MTL4Archive> base = metal_direct::objcCast<id<MTL4Archive>>(archive.handle);
  if (!base) {
    return {};
  }
  auto opts = metal_direct::adoptObjC([[MTL4CompilerTaskOptions alloc] init]);
  const auto deltas = lookupDeltaArchives(base);
  if (!deltas.empty()) {
    NSMutableArray<id<MTL4Archive>>* archives =
        [NSMutableArray arrayWithCapacity:1u + deltas.size()];
    [archives addObject:base];
    for (const auto& deltaRef : deltas) {
      if (deltaRef.get()) [archives addObject:deltaRef.get()];
    }
    opts.get().lookupArchives = archives;
  } else {
    opts.get().lookupArchives = @[ base ];
  }
  return opts;
}

struct AsyncLibContext {
  metal_base::MtlDeviceHandle device;
  metal_direct::ScopedObjC<NSString*> nsSrc;
  metal_direct::ScopedObjC<MTLCompileOptions*> options;
  metal_direct::ScopedObjC<id> libDesc;
  SerializerGate* serializerGate = nullptr;
  std::function<void(metal_base::MtlLibraryHandle)> onDone;

  void releaseReadOnce() {
    if (serializerGate) {
      SerializerGate* gate = serializerGate;
      serializerGate = nullptr;
      gate->releaseRead();
    }
  }

  ~AsyncLibContext() { releaseReadOnce(); }
};

}  // namespace

// C33: validate minimum size, Metal 4 archive magic (0xCBFEBABE), and optional
// `.meta` size + FNV-1a64 sidecar before handing the file to MTL4Archive so
// truncated or corrupted files are quarantined instead of crashing inside AGX.
bool validateArchiveFileIntegrity(const std::string& archiveFilePath) noexcept {
  constexpr std::uint64_t kMinArchiveBytes = 64u;
  constexpr std::array<std::uint8_t, 4> kMetalArchiveMagic{0xcbu, 0xfeu, 0xbau, 0xbeu};
  std::uint64_t size = 0u;
  std::uint64_t hash = 0u;
  std::array<std::uint8_t, 8> header{};
  if (!computeFileSizeAndFnv1a64(archiveFilePath, size, hash, header)) {
    return false;
  }
  if (size < kMinArchiveBytes) {
    return false;
  }
  if (header[0] != kMetalArchiveMagic[0] || header[1] != kMetalArchiveMagic[1] ||
      header[2] != kMetalArchiveMagic[2] || header[3] != kMetalArchiveMagic[3]) {
    return false;
  }
  const std::string metaPath = archiveMetaPath(archiveFilePath);
  struct stat st{};
  if (::stat(metaPath.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
    FILE* fp = std::fopen(metaPath.c_str(), "r");
    if (!fp) return false;
    std::uint64_t expectedSize = 0u;
    std::uint64_t expectedHash = 0u;
    const int parsed = std::fscanf(fp, "v1 %" PRIu64 " %" PRIx64, &expectedSize, &expectedHash);
    std::fclose(fp);
    if (parsed != 2 || expectedSize != size || expectedHash != hash) {
      return false;
    }
  }
  return true;
}

std::uint64_t readArchiveMetaPsoCount(const std::string& archiveFilePath) noexcept {
  if (archiveFilePath.empty()) return 0u;
  const std::string metaPath = archiveMetaPath(archiveFilePath);
  struct stat st{};
  if (::stat(metaPath.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    return 0u;
  }
  FILE* fp = std::fopen(metaPath.c_str(), "r");
  if (!fp) return 0u;
  std::uint64_t expectedSize = 0u;
  std::uint64_t expectedHash = 0u;
  std::uint64_t psoCount = 0u;
  const int parsed = std::fscanf(fp, "v1 %" PRIu64 " %" PRIx64 " %" PRIu64, &expectedSize,
                                 &expectedHash, &psoCount);
  std::fclose(fp);
  return parsed == 3 ? psoCount : 0u;
}

bool useDirectAsyncMetalCompile() noexcept {
  static const bool enabled =
      !util::getenvFlag("MTL_CAPTURE_ENABLED") && !util::getenvFlag("METAL_CAPTURE_ENABLED") &&
      !util::getenvFlag("DXMT9_TRACE_QUEUE") && !util::getenvFlag("DXMT9_DUMP_SHADER_DIR");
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
      auto nsSrc = metal_direct::adoptObjC([[NSString alloc] initWithBytes:source.data()
                                                                    length:source.size()
                                                                  encoding:NSUTF8StringEncoding]);
      if (!bundle || !bundle->compiler || !nsSrc) {
        return {};
      }
      auto options = newCompileOptions();
      auto libDesc = metal_direct::adoptObjC([[MTL4LibraryDescriptor alloc] init]);
      libDesc.get().source = nsSrc.get();
      libDesc.get().options = options.get();
      NSError* error = nil;
      id<MTLLibrary> lib = nil;
      {
        SerializerReadGuard readGuard(bundle->serializerGate);
        lib = [bundle->compiler.get() newLibraryWithDescriptor:libDesc.get() error:&error];
      }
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
      auto nsSrc = metal_direct::adoptObjC([[NSString alloc] initWithBytes:source.data()
                                                                    length:source.size()
                                                                  encoding:NSUTF8StringEncoding]);
      if (!bundle || !bundle->compiler || !nsSrc) {
        if (onDone) onDone({});
        return;
      }
      auto options = newCompileOptions();
      auto libDesc = metal_direct::adoptObjC([[MTL4LibraryDescriptor alloc] init]);
      MTL4LibraryDescriptor* libDescPtr = libDesc.get();
      libDescPtr.source = nsSrc.get();
      libDescPtr.options = options.get();
      bundle->serializerGate.acquireRead();
      auto ownedCtx =
          std::make_unique<AsyncLibContext>(std::move(device), std::move(nsSrc), std::move(options),
                                            metal_direct::ScopedObjC<id>(libDesc.release()),
                                            &bundle->serializerGate, std::move(onDone));
      AsyncLibContext* rawCtx = ownedCtx.release();
      auto task = metal_direct::adoptObjC([bundle->compiler.get()
          newLibraryWithDescriptor:libDescPtr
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
                 }]);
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
      if (!validateArchiveFileIntegrity(path)) {
        return std::unexpected(
            ArchiveLoadError{ArchiveLoadError::Kind::MetalError, 1 /*InvalidFile*/});
      }
      NSError* err = nil;
      id<MTL4Archive> base = [mtlDevice newArchiveWithURL:url error:&err];
      if (!base) {
        const std::int64_t code = err ? static_cast<std::int64_t>(err.code) : 0;
        return std::unexpected(ArchiveLoadError{ArchiveLoadError::Kind::MetalError, code});
      }
      std::vector<metal_base::MtlArchiveHandle> loadedDeltas;
      std::uint32_t populatedDeltaSlots = 0u;
      std::uint64_t totalDeltaBytes = 0u;
      const std::uint64_t baseBytes = regularFileSize(path);
      auto tryLoadDelta = [&](const std::string& deltaPath) {
        const std::uint64_t deltaSize = regularFileSize(deltaPath);
        if (deltaSize == 0u || !validateArchiveFileIntegrity(deltaPath)) return;
        NSString* nsDelta = [NSString stringWithUTF8String:deltaPath.c_str()];
        NSURL* deltaUrl = nsDelta ? [NSURL fileURLWithPath:nsDelta] : nil;
        if (!deltaUrl) return;
        NSError* deltaErr = nil;
        id<MTL4Archive> delta = [mtlDevice newArchiveWithURL:deltaUrl error:&deltaErr];
        if (delta) {
          loadedDeltas.push_back(
              metal_direct::adoptNewRetained<metal_base::MtlArchiveHandle>(delta));
          ++populatedDeltaSlots;
          totalDeltaBytes += deltaSize;
        }
      };
      // Load all multi-generation rolling delta slots.
      for (std::uint32_t slot = 0u; slot < kMaxDeltaArchiveSlots; ++slot) {
        tryLoadDelta(deltaSlotPath(path, slot));
      }
      const bool compactionActive =
          archive_prewarm::shouldEnableSessionCompaction(archive_prewarm::CompactionTriggerInput{
              .populatedDeltaSlots = populatedDeltaSlots,
              .totalDeltaBytes = totalDeltaBytes,
              .baseBytes = baseBytes,
              .explicitRequest = false,
          });
      if (!loadedDeltas.empty() || compactionActive) {
        pipeline::ArchiveCoordinator::instance().registerDeltas(
            metal_direct::objcConstRawPtr(base), path, std::move(loadedDeltas), compactionActive);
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
    auto toRelease = pipeline::ArchiveCoordinator::instance().takeDeltas(
        metal_direct::objcConstRawPtr(metal_direct::objcCast<id>(base.handle)));
    toRelease.clear();
  }
}

bool isMetal4ArchiveCompactionActive(metal_base::MtlArchiveRef base) noexcept {
  if (!base) {
    return false;
  }
  if (@available(macOS 26.0, *)) {
    id<MTL4Archive> mtlBase = metal_direct::objcCast<id<MTL4Archive>>(base.handle);
    return isCompactionActiveForBase(mtlBase);
  }
  return false;
}

void clearMetal4ArchiveCompactionActive(metal_base::MtlArchiveRef base) noexcept {
  if (!base) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    id<MTL4Archive> mtlBase = metal_direct::objcCast<id<MTL4Archive>>(base.handle);
    clearCompactionActiveForBase(mtlBase);
  }
}

std::uint64_t metal4SerializerCapturedCount(metal_base::MtlDeviceRef device) noexcept {
  if (!device) {
    return 0u;
  }
  if (@available(macOS 26.0, *)) {
    id<MTLDevice> mtlDevice = metal_direct::mtlDevice(device);
    auto* bundle = getOrCreateMetal4CompilerBundle(mtlDevice);
    return bundle ? bundle->capturedPipelines.load(std::memory_order_acquire) : 0u;
  }
  return 0u;
}

std::uint64_t metal4SerializerPendingCount(metal_base::MtlDeviceRef device) noexcept {
  if (!device) {
    return 0u;
  }
  if (@available(macOS 26.0, *)) {
    id<MTLDevice> mtlDevice = metal_direct::mtlDevice(device);
    auto* bundle = getOrCreateMetal4CompilerBundle(mtlDevice);
    if (!bundle) {
      return 0u;
    }
    const std::uint64_t captured = bundle->capturedPipelines.load(std::memory_order_acquire);
    const std::uint64_t flushed = bundle->lastFlushedCaptured.load(std::memory_order_acquire);
    return captured >= flushed ? (captured - flushed) : 0u;
  }
  return 0u;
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
      if (stages.isMeshPipeline) {
        auto meshDesc = newMetal4MeshRenderPipelineDescriptor(bundle, stages, info);
        if (!bundle || !bundle->compiler || !meshDesc) {
          return {};
        }
        NSError* compileError = nil;
        id<MTLRenderPipelineState> compiledPso = nil;
        {
          SerializerReadGuard readGuard(bundle->serializerGate);
          compiledPso = [bundle->compiler.get() newRenderPipelineStateWithDescriptor:meshDesc.get()
                                                                 compilerTaskOptions:nil
                                                                               error:&compileError];
        }
        if (compiledPso) {
          bundle->capturedPipelines.fetch_add(1u, std::memory_order_release);
        } else if (compileError) {
          NSString* errDesc = [compileError localizedDescription];
          util::logf(util::LogLevel::Error, "dxmt9-metal4-compiler", "mesh PSO compile failed: %s",
                     errDesc ? errDesc.UTF8String : "unknown");
        }
        return metal_direct::adoptNewRetained<metal_base::MtlRenderPipelineHandle>(compiledPso);
      }
      auto desc = newMetal4RenderPipelineDescriptor(bundle, stages, info, vertexDescriptor);
      if (!bundle || !bundle->compiler || !desc) {
        return {};
      }

      const bool compacting =
          archive
              ? isCompactionActiveForBase(metal_direct::objcCast<id<MTL4Archive>>(archive.handle))
              : false;
      if (archive && !compacting) {
        if (id<MTLRenderPipelineState> hitPso = tryLookupMetal4Archive(archive, desc.get())) {
          outArchiveHit = true;
          return metal_direct::adoptNewRetained<metal_base::MtlRenderPipelineHandle>(hitPso);
        }
      }

      auto taskOpts = archive ? makeTaskOptionsForArchive(archive)
                              : metal_direct::ScopedObjC<MTL4CompilerTaskOptions*>{};
      NSError* compileError = nil;
      id<MTLRenderPipelineState> compiledPso = nil;
      bool retryWithoutArchive = false;
      {
        SerializerReadGuard readGuard(bundle->serializerGate);
        @try {
          compiledPso = [bundle->compiler.get() newRenderPipelineStateWithDescriptor:desc.get()
                                                                 compilerTaskOptions:taskOpts.get()
                                                                               error:&compileError];
        } @catch (NSException* ex) {
          util::logf(util::LogLevel::Warn, "dxmt9-metal4-compiler",
                     "render PSO compile raised exception (%s); retrying without lookup archives",
                     ex && ex.reason ? ex.reason.UTF8String : "unknown");
          retryWithoutArchive = (taskOpts.get() != nil);
          compiledPso = nil;
        }
        if (retryWithoutArchive) {
          releaseMetal4ArchiveDeltas(archive);
          compileError = nil;
          @try {
            compiledPso =
                [bundle->compiler.get() newRenderPipelineStateWithDescriptor:desc.get()
                                                         compilerTaskOptions:nil
                                                                       error:&compileError];
          } @catch (NSException* ex2) {
            util::logf(util::LogLevel::Error, "dxmt9-metal4-compiler",
                       "render PSO retry without archives raised exception (%s)",
                       ex2 && ex2.reason ? ex2.reason.UTF8String : "unknown");
            compiledPso = nil;
          }
        }
      }
      if (compiledPso) {
        bundle->capturedPipelines.fetch_add(1u, std::memory_order_release);
      } else if (compileError) {
        NSString* errDesc = [compileError localizedDescription];
        util::logf(util::LogLevel::Error, "dxmt9-metal4-compiler", "render PSO compile failed: %s",
                   errDesc ? errDesc.UTF8String : "unknown");
      }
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
      static std::atomic<std::uint64_t> sTempSeq{0u};
      std::expected<void, std::string> result{};
      {
        SerializerWriteGuard writeGuard(bundle->serializerGate);
        const std::uint64_t capturedNow = bundle->capturedPipelines.load(std::memory_order_acquire);
        const std::uint64_t lastFlushed =
            bundle->lastFlushedCaptured.load(std::memory_order_acquire);
        if (lastFlushed > 0u && capturedNow == lastFlushed) {
          // Serializer was already flushed in this session with zero new
          // pipelines compiled since then; leave prior base/delta files intact.
          return {};
        }

        std::uint32_t chosenDeltaSlot = 0u;
        std::string targetPath;
        if (writeDelta) {
          auto [slot, deltaPath] = pickFreshSessionDeltaSlot(path);
          chosenDeltaSlot = slot;
          targetPath = std::move(deltaPath);
        } else {
          targetPath = path;
        }
        const std::string tempPath =
            targetPath + ".tmp." + std::to_string(::getpid()) + "." +
            std::to_string(sTempSeq.fetch_add(1u, std::memory_order_relaxed));
        NSString* nsPath = [NSString stringWithUTF8String:tempPath.c_str()];
        NSURL* nsUrl = nsPath ? [NSURL fileURLWithPath:nsPath] : nil;
        if (!nsUrl) {
          return std::unexpected(std::string("invalid archive URL"));
        }

        NSError* err = nil;
        (void)::unlink(tempPath.c_str());
        const BOOL ok = [bundle->serializer.get() serializeAsArchiveAndFlushToURL:nsUrl error:&err];
        if (!ok) {
          const std::string errStr = err && err.localizedDescription
                                         ? std::string(err.localizedDescription.UTF8String)
                                         : std::string("unknown error");
          (void)::unlink(tempPath.c_str());
          if (lastFlushed > 0u && errStr.find("Nothing to serialize") != std::string::npos) {
            bundle->lastFlushedCaptured.store(capturedNow, std::memory_order_release);
            return {};
          }
          return std::unexpected(errStr);
        }
        if (!writeDelta) {
          const std::uint64_t candidateBytes = regularFileSize(tempPath);
          const std::uint64_t existingBaseBytes = regularFileSize(path);
          std::uint64_t maxExistingDeltaBytes = 0u;
          for (std::uint32_t slot = 0u; slot < kMaxDeltaArchiveSlots; ++slot) {
            const std::uint64_t dBytes = regularFileSize(deltaSlotPath(path, slot));
            if (dBytes > maxExistingDeltaBytes) {
              maxExistingDeltaBytes = dBytes;
            }
          }
          const std::uint64_t maxPrewarmBytes = archive_prewarm::resolveMaxPrewarmBytes();
          const bool allowOversizedSelfHeal =
              existingBaseBytes > maxPrewarmBytes || maxExistingDeltaBytes > maxPrewarmBytes;
          if (!allowOversizedSelfHeal && !archive_prewarm::shouldPromoteCompactedBaseBytes(
                                             archive_prewarm::CompactionPromoteBytesInput{
                                                 .candidateBytes = candidateBytes,
                                                 .existingBaseBytes = existingBaseBytes,
                                                 .maxExistingDeltaBytes = maxExistingDeltaBytes,
                                             })) {
            // serializeAsArchiveAndFlushToURL: already drained the serializer.
            bundle->lastFlushedCaptured.store(capturedNow, std::memory_order_release);
            (void)::unlink(tempPath.c_str());
            util::logf(util::LogLevel::Info, "dxmt9-archive",
                       "compacted base skipped (below retention floor): path=\"%s\" "
                       "candidate_bytes=%llu existing_base_bytes=%llu max_delta_bytes=%llu",
                       path.c_str(), static_cast<unsigned long long>(candidateBytes),
                       static_cast<unsigned long long>(existingBaseBytes),
                       static_cast<unsigned long long>(maxExistingDeltaBytes));
            return std::unexpected(std::string("compacted base below retention floor"));
          }
        }
        // C37: drop any stale `.meta` sidecar before replacing the archive so a
        // crash between rename and sidecar write never pairs the new valid
        // archive with an old mismatched checksum.
        (void)::unlink(archiveMetaPath(targetPath).c_str());
        if (::rename(tempPath.c_str(), targetPath.c_str()) != 0) {
          const int savedErrno = errno;
          (void)::unlink(tempPath.c_str());
          return std::unexpected(std::string("atomic archive rename failed: ") +
                                 std::strerror(savedErrno));
        }
        const std::uint64_t flushedPsoCount =
            capturedNow >= lastFlushed ? (capturedNow - lastFlushed) : 0u;
        bundle->lastFlushedCaptured.store(capturedNow, std::memory_order_release);
        writeArchiveIntegritySidecar(targetPath, flushedPsoCount);
        if (writeDelta) {
          markSessionDeltaSlotWritten(path, chosenDeltaSlot);
        } else {
          // C30: detach in-process delta handles before unlinking superseded
          // `.delta.N` files so sibling MTL4Archive instances never lazily open
          // an unlinked file inside AGX convertBinaryArchives.
          auto detachedDeltas =
              pipeline::ArchiveCoordinator::instance().detachDeltasForBasePath(path);
          detachedDeltas.clear();
          // Fresh or compacted base archive supersedes any older delta files.
          for (std::uint32_t slot = 0u; slot < kMaxDeltaArchiveSlots; ++slot) {
            const std::string dp = deltaSlotPath(path, slot);
            (void)::unlink(dp.c_str());
            (void)::unlink(archiveMetaPath(dp).c_str());
          }
          clearSessionDeltaChoice(path);
        }
      }
      return result;
    }
  }
  return std::unexpected(std::string("Metal 4 unavailable"));
}

}  // namespace dxmt9::metal_async
