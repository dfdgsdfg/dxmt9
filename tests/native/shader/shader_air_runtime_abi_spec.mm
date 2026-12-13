#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/core.hpp"
#include "../../../src/dxmt9/shader/dxmt9_d3d9_bytecode.hpp"
#include "../../../src/dxmt9/shader/dxmt9_draw_shader.hpp"
#include "../../../src/dxmt9/pipeline/dxmt9_pipeline_cache.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_air_emitter.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_decoder.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_runtime_abi.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_runtime_msl.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_sources.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_ssa_ir.hpp"
#include "../../../src/dxmt9/shader/dxmt9_shader_translator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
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
    check(vsAir.has_value(),
          "RuntimeDirect VS AIR emit failed: " + (vsAir ? "" : vsAir.error()));
    const auto fsAir = emitSsaIrToMetallib(fsIr, airOpts);
    check(fsAir.has_value(),
          "RuntimeDirect FS AIR emit failed: " + (fsAir ? "" : fsAir.error()));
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
  WMT::Device wmtDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};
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
  auto psoMsl = cache.getOrBuildDrawPipeline(wmtDev, keyMsl, ctx, nullptr, nullptr).get();
  check(bool(psoMsl), "PipelineCache MSL PSO build failed");

  unsetenv("DXMT9_SHADER_AIR_BACKEND");
  dxmt9::pipeline::ShaderVariantKey keyAir = keyBase;
  keyAir.airBackend = true;
  // Debug check: why did keyAir not take AIR path in PipelineCache?
  {
    const auto vsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
    const auto fsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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
  auto psoAir = cache.getOrBuildDrawPipeline(wmtDev, keyAir, ctx, nullptr, nullptr).get();
  check(bool(psoAir), "PipelineCache AIR PSO build failed");
  check(psoMsl.handle != psoAir.handle, "PipelineCache must keep MSL and AIR PSOs distinct");

  // DirectSlots + fogActive = true under DXMT9_SHADER_AIR_BACKEND=1 now compiles natively through Direct AIR.
  {
    dxmt9::pipeline::ShaderVariantKey keyFog = keyAir;
    keyFog.fogActive = true;
    auto ctxFog = ctx;
    ctxFog.fogActive = true;
    auto psoFogAir = cache.getOrBuildDrawPipeline(wmtDev, keyFog, ctxFog, nullptr, nullptr).get();
    check(bool(psoFogAir), "PipelineCache DirectSlots AIR fogActive PSO build failed");
  }

  // Unsupported AIR feature (useFunctionConstants = true) under DXMT9_SHADER_AIR_BACKEND=1 must fail closed to valid MSL PSO.
  dxmt9::pipeline::ShaderVariantKey keyFallback = keyAir;
  keyFallback.alphaTestActive = true;
  keyFallback.alphaTestFunc = 5u;
  auto ctxFallback = ctx;
  ctxFallback.useFunctionConstants = true;
  ctxFallback.alphaTestActive = true;
  auto psoFallback =
      cache.getOrBuildDrawPipeline(wmtDev, keyFallback, ctxFallback, nullptr, nullptr).get();
  check(bool(psoFallback), "PipelineCache fail-closed fallback to MSL PSO failed");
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
    float biases[8]{lodBias, 0, 0, 0, 0, 0, 0, 0};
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

  auto runParityCase = [&](const std::string& label, const std::vector<u32>& vWords,
                           const std::vector<u32>& pWords,
                           dxmt9::drawshader::ShaderSourceContext ctx, id<MTLTexture> tex0,
                           const HostProgVsFixup& ffpVs, const HostFfpPsConsts& ffpPs,
                           const HostFsVolatile& fsv, float lodBias = 0.0f, u32 fcX8Mask = 0u,
                           bool fcAlpha = false, bool fcFog = false) {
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
        dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
    const auto fsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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
    const auto legPx = drawRuntimeMslAndReadback(dev, q, legPso, ctx, legFsFn, tex0, vsBuf, psBuf,
                                                 ffpVs, ffpPs, dv, fsv, lodBias);
    const auto uniPx = drawRuntimeMslAndReadback(dev, q, uniPso, ctx, uniFsFn, tex0, vsBuf, psBuf,
                                                 ffpVs, ffpPs, dv, fsv, lodBias);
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
    runParityCase("direct_fc_on", vsWords, psTex30, ctx, texColor, fix, fogExp, fsvGe,
                  0.0f, 1u, true, true);
    runParityCase("direct_fc_off", vsWords, psTex30, ctx, texColor, fix, fogExp, fsvGe,
                  0.0f, 0u, false, false);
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
        dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
    const auto fsDec =
        dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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
    ctx.clipPlaneMask = 0x3u;
    HostProgVsFixup fixClip = fix;
    fixClip.clipPlaneMask = 0x3u;
    fixClip.clipPlanes[0][0] = 1.0f;
    fixClip.clipPlanes[0][3] = 0.0f;
    fixClip.clipPlanes[1][1] = 1.0f;
    fixClip.clipPlanes[1][3] = 0.25f;
    HostFfpPsConsts ffpExp2 = ffp;
    ffpExp2.fogMode = 3u;
    HostFsVolatile fsvMask = fsv;
    fsvMask.sampleMask = 0x3u;
    runAirVsMslCase("air_vs_msl_clip_half4_msaa_exp2", ctx, fixClip, ffpExp2, fsvMask);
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
      dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
  const auto psDec =
      dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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
  dispatch_data_t vd = dispatch_data_create(vsAir->metallibBytes.data(), vsAir->metallibBytes.size(),
                                            nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> vsLib = [dev newLibraryWithData:vd error:&err];
  check(vsLib != nil, "Banked AIR vsLib load failed");
  dispatch_data_t pd = dispatch_data_create(psAir->metallibBytes.data(), psAir->metallibBytes.size(),
                                            nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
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
    dispatch_data_t data = dispatch_data_create(bytes.data(), bytes.size(), nullptr,
                                                DISPATCH_DATA_DESTRUCTOR_DEFAULT);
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
        0xfffe0200u,
        0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
        0x0200001fu, 0x80000005u, 0x900f0001u,  // dcl_texcoord0 v1
        0x02000001u, 0xc00f0000u, 0x90e40000u,  // mov oPos, v0
        0x02000001u, 0xe00f0000u, 0x90e40001u,  // mov oT0, v1
        0x0000ffffu,
    };
    // PS 2.0: texld r0, t0, s0; def c0 = (0.5, 1.0, 0.5, 1.0); mul oC0, r0, c0
    auto fbits = [](float f) { return std::bit_cast<u32>(f); };
    std::vector<u32> psWords = {
        0xffff0200u,
        0x05000051u, 0xa00f0000u, fbits(0.5f), fbits(1.0f), fbits(0.5f), fbits(1.0f),
        0x0200001fu, 0x80000000u, 0xb00f0000u,  // dcl t0
        0x0200001fu, 0x90000000u, 0xa00f0800u,  // dcl_2d s0
        0x03000042u, 0x800f0000u, 0xb0e40000u, 0xa0e40800u,  // texld r0, t0, s0
        0x03000005u, 0x800f0800u, 0x80e40000u, 0xa0e40000u,  // mul oC0, r0, c0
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

    auto vsDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
    auto psDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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

      struct V { float p[4]; float t[4]; };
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

    const auto airPx = runFusedPass(loadAirLib(vsAir->metallibBytes), loadAirLib(psAir->metallibBytes));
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
        0xfffe0200u,
        0x05000051u, 0xa00f0000u, fbits(1.0f / 1023.0f), fbits(1.0f / 1023.0f),
        fbits(1.0f / 1023.0f), fbits(1.0f),
        0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
        0x0200001fu, 0x8000000au, 0x900f0001u,  // dcl_color0 v1
        0x02000001u, 0xc00f0000u, 0x90e40000u,  // mov oPos, v0
        0x03000005u, 0xd00f0000u, 0x90e40001u, 0xa0e40000u,  // mul oD0, v1, c0
        0x0000ffffu,
    };
    std::vector<u32> psPassColorWords = {
        0xffff0200u,
        0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl v0
        0x02000001u, 0x800f0800u, 0x90e40000u,  // mov oC0, v0
        0x0000ffffu,
    };
    auto testVertexFetchMode = [&](bool stageIn, u8 colorD3dType, u32 packedColorWord) {
      dxmt9::drawshader::ShaderSourceContext ctx{};
      ctx.vertexShader = makeShaderRef(stageIn ? 0x52a00001u : (0x52b00000u + colorD3dType),
                                       vsUdec3Words);
      ctx.pixelShader = makeShaderRef(0x52a00002u, psPassColorWords);
      ctx.useStageInVertexFetch = stageIn;
      ctx.vsDirectBankedFloat = true;
      ctx.psDirectBankedFloat = true;
      ctx.vsOutLayout.color = true;
      ctx.vertexDecl.elements = {
          {0u, 0u, 2u, 0u, 0u, 0u},               // FLOAT3 pos
          {0u, 12u, colorD3dType, 0u, 10u, 0u},   // colorD3dType
      };

      auto vsDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
      auto psDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
      IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
      IrModule psIr = lowerD3dbcToSsaIr(psDec);
      optimizeSsaIr(vsIr);
      optimizeSsaIr(psIr);
      lowerRuntimeAbi(vsIr, &vsDec, ctx);
      lowerRuntimeAbi(psIr, &psDec, ctx);

      const auto vsAir = emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect});
      const auto psAir = emitSsaIrToMetallib(psIr, {.abiMode = AirAbiMode::RuntimeDirect});
      check(vsAir.has_value() && psAir.has_value(),
            "Direct AIR UDEC3/RawBufferPull emit failed: " +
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

        struct RawVert { float x, y, z; u32 packed; };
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

      const auto airPx = runDraw(loadAirLib(vsAir->metallibBytes), loadAirLib(psAir->metallibBytes));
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
        0xfffe0200u,
        0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
        0x02000001u, 0xc00f0000u, 0x90e40000u,  // mov oPos, v0
        0x0000ffffu,
    };
    std::vector<u32> psReadsUnwrittenT1 = {
        0xffff0200u,
        0x0200001fu, 0x80000000u, 0xb00f0001u,  // dcl t1 (locn3 — NOT written by VS!)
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
    auto vsDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
    auto psDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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
        0xfffe0200u,
        0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl_position v0
        0x0200001fu, 0x8000000au, 0x900f0001u,  // dcl_color v1 (NOT in vertexDecl!)
        0x02000001u, 0xc00f0000u, 0x90e40000u,  // mov oPos, v0
        0x02000001u, 0xd00f0000u, 0x90e40001u,  // mov oD0, v1
        0x0000ffffu,
    };
    std::vector<u32> psPassColor = {
        0xffff0200u,
        0x0200001fu, 0x80000000u, 0x900f0000u,  // dcl v0
        0x02000001u, 0x800f0800u, 0x90e40000u,  // mov oC0, v0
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
    auto vsDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
    auto psDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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

  auto vsDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
  auto psDec =
      dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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
    dispatch_data_t d = dispatch_data_create(bytes.data(), bytes.size(), nullptr,
                                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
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
  WMT::Device wmtDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};
  dxmt9::pipeline::Cache cache{};
  dxmt9::pipeline::ShaderVariantKey k1{};
  k1.hash = 0x77110001u;
  k1.useStageInVertexFetch = true;
  k1.airBackend = true;
  k1.textured = true;
  k1.textureMask = 1u;
  k1.halfSampleSafeMask = 1u;
  k1.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);

  auto pso1 = cache.getOrBuildDrawPipeline(wmtDev, k1, ctx, nullptr, nullptr).get();
  check(bool(pso1), "StageCache PSO 1 build failed");
  const auto st1 = cache.stageCacheStatsForTest();
  check(st1.airMisses == 2u && st1.irMisses == 2u,
        "StageCache PSO 1 expected 2 AIR misses and 2 IR misses");

  // PSO 2: Same VS+PS, DIFFERENT blend state -> MUST hit stageAirCache_ on BOTH VS and PS!
  dxmt9::pipeline::ShaderVariantKey k2 = k1;
  k2.blend[0].blendingEnabled = true;
  k2.blend[0].sourceRGBBlendFactor = 4u;
  k2.blend[0].destinationRGBBlendFactor = 5u;
  auto pso2 = cache.getOrBuildDrawPipeline(wmtDev, k2, ctx, nullptr, nullptr).get();
  check(bool(pso2), "StageCache PSO 2 (blend permutation) build failed");
  const auto st2 = cache.stageCacheStatsForTest();
  check(st2.airHits == 2u && st2.airMisses == 2u && st2.irMisses == 2u,
        "StageCache PSO 2 must hit AIR library cache for both VS and PS with 0 IR rebuilds");

  // PSO 3: Same VS+PS, RGBA32Float RT -> PS halfColorOutputMask changes (0 vs 1), so VS hits
  // stageAirCache_ while PS misses stageAirCache_ but HITS stageIrCache_ (0 decode/optimizeSsaIr)!
  dxmt9::pipeline::ShaderVariantKey k3 = k1;
  k3.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA32Float);
  auto pso3 = cache.getOrBuildDrawPipeline(wmtDev, k3, ctx, nullptr, nullptr).get();
  check(bool(pso3), "StageCache PSO 3 (float32 RT) build failed");
  const auto st3 = cache.stageCacheStatsForTest();
  check(st3.airHits == 3u && st3.airMisses == 3u && st3.irHits == 1u && st3.irMisses == 2u,
        "StageCache PSO 3 must reuse VS AIR library + reuse PS optimized SSA IR");

  std::cout << "  Direct AIR FP16 (halfSampleSafeMask + _pp ALU) & Per-Stage IR/AIR Cache: PASS\n";
}

