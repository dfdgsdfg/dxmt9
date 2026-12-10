#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/core.hpp"
#include "../../../src/dxmt9/dxmt9_d3d9_bytecode.hpp"
#include "../../../src/dxmt9/dxmt9_draw_shader.hpp"
#include "../../../src/dxmt9/dxmt9_pipeline_cache.hpp"
#include "../../../src/dxmt9/dxmt9_shader_air_emitter.hpp"
#include "../../../src/dxmt9/dxmt9_shader_sources.hpp"
#include "../../../src/dxmt9/dxmt9_shader_ssa_ir.hpp"
#include "../../../src/dxmt9/dxmt9_shader_translator.hpp"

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
constexpr u32 makeSrc(u32 regType, u32 regNum, u32 swizzle = 0xe4u, u32 srcMod = 0u, bool rel = false) {
  return (1u << 31) | ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11) |
         (regNum & 0x7ffu) | (rel ? (1u << 13) : 0u) |
         ((swizzle & 0xffu) << 16) | ((srcMod & 0xfu) << 24);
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
  ShaderRef ref{};
  ref.kind = ShaderRef::Kind::Bytecode;
  ref.hash = hash;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  ref.bytecode.bytes.assign(first, first + words.size() * sizeof(u32));
  ref.bytecode.hash = hash;
  return ref;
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
  MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                width:kRtSize
                                                                               height:kRtSize
                                                                            mipmapped:NO];
  td.usage = MTLTextureUsageRenderTarget;
  td.storageMode = MTLStorageModePrivate;
  return [dev newTextureWithDescriptor:td];
}

id<MTLTexture> makeMipTest2DTexture(id<MTLDevice> dev) {
  MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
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
  [tex replaceRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0 withBytes:mip0.data() bytesPerRow:8u * 4u];
  const std::array<u32, 3> mipColors = {0xff20e020u, 0xff2020e0u, 0xffe0e020u};
  for (u32 lvl = 1u; lvl <= 3u; ++lvl) {
    const u32 dim = 8u >> lvl;
    std::vector<u32> data(dim * dim, mipColors[lvl - 1u]);
    [tex replaceRegion:MTLRegionMake2D(0, 0, dim, dim) mipmapLevel:lvl withBytes:data.data() bytesPerRow:dim * 4u];
  }
  return tex;
}

id<MTLTexture> makeTestCubeTexture(id<MTLDevice> dev) {
  MTLTextureDescriptor* td = [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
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
    [tex replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 slice:face withBytes:pixels.data() bytesPerRow:4u * 4u bytesPerImage:pixels.size()];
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

id<MTLRenderPipelineState> buildPso(id<MTLDevice> dev,
                                    const IrModule& vsIr,
                                    const IrModule& fsIr,
                                    bool useAir,
                                    u32 rtCount,
                                    MTLPixelFormat depthFmt) {
  NSError* err = nil;
  id<MTLFunction> vsFn = nil;
  id<MTLFunction> fsFn = nil;
  const AirEmitOptions airOpts{.abiMode = AirAbiMode::RuntimeDirect};
  if (useAir) {
    const auto vsAir = emitSsaIrToMetallib(vsIr, airOpts);
    check(vsAir.ok, "RuntimeDirect VS AIR emit failed: " + vsAir.error);
    const auto fsAir = emitSsaIrToMetallib(fsIr, airOpts);
    check(fsAir.ok, "RuntimeDirect FS AIR emit failed: " + fsAir.error);
    dispatch_data_t vd = dispatch_data_create(vsAir.metallibBytes.data(), vsAir.metallibBytes.size(),
                                              nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    dispatch_data_t fd = dispatch_data_create(fsAir.metallibBytes.data(), fsAir.metallibBytes.size(),
                                              nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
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
                                             options:nil error:&err];
    check(vsLib != nil, "MSL VS compile failed: " + std::string(err ? [[err localizedDescription] UTF8String] : ""));
    id<MTLLibrary> fsLib = [dev newLibraryWithSource:[NSString stringWithUTF8String:fsMsl.c_str()]
                                             options:nil error:&err];
    check(fsLib != nil, "MSL FS compile failed: " + std::string(err ? [[err localizedDescription] UTF8String] : ""));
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
  [tex getBytes:out.data() bytesPerRow:kRtSize * 4u fromRegion:MTLRegionMake2D(0, 0, kRtSize, kRtSize) mipmapLevel:0];
  return out;
}

std::vector<float> readDepth32(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLTexture> depthTex) {
  id<MTLBuffer> buf = [dev newBufferWithLength:kRtSize * kRtSize * sizeof(float) options:MTLResourceStorageModeShared];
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

std::pair<IrModule, IrModule> lowerPair(u64 baseHash,
                                        const std::vector<u32>& vsWords,
                                        const std::vector<u32>& psWords) {
  auto vsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(baseHash, vsWords), true, DrawDesc{});
  auto fsDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(baseHash + 1u, psWords), false, DrawDesc{});
  IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
  IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
  check(verifyIr(vsIr).ok, "VS verifyIr failed: " + verifyIr(vsIr).error);
  check(verifyIr(fsIr).ok, "FS verifyIr failed: " + verifyIr(fsIr).error);
  optimizeSsaIr(vsIr);
  optimizeSsaIr(fsIr);
  check(verifyIr(vsIr).ok && verifyIr(fsIr).ok, "post-opt verifyIr failed");
  return {std::move(vsIr), std::move(fsIr)};
}

std::vector<u32> makeStandardVs(float uvZ = 0.25f, float uvW = 1.0f) {
  std::vector<u32> w = {
      makeVersionToken(true, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u), makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u), makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_INPUT, 2u),
      makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u), makeDst(kD3DSPR_TEXCRDOUT, 0u),
      makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u), makeDst(kD3DSPR_TEXCRDOUT, 1u),
      makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_TEXCRDOUT, 2u),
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

