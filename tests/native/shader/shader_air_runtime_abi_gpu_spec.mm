#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "pipeline/archive/dxmt9_metal_async_compile.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "pipeline/archive/dxmt9_shader_archive.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/ir/dxmt9_ffp_ir_lower.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_pp_narrow.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace dxmt9::air;
using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::ir;

namespace {

[[noreturn]] void fail(std::string msg) {
  throw std::runtime_error(std::move(msg));
}

void check(bool cond, std::string_view msg) {
  if (!cond) {
    fail(std::string(msg));
  }
}

constexpr u32 makeVersionToken(bool vertex, u32 major, u32 minor) {
  return (vertex ? 0xfffeu : 0xffffu) << 16 | (major << 8) | minor;
}
constexpr u32 makeInst(u32 op, u32 operandCount, u32 control = 0u) {
  return (op & 0xffffu) | ((control & 0xffu) << 16) | ((operandCount & 0xfu) << 24);
}
constexpr u32 makeDcl(u32 usage, u32 usageIndex, u32 texType = 2u) {
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16) | ((texType & 0xfu) << 27);
}
constexpr u32 makeDst(u32 regType, u32 regNum, u32 mask = 0xfu, u32 resultMod = 0u) {
  return (1u << 31) | ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11) |
         (regNum & 0x7ffu) | ((mask & 0xfu) << 16) | ((resultMod & 0xfu) << 20);
}
constexpr u32 makeSrc(u32 regType, u32 regNum, u32 swizzle = 0xe4u, u32 srcMod = 0u,
                      bool rel = false) {
  return (1u << 31) | ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11) |
         (regNum & 0x7ffu) | (rel ? (1u << 13) : 0u) | ((swizzle & 0xffu) << 16) |
         ((srcMod & 0xfu) << 24);
}
void emitDef(std::vector<u32>& out, u32 regIdx, float x, float y, float z, float w) {
  out.push_back(makeInst(kD3DSIO_DEF, 5u));
  out.push_back(makeDst(kD3DSPR_CONST, regIdx));
  out.push_back(std::bit_cast<u32>(x));
  out.push_back(std::bit_cast<u32>(y));
  out.push_back(std::bit_cast<u32>(z));
  out.push_back(std::bit_cast<u32>(w));
}
ShaderRef makeShaderRef(u64 hash, const std::vector<u32>& words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  code.bytes.assign(first, first + words.size() * sizeof(u32));
  code.hash = hash;
  return ShaderRef::makeBytecode(hash, std::move(code));
}

struct Vertex {
  float pos[4];
  float color[4];
  float uv[4];
};

constexpr u32 kRtSize = 16u;

id<MTLTexture> makeColorTarget(id<MTLDevice> dev, MTLPixelFormat fmt) {
  MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt
                                                                                width:kRtSize
                                                                               height:kRtSize
                                                                            mipmapped:NO];
  td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  td.storageMode = MTLStorageModeShared;
  return [dev newTextureWithDescriptor:td];
}

id<MTLTexture> makeDepthTarget(id<MTLDevice> dev) {
  MTLTextureDescriptor* td =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                         width:kRtSize
                                                        height:kRtSize
                                                     mipmapped:NO];
  td.usage = MTLTextureUsageRenderTarget;
  td.storageMode = MTLStorageModePrivate;
  return [dev newTextureWithDescriptor:td];
}

id<MTLTexture> makeMipTest2DTexture(id<MTLDevice> dev) {
  MTLTextureDescriptor* td =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                         width:8u
                                                        height:8u
                                                     mipmapped:YES];
  td.mipmapLevelCount = 4u;
  td.storageMode = MTLStorageModeShared;
  id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
  // Distinct constant color per mip level so LOD/Bias/Grad diffs show up immediately, plus UV quadrants at mip 0!
  std::array<u8, 8 * 8 * 4> mip0{};
  for (u32 y = 0; y < 8u; ++y) {
    for (u32 x = 0; x < 8u; ++x) {
      const size_t idx = (y * 8u + x) * 4u;
      mip0[idx + 0] = static_cast<u8>((x < 4u) ? 240u : 40u);
      mip0[idx + 1] = static_cast<u8>((y < 4u) ? 200u : 60u);
      mip0[idx + 2] = static_cast<u8>(80u + ((x + y) * 10u));
      mip0[idx + 3] = 255u;
    }
  }
  [tex replaceRegion:MTLRegionMake2D(0, 0, 8, 8)
         mipmapLevel:0
           withBytes:mip0.data()
         bytesPerRow:8u * 4u];
  const std::array<u32, 3> mipColors = {0xff20e020u, 0xff2020e0u, 0xffe0e020u};
  for (u32 lvl = 1u; lvl <= 3u; ++lvl) {
    const u32 dim = 8u >> lvl;
    std::vector<u32> data(dim * dim, mipColors[lvl - 1u]);
    [tex replaceRegion:MTLRegionMake2D(0, 0, dim, dim)
           mipmapLevel:lvl
             withBytes:data.data()
           bytesPerRow:dim * 4u];
  }
  return tex;
}

id<MTLTexture> makeTestCubeTexture(id<MTLDevice> dev) {
  MTLTextureDescriptor* td =
      [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                            size:4u
                                                       mipmapped:NO];
  td.storageMode = MTLStorageModeShared;
  id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
  const std::array<std::array<u8, 4>, 6> faceColors = {{
      {250, 30, 30, 255},
      {30, 250, 30, 255},
      {30, 30, 250, 255},
      {240, 240, 30, 255},
      {240, 30, 240, 255},
      {30, 240, 240, 255},
  }};
  for (u32 face = 0; face < 6u; ++face) {
    std::vector<u8> pixels(4u * 4u * 4u);
    for (size_t i = 0; i < 16u; ++i) {
      std::copy_n(faceColors[face].data(), 4u, pixels.data() + i * 4u);
    }
    [tex replaceRegion:MTLRegionMake2D(0, 0, 4, 4)
           mipmapLevel:0
                 slice:face
             withBytes:pixels.data()
           bytesPerRow:4u * 4u
         bytesPerImage:pixels.size()];
  }
  return tex;
}

id<MTLTexture> makeTestVolumeTexture(id<MTLDevice> dev) {
  MTLTextureDescriptor* td = [MTLTextureDescriptor new];
  td.textureType = MTLTextureType3D;
  td.pixelFormat = MTLPixelFormatRGBA8Unorm;
  td.width = 4u;
  td.height = 4u;
  td.depth = 4u;
  td.storageMode = MTLStorageModeShared;
  id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
  std::vector<u8> data(4u * 4u * 4u * 4u);
  for (u32 z = 0; z < 4u; ++z) {
    for (u32 y = 0; y < 4u; ++y) {
      for (u32 x = 0; x < 4u; ++x) {
        const size_t idx = ((z * 4u + y) * 4u + x) * 4u;
        data[idx + 0] = static_cast<u8>(40u + x * 60u);
        data[idx + 1] = static_cast<u8>(40u + y * 60u);
        data[idx + 2] = static_cast<u8>(40u + z * 60u);
        data[idx + 3] = 255u;
      }
    }
  }
  [tex replaceRegion:MTLRegionMake3D(0, 0, 0, 4, 4, 4)
         mipmapLevel:0
               slice:0
           withBytes:data.data()
         bytesPerRow:4u * 4u
       bytesPerImage:4u * 4u * 4u];
  return tex;
}

id<MTLSamplerState> makeSampler(id<MTLDevice> dev, bool linear = true) {
  MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new];
  sd.minFilter = linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
  sd.magFilter = linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
  sd.mipFilter = linear ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
  sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
  sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
  sd.rAddressMode = MTLSamplerAddressModeClampToEdge;
  sd.supportArgumentBuffers = YES;
  return [dev newSamplerStateWithDescriptor:sd];
}

MTLVertexDescriptor* makeVertexDesc(const IrModule& vsIr) {
  MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
  for (const auto& in : vsIr.inputs) {
    vd.attributes[in.locationIndex].format = MTLVertexFormatFloat4;
    vd.attributes[in.locationIndex].offset = in.locationIndex * 16u;
    vd.attributes[in.locationIndex].bufferIndex = 1u;
  }
  vd.layouts[1].stride = sizeof(Vertex);
  vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  return vd;
}

id<MTLRenderPipelineState> buildPso(id<MTLDevice> dev, const IrModule& vsIr, const IrModule& fsIr,
                                    bool useAir, u32 rtCount, MTLPixelFormat depthFmt) {
  NSError* err = nil;
  id<MTLFunction> vsFn = nil;
  id<MTLFunction> fsFn = nil;
  const AirEmitOptions airOpts{.abiMode = AirAbiMode::RuntimeDirect};
  if (useAir) {
    const auto vsAir = emitSsaIrToMetallib(vsIr, airOpts);
    check(vsAir.has_value(), "RuntimeDirect VS AIR emit failed: " + (vsAir ? "" : vsAir.error()));
    const auto fsAir = emitSsaIrToMetallib(fsIr, airOpts);
    check(fsAir.has_value(), "RuntimeDirect FS AIR emit failed: " + (fsAir ? "" : fsAir.error()));
    dispatch_data_t vd =
        dispatch_data_create(vsAir->metallibBytes.data(), vsAir->metallibBytes.size(), nullptr,
                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    dispatch_data_t fd =
        dispatch_data_create(fsAir->metallibBytes.data(), fsAir->metallibBytes.size(), nullptr,
                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> vsLib = [dev newLibraryWithData:vd error:&err];
    check(vsLib != nil, "newLibraryWithData VS failed");
    id<MTLLibrary> fsLib = [dev newLibraryWithData:fd error:&err];
    check(fsLib != nil, "newLibraryWithData FS failed");
    vsFn = [vsLib newFunctionWithName:@"dxmt9_vs"];
    fsFn = [fsLib newFunctionWithName:@"dxmt9_fs"];
  } else {
    const std::string vsMsl = emitSsaIrToMsl(vsIr, {.entryName = "dxmt9_vs"});
    const std::string fsMsl = emitSsaIrToMsl(fsIr, {.entryName = "dxmt9_fs"});
    id<MTLLibrary> vsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:vsMsl.c_str()]
                                             options:nil
                                               error:&err];
    check(vsLib != nil, "MSL VS compile failed: " +
                            std::string(err ? [[err localizedDescription] UTF8String] : ""));
    id<MTLLibrary> fsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:fsMsl.c_str()]
                                             options:nil
                                               error:&err];
    check(fsLib != nil, "MSL FS compile failed: " +
                            std::string(err ? [[err localizedDescription] UTF8String] : ""));
    vsFn = [vsLib newFunctionWithName:@"dxmt9_vs"];
    fsFn = [fsLib newFunctionWithName:@"dxmt9_fs"];
  }
  check(vsFn && fsFn, "missing entry function");

  MTLRenderPipelineDescriptor* desc = [MTLRenderPipelineDescriptor new];
  desc.vertexFunction = vsFn;
  desc.fragmentFunction = fsFn;
  for (u32 i = 0; i < rtCount; ++i) {
    desc.colorAttachments[i].pixelFormat = MTLPixelFormatRGBA8Unorm;
  }
  desc.depthAttachmentPixelFormat = depthFmt;
  desc.vertexDescriptor = makeVertexDesc(vsIr);
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:desc error:&err];
  check(pso != nil, std::string(useAir ? "AIR" : "MSL") + " PSO build failed: " +
                        (err ? [[err localizedDescription] UTF8String] : ""));
  return pso;
}

std::vector<u8> readRgba8(id<MTLTexture> tex) {
  std::vector<u8> out(kRtSize * kRtSize * 4u, 0u);
  [tex getBytes:out.data()
      bytesPerRow:kRtSize * 4u
       fromRegion:MTLRegionMake2D(0, 0, kRtSize, kRtSize)
      mipmapLevel:0];
  return out;
}

std::vector<float> readDepth32(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLTexture> depthTex) {
  id<MTLBuffer> buf = [dev newBufferWithLength:kRtSize * kRtSize * sizeof(float)
                                       options:MTLResourceStorageModeShared];
  id<MTLCommandBuffer> cb = [q commandBuffer];
  id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
  [blit copyFromTexture:depthTex
                   sourceSlice:0
                   sourceLevel:0
                  sourceOrigin:MTLOriginMake(0, 0, 0)
                    sourceSize:MTLSizeMake(kRtSize, kRtSize, 1)
                      toBuffer:buf
             destinationOffset:0
        destinationBytesPerRow:kRtSize * sizeof(float)
      destinationBytesPerImage:kRtSize * kRtSize * sizeof(float)];
  [blit endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  std::vector<float> out(kRtSize * kRtSize);
  std::memcpy(out.data(), [buf contents], out.size() * sizeof(float));
  return out;
}

std::pair<IrModule, IrModule> lowerPair(u64 baseHash, const std::vector<u32>& vsWords,
                                        const std::vector<u32>& psWords) {
  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(baseHash, vsWords),
                                                                 true, DrawDesc{});
  auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(baseHash + 1u, psWords), false, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
  const auto vsV = verifyIr(vsIr);
  check(vsV.has_value(), "VS verifyIr failed: " + (vsV ? "" : vsV.error().message));
  const auto fsV = verifyIr(fsIr);
  check(fsV.has_value(), "FS verifyIr failed: " + (fsV ? "" : fsV.error().message));
  optimizeSsaIr(vsIr);
  optimizeSsaIr(fsIr);
  check(verifyIr(vsIr).has_value() && verifyIr(fsIr).has_value(), "post-opt verifyIr failed");
  return {std::move(vsIr), std::move(fsIr)};
}

std::vector<u32> makeStandardVs(float uvZ = 0.25f, float uvW = 1.0f) {
  std::vector<u32> w = {
      makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 2u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u), makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 2u),
  };
  emitDef(w, 0u, 0.0f, 0.0f, uvZ, uvW);
  w.push_back(makeInst(kD3DSIO_MOV, 2u));
  w.push_back(makeDst(kD3DSPR_TEXCRDOUT, 0u));
  w.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  w.push_back(makeInst(kD3DSIO_MOV, 2u));
  w.push_back(makeDst(kD3DSPR_TEXCRDOUT, 1u));
  w.push_back(makeSrc(kD3DSPR_INPUT, 1u));
  w.push_back(makeInst(kD3DSIO_MOV, 2u));
  w.push_back(makeDst(kD3DSPR_TEXCRDOUT, 2u, 0x3u));
  w.push_back(makeSrc(kD3DSPR_INPUT, 2u));
  w.push_back(makeInst(kD3DSIO_MOV, 2u));
  w.push_back(makeDst(kD3DSPR_TEXCRDOUT, 2u, 0xcu));
  w.push_back(makeSrc(kD3DSPR_CONST, 0u));
  w.push_back(makeInst(kD3DSIO_END, 0u));
  return w;
}

void assertRgba8Match(const std::string& label, const std::vector<u8>& msl,
                      const std::vector<u8>& air) {
  check(msl.size() == air.size(), label + ": size mismatch");
  u32 nonZero = 0u;
  for (size_t i = 0; i < msl.size(); ++i) {
    if (msl[i] != 0u) ++nonZero;
    const int d = std::abs(static_cast<int>(msl[i]) - static_cast<int>(air[i]));
    if (d > 2) {
      fail(label + ": RGBA8 diff > 2 at byte " + std::to_string(i) +
           " msl=" + std::to_string(msl[i]) + " air=" + std::to_string(air[i]));
    }
  }
  check(nonZero > 0u, label + ": expected non-zero rendered pixels");
}

void runTexturedCase(id<MTLDevice> dev, id<MTLCommandQueue> q, const std::string& label, u64 hash,
                     const std::vector<u32>& vsWords, const std::vector<u32>& psWords,
                     id<MTLTexture> boundTex, id<MTLSamplerState> smp) {
  auto [vsIr, fsIr] = lowerPair(hash, vsWords, psWords);
  id<MTLRenderPipelineState> psoMsl = buildPso(dev, vsIr, fsIr, false, 1u, MTLPixelFormatInvalid);
  id<MTLRenderPipelineState> psoAir = buildPso(dev, vsIr, fsIr, true, 1u, MTLPixelFormatInvalid);

  const Vertex verts[6] = {
      {{-1, -1, 0.2f, 1}, {0.8f, 0.3f, 0.2f, 1}, {0, 1, 0.25f, 1}},
      {{1, -1, 0.2f, 1}, {0.2f, 0.8f, 0.3f, 1}, {1, 1, 0.50f, 1}},
      {{1, 1, 0.2f, 1}, {0.3f, 0.2f, 0.8f, 1}, {1, 0, 0.75f, 1}},
      {{-1, -1, 0.2f, 1}, {0.8f, 0.3f, 0.2f, 1}, {0, 1, 0.25f, 1}},
      {{1, 1, 0.2f, 1}, {0.3f, 0.2f, 0.8f, 1}, {1, 0, 0.75f, 1}},
      {{-1, 1, 0.2f, 1}, {0.6f, 0.6f, 0.6f, 1}, {0, 0, 0.10f, 1}},
  };
  const std::array<float, 16> cbuf = {
      0.5f, 0.5f, 0.5f, 1.0f, 1.2f, 0.8f, 0.4f, 1.0f,
      0.2f, 0.1f, 0.0f, 1.0f, 0.0f, 0.2f, 0.0f, 1.0f,
  };

  auto runOne = [&](id<MTLRenderPipelineState> pso) {
    id<MTLTexture> rt = makeColorTarget(dev, MTLPixelFormatRGBA8Unorm);
    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture = rt;
    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
    [enc setRenderPipelineState:pso];
    [enc setVertexBytes:verts length:sizeof(verts) atIndex:1];
    [enc setVertexBytes:cbuf.data() length:sizeof(cbuf) atIndex:0];
    [enc setFragmentBytes:cbuf.data() length:sizeof(cbuf) atIndex:0];
    [enc setFragmentTexture:boundTex atIndex:0];
    [enc setFragmentSamplerState:smp atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    return readRgba8(rt);
  };

  const auto pMsl = runOne(psoMsl);
  const auto pAir = runOne(psoAir);
  assertRgba8Match(label, pMsl, pAir);
  std::cout << "  runtime ABI parity [" << label << "]: PASS\n";
}

void testSampleTexModes(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  id<MTLTexture> tex2d = makeMipTest2DTexture(dev);
  id<MTLTexture> texCube = makeTestCubeTexture(dev);
  id<MTLTexture> tex3d = makeTestVolumeTexture(dev);
  id<MTLSamplerState> smp = makeSampler(dev, true);

  // 1. 2D Plain
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 2u),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_plain", 0xa100u, makeStandardVs(), ps, tex2d, smp);
  }
  // 2. 2D Project (TEXLDP, .w = 2.0f)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 2u),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u, 1u /* D3DSI_TEXLD_PROJECT */),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_project", 0xa110u, makeStandardVs(0.5f, 2.0f), ps, tex2d,
                    smp);
  }
  // 3. 2D Bias (TEXLDB, .w = 2.0f -> coarser mip!)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 2u),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u, 2u /* D3DSI_TEXLD_BIAS */),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_bias", 0xa120u, makeStandardVs(0.0f, 2.0f), ps, tex2d, smp);
  }
  // 4. 2D Explicit Lod (TEXLDL, .w = 1.0f)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 2u),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEXLDL, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_lod", 0xa130u, makeStandardVs(0.0f, 1.0f), ps, tex2d, smp);
  }
  // 5. 2D Grad (TEXLDD)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 2u),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEXLDD, 5u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeSrc(kD3DSPR_CONST, 2u),
        makeSrc(kD3DSPR_CONST, 3u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_grad", 0xa140u, makeStandardVs(), ps, tex2d, smp);
  }
  // 6. Cube
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 3u /* Cube */),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_cube", 0xa150u, makeStandardVs(0.75f, 1.0f), ps, texCube, smp);
  }
  // 7. Volume (3D)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 4u /* Volume */),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_volume3d", 0xa160u, makeStandardVs(0.65f, 1.0f), ps, tex3d,
                    smp);
  }
}

