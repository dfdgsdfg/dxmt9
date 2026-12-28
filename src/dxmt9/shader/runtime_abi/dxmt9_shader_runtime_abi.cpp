// @formal-binding: domain=shader lean=Dxmt9MslValidator.AbiValidator
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"

#include "perf/dxmt9_debug_trace.hpp"
#include "shader/abi/dxmt9_shader_source_context.hpp"
#include "shader/abi/dxmt9_ffp_vertex_layout.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "shader/abi/dxmt9_vertex_descriptor.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "config/config.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace dxmt9::ir {

SamplerUsageMasks collectSamplerUsageMasks(const IrModule& mod) noexcept {
  SamplerUsageMasks usage{};
  for (const auto& sampler : mod.samplers) {
    if (sampler.index < core::kMaxSamplers) {
      usage.declared |= static_cast<u16>(1u << sampler.index);
    }
  }
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* sample = std::get_if<SampleTex>(&inst.payload)) {
      if (sample->sampler.valid() && sample->sampler.id < mod.samplers.size()) {
        const u32 stage = mod.samplers[sample->sampler.id].index;
        if (stage < core::kMaxSamplers) {
          usage.sampled |= static_cast<u16>(1u << stage);
        }
      }
    }
  }
  return usage;
}

namespace {

using d3d9bc::D3DShaderStage;
using d3d9bc::ShaderIR;
using ::dxmt9::util::Overloaded;

void markTexcoord(shaders::VSOutLayout& layout, u32 index) noexcept {
  if (index < shaders::kMaxVsOutTexcoords) {
    layout.texcoordMask |= (1u << index);
  }
}

u8 parseFragmentDebugMode() noexcept {
  const std::string mode = util::getenvString("DXMT9_DEBUG_FRAGMENT_MODE");
  if (mode.empty()) {
    return 0u;
  }
  if (mode == "sanitize_nonfinite") return 0u;
  if (mode == "uv") return 1u;
  if (mode == "uv_saturate") return 2u;
  if (mode == "tex0_center") return 3u;
  if (mode == "tex0_uv") return 4u;
  if (mode == "tex0_uv_clamp") return 5u;
  if (mode == "tex0_uv_flip") return 6u;
  return 7u;
}

bool isSanitizeNonFiniteDebugMode() noexcept {
  return util::getenvEquals("DXMT9_DEBUG_FRAGMENT_MODE", "sanitize_nonfinite");
}

struct AbiBuilder {
  IrModule& mod;
  std::vector<u32>& outBlockInsts;
  std::vector<ValueId>& remap;

  ValueId emit(ValueType ty, InstPayload payload, PrecisionHint precision = PrecisionHint::Full) {
    const u32 id = static_cast<u32>(mod.instructions.size());
    IrInstruction inst;
    inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
    inst.type = ty;
    inst.precision = precision;
    inst.dead = false;
    inst.payload = std::move(payload);
    mod.instructions.push_back(std::move(inst));
    outBlockInsts.push_back(id);
    if (!ty.isVoid()) {
      remap.push_back(ValueId{id});
    }
    return ty.isVoid() ? ValueId{} : ValueId{id};
  }

  void emitVoid(InstPayload payload) { (void)emit(ValueType::voidTy(), std::move(payload)); }

  ValueId constF32(float v) { return emit(ValueType::f32Ty(1u), ConstFloat{v}); }
  ValueId constF32x4(float x, float y, float z, float w) {
    return emit(ValueType::f32Ty(4u), ConstFloat4{{x, y, z, w}});
  }
  ValueId constU32(u32 v) { return emit(ValueType::u32Ty(1u), ConstUInt{v}); }
  ValueId constBool(bool v) { return emit(ValueType::boolTy(1u), ConstBool{v}); }

  ValueId splat4(ValueId s) { return emit(ValueType::f32Ty(4u), ConstructVec{{s, s, s, s}, 4u}); }