void assertRgba8Match(const std::string& label, const std::vector<u8>& msl, const std::vector<u8>& air) {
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

void runTexturedCase(id<MTLDevice> dev,
                     id<MTLCommandQueue> q,
                     const std::string& label,
                     u64 hash,
                     const std::vector<u32>& vsWords,
                     const std::vector<u32>& psWords,
                     id<MTLTexture> boundTex,
                     id<MTLSamplerState> smp) {
  auto [vsIr, fsIr] = lowerPair(hash, vsWords, psWords);
  id<MTLRenderPipelineState> psoMsl = buildPso(dev, vsIr, fsIr, false, 1u, MTLPixelFormatInvalid);
  id<MTLRenderPipelineState> psoAir = buildPso(dev, vsIr, fsIr, true, 1u, MTLPixelFormatInvalid);

  const Vertex verts[6] = {
      {{-1, -1, 0.2f, 1}, {0.8f, 0.3f, 0.2f, 1}, {0, 1, 0.25f, 1}},
      {{ 1, -1, 0.2f, 1}, {0.2f, 0.8f, 0.3f, 1}, {1, 1, 0.50f, 1}},
      {{ 1,  1, 0.2f, 1}, {0.3f, 0.2f, 0.8f, 1}, {1, 0, 0.75f, 1}},
      {{-1, -1, 0.2f, 1}, {0.8f, 0.3f, 0.2f, 1}, {0, 1, 0.25f, 1}},
      {{ 1,  1, 0.2f, 1}, {0.3f, 0.2f, 0.8f, 1}, {1, 0, 0.75f, 1}},
      {{-1,  1, 0.2f, 1}, {0.6f, 0.6f, 0.6f, 1}, {0, 0, 0.10f, 1}},
  };
  const std::array<float, 16> cbuf = {
      0.5f, 0.5f, 0.5f, 1.0f,  1.2f, 0.8f, 0.4f, 1.0f,
      0.2f, 0.1f, 0.0f, 1.0f,  0.0f, 0.2f, 0.0f, 1.0f,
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
        makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 2u), makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u), makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u), makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_plain", 0xa100u, makeStandardVs(), ps, tex2d, smp);
  }
  // 2. 2D Project (TEXLDP, .w = 2.0f)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 2u), makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u, 1u /* D3DSI_TEXLD_PROJECT */), makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u), makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_project", 0xa110u, makeStandardVs(0.5f, 2.0f), ps, tex2d, smp);
  }
  // 3. 2D Bias (TEXLDB, .w = 2.0f -> coarser mip!)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 2u), makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u, 2u /* D3DSI_TEXLD_BIAS */), makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u), makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_bias", 0xa120u, makeStandardVs(0.0f, 2.0f), ps, tex2d, smp);
  }
  // 4. 2D Explicit Lod (TEXLDL, .w = 1.0f)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 2u), makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEXLDL, 3u), makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u), makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_lod", 0xa130u, makeStandardVs(0.0f, 1.0f), ps, tex2d, smp);
  }
  // 5. 2D Grad (TEXLDD)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 2u), makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEXLDD, 5u), makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u), makeSrc(kD3DSPR_SAMPLER, 0u),
        makeSrc(kD3DSPR_CONST, 2u), makeSrc(kD3DSPR_CONST, 3u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_2d_grad", 0xa140u, makeStandardVs(), ps, tex2d, smp);
  }
  // 6. Cube
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 3u /* Cube */), makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u), makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u), makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_cube", 0xa150u, makeStandardVs(0.75f, 1.0f), ps, texCube, smp);
  }
  // 7. Volume (3D)
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u, 4u /* Volume */), makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u), makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u), makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "sample_volume3d", 0xa160u, makeStandardVs(0.65f, 1.0f), ps, tex3d, smp);
  }
}