void testMrtODepthVFaceAndScratch(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  // 1. MRT + oDepth
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(10u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 1u),
        makeSrc(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_DEPTHOUT, 0u, 0x1u),
        makeSrc(kD3DSPR_INPUT, 1u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    auto [vsIr, fsIr] = lowerPair(0xa200u, makeStandardVs(), ps);
    id<MTLRenderPipelineState> psoMsl =
        buildPso(dev, vsIr, fsIr, false, 2u, MTLPixelFormatDepth32Float);
    id<MTLRenderPipelineState> psoAir =
        buildPso(dev, vsIr, fsIr, true, 2u, MTLPixelFormatDepth32Float);

    MTLDepthStencilDescriptor* dsd = [MTLDepthStencilDescriptor new];
    dsd.depthWriteEnabled = YES;
    dsd.depthCompareFunction = MTLCompareFunctionAlways;
    id<MTLDepthStencilState> dsState = [dev newDepthStencilStateWithDescriptor:dsd];

    const Vertex verts[6] = {
        {{-1, -1, 0.5f, 1}, {0.9f, 0.1f, 0.2f, 1}, {0.1f, 0.9f, 0.3f, 1}},
        {{1, -1, 0.5f, 1}, {0.1f, 0.9f, 0.2f, 1}, {0.9f, 0.9f, 0.3f, 1}},
        {{1, 1, 0.5f, 1}, {0.2f, 0.1f, 0.9f, 1}, {0.9f, 0.1f, 0.3f, 1}},
        {{-1, -1, 0.5f, 1}, {0.9f, 0.1f, 0.2f, 1}, {0.1f, 0.9f, 0.3f, 1}},
        {{1, 1, 0.5f, 1}, {0.2f, 0.1f, 0.9f, 1}, {0.9f, 0.1f, 0.3f, 1}},
        {{-1, 1, 0.5f, 1}, {0.5f, 0.5f, 0.5f, 1}, {0.1f, 0.1f, 0.3f, 1}},
    };
    struct MrtOut {
      std::vector<u8> rt0;
      std::vector<u8> rt1;
      std::vector<float> depth;
    };
    auto runMrt = [&](id<MTLRenderPipelineState> pso) -> MrtOut {
      id<MTLTexture> rt0 = makeColorTarget(dev, MTLPixelFormatRGBA8Unorm);
      id<MTLTexture> rt1 = makeColorTarget(dev, MTLPixelFormatRGBA8Unorm);
      id<MTLTexture> depth = makeDepthTarget(dev);
      MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
      rpd.colorAttachments[0].texture = rt0;
      rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
      rpd.colorAttachments[1].texture = rt1;
      rpd.colorAttachments[1].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[1].storeAction = MTLStoreActionStore;
      rpd.depthAttachment.texture = depth;
      rpd.depthAttachment.loadAction = MTLLoadActionClear;
      rpd.depthAttachment.clearDepth = 1.0;
      rpd.depthAttachment.storeAction = MTLStoreActionStore;
      id<MTLCommandBuffer> cb = [q commandBuffer];
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
      [enc setRenderPipelineState:pso];
      [enc setDepthStencilState:dsState];
      [enc setVertexBytes:verts length:sizeof(verts) atIndex:1];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      return {readRgba8(rt0), readRgba8(rt1), readDepth32(dev, q, depth)};
    };
    const auto m = runMrt(psoMsl);
    const auto a = runMrt(psoAir);
    assertRgba8Match("mrt_rt0", m.rt0, a.rt0);
    assertRgba8Match("mrt_rt1", m.rt1, a.rt1);
    for (size_t i = 0; i < m.depth.size(); ++i) {
      check(std::fabs(m.depth[i] - a.depth[i]) < 1e-4f, "mrt_odepth depth readback mismatch");
    }
    std::cout << "  runtime ABI parity [mrt_plus_odepth]: PASS\n";
  }

  // 2. VFace CW vs CCW triangles
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_MISCTYPE, 1u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEMP, 0u, 0xfu, 1u /* sat */),
        makeSrc(kD3DSPR_MISCTYPE, 1u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u, 0xfu, 1u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    auto [vsIr, fsIr] = lowerPair(0xa220u, makeStandardVs(), ps);
    id<MTLRenderPipelineState> psoMsl = buildPso(dev, vsIr, fsIr, false, 1u, MTLPixelFormatInvalid);
    id<MTLRenderPipelineState> psoAir = buildPso(dev, vsIr, fsIr, true, 1u, MTLPixelFormatInvalid);
    // Left half CCW, right half CW so frontFacing flips cleanly!
    const Vertex verts[6] = {
        {{-1, -1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{0, -1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{0, 1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{0, -1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{0, 1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{1, 1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
    };
    auto runVf = [&](id<MTLRenderPipelineState> pso) {
      id<MTLTexture> rt = makeColorTarget(dev, MTLPixelFormatRGBA8Unorm);
      MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
      rpd.colorAttachments[0].texture = rt;
      rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
      rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLCommandBuffer> cb = [q commandBuffer];
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
      [enc setCullMode:MTLCullModeNone];
      [enc setRenderPipelineState:pso];
      [enc setVertexBytes:verts length:sizeof(verts) atIndex:1];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      return readRgba8(rt);
    };
    assertRgba8Match("vface_cw_ccw", runVf(psoMsl), runVf(psoAir));
    std::cout << "  runtime ABI parity [vface_cw_ccw]: PASS\n";
  }

  // 3. Relative-indexed Scratch Array (`MOVA a0` + `r[a0.x]` write & read)
  {
    std::vector<u32> vs = {
        makeVersionToken(true, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(10u, 0u),
        makeDst(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(10u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEMP, 1u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOVA, 2u),
        makeDst(kD3DSPR_ADDR, 0u, 0x1u),
        makeSrc(kD3DSPR_INPUT, 0u, 0x00u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 3u),
        makeDst(kD3DSPR_TEXCRDOUT, 1u, 0xfu, 1u),
        makeSrc(kD3DSPR_TEMP, 0u, 0xe4u, 0u, true),
        makeSrc(kD3DSPR_ADDR, 0u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(10u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u, 0xfu, 1u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "scratch_rel_temp", 0xa240u, vs, ps, makeMipTest2DTexture(dev),
                    makeSampler(dev));
  }
}

void testRealPipelineCacheDualBackend(id<MTLDevice> dev) {
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};
  dxmt9::pipeline::Cache cache{};

  const auto vsWords = makeStandardVs();
  const std::vector<u32> psWords = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_END, 0u),
  };

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0xb001u, vsWords);
  ctx.pixelShader = makeShaderRef(0xb002u, psWords);
  ctx.useStageInVertexFetch = true;
  ctx.vertexDecl.elements = {
      {0u, 0u, 3u, 0u, 0u, 0u},
      {0u, 16u, 3u, 0u, 10u, 0u},
      {0u, 32u, 3u, 0u, 5u, 0u},
  };
  ctx.vertexDescriptor.attributeCount = 3u;
  for (u8 i = 0; i < 3u; ++i) {
    ctx.vertexDescriptor.attributes[i] =
        dxmt9::shaders::VertexAttributeDesc{i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4,
                                            3u, static_cast<std::uint16_t>(i * 16u)};
  }
  ctx.vertexDescriptor.layoutCount = 1u;
  ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
      1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};

  dxmt9::pipeline::ShaderVariantKey keyBase{};
  keyBase.hash = 0x12345678u;
  keyBase.useStageInVertexFetch = true;
  keyBase.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);

  setenv("DXMT9_SHADER_AIR_BACKEND", "0", 1);
  dxmt9::pipeline::ShaderVariantKey keyMsl = keyBase;
  keyMsl.airBackend = false;
  auto psoMsl = cache.getOrBuildDrawPipeline(mtlDev, keyMsl, ctx, nullptr).get();
  check(bool(psoMsl), "PipelineCache MSL PSO build failed");

  unsetenv("DXMT9_SHADER_AIR_BACKEND");
  dxmt9::pipeline::ShaderVariantKey keyAir = keyBase;
  keyAir.airBackend = true;
  // Debug check: why did keyAir not take AIR path in PipelineCache?
  {
    const auto vsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
    const auto fsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
    IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
    IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
    optimizeSsaIr(vsIr);
    optimizeSsaIr(fsIr);
    lowerRuntimeAbi(vsIr, &vsDec, ctx);
    lowerRuntimeAbi(fsIr, &fsDec, ctx);
    const auto vsV = verifyIr(vsIr);
    const auto fsV = verifyIr(fsIr);
    check(vsV.has_value(), "vsIr post-ABI invalid: " + (vsV ? "" : vsV.error().message));
    check(fsV.has_value(), "fsIr post-ABI invalid: " + (fsV ? "" : fsV.error().message));
    const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    const auto fsAir = emitSsaIrToMetallib(fsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    check(vsAir.has_value(), "vsAir failed: " + (vsAir ? "" : vsAir.error()));
    check(fsAir.has_value(), "fsAir failed: " + (fsAir ? "" : fsAir.error()));
    NSError* libErr = nil;
    dispatch_data_t vd =
        dispatch_data_create(vsAir->metallibBytes.data(), vsAir->metallibBytes.size(), nullptr,
                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> vsLib = [dev newLibraryWithData:vd error:&libErr];
    check(vsLib != nil, "vsLib load failed: " +
                            std::string(libErr ? [[libErr localizedDescription] UTF8String] : ""));
    dispatch_data_t fd =
        dispatch_data_create(fsAir->metallibBytes.data(), fsAir->metallibBytes.size(), nullptr,
                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> fsLib = [dev newLibraryWithData:fd error:&libErr];
    check(fsLib != nil, "fsLib load failed: " +
                            std::string(libErr ? [[libErr localizedDescription] UTF8String] : ""));
  }
  auto psoAir = cache.getOrBuildDrawPipeline(mtlDev, keyAir, ctx, nullptr).get();
  check(bool(psoAir), "PipelineCache AIR PSO build failed");
  check(psoMsl.handle != psoAir.handle, "PipelineCache must keep MSL and AIR PSOs distinct");

  // DirectSlots + fogActive = true under DXMT9_SHADER_AIR_BACKEND=1 now compiles natively through Direct AIR.
  {
    dxmt9::pipeline::ShaderVariantKey keyFog = keyAir;
    keyFog.fogActive = true;
    auto ctxFog = ctx;
    ctxFog.fogActive = true;
    auto psoFogAir = cache.getOrBuildDrawPipeline(mtlDev, keyFog, ctxFog, nullptr).get();
    check(bool(psoFogAir), "PipelineCache DirectSlots AIR fogActive PSO build failed");
  }

  // Function-constant specialization (useFunctionConstants = true) compiles natively through Direct AIR.
  {
    dxmt9::pipeline::ShaderVariantKey keyFc = keyAir;
    keyFc.alphaTestActive = true;
    keyFc.alphaTestFunc = 5u;
    auto ctxFc = ctx;
    ctxFc.useFunctionConstants = true;
    ctxFc.alphaTestActive = true;
    auto psoFc = cache.getOrBuildDrawPipeline(mtlDev, keyFc, ctxFc, nullptr).get();
    check(bool(psoFc), "PipelineCache Direct AIR function-constant PSO build failed");
  }

  // Genuinely MSL-only debug override (DXMT9_DEBUG_FORCE_FRAGMENT_COLOR=1) must fail closed to MSL PSO.
  {
    setenv("DXMT9_DEBUG_FORCE_FRAGMENT_COLOR", "1", 1);
    dxmt9::pipeline::ShaderVariantKey keyFallback = keyAir;
    keyFallback.debugEnvKey = 0xdeadbeefu;
    auto psoFallback = cache.getOrBuildDrawPipeline(mtlDev, keyFallback, ctx, nullptr).get();
    unsetenv("DXMT9_DEBUG_FORCE_FRAGMENT_COLOR");
    check(bool(psoFallback), "PipelineCache fail-closed fallback to MSL PSO failed");
  }
  unsetenv("DXMT9_SHADER_AIR_BACKEND");
  std::cout << "  PipelineCache dual-backend routing & fail-closed fallback: PASS\n";
}

void testUnifiedMslVsDirectAirRuntimeAbiParity(id<MTLDevice> dev, id<MTLCommandQueue> q);

struct alignas(16) HostProgVsFixup {
  float clipPlanes[6][4]{};
  float halfPixelFixup[2]{0.0f, 0.0f};
  u32 clipPlaneMask = 0u;
  float pointSize = 1.0f;
  float pointSizeMin = 1.0f;
  float pointSizeMax = 64.0f;
  float _pad0 = 0.0f;
  float _pad1 = 0.0f;
};

struct alignas(16) HostFfpPsConsts {
  float textureFactor[4]{1.0f, 1.0f, 1.0f, 1.0f};
  float stageConstants[8][4]{};
  float alphaRef = 0.5f;
  float fogStart = 0.2f;
  float fogEnd = 0.8f;
  float fogDensity = 1.5f;
  u32 alphaTestEnable = 0u;
  u32 alphaTestFunc = 0u;
  u32 fogMode = 0u;
  u32 fogSource = 0u;
  float bumpEnvMat[8][4]{};
  float bumpEnvLum[8][2]{};
  float fogColor[4]{0.2f, 0.4f, 0.8f, 1.0f};
};

struct HostDrawVolatile {
  i32 vertexBaseIndex = 0;
  u32 vertexStreamOffset = 0u;
  u32 vertexStreamStride = sizeof(Vertex);
  u32 vsBoolMask = 0u;
  u32 streamInstanceDivisors[16]{};
};

struct HostFsVolatile {
  u32 alphaTest = 0u;
  float alphaRef = 0.5f;
  u32 sampleMask = 0xffffffffu;
  u32 psBoolMask = 0u;
};

struct alignas(16) HostVsConsts {
  float vsFloatConst[256][4]{};
  i32 vsIntConst[16][4]{};
  u32 vsBoolConst[16]{};
};

struct alignas(16) HostPsConsts {
  float psFloatConst[224][4]{};
  i32 psIntConst[16][4]{};
  u32 psBoolConst[16]{};
};

id<MTLRenderPipelineState> compileRuntimeMslPso(id<MTLDevice> dev, const std::string& vsSrc,
                                                const std::string& fsSrc,
                                                const dxmt9::drawshader::ShaderSourceContext& ctx,
                                                id<MTLFunction>* outFsFn = nullptr,
                                                bool forceFc = false, u32 fcX8Mask = 0u,
                                                bool fcAlpha = false, bool fcFog = false) {
  NSError* err = nil;
  MTLCompileOptions* opts = [MTLCompileOptions new];
  id<MTLLibrary> vsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:vsSrc.c_str()]
                                           options:opts
                                             error:&err];
  check(vsLib != nil, "runtime VS MSL compile failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));
  id<MTLLibrary> fsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:fsSrc.c_str()]
                                           options:opts
                                             error:&err];
  check(fsLib != nil, "runtime FS MSL compile failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));

  id<MTLFunction> vsFn = [vsLib newFunctionWithName:@"dxmt9_vs"];
  id<MTLFunction> fsFn = nil;
  if (forceFc && ctx.useFunctionConstants) {
    MTLFunctionConstantValues* fcv = [MTLFunctionConstantValues new];
    const u32 fcAlphaU32 = fcAlpha ? 8u : 0u;
    const u32 fcFogU32 = fcFog ? 5u : 0u;
    [fcv setConstantValue:&fcX8Mask type:MTLDataTypeUInt atIndex:0];
    [fcv setConstantValue:&fcAlphaU32 type:MTLDataTypeUInt atIndex:1];
    [fcv setConstantValue:&fcFogU32 type:MTLDataTypeUInt atIndex:2];
    fsFn = [fsLib newFunctionWithName:@"dxmt9_fs" constantValues:fcv error:&err];
    check(fsFn != nil, "newFunctionWithName FC failed: " +
                           std::string(err ? [[err localizedDescription] UTF8String] : ""));
  } else {
    fsFn = [fsLib newFunctionWithName:@"dxmt9_fs"];
  }
  check(vsFn && fsFn, "missing dxmt9_vs/dxmt9_fs");
  if (outFsFn) *outFsFn = fsFn;

  MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
  psoDesc.vertexFunction = vsFn;
  psoDesc.fragmentFunction = fsFn;
  psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
  if (ctx.halfColorOutputMask & 1u) {
    // half4 color0 still targets RGBA8Unorm in D3D9!
  }
  psoDesc.rasterSampleCount = ctx.sampleCount > 1u ? ctx.sampleCount : 1u;
  if (ctx.useStageInVertexFetch) {
    MTLVertexDescriptor* vd = [MTLVertexDescriptor new];
    for (u32 a = 0u; a < ctx.vertexDescriptor.attributeCount && a < 3u; ++a) {
      vd.attributes[a].format = MTLVertexFormatFloat4;
      vd.attributes[a].offset = a * 16u;
      vd.attributes[a].bufferIndex = 1u;
    }
    vd.layouts[1].stride = sizeof(Vertex);
    vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
    psoDesc.vertexDescriptor = vd;
  }
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:psoDesc error:&err];
  check(pso != nil,
        "runtime PSO failed: " + std::string(err ? [[err localizedDescription] UTF8String] : ""));
  return pso;
}

std::vector<u8> drawRuntimeMslAndReadback(id<MTLDevice> dev, id<MTLCommandQueue> q,
                                          id<MTLRenderPipelineState> pso,
                                          const dxmt9::drawshader::ShaderSourceContext& ctx,
                                          id<MTLFunction> /*fsFn*/, id<MTLTexture> tex0,
                                          id<MTLBuffer> vsBuf, id<MTLBuffer> psBuf,
                                          const HostProgVsFixup& ffpVs,
                                          const HostFfpPsConsts& ffpPs, const HostDrawVolatile& dv,
                                          const HostFsVolatile& fsv, float lodBias = 0.0f) {
  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                         width:kRtSize
                                                        height:kRtSize
                                                     mipmapped:NO];
  rtDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  rtDesc.storageMode = (ctx.sampleCount > 1u) ? MTLStorageModePrivate : MTLStorageModeShared;
  if (ctx.sampleCount > 1u) {
    rtDesc.textureType = MTLTextureType2DMultisample;
    rtDesc.sampleCount = ctx.sampleCount;
  }
  id<MTLTexture> rt = [dev newTextureWithDescriptor:rtDesc];
  id<MTLTexture> resolveRt =
      (ctx.sampleCount > 1u) ? makeColorTarget(dev, MTLPixelFormatRGBA8Unorm) : rt;

  const std::array<Vertex, 4> quad = {{
      {{-1.0f, -1.0f, 0.25f, 1.0f}, {1.0f, 0.2f, 0.1f, 0.9f}, {0.0f, 1.0f, 0.25f, 1.0f}},
      {{1.0f, -1.0f, 0.75f, 1.0f}, {0.2f, 0.8f, 0.3f, 0.4f}, {1.0f, 1.0f, 0.25f, 1.0f}},
      {{-1.0f, 1.0f, 0.50f, 1.0f}, {0.1f, 0.4f, 0.9f, 0.7f}, {0.0f, 0.0f, 0.25f, 1.0f}},
      {{1.0f, 1.0f, 0.60f, 1.0f}, {0.9f, 0.9f, 0.9f, 0.2f}, {1.0f, 0.0f, 0.25f, 1.0f}},
  }};
  id<MTLBuffer> vb = [dev newBufferWithBytes:quad.data()
                                      length:sizeof(quad)
                                     options:MTLResourceStorageModeShared];

  MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new];
  sd.minFilter = MTLSamplerMinMagFilterNearest;
  sd.magFilter = MTLSamplerMinMagFilterNearest;
  sd.mipFilter = MTLSamplerMipFilterNearest;
  sd.supportArgumentBuffers = YES;
  id<MTLSamplerState> samp = [dev newSamplerStateWithDescriptor:sd];

  id<MTLBuffer> ffpVsBuf = [dev newBufferWithBytes:&ffpVs
                                            length:sizeof(ffpVs)
                                           options:MTLResourceStorageModeShared];
  id<MTLBuffer> ffpPsBuf = [dev newBufferWithBytes:&ffpPs
                                            length:sizeof(ffpPs)
                                           options:MTLResourceStorageModeShared];

  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor new];
  rpd.colorAttachments[0].texture = rt;
  rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
  rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
  if (ctx.sampleCount > 1u) {
    rpd.colorAttachments[0].resolveTexture = resolveRt;
    rpd.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
  } else {
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
  }

  id<MTLCommandBuffer> cb = [q commandBuffer];
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:pso];
  [enc setVertexBuffer:vb offset:0 atIndex:1];
  [enc setVertexBytes:&dv length:sizeof(dv) atIndex:5];
  [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
  if (ctx.samplerLodBias) {
    float biases[16]{lodBias};
    [enc setFragmentBytes:biases length:sizeof(biases) atIndex:4];
  }

  [enc setVertexBuffer:vsBuf offset:0 atIndex:0];
  [enc setVertexBuffer:ffpVsBuf offset:0 atIndex:3];
  [enc setFragmentBuffer:psBuf offset:0 atIndex:0];
  [enc setFragmentBuffer:ffpPsBuf offset:0 atIndex:3];
  if (tex0 != nil) {
    [enc setFragmentTexture:tex0 atIndex:0];
    [enc setFragmentSamplerState:samp atIndex:0];
  }

  [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  return readRgba8(resolveRt);
}

void testShadowRuntimeMslParity(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  const auto vsWords = makeStandardVs();
  const std::vector<u32> psTex30 = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u),    makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u),    makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),      makeInst(kD3DSIO_DCL, 2u),    makeDcl(0u, 0u, 2u),
      makeDst(kD3DSPR_SAMPLER, 0u),    makeInst(kD3DSIO_TEX, 3u),    makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_INPUT, 1u),      makeSrc(kD3DSPR_SAMPLER, 0u), makeInst(kD3DSIO_MUL, 3u),
      makeDst(kD3DSPR_COLOROUT, 0u),   makeSrc(kD3DSPR_TEMP, 0u),    makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_END, 0u),
  };

  id<MTLTexture> texColor = makeMipTest2DTexture(dev);
  id<MTLTexture> texDepth = makeDepthTarget(dev);
  // Fill readable depth texture for sampledDepth test (makeDepthTarget is Private; use R32Float or Depth32Float via blit):
  MTLTextureDescriptor* sdTd =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                         width:4
                                                        height:4
                                                     mipmapped:NO];
  sdTd.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
  sdTd.storageMode = MTLStorageModePrivate;
  id<MTLTexture> sampledDepthTex = [dev newTextureWithDescriptor:sdTd];
  {
    MTLRenderPassDescriptor* drp = [MTLRenderPassDescriptor new];
    drp.depthAttachment.texture = sampledDepthTex;
    drp.depthAttachment.loadAction = MTLLoadActionClear;
    drp.depthAttachment.clearDepth = 0.625;
    drp.depthAttachment.storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    [[cb renderCommandEncoderWithDescriptor:drp] endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
  }
  (void)texDepth;

  HostVsConsts vsC{};
  HostPsConsts psC{};
  id<MTLBuffer> vsBuf = [dev newBufferWithBytes:&vsC
                                         length:sizeof(vsC)
                                        options:MTLResourceStorageModeShared];
  id<MTLBuffer> psBuf = [dev newBufferWithBytes:&psC
                                         length:sizeof(psC)
                                        options:MTLResourceStorageModeShared];

  auto runParityCase =
      [&](const std::string& label, const std::vector<u32>& vWords, const std::vector<u32>& pWords,
          dxmt9::drawshader::ShaderSourceContext ctx, id<MTLTexture> tex0,
          const HostProgVsFixup& ffpVs, const HostFfpPsConsts& ffpPs, const HostFsVolatile& fsv,
          float lodBias = 0.0f, u32 fcX8Mask = 0u, bool fcAlpha = false, bool fcFog = false) {
        ctx.vertexShader = makeShaderRef(0xca5e0001u, vWords);
        ctx.pixelShader = makeShaderRef(0xca5e0002u, pWords);
        ctx.vertexDecl.elements = {
            {0u, 0u, 3u, 0u, 0u, 0u},
            {0u, 16u, 3u, 0u, 10u, 0u},
            {0u, 32u, 3u, 0u, 5u, 0u},
        };
        ctx.vertexDescriptor.attributeCount = 3u;
        for (u8 i = 0u; i < 3u; ++i) {
          ctx.vertexDescriptor.attributes[i] = dxmt9::shaders::VertexAttributeDesc{
              i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, static_cast<u16>(i * 16u)};
        }
        ctx.vertexDescriptor.layoutCount = 1u;
        ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
            1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};
        ctx.textures[0] = true;

        const std::string legVs =
            dxmt9::translator::makeTranslatedVertexSource(ctx.vertexShader, ctx).value();
        const std::string legFs =
            dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx).value();

        const auto vsDec =
            dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
        const auto fsDec =
            dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
        IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
        IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
        optimizeSsaIr(vsIr);
        optimizeSsaIr(fsIr);
        lowerRuntimeAbi(vsIr, &vsDec, ctx);
        lowerRuntimeAbi(fsIr, &fsDec, ctx);
        const auto vsV = verifyIr(vsIr);
        const auto fsV = verifyIr(fsIr);
        check(vsV.has_value(),
              label + " unified VS verifyIr failed: " + (vsV ? "" : vsV.error().message));
        check(fsV.has_value(),
              label + " unified FS verifyIr failed: " + (fsV ? "" : fsV.error().message));
        const std::string uniVs = tryEmitRuntimeMsl(vsIr).value();
        const std::string uniFs = tryEmitRuntimeMsl(fsIr).value();

        const auto legLiveness = dxmt9::translator::collectTranslatedFragmentVaryingLiveness(
            fsDec, ctx.fogActive && !ctx.stripFogForDebug);
        const auto irLiveness = collectIrFragmentVaryingLiveness(
            lowerD3dbcToSsaIr(fsDec), ctx.fogActive && !ctx.stripFogForDebug);
        check(irLiveness.color == legLiveness.color &&
                  irLiveness.secondaryColor == legLiveness.secondaryColor &&
                  irLiveness.texcoordMask == legLiveness.texcoordMask &&
                  irLiveness.fogFactor == legLiveness.fogFactor &&
                  irLiveness.pointSize == legLiveness.pointSize,
              label + " collectIrFragmentVaryingLiveness mismatch");

        id<MTLFunction> legFsFn = nil;
        id<MTLFunction> uniFsFn = nil;
        id<MTLRenderPipelineState> legPso = compileRuntimeMslPso(
            dev, legVs, legFs, ctx, &legFsFn, ctx.useFunctionConstants, fcX8Mask, fcAlpha, fcFog);
        id<MTLRenderPipelineState> uniPso = compileRuntimeMslPso(
            dev, uniVs, uniFs, ctx, &uniFsFn, ctx.useFunctionConstants, fcX8Mask, fcAlpha, fcFog);

        HostDrawVolatile dv{};
        const auto legPx = drawRuntimeMslAndReadback(dev, q, legPso, ctx, legFsFn, tex0, vsBuf,
                                                     psBuf, ffpVs, ffpPs, dv, fsv, lodBias);
        const auto uniPx = drawRuntimeMslAndReadback(dev, q, uniPso, ctx, uniFsFn, tex0, vsBuf,
                                                     psBuf, ffpVs, ffpPs, dv, fsv, lodBias);
        check(legPx == uniPx, label + " legacy MSL vs unified MSL GPU pixel diff!");
      };

  HostProgVsFixup fix{};
  HostFfpPsConsts ffp{};
  HostFsVolatile fsv{};

  // 1. DirectSlots + StageIn + Fog(linear) + AlphaTest(func=5 > 0.5) + clipPlaneMask
  {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.useStageInVertexFetch = true;
    ctx.fogActive = true;
    ctx.alphaTestActive = true;
    ctx.clipPlaneMask = 0x3u;
    HostProgVsFixup fixClip = fix;
    fixClip.clipPlaneMask = 0x3u;
    fixClip.clipPlanes[0][0] = 1.0f;
    fixClip.clipPlanes[0][3] = 0.0f;  // x >= 0
    fixClip.clipPlanes[1][1] = 1.0f;
    fixClip.clipPlanes[1][3] = 0.25f;  // y >= -0.25
    HostFfpPsConsts fogLinear = ffp;
    fogLinear.fogMode = 1u;
    fogLinear.fogStart = 0.3f;
    fogLinear.fogEnd = 0.7f;
    HostFsVolatile fsvGt = fsv;
    fsvGt.alphaTest = 5u;
    fsvGt.alphaRef = 0.5f;
    runParityCase("direct_stagein_fog_alphatest_clip", vsWords, psTex30, ctx, texColor, fixClip,
                  fogLinear, fsvGt);
  }

  // 2. DirectSlots + RawBufferPull + halfColorOutputMask + samplerLodBias + x8AlphaOne
  {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.useStageInVertexFetch = false;
    ctx.halfColorOutputMask = 0x1u;
    ctx.samplerLodBias = true;
    ctx.x8AlphaOneTextureMask = 0x1u;
    ctx.fogActive = true;
    HostFfpPsConsts fogExp2 = ffp;
    fogExp2.fogMode = 3u;
    runParityCase("direct_rawpull_half4_lodbias_x8", vsWords, psTex30, ctx, texColor, fix, fogExp2,
                  fsv, 2.0f);
  }

  // 3. DirectSlots + FunctionConstants ON/OFF (alphaTest + fog)
  {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.useFunctionConstants = true;
    ctx.useStageInVertexFetch = true;
    HostFfpPsConsts fogExp = ffp;
    fogExp.fogMode = 2u;
    HostFsVolatile fsvGe = fsv;
    fsvGe.alphaTest = 7u;
    fsvGe.alphaRef = 0.35f;
    runParityCase("direct_fc_on", vsWords, psTex30, ctx, texColor, fix, fogExp, fsvGe, 0.0f, 1u,
                  true, true);
    runParityCase("direct_fc_off", vsWords, psTex30, ctx, texColor, fix, fogExp, fsvGe, 0.0f, 0u,
                  false, false);
  }

  // 4. Fetch4 + MSAA sampleMask + sampledDepth + trimmed VSOut
  {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.useStageInVertexFetch = true;
    ctx.fetch4SamplerMask = 0x1u;
    ctx.sampleCount = 4u;
    ctx.multisampleMaskActive = true;
    ctx.fogActive = false;
    ctx.vsOutLayout.secondaryColor = false;
    ctx.vsOutLayout.fogFactor = false;
    ctx.vsOutLayout.pointSize = false;
    HostFsVolatile fsvMask = fsv;
    fsvMask.sampleMask = 0x3u;
    runParityCase("fetch4_msaa_trimmed_vsout", vsWords, psTex30, ctx, texColor, fix, ffp, fsvMask);
  }
  {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.useStageInVertexFetch = true;
    ctx.sampledDepthTextureMask = 0x1u;
    ctx.fogActive = false;
    runParityCase("sampled_depth", vsWords, psTex30, ctx, sampledDepthTex, fix, ffp, fsv);
  }

  // 5. ps_1_1 implicit TEX + CND
  {
    const std::vector<u32> ps11 = {
        makeVersionToken(false, 1u, 1u), makeInst(kD3DSIO_TEX, 1u), makeDst(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_MOV, 2u),       makeDst(kD3DSPR_TEMP, 1u), makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MUL, 3u),       makeDst(kD3DSPR_TEMP, 0u), makeSrc(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_TEMP, 1u),       makeInst(kD3DSIO_END, 0u),
    };
    const std::vector<u32> vs11 = {
        makeVersionToken(true, 1u, 1u), makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_RASTOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_ATTROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 2u),     makeInst(kD3DSIO_END, 0u),
    };
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.useStageInVertexFetch = true;
    ctx.fogActive = false;
    runParityCase("sm11_implicit_tex_vs_fs", vs11, ps11, ctx, texColor, fix, ffp, fsv);
  }

  std::cout
      << "  Wave 2 shadow parity (legacy MSL vs unified lowerRuntimeAbi+emitRuntimeMsl): PASS\n";
}

void testUnifiedMslVsDirectAirRuntimeAbiParity(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  const auto vsWords = makeStandardVs();
  const std::vector<u32> psTex30 = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u),    makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u),    makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),      makeInst(kD3DSIO_DCL, 2u),    makeDcl(0u, 0u, 2u),
      makeDst(kD3DSPR_SAMPLER, 0u),    makeInst(kD3DSIO_TEX, 3u),    makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_INPUT, 1u),      makeSrc(kD3DSPR_SAMPLER, 0u), makeInst(kD3DSIO_MUL, 3u),
      makeDst(kD3DSPR_COLOROUT, 0u),   makeSrc(kD3DSPR_TEMP, 0u),    makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_END, 0u),
  };

  id<MTLTexture> texColor = makeMipTest2DTexture(dev);
  HostVsConsts vsC{};
  HostPsConsts psC{};
  id<MTLBuffer> vsBuf = [dev newBufferWithBytes:&vsC
                                         length:sizeof(vsC)
                                        options:MTLResourceStorageModeShared];
  id<MTLBuffer> psBuf = [dev newBufferWithBytes:&psC
                                         length:sizeof(psC)
                                        options:MTLResourceStorageModeShared];

  auto runAirVsMslCase = [&](const std::string& label, dxmt9::drawshader::ShaderSourceContext ctx,
                             const HostProgVsFixup& ffpVs, const HostFfpPsConsts& ffpPs,
                             const HostFsVolatile& fsv, float lodBias = 0.0f) {
    ctx.vertexShader = makeShaderRef(0xda000001u, vsWords);
    ctx.pixelShader = makeShaderRef(0xda000002u, psTex30);
    ctx.useStageInVertexFetch = true;
    ctx.vertexDecl.elements = {
        {0u, 0u, 3u, 0u, 0u, 0u},
        {0u, 16u, 3u, 0u, 10u, 0u},
        {0u, 32u, 3u, 0u, 5u, 0u},
    };
    ctx.vertexDescriptor.attributeCount = 3u;
    for (u8 i = 0u; i < 3u; ++i) {
      ctx.vertexDescriptor.attributes[i] = dxmt9::shaders::VertexAttributeDesc{
          i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, static_cast<u16>(i * 16u)};
    }
    ctx.vertexDescriptor.layoutCount = 1u;
    ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
        1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};
    ctx.textures[0] = true;

    const auto vsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
    const auto fsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
    IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
    IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
    optimizeSsaIr(vsIr);
    optimizeSsaIr(fsIr);
    lowerRuntimeAbi(vsIr, &vsDec, ctx);
    lowerRuntimeAbi(fsIr, &fsDec, ctx);
    check(verifyIr(vsIr).has_value() && verifyIr(fsIr).has_value(), label + " verifyIr failed");

    const std::string mslVs = tryEmitRuntimeMsl(vsIr).value();
    const std::string mslFs = tryEmitRuntimeMsl(fsIr).value();
    id<MTLRenderPipelineState> mslPso = compileRuntimeMslPso(dev, mslVs, mslFs, ctx);

    const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    check(vsAir.has_value(), label + " VS AIR emit failed: " + (vsAir ? "" : vsAir.error()));
    const auto fsAir = emitSsaIrToMetallib(fsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    check(fsAir.has_value(), label + " FS AIR emit failed: " + (fsAir ? "" : fsAir.error()));

    NSError* err = nil;
    dispatch_data_t vd =
        dispatch_data_create(vsAir->metallibBytes.data(), vsAir->metallibBytes.size(), nullptr,
                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    dispatch_data_t fd =
        dispatch_data_create(fsAir->metallibBytes.data(), fsAir->metallibBytes.size(), nullptr,
                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> vsLib = [dev newLibraryWithData:vd error:&err];
    check(vsLib != nil, label + " VS newLibraryWithData failed: " +
                            std::string(err ? [[err localizedDescription] UTF8String] : ""));
    id<MTLLibrary> fsLib = [dev newLibraryWithData:fd error:&err];
    check(fsLib != nil, label + " FS newLibraryWithData failed: " +
                            std::string(err ? [[err localizedDescription] UTF8String] : ""));
    id<MTLFunction> vsFn = [vsLib newFunctionWithName:@"dxmt9_vs"];
    id<MTLFunction> fsFn = [fsLib newFunctionWithName:@"dxmt9_fs"];
    check(vsFn && fsFn, label + " missing AIR entry function");

    MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
    psoDesc.vertexFunction = vsFn;
    psoDesc.fragmentFunction = fsFn;
    psoDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    psoDesc.rasterSampleCount = ctx.sampleCount > 1u ? ctx.sampleCount : 1u;
    psoDesc.vertexDescriptor = makeVertexDesc(vsIr);
    id<MTLRenderPipelineState> airPso = [dev newRenderPipelineStateWithDescriptor:psoDesc
                                                                            error:&err];
    check(airPso != nil, label + " AIR PSO build failed: " +
                             std::string(err ? [[err localizedDescription] UTF8String] : ""));

    HostDrawVolatile dv{};
    const auto mslPx = drawRuntimeMslAndReadback(dev, q, mslPso, ctx, nil, texColor, vsBuf, psBuf,
                                                 ffpVs, ffpPs, dv, fsv, lodBias);
    const auto airPx = drawRuntimeMslAndReadback(dev, q, airPso, ctx, nil, texColor, vsBuf, psBuf,
                                                 ffpVs, ffpPs, dv, fsv, lodBias);
    check(mslPx == airPx, label + " Unified MSL vs Direct AIR pixel diff!");
  };

  HostProgVsFixup fix{};
  HostFfpPsConsts ffp{};
  HostFsVolatile fsv{};

  {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.fogActive = true;
    ctx.alphaTestActive = true;
    ctx.x8AlphaOneTextureMask = 0x1u;
    ctx.samplerLodBias = true;
    ctx.isPointPrimitive = false;
    HostFfpPsConsts ffpLin = ffp;
    ffpLin.fogMode = 1u;
    ffpLin.fogStart = 0.25f;
    ffpLin.fogEnd = 0.75f;
    HostFsVolatile fsvGt = fsv;
    fsvGt.alphaTest = 5u;
    fsvGt.alphaRef = 0.5f;
    runAirVsMslCase("air_vs_msl_fog_linear_alpha_x8_lodbias", ctx, fix, ffpLin, fsvGt, 2.0f);
  }
  {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.fogActive = true;
    ctx.alphaTestActive = true;
    ctx.halfColorOutputMask = 0x1u;
    ctx.sampleCount = 4u;
    ctx.multisampleMaskActive = true;
    ctx.clipPlaneMask = 0x1u;
    HostProgVsFixup fixClip = fix;
    fixClip.clipPlaneMask = 0x1u;
    fixClip.clipPlanes[0][0] = 1.0f;
    fixClip.clipPlanes[0][3] = 0.0f;
    HostFfpPsConsts ffpExp2 = ffp;
    ffpExp2.fogMode = 3u;
    HostFsVolatile fsvMask = fsv;
    fsvMask.sampleMask = 0x3u;
    runAirVsMslCase("air_vs_msl_clip_half4_msaa_exp2", ctx, fixClip, ffpExp2, fsvMask);
  }
  {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = makeShaderRef(0xda000001u, vsWords);
    ctx.useStageInVertexFetch = true;
    ctx.fogActive = true;
    ctx.alphaTestActive = true;
    ctx.halfColorOutputMask = 0x1u;
    ctx.sampleCount = 4u;
    ctx.multisampleMaskActive = true;
    ctx.clipPlaneMask = 0x3u;
    ctx.vertexDecl.elements = {
        {0u, 0u, 3u, 0u, 0u, 0u},
        {0u, 16u, 3u, 0u, 10u, 0u},
        {0u, 32u, 3u, 0u, 5u, 0u},
    };
    ctx.vertexDescriptor.attributeCount = 3u;
    for (u8 i = 0u; i < 3u; ++i) {
      ctx.vertexDescriptor.attributes[i] = dxmt9::shaders::VertexAttributeDesc{
          i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, static_cast<u16>(i * 16u)};
    }
    ctx.vertexDescriptor.layoutCount = 1u;
    ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
        1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};
    const auto vsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
    IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
    optimizeSsaIr(vsIr);
    lowerRuntimeAbi(vsIr, &vsDec, ctx);
    const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    check(!vsAir.has_value() && vsAir.error().find("multi-clip-plane") != std::string::npos,
          "multi-clip-plane VS must fall back to MSL emitter");
  }

  std::cout << "  Wave 3 Unified MSL vs Direct AIR runtime ABI parity: PASS\n";
}

