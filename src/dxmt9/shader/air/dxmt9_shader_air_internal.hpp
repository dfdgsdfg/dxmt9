#pragma once

// Internal declarations shared across the dxmt9 AIR emitter translation units
// (dxmt9_shader_air_emitter.cpp, dxmt9_shader_air_builder.cpp, dxmt9_shader_air_ops.cpp).

#include "shader/air/dxmt9_air_bitcode_writer.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"

#include <array>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace dxmt9::air::detail {

using namespace ::dxmt9::ir;
using i64 = std::int64_t;

// --- LLVM Bitcode v2 Constants ----------------------------------------------

inline constexpr u32 kBlockModule = 8u;
inline constexpr u32 kBlockConstants = 11u;
inline constexpr u32 kBlockFunction = 12u;
inline constexpr u32 kBlockIdentification = 13u;
inline constexpr u32 kBlockMetadata = 15u;
inline constexpr u32 kBlockTypeNew = 17u;
inline constexpr u32 kBlockStrtab = 23u;

inline constexpr u32 kIdentString = 1u;
inline constexpr u32 kIdentEpoch = 2u;

inline constexpr u32 kModuleVersion = 1u;
inline constexpr u32 kModuleTriple = 2u;
inline constexpr u32 kModuleDataLayout = 3u;
inline constexpr u32 kModuleSectionName = 5u;
inline constexpr u32 kModuleGlobalVar = 7u;
inline constexpr u32 kModuleFunction = 8u;

inline constexpr u32 kTypeNumEntry = 1u;
inline constexpr u32 kTypeVoid = 2u;
inline constexpr u32 kTypeFloat = 3u;
inline constexpr u32 kTypeInteger = 7u;
inline constexpr u32 kTypePointer = 8u;
inline constexpr u32 kTypeStructOpaque = 6u;
inline constexpr u32 kTypeArray = 11u;
inline constexpr u32 kTypeHalf = 10u;
inline constexpr u32 kTypeVector = 12u;
inline constexpr u32 kTypeMetadata = 16u;
inline constexpr u32 kTypeStructAnon = 18u;
inline constexpr u32 kTypeStructName = 19u;
inline constexpr u32 kTypeFunction = 21u;

inline constexpr u32 kCstSetType = 1u;
inline constexpr u32 kCstNull = 2u;
inline constexpr u32 kCstUndef = 3u;
inline constexpr u32 kCstInteger = 4u;
inline constexpr u32 kCstFloat = 6u;
inline constexpr u32 kCstAggregate = 7u;

inline constexpr u32 kFuncDeclareBlocks = 1u;
inline constexpr u32 kFuncInstBinop = 2u;
inline constexpr u32 kFuncInstCast = 3u;
inline constexpr u32 kFuncInstExtractElt = 6u;
inline constexpr u32 kFuncInstInsertElt = 7u;
inline constexpr u32 kFuncInstShuffleVec = 8u;
inline constexpr u32 kFuncInstRet = 10u;
inline constexpr u32 kFuncInstBr = 11u;
inline constexpr u32 kFuncInstPhi = 16u;
inline constexpr u32 kFuncInstAlloca = 19u;
inline constexpr u32 kFuncInstLoad = 20u;
inline constexpr u32 kFuncInstExtractVal = 26u;
inline constexpr u32 kFuncInstInsertVal = 27u;
inline constexpr u32 kFuncInstCmp2 = 28u;
inline constexpr u32 kFuncInstVSelect = 29u;
inline constexpr u32 kFuncInstCall = 34u;
inline constexpr u32 kFuncInstGep = 43u;
inline constexpr u32 kFuncInstStore = 44u;

inline constexpr u32 kBinopAdd = 0u;
inline constexpr u32 kBinopSub = 1u;
inline constexpr u32 kBinopMul = 2u;
inline constexpr u32 kBinopUDiv = 3u;
inline constexpr u32 kBinopFDiv = 4u;
inline constexpr u32 kBinopShl = 7u;
inline constexpr u32 kBinopLshr = 8u;
inline constexpr u32 kBinopAshr = 9u;
inline constexpr u32 kBinopAnd = 10u;
inline constexpr u32 kBinopOr = 11u;
inline constexpr u32 kBinopXor = 12u;

inline constexpr u32 kCastFpToSi = 4u;
inline constexpr u32 kCastUiToFp = 5u;
inline constexpr u32 kCastSiToFp = 6u;
inline constexpr u32 kCastFpTrunc = 7u;
inline constexpr u32 kCastFpExt = 8u;
inline constexpr u32 kCastBitcast = 11u;