void testMrtODepthVFaceAndScratch(id<MTLDevice> dev, id<MTLCommandQueue> q) {
  // 1. MRT + oDepth
  {
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(5u, 0u), makeDst(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_COLOROUT, 0u), makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_COLOROUT, 1u), makeSrc(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_DEPTHOUT, 0u, 0x1u), makeSrc(kD3DSPR_INPUT, 1u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    auto [vsIr, fsIr] = lowerPair(0xa200u, makeStandardVs(), ps);
    id<MTLRenderPipelineState> psoMsl = buildPso(dev, vsIr, fsIr, false, 2u, MTLPixelFormatDepth32Float);
    id<MTLRenderPipelineState> psoAir = buildPso(dev, vsIr, fsIr, true, 2u, MTLPixelFormatDepth32Float);

    MTLDepthStencilDescriptor* dsd = [MTLDepthStencilDescriptor new];
    dsd.depthWriteEnabled = YES;
    dsd.depthCompareFunction = MTLCompareFunctionAlways;
    id<MTLDepthStencilState> dsState = [dev newDepthStencilStateWithDescriptor:dsd];

    const Vertex verts[6] = {
        {{-1, -1, 0.5f, 1}, {0.9f, 0.1f, 0.2f, 1}, {0.1f, 0.9f, 0.3f, 1}},
        {{ 1, -1, 0.5f, 1}, {0.1f, 0.9f, 0.2f, 1}, {0.9f, 0.9f, 0.3f, 1}},
        {{ 1,  1, 0.5f, 1}, {0.2f, 0.1f, 0.9f, 1}, {0.9f, 0.1f, 0.3f, 1}},
        {{-1, -1, 0.5f, 1}, {0.9f, 0.1f, 0.2f, 1}, {0.1f, 0.9f, 0.3f, 1}},
        {{ 1,  1, 0.5f, 1}, {0.2f, 0.1f, 0.9f, 1}, {0.9f, 0.1f, 0.3f, 1}},
        {{-1,  1, 0.5f, 1}, {0.5f, 0.5f, 0.5f, 1}, {0.1f, 0.1f, 0.3f, 1}},
    };
    struct MrtOut { std::vector<u8> rt0; std::vector<u8> rt1; std::vector<float> depth; };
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
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u), makeDst(kD3DSPR_MISCTYPE, 1u),
        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEMP, 0u, 0xfu, 1u /* sat */),
        makeSrc(kD3DSPR_MISCTYPE, 1u),
        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_COLOROUT, 0u, 0xfu, 1u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    auto [vsIr, fsIr] = lowerPair(0xa220u, makeStandardVs(), ps);
    id<MTLRenderPipelineState> psoMsl = buildPso(dev, vsIr, fsIr, false, 1u, MTLPixelFormatInvalid);
    id<MTLRenderPipelineState> psoAir = buildPso(dev, vsIr, fsIr, true, 1u, MTLPixelFormatInvalid);
    // Left half CCW, right half CW so frontFacing flips cleanly!
    const Vertex verts[6] = {
        {{-1, -1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{ 0, -1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{ 0,  1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{ 0, -1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{ 0,  1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
        {{ 1,  1, 0.2f, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}},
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
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u), makeDst(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u), makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u), makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEMP, 0u), makeSrc(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEMP, 1u), makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOVA, 2u), makeDst(kD3DSPR_ADDR, 0u, 0x1u), makeSrc(kD3DSPR_INPUT, 0u, 0x00u),
        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_TEXCRDOUT, 0u), makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 3u), makeDst(kD3DSPR_TEXCRDOUT, 1u, 0xfu, 1u),
        makeSrc(kD3DSPR_TEMP, 0u, 0xe4u, 0u, true), makeSrc(kD3DSPR_ADDR, 0u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    std::vector<u32> ps = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u), makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_COLOROUT, 0u, 0xfu, 1u), makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    runTexturedCase(dev, q, "scratch_rel_temp", 0xa240u, vs, ps, makeMipTest2DTexture(dev), makeSampler(dev));
  }
}