void testDirectAirBankedFloatAndCompactIntParity(id<MTLDevice> dev) {
  // Verify Direct AIR supports Phase A direct banked VS (buffer 21..28) & PS (buffer 6..12)
  // float constants plus defFloats folding and produces Metal-validated MTLLibraries.
  const std::vector<u32> vsWords = {
      0xfffe0300u, 0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
      0x0200001fu, 0x80000000u, 0xe00f0000u,               // dcl_position o0
      0x03000002u, 0xe00f0000u, 0x90e40000u, 0xa0e40025u,  // add o0, v0, c37 (bank 1, slot 5)
      0x0000ffffu,
  };
  const std::vector<u32> psWords = {
      0xffff0300u,
      // def c0, 0.25, 0.5, 0.75, 1.0
      0x05000051u,
      0xa00f0000u,
      0x3e800000u,
      0x3f000000u,
      0x3f400000u,
      0x3f800000u,
      // add oC0, c0, c64 (bank 2, slot 0)
      0x03000002u,
      0x800f0800u,
      0xa0e40000u,
      0xa0e40040u,
      0x0000ffffu,
  };
  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.useStageInVertexFetch = true;
  ctx.vsDirectBankedFloat = true;
  ctx.psDirectBankedFloat = true;
  ctx.vertexShader = makeShaderRef(0xBEEF01u, vsWords);
  ctx.pixelShader = makeShaderRef(0xBEEF02u, psWords);
  ctx.vertexDecl.elements = {{0u, 0u, 2u /* FLOAT3 */, 0u, 0u /* POSITION */, 0u}};

  const auto vsDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
  const auto psDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule psIr = lowerD3dbcToSsaIr(psDec);
  optimizeSsaIr(vsIr);
  optimizeSsaIr(psIr);
  lowerRuntimeAbi(vsIr, &vsDec, ctx);
  lowerRuntimeAbi(psIr, &psDec, ctx);
  check(vsIr.abiContract.has_value() && vsIr.abiContract->usesVsBankedFloat,
        "VS ABI must enable usesVsBankedFloat");
  check(psIr.abiContract.has_value() && psIr.abiContract->usesPsBankedFloat,
        "PS ABI must enable usesPsBankedFloat");

  const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
  const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
  check(vsAir.has_value(), "Direct AIR banked VS failed: " + (vsAir ? "" : vsAir.error()));
  check(psAir.has_value(), "Direct AIR banked PS failed: " + (psAir ? "" : psAir.error()));

  NSError* err = nil;
  dispatch_data_t vd =
      dispatch_data_create(vsAir->metallibBytes.data(), vsAir->metallibBytes.size(), nullptr,
                           DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> vsLib = [dev newLibraryWithData:vd error:&err];
  check(vsLib != nil, "Banked AIR vsLib load failed");
  dispatch_data_t pd =
      dispatch_data_create(psAir->metallibBytes.data(), psAir->metallibBytes.size(), nullptr,
                           DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> psLib = [dev newLibraryWithData:pd error:&err];
  check(psLib != nil, "Banked AIR psLib load failed");
  id<MTLFunction> vf = [vsLib newFunctionWithName:@"dxmt9_vs"];
  id<MTLFunction> pf = [psLib newFunctionWithName:@"dxmt9_fs"];
  check(vf != nil && pf != nil, "Banked AIR entry functions missing");

  MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
  vdesc.attributes[0].format = MTLVertexFormatFloat3;
  vdesc.attributes[0].offset = 0;
  vdesc.attributes[0].bufferIndex = 1;
  vdesc.layouts[1].stride = MTLBufferLayoutStrideDynamic;
  vdesc.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
  rpd.vertexFunction = vf;
  rpd.fragmentFunction = pf;
  rpd.vertexDescriptor = vdesc;
  rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
  id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
  check(pso != nil, "Banked AIR PSO creation failed: " +
                        std::string(err ? [[err localizedDescription] UTF8String] : ""));
  std::cout << "  Direct AIR banked float & defFloats parity: PASS\n";
}

// Live Apple Silicon GPU differential oracle (Direct AIR vs MSL) for the 3
// newly-expanded Direct AIR capabilities:
//  1) Subpass Fusion `[[color(0)]]` tile-input fragment shader (`air.render_target` input).
//  2) `RawBufferPull` (`LoadVertexStream`) reading FLOAT3 + D3DCOLOR + UDEC3 + DEC3N.
//  3) `StageIn` `UDEC3` (d3dType 13u) 10/10/10 vertex attribute unpacking.
void testExpandedDirectAirSubpassFusionRawBufferPullAndUdec3(id<MTLDevice> dev,
                                                             id<MTLCommandQueue> q) {
  auto loadAirLib = [&](const std::vector<u8>& bytes) -> id<MTLLibrary> {
    NSError* err = nil;
    dispatch_data_t data =
        dispatch_data_create(bytes.data(), bytes.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> lib = [dev newLibraryWithData:data error:&err];
    check(lib != nil, "Expanded AIR newLibraryWithData failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));
    return lib;
  };
  auto loadMslLib = [&](const std::string& src) -> id<MTLLibrary> {
    NSError* err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:src.c_str()]
                                           options:nil
                                             error:&err];
    check(lib != nil, "Expanded MSL newLibraryWithSource failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));
    return lib;
  };

  // --- 1) Subpass Fusion `[[color(0)]]` tile-input live GPU parity ---
  {
    // VS 2.0: oPos = v0; oT0 = v1
    std::vector<u32> vsWords = {
        0xfffe0200u, 0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
        0x0200001fu, 0x80000005u, 0x900f0001u,               // dcl_texcoord0 v1
        0x02000001u, 0xc00f0000u, 0x90e40000u,               // mov oPos, v0
        0x02000001u, 0xe00f0000u, 0x90e40001u,               // mov oT0, v1
        0x0000ffffu,
    };
    // PS 2.0: texld r0, t0, s0; def c0 = (0.5, 1.0, 0.5, 1.0); mul oC0, r0, c0
    auto fbits = [](float f) { return std::bit_cast<u32>(f); };
    std::vector<u32> psWords = {
        0xffff0200u, 0x05000051u, 0xa00f0000u, fbits(0.5f), fbits(1.0f),
        fbits(0.5f), fbits(1.0f), 0x0200001fu, 0x80000000u, 0xb00f0000u,  // dcl t0
        0x0200001fu, 0x90000000u, 0xa00f0800u,                            // dcl_2d s0
        0x03000042u, 0x800f0000u, 0xb0e40000u, 0xa0e40800u,               // texld r0, t0, s0
        0x03000005u, 0x800f0800u, 0x80e40000u, 0xa0e40000u,               // mul oC0, r0, c0
        0x0000ffffu,
    };
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = makeShaderRef(0x51a00001u, vsWords);
    ctx.pixelShader = makeShaderRef(0x51a00002u, psWords);
    ctx.useStageInVertexFetch = true;
    ctx.vsDirectBankedFloat = true;
    ctx.psDirectBankedFloat = true;
    ctx.vsOutLayout.texcoordMask = 1u;
    ctx.vsOutLayout.texcoordWidth[0] = 4u;
    ctx.vertexDecl.elements = {
        {0u, 0u, 3u, 0u, 0u, 0u},   // FLOAT4 pos
        {0u, 16u, 3u, 0u, 5u, 0u},  // FLOAT4 tc0
    };
    ctx.fusedTileInputSamplers[0] = 0u;
    ctx.fusedTileLogicalSlots[0] = 0u;

    auto vsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
    auto psDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
    IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
    IrModule psIr = lowerD3dbcToSsaIr(psDec);
    optimizeSsaIr(vsIr);
    optimizeSsaIr(psIr);
    lowerRuntimeAbi(vsIr, &vsDec, ctx);
    lowerRuntimeAbi(psIr, &psDec, ctx);
    check(psIr.abiContract.has_value() && psIr.abiContract->fusedTileInputCount == 1u,
          "Subpass Fusion ABI must register 1 fused tile input");

    const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
    check(vsAir.has_value() && psAir.has_value(),
          "Direct AIR Subpass Fusion [[color(0)]] emit failed: " +
              (psAir ? std::string{} : psAir.error()));
    const auto vsMsl = tryEmitRuntimeMsl(vsIr);
    const auto psMsl = tryEmitRuntimeMsl(psIr);
    check(vsMsl.has_value() && psMsl.has_value(), "MSL Subpass Fusion emit failed");

    auto runFusedPass = [&](id<MTLLibrary> vLib, id<MTLLibrary> fLib) -> std::array<u8, 4> {
      MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
      vdesc.attributes[0].format = MTLVertexFormatFloat4;
      vdesc.attributes[0].offset = 0;
      vdesc.attributes[0].bufferIndex = 1;
      vdesc.attributes[1].format = MTLVertexFormatFloat4;
      vdesc.attributes[1].offset = 16;
      vdesc.attributes[1].bufferIndex = 1;
      vdesc.layouts[1].stride = 32;
      vdesc.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
      MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
      rpd.vertexFunction = [vLib newFunctionWithName:@"dxmt9_vs"];
      rpd.fragmentFunction = [fLib newFunctionWithName:@"dxmt9_fs"];
      rpd.vertexDescriptor = vdesc;
      rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
      NSError* err = nil;
      id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
      check(pso != nil, "Fused tile PSO build failed: " +
                            std::string(err ? [[err localizedDescription] UTF8String] : ""));

      MTLTextureDescriptor* td =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                             width:4
                                                            height:4
                                                         mipmapped:NO];
      td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      td.storageMode = MTLStorageModeShared;
      id<MTLTexture> rt = [dev newTextureWithDescriptor:td];

      struct V {
        float p[4];
        float t[4];
      };
      V verts[3] = {
          {{-1.f, -1.f, 0.f, 1.f}, {0.f, 0.f, 0.f, 1.f}},
          {{3.f, -1.f, 0.f, 1.f}, {2.f, 0.f, 0.f, 1.f}},
          {{-1.f, 3.f, 0.f, 1.f}, {0.f, 2.f, 0.f, 1.f}},
      };
      HostProgVsFixup fixup{};
      std::array<std::uint8_t, 384> dummyFfpPs{};
      id<MTLCommandBuffer> cb = [q commandBuffer];
      MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.colorAttachments[0].texture = rt;
      // Pre-populate tile memory with (0.4, 0.6, 0.8, 1.0) via clear!
      rp.colorAttachments[0].loadAction = MTLLoadActionClear;
      rp.colorAttachments[0].clearColor = MTLClearColorMake(0.4, 0.6, 0.8, 1.0);
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
      [enc setRenderPipelineState:pso];
      [enc setVertexBytes:verts length:sizeof(verts) atIndex:1];
      [enc setVertexBytes:&fixup length:sizeof(fixup) atIndex:3];
      [enc setFragmentBytes:dummyFfpPs.data() length:dummyFfpPs.size() atIndex:3];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      check(cb.status == MTLCommandBufferStatusCompleted, "Fused tile GPU CB failed");
      std::array<u8, 4> px{};
      [rt getBytes:px.data() bytesPerRow:16 fromRegion:MTLRegionMake2D(2, 2, 1, 1) mipmapLevel:0];
      return px;
    };

    const auto airPx =
        runFusedPass(loadAirLib(vsAir->metallibBytes), loadAirLib(psAir->metallibBytes));
    const auto mslPx = runFusedPass(loadMslLib(*vsMsl), loadMslLib(*psMsl));
    for (int c = 0; c < 4; ++c) {
      check(std::abs(int(airPx[c]) - int(mslPx[c])) <= 1,
            "Subpass Fusion [[color(0)]] AIR vs MSL pixel mismatch");
    }
    // Expected: (0.4*0.5=0.2 -> 51, 0.6*1.0=0.6 -> 153, 0.8*0.5=0.4 -> 102, 1.0 -> 255).
    check(std::abs(int(airPx[0]) - 51) <= 2 && std::abs(int(airPx[1]) - 153) <= 2 &&
              std::abs(int(airPx[2]) - 102) <= 2 && airPx[3] >= 253u,
          "Subpass Fusion [[color(0)]] AIR rendered wrong tile color");
  }

  // --- 2) RawBufferPull (FLOAT3 + D3DCOLOR + UDEC3 + DEC3N) & StageIn UDEC3 live GPU parity ---
  {
    // VS 2.0: oPos = v0; oD0 = v1 * (1/1023) for UDEC3 or direct v1 for D3DCOLOR.
    auto fbits = [](float f) { return std::bit_cast<u32>(f); };
    std::vector<u32> vsUdec3Words = {
        0xfffe0200u,           0x05000051u,           0xa00f0000u, fbits(1.0f / 1023.0f),
        fbits(1.0f / 1023.0f), fbits(1.0f / 1023.0f), fbits(1.0f), 0x0200001fu,
        0x80000000u,           0x900f0000u,                                      // dcl_position v0
        0x0200001fu,           0x8000000au,           0x900f0001u,               // dcl_color0 v1
        0x02000001u,           0xc00f0000u,           0x90e40000u,               // mov oPos, v0
        0x03000005u,           0xd00f0000u,           0x90e40001u, 0xa0e40000u,  // mul oD0, v1, c0
        0x0000ffffu,
    };
    std::vector<u32> psPassColorWords = {
        0xffff0200u, 0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl v0
        0x02000001u, 0x800f0800u, 0x90e40000u,               // mov oC0, v0
        0x0000ffffu,
    };
    auto testVertexFetchMode = [&](bool stageIn, u8 colorD3dType, u32 packedColorWord) {
      dxmt9::drawshader::ShaderSourceContext ctx{};
      ctx.vertexShader =
          makeShaderRef(stageIn ? 0x52a00001u : (0x52b00000u + colorD3dType), vsUdec3Words);
      ctx.pixelShader = makeShaderRef(0x52a00002u, psPassColorWords);
      ctx.useStageInVertexFetch = stageIn;
      ctx.vsDirectBankedFloat = true;
      ctx.psDirectBankedFloat = true;
      ctx.vsOutLayout.color = true;
      ctx.vertexDecl.elements = {
          {0u, 0u, 2u, 0u, 0u, 0u},              // FLOAT3 pos
          {0u, 12u, colorD3dType, 0u, 10u, 0u},  // colorD3dType
      };

      auto vsDec =
          dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
      auto psDec =
          dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
      IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
      IrModule psIr = lowerD3dbcToSsaIr(psDec);
      optimizeSsaIr(vsIr);
      optimizeSsaIr(psIr);
      lowerRuntimeAbi(vsIr, &vsDec, ctx);
      lowerRuntimeAbi(psIr, &psDec, ctx);

      const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
      const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
      check(vsAir.has_value() && psAir.has_value(), "Direct AIR UDEC3/RawBufferPull emit failed: " +
                                                        (vsAir ? std::string{} : vsAir.error()));
      const auto vsMsl = tryEmitRuntimeMsl(vsIr);
      const auto psMsl = tryEmitRuntimeMsl(psIr);
      check(vsMsl.has_value() && psMsl.has_value(), "MSL UDEC3/RawBufferPull emit failed");

      auto runDraw = [&](id<MTLLibrary> vLib, id<MTLLibrary> fLib) -> std::array<u8, 4> {
        MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
        rpd.vertexFunction = [vLib newFunctionWithName:@"dxmt9_vs"];
        rpd.fragmentFunction = [fLib newFunctionWithName:@"dxmt9_fs"];
        if (stageIn) {
          MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
          vdesc.attributes[0].format = MTLVertexFormatFloat3;
          vdesc.attributes[0].offset = 0;
          vdesc.attributes[0].bufferIndex = 1;
          vdesc.attributes[1].format = MTLVertexFormatUInt;
          vdesc.attributes[1].offset = 12;
          vdesc.attributes[1].bufferIndex = 1;
          vdesc.layouts[1].stride = 16;
          vdesc.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
          rpd.vertexDescriptor = vdesc;
        }
        rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        NSError* err = nil;
        id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
        check(pso != nil, "UDEC3/RawBufferPull PSO build failed: " +
                              std::string(err ? [[err localizedDescription] UTF8String] : ""));

        MTLTextureDescriptor* td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:4
                                                              height:4
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModeShared;
        id<MTLTexture> rt = [dev newTextureWithDescriptor:td];

        struct RawVert {
          float x, y, z;
          u32 packed;
        };
        RawVert verts[3] = {
            {-1.f, -1.f, 0.f, packedColorWord},
            {3.f, -1.f, 0.f, packedColorWord},
            {-1.f, 3.f, 0.f, packedColorWord},
        };
        HostProgVsFixup fixup{};
        std::array<std::uint8_t, 384> dummyFfpPs{};
        struct alignas(16) HostDrawVolatile {
          i32 baseIdx = 0;
          u32 streamOff = 0;
          u32 streamStride = 16u;
          u32 vsBoolMask = 0;
          u32 divisors[16]{};
        } dv{};
        id<MTLCommandBuffer> cb = [q commandBuffer];
        MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = rt;
        rp.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
        [enc setRenderPipelineState:pso];
        [enc setVertexBytes:verts length:sizeof(verts) atIndex:1];
        [enc setVertexBytes:&fixup length:sizeof(fixup) atIndex:3];
        [enc setFragmentBytes:dummyFfpPs.data() length:dummyFfpPs.size() atIndex:3];
        if (!stageIn) {
          [enc setVertexBytes:&dv length:sizeof(dv) atIndex:5];
        }
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        check(cb.status == MTLCommandBufferStatusCompleted, "UDEC3/RawBufferPull GPU CB failed");
        std::array<u8, 4> px{};
        [rt getBytes:px.data() bytesPerRow:16 fromRegion:MTLRegionMake2D(2, 2, 1, 1) mipmapLevel:0];
        return px;
      };

      const auto airPx =
          runDraw(loadAirLib(vsAir->metallibBytes), loadAirLib(psAir->metallibBytes));
      const auto mslPx = runDraw(loadMslLib(*vsMsl), loadMslLib(*psMsl));
      for (int c = 0; c < 4; ++c) {
        check(std::abs(int(airPx[c]) - int(mslPx[c])) <= 1,
              "UDEC3/RawBufferPull AIR vs MSL pixel mismatch");
      }
    };

    const u32 udec3Val = 256u | (512u << 10u) | (768u << 20u);
    testVertexFetchMode(/*stageIn=*/true, /*UDEC3=*/13u, udec3Val);
    testVertexFetchMode(/*stageIn=*/false, /*UDEC3=*/13u, udec3Val);
    testVertexFetchMode(/*stageIn=*/false, /*DEC3N=*/14u, (255u) | (511u << 10u) | (128u << 20u));
    testVertexFetchMode(/*stageIn=*/false, /*D3DCOLOR=*/4u, 0xff4080c0u);
    testVertexFetchMode(/*stageIn=*/false, /*UBYTE4N=*/8u, 0xffc08040u);
  }

  // --- 3) PS reading unwritten VS texcoord (`t1` / locn3 when VS only writes `t0`) ---
  {
    std::vector<u32> vsOnlyT0 = {
        0xfffe0200u, 0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
        0x02000001u, 0xc00f0000u, 0x90e40000u,               // mov oPos, v0
        0x0000ffffu,
    };
    std::vector<u32> psReadsUnwrittenT1 = {
        0xffff0200u, 0x0200001fu, 0x80000000u, 0xb00f0001u,  // dcl t1 (locn3 — NOT written by VS!)
        0x02000001u, 0x800f0800u, 0xb0e40001u,  // mov oC0, t1 -> must default to (0,0,0,1)
        0x0000ffffu,
    };
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = makeShaderRef(0x53a00001u, vsOnlyT0);
    ctx.pixelShader = makeShaderRef(0x53a00002u, psReadsUnwrittenT1);
    ctx.useStageInVertexFetch = true;
    ctx.vsDirectBankedFloat = true;
    ctx.psDirectBankedFloat = true;
    ctx.vsOutLayout.texcoordMask = 0u;  // VS writes NO texcoords!
    ctx.vertexDecl.elements = {{0u, 0u, 3u, 0u, 0u, 0u}};
    auto vsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
    auto psDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
    IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
    IrModule psIr = lowerD3dbcToSsaIr(psDec);
    optimizeSsaIr(vsIr);
    optimizeSsaIr(psIr);
    lowerRuntimeAbi(vsIr, &vsDec, ctx);
    lowerRuntimeAbi(psIr, &psDec, ctx);
    const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
    check(vsAir.has_value() && psAir.has_value(), "Unwritten PS varying AIR emit failed");
    MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
    vdesc.attributes[0].format = MTLVertexFormatFloat4;
    vdesc.attributes[0].offset = 0;
    vdesc.attributes[0].bufferIndex = 1;
    vdesc.layouts[1].stride = 16;
    vdesc.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
    MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
    rpd.vertexFunction = [loadAirLib(vsAir->metallibBytes) newFunctionWithName:@"dxmt9_vs"];
    rpd.fragmentFunction = [loadAirLib(psAir->metallibBytes) newFunctionWithName:@"dxmt9_fs"];
    rpd.vertexDescriptor = vdesc;
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    NSError* err = nil;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
    check(pso != nil, "Unwritten PS varying AIR PSO link failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));
  }

  // --- 4) StageIn VS declaring v1 absent from MTLVertexDescriptor (SFIV pattern) ---
  {
    std::vector<u32> vsMissingV1 = {
        0xfffe0200u, 0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
        0x0200001fu, 0x8000000au, 0x900f0001u,               // dcl_color v1 (NOT in vertexDecl!)
        0x02000001u, 0xc00f0000u, 0x90e40000u,               // mov oPos, v0
        0x02000001u, 0xd00f0000u, 0x90e40001u,               // mov oD0, v1
        0x0000ffffu,
    };
    std::vector<u32> psPassColor = {
        0xffff0200u, 0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl v0
        0x02000001u, 0x800f0800u, 0x90e40000u,               // mov oC0, v0
        0x0000ffffu,
    };
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = makeShaderRef(0x53a00003u, vsMissingV1);
    ctx.pixelShader = makeShaderRef(0x53a00004u, psPassColor);
    ctx.useStageInVertexFetch = true;
    ctx.vsDirectBankedFloat = true;
    ctx.psDirectBankedFloat = true;
    ctx.vsOutLayout.color = true;
    ctx.vertexDecl.elements = {{0u, 0u, 3u, 0u, 0u, 0u}};  // ONLY position v0!
    auto vsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
    auto psDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
    IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
    IrModule psIr = lowerD3dbcToSsaIr(psDec);
    optimizeSsaIr(vsIr);
    optimizeSsaIr(psIr);
    lowerRuntimeAbi(vsIr, &vsDec, ctx);
    lowerRuntimeAbi(psIr, &psDec, ctx);
    const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
    const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
    check(vsAir.has_value() && psAir.has_value(), "Missing StageIn attribute AIR emit failed");
    MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
    vdesc.attributes[0].format = MTLVertexFormatFloat4;
    vdesc.attributes[0].offset = 0;
    vdesc.attributes[0].bufferIndex = 1;
    vdesc.layouts[1].stride = 16;
    vdesc.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
    MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
    rpd.vertexFunction = [loadAirLib(vsAir->metallibBytes) newFunctionWithName:@"dxmt9_vs"];
    rpd.fragmentFunction = [loadAirLib(psAir->metallibBytes) newFunctionWithName:@"dxmt9_fs"];
    rpd.vertexDescriptor = vdesc;
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    NSError* err = nil;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
    check(pso != nil, "Missing StageIn attribute AIR PSO link failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));
  }
  std::cout << "  Direct AIR Subpass Fusion [[color(0)]], RawBufferPull & UDEC3 GPU parity: PASS\n";
}

// Target 2 + Target 3 verification:
//   - Direct AIR FP16 texture sampling (`halfSampleSafeMask` -> `texture2d<half, access::sample>` +
//     `air.sample_texture_2d.v4f16`) and native `_pp` partial-precision FP16 ALU (`mad_pp`,
//     `dp3_pp`, `add_pp`, `mul_pp`, `min_pp`, `max_pp`, `abs_pp`, `mov_sat_pp`) on live M1 GPU.
//   - Per-stage IR + AIR library cache reuse across distinct blend / half-RT PSOs in `pipeline::Cache`.
void testDirectAirFp16AndStageCacheReuse(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr u32 kD3DSPDM_SATURATE = 0x100000u;
  constexpr u32 kD3DSPDM_PARTIALPRECISION = 0x200000u;
  const auto vsWords = makeStandardVs();
  std::vector<u32> psPpWords = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),      makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 2u),
      makeDst(kD3DSPR_SAMPLER, 0u),    makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 1u, 2u),
      makeDst(kD3DSPR_SAMPLER, 1u),
  };
  emitDef(psPpWords, 0u, 0.5f, 0.25f, 0.75f, 1.0f);
  emitDef(psPpWords, 1u, 0.1f, 0.2f, 0.3f, 0.0f);
  emitDef(psPpWords, 2u, 0.05f, 0.05f, 0.05f, 0.05f);
  emitDef(psPpWords, 3u, 0.95f, 0.95f, 0.95f, 1.0f);
  // texld_pp r0, v1, s0  (uses halfSampleSafeMask -> air.sample_texture_2d.v4f16)
  psPpWords.push_back(makeInst(kD3DSIO_TEX, 3u));
  psPpWords.push_back(makeDst(kD3DSPR_TEMP, 0u) | kD3DSPDM_PARTIALPRECISION);
  psPpWords.push_back(makeSrc(kD3DSPR_INPUT, 1u));
  psPpWords.push_back(makeSrc(kD3DSPR_SAMPLER, 0u));
  // mad_pp r1, r0, c0, c1  (air.fma.v4f16)
  psPpWords.push_back(makeInst(kD3DSIO_MAD, 4u));
  psPpWords.push_back(makeDst(kD3DSPR_TEMP, 1u) | kD3DSPDM_PARTIALPRECISION);
  psPpWords.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  psPpWords.push_back(makeSrc(kD3DSPR_CONST, 0u));
  psPpWords.push_back(makeSrc(kD3DSPR_CONST, 1u));
  // dp3_pp r2, r1, c0  (air.dot.v3f16)
  psPpWords.push_back(makeInst(kD3DSIO_DP3, 3u));
  psPpWords.push_back(makeDst(kD3DSPR_TEMP, 2u) | kD3DSPDM_PARTIALPRECISION);
  psPpWords.push_back(makeSrc(kD3DSPR_TEMP, 1u));
  psPpWords.push_back(makeSrc(kD3DSPR_CONST, 0u));
  // add_pp r3, r1, r2  (half fadd)
  psPpWords.push_back(makeInst(kD3DSIO_ADD, 3u));
  psPpWords.push_back(makeDst(kD3DSPR_TEMP, 3u) | kD3DSPDM_PARTIALPRECISION);
  psPpWords.push_back(makeSrc(kD3DSPR_TEMP, 1u));
  psPpWords.push_back(makeSrc(kD3DSPR_TEMP, 2u));
  // max_pp r3, r3, c2  (air.fast_fmax.v4f16)
  psPpWords.push_back(makeInst(kD3DSIO_MAX, 3u));
  psPpWords.push_back(makeDst(kD3DSPR_TEMP, 3u) | kD3DSPDM_PARTIALPRECISION);
  psPpWords.push_back(makeSrc(kD3DSPR_TEMP, 3u));
  psPpWords.push_back(makeSrc(kD3DSPR_CONST, 2u));
  // min_pp r3, r3, c3  (air.fast_fmin.v4f16)
  psPpWords.push_back(makeInst(kD3DSIO_MIN, 3u));
  psPpWords.push_back(makeDst(kD3DSPR_TEMP, 3u) | kD3DSPDM_PARTIALPRECISION);
  psPpWords.push_back(makeSrc(kD3DSPR_TEMP, 3u));
  psPpWords.push_back(makeSrc(kD3DSPR_CONST, 3u));
  // mov_sat_pp oC0, r3  (air.saturate.v4f16)
  psPpWords.push_back(makeInst(kD3DSIO_MOV, 2u));
  psPpWords.push_back(makeDst(kD3DSPR_COLOROUT, 0u) | kD3DSPDM_PARTIALPRECISION |
                      kD3DSPDM_SATURATE);
  psPpWords.push_back(makeSrc(kD3DSPR_TEMP, 3u));
  psPpWords.push_back(makeInst(kD3DSIO_END, 0u));

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0xf1600001u, vsWords);
  ctx.pixelShader = makeShaderRef(0xf1600002u, psPpWords);
  ctx.useStageInVertexFetch = true;
  ctx.textures[0] = true;
  ctx.halfSampleSafeMask = 1u;
  ctx.halfColorOutputMask = 1u;
  ctx.vsOutLayout.color = true;
  ctx.vsOutLayout.texcoordMask = 1u;
  ctx.vertexDecl.elements = {
      {0u, 0u, 3u, 0u, 0u, 0u},
      {0u, 16u, 3u, 0u, 10u, 0u},
      {0u, 32u, 3u, 0u, 5u, 0u},
  };
  ctx.vertexDescriptor.attributeCount = 3u;
  for (u8 i = 0u; i < 3u; ++i) {
    ctx.vertexDescriptor.attributes[i] = dxmt9::shaders::VertexAttributeDesc{
        i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, static_cast<u16>(i * 16u)};
  }
  ctx.vertexDescriptor.layoutCount = 1u;
  ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
      1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};

  auto vsDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
  auto psDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule psIr = lowerD3dbcToSsaIr(psDec);
  optimizeSsaIr(vsIr);
  optimizeSsaIr(psIr);
  lowerRuntimeAbi(vsIr, &vsDec, ctx);
  lowerRuntimeAbi(psIr, &psDec, ctx);

  // Verify AIR compiles cleanly on live M1 MTL4Compiler and matches MSL GPU pixels!
  const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
  const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
  check(vsAir.has_value() && psAir.has_value(),
        "FP16 AIR emit failed: " + (psAir ? "" : psAir.error()));
  const std::string vsMsl =
      dxmt9::translator::makeTranslatedVertexSource(ctx.vertexShader, ctx).value();
  const std::string psMsl =
      dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx).value();

  id<MTLTexture> tex0 = makeMipTest2DTexture(dev);
  HostVsConsts vsC{};
  HostPsConsts psC{};
  HostProgVsFixup ffpVs{};
  HostFfpPsConsts ffpPs{};
  HostDrawVolatile dv{};
  HostFsVolatile fsv{};
  id<MTLBuffer> vsBuf = [dev newBufferWithBytes:&vsC
                                         length:sizeof(vsC)
                                        options:MTLResourceStorageModeShared];
  id<MTLBuffer> psBuf = [dev newBufferWithBytes:&psC
                                         length:sizeof(psC)
                                        options:MTLResourceStorageModeShared];
  id<MTLRenderPipelineState> mslPso = compileRuntimeMslPso(dev, vsMsl, psMsl, ctx);
  const auto pxMsl = drawRuntimeMslAndReadback(dev, q, mslPso, ctx, nil, tex0, vsBuf, psBuf, ffpVs,
                                               ffpPs, dv, fsv);

  // Render Direct AIR FP16 path on live GPU using the exact same drawRuntimeMslAndReadback helper!
  NSError* err = nil;
  auto loadAir = [&](const std::vector<u8>& bytes) -> id<MTLLibrary> {
    dispatch_data_t d =
        dispatch_data_create(bytes.data(), bytes.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> lib = [dev newLibraryWithData:d error:&err];
    check(lib != nil, "FP16 AIR newLibraryWithData failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));
    return lib;
  };
  MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
  for (u8 i = 0u; i < 3u; ++i) {
    vdesc.attributes[i].format = MTLVertexFormatFloat4;
    vdesc.attributes[i].offset = i * 16u;
    vdesc.attributes[i].bufferIndex = 1;
  }
  vdesc.layouts[1].stride = sizeof(Vertex);
  vdesc.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  MTLRenderPipelineDescriptor* rpd = [MTLRenderPipelineDescriptor new];
  rpd.vertexFunction = [loadAir(vsAir->metallibBytes) newFunctionWithName:@"dxmt9_vs"];
  rpd.fragmentFunction = [loadAir(psAir->metallibBytes) newFunctionWithName:@"dxmt9_fs"];
  rpd.vertexDescriptor = vdesc;
  rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
  id<MTLRenderPipelineState> airPso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
  check(airPso != nil, "FP16 AIR PSO compile failed: " +
                           std::string(err ? [[err localizedDescription] UTF8String] : ""));

  const auto pxAir = drawRuntimeMslAndReadback(dev, q, airPso, ctx, nil, tex0, vsBuf, psBuf, ffpVs,
                                               ffpPs, dv, fsv);
  check(pxMsl.size() == pxAir.size(), "FP16 AIR vs MSL output size mismatch");
  int maxDiff = 0;
  for (size_t i = 0; i < pxAir.size(); ++i) {
    maxDiff = std::max(maxDiff, std::abs(static_cast<int>(pxAir[i]) - static_cast<int>(pxMsl[i])));
  }
  check(maxDiff <= 2,
        "FP16 AIR vs MSL pixel diff exceeded tolerance (maxDiff=" + std::to_string(maxDiff) + ")");

  // Target 3: Verify per-stage IR + AIR library cache reuse across distinct blend / RT-format PSOs.
  unsetenv("DXMT9_SHADER_AIR_BACKEND");
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};
  dxmt9::pipeline::Cache cache{};
  dxmt9::pipeline::ShaderVariantKey k1{};
  k1.hash = 0x77110001u;
  k1.useStageInVertexFetch = true;
  k1.airBackend = true;
  k1.textured = true;
  k1.textureMask = 1u;
  k1.halfSampleSafeMask = 1u;
  k1.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);

  auto pso1 = cache.getOrBuildDrawPipeline(mtlDev, k1, ctx, nullptr).get();
  check(bool(pso1), "StageCache PSO 1 build failed");
  const auto st1 = cache.stageCacheStatsForTest();
  check(st1.airMisses == 2u && st1.irMisses == 2u,
        "StageCache PSO 1 expected 2 AIR misses and 2 IR misses");

  // PSO 2: Same VS+PS, DIFFERENT blend state -> MUST hit stageAirCache_ on BOTH VS and PS!
  dxmt9::pipeline::ShaderVariantKey k2 = k1;
  k2.blend[0].blendingEnabled = true;
  k2.blend[0].sourceRGBBlendFactor = 4u;
  k2.blend[0].destinationRGBBlendFactor = 5u;
  auto pso2 = cache.getOrBuildDrawPipeline(mtlDev, k2, ctx, nullptr).get();
  check(bool(pso2), "StageCache PSO 2 (blend permutation) build failed");
  const auto st2 = cache.stageCacheStatsForTest();
  check(st2.airHits == 2u && st2.airMisses == 2u && st2.irMisses == 2u,
        "StageCache PSO 2 must hit AIR library cache for both VS and PS with 0 IR rebuilds");

  // PSO 3: Same VS+PS, RGBA32Float RT -> PS halfColorOutputMask changes (0 vs 1), so VS hits
  // stageAirCache_ while PS misses stageAirCache_ but HITS stageIrCache_ (0 decode/optimizeSsaIr)!
  dxmt9::pipeline::ShaderVariantKey k3 = k1;
  k3.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA32Float);
  auto pso3 = cache.getOrBuildDrawPipeline(mtlDev, k3, ctx, nullptr).get();
  check(bool(pso3), "StageCache PSO 3 (float32 RT) build failed");
  const auto st3 = cache.stageCacheStatsForTest();
  check(st3.airHits == 3u && st3.airMisses == 3u && st3.irHits == 1u && st3.irMisses == 2u,
        "StageCache PSO 3 must reuse VS AIR library + reuse PS optimized SSA IR");

  // The shader declares s1 but never samples it. Changes to its binding,
  // texture type, X8, depth, and shadow axes must reuse the same AIR library.
  auto ctxUnreadSampler = ctx;
  ctxUnreadSampler.textures[1] = true;
  ctxUnreadSampler.textureTypes[1] = TextureType::Cube;
  ctxUnreadSampler.x8AlphaOneTextureMask |= 1u << 1u;
  ctxUnreadSampler.sampledDepthTextureMask |= 1u << 1u;
  ctxUnreadSampler.shadowCompareMask |= 1u << 1u;
  dxmt9::pipeline::ShaderVariantKey k4 = k1;
  k4.textureMask |= 1u << 1u;
  k4.textureTypes[1] = static_cast<u32>(TextureType::Cube);
  k4.x8AlphaOneTextureMask |= 1u << 1u;
  k4.sampledDepthTextureMask |= 1u << 1u;
  k4.shadowCompareMask |= 1u << 1u;
  dxmt9::pipeline::finalizeShaderVariantKeyHash(k4);
  auto pso4 = cache.getOrBuildDrawPipeline(mtlDev, k4, ctxUnreadSampler, nullptr).get();
  check(bool(pso4), "StageCache PSO 4 (unread sampler-axis permutation) build failed");
  const auto st4 = cache.stageCacheStatsForTest();
  check(st4.airHits == 5u && st4.airMisses == 3u,
        "unread sampler axes must reuse VS and PS AIR cache entries");

  id<MTLRenderPipelineState> cachedAirPso =
      (__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(
          static_cast<std::uintptr_t>(pso4.handle));
  const auto pxReused = drawRuntimeMslAndReadback(dev, q, cachedAirPso, ctxUnreadSampler, nil, tex0,
                                                  vsBuf, psBuf, ffpVs, ffpPs, dv, fsv);
  check(pxReused == pxAir,
        "AIR cache hit across unread sampler variants must preserve GPU readback pixels");

  std::cout << "  Direct AIR Lossless I/O FP16 (halfSampleSafeMask + halfColorOutputMask) & "
               "Per-Stage IR/AIR Cache: PASS\n";
}