inline constexpr u32 kFcmpOeq = 1u;
inline constexpr u32 kFcmpOgt = 2u;
inline constexpr u32 kFcmpOge = 3u;
inline constexpr u32 kFcmpOlt = 4u;
inline constexpr u32 kFcmpOle = 5u;
inline constexpr u32 kFcmpOne = 6u;
inline constexpr u32 kFcmpUne = 14u;

inline constexpr u32 kIcmpEq = 32u;
inline constexpr u32 kIcmpNe = 33u;
inline constexpr u32 kIcmpUgt = 34u;
inline constexpr u32 kIcmpUge = 35u;
inline constexpr u32 kIcmpUlt = 36u;
inline constexpr u32 kIcmpUle = 37u;
inline constexpr u32 kIcmpSgt = 38u;
inline constexpr u32 kIcmpSge = 39u;
inline constexpr u32 kIcmpSlt = 40u;
inline constexpr u32 kIcmpSle = 41u;

inline constexpr u32 kMdStringOld = 1u;
inline constexpr u32 kMdValue = 2u;
inline constexpr u32 kMdNode = 3u;
inline constexpr u32 kMdName = 4u;
inline constexpr u32 kMdNamedNode = 10u;

inline constexpr u32 kStrtabBlob = 1u;

inline constexpr u64 kAddrSpaceDevice = 1ull;
inline constexpr u64 kAddrSpaceConstant = 2ull;

u64 fnv1a64(std::span<const u8> bytes, u64 seed = 14695981039346656037ull);

// --- Clean-Room LLVM Bitcode v2 Module Builder ------------------------------

struct LlvmTypeDesc {
  u32 code = 0;
  std::vector<u64> ops;
  bool operator==(const LlvmTypeDesc&) const = default;
};

struct LlvmConstNull {};
struct LlvmConstUndef {};
struct LlvmConstInt {
  i64 val = 0;
};
struct LlvmConstFloat {
  u32 bits = 0;
};
struct LlvmConstAggregate {
  std::vector<u32> elems;  // value IDs
};

struct LlvmConstantDesc {
  u32 typeId = 0;
  std::variant<LlvmConstNull, LlvmConstUndef, LlvmConstInt, LlvmConstFloat, LlvmConstAggregate>
      payload{};
};

struct LlvmGlobalVar {
  std::string name;
  u32 valueTypeId = 0;
  u64 addrSpace = kAddrSpaceConstant;
  u32 initConstIdx = 0;  // index into constants[] (e.g. undef i32)
  u32 alignEnc = 3u;     // log2(4) + 1 = 3
  u32 sectionIdx = 1u;   // 1-based index into MODULE_CODE_SECTIONNAME
  bool isConstant = true;
  bool externallyInitialized = true;
};

struct LlvmFunctionDecl {
  std::string name;
  u32 fnTypeId = 0;
  bool isProto = true;
  u32 paramAttrIdx = 0;  // 0 = none, 1..N = index in PARAMATTR_BLOCK
  u32 valueId = 0;
};

struct LlvmMdString {
  std::string str;
};
struct LlvmMdValue {
  u32 typeId = 0;
  u32 valId = 0;
};
struct LlvmMdNode {
  std::vector<u32> ops;  // 0 = null, else mdId + 1
};

struct LlvmMetadataEntry {
  std::variant<LlvmMdString, LlvmMdValue, LlvmMdNode> payload{};
};

struct LlvmInstrRecord {
  u32 code = 0;
  bool producesValue = true;
  u32 resultValueId = 0;
  std::vector<u64> rawOps;
  std::vector<bool> isRelValOp;
  bool isPhi = false;
  u32 phiTypeId = 0;
  std::vector<std::pair<u32, u32>> phiEdges;  // (absValId, bbIdx)
};

class AirLlvmBuilder {
public:
  std::vector<LlvmTypeDesc> types;
  std::unordered_map<u32, std::string> namedStructTypeNames;
  std::vector<std::string> sections;
  std::vector<LlvmGlobalVar> globals;
  std::vector<LlvmConstantDesc> constants;
  std::vector<LlvmFunctionDecl> functions;
  std::vector<LlvmMetadataEntry> metadata;
  std::vector<std::pair<std::string, std::vector<u32>>> namedMetadata;

