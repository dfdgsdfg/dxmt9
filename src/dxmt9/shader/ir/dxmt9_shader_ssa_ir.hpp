#pragma once

// ADT-based typed SSA/CFG intermediate representation for D3D9 SM1/SM2/SM3
// shaders (`dxmt9::ir`), with structural verification, pure optimization
// passes, {Float, Half} precision inference, and MSL emission.
//
// Pure C++20 value-transform module: zero Wine, Metal, Objective-C++, or
// external LLVM dependencies.

#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/abi/dxmt9_shader_vsout_layout.hpp"
#include "shader/abi/dxmt9_shader_varying_linkage.hpp"
#include "shader/generated/dxmt9_opt_tables.generated.hpp"

#include <array>
#include <bit>
#include <compare>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace dxmt9::ir {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using i32 = std::int32_t;
using u64 = std::uint64_t;

inline constexpr u32 kInvalidId = 0xffffffffu;

struct ValueId {
  u32 id = kInvalidId;
  constexpr bool valid() const noexcept { return id != kInvalidId; }
  constexpr explicit operator bool() const noexcept { return valid(); }
  auto operator<=>(const ValueId&) const = default;
};

struct BlockId {
  u32 id = kInvalidId;
  constexpr bool valid() const noexcept { return id != kInvalidId; }
  constexpr explicit operator bool() const noexcept { return valid(); }
  auto operator<=>(const BlockId&) const = default;
};

struct InputId {
  u32 id = kInvalidId;
  constexpr bool valid() const noexcept { return id != kInvalidId; }
  constexpr explicit operator bool() const noexcept { return valid(); }
  auto operator<=>(const InputId&) const = default;
};

struct OutputId {
  u32 id = kInvalidId;
  constexpr bool valid() const noexcept { return id != kInvalidId; }
  constexpr explicit operator bool() const noexcept { return valid(); }
  auto operator<=>(const OutputId&) const = default;
};

struct SamplerId {
  u32 id = kInvalidId;
  constexpr bool valid() const noexcept { return id != kInvalidId; }
  constexpr explicit operator bool() const noexcept { return valid(); }
  auto operator<=>(const SamplerId&) const = default;
};

struct ScratchId {
  u32 id = kInvalidId;
  constexpr bool valid() const noexcept { return id != kInvalidId; }
  constexpr explicit operator bool() const noexcept { return valid(); }
  auto operator<=>(const ScratchId&) const = default;
};

enum class ScalarType : u8 {
  Void,
  Bool,
  Int32,
  UInt32,
  Float16,
  Float32,
};

struct ValueType {
  ScalarType scalar = ScalarType::Void;
  u8 lanes = 0;  // 0 for Void; 1..4 for scalar/vector

  constexpr bool isVoid() const noexcept { return scalar == ScalarType::Void; }
  constexpr bool isFloat() const noexcept {
    return scalar == ScalarType::Float32 || scalar == ScalarType::Float16;
  }
  auto operator<=>(const ValueType&) const = default;

  static constexpr ValueType voidTy() noexcept { return {ScalarType::Void, 0u}; }
  static constexpr ValueType boolTy(u8 lanes = 1u) noexcept { return {ScalarType::Bool, lanes}; }
  static constexpr ValueType i32Ty(u8 lanes = 1u) noexcept { return {ScalarType::Int32, lanes}; }
  static constexpr ValueType u32Ty(u8 lanes = 1u) noexcept { return {ScalarType::UInt32, lanes}; }
  static constexpr ValueType f16Ty(u8 lanes = 1u) noexcept { return {ScalarType::Float16, lanes}; }
  static constexpr ValueType f32Ty(u8 lanes = 1u) noexcept { return {ScalarType::Float32, lanes}; }
};

enum class PrecisionHint : u8 {
  Full,
  Partial,  // D3DSPDM_PARTIALPRECISION (_pp); drives certified selective FP16 ALU cluster lowering
};