void testHardwareShadowCompareDirectAirAndMslParity(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  // VS 3.0: pass pos v0 -> o0, color v1 -> o1, full float4 projected shadow coord v2 -> o2.
  const std::vector<u32> vsBc = {
      makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 2u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u), makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 2u), makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 2u),
      makeSrc(kD3DSPR_INPUT, 2u),     makeInst(kD3DSIO_END, 0u),
  };

  // PS 3.0: texldp r0, v1, s0; mov oC0, r0
  std::vector<u32> psBc = {
      makeVersionToken(false, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u, 2u),
      makeDst(kD3DSPR_SAMPLER, 0u),
      makeInst(kD3DSIO_TEX, 3u, 1u /* D3DSI_TEXLD_PROJECT */),
      makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_INPUT, 1u),
      makeSrc(kD3DSPR_SAMPLER, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_TEMP, 0u),
      makeInst(kD3DSIO_END, 0u),
  };

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0x54a00001u, vsBc);
  ctx.pixelShader = makeShaderRef(0x54a00002u, psBc);
  ctx.textures[0] = true;
  ctx.textureTypes[0] = dxmt9::core::TextureType::TwoD;
  ctx.sampledDepthTextureMask = 1u;
  ctx.shadowCompareMask = 1u;
  ctx.fogActive = false;
  ctx.alphaTestActive = false;
  ctx.useStageInVertexFetch = true;
  ctx.vsOutLayout.color = true;
  ctx.vsOutLayout.texcoordMask = 1u;
  ctx.vsOutLayout.texcoordWidth[0] = 4u;
  ctx.vertexDecl.elements = {
      {0u, 0u, 3u, 0u, 0u, 0u},
      {0u, 16u, 3u, 0u, 10u, 0u},
      {0u, 32u, 3u, 0u, 5u, 0u},
  };
  ctx.vertexDescriptor.attributeCount = 3u;
  for (u8 i = 0u; i < 3u; ++i) {
    ctx.vertexDescriptor.attributes[i] = dxmt9::shaders::VertexAttributeDesc{
        i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, static_cast<u16>(i * 16u)};
  }
  ctx.vertexDescriptor.layoutCount = 1u;
  ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
      1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};

  auto vsDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
  auto psDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule psIr = lowerD3dbcToSsaIr(psDec);
  optimizeSsaIr(vsIr);
  optimizeSsaIr(psIr);
  lowerRuntimeAbi(vsIr, &vsDec, ctx);
  lowerRuntimeAbi(psIr, &psDec, ctx);

  const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
  const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
  check(vsAir.has_value() && psAir.has_value(),
        "ShadowCompare AIR emit failed: " + (psAir ? "" : psAir.error()));
  const std::string vsMsl =
      dxmt9::translator::makeTranslatedVertexSource(ctx.vertexShader, ctx).value();
  const std::string psMsl =
      dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx).value();
  check(psMsl.find(".sample_compare(") != std::string::npos,
        "ShadowCompare MSL must emit .sample_compare(...)");

  NSError* err = nil;
  auto loadAir = [&](const std::vector<u8>& bytes) -> id<MTLLibrary> {
    dispatch_data_t d =
        dispatch_data_create(bytes.data(), bytes.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> lib = [dev newLibraryWithData:d error:&err];
    check(lib != nil, "ShadowCompare AIR newLibraryWithData failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));
    return lib;
  };
  id<MTLRenderPipelineState> mslPso = compileRuntimeMslPso(dev, vsMsl, psMsl, ctx);
  MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
  for (u8 i = 0u; i < 3u; ++i) {
    vdesc.attributes[i].format = MTLVertexFormatFloat4;
    vdesc.attributes[i].offset = i * 16u;
    vdesc.attributes[i].bufferIndex = 1;
  }
  vdesc.layouts[1].stride = sizeof(Vertex);
  vdesc.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  MTLRenderPipelineDescriptor* rpd = [MTLRenderPipelineDescriptor new];
  rpd.vertexFunction = [loadAir(vsAir->metallibBytes) newFunctionWithName:@"dxmt9_vs"];
  rpd.fragmentFunction = [loadAir(psAir->metallibBytes) newFunctionWithName:@"dxmt9_fs"];
  rpd.vertexDescriptor = vdesc;
  rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
  id<MTLRenderPipelineState> airPso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
  check(airPso != nil, "ShadowCompare AIR PSO compile failed: " +
                           std::string(err ? [[err localizedDescription] UTF8String] : ""));

  // Create a Depth32Float_Stencil8 shadow map cleared to depth = 0.5f.
  MTLTextureDescriptor* depthTd =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float_Stencil8
                                                         width:16
                                                        height:16
                                                     mipmapped:NO];
  depthTd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  depthTd.storageMode = MTLStorageModePrivate;
  id<MTLTexture> shadowDepthTex = [dev newTextureWithDescriptor:depthTd];
  {
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* clearRp = [MTLRenderPassDescriptor renderPassDescriptor];
    clearRp.depthAttachment.texture = shadowDepthTex;
    clearRp.depthAttachment.loadAction = MTLLoadActionClear;
    clearRp.depthAttachment.storeAction = MTLStoreActionStore;
    clearRp.depthAttachment.clearDepth = 0.5;
    clearRp.stencilAttachment.texture = shadowDepthTex;
    clearRp.stencilAttachment.loadAction = MTLLoadActionClear;
    clearRp.stencilAttachment.storeAction = MTLStoreActionStore;
    clearRp.stencilAttachment.clearStencil = 0;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:clearRp];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
  }

  MTLSamplerDescriptor* cmpSampDesc = [MTLSamplerDescriptor new];
  cmpSampDesc.minFilter = MTLSamplerMinMagFilterLinear;
  cmpSampDesc.magFilter = MTLSamplerMinMagFilterLinear;
  cmpSampDesc.mipFilter = MTLSamplerMipFilterNotMipmapped;
  cmpSampDesc.compareFunction = MTLCompareFunctionLessEqual;
  cmpSampDesc.maxAnisotropy = 1;
  id<MTLSamplerState> cmpSamp = [dev newSamplerStateWithDescriptor:cmpSampDesc];

  auto runCase = [&](id<MTLRenderPipelineState> pso, float refZ) -> std::array<u8, 4> {
    MTLTextureDescriptor* rtTd =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:8
                                                          height:8
                                                       mipmapped:NO];
    rtTd.usage = MTLTextureUsageRenderTarget;
    rtTd.storageMode = MTLStorageModeShared;
    id<MTLTexture> rt = [dev newTextureWithDescriptor:rtTd];
    // Projected shadow coord in texcoord0 (v2): (u*w, v*w, refZ*w, w) with w=2.0f -> uv=(0.5, 0.5), z=refZ.
    const Vertex verts[3] = {
        {{-1.f, -1.f, 0.f, 1.f}, {1.f, 1.f, 1.f, 1.f}, {1.0f, 1.0f, refZ * 2.0f, 2.0f}},
        {{3.f, -1.f, 0.f, 1.f}, {1.f, 1.f, 1.f, 1.f}, {1.0f, 1.0f, refZ * 2.0f, 2.0f}},
        {{-1.f, 3.f, 0.f, 1.f}, {1.f, 1.f, 1.f, 1.f}, {1.0f, 1.0f, refZ * 2.0f, 2.0f}},
    };
    id<MTLBuffer> vb = [dev newBufferWithBytes:verts
                                        length:sizeof(verts)
                                       options:MTLResourceStorageModeShared];
    HostVsConsts vsC{};
    HostPsConsts psC{};
    id<MTLBuffer> vsBuf = [dev newBufferWithBytes:&vsC
                                           length:sizeof(vsC)
                                          options:MTLResourceStorageModeShared];
    id<MTLBuffer> psBuf = [dev newBufferWithBytes:&psC
                                           length:sizeof(psC)
                                          options:MTLResourceStorageModeShared];
    HostProgVsFixup ffpVs{};
    HostFfpPsConsts ffpPs{};
    HostDrawVolatile dv{};
    HostFsVolatile fsv{};
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = rt;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0.2, 0.2, 0.2, 1.0);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vb offset:0 atIndex:1];
    [enc setVertexBuffer:vsBuf offset:0 atIndex:0];
    [enc setVertexBytes:&dv length:sizeof(dv) atIndex:2];
    [enc setVertexBytes:&ffpVs length:sizeof(ffpVs) atIndex:3];
    [enc setFragmentBuffer:psBuf offset:0 atIndex:0];
    [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:3];
    [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
    [enc setFragmentTexture:shadowDepthTex atIndex:0];
    [enc setFragmentSamplerState:cmpSamp atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    std::array<u8, 4> px{};
    [rt getBytes:px.data() bytesPerRow:8 * 4 fromRegion:MTLRegionMake2D(4, 4, 1, 1) mipmapLevel:0];
    return px;
  };

  const auto mslLit = runCase(mslPso, 0.25f);
  const auto airLit = runCase(airPso, 0.25f);
  const auto mslShad = runCase(mslPso, 0.75f);
  const auto airShad = runCase(airPso, 0.75f);
  check(mslLit[0] == 255u && mslLit[1] == 255u && mslLit[2] == 255u && mslLit[3] == 255u,
        "MSL shadow_compare lit pixel expected 255");
  check(airLit == mslLit, "Direct AIR shadow_compare lit pixel must match MSL");
  check(mslShad[0] == 0u && mslShad[1] == 0u && mslShad[2] == 0u && mslShad[3] == 255u,
        "MSL shadow_compare shadowed pixel expected 0");
  check(airShad == mslShad, "Direct AIR shadow_compare shadowed pixel must match MSL");
  std::cout
      << "  Hardware Shadow Compare (D24X8 sample_compare) Direct AIR vs MSL GPU Parity: PASS\n";
}

// Regression test for S.T.A.L.K.E.R. CoP `accum_volumetric_sun.ps` sky pixels under HWDST/PCF
// (`SUNSHAFTS_DYNAMIC`):
//   rcp_pp(0.0) -> mul_pp(-0.3, rcp) -> frc_pp -> add_pp -> rep 255 { breakc_ge i, n; ... }
// Must execute 0 iterations for sky pixels (deltaDepth == 0.0) in both Direct AIR and Runtime MSL
// (if rcp(0) produces +inf or _pp ALU overflows in FP16, frc(±inf) yields NaN, breakc_ge fails,
// and all 255 iterations run, blowing out the sky to pure white 1.0).
void testRcpZeroDynamicRepLoopParity(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  constexpr u32 kD3DSPDM_SATURATE = 0x100000u;
  constexpr u32 kD3DSPDM_PARTIALPRECISION = 0x200000u;
  constexpr u32 kD3DSPSM_NEG = 1u;
  constexpr u32 kD3DSPC_GE = 3u;
  constexpr u32 kSwizX = 0x00u;
  constexpr u32 kSwizY = 0x55u;
  constexpr u32 kSwizZ = 0xaau;
  constexpr u32 kSwizW = 0xffu;

  const auto vsBc = makeStandardVs();
  std::vector<u32> psBc = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),
  };
  emitDef(psBc, 0u, -0.3f, 0.25f, 0.1f, 1.0f);
  emitDef(psBc, 1u, 0.0f, 0.0f, 0.0f, 0.0f);
  // defi i0, 255, 0, 0, 0
  psBc.push_back(makeInst(kD3DSIO_DEFI, 5u));
  psBc.push_back(makeDst(kD3DSPR_CONSTINT, 0u));
  psBc.push_back(255u);
  psBc.push_back(0u);
  psBc.push_back(0u);
  psBc.push_back(0u);
  // rcp_pp r1.x, v1.x
  psBc.push_back(makeInst(kD3DSIO_RCP, 2u));
  psBc.push_back(makeDst(kD3DSPR_TEMP, 1u, 0x1u) | kD3DSPDM_PARTIALPRECISION);
  psBc.push_back(makeSrc(kD3DSPR_INPUT, 1u, kSwizX));
  // mul_pp r2.x, c0.x, r1.x
  psBc.push_back(makeInst(kD3DSIO_MUL, 3u));
  psBc.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x1u) | kD3DSPDM_PARTIALPRECISION);
  psBc.push_back(makeSrc(kD3DSPR_CONST, 0u, kSwizX));
  psBc.push_back(makeSrc(kD3DSPR_TEMP, 1u, kSwizX));
  // frc_pp r2.y, r2.x
  psBc.push_back(makeInst(kD3DSIO_FRC, 2u));
  psBc.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x2u) | kD3DSPDM_PARTIALPRECISION);
  psBc.push_back(makeSrc(kD3DSPR_TEMP, 2u, kSwizX));
  // add_pp r2.z, r2.x, -r2.y
  psBc.push_back(makeInst(kD3DSIO_ADD, 3u));
  psBc.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x4u) | kD3DSPDM_PARTIALPRECISION);
  psBc.push_back(makeSrc(kD3DSPR_TEMP, 2u, kSwizX));
  psBc.push_back(makeSrc(kD3DSPR_TEMP, 2u, kSwizY, kD3DSPSM_NEG));
  // mov r0, c0.yyyy   (res = 0.25)
  psBc.push_back(makeInst(kD3DSIO_MOV, 2u));
  psBc.push_back(makeDst(kD3DSPR_TEMP, 0u));
  psBc.push_back(makeSrc(kD3DSPR_CONST, 0u, kSwizY));
  // mov r3.x, c1.x    (i = 0.0)
  psBc.push_back(makeInst(kD3DSIO_MOV, 2u));
  psBc.push_back(makeDst(kD3DSPR_TEMP, 3u, 0x1u));
  psBc.push_back(makeSrc(kD3DSPR_CONST, 1u, kSwizX));
  // rep i0
  psBc.push_back(makeInst(kD3DSIO_REP, 1u));
  psBc.push_back(makeSrc(kD3DSPR_CONSTINT, 0u));
  //   breakc_ge r3.x, r2.z
  psBc.push_back(makeInst(kD3DSIO_BREAKC, 2u, kD3DSPC_GE));
  psBc.push_back(makeSrc(kD3DSPR_TEMP, 3u, kSwizX));
  psBc.push_back(makeSrc(kD3DSPR_TEMP, 2u, kSwizZ));
  //   add_pp r0, r0, c0.zzzz   (res += 0.1)
  psBc.push_back(makeInst(kD3DSIO_ADD, 3u));
  psBc.push_back(makeDst(kD3DSPR_TEMP, 0u) | kD3DSPDM_PARTIALPRECISION);
  psBc.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  psBc.push_back(makeSrc(kD3DSPR_CONST, 0u, kSwizZ));
  //   add r3.x, r3.x, c0.wwww  (i += 1.0)
  psBc.push_back(makeInst(kD3DSIO_ADD, 3u));
  psBc.push_back(makeDst(kD3DSPR_TEMP, 3u, 0x1u));
  psBc.push_back(makeSrc(kD3DSPR_TEMP, 3u, kSwizX));
  psBc.push_back(makeSrc(kD3DSPR_CONST, 0u, kSwizW));
  // endrep
  psBc.push_back(makeInst(kD3DSIO_ENDREP, 0u));
  // mov_sat oC0, r0
  psBc.push_back(makeInst(kD3DSIO_MOV, 2u));
  psBc.push_back(makeDst(kD3DSPR_COLOROUT, 0u) | kD3DSPDM_SATURATE);
  psBc.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  psBc.push_back(makeInst(kD3DSIO_END, 0u));

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0x54a00011u, vsBc);
  ctx.pixelShader = makeShaderRef(0x54a00012u, psBc);
  ctx.useStageInVertexFetch = true;
  ctx.vsOutLayout.color = true;
  ctx.vsOutLayout.texcoordMask = 1u;
  ctx.vsOutLayout.texcoordWidth[0] = 4u;
  ctx.vertexDecl.elements = {
      {0u, 0u, 3u, 0u, 0u, 0u},
      {0u, 16u, 3u, 0u, 10u, 0u},
      {0u, 32u, 3u, 0u, 5u, 0u},
  };
  ctx.vertexDescriptor.attributeCount = 3u;
  for (u8 i = 0u; i < 3u; ++i) {
    ctx.vertexDescriptor.attributes[i] = dxmt9::shaders::VertexAttributeDesc{
        i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, static_cast<u16>(i * 16u)};
  }
  ctx.vertexDescriptor.layoutCount = 1u;
  ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
      1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};

  auto vsDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
  auto psDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule psIr = lowerD3dbcToSsaIr(psDec);
  optimizeSsaIr(vsIr);
  optimizeSsaIr(psIr);
  lowerRuntimeAbi(vsIr, &vsDec, ctx);
  lowerRuntimeAbi(psIr, &psDec, ctx);

  const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
  const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
  check(vsAir.has_value() && psAir.has_value(),
        "RcpZeroLoop AIR emit failed: " + (psAir ? "" : psAir.error()));
  const std::string vsMsl =
      dxmt9::translator::makeTranslatedVertexSource(ctx.vertexShader, ctx).value();
  const std::string psMsl =
      dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx).value();

  NSError* err = nil;
  auto loadAir = [&](const std::vector<u8>& bytes) -> id<MTLLibrary> {
    dispatch_data_t d =
        dispatch_data_create(bytes.data(), bytes.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> lib = [dev newLibraryWithData:d error:&err];
    check(lib != nil, "RcpZeroLoop AIR newLibraryWithData failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));
    return lib;
  };
  id<MTLRenderPipelineState> mslPso = compileRuntimeMslPso(dev, vsMsl, psMsl, ctx);
  MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
  for (u8 i = 0u; i < 3u; ++i) {
    vdesc.attributes[i].format = MTLVertexFormatFloat4;
    vdesc.attributes[i].offset = i * 16u;
    vdesc.attributes[i].bufferIndex = 1;
  }
  vdesc.layouts[1].stride = sizeof(Vertex);
  vdesc.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  MTLRenderPipelineDescriptor* rpd = [MTLRenderPipelineDescriptor new];
  rpd.vertexFunction = [loadAir(vsAir->metallibBytes) newFunctionWithName:@"dxmt9_vs"];
  rpd.fragmentFunction = [loadAir(psAir->metallibBytes) newFunctionWithName:@"dxmt9_fs"];
  rpd.vertexDescriptor = vdesc;
  rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
  id<MTLRenderPipelineState> airPso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
  check(airPso != nil, "RcpZeroLoop AIR PSO compile failed: " +
                           std::string(err ? [[err localizedDescription] UTF8String] : ""));

  auto runCase = [&](id<MTLRenderPipelineState> pso, float deltaDepth) -> std::array<u8, 4> {
    MTLTextureDescriptor* rtTd =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:8
                                                          height:8
                                                       mipmapped:NO];
    rtTd.usage = MTLTextureUsageRenderTarget;
    rtTd.storageMode = MTLStorageModeShared;
    id<MTLTexture> rt = [dev newTextureWithDescriptor:rtTd];
    const Vertex verts[3] = {
        {{-1.f, -1.f, 0.f, 1.f}, {1.f, 1.f, 1.f, 1.f}, {deltaDepth, 0.f, 0.f, 1.f}},
        {{3.f, -1.f, 0.f, 1.f}, {1.f, 1.f, 1.f, 1.f}, {deltaDepth, 0.f, 0.f, 1.f}},
        {{-1.f, 3.f, 0.f, 1.f}, {1.f, 1.f, 1.f, 1.f}, {deltaDepth, 0.f, 0.f, 1.f}},
    };
    id<MTLBuffer> vb = [dev newBufferWithBytes:verts
                                        length:sizeof(verts)
                                       options:MTLResourceStorageModeShared];
    HostVsConsts vsC{};
    HostPsConsts psC{};
    id<MTLBuffer> vsBuf = [dev newBufferWithBytes:&vsC
                                           length:sizeof(vsC)
                                          options:MTLResourceStorageModeShared];
    id<MTLBuffer> psBuf = [dev newBufferWithBytes:&psC
                                           length:sizeof(psC)
                                          options:MTLResourceStorageModeShared];
    HostProgVsFixup ffpVs{};
    HostFfpPsConsts ffpPs{};
    HostDrawVolatile dv{};
    HostFsVolatile fsv{};
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = rt;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vb offset:0 atIndex:1];
    [enc setVertexBuffer:vsBuf offset:0 atIndex:0];
    [enc setVertexBytes:&dv length:sizeof(dv) atIndex:2];
    [enc setVertexBytes:&ffpVs length:sizeof(ffpVs) atIndex:3];
    [enc setFragmentBuffer:psBuf offset:0 atIndex:0];
    [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:3];
    [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    std::array<u8, 4> px{};
    [rt getBytes:px.data() bytesPerRow:8 * 4 fromRegion:MTLRegionMake2D(4, 4, 1, 1) mipmapLevel:0];
    return px;
  };

  // Sky pixel (deltaDepth == 0.0): must break immediately -> output stays 0.25 (~64), NOT 1.0 (255).
  const auto mslSky = runCase(mslPso, 0.0f);
  const auto airSky = runCase(airPso, 0.0f);
  check(
      std::abs(static_cast<int>(mslSky[0]) - 64) <= 1,
      "MSL rcp_pp(0.0) rep loop must break on iteration 0 (got " + std::to_string(mslSky[0]) + ")");
  check(airSky == mslSky,
        "Direct AIR rcp_pp(0.0) rep loop must match MSL (got " + std::to_string(airSky[0]) + ")");

  // Non-sky pixel (deltaDepth == -0.1): floor(-0.3 / -0.1) = 3 iterations -> 0.25 + 0.3 = 0.55 (~140).
  const auto mslHit = runCase(mslPso, -0.1f);
  const auto airHit = runCase(airPso, -0.1f);
  check(std::abs(static_cast<int>(mslHit[0]) - 140) <= 2,
        "MSL rcp_pp(-0.1) rep loop expected 3 iterations (~140, got " + std::to_string(mslHit[0]) +
            ")");
  check(airHit == mslHit,
        "Direct AIR rcp_pp(-0.1) rep loop must match MSL (got " + std::to_string(airHit[0]) + ")");

  std::cout << "  Rcp(0.0) + _pp Dynamic Rep Loop (CoP Sky) Direct AIR vs MSL GPU Parity: PASS\n";
}

