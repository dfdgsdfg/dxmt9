#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

std::string jsonEscape(const char* input) {
  if (!input) {
    return "";
  }
  std::string out;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(input); *p != '\0'; ++p) {
    switch (*p) {
      case '\\': out += "\\\\"; break;
      case '"':  out += "\\\""; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (*p < 0x20u) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(*p));
          out += buf;
        } else {
          out.push_back(static_cast<char>(*p));
        }
        break;
    }
  }
  return out;
}

const char* detectGpuFamily(id<MTLDevice> device, bool* isAppleGpu) {
  struct FamilyEntry {
    MTLGPUFamily family;
    const char* name;
  };
  static const FamilyEntry kAppleFamilies[] = {
#if defined(__MAC_14_0) || defined(__IPHONE_17_0)
      {MTLGPUFamilyApple9, "apple9"},
#endif
      {MTLGPUFamilyApple8, "apple8"},
      {MTLGPUFamilyApple7, "apple7"},
      {MTLGPUFamilyApple6, "apple6"},
      {MTLGPUFamilyApple5, "apple5"},
      {MTLGPUFamilyApple4, "apple4"},
      {MTLGPUFamilyApple3, "apple3"},
      {MTLGPUFamilyApple2, "apple2"},
      {MTLGPUFamilyApple1, "apple1"},
  };
  for (const auto& entry : kAppleFamilies) {
    if ([device supportsFamily:entry.family]) {
      *isAppleGpu = true;
      return entry.name;
    }
  }
  *isAppleGpu = false;
  return "non-apple";
}

bool parsePixelFormat(const char* name, MTLPixelFormat* outFormat) {
  if (std::strcmp(name, "rgba8unorm") == 0) {
    *outFormat = MTLPixelFormatRGBA8Unorm;
    return true;
  }
  if (std::strcmp(name, "rgba16float") == 0) {
    *outFormat = MTLPixelFormatRGBA16Float;
    return true;
  }
  return false;
}

id<MTLLibrary> compileLibraryFromPath(id<MTLDevice> device,
                                      const char* path,
                                      bool fastMath,
                                      std::string* outError) {
  NSError* err = nil;
  NSString* nsPath = [NSString stringWithUTF8String:path];
  NSString* source = [NSString stringWithContentsOfFile:nsPath
                                               encoding:NSUTF8StringEncoding
                                                  error:&err];
  if (!source) {
    *outError = err ? [[err localizedDescription] UTF8String] : "failed to read MSL file";
    return nil;
  }

  MTLCompileOptions* options = [MTLCompileOptions new];
  if (@available(macOS 15.0, *)) {
    options.mathMode = fastMath ? MTLMathModeFast : MTLMathModeSafe;
  } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    options.fastMathEnabled = fastMath ? YES : NO;
#pragma clang diagnostic pop
  }

  id<MTLLibrary> lib = [device newLibraryWithSource:source options:options error:&err];
  if (!lib) {
    *outError = err ? [[err localizedDescription] UTF8String] : "Metal shader compilation failed";
    return nil;
  }
  return lib;
}

id<MTLLibrary> loadMetallibFromPath(id<MTLDevice> device,
                                    const char* path,
                                    std::string* outError) {
  NSError* err = nil;
  NSString* nsPath = [NSString stringWithUTF8String:path];
  NSData* fileData = [NSData dataWithContentsOfFile:nsPath options:0 error:&err];
  if (!fileData) {
    *outError = err ? [[err localizedDescription] UTF8String] : "failed to read metallib file";
    return nil;
  }
  dispatch_data_t d = dispatch_data_create(fileData.bytes, fileData.length,
                                           dispatch_get_global_queue(0, 0),
                                           DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> lib = [device newLibraryWithData:d error:&err];
  if (!lib) {
    *outError = err ? [[err localizedDescription] UTF8String] : "Metal metallib load failed";
    return nil;
  }
  return lib;
}

id<MTLFunction> findFirstFunction(id<MTLLibrary> lib, MTLFunctionType targetType) {
  for (NSString* name in [lib functionNames]) {
    id<MTLFunction> fn = [lib newFunctionWithName:name];
    if (fn && [fn functionType] == targetType) {
      return fn;
    }
  }
  return nil;
}

void printUsage(const char* argv0) {
  std::fprintf(stderr,
               "Usage: %s (--probe-host | --output <archive.bin> (--msl <file> | --vs <file> --fs <file> | --vs-metallib <file> --fs-metallib <file>)) "
               "[--pixel-format rgba8unorm|rgba16float] [--no-fast-math]\n",
               argv0);
}

}  // namespace