void testHardwareShadowCompareDirectAirAndMslParity(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  // VS 3.0: pass pos v0 -> o0, color v1 -> o1, full float4 projected shadow coord v2 -> o2.
  const std::vector<u32> vsBc = {
      makeVersionToken(true, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 2u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(0u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_TEXCRDOUT, 2u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeSrc(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEXCRDOUT, 2u),
      makeSrc(kD3DSPR_INPUT, 2u),
      makeInst(kD3DSIO_END, 0u),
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

  auto vsDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
  auto psDec =
      dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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
    dispatch_data_t d = dispatch_data_create(bytes.data(), bytes.size(), nullptr,
                                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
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
  std::cout << "  Hardware Shadow Compare (D24X8 sample_compare) Direct AIR vs MSL GPU Parity: PASS\n";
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
      makeVersionToken(false, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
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

  auto vsDec = dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.vertexShader, true, ctx);
  auto psDec =
      dxmt9::translator::detail_::translateD3DBytecodeToSpirv(ctx.pixelShader, false, ctx);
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
    dispatch_data_t d = dispatch_data_create(bytes.data(), bytes.size(), nullptr,
                                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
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
  check(std::abs(static_cast<int>(mslSky[0]) - 64) <= 1,
        "MSL rcp_pp(0.0) rep loop must break on iteration 0 (got " + std::to_string(mslSky[0]) +
            ")");
  check(airSky == mslSky, "Direct AIR rcp_pp(0.0) rep loop must match MSL (got " +
                              std::to_string(airSky[0]) + ")");

  // Non-sky pixel (deltaDepth == -0.1): floor(-0.3 / -0.1) = 3 iterations -> 0.25 + 0.3 = 0.55 (~140).
  const auto mslHit = runCase(mslPso, -0.1f);
  const auto airHit = runCase(airPso, -0.1f);
  check(std::abs(static_cast<int>(mslHit[0]) - 140) <= 2,
        "MSL rcp_pp(-0.1) rep loop expected 3 iterations (~140, got " + std::to_string(mslHit[0]) +
            ")");
  check(airHit == mslHit, "Direct AIR rcp_pp(-0.1) rep loop must match MSL (got " +
                              std::to_string(airHit[0]) + ")");

  std::cout << "  Rcp(0.0) + _pp Dynamic Rep Loop (CoP Sky) Direct AIR vs MSL GPU Parity: PASS\n";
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
      testShadowRuntimeMslParity(dev, q);
    } catch (const std::exception& ex) {
      std::cerr << "dxmt9-shader-air-runtime-abi-spec FAIL: " << ex.what() << "\n";
      return 1;
    }
  }
  std::cout << "dxmt9-shader-air-runtime-abi-spec: PASS\n";
  return 0;
}