void testDirectAirFunctionConstantSpecializationAndLruEviction(id<MTLDevice> dev,
                                                               id<MTLCommandQueue> q) {
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};
  dxmt9::pipeline::Cache cache{};

  // Simple VS + PS that passes vertex color (RGBA) straight to oC0 so alpha test and fog
  // directly control pixel discard and fog blend output.
  const auto vsWords = makeStandardVs();
  const std::vector<u32> psWords = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_END, 0u),
  };

  dxmt9::drawshader::ShaderSourceContext baseCtx{};
  baseCtx.vertexShader = makeShaderRef(0xfc000001u, vsWords);
  baseCtx.pixelShader = makeShaderRef(0xfc000002u, psWords);
  baseCtx.useStageInVertexFetch = true;
  baseCtx.useFunctionConstants = true;
  baseCtx.vsOutLayout.color = true;
  baseCtx.vertexDecl.elements = {
      {0u, 0u, 3u, 0u, 0u, 0u},
      {0u, 16u, 3u, 0u, 10u, 0u},
      {0u, 32u, 3u, 0u, 5u, 0u},
  };
  baseCtx.vertexDescriptor.attributeCount = 3u;
  for (u8 i = 0u; i < 3u; ++i) {
    baseCtx.vertexDescriptor.attributes[i] = dxmt9::shaders::VertexAttributeDesc{
        i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, static_cast<u16>(i * 16u)};
  }
  baseCtx.vertexDescriptor.layoutCount = 1u;
  baseCtx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
      1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};

  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                         width:8
                                                        height:8
                                                     mipmapped:NO];
  rtDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  rtDesc.storageMode = MTLStorageModeShared;
  id<MTLTexture> rt = [dev newTextureWithDescriptor:rtDesc];

  auto renderWithPso = [&](id<MTLRenderPipelineState> pso, float alpha, float posZ, u32 alphaFunc,
                           u32 fogMode) -> std::array<u8, 4> {
    const Vertex verts[3] = {
        {{-1.f, -1.f, posZ, 1.f}, {0.8f, 0.2f, 0.1f, alpha}, {0.f, 0.f, 0.f, 1.f}},
        {{3.f, -1.f, posZ, 1.f}, {0.8f, 0.2f, 0.1f, alpha}, {0.f, 0.f, 0.f, 1.f}},
        {{-1.f, 3.f, posZ, 1.f}, {0.8f, 0.2f, 0.1f, alpha}, {0.f, 0.f, 0.f, 1.f}},
    };
    id<MTLBuffer> vb = [dev newBufferWithBytes:verts
                                        length:sizeof(verts)
                                       options:MTLResourceStorageModeShared];
    HostVsConsts vsC{};
    HostPsConsts psC{};
    id<MTLBuffer> vsBuf = [dev newBufferWithBytes:&vsC
                                           length:sizeof(vsC)
                                          options:MTLResourceStorageModeShared];
    id<MTLBuffer> psBuf = [dev newBufferWithBytes:&psC
                                           length:sizeof(psC)
                                          options:MTLResourceStorageModeShared];
    HostProgVsFixup ffpVs{};
    HostFfpPsConsts ffpPs{};
    ffpPs.alphaRef = 0.5f;
    ffpPs.alphaTestEnable = (alphaFunc != 0u) ? 1u : 0u;
    ffpPs.alphaTestFunc = alphaFunc;
    ffpPs.fogStart = 0.2f;
    ffpPs.fogEnd = 0.8f;
    ffpPs.fogDensity = 1.5f;
    ffpPs.fogMode = fogMode;
    ffpPs.fogSource = (fogMode != 0u) ? 1u : 0u;
    ffpPs.fogColor[0] = 0.1f;
    ffpPs.fogColor[1] = 0.6f;
    ffpPs.fogColor[2] = 0.9f;
    ffpPs.fogColor[3] = 1.0f;
    HostDrawVolatile dv{};
    HostFsVolatile fsv{};
    fsv.alphaRef = 0.5f;
    fsv.alphaTest = alphaFunc;

    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = rt;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    // Clear to distinctive teal (0.0, 0.5, 0.25, 1.0) so discarded fragments are unmistakable.
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.5, 0.25, 1.0);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vb offset:0 atIndex:1];
    [enc setVertexBuffer:vsBuf offset:0 atIndex:0];
    [enc setVertexBytes:&dv length:sizeof(dv) atIndex:2];
    [enc setVertexBytes:&ffpVs length:sizeof(ffpVs) atIndex:3];
    [enc setFragmentBuffer:psBuf offset:0 atIndex:0];
    [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:3];
    [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    std::array<u8, 4> px{};
    [rt getBytes:px.data() bytesPerRow:8 * 4 fromRegion:MTLRegionMake2D(4, 4, 1, 1) mipmapLevel:0];
    return px;
  };

  struct FcCase {
    const char* name;
    u8 alphaTestFunc;
    u8 fogConfig;
    float alpha;
    float posZ;
    bool expectDiscard;
  };
  const FcCase cases[] = {
      {"fc_off", 0u, 0u, 0.25f, 0.5f, false},
      {"fc_alpha_greater_pass", 5u, 0u, 0.75f, 0.5f, false},
      {"fc_alpha_greater_discard", 5u, 0u, 0.25f, 0.5f, true},
      {"fc_alpha_less_pass", 2u, 0u, 0.25f, 0.5f, false},
      {"fc_alpha_less_discard", 2u, 0u, 0.75f, 0.5f, true},
      {"fc_fog_linear", 0u, 1u, 1.0f, 0.5f, false},
      {"fc_fog_exp", 0u, 2u, 1.0f, 0.5f, false},
      {"fc_fog_exp2_plus_alpha", 5u, 3u, 0.75f, 0.5f, false},
  };

  u64 variantHash = 0xfc100000u;
  for (const auto& tc : cases) {
    dxmt9::drawshader::ShaderSourceContext ctx = baseCtx;
    ctx.alphaTestActive = (tc.alphaTestFunc != 0u);
    ctx.fogActive = (tc.fogConfig != 0u);

    dxmt9::pipeline::ShaderVariantKey keyMsl{};
    keyMsl.hash = ++variantHash;
    keyMsl.useStageInVertexFetch = true;
    keyMsl.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);
    keyMsl.alphaTestActive = ctx.alphaTestActive;
    keyMsl.alphaTestFunc = tc.alphaTestFunc;
    keyMsl.fogActive = ctx.fogActive;
    keyMsl.fogConfig = tc.fogConfig;
    keyMsl.airBackend = false;

    dxmt9::pipeline::ShaderVariantKey keyAir = keyMsl;
    keyAir.hash = ++variantHash;
    keyAir.airBackend = true;

    auto mslH = cache.getOrBuildDrawPipeline(mtlDev, keyMsl, ctx, nullptr).get();
    auto airH = cache.getOrBuildDrawPipeline(mtlDev, keyAir, ctx, nullptr).get();
    check(bool(mslH) && bool(airH), std::string("FC PSO build failed for ") + tc.name);

    id<MTLRenderPipelineState> mslPso =
        (__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(mslH.handle);
    id<MTLRenderPipelineState> airPso =
        (__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(airH.handle);

    const auto mslPx = renderWithPso(mslPso, tc.alpha, tc.posZ, tc.alphaTestFunc, tc.fogConfig);
    const auto airPx = renderWithPso(airPso, tc.alpha, tc.posZ, tc.alphaTestFunc, tc.fogConfig);
    for (int c = 0; c < 4; ++c) {
      check(std::abs(static_cast<int>(airPx[c]) - static_cast<int>(mslPx[c])) <= 1,
            std::string("Direct AIR FC mismatch on ") + tc.name + " ch=" + std::to_string(c) +
                " air=" + std::to_string(airPx[c]) + " msl=" + std::to_string(mslPx[c]));
    }
    if (tc.expectDiscard) {
      // Clear color teal: R=0, G~128, B~64.
      check(airPx[0] == 0u && std::abs(static_cast<int>(airPx[1]) - 128) <= 2,
            std::string("Direct AIR FC failed to discard on ") + tc.name);
    } else {
      // Drawn fragment has non-zero R.
      check(airPx[0] > 20u, std::string("Direct AIR FC unexpectedly discarded on ") + tc.name);
    }
  }

  // Because alphaTestActive/fogActive are omitted from the FC AIR stage key, all 8 PSO variants
  // must have compiled ONLY 2 AIR libraries total (1 VS + 1 FS) and hit the stage AIR cache for
  // every subsequent variant (6 distinct semantic keys -> 2 misses + 10 stage AIR hits).
  const auto fcStats = cache.stageCacheStatsForTest();
  check(fcStats.airMisses == 2u && fcStats.airHits >= 10u,
        "Direct AIR FC must share 1 VS + 1 FS MTLLibrary across all specialized variants "
        "(airMisses=" +
            std::to_string(fcStats.airMisses) + " airHits=" + std::to_string(fcStats.airHits) +
            ")");

  // StageShaderCacheImpl LRU eviction verification: cap both IR and AIR caches at 2 entries,
  // build 4 distinct fragment shaders while touching shader 0 repeatedly, and verify bounded
  // size + eviction counters + hot shader survival.
  dxmt9::pipeline::Cache lruCache{};
  lruCache.setStageCacheCapacityForTest(/*maxIrEntries=*/2u, /*maxAirEntries=*/2u);

  auto makeColorPs = [](u32 tag) {
    // Distinct constant color via def c0 so every shader has distinct bytecode & hash.
    const float r = 0.1f + 0.2f * static_cast<float>(tag);
    u32 rBits = 0u;
    std::memcpy(&rBits, &r, sizeof(rBits));
    const u32 oneBits = 0x3f800000u;
    return std::vector<u32>{
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DEF, 5u),
        makeDst(kD3DSPR_CONST, 0u),
        rBits,
        0u,
        0u,
        oneBits,
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
  };

  auto buildPsTag = [&](u32 tag, u64 keyHash) {
    dxmt9::drawshader::ShaderSourceContext ctx = baseCtx;
    ctx.useFunctionConstants = false;
    ctx.pixelShader = makeShaderRef(0xee000000u + tag, makeColorPs(tag));
    dxmt9::pipeline::ShaderVariantKey k{};
    k.psIdentityHash = ctx.pixelShader.hash;
    k.useStageInVertexFetch = true;
    k.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);
    k.airBackend = true;
    dxmt9::pipeline::finalizeShaderVariantKeyHash(k);
    (void)keyHash;
    auto h = lruCache.getOrBuildDrawPipeline(mtlDev, k, ctx, nullptr).get();
    check(bool(h), "LRU stage cache PSO build failed for tag " + std::to_string(tag));
  };

  buildPsTag(0u, 0xaa001u);  // inserts VS + PS0 (size=2)
  buildPsTag(1u, 0xaa002u);  // touches VS, inserts PS1 -> evicts PS0 (size=2, evictions>=1)
  buildPsTag(2u, 0xaa003u);  // touches VS, inserts PS2 -> evicts PS1 (size=2, evictions>=2)
  const auto lruStats = lruCache.stageCacheStatsForTest();
  check(lruStats.irSize <= 2u && lruStats.airSize <= 2u,
        "StageShaderCache LRU exceeded configured capacity (irSize=" +
            std::to_string(lruStats.irSize) + " airSize=" + std::to_string(lruStats.airSize) + ")");
  check(lruStats.irEvictions >= 2u && lruStats.airEvictions >= 2u,
        "StageShaderCache LRU failed to record evictions (irEvictions=" +
            std::to_string(lruStats.irEvictions) +
            " airEvictions=" + std::to_string(lruStats.airEvictions) + ")");
  // VS stayed hot across all 3 draws -> must have hit the AIR cache on draws 2 & 3!
  check(lruStats.airHits >= 2u, "StageShaderCache LRU failed to retain hot VS entry (airHits=" +
                                    std::to_string(lruStats.airHits) + ")");

  std::cout << "  Direct AIR Function-Constant Specialization & StageCache LRU Eviction: PASS\n";
}

void testMetal4DeltaArchiveCompactionAndAtomicSwap(id<MTLDevice> dev) {
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};

  char dirTemplate[] = "/tmp/dxmt9_compact_XXXXXX";
  char* tmpDir = ::mkdtemp(dirTemplate);
  check(tmpDir != nullptr, "mkdtemp failed for archive compaction test");
  const std::string basePath = std::string(tmpDir) + "/test.metallib-archive";

  auto makeStageFn = [&](u32 rTag) -> dxmt9::metal_async::Metal4RenderStageFunctions {
    const std::string vsSrc =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "vertex float4 dxmt9_vs(uint vid [[vertex_id]]) { return float4(0,0,0,1); }\n";
    const std::string fsSrc = "#include <metal_stdlib>\nusing namespace metal;\n"
                              "fragment float4 dxmt9_fs() { return float4(" +
                              std::to_string(0.1f * static_cast<float>(rTag + 1u)) +
                              ", 0.2, 0.3, 1.0); }\n";
    dxmt9::metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = dxmt9::metal_async::compileLibrarySync(mtlDev, vsSrc);
    stages.fragmentLibrary = dxmt9::metal_async::compileLibrarySync(mtlDev, fsSrc);
    check(bool(stages.vertexLibrary) && bool(stages.fragmentLibrary),
          "archive compaction test library compile failed");
    return stages;
  };

  dxmt9::metal_base::RenderPipelineDesc info{};
  info.colors[0].pixel_format = dxmt9::metal_base::PixelFormat::RGBA8Unorm;
  info.raster_sample_count = 1u;

  // Drain any PSOs accumulated by earlier tests in the shared per-device
  // serializer so `basePath` starts with only this test's pipelines.
  {
    const std::string drainPath = std::string(tmpDir) + "/drain_prior.metallib-archive";
    (void)dxmt9::metal_async::serializeMetal4Archive(mtlDev, drainPath, /*writeDelta=*/false);
    ::unlink(drainPath.c_str());
    ::unlink((drainPath + ".meta").c_str());
  }

  const auto stages0 = makeStageFn(0u);
  const auto stages1 = makeStageFn(1u);
  bool hit = false;
  auto pso0 = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages0, info, {}, hit);
  auto pso1 = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages1, info, {}, hit);
  check(bool(pso0) && bool(pso1), "initial PSO compile for archive compaction failed");

  // Serialize initial base archive atomically.
  auto serBase = dxmt9::metal_async::serializeMetal4Archive(mtlDev, basePath, /*writeDelta=*/false);
  check(serBase.has_value(), "serialize base archive failed: " + (serBase ? "" : serBase.error()));

  // Populate all 4 rolling delta slots so compaction triggers on next load.
  for (u32 slot = 0u; slot < dxmt9::archive_prewarm::kMaxDeltaArchiveSlots; ++slot) {
    const std::string dst = basePath + ".delta." + std::to_string(slot);
    NSError* cpErr = nil;
    BOOL copied = [[NSFileManager defaultManager]
        copyItemAtPath:[NSString stringWithUTF8String:basePath.c_str()]
                toPath:[NSString stringWithUTF8String:dst.c_str()]
                 error:&cpErr];
    check(copied == YES, "failed to populate delta slot " + std::to_string(slot));
  }
  const u64 baseBytesOnly = dxmt9::archive_prewarm::totalArchiveSetBytes(basePath);
  check(baseBytesOnly > 0u, "totalArchiveSetBytes must include base + .delta.0..3");

  // Load base + .delta.0..3 -> compaction must activate!
  auto loaded = dxmt9::metal_async::loadMetal4Archive(mtlDev, basePath);
  check(loaded.has_value() && bool(*loaded), "loadMetal4Archive with 4 deltas failed");
  const dxmt9::metal_base::MtlArchiveRef baseRef{loaded->handle};
  check(dxmt9::metal_async::isMetal4ArchiveCompactionActive(baseRef),
        "loading 4 populated delta slots must activate session compaction");

  // During compaction, lookups route through MTL4Compiler + lookupArchives and increment capturedCount.
  const u64 capturedBefore = dxmt9::metal_async::metal4SerializerCapturedCount(mtlDev);
  auto pso0Compact =
      dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages0, info, baseRef, hit);
  auto pso1Compact =
      dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages1, info, baseRef, hit);
  check(bool(pso0Compact) && bool(pso1Compact), "compacting PSO lookup failed");
  const u64 capturedAfter = dxmt9::metal_async::metal4SerializerCapturedCount(mtlDev);
  check(capturedAfter >= capturedBefore + 2u, "compacting lookup must record captured pipelines");

  dxmt9::metal_async::releaseMetal4ArchiveDeltas(baseRef);
  loaded->reset();

  // Promote compacted base atomically; all .delta.0..3 must be unlinked.
  auto serCompact =
      dxmt9::metal_async::serializeMetal4Archive(mtlDev, basePath, /*writeDelta=*/false);
  check(serCompact.has_value(),
        "compacted base serialize failed: " + (serCompact ? "" : serCompact.error()));
  for (u32 slot = 0u; slot < dxmt9::archive_prewarm::kMaxDeltaArchiveSlots; ++slot) {
    const std::string deltaPath = basePath + ".delta." + std::to_string(slot);
    check(::access(deltaPath.c_str(), F_OK) != 0,
          "compacted base promotion must unlink " + deltaPath);
  }

  // Reload compacted base alone -> compaction is OFF and both PSOs hit the base archive directly!
  auto reloaded = dxmt9::metal_async::loadMetal4Archive(mtlDev, basePath);
  check(reloaded.has_value() && bool(*reloaded), "reload compacted base archive failed");
  const dxmt9::metal_base::MtlArchiveRef reloadedRef{reloaded->handle};
  check(!dxmt9::metal_async::isMetal4ArchiveCompactionActive(reloadedRef),
        "compacted base with 0 deltas must not activate compaction");
  bool hit0 = false;
  bool hit1 = false;
  auto pso0Hit =
      dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages0, info, reloadedRef, hit0);
  auto pso1Hit =
      dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages1, info, reloadedRef, hit1);
  check(bool(pso0Hit) && bool(pso1Hit), "post-compaction PSO compile failed");
  check(hit0 && hit1, "post-compaction base archive must hit both PSOs directly");
  dxmt9::metal_async::releaseMetal4ArchiveDeltas(reloadedRef);
  reloaded->reset();

  // Regression test for Metal 4 drain-and-overwrite serializer semantics:
  //  (a) Non-compacting multi-flush session (cold base -> milestone delta ->
  //      shutdown delta) writes each delta flush to a distinct rolling slot so
  //      base + milestone + shutdown PSOs ALL survive on reload, AND a repeated
  //      flush with 0 new PSOs is a clean no-op without "Nothing to serialize".
  //  (b) Compacting session (`Archive` with 4 populated deltas) defers
  //      mid-session milestone saves in `Archive::notePresent()` so shutdown
  //      compaction promotes ALL session PSOs atomically into `base` without
  //      mid-session buffer truncation.
  {
    const std::string mPath = std::string(tmpDir) + "/multi_flush.metallib-archive";
    const auto stages2 = makeStageFn(2u);
    const auto stages3 = makeStageFn(3u);
    const auto stages4 = makeStageFn(4u);

    // (a) Cold base flush (3 PSOs so baseBytes > 2 single-PSO deltas and
    //     compaction stays OFF) -> milestone delta 0 -> shutdown delta 1 ->
    //     zero-new no-op.
    bool hTmp = false;
    const auto stages2b = makeStageFn(20u);
    const auto stages2c = makeStageFn(21u);
    auto pso2 = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages2, info, {}, hTmp);
    auto pso2b = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages2b, info, {}, hTmp);
    auto pso2c = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages2c, info, {}, hTmp);
    check(bool(pso2) && bool(pso2b) && bool(pso2c), "multi-flush base PSO compile failed");
    auto ser0 = dxmt9::metal_async::serializeMetal4Archive(mtlDev, mPath, /*writeDelta=*/false);
    check(ser0.has_value(), "multi-flush base serialize failed");

    auto pso3 = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages3, info, {}, hTmp);
    check(bool(pso3), "multi-flush milestone PSO compile failed");
    auto ser1 = dxmt9::metal_async::serializeMetal4Archive(mtlDev, mPath, /*writeDelta=*/true);
    check(ser1.has_value(), "multi-flush first delta serialize failed");

    auto pso4 = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages4, info, {}, hTmp);
    check(bool(pso4), "multi-flush shutdown PSO compile failed");
    auto ser2 = dxmt9::metal_async::serializeMetal4Archive(mtlDev, mPath, /*writeDelta=*/true);
    check(ser2.has_value(), "multi-flush second delta serialize failed");

    // Zero new PSOs compiled -> repeated flush must succeed as no-op!
    auto serNoop = dxmt9::metal_async::serializeMetal4Archive(mtlDev, mPath, /*writeDelta=*/true);
    check(serNoop.has_value(),
          "zero-new-PSO repeated flush failed: " + (serNoop ? "" : serNoop.error()));

    // Verify both distinct delta slots exist and EACH retains its own PSO
    // without overwriting the earlier milestone flush!
    const std::string delta0Path = mPath + ".delta.0";
    const std::string delta1Path = mPath + ".delta.1";
    check(::access(delta0Path.c_str(), F_OK) == 0 && ::access(delta1Path.c_str(), F_OK) == 0,
          "multi-flush session must write distinct rolling delta slots (.delta.0 and .delta.1)");
    auto d0Arc = dxmt9::metal_async::loadMetal4Archive(mtlDev, delta0Path);
    auto d1Arc = dxmt9::metal_async::loadMetal4Archive(mtlDev, delta1Path);
    check(d0Arc.has_value() && bool(*d0Arc) && d1Arc.has_value() && bool(*d1Arc),
          "load individual multi-flush delta archives failed");
    bool hit3InD0 = false;
    bool hit4InD1 = false;
    auto pso3D0 = dxmt9::metal_async::compileRenderPipelineSync(
        mtlDev, stages3, info, dxmt9::metal_base::MtlArchiveRef{d0Arc->handle}, hit3InD0);
    auto pso4D1 = dxmt9::metal_async::compileRenderPipelineSync(
        mtlDev, stages4, info, dxmt9::metal_base::MtlArchiveRef{d1Arc->handle}, hit4InD1);
    check(bool(pso3D0) && bool(pso4D1) && hit3InD0 && hit4InD1,
          "distinct delta slots must retain milestone PSO3 in .delta.0 and shutdown PSO4 in "
          ".delta.1 (hit3=" +
              std::to_string(hit3InD0 ? 1 : 0) + " hit4=" + std::to_string(hit4InD1 ? 1 : 0) + ")");
    d0Arc->reset();
    d1Arc->reset();

    // Load mPath + deltas -> lookup all 3 PSOs (even if compaction triggers due to
    // tiny base size vs 2 delta headers) -> promote -> reload single base -> all 3 hit!
    auto reloadedMulti = dxmt9::metal_async::loadMetal4Archive(mtlDev, mPath);
    check(reloadedMulti.has_value() && bool(*reloadedMulti), "reload multi-flush archive failed");
    const dxmt9::metal_base::MtlArchiveRef multiRef{reloadedMulti->handle};
    bool hit2 = false;
    bool hit3 = false;
    bool hit4 = false;
    auto pso2Hit =
        dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages2, info, multiRef, hit2);
    auto pso3Hit =
        dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages3, info, multiRef, hit3);
    auto pso4Hit =
        dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages4, info, multiRef, hit4);
    check(bool(pso2Hit) && bool(pso3Hit) && bool(pso4Hit), "multi-flush reload lookup failed");
    dxmt9::metal_async::releaseMetal4ArchiveDeltas(multiRef);
    reloadedMulti->reset();

    // (b) Compacting Archive session: mid-session `notePresent()` must NOT
    //     drain the serializer buffer so shutdown compaction preserves all PSOs.
    const std::string cPath = std::string(tmpDir) + "/archive_obj_compact.metallib-archive";
    {
      NSError* cpErr = nil;
      check([[NSFileManager defaultManager]
                copyItemAtPath:[NSString stringWithUTF8String:mPath.c_str()]
                        toPath:[NSString stringWithUTF8String:cPath.c_str()]
                         error:&cpErr] == YES,
            "failed to seed compacting Archive base");
      for (u32 slot = 0u; slot < dxmt9::archive_prewarm::kMaxDeltaArchiveSlots; ++slot) {
        const std::string dst = cPath + ".delta." + std::to_string(slot);
        check([[NSFileManager defaultManager]
                  copyItemAtPath:[NSString stringWithUTF8String:mPath.c_str()]
                          toPath:[NSString stringWithUTF8String:dst.c_str()]
                           error:&cpErr] == YES,
              "failed to populate compacting Archive delta slot");
      }
    }
    const auto stages5 = makeStageFn(5u);
    const auto stages6 = makeStageFn(6u);
    {
      dxmt9::shaders::Archive arc(mtlDev, cPath);
      const auto arcRef = arc.reference();
      check(bool(arcRef) && dxmt9::metal_async::isMetal4ArchiveCompactionActive(arcRef),
            "Archive with 4 deltas must activate compaction");
      auto p5 = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages5, info, arcRef, hTmp);
      check(bool(p5), "compacting Archive pso5 compile failed");
      // Drive enough presents to normally trigger milestone saves; compaction
      // must defer them so pso5 stays buffered alongside pso6!
      for (u32 f = 0u; f < 300u; ++f) {
        arc.notePresent();
      }
      auto p6 = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages6, info, arcRef, hTmp);
      check(bool(p6), "compacting Archive pso6 compile failed");
      // Explicit promote (test only compiled 2 PSOs, below production's 64-PSO
      // coverage guard, so verify serializer still holds BOTH pso5 and pso6!).
      auto serAll = dxmt9::metal_async::serializeMetal4Archive(mtlDev, cPath, /*writeDelta=*/false);
      check(serAll.has_value(),
            "compacting Archive base promotion failed: " + (serAll ? "" : serAll.error()));
    }
    auto reloadedC = dxmt9::metal_async::loadMetal4Archive(mtlDev, cPath);
    check(reloadedC.has_value() && bool(*reloadedC), "reload compacting Archive base failed");
    const dxmt9::metal_base::MtlArchiveRef cRef{reloadedC->handle};
    bool hit5 = false;
    bool hit6 = false;
    auto pso5Hit = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages5, info, cRef, hit5);
    auto pso6Hit = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, stages6, info, cRef, hit6);
    check(bool(pso5Hit) && bool(pso6Hit) && hit5 && hit6,
          "compacting Archive must retain BOTH pre-present and post-present PSOs (hit5=" +
              std::to_string(hit5 ? 1 : 0) + " hit6=" + std::to_string(hit6 ? 1 : 0) + ")");
    dxmt9::metal_async::releaseMetal4ArchiveDeltas(cRef);
    reloadedC->reset();

    // (c) Milestone compaction commit for abrupt-exit titles: once a compacting
    //     session captures >= kDefaultCompactionMinCaptured pending PSOs and
    //     reaches milestone quiescence, `notePresent()` promotes `base`
    //     mid-session, unlinks `.delta.0..3`, and clears `compactionActive`.
    const std::string mcPath = std::string(tmpDir) + "/milestone_compact.metallib-archive";
    {
      NSError* cpErr = nil;
      check([[NSFileManager defaultManager]
                copyItemAtPath:[NSString stringWithUTF8String:mPath.c_str()]
                        toPath:[NSString stringWithUTF8String:mcPath.c_str()]
                         error:&cpErr] == YES,
            "failed to seed milestone-compacting Archive base");
      for (u32 slot = 0u; slot < dxmt9::archive_prewarm::kMaxDeltaArchiveSlots; ++slot) {
        const std::string dst = mcPath + ".delta." + std::to_string(slot);
        check([[NSFileManager defaultManager]
                  copyItemAtPath:[NSString stringWithUTF8String:mPath.c_str()]
                          toPath:[NSString stringWithUTF8String:dst.c_str()]
                           error:&cpErr] == YES,
              "failed to populate milestone-compacting Archive delta slot");
      }
    }
    auto probeStages = stages5;
    {
      dxmt9::shaders::Archive arc(mtlDev, mcPath);
      const auto arcRef = arc.reference();
      check(bool(arcRef) && dxmt9::metal_async::isMetal4ArchiveCompactionActive(arcRef),
            "milestone-compacting Archive must activate compaction");
      for (u32 k = 0u; k < dxmt9::archive_prewarm::kDefaultCompactionMinCaptured; ++k) {
        auto st = stages5;
        st.fragmentConstants.active = true;
        st.fragmentConstants.alphaTestFunc = k % 8u;
        st.fragmentConstants.fogConfig = (k / 8u) % 8u;
        if (k == 0u) probeStages = st;
        auto pso = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, st, info, arcRef, hTmp);
        check(bool(pso), "milestone compaction PSO compile failed");
        dxmt9::archive_prewarm::noteArchiveEntryCompiled();
      }
      const u32 totalPresents =
          static_cast<u32>(dxmt9::archive_prewarm::kDefaultMilestonePresents +
                           dxmt9::archive_prewarm::kDefaultQuiescencePresents + 4u);
      for (u32 f = 0u; f < totalPresents; ++f) {
        arc.notePresent();
      }
      for (int waitIter = 0; waitIter < 1000; ++waitIter) {
        if (!dxmt9::metal_async::isMetal4ArchiveCompactionActive(arcRef)) {
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      check(!dxmt9::metal_async::isMetal4ArchiveCompactionActive(arcRef),
            "milestone compaction must clear compactionActive once promoted");
      // Poison shutdown save so ~Archive() only joins saveThread_ (simulating a
      // game that exits without calling Release() after the milestone save).
      arc.poisonSave();
    }
    for (u32 slot = 0u; slot < dxmt9::archive_prewarm::kMaxDeltaArchiveSlots; ++slot) {
      const std::string deltaPath = mcPath + ".delta." + std::to_string(slot);
      check(::access(deltaPath.c_str(), F_OK) != 0,
            "milestone compaction must unlink " + deltaPath);
    }
    auto reloadedMc = dxmt9::metal_async::loadMetal4Archive(mtlDev, mcPath);
    check(reloadedMc.has_value() && bool(*reloadedMc), "reload milestone-compacted base failed");
    const dxmt9::metal_base::MtlArchiveRef mcRef{reloadedMc->handle};
    check(!dxmt9::metal_async::isMetal4ArchiveCompactionActive(mcRef),
          "reloaded milestone-compacted base must have compaction OFF");
    bool hitMc = false;
    auto psoMc =
        dxmt9::metal_async::compileRenderPipelineSync(mtlDev, probeStages, info, mcRef, hitMc);
    check(bool(psoMc) && hitMc, "reloaded milestone-compacted base must hit directly");
    dxmt9::metal_async::releaseMetal4ArchiveDeltas(mcRef);
    reloadedMc->reset();

    // (d) Byte-retention guard: serializeMetal4Archive(..., writeDelta=false)
    //     must refuse to overwrite a much larger existing base/delta set with a
    //     tiny candidate archive and must preserve `.delta.0` intact.
    const std::string guardPath = std::string(tmpDir) + "/retention_guard.metallib-archive";
    const std::string guardDeltaPath = guardPath + ".delta.0";
    constexpr off_t kLargeExistingBytes = 4 * 1024 * 1024;
    {
      const int bfd = ::open(guardPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
      check(bfd >= 0 && ::ftruncate(bfd, kLargeExistingBytes) == 0, "seed large base failed");
      ::close(bfd);
      const int dfd = ::open(guardDeltaPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
      check(dfd >= 0 && ::ftruncate(dfd, kLargeExistingBytes) == 0, "seed large delta failed");
      ::close(dfd);
    }
    {
      auto stGuard = stages5;
      stGuard.fragmentConstants.active = true;
      stGuard.fragmentConstants.alphaTestFunc = 3u;
      stGuard.fragmentConstants.fogConfig = 5u;
      bool guardHit = false;
      auto guardPso = dxmt9::metal_async::compileRenderPipelineSync(
          mtlDev, stGuard, info, dxmt9::metal_base::MtlArchiveRef{}, guardHit);
      check(bool(guardPso), "retention guard PSO compile failed");
      const auto res = dxmt9::metal_async::serializeMetal4Archive(mtlDev, guardPath, false);
      check(!res.has_value() && res.error().find("retention floor") != std::string::npos,
            "serializeMetal4Archive must reject tiny compacted base over large existing set");
      struct stat baseSt{};
      struct stat deltaSt{};
      check(::stat(guardPath.c_str(), &baseSt) == 0 && baseSt.st_size == kLargeExistingBytes,
            "rejected compaction must preserve existing base archive size");
      check(::stat(guardDeltaPath.c_str(), &deltaSt) == 0 && deltaSt.st_size == kLargeExistingBytes,
            "rejected compaction must preserve existing .delta.0 file");
      ::unlink(guardPath.c_str());
      ::unlink(guardDeltaPath.c_str());
    }
  }

  // Also verify with a brand-new MTL4Compiler + MTL4PipelineDataSetSerializer (simulating a
  // fresh process!) whether lookupArchives hits are captured by the serializer.
  if (@available(macOS 26.0, *)) {
    const std::string freshPath = std::string(tmpDir) + "/fresh_compact.metallib-archive";
    MTL4PipelineDataSetSerializerDescriptor* serDesc =
        [[MTL4PipelineDataSetSerializerDescriptor alloc] init];
    serDesc.configuration = MTL4PipelineDataSetSerializerConfigurationCaptureBinaries;
    id<MTL4PipelineDataSetSerializer> freshSer =
        [dev newPipelineDataSetSerializerWithDescriptor:serDesc];
    MTL4CompilerDescriptor* compDesc = [[MTL4CompilerDescriptor alloc] init];
    compDesc.pipelineDataSetSerializer = freshSer;
    NSError* cerr = nil;
    id<MTL4Compiler> freshComp = [dev newCompilerWithDescriptor:compDesc error:&cerr];
    check(freshComp != nil, "fresh MTL4Compiler creation failed");
    id<MTL4Archive> baseArc = [dev
        newArchiveWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:basePath.c_str()]]
                    error:&cerr];
    check(baseArc != nil, "fresh baseArc open failed");

    MTL4RenderPipelineDescriptor* rpd = [[MTL4RenderPipelineDescriptor alloc] init];
    MTL4LibraryFunctionDescriptor* vf = [[MTL4LibraryFunctionDescriptor alloc] init];
    vf.library = (__bridge id<MTLLibrary>)reinterpret_cast<void*>(stages0.vertexLibrary.handle);
    vf.name = @"dxmt9_vs";
    MTL4LibraryFunctionDescriptor* ff = [[MTL4LibraryFunctionDescriptor alloc] init];
    ff.library = (__bridge id<MTLLibrary>)reinterpret_cast<void*>(stages0.fragmentLibrary.handle);
    ff.name = @"dxmt9_fs";
    rpd.vertexFunctionDescriptor = vf;
    rpd.fragmentFunctionDescriptor = ff;
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    rpd.rasterSampleCount = 1u;

    MTL4CompilerTaskOptions* opts = [[MTL4CompilerTaskOptions alloc] init];
    opts.lookupArchives = @[ baseArc ];
    id<MTLRenderPipelineState> freshPso = [freshComp newRenderPipelineStateWithDescriptor:rpd
                                                                      compilerTaskOptions:opts
                                                                                    error:&cerr];
    check(freshPso != nil, "freshComp lookupArchives compile failed");
    BOOL serOk = [freshSer
        serializeAsArchiveAndFlushToURL:[NSURL
                                            fileURLWithPath:[NSString
                                                                stringWithUTF8String:freshPath
                                                                                         .c_str()]]
                                  error:&cerr];
    check(serOk == YES, "freshSer serialize failed");
    id<MTL4Archive> freshArc = [dev
        newArchiveWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:freshPath.c_str()]]
                    error:&cerr];
    id<MTLRenderPipelineState> probeHit =
        freshArc ? [freshArc newRenderPipelineStateWithDescriptor:rpd error:&cerr] : nil;
    check(probeHit != nil,
          "fresh MTL4Compiler+lookupArchives must capture archive hits into fresh serializer");
    (void)::unlink(freshPath.c_str());
  }

  // C33: integrity validation rejects truncated/garbage/corrupt-meta archives
  // before handing them to MTL4Archive/AGX.
  {
    const std::string badMetaPath = std::string(tmpDir) + "/bad_meta.metallib-archive";
    const std::string badTruncPath = std::string(tmpDir) + "/bad_trunc.metallib-archive";
    const std::string badGarbagePath = std::string(tmpDir) + "/bad_garbage.metallib-archive";
    const std::string baseMetaPath = basePath + ".meta";
    check(::access(baseMetaPath.c_str(), F_OK) == 0,
          "C33: serializeMetal4Archive must write integrity .meta sidecar");
    auto copyFile = [](const std::string& src, const std::string& dst, std::size_t limit) {
      FILE* in = std::fopen(src.c_str(), "rb");
      if (!in) return false;
      std::vector<std::uint8_t> data(65536u);
      std::vector<std::uint8_t> all;
      for (;;) {
        const std::size_t n = std::fread(data.data(), 1u, data.size(), in);
        if (n == 0u) break;
        all.insert(all.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(n));
      }
      std::fclose(in);
      if (limit > 0u && limit < all.size()) all.resize(limit);
      FILE* out = std::fopen(dst.c_str(), "wb");
      if (!out) return false;
      const std::size_t w = std::fwrite(all.data(), 1u, all.size(), out);
      std::fclose(out);
      return w == all.size();
    };
    check(copyFile(basePath, badMetaPath, 0u), "C33 copy badMetaPath");
    if (FILE* mfp = std::fopen((badMetaPath + ".meta").c_str(), "w")) {
      std::fprintf(mfp, "v1 999 deadbeefdeadbeef\n");
      std::fclose(mfp);
    }
    const auto badMetaRes = dxmt9::metal_async::loadMetal4Archive(mtlDev, badMetaPath);
    check(!badMetaRes.has_value() && badMetaRes.error().code == 1,
          "C33: mismatched .meta sidecar must be rejected as InvalidFile");
    check(copyFile(basePath, badTruncPath, 32u), "C33 copy badTruncPath");
    const auto badTruncRes = dxmt9::metal_async::loadMetal4Archive(mtlDev, badTruncPath);
    check(!badTruncRes.has_value() && badTruncRes.error().code == 1,
          "C33: truncated archive must be rejected as InvalidFile");
    if (FILE* gfp = std::fopen(badGarbagePath.c_str(), "wb")) {
      std::vector<std::uint8_t> garbage(256u, 0x5au);
      std::fwrite(garbage.data(), 1u, garbage.size(), gfp);
      std::fclose(gfp);
    }
    const auto badGarbageRes = dxmt9::metal_async::loadMetal4Archive(mtlDev, badGarbagePath);
    check(!badGarbageRes.has_value() && badGarbageRes.error().code == 1,
          "C33: garbage archive must be rejected as InvalidFile");
    (void)::unlink(badMetaPath.c_str());
    (void)::unlink((badMetaPath + ".meta").c_str());
    (void)::unlink(badTruncPath.c_str());
    (void)::unlink(badGarbagePath.c_str());
  }

  // C30: sibling MTL4Archive loaded before compaction must stay safe when
  // compaction rewrites base and unlinks `.delta.N`.
  {
    const std::string sibPath = std::string(tmpDir) + "/sibling_compact.metallib-archive";
    const auto sibA = makeStageFn(30u);
    const auto sibB = makeStageFn(31u);
    const auto sibC = makeStageFn(32u);
    bool sibTmpHit = false;
    check(bool(dxmt9::metal_async::compileRenderPipelineSync(mtlDev, sibA, info, {}, sibTmpHit)),
          "C30 compile sibA");
    check(dxmt9::metal_async::serializeMetal4Archive(mtlDev, sibPath, /*writeDelta=*/false)
              .has_value(),
          "C30 base serialize failed");
    check(bool(dxmt9::metal_async::compileRenderPipelineSync(mtlDev, sibB, info, {}, sibTmpHit)),
          "C30 compile sibB");
    check(dxmt9::metal_async::serializeMetal4Archive(mtlDev, sibPath, /*writeDelta=*/true)
              .has_value(),
          "C30 delta serialize failed");
    const std::string sibDelta0 = sibPath + ".delta.0";
    check(::access(sibDelta0.c_str(), F_OK) == 0, "C30 delta.0 must exist before compaction");
    auto sibArc = dxmt9::metal_async::loadMetal4Archive(mtlDev, sibPath);
    check(sibArc.has_value() && bool(*sibArc), "C30 sibling load failed");
    const dxmt9::metal_base::MtlArchiveRef sibRef{sibArc->handle};
    // Trigger base rewrite which unlinks `.delta.N` on disk while sibArc is unopened.
    check(bool(dxmt9::metal_async::compileRenderPipelineSync(mtlDev, sibC, info, {}, sibTmpHit)),
          "C30 compile sibC");
    auto serRes = dxmt9::metal_async::serializeMetal4Archive(mtlDev, sibPath, /*writeDelta=*/false);
    check(serRes.has_value(), "C30 compact rewrite failed");
    check(::access(sibDelta0.c_str(), F_OK) != 0,
          "C30 delta.0 must be unlinked after compact rewrite");
    bool sibHit = false;
    auto sibPso = dxmt9::metal_async::compileRenderPipelineSync(mtlDev, sibC, info, sibRef, sibHit);
    check(bool(sibPso), "C30: sibling compile after compaction unlink must succeed without abort");
    dxmt9::metal_async::releaseMetal4ArchiveDeltas(sibRef);
    sibArc->reset();
    (void)::unlink(sibPath.c_str());
    (void)::unlink((sibPath + ".meta").c_str());
  }

  dxmt9::metal_async::releaseMetal4ArchiveDeltas(reloadedRef);
  reloaded->reset();
  (void)::unlink(basePath.c_str());
  (void)::unlink((basePath + ".meta").c_str());
  (void)::rmdir(tmpDir);
  std::cout << "  Metal 4 Rolling Delta Archive Compaction & Atomic Base Swap: PASS\n";
}