enum class UnaryKind : u8 {
  Neg,
  Abs,
  Rcp,
  Rsq,
  Sqrt,
  Exp2,
  Log2,
  Frc,
  Sin,
  Cos,
  Exp,
  Floor,
  Round,
  Saturate,
  Sgn,
  Ddx,
  Ddy,
  CastF32ToF16,
  CastF16ToF32,
  FloatToInt,
  IntToFloat,
  Not,
};

enum class BinaryKind : u8 {
  Add,
  Sub,
  Mul,
  Div,
  Min,
  Max,
  Pow,
  Slt,
  Sge,
  Eq,
  Ne,
  Gt,
  Ge,
  Lt,
  Le,
  Dp2,
  Dp3,
  Dp4,
  Crs,
  And,
  Or,
  BitAnd,
  Shr,
};

enum class TernaryKind : u8 {
  Mad,
  Lrp,
  Cmp,
  Cnd,
  Dp2Add,
  Select,
};

enum class SampleKind : u8 {
  Plain,
  Project,
  Bias,
  Grad,
  Lod,
  Fetch4,
};

enum class InputSemantic : u8 {
  Position,
  Normal,
  Color,
  Texcoord,
  Fog,
  PointSize,
  VPos,
  VFace,
  PointCoord,
  Other,
};

enum class OutputSemantic : u8 {
  Position,
  Color,
  Depth,
  Texcoord,
  SecondaryColor,
  Fog,
  PointSize,
  ClipDistance,
  SampleMask,
  Extra,
};

struct InputDecl {
  InputId id{};
  u32 registerIndex = 0;
  u32 locationIndex = 0;
  InputSemantic semantic = InputSemantic::Other;
  u32 usage = 0;
  u32 usageIndex = 0;
  bool centroid = false;
  ValueType type = ValueType::f32Ty(4u);
  bool flat = false;
};

struct OutputDecl {
  OutputId id{};
  u32 registerIndex = 0;
  u32 locationIndex = 0;
  OutputSemantic semantic = OutputSemantic::Texcoord;
  u32 usage = 0;
  u32 usageIndex = 0;
  ValueType type = ValueType::f32Ty(4u);
  d3d9bc::D3DRegisterKind originKind = d3d9bc::D3DRegisterKind::Unknown;
};

inline constexpr u32 outputSemanticTraceTag(OutputSemantic sem) noexcept {
  return static_cast<u32>(sem) + 1u;  // 0 = unspecified/legacy; 1=Position, 2=Color, 3=Depth, ...
}

inline constexpr u32 outputSemanticTraceIndex(bool isVs, const OutputDecl& o) noexcept {
  switch (o.semantic) {
    case OutputSemantic::Color:
      return isVs ? 0u : o.registerIndex;
    case OutputSemantic::Texcoord:
      return o.usageIndex;
    case OutputSemantic::Extra:
      return (o.usage << 8u) | (o.usageIndex & 0xffu);
    case OutputSemantic::ClipDistance:
      return o.registerIndex;
    default:
      return 0u;
  }
}

struct SamplerDecl {
  SamplerId id{};
  u32 index = 0;
  core::TextureType textureType = core::TextureType::TwoD;
};

struct ScratchDecl {
  ScratchId id{};
  u32 count = 0;
  d3d9bc::D3DRegisterKind originKind = d3d9bc::D3DRegisterKind::Temp;
};

enum class RuntimeUniformSource : u8 {
  VsConsts,
  PsConsts,
  ProgVsFixupConsts,
  FfpVsConsts,
  FfpPsConsts,
  DrawVolatile,
  FsVolatile,
  SamplerLodBias,
};