  ValueId uniform(ValueType ty, RuntimeUniformSource src, RuntimeUniformField field,
                  u16 index = 0u) {
    return emit(ty, LoadRuntimeUniform{src, field, index});
  }
};

InputId findOrCreateInput(IrModule& mod, InputSemantic sem, u32 regIdx, u32 usage, u32 usageIndex,
                          ValueType ty) {
  for (const auto& in : mod.inputs) {
    if (in.semantic == sem && (sem == InputSemantic::VPos || sem == InputSemantic::VFace ||
                               sem == InputSemantic::PointCoord || in.registerIndex == regIdx)) {
      return in.id;
    }
  }
  InputId id{static_cast<u32>(mod.inputs.size())};
  InputDecl decl;
  decl.id = id;
  decl.registerIndex = regIdx;
  decl.locationIndex = (sem == InputSemantic::Fog) ? 10u : (20u + regIdx);
  decl.semantic = sem;
  decl.usage = usage;
  decl.usageIndex = usageIndex;
  decl.centroid = false;
  decl.type = ty;
  mod.inputs.push_back(decl);
  return id;
}

OutputId addOutputDecl(IrModule& mod, OutputSemantic sem, u32 regIdx, u32 locIdx, u32 usage,
                       u32 usageIdx, ValueType ty) {
  OutputId id{static_cast<u32>(mod.outputs.size())};
  OutputDecl decl;
  decl.id = id;
  decl.registerIndex = regIdx;
  decl.locationIndex = locIdx;
  decl.semantic = sem;
  decl.usage = usage;
  decl.usageIndex = usageIdx;
  decl.type = ty;
  mod.outputs.push_back(decl);
  return id;
}

struct OutputSlotKey {
  OutputSemantic semantic = OutputSemantic::Texcoord;
  u32 index = 0;
  auto operator<=>(const OutputSlotKey&) const = default;
};

void buildPostAbiOutputs(IrModule& mod, const IrAbiContract& abi) {
  mod.outputs.clear();
  if (mod.stage == D3DShaderStage::Vertex) {
    addOutputDecl(mod, OutputSemantic::Position, 0u, 0u, translator::detail_::kD3DDeclUsagePosition,
                  0u, ValueType::f32Ty(4u));
    if (abi.vsOutLayout.color) {
      addOutputDecl(mod, OutputSemantic::Color, 0u, 0u, translator::detail_::kD3DDeclUsageColor, 0u,
                    ValueType::f32Ty(4u));
    }
    if (abi.vsOutLayout.secondaryColor) {
      addOutputDecl(mod, OutputSemantic::SecondaryColor, 1u, 1u,
                    translator::detail_::kD3DDeclUsageColor, 1u, ValueType::f32Ty(4u));
    }
    for (u32 i = 0u; i < shaders::kMaxVsOutTexcoords; ++i) {
      if ((abi.vsOutLayout.texcoordMask & (1u << i)) != 0u) {
        addOutputDecl(mod, OutputSemantic::Texcoord, i, shaders::texcoordLocationIndex(i),
                      translator::detail_::kD3DDeclUsageTexcoord, i, ValueType::f32Ty(4u));
      }
    }
    for (u32 i = 0u; i < abi.vsOutLayout.extraVaryingCount && i < shaders::kMaxVsOutExtraVaryings;
         ++i) {
      const auto sem = abi.vsOutLayout.extraVaryings[i];
      addOutputDecl(mod, OutputSemantic::Extra, i, shaders::extraVaryingLocationIndex(i), sem.usage,
                    sem.usageIndex, ValueType::f32Ty(4u));
    }
    if (abi.vsOutLayout.fogFactor) {
      addOutputDecl(mod, OutputSemantic::Fog, 1u, shaders::kFog0LocationIndex,
                    translator::detail_::kD3DDeclUsageFog, 0u, ValueType::f32Ty(1u));
    }
    if (abi.vsOutLayout.pointSize) {
      addOutputDecl(mod, OutputSemantic::PointSize, 2u, shaders::kPointSize0LocationIndex,
                    translator::detail_::kD3DDeclUsagePSize, 0u, ValueType::f32Ty(1u));
    }
    const u32 activeClipMask = abi.clipPlaneMask & ((1u << core::kMaxClipPlanes) - 1u);
    const u32 activeClipCount = static_cast<u32>(std::popcount(activeClipMask));
    if (activeClipCount == 1u) {
      addOutputDecl(mod, OutputSemantic::ClipDistance, 0u, shaders::kClipDistanceLocationIndex, 0u,
                    0u, ValueType::f32Ty(1u));
    } else if (activeClipCount >= 2u) {
      for (u32 i = 0u; i < core::kMaxClipPlanes; ++i) {
        addOutputDecl(mod, OutputSemantic::ClipDistance, i, shaders::kClipDistanceLocationIndex, 0u,
                      0u, ValueType::f32Ty(1u));
      }
    }
    return;
  }

  for (u32 i = 0u; i < abi.colorOutputCount; ++i) {
    const bool isHalf = i < 4u && ((abi.halfColorOutputMask & (1u << i)) != 0u);
    addOutputDecl(mod, OutputSemantic::Color, i, i, translator::detail_::kD3DDeclUsageColor, i,
                  isHalf ? ValueType::f16Ty(4u) : ValueType::f32Ty(4u));
  }
  if (abi.writesDepth) {
    addOutputDecl(mod, OutputSemantic::Depth, 0u, abi.colorOutputCount,
                  translator::detail_::kD3DDeclUsageDepth, 0u, ValueType::f32Ty(1u));
  }
  if (abi.multisampleMaskActive) {
    addOutputDecl(mod, OutputSemantic::SampleMask, 0u, abi.colorOutputCount + 1u,
                  translator::detail_::kD3DDeclUsageSample, 0u, ValueType::u32Ty(1u));
  }
}

std::optional<OutputId> findOutputSlot(const IrModule& mod, OutputSemantic sem,
                                       u32 regIdx) noexcept {
  for (const auto& o : mod.outputs) {
    if (o.semantic == sem &&
        (sem != OutputSemantic::Texcoord && sem != OutputSemantic::Color &&
                 sem != OutputSemantic::Extra && sem != OutputSemantic::ClipDistance
             ? true
             : o.registerIndex == regIdx)) {
      return o.id;
    }
  }
  return std::nullopt;
}

ValueId emitPostSampleOneFill(AbiBuilder& b, ValueId res, u32 globalStage, const IrAbiContract& abi,
                              bool applyFloatFill, PrecisionHint origPrecision) {
  if (globalStage < core::kMaxSamplers &&
      ((abi.x8AlphaOneTextureMask & (1u << globalStage)) != 0u)) {
    ValueId r = b.emit(ValueType::f32Ty(1u), ExtractLane{res, 0u}, origPrecision);
    ValueId g = b.emit(ValueType::f32Ty(1u), ExtractLane{res, 1u}, origPrecision);
    ValueId bl = b.emit(ValueType::f32Ty(1u), ExtractLane{res, 2u}, origPrecision);
    ValueId one = b.constF32(1.0f);
    res = b.emit(ValueType::f32Ty(4u), ConstructVec{{r, g, bl, one}, 4u}, origPrecision);
  }
  if (applyFloatFill && globalStage < core::kMaxSamplers) {
    const u32 floatFill =
        static_cast<u32>((abi.floatRtOneFillPacked >> (globalStage * 2u)) & 0x3ull);
    if (floatFill == 1u) {
      ValueId r = b.emit(ValueType::f32Ty(1u), ExtractLane{res, 0u}, origPrecision);
      ValueId one = b.constF32(1.0f);
      res = b.emit(ValueType::f32Ty(4u), ConstructVec{{r, one, one, one}, 4u}, origPrecision);
    } else if (floatFill == 2u) {
      ValueId r = b.emit(ValueType::f32Ty(1u), ExtractLane{res, 0u}, origPrecision);
      ValueId g = b.emit(ValueType::f32Ty(1u), ExtractLane{res, 1u}, origPrecision);
      ValueId one = b.constF32(1.0f);
      res = b.emit(ValueType::f32Ty(4u), ConstructVec{{r, g, one, one}, 4u}, origPrecision);
    }
  }
  return res;
}

ValueId emitSampleTransform(AbiBuilder& b, SampleTex st, PrecisionHint origPrecision,
                            const IrAbiContract& abi, const drawshader::ShaderSourceContext& ctx,
                            bool ps1x) {
  const auto& sDecl = b.mod.samplers[st.sampler.id];
  const u32 stage = sDecl.index;

  const bool forceWhite = ctx.forceTextureWhiteForDebug ||
                          (ctx.forceSampledDepthWhiteForDebug && stage < core::kMaxSamplers &&
                           (ctx.sampledDepthTextureMask & (1u << stage)) != 0u);
  if (forceWhite) {
    return b.constF32x4(1.0f, 1.0f, 1.0f, 1.0f);
  }
  if (abi.unboundTextureFallback && (stage >= ctx.textures.size() || !ctx.textures[stage])) {
    return b.constF32x4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  st.flip2D = abi.forcePixelVFlip;
  if (st.kind == SampleKind::Project && sDecl.textureType != core::TextureType::Cube) {
    st.projected = true;
  } else if (ps1x && st.allowPs1StageProjection && st.kind == SampleKind::Plain &&
             sDecl.textureType != core::TextureType::Cube && stage < 8u) {
    const u32 divLane = (ctx.ps1ProjectedDivisorPacked >> (stage * 2u)) & 0x3u;
    if (divLane >= 1u && divLane <= 3u) {
      ValueId origC = st.coord;
      ValueId q = b.emit(ValueType::f32Ty(1u), ExtractLane{origC, static_cast<u8>(divLane)});
      ValueId absQ = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, q});
      ValueId qValid =
          b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, absQ, b.constF32(1.0e-8f)});
      ValueId safeQ =
          b.emit(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, qValid, q, b.constF32(1.0f)});
      ValueId cx = b.emit(ValueType::f32Ty(1u), ExtractLane{origC, 0u});
      ValueId cy = b.emit(ValueType::f32Ty(1u), ExtractLane{origC, 1u});
      ValueId cz = b.emit(ValueType::f32Ty(1u), ExtractLane{origC, 2u});
      ValueId cw = b.emit(ValueType::f32Ty(1u), ExtractLane{origC, 3u});
      ValueId px =
          b.emit(ValueType::f32Ty(1u),
                 TernaryOp{TernaryKind::Select, qValid,
                           b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, cx, safeQ}),
                           b.constF32(0.0f)});
      ValueId py =
          b.emit(ValueType::f32Ty(1u),
                 TernaryOp{TernaryKind::Select, qValid,
                           b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, cy, safeQ}),
                           b.constF32(0.0f)});
      ValueId pz =
          b.emit(ValueType::f32Ty(1u),
                 TernaryOp{TernaryKind::Select, qValid,
                           b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, cz, safeQ}),
                           b.constF32(0.0f)});
      st.coord = b.emit(ValueType::f32Ty(4u), ConstructVec{{px, py, pz, cw}, 4u});
    }
  }
  if (st.ps1BumpDelta.has_value()) {
    ValueId delta = *st.ps1BumpDelta;
    ValueId bx = b.emit(ValueType::f32Ty(1u), ExtractLane{st.coord, 0u});
    ValueId by = b.emit(ValueType::f32Ty(1u), ExtractLane{st.coord, 1u});
    ValueId dx = b.emit(ValueType::f32Ty(1u), ExtractLane{delta, 0u});
    ValueId dy = b.emit(ValueType::f32Ty(1u), ExtractLane{delta, 1u});
    ValueId ux = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, bx, dx});
    ValueId vy = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, by, dy});
    st.coord = b.emit(ValueType::f32Ty(4u),
                      ConstructVec{{ux, vy, b.constF32(0.0f), b.constF32(1.0f)}, 4u});
    st.ps1BumpDelta.reset();
  }
  st.allowPs1StageProjection = false;

  const bool isFusedTileInput = (abi.findFusedTileInputIndex(stage) >= 0);
  if (isFusedTileInput) {
    st.kind = SampleKind::Plain;
    st.projected = false;
    st.flip2D = false;
    st.biasOrLod.reset();
    st.ddx.reset();
    st.ddy.reset();
  }

  const bool isFetch4 = !isFusedTileInput && stage < core::kMaxSamplers &&
                        (abi.fetch4SamplerMask & (1u << stage)) != 0u;
  const bool isShadowCompare = !isFusedTileInput && stage < core::kMaxSamplers &&
                               (abi.shadowCompareMask & (1u << stage)) != 0u &&
                               sDecl.textureType == core::TextureType::TwoD;
  if (isFetch4 && sDecl.textureType == core::TextureType::TwoD) {
    st.kind = SampleKind::Fetch4;
    st.biasOrLod.reset();
    st.ddx.reset();
    st.ddy.reset();
  } else if (!isFusedTileInput && !isShadowCompare) {
    if (abi.samplerLodBias && stage < core::kMaxFragmentSamplers) {
      if (st.kind == SampleKind::Plain || st.kind == SampleKind::Project ||
          st.kind == SampleKind::Bias) {
        ValueId biasU =
            b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::SamplerLodBias,
                      RuntimeUniformField::SamplerLodBiasValue, static_cast<u16>(stage));
        if (st.biasOrLod.has_value()) {
          st.biasOrLod =
              b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, *st.biasOrLod, biasU});
        } else {
          st.biasOrLod = biasU;
        }
        st.kind = SampleKind::Bias;
      } else if (st.kind == SampleKind::Lod) {
        // R30: D3DSAMP_MIPMAPLODBIAS applies to texldl explicit LOD as well.
        ValueId biasU =
            b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::SamplerLodBias,
                      RuntimeUniformField::SamplerLodBiasValue, static_cast<u16>(stage));
        st.biasOrLod =
            st.biasOrLod.has_value()
                ? b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, *st.biasOrLod, biasU})
                : biasU;
      } else if (st.kind == SampleKind::Grad) {
        // R30: D3DSAMP_MIPMAPLODBIAS scales texldd derivatives by 2^bias.
        ValueId biasU =
            b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::SamplerLodBias,
                      RuntimeUniformField::SamplerLodBiasValue, static_cast<u16>(stage));
        ValueId scale1 = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Exp2, biasU});
        ValueId scale4 =
            b.emit(ValueType::f32Ty(4u), ConstructVec{{scale1, scale1, scale1, scale1}, 4u});
        if (st.ddx.has_value()) {
          st.ddx = b.emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, *st.ddx, scale4});
        }
        if (st.ddy.has_value()) {
          st.ddy = b.emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, *st.ddy, scale4});
        }
      }
    }
  }

  ValueId res = b.emit(ValueType::f32Ty(4u), st, origPrecision);

  if (!isFetch4 && stage < core::kMaxSamplers &&
      (abi.sampledDepthTextureMask & (1u << stage)) != 0u &&
      sDecl.textureType == core::TextureType::TwoD) {
    ValueId d0 = b.emit(ValueType::f32Ty(1u), ExtractLane{res, 0u});
    res = b.emit(ValueType::f32Ty(4u), ConstructVec{{d0, d0, d0, b.constF32(1.0f)}, 4u});
  }

  return emitPostSampleOneFill(b, res, stage, abi, !isFetch4 && stage < core::kMaxFragmentSamplers,
                               origPrecision);
}

OutputSlotKey normalizedPreAbiKey(D3DShaderStage stage, const OutputDecl& o) noexcept {
  switch (o.semantic) {
    case OutputSemantic::Color:
      return {OutputSemantic::Color, stage == D3DShaderStage::Pixel ? o.registerIndex : 0u};
    case OutputSemantic::Texcoord:
      return {OutputSemantic::Texcoord, o.usageIndex};
    case OutputSemantic::SecondaryColor:
      return {OutputSemantic::SecondaryColor, 0u};
    case OutputSemantic::Extra:
      return {OutputSemantic::Extra, (o.usage << 8u) | (o.usageIndex & 0xffu)};
    default:
      return {o.semantic, 0u};
  }
}