void testFfpDirectAirVsMslGpuParity(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};

  MTLTextureDescriptor* rtDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                         width:16
                                                        height:16
                                                     mipmapped:NO];
  rtDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  rtDesc.storageMode = MTLStorageModeShared;
  id<MTLTexture> rt = [dev newTextureWithDescriptor:rtDesc];

  // Deterministic 4x4 RGBA8 texture with gradient RGB + distinct alpha.
  MTLTextureDescriptor* texDesc =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                         width:4
                                                        height:4
                                                     mipmapped:NO];
  texDesc.usage = MTLTextureUsageShaderRead;
  texDesc.storageMode = MTLStorageModeShared;
  id<MTLTexture> tex0 = [dev newTextureWithDescriptor:texDesc];
  id<MTLTexture> tex1 = [dev newTextureWithDescriptor:texDesc];
  std::array<u8, 4 * 4 * 4> t0Data{};
  std::array<u8, 4 * 4 * 4> t1Data{};
  for (u32 y = 0u; y < 4u; ++y) {
    for (u32 x = 0u; x < 4u; ++x) {
      const size_t idx = (y * 4u + x) * 4u;
      t0Data[idx + 0u] = static_cast<u8>(60u + x * 45u);
      t0Data[idx + 1u] = static_cast<u8>(50u + y * 50u);
      t0Data[idx + 2u] = static_cast<u8>(180u - x * 20u);
      t0Data[idx + 3u] = 200u;
      t1Data[idx + 0u] = static_cast<u8>(220u - x * 30u);
      t1Data[idx + 1u] = static_cast<u8>(80u + y * 40u);
      t1Data[idx + 2u] = static_cast<u8>(90u + x * 30u);
      t1Data[idx + 3u] = 255u;
    }
  }
  [tex0 replaceRegion:MTLRegionMake2D(0, 0, 4, 4)
          mipmapLevel:0
            withBytes:t0Data.data()
          bytesPerRow:16];
  [tex1 replaceRegion:MTLRegionMake2D(0, 0, 4, 4)
          mipmapLevel:0
            withBytes:t1Data.data()
          bytesPerRow:16];
  MTLSamplerDescriptor* smpDesc = [[MTLSamplerDescriptor alloc] init];
  smpDesc.minFilter = MTLSamplerMinMagFilterLinear;
  smpDesc.magFilter = MTLSamplerMinMagFilterLinear;
  smpDesc.sAddressMode = MTLSamplerAddressModeClampToEdge;
  smpDesc.tAddressMode = MTLSamplerAddressModeClampToEdge;
  id<MTLSamplerState> smp = [dev newSamplerStateWithDescriptor:smpDesc];

  // Helper: compare FFP MSL vs FFP Direct AIR pixel-for-pixel via PipelineCache.
  dxmt9::pipeline::Cache cache{};
  u64 nextHash = 0xff000000u;

  auto runFfpPair =
      [&](const char* label, const dxmt9::drawshader::ShaderSourceContext& ctx, const void* vbData,
          size_t vbBytes, u32 vertCount, const dxmt9::state::FfpVsConsts& ffpVs,
          const dxmt9::state::FfpPsConsts& ffpPs, const HostFsVolatile& fsv, u8 alphaTestFunc = 0u,
          u8 fogConfig = 0u, MTLPrimitiveType primType = MTLPrimitiveTypeTriangle,
          id<MTLTexture> overrideTex0 = nil,
          id<MTLTexture> overrideTex1 = nil) -> std::array<u8, 16 * 16 * 4> {
    dxmt9::pipeline::ShaderVariantKey keyMsl{};
    keyMsl.vsIdentityHash = ctx.vertexShader.hash;
    keyMsl.psIdentityHash = ctx.pixelShader.hash;
    keyMsl.fvf = ctx.vertexDecl.fvf;
    keyMsl.clipPlaneMask = ctx.clipPlaneMask;
    keyMsl.pointSpriteActive = ctx.pointSpriteEnable;
    keyMsl.flatShading = ctx.flatShading;
    keyMsl.samplerLodBias = ctx.samplerLodBias;
    keyMsl.x8AlphaOneTextureMask = ctx.x8AlphaOneTextureMask;
    keyMsl.floatRtOneFillPacked = ctx.floatRtOneFillPacked;
    keyMsl.sampledDepthTextureMask = ctx.sampledDepthTextureMask;
    keyMsl.shadowCompareMask = ctx.shadowCompareMask;
    keyMsl.fetch4SamplerMask = ctx.fetch4SamplerMask;
    for (std::size_t s = 0u; s < ctx.textures.size() && s < 32u; ++s) {
      if (ctx.textures[s]) {
        keyMsl.textured = true;
        keyMsl.textureMask |= (1u << s);
      }
    }
    keyMsl.vsOutLayoutKey = dxmt9::shaders::vsoutLayoutKey(ctx.vsOutLayout);
    keyMsl.useStageInVertexFetch = ctx.useStageInVertexFetch;
    keyMsl.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);
    keyMsl.alphaTestActive = ctx.alphaTestActive;
    keyMsl.alphaTestFunc = alphaTestFunc;
    keyMsl.fogActive = ctx.fogActive;
    keyMsl.fogConfig = fogConfig;
    keyMsl.clipPlanes = (ctx.clipPlaneMask != 0u);
    keyMsl.airBackend = false;
    dxmt9::pipeline::finalizeShaderVariantKeyHash(keyMsl);
    dxmt9::pipeline::ShaderVariantKey keyAir = keyMsl;
    keyAir.airBackend = true;
    dxmt9::pipeline::finalizeShaderVariantKeyHash(keyAir);
    (void)nextHash;

    const auto statsBefore = cache.stageCacheStatsForTest();
    auto mslH = cache.getOrBuildDrawPipeline(mtlDev, keyMsl, ctx, nullptr).get();
    auto airH = cache.getOrBuildDrawPipeline(mtlDev, keyAir, ctx, nullptr).get();
    const auto statsAfter = cache.stageCacheStatsForTest();
    check(bool(mslH) && bool(airH), std::string("FFP PSO build failed for ") + label);
    check(statsAfter.airMisses + statsAfter.airHits > statsBefore.airMisses + statsBefore.airHits,
          std::string("FFP pair must take Direct AIR path for ") + label);

    id<MTLBuffer> vb = [dev newBufferWithBytes:vbData
                                        length:vbBytes
                                       options:MTLResourceStorageModeShared];
    HostVsConsts vsC{};
    HostPsConsts psC{};
    id<MTLBuffer> vsBuf = [dev newBufferWithBytes:&vsC
                                           length:sizeof(vsC)
                                          options:MTLResourceStorageModeShared];
    id<MTLBuffer> psBuf = [dev newBufferWithBytes:&psC
                                           length:sizeof(psC)
                                          options:MTLResourceStorageModeShared];
    HostDrawVolatile dv{};
    dv.vertexStreamStride = ctx.vertexDecl.streams[0].stride;

    auto drawOne = [&](id<MTLRenderPipelineState> pso) -> std::array<u8, 16 * 16 * 4> {
      id<MTLCommandBuffer> cb = [q commandBuffer];
      MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.colorAttachments[0].texture = rt;
      rp.colorAttachments[0].loadAction = MTLLoadActionClear;
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
      rp.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
      [enc setRenderPipelineState:pso];
      [enc setVertexBuffer:vsBuf offset:0 atIndex:0];
      [enc setVertexBuffer:vb offset:0 atIndex:1];
      [enc setVertexBytes:&ffpVs length:sizeof(ffpVs) atIndex:3];
      [enc setVertexBytes:&dv length:sizeof(dv) atIndex:5];
      [enc setFragmentBuffer:psBuf offset:0 atIndex:0];
      [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:3];
      [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
      [enc setFragmentTexture:(overrideTex0 ? overrideTex0 : tex0) atIndex:0];
      [enc setFragmentSamplerState:smp atIndex:0];
      [enc setFragmentTexture:(overrideTex1 ? overrideTex1 : tex1) atIndex:1];
      [enc setFragmentSamplerState:smp atIndex:1];
      [enc drawPrimitives:primType vertexStart:0 vertexCount:vertCount];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      std::array<u8, 16 * 16 * 4> pixels{};
      [rt getBytes:pixels.data()
          bytesPerRow:16 * 4
           fromRegion:MTLRegionMake2D(0, 0, 16, 16)
          mipmapLevel:0];
      return pixels;
    };

    const auto mslPx =
        drawOne((__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(mslH.handle));
    const auto airPx =
        drawOne((__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(airH.handle));
    for (size_t i = 0u; i < mslPx.size(); ++i) {
      check(std::abs(static_cast<int>(airPx[i]) - static_cast<int>(mslPx[i])) <= 2,
            std::string("FFP Direct AIR vs MSL pixel mismatch on ") + label +
                " byte=" + std::to_string(i) + " air=" + std::to_string(airPx[i]) +
                " msl=" + std::to_string(mslPx[i]));
    }
    return airPx;
  };

  // Case 1: PreTransformed POSITIONT + 3-stage TSS (Modulate2X, MultiplyAdd->TEMP, Lerp) + FC Fog/Alpha.
  {
    struct PreV {
      float pos[4];
      u32 diff;
      u32 spec;
      float uv[2];
    };
    const PreV verts[3] = {
        {{0.f, 0.f, 0.5f, 1.f}, 0xc0a06040u, 0xff204080u, {0.1f, 0.1f}},
        {{16.f, 0.f, 0.5f, 1.f}, 0xc040a060u, 0xff802040u, {0.9f, 0.1f}},
        {{0.f, 16.f, 0.5f, 1.f}, 0xc06040a0u, 0xff408020u, {0.1f, 0.9f}},
    };
    dxmt9::core::FfpVertexKey vk{};
    vk.hash = 0x1001u;
    dxmt9::core::FfpPixelKey pk{};
    pk.hash = 0x2001u;
    pk.fogMode = dxmt9::core::FogMode::Linear;
    pk.stages[0].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Modulate2x);
    pk.stages[0].colorArg1 = 2u;  // TEXTURE
    pk.stages[0].colorArg2 = 0u;  // DIFFUSE
    pk.stages[0].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].alphaArg1 = 2u;
    pk.stages[1].colorOp = 25u;   // MULTIPLYADD
    pk.stages[1].colorArg1 = 1u;  // CURRENT
    pk.stages[1].colorArg2 = 3u;  // TFACTOR
    pk.stages[1].colorArg0 = 4u;  // SPECULAR
    pk.stages[1].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[1].alphaArg1 = 1u;
    pk.stages[1].resultArg = 5u;  // TEMP
    pk.stages[2].colorOp = 26u;   // LERP
    pk.stages[2].colorArg1 = 5u;  // TEMP
    pk.stages[2].colorArg2 = 6u;  // CONSTANT
    pk.stages[2].colorArg0 = 0u;  // DIFFUSE
    pk.stages[2].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[2].alphaArg1 = 1u;

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = dxmt9::core::ShaderRef::makeFfpVertex(vk.hash, vk);
    ctx.pixelShader = dxmt9::core::ShaderRef::makeFfpPixel(pk.hash, pk);
    ctx.useStageInVertexFetch = true;
    ctx.useFunctionConstants = true;
    ctx.textures[0] = true;
    ctx.alphaTestActive = true;
    ctx.fogActive = true;
    ctx.vertexDecl.fvf = dxmt9::ffp::kFvfXyzrhw | dxmt9::ffp::kFvfDiffuse |
                         dxmt9::ffp::kFvfSpecular | (1u << dxmt9::ffp::kFvfTexCountShift);
    ctx.vertexDecl.streams[0].stride = sizeof(PreV);
    const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(ctx.vertexDecl);
    ctx.vertexDescriptor =
        dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, sizeof(PreV), true, true).value();

    dxmt9::state::FfpVsConsts ffpVs{};
    ffpVs.viewportSize = {16.f, 16.f};
    dxmt9::state::FfpPsConsts ffpPs{};
    ffpPs.textureFactor = {0.7f, 0.5f, 0.9f, 1.0f};
    ffpPs.stageConstants[2] = {0.2f, 0.8f, 0.4f, 1.0f};
    ffpPs.fogColor = {0.1f, 0.3f, 0.7f, 1.0f};
    ffpPs.fogStart = 0.2f;
    ffpPs.fogEnd = 0.9f;
    ffpPs.fogMode = 1u;
    HostFsVolatile fsv{};
    fsv.alphaTest = 5u;
    fsv.alphaRef = 0.2f;
    runFfpPair("ffp_pretransformed_tss_fc", ctx, verts, sizeof(verts), 3u, ffpVs, ffpPs, fsv, 5u,
               1u);
  }

  // Case 2: Transformed XYZ + Normal + Texcoord + Directional/Point/Spot lighting + Specular +
  // LocalViewer + NormalizeNormals + TexGen SphereMap + TextureTransform + ClipPlane (StageIn & RawBufferPull).
  for (bool stageIn : {true, false}) {
    struct LitV {
      float pos[3];
      float norm[3];
      float uv[2];
    };
    const LitV verts[3] = {
        {{-1.f, -1.f, 0.2f}, {0.f, 0.f, -2.f}, {0.f, 0.f}},
        {{3.f, -1.f, 0.2f}, {1.f, 0.f, -1.f}, {1.f, 0.f}},
        {{-1.f, 3.f, 0.2f}, {0.f, 1.f, -1.f}, {0.f, 1.f}},
    };
    dxmt9::core::FfpVertexKey vk{};
    vk.hash = stageIn ? 0x1002u : 0x1003u;
    vk.lightingEnabled = true;
    vk.specularEnabled = true;
    vk.localViewer = true;
    vk.normalizeNormals = true;
    vk.lightEnabled[0] = true;
    vk.lightType[0] = static_cast<u32>(dxmt9::core::LightType::Directional);
    vk.lightEnabled[1] = true;
    vk.lightType[1] = static_cast<u32>(dxmt9::core::LightType::Point);
    vk.lightEnabled[2] = true;
    vk.lightType[2] = static_cast<u32>(dxmt9::core::LightType::Spot);
    vk.texCoordGen[0] = 0x00040000u;   // SphereMap
    vk.texTransformFlags[0] = 0x103u;  // 3-comp projected texture transform
    vk.clipPlaneMask = 1u;

    dxmt9::core::FfpPixelKey pk{};
    pk.hash = 0x2002u;
    pk.stages[0].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Add);
    pk.stages[0].colorArg1 = 2u;  // TEXTURE
    pk.stages[0].colorArg2 = 0u;  // DIFFUSE
    pk.stages[0].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].alphaArg1 = 0u;
    pk.stages[0].texTransformFlags = 0x103u;
    pk.stages[1].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Add);
    pk.stages[1].colorArg1 = 1u;  // CURRENT
    pk.stages[1].colorArg2 = 4u;  // SPECULAR
    pk.stages[1].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[1].alphaArg1 = 1u;

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = dxmt9::core::ShaderRef::makeFfpVertex(vk.hash, vk);
    ctx.pixelShader = dxmt9::core::ShaderRef::makeFfpPixel(pk.hash, pk);
    ctx.useStageInVertexFetch = stageIn;
    ctx.textures[0] = true;
    ctx.clipPlaneMask = 1u;
    ctx.vertexDecl.fvf =
        dxmt9::ffp::kFvfXyz | dxmt9::ffp::kFvfNormal | (1u << dxmt9::ffp::kFvfTexCountShift);
    ctx.vertexDecl.streams[0].stride = sizeof(LitV);
    if (stageIn) {
      const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(ctx.vertexDecl);
      ctx.vertexDescriptor =
          dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, sizeof(LitV), true, true).value();
    }

    dxmt9::state::FfpVsConsts ffpVs{};
    ffpVs.ffpWorldViewProj = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    ffpVs.ffpWorldView = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 2, 1}}};
    ffpVs.ffpNormalMatrix = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    ffpVs.materialDiffuse = {0.7f, 0.5f, 0.3f, 1.0f};
    ffpVs.materialSpecular = {0.8f, 0.8f, 0.8f, 1.0f};
    ffpVs.materialAmbient = {0.2f, 0.2f, 0.2f, 1.0f};
    ffpVs.globalAmbient = {0.3f, 0.3f, 0.3f, 1.0f};
    ffpVs.materialPower = {8.0f, 0.0f, 0.0f, 0.0f};
    ffpVs.lightDirection[0] = {0.2f, -0.3f, 0.9f, 0.0f};
    ffpVs.lightDiffuse[0] = {0.6f, 0.5f, 0.4f, 1.0f};
    ffpVs.lightSpecular[0] = {0.5f, 0.5f, 0.5f, 1.0f};
    ffpVs.lightPosition[1] = {0.5f, 0.5f, 1.0f, 10.0f};
    ffpVs.lightAttenuation[1] = {1.0f, 0.2f, 0.05f, 1.0f};
    ffpVs.lightDiffuse[1] = {0.3f, 0.7f, 0.2f, 1.0f};
    ffpVs.lightPosition[2] = {-0.5f, 0.0f, 0.5f, 10.0f};
    ffpVs.lightDirection[2] = {0.2f, 0.0f, 1.0f, 0.0f};
    ffpVs.lightAttenuation[2] = {1.0f, 0.1f, 0.02f, 2.0f};
    ffpVs.lightSpotCone[2] = {0.9f, 0.5f, 1.0f, 0.0f};
    ffpVs.lightDiffuse[2] = {0.2f, 0.3f, 0.9f, 1.0f};
    ffpVs.ffpTextureTransforms[0] = {
        {{0.8f, 0, 0, 0}, {0, 0.8f, 0, 0}, {0.1f, 0.1f, 1.2f, 0}, {0, 0, 0, 1}}};
    ffpVs.clipPlanes[0] = {1.0f, 0.0f, 0.0f, 0.5f};  // clips x < -0.5
    ffpVs.clipPlaneMask = 1u;

    dxmt9::state::FfpPsConsts ffpPs{};
    HostFsVolatile fsv{};
    runFfpPair(stageIn ? "ffp_lit_texgen_clip_stagein" : "ffp_lit_texgen_clip_rawpull", ctx, verts,
               sizeof(verts), 3u, ffpVs, ffpPs, fsv);
  }

  // Case 2b: Oblivion UI regression (R-VERIF-32.1) — COLORVERTEX=TRUE + D3DMCS_COLOR1/COLOR2
  // on a vertex layout WITHOUT COLOR0/COLOR1 MUST fall back to ffpVs.material* (alpha=0.0,
  // emissive RGB) rather than substituting default white vertexDiffuse (1,1,1,1).
  for (bool stageIn : {true, false}) {
    struct UiV {
      float pos[3];
      float uv[2];
    };
    const UiV verts[3] = {
        {{-1.f, -1.f, 0.2f}, {0.f, 0.f}},
        {{3.f, -1.f, 0.2f}, {2.f, 0.f}},
        {{-1.f, 3.f, 0.2f}, {0.f, 2.f}},
    };
    dxmt9::core::FfpVertexKey vk{};
    vk.hash = stageIn ? 0x1002au : 0x1002bu;
    vk.lightingEnabled = true;
    vk.colorVertexEnabled = true;
    vk.colorMaterialMode = {0u, 1u, 1u, 2u};  // emissive=MAT, ambient=C1, diffuse=C1, specular=C2
    vk.lightEnabled[0] = true;
    vk.lightType[0] = static_cast<u32>(dxmt9::core::LightType::Directional);

    dxmt9::core::FfpPixelKey pk{};
    pk.hash = 0x2002au;
    pk.stages[0].colorOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].colorArg1 = 0u;  // DIFFUSE
    pk.stages[0].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].alphaArg1 = 0u;  // DIFFUSE
    pk.stages[1].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Disable);

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = dxmt9::core::ShaderRef::makeFfpVertex(vk.hash, vk);
    ctx.pixelShader = dxmt9::core::ShaderRef::makeFfpPixel(pk.hash, pk);
    ctx.useStageInVertexFetch = stageIn;
    ctx.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | (1u << dxmt9::ffp::kFvfTexCountShift);
    ctx.vertexDecl.streams[0].stride = sizeof(UiV);
    if (stageIn) {
      const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(ctx.vertexDecl);
      ctx.vertexDescriptor =
          dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, sizeof(UiV), true, true).value();
    }

    dxmt9::state::FfpVsConsts ffpVs{};
    ffpVs.ffpWorldViewProj = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    ffpVs.ffpWorldView = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    ffpVs.ffpNormalMatrix = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    ffpVs.materialEmissive = {0.2f, 0.4f, 0.6f, 0.0f};
    ffpVs.materialAmbient = {0.0f, 0.0f, 0.0f, 0.0f};
    ffpVs.materialDiffuse = {0.1f, 0.2f, 0.3f, 0.0f};
    ffpVs.globalAmbient = {1.0f, 1.0f, 1.0f, 1.0f};
    ffpVs.lightAmbient[0] = {1.0f, 1.0f, 1.0f, 1.0f};
    ffpVs.lightDiffuse[0] = {1.0f, 1.0f, 1.0f, 1.0f};
    ffpVs.lightDirection[0] = {0.0f, 0.0f, 1.0f, 0.0f};

    dxmt9::state::FfpPsConsts ffpPs{};
    HostFsVolatile fsv{};
    const auto px = runFfpPair(
        stageIn ? "ffp_missing_color_fallback_stagein" : "ffp_missing_color_fallback_rawpull", ctx,
        verts, sizeof(verts), 3u, ffpVs, ffpPs, fsv);
    const size_t center = (8u * 16u + 8u) * 4u;
    // RGBA8 render target: R=0.2 (~51), G=0.4 (~102), B=0.6 (~153), A=0.0 (0).
    check(std::abs(static_cast<int>(px[center + 0]) - 51) <= 3 &&
              std::abs(static_cast<int>(px[center + 1]) - 102) <= 3 &&
              std::abs(static_cast<int>(px[center + 2]) - 153) <= 3 && px[center + 3] == 0u,
          "FFP missing COLOR0 must fall back to D3DMCS_MATERIAL (emissive RGB + "
          "materialDiffuse.a=0)");
  }

  // Case 3: Indexed 4-matrix Vertex Skinning (UBYTE4 blend indices) + BumpEnvMapLuminance 2-stage FFP PS.
  {
    struct SkinV {
      float pos[3];
      float bw[2];
      u8 bi[4];
      float uv[2];
    };
    const SkinV verts[3] = {
        {{-1.f, -1.f, 0.3f}, {0.6f, 0.4f}, {2, 1, 0, 0}, {0.1f, 0.1f}},
        {{3.f, -1.f, 0.3f}, {0.6f, 0.4f}, {2, 1, 0, 0}, {0.9f, 0.1f}},
        {{-1.f, 3.f, 0.3f}, {0.6f, 0.4f}, {2, 1, 0, 0}, {0.1f, 0.9f}},
    };
    dxmt9::core::FfpVertexKey vk{};
    vk.hash = 0x1004u;
    vk.vertexBlend = 1u;
    vk.indexedVertexBlend = true;

    dxmt9::core::FfpPixelKey pk{};
    pk.hash = 0x2004u;
    pk.stages[0].colorOp = 23u;  // D3DTOP_BUMPENVMAPLUMINANCE (perturbs stage 1)
    pk.stages[0].colorArg1 = 2u;
    pk.stages[0].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].alphaArg1 = 2u;
    pk.stages[1].colorOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[1].colorArg1 = 2u;
    pk.stages[1].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[1].alphaArg1 = 2u;
    pk.stages[2].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Disable);

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = dxmt9::core::ShaderRef::makeFfpVertex(vk.hash, vk);
    ctx.pixelShader = dxmt9::core::ShaderRef::makeFfpPixel(pk.hash, pk);
    ctx.useStageInVertexFetch = true;
    ctx.textures[0] = true;
    ctx.textures[1] = true;
    ctx.vertexDecl.elements = {
        {0u, offsetof(SkinV, pos), dxmt9::ffp::kD3DDeclTypeFloat3, 0u,
         dxmt9::ffp::kD3DDeclUsagePosition, 0u},
        {0u, offsetof(SkinV, bw), dxmt9::ffp::kD3DDeclTypeFloat2, 0u,
         dxmt9::ffp::kD3DDeclUsageBlendWeight, 0u},
        {0u, offsetof(SkinV, bi), dxmt9::ffp::kD3DDeclTypeUByte4, 0u,
         dxmt9::ffp::kD3DDeclUsageBlendIndices, 0u},
        {0u, offsetof(SkinV, uv), dxmt9::ffp::kD3DDeclTypeFloat2, 0u,
         dxmt9::ffp::kD3DDeclUsageTexcoord, 0u},
    };
    ctx.vertexDecl.streams[0].stride = sizeof(SkinV);
    const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(ctx.vertexDecl);
    ctx.vertexDescriptor =
        dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, sizeof(SkinV), true, true).value();

    dxmt9::state::FfpVsConsts ffpVs{};
    for (u32 m = 0u; m < 4u; ++m) {
      ffpVs.ffpBlendWorldViewProj[m] = {
          {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0.05f * m, 0, 0, 1}}};
      ffpVs.ffpBlendWorldView[m] = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 1, 1}}};
      ffpVs.ffpBlendNormalMatrix[m] = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    }
    dxmt9::state::FfpPsConsts ffpPs{};
    ffpPs.bumpEnvMat[0] = {0.25f, 0.0f, 0.0f, 0.25f};
    ffpPs.bumpEnvLum[0] = {0.8f, 0.2f};
    HostFsVolatile fsv{};
    runFfpPair("ffp_indexed_skinning_bumpenvlum", ctx, verts, sizeof(verts), 3u, ffpVs, ffpPs, fsv);
  }

  // Case 4: Point Sprite (`pointSpriteEnable` [[point_coord]]) + `pointScaleEnable` + Hybrid Bytecode VS + FFP PS.
  {
    struct PtV {
      float pos[3];
      u32 diff;
    };
    const PtV pt = {{0.0f, 0.0f, 0.5f}, 0xffffffffu};
    dxmt9::core::FfpVertexKey vk{};
    vk.hash = 0x1005u;
    vk.pointScaleEnable = true;
    dxmt9::core::FfpPixelKey pk{};
    pk.hash = 0x2005u;
    pk.pointSpriteEnable = true;
    pk.stages[0].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Modulate);
    pk.stages[0].colorArg1 = 2u;
    pk.stages[0].colorArg2 = 0u;
    pk.stages[0].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].alphaArg1 = 2u;

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = dxmt9::core::ShaderRef::makeFfpVertex(vk.hash, vk);
    ctx.pixelShader = dxmt9::core::ShaderRef::makeFfpPixel(pk.hash, pk);
    ctx.useStageInVertexFetch = true;
    ctx.textures[0] = true;
    ctx.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | dxmt9::ffp::kFvfDiffuse;
    ctx.vertexDecl.streams[0].stride = sizeof(PtV);
    const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(ctx.vertexDecl);
    ctx.vertexDescriptor =
        dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, sizeof(PtV), true, true).value();

    dxmt9::state::FfpVsConsts ffpVs{};
    ffpVs.ffpWorldViewProj = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    ffpVs.ffpWorldView = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 2, 1}}};
    ffpVs.pointSize = 12.0f;
    ffpVs.pointSizeMin = 2.0f;
    ffpVs.pointSizeMax = 16.0f;
    ffpVs.pointScaleA = 1.0f;
    ffpVs.pointScaleB = 0.25f;
    ffpVs.pointScaleC = 0.1f;
    dxmt9::state::FfpPsConsts ffpPs{};
    HostFsVolatile fsv{};
    runFfpPair("ffp_point_sprite_scale", ctx, &pt, sizeof(pt), 1u, ffpVs, ffpPs, fsv, 0u, 0u,
               MTLPrimitiveTypePoint);
  }

  // Case 5: FFP Row-Vector 2D Texture Translation (`D3DTS_TEXTURE0` M._31 = 0.5, D3DTTFF_COUNT2).
  // Verifies BOTH MSL and Direct AIR apply row-vector `coord * M` (not transposed `M * coord`).
  {
    struct UvV {
      float pos[3];
      float uv[2];
    };
    const UvV verts[3] = {
        {{-1.f, -1.f, 0.5f}, {0.25f, 0.25f}},
        {{3.f, -1.f, 0.5f}, {0.25f, 0.25f}},
        {{-1.f, 3.f, 0.5f}, {0.25f, 0.25f}},
    };
    MTLTextureDescriptor* qDesc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:2
                                                          height:2
                                                       mipmapped:NO];
    qDesc.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> lrTex = [dev newTextureWithDescriptor:qDesc];
    // Left column (u < 0.5) = RED, right column (u >= 0.5) = GREEN.
    const u8 lrBytes[2 * 2 * 4] = {
        255, 0, 0, 255, 0, 255, 0, 255, 255, 0, 0, 255, 0, 255, 0, 255,
    };
    [lrTex replaceRegion:MTLRegionMake2D(0, 0, 2, 2) mipmapLevel:0 withBytes:lrBytes bytesPerRow:8];

    dxmt9::core::FfpVertexKey vk{};
    vk.hash = 0x1006u;
    vk.texTransformFlags[0] = 2u;  // D3DTTFF_COUNT2
    dxmt9::core::FfpPixelKey pk{};
    pk.hash = 0x2006u;
    pk.stages[0].colorOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].colorArg1 = 2u;  // TEXTURE
    pk.stages[0].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].alphaArg1 = 2u;
    pk.stages[0].texTransformFlags = 2u;
    pk.stages[1].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Disable);

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = dxmt9::core::ShaderRef::makeFfpVertex(vk.hash, vk);
    ctx.pixelShader = dxmt9::core::ShaderRef::makeFfpPixel(pk.hash, pk);
    ctx.useStageInVertexFetch = true;
    ctx.textures[0] = true;
    ctx.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | (1u << dxmt9::ffp::kFvfTexCountShift);
    ctx.vertexDecl.streams[0].stride = sizeof(UvV);
    const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(ctx.vertexDecl);
    ctx.vertexDescriptor =
        dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, sizeof(UvV), true, true).value();

    dxmt9::state::FfpVsConsts ffpVs{};
    ffpVs.ffpWorldViewProj = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    ffpVs.ffpWorldView = ffpVs.ffpWorldViewProj;
    ffpVs.ffpNormalMatrix = ffpVs.ffpWorldViewProj;
    // D3D9 row-major 2D translation matrix: row 2 = (tx=0.5, ty=0.0, 1.0, 0.0).
    ffpVs.ffpTextureTransforms[0] = {
        {{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.5f, 0.f, 1.f, 0.f}, {0.f, 0.f, 0.f, 1.f}}};
    dxmt9::state::FfpPsConsts ffpPs{};
    HostFsVolatile fsv{};
    const auto px = runFfpPair("ffp_row_vector_tex_translation", ctx, verts, sizeof(verts), 3u,
                               ffpVs, ffpPs, fsv, 0u, 0u, MTLPrimitiveTypeTriangle, lrTex);
    const size_t mid = (8u * 16u + 8u) * 4u;
    check(px[mid + 0u] <= 15u && px[mid + 1u] >= 240u && px[mid + 2u] <= 15u,
          "FFP row-vector D3DTS_TEXTURE0 translation must shift UV from RED to GREEN (got rgba=" +
              std::to_string(px[mid + 0u]) + "," + std::to_string(px[mid + 1u]) + "," +
              std::to_string(px[mid + 2u]) + "," + std::to_string(px[mid + 3u]) + ")");
  }

  // Case 6: FFP EMBM (Stage 0 D3DTOP_BUMPENVMAP with signed RG8Snorm V8U8 + asymmetric BUMPENVMAT
  // perturbing Stage 1 MODULATE(TEXTURE, CURRENT)). Verifies stage direction, no -0.5 shift,
  // and `current` preservation (3DMark2001 SE EMBM & Dragothic ocean regression).
  {
    struct EmbV {
      float pos[3];
      float uv0[2];
      float uv1[2];
    };
    const EmbV verts[3] = {
        {{-1.f, -1.f, 0.5f}, {0.5f, 0.5f}, {0.25f, 0.25f}},
        {{3.f, -1.f, 0.5f}, {0.5f, 0.5f}, {0.25f, 0.25f}},
        {{-1.f, 3.f, 0.5f}, {0.5f, 0.5f}, {0.25f, 0.25f}},
    };
    MTLTextureDescriptor* bumpDesc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRG8Snorm
                                                           width:2
                                                          height:2
                                                       mipmapped:NO];
    bumpDesc.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> bumpTex = [dev newTextureWithDescriptor:bumpDesc];
    // Signed V8U8: du = +1.0 (127), dv = 0.0 (0).
    const int8_t bumpBytes[2 * 2 * 2] = {127, 0, 127, 0, 127, 0, 127, 0};
    [bumpTex replaceRegion:MTLRegionMake2D(0, 0, 2, 2)
               mipmapLevel:0
                 withBytes:bumpBytes
               bytesPerRow:4];

    MTLTextureDescriptor* envDesc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:2
                                                          height:2
                                                       mipmapped:NO];
    envDesc.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> envTex = [dev newTextureWithDescriptor:envDesc];
    // Top row (v < 0.5) = BLUE, bottom row (v >= 0.5) = YELLOW.
    const u8 envBytes[2 * 2 * 4] = {
        0, 0, 255, 255, 0, 0, 255, 255, 255, 255, 0, 255, 255, 255, 0, 255,
    };
    [envTex replaceRegion:MTLRegionMake2D(0, 0, 2, 2)
              mipmapLevel:0
                withBytes:envBytes
              bytesPerRow:8];

    dxmt9::core::FfpVertexKey vk{};
    vk.hash = 0x1007u;
    vk.texCoordGen[0] = 0u;
    vk.texCoordGen[1] = 1u;
    dxmt9::core::FfpPixelKey pk{};
    pk.hash = 0x2007u;
    pk.stages[0].colorOp = 22u;  // D3DTOP_BUMPENVMAP
    pk.stages[0].colorArg1 = 2u;
    pk.stages[0].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].alphaArg1 = 2u;
    pk.stages[1].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Modulate);
    pk.stages[1].colorArg1 = 2u;  // TEXTURE (perturbed envTex)
    pk.stages[1].colorArg2 = 1u;  // CURRENT (must remain white diffuse, not raw bumpTex!)
    pk.stages[1].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[1].alphaArg1 = 2u;
    pk.stages[2].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Disable);

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = dxmt9::core::ShaderRef::makeFfpVertex(vk.hash, vk);
    ctx.pixelShader = dxmt9::core::ShaderRef::makeFfpPixel(pk.hash, pk);
    ctx.useStageInVertexFetch = true;
    ctx.textures[0] = true;
    ctx.textures[1] = true;
    ctx.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | (2u << dxmt9::ffp::kFvfTexCountShift);
    ctx.vertexDecl.streams[0].stride = sizeof(EmbV);
    const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(ctx.vertexDecl);
    ctx.vertexDescriptor =
        dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, sizeof(EmbV), true, true).value();

    dxmt9::state::FfpVsConsts ffpVs{};
    ffpVs.ffpWorldViewProj = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    ffpVs.ffpWorldView = ffpVs.ffpWorldViewProj;
    ffpVs.ffpNormalMatrix = ffpVs.ffpWorldViewProj;
    dxmt9::state::FfpPsConsts ffpPs{};
    // Asymmetric matrix {M00=0, M01=0.5, M10=-0.5, M11=0}: with du=+1, dv=0 -> du'=0, dv'=+0.5.
    ffpPs.bumpEnvMat[0] = {0.0f, 0.5f, -0.5f, 0.0f};
    HostFsVolatile fsv{};
    const auto px =
        runFfpPair("ffp_embm_stage0_v8u8_asymmetric", ctx, verts, sizeof(verts), 3u, ffpVs, ffpPs,
                   fsv, 0u, 0u, MTLPrimitiveTypeTriangle, bumpTex, envTex);
    const size_t mid = (8u * 16u + 8u) * 4u;
    check(px[mid + 0u] >= 240u && px[mid + 1u] >= 240u && px[mid + 2u] <= 15u,
          "FFP Stage-0 EMBM with V8U8 must perturb Stage-1 UV from BLUE to YELLOW and preserve "
          "CURRENT");
  }

  // Case 7: FFP CubeMap sampling (`TextureType::Cube` + `CAMERASPACEREFLECTIONVECTOR`).
  // Verifies BOTH MSL (`texturecube<float>`) and Direct AIR sample the exact reflected cube face.
  {
    struct CubeV {
      float pos[3];
      float norm[3];
    };
    const CubeV verts[3] = {
        {{-1.f, -1.f, 0.5f}, {0.f, 0.f, -1.f}},
        {{3.f, -1.f, 0.5f}, {0.f, 0.f, -1.f}},
        {{-1.f, 3.f, 0.5f}, {0.f, 0.f, -1.f}},
    };
    MTLTextureDescriptor* cubeDesc =
        [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                              size:2
                                                         mipmapped:NO];
    cubeDesc.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> cubeTex = [dev newTextureWithDescriptor:cubeDesc];
    // Face 4 (+Z) = CYAN, Face 5 (-Z) = MAGENTA, other faces = BLACK.
    const u8 faceColors[6][4] = {
        {0, 0, 0, 255}, {0, 0, 0, 255},     {0, 0, 0, 255},
        {0, 0, 0, 255}, {0, 255, 255, 255}, {255, 0, 255, 255},
    };
    for (NSUInteger f = 0; f < 6; ++f) {
      u8 sliceBytes[2 * 2 * 4];
      for (int p = 0; p < 4; ++p) {
        std::memcpy(&sliceBytes[p * 4], faceColors[f], 4);
      }
      [cubeTex replaceRegion:MTLRegionMake2D(0, 0, 2, 2)
                 mipmapLevel:0
                       slice:f
                   withBytes:sliceBytes
                 bytesPerRow:8
               bytesPerImage:16];
    }

    dxmt9::core::FfpVertexKey vk{};
    vk.hash = 0x1008u;
    vk.localViewer = false;
    vk.texCoordGen[0] = 0x00030000u;  // D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR
    dxmt9::core::FfpPixelKey pk{};
    pk.hash = 0x2008u;
    pk.stages[0].colorOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].colorArg1 = 2u;
    pk.stages[0].alphaOp = static_cast<u32>(dxmt9::core::TextureOp::SelectArg1);
    pk.stages[0].alphaArg1 = 2u;
    pk.stages[0].texType = static_cast<u32>(dxmt9::core::TextureType::Cube);
    pk.stages[1].colorOp = static_cast<u32>(dxmt9::core::TextureOp::Disable);

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = dxmt9::core::ShaderRef::makeFfpVertex(vk.hash, vk);
    ctx.pixelShader = dxmt9::core::ShaderRef::makeFfpPixel(pk.hash, pk);
    ctx.useStageInVertexFetch = true;
    ctx.textures[0] = true;
    ctx.textureTypes[0] = dxmt9::core::TextureType::Cube;
    ctx.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | dxmt9::ffp::kFvfNormal;
    ctx.vertexDecl.streams[0].stride = sizeof(CubeV);
    const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(ctx.vertexDecl);
    ctx.vertexDescriptor =
        dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, sizeof(CubeV), true, true).value();

    dxmt9::state::FfpVsConsts ffpVs{};
    ffpVs.ffpWorldViewProj = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    // Place camera-space vertices at z = +2 (in front of left-handed D3D9 camera).
    ffpVs.ffpWorldView = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 2, 1}}};
    ffpVs.ffpNormalMatrix = ffpVs.ffpWorldViewProj;
    dxmt9::state::FfpPsConsts ffpPs{};
    HostFsVolatile fsv{};
    const auto px = runFfpPair("ffp_cubemap_camera_space_reflection", ctx, verts, sizeof(verts), 3u,
                               ffpVs, ffpPs, fsv, 0u, 0u, MTLPrimitiveTypeTriangle, cubeTex);
    const size_t mid = (8u * 16u + 8u) * 4u;
    // Incident ray I = (0,0,+1), N = (0,0,-1) -> R = reflect(I, N) = (0,0,-1) -> -Z face (MAGENTA).
    check(px[mid + 0u] >= 240u && px[mid + 1u] <= 15u && px[mid + 2u] >= 240u,
          "FFP CubeMap CAMERASPACEREFLECTIONVECTOR must sample -Z face (MAGENTA)");
  }

  std::cout << "  FFP Direct AIR vs FFP MSL Differential GPU Oracle (TSS, Lighting, Skinning, "
               "TexGen, BumpEnv, RowVecTexTransform, CubeMap, PointSprite): PASS\n";
}