enum class RuntimeUniformField : u16 {
  RawFloat4 = 0,
  FfpVsScalarU32,
  FfpPsTextureFactor,
  FfpPsStageConstant,
  FfpPsBumpEnvMat,
  FfpPsBumpEnvLum,
  ProgVsHalfPixelFixup,
  ProgVsClipPlaneMask,
  ProgVsClipPlanes,
  ProgVsPointSize,
  ProgVsPointSizeMin,
  ProgVsPointSizeMax,
  FfpPsFogColor,
  FfpPsFogMode,
  FfpPsFogSource,
  FfpPsFogStart,
  FfpPsFogEnd,
  FfpPsFogDensity,
  DrawVolatileVsBoolMask,
  DrawVolatileVertexBaseIndex,
  DrawVolatileVertexStreamOffset,
  DrawVolatileVertexStreamStride,
  DrawVolatileStreamInstanceDivisor,
  FsVolatileAlphaTest,
  FsVolatileAlphaRef,
  FsVolatileSampleMask,
  FsVolatilePsBoolMask,
  SamplerLodBiasValue,
};

enum class BindingMode : u8 {
  Standalone = 0,
  DirectSlots,
};

enum class VertexFetchMode : u8 {
  StageIn = 0,
  RawBufferPull,
};

enum class FunctionConstantId : u8 {
  AlphaTestEnable = 1,
  FogEnable = 2,
};

struct LoadFunctionConstant {
  FunctionConstantId id = FunctionConstantId::AlphaTestEnable;
};

struct LoadVertexStream {
  u8 stream = 0;
  u16 offsetBytes = 0;
  u8 d3dType = 0;
  u32 staticStride = 0;
  InputId input{};
};

struct LoadRuntimeUniform {
  RuntimeUniformSource source = RuntimeUniformSource::FfpPsConsts;
  RuntimeUniformField field = RuntimeUniformField::RawFloat4;
  u16 index = 0;
};

struct ConstFloat {
  float value = 0.0f;
};

struct ConstFloat4 {
  std::array<float, 4> value{};
};

struct ConstInt {
  i32 value = 0;
};

struct ConstUInt {
  u32 value = 0;
};

struct ConstBool {
  bool value = false;
};

struct LoadInput {
  InputId input{};
};

struct LoadConstFloat {
  u32 index = 0;
  std::optional<ValueId> relAddr;  // scalar Int32 offset when c[relAddr + index]
};

struct LoadConstInt {
  u32 index = 0;
};

struct LoadConstBool {
  u32 index = 0;
};

struct LoadScratch {
  ScratchId scratch{};
  ValueId index{};
};

struct StoreScratch {
  ScratchId scratch{};
  ValueId index{};
  ValueId value{};
  u8 writeMask = 0xfu;
};

struct UnaryOp {
  UnaryKind op = UnaryKind::Neg;
  ValueId src{};
};

struct BinaryOp {
  BinaryKind op = BinaryKind::Add;
  ValueId lhs{};
  ValueId rhs{};
};

struct TernaryOp {
  TernaryKind op = TernaryKind::Mad;
  ValueId a{};
  ValueId b{};
  ValueId c{};
};

struct Swizzle {
  ValueId src{};
  std::array<u8, 4> lanes{0, 1, 2, 3};
  u8 outLanes = 4;
};

struct ExtractLane {
  ValueId src{};
  u8 lane = 0;
};

struct ConstructVec {
  std::array<ValueId, 4> elems{};
  u8 count = 4;
};

struct WriteMaskMerge {
  ValueId base{};
  ValueId value{};
  u8 mask = 0xfu;
};

struct SampleTex {
  SamplerId sampler{};
  SampleKind kind = SampleKind::Plain;
  ValueId coord{};
  std::optional<ValueId> biasOrLod{};
  std::optional<ValueId> ddx{};
  std::optional<ValueId> ddy{};
  bool projected = false;
  bool flip2D = false;
  bool allowPs1StageProjection = false;
  std::optional<ValueId> ps1BumpDelta{};
};

struct Discard {
  std::optional<ValueId> condition;  // scalar Bool; nullopt => unconditional
};

struct StoreOutput {
  OutputId output{};
  ValueId value{};
};