void emitVertexReturnEpilogue(AbiBuilder& b, const IrAbiContract& abi,
                              const std::map<OutputSlotKey, ValueId>& oldOutputs) {
  auto findOld = [&](OutputSemantic sem, u32 idx) -> std::optional<ValueId> {
    auto it = oldOutputs.find({sem, idx});
    if (it != oldOutputs.end()) return it->second;
    return std::nullopt;
  };

  ValueId pos =
      findOld(OutputSemantic::Position, 0u).value_or(b.constF32x4(0.0f, 0.0f, 0.0f, 1.0f));
  if (abi.flipVertexY) {
    ValueId px = b.emit(ValueType::f32Ty(1u), ExtractLane{pos, 0u});
    ValueId py = b.emit(ValueType::f32Ty(1u), ExtractLane{pos, 1u});
    ValueId pz = b.emit(ValueType::f32Ty(1u), ExtractLane{pos, 2u});
    ValueId pw = b.emit(ValueType::f32Ty(1u), ExtractLane{pos, 3u});
    ValueId npy = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Neg, py});
    pos = b.emit(ValueType::f32Ty(4u), ConstructVec{{px, npy, pz, pw}, 4u});
  }

  ValueId px = b.emit(ValueType::f32Ty(1u), ExtractLane{pos, 0u});
  ValueId py = b.emit(ValueType::f32Ty(1u), ExtractLane{pos, 1u});
  ValueId pz = b.emit(ValueType::f32Ty(1u), ExtractLane{pos, 2u});
  ValueId pw = b.emit(ValueType::f32Ty(1u), ExtractLane{pos, 3u});
  ValueId fix2 = b.uniform(ValueType::f32Ty(2u), RuntimeUniformSource::ProgVsFixupConsts,
                           RuntimeUniformField::ProgVsHalfPixelFixup);
  ValueId fx = b.emit(ValueType::f32Ty(1u), ExtractLane{fix2, 0u});
  ValueId fy = b.emit(ValueType::f32Ty(1u), ExtractLane{fix2, 1u});
  ValueId dx = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, fx, pw});
  ValueId dy = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, fy, pw});
  ValueId npx = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, px, dx});
  ValueId npy = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, py, dy});
  ValueId finalPos = b.emit(ValueType::f32Ty(4u), ConstructVec{{npx, npy, pz, pw}, 4u});

  b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::Position, 0u), finalPos});

  if (abi.vsOutLayout.color) {
    ValueId c0 = findOld(OutputSemantic::Color, 0u).value_or(b.constF32x4(1.0f, 1.0f, 1.0f, 1.0f));
    b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::Color, 0u), c0});
  }
  if (abi.vsOutLayout.secondaryColor) {
    ValueId c1 =
        findOld(OutputSemantic::SecondaryColor, 0u).value_or(b.constF32x4(0.0f, 0.0f, 0.0f, 0.0f));
    b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::SecondaryColor, 0u), c1});
  }
  for (u32 i = 0u; i < shaders::kMaxVsOutTexcoords; ++i) {
    if ((abi.vsOutLayout.texcoordMask & (1u << i)) == 0u) continue;
    ValueId tc =
        findOld(OutputSemantic::Texcoord, i).value_or(b.constF32x4(0.0f, 0.0f, 0.0f, 1.0f));
    const u8 w = abi.vsOutLayout.texcoordWidth[i];
    if (w >= 1u && w < 4u) {
      // Zero dead upper lanes so post-ABI demanded-lanes + DCE prune dead .z/.w
      // VS math and vertex attribute loads while keeping OutputDecl 4-lane AIR-safe.
      const ValueId zero = b.constF32(0.0f);
      std::array<ValueId, 4> elems{zero, zero, zero, zero};
      for (u8 l = 0u; l < w; ++l) {
        elems[l] = b.emit(ValueType::f32Ty(1u), ExtractLane{tc, l});
      }
      tc = b.emit(ValueType::f32Ty(4u), ConstructVec{elems, 4u});
    }
    b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::Texcoord, i), tc});
  }
  for (u32 i = 0u; i < abi.vsOutLayout.extraVaryingCount && i < shaders::kMaxVsOutExtraVaryings;
       ++i) {
    const auto sem = abi.vsOutLayout.extraVaryings[i];
    const u32 key = (static_cast<u32>(sem.usage) << 8u) | static_cast<u32>(sem.usageIndex);
    const ValueId defaultVal = (sem.usage == translator::detail_::kD3DDeclUsageColor)
                                   ? b.constF32x4(0.0f, 0.0f, 0.0f, 0.0f)
                                   : b.constF32x4(0.0f, 0.0f, 0.0f, 1.0f);
    ValueId extraVal = findOld(OutputSemantic::Extra, key).value_or(defaultVal);
    b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::Extra, i), extraVal});
  }
  if (abi.vsOutLayout.fogFactor) {
    ValueId fog = findOld(OutputSemantic::Fog, 0u).value_or(b.constF32(1.0f));
    b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::Fog, 1u), fog});
  }
  if (abi.vsOutLayout.pointSize) {
    ValueId ps =
        findOld(OutputSemantic::PointSize, 0u)
            .value_or(b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::ProgVsFixupConsts,
                                RuntimeUniformField::ProgVsPointSize));
    ValueId pMin = b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::ProgVsFixupConsts,
                             RuntimeUniformField::ProgVsPointSizeMin);
    ValueId pMax = b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::ProgVsFixupConsts,
                             RuntimeUniformField::ProgVsPointSizeMax);
    ValueId lo = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Max, ps, pMin});
    ValueId clamped = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Min, lo, pMax});
    b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::PointSize, 2u), clamped});
  }
  const u32 activeClipMask = abi.clipPlaneMask & ((1u << core::kMaxClipPlanes) - 1u);
  const u32 activeClipCount = static_cast<u32>(std::popcount(activeClipMask));
  if (activeClipCount == 1u) {
    const u16 i = static_cast<u16>(std::countr_zero(activeClipMask));
    ValueId plane = b.uniform(ValueType::f32Ty(4u), RuntimeUniformSource::ProgVsFixupConsts,
                              RuntimeUniformField::ProgVsClipPlanes, i);
    ValueId d = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp4, plane, finalPos});
    b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::ClipDistance, 0u), d});
  } else if (activeClipCount >= 2u) {
    for (u16 i = 0u; i < core::kMaxClipPlanes; ++i) {
      ValueId clipVal = b.constF32(1.0f);
      if ((activeClipMask & (1u << i)) != 0u) {
        ValueId plane = b.uniform(ValueType::f32Ty(4u), RuntimeUniformSource::ProgVsFixupConsts,
                                  RuntimeUniformField::ProgVsClipPlanes, i);
        clipVal = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp4, plane, finalPos});
      }
      b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::ClipDistance, i), clipVal});
    }
  }
}

ValueId emitAlphaTestTail(AbiBuilder& b, const IrAbiContract& abi, ValueId color0) {
  ValueId func{};
  if (abi.useFunctionConstants) {
    ValueId fcAlpha =
        b.emit(ValueType::u32Ty(1u), LoadFunctionConstant{FunctionConstantId::AlphaTestEnable});
    ValueId isDynamic =
        b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, fcAlpha, b.constU32(8u)});
    ValueId dynFunc = b.uniform(ValueType::u32Ty(1u), RuntimeUniformSource::FsVolatile,
                                RuntimeUniformField::FsVolatileAlphaTest);
    func =
        b.emit(ValueType::u32Ty(1u), TernaryOp{TernaryKind::Select, isDynamic, dynFunc, fcAlpha});
  } else {
    func = b.uniform(ValueType::u32Ty(1u), RuntimeUniformSource::FsVolatile,
                     RuntimeUniformField::FsVolatileAlphaTest);
  }
  ValueId ref = b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::FsVolatile,
                          RuntimeUniformField::FsVolatileAlphaRef);
  ValueId alpha = b.emit(ValueType::f32Ty(1u), ExtractLane{color0, 3u});

  auto cmpFunc = [&](u32 code, BinaryKind op) {
    ValueId k = b.constU32(code);
    ValueId isCode = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, func, k});
    ValueId cmp = b.emit(ValueType::boolTy(1u), BinaryOp{op, alpha, ref});
    return std::pair<ValueId, ValueId>{isCode, cmp};
  };

  ValueId pass = b.constBool(true);
  {
    ValueId isNever = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, func, b.constU32(1u)});
    pass = b.emit(ValueType::boolTy(1u),
                  TernaryOp{TernaryKind::Select, isNever, b.constBool(false), pass});
  }
  const std::array<std::pair<u32, BinaryKind>, 6> cases{{
      {2u, BinaryKind::Lt},
      {3u, BinaryKind::Eq},
      {4u, BinaryKind::Le},
      {5u, BinaryKind::Gt},
      {6u, BinaryKind::Ne},
      {7u, BinaryKind::Ge},
  }};
  for (auto [code, op] : cases) {
    auto [match, cond] = cmpFunc(code, op);
    pass = b.emit(ValueType::boolTy(1u), TernaryOp{TernaryKind::Select, match, cond, pass});
  }

  ValueId zeroU = b.constU32(0u);
  ValueId active = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Ne, func, zeroU});
  ValueId fail = b.emit(ValueType::boolTy(1u), UnaryOp{UnaryKind::Not, pass});
  ValueId kill = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::And, active, fail});
  b.emitVoid(Discard{kill});
  return color0;
}

