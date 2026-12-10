#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "../../../src/winemetal/unix/winemetal_shader_compile_profile.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#define CHECK(value)                                                                       \
  do {                                                                                     \
    if (!(value)) {                                                                        \
      std::fprintf(stderr, "shader compile profile failed at %d: %s\n", __LINE__, #value); \
      std::abort();                                                                        \
    }                                                                                      \
  } while (false)

static id<MTLLibrary> compileLibraryWithProfile(id<MTLDevice> device, const char* source) {
  constexpr auto profile = dxmt9::shader::kCompileProfile;
  MTLCompileOptions* options = [MTLCompileOptions new];
  if (@available(macOS 15.0, *)) {
    options.languageVersion = static_cast<MTLLanguageVersion>(profile.languageVersion);
    options.mathMode = static_cast<MTLMathMode>(profile.mathMode);
    options.mathFloatingPointFunctions =
        static_cast<MTLMathFloatingPointFunctions>(profile.mathFunctions);
  } else {
    if (@available(macOS 14.0, *)) {
      options.languageVersion = MTLLanguageVersion3_1;
    } else if (@available(macOS 13.0, *)) {
      options.languageVersion = MTLLanguageVersion3_0;
    } else {
      options.languageVersion = MTLLanguageVersion2_4;
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    options.fastMathEnabled = YES;
#pragma clang diagnostic pop
  }
  options.preserveInvariance = profile.preserveInvariance;
  NSError* error = nil;
  NSString* nsSource = [NSString stringWithUTF8String:source];
  id<MTLLibrary> library = [device newLibraryWithSource:nsSource options:options error:&error];
  CHECK(library && !error);
  return library;
}

static void checkVertexPositionProfile(id<MTLDevice> device) {
  // These exact operands distinguish separate rounding (+0) from fused
  // evaluation (-2^-46). Amplify only the position result to a one-unit shift.
  constexpr std::array<uint32_t, 3> bits{0x3f800001u, 0x3f7ffffeu, 0xbf800000u};
  id<MTLBuffer> input = [device newBufferWithBytes:bits.data()
                                            length:sizeof(bits)
                                           options:MTLResourceStorageModeShared];
  input.label = @"Vertex invariance cancellation operands";
  for (const bool explicitFma : {false, true}) {
    std::string source =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "struct V { float4 position [[position, invariant]]; };\n"
        "vertex V vs(uint id [[vertex_id]], device const float* input [[buffer(0)]]) {\n"
        "float2 p[6]={float2(-1,-1),float2(1,-1),float2(-1,1),"
        "float2(-1,1),float2(1,-1),float2(1,1)};\n"
        "V out; out.position=float4(p[id],0,1);\n"
        "out.position.x += ";
    source += explicitFma ? "fma(input[0],input[1],input[2])" : "(input[0]*input[1]+input[2])";
    source += " * 70368744177664.0f; return out; }\n"
              "fragment float4 fs() { return float4(1); }\n";
    id<MTLLibrary> library = compileLibraryWithProfile(device, source.c_str());
    id<MTLFunction> vertex = [library newFunctionWithName:@"vs"];
    id<MTLFunction> fragment = [library newFunctionWithName:@"fs"];
    MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
    psoDesc.vertexFunction = vertex;
    psoDesc.fragmentFunction = fragment;
    psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    psoDesc.colorAttachments[0].writeMask = MTLColorWriteMaskAll;
    psoDesc.rasterizationEnabled = YES;
    psoDesc.rasterSampleCount = 1;
    psoDesc.maxTessellationFactor = 1;
    psoDesc.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
    NSError* psoError = nil;
    id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:psoDesc
                                                                                 error:&psoError];
    CHECK(pipeline && !psoError);
    auto* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                  width:8
                                                                 height:8
                                                              mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> target = [device newTextureWithDescriptor:td];
    target.label = @"Position arithmetic full-image oracle";
    auto* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLCommandBuffer> command = [queue commandBuffer];
    command.label =
        explicitFma ? @"Explicit FMA shifted negative control" : @"Invariant position reference";
    id<MTLRenderCommandEncoder> encoder = [command renderCommandEncoderWithDescriptor:pass];
    [encoder setRenderPipelineState:pipeline];
    [encoder setVertexBuffer:input offset:0 atIndex:0];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    [encoder endEncoding];
    [command commit];
    [command waitUntilCompleted];
    CHECK(command.status == MTLCommandBufferStatusCompleted && !command.error);
    std::array<uint8_t, 8 * 8 * 4> pixels{};
    [target getBytes:pixels.data()
         bytesPerRow:32
          fromRegion:MTLRegionMake2D(0, 0, 8, 8)
         mipmapLevel:0];
    for (unsigned y = 0; y < 8; ++y)
      for (unsigned x = 0; x < 8; ++x) {
        const auto offset = (y * 8 + x) * 4;
        const uint8_t expected = !explicitFma || x < 4 ? 255 : 0;
        CHECK(pixels[offset] == expected && pixels[offset + 1] == expected &&
              pixels[offset + 2] == expected && pixels[offset + 3] == 255);
      }
  }
}

static void checkDirectArgbufOracle(id<MTLDevice> device) {
  if (@available(macOS 15.0, *)) {
    if (device.argumentBuffersSupport != MTLArgumentBuffersTier2) {
      return;
    }
    constexpr const char* source =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "struct DirectArgBuf {\n"
        "  device const uint* buf;\n"
        "  texture2d<float> tex;\n"
        "  sampler samp;\n"
        "};\n"
        "kernel void argbuf_oracle(constant DirectArgBuf& args [[buffer(0)]],\n"
        "                          device uint* out [[buffer(1)]]) {\n"
        "  float4 c = args.tex.sample(args.samp, float2(0.5f, 0.5f), level(0.0f));\n"
        "  out[0] = args.buf[0];\n"
        "  out[1] = static_cast<uint>(c.r * 255.0f + 0.5f);\n"
        "  out[2] = static_cast<uint>(c.g * 255.0f + 0.5f);\n"
        "  out[3] = static_cast<uint>(c.b * 255.0f + 0.5f);\n"
        "}\n";
    id<MTLLibrary> library = compileLibraryWithProfile(device, source);
    id<MTLFunction> function = [library newFunctionWithName:@"argbuf_oracle"];
    CHECK(function);
    NSError* failure = nil;
    id<MTLComputePipelineState> pipeline = [device newComputePipelineStateWithFunction:function
                                                                                 error:&failure];
    CHECK(pipeline && !failure);

    const uint32_t payloadValue = 0x12345678u;
    id<MTLBuffer> srcBuf = [device newBufferWithBytes:&payloadValue
                                               length:sizeof(payloadValue)
                                              options:MTLResourceStorageModeShared];
    auto* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                  width:1
                                                                 height:1
                                                              mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [device newTextureWithDescriptor:td];
    const uint8_t rgba[4] = {12u, 34u, 56u, 255u};
    [tex replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:rgba bytesPerRow:4];

    auto* sd = [MTLSamplerDescriptor new];
    sd.minFilter = MTLSamplerMinMagFilterNearest;
    sd.magFilter = MTLSamplerMinMagFilterNearest;
    sd.supportArgumentBuffers = YES;
    id<MTLSamplerState> samp = [device newSamplerStateWithDescriptor:sd];

    id<MTLBuffer> argBuf = [device newBufferWithLength:sizeof(uint64_t) * 3
                                               options:MTLResourceStorageModeShared];
    id<MTLBuffer> outBuf = [device newBufferWithLength:sizeof(uint32_t) * 4
                                               options:MTLResourceStorageModeShared];
    CHECK(srcBuf && tex && samp && argBuf && outBuf);
    std::memset(outBuf.contents, 0, sizeof(uint32_t) * 4);

    auto* argSlots = static_cast<uint64_t*>(argBuf.contents);
    argSlots[0] = static_cast<uint64_t>(srcBuf.gpuAddress);
    argSlots[1] = static_cast<uint64_t>(tex.gpuResourceID._impl);
    argSlots[2] = static_cast<uint64_t>(samp.gpuResourceID._impl);

    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLCommandBuffer> command = [queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
    [encoder setComputePipelineState:pipeline];
    [encoder setBuffer:argBuf offset:0 atIndex:0];
    [encoder setBuffer:outBuf offset:0 atIndex:1];
    [encoder useResource:srcBuf usage:MTLResourceUsageRead];
    [encoder useResource:tex usage:MTLResourceUsageRead];
    [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [encoder endEncoding];
    [command commit];
    [command waitUntilCompleted];
    CHECK(command.status == MTLCommandBufferStatusCompleted && !command.error);

    const auto* out = static_cast<const uint32_t*>(outBuf.contents);
    CHECK(out[0] == 0x12345678u);
    CHECK(out[1] == 12u && out[2] == 34u && out[3] == 56u);
  }
}

int main() {
  static_assert(dxmt9::shader::kCompileProfile.languageVersion == MTLLanguageVersion3_2);
  static_assert(dxmt9::shader::kCompileProfile.mathMode == MTLMathModeFast);
  static_assert(dxmt9::shader::kCompileProfile.mathFunctions == MTLMathFloatingPointFunctionsFast);
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    CHECK(device);
    constexpr const char* source =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "kernel void profile(device const float* input [[buffer(0)]], device uint* output "
        "[[buffer(1)]]) {\n"
        "  output[0] = __METAL_VERSION__;\n"
        "  output[1] = as_type<uint>(input[0] * input[1] + input[2]);\n"
        "  output[2] = as_type<uint>(fma(input[0], input[1], input[2]));\n"
        "}\n";
    id<MTLLibrary> library = compileLibraryWithProfile(device, source);
    id<MTLFunction> function = [library newFunctionWithName:@"profile"];
    CHECK(function);
    NSError* failure = nil;
    id<MTLComputePipelineState> pipeline = [device newComputePipelineStateWithFunction:function
                                                                                 error:&failure];
    CHECK(pipeline && !failure);
    // Compute math remains fast; vertex-position invariance must not become
    // a global contract-off compiler policy. No constant folding from source.
    constexpr std::array<uint32_t, 3> bits{0x3f800001u, 0x3f7ffffeu, 0xbf800000u};
    id<MTLBuffer> input = [device newBufferWithBytes:bits.data()
                                              length:sizeof(bits)
                                             options:MTLResourceStorageModeShared];
    id<MTLBuffer> output = [device newBufferWithLength:12 options:MTLResourceStorageModeShared];
    CHECK(input && output);
    input.label = @"Exact cancellation operands";
    output.label = @"Production language and arithmetic witness";
    std::memset(output.contents, 0xff, 12);
    id<MTLCommandQueue> queue = [device newCommandQueue];
    queue.label = @"Production compile profile oracle";
    id<MTLCommandBuffer> command = [queue commandBuffer];
    command.label = @"Compiler-language and separate/FMA comparison";
    id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
    encoder.label = @"One pure profile witness";
    [encoder setComputePipelineState:pipeline];
    [encoder setBuffer:input offset:0 atIndex:0];
    [encoder setBuffer:output offset:0 atIndex:1];
    [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [encoder endEncoding];
    [command commit];
    [command waitUntilCompleted];
    CHECK(command.status == MTLCommandBufferStatusCompleted && !command.error);
    const auto* values = static_cast<const uint32_t*>(output.contents);
    std::printf("production MSL=%u, mad=0x%08x, fma=0x%08x\n", values[0], values[1], values[2]);
    CHECK(values[0] == 320u);
    CHECK(values[1] == 0xa8800000u);
    CHECK(values[2] == 0xa8800000u);
    checkVertexPositionProfile(device);
    checkDirectArgbufOracle(device);
  }
}