struct Phi {
  std::vector<std::pair<BlockId, ValueId>> incoming;
};

using InstPayload =
    std::variant<ConstFloat, ConstFloat4, ConstInt, ConstUInt, ConstBool, LoadInput, LoadConstFloat,
                 LoadConstInt, LoadConstBool, LoadScratch, StoreScratch, UnaryOp, BinaryOp,
                 TernaryOp, Swizzle, ExtractLane, ConstructVec, WriteMaskMerge, SampleTex, Discard,
                 StoreOutput, LoadRuntimeUniform, LoadFunctionConstant, LoadVertexStream, Phi>;

// --- Closed ADT Block Terminators -------------------------------------------

struct Return {};

struct Branch {
  BlockId target{};
};

struct CondBranch {
  ValueId cond{};
  BlockId thenBlock{};
  BlockId elseBlock{};
};

using Terminator = std::variant<Return, Branch, CondBranch>;

// --- Structured CFG Regions -------------------------------------------------

struct BlockNode;
struct IfNode;
struct LoopNode;
struct BreakNode;
struct CallNode;
struct CallRetNode;
struct ReturnNode;

using StructuredNode =
    std::variant<BlockNode, IfNode, LoopNode, BreakNode, CallNode, CallRetNode, ReturnNode>;

struct BlockNode {
  BlockId block{};
};

struct IfNode {
  BlockId condBlock{};
  ValueId cond{};
  std::vector<StructuredNode> thenBody;
  std::vector<StructuredNode> elseBody;
  BlockId mergeBlock{};
};

struct LoopNode {
  BlockId header{};
  ValueId continueCond{};
  std::vector<StructuredNode> body;
  BlockId latch{};
  BlockId exitBlock{};
};

struct BreakNode {
  BlockId fromBlock{};
  BlockId exitBlock{};
  std::optional<ValueId> cond;
  BlockId condBlock{};
};

struct CallNode {
  u32 callId = 0;
  std::vector<StructuredNode> body;
  BlockId exitBlock{};
};

struct CallRetNode {
  BlockId fromBlock{};
  BlockId exitBlock{};
};

struct ReturnNode {
  BlockId fromBlock{};
};

struct BasicBlock {
  BlockId id{};
  std::string label{};
  std::vector<u32> instIndices{};
  Terminator terminator = Return{};
};

struct IrInstruction {
  ValueId result{};
  ValueType type = ValueType::voidTy();
  PrecisionHint precision = PrecisionHint::Full;
  bool dead = false;
  InstPayload payload = ConstFloat{};
};

struct VertexInputAbiBinding {
  bool valid = false;
  bool read = false;
  u8 stream = 0;
  u16 offset = 0;
  u8 d3dType = 0;
  u8 usage = 0;
  u8 usageIndex = 0;
};

using VsOutLayoutContract = shaders::VSOutLayout;