ValueId emitFogTail(AbiBuilder& b, const IrAbiContract& abi, ValueId color0, InputId vposIn,
                    std::optional<InputId> fogIn) {
  ValueId dynFogMode = b.uniform(ValueType::u32Ty(1u), RuntimeUniformSource::FfpPsConsts,
                                 RuntimeUniformField::FfpPsFogMode);
  ValueId dynFogSource = b.uniform(ValueType::u32Ty(1u), RuntimeUniformSource::FfpPsConsts,
                                   RuntimeUniformField::FfpPsFogSource);
  ValueId fogMode = dynFogMode;
  ValueId useVertex =
      b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, dynFogSource, b.constU32(1u)});
  ValueId hasDynMode =
      b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Ne, dynFogMode, b.constU32(0u)});
  ValueId active = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Or, hasDynMode, useVertex});
  if (abi.useFunctionConstants) {
    // dxmt9_fc_fog encoding (matches FfpFogKind / kFogConfigTable):
    //   0 = off, 1 = table exp, 2 = table exp2, 3 = table linear, 4 = vertex fog, 5 = dynamic.
    ValueId fcFog =
        b.emit(ValueType::u32Ty(1u), LoadFunctionConstant{FunctionConstantId::FogEnable});
    ValueId isDynamic =
        b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, fcFog, b.constU32(5u)});
    ValueId isVertexFc =
        b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, fcFog, b.constU32(4u)});
    ValueId isActiveFc =
        b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Ne, fcFog, b.constU32(0u)});
    fogMode =
        b.emit(ValueType::u32Ty(1u), TernaryOp{TernaryKind::Select, isDynamic, dynFogMode, fcFog});
    useVertex = b.emit(ValueType::boolTy(1u),
                       TernaryOp{TernaryKind::Select, isDynamic, useVertex, isVertexFc});
    active = b.emit(ValueType::boolTy(1u),
                    TernaryOp{TernaryKind::Select, isDynamic, active, isActiveFc});
  }
  ValueId fogStart = b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::FfpPsConsts,
                               RuntimeUniformField::FfpPsFogStart);
  ValueId fogEnd = b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::FfpPsConsts,
                             RuntimeUniformField::FfpPsFogEnd);
  ValueId fogDensity = b.uniform(ValueType::f32Ty(1u), RuntimeUniformSource::FfpPsConsts,
                                 RuntimeUniformField::FfpPsFogDensity);
  ValueId fogColor = b.uniform(ValueType::f32Ty(4u), RuntimeUniformSource::FfpPsConsts,
                               RuntimeUniformField::FfpPsFogColor);

  ValueId vpos = b.emit(ValueType::f32Ty(4u), LoadInput{vposIn});
  ValueId posZ = b.emit(ValueType::f32Ty(1u), ExtractLane{vpos, 2u});
  ValueId posW = b.emit(ValueType::f32Ty(1u), ExtractLane{vpos, 3u});
  ValueId absPosW = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, posW});
  ValueId safePosW =
      b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Max, absPosW, b.constF32(1.0e-8f)});
  ValueId invW =
      b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, b.constF32(1.0f), safePosW});
  ValueId useWFog =
      b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, dynFogSource, b.constU32(2u)});
  ValueId fogDepth =
      b.emit(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, useWFog, invW, posZ});

  // D3D9 D3DFOGMODE (FfpLightingSemantics.lean): 1=Exp, 2=Exp2, 3=Linear.
  // Mode 3: preserve sign of (fogEnd - fogStart) for inverted ranges;
  // degenerate zero-span range uses (fogDepth < fogEnd ? 1.0 : 0.0).
  ValueId num = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Sub, fogEnd, fogDepth});
  ValueId span = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Sub, fogEnd, fogStart});
  ValueId absSpan = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, span});
  ValueId eps = b.constF32(1.0e-6f);
  ValueId isDegen = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Lt, absSpan, eps});
  ValueId safeDenom =
      b.emit(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, isDegen, b.constF32(1.0f), span});
  ValueId linRatio = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, num, safeDenom});
  ValueId rawLin = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, linRatio});
  ValueId belowEnd = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Lt, fogDepth, fogEnd});
  ValueId degenLin = b.emit(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, belowEnd,
                                                            b.constF32(1.0f), b.constF32(0.0f)});
  ValueId lin =
      b.emit(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, isDegen, degenLin, rawLin});

  // Mode 1: exp = saturate(exp(-fogDensity * fogDepth))
  // Mode 2: exp2 = saturate(exp(-(densZ * densZ)))
  // Share a single transcendental exp() across modes 1 and 2.
  ValueId densZ = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, fogDensity, fogDepth});
  ValueId densZ2 = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, densZ, densZ});
  ValueId is2 = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, fogMode, b.constU32(2u)});
  ValueId expMag = b.emit(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, is2, densZ2, densZ});
  ValueId negExpMag = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Neg, expMag});
  ValueId expRaw = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Exp, negExpMag});
  ValueId expFactor = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, expRaw});

  ValueId f = b.constF32(1.0f);
  ValueId is1 = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, fogMode, b.constU32(1u)});
  ValueId isExp = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Or, is1, is2});
  f = b.emit(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, isExp, expFactor, f});
  ValueId is3 = b.emit(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, fogMode, b.constU32(3u)});
  f = b.emit(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, is3, lin, f});

  ValueId vFog = b.constF32(1.0f);
  if (fogIn.has_value()) {
    ValueId fogVec = b.emit(ValueType::f32Ty(4u), LoadInput{*fogIn});
    ValueId fogRaw = b.emit(ValueType::f32Ty(1u), ExtractLane{fogVec, 0u});
    vFog = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, fogRaw});
  }
  ValueId factor = b.emit(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, useVertex, vFog, f});
  ValueId f4 = b.splat4(factor);
  ValueId mixed = b.emit(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Lrp, f4, color0, fogColor});

  ValueId m0 = b.emit(ValueType::f32Ty(1u), ExtractLane{mixed, 0u});
  ValueId m1 = b.emit(ValueType::f32Ty(1u), ExtractLane{mixed, 1u});
  ValueId m2 = b.emit(ValueType::f32Ty(1u), ExtractLane{mixed, 2u});
  ValueId ca = b.emit(ValueType::f32Ty(1u), ExtractLane{color0, 3u});
  ValueId fogged = b.emit(ValueType::f32Ty(4u), ConstructVec{{m0, m1, m2, ca}, 4u});

  return b.emit(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Select, active, fogged, color0});
}

ValueId emitOrderedBayerDither(AbiBuilder& b, ValueId color, InputId vposIn, u32 kind) {
  float sr = 0.0f;
  float sg = 0.0f;
  float sb = 0.0f;
  float sa = 0.0f;
  if (kind == 1u) {
    sr = 1.0f / 31.0f;
    sg = 1.0f / 63.0f;
    sb = 1.0f / 31.0f;
  } else if (kind == 2u) {
    sr = 1.0f / 31.0f;
    sg = 1.0f / 31.0f;
    sb = 1.0f / 31.0f;
  } else if (kind == 3u) {
    sr = 1.0f / 15.0f;
    sg = 1.0f / 15.0f;
    sb = 1.0f / 15.0f;
    sa = 1.0f / 15.0f;
  } else {
    return color;
  }
  const ValueId vpos = b.emit(ValueType::f32Ty(4u), LoadInput{vposIn});
  const ValueId px =
      b.emit(ValueType::f32Ty(1u),
             UnaryOp{UnaryKind::Floor, b.emit(ValueType::f32Ty(1u), ExtractLane{vpos, 0u})});
  const ValueId py =
      b.emit(ValueType::f32Ty(1u),
             UnaryOp{UnaryKind::Floor, b.emit(ValueType::f32Ty(1u), ExtractLane{vpos, 1u})});
  auto bitOf = [&](ValueId coord, float scale) -> ValueId {
    const ValueId scaled =
        b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, coord, b.constF32(scale)});
    const ValueId frac = b.emit(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Frc, scaled});
    return b.emit(
        ValueType::f32Ty(1u),
        UnaryOp{UnaryKind::Floor,
                b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, frac, b.constF32(2.0f)})});
  };
  const ValueId x0 = bitOf(px, 0.5f);
  const ValueId y0 = bitOf(py, 0.5f);
  const ValueId x1 = bitOf(px, 0.25f);
  const ValueId y1 = bitOf(py, 0.25f);
  const ValueId d0 = b.emit(
      ValueType::f32Ty(1u),
      UnaryOp{UnaryKind::Abs, b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Sub, x0, y0})});
  const ValueId d1 = b.emit(
      ValueType::f32Ty(1u),
      UnaryOp{UnaryKind::Abs, b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Sub, x1, y1})});
  ValueId idx = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, d0, b.constF32(8.0f)});
  idx = b.emit(
      ValueType::f32Ty(1u),
      BinaryOp{BinaryKind::Add, idx,
               b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, y0, b.constF32(4.0f)})});
  idx = b.emit(
      ValueType::f32Ty(1u),
      BinaryOp{BinaryKind::Add, idx,
               b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, d1, b.constF32(2.0f)})});
  idx = b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, idx, y1});
  const ValueId bayer = b.emit(
      ValueType::f32Ty(1u),
      BinaryOp{
          BinaryKind::Sub,
          b.emit(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, idx, b.constF32(1.0f / 16.0f)}),
          b.constF32(15.0f / 32.0f)});
  const ValueId step = b.constF32x4(sr, sg, sb, sa);
  const ValueId offset =
      b.emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, b.splat4(bayer), step});
  const ValueId clamped = b.emit(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, color});
  const ValueId shifted = b.emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, clamped, offset});
  return b.emit(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, shifted});
}

void emitFragmentReturnEpilogue(AbiBuilder& b, const IrAbiContract& abi,
                                const std::map<OutputSlotKey, ValueId>& oldOutputs, InputId vposIn,
                                std::optional<InputId> fogIn) {
  auto findOld = [&](OutputSemantic sem, u32 idx) -> std::optional<ValueId> {
    auto it = oldOutputs.find({sem, idx});
    if (it != oldOutputs.end()) return it->second;
    return std::nullopt;
  };

  ValueId color0 =
      findOld(OutputSemantic::Color, 0u).value_or(b.constF32x4(1.0f, 1.0f, 1.0f, 1.0f));
  if (abi.alphaTestActive) {
    color0 = emitAlphaTestTail(b, abi, color0);
  }
  if (abi.fogActive) {
    color0 = emitFogTail(b, abi, color0, vposIn, fogIn);
  }

  for (u32 i = 0u; i < abi.colorOutputCount; ++i) {
    ValueId ci =
        (i == 0u)
            ? color0
            : findOld(OutputSemantic::Color, i).value_or(b.constF32x4(1.0f, 1.0f, 1.0f, 1.0f));
    const u32 ditherKind = (abi.ditherTargetPacked >> (i * 2u)) & 0x3u;
    if (ditherKind != 0u) {
      ci = emitOrderedBayerDither(b, ci, vposIn, ditherKind);
    }
    const OutputId oid = *findOutputSlot(b.mod, OutputSemantic::Color, i);
    if (b.mod.outputs[oid.id].type.scalar == ScalarType::Float16) {
      ci = b.emit(ValueType::f16Ty(4u), UnaryOp{UnaryKind::CastF32ToF16, ci});
    }
    b.emitVoid(StoreOutput{oid, ci});
  }

  if (abi.writesDepth) {
    ValueId depthVal = findOld(OutputSemantic::Depth, 0u).value_or([&] {
      ValueId vpos = b.emit(ValueType::f32Ty(4u), LoadInput{vposIn});
      return b.emit(ValueType::f32Ty(1u), ExtractLane{vpos, 2u});
    }());
    b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::Depth, 0u), depthVal});
  }
  if (abi.multisampleMaskActive) {
    ValueId sm = b.uniform(ValueType::u32Ty(1u), RuntimeUniformSource::FsVolatile,
                           RuntimeUniformField::FsVolatileSampleMask);
    b.emitVoid(StoreOutput{*findOutputSlot(b.mod, OutputSemantic::SampleMask, 0u), sm});
  }
}