  u32 voidTy = 0;
  u32 i1Ty = 0;
  u32 i8Ty = 0;
  u32 i16Ty = 0;
  u32 i32Ty = 0;
  u32 f16Ty = 0;
  u32 f32Ty = 0;
  u32 metadataTy = 0;

  AirLlvmBuilder();

  u32 internType(const LlvmTypeDesc& desc);
  u32 getVectorTy(u32 elemTy, u32 lanes);
  u32 getPointerTy(u32 pointeeTy, u64 addrSpace);
  u32 getArrayTy(u32 elemTy, u64 count);
  u32 getOpaqueStructTy(const std::string& name);
  u32 getStructTy(std::span<const u32> fields, bool packed = false);
  u32 getFunctionTy(u32 retTy, std::span<const u32> params);
  u32 addSection(std::string name);
  u32 addGlobalVar(LlvmGlobalVar gv);
  u32 addFunction(std::string name, u32 fnTypeId, bool isProto, u32 paramAttrIdx);

  u32 getOrAddConstNull(u32 typeId);
  u32 getOrAddConstUndef(u32 typeId);
  u32 getOrAddConstInt(u32 typeId, i64 val);
  u32 getOrAddConstFloat(float val);
  u32 getOrAddConstFloatVec(std::span<const float> elems);
  u32 getOrAddConstHalf(u16 halfBits);
  u32 getOrAddConstHalfVec(std::span<const u16> elems);
  u32 getOrAddConstIntVec(std::span<const i32> elems);

  u32 mdString(std::string s);
  u32 mdBool(bool v);
  u32 mdInt32(u32 v);
  u32 mdGlobal(u32 gvIndex);
  u32 mdFunction(u32 fnIndex);
  u32 mdTuple(std::vector<u32> elementMdIds);

  u32 globalValueId(u32 gvIdx) const noexcept { return gvIdx; }
  u32 functionValueId(u32 fnIdx) const noexcept { return static_cast<u32>(globals.size()) + fnIdx; }
  u32 constValueId(u32 constIdx) const noexcept {
    return static_cast<u32>(globals.size() + functions.size()) + constIdx;
  }

  std::vector<u8> emitBitcode(std::span<const std::vector<LlvmInstrRecord>> functionBodies,
                              u32 entryNumParams);

private:
  std::unordered_map<std::string, u32> constCache_;
  std::unordered_map<std::string, u32> mdStrCache_;
};

enum class PsInputBindingKind : u8 {
  StageInDirect,
  VPos,
  VFace,
  PointCoord,
  LocnFloat4,
  LocnScalarF32,
  ConstZero,
  ConstOne,
  ConstTexDefault,
};

struct PsInputResolution {
  PsInputBindingKind kind = PsInputBindingKind::StageInDirect;
  u32 locn = 0u;
};

struct DeferredPhiRef {
  u32 emitBb = 0u;
  size_t recIdx = 0u;
  u32 irInstIdx = 0u;
};

enum class TraceParamKind : u8 {
  Input,
  TileColor,
  RawStream,
  VertexId,
  InstanceId,
  ConstBuf,
  ConstBank,
  RuntimeUniform,
  Texture,
  Sampler,
};

struct TraceParamRole {
  TraceParamKind kind = TraceParamKind::Input;
  u32 index = 0u;
  u32 kindTag = 0u;
  u32 lanes = 0u;
  std::optional<u8> d3dType{};
  bool isDepth = false;
  bool isShadow = false;
  bool isHalf = false;
  core::TextureType texType = core::TextureType::TwoD;
  RuntimeUniformSource ruSource = RuntimeUniformSource::VsConsts;
};

struct AirEmitState {
  AirEmitOutput output;
  IrModule mod;
  AirEmitOptions opts;
  bool isVs = false;
  std::string entryName;
  AirLlvmBuilder b;
  bool traceEnabled = false;
  std::vector<TraceParamRole> traceParamRoles;

  u32 f16x2Ty = 0;
  u32 f16x3Ty = 0;
  u32 f16x4Ty = 0;
  u32 f32x2Ty = 0;
  u32 f32x3Ty = 0;
  u32 f32x4Ty = 0;
  u32 i32x2Ty = 0;
  u32 i32x3Ty = 0;
  u32 i32x4Ty = 0;
  u32 boolx4Ty = 0;
  u32 f32x4ConstPtrTy = 0;
  u32 sampleResultTy = 0;
  u32 halfSampleResultTy = 0;
  u32 depthSampleResultTy = 0;
  u32 samplerStructTy = 0;
  u32 samplerPtrTy = 0;
  u32 tex2dStructTy = 0;
  u32 tex2dPtrTy = 0;
  u32 depth2dStructTy = 0;
  u32 depth2dPtrTy = 0;
  u32 tex3dStructTy = 0;
  u32 tex3dPtrTy = 0;
  u32 texCubeStructTy = 0;
  u32 texCubePtrTy = 0;