void testSm30Texcoord8AndSampler11LodBiasDualBackendGpuParity(id<MTLDevice> dev,
                                                              id<MTLCommandQueue> q) {
  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};

  // 1. SM3.0 TEXCOORD8 centroid varying parity (SFIV VsBgShader #43 -> PsBgShader #55 pattern).
  {
    const std::vector<u32> vsWords{
        makeVersionToken(true, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 8u),
        makeDst(kD3DSPR_TEXCRDOUT, 7u, 0x1u),
        makeInst(kD3DSIO_DEF, 5u),
        makeDst(kD3DSPR_CONST, 0u),
        0x3f400000u,
        0u,
        0u,
        0x3f800000u,  // 0.75, 0, 0, 1
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEXCRDOUT, 7u, 0x1u),
        makeSrc(kD3DSPR_CONST, 0u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    const std::vector<u32> psWords{
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 8u),
        makeDst(kD3DSPR_INPUT, 6u, 0x1u) | (0x4u << 20),  // TEXCOORD8 centroid -> v6.x
        makeInst(kD3DSIO_DEF, 5u),
        makeDst(kD3DSPR_CONST, 0u),
        0u,
        0x3e800000u,
        0x3f000000u,
        0x3f800000u,  // 0, 0.25, 0.5, 1.0
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEMP, 0u, 0x1u),
        makeSrc(kD3DSPR_INPUT, 6u, 0x00u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_END, 0u),
    };

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = makeShaderRef(0x5f100001u, vsWords);
    ctx.pixelShader = makeShaderRef(0x5f100002u, psWords);
    ctx.useStageInVertexFetch = true;
    ctx.vertexDecl.elements = {{0u, 0u, 3u, 0u, 0u, 0u}};
    ctx.vertexDecl.streams[0].stride = sizeof(Vertex);
    ctx.vertexDescriptor.attributes[0] = dxmt9::shaders::VertexAttributeDesc{
        0u, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, 0u};
    ctx.vertexDescriptor.attributeCount = 1u;
    ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
        1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};
    ctx.vertexDescriptor.layoutCount = 1u;
    ctx.vsOutLayout =
        dxmt9::translator::collectTranslatedFragmentVaryingLiveness(ctx.pixelShader, ctx);

    const Vertex tri[3] = {
        {{-1.0f, -1.0f, 0.5f, 1.0f}, {}, {}},
        {{3.0f, -1.0f, 0.5f, 1.0f}, {}, {}},
        {{-1.0f, 3.0f, 0.5f, 1.0f}, {}, {}},
    };
    id<MTLBuffer> vb = [dev newBufferWithBytes:tri
                                        length:sizeof(tri)
                                       options:MTLResourceStorageModeShared];
    HostProgVsFixup ffpVs{};
    HostFfpPsConsts ffpPs{};
    HostDrawVolatile dv{};
    HostFsVolatile fsv{};

    dxmt9::pipeline::Cache cache{};
    dxmt9::pipeline::ShaderVariantKey keyMsl{};
    keyMsl.hash = 0x5f100101u;
    keyMsl.useStageInVertexFetch = true;
    keyMsl.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);
    keyMsl.vsOutLayoutKey = dxmt9::shaders::vsoutLayoutKey(ctx.vsOutLayout);
    keyMsl.airBackend = false;

    dxmt9::pipeline::ShaderVariantKey keyAir = keyMsl;
    keyAir.hash = 0x5f100102u;
    keyAir.airBackend = true;

    auto mslH = cache.getOrBuildDrawPipeline(mtlDev, keyMsl, ctx, nullptr).get();
    auto airH = cache.getOrBuildDrawPipeline(mtlDev, keyAir, ctx, nullptr).get();
    check(bool(mslH) && bool(airH), "TEXCOORD8 PSO build failed");

    auto runDraw = [&](dxmt9::metal_base::MtlRenderPipelineHandle psoH) {
      id<MTLRenderPipelineState> pso =
          (__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(psoH.handle);
      id<MTLTexture> rt = makeColorTarget(dev, MTLPixelFormatRGBA8Unorm);
      MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.colorAttachments[0].texture = rt;
      rp.colorAttachments[0].loadAction = MTLLoadActionClear;
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLCommandBuffer> cb = [q commandBuffer];
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
      [enc setRenderPipelineState:pso];
      [enc setVertexBuffer:vb offset:0 atIndex:1];
      [enc setVertexBytes:&ffpVs length:sizeof(ffpVs) atIndex:3];
      [enc setVertexBytes:&dv length:sizeof(dv) atIndex:5];
      [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:3];
      [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      std::array<u8, 4> px{};
      [rt getBytes:px.data()
          bytesPerRow:kRtSize * 4
           fromRegion:MTLRegionMake2D(8, 8, 1, 1)
          mipmapLevel:0];
      return px;
    };

    const auto mslPx = runDraw(mslH);
    const auto airPx = runDraw(airH);
    check(std::abs(static_cast<int>(mslPx[0]) - 191) <= 2 &&
              std::abs(static_cast<int>(mslPx[1]) - 64) <= 2 &&
              std::abs(static_cast<int>(mslPx[2]) - 128) <= 2,
          "MSL TEXCOORD8 rendered unexpected color: R=" + std::to_string(mslPx[0]));
    check(mslPx == airPx, "MSL vs AIR TEXCOORD8 GPU parity mismatch");
  }

  // 2. Fragment sampler s11 with D3DSAMP_MIPMAPLODBIAS parity (MSL vs Direct AIR).
  {
    const std::vector<u32> vsWords{
        makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 1u), makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeSrc(kD3DSPR_INPUT, 1u),     makeInst(kD3DSIO_END, 0u),
    };
    const std::vector<u32> psWords{
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u, 0x3u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 2u),
        makeDst(kD3DSPR_SAMPLER, 11u),
        makeInst(kD3DSIO_TEX, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 11u),
        makeInst(kD3DSIO_END, 0u),
    };

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vertexShader = makeShaderRef(0x5f100011u, vsWords);
    ctx.pixelShader = makeShaderRef(0x5f100012u, psWords);
    ctx.useStageInVertexFetch = true;
    ctx.samplerLodBias = true;
    ctx.textures[11] = true;
    ctx.vertexDecl.elements = {
        {0u, offsetof(Vertex, pos), 3u, 0u, 0u, 0u},
        {0u, offsetof(Vertex, uv), 3u, 0u, 5u, 0u},
    };
    ctx.vertexDecl.streams[0].stride = sizeof(Vertex);
    ctx.vertexDescriptor.attributes[0] = dxmt9::shaders::VertexAttributeDesc{
        0u, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, offsetof(Vertex, pos)};
    ctx.vertexDescriptor.attributes[1] = dxmt9::shaders::VertexAttributeDesc{
        1u, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, offsetof(Vertex, uv)};
    ctx.vertexDescriptor.attributeCount = 2u;
    ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
        1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};
    ctx.vertexDescriptor.layoutCount = 1u;

    const Vertex tri[3] = {
        {{-1.0f, 1.0f, 0.5f, 1.0f}, {}, {0.0f, 0.0f, 0.0f, 1.0f}},
        {{3.0f, 1.0f, 0.5f, 1.0f}, {}, {4.0f, 0.0f, 0.0f, 1.0f}},
        {{-1.0f, -3.0f, 0.5f, 1.0f}, {}, {0.0f, 4.0f, 0.0f, 1.0f}},
    };
    id<MTLBuffer> vb = [dev newBufferWithBytes:tri
                                        length:sizeof(tri)
                                       options:MTLResourceStorageModeShared];
    id<MTLTexture> mipTex = makeMipTest2DTexture(dev);
    MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new];
    sd.minFilter = MTLSamplerMinMagFilterNearest;
    sd.magFilter = MTLSamplerMinMagFilterNearest;
    sd.mipFilter = MTLSamplerMipFilterNearest;
    sd.supportArgumentBuffers = YES;
    id<MTLSamplerState> samp = [dev newSamplerStateWithDescriptor:sd];

    HostProgVsFixup ffpVs{};
    HostFfpPsConsts ffpPs{};
    HostDrawVolatile dv{};
    HostFsVolatile fsv{};
    dxmt9::state::SamplerLodBias bias{};

    dxmt9::pipeline::Cache cache{};
    dxmt9::pipeline::ShaderVariantKey keyMsl{};
    keyMsl.hash = 0x5f100201u;
    keyMsl.useStageInVertexFetch = true;
    keyMsl.textured = true;
    keyMsl.textureMask = 1u << 11u;
    keyMsl.samplerLodBias = true;
    keyMsl.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);
    keyMsl.vsOutLayoutKey = dxmt9::shaders::vsoutLayoutKey(ctx.vsOutLayout);
    keyMsl.airBackend = false;

    dxmt9::pipeline::ShaderVariantKey keyAir = keyMsl;
    keyAir.hash = 0x5f100202u;
    keyAir.airBackend = true;

    auto mslH = cache.getOrBuildDrawPipeline(mtlDev, keyMsl, ctx, nullptr).get();
    auto airH = cache.getOrBuildDrawPipeline(mtlDev, keyAir, ctx, nullptr).get();
    check(bool(mslH) && bool(airH), "Sampler s11 SamplerLodBias PSO build failed");

    auto runDraw = [&](dxmt9::metal_base::MtlRenderPipelineHandle psoH) {
      id<MTLRenderPipelineState> pso =
          (__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(psoH.handle);
      id<MTLTexture> rt = makeColorTarget(dev, MTLPixelFormatRGBA8Unorm);
      MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.colorAttachments[0].texture = rt;
      rp.colorAttachments[0].loadAction = MTLLoadActionClear;
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLCommandBuffer> cb = [q commandBuffer];
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
      [enc setRenderPipelineState:pso];
      [enc setVertexBuffer:vb offset:0 atIndex:1];
      [enc setVertexBytes:&ffpVs length:sizeof(ffpVs) atIndex:3];
      [enc setVertexBytes:&dv length:sizeof(dv) atIndex:5];
      [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:3];
      [enc setFragmentBytes:&bias length:sizeof(bias) atIndex:4];
      [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
      [enc setFragmentTexture:mipTex atIndex:11];
      [enc setFragmentSamplerState:samp atIndex:11];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [enc endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      std::array<u8, 4> px{};
      [rt getBytes:px.data()
          bytesPerRow:kRtSize * 4
           fromRegion:MTLRegionMake2D(2, 2, 1, 1)
          mipmapLevel:0];
      return px;
    };

    const auto mslZero = runDraw(mslH);
    const auto airZero = runDraw(airH);
    check(mslZero[0] == 240u && mslZero == airZero, "s11 with bias=0 must sample mip0 quadrant");

    bias.bias[11] = 2.0f;
    const auto mslPx = runDraw(mslH);
    const auto airPx = runDraw(airH);
    // makeMipTest2DTexture: lvl 2 (mipColors[1] = 0xff2020e0u) -> (224, 32, 32, 255).
    check(mslPx[0] == 224u && mslPx[1] == 32u && mslPx[2] == 32u,
          "s11 bias=+2.0 must select mip2 red (got R=" + std::to_string(mslPx[0]) +
              " G=" + std::to_string(mslPx[1]) + " B=" + std::to_string(mslPx[2]) + ")");
    check(mslPx == airPx, "MSL vs AIR s11 SamplerLodBias GPU parity mismatch");
  }

  std::cout << "  SM3.0 TEXCOORD8 & Sampler s11 LOD Bias Direct AIR vs MSL GPU Oracle: PASS\n";
}

void testFlatConstRelativeDefOverlayDualBackendGpuParity(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  // Regression for UE3/SpeedTree VS shaders that index a `def c17..c20` table via
  // `c17[a0.x]` on the flat `VsConsts` buffer path (`!usesVsBankedFloat`). Both MSL
  // and Direct AIR must overlay `def` constants onto dynamic loads rather than reading
  // poison/uninitialized data from `vsFloatConst[17..20]`.
  const auto fbits = [](float v) -> u32 { return std::bit_cast<u32>(v); };
  const std::vector<u32> vsWords{
      makeVersionToken(true, 3u, 0u),
      makeInst(kD3DSIO_DEF, 5u),
      makeDst(kD3DSPR_CONST, 17u),
      fbits(0.25f),
      fbits(0.75f),
      fbits(0.50f),
      fbits(1.0f),
      makeInst(kD3DSIO_DEF, 5u),
      makeDst(kD3DSPR_CONST, 18u),
      fbits(0.80f),
      fbits(0.20f),
      fbits(0.40f),
      fbits(1.0f),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOVA, 2u),
      makeDst(kD3DSPR_ADDR, 0u, 0x1u),
      makeSrc(kD3DSPR_INPUT, 1u, 0x00u),
      makeInst(kD3DSIO_MOV, 3u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_CONST, 17u, 0xe4u, 0u, true),
      makeSrc(kD3DSPR_ADDR, 0u, 0x00u),
      makeInst(kD3DSIO_END, 0u),
  };
  const std::vector<u32> psWords{
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_END, 0u),
  };

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0x5f200001u, vsWords);
  ctx.pixelShader = makeShaderRef(0x5f200002u, psWords);
  ctx.useStageInVertexFetch = true;
  ctx.vsOutLayout.color = true;
  ctx.vertexDecl.elements = {
      {0u, offsetof(Vertex, pos), 3u, 0u, 0u, 0u},
      {0u, offsetof(Vertex, color), 3u, 0u, 10u, 0u},
  };
  ctx.vertexDecl.streams[0].stride = sizeof(Vertex);
  ctx.vertexDescriptor.attributes[0] = dxmt9::shaders::VertexAttributeDesc{
      0u, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, offsetof(Vertex, pos)};
  ctx.vertexDescriptor.attributes[1] = dxmt9::shaders::VertexAttributeDesc{
      1u, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, offsetof(Vertex, color)};
  ctx.vertexDescriptor.attributeCount = 2u;
  ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
      1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};
  ctx.vertexDescriptor.layoutCount = 1u;

  // v1.x = 1.0f selects c17[1] == def c18 == (0.80, 0.20, 0.40, 1.0).
  const Vertex tri[3] = {
      {{-1.0f, 1.0f, 0.5f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {}},
      {{3.0f, 1.0f, 0.5f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {}},
      {{-1.0f, -3.0f, 0.5f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {}},
  };
  id<MTLBuffer> vb = [dev newBufferWithBytes:tri
                                      length:sizeof(tri)
                                     options:MTLResourceStorageModeShared];
  // Poison flat VsConsts buffer slots [17..18] so reading flat memory instead of
  // `def` constants fails loudly.
  std::vector<float> flatVs(256u * 4u + 64u, 0.05f);
  id<MTLBuffer> vsBuf = [dev newBufferWithBytes:flatVs.data()
                                         length:flatVs.size() * sizeof(float)
                                        options:MTLResourceStorageModeShared];
  HostProgVsFixup ffpVs{};
  HostFfpPsConsts ffpPs{};
  HostDrawVolatile dv{};
  HostFsVolatile fsv{};

  dxmt9::metal_base::MtlDeviceRef mtlDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};
  dxmt9::pipeline::Cache cache{};
  dxmt9::pipeline::ShaderVariantKey keyMsl{};
  keyMsl.hash = 0x5f200101u;
  keyMsl.useStageInVertexFetch = true;
  keyMsl.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);
  keyMsl.vsOutLayoutKey = dxmt9::shaders::vsoutLayoutKey(ctx.vsOutLayout);
  keyMsl.airBackend = false;

  dxmt9::pipeline::ShaderVariantKey keyAir = keyMsl;
  keyAir.hash = 0x5f200102u;
  keyAir.airBackend = true;

  auto mslH = cache.getOrBuildDrawPipeline(mtlDev, keyMsl, ctx, nullptr).get();
  auto airH = cache.getOrBuildDrawPipeline(mtlDev, keyAir, ctx, nullptr).get();
  check(bool(mslH) && bool(airH), "flat relative def overlay PSO build failed");

  auto runDraw = [&](dxmt9::metal_base::MtlRenderPipelineHandle psoH) {
    id<MTLRenderPipelineState> pso =
        (__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(psoH.handle);
    id<MTLTexture> rt = makeColorTarget(dev, MTLPixelFormatRGBA8Unorm);
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = rt;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vsBuf offset:0 atIndex:0];
    [enc setVertexBuffer:vb offset:0 atIndex:1];
    [enc setVertexBytes:&ffpVs length:sizeof(ffpVs) atIndex:3];
    [enc setVertexBytes:&dv length:sizeof(dv) atIndex:5];
    [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:3];
    [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    std::array<u8, 4> px{};
    [rt getBytes:px.data()
        bytesPerRow:kRtSize * 4
         fromRegion:MTLRegionMake2D(2, 2, 1, 1)
        mipmapLevel:0];
    return px;
  };

  const auto mslPx = runDraw(mslH);
  const auto airPx = runDraw(airH);
  check(mslPx[0] >= 202u && mslPx[0] <= 206u && mslPx[1] >= 49u && mslPx[1] <= 53u &&
            mslPx[2] >= 100u && mslPx[2] <= 104u,
        "MSL flat relative def overlay rendered wrong color");
  check(mslPx == airPx, "Direct AIR vs MSL flat relative def overlay GPU parity mismatch");
  std::cout << "  Flat-Buffer Relative `def` Constant Overlay Direct AIR vs MSL GPU Oracle: PASS\n";
}

void testSm30ExtraVaryingColor2AndTangentDualBackendGpuParity(id<MTLDevice> dev,
                                                              id<MTLCommandQueue> q) {
  // Regression for UE3 (The Last Remnant Scene 1) where FVertexFactoryInterpolants
  // passes vertex color on COLOR2 alongside COLOR0/COLOR1 (and other SM3.0 engines
  // pass TANGENT0/NORMAL0). Both MSL and Direct AIR must route COLOR1, COLOR2, and
  // TANGENT0 without clobbering or zero-substituting COLOR2.
  const auto fbits = [](float v) -> u32 { return std::bit_cast<u32>(v); };
  const std::vector<u32> vsWords{
      makeVersionToken(true, 3u, 0u),
      // c0 = COLOR0 (0.0, 0.0, 0.0, 1.0)
      makeInst(kD3DSIO_DEF, 5u),
      makeDst(kD3DSPR_CONST, 0u),
      fbits(0.0f),
      fbits(0.0f),
      fbits(0.0f),
      fbits(1.0f),
      // c1 = COLOR1 (0.20, 0.0, 0.0, 1.0)
      makeInst(kD3DSIO_DEF, 5u),
      makeDst(kD3DSPR_CONST, 1u),
      fbits(0.20f),
      fbits(0.0f),
      fbits(0.0f),
      fbits(1.0f),
      // c2 = COLOR2 (0.40, 0.60, 0.0, 1.0)
      makeInst(kD3DSIO_DEF, 5u),
      makeDst(kD3DSPR_CONST, 2u),
      fbits(0.40f),
      fbits(0.60f),
      fbits(0.0f),
      fbits(1.0f),
      // c3 = TANGENT0 (0.0, 0.20, 0.80, 1.0)
      makeInst(kD3DSIO_DEF, 5u),
      makeDst(kD3DSPR_CONST, 3u),
      fbits(0.0f),
      fbits(0.20f),
      fbits(0.80f),
      fbits(1.0f),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 1u),
      makeDst(kD3DSPR_TEXCRDOUT, 2u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 3u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(6u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 4u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_CONST, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 2u),
      makeSrc(kD3DSPR_CONST, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 3u),
      makeSrc(kD3DSPR_CONST, 2u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 4u),
      makeSrc(kD3DSPR_CONST, 3u),
      makeInst(kD3DSIO_END, 0u),
  };
  // PS outputs COLOR1 + COLOR2 + TANGENT0 = (0.60, 0.80, 0.80, 1.0) -> (153, 204, 204, 255).
  const std::vector<u32> psWords{
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u),  makeDcl(10u, 1u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u),  makeDcl(10u, 2u),
      makeDst(kD3DSPR_INPUT, 1u),      makeInst(kD3DSIO_DCL, 2u),  makeDcl(6u, 0u),
      makeDst(kD3DSPR_INPUT, 2u),      makeInst(kD3DSIO_ADD, 3u),  makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),      makeSrc(kD3DSPR_INPUT, 1u), makeInst(kD3DSIO_ADD, 3u),
      makeDst(kD3DSPR_COLOROUT, 0u),   makeSrc(kD3DSPR_TEMP, 0u),  makeSrc(kD3DSPR_INPUT, 2u),
      makeInst(kD3DSIO_END, 0u),
  };

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0x5f300001u, vsWords);
  ctx.pixelShader = makeShaderRef(0x5f300002u, psWords);
  ctx.useStageInVertexFetch = true;
  ctx.vertexDecl.elements = {{0u, 0u, 3u, 0u, 0u, 0u}};
  ctx.vertexDecl.streams[0].stride = 16u;
  ctx.vertexDescriptor.attributes[0] = dxmt9::shaders::VertexAttributeDesc{
      0u, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, 0u};
  ctx.vertexDescriptor.attributeCount = 1u;
  ctx.vertexDescriptor.layouts[0] =
      dxmt9::shaders::VertexBufferLayoutDesc{1u, dxmt9::shaders::kVertexStepPerVertex, 16u, 1u};
  ctx.vertexDescriptor.layoutCount = 1u;
  ctx.vsOutLayout = dxmt9::drawshader::resolveVSOutLayoutForShaderPair(ctx);
  check(ctx.vsOutLayout.secondaryColor && ctx.vsOutLayout.extraVaryingCount == 2u,
        "COLOR1 + COLOR2 + TANGENT0 must populate secondaryColor + 2 extra varyings");

  const float verts[3][4] = {
      {-1.0f, 1.0f, 0.5f, 1.0f},
      {3.0f, 1.0f, 0.5f, 1.0f},
      {-1.0f, -3.0f, 0.5f, 1.0f},
  };
  id<MTLBuffer> vb = [dev newBufferWithBytes:verts
                                      length:sizeof(verts)
                                     options:MTLResourceStorageModeShared];
  HostProgVsFixup ffpVs{};
  HostFfpPsConsts ffpPs{};
  HostDrawVolatile dv{};
  HostFsVolatile fsv{};

  dxmt9::metal_base::MtlDeviceRef mtlDev{
      static_cast<obj_handle_t>(reinterpret_cast<std::uintptr_t>((__bridge void*)dev))};
  dxmt9::pipeline::Cache cache{};
  dxmt9::pipeline::ShaderVariantKey keyMsl{};
  keyMsl.hash = 0x5f300101u;
  keyMsl.useStageInVertexFetch = true;
  keyMsl.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);
  keyMsl.vsOutLayoutKey = dxmt9::shaders::vsoutLayoutKey(ctx.vsOutLayout);
  keyMsl.airBackend = false;

  dxmt9::pipeline::ShaderVariantKey keyAir = keyMsl;
  keyAir.hash = 0x5f300102u;
  keyAir.airBackend = true;

  auto mslH = cache.getOrBuildDrawPipeline(mtlDev, keyMsl, ctx, nullptr).get();
  auto airH = cache.getOrBuildDrawPipeline(mtlDev, keyAir, ctx, nullptr).get();
  check(bool(mslH) && bool(airH), "SM3.0 COLOR2+TANGENT0 PSO build failed");

  auto runDraw = [&](dxmt9::metal_base::MtlRenderPipelineHandle psoH) {
    id<MTLRenderPipelineState> pso =
        (__bridge id<MTLRenderPipelineState>)reinterpret_cast<void*>(psoH.handle);
    id<MTLTexture> rt = makeColorTarget(dev, MTLPixelFormatRGBA8Unorm);
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = rt;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:pso];
    [enc setVertexBuffer:vb offset:0 atIndex:1];
    [enc setVertexBytes:&ffpVs length:sizeof(ffpVs) atIndex:3];
    [enc setVertexBytes:&dv length:sizeof(dv) atIndex:5];
    [enc setFragmentBytes:&ffpPs length:sizeof(ffpPs) atIndex:3];
    [enc setFragmentBytes:&fsv length:sizeof(fsv) atIndex:5];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    std::array<u8, 4> px{};
    [rt getBytes:px.data()
        bytesPerRow:kRtSize * 4
         fromRegion:MTLRegionMake2D(2, 2, 1, 1)
        mipmapLevel:0];
    return px;
  };

  const auto mslPx = runDraw(mslH);
  const auto airPx = runDraw(airH);
  check(
      mslPx[0] >= 151u && mslPx[0] <= 155u && mslPx[1] >= 202u && mslPx[1] <= 206u &&
          mslPx[2] >= 202u && mslPx[2] <= 206u,
      "SM3.0 COLOR1+COLOR2+TANGENT0 MSL GPU readback mismatch (got R=" + std::to_string(mslPx[0]) +
          " G=" + std::to_string(mslPx[1]) + " B=" + std::to_string(mslPx[2]) + ")");
  check(mslPx == airPx, "SM3.0 COLOR1+COLOR2+TANGENT0 Direct AIR vs MSL GPU parity mismatch");
  std::cout << "  SM3.0 COLOR2 & TANGENT0 Extra Varyings Direct AIR vs MSL GPU Oracle: PASS\n";
}

