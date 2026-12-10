#pragma once

// ADT-based typed SSA/CFG intermediate representation for D3D9 SM1/SM2/SM3
// shaders (`dxmt9::ir`), with structural verification, pure optimization
// passes, {Float, Half} precision inference, and MSL emission.
//
// Pure C++20 value-transform module: zero Wine, Metal, Objective-C++, or
// external LLVM dependencies.

#include "dxmt9/core.hpp"
#include "dxmt9_d3d9_bytecode.hpp"

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace dxmt9::ir {

using u8 = std::uint8_t;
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
  Partial,  // D3DSPDM_PARTIALPRECISION (_pp)
};

enum class Precision : u8 {
  Float,
  Half,
};

enum class UnaryKind : u8 {
  Neg,
  Abs,
  Rcp,
  Rsq,
  Exp2,
  Log2,
  Frc,
  Sin,
  Cos,
  Floor,
  Round,
  Saturate,
  Sgn,
  Ddx,
  Ddy,
  CastF32ToF16,
  CastF16ToF32,
  FloatToInt,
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

// --- Closed ADT Instruction Payloads ----------------------------------------

struct ConstFloat {
  float value = 0.0f;
};

struct ConstFloat4 {
  std::array<float, 4> value{};
};

struct ConstInt {
  i32 value = 0;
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
  std::optional<ValueId> biasOrLod;
  std::optional<ValueId> ddx;
  std::optional<ValueId> ddy;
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

using InstPayload = std::variant<
    ConstFloat,
    ConstFloat4,
    ConstInt,
    ConstBool,
    LoadInput,
    LoadConstFloat,
    LoadConstInt,
    LoadConstBool,
    LoadScratch,
    StoreScratch,
    UnaryOp,
    BinaryOp,
    TernaryOp,
    Swizzle,
    ExtractLane,
    ConstructVec,
    WriteMaskMerge,
    SampleTex,
    Discard,
    StoreOutput,
    Phi>;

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

using StructuredNode = std::variant<BlockNode, IfNode, LoopNode>;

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
  std::vector<StructuredNode> body;
  BlockId exitBlock{};
};

struct BasicBlock {
  BlockId id{};
  std::string label;
  std::vector<u32> instIndices;
  Terminator terminator = Return{};
};

struct IrInstruction {
  ValueId result{};
  ValueType type = ValueType::voidTy();
  PrecisionHint precision = PrecisionHint::Full;
  bool dead = false;
  InstPayload payload = ConstFloat{};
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

  const IrInstruction* getInst(ValueId v) const noexcept {
    if (!v.valid() || v.id >= instructions.size()) {
      return nullptr;
    }
    return &instructions[v.id];
  }
};

struct VerifyResult {
  bool ok = false;
  std::string error;
  u32 badBlock = kInvalidId;
  u32 badInst = kInvalidId;
};

struct IrOptStats {
  u32 foldedConstants = 0;
  u32 simplifiedAlgebra = 0;
  u32 cseEliminated = 0;
  u32 deadBranchesFolded = 0;
  u32 dceEliminated = 0;
};

struct IrOptOptions {
  bool enableConstantFolding = true;
  bool enableAlgebraicSimplification = true;
  bool enableCse = true;
  bool enableDeadBranchElimination = true;
  bool enableDce = true;
};

struct BoundaryCastSite {
  u32 instIndex = 0;
  u32 operandIndex = 0;
  Precision targetPrecision = Precision::Float;
};

struct ShaderPrecisionPlan {
  std::vector<Precision> valuePrecision;   // indexed by ValueId::id
  std::vector<Precision> outputPrecision;  // indexed by OutputId::id
  std::vector<BoundaryCastSite> boundaryCastSites;
  bool converged = false;
  u32 iterations = 0;
};

struct MslEmitOptions {
  std::string entryName;
  bool emitHalfPrecision = false;
  bool emitEntryWrapper = true;
};

// Validates SSA single-def, dominator dominance, exact operand/result types,
// lane bounds, Phi predecessor matching, and mandatory-Float outputs.
VerifyResult verifyIr(const IrModule& mod);

// Lowers decoded D3D9 bytecode (`SpirvModule`) into SSA/CFG `IrModule` with
// non-indexed register mem2reg promotion.
IrModule lowerD3dbcToSsaIr(const d3d9bc::SpirvModule& decoded);

// Runs deterministic pure SSA optimization passes over `mod` and preserves
// `verifyIr(mod).ok`.
IrOptStats optimizeSsaIr(IrModule& mod, const IrOptOptions& opts = {});

// Runs monotone {Float, Half} precision inference over `mod`.
ShaderPrecisionPlan inferPrecision(const IrModule& mod,
                                   bool enablePartialPrecision = true);

// Emits deterministic standalone MSL source from a verified `IrModule`.
std::string emitSsaIrToMsl(const IrModule& mod, const MslEmitOptions& opts = {});

// Deterministic human-readable dump of `IrModule` for tests and diagnostics.
std::string dumpIrText(const IrModule& mod);

}  // namespace dxmt9::ir