  u32 sampledDepthMask = 0u;
  u32 shadowCompareMask = 0u;
  u32 halfSampleMask = 0u;
  u32 fetch4UsedMask = 0u;

  std::vector<u32> scratchArrayTys;
  bool isRawBufferPull = false;
  u32 i8DevPtrTy = kInvalidId;
  u32 i16DevPtrTy = kInvalidId;
  u32 i32DevPtrTy = kInvalidId;
  u32 f16DevPtrTy = kInvalidId;
  u32 f32DevPtrTy = kInvalidId;

  bool useDirectBanks = false;
  bool useCompactInt = false;
  u32 bankCount = 0u;
  u32 bankBaseSlot = 0u;
  u32 maxConstIdx = 0u;

  bool usesConsts = false;
  u32 activeBankMask = 0u;
  bool hasDynamicBankLoad = false;
  bool usesProgVsFixup = false;
  bool usesFfpVsConsts = false;
  bool usesFfpPsConsts = false;
  bool usesSamplerLodBias = false;
  bool usesDrawVolatile = false;
  bool usesFsVolatile = false;
  bool hasRawClampLoad = false;

  std::vector<u32> paramTypes;
  std::vector<u32> inputParamIndices;
  bool hasFragPosInput = false;
  u32 fragPosParamIndex = kInvalidId;
  std::vector<MetallibVertexAttribute> mtlbAttrs;
  bool useRuntimeSlots = false;

  std::vector<PsInputResolution> inputResolutions;
  std::array<u32, 8> tileColorParamIndices{};
  std::array<u32, 16> rawStreamParamIndices{};
  u32 vertexIdParamIndex = kInvalidId;
  u32 instanceIdParamIndex = kInvalidId;
  u32 constPtrParamIndex = kInvalidId;
  std::array<u32, uniform::kVsDirectBankCount> bankParamIndices{};
  u32 progVsFixupPtrParamIndex = kInvalidId;
  u32 ffpVsPtrParamIndex = kInvalidId;
  u32 ffpPsPtrParamIndex = kInvalidId;
  u32 lodBiasPtrParamIndex = kInvalidId;
  u32 drawVolatilePtrParamIndex = kInvalidId;
  u32 fsVolatilePtrParamIndex = kInvalidId;
  std::vector<u32> texParamIndices;
  std::vector<u32> smpParamIndices;
  std::vector<u32> outFieldIndex;
  u32 extraVsPosField = kInvalidId;
  u32 extraFsColorField = kInvalidId;
  u32 outStructTy = 0u;

  std::unordered_map<std::string, u32> intrinsicFnIndices;