struct IrAbiContract {
  BindingMode bindingMode = BindingMode::DirectSlots;
  VertexFetchMode vertexFetchMode = VertexFetchMode::StageIn;
  bool useFunctionConstants = false;
  bool fcFogEligible = false;
  VsOutLayoutContract vsOutLayout{};
  u8 halfColorOutputMask = 0u;
  u8 ditherTargetPacked = 0u;
  u8 meshEmulationMode = 0u;
  u16 halfSampleSafeMask = 0u;
  u8 clipPlaneMask = 0u;
  bool isPointPrimitive = false;
  bool pointSpriteEnable = false;
  bool fragmentlessDepthOnly = false;
  bool fogActive = false;
  bool alphaTestActive = false;
  bool multisampleMaskActive = false;
  bool stripAlphaTestForDebug = false;
  bool stripFogForDebug = false;
  bool flipVertexY = false;
  bool forcePixelVFlip = false;
  bool forceFullscreenVertex = false;
  bool forceFragmentColor = false;
  u8 fragmentDebugMode =
      0u;  // 0=none, 1=uv, 2=uv_saturate, 3=tex0_center, 4=tex0_uv, 5=tex0_uv_clamp, 6=tex0_uv_flip, 7=solid_green
  bool sanitizeNonFinite = false;
  u32 sampleCount = 1u;
  u16 usedSamplerMask = 0u;
  u16 fetch4SamplerMask = 0u;
  u32 x8AlphaOneTextureMask = 0u;
  u64 floatRtOneFillPacked = 0ull;
  u16 sampledDepthTextureMask = 0u;
  u16 sampledDepthUsedMask = 0u;
  u16 shadowCompareMask = 0u;
  u16 shadowCompareUsedMask = 0u;
  u16 boundTextureMask = 0xffffu;
  bool samplerLodBias = false;
  bool unboundTextureFallback = false;
  u32 colorOutputCount = 1u;
  bool writesDepth = false;
  bool usesVFaceInput = false;
  bool usesPointCoordInput = false;
  bool centroidColor = false;
  bool centroidSecondaryColor = false;
  u32 centroidTexcoordMask = 0u;
  u32 centroidExtraVaryingMask = 0u;
  bool centroidFogFactor = false;
  bool flatColor = false;
  bool flatSecondaryColor = false;
  std::array<VertexInputAbiBinding, 16> vertexInputs{};
  u32 vertexStreamMask = 0u;
  std::array<u32, 16> vertexStreamStrides{};
  u32 vertexDefaultStride = 0u;
  bool needsVertexFetch = false;
  bool usesVsConsts = false;
  bool usesPsConsts = false;
  bool usesProgVsFixup = false;
  bool usesFfpVsConsts = false;
  bool usesFfpPsConsts = false;
  bool usesDrawVolatile = false;
  bool usesFsVolatile = false;
  bool usesSamplerLodBias = false;
  bool usesVsBankedFloat = false;
  u16 usedVsBankMask = 0u;
  bool usesPsBankedFloat = false;
  u8 usedPsBankMask = 0u;
  bool usesCompactIntConsts = false;
  u8 fusedTileInputCount = 0u;
  std::array<u8, 4> fusedTileInputSamplers{0xffu, 0xffu, 0xffu, 0xffu};
  std::array<u8, 4> fusedTileLogicalSlots{0xffu, 0xffu, 0xffu, 0xffu};

  i32 findFusedTileInputIndex(u32 samplerStage) const noexcept {
    for (u8 i = 0u; i < fusedTileInputCount && i < fusedTileInputSamplers.size(); ++i) {
      if (fusedTileInputSamplers[i] == samplerStage && fusedTileLogicalSlots[i] < 8u) {
        return static_cast<i32>(i);
      }
    }
    return -1;
  }
};

struct IrModule {
  d3d9bc::D3DShaderStage stage = d3d9bc::D3DShaderStage::Vertex;
  u32 major = 2;
  u32 minor = 0;
  u64 hash = 0;
  std::vector<InputDecl> inputs;
  std::vector<OutputDecl> outputs;
  std::vector<SamplerDecl> samplers;
  std::vector<ScratchDecl> scratches;
  std::map<u32, std::array<float, 4>> defFloats;
  std::map<u32, std::array<i32, 4>> defInts;
  std::map<u32, bool> defBools;
  std::vector<BasicBlock> blocks;
  std::vector<IrInstruction> instructions;
  std::vector<StructuredNode> structuredBody;
  bool hasRuntimeConstWrites = false;
  bool hasRelativeConstReads = false;
  bool hasUnsupportedLowering = false;
  std::string diagnostic;
  std::optional<IrAbiContract> abiContract;

  const IrInstruction* getInst(ValueId v) const noexcept {
    if (!v.valid() || v.id >= instructions.size()) {
      return nullptr;
    }
    return &instructions[v.id];
  }
};

struct VerifyError {
  std::string message;
  u32 badBlock = kInvalidId;
  u32 badInst = kInvalidId;
};
using VerifyResult = std::expected<void, VerifyError>;

