// @formal-binding: domain=shader lean=Dxmt9AirValidator.Validator
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/air/dxmt9_shader_air_internal.hpp"

#include "shader/air/dxmt9_air_bitcode_writer.hpp"
#include "shader/abi/dxmt9_ffp_vertex_layout.hpp"
#include "shader/abi/dxmt9_shader_vsout_layout.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace dxmt9::air {
namespace {

using namespace ::dxmt9::ir;
using ::dxmt9::util::Overloaded;

// Expands any conditional `Discard{cond}` inside a block into an explicit
// conditional branch `(cond ? discardBb : contBb)` so LLVM emission sees only
// unconditional `air.discard_fragment()` calls inside dedicated blocks.
IrModule expandConditionalDiscards(const IrModule& src) {
  bool hasCond = false;
  for (const auto& inst : src.instructions) {
    if (!inst.dead) {
      if (const auto* d = std::get_if<Discard>(&inst.payload)) {
        if (d->condition.has_value()) {
          hasCond = true;
          break;
        }
      }
    }
  }
  if (!hasCond) {
    return src;
  }

  IrModule m = src;
  for (u32 b = 0; b < m.blocks.size(); ++b) {
    auto& insts = m.blocks[b].instIndices;
    for (size_t pos = 0; pos < insts.size(); ++pos) {
      const u32 instIdx = insts[pos];
      const auto* d = std::get_if<Discard>(&m.instructions[instIdx].payload);
      if (!d || !d->condition.has_value()) {
        continue;
      }
      const ValueId cond = *d->condition;
      m.instructions[instIdx].payload = Discard{std::nullopt};

      const BlockId discardBb{static_cast<u32>(m.blocks.size())};
      const BlockId contBb{static_cast<u32>(m.blocks.size() + 1u)};
      const Terminator origTerm = m.blocks[b].terminator;

      std::vector<u32> tailInsts(insts.begin() + static_cast<std::ptrdiff_t>(pos + 1u),
                                 insts.end());
      insts.resize(pos);
      m.blocks[b].terminator = CondBranch{cond, discardBb, contBb};

      BasicBlock discBlock;
      discBlock.id = discardBb;
      discBlock.label = "discard_bb";
      discBlock.instIndices = {instIdx};
      discBlock.terminator = Branch{contBb};

      BasicBlock contBlock;
      contBlock.id = contBb;
      contBlock.label = "post_discard";
      contBlock.instIndices = std::move(tailInsts);
      contBlock.terminator = origTerm;

      // Update Phi incoming references that pointed to block `b` to `contBb`.
      for (u32 succId = 0; succId < m.blocks.size(); ++succId) {
        for (u32 sInst : m.blocks[succId].instIndices) {
          if (auto* phi = std::get_if<Phi>(&m.instructions[sInst].payload)) {
            for (auto& [pred, _] : phi->incoming) {
              if (pred.id == b) {
                pred = contBb;
              }
            }
          }
        }
      }

      m.blocks.push_back(std::move(discBlock));
      m.blocks.push_back(std::move(contBlock));
      break;
    }
  }
  return m;
}

}  // namespace