  u32 cZeroF32 = 0u;
  u32 cOneF32 = 0u;
  u32 cNegOneF32 = 0u;
  u32 cFltMaxF32 = 0u;
  u32 cNegFltMaxF32 = 0u;
  u32 cInv255F32 = 0u;
  u32 cInv32767F32 = 0u;
  u32 cInv65535F32 = 0u;
  u32 cInv511F32 = 0u;
  u32 cFsTri0F32x4 = 0u;
  u32 cFsTri1F32x4 = 0u;
  u32 cFsTri2F32x4 = 0u;
  u32 cFetch4OfsF32x2 = 0u;
  u32 cLog2EF32 = 0u;
  u32 cLog2EF32x2 = 0u;
  u32 cLog2EF32x3 = 0u;
  u32 cLog2EF32x4 = 0u;
  u32 cNegZeroF32 = 0u;
  u32 cNegZeroF32x2 = 0u;
  u32 cNegZeroF32x3 = 0u;
  u32 cZeroF32x2 = 0u;
  u32 cZeroF32x3 = 0u;
  u32 cZeroF32x4 = 0u;
  u32 cOneF32x2 = 0u;
  u32 cOneF32x3 = 0u;
  u32 cOneF32x4 = 0u;
  u32 cFltMaxF32x2 = 0u;
  u32 cFltMaxF32x3 = 0u;
  u32 cFltMaxF32x4 = 0u;
  u32 cNegFltMaxF32x2 = 0u;
  u32 cNegFltMaxF32x3 = 0u;
  u32 cNegFltMaxF32x4 = 0u;
  u32 cNegOneF32x4 = 0u;
  u32 cHalfF32x2 = 0u;
  u32 cHalfF32x3 = 0u;
  u32 cHalfF32x4 = 0u;
  u32 cNegZeroF32x4 = 0u;
  u32 cPosInitF32x4 = 0u;
  u32 cUndefF32x2 = 0u;
  u32 cUndefF32x3 = 0u;
  u32 cUndefF32x4 = 0u;
  bool hasAnyLiveFloat16 = false;
  u32 cZeroF16 = 0u;
  u32 cZeroF16x2 = 0u;
  u32 cZeroF16x3 = 0u;
  u32 cZeroF16x4 = 0u;
  u32 cOneF16 = 0u;
  u32 cOneF16x2 = 0u;
  u32 cOneF16x3 = 0u;
  u32 cOneF16x4 = 0u;
  u32 cHalfF16 = 0u;
  u32 cHalfF16x2 = 0u;
  u32 cHalfF16x3 = 0u;
  u32 cHalfF16x4 = 0u;
  u32 cNegZeroF16 = 0u;
  u32 cNegZeroF16x2 = 0u;
  u32 cNegZeroF16x3 = 0u;
  u32 cNegZeroF16x4 = 0u;
  u32 cUndefF16x2 = 0u;
  u32 cUndefF16x3 = 0u;
  u32 cUndefF16x4 = 0u;
  u32 cUndefOutStruct = 0u;
  u32 cZeroI32 = 0u;
  u32 cOneI32 = 0u;
  u32 cTwoI32 = 0u;
  u32 cThreeI32 = 0u;
  u32 cFourI32 = 0u;
  u32 cSixI32 = 0u;
  u32 cEightI32 = 0u;
  u32 cTenI32 = 0u;
  u32 cTwelveI32 = 0u;
  u32 cTwentyI32 = 0u;
  u32 cTwentyTwoI32 = 0u;
  u32 cMask10I32 = 0u;
  u32 cDefaultStrideI32 = 0u;
  std::array<u32, 16> cStreamStrideI32{};
  u32 cZeroI32x2 = 0u;
  u32 cZeroI32x3 = 0u;
  u32 cFetch4ZxywI32x4 = 0u;
  u32 cFiveI32 = 0u;
  u32 cSevenI32 = 0u;
  u32 cThirtyOneI32 = 0u;
  u32 cThirtyTwoI32 = 0u;
  u32 cMaxConstIdxI32 = 0u;
  std::array<u32, uniform::kVsDirectBankCount> cBankIdxI32{};
  std::vector<std::pair<u32, u32>> defFloatDynConsts;
  u32 cTrueI1 = 0u;
  u32 cFalseI1 = 0u;
  std::array<u32, 3> cUndefI1Vec{};
  std::array<u32, 3> cUndefI32Vec{};
  std::vector<u32> scratchMaxIdxConstIdx;
  std::vector<u32> irConstToConstIdx;
  std::vector<u32> swizzleMaskConstIdx;
  std::vector<u32> loadConstIdxConstIdx;
  std::vector<u32> writeMaskShuffleConstIdx;
  std::map<u32, u32> crsShuffleCache;
  std::map<u32, u32> narrowShuffleCache;
  std::vector<u8> effectiveLaneMask;
  u32 cZeroHalfF32 = 0u;
  u32 cVPosOffsetF32x4 = 0u;
  std::vector<u32> instUndefConstIdx;

  u32 numConstants = 0u;
  u32 paramBaseValId = 0u;
  u32 nextInstValId = 0u;
  bool usesFcAlphaTest = false;
  bool usesFcFog = false;
  u32 fcAlphaTestGvIdx = kInvalidId;
  u32 fcFogGvIdx = kInvalidId;
  std::vector<MetallibFunctionConstant> mtlbFuncConsts;
  std::vector<u32> irValToLlvmVal;
  std::vector<u32> scratchAllocaVals;
  std::array<u32, 16> rawStreamBaseVals{};
  std::vector<u32> fetch4OfsVal;
  std::vector<u32> rpoOrder;
  std::vector<u32> bbToEmitIdx;
  std::vector<std::vector<LlvmInstrRecord>> fnBlocks;
  std::vector<DeferredPhiRef> deferredPhis;
  std::string bodyEmitError;

  explicit AirEmitState(IrModule modIn, AirEmitOptions optsIn) noexcept
      : mod(std::move(modIn)), opts(std::move(optsIn)) {}