void testRealPipelineCacheDualBackend(id<MTLDevice> dev) {
  WMT::Device wmtDev{reinterpret_cast<obj_handle_t>((__bridge void*)dev)};
  dxmt9::pipeline::Cache cache{};

  const auto vsWords = makeStandardVs();
  const std::vector<u32> psWords = {
      makeVersionToken(false, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u), makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u), makeDst(kD3DSPR_COLOROUT, 0u), makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_END, 0u),
  };

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0xb001u, vsWords);
  ctx.pixelShader = makeShaderRef(0xb002u, psWords);
  ctx.useStageInVertexFetch = true;
  ctx.vertexDescriptor.attributeCount = 3u;
  for (u8 i = 0; i < 3u; ++i) {
    ctx.vertexDescriptor.attributes[i] = dxmt9::shaders::VertexAttributeDesc{
        i, 1u, dxmt9::shaders::VertexAttrMetalFormat::Float4, 3u, static_cast<std::uint16_t>(i * 16u)};
  }
  ctx.vertexDescriptor.layoutCount = 1u;
  ctx.vertexDescriptor.layouts[0] = dxmt9::shaders::VertexBufferLayoutDesc{
      1u, dxmt9::shaders::kVertexStepPerVertex, sizeof(Vertex), 1u};

  dxmt9::pipeline::ShaderVariantKey keyBase{};
  keyBase.hash = 0x12345678u;
  keyBase.useStageInVertexFetch = true;
  keyBase.colorFormats[0] = static_cast<u32>(MTLPixelFormatRGBA8Unorm);

  unsetenv("DXMT9_SHADER_AIR_BACKEND");
  dxmt9::pipeline::ShaderVariantKey keyMsl = keyBase;
  keyMsl.airBackend = false;
  auto psoMsl = cache.getOrBuildDrawPipeline(wmtDev, keyMsl, ctx, nullptr, nullptr).get();
  check(bool(psoMsl), "PipelineCache MSL PSO build failed");

  setenv("DXMT9_SHADER_AIR_BACKEND", "1", 1);
  dxmt9::pipeline::ShaderVariantKey keyAir = keyBase;
  keyAir.airBackend = true;
  auto psoAir = cache.getOrBuildDrawPipeline(wmtDev, keyAir, ctx, nullptr, nullptr).get();
  check(bool(psoAir), "PipelineCache AIR PSO build failed");
  check(psoMsl.handle != psoAir.handle, "PipelineCache must keep MSL and AIR PSOs distinct");

  // Unsupported AIR feature (e.g. fogActive = true) under DXMT9_SHADER_AIR_BACKEND=1 must fail closed to valid MSL PSO.
  dxmt9::pipeline::ShaderVariantKey keyFallback = keyAir;
  keyFallback.fogActive = true;
  auto ctxFog = ctx;
  ctxFog.fogActive = true;
  auto psoFallback = cache.getOrBuildDrawPipeline(wmtDev, keyFallback, ctxFog, nullptr, nullptr).get();
  check(bool(psoFallback), "PipelineCache fail-closed fallback to MSL PSO failed");
  unsetenv("DXMT9_SHADER_AIR_BACKEND");
  std::cout << "  PipelineCache dual-backend routing & fail-closed fallback: PASS\n";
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
      testRealPipelineCacheDualBackend(dev);
    } catch (const std::exception& ex) {
      std::cerr << "dxmt9-shader-air-runtime-abi-spec FAIL: " << ex.what() << "\n";
      return 1;
    }
  }
  std::cout << "dxmt9-shader-air-runtime-abi-spec: PASS\n";
  return 0;
}