namespace detail {

using ::dxmt9::d3d9bc::D3DShaderStage;
using ::dxmt9::util::Overloaded;

std::optional<std::string> AirEmitState::setupAndDeclare() {
  isVs = (mod.stage == D3DShaderStage::Vertex);
  entryName = !opts.entryName.empty() ? opts.entryName
                                      : (opts.abiMode == AirAbiMode::RuntimeDirect
                                             ? (isVs ? "dxmt9_vs" : "dxmt9_fs")
                                             : (isVs ? "vertexMain" : "fragmentMain"));
  output.entryName = entryName;

  f16x2Ty = b.getVectorTy(b.f16Ty, 2u);
  f16x3Ty = b.getVectorTy(b.f16Ty, 3u);
  f16x4Ty = b.getVectorTy(b.f16Ty, 4u);
  f32x2Ty = b.getVectorTy(b.f32Ty, 2u);
  f32x3Ty = b.getVectorTy(b.f32Ty, 3u);
  f32x4Ty = b.getVectorTy(b.f32Ty, 4u);
  i32x2Ty = b.getVectorTy(b.i32Ty, 2u);
  i32x3Ty = b.getVectorTy(b.i32Ty, 3u);
  i32x4Ty = b.getVectorTy(b.i32Ty, 4u);
  boolx4Ty = b.getVectorTy(b.i1Ty, 4u);
  f32x4ConstPtrTy = b.getPointerTy(f32x4Ty, kAddrSpaceConstant);
  sampleResultTy = b.getStructTy(std::array<u32, 2>{f32x4Ty, b.i8Ty}, false);
  halfSampleResultTy = b.getStructTy(std::array<u32, 2>{f16x4Ty, b.i8Ty}, false);
  depthSampleResultTy = b.getStructTy(std::array<u32, 2>{b.f32Ty, b.i8Ty}, false);
  samplerStructTy = b.getOpaqueStructTy("struct._sampler_t");
  samplerPtrTy = b.getPointerTy(samplerStructTy, kAddrSpaceConstant);
  tex2dStructTy = b.getOpaqueStructTy("struct._texture_2d_t");
  tex2dPtrTy = b.getPointerTy(tex2dStructTy, kAddrSpaceDevice);
  depth2dStructTy = b.getOpaqueStructTy("struct._depth_2d_t");
  depth2dPtrTy = b.getPointerTy(depth2dStructTy, kAddrSpaceDevice);
  tex3dStructTy = b.getOpaqueStructTy("struct._texture_3d_t");
  tex3dPtrTy = b.getPointerTy(tex3dStructTy, kAddrSpaceDevice);
  texCubeStructTy = b.getOpaqueStructTy("struct._texture_cube_t");
  texCubePtrTy = b.getPointerTy(texCubeStructTy, kAddrSpaceDevice);

  sampledDepthMask = mod.abiContract.has_value() ? mod.abiContract->sampledDepthUsedMask : 0u;
  shadowCompareMask = mod.abiContract.has_value() ? mod.abiContract->shadowCompareUsedMask : 0u;
  halfSampleMask = mod.abiContract.has_value() ? mod.abiContract->halfSampleSafeMask : 0u;
  fetch4UsedMask = mod.abiContract.has_value() ? mod.abiContract->fetch4SamplerMask : 0u;
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
      if (st->kind == SampleKind::Fetch4 && st->sampler.id < mod.samplers.size()) {
        const u32 sIdx = mod.samplers[st->sampler.id].index;
        if (sIdx < 16u) fetch4UsedMask |= (1u << sIdx);
      }
    }
  }
  auto llvmTexPtrTy = [&](core::TextureType tt, bool isDepth = false) -> u32 {
    if (isDepth) return depth2dPtrTy;
    switch (tt) {
      case core::TextureType::Cube:
        return texCubePtrTy;
      case core::TextureType::Volume:
        return tex3dPtrTy;
      case core::TextureType::TwoD:
      case core::TextureType::Array2D:
      default:
        return tex2dPtrTy;
    }
  };
  auto airTexArgTypeName = [&](core::TextureType tt, bool isDepth = false,
                               bool isHalf = false) -> const char* {
    if (isDepth) return "depth2d<float, access::sample>";
    switch (tt) {
      case core::TextureType::Cube:
        return isHalf ? "texturecube<half, access::sample>" : "texturecube<float, access::sample>";
      case core::TextureType::Volume:
        return isHalf ? "texture3d<half, access::sample>" : "texture3d<float, access::sample>";
      case core::TextureType::TwoD:
      case core::TextureType::Array2D:
      default:
        return isHalf ? "texture2d<half, access::sample>" : "texture2d<float, access::sample>";
    }
  };
  (void)f16x3Ty;

  // Pre-register scratch array types in builder type table.
  scratchArrayTys.assign(mod.scratches.size(), kInvalidId);
  for (size_t s = 0; s < mod.scratches.size(); ++s) {
    if (mod.scratches[s].count == 0u) {
      return std::string("zero-sized scratch array in SSA IR");
    }
    scratchArrayTys[s] = b.getArrayTy(f32x4Ty, mod.scratches[s].count);
    (void)b.getPointerTy(scratchArrayTys[s], 0ull);
  }
  if (!mod.scratches.empty()) {
    (void)b.getPointerTy(f32x4Ty, 0ull);
  }

  for (const auto& bb : mod.blocks) {
    if (std::holds_alternative<Return>(bb.terminator)) {
      continue;
    }
    for (u32 instIdx : bb.instIndices) {
      if (instIdx >= mod.instructions.size()) continue;
      const auto& inst = mod.instructions[instIdx];
      if (!inst.dead && std::holds_alternative<StoreOutput>(inst.payload)) {
        return std::string("non-return block contains StoreOutput");
      }
    }
  }

  if (mod.abiContract.has_value()) {
    const auto& abi = *mod.abiContract;
    if (abi.forceFullscreenVertex || abi.forceFragmentColor || abi.fragmentDebugMode != 0u ||
        abi.sanitizeNonFinite) {
      return std::string("shader debug override uses MSL emitter");
    }
  }
  {
    u32 clipDistCount = 0u;
    for (const auto& o : mod.outputs) {
      if (o.semantic == OutputSemantic::ClipDistance) ++clipDistCount;
    }
    if (clipDistCount > 1u) {
      return std::string("multi-clip-plane array uses MSL emitter");
    }
  }

  isRawBufferPull = isVs && mod.abiContract.has_value() &&
                    mod.abiContract->vertexFetchMode == VertexFetchMode::RawBufferPull;
  i8DevPtrTy = isRawBufferPull ? b.getPointerTy(b.i8Ty, kAddrSpaceDevice) : kInvalidId;
  i16DevPtrTy = isRawBufferPull ? b.getPointerTy(b.i16Ty, kAddrSpaceDevice) : kInvalidId;
  i32DevPtrTy = isRawBufferPull ? b.getPointerTy(b.i32Ty, kAddrSpaceDevice) : kInvalidId;
  f16DevPtrTy = isRawBufferPull ? b.getPointerTy(b.f16Ty, kAddrSpaceDevice) : kInvalidId;
  f32DevPtrTy = isRawBufferPull ? b.getPointerTy(b.f32Ty, kAddrSpaceDevice) : kInvalidId;

  useDirectBanks = mod.abiContract.has_value() && ((isVs && mod.abiContract->usesVsBankedFloat) ||
                                                   (!isVs && mod.abiContract->usesPsBankedFloat));
  useCompactInt = mod.abiContract.has_value() && mod.abiContract->usesCompactIntConsts;
  bankCount = isVs ? uniform::kVsDirectBankCount : uniform::kPsConstBankCount;
  bankBaseSlot = isVs ? uniform::kVsConstBankDirectBaseSlot : uniform::kPsConstBankDirectBaseSlot;
  maxConstIdx = isVs ? (core::kMaxVertexConstants - 1u) : (core::kMaxPixelConstants - 1u);

  usesConsts = false;
  activeBankMask = 0u;
  hasDynamicBankLoad = false;
  usesProgVsFixup = false;
  usesFfpVsConsts = false;
  usesFfpPsConsts = false;
  usesSamplerLodBias = false;
  usesDrawVolatile = isRawBufferPull;
  usesFsVolatile = false;
  hasRawClampLoad = false;
  usesFcAlphaTest = false;
  usesFcFog = false;
  fcAlphaTestGvIdx = kInvalidId;
  fcFogGvIdx = kInvalidId;
  mtlbFuncConsts.clear();
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* cf = std::get_if<LoadConstFloat>(&inst.payload)) {
      if (!cf->relAddr.has_value() && !mod.hasRuntimeConstWrites &&
          mod.defFloats.contains(cf->index)) {
        continue;
      }
      if (useDirectBanks) {
        if (cf->relAddr.has_value()) {
          hasDynamicBankLoad = true;
          activeBankMask = (1u << bankCount) - 1u;
        } else {
          const u32 c = std::min(cf->index, maxConstIdx);
          const u32 bi = isVs ? uniform::vsDirectBankForReg(c) : (c >> 5u);
          activeBankMask |= (1u << bi);
        }
      } else {
        usesConsts = true;
        if (cf->relAddr.has_value()) {
          hasDynamicBankLoad = true;
        }
      }
    } else if (std::holds_alternative<LoadConstInt>(inst.payload)) {
      usesConsts = true;
    } else if (std::holds_alternative<LoadConstBool>(inst.payload)) {
      if (isVs)
        usesDrawVolatile = true;
      else
        usesFsVolatile = true;
    } else if (const auto* lru = std::get_if<LoadRuntimeUniform>(&inst.payload)) {
      switch (lru->source) {
        case RuntimeUniformSource::ProgVsFixupConsts:
          usesProgVsFixup = true;
          break;
        case RuntimeUniformSource::FfpVsConsts:
          usesFfpVsConsts = true;
          break;
        case RuntimeUniformSource::FfpPsConsts:
          usesFfpPsConsts = true;
          break;
        case RuntimeUniformSource::SamplerLodBias:
          usesSamplerLodBias = true;
          break;
        case RuntimeUniformSource::DrawVolatile:
          usesDrawVolatile = true;
          break;
        case RuntimeUniformSource::FsVolatile:
          usesFsVolatile = true;
          break;
        default:
          return std::string("unsupported RuntimeUniformSource in AIR emitter");
      }
    } else if (const auto* lfc = std::get_if<LoadFunctionConstant>(&inst.payload)) {
      if (lfc->id == FunctionConstantId::AlphaTestEnable) {
        usesFcAlphaTest = true;
      } else if (lfc->id == FunctionConstantId::FogEnable) {
        usesFcFog = true;
      } else {
        return std::string("unsupported FunctionConstantId in AIR emitter");
      }
    } else if (const auto* lvs = std::get_if<LoadVertexStream>(&inst.payload)) {
      if (!isRawBufferPull || lvs->stream >= 16u) {
        return std::string("invalid LoadVertexStream in AIR emitter");
      }
      if (lvs->d3dType == 9u || lvs->d3dType == 10u || lvs->d3dType == 14u) {
        hasRawClampLoad = true;
      }
    }
  }

  // Build entry function signature:
  //   Params: [inputs..., optional constant float4* buffer(0/3)]
  //   Return: packed struct of outputs (with guaranteed Position for VS or Color0 for PS)
  paramTypes.clear();
  traceParamRoles.clear();
  inputParamIndices.assign(mod.inputs.size(), kInvalidId);
  hasFragPosInput = false;
  fragPosParamIndex = kInvalidId;
  mtlbAttrs.clear();
  useRuntimeSlots = (opts.abiMode == AirAbiMode::RuntimeDirect || mod.abiContract.has_value());

  auto stageInParamLlvmTy = [&](std::optional<u8> d3dType, ValueType irTy) -> u32 {
    if (!d3dType) return llvmTypeForIr(irTy);
    switch (*d3dType) {
      case 5u:  // UBYTE4 -> uint4
      case 7u:  // SHORT4 -> int4
        return i32x4Ty;
      case 6u:  // SHORT2 -> int2
        return i32x2Ty;
      case 13u:  // UDEC3 -> uint (packed 10/10/10)
        return b.i32Ty;
      case 15u:  // FLOAT16_2 -> half2
        return f16x2Ty;
      case 16u:  // FLOAT16_4 -> half4
        return f16x4Ty;
      default:
        return llvmTypeForIr(irTy);
    }
  };
  auto isNonFloatStageInType = [](u8 t) -> bool {
    return t == 5u || t == 6u || t == 7u || t == 13u || t == 15u || t == 16u;
  };
  auto stageInMetallibDataType = [&](std::optional<u8> d3dType) -> u8 {
    if (d3dType && isNonFloatStageInType(*d3dType) &&
        *d3dType < shaders::generated::kVertexDeclFormatTable.size()) {
      return shaders::generated::kVertexDeclFormatTable[*d3dType].airMtlDataType;
    }
    return 0x06u;  // MTLDataTypeFloat4 (Metal auto-pads Float1/2/3 stage_in to float4)
  };
  auto stageInArgTypeName = [&](std::optional<u8> d3dType) -> const char* {
    if (d3dType && isNonFloatStageInType(*d3dType) &&
        *d3dType < shaders::generated::kVertexDeclFormatTable.size()) {
      return shaders::generated::kVertexDeclFormatTable[*d3dType].mslType;
    }
    return "float4";
  };

  auto resolvePsInput = [&](const InputDecl& in) -> PsInputResolution {
    if (isVs) return {PsInputBindingKind::StageInDirect, in.locationIndex};
    if (in.semantic == InputSemantic::VPos) return {PsInputBindingKind::VPos, 0u};
    if (in.semantic == InputSemantic::VFace) return {PsInputBindingKind::VFace, 0u};
    if (in.semantic == InputSemantic::PointCoord) return {PsInputBindingKind::PointCoord, 0u};
    if (!mod.abiContract.has_value()) {
      if (useRuntimeSlots && in.semantic == InputSemantic::Fog) {
        return {PsInputBindingKind::LocnScalarF32, in.locationIndex};
      }
      return {PsInputBindingKind::StageInDirect, in.locationIndex};
    }
    const auto& layout = mod.abiContract->vsOutLayout;
    if (mod.major >= 3u) {
      if (in.usage > shaders::kMaxD3dDeclUsage) {
        return {PsInputBindingKind::ConstZero, 0u};
      }
      const auto resolved = shaders::resolveSm3VaryingSlot(layout, static_cast<u8>(in.usage),
                                                           static_cast<u8>(in.usageIndex));
      switch (resolved.kind) {
        case shaders::ResolvedVaryingKind::SystemPosition:
          return {PsInputBindingKind::VPos, 0u};
        case shaders::ResolvedVaryingKind::SystemPointSize:
          return layout.pointSize
                     ? PsInputResolution{PsInputBindingKind::LocnScalarF32, resolved.locn}
                     : PsInputResolution{PsInputBindingKind::ConstOne, 0u};
        case shaders::ResolvedVaryingKind::LocnFloat4:
          return {PsInputBindingKind::LocnFloat4, resolved.locn};
        case shaders::ResolvedVaryingKind::LocnScalarF32:
          return {PsInputBindingKind::LocnScalarF32, resolved.locn};
        case shaders::ResolvedVaryingKind::FallbackOne:
          return {PsInputBindingKind::ConstOne, 0u};
        case shaders::ResolvedVaryingKind::FallbackZero:
          return {PsInputBindingKind::ConstZero, 0u};
        case shaders::ResolvedVaryingKind::FallbackTexDefault:
          return {PsInputBindingKind::ConstTexDefault, 0u};
      }
    }
    switch (in.semantic) {
      case InputSemantic::Fog:
        return layout.fogFactor ? PsInputResolution{PsInputBindingKind::LocnScalarF32, 10u}
                                : PsInputResolution{PsInputBindingKind::ConstOne, 0u};
      case InputSemantic::PointSize:
        return layout.pointSize ? PsInputResolution{PsInputBindingKind::LocnScalarF32, 11u}
                                : PsInputResolution{PsInputBindingKind::ConstOne, 0u};
      case InputSemantic::Texcoord: {
        const u32 tcIdx = in.registerIndex;
        if (tcIdx < shaders::kMaxVsOutTexcoords && (layout.texcoordMask & (1u << tcIdx)) != 0u) {
          return {PsInputBindingKind::LocnFloat4, shaders::texcoordLocationIndex(tcIdx)};
        }
        return {PsInputBindingKind::ConstTexDefault, 0u};
      }
      case InputSemantic::Color: {
        if (in.registerIndex == 0u) {
          return layout.color ? PsInputResolution{PsInputBindingKind::LocnFloat4, 0u}
                              : PsInputResolution{PsInputBindingKind::ConstOne, 0u};
        }
        if (in.registerIndex == 1u) {
          return layout.secondaryColor ? PsInputResolution{PsInputBindingKind::LocnFloat4, 1u}
                                       : PsInputResolution{PsInputBindingKind::ConstZero, 0u};
        }
        if (in.registerIndex == 3u) {
          return layout.fogFactor ? PsInputResolution{PsInputBindingKind::LocnScalarF32, 10u}
                                  : PsInputResolution{PsInputBindingKind::ConstZero, 0u};
        }
        return {PsInputBindingKind::ConstZero, 0u};
      }
      case InputSemantic::Other: {
        if (in.registerIndex < shaders::kMaxVsOutTexcoords &&
            (layout.texcoordMask & (1u << in.registerIndex)) != 0u) {
          return {PsInputBindingKind::LocnFloat4, shaders::texcoordLocationIndex(in.registerIndex)};
        }
        return {PsInputBindingKind::ConstTexDefault, 0u};
      }
      default:
        return {PsInputBindingKind::ConstZero, 0u};
    }
  };

  std::vector<bool> inputUsedByLiveInst(mod.inputs.size(), false);
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* li = std::get_if<LoadInput>(&inst.payload)) {
      if (li->input.id < inputUsedByLiveInst.size()) {
        inputUsedByLiveInst[li->input.id] = true;
      }
    }
  }
  inputResolutions.assign(mod.inputs.size(), {});
  std::vector<bool> inputOwnsParam(mod.inputs.size(), false);
  std::unordered_map<u32, u32> psLocnToParamIdx;
  for (size_t i = 0; i < mod.inputs.size(); ++i) {
    const auto& in = mod.inputs[i];
    if (isRawBufferPull) {
      continue;
    }
    const auto res = resolvePsInput(in);
    inputResolutions[i] = res;
    if (!isVs) {
      if (mod.abiContract.has_value() && !inputUsedByLiveInst[i]) {
        continue;
      }
      if (res.kind == PsInputBindingKind::ConstZero || res.kind == PsInputBindingKind::ConstOne ||
          res.kind == PsInputBindingKind::ConstTexDefault) {
        continue;
      }
      if (res.kind == PsInputBindingKind::VPos) {
        if (!hasFragPosInput) {
          hasFragPosInput = true;
          fragPosParamIndex = static_cast<u32>(paramTypes.size());
          paramTypes.push_back(f32x4Ty);
          if (traceEnabled) {
            traceParamRoles.push_back(TraceParamRole{
                .kind = TraceParamKind::Input,
                .index = static_cast<u32>(i),
                .kindTag = 1u,
                .lanes = 4u,
            });
          }
          inputOwnsParam[i] = true;
        }
        inputParamIndices[i] = fragPosParamIndex;
      } else if (res.kind == PsInputBindingKind::VFace) {
        inputParamIndices[i] = static_cast<u32>(paramTypes.size());
        paramTypes.push_back(b.i1Ty);
        if (traceEnabled) {
          traceParamRoles.push_back(TraceParamRole{
              .kind = TraceParamKind::Input,
              .index = static_cast<u32>(i),
              .kindTag = 2u,
              .lanes = 1u,
          });
        }
        inputOwnsParam[i] = true;
      } else if (res.kind == PsInputBindingKind::PointCoord) {
        inputParamIndices[i] = static_cast<u32>(paramTypes.size());
        paramTypes.push_back(f32x2Ty);
        if (traceEnabled) {
          traceParamRoles.push_back(TraceParamRole{
              .kind = TraceParamKind::Input,
              .index = static_cast<u32>(i),
              .kindTag = 3u,
              .lanes = 2u,
          });
        }
        inputOwnsParam[i] = true;
      } else if (res.kind == PsInputBindingKind::LocnScalarF32 ||
                 res.kind == PsInputBindingKind::LocnFloat4) {
        if (auto it = psLocnToParamIdx.find(res.locn); it != psLocnToParamIdx.end()) {
          inputParamIndices[i] = it->second;
        } else {
          const u32 pIdx = static_cast<u32>(paramTypes.size());
          psLocnToParamIdx[res.locn] = pIdx;
          inputParamIndices[i] = pIdx;
          inputOwnsParam[i] = true;
          const bool isScalar = (res.kind == PsInputBindingKind::LocnScalarF32);
          paramTypes.push_back(isScalar ? b.f32Ty : f32x4Ty);
          if (traceEnabled) {
            traceParamRoles.push_back(TraceParamRole{
                .kind = TraceParamKind::Input,
                .index = static_cast<u32>(i),
                .kindTag = isScalar ? 5u : 4u,
                .lanes = isScalar ? 1u : 4u,
            });
          }
        }
      } else {
        inputParamIndices[i] = static_cast<u32>(paramTypes.size());
        paramTypes.push_back(llvmTypeForIr(in.type));
        if (traceEnabled) {
          traceParamRoles.push_back(TraceParamRole{
              .kind = TraceParamKind::Input,
              .index = static_cast<u32>(i),
              .kindTag = 0u,
              .lanes = in.type.lanes,
          });
        }
        inputOwnsParam[i] = true;
      }
    } else {
      const bool stageInContract = mod.abiContract.has_value() &&
                                   mod.abiContract->vertexFetchMode == VertexFetchMode::StageIn;
      const bool hasStageInBinding =
          !stageInContract || (in.registerIndex < mod.abiContract->vertexInputs.size() &&
                               mod.abiContract->vertexInputs[in.registerIndex].valid &&
                               mod.abiContract->vertexInputs[in.registerIndex].read);
      if (!hasStageInBinding) {
        // Missing or unread StageIn vertex attribute: omit [[attribute(N)]] so
        // MTL4Compiler does not reject PSOs whose MTLVertexDescriptor omits
        // the slot. LoadInput substitutes float4(0.0f), matching MSL.
        continue;
      }
      const auto d3dType = stageInD3dTypeForInput(in);
      inputParamIndices[i] = static_cast<u32>(paramTypes.size());
      paramTypes.push_back(stageInParamLlvmTy(d3dType, in.type));
      if (traceEnabled) {
        u32 lanes = in.type.lanes;
        if (d3dType) {
          if (*d3dType == 5u || *d3dType == 7u || *d3dType == 16u) {
            lanes = 4u;
          } else if (*d3dType == 6u || *d3dType == 15u) {
            lanes = 2u;
          } else if (*d3dType == 13u) {
            lanes = 1u;
          }
        }
        traceParamRoles.push_back(TraceParamRole{
            .kind = TraceParamKind::Input,
            .index = static_cast<u32>(i),
            .kindTag = 0u,
            .lanes = lanes,
            .d3dType = d3dType,
        });
      }
      inputOwnsParam[i] = true;
      mtlbAttrs.push_back(MetallibVertexAttribute{
          static_cast<u8>(in.locationIndex),
          stageInMetallibDataType(d3dType),
          "in" + std::to_string(in.id.id),
      });
    }
  }
  (void)hasFragPosInput;
  (void)fragPosParamIndex;

  // Fused TBDR subpass tile-color inputs (`float4 [[color(k)]]`) for fragment shaders.
  tileColorParamIndices.fill(kInvalidId);
  if (!isVs && mod.abiContract.has_value()) {
    const auto& abi = *mod.abiContract;
    for (u8 ti = 0u; ti < abi.fusedTileInputCount && ti < abi.fusedTileInputSamplers.size(); ++ti) {
      if (abi.fusedTileInputSamplers[ti] < core::kMaxFragmentSamplers &&
          abi.fusedTileLogicalSlots[ti] < 8u) {
        const u8 slot = abi.fusedTileLogicalSlots[ti];
        if (tileColorParamIndices[slot] == kInvalidId) {
          tileColorParamIndices[slot] = static_cast<u32>(paramTypes.size());
          paramTypes.push_back(f32x4Ty);
          if (traceEnabled) {
            traceParamRoles.push_back(TraceParamRole{
                .kind = TraceParamKind::TileColor,
                .index = slot,
            });
          }
        }
      }
    }
  }

  // RawBufferPull vertex stream buffers + vertex_id / instance_id.
  rawStreamParamIndices.fill(kInvalidId);
  vertexIdParamIndex = kInvalidId;
  instanceIdParamIndex = kInvalidId;
  if (isRawBufferPull) {
    const auto& abi = *mod.abiContract;
    for (u32 s = 0u; s < 16u; ++s) {
      if ((abi.vertexStreamMask & (1u << s)) != 0u) {
        rawStreamParamIndices[s] = static_cast<u32>(paramTypes.size());
        paramTypes.push_back(i8DevPtrTy);
        if (traceEnabled) {
          traceParamRoles.push_back(TraceParamRole{
              .kind = TraceParamKind::RawStream,
              .index = s,
          });
        }
      }
    }
    vertexIdParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(b.i32Ty);
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{.kind = TraceParamKind::VertexId});
    }
    if ((abi.vertexStreamMask & ~1u) != 0u) {
      instanceIdParamIndex = static_cast<u32>(paramTypes.size());
      paramTypes.push_back(b.i32Ty);
      if (traceEnabled) {
        traceParamRoles.push_back(TraceParamRole{.kind = TraceParamKind::InstanceId});
      }
    }
  }

  constPtrParamIndex = kInvalidId;
  if (usesConsts) {
    constPtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{.kind = TraceParamKind::ConstBuf});
    }
  }
  bankParamIndices.fill(kInvalidId);
  for (u32 bi = 0u; bi < bankCount; ++bi) {
    if ((activeBankMask & (1u << bi)) != 0u) {
      bankParamIndices[bi] = static_cast<u32>(paramTypes.size());
      paramTypes.push_back(f32x4ConstPtrTy);
      if (traceEnabled) {
        traceParamRoles.push_back(TraceParamRole{
            .kind = TraceParamKind::ConstBank,
            .index = bi,
        });
      }
    }
  }
  progVsFixupPtrParamIndex = kInvalidId;
  if (usesProgVsFixup) {
    progVsFixupPtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{
          .kind = TraceParamKind::RuntimeUniform,
          .ruSource = RuntimeUniformSource::ProgVsFixupConsts,
      });
    }
  }
  ffpVsPtrParamIndex = kInvalidId;
  if (usesFfpVsConsts) {
    ffpVsPtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{
          .kind = TraceParamKind::RuntimeUniform,
          .ruSource = RuntimeUniformSource::FfpVsConsts,
      });
    }
  }
  ffpPsPtrParamIndex = kInvalidId;
  if (usesFfpPsConsts) {
    ffpPsPtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{
          .kind = TraceParamKind::RuntimeUniform,
          .ruSource = RuntimeUniformSource::FfpPsConsts,
      });
    }
  }
  lodBiasPtrParamIndex = kInvalidId;
  if (usesSamplerLodBias) {
    lodBiasPtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{
          .kind = TraceParamKind::RuntimeUniform,
          .ruSource = RuntimeUniformSource::SamplerLodBias,
      });
    }
  }
  drawVolatilePtrParamIndex = kInvalidId;
  if (usesDrawVolatile) {
    drawVolatilePtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{
          .kind = TraceParamKind::RuntimeUniform,
          .ruSource = RuntimeUniformSource::DrawVolatile,
      });
    }
  }
  fsVolatilePtrParamIndex = kInvalidId;
  if (usesFsVolatile) {
    fsVolatilePtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{
          .kind = TraceParamKind::RuntimeUniform,
          .ruSource = RuntimeUniformSource::FsVolatile,
      });
    }
  }

  texParamIndices.assign(mod.samplers.size(), kInvalidId);
  smpParamIndices.assign(mod.samplers.size(), kInvalidId);
  for (size_t s = 0; s < mod.samplers.size(); ++s) {
    if (fusedTileSlotForSampler(mod.samplers[s].index).has_value()) {
      continue;
    }
    const auto& sd = mod.samplers[s];
    texParamIndices[s] = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(llvmTexPtrTy(sd.textureType, isDepthSampler(sd)));
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{
          .kind = TraceParamKind::Texture,
          .index = sd.index,
          .isDepth = isDepthSampler(sd),
          .isShadow = isShadowCompareSampler(sd),
          .isHalf = isHalfSampler(sd),
          .texType = sd.textureType,
      });
    }
    smpParamIndices[s] = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(samplerPtrTy);
    if (traceEnabled) {
      traceParamRoles.push_back(TraceParamRole{
          .kind = TraceParamKind::Sampler,
          .index = sd.index,
      });
    }
  }

  std::vector<u32> outFieldTypes;
  outFieldIndex.assign(mod.outputs.size(), kInvalidId);
  bool vsHasPosOut = false;
  for (size_t i = 0; i < mod.outputs.size(); ++i) {
    outFieldIndex[i] = static_cast<u32>(outFieldTypes.size());
    outFieldTypes.push_back(llvmTypeForIr(mod.outputs[i].type));
    if (isVs && mod.outputs[i].semantic == OutputSemantic::Position) {
      vsHasPosOut = true;
    }
  }
  extraVsPosField = kInvalidId;
  if (isVs && !vsHasPosOut) {
    extraVsPosField = static_cast<u32>(outFieldTypes.size());
    outFieldTypes.push_back(f32x4Ty);
  }
  extraFsColorField = kInvalidId;
  if (!isVs && outFieldTypes.empty()) {
    extraFsColorField = static_cast<u32>(outFieldTypes.size());
    outFieldTypes.push_back(f32x4Ty);
  }

  outStructTy = b.getStructTy(outFieldTypes, true);
  const u32 entryFnTy = b.getFunctionTy(outStructTy, paramTypes);
  const u32 entryFnIdx = b.addFunction(entryName, entryFnTy, /*isProto=*/false, 0u);

  // Intrinsic helper declarations (declared lazily only when needed).
  intrinsicFnIndices.clear();
  auto getOrDeclareIntrinsic = [&](const std::string& name, u32 retTy,
                                   std::initializer_list<u32> argTys) -> u32 {
    if (auto it = intrinsicFnIndices.find(name); it != intrinsicFnIndices.end()) {
      return it->second;
    }
    std::vector<u32> p(argTys);
    const u32 fnTy = b.getFunctionTy(retTy, p);
    const u32 fnIdx = b.addFunction(name, fnTy, /*isProto=*/true, 0u);
    return intrinsicFnIndices[name] = fnIdx;
  };

  // Compute per-instruction demanded-lane narrowing plan before declaring
  // intrinsics or interning constants so every narrowed op/intrinsic/constant
  // gets its exact LLVM type and value ID before emitBody().
  computeNarrowPlans();

  // Format-proven lossless I/O FP16 (`halfSampleSafeMask` / `halfColorOutputMask`)
  // and certified `_pp` selective FP16 ALU clusters (`DXMT9_PP_FP16`, spec.md §4).
  // Pre-scan IR instructions so every required intrinsic declaration is added
  // to `b.functions` BEFORE constants and metadata value IDs are finalized!
  hasAnyLiveFloat16 = false;
  for (const auto& out : mod.outputs) {
    if (out.type.scalar == ScalarType::Float16) hasAnyLiveFloat16 = true;
  }
  for (u32 instIdx = 0; instIdx < mod.instructions.size(); ++instIdx) {
    const auto& inst = mod.instructions[instIdx];
    if (inst.dead) continue;
    if (inst.type.scalar == ScalarType::Float16) hasAnyLiveFloat16 = true;
    const u32 irTy = emittedLlvmTypeForInst(instIdx);
    const std::string suffix = floatSuffixForInst(instIdx);
    std::visit(
        Overloaded{
            [&](const UnaryOp& u) {
              switch (u.op) {
                case UnaryKind::Abs:
                  getOrDeclareIntrinsic("air.fabs" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Rsq: {
                  getOrDeclareIntrinsic("air.fast_rsqrt" + suffix, irTy, {irTy});
                  const u8 eff = emittedMaskForInst(instIdx);
                  if (opts.fastMath && !ir::isProvenLowerBoundAtLeast(mod, u.src, eff, 1.0e-6f) &&
                      ir::isProvenLowerBoundAtLeast(mod, u.src, eff, 0.0f)) {
                    getOrDeclareIntrinsic("air.fast_fmin" + suffix, irTy, {irTy, irTy});
                  }
                  break;
                }
                case UnaryKind::Sqrt:
                  getOrDeclareIntrinsic("air.fast_sqrt" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Exp2:
                  getOrDeclareIntrinsic("air.fast_exp2" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Exp:
                  getOrDeclareIntrinsic("air.fast_exp2" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Log2:
                  getOrDeclareIntrinsic("air.fast_log2" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Frc:
                  getOrDeclareIntrinsic("air.fast_fract" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Sin:
                  getOrDeclareIntrinsic("air.fast_sin" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Cos:
                  getOrDeclareIntrinsic("air.fast_cos" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Floor:
                  getOrDeclareIntrinsic("air.fast_floor" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Round:
                  getOrDeclareIntrinsic("air.fast_round" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Saturate:
                  getOrDeclareIntrinsic("air.saturate" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Ddx:
                  getOrDeclareIntrinsic("air.dfdx" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Ddy:
                  getOrDeclareIntrinsic("air.dfdy" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::FloatToInt: {
                  const u32 srcLanes = mod.instructions[u.src.id].type.lanes;
                  const u32 srcF32Ty = b.getVectorTy(b.f32Ty, srcLanes);
                  const std::string srcSuffix = floatVecSuffix(srcLanes);
                  getOrDeclareIntrinsic("air.fast_round" + srcSuffix, srcF32Ty, {srcF32Ty});
                  break;
                }
                case UnaryKind::Sgn:
                case UnaryKind::Neg:
                case UnaryKind::Rcp:
                case UnaryKind::CastF32ToF16:
                case UnaryKind::CastF16ToF32:
                case UnaryKind::IntToFloat:
                case UnaryKind::Not:
                  break;
              }
            },
            [&](const BinaryOp& bin) {
              switch (bin.op) {
                case BinaryKind::Min:
                  getOrDeclareIntrinsic("air.fast_fmin" + suffix, irTy, {irTy, irTy});
                  break;
                case BinaryKind::Max:
                  getOrDeclareIntrinsic("air.fast_fmax" + suffix, irTy, {irTy, irTy});
                  break;
                case BinaryKind::Pow: {
                  bool rhsIsHalf = false;
                  bool rhsIsNegHalf = false;
                  bool rhsIsNegThreeHalves = false;
                  if (const auto* rhsInst = mod.getInst(bin.rhs)) {
                    if (const auto* cf = std::get_if<ConstFloat>(&rhsInst->payload)) {
                      rhsIsHalf = (cf->value == 0.5f);
                      rhsIsNegHalf = (cf->value == -0.5f);
                      rhsIsNegThreeHalves = (cf->value == -1.5f);
                    } else if (const auto* cf4 = std::get_if<ConstFloat4>(&rhsInst->payload)) {
                      const u8 lanes = inst.type.lanes;
                      rhsIsHalf = (lanes != 0u);
                      rhsIsNegHalf = (lanes != 0u);
                      rhsIsNegThreeHalves = (lanes != 0u);
                      for (u8 k = 0; k < lanes && k < 4u; ++k) {
                        if (cf4->value[k] != 0.5f) rhsIsHalf = false;
                        if (cf4->value[k] != -0.5f) rhsIsNegHalf = false;
                        if (cf4->value[k] != -1.5f) rhsIsNegThreeHalves = false;
                      }
                    }
                  }
                  if (rhsIsHalf) {
                    getOrDeclareIntrinsic("air.fabs" + suffix, irTy, {irTy});
                    getOrDeclareIntrinsic("air.fast_sqrt" + suffix, irTy, {irTy});
                  } else if (rhsIsNegHalf || rhsIsNegThreeHalves) {
                    getOrDeclareIntrinsic("air.fabs" + suffix, irTy, {irTy});
                    getOrDeclareIntrinsic("air.fast_rsqrt" + suffix, irTy, {irTy});
                  } else {
                    getOrDeclareIntrinsic("air.fast_log2" + suffix, irTy, {irTy});
                    getOrDeclareIntrinsic("air.fast_exp2" + suffix, irTy, {irTy});
                  }
                  break;
                }
                case BinaryKind::Dp2:
                  if (inst.type.scalar == ScalarType::Float16) {
                    getOrDeclareIntrinsic("air.dot.v2f16", b.f16Ty, {f16x2Ty, f16x2Ty});
                  } else {
                    getOrDeclareIntrinsic("air.dot.v2f32", b.f32Ty, {f32x2Ty, f32x2Ty});
                  }
                  break;
                case BinaryKind::Dp3:
                  if (inst.type.scalar == ScalarType::Float16) {
                    getOrDeclareIntrinsic("air.dot.v3f16", b.f16Ty, {f16x3Ty, f16x3Ty});
                  } else {
                    getOrDeclareIntrinsic("air.dot.v3f32", b.f32Ty, {f32x3Ty, f32x3Ty});
                  }
                  break;
                case BinaryKind::Dp4:
                  if (inst.type.scalar == ScalarType::Float16) {
                    getOrDeclareIntrinsic("air.dot.v4f16", b.f16Ty, {f16x4Ty, f16x4Ty});
                  } else {
                    getOrDeclareIntrinsic("air.dot.v4f32", b.f32Ty, {f32x4Ty, f32x4Ty});
                  }
                  break;
                default:
                  break;
              }
            },
            [&](const TernaryOp& t) {
              if (t.op == TernaryKind::Mad || t.op == TernaryKind::Lrp) {
                getOrDeclareIntrinsic("air.fma" + suffix, irTy, {irTy, irTy, irTy});
              } else if (t.op == TernaryKind::Dp2Add) {
                if (inst.type.scalar == ScalarType::Float16) {
                  getOrDeclareIntrinsic("air.dot.v2f16", b.f16Ty, {f16x2Ty, f16x2Ty});
                } else {
                  const u32 v2Ty = b.getVectorTy(b.f32Ty, 2u);
                  getOrDeclareIntrinsic("air.dot.v2f32", b.f32Ty, {v2Ty, v2Ty});
                }
              }
            },
            [&](const SampleTex& st) {
              const auto& sd = mod.samplers[st.sampler.id];
              if (fusedTileSlotForSampler(sd.index).has_value()) {
                return;
              }
              const auto tt = sd.textureType;
              const bool isDepth = isDepthSampler(sd);
              const bool isShadowCompare = isShadowCompareSampler(sd);
              const bool isHalf = isHalfSampler(sd);
              const u32 tPtr = llvmTexPtrTy(tt, isDepth);
              const u32 resTy =
                  isDepth ? depthSampleResultTy : (isHalf ? halfSampleResultTy : sampleResultTy);
              const std::string retSuffix = isDepth ? ".f32" : (isHalf ? ".v4f16" : ".v4f32");
              if (st.kind == SampleKind::Fetch4 && tt == core::TextureType::TwoD) {
                const std::string suffix = isDepth ? "depth_2d" : "texture_2d";
                getOrDeclareIntrinsic("air.get_width_" + suffix, b.i32Ty, {tPtr, b.i32Ty});
                getOrDeclareIntrinsic("air.get_height_" + suffix, b.i32Ty, {tPtr, b.i32Ty});
                if (isDepth) {
                  getOrDeclareIntrinsic(
                      "air.gather_depth_2d.v4f32", sampleResultTy,
                      {tPtr, samplerPtrTy, b.i32Ty, f32x2Ty, b.i1Ty, i32x2Ty, b.i32Ty});
                } else {
                  getOrDeclareIntrinsic(
                      "air.gather_texture_2d.v4f32", sampleResultTy,
                      {tPtr, samplerPtrTy, f32x2Ty, b.i1Ty, i32x2Ty, b.i32Ty, b.i32Ty});
                }
                return;
              }
              if (isShadowCompare) {
                getOrDeclareIntrinsic("air.saturate.f32", b.f32Ty, {b.f32Ty});
                getOrDeclareIntrinsic("air.sample_compare_depth_2d.f32", depthSampleResultTy,
                                      {tPtr, samplerPtrTy, b.i32Ty, f32x2Ty, b.f32Ty, b.i1Ty,
                                       i32x2Ty, b.i1Ty, b.f32Ty, b.f32Ty, b.i32Ty});
                return;
              }
              const std::string base = std::string("air.sample_") + airTexSuffix(tt, isDepth);
              if (st.kind == SampleKind::Grad) {
                if (tt == core::TextureType::Cube) {
                  getOrDeclareIntrinsic(
                      base + "_grad" + retSuffix, resTy,
                      {tPtr, samplerPtrTy, f32x3Ty, f32x3Ty, f32x3Ty, b.f32Ty, b.i32Ty});
                } else if (tt == core::TextureType::Volume) {
                  getOrDeclareIntrinsic(base + "_grad" + retSuffix, resTy,
                                        {tPtr, samplerPtrTy, f32x3Ty, f32x3Ty, f32x3Ty, b.f32Ty,
                                         b.i1Ty, i32x3Ty, b.i32Ty});
                } else if (isDepth) {
                  getOrDeclareIntrinsic(base + "_grad" + retSuffix, resTy,
                                        {tPtr, samplerPtrTy, b.i32Ty, f32x2Ty, f32x2Ty, f32x2Ty,
                                         b.f32Ty, b.i1Ty, i32x2Ty, b.i32Ty});
                } else {
                  getOrDeclareIntrinsic(base + "_grad" + retSuffix, resTy,
                                        {tPtr, samplerPtrTy, f32x2Ty, f32x2Ty, f32x2Ty, b.f32Ty,
                                         b.i1Ty, i32x2Ty, b.i32Ty});
                }
              } else {
                if (tt == core::TextureType::Cube) {
                  getOrDeclareIntrinsic(
                      base + retSuffix, resTy,
                      {tPtr, samplerPtrTy, f32x3Ty, b.i1Ty, b.f32Ty, b.f32Ty, b.i32Ty});
                } else if (tt == core::TextureType::Volume) {
                  getOrDeclareIntrinsic(base + retSuffix, resTy,
                                        {tPtr, samplerPtrTy, f32x3Ty, b.i1Ty, i32x3Ty, b.i1Ty,
                                         b.f32Ty, b.f32Ty, b.i32Ty});
                } else if (isDepth) {
                  getOrDeclareIntrinsic(base + retSuffix, resTy,
                                        {tPtr, samplerPtrTy, b.i32Ty, f32x2Ty, b.i1Ty, i32x2Ty,
                                         b.i1Ty, b.f32Ty, b.f32Ty, b.i32Ty});
                } else {
                  getOrDeclareIntrinsic(base + retSuffix, resTy,
                                        {tPtr, samplerPtrTy, f32x2Ty, b.i1Ty, i32x2Ty, b.i1Ty,
                                         b.f32Ty, b.f32Ty, b.i32Ty});
                }
              }
            },
            [&](const Discard&) { getOrDeclareIntrinsic("air.discard_fragment", b.voidTy, {}); },
            [&](const auto&) {},
        },
        inst.payload);
  }
  if (hasRawClampLoad) {
    getOrDeclareIntrinsic("air.fast_fmin.f32", b.f32Ty, {b.f32Ty, b.f32Ty});
    getOrDeclareIntrinsic("air.fast_fmax.f32", b.f32Ty, {b.f32Ty, b.f32Ty});
  }

  // Reserve useful constants before emitting function body.
  cZeroF32 = b.getOrAddConstFloat(0.0f);
  cOneF32 = b.getOrAddConstFloat(1.0f);
  cNegOneF32 = b.getOrAddConstFloat(-1.0f);
  cFltMaxF32 = b.getOrAddConstFloat(3.402823466e+38f);
  cNegFltMaxF32 = b.getOrAddConstFloat(-3.402823466e+38f);
  cInv255F32 = b.getOrAddConstFloat(1.0f / 255.0f);
  cInv32767F32 = b.getOrAddConstFloat(1.0f / 32767.0f);
  cInv65535F32 = b.getOrAddConstFloat(1.0f / 65535.0f);
  cInv511F32 = b.getOrAddConstFloat(1.0f / 511.0f);
  cFsTri0F32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{-1.0f, -1.0f, 0.0f, 1.0f});
  cFsTri1F32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{3.0f, -1.0f, 0.0f, 1.0f});
  cFsTri2F32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{-1.0f, 3.0f, 0.0f, 1.0f});
  (void)cNegOneF32;
  (void)cInv255F32;
  (void)cInv32767F32;
  (void)cInv65535F32;
  (void)cInv511F32;
  (void)cFsTri0F32x4;
  (void)cFsTri1F32x4;
  (void)cFsTri2F32x4;
  cFetch4OfsF32x2 = b.getOrAddConstFloatVec(std::array<float, 2>{0.498046875f, 0.498046875f});
  cLog2EF32 = b.getOrAddConstFloat(1.4426950408889634f);
  cLog2EF32x2 =
      b.getOrAddConstFloatVec(std::array<float, 2>{1.4426950408889634f, 1.4426950408889634f});
  cLog2EF32x3 = b.getOrAddConstFloatVec(
      std::array<float, 3>{1.4426950408889634f, 1.4426950408889634f, 1.4426950408889634f});
  cLog2EF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{
      1.4426950408889634f, 1.4426950408889634f, 1.4426950408889634f, 1.4426950408889634f});
  cNegZeroF32 = b.getOrAddConstFloat(-0.0f);
  cNegZeroF32x2 = b.getOrAddConstFloatVec(std::array<float, 2>{-0.0f, -0.0f});
  cNegZeroF32x3 = b.getOrAddConstFloatVec(std::array<float, 3>{-0.0f, -0.0f, -0.0f});
  cZeroF32x2 = b.getOrAddConstFloatVec(std::array<float, 2>{0.0f, 0.0f});
  cZeroF32x3 = b.getOrAddConstFloatVec(std::array<float, 3>{0.0f, 0.0f, 0.0f});
  cZeroF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f});
  cOneF32x2 = b.getOrAddConstFloatVec(std::array<float, 2>{1.0f, 1.0f});
  cOneF32x3 = b.getOrAddConstFloatVec(std::array<float, 3>{1.0f, 1.0f, 1.0f});
  cOneF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{1.0f, 1.0f, 1.0f, 1.0f});
  cFltMaxF32x2 = b.getOrAddConstFloatVec(std::array<float, 2>{3.402823466e+38f, 3.402823466e+38f});
  cFltMaxF32x3 = b.getOrAddConstFloatVec(
      std::array<float, 3>{3.402823466e+38f, 3.402823466e+38f, 3.402823466e+38f});
  cFltMaxF32x4 = b.getOrAddConstFloatVec(
      std::array<float, 4>{3.402823466e+38f, 3.402823466e+38f, 3.402823466e+38f, 3.402823466e+38f});
  cNegFltMaxF32x2 =
      b.getOrAddConstFloatVec(std::array<float, 2>{-3.402823466e+38f, -3.402823466e+38f});
  cNegFltMaxF32x3 = b.getOrAddConstFloatVec(
      std::array<float, 3>{-3.402823466e+38f, -3.402823466e+38f, -3.402823466e+38f});
  cNegFltMaxF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{
      -3.402823466e+38f, -3.402823466e+38f, -3.402823466e+38f, -3.402823466e+38f});
  cNegOneF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{-1.0f, -1.0f, -1.0f, -1.0f});
  cHalfF32x2 = b.getOrAddConstFloatVec(std::array<float, 2>{0.5f, 0.5f});
  cHalfF32x3 = b.getOrAddConstFloatVec(std::array<float, 3>{0.5f, 0.5f, 0.5f});
  cHalfF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{0.5f, 0.5f, 0.5f, 0.5f});
  cNegZeroF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{-0.0f, -0.0f, -0.0f, -0.0f});
  cPosInitF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f});
  cUndefF32x2 = b.getOrAddConstUndef(f32x2Ty);
  cUndefF32x3 = b.getOrAddConstUndef(f32x3Ty);
  cUndefF32x4 = b.getOrAddConstUndef(f32x4Ty);
  if (hasAnyLiveFloat16) {
    constexpr u16 kZeroH = 0x0000u;
    constexpr u16 kOneH = 0x3c00u;
    constexpr u16 kHalfH = 0x3800u;
    constexpr u16 kNegZeroH = 0x8000u;
    cZeroF16 = b.getOrAddConstHalf(kZeroH);
    cZeroF16x2 = b.getOrAddConstHalfVec(std::array<u16, 2>{kZeroH, kZeroH});
    cZeroF16x3 = b.getOrAddConstHalfVec(std::array<u16, 3>{kZeroH, kZeroH, kZeroH});
    cZeroF16x4 = b.getOrAddConstHalfVec(std::array<u16, 4>{kZeroH, kZeroH, kZeroH, kZeroH});
    cOneF16 = b.getOrAddConstHalf(kOneH);
    cOneF16x2 = b.getOrAddConstHalfVec(std::array<u16, 2>{kOneH, kOneH});
    cOneF16x3 = b.getOrAddConstHalfVec(std::array<u16, 3>{kOneH, kOneH, kOneH});
    cOneF16x4 = b.getOrAddConstHalfVec(std::array<u16, 4>{kOneH, kOneH, kOneH, kOneH});
    cHalfF16 = b.getOrAddConstHalf(kHalfH);
    cHalfF16x2 = b.getOrAddConstHalfVec(std::array<u16, 2>{kHalfH, kHalfH});
    cHalfF16x3 = b.getOrAddConstHalfVec(std::array<u16, 3>{kHalfH, kHalfH, kHalfH});
    cHalfF16x4 = b.getOrAddConstHalfVec(std::array<u16, 4>{kHalfH, kHalfH, kHalfH, kHalfH});
    cNegZeroF16 = b.getOrAddConstHalf(kNegZeroH);
    cNegZeroF16x2 = b.getOrAddConstHalfVec(std::array<u16, 2>{kNegZeroH, kNegZeroH});
    cNegZeroF16x3 = b.getOrAddConstHalfVec(std::array<u16, 3>{kNegZeroH, kNegZeroH, kNegZeroH});
    cNegZeroF16x4 =
        b.getOrAddConstHalfVec(std::array<u16, 4>{kNegZeroH, kNegZeroH, kNegZeroH, kNegZeroH});
    cUndefF16x2 = b.getOrAddConstUndef(f16x2Ty);
    cUndefF16x3 = b.getOrAddConstUndef(f16x3Ty);
    cUndefF16x4 = b.getOrAddConstUndef(f16x4Ty);
  }
  cUndefOutStruct = b.getOrAddConstUndef(outStructTy);
  cZeroI32 = b.getOrAddConstInt(b.i32Ty, 0);
  cOneI32 = b.getOrAddConstInt(b.i32Ty, 1);
  cTwoI32 = b.getOrAddConstInt(b.i32Ty, 2);
  cThreeI32 = b.getOrAddConstInt(b.i32Ty, 3);
  cFourI32 = b.getOrAddConstInt(b.i32Ty, 4);
  cSixI32 = b.getOrAddConstInt(b.i32Ty, 6);
  cEightI32 = b.getOrAddConstInt(b.i32Ty, 8);
  cTenI32 = b.getOrAddConstInt(b.i32Ty, 10);
  cTwelveI32 = b.getOrAddConstInt(b.i32Ty, 12);
  cTwentyI32 = b.getOrAddConstInt(b.i32Ty, 20);
  cTwentyTwoI32 = b.getOrAddConstInt(b.i32Ty, 22);
  cMask10I32 = b.getOrAddConstInt(b.i32Ty, 0x3ff);
  (void)cFourI32;
  (void)cSixI32;
  (void)cEightI32;
  (void)cTenI32;
  (void)cTwelveI32;
  (void)cTwentyI32;
  (void)cTwentyTwoI32;
  (void)cMask10I32;
  cDefaultStrideI32 = cZeroI32;
  cStreamStrideI32.fill(cZeroI32);
  if (isRawBufferPull) {
    const auto& abi = *mod.abiContract;
    cDefaultStrideI32 = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(abi.vertexDefaultStride));
    for (u32 s = 1u; s < 16u; ++s) {
      if ((abi.vertexStreamMask & (1u << s)) != 0u) {
        cStreamStrideI32[s] =
            b.getOrAddConstInt(b.i32Ty, static_cast<i64>(abi.vertexStreamStrides[s]));
      }
    }
  }
  cZeroI32x2 = b.getOrAddConstIntVec(std::array<i32, 2>{0, 0});
  cZeroI32x3 = b.getOrAddConstIntVec(std::array<i32, 3>{0, 0, 0});
  cFetch4ZxywI32x4 = b.getOrAddConstIntVec(std::array<i32, 4>{2, 0, 1, 3});
  cFiveI32 = b.getOrAddConstInt(b.i32Ty, 5);
  cSevenI32 = b.getOrAddConstInt(b.i32Ty, 7);
  cThirtyOneI32 = b.getOrAddConstInt(b.i32Ty, 31);
  cThirtyTwoI32 = b.getOrAddConstInt(b.i32Ty, 32);
  cMaxConstIdxI32 = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(maxConstIdx));
  for (u32 bi = 0u; bi < bankCount; ++bi) {
    cBankIdxI32[bi] = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(bi));
  }
  (void)cSevenI32;
  (void)cThirtyTwoI32;
  defFloatDynConsts.clear();
  if (hasDynamicBankLoad && !mod.hasRuntimeConstWrites && !mod.defFloats.empty()) {
    for (const auto& [k, v] : mod.defFloats) {
      defFloatDynConsts.push_back(
          {b.getOrAddConstInt(b.i32Ty, static_cast<i64>(k)), b.getOrAddConstFloatVec(v)});
    }
  }
  cTrueI1 = b.getOrAddConstInt(b.i1Ty, 1);
  cFalseI1 = b.getOrAddConstInt(b.i1Ty, 0);
  cUndefI1Vec[0] = b.getOrAddConstUndef(b.getVectorTy(b.i1Ty, 2u));
  cUndefI1Vec[1] = b.getOrAddConstUndef(b.getVectorTy(b.i1Ty, 3u));
  cUndefI1Vec[2] = b.getOrAddConstUndef(boolx4Ty);
  cUndefI32Vec[0] = b.getOrAddConstUndef(i32x2Ty);
  cUndefI32Vec[1] = b.getOrAddConstUndef(b.getVectorTy(b.i32Ty, 3u));
  cUndefI32Vec[2] = b.getOrAddConstUndef(i32x4Ty);
  scratchMaxIdxConstIdx.assign(mod.scratches.size(), kInvalidId);
  for (size_t s = 0; s < mod.scratches.size(); ++s) {
    scratchMaxIdxConstIdx[s] =
        b.getOrAddConstInt(b.i32Ty, static_cast<i64>(mod.scratches[s].count - 1u));
    for (u32 j = 0; j < mod.scratches[s].count; ++j) {
      (void)b.getOrAddConstInt(b.i32Ty, static_cast<i64>(j));
    }
  }
  (void)i32x4Ty;
  (void)boolx4Ty;
  (void)cZeroF32x4;
  (void)cNegOneF32x4;
  (void)cOneI32;
  (void)cTwoI32;
  (void)cThreeI32;
  (void)cZeroI32x2;
  (void)cZeroI32x3;
  (void)cMaxConstIdxI32;

  // Pre-intern all IR scalar/vector constants and shuffle masks so constants
  // block is complete before FUNCTION_BLOCK emission.
  irConstToConstIdx.assign(mod.instructions.size(), kInvalidId);
  swizzleMaskConstIdx.assign(mod.instructions.size(), kInvalidId);
  loadConstIdxConstIdx.assign(mod.instructions.size(), kInvalidId);
  writeMaskShuffleConstIdx.assign(mod.instructions.size(), kInvalidId);
  crsShuffleCache.clear();
  narrowShuffleCache.clear();

  auto internFloat4ForMask = [&](const std::array<float, 4>& v, u8 mask) -> u32 {
    const u8 cnt = laneCountForMask(mask);
    if (cnt == 1u) {
      return b.getOrAddConstFloat(v[static_cast<size_t>(std::countr_zero(mask))]);
    }
    std::vector<float> packed;
    packed.reserve(cnt);
    for (u8 c = 0u; c < 4u; ++c) {
      if ((mask & (1u << c)) != 0u) {
        packed.push_back(v[c]);
      }
    }
    return b.getOrAddConstFloatVec(packed);
  };

  auto internHalf4ForMask = [&](const std::array<float, 4>& v, u8 mask) -> u32 {
    const u8 cnt = laneCountForMask(mask);
    if (cnt == 1u) {
      return b.getOrAddConstHalf(
          ir::floatToHalfBits(v[static_cast<size_t>(std::countr_zero(mask))]));
    }
    std::vector<u16> packed;
    packed.reserve(cnt);
    for (u8 c = 0u; c < 4u; ++c) {
      if ((mask & (1u << c)) != 0u) {
        packed.push_back(ir::floatToHalfBits(v[c]));
      }
    }
    return b.getOrAddConstHalfVec(packed);
  };

  for (u32 i = 0; i < mod.instructions.size(); ++i) {
    const auto& inst = mod.instructions[i];
    if (inst.dead) continue;
    const u8 eff = emittedMaskForInst(i);
    std::visit(
        Overloaded{
            [&](const ConstFloat& x) {
              irConstToConstIdx[i] = (inst.type.scalar == ScalarType::Float16)
                                         ? b.getOrAddConstHalf(ir::floatToHalfBits(x.value))
                                         : b.getOrAddConstFloat(x.value);
            },
            [&](const ConstFloat4& x) {
              irConstToConstIdx[i] = (inst.type.scalar == ScalarType::Float16)
                                         ? internHalf4ForMask(x.value, eff)
                                         : internFloat4ForMask(x.value, eff);
            },
            [&](const ConstInt& x) { irConstToConstIdx[i] = b.getOrAddConstInt(b.i32Ty, x.value); },
            [&](const ConstUInt& x) {
              irConstToConstIdx[i] = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(x.value));
            },
            [&](const ConstBool& x) { irConstToConstIdx[i] = x.value ? cTrueI1 : cFalseI1; },
            [&](const LoadConstFloat& x) {
              if (!x.relAddr.has_value() && !mod.hasRuntimeConstWrites) {
                if (auto it = mod.defFloats.find(x.index); it != mod.defFloats.end()) {
                  irConstToConstIdx[i] = internFloat4ForMask(it->second, eff);
                  return;
                }
              }
              const u32 effectiveIdx =
                  (useDirectBanks && !x.relAddr.has_value())
                      ? (isVs ? uniform::vsDirectBankLocalOffset(std::min(x.index, maxConstIdx))
                              : (std::min(x.index, maxConstIdx) & 31u))
                      : x.index;
              loadConstIdxConstIdx[i] = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(effectiveIdx));
            },
            [&](const LoadConstInt& x) {
              const u32 baseF4 = useCompactInt ? 0u : (isVs ? 256u : 224u);
              loadConstIdxConstIdx[i] =
                  b.getOrAddConstInt(b.i32Ty, static_cast<i64>(baseF4 + x.index));
            },
            [&](const LoadConstBool& x) {
              loadConstIdxConstIdx[i] =
                  b.getOrAddConstInt(b.i32Ty, static_cast<i64>(x.index & 31u));
            },
            [&](const LoadRuntimeUniform& x) {
              u32 f4Idx = 0u;
              switch (x.field) {
                case RuntimeUniformField::ProgVsClipPlanes:
                  f4Idx = x.index;
                  break;
                case RuntimeUniformField::ProgVsHalfPixelFixup:
                case RuntimeUniformField::ProgVsClipPlaneMask:
                case RuntimeUniformField::ProgVsPointSize:
                  f4Idx = 6u;
                  break;
                case RuntimeUniformField::ProgVsPointSizeMin:
                case RuntimeUniformField::ProgVsPointSizeMax:
                  f4Idx = 7u;
                  break;
                case RuntimeUniformField::FfpPsFogStart:
                case RuntimeUniformField::FfpPsFogEnd:
                case RuntimeUniformField::FfpPsFogDensity:
                  f4Idx = 9u;
                  break;
                case RuntimeUniformField::FfpPsFogMode:
                case RuntimeUniformField::FfpPsFogSource:
                  f4Idx = 10u;
                  break;
                case RuntimeUniformField::FfpPsTextureFactor:
                  f4Idx = 0u;
                  break;
                case RuntimeUniformField::FfpPsStageConstant:
                  f4Idx = 1u + static_cast<u32>(x.index);
                  break;
                case RuntimeUniformField::FfpVsScalarU32:
                  f4Idx = static_cast<u32>(x.index) / 4u;
                  break;
                case RuntimeUniformField::FfpPsBumpEnvMat:
                  f4Idx = 11u + static_cast<u32>(x.index);
                  break;
                case RuntimeUniformField::FfpPsBumpEnvLum:
                  f4Idx = 19u + static_cast<u32>(x.index) / 2u;
                  break;
                case RuntimeUniformField::FfpPsFogColor:
                  f4Idx = 23u;
                  break;
                case RuntimeUniformField::SamplerLodBiasValue:
                  f4Idx = static_cast<u32>(x.index) / 4u;
                  break;
                case RuntimeUniformField::DrawVolatileVertexBaseIndex:
                case RuntimeUniformField::DrawVolatileVertexStreamOffset:
                case RuntimeUniformField::DrawVolatileVertexStreamStride:
                case RuntimeUniformField::DrawVolatileVsBoolMask:
                  f4Idx = 0u;
                  break;
                case RuntimeUniformField::DrawVolatileStreamInstanceDivisor:
                  f4Idx = 1u + static_cast<u32>(x.index) / 4u;
                  break;
                case RuntimeUniformField::FsVolatileAlphaTest:
                case RuntimeUniformField::FsVolatileAlphaRef:
                case RuntimeUniformField::FsVolatileSampleMask:
                case RuntimeUniformField::FsVolatilePsBoolMask:
                  f4Idx = 0u;
                  break;
                case RuntimeUniformField::RawFloat4:
                  f4Idx = static_cast<u32>(x.index);
                  break;
                default:
                  f4Idx = 0u;
                  break;
              }
              loadConstIdxConstIdx[i] = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(f4Idx));
            },
            [&](const Swizzle& x) {
              const u8 srcMask = emittedMaskForInst(x.src.id);
              const u8 outCnt = laneCountForMask(eff);
              if (emittedLanesForInst(x.src.id) > 1u && outCnt > 1u) {
                std::vector<i32> lanes;
                lanes.reserve(outCnt);
                for (u8 c = 0u; c < x.outLanes; ++c) {
                  if ((eff & (1u << c)) != 0u) {
                    lanes.push_back(static_cast<i32>(compactLaneIndex(srcMask, x.lanes[c])));
                  }
                }
                swizzleMaskConstIdx[i] = b.getOrAddConstIntVec(lanes);
              }
            },
            [&](const WriteMaskMerge& x) {
              const u8 baseWant = static_cast<u8>(eff & static_cast<u8>(~x.mask));
              const u8 valWant = static_cast<u8>(eff & x.mask);
              if (baseWant == 0u) {
                (void)registerNarrowShuffle(emittedMaskForInst(x.value.id), eff);
              } else if (valWant == 0u) {
                (void)registerNarrowShuffle(emittedMaskForInst(x.base.id), eff);
              } else {
                const u8 bLanes = emittedLanesForInst(x.base.id);
                const u8 vLanes = emittedLanesForInst(x.value.id);
                if (bLanes == vLanes && bLanes > 1u) {
                  const u8 bMask = emittedMaskForInst(x.base.id);
                  const u8 vMask = emittedMaskForInst(x.value.id);
                  std::vector<i32> mask;
                  mask.reserve(laneCountForMask(eff));
                  for (u8 c = 0u; c < 4u; ++c) {
                    if ((eff & (1u << c)) == 0u) continue;
                    if ((x.mask & (1u << c)) != 0u) {
                      mask.push_back(static_cast<i32>(bLanes + compactLaneIndex(vMask, c)));
                    } else {
                      mask.push_back(static_cast<i32>(compactLaneIndex(bMask, c)));
                    }
                  }
                  writeMaskShuffleConstIdx[i] = b.getOrAddConstIntVec(mask);
                }
              }
            },
            [&](const UnaryOp& u) {
              if (mod.instructions[u.src.id].type.isFloat() && isNarrowableInst(i)) {
                (void)registerNarrowShuffle(emittedMaskForInst(u.src.id), eff);
              }
            },
            [&](const BinaryOp& bin) {
              if (bin.op == BinaryKind::Crs) {
                // Pre-create shuffle masks for cross product: (1,2,0) and (2,0,1).
                crsShuffleCache[0] = b.getOrAddConstIntVec(std::array<i32, 3>{1, 2, 0});
                crsShuffleCache[1] = b.getOrAddConstIntVec(std::array<i32, 3>{2, 0, 1});
                (void)registerNarrowShuffle(emittedMaskForInst(bin.lhs.id), 0x7u);
                (void)registerNarrowShuffle(emittedMaskForInst(bin.rhs.id), 0x7u);
              } else if (bin.op == BinaryKind::Dp2) {
                crsShuffleCache[2] = b.getOrAddConstIntVec(std::array<i32, 2>{0, 1});
                (void)registerNarrowShuffle(emittedMaskForInst(bin.lhs.id), 0x3u);
                (void)registerNarrowShuffle(emittedMaskForInst(bin.rhs.id), 0x3u);
              } else if (bin.op == BinaryKind::Dp3) {
                crsShuffleCache[3] = b.getOrAddConstIntVec(std::array<i32, 3>{0, 1, 2});
                (void)registerNarrowShuffle(emittedMaskForInst(bin.lhs.id), 0x7u);
                (void)registerNarrowShuffle(emittedMaskForInst(bin.rhs.id), 0x7u);
              } else if (isNarrowableInst(i)) {
                (void)registerNarrowShuffle(emittedMaskForInst(bin.lhs.id), eff);
                (void)registerNarrowShuffle(emittedMaskForInst(bin.rhs.id), eff);
              }
            },
            [&](const TernaryOp& t) {
              if (t.op == TernaryKind::Dp2Add) {
                crsShuffleCache[2] = b.getOrAddConstIntVec(std::array<i32, 2>{0, 1});
                (void)registerNarrowShuffle(emittedMaskForInst(t.a.id), 0x3u);
                (void)registerNarrowShuffle(emittedMaskForInst(t.b.id), 0x3u);
              } else if (isNarrowableInst(i)) {
                if (t.op == TernaryKind::Select) {
                  if (mod.instructions[t.a.id].type == ValueType::boolTy(4u)) {
                    (void)registerNarrowShuffle(emittedMaskForInst(t.a.id), eff);
                  }
                } else if (mod.instructions[t.a.id].type.isFloat()) {
                  (void)registerNarrowShuffle(emittedMaskForInst(t.a.id), eff);
                }
                (void)registerNarrowShuffle(emittedMaskForInst(t.b.id), eff);
                (void)registerNarrowShuffle(emittedMaskForInst(t.c.id), eff);
              }
            },
            [&](const StoreScratch& ss) {
              if (ss.writeMask != 0u && ss.writeMask != 0xfu) {
                std::array<i32, 4> mask{};
                for (u8 c = 0; c < 4u; ++c) {
                  mask[c] = ((ss.writeMask & (1u << c)) != 0u) ? static_cast<i32>(4u + c)
                                                               : static_cast<i32>(c);
                }
                writeMaskShuffleConstIdx[i] = b.getOrAddConstIntVec(mask);
              }
            },
            [&](const LoadVertexStream& x) {
              loadConstIdxConstIdx[i] =
                  b.getOrAddConstInt(b.i32Ty, static_cast<i64>(x.offsetBytes));
            },
            [&](const SampleTex& st) {
              const auto& sd = mod.samplers[st.sampler.id];
              if (fusedTileSlotForSampler(sd.index).has_value()) {
                return;
              }
              const auto tt = sd.textureType;
              const u8 needMask =
                  (tt == core::TextureType::TwoD || tt == core::TextureType::Array2D) ? 0x3u : 0x7u;
              if (needMask == 0x3u) {
                crsShuffleCache[2] = b.getOrAddConstIntVec(std::array<i32, 2>{0, 1});
              } else {
                crsShuffleCache[3] = b.getOrAddConstIntVec(std::array<i32, 3>{0, 1, 2});
              }
              if (isShadowCompareSampler(sd) && (st.projected || st.kind == SampleKind::Project)) {
                (void)registerNarrowShuffle(emittedMaskForInst(st.coord.id), 0x7u);
                crsShuffleCache[2] = b.getOrAddConstIntVec(std::array<i32, 2>{0, 1});
              } else {
                (void)registerNarrowShuffle(emittedMaskForInst(st.coord.id), needMask);
              }
              if (st.kind == SampleKind::Grad) {
                if (st.ddx.has_value()) {
                  (void)registerNarrowShuffle(emittedMaskForInst(st.ddx->id), needMask);
                }
                if (st.ddy.has_value()) {
                  (void)registerNarrowShuffle(emittedMaskForInst(st.ddy->id), needMask);
                }
              }
            },
            [&](const auto&) {},
        },
        inst.payload);
  }
  cZeroHalfF32 = b.getOrAddConstFloat(0.5f);
  cVPosOffsetF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{0.5f, 0.5f, 0.0f, 0.0f});
  instUndefConstIdx.assign(mod.instructions.size(), kInvalidId);
  for (u32 i = 0; i < mod.instructions.size(); ++i) {
    const auto& inst = mod.instructions[i];
    if (inst.dead) continue;
    if (const auto* swz = std::get_if<Swizzle>(&inst.payload)) {
      const u32 swzSrcTy =
          mod.instructions[swz->src.id].type.isFloat()
              ? llvmTypeForIr(ValueType{inst.type.scalar, emittedLanesForInst(swz->src.id)})
              : emittedLlvmTypeForInst(swz->src.id);
      instUndefConstIdx[i] = b.getOrAddConstUndef(swzSrcTy);
    } else if (std::holds_alternative<ConstructVec>(inst.payload)) {
      instUndefConstIdx[i] = b.getOrAddConstUndef(emittedLlvmTypeForInst(i));
    }
  }
  (void)cZeroHalfF32;

  // Build AIR metadata before emitting bitcode.
  {
    // Module metadata: !air.version = !{!{2, 6, 0}}
    const u32 verMd = b.mdTuple({b.mdInt32(2u), b.mdInt32(6u), b.mdInt32(0u)});
    b.namedMetadata.push_back({"air.version", {verMd}});

    const u32 langMd = b.mdTuple({
        b.mdString("Metal"),
        b.mdInt32(3u),
        b.mdInt32(1u),
        b.mdInt32(0u),
    });
    b.namedMetadata.push_back({"air.language_version", {langMd}});

    const u32 fastMathMd = b.mdTuple({b.mdString(opts.fastMath ? "air.compile.fast_math_enable"
                                                               : "air.compile.fast_math_disable")});
    const u32 optMd = b.mdTuple({b.mdString("air.compile.denorms_disable")});
    b.namedMetadata.push_back({"air.compile_options", {fastMathMd, optMd}});

    // Declare Metal AIR function_constant globals + !air.function_constants + MTLB CNST.
    if (usesFcAlphaTest || usesFcFog) {
      const u32 fcSecIdx = b.addSection("air.fc_initializer");
      const u32 undefI32 = b.getOrAddConstUndef(b.i32Ty);
      std::vector<u32> fcMds;
      if (usesFcAlphaTest) {
        fcAlphaTestGvIdx = b.addGlobalVar(LlvmGlobalVar{
            .name = "dxmt9_fc_alpha_test.MTL_FC_INIT_1_j",
            .valueTypeId = b.i32Ty,
            .addrSpace = kAddrSpaceConstant,
            .initConstIdx = undefI32,
            .alignEnc = 3u,
            .sectionIdx = fcSecIdx,
            .isConstant = true,
            .externallyInitialized = true,
        });
        fcMds.push_back(b.mdTuple({
            b.mdGlobal(fcAlphaTestGvIdx),
            b.mdString("uint"),
            b.mdString("dxmt9_fc_alpha_test"),
            b.mdInt32(static_cast<u32>(FunctionConstantId::AlphaTestEnable)),
            b.mdBool(true),
        }));
        mtlbFuncConsts.push_back(MetallibFunctionConstant{
            .name = "dxmt9_fc_alpha_test",
            .dataType = 0x21u,  // MTLDataTypeUInt
            .index = static_cast<u16>(FunctionConstantId::AlphaTestEnable),
            .active = 1u,
        });
      }
      if (usesFcFog) {
        fcFogGvIdx = b.addGlobalVar(LlvmGlobalVar{
            .name = "dxmt9_fc_fog.MTL_FC_INIT_2_j",
            .valueTypeId = b.i32Ty,
            .addrSpace = kAddrSpaceConstant,
            .initConstIdx = undefI32,
            .alignEnc = 3u,
            .sectionIdx = fcSecIdx,
            .isConstant = true,
            .externallyInitialized = true,
        });
        fcMds.push_back(b.mdTuple({
            b.mdGlobal(fcFogGvIdx),
            b.mdString("uint"),
            b.mdString("dxmt9_fc_fog"),
            b.mdInt32(static_cast<u32>(FunctionConstantId::FogEnable)),
            b.mdBool(true),
        }));
        mtlbFuncConsts.push_back(MetallibFunctionConstant{
            .name = "dxmt9_fc_fog",
            .dataType = 0x21u,  // MTLDataTypeUInt
            .index = static_cast<u16>(FunctionConstantId::FogEnable),
            .active = 1u,
        });
      }
      b.namedMetadata.push_back({"air.function_constants", std::move(fcMds)});
    }

    // Build stage outputs metadata.
    std::vector<u32> outMds;
    for (size_t i = 0; i < mod.outputs.size(); ++i) {
      const auto& o = mod.outputs[i];
      if (isVs) {
        if (o.semantic == OutputSemantic::Position) {
          outMds.push_back(b.mdTuple({
              b.mdString("air.position"),
              b.mdString("air.invariant"),
              b.mdString("air.arg_type_name"),
              b.mdString("float4"),
              b.mdString("air.arg_name"),
              b.mdString("position"),
          }));
        } else if (o.semantic == OutputSemantic::PointSize) {
          outMds.push_back(b.mdTuple({
              b.mdString("air.point_size"),
              b.mdString("air.arg_type_name"),
              b.mdString("float"),
              b.mdString("air.arg_name"),
              b.mdString("pointSize"),
          }));
        } else if (o.semantic == OutputSemantic::ClipDistance) {
          outMds.push_back(b.mdTuple({
              b.mdString("air.clip_distance"),
              b.mdString("air.arg_type_name"),
              b.mdString("float"),
              b.mdString("air.arg_name"),
              b.mdString("clipDistance0"),
          }));
        } else {
          outMds.push_back(b.mdTuple({
              b.mdString("air.vertex_output"),
              b.mdString("user(locn" + std::to_string(o.locationIndex) + ")"),
              b.mdString("air.arg_type_name"),
              b.mdString(o.type.lanes == 1u ? "float" : "float4"),
              b.mdString("air.arg_name"),
              b.mdString("out" + std::to_string(o.id.id)),
          }));
        }
      } else {
        if (o.semantic == OutputSemantic::Depth) {
          outMds.push_back(b.mdTuple({
              b.mdString("air.depth"),
              b.mdString("air.depth_qualifier"),
              b.mdString("air.any"),
              b.mdString("air.arg_type_name"),
              b.mdString("float"),
              b.mdString("air.arg_name"),
              b.mdString("depth"),
          }));
        } else if (o.semantic == OutputSemantic::SampleMask) {
          outMds.push_back(b.mdTuple({
              b.mdString("air.sample_mask"),
              b.mdString("air.arg_type_name"),
              b.mdString("uint"),
              b.mdString("air.arg_name"),
              b.mdString("sampleMask"),
          }));
        } else {
          const bool isHalf = (o.type.scalar == ScalarType::Float16);
          outMds.push_back(b.mdTuple({
              b.mdString("air.render_target"),
              b.mdInt32(o.registerIndex),
              b.mdInt32(0u),
              b.mdString("air.arg_type_name"),
              b.mdString(isHalf ? "half4" : "float4"),
              b.mdString("air.arg_name"),
              b.mdString("color" + std::to_string(o.registerIndex)),
          }));
        }
      }
    }
    if (extraVsPosField != kInvalidId) {
      outMds.push_back(b.mdTuple({
          b.mdString("air.position"),
          b.mdString("air.arg_type_name"),
          b.mdString("float4"),
          b.mdString("air.arg_name"),
          b.mdString("position"),
      }));
    }
    if (extraFsColorField != kInvalidId) {
      outMds.push_back(b.mdTuple({
          b.mdString("air.render_target"),
          b.mdInt32(0u),
          b.mdInt32(0u),
          b.mdString("air.arg_type_name"),
          b.mdString("float4"),
          b.mdString("air.arg_name"),
          b.mdString("color0"),
      }));
    }

    // Build stage inputs metadata matching `paramTypes`.
    std::vector<u32> inMds;
    for (size_t i = 0; i < mod.inputs.size(); ++i) {
      const auto& in = mod.inputs[i];
      const u32 pIdx = inputParamIndices[i];
      if (pIdx == kInvalidId || !inputOwnsParam[i]) continue;
      if (isVs) {
        const auto d3dType = stageInD3dTypeForInput(in);
        inMds.push_back(b.mdTuple({
            b.mdInt32(pIdx),
            b.mdString("air.vertex_input"),
            b.mdString("air.location_index"),
            b.mdInt32(in.locationIndex),
            b.mdInt32(1u),
            b.mdString("air.arg_type_name"),
            b.mdString(stageInArgTypeName(d3dType)),
            b.mdString("air.arg_name"),
            b.mdString("in" + std::to_string(in.id.id)),
        }));
      } else if (inputResolutions[i].kind == PsInputBindingKind::VPos) {
        inMds.push_back(b.mdTuple({
            b.mdInt32(pIdx),
            b.mdString("air.position"),
            b.mdString("air.center"),
            b.mdString("air.no_perspective"),
            b.mdString("air.arg_type_name"),
            b.mdString("float4"),
            b.mdString("air.arg_name"),
            b.mdString("position"),
        }));
      } else if (inputResolutions[i].kind == PsInputBindingKind::VFace) {
        inMds.push_back(b.mdTuple({
            b.mdInt32(pIdx),
            b.mdString("air.front_facing"),
            b.mdString("air.arg_type_name"),
            b.mdString("bool"),
            b.mdString("air.arg_name"),
            b.mdString("frontFacing"),
        }));
      } else if (inputResolutions[i].kind == PsInputBindingKind::PointCoord) {
        inMds.push_back(b.mdTuple({
            b.mdInt32(pIdx),
            b.mdString("air.point_coord"),
            b.mdString("air.arg_type_name"),
            b.mdString("float2"),
            b.mdString("air.arg_name"),
            b.mdString("dxmt9_pointCoord"),
        }));
      } else {
        const bool isScalar =
            (inputResolutions[i].kind == PsInputBindingKind::LocnScalarF32) ||
            (inputResolutions[i].kind == PsInputBindingKind::StageInDirect && in.type.lanes == 1u);
        const u32 locn = inputResolutions[i].locn;
        if (in.flat) {
          inMds.push_back(b.mdTuple({
              b.mdInt32(pIdx),
              b.mdString("air.fragment_input"),
              b.mdString("user(locn" + std::to_string(locn) + ")"),
              b.mdString("air.flat"),
              b.mdString("air.arg_type_name"),
              b.mdString(isScalar ? "float" : "float4"),
              b.mdString("air.arg_name"),
              b.mdString("in" + std::to_string(in.id.id)),
          }));
        } else {
          inMds.push_back(b.mdTuple({
              b.mdInt32(pIdx),
              b.mdString("air.fragment_input"),
              b.mdString("user(locn" + std::to_string(locn) + ")"),
              b.mdString(in.centroid ? "air.centroid" : "air.center"),
              b.mdString("air.perspective"),
              b.mdString("air.arg_type_name"),
              b.mdString(isScalar ? "float" : "float4"),
              b.mdString("air.arg_name"),
              b.mdString("in" + std::to_string(in.id.id)),
          }));
        }
      }
    }
    for (u8 slot = 0u; slot < 8u; ++slot) {
      if (tileColorParamIndices[slot] != kInvalidId) {
        inMds.push_back(b.mdTuple({
            b.mdInt32(tileColorParamIndices[slot]),
            b.mdString("air.render_target"),
            b.mdInt32(slot),
            b.mdString("air.arg_type_name"),
            b.mdString("float4"),
            b.mdString("air.arg_name"),
            b.mdString("dxmt9_tile_color_in_" + std::to_string(slot)),
        }));
      }
    }
    for (u32 s = 0u; s < 16u; ++s) {
      if (rawStreamParamIndices[s] != kInvalidId) {
        inMds.push_back(b.mdTuple({
            b.mdInt32(rawStreamParamIndices[s]),
            b.mdString("air.buffer"),
            b.mdString("air.location_index"),
            b.mdInt32(ffp::vertexShaderStreamBufferSlot(s)),
            b.mdInt32(1u),
            b.mdString("air.read"),
            b.mdString("air.address_space"),
            b.mdInt32(static_cast<u32>(kAddrSpaceDevice)),
            b.mdString("air.arg_type_size"),
            b.mdInt32(1u),
            b.mdString("air.arg_type_align_size"),
            b.mdInt32(1u),
            b.mdString("air.arg_type_name"),
            b.mdString("uchar"),
            b.mdString("air.arg_name"),
            b.mdString("stream" + std::to_string(s)),
        }));
      }
    }
    if (vertexIdParamIndex != kInvalidId) {
      inMds.push_back(b.mdTuple({
          b.mdInt32(vertexIdParamIndex),
          b.mdString("air.vertex_id"),
          b.mdString("air.arg_type_name"),
          b.mdString("uint"),
          b.mdString("air.arg_name"),
          b.mdString("vid"),
      }));
    }
    if (instanceIdParamIndex != kInvalidId) {
      inMds.push_back(b.mdTuple({
          b.mdInt32(instanceIdParamIndex),
          b.mdString("air.instance_id"),
          b.mdString("air.arg_type_name"),
          b.mdString("uint"),
          b.mdString("air.arg_name"),
          b.mdString("iid"),
      }));
    }
    auto addBufferInMd = [&](u32 pIdx, u32 slot, u32 byteSize, const char* typeName,
                             const char* argName) {
      inMds.push_back(b.mdTuple({
          b.mdInt32(pIdx),
          b.mdString("air.buffer"),
          b.mdString("air.location_index"),
          b.mdInt32(slot),
          b.mdInt32(1u),
          b.mdString("air.read"),
          b.mdString("air.address_space"),
          b.mdInt32(static_cast<u32>(kAddrSpaceConstant)),
          b.mdString("air.arg_type_size"),
          b.mdInt32(byteSize),
          b.mdString("air.arg_type_align_size"),
          b.mdInt32(16u),
          b.mdString("air.arg_type_name"),
          b.mdString(typeName),
          b.mdString("air.arg_name"),
          b.mdString(argName),
      }));
    };
    if (usesConsts) {
      const u32 bufSlot = (useRuntimeSlots || isVs) ? 0u : 3u;
      addBufferInMd(constPtrParamIndex, bufSlot, useCompactInt ? 256u : 16u,
                    useCompactInt ? "int4" : "float4",
                    useCompactInt ? (isVs ? "vsIntConsts" : "psIntConsts") : "cConsts");
    }
    for (u32 bi = 0u; bi < bankCount; ++bi) {
      if (bankParamIndices[bi] != kInvalidId) {
        const std::string bankName = std::string(isVs ? "vsBank" : "psBank") + std::to_string(bi);
        const u32 slot = shaders::generated::canonicalBufferSlot(
                             isVs,
                             isVs ? shaders::generated::MslBufferRole::VsBank
                                  : shaders::generated::MslBufferRole::PsBank,
                             bi)
                             .value_or(0u);
        const u32 maxBytes = isVs ? static_cast<u32>(uniform::vsDirectBankMaxBytes(bi)) : 512u;
        addBufferInMd(bankParamIndices[bi], slot, maxBytes, "float4", bankName.c_str());
      }
    }
    if (usesProgVsFixup) {
      const u32 ffpVsSlot = shaders::generated::canonicalBufferSlot(
                                true, shaders::generated::MslBufferRole::FfpVs, 0u)
                                .value_or(3u);
      addBufferInMd(progVsFixupPtrParamIndex, ffpVsSlot, 128u, "ProgVsFixupConsts", "ffpVs");
    }
    if (usesFfpVsConsts) {
      const u32 ffpVsSlot = shaders::generated::canonicalBufferSlot(
                                true, shaders::generated::MslBufferRole::FfpVs, 0u)
                                .value_or(3u);
      addBufferInMd(ffpVsPtrParamIndex, ffpVsSlot, 2640u, "FfpVsConsts", "ffpVs");
    }
    if (usesFfpPsConsts) {
      const u32 ffpPsSlot = (usesConsts && !useRuntimeSlots && !isVs)
                                ? 6u
                                : shaders::generated::canonicalBufferSlot(
                                      false, shaders::generated::MslBufferRole::FfpPs, 0u)
                                      .value_or(3u);
      addBufferInMd(ffpPsPtrParamIndex, ffpPsSlot, 384u, "FfpPsConsts", "ffpPs");
    }
    if (usesSamplerLodBias) {
      const u32 lodSlot = shaders::generated::canonicalBufferSlot(
                              false, shaders::generated::MslBufferRole::SamplerLodBias, 0u)
                              .value_or(4u);
      addBufferInMd(lodBiasPtrParamIndex, lodSlot, 64u, "SamplerLodBias", "samplerLodBias");
    }
    if (usesDrawVolatile) {
      addBufferInMd(drawVolatilePtrParamIndex, 5u, 80u, "DrawVolatile", "drawVolatile");
    }
    if (usesFsVolatile) {
      addBufferInMd(fsVolatilePtrParamIndex, 5u, 16u, "FsVolatile", "fsVolatile");
    }
    for (size_t s = 0; s < mod.samplers.size(); ++s) {
      if (texParamIndices[s] == kInvalidId) continue;
      const auto& smpDecl = mod.samplers[s];
      const bool isDepth = isDepthSampler(smpDecl);
      const bool isHalf = isHalfSampler(smpDecl);
      inMds.push_back(b.mdTuple({
          b.mdInt32(texParamIndices[s]),
          b.mdString("air.texture"),
          b.mdString("air.location_index"),
          b.mdInt32(smpDecl.index),
          b.mdInt32(1u),
          b.mdString("air.sample"),
          b.mdString("air.arg_type_name"),
          b.mdString(airTexArgTypeName(smpDecl.textureType, isDepth, isHalf)),
          b.mdString("air.arg_name"),
          b.mdString("tex" + std::to_string(smpDecl.index)),
      }));
      inMds.push_back(b.mdTuple({
          b.mdInt32(smpParamIndices[s]),
          b.mdString("air.sampler"),
          b.mdString("air.location_index"),
          b.mdInt32(smpDecl.index),
          b.mdInt32(1u),
          b.mdString("air.arg_type_name"),
          b.mdString("sampler"),
          b.mdString("air.arg_name"),
          b.mdString("smp" + std::to_string(smpDecl.index)),
      }));
    }

    const u32 fnMd = b.mdTuple({
        b.mdFunction(entryFnIdx),
        b.mdTuple(std::move(outMds)),
        b.mdTuple(std::move(inMds)),
    });
    b.namedMetadata.push_back({isVs ? "air.vertex" : "air.fragment", {fnMd}});
  }

  // Lower SSA IR blocks into LLVM Bitcode instruction records.
  const u32 numGlobals = static_cast<u32>(b.globals.size());
  const u32 numFunctions = static_cast<u32>(b.functions.size());
  numConstants = static_cast<u32>(b.constants.size());
  paramBaseValId = numGlobals + numFunctions + numConstants;
  nextInstValId = paramBaseValId + static_cast<u32>(paramTypes.size());

  // Map from IrModule ValueId -> absolute LLVM value ID.
  irValToLlvmVal.assign(mod.instructions.size(), kInvalidId);
  // Pre-assign Phi result LLVM value IDs? No — Phis appear at top of each block,
  // and backedges don't exist because only structured IF/ELSE is lowered!
  // Still, what if a Phi is emitted before its incoming? In DAG CFG, predecessors
  // are always earlier blocks, EXCEPT in `blocks` order? Let's emit blocks in RPO
  // or check block ordering: `lowerRange` creates `condBlock < thenEntry < elseEntry < mergeBlock`,
  // so block indices are ALREADY topological!

  rpoOrder.clear();
  bbToEmitIdx.assign(mod.blocks.size(), kInvalidId);
  {
    std::vector<u32> post;
    std::vector<bool> vis(mod.blocks.size(), false);
    auto dfs = [&](auto& self, u32 bId) -> void {
      vis[bId] = true;
      const auto& t = mod.blocks[bId].terminator;
      if (const auto* br = std::get_if<Branch>(&t)) {
        if (br->target.valid() && br->target.id < mod.blocks.size() && !vis[br->target.id]) {
          self(self, br->target.id);
        }
      } else if (const auto* cbr = std::get_if<CondBranch>(&t)) {
        if (cbr->elseBlock.valid() && cbr->elseBlock.id < mod.blocks.size() &&
            !vis[cbr->elseBlock.id]) {
          self(self, cbr->elseBlock.id);
        }
        if (cbr->thenBlock.valid() && cbr->thenBlock.id < mod.blocks.size() &&
            !vis[cbr->thenBlock.id]) {
          self(self, cbr->thenBlock.id);
        }
      }
      post.push_back(bId);
    };
    if (!mod.blocks.empty()) {
      dfs(dfs, 0u);
    }
    rpoOrder.assign(post.rbegin(), post.rend());
    for (u32 e = 0; e < rpoOrder.size(); ++e) {
      bbToEmitIdx[rpoOrder[e]] = e;
    }
  }

  fnBlocks.assign(rpoOrder.size(), {});
  deferredPhis.clear();

  return std::nullopt;
}

}  // namespace detail

