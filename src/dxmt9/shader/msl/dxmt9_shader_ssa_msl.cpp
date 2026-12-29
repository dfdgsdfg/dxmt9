#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/ir/dxmt9_shader_ssa_internal.hpp"

#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <expected>
#include <iomanip>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dxmt9::ir {

using d3d9bc::D3DShaderStage;
using detail::formatFloatLiteral;
using detail::laneChar;
using detail::scalarTypeMslName;
using ::dxmt9::util::Overloaded;

// --- MSL Emitter from Typed SSA IR ------------------------------------------

std::string emitSsaIrToMsl(const IrModule& mod, const MslEmitOptions& opts) {
  const auto vr = verifyIr(mod);
  if (!vr) {
    return "// invalid SSA IR: " + vr.error().message + "\n";
  }

  const bool isVs = (mod.stage == D3DShaderStage::Vertex);
  const std::string entry =
      !opts.entryName.empty() ? opts.entryName : (isVs ? "vertexMain" : "fragmentMain");
  const u32 constSlot = (opts.entryName.empty() && !isVs) ? 3u : 0u;
  auto effScalarForInst = [&](u32 instIdx) -> ScalarType {
    return mod.instructions[instIdx].type.scalar;
  };
  auto effTypeName = [&](u32 instIdx) -> const char* {
    return scalarTypeMslName(effScalarForInst(instIdx), mod.instructions[instIdx].type.lanes);
  };
  auto castExpr = [&](ValueId v, ScalarType dstScalar) -> std::string {
    const std::string name = "v" + std::to_string(v.id);
    const ScalarType srcScalar = effScalarForInst(v.id);
    if (srcScalar == dstScalar || !mod.instructions[v.id].type.isFloat()) {
      return name;
    }
    return std::string(scalarTypeMslName(dstScalar, mod.instructions[v.id].type.lanes)) + "(" +
           name + ")";
  };

  bool usesConsts = false;
  bool usesFfpPsConsts = false;
  u32 maxConstIdx = 0u;
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* lcf = std::get_if<LoadConstFloat>(&inst.payload)) {
      usesConsts = true;
      maxConstIdx = std::max(maxConstIdx, lcf->index);
    } else if (const auto* lru = std::get_if<LoadRuntimeUniform>(&inst.payload)) {
      if (lru->source == RuntimeUniformSource::FfpPsConsts) {
        usesFfpPsConsts = true;
      }
    }
  }
  if (mod.hasRelativeConstReads) {
    maxConstIdx = std::max(maxConstIdx, 255u);
  }

  std::ostringstream out;
  out << "#include <metal_stdlib>\n";
  out << "using namespace metal;\n\n";
  if (usesFfpPsConsts) {
    out << "struct FfpPsConsts {\n"
        << "  float4 textureFactor;\n"
        << "  float4 stageConstants[8];\n"
        << "  float alphaRef;\n"
        << "  float fogStart;\n"
        << "  float fogEnd;\n"
        << "  float fogDensity;\n"
        << "  uint alphaTestEnable;\n"
        << "  uint alphaTestFunc;\n"
        << "  uint fogMode;\n"
        << "  uint fogSource;\n"
        << "  float4 bumpEnvMat[8];\n"
        << "  float2 bumpEnvLum[8];\n"
        << "  float4 fogColor;\n"
        << "};\n\n";
  }

  // Helper functions matching D3D9 semantics.
  out << "inline float4 dxmt9_sincos(float angle) {\n"
      << "  float c = 0.0f;\n"
      << "  float s = sincos(angle, c);\n"
      << "  return float4(c, s, 0.0f, 0.0f);\n"
      << "}\n\n";

  // Determine input/output structs.
  if (isVs) {
    out << "struct VSIn {\n";
    for (const auto& in : mod.inputs) {
      out << "  float4 in" << in.id.id << " [[attribute(" << in.locationIndex << ")]];\n";
    }
    out << "};\n\n";
    out << "struct VSOut {\n";
    bool hasPos = false;
    for (const auto& o : mod.outputs) {
      if (o.semantic == OutputSemantic::Position) {
        hasPos = true;
        out << "  float4 position [[position]];\n";
      } else {
        out << "  " << scalarTypeMslName(o.type.scalar, o.type.lanes) << " out" << o.id.id
            << " [[user(locn" << o.locationIndex << ")]];\n";
      }
    }
    if (!hasPos) {
      out << "  float4 position [[position]];\n";
    }
    out << "};\n\n";
  } else {
    out << "struct FSIn {\n";
    bool hasPos = false;
    bool hasVFace = false;
    for (const auto& in : mod.inputs) {
      if (in.semantic == InputSemantic::VPos) {
        hasPos = true;
        out << "  float4 position [[position]];\n";
      } else if (in.semantic == InputSemantic::VFace) {
        hasVFace = true;
      } else {
        const char* interpAttr =
            in.flat ? " [[flat]]" : (in.centroid ? " [[centroid_perspective]]" : "");
        out << "  float4 in" << in.id.id << " [[user(locn" << in.locationIndex << ")]]"
            << interpAttr << ";\n";
      }
    }
    if (!hasPos) {
      out << "  float4 position [[position]];\n";
    }
    out << "};\n\n";
    out << "struct FSOut {\n";
    for (const auto& o : mod.outputs) {
      if (o.semantic == OutputSemantic::Depth) {
        out << "  float depth [[depth(any)]];\n";
      } else {
        out << "  float4 color" << o.registerIndex << " [[color(" << o.registerIndex << ")]];\n";
      }
    }
    if (mod.outputs.empty()) {
      out << "  float4 color0 [[color(0)]];\n";
    }
    out << "};\n\n";
    (void)hasVFace;
  }

  bool needsFrontFacingParam = false;
  if (!isVs) {
    for (const auto& in : mod.inputs) {
      if (in.semantic == InputSemantic::VFace) {
        needsFrontFacingParam = true;
        break;
      }
    }
  }

  out << (isVs ? "vertex VSOut " : "fragment FSOut ") << entry << "(\n";
  out << (isVs ? "    VSIn in [[stage_in]]" : "    FSIn in [[stage_in]]");
  if (needsFrontFacingParam) {
    out << ",\n    bool frontFacing [[front_facing]]";
  }
  if (usesConsts) {
    out << ",\n    constant float4* cConsts [[buffer(" << constSlot << ")]]";
  }
  if (usesFfpPsConsts) {
    const u32 ffpPsSlot = (usesConsts && constSlot == 3u) ? 6u : 3u;
    out << ",\n    constant FfpPsConsts& ffpPs [[buffer(" << ffpPsSlot << ")]]";
  }
  for (const auto& s : mod.samplers) {
    const char* texTy = "texture2d<float>";
    if (s.textureType == core::TextureType::Cube)
      texTy = "texturecube<float>";
    else if (s.textureType == core::TextureType::Volume)
      texTy = "texture3d<float>";
    out << ",\n    " << texTy << " tex" << s.index << " [[texture(" << s.index << ")]]"
        << ",\n    sampler smp" << s.index << " [[sampler(" << s.index << ")]]";
  }
  out << ") {\n";

  // Pre-declare Phi merge variables, scratches, and any SSA values defined
  // inside nested structured scopes (IfNode/LoopNode/CallNode) at function top
  // so single-predecessor exits never reference out-of-scope identifiers.
  std::vector<u8> blockNested(mod.blocks.size(), 0u);
  auto markNestedBlocks = [&](auto& self, const std::vector<StructuredNode>& nodes,
                              u32 depth) -> void {
    for (const auto& node : nodes) {
      std::visit(Overloaded{
                     [&](const BlockNode& bn) {
                       if (depth > 0u && bn.block.id < blockNested.size()) {
                         blockNested[bn.block.id] = 1u;
                       }
                     },
                     [&](const IfNode& ifn) {
                       self(self, ifn.thenBody, depth + 1u);
                       self(self, ifn.elseBody, depth + 1u);
                     },
                     [&](const LoopNode& ln) {
                       if (ln.header.id < blockNested.size()) {
                         blockNested[ln.header.id] = 1u;
                       }
                       self(self, ln.body, depth + 1u);
                     },
                     [&](const CallNode& cn) { self(self, cn.body, depth + 1u); },
                     [&](const BreakNode&) {},
                     [&](const CallRetNode&) {},
                     [&](const ReturnNode&) {},
                 },
                 node);
    }
  };
  markNestedBlocks(markNestedBlocks, mod.structuredBody, 0u);

  for (const auto& s : mod.scratches) {
    out << "  float4 scratch" << s.id.id << "[" << s.count << "] = {};\n";
  }
  std::vector<u8> predeclaredInst(mod.instructions.size(), 0u);
  for (u32 b = 0u; b < mod.blocks.size(); ++b) {
    for (u32 idx : mod.blocks[b].instIndices) {
      const auto& inst = mod.instructions[idx];
      if (inst.dead) continue;
      if (std::holds_alternative<Phi>(inst.payload) ||
          (blockNested[b] != 0u && !inst.type.isVoid())) {
        out << "  " << effTypeName(inst.result.id) << " v" << inst.result.id << " = {};\n";
        predeclaredInst[idx] = 1u;
      }
    }
  }
  out << (isVs ? "  VSOut out{};\n" : "  FSOut out{};\n");
  if (isVs) {
    bool hasPos = false;
    for (const auto& o : mod.outputs) {
      if (o.semantic == OutputSemantic::Position) hasPos = true;
    }
    if (!hasPos) {
      out << "  out.position = float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
    }
  }

  auto vname = [](ValueId v) { return "v" + std::to_string(v.id); };

  // Build map from (predecessor block, phi block) -> phi assignments to emit at edge exit.
  std::map<std::pair<u32, u32>, std::vector<std::pair<ValueId, ValueId>>> edgePhiCopies;
  for (u32 b = 0; b < mod.blocks.size(); ++b) {
    for (u32 instIdx : mod.blocks[b].instIndices) {
      if (const auto* phi = std::get_if<Phi>(&mod.instructions[instIdx].payload)) {
        for (const auto& [predBb, inVal] : phi->incoming) {
          edgePhiCopies[{predBb.id, b}].push_back({mod.instructions[instIdx].result, inVal});
        }
      }
    }
  }

  auto emitInst = [&](u32 instIdx, const std::string& indent) {
    const auto& inst = mod.instructions[instIdx];
    if (std::holds_alternative<Phi>(inst.payload)) {
      return;
    }
    const ScalarType dstScalar = effScalarForInst(instIdx);
    const std::string dstTypeStr = effTypeName(instIdx);
    const std::string decl =
        inst.type.isVoid()
            ? std::string{}
            : (predeclaredInst[instIdx] != 0u ? (vname(inst.result) + " = ")
                                              : (dstTypeStr + " " + vname(inst.result) + " = "));
    std::visit(
        Overloaded{
            [&](const ConstFloat& x) {
              if (dstScalar == ScalarType::Float16) {
                out << indent << decl << "half(" << formatFloatLiteral(x.value) << ");\n";
              } else {
                out << indent << decl << formatFloatLiteral(x.value) << ";\n";
              }
            },
            [&](const ConstFloat4& x) {
              out << indent << decl << dstTypeStr << "(" << formatFloatLiteral(x.value[0]) << ", "
                  << formatFloatLiteral(x.value[1]) << ", " << formatFloatLiteral(x.value[2])
                  << ", " << formatFloatLiteral(x.value[3]) << ");\n";
            },
            [&](const ConstInt& x) { out << indent << decl << x.value << ";\n"; },
            [&](const ConstUInt& x) { out << indent << decl << x.value << "u;\n"; },
            [&](const ConstBool& x) {
              out << indent << decl << (x.value ? "true" : "false") << ";\n";
            },
            [&](const LoadInput& x) {
              const auto& inDecl = mod.inputs[x.input.id];
              if (inDecl.semantic == InputSemantic::VPos) {
                out << indent << decl << dstTypeStr << "(in.position.xy - 0.5f, in.position.zw);\n";
              } else if (inDecl.semantic == InputSemantic::VFace) {
                out << indent << decl << dstTypeStr << "(frontFacing ? 1.0f : -1.0f);\n";
              } else {
                out << indent << decl << dstTypeStr << "(in.in" << x.input.id << ");\n";
              }
            },
            [&](const LoadConstFloat& x) {
              std::string expr =
                  x.relAddr.has_value()
                      ? ("cConsts[clamp(" + std::to_string(static_cast<i32>(x.index)) + " + " +
                         vname(*x.relAddr) + ", 0, " +
                         std::to_string(static_cast<i32>(maxConstIdx)) + ")]")
                      : ("cConsts[" + std::to_string(x.index) + "]");
              if (dstScalar == ScalarType::Float16) {
                expr = dstTypeStr + "(" + expr + ")";
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const LoadConstInt&) { out << indent << decl << "int4(0);\n"; },
            [&](const LoadConstBool&) { out << indent << decl << "false;\n"; },
            [&](const LoadScratch& x) {
              const u32 cap = mod.scratches[x.scratch.id].count;
              out << indent << decl << "scratch" << x.scratch.id << "[clamp(" << vname(x.index)
                  << ", 0, " << static_cast<i32>(cap ? cap - 1u : 0u) << ")];\n";
            },
            [&](const StoreScratch& x) {
              const u32 cap = mod.scratches[x.scratch.id].count;
              std::string idxExpr =
                  "clamp(" + vname(x.index) + ", 0, " + std::to_string(cap ? cap - 1u : 0u) + ")";
              if (x.writeMask == 0xfu) {
                out << indent << "scratch" << x.scratch.id << "[" << idxExpr
                    << "] = " << vname(x.value) << ";\n";
              } else if (x.writeMask != 0u) {
                std::string m;
                for (u8 c = 0; c < 4u; ++c) {
                  if ((x.writeMask & (1u << c)) != 0u) m += laneChar(c);
                }
                out << indent << "scratch" << x.scratch.id << "[" << idxExpr << "]." << m << " = "
                    << vname(x.value) << "." << m << ";\n";
              }
            },
            [&](const UnaryOp& x) {
              const std::string s = castExpr(x.src, dstScalar);
              std::string expr;
              switch (x.op) {
                case UnaryKind::Neg:
                  expr = "-(" + s + ")";
                  break;
                case UnaryKind::Abs:
                  expr = "abs(" + s + ")";
                  break;
                case UnaryKind::Rcp: {
                  const char* oneLit = (dstScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                  const char* zeroLit = (dstScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                  const char* maxLit =
                      (dstScalar == ScalarType::Float16) ? "65504.0h" : "3.402823466e+38f";
                  const char* negMaxLit =
                      (dstScalar == ScalarType::Float16) ? "-65504.0h" : "-3.402823466e+38f";
                  const std::string ty = scalarTypeMslName(dstScalar, inst.type.lanes);
                  const std::string maxVal =
                      (inst.type.lanes > 1u) ? (ty + "(" + maxLit + ")") : std::string(maxLit);
                  expr = std::string("select(clamp(") + oneLit + " / (" + s + "), " + negMaxLit +
                         ", " + maxLit + "), " + maxVal + ", (" + s + ") == " + zeroLit + ")";
                  break;
                }
                case UnaryKind::Rsq: {
                  const char* oneLit = (dstScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                  const char* zeroLit = (dstScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                  const char* maxLit =
                      (dstScalar == ScalarType::Float16) ? "65504.0h" : "3.402823466e+38f";
                  const std::string ty = scalarTypeMslName(dstScalar, inst.type.lanes);
                  const std::string oneVal =
                      (inst.type.lanes > 1u) ? (ty + "(" + oneLit + ")") : std::string(oneLit);
                  const std::string maxVal =
                      (inst.type.lanes > 1u) ? (ty + "(" + maxLit + ")") : std::string(maxLit);
                  expr = "select(" + maxVal + ", clamp(rsqrt(select(" + oneVal + ", (" + s +
                         "), (" + s + ") > " + zeroLit + ")), " + zeroLit + ", " + maxLit + "), (" +
                         s + ") > " + zeroLit + ")";
                  break;
                }
                case UnaryKind::Sqrt:
                  expr = "sqrt(" + s + ")";
                  break;
                case UnaryKind::Exp2:
                  expr = "exp2(" + s + ")";
                  break;
                case UnaryKind::Exp:
                  expr = "exp(" + s + ")";
                  break;
                case UnaryKind::Log2: {
                  const char* oneLit = (dstScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                  const char* zeroLit = (dstScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                  const char* maxLit =
                      (dstScalar == ScalarType::Float16) ? "65504.0h" : "3.402823466e+38f";
                  const char* negMaxLit =
                      (dstScalar == ScalarType::Float16) ? "-65504.0h" : "-3.402823466e+38f";
                  const std::string ty = scalarTypeMslName(dstScalar, inst.type.lanes);
                  const std::string oneVal =
                      (inst.type.lanes > 1u) ? (ty + "(" + oneLit + ")") : std::string(oneLit);
                  const std::string negMaxVal = (inst.type.lanes > 1u)
                                                    ? (ty + "(" + negMaxLit + ")")
                                                    : std::string(negMaxLit);
                  expr = "select(" + negMaxVal + ", clamp(log2(select(" + oneVal + ", (" + s +
                         "), (" + s + ") > " + zeroLit + ")), " + negMaxLit + ", " + maxLit +
                         "), (" + s + ") > " + zeroLit + ")";
                  break;
                }
                case UnaryKind::Frc:
                  expr = "fract(" + s + ")";
                  break;
                case UnaryKind::Sin:
                  expr = "sin(" + s + ")";
                  break;
                case UnaryKind::Cos:
                  expr = "cos(" + s + ")";
                  break;
                case UnaryKind::Floor:
                  expr = "floor(" + s + ")";
                  break;
                case UnaryKind::Round:
                  expr = "round(" + s + ")";
                  break;
                case UnaryKind::Saturate:
                  expr = "saturate(" + s + ")";
                  break;
                case UnaryKind::Sgn: {
                  const char* zeroLit = (dstScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                  const char* oneLit = (dstScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                  const char* negOneLit = (dstScalar == ScalarType::Float16) ? "-1.0h" : "-1.0f";
                  const std::string ty = scalarTypeMslName(dstScalar, inst.type.lanes);
                  const std::string zeroVal =
                      (inst.type.lanes > 1u) ? (ty + "(" + zeroLit + ")") : std::string(zeroLit);
                  const std::string oneVal =
                      (inst.type.lanes > 1u) ? (ty + "(" + oneLit + ")") : std::string(oneLit);
                  const std::string negOneVal = (inst.type.lanes > 1u)
                                                    ? (ty + "(" + negOneLit + ")")
                                                    : std::string(negOneLit);
                  expr = "select(select(" + zeroVal + ", " + negOneVal + ", (" + s + ") < " +
                         zeroLit + "), " + oneVal + ", (" + s + ") > " + zeroLit + ")";
                  break;
                }
                case UnaryKind::Ddx:
                  expr = "dfdx(" + s + ")";
                  break;
                case UnaryKind::Ddy:
                  expr = "dfdy(" + s + ")";
                  break;
                case UnaryKind::CastF32ToF16:
                  expr = std::string(scalarTypeMslName(ScalarType::Float16, inst.type.lanes)) +
                         "(" + vname(x.src) + ")";
                  break;
                case UnaryKind::CastF16ToF32:
                  expr = std::string(scalarTypeMslName(ScalarType::Float32, inst.type.lanes)) +
                         "(" + vname(x.src) + ")";
                  break;
                case UnaryKind::FloatToInt:
                  expr = std::string(scalarTypeMslName(ScalarType::Int32, inst.type.lanes)) +
                         "(round(float4(" + vname(x.src) + ")))";
                  break;
                case UnaryKind::IntToFloat:
                  expr = std::string(scalarTypeMslName(ScalarType::Float32, inst.type.lanes)) +
                         "(" + vname(x.src) + ")";
                  break;
                case UnaryKind::Not:
                  expr = "!(" + vname(x.src) + ")";
                  break;
              }
              if (x.op == UnaryKind::FloatToInt) {
                expr = std::string(scalarTypeMslName(ScalarType::Int32, inst.type.lanes)) +
                       "(round(" + castExpr(x.src, ScalarType::Float32) + "))";
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const BinaryOp& x) {
              const bool isCmp = x.op == BinaryKind::Eq || x.op == BinaryKind::Ne ||
                                 x.op == BinaryKind::Gt || x.op == BinaryKind::Ge ||
                                 x.op == BinaryKind::Lt || x.op == BinaryKind::Le;
              const ScalarType opScalar =
                  mod.instructions[x.lhs.id].type.isFloat()
                      ? ((isCmp && mod.instructions[x.lhs.id].type.scalar == ScalarType::Float16 &&
                          mod.instructions[x.rhs.id].type.scalar == ScalarType::Float16)
                             ? ScalarType::Float16
                             : ((dstScalar == ScalarType::Float16 &&
                                 mod.instructions[x.lhs.id].type.scalar == ScalarType::Float32 &&
                                 effScalarForInst(x.lhs.id) == ScalarType::Float16 &&
                                 effScalarForInst(x.rhs.id) == ScalarType::Float16)
                                    ? ScalarType::Float16
                                    : (dstScalar == ScalarType::Float16 ? ScalarType::Float16
                                                                        : ScalarType::Float32)))
                      : mod.instructions[x.lhs.id].type.scalar;
              const std::string a = castExpr(x.lhs, opScalar), b = castExpr(x.rhs, opScalar);
              const std::string opTy = scalarTypeMslName(opScalar, inst.type.lanes);
              const char* zeroLit = (opScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
              const char* oneLit = (opScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
              const std::string zeroVal =
                  (inst.type.lanes > 1u) ? (opTy + "(" + zeroLit + ")") : std::string(zeroLit);
              const std::string oneVal =
                  (inst.type.lanes > 1u) ? (opTy + "(" + oneLit + ")") : std::string(oneLit);
              std::string expr;
              switch (x.op) {
                case BinaryKind::Add:
                  expr = a + " + " + b;
                  break;
                case BinaryKind::Sub:
                  expr = a + " - " + b;
                  break;
                case BinaryKind::Mul:
                  expr = a + " * " + b;
                  break;
                case BinaryKind::Div:
                  expr = a + " / " + b;
                  break;
                case BinaryKind::Min:
                  expr = "min(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Max:
                  expr = "max(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Pow: {
                  bool rhsIsHalf = false;
                  bool rhsIsNegHalf = false;
                  bool rhsIsNegThreeHalves = false;
                  bool rhsIsNonZeroConst = false;
                  if (const auto* rhsInst = mod.getInst(x.rhs)) {
                    if (const auto* cf = std::get_if<ConstFloat>(&rhsInst->payload)) {
                      rhsIsHalf = (cf->value == 0.5f);
                      rhsIsNegHalf = (cf->value == -0.5f);
                      rhsIsNegThreeHalves = (cf->value == -1.5f);
                      rhsIsNonZeroConst = (cf->value != 0.0f && !std::isnan(cf->value));
                    } else if (const auto* cf4 = std::get_if<ConstFloat4>(&rhsInst->payload)) {
                      const u8 lanes = inst.type.lanes;
                      rhsIsHalf = (lanes != 0u);
                      rhsIsNegHalf = (lanes != 0u);
                      rhsIsNegThreeHalves = (lanes != 0u);
                      rhsIsNonZeroConst = (lanes != 0u);
                      for (u8 k = 0u; k < lanes && k < 4u; ++k) {
                        const float v = cf4->value[k];
                        if (v != 0.5f) rhsIsHalf = false;
                        if (v != -0.5f) rhsIsNegHalf = false;
                        if (v != -1.5f) rhsIsNegThreeHalves = false;
                        if (v == 0.0f || std::isnan(v)) {
                          rhsIsNonZeroConst = false;
                        }
                      }
                    }
                  }
                  if (rhsIsHalf) {
                    expr = "sqrt(abs(" + a + "))";
                  } else if (rhsIsNegHalf) {
                    expr = "rsqrt(abs(" + a + "))";
                  } else if (rhsIsNegThreeHalves) {
                    const std::string rName = "_r" + std::to_string(instIdx);
                    out << indent << "const " << opTy << " " << rName << " = rsqrt(abs(" << a
                        << "));\n";
                    expr = "(" + rName + " * " + rName + ") * " + rName;
                  } else if (shaders::generated::powExponentNeedsZeroGuard(rhsIsHalf,
                                                                           rhsIsNonZeroConst)) {
                    const char* zeroLit = (opScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                    const char* oneLit = (opScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                    const std::string ty = scalarTypeMslName(opScalar, inst.type.lanes);
                    const std::string oneVal =
                        (inst.type.lanes > 1u) ? (ty + "(" + oneLit + ")") : std::string(oneLit);
                    expr = "select(pow(" + a + ", " + b + "), " + oneVal + ", (" + b +
                           ") == " + zeroLit + ")";
                  } else {
                    expr = "pow(" + a + ", " + b + ")";
                  }
                  break;
                }
                case BinaryKind::Slt:
                  expr = "select(" + zeroVal + ", " + oneVal + ", " + a + " < " + b + ")";
                  break;
                case BinaryKind::Sge:
                  expr = "select(" + zeroVal + ", " + oneVal + ", " + a + " >= " + b + ")";
                  break;
                case BinaryKind::Eq:
                  expr = "(" + a + " == " + b + ")";
                  break;
                case BinaryKind::Ne:
                  expr = "(" + a + " != " + b + ")";
                  break;
                case BinaryKind::Gt:
                  expr = "(" + a + " > " + b + ")";
                  break;
                case BinaryKind::Ge:
                  expr = "(" + a + " >= " + b + ")";
                  break;
                case BinaryKind::Lt:
                  expr = "(" + a + " < " + b + ")";
                  break;
                case BinaryKind::Le:
                  expr = "(" + a + " <= " + b + ")";
                  break;
                case BinaryKind::Dp2:
                  expr = "dot((" + a + ").xy, (" + b + ").xy)";
                  break;
                case BinaryKind::Dp3:
                  expr = "dot((" + a + ").xyz, (" + b + ").xyz)";
                  break;
                case BinaryKind::Dp4:
                  expr = "dot(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Crs:
                  expr = std::string(opScalar == ScalarType::Float16 ? "half4" : "float4") +
                         "(cross((" + a + ").xyz, (" + b + ").xyz), 0.0f)";
                  break;
                case BinaryKind::And:
                  expr = "(" + a + " && " + b + ")";
                  break;
                case BinaryKind::Or:
                  expr = "(" + a + " || " + b + ")";
                  break;
                case BinaryKind::BitAnd:
                  expr = "(" + a + " & " + b + ")";
                  break;
                case BinaryKind::Shr:
                  expr = "(" + a + " >> " + b + ")";
                  break;
              }
              if (inst.type.isFloat() && opScalar != dstScalar) {
                expr = dstTypeStr + "(" + expr + ")";
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const TernaryOp& x) {
              const ScalarType opScalar = mod.instructions[x.b.id].type.isFloat()
                                              ? dstScalar
                                              : mod.instructions[x.b.id].type.scalar;
              const std::string a =
                  (x.op == TernaryKind::Select) ? vname(x.a) : castExpr(x.a, opScalar);
              const std::string b = castExpr(x.b, opScalar), c = castExpr(x.c, opScalar);
              const std::string opTy = scalarTypeMslName(opScalar, inst.type.lanes);
              const char* zeroLit = (opScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
              const char* halfLit = (opScalar == ScalarType::Float16) ? "0.5h" : "0.5f";
              const std::string zeroVal =
                  (inst.type.lanes > 1u) ? (opTy + "(" + zeroLit + ")") : std::string(zeroLit);
              const std::string halfVal =
                  (inst.type.lanes > 1u) ? (opTy + "(" + halfLit + ")") : std::string(halfLit);
              std::string expr;
              switch (x.op) {
                case TernaryKind::Mad:
                  expr = "fma(" + a + ", " + b + ", " + c + ")";
                  break;
                case TernaryKind::Lrp:
                  if (opScalar == ScalarType::Float16) {
                    expr = "fma((" + b + ") - (" + c + "), " + a + ", " + c + ")";
                  } else {
                    expr = "mix(" + c + ", " + b + ", " + a + ")";
                  }
                  break;
                case TernaryKind::Cmp:
                  expr = "select(" + c + ", " + b + ", " + a + " >= " + zeroVal + ")";
                  break;
                case TernaryKind::Cnd:
                  expr = "select(" + c + ", " + b + ", " + a + " > " + halfVal + ")";
                  break;
                case TernaryKind::Dp2Add:
                  expr = "dot((" + a + ").xy, (" + b + ").xy) + " +
                         ((mod.instructions[x.c.id].type.lanes == 1u) ? c : ("(" + c + ").x"));
                  break;
                case TernaryKind::Select:
                  expr = "select(" + c + ", " + b + ", " + a + ")";
                  break;
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const Swizzle& x) {
              std::string swz;
              for (u8 i = 0; i < x.outLanes; ++i)
                swz += laneChar(x.lanes[i]);
              out << indent << decl << "(" << castExpr(x.src, dstScalar) << ")." << swz << ";\n";
            },
            [&](const ExtractLane& x) {
              out << indent << decl << "(" << castExpr(x.src, dstScalar) << ")." << laneChar(x.lane)
                  << ";\n";
            },
            [&](const ConstructVec& x) {
              out << indent << decl << dstTypeStr << "(";
              for (u8 i = 0; i < x.count; ++i) {
                if (i > 0u) out << ", ";
                out << castExpr(x.elems[i], dstScalar);
              }
              out << ");\n";
            },
            [&](const WriteMaskMerge& x) {
              const std::string base = castExpr(x.base, dstScalar);
              const std::string val = castExpr(x.value, dstScalar);
              out << indent << decl << dstTypeStr << "(";
              for (u8 c = 0; c < 4u; ++c) {
                if (c > 0u) out << ", ";
                out << (((x.mask & (1u << c)) != 0u) ? val : base) << "." << laneChar(c);
              }
              out << ");\n";
            },
            [&](const SampleTex& x) {
              const auto& sDecl = mod.samplers[x.sampler.id];
              std::string coordExpr = castExpr(x.coord, ScalarType::Float32);
              if (shaders::generated::shouldProjectTextureCoord(
                      x.kind == SampleKind::Project, x.projected,
                      sDecl.textureType == core::TextureType::Cube)) {
                coordExpr = "((" + coordExpr + ") / (" + coordExpr + ").w)";
              }
              const bool is2D = shaders::generated::sampleCoordLaneCount(
                                    static_cast<u32>(sDecl.textureType)) == 2u;
              std::string coordArg = is2D ? "(" + coordExpr + ").xy" : "(" + coordExpr + ").xyz";
              std::string sampleCall = "tex" + std::to_string(sDecl.index) + ".sample(smp" +
                                       std::to_string(sDecl.index) + ", " + coordArg;
              if (x.kind == SampleKind::Bias && x.biasOrLod) {
                sampleCall += ", bias(" + castExpr(*x.biasOrLod, ScalarType::Float32) + ")";
              } else if (x.kind == SampleKind::Lod && x.biasOrLod) {
                sampleCall += ", level(" + castExpr(*x.biasOrLod, ScalarType::Float32) + ")";
              } else if (x.kind == SampleKind::Grad && x.ddx && x.ddy) {
                if (sDecl.textureType == core::TextureType::TwoD ||
                    sDecl.textureType == core::TextureType::Array2D) {
                  sampleCall += ", gradient2d((" + castExpr(*x.ddx, ScalarType::Float32) +
                                ").xy, (" + castExpr(*x.ddy, ScalarType::Float32) + ").xy)";
                } else if (sDecl.textureType == core::TextureType::Volume) {
                  sampleCall += ", gradient3d((" + castExpr(*x.ddx, ScalarType::Float32) +
                                ").xyz, (" + castExpr(*x.ddy, ScalarType::Float32) + ").xyz)";
                } else {
                  sampleCall += ", gradientcube((" + castExpr(*x.ddx, ScalarType::Float32) +
                                ").xyz, (" + castExpr(*x.ddy, ScalarType::Float32) + ").xyz)";
                }
              }
              sampleCall += ")";
              if (dstScalar == ScalarType::Float16) {
                sampleCall = dstTypeStr + "(" + sampleCall + ")";
              }
              out << indent << decl << sampleCall << ";\n";
            },
            [&](const Discard& x) {
              if (x.condition) {
                out << indent << "if (" << vname(*x.condition) << ") { discard_fragment(); }\n";
              } else {
                out << indent << "discard_fragment();\n";
              }
            },
            [&](const StoreOutput& x) {
              const auto& o = mod.outputs[x.output.id];
              const std::string outVal = castExpr(x.value, o.type.scalar);
              if (isVs) {
                if (o.semantic == OutputSemantic::Position) {
                  out << indent << "out.position = " << outVal << ";\n";
                } else {
                  out << indent << "out.out" << o.id.id << " = " << outVal << ";\n";
                }
              } else {
                if (o.semantic == OutputSemantic::Depth) {
                  out << indent << "out.depth = " << outVal << ";\n";
                } else {
                  out << indent << "out.color" << o.registerIndex << " = " << outVal << ";\n";
                }
              }
            },
            [&](const LoadRuntimeUniform& x) {
              std::string expr = "float4(0.0f)";
              if (x.source == RuntimeUniformSource::FfpPsConsts) {
                if (x.field == RuntimeUniformField::FfpPsBumpEnvMat) {
                  expr = "ffpPs.bumpEnvMat[" + std::to_string(x.index) + "]";
                } else if (x.field == RuntimeUniformField::FfpPsBumpEnvLum) {
                  expr = "float4(ffpPs.bumpEnvLum[" + std::to_string(x.index) + "], 0.0f, 0.0f)";
                }
              }
              if (dstScalar == ScalarType::Float16) {
                expr = dstTypeStr + "(" + expr + ")";
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const LoadFunctionConstant&) {
              out << indent << decl << (inst.type.scalar == ScalarType::UInt32 ? "0u" : "false")
                  << ";\n";
            },
            [&](const LoadVertexStream&) { out << indent << decl << "float4(0.0f);\n"; },
            [&](const Phi&) {},
        },
        inst.payload);
  };

  auto hasEdgePhiCopies = [&](u32 predBb, u32 targetBb) -> bool {
    auto it = edgePhiCopies.find({predBb, targetBb});
    return it != edgePhiCopies.end() && !it->second.empty();
  };

  auto emitEdgePhiCopies = [&](u32 predBb, u32 targetBb, const std::string& indent) {
    auto it = edgePhiCopies.find({predBb, targetBb});
    if (it == edgePhiCopies.end()) {
      return;
    }
    const auto& copies = it->second;
    if (copies.size() == 1u) {
      out << indent << vname(copies[0].first) << " = "
          << castExpr(copies[0].second, effScalarForInst(copies[0].first.id)) << ";\n";
    } else if (copies.size() > 1u) {
      for (size_t i = 0; i < copies.size(); ++i) {
        const ScalarType dstS = effScalarForInst(copies[i].first.id);
        out << indent << effTypeName(copies[i].first.id) << " dxmt9_phi_tmp_" << predBb << "_"
            << targetBb << "_" << i << " = " << castExpr(copies[i].second, dstS) << ";\n";
      }
      for (size_t i = 0; i < copies.size(); ++i) {
        out << indent << vname(copies[i].first) << " = dxmt9_phi_tmp_" << predBb << "_" << targetBb
            << "_" << i << ";\n";
      }
    }
  };

  auto emitBlockInsts = [&](u32 blockId, const std::string& indent) {
    for (u32 idx : mod.blocks[blockId].instIndices) {
      emitInst(idx, indent);
    }
  };

  auto emitBlockBody = [&](u32 blockId, const std::string& indent) {
    emitBlockInsts(blockId, indent);
    if (const auto* br = std::get_if<Branch>(&mod.blocks[blockId].terminator)) {
      emitEdgePhiCopies(blockId, br->target.id, indent);
    }
  };

  struct ActiveCallFrame {
    std::string retFlag;
    u32 loopDepth = 0u;
  };
  std::vector<ActiveCallFrame> callFrames;
  u32 nextCallRetId = 0u;

  auto emitStructured = [&](auto& self, const std::vector<StructuredNode>& nodes,
                            const std::string& indent) -> void {
    for (const auto& node : nodes) {
      std::visit(Overloaded{
                     [&](const BlockNode& bn) { emitBlockBody(bn.block.id, indent); },
                     [&](const IfNode& ifn) {
                       out << indent << "if (" << vname(ifn.cond) << ") {\n";
                       self(self, ifn.thenBody, indent + "  ");
                       if (!ifn.elseBody.empty()) {
                         out << indent << "} else {\n";
                         self(self, ifn.elseBody, indent + "  ");
                       } else if (ifn.mergeBlock.valid() &&
                                  hasEdgePhiCopies(ifn.condBlock.id, ifn.mergeBlock.id)) {
                         out << indent << "} else {\n";
                         emitEdgePhiCopies(ifn.condBlock.id, ifn.mergeBlock.id, indent + "  ");
                       }
                       out << indent << "}\n";
                     },
                     [&](const LoopNode& ln) {
                       if (!callFrames.empty()) {
                         ++callFrames.back().loopDepth;
                       }
                       out << indent << "for (;;) {\n";
                       emitBlockInsts(ln.header.id, indent + "  ");
                       if (ln.continueCond.valid()) {
                         out << indent << "  if (!(" << vname(ln.continueCond) << ")) {\n";
                         emitEdgePhiCopies(ln.header.id, ln.exitBlock.id, indent + "    ");
                         out << indent << "    break;\n";
                         out << indent << "  }\n";
                       }
                       self(self, ln.body, indent + "  ");
                       out << indent << "}\n";
                       if (!callFrames.empty()) {
                         --callFrames.back().loopDepth;
                         out << indent << "if (" << callFrames.back().retFlag << ") { break; }\n";
                       }
                     },
                     [&](const BreakNode& bn) {
                       if (bn.cond.has_value()) {
                         out << indent << "if (" << vname(*bn.cond) << ") {\n";
                         emitEdgePhiCopies(bn.fromBlock.id, bn.exitBlock.id, indent + "  ");
                         out << indent << "  break;\n";
                         out << indent << "}\n";
                       } else {
                         // Preceding BlockNode{fromBlock} has Branch{exitBlock} and
                         // already emitted the edge phi copies in this scope.
                         out << indent << "break;\n";
                       }
                     },
                     [&](const CallNode& cn) {
                       const std::string retFlag =
                           "dxmt9_call_ret_" + std::to_string(nextCallRetId++);
                       out << indent << "bool " << retFlag << " = false;\n";
                       out << indent << "do {\n";
                       callFrames.push_back(ActiveCallFrame{retFlag, 0u});
                       self(self, cn.body, indent + "  ");
                       callFrames.pop_back();
                       out << indent << "} while (false);\n";
                     },
                     [&](const CallRetNode&) {
                       // Preceding BlockNode{fromBlock} has Branch{exitBlock} and
                       // already emitted the edge phi copies in this scope.
                       if (!callFrames.empty()) {
                         if (callFrames.back().loopDepth > 0u) {
                           out << indent << callFrames.back().retFlag << " = true;\n";
                         }
                         out << indent << "break;\n";
                       } else {
                         out << indent << "return out;\n";
                       }
                     },
                     [&](const ReturnNode&) { out << indent << "return out;\n"; },
                 },
                 node);
    }
  };

  emitStructured(emitStructured, mod.structuredBody, "  ");
  out << "  return out;\n";
  out << "}\n";
  return out.str();
}

}  // namespace dxmt9::ir