void remapPhisAndControlFlow(IrModule& mod, const std::vector<ValueId>& remap) {
  auto resolve = [&](ValueId& v) {
    if (v.valid() && v.id < remap.size() && remap[v.id].valid()) {
      v = remap[v.id];
    }
  };
  for (auto& bb : mod.blocks) {
    for (u32 idx : bb.instIndices) {
      if (auto* phi = std::get_if<Phi>(&mod.instructions[idx].payload)) {
        for (auto& [_, val] : phi->incoming) {
          resolve(val);
        }
      }
    }
    if (auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      resolve(cbr->cond);
    }
  }
  auto remapNode = [&](auto& self, std::vector<StructuredNode>& nodes) -> void {
    for (auto& n : nodes) {
      if (auto* ifn = std::get_if<IfNode>(&n)) {
        resolve(ifn->cond);
        self(self, ifn->thenBody);
        self(self, ifn->elseBody);
      } else if (auto* ln = std::get_if<LoopNode>(&n)) {
        resolve(ln->continueCond);
        self(self, ln->body);
      } else if (auto* bn = std::get_if<BreakNode>(&n)) {
        if (bn->cond) resolve(*bn->cond);
      } else if (auto* cn = std::get_if<CallNode>(&n)) {
        self(self, cn->body);
      }
    }
  };
  remapNode(remapNode, mod.structuredBody);
}

}  // namespace

shaders::VSOutLayout collectIrFragmentVaryingLiveness(const IrModule& mod, bool includeFogTail) {
  auto layout = shaders::positionOnlyVSOutLayout();
  if (mod.stage != D3DShaderStage::Pixel) {
    return layout;
  }

  // Compute exact backward demanded-lane masks per input declaration so
  // texcoord varyings narrow to float/float2/float3 instead of always float4.
  // Non-shadow-compare 2D samplers only demand `.xy`; draws that bind a
  // hardware shadow-compare depth texture widen active texcoords to >= 3 lanes
  // when resolving `VSOutLayout`.
  const std::vector<u8> demanded =
      computeIrDemandedLaneMasks(mod, generated::OptDemandPassKind::VaryingLiveness);
  std::vector<u8> inputDemanded(mod.inputs.size(), 0u);
  bool anyInputLoadSeen = false;
  for (u32 idx = 0u; idx < mod.instructions.size(); ++idx) {
    const auto& inst = mod.instructions[idx];
    if (inst.dead) continue;
    if (const auto* li = std::get_if<LoadInput>(&inst.payload)) {
      if (li->input.valid() && li->input.id < inputDemanded.size()) {
        const u8 dmask = idx < demanded.size() ? demanded[idx] : 0xfu;
        inputDemanded[li->input.id] |= dmask;
        anyInputLoadSeen = true;
      }
    }
  }
  auto widthFromMask = [](u8 mask) noexcept -> std::uint8_t {
    if (mask & 0x8u) return 4u;
    if (mask & 0x4u) return 3u;
    if (mask & 0x2u) return 2u;
    if (mask & 0x1u) return 1u;
    return 0u;
  };
  std::array<std::uint8_t, shaders::kMaxVsOutTexcoords> tcWidths{};
  auto noteTexcoord = [&](u32 index, u8 mask) {
    if (index >= shaders::kMaxVsOutTexcoords) return;
    if (mod.major == 1u && mod.minor < 4u && mask != 0u) {
      mask = 0xfu;  // ps_1_x PROJECTED lowering divides by .w after varying liveness.
    }
    const std::uint8_t w = widthFromMask(mask);
    if (w == 0u) return;
    markTexcoord(layout, index);
    tcWidths[index] = std::max(tcWidths[index], w);
  };

  for (u32 i = 0u; i < mod.inputs.size(); ++i) {
    const auto& in = mod.inputs[i];
    const u8 dmask = anyInputLoadSeen ? inputDemanded[i] : 0xfu;
    if (mod.major >= 3u) {
      if (in.semantic == InputSemantic::VPos || in.semantic == InputSemantic::VFace ||
          in.semantic == InputSemantic::PointCoord || in.usage > shaders::kMaxD3dDeclUsage) {
        continue;
      }
      const std::uint8_t w = widthFromMask(dmask);
      if (w == 0u) continue;
      if (shaders::classifySm3Varying(static_cast<u8>(in.usage), static_cast<u8>(in.usageIndex)) ==
          shaders::Sm3VaryingKind::Texcoord) {
        noteTexcoord(in.usageIndex, dmask);
      } else {
        shaders::recordLiveSm3Varying(layout, static_cast<u8>(in.usage),
                                      static_cast<u8>(in.usageIndex), w);
      }
      continue;
    }
    switch (in.semantic) {
      case InputSemantic::Color:
        if (dmask == 0u) break;
        if (in.registerIndex == 0u) {
          layout.color = true;
        } else if (in.registerIndex == 1u) {
          noteTexcoord(0u, dmask);
          layout.secondaryColor = true;
        } else if (in.registerIndex == 2u) {
          layout.secondaryColor = true;
        } else if (in.registerIndex == 3u) {
          layout.fogFactor = true;
        } else {
          noteTexcoord(in.registerIndex, dmask);
        }
        break;
      case InputSemantic::Texcoord:
        noteTexcoord(in.registerIndex, dmask);
        break;
      case InputSemantic::Fog:
        if (dmask != 0u) layout.fogFactor = true;
        break;
      case InputSemantic::PointSize:
        if (dmask != 0u) layout.pointSize = true;
        break;
      case InputSemantic::Other:
        noteTexcoord(in.registerIndex, dmask);
        break;
      case InputSemantic::VPos:
      case InputSemantic::VFace:
      case InputSemantic::PointCoord:
      case InputSemantic::Position:
      case InputSemantic::Normal:
        break;
    }
  }

  for (u32 s = 0u; s < shaders::kMaxVsOutTexcoords; ++s) {
    if ((layout.texcoordMask & (1u << s)) != 0u && tcWidths[s] >= 1u && tcWidths[s] <= 4u) {
      layout.texcoordWidth[s] = tcWidths[s];
    }
  }

  if (includeFogTail && mod.major < 3u) {
    layout.fogFactor = true;
  }

  const u8 dbg = parseFragmentDebugMode();
  if (dbg == 1u || dbg == 2u || dbg == 4u || dbg == 5u || dbg == 6u) {
    markTexcoord(layout, 0u);
    layout.texcoordWidth[0] = std::max<std::uint8_t>(layout.texcoordWidth[0], 2u);
  }
  return layout;
}