  bool isDepthSampler(const SamplerDecl& sd) const noexcept;
  bool isShadowCompareSampler(const SamplerDecl& sd) const noexcept;
  bool isHalfSampler(const SamplerDecl& sd) const noexcept;
  const char* airTexSuffix(core::TextureType tt, bool isDepth = false) const noexcept;
  u32 llvmTypeForIr(ValueType t);
  std::optional<u8> fusedTileSlotForSampler(u32 samplerStage) const noexcept;
  std::optional<u8> stageInD3dTypeForInput(const InputDecl& in) const noexcept;
  std::string floatSuffixForInst(u32 id) const;
  static std::string floatVecSuffix(u32 lanes);
  u32 requireIntrinsicFn(std::string_view name);
  static u8 laneCountForMask(u8 mask) noexcept;
  static u8 compactLaneIndex(u8 mask, u8 origLane) noexcept;
  static u32 narrowShuffleKey(u8 wantLanes, u8 i0, u8 i1, u8 i2, u8 i3) noexcept;
  u8 fullMaskForInst(u32 id) const noexcept;
  u8 emittedMaskForInst(u32 id) const noexcept;
  u8 emittedLanesForInst(u32 id) const noexcept;
  u32 emittedLlvmTypeForInst(u32 id);
  bool isNarrowableInst(u32 id) const noexcept;
  bool isScalarConstBankLoad(u32 id) const noexcept;
  void computeNarrowPlans();
  u32 registerNarrowShuffle(u8 srcMask, u8 wantMask);
  u32 zeroF32ForLanes(u8 lanes) const noexcept;
  u32 oneF32ForLanes(u8 lanes) const noexcept;
  u32 halfF32ForLanes(u8 lanes) const noexcept;
  u32 negZeroF32ForLanes(u8 lanes) const noexcept;
  u32 zeroFloatForLanes(u8 lanes, bool isF16) const noexcept;
  u32 oneFloatForLanes(u8 lanes, bool isF16) const noexcept;
  u32 halfFloatForLanes(u8 lanes, bool isF16) const noexcept;
  u32 negZeroFloatForLanes(u8 lanes, bool isF16) const noexcept;
  u32 log2eF32ForLanes(u8 lanes) const noexcept;
  u32 fltMaxF32ForLanes(u8 lanes) const noexcept;
  u32 negFltMaxF32ForLanes(u8 lanes) const noexcept;
  u32 undefF32ForLanes(u8 lanes) const noexcept;
  u32 undefFloatForLanes(u8 lanes, bool isF16) const noexcept;
  u32 getValForMask(u32 bbIdx, u32 id, u8 wantMask, bool preserveFloat16 = false);
  u32 laneConstI32(u32 idx);

  u32 emitInstr(u32 bbIdx, u32 code, bool producesVal, std::vector<u64> rawOps,
                std::vector<bool> relFlags);
  u32 emitCall(u32 bbIdx, u32 fnIdx, bool producesVal, std::initializer_list<u32> argAbsVals);
  u32 emitBinop(u32 bbIdx, u32 binopCode, u32 lhsAbs, u32 rhsAbs, bool fpFastMath = false);
  u32 emitFneg(u32 bbIdx, u32 srcAbs, u8 lanes, bool isF16 = false);
  u32 emitSelect(u32 bbIdx, u32 condAbs, u32 trueAbs, u32 falseAbs);
  u32 emitFcmp(u32 bbIdx, u32 pred, u32 lhsAbs, u32 rhsAbs);
  u32 emitIcmp(u32 bbIdx, u32 pred, u32 lhsAbs, u32 rhsAbs);
  u32 emitSplatFloat(u32 bbIdx, u32 scalarAbs, u8 lanes, bool isF16 = false);
  u32 emitSplatBool(u32 bbIdx, u32 scalarAbs, u8 lanes);
  u32 emitSplatInt(u32 bbIdx, u32 scalarAbs, u8 lanes);
  u32 getValAsF32(u32 bbIdx, u32 id);
  u32 getValAsF16(u32 bbIdx, u32 id);
  u32 clampIntRange(u32 bbIdx, u32 valAbs, u32 minAbs, u32 maxAbs);

  std::optional<std::string> setupAndDeclare();
  void emitBody();
};

AirTranslationTrace serializeAirTranslationTrace(const IrModule& preIr, const AirEmitState& st);

}  // namespace dxmt9::air::detail