void testHalfColorOutputMaskClampedR31() {
  // R31 regression: `halfColorOutputMask` must be clamped to `(1u << colorOutputCount) - 1u`.
  for (u32 rtCount = 1u; rtCount <= 4u; ++rtCount) {
    std::vector<u32> psWords = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(10u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
    };
    for (u32 r = 0u; r < rtCount; ++r) {
      psWords.push_back(makeInst(kD3DSIO_MOV, 2u));
      psWords.push_back(makeDst(kD3DSPR_COLOROUT, r));
      psWords.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    }
    psWords.push_back(makeInst(kD3DSIO_END, 0u));

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.pixelShader = makeShaderRef(0x931000u + rtCount, psWords);
    ctx.halfColorOutputMask = 0x0fu;
    const auto psDec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
    IrModule fsIr = lowerD3dbcToSsaIr(psDec);
    optimizeSsaIr(fsIr);
    lowerRuntimeAbi(fsIr, &psDec, ctx);
    const u8 expectedMask = static_cast<u8>((1u << rtCount) - 1u);
    check(fsIr.abiContract.has_value(), "R31 missing abiContract");
    check(fsIr.abiContract->colorOutputCount == rtCount,
          "R31 unexpected colorOutputCount=" + std::to_string(fsIr.abiContract->colorOutputCount));
    check(fsIr.abiContract->halfColorOutputMask == expectedMask,
          "R31 halfColorOutputMask not clamped for colorOutputCount=" + std::to_string(rtCount) +
              " got=" + std::to_string(fsIr.abiContract->halfColorOutputMask));
  }
  std::cout << "  R31 halfColorOutputMask Clamping: PASS\n";
}

void testPpFp16AllAluOpsAndCacheKey(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  const auto vsWords = makeStandardVs();
  std::vector<u32> psWords = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),      makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 2u),
      makeDst(kD3DSPR_SAMPLER, 0u),    makeInst(kD3DSIO_END, 0u),
  };
  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0xf1610001u, vsWords);
  ctx.pixelShader = makeShaderRef(0xf1610002u, psWords);
  ctx.useStageInVertexFetch = true;
  ctx.textures[0] = true;
  ctx.halfSampleSafeMask = 1u;
  ctx.halfColorOutputMask = 1u;
  ctx.enablePartialPrecisionFp16 = true;
  ctx.vsOutLayout.color = true;
  ctx.vsOutLayout.texcoordMask = 1u;
  ctx.vertexDecl.elements = {
      {0u, 0u, 3u, 0u, 0u, 0u},
      {0u, 16u, 3u, 0u, 10u, 0u},
      {0u, 32u, 3u, 0u, 5u, 0u},
  };
  ctx.vertexDescriptor.attributeCount = 3u;
  for (u8 i = 0u; i < 3u; ++i) {
    ctx.vertexDescriptor.attributes[i] = dxmt9::shaders::VertexAttributeDesc{
        i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, static_cast<u16>(i * 16u)};
  }
  ctx.vertexDescriptor.layoutCount = 1u;
  ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
      1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};

  auto vsDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
  auto psDec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  optimizeSsaIr(vsIr);
  lowerRuntimeAbi(vsIr, &vsDec, ctx);

  // Build a synthetic runtime-ABI-lowered PS exercising every FP16-safe ALU op.
  IrModule psIr = lowerD3dbcToSsaIr(psDec);
  optimizeSsaIr(psIr);
  lowerRuntimeAbi(psIr, &psDec, ctx);
  psIr.abiContract->usedSamplerMask |= 1u;
  psIr.abiContract->halfSampleSafeMask |= 1u;
  if (psIr.samplers.empty()) {
    psIr.samplers.push_back(SamplerDecl{SamplerId{0u}, 0u, dxmt9::core::TextureType::TwoD});
  }
  psIr.instructions.clear();
  psIr.blocks.resize(1u);
  psIr.blocks[0].id = BlockId{0u};
  psIr.blocks[0].label = "entry";
  psIr.blocks[0].instIndices.clear();
  psIr.blocks[0].terminator = Return{};
  auto emitP = [&](ValueType ty, InstPayload p, PrecisionHint ph = PrecisionHint::Partial) {
    const u32 id = static_cast<u32>(psIr.instructions.size());
    IrInstruction inst{};
    inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
    inst.type = ty;
    inst.precision = ph;
    inst.payload = std::move(p);
    psIr.instructions.push_back(std::move(inst));
    psIr.blocks[0].instIndices.push_back(id);
    return ValueId{id};
  };
  const ValueId colIn = emitP(ValueType::f32Ty(4u), LoadInput{InputId{0u}}, PrecisionHint::Full);
  const ValueId uvIn = emitP(ValueType::f32Ty(4u), LoadInput{InputId{1u}}, PrecisionHint::Full);
  const ValueId kA =
      emitP(ValueType::f32Ty(4u), ConstFloat4{{0.5f, 0.25f, 0.75f, 1.0f}}, PrecisionHint::Full);
  const ValueId kB =
      emitP(ValueType::f32Ty(4u), ConstFloat4{{0.25f, 0.5f, 0.25f, 0.5f}}, PrecisionHint::Full);
  const float fA = halfBitsToFloat(floatToHalfBits(0.37f));
  const float fB = halfBitsToFloat(floatToHalfBits(0.81f));
  const float fC = halfBitsToFloat(floatToHalfBits(0.23f));
  const ValueId kLrpA =
      emitP(ValueType::f32Ty(4u), ConstFloat4{{fA, fA, fA, fA}}, PrecisionHint::Full);
  const ValueId kLrpB =
      emitP(ValueType::f32Ty(4u), ConstFloat4{{fB, fB, fB, fB}}, PrecisionHint::Full);
  const ValueId kLrpC =
      emitP(ValueType::f32Ty(4u), ConstFloat4{{fC, fC, fC, fC}}, PrecisionHint::Full);
  const ValueId kTwo =
      emitP(ValueType::f32Ty(4u), ConstFloat4{{2.0f, 2.0f, 2.0f, 2.0f}}, PrecisionHint::Full);
  const ValueId kNegOne =
      emitP(ValueType::f32Ty(4u), ConstFloat4{{-1.0f, -1.0f, -1.0f, -1.0f}}, PrecisionHint::Full);
  const ValueId t = emitP(ValueType::f32Ty(4u),
                          SampleTex{SamplerId{0u}, SampleKind::Plain, uvIn});
  const ValueId vAdd = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, t, kA});
  const ValueId vSub = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, vAdd, kB});
  const ValueId vMul = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, vSub, kA});
  const ValueId vMad = emitP(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, vMul, kA, kB});
  const ValueId vLrp = emitP(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Lrp, kA, vMad, t});
  const ValueId vMin = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Min, vLrp, kA});
  const ValueId vMax = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Max, vMin, kB});
  const ValueId vNeg = emitP(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, vMax});
  const ValueId vAbs = emitP(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, vNeg});
  const ValueId vSat = emitP(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, vAbs});
  const ValueId vDp2 = emitP(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp2, vSat, kA});
  const ValueId vDp3 = emitP(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, vSat, kB});
  const ValueId vDp4 = emitP(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp4, vSat, t});
  const ValueId vDp2A = emitP(ValueType::f32Ty(1u),
                              TernaryOp{TernaryKind::Dp2Add, vSat, kA, vDp2});
  const ValueId vCrs = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Crs, vSat, kB});
  const ValueId vSlt = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Slt, vCrs, kA});
  const ValueId vSge = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sge, vSlt, kB});
  const ValueId vCmp = emitP(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Cmp, vSub, vSat, vMax});
  const ValueId vCnd = emitP(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Cnd, vAdd, vCmp, vSge});
  const ValueId bEq = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Eq, vCnd, vSat},
                            PrecisionHint::Full);
  const ValueId bNe = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Ne, vCnd, vSlt},
                            PrecisionHint::Full);
  const ValueId bGt = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Gt, vCnd, vMax},
                            PrecisionHint::Full);
  const ValueId bGe = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Ge, vCnd, vMin},
                            PrecisionHint::Full);
  const ValueId bLt = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Lt, vCnd, kA},
                            PrecisionHint::Full);
  const ValueId bLe = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Le, vCnd, kB},
                            PrecisionHint::Full);
  const ValueId bOr1 = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Or, bEq, bNe},
                             PrecisionHint::Full);
  const ValueId bOr2 = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Or, bGt, bGe},
                             PrecisionHint::Full);
  const ValueId bOr3 = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Or, bLt, bLe},
                             PrecisionHint::Full);
  const ValueId bAll = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Or, bOr1, bOr2},
                             PrecisionHint::Full);
  const ValueId bFin = emitP(ValueType::boolTy(4u), BinaryOp{BinaryKind::Or, bAll, bOr3},
                             PrecisionHint::Full);
  const ValueId vSel = emitP(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Select, bFin, vCnd, vSat});
  const ValueId vDots = emitP(ValueType::f32Ty(4u),
                              ConstructVec{{vDp2, vDp3, vDp4, vDp2A}, 4u});
  const ValueId vLrpFrac =
      emitP(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Lrp, kLrpA, kLrpB, kLrpC});
  const ValueId vLrpAmp =
      emitP(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, vLrpFrac, kTwo, kNegOne});
  const ValueId vMix0 = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vSel, vDots});
  const ValueId vMix = emitP(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vMix0, vLrpAmp});
  const ValueId vOut = emitP(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, vMix});
  const ValueId vCast = emitP(ValueType::f16Ty(4u), UnaryOp{UnaryKind::CastF32ToF16, vOut},
                              PrecisionHint::Full);
  (void)colIn;
  (void)emitP(ValueType::voidTy(), StoreOutput{OutputId{0u}, vCast}, PrecisionHint::Full);
  check(verifyIr(psIr).has_value(), "PP all-ALU preIr verify failed");

  const auto ppRes = narrowPartialPrecisionFp16(psIr, true, /*fastMath=*/true);
  check(ppRes.changed && ppRes.narrowedInsts >= 20u,
        "PP all-ALU cluster failed to narrow (got " + std::to_string(ppRes.narrowedInsts) + ")");
  check(verifyIr(psIr).has_value(), "PP all-ALU postIr verify failed");

  const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
  const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
  check(vsAir.has_value() && psAir.has_value(),
        "PP all-ALU AIR emit failed: " + (psAir ? "" : psAir.error()));
  const auto vsMsl = tryEmitRuntimeMsl(vsIr);
  const auto psMsl = tryEmitRuntimeMsl(psIr);
  check(vsMsl.has_value() && psMsl.has_value(),
        "PP all-ALU MSL emit failed: " + (psMsl ? "" : psMsl.error()));

  id<MTLTexture> tex0 = makeMipTest2DTexture(dev);
  HostVsConsts vsC{};
  HostPsConsts psC{};
  HostProgVsFixup ffpVs{};
  HostFfpPsConsts ffpPs{};
  HostDrawVolatile dv{};
  HostFsVolatile fsv{};
  id<MTLBuffer> vsBuf = [dev newBufferWithBytes:&vsC
                                         length:sizeof(vsC)
                                        options:MTLResourceStorageModeShared];
  id<MTLBuffer> psBuf = [dev newBufferWithBytes:&psC
                                         length:sizeof(psC)
                                        options:MTLResourceStorageModeShared];
  id<MTLRenderPipelineState> mslPso = compileRuntimeMslPso(dev, *vsMsl, *psMsl, ctx);
  const auto pxMsl = drawRuntimeMslAndReadback(dev, q, mslPso, ctx, nil, tex0, vsBuf, psBuf, ffpVs,
                                               ffpPs, dv, fsv);

  NSError* err = nil;
  auto loadAir = [&](const std::vector<u8>& bytes) -> id<MTLLibrary> {
    dispatch_data_t d =
        dispatch_data_create(bytes.data(), bytes.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> lib = [dev newLibraryWithData:d error:&err];
    check(lib != nil, "PP all-ALU AIR newLibraryWithData failed: " +
                          std::string(err ? [[err localizedDescription] UTF8String] : ""));
    return lib;
  };
  MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
  for (u8 i = 0u; i < 3u; ++i) {
    vdesc.attributes[i].format = MTLVertexFormatFloat4;
    vdesc.attributes[i].offset = i * 16u;
    vdesc.attributes[i].bufferIndex = 1;
  }
  vdesc.layouts[1].stride = sizeof(Vertex);
  vdesc.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
  MTLRenderPipelineDescriptor* rpd = [MTLRenderPipelineDescriptor new];
  rpd.vertexFunction = [loadAir(vsAir->metallibBytes) newFunctionWithName:@"dxmt9_vs"];
  rpd.fragmentFunction = [loadAir(psAir->metallibBytes) newFunctionWithName:@"dxmt9_fs"];
  rpd.vertexDescriptor = vdesc;
  rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
  id<MTLRenderPipelineState> airPso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
  check(airPso != nil, "PP all-ALU AIR PSO compile failed: " +
                           std::string(err ? [[err localizedDescription] UTF8String] : ""));
  const auto pxAir = drawRuntimeMslAndReadback(dev, q, airPso, ctx, nil, tex0, vsBuf, psBuf, ffpVs,
                                               ffpPs, dv, fsv);
  check(pxMsl.size() == pxAir.size(), "PP all-ALU AIR vs MSL size mismatch");
  int maxDiff = 0;
  for (size_t i = 0; i < pxAir.size(); ++i) {
    maxDiff = std::max(maxDiff, std::abs(static_cast<int>(pxAir[i]) - static_cast<int>(pxMsl[i])));
  }
  check(maxDiff == 0,
        "PP all-ALU AIR vs MSL pixel diff exceeded 0 (maxDiff=" +
            std::to_string(maxDiff) + ")");
  std::cout << "  PP FP16 All-ALU AIR vs MSL GPU Parity: PASS (narrowed=" << ppRes.narrowedInsts
            << " maxDiff=" << maxDiff << ")\n";
}

}  // namespace

int main() {
  @autoreleasepool {
    try {
      id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
      check(dev != nil, "no Metal device available");
      id<MTLCommandQueue> q = [dev newCommandQueue];
      check(q != nil, "failed to create command queue");

      testSampleTexModes(dev, q);
      testMrtODepthVFaceAndScratch(dev, q);
      testUnifiedMslVsDirectAirRuntimeAbiParity(dev, q);
      testRealPipelineCacheDualBackend(dev);
      testDirectAirBankedFloatAndCompactIntParity(dev);
      testExpandedDirectAirSubpassFusionRawBufferPullAndUdec3(dev, q);
      testDirectAirFp16AndStageCacheReuse(dev, q);
      testHardwareShadowCompareDirectAirAndMslParity(dev, q);
      testRcpZeroDynamicRepLoopParity(dev, q);
      testDirectAirFunctionConstantSpecializationAndLruEviction(dev, q);
      testMetal4DeltaArchiveCompactionAndAtomicSwap(dev);
      testFfpDirectAirVsMslGpuParity(dev, q);
      testSm30Texcoord8AndSampler11LodBiasDualBackendGpuParity(dev, q);
      testFlatConstRelativeDefOverlayDualBackendGpuParity(dev, q);
      testSm30ExtraVaryingColor2AndTangentDualBackendGpuParity(dev, q);
      testHalfColorOutputMaskClampedR31();
      testPpFp16AllAluOpsAndCacheKey(dev, q);
      testShadowRuntimeMslParity(dev, q);
    } catch (const std::exception& ex) {
      std::cerr << "dxmt9-shader-air-runtime-abi-spec FAIL: " << ex.what() << "\n";
      return 1;
    }
  }
  std::cout << "dxmt9-shader-air-runtime-abi-spec: PASS\n";
  return 0;
}