void lowerRuntimeAbiImpl(IrModule& mod, const ShaderIR* decodedForLayout,
                         const drawshader::ShaderSourceContext& ctx, AbiTranslationTrace* outTrace,
                         bool fastMath) {
  if (mod.hasUnsupportedLowering || mod.blocks.empty()) {
    return;
  }
  IrModule preAbiSnap;
  u32 preAbiInstCount = 0u;
  if (outTrace != nullptr) {
    preAbiSnap = mod;
    preAbiInstCount = static_cast<u32>(mod.instructions.size());
  }

  if (mod.stage == D3DShaderStage::Pixel && mod.major == 1u) {
    for (auto& s : mod.samplers) {
      if (s.index < ctx.textureTypes.size()) {
        s.textureType = ctx.textureTypes[s.index];
      }
    }
  }

  IrAbiContract abi;
  const u16 rawUsedMask = collectSamplerUsageMasks(mod).sampled;
  abi.bindingMode = BindingMode::DirectSlots;
  abi.useFunctionConstants = ctx.useFunctionConstants;
  abi.fcFogEligible = false;
  abi.vsOutLayout = ctx.vsOutLayout;
  abi.ditherTargetPacked = ctx.ditherTargetPacked;
  abi.meshEmulationMode = (mod.stage == D3DShaderStage::Vertex) ? ctx.meshEmulationMode : 0u;
  abi.halfColorOutputMask = ctx.halfColorOutputMask;
  abi.clipPlaneMask = static_cast<u8>(ctx.clipPlaneMask & 0x3fu);
  abi.isPointPrimitive = ctx.isPointPrimitive;
  abi.pointSpriteEnable = (mod.stage == D3DShaderStage::Pixel) && ctx.pointSpriteEnable;
  abi.fragmentlessDepthOnly = ctx.fragmentlessDepthOnly;
  if (abi.fragmentlessDepthOnly && mod.stage == D3DShaderStage::Vertex) {
    abi.vsOutLayout.texcoordMask = 0u;
    abi.vsOutLayout.color = false;
    abi.vsOutLayout.secondaryColor = false;
    abi.vsOutLayout.fogFactor = false;
    abi.vsOutLayout.pointSize = (abi.meshEmulationMode == 1u);
    abi.vsOutLayout.extraVaryingCount = 0u;
  }
  abi.stripAlphaTestForDebug = ctx.stripAlphaTestForDebug;
  abi.stripFogForDebug = ctx.stripFogForDebug;
  abi.alphaTestActive =
      (ctx.useFunctionConstants || ctx.alphaTestActive) && !ctx.stripAlphaTestForDebug;
  const bool pixelFogAllowed = mod.stage != D3DShaderStage::Pixel || mod.major < 3u;
  abi.fogActive = pixelFogAllowed && (abi.fcFogEligible || ctx.fogActive) && !ctx.stripFogForDebug;
  abi.sampleCount = ctx.sampleCount;
  abi.multisampleMaskActive = ctx.sampleCount > 1u && ctx.multisampleMaskActive;
  abi.flipVertexY = (mod.stage == D3DShaderStage::Vertex) && debug::flipTranslatedVertexY();
  abi.forcePixelVFlip = (mod.stage == D3DShaderStage::Pixel) && debug::forcePixelVFlip();
  abi.forceFullscreenVertex =
      (mod.stage == D3DShaderStage::Vertex) && debug::forceFullscreenVertexShader();
  abi.forceFragmentColor =
      (mod.stage == D3DShaderStage::Pixel) && debug::forceFragmentShaderColor();
  abi.fragmentDebugMode = (mod.stage == D3DShaderStage::Pixel) ? parseFragmentDebugMode() : 0u;
  abi.sanitizeNonFinite = (mod.stage == D3DShaderStage::Pixel) && isSanitizeNonFiniteDebugMode();
  abi.x8AlphaOneTextureMask = ctx.x8AlphaOneTextureMask;
  abi.floatRtOneFillPacked = ctx.floatRtOneFillPacked;
  abi.shadowCompareMask = static_cast<u16>(ctx.shadowCompareMask & 0xffffu);
  u16 fusedTileMask = 0u;
  if (mod.stage == D3DShaderStage::Pixel) {
    auto addFusedTileInput = [&](u8 sampler, u8 logicalSlot) {
      if (sampler >= core::kMaxFragmentSamplers || logicalSlot >= 8u) return;
      if (abi.fusedTileInputCount >= abi.fusedTileInputSamplers.size()) return;
      for (u8 i = 0u; i < abi.fusedTileInputCount; ++i) {
        if (abi.fusedTileInputSamplers[i] == sampler) return;
      }
      const u8 idx = abi.fusedTileInputCount++;
      abi.fusedTileInputSamplers[idx] = sampler;
      abi.fusedTileLogicalSlots[idx] = logicalSlot;
      fusedTileMask = static_cast<u16>(fusedTileMask | (1u << sampler));
    };
    for (size_t i = 0u; i < ctx.fusedTileInputSamplers.size(); ++i) {
      if (ctx.fusedTileInputSamplers[i] < core::kMaxFragmentSamplers &&
          ctx.fusedTileLogicalSlots[i] < 8u) {
        addFusedTileInput(ctx.fusedTileInputSamplers[i], ctx.fusedTileLogicalSlots[i]);
      }
    }
  }
  const auto sm = shaders::generated::computeRuntimeAbiSamplerMasks(
      mod.stage == D3DShaderStage::Pixel, rawUsedMask, ctx.halfSampleSafeMask,
      ctx.sampledDepthTextureMask, ctx.shadowCompareMask, ctx.fetch4SamplerMask, fusedTileMask,
      ctx.samplerLodBias);
  abi.usedSamplerMask = sm.usedSamplerMask;
  abi.sampledDepthTextureMask = sm.sampledDepthTextureMask;
  abi.sampledDepthUsedMask = sm.sampledDepthUsedMask;
  abi.shadowCompareUsedMask = sm.shadowCompareUsedMask;
  abi.halfSampleSafeMask = sm.halfSampleSafeMask;
  abi.fetch4SamplerMask = sm.fetch4SamplerMask;
  abi.samplerLodBias = sm.usesSamplerLodBias;
  abi.unboundTextureFallback = ctx.unboundTextureFallback;
  abi.boundTextureMask = 0u;
  for (size_t i = 0u; i < ctx.textures.size() && i < 16u; ++i) {
    if (ctx.textures[i]) {
      abi.boundTextureMask |= static_cast<u16>(1u << i);
    }
  }

  if (mod.stage == D3DShaderStage::Vertex) {
    std::array<bool, 16> reads{};
    for (const auto& inst : mod.instructions) {
      if (inst.dead) continue;
      if (const auto* li = std::get_if<LoadInput>(&inst.payload)) {
        if (li->input.valid() && li->input.id < mod.inputs.size()) {
          const u32 r = mod.inputs[li->input.id].registerIndex;
          if (r < 16u) reads[r] = true;
        }
      }
    }
    std::optional<ffp::VertexShaderInputLayout> layout;
    if (decodedForLayout) {
      layout = translator::detail_::decodeVertexShaderInputLayout(*decodedForLayout, ctx);
    }
    bool allStageInSupported = true;
    if (layout) {
      abi.vertexDefaultStride = layout->stride;
      abi.vertexStreamMask = layout->streamMask;
      for (size_t s = 0u; s < 16u && s < layout->streamStrides.size(); ++s) {
        abi.vertexStreamStrides[s] = layout->streamStrides[s];
      }
      for (size_t i = 0u; i < 16u && i < layout->inputs.size(); ++i) {
        abi.vertexInputs[i].read = reads[i];
        if (layout->inputs[i].valid && reads[i]) {
          abi.needsVertexFetch = true;
          abi.vertexInputs[i].valid = true;
          abi.vertexInputs[i].stream = static_cast<u8>(layout->inputs[i].stream);
          abi.vertexInputs[i].offset = static_cast<u16>(layout->inputs[i].offset);
          abi.vertexInputs[i].d3dType = static_cast<u8>(layout->inputs[i].type);
          abi.vertexInputs[i].usage = static_cast<u8>(layout->inputs[i].usage);
          abi.vertexInputs[i].usageIndex = static_cast<u8>(layout->inputs[i].usageIndex);
          if (!shaders::vertexFormatInfo(abi.vertexInputs[i].d3dType).supported) {
            allStageInSupported = false;
          }
        }
      }
    } else {
      for (size_t i = 0u; i < 16u; ++i) {
        abi.vertexInputs[i].read = reads[i];
      }
    }
    const bool useStageIn = ctx.useStageInVertexFetch && abi.needsVertexFetch &&
                            allStageInSupported && !abi.forceFullscreenVertex &&
                            abi.meshEmulationMode == 0u;
    abi.vertexFetchMode = useStageIn ? VertexFetchMode::StageIn : VertexFetchMode::RawBufferPull;
    abi.usesProgVsFixup = true;
    abi.usesVsBankedFloat = (abi.meshEmulationMode == 0u) && ctx.vsDirectBankedFloat;
    u16 bankMask = 0u;
    bool hasRuntimeIntConst = false;
    bool hasRuntimeBoolConst = false;
    for (const auto& inst : mod.instructions) {
      if (inst.dead) continue;
      if (const auto* cf = std::get_if<LoadConstFloat>(&inst.payload)) {
        if (cf->relAddr.has_value()) {
          bankMask = static_cast<u16>((1u << uniform::kVsDirectBankCount) - 1u);
        } else if (mod.hasRuntimeConstWrites || !mod.defFloats.contains(cf->index)) {
          const u32 c = std::min(cf->index, core::kMaxVertexConstants - 1u);
          const u32 b = uniform::vsDirectBankForReg(c);
          bankMask |= static_cast<u16>(1u << b);
        }
      } else if (const auto* ci = std::get_if<LoadConstInt>(&inst.payload)) {
        if (!mod.defInts.contains(ci->index)) {
          hasRuntimeIntConst = true;
        }
      } else if (const auto* cb = std::get_if<LoadConstBool>(&inst.payload)) {
        if (!mod.defBools.contains(cb->index)) {
          hasRuntimeBoolConst = true;
        }
      }
    }
    abi.usesDrawVolatile = (abi.vertexFetchMode != VertexFetchMode::StageIn) || hasRuntimeBoolConst;
    if (mod.hasRelativeConstReads) {
      bankMask = static_cast<u16>((1u << uniform::kVsDirectBankCount) - 1u);
    }
    abi.usedVsBankMask = abi.usesVsBankedFloat ? bankMask : 0u;
    abi.usesVsConsts = !abi.usesVsBankedFloat ? true : hasRuntimeIntConst;
    abi.usesCompactIntConsts = abi.usesVsBankedFloat && hasRuntimeIntConst;
  } else {
    abi.usesPsBankedFloat = ctx.psDirectBankedFloat;
    u8 psBankMask = 0u;
    bool hasRuntimePsIntConst = false;
    if (abi.usesPsBankedFloat) {
      for (const auto& inst : mod.instructions) {
        if (inst.dead) continue;
        if (const auto* cf = std::get_if<LoadConstFloat>(&inst.payload)) {
          if (cf->relAddr.has_value()) {
            psBankMask = 0x7fu;
          } else if (mod.hasRuntimeConstWrites || !mod.defFloats.contains(cf->index)) {
            const u32 c = std::min(cf->index, core::kMaxPixelConstants - 1u);
            psBankMask |= static_cast<u8>(1u << (c >> 5u));
          }
        } else if (const auto* ci = std::get_if<LoadConstInt>(&inst.payload)) {
          if (!mod.defInts.contains(ci->index)) {
            hasRuntimePsIntConst = true;
          }
        }
      }
      if (mod.hasRelativeConstReads) {
        psBankMask = 0x7fu;
      }
    }
    abi.usedPsBankMask = abi.usesPsBankedFloat ? psBankMask : 0u;
    abi.usesPsConsts = !abi.usesPsBankedFloat ? true : hasRuntimePsIntConst;
    abi.usesCompactIntConsts = abi.usesPsBankedFloat && hasRuntimePsIntConst;
    abi.usesFsVolatile = true;
    abi.usesSamplerLodBias = abi.samplerLodBias;
    for (const auto& o : mod.outputs) {
      if (o.semantic == OutputSemantic::Color) {
        abi.colorOutputCount = std::max(abi.colorOutputCount, o.registerIndex + 1u);
      } else if (o.semantic == OutputSemantic::Depth) {
        abi.writesDepth = true;
      }
    }
    abi.colorOutputCount = std::clamp(abi.colorOutputCount, 1u, core::kMaxRenderTargets);
    const u8 validColorMask = static_cast<u8>((1u << abi.colorOutputCount) - 1u);
    abi.halfColorOutputMask = static_cast<u8>(abi.halfColorOutputMask & validColorMask);

    bool hasBumpEnv = false;
    for (const auto& inst : mod.instructions) {
      if (!inst.dead) {
        if (const auto* lru = std::get_if<LoadRuntimeUniform>(&inst.payload)) {
          if (lru->source == RuntimeUniformSource::FfpPsConsts) {
            hasBumpEnv = true;
            break;
          }
        }
      }
    }
    abi.usesFfpPsConsts = abi.fogActive || hasBumpEnv;

    for (auto& in : mod.inputs) {
      if (in.semantic == InputSemantic::VFace) {
        abi.usesVFaceInput = true;
      }
      if (ctx.flatShading) {
        const bool isColor0 =
            (mod.major >= 3u)
                ? (in.usage == translator::detail_::kD3DDeclUsageColor && in.usageIndex == 0u)
                : (in.semantic == InputSemantic::Color && in.registerIndex == 0u);
        const bool isColor1 =
            (mod.major >= 3u)
                ? (in.usage == translator::detail_::kD3DDeclUsageColor && in.usageIndex == 1u)
                : (in.semantic == InputSemantic::Color && in.registerIndex == 1u);
        if (isColor0) {
          in.flat = true;
          abi.flatColor = true;
        } else if (isColor1) {
          in.flat = true;
          abi.flatSecondaryColor = true;
        }
      }
      if (!in.centroid) {
        continue;
      }
      if (mod.major >= 3u) {
        if (in.semantic == InputSemantic::VPos || in.semantic == InputSemantic::VFace ||
            in.semantic == InputSemantic::PointCoord || in.usage > shaders::kMaxD3dDeclUsage) {
          continue;
        }
        const auto resolved = shaders::resolveSm3VaryingSlot(
            abi.vsOutLayout, static_cast<u8>(in.usage), static_cast<u8>(in.usageIndex));
        if (resolved.extraSlot >= 0) {
          abi.centroidExtraVaryingMask |= (1u << static_cast<u32>(resolved.extraSlot));
        } else if (resolved.kind == shaders::ResolvedVaryingKind::LocnFloat4 ||
                   resolved.kind == shaders::ResolvedVaryingKind::LocnScalarF32) {
          switch (shaders::classifySm3Varying(static_cast<u8>(in.usage),
                                              static_cast<u8>(in.usageIndex))) {
            case shaders::Sm3VaryingKind::Color0:
              abi.centroidColor = true;
              break;
            case shaders::Sm3VaryingKind::Color1:
              abi.centroidSecondaryColor = true;
              break;
            case shaders::Sm3VaryingKind::Texcoord:
              if (in.usageIndex < shaders::kMaxVsOutTexcoords) {
                abi.centroidTexcoordMask |= (1u << in.usageIndex);
              }
              break;
            case shaders::Sm3VaryingKind::Fog0:
              abi.centroidFogFactor = true;
              break;
            default:
              break;
          }
        }
        continue;
      }
      if (in.semantic == InputSemantic::Color) {
        if (in.registerIndex == 0u) {
          abi.centroidColor = true;
        } else if (in.registerIndex == 1u) {
          abi.centroidSecondaryColor = true;
        }
      } else if (in.semantic == InputSemantic::Fog) {
        abi.centroidFogFactor = true;
      } else if (in.semantic == InputSemantic::Texcoord) {
        if (in.registerIndex < shaders::kMaxVsOutTexcoords) {
          abi.centroidTexcoordMask |= (1u << in.registerIndex);
        }
      } else if (in.semantic == InputSemantic::Other &&
                 in.registerIndex < shaders::kMaxVsOutTexcoords) {
        abi.centroidTexcoordMask |= (1u << in.registerIndex);
      }
    }
  }

  InputId fragVposIn{};
  std::optional<InputId> fragFogIn;
  InputId fragPointCoordIn{};
  if (mod.stage == D3DShaderStage::Pixel &&
      (abi.fogActive || abi.writesDepth || abi.ditherTargetPacked != 0u)) {
    fragVposIn =
        findOrCreateInput(mod, InputSemantic::VPos, 0u, translator::detail_::kD3DDeclUsagePosition,
                          0u, ValueType::f32Ty(4u));
    if (abi.fogActive && abi.vsOutLayout.fogFactor) {
      fragFogIn =
          findOrCreateInput(mod, InputSemantic::Fog, 3u, translator::detail_::kD3DDeclUsageFog, 0u,
                            ValueType::f32Ty(4u));
    }
  }
  if (mod.stage == D3DShaderStage::Pixel && abi.pointSpriteEnable) {
    for (const auto& inst : mod.instructions) {
      if (inst.dead) continue;
      if (const auto* li = std::get_if<LoadInput>(&inst.payload)) {
        if (li->input.valid() && li->input.id < mod.inputs.size() &&
            mod.inputs[li->input.id].semantic == InputSemantic::Texcoord) {
          fragPointCoordIn =
              findOrCreateInput(mod, InputSemantic::PointCoord, 0u, 0u, 0u, ValueType::f32Ty(2u));
          abi.usesPointCoordInput = true;
          break;
        }
      }
    }
  }

  const std::vector<OutputDecl> preAbiOutputs = mod.outputs;
  buildPostAbiOutputs(mod, abi);

  const u32 origInstCount = static_cast<u32>(mod.instructions.size());
  std::vector<ValueId> remap(origInstCount);
  for (u32 i = 0u; i < origInstCount; ++i) {
    remap[i] = ValueId{i};
  }

  auto resolveVal = [&](ValueId& v) {
    if (v.valid() && v.id < remap.size() && remap[v.id].valid()) {
      v = remap[v.id];
    }
  };
  auto rewriteOperands = [&](InstPayload& p) {
    std::visit(Overloaded{
                   [](ConstFloat&) {},
                   [](ConstFloat4&) {},
                   [](ConstInt&) {},
                   [](ConstUInt&) {},
                   [](ConstBool&) {},
                   [](LoadInput&) {},
                   [&](LoadConstFloat& x) {
                     if (x.relAddr) resolveVal(*x.relAddr);
                   },
                   [](LoadConstInt&) {},
                   [](LoadConstBool&) {},
                   [&](LoadScratch& x) { resolveVal(x.index); },
                   [&](StoreScratch& x) {
                     resolveVal(x.index);
                     resolveVal(x.value);
                   },
                   [&](UnaryOp& x) { resolveVal(x.src); },
                   [&](BinaryOp& x) {
                     resolveVal(x.lhs);
                     resolveVal(x.rhs);
                   },
                   [&](TernaryOp& x) {
                     resolveVal(x.a);
                     resolveVal(x.b);
                     resolveVal(x.c);
                   },
                   [&](Swizzle& x) { resolveVal(x.src); },
                   [&](ExtractLane& x) { resolveVal(x.src); },
                   [&](ConstructVec& x) {
                     for (u8 c = 0u; c < x.count && c < 4u; ++c)
                       resolveVal(x.elems[c]);
                   },
                   [&](WriteMaskMerge& x) {
                     resolveVal(x.base);
                     resolveVal(x.value);
                   },
                   [&](SampleTex& x) {
                     resolveVal(x.coord);
                     if (x.biasOrLod) resolveVal(*x.biasOrLod);
                     if (x.ddx) resolveVal(*x.ddx);
                     if (x.ddy) resolveVal(*x.ddy);
                     if (x.ps1BumpDelta) resolveVal(*x.ps1BumpDelta);
                   },
                   [&](Discard& x) {
                     if (x.condition) resolveVal(*x.condition);
                   },
                   [&](StoreOutput& x) { resolveVal(x.value); },
                   [](LoadRuntimeUniform&) {},
                   [](LoadFunctionConstant&) {},
                   [](LoadVertexStream&) {},
                   [](Phi&) {},
               },
               p);
  };

  for (u32 bIdx = 0u; bIdx < mod.blocks.size(); ++bIdx) {
    std::vector<u32> oldInsts = std::move(mod.blocks[bIdx].instIndices);
    std::vector<u32> newInsts;
    newInsts.reserve(oldInsts.size() + 32u);
    AbiBuilder builder{mod, newInsts, remap};
    const bool isRetBlock = std::holds_alternative<Return>(mod.blocks[bIdx].terminator);
    std::map<OutputSlotKey, ValueId> oldRetOutputs;

    for (u32 idx : oldInsts) {
      IrInstruction& inst = mod.instructions[idx];
      if (inst.dead) continue;
      rewriteOperands(inst.payload);

      if (mod.stage == D3DShaderStage::Vertex &&
          abi.vertexFetchMode == VertexFetchMode::RawBufferPull) {
        if (const auto* li = std::get_if<LoadInput>(&inst.payload)) {
          const u32 r = mod.inputs[li->input.id].registerIndex;
          if (r < 16u && abi.vertexInputs[r].valid) {
            const auto& vb = abi.vertexInputs[r];
            const u32 stride =
                vb.stream == 0u ? abi.vertexDefaultStride : abi.vertexStreamStrides[vb.stream];
            ValueId loaded =
                builder.emit(ValueType::f32Ty(4u),
                             LoadVertexStream{vb.stream, vb.offset, vb.d3dType, stride, li->input});
            remap[idx] = loaded;
            mod.instructions[idx].dead = true;
            continue;
          }
        }
      }

      if (mod.stage == D3DShaderStage::Pixel) {
        if (abi.pointSpriteEnable && fragPointCoordIn.valid()) {
          if (const auto* li = std::get_if<LoadInput>(&inst.payload)) {
            if (li->input.valid() && li->input.id < mod.inputs.size() &&
                mod.inputs[li->input.id].semantic == InputSemantic::Texcoord) {
              ValueId pc2 = builder.emit(ValueType::f32Ty(2u), LoadInput{fragPointCoordIn});
              ValueId px = builder.emit(ValueType::f32Ty(1u), ExtractLane{pc2, 0u});
              ValueId py = builder.emit(ValueType::f32Ty(1u), ExtractLane{pc2, 1u});
              ValueId pc4 = builder.emit(
                  ValueType::f32Ty(4u),
                  ConstructVec{{px, py, builder.constF32(0.0f), builder.constF32(1.0f)}, 4u});
              remap[idx] = pc4;
              mod.instructions[idx].dead = true;
              continue;
            }
          }
        }
        if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
          if (u->op == UnaryKind::Ddx || u->op == UnaryKind::Ddy) {
            const IrInstruction* srcInst = mod.getInst(u->src);
            if (srcInst) {
              if (const auto* li = std::get_if<LoadInput>(&srcInst->payload)) {
                if (mod.inputs[li->input.id].semantic == InputSemantic::VPos) {
                  remap[idx] = (u->op == UnaryKind::Ddx)
                                   ? builder.constF32x4(1.0f, 0.0f, 0.0f, 0.0f)
                                   : builder.constF32x4(0.0f, 1.0f, 0.0f, 0.0f);
                  mod.instructions[idx].dead = true;
                  continue;
                }
              }
            }
          }
        }
        if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
          SampleTex copy = *st;
          const PrecisionHint origPrecision = inst.precision;
          const bool ps1x = mod.stage == D3DShaderStage::Pixel && decodedForLayout != nullptr &&
                            decodedForLayout->major == 1u && decodedForLayout->minor < 4u;
          ValueId rep = emitSampleTransform(builder, copy, origPrecision, abi, ctx, ps1x);
          remap[idx] = rep;
          mod.instructions[idx].dead = true;
          continue;
        }
      }

      if (mod.stage == D3DShaderStage::Vertex) {
        if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
          if (st->sampler.valid() && st->sampler.id < mod.samplers.size()) {
            const u32 stage = mod.samplers[st->sampler.id].index;
            const u32 globalStage = core::kMaxFragmentSamplers + stage;
            const bool needsX8 = globalStage < core::kMaxSamplers &&
                                 ((abi.x8AlphaOneTextureMask & (1u << globalStage)) != 0u);
            const u32 floatFill =
                globalStage < core::kMaxSamplers
                    ? static_cast<u32>((abi.floatRtOneFillPacked >> (globalStage * 2u)) & 0x3ull)
                    : 0u;
            if (needsX8 || floatFill != 0u) {
              SampleTex copy = *st;
              copy.allowPs1StageProjection = false;
              copy.ps1BumpDelta.reset();
              const PrecisionHint origPrecision = inst.precision;
              ValueId rep = builder.emit(ValueType::f32Ty(4u), copy, origPrecision);
              rep = emitPostSampleOneFill(builder, rep, globalStage, abi, /*applyFloatFill=*/true,
                                          origPrecision);
              remap[idx] = rep;
              mod.instructions[idx].dead = true;
              continue;
            }
          }
        }
      }

      if (isRetBlock) {
        if (const auto* so = std::get_if<StoreOutput>(&inst.payload)) {
          if (so->output.valid() && so->output.id < preAbiOutputs.size()) {
            oldRetOutputs[normalizedPreAbiKey(mod.stage, preAbiOutputs[so->output.id])] = so->value;
          }
          mod.instructions[idx].dead = true;
          continue;
        }
      }

      newInsts.push_back(idx);
    }

    if (isRetBlock) {
      if (mod.stage == D3DShaderStage::Vertex) {
        emitVertexReturnEpilogue(builder, abi, oldRetOutputs);
      } else {
        emitFragmentReturnEpilogue(builder, abi, oldRetOutputs, fragVposIn, fragFogIn);
      }
    }
    mod.blocks[bIdx].instIndices = std::move(newInsts);
  }
  mod.abiContract = abi;
  remapPhisAndControlFlow(mod, remap);

  IrModule midAbiSnap;
  std::vector<u32> midToPreVal;
  std::vector<u32> midToPreBlock;
  std::vector<u32> optPostToMidVal;
  std::vector<u32> optPostToMidBlock;
  std::vector<std::vector<u32>> optDomMid;
  if (outTrace != nullptr) {
    midAbiSnap = mod;
    midToPreVal.assign(midAbiSnap.instructions.size(), kInvalidId);
    for (u32 i = 0u; i < preAbiInstCount && i < midToPreVal.size(); ++i) {
      midToPreVal[i] = i;
    }
    midToPreBlock.resize(midAbiSnap.blocks.size());
    for (u32 b = 0u; b < midAbiSnap.blocks.size(); ++b) {
      midToPreBlock[b] = b;
    }
    optDomMid = computeIrDominators(midAbiSnap);
  }

  // Strip dead pre-ABI nodes and fold/CSE post-ABI constants & uniform loads.
  optimizeSsaIrTracked(mod,
                       IrOptOptions{
                           .enableConstantFolding = true,
                           .enableAlgebraicSimplification = true,
                           .enableCse = true,
                           .enableDeadBranchElimination = true,
                           .enableDce = true,
                           .enableHeavyBranchSplit = false,
                           .fastMath = fastMath,
                       },
                       outTrace != nullptr ? &optPostToMidVal : nullptr,
                       outTrace != nullptr ? &optPostToMidBlock : nullptr);

  if (mod.stage == D3DShaderStage::Pixel && mod.abiContract.has_value()) {
    bool hasFsVolatile =
        mod.abiContract->forceFragmentColor && mod.abiContract->multisampleMaskActive;
    for (const auto& inst : mod.instructions) {
      if (hasFsVolatile) break;
      if (inst.dead) continue;
      if (const auto* lru = std::get_if<LoadRuntimeUniform>(&inst.payload)) {
        if (lru->source == RuntimeUniformSource::FsVolatile) {
          hasFsVolatile = true;
          break;
        }
      } else if (const auto* cb = std::get_if<LoadConstBool>(&inst.payload)) {
        if (!mod.defBools.contains(cb->index)) {
          hasFsVolatile = true;
          break;
        }
      }
    }
    mod.abiContract->usesFsVolatile = hasFsVolatile;
  }

  if (outTrace != nullptr && mod.abiContract.has_value()) {
    const auto& finalAbi = *mod.abiContract;
    midAbiSnap.abiContract = finalAbi;
    const bool isVs = mod.stage == D3DShaderStage::Vertex;
    AbiInputSnapshot inSnap{};
    inSnap.isVs = isVs;
    inSnap.major = mod.major;
    inSnap.isRawBufferPull = isVs && finalAbi.vertexFetchMode == VertexFetchMode::RawBufferPull;
    inSnap.useDirectBanks = isVs ? finalAbi.usesVsBankedFloat : finalAbi.usesPsBankedFloat;
    inSnap.useCompactInt = finalAbi.usesCompactIntConsts;
    inSnap.useFunctionConstants = finalAbi.useFunctionConstants;
    u32 forceWhiteMask = ctx.forceTextureWhiteForDebug ? 0xffffu : 0u;
    if (ctx.forceSampledDepthWhiteForDebug) {
      forceWhiteMask |= static_cast<u32>(ctx.sampledDepthTextureMask);
    }
    inSnap.forceWhiteSamplerMask = forceWhiteMask;
    inSnap.boundTextureMask =
        finalAbi.unboundTextureFallback ? static_cast<u32>(finalAbi.boundTextureMask) : 0xffffu;
    inSnap.sampledDepthMask = static_cast<u32>(finalAbi.sampledDepthUsedMask);
    inSnap.shadowCompareMask = static_cast<u32>(finalAbi.shadowCompareUsedMask);
    inSnap.halfSampleSafeMask = static_cast<u32>(finalAbi.halfSampleSafeMask);
    inSnap.fetch4SamplerMask = static_cast<u32>(finalAbi.fetch4SamplerMask);
    inSnap.x8AlphaOneMask = static_cast<u32>(finalAbi.x8AlphaOneTextureMask);
    inSnap.floatRtOneFillPacked = finalAbi.floatRtOneFillPacked;
    inSnap.flipSample2D = finalAbi.forcePixelVFlip;
    inSnap.samplerLodBias = finalAbi.usesSamplerLodBias;
    inSnap.fusedTileInputCount = finalAbi.fusedTileInputCount;
    for (u8 ti = 0u;
         ti < finalAbi.fusedTileInputCount && ti < finalAbi.fusedTileInputSamplers.size(); ++ti) {
      inSnap.fusedTilePairs.emplace_back(static_cast<u32>(finalAbi.fusedTileInputSamplers[ti]),
                                         static_cast<u32>(finalAbi.fusedTileLogicalSlots[ti]));
    }
    inSnap.flipY = finalAbi.flipVertexY;
    inSnap.halfPixelFixup = isVs;
    inSnap.clipPlaneMask = static_cast<u32>(finalAbi.clipPlaneMask);
    inSnap.clampPointSize = isVs && finalAbi.vsOutLayout.pointSize;
    inSnap.alphaTestActive = !isVs && finalAbi.alphaTestActive;
    inSnap.fogActive = !isVs && finalAbi.fogActive;
    inSnap.fogMode = finalAbi.fogActive ? 1u : 0u;
    inSnap.colorOutputCount = isVs ? 0u : finalAbi.colorOutputCount;
    inSnap.halfColorOutputMask = isVs ? 0u : finalAbi.halfColorOutputMask;
    inSnap.writesDepth = !isVs && finalAbi.writesDepth;
    inSnap.multisampleMaskActive = !isVs && finalAbi.multisampleMaskActive;
    inSnap.hasPointCoordInput = !isVs && finalAbi.usesPointCoordInput;
    inSnap.ditherTargetPacked = isVs ? 0u : finalAbi.ditherTargetPacked;

    AbiContractSnapshot cSnap{};
    cSnap.usedSamplerMask = finalAbi.usedSamplerMask;
    cSnap.sampledDepthUsedMask = finalAbi.sampledDepthUsedMask;
    cSnap.shadowCompareUsedMask = finalAbi.shadowCompareUsedMask;
    cSnap.fetch4SamplerMask = finalAbi.fetch4SamplerMask;
    cSnap.halfSampleSafeMask = finalAbi.halfSampleSafeMask;
    cSnap.usedVsBankMask = finalAbi.usedVsBankMask;
    cSnap.usedPsBankMask = finalAbi.usedPsBankMask;
    cSnap.usesFsVolatile = finalAbi.usesFsVolatile;
    cSnap.usesDrawVolatile = finalAbi.usesDrawVolatile;
    cSnap.usesSamplerLodBias = finalAbi.usesSamplerLodBias;
    cSnap.useFunctionConstants = finalAbi.useFunctionConstants;
    cSnap.writesDepth = finalAbi.writesDepth;
    cSnap.multisampleMaskActive = finalAbi.multisampleMaskActive;
    cSnap.colorOutputCount = isVs ? 0u : finalAbi.colorOutputCount;
    cSnap.halfColorOutputMask = isVs ? 0u : finalAbi.halfColorOutputMask;

    const std::vector<u8> demandedPost =
        computeIrDemandedLaneMasks(mod, generated::OptDemandPassKind::Dce);
    outTrace->fastMath = fastMath;
    outTrace->abiTraceV1Text = serializeAbiTraceV1(
        fastMath, inSnap, cSnap, preAbiSnap, midAbiSnap, mod, midToPreVal, midToPreBlock,
        optPostToMidBlock, optPostToMidVal, demandedPost, optDomMid);
  }
}

void lowerRuntimeAbi(IrModule& mod, const ShaderIR* decodedForLayout,
                     const drawshader::ShaderSourceContext& ctx, bool fastMath) {
  lowerRuntimeAbiImpl(mod, decodedForLayout, ctx, nullptr, fastMath);
}

void lowerRuntimeAbiWithTrace(IrModule& mod, const ShaderIR* decodedForLayout,
                              const drawshader::ShaderSourceContext& ctx,
                              AbiTranslationTrace& outTrace, bool fastMath) {
  lowerRuntimeAbiImpl(mod, decodedForLayout, ctx, &outTrace, fastMath);
}

}  // namespace dxmt9::ir