struct IrOptStats {
  u32 foldedConstants = 0;
  u32 simplifiedAlgebra = 0;
  u32 cseEliminated = 0;
  u32 deadBranchesFolded = 0;
  u32 deadLanesPruned = 0;
  u32 dceEliminated = 0;
  u32 heavyBranchesSplit = 0;
};

struct IrOptOptions {
  bool enableConstantFolding = true;
  bool enableAlgebraicSimplification = true;
  bool enableCse = true;
  bool enableDeadBranchElimination = true;
  bool enableDce = true;
  bool enableHeavyBranchSplit = true;
  bool fastMath = true;
};

struct MslEmitOptions {
  std::string entryName{};
  bool emitEntryWrapper = true;
};

// Validates SSA single-def, dominator dominance, exact operand/result types,
// lane bounds, Phi predecessor matching, and mandatory-Float outputs.
VerifyResult verifyIr(const IrModule& mod);

// Lowers decoded D3D9 bytecode (`ShaderIR`) into SSA/CFG `IrModule` with
// non-indexed register mem2reg promotion.
IrModule lowerD3dbcToSsaIr(const d3d9bc::ShaderIR& decoded, bool strictFloatEmulation = false);

// Runs deterministic pure SSA optimization passes over `mod` and preserves
// `bool(verifyIr(mod))`.
IrOptStats optimizeSsaIr(IrModule& mod, const IrOptOptions& opts = {});

// Computes a sound backward 4-bit demanded-lane bitmask for every SSA value
// in `mod` (bit k set iff lane k can reach a side-effecting root / output).
// When `pass` is Splat, Dce, or AirOps (before draw-time sampler bindings are
// known), 2D pixel-shader `SampleTex` preserves lane `.z` so hardware
// shadow-compare reference depths are never eliminated; VaryingLiveness passes
// opt out until draw-time ABI narrowing widens shadow-compare samplers.
std::vector<u8> computeIrDemandedLaneMasks(
    const IrModule& mod, generated::OptDemandPassKind pass = generated::OptDemandPassKind::Dce);

// Conservative per-lane finite interval over the SSA DAG (`depth <= 12`).
// Each bound is present only when every non-NaN evaluation of `lane` of `v`
// is statically guaranteed to satisfy it (`>= *lb` / `<= *ub`).
struct FloatInterval {
  std::optional<float> lb;
  std::optional<float> ub;
  bool noNaN = false;
};

FloatInterval provenIntervalForLane(const IrModule& mod, ValueId v, u8 lane,
                                    int depth = 0) noexcept;

// Conservative per-lane finite lower bound over the SSA DAG (`depth <= 12`).
// Returns a finite `L` only when every non-NaN evaluation of `lane` of `v` is
// statically guaranteed `>= L`. Fails closed (`std::nullopt`) on unknown inputs,
// loads, samples, cyclic Phis, or non-finite bounds.
std::optional<float> provenLowerBoundForLane(const IrModule& mod, ValueId v, u8 lane,
                                             int depth = 0) noexcept;

// True iff every demanded lane in `laneMask` (bit k for lane k) has a proven
// finite lower bound `>= minBound`.
bool isProvenLowerBoundAtLeast(const IrModule& mod, ValueId v, u8 laneMask,
                               float minBound) noexcept;

// True iff every demanded lane in `laneMask` (bit k for lane k) has a proven
// finite upper bound `<= maxBound`.
bool isProvenUpperBoundAtMost(const IrModule& mod, ValueId v, u8 laneMask, float maxBound) noexcept;

// True iff every demanded lane in `laneMask` (bit k for lane k) is proven in `[0.0f, 1.0f]`.
bool isProvenUnit01(const IrModule& mod, ValueId v, u8 laneMask) noexcept;

// True iff every demanded lane in `laneMask` (bit k for lane k) is proven non-NaN.
bool isProvenNoNaN(const IrModule& mod, ValueId v, u8 laneMask) noexcept;