AirEmitResult emitSsaIrToMetallibImpl(const IrModule& inputMod, const AirEmitOptions& opts,
                                      AirTranslationTrace* traceOut) {
  const auto vr = verifyIr(inputMod);
  if (!vr) {
    return std::unexpected("SSA IR verification failed: " + vr.error().message);
  }
  detail::AirEmitState st{expandConditionalDiscards(inputMod), opts};
  st.traceEnabled = (traceOut != nullptr);
  if (auto err = st.setupAndDeclare()) {
    return std::unexpected(std::move(*err));
  }
  st.emitBody();
  if (!st.bodyEmitError.empty()) {
    return std::unexpected(std::move(st.bodyEmitError));
  }

  // Two-pass loop/forward Phi edge resolution using final LLVM value IDs & emitted BB indices.
  for (const auto& dp : st.deferredPhis) {
    const auto* phi = std::get_if<Phi>(&st.mod.instructions[dp.irInstIdx].payload);
    auto& rec = st.fnBlocks[dp.emitBb][dp.recIdx];
    for (const auto& [predBb, inVal] : phi->incoming) {
      const u32 predEmit =
          (predBb.id < st.bbToEmitIdx.size()) ? st.bbToEmitIdx[predBb.id] : detail::kInvalidId;
      const u32 valLlvm =
          (inVal.id < st.irValToLlvmVal.size()) ? st.irValToLlvmVal[inVal.id] : detail::kInvalidId;
      if (predEmit == detail::kInvalidId || valLlvm == detail::kInvalidId) {
        return std::unexpected(std::string("unresolved Phi incoming edge during AIR emission"));
      }
      rec.phiEdges.push_back({valLlvm, predEmit});
    }
  }

  if (st.b.constants.size() != st.numConstants) {
    return std::unexpected(
        std::string("internal error: constant pool grew after LLVM value ID assignment"));
  }
  std::vector<u8> rawBc = st.b.emitBitcode(st.fnBlocks, static_cast<u32>(st.paramTypes.size()));
  std::vector<u8> bitcode;
  bitcode.reserve(20u + rawBc.size());
  auto pushU32 = [&](u32 v) {
    bitcode.push_back(static_cast<u8>(v & 0xffu));
    bitcode.push_back(static_cast<u8>((v >> 8) & 0xffu));
    bitcode.push_back(static_cast<u8>((v >> 16) & 0xffu));
    bitcode.push_back(static_cast<u8>((v >> 24) & 0xffu));
  };
  pushU32(0x0b17c0deu);
  pushU32(0u);
  pushU32(20u);
  pushU32(static_cast<u32>(rawBc.size()));
  pushU32(0xffffffffu);
  bitcode.insert(bitcode.end(), rawBc.begin(), rawBc.end());

  MetallibFunctionDesc fnDesc;
  fnDesc.name = st.entryName;
  fnDesc.stage = st.isVs ? MetallibStage::Vertex : MetallibStage::Fragment;
  fnDesc.airMajor = 2u;
  fnDesc.airMinor = 6u;
  fnDesc.metalMajor = 3u;
  fnDesc.metalMinor = 1u;
  fnDesc.vertexAttributes = std::move(st.mtlbAttrs);
  fnDesc.functionConstants = std::move(st.mtlbFuncConsts);

  std::vector<MetallibFunctionDesc> descs{fnDesc};
  st.output.metallibBytes = buildMetallibContainer(bitcode, descs);
  st.output.hash = detail::fnv1a64(st.output.metallibBytes);
  if (traceOut != nullptr) {
    *traceOut = detail::serializeAirTranslationTrace(inputMod, st);
    static constexpr char kHex[] = "0123456789abcdef";
    traceOut->traceV1Text.reserve(traceOut->traceV1Text.size() + 10u +
                                  st.output.metallibBytes.size() * 2u);
    traceOut->traceV1Text += "MTLB_HEX ";
    for (u8 byte : st.output.metallibBytes) {
      traceOut->traceV1Text.push_back(kHex[(byte >> 4) & 0xfu]);
      traceOut->traceV1Text.push_back(kHex[byte & 0xfu]);
    }
    traceOut->traceV1Text.push_back('\n');
  }
  return st.output;
}

AirEmitResult emitSsaIrToMetallib(const IrModule& inputMod, const AirEmitOptions& opts) {
  return emitSsaIrToMetallibImpl(inputMod, opts, nullptr);
}

AirEmitWithTraceResult emitSsaIrToMetallibWithTrace(const IrModule& inputMod,
                                                    const AirEmitOptions& opts) {
  AirTranslationTrace trace;
  auto emit = emitSsaIrToMetallibImpl(inputMod, opts, &trace);
  if (!emit) {
    return std::unexpected(std::move(emit.error()));
  }
  return AirEmitWithTraceOutput{std::move(*emit), std::move(trace)};
}

}  // namespace dxmt9::air