int main(int argc, const char** argv) {
  @autoreleasepool {
    bool probeHost = false;
    bool fastMath = true;
    bool withDepth = false;
    const char* outputPath = nullptr;
    const char* mslPath = nullptr;
    const char* vsPath = nullptr;
    const char* fsPath = nullptr;
    const char* vsMetallibPath = nullptr;
    const char* fsMetallibPath = nullptr;
    MTLPixelFormat pixelFormat = MTLPixelFormatRGBA8Unorm;

    for (int i = 1; i < argc; ++i) {
      const char* arg = argv[i];
      if (std::strcmp(arg, "--probe-host") == 0) {
        probeHost = true;
      } else if (std::strcmp(arg, "--no-fast-math") == 0) {
        fastMath = false;
      } else if (std::strcmp(arg, "--with-depth") == 0) {
        withDepth = true;
      } else if (std::strcmp(arg, "--output") == 0 && i + 1 < argc) {
        outputPath = argv[++i];
      } else if (std::strcmp(arg, "--msl") == 0 && i + 1 < argc) {
        mslPath = argv[++i];
      } else if (std::strcmp(arg, "--vs") == 0 && i + 1 < argc) {
        vsPath = argv[++i];
      } else if (std::strcmp(arg, "--fs") == 0 && i + 1 < argc) {
        fsPath = argv[++i];
      } else if (std::strcmp(arg, "--vs-metallib") == 0 && i + 1 < argc) {
        vsMetallibPath = argv[++i];
      } else if (std::strcmp(arg, "--fs-metallib") == 0 && i + 1 < argc) {
        fsMetallibPath = argv[++i];
      } else if (std::strcmp(arg, "--pixel-format") == 0 && i + 1 < argc) {
        if (!parsePixelFormat(argv[++i], &pixelFormat)) {
          std::fprintf(stderr, "Unsupported pixel format: %s\n", argv[i]);
          return 2;
        }
      } else {
        printUsage(argv[0]);
        return 2;
      }
    }

    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
      std::printf("{\"available\":false,\"reason\":\"no-metal-device\"}\n");
      return 77;
    }

    bool isAppleGpu = false;
    const char* gpuFamily = detectGpuFamily(device, &isAppleGpu);
    const char* deviceName = [[device name] UTF8String];
    NSOperatingSystemVersion osVer = [[NSProcessInfo processInfo] operatingSystemVersion];
    char osVerBuf[64];
    std::snprintf(osVerBuf, sizeof(osVerBuf), "%ld.%ld.%ld",
                  static_cast<long>(osVer.majorVersion),
                  static_cast<long>(osVer.minorVersion),
                  static_cast<long>(osVer.patchVersion));

    if (probeHost) {
      std::printf("{\"available\":true,\"device_name\":\"%s\",\"gpu_family\":\"%s\","
                  "\"is_apple_gpu\":%s,\"macos_version\":\"%s\"}\n",
                  jsonEscape(deviceName).c_str(),
                  gpuFamily,
                  isAppleGpu ? "true" : "false",
                  osVerBuf);
      return 0;
    }

    const bool combinedMode = (mslPath != nullptr && vsPath == nullptr && fsPath == nullptr &&
                               vsMetallibPath == nullptr && fsMetallibPath == nullptr);
    const bool splitMode = (mslPath == nullptr && vsPath != nullptr && fsPath != nullptr &&
                            vsMetallibPath == nullptr && fsMetallibPath == nullptr);
    const bool metallibSplitMode = (mslPath == nullptr && vsPath == nullptr && fsPath == nullptr &&
                                    vsMetallibPath != nullptr && fsMetallibPath != nullptr);
    if (!outputPath || (!combinedMode && !splitMode && !metallibSplitMode)) {
      printUsage(argv[0]);
      return 2;
    }

    id<MTLFunction> vsFn = nil;
    id<MTLFunction> fsFn = nil;
    std::string compileError;

    if (combinedMode) {
      id<MTLLibrary> lib = compileLibraryFromPath(device, mslPath, fastMath, &compileError);
      if (!lib) {
        std::fprintf(stderr, "Failed to compile %s: %s\n", mslPath, compileError.c_str());
        return 1;
      }
      vsFn = findFirstFunction(lib, MTLFunctionTypeVertex);
      fsFn = findFirstFunction(lib, MTLFunctionTypeFragment);
    } else if (splitMode) {
      id<MTLLibrary> vsLib = compileLibraryFromPath(device, vsPath, fastMath, &compileError);
      if (!vsLib) {
        std::fprintf(stderr, "Failed to compile VS %s: %s\n", vsPath, compileError.c_str());
        return 1;
      }
      id<MTLLibrary> fsLib = compileLibraryFromPath(device, fsPath, fastMath, &compileError);
      if (!fsLib) {
        std::fprintf(stderr, "Failed to compile FS %s: %s\n", fsPath, compileError.c_str());
        return 1;
      }
      vsFn = findFirstFunction(vsLib, MTLFunctionTypeVertex);
      fsFn = findFirstFunction(fsLib, MTLFunctionTypeFragment);
    } else {
      id<MTLLibrary> vsLib = loadMetallibFromPath(device, vsMetallibPath, &compileError);
      if (!vsLib) {
        std::fprintf(stderr, "Failed to load VS metallib %s: %s\n", vsMetallibPath, compileError.c_str());
        return 1;
      }
      id<MTLLibrary> fsLib = loadMetallibFromPath(device, fsMetallibPath, &compileError);
      if (!fsLib) {
        std::fprintf(stderr, "Failed to load FS metallib %s: %s\n", fsMetallibPath, compileError.c_str());
        return 1;
      }
      vsFn = findFirstFunction(vsLib, MTLFunctionTypeVertex);
      fsFn = findFirstFunction(fsLib, MTLFunctionTypeFragment);
    }

    if (!vsFn || !fsFn) {
      std::fprintf(stderr, "Missing vertex or fragment function in compiled library\n");
      return 1;
    }

    NSError* err = nil;
    id<MTLBinaryArchive> archive =
        [device newBinaryArchiveWithDescriptor:[MTLBinaryArchiveDescriptor new] error:&err];
    if (!archive) {
      std::fprintf(stderr, "Failed to create MTLBinaryArchive: %s\n",
                   err ? [[err localizedDescription] UTF8String] : "unknown error");
      return 1;
    }

    MTLRenderPipelineDescriptor* desc = [MTLRenderPipelineDescriptor new];
    desc.vertexFunction = vsFn;
    desc.fragmentFunction = fsFn;
    desc.colorAttachments[0].pixelFormat = pixelFormat;
    if (withDepth) {
      desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    }
    if ([vsFn vertexAttributes].count > 0) {
      MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
      NSUInteger maxAttr = 0;
      for (MTLVertexAttribute* attr in [vsFn vertexAttributes]) {
        NSUInteger loc = attr.attributeIndex;
        vd.attributes[loc].format = MTLVertexFormatFloat4;
        vd.attributes[loc].offset = loc * 16u;
        vd.attributes[loc].bufferIndex = 1u;
        if (loc > maxAttr) {
          maxAttr = loc;
        }
      }
      vd.layouts[1].stride = (maxAttr + 1u) * 16u;
      vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
      desc.vertexDescriptor = vd;
    }

    if (![archive addRenderPipelineFunctionsWithDescriptor:desc error:&err]) {
      std::fprintf(stderr, "Failed to add render pipeline to MTLBinaryArchive: %s\n",
                   err ? [[err localizedDescription] UTF8String] : "unknown error");
      return 1;
    }

    NSURL* outUrl = [NSURL fileURLWithPath:[NSString stringWithUTF8String:outputPath]];
    if (![archive serializeToURL:outUrl error:&err]) {
      std::fprintf(stderr, "Failed to serialize MTLBinaryArchive to %s: %s\n",
                   outputPath, err ? [[err localizedDescription] UTF8String] : "unknown error");
      return 1;
    }

    std::printf("{\"available\":true,\"device_name\":\"%s\",\"gpu_family\":\"%s\","
                "\"is_apple_gpu\":%s,\"macos_version\":\"%s\"}\n",
                jsonEscape(deviceName).c_str(),
                gpuFamily,
                isAppleGpu ? "true" : "false",
                osVerBuf);
    return 0;
  }
}