// Bit-exact IEEE-754 round-to-nearest-even FP32 <-> FP16 conversion matching
// `formal/lean/Dxmt9AirValidator/Oracle.lean` (`f32BitsToF16Bits`,
// `f16BitsToF32Bits`, `isExactF16F32Bits`).
[[nodiscard]] inline u16 floatToHalfBits(u32 b) noexcept {
  const u32 sign = (b >> 16u) & 0x8000u;
  const u32 exp = (b >> 23u) & 0xffu;
  const u32 mant = b & 0x7fffffu;
  if (exp == 0xffu) {
    return static_cast<u16>(sign | 0x7c00u | (mant != 0u ? 0x0200u : 0u));
  }
  if (exp == 0u) {
    return static_cast<u16>(sign);
  }
  if (exp >= 143u) {
    return static_cast<u16>(sign | 0x7c00u);
  }
  if (exp >= 113u) {
    const u32 hExp = (exp - 112u) << 10u;
    const u32 roundBit = (mant >> 12u) & 1u;
    const u32 sticky = (mant & 0xfffu) != 0u ? 1u : 0u;
    const u32 hMant = mant >> 13u;
    const u32 lsb = hMant & 1u;
    const u32 inc = (roundBit == 1u && (sticky == 1u || lsb == 1u)) ? 1u : 0u;
    return static_cast<u16>(sign | (hExp + hMant + inc));
  }
  if (exp >= 102u) {
    const u32 fullMant = 0x800000u | mant;
    const u32 shift = 126u - exp;
    const u32 halfBit = 1u << (shift - 1u);
    const u32 remMask = (1u << shift) - 1u;
    const u32 rem = fullMant & remMask;
    const u32 hMant = fullMant >> shift;
    const u32 lsb = hMant & 1u;
    const u32 inc = (rem > halfBit || (rem == halfBit && lsb == 1u)) ? 1u : 0u;
    return static_cast<u16>(sign | (hMant + inc));
  }
  return static_cast<u16>(sign);
}

[[nodiscard]] inline u32 halfBitsToFloatBits(u16 h) noexcept {
  const u32 hn = h;
  const u32 sign = (hn >> 15u) << 31u;
  const u32 exp = (hn >> 10u) & 0x1fu;
  const u32 mant = hn & 0x3ffu;
  if (exp == 0x1fu) {
    return sign | 0x7f800000u | (mant != 0u ? ((mant << 13u) | 0x400000u) : 0u);
  }
  if (exp == 0u) {
    if (mant == 0u) return sign;
    u32 e = 113u;
    u32 m = mant;
    while ((m & 0x400u) == 0u) {
      --e;
      m <<= 1u;
    }
    return sign | (e << 23u) | ((m & 0x3ffu) << 13u);
  }
  return sign | ((exp + 112u) << 23u) | (mant << 13u);
}

[[nodiscard]] inline bool isExactHalfFloatBits(u32 b) noexcept {
  if ((b & 0x7f800000u) == 0x7f800000u) return false;
  return halfBitsToFloatBits(floatToHalfBits(b)) == b;
}

[[nodiscard]] inline u16 floatToHalfBits(float f) noexcept {
  return floatToHalfBits(std::bit_cast<u32>(f));
}

[[nodiscard]] inline float halfBitsToFloat(u16 h) noexcept {
  return std::bit_cast<float>(halfBitsToFloatBits(h));
}

[[nodiscard]] inline bool isExactHalfFloat(float f) noexcept {
  return isExactHalfFloatBits(std::bit_cast<u32>(f));
}

// Emits deterministic standalone MSL source from a verified `IrModule`.
std::string emitSsaIrToMsl(const IrModule& mod, const MslEmitOptions& opts = {});

// Deterministic human-readable dump of `IrModule` for tests and diagnostics.
std::string dumpIrText(const IrModule& mod);

}  // namespace dxmt9::ir
