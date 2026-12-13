#include "dxmt9_shader_air_emitter.hpp"

#include "dxmt9_air_bitcode_writer.hpp"
#include "dxmt9_ffp_shaders.hpp"
#include "dxmt9_vs_const_banks.hpp"
#include "../../util/util_overloaded.hpp"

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
using ::dxmt9::d3d9bc::D3DShaderStage;
using ::dxmt9::util::Overloaded;

// --- LLVM Bitcode v2 Constants ----------------------------------------------

constexpr u32 kBlockModule = 8u;
constexpr u32 kBlockConstants = 11u;
constexpr u32 kBlockFunction = 12u;
constexpr u32 kBlockIdentification = 13u;
constexpr u32 kBlockMetadata = 15u;
constexpr u32 kBlockTypeNew = 17u;
constexpr u32 kBlockStrtab = 23u;

constexpr u32 kIdentString = 1u;
constexpr u32 kIdentEpoch = 2u;

constexpr u32 kModuleVersion = 1u;
constexpr u32 kModuleTriple = 2u;
constexpr u32 kModuleDataLayout = 3u;
constexpr u32 kModuleFunction = 8u;

constexpr u32 kTypeNumEntry = 1u;
constexpr u32 kTypeVoid = 2u;
constexpr u32 kTypeFloat = 3u;
constexpr u32 kTypeInteger = 7u;
constexpr u32 kTypePointer = 8u;
constexpr u32 kTypeStructOpaque = 6u;
constexpr u32 kTypeArray = 11u;
constexpr u32 kTypeHalf = 10u;
constexpr u32 kTypeVector = 12u;
constexpr u32 kTypeMetadata = 16u;
constexpr u32 kTypeStructAnon = 18u;
constexpr u32 kTypeStructName = 19u;
constexpr u32 kTypeFunction = 21u;

constexpr u32 kCstSetType = 1u;
constexpr u32 kCstNull = 2u;
constexpr u32 kCstUndef = 3u;
constexpr u32 kCstInteger = 4u;
constexpr u32 kCstFloat = 6u;
constexpr u32 kCstAggregate = 7u;

constexpr u32 kFuncDeclareBlocks = 1u;
constexpr u32 kFuncInstBinop = 2u;
constexpr u32 kFuncInstCast = 3u;
constexpr u32 kFuncInstExtractElt = 6u;
constexpr u32 kFuncInstInsertElt = 7u;
constexpr u32 kFuncInstShuffleVec = 8u;
constexpr u32 kFuncInstRet = 10u;
constexpr u32 kFuncInstBr = 11u;
constexpr u32 kFuncInstPhi = 16u;
constexpr u32 kFuncInstAlloca = 19u;
constexpr u32 kFuncInstLoad = 20u;
constexpr u32 kFuncInstExtractVal = 26u;
constexpr u32 kFuncInstInsertVal = 27u;
constexpr u32 kFuncInstCmp2 = 28u;
constexpr u32 kFuncInstVSelect = 29u;
constexpr u32 kFuncInstCall = 34u;
constexpr u32 kFuncInstGep = 43u;
constexpr u32 kFuncInstStore = 44u;

constexpr u32 kBinopAdd = 0u;
constexpr u32 kBinopSub = 1u;
constexpr u32 kBinopMul = 2u;
constexpr u32 kBinopUDiv = 3u;
constexpr u32 kBinopFDiv = 4u;
constexpr u32 kBinopShl = 7u;
constexpr u32 kBinopLshr = 8u;
constexpr u32 kBinopAshr = 9u;
constexpr u32 kBinopAnd = 10u;
constexpr u32 kBinopOr = 11u;
constexpr u32 kBinopXor = 12u;

constexpr u32 kCastFpToSi = 4u;
constexpr u32 kCastUiToFp = 5u;
constexpr u32 kCastSiToFp = 6u;
constexpr u32 kCastFpTrunc = 7u;
constexpr u32 kCastFpExt = 8u;
constexpr u32 kCastBitcast = 11u;

constexpr u32 kFcmpOeq = 1u;
constexpr u32 kFcmpOgt = 2u;
constexpr u32 kFcmpOge = 3u;
constexpr u32 kFcmpOlt = 4u;
constexpr u32 kFcmpOle = 5u;
constexpr u32 kFcmpOne = 6u;

constexpr u32 kIcmpEq = 32u;
constexpr u32 kIcmpNe = 33u;
constexpr u32 kIcmpUgt = 34u;
constexpr u32 kIcmpUge = 35u;
constexpr u32 kIcmpUlt = 36u;
constexpr u32 kIcmpUle = 37u;
constexpr u32 kIcmpSgt = 38u;
constexpr u32 kIcmpSge = 39u;
constexpr u32 kIcmpSlt = 40u;
constexpr u32 kIcmpSle = 41u;

constexpr u32 kMdStringOld = 1u;
constexpr u32 kMdValue = 2u;
constexpr u32 kMdNode = 3u;
constexpr u32 kMdName = 4u;
constexpr u32 kMdNamedNode = 10u;

constexpr u32 kStrtabBlob = 1u;

constexpr u64 kAddrSpaceDevice = 1ull;
constexpr u64 kAddrSpaceConstant = 2ull;

u64 fnv1a64(std::span<const u8> bytes, u64 seed = 14695981039346656037ull) {
  u64 h = seed;
  for (u8 b : bytes) {
    h ^= static_cast<u64>(b);
    h *= 1099511628211ull;
  }
  return h;
}

u16 floatToHalfBits(float v) noexcept {
  const u32 bits = std::bit_cast<u32>(v);
  const u32 sign = (bits >> 16u) & 0x8000u;
  const u32 exp = (bits >> 23u) & 0xffu;
  const u32 mant = bits & 0x7fffffu;
  if (exp == 0xffu) {
    return static_cast<u16>(sign | 0x7c00u | (mant ? 0x0200u : 0u));
  }
  const i32 unbiased = static_cast<i32>(exp) - 127;
  if (unbiased > 15) return static_cast<u16>(sign | 0x7c00u);
  if (unbiased < -24) return static_cast<u16>(sign);
  if (unbiased < -14) {
    const u32 sub = (mant | 0x800000u) >> static_cast<u32>(-14 - unbiased + 13);
    return static_cast<u16>(sign | sub);
  }
  const u32 hExp = static_cast<u32>(unbiased + 15) << 10u;
  const u32 hMant = (mant + 0x1000u) >> 13u;
  return static_cast<u16>(sign | (hExp + hMant));
}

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
  std::vector<u64> rawOps;  // stored using absolute value IDs; encoded relative later
  // Relative-value operand positions in `rawOps` (true = relative unsigned,
  // encoded as (nextValId - target); for PHI incoming values we handle separately).
  std::vector<bool> isRelValOp;
  bool isPhi = false;
  u32 phiTypeId = 0;
  std::vector<std::pair<u32, u32>> phiEdges;  // (absValId, bbIdx)
};

class AirLlvmBuilder {
public:
  std::vector<LlvmTypeDesc> types;
  std::unordered_map<u32, std::string> namedStructTypeNames;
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

  AirLlvmBuilder() {
    voidTy = internType({kTypeVoid, {}});
    i1Ty = internType({kTypeInteger, {1u}});
    i8Ty = internType({kTypeInteger, {8u}});
    i16Ty = internType({kTypeInteger, {16u}});
    i32Ty = internType({kTypeInteger, {32u}});
    f16Ty = internType({kTypeHalf, {}});
    f32Ty = internType({kTypeFloat, {}});
    metadataTy = internType({kTypeMetadata, {}});
  }

  u32 internType(const LlvmTypeDesc& desc) {
    for (u32 i = 0; i < types.size(); ++i) {
      if (types[i] == desc) {
        return i;
      }
    }
    const u32 id = static_cast<u32>(types.size());
    types.push_back(desc);
    return id;
  }

  u32 getVectorTy(u32 elemTy, u32 lanes) {
    return (lanes <= 1u) ? elemTy : internType({kTypeVector, {lanes, elemTy}});
  }

  u32 getPointerTy(u32 pointeeTy, u64 addrSpace) {
    return internType({kTypePointer, {pointeeTy, addrSpace}});
  }

  u32 getArrayTy(u32 elemTy, u64 count) { return internType({kTypeArray, {count, elemTy}}); }

  u32 getOpaqueStructTy(const std::string& name) {
    for (const auto& [idx, n] : namedStructTypeNames) {
      if (n == name) {
        return idx;
      }
    }
    const u32 id = static_cast<u32>(types.size());
    types.push_back(LlvmTypeDesc{kTypeStructOpaque, {0u}});
    namedStructTypeNames[id] = name;
    return id;
  }

  u32 getStructTy(std::span<const u32> fields, bool packed = false) {
    std::vector<u64> ops;
    ops.push_back(packed ? 1u : 0u);
    for (u32 f : fields)
      ops.push_back(f);
    return internType({kTypeStructAnon, std::move(ops)});
  }

  u32 getFunctionTy(u32 retTy, std::span<const u32> params) {
    std::vector<u64> ops;
    ops.push_back(0u);  // not vararg
    ops.push_back(retTy);
    for (u32 p : params)
      ops.push_back(p);
    return internType({kTypeFunction, std::move(ops)});
  }

  u32 addFunction(std::string name, u32 fnTypeId, bool isProto, u32 paramAttrIdx) {
    const u32 idx = static_cast<u32>(functions.size());
    functions.push_back(LlvmFunctionDecl{std::move(name), fnTypeId, isProto, paramAttrIdx, idx});
    return idx;
  }

  // Constants are assigned value IDs after functions once all functions are declared,
  // or we reserve constant IDs in a second index space and finalize value IDs before
  // emitting FUNCTION_BLOCK! Using a separate constant index table and mapping
  // `constIndex -> globalValId = numFunctions + constIndex` keeps declaration order clean.
  u32 getOrAddConstNull(u32 typeId) {
    const std::string key = "null:" + std::to_string(typeId);
    if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
    const u32 id = static_cast<u32>(constants.size());
    constants.push_back({typeId, LlvmConstNull{}});
    return constCache_[key] = id;
  }

  u32 getOrAddConstUndef(u32 typeId) {
    const std::string key = "undef:" + std::to_string(typeId);
    if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
    const u32 id = static_cast<u32>(constants.size());
    constants.push_back({typeId, LlvmConstUndef{}});
    return constCache_[key] = id;
  }

  u32 getOrAddConstInt(u32 typeId, i64 val) {
    const std::string key = "int:" + std::to_string(typeId) + ":" + std::to_string(val);
    if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
    const u32 id = static_cast<u32>(constants.size());
    constants.push_back({typeId, LlvmConstInt{val}});
    return constCache_[key] = id;
  }

  u32 getOrAddConstFloat(float val) {
    const u32 bits = std::bit_cast<u32>(val);
    const std::string key = "f32:" + std::to_string(bits);
    if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
    const u32 id = static_cast<u32>(constants.size());
    constants.push_back({f32Ty, LlvmConstFloat{bits}});
    return constCache_[key] = id;
  }

  u32 getOrAddConstHalf(float val) {
    const u16 bits = floatToHalfBits(val);
    const std::string key = "f16:" + std::to_string(bits);
    if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
    const u32 id = static_cast<u32>(constants.size());
    constants.push_back({f16Ty, LlvmConstFloat{static_cast<u32>(bits)}});
    return constCache_[key] = id;
  }

  u32 getOrAddConstFloatVec(std::span<const float> elems) {
    const u32 vecTy = getVectorTy(f32Ty, static_cast<u32>(elems.size()));
    std::vector<u32> elemConstIds;
    std::string key = "fv:" + std::to_string(vecTy);
    for (float f : elems) {
      const u32 cid = getOrAddConstFloat(f);
      elemConstIds.push_back(cid);
      key += ":" + std::to_string(cid);
    }
    if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
    const u32 id = static_cast<u32>(constants.size());
    constants.push_back({vecTy, LlvmConstAggregate{std::move(elemConstIds)}});
    return constCache_[key] = id;
  }

  u32 getOrAddConstHalfVec(std::span<const float> elems) {
    const u32 vecTy = getVectorTy(f16Ty, static_cast<u32>(elems.size()));
    std::vector<u32> elemConstIds;
    std::string key = "hv:" + std::to_string(vecTy);
    for (float f : elems) {
      const u32 cid = getOrAddConstHalf(f);
      elemConstIds.push_back(cid);
      key += ":" + std::to_string(cid);
    }
    if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
    const u32 id = static_cast<u32>(constants.size());
    constants.push_back({vecTy, LlvmConstAggregate{std::move(elemConstIds)}});
    return constCache_[key] = id;
  }

  u32 getOrAddConstIntVec(std::span<const i32> elems) {
    const u32 vecTy = getVectorTy(i32Ty, static_cast<u32>(elems.size()));
    std::vector<u32> elemConstIds;
    std::string key = "iv:" + std::to_string(vecTy);
    for (i32 v : elems) {
      const u32 cid = getOrAddConstInt(i32Ty, v);
      elemConstIds.push_back(cid);
      key += ":" + std::to_string(cid);
    }
    if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
    const u32 id = static_cast<u32>(constants.size());
    constants.push_back({vecTy, LlvmConstAggregate{std::move(elemConstIds)}});
    return constCache_[key] = id;
  }

  u32 mdString(std::string s) {
    if (auto it = mdStrCache_.find(s); it != mdStrCache_.end()) return it->second;
    const u32 id = static_cast<u32>(metadata.size());
    metadata.push_back({LlvmMdString{s}});
    return mdStrCache_[std::move(s)] = id;
  }

  u32 mdInt32(u32 v) {
    const u32 cid = getOrAddConstInt(i32Ty, static_cast<i64>(v));
    const u32 id = static_cast<u32>(metadata.size());
    // `valId` here stores constant index; resolved to (numFunctions + cid) at emit.
    metadata.push_back({LlvmMdValue{i32Ty, cid}});
    return id;
  }

  u32 mdFunction(u32 fnIndex) {
    const u32 fnPtrTy = getPointerTy(functions[fnIndex].fnTypeId, 0ull);
    const u32 id = static_cast<u32>(metadata.size());
    // Mark function-value MD with high bit in valId so we resolve cleanly without offset shift.
    metadata.push_back({LlvmMdValue{fnPtrTy, 0x80000000u | fnIndex}});
    return id;
  }

  u32 mdTuple(std::vector<u32> elementMdIds) {
    std::vector<u32> encoded;
    encoded.reserve(elementMdIds.size());
    for (u32 id : elementMdIds) {
      encoded.push_back(id + 1u);
    }
    const u32 id = static_cast<u32>(metadata.size());
    metadata.push_back({LlvmMdNode{std::move(encoded)}});
    return id;
  }

  // Converts a constant index into the unified module value ID.
  u32 constValueId(u32 constIdx) const noexcept {
    return static_cast<u32>(functions.size()) + constIdx;
  }

  // Emits the complete LLVM Bitcode v2 byte stream.
  std::vector<u8> emitBitcode(std::span<const std::vector<LlvmInstrRecord>> functionBodies,
                              u32 entryNumParams) {
    BitstreamWriter w;
    w.emitLlvmMagic();

    // 1. IDENTIFICATION_BLOCK
    w.enterSubblock(kBlockIdentification, 4u);
    w.emitUnabbrevStringRecord(kIdentString, "dxmt9-air-cleanroom");
    {
      const u64 epochOps[] = {0u};
      w.emitUnabbrevRecord(kIdentEpoch, epochOps);
    }
    w.exitBlock();

    // Build string table for v2 module function names.
    std::string strtab;
    std::vector<std::pair<u64, u64>> fnStrSlices(functions.size());
    for (size_t i = 0; i < functions.size(); ++i) {
      const u64 off = strtab.size();
      const u64 len = functions[i].name.size();
      strtab += functions[i].name;
      fnStrSlices[i] = {off, len};
    }

    // 2. MODULE_BLOCK
    w.enterSubblock(kBlockModule, 4u);
    {
      const u64 verOps[] = {2u};
      w.emitUnabbrevRecord(kModuleVersion, verOps);
    }
    w.emitUnabbrevStringRecord(kModuleTriple, "air64-apple-macosx14.0.0");
    w.emitUnabbrevStringRecord(kModuleDataLayout,
                               "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-"
                               "f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-"
                               "v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-"
                               "v1024:1024:1024-n8:16:32");

    // TYPE_BLOCK_ID_NEW
    w.enterSubblock(kBlockTypeNew, 4u);
    {
      const u64 cntOps[] = {types.size()};
      w.emitUnabbrevRecord(kTypeNumEntry, cntOps);
      for (u32 i = 0; i < types.size(); ++i) {
        if (auto it = namedStructTypeNames.find(i); it != namedStructTypeNames.end()) {
          w.emitUnabbrevStringRecord(kTypeStructName, it->second);
        }
        w.emitUnabbrevRecord(types[i].code, types[i].ops);
      }
    }
    w.exitBlock();

    // Function declarations & definitions (`MODULE_CODE_FUNCTION`).
    for (size_t i = 0; i < functions.size(); ++i) {
      const auto& fn = functions[i];
      const u64 ops[] = {
          fnStrSlices[i].first,
          fnStrSlices[i].second,
          fn.fnTypeId,
          0u,  // callingconv = C
          fn.isProto ? 1u : 0u,
          0u,  // linkage = External
          fn.paramAttrIdx,
          0u,  // alignment
          0u,  // section
          0u,  // visibility
          0u,  // gc
          0u,  // unnamed_addr
          0u,  // prologuedata
          0u,  // dllstorageclass
          0u,  // comdat
          0u,  // prefixdata
          0u,  // personalityfn
          0u,  // preemption_specifier = dso_preemptable
      };
      w.emitUnabbrevRecord(kModuleFunction, ops);
    }

    // Module-level CONSTANTS_BLOCK.
    w.enterSubblock(kBlockConstants, 4u);
    u32 curConstType = ~0u;
    for (const auto& c : constants) {
      if (c.typeId != curConstType) {
        const u64 tyOps[] = {c.typeId};
        w.emitUnabbrevRecord(kCstSetType, tyOps);
        curConstType = c.typeId;
      }
      std::visit(Overloaded{
                     [&](const LlvmConstNull&) { w.emitUnabbrevRecord(kCstNull, {}); },
                     [&](const LlvmConstUndef&) { w.emitUnabbrevRecord(kCstUndef, {}); },
                     [&](const LlvmConstInt& ci) {
                       const u64 enc = (ci.val >= 0) ? (static_cast<u64>(ci.val) << 1u)
                                                     : ((static_cast<u64>(-ci.val) << 1u) | 1ull);
                       const u64 intOps[] = {enc};
                       w.emitUnabbrevRecord(kCstInteger, intOps);
                     },
                     [&](const LlvmConstFloat& cf) {
                       const u64 fpOps[] = {cf.bits};
                       w.emitUnabbrevRecord(kCstFloat, fpOps);
                     },
                     [&](const LlvmConstAggregate& ca) {
                       std::vector<u64> elemOps;
                       elemOps.reserve(ca.elems.size());
                       for (u32 cid : ca.elems) {
                         elemOps.push_back(constValueId(cid));
                       }
                       w.emitUnabbrevRecord(kCstAggregate, elemOps);
                     },
                 },
                 c.payload);
    }
    w.exitBlock();

    // FUNCTION_BLOCK for the entry function.
    w.enterSubblock(kBlockFunction, 5u);
    {
      const u64 declOps[] = {functionBodies.size()};
      w.emitUnabbrevRecord(kFuncDeclareBlocks, declOps);
    }
    u32 nextValId = static_cast<u32>(functions.size() + constants.size()) + entryNumParams;
    for (const auto& bbInsts : functionBodies) {
      for (const auto& inst : bbInsts) {
        if (inst.isPhi) {
          // Format: [typeId, (val_rel_signed, bbIdx)...]
          std::vector<u64> phiOps;
          phiOps.push_back(inst.phiTypeId);
          for (const auto& [absVal, bbIdx] : inst.phiEdges) {
            const i64 rel = static_cast<i64>(nextValId) - static_cast<i64>(absVal);
            const u64 zz = (rel >= 0) ? (static_cast<u64>(rel) << 1u)
                                      : ((static_cast<u64>(-rel) << 1u) | 1ull);
            phiOps.push_back(zz);
            phiOps.push_back(bbIdx);
          }
          w.emitUnabbrevRecord(kFuncInstPhi, phiOps);
        } else {
          std::vector<u64> ops = inst.rawOps;
          for (size_t k = 0; k < ops.size(); ++k) {
            if (k < inst.isRelValOp.size() && inst.isRelValOp[k]) {
              const u32 absVal = static_cast<u32>(ops[k]);
              ops[k] = static_cast<u64>(nextValId - absVal);
            }
          }
          w.emitUnabbrevRecord(inst.code, ops);
        }
        if (inst.producesValue) {
          ++nextValId;
        }
      }
    }
    w.exitBlock();

    // METADATA_BLOCK (named AIR metadata).
    w.enterSubblock(kBlockMetadata, 5u);
    for (const auto& md : metadata) {
      std::visit(Overloaded{
                     [&](const LlvmMdString& ms) { w.emitUnabbrevStringRecord(kMdStringOld, ms.str); },
                     [&](const LlvmMdValue& mv) {
                       const u32 absVal = (mv.valId & 0x80000000u) != 0u
                                              ? (mv.valId & 0x7fffffffu)
                                              : constValueId(mv.valId);
                       const u64 vOps[] = {mv.typeId, absVal};
                       w.emitUnabbrevRecord(kMdValue, vOps);
                     },
                     [&](const LlvmMdNode& mn) {
                       std::vector<u64> nOps;
                       nOps.reserve(mn.ops.size());
                       for (u32 op : mn.ops)
                         nOps.push_back(op);
                       w.emitUnabbrevRecord(kMdNode, nOps);
                     },
                 },
                 md.payload);
    }
    for (const auto& [name, mdIds] : namedMetadata) {
      w.emitUnabbrevStringRecord(kMdName, name);
      std::vector<u64> nOps;
      nOps.reserve(mdIds.size());
      for (u32 id : mdIds)
        nOps.push_back(id);
      w.emitUnabbrevRecord(kMdNamedNode, nOps);
    }
    w.exitBlock();

    w.exitBlock();  // MODULE_BLOCK

    // 3. STRTAB_BLOCK (top-level, after MODULE_BLOCK).
    w.enterSubblock(kBlockStrtab, 4u);
    {
      const BitstreamWriter::AbbrevOp abbrevOps[] = {
          {true, kStrtabBlob, 0u, 0u},
          {false, 0u, 5u, 0u},  // Blob
      };
      const u32 blobAbbrevId = w.defineAbbrev(abbrevOps);
      const auto* raw = reinterpret_cast<const u8*>(strtab.data());
      w.emitBlobRecord(blobAbbrevId, std::span<const u8>(raw, strtab.size()));
    }
    w.exitBlock();

    return w.finish();
  }

private:
  std::unordered_map<std::string, u32> constCache_;
  std::unordered_map<std::string, u32> mdStrCache_;
};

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

AirEmitResult emitSsaIrToMetallib(const IrModule& inputMod, const AirEmitOptions& opts) {
  AirEmitOutput output;
  const auto vr = verifyIr(inputMod);
  if (!vr) {
    return std::unexpected("SSA IR verification failed: " + vr.error().message);
  }
  const IrModule mod = expandConditionalDiscards(inputMod);

  const bool isVs = (mod.stage == D3DShaderStage::Vertex);
  const std::string entryName =
      !opts.entryName.empty()
          ? opts.entryName
          : (opts.abiMode == AirAbiMode::RuntimeDirect ? (isVs ? "dxmt9_vs" : "dxmt9_fs")
                                                       : (isVs ? "vertexMain" : "fragmentMain"));
  output.entryName = entryName;

  AirLlvmBuilder b;
  const u32 f16x2Ty = b.getVectorTy(b.f16Ty, 2u);
  const u32 f16x3Ty = b.getVectorTy(b.f16Ty, 3u);
  const u32 f16x4Ty = b.getVectorTy(b.f16Ty, 4u);
  const u32 f32x2Ty = b.getVectorTy(b.f32Ty, 2u);
  const u32 f32x3Ty = b.getVectorTy(b.f32Ty, 3u);
  const u32 f32x4Ty = b.getVectorTy(b.f32Ty, 4u);
  const u32 i32x2Ty = b.getVectorTy(b.i32Ty, 2u);
  const u32 i32x3Ty = b.getVectorTy(b.i32Ty, 3u);
  const u32 i32x4Ty = b.getVectorTy(b.i32Ty, 4u);
  const u32 boolx4Ty = b.getVectorTy(b.i1Ty, 4u);
  const u32 f32x4ConstPtrTy = b.getPointerTy(f32x4Ty, kAddrSpaceConstant);
  const u32 sampleResultTy = b.getStructTy(std::array<u32, 2>{f32x4Ty, b.i8Ty}, false);
  const u32 halfSampleResultTy = b.getStructTy(std::array<u32, 2>{f16x4Ty, b.i8Ty}, false);
  const u32 depthSampleResultTy = b.getStructTy(std::array<u32, 2>{b.f32Ty, b.i8Ty}, false);
  const u32 samplerStructTy = b.getOpaqueStructTy("struct._sampler_t");
  const u32 samplerPtrTy = b.getPointerTy(samplerStructTy, kAddrSpaceConstant);
  const u32 tex2dStructTy = b.getOpaqueStructTy("struct._texture_2d_t");
  const u32 tex2dPtrTy = b.getPointerTy(tex2dStructTy, kAddrSpaceDevice);
  const u32 depth2dStructTy = b.getOpaqueStructTy("struct._depth_2d_t");
  const u32 depth2dPtrTy = b.getPointerTy(depth2dStructTy, kAddrSpaceDevice);
  const u32 tex3dStructTy = b.getOpaqueStructTy("struct._texture_3d_t");
  const u32 tex3dPtrTy = b.getPointerTy(tex3dStructTy, kAddrSpaceDevice);
  const u32 texCubeStructTy = b.getOpaqueStructTy("struct._texture_cube_t");
  const u32 texCubePtrTy = b.getPointerTy(texCubeStructTy, kAddrSpaceDevice);

  const u32 sampledDepthMask =
      mod.abiContract.has_value() ? mod.abiContract->sampledDepthUsedMask : 0u;
  const u32 shadowCompareMask =
      mod.abiContract.has_value() ? mod.abiContract->shadowCompareUsedMask : 0u;
  const u32 halfSampleMask =
      mod.abiContract.has_value() ? mod.abiContract->halfSampleSafeMask : 0u;
  u32 fetch4UsedMask = mod.abiContract.has_value() ? mod.abiContract->fetch4SamplerMask : 0u;
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
      if (st->kind == SampleKind::Fetch4 && st->sampler.id < mod.samplers.size()) {
        const u32 sIdx = mod.samplers[st->sampler.id].index;
        if (sIdx < 16u) fetch4UsedMask |= (1u << sIdx);
      }
    }
  }
  auto isDepthSampler = [&](const SamplerDecl& sd) -> bool {
    return !isVs && sd.textureType == core::TextureType::TwoD && sd.index < 16u &&
           ((sampledDepthMask & (1u << sd.index)) != 0u);
  };
  auto isShadowCompareSampler = [&](const SamplerDecl& sd) -> bool {
    return !isVs && sd.textureType == core::TextureType::TwoD && sd.index < 16u &&
           ((shadowCompareMask & (1u << sd.index)) != 0u);
  };
  auto isHalfSampler = [&](const SamplerDecl& sd) -> bool {
    return !isVs && sd.index < 16u && !isDepthSampler(sd) &&
           ((fetch4UsedMask & (1u << sd.index)) == 0u) &&
           ((halfSampleMask & (1u << sd.index)) != 0u);
  };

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
  auto airTexSuffix = [&](core::TextureType tt, bool isDepth = false) -> const char* {
    if (isDepth) return "depth_2d";
    switch (tt) {
      case core::TextureType::Cube:
        return "texture_cube";
      case core::TextureType::Volume:
        return "texture_3d";
      case core::TextureType::TwoD:
      case core::TextureType::Array2D:
      default:
        return "texture_2d";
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
  std::vector<u32> scratchArrayTys(mod.scratches.size(), kInvalidId);
  for (size_t s = 0; s < mod.scratches.size(); ++s) {
    if (mod.scratches[s].count == 0u) {
      return std::unexpected(std::string("zero-sized scratch array in SSA IR"));
    }
    scratchArrayTys[s] = b.getArrayTy(f32x4Ty, mod.scratches[s].count);
    (void)b.getPointerTy(scratchArrayTys[s], 0ull);
  }
  if (!mod.scratches.empty()) {
    (void)b.getPointerTy(f32x4Ty, 0ull);
  }

  auto llvmTypeForIr = [&](ValueType t) -> u32 {
    switch (t.scalar) {
      case ScalarType::Void:
        return b.voidTy;
      case ScalarType::Bool:
        return b.getVectorTy(b.i1Ty, t.lanes);
      case ScalarType::Int32:
      case ScalarType::UInt32:
        return b.getVectorTy(b.i32Ty, t.lanes);
      case ScalarType::Float16:
        return b.getVectorTy(b.f16Ty, t.lanes);
      case ScalarType::Float32:
        return b.getVectorTy(b.f32Ty, t.lanes);
    }
    return b.f32Ty;
  };

  if (mod.abiContract.has_value()) {
    const auto& abi = *mod.abiContract;
    if (abi.useFunctionConstants) {
      return std::unexpected(std::string("function_constant not enabled in AIR emitter"));
    }
    if (abi.forceFullscreenVertex || abi.forceFragmentColor || abi.fragmentDebugMode != 0u ||
        abi.sanitizeNonFinite) {
      return std::unexpected(std::string("shader debug override uses MSL emitter"));
    }
  }

  const bool isRawBufferPull =
      isVs && mod.abiContract.has_value() &&
      mod.abiContract->vertexFetchMode == VertexFetchMode::RawBufferPull;
  const u32 i8DevPtrTy = isRawBufferPull ? b.getPointerTy(b.i8Ty, kAddrSpaceDevice) : kInvalidId;
  const u32 i16DevPtrTy = isRawBufferPull ? b.getPointerTy(b.i16Ty, kAddrSpaceDevice) : kInvalidId;
  const u32 i32DevPtrTy = isRawBufferPull ? b.getPointerTy(b.i32Ty, kAddrSpaceDevice) : kInvalidId;
  const u32 f16DevPtrTy = isRawBufferPull ? b.getPointerTy(b.f16Ty, kAddrSpaceDevice) : kInvalidId;
  const u32 f32DevPtrTy = isRawBufferPull ? b.getPointerTy(b.f32Ty, kAddrSpaceDevice) : kInvalidId;

  auto fusedTileSlotForSampler = [&](u32 samplerStage) -> std::optional<u8> {
    if (!isVs && mod.abiContract.has_value()) {
      const i32 idx = mod.abiContract->findFusedTileInputIndex(samplerStage);
      if (idx >= 0) {
        return mod.abiContract->fusedTileLogicalSlots[static_cast<size_t>(idx)];
      }
    }
    return std::nullopt;
  };

  const bool useDirectBanks =
      mod.abiContract.has_value() && ((isVs && mod.abiContract->usesVsBankedFloat) ||
                                      (!isVs && mod.abiContract->usesPsBankedFloat));
  const bool useCompactInt = mod.abiContract.has_value() && mod.abiContract->usesCompactIntConsts;
  const u32 bankCount = isVs ? uniform::kVsDirectBankCount : uniform::kPsConstBankCount;
  const u32 bankBaseSlot =
      isVs ? uniform::kVsConstBankDirectBaseSlot : uniform::kPsConstBankDirectBaseSlot;
  const u32 maxConstIdx = isVs ? (core::kMaxVertexConstants - 1u) : (core::kMaxPixelConstants - 1u);

  bool usesConsts = false;
  u32 activeBankMask = 0u;
  bool hasDynamicBankLoad = false;
  bool usesProgVsFixup = false;
  bool usesFfpPsConsts = false;
  bool usesSamplerLodBias = false;
  bool usesDrawVolatile = isRawBufferPull;
  bool usesFsVolatile = false;
  bool hasRawClampLoad = false;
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
          return std::unexpected(std::string("unsupported RuntimeUniformSource in AIR emitter"));
      }
    } else if (std::holds_alternative<LoadFunctionConstant>(inst.payload)) {
      return std::unexpected(std::string("LoadFunctionConstant not enabled in AIR emitter"));
    } else if (const auto* lvs = std::get_if<LoadVertexStream>(&inst.payload)) {
      if (!isRawBufferPull || lvs->stream >= 16u) {
        return std::unexpected(std::string("invalid LoadVertexStream in AIR emitter"));
      }
      if (lvs->d3dType == 9u || lvs->d3dType == 10u || lvs->d3dType == 14u) {
        hasRawClampLoad = true;
      }
    }
  }

  // Build entry function signature:
  //   Params: [inputs..., optional constant float4* buffer(0/3)]
  //   Return: packed struct of outputs (with guaranteed Position for VS or Color0 for PS)
  std::vector<u32> paramTypes;
  std::vector<u32> inputParamIndices(mod.inputs.size(), kInvalidId);
  bool hasFragPosInput = false;
  u32 fragPosParamIndex = kInvalidId;
  std::vector<MetallibVertexAttribute> mtlbAttrs;
  const bool useRuntimeSlots =
      (opts.abiMode == AirAbiMode::RuntimeDirect || mod.abiContract.has_value());

  auto stageInD3dTypeForInput = [&](const InputDecl& in) -> std::optional<u8> {
    if (isVs && mod.abiContract && mod.abiContract->vertexFetchMode == VertexFetchMode::StageIn &&
        in.registerIndex < mod.abiContract->vertexInputs.size() &&
        mod.abiContract->vertexInputs[in.registerIndex].valid) {
      return mod.abiContract->vertexInputs[in.registerIndex].d3dType;
    }
    return std::nullopt;
  };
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
  auto stageInMetallibDataType = [&](std::optional<u8> d3dType) -> u8 {
    if (!d3dType) return 0x06u;
    switch (*d3dType) {
      case 5u:
        return 36u;  // MTLDataTypeUInt4
      case 6u:
        return 30u;  // MTLDataTypeInt2
      case 7u:
        return 32u;  // MTLDataTypeInt4
      case 13u:
        return 33u;  // MTLDataTypeUInt
      case 15u:
        return 17u;  // MTLDataTypeHalf2
      case 16u:
        return 19u;  // MTLDataTypeHalf4
      default:
        return 0x06u;  // MTLDataTypeFloat4
    }
  };
  auto stageInArgTypeName = [&](std::optional<u8> d3dType) -> const char* {
    if (!d3dType) return "float4";
    switch (*d3dType) {
      case 5u:
        return "uint4";
      case 6u:
        return "int2";
      case 7u:
        return "int4";
      case 13u:
        return "uint";
      case 15u:
        return "half2";
      case 16u:
        return "half4";
      default:
        return "float4";
    }
  };

  enum class PsInputBindingKind : u8 {
    StageInDirect,
    VPos,
    VFace,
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
  auto resolvePsInput = [&](const InputDecl& in) -> PsInputResolution {
    if (isVs) return {PsInputBindingKind::StageInDirect, in.locationIndex};
    if (in.semantic == InputSemantic::VPos) return {PsInputBindingKind::VPos, 0u};
    if (in.semantic == InputSemantic::VFace) return {PsInputBindingKind::VFace, 0u};
    if (!mod.abiContract.has_value()) {
      if (useRuntimeSlots && in.semantic == InputSemantic::Fog) {
        return {PsInputBindingKind::LocnScalarF32, in.locationIndex};
      }
      return {PsInputBindingKind::StageInDirect, in.locationIndex};
    }
    const auto& layout = mod.abiContract->vsOutLayout;
    switch (in.semantic) {
      case InputSemantic::Fog:
        return layout.fogFactor ? PsInputResolution{PsInputBindingKind::LocnScalarF32, 10u}
                                : PsInputResolution{PsInputBindingKind::ConstOne, 0u};
      case InputSemantic::PointSize:
        return layout.pointSize ? PsInputResolution{PsInputBindingKind::LocnScalarF32, 11u}
                                : PsInputResolution{PsInputBindingKind::ConstOne, 0u};
      case InputSemantic::Texcoord: {
        const u32 tcIdx = mod.major >= 3u ? in.usageIndex : in.registerIndex;
        if (tcIdx < core::kMaxTextureStages && (layout.texcoordMask & (1u << tcIdx)) != 0u) {
          return {PsInputBindingKind::LocnFloat4, 2u + tcIdx};
        }
        return {PsInputBindingKind::ConstTexDefault, 0u};
      }
      case InputSemantic::Color: {
        if (mod.major >= 3u) {
          if (in.usageIndex == 0u) {
            return layout.color ? PsInputResolution{PsInputBindingKind::LocnFloat4, 0u}
                                : PsInputResolution{PsInputBindingKind::ConstOne, 0u};
          }
          if (in.usageIndex == 1u) {
            return layout.secondaryColor ? PsInputResolution{PsInputBindingKind::LocnFloat4, 1u}
                                         : PsInputResolution{PsInputBindingKind::ConstZero, 0u};
          }
          return {PsInputBindingKind::ConstZero, 0u};
        }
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
        if (in.registerIndex < core::kMaxTextureStages &&
            (layout.texcoordMask & (1u << in.registerIndex)) != 0u) {
          return {PsInputBindingKind::LocnFloat4, 2u + in.registerIndex};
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
  std::vector<PsInputResolution> inputResolutions(mod.inputs.size());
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
          inputOwnsParam[i] = true;
        }
        inputParamIndices[i] = fragPosParamIndex;
      } else if (res.kind == PsInputBindingKind::VFace) {
        inputParamIndices[i] = static_cast<u32>(paramTypes.size());
        paramTypes.push_back(b.i1Ty);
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
          paramTypes.push_back(res.kind == PsInputBindingKind::LocnScalarF32 ? b.f32Ty : f32x4Ty);
        }
      } else {
        inputParamIndices[i] = static_cast<u32>(paramTypes.size());
        paramTypes.push_back(llvmTypeForIr(in.type));
        inputOwnsParam[i] = true;
      }
    } else {
      const bool stageInContract = mod.abiContract.has_value() &&
                                   mod.abiContract->vertexFetchMode == VertexFetchMode::StageIn;
      const bool hasStageInBinding =
          !stageInContract ||
          (in.registerIndex < mod.abiContract->vertexInputs.size() &&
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
  std::array<u32, 8> tileColorParamIndices{};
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
        }
      }
    }
  }

  // RawBufferPull vertex stream buffers + vertex_id / instance_id.
  std::array<u32, 16> rawStreamParamIndices{};
  rawStreamParamIndices.fill(kInvalidId);
  u32 vertexIdParamIndex = kInvalidId;
  u32 instanceIdParamIndex = kInvalidId;
  if (isRawBufferPull) {
    const auto& abi = *mod.abiContract;
    for (u32 s = 0u; s < 16u; ++s) {
      if ((abi.vertexStreamMask & (1u << s)) != 0u) {
        rawStreamParamIndices[s] = static_cast<u32>(paramTypes.size());
        paramTypes.push_back(i8DevPtrTy);
      }
    }
    vertexIdParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(b.i32Ty);
    if ((abi.vertexStreamMask & ~1u) != 0u) {
      instanceIdParamIndex = static_cast<u32>(paramTypes.size());
      paramTypes.push_back(b.i32Ty);
    }
  }

  u32 constPtrParamIndex = kInvalidId;
  if (usesConsts) {
    constPtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
  }
  std::array<u32, uniform::kVsDirectBankCount> bankParamIndices{};
  bankParamIndices.fill(kInvalidId);
  for (u32 bi = 0u; bi < bankCount; ++bi) {
    if ((activeBankMask & (1u << bi)) != 0u) {
      bankParamIndices[bi] = static_cast<u32>(paramTypes.size());
      paramTypes.push_back(f32x4ConstPtrTy);
    }
  }
  u32 progVsFixupPtrParamIndex = kInvalidId;
  if (usesProgVsFixup) {
    progVsFixupPtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
  }
  u32 ffpPsPtrParamIndex = kInvalidId;
  if (usesFfpPsConsts) {
    ffpPsPtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
  }
  u32 lodBiasPtrParamIndex = kInvalidId;
  if (usesSamplerLodBias) {
    lodBiasPtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
  }
  u32 drawVolatilePtrParamIndex = kInvalidId;
  if (usesDrawVolatile) {
    drawVolatilePtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
  }
  u32 fsVolatilePtrParamIndex = kInvalidId;
  if (usesFsVolatile) {
    fsVolatilePtrParamIndex = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(f32x4ConstPtrTy);
  }

  std::vector<u32> texParamIndices(mod.samplers.size(), kInvalidId);
  std::vector<u32> smpParamIndices(mod.samplers.size(), kInvalidId);
  for (size_t s = 0; s < mod.samplers.size(); ++s) {
    if (fusedTileSlotForSampler(mod.samplers[s].index).has_value()) {
      continue;
    }
    texParamIndices[s] = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(
        llvmTexPtrTy(mod.samplers[s].textureType, isDepthSampler(mod.samplers[s])));
    smpParamIndices[s] = static_cast<u32>(paramTypes.size());
    paramTypes.push_back(samplerPtrTy);
  }

  std::vector<u32> outFieldTypes;
  std::vector<u32> outFieldIndex(mod.outputs.size(), kInvalidId);
  bool vsHasPosOut = false;
  for (size_t i = 0; i < mod.outputs.size(); ++i) {
    outFieldIndex[i] = static_cast<u32>(outFieldTypes.size());
    outFieldTypes.push_back(llvmTypeForIr(mod.outputs[i].type));
    if (isVs && mod.outputs[i].semantic == OutputSemantic::Position) {
      vsHasPosOut = true;
    }
  }
  u32 extraVsPosField = kInvalidId;
  if (isVs && !vsHasPosOut) {
    extraVsPosField = static_cast<u32>(outFieldTypes.size());
    outFieldTypes.push_back(f32x4Ty);
  }
  u32 extraFsColorField = kInvalidId;
  if (!isVs && outFieldTypes.empty()) {
    extraFsColorField = static_cast<u32>(outFieldTypes.size());
    outFieldTypes.push_back(f32x4Ty);
  }

  const u32 outStructTy = b.getStructTy(outFieldTypes, true);
  const u32 entryFnTy = b.getFunctionTy(outStructTy, paramTypes);
  const u32 entryFnIdx = b.addFunction(entryName, entryFnTy, /*isProto=*/false, 0u);

  // Intrinsic helper declarations (declared lazily only when needed).
  std::unordered_map<std::string, u32> intrinsicFnIndices;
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

  // Target 2B: Compute sound FP16 (`half`) SSA value mask for fragment shaders
  // from `ir::inferPrecision` + `halfSampleSafeMask`, keeping CFG Phis, scratch
  // arrays, transcendentals, and comparisons in exact FP32.
  const auto precPlan = ir::inferPrecision(mod, !isVs && opts.fastMath);
  std::vector<bool> isHalfVal(mod.instructions.size(), false);
  if (!isVs && opts.fastMath) {
    auto isHalfEligibleOp = [&](const IrInstruction& inst) -> bool {
      if (inst.dead || inst.type.scalar != ScalarType::Float32) return false;
      if (inst.type.lanes < 1u || inst.type.lanes > 4u) return false;
      const u32 idx = inst.result.id;
      if (idx >= precPlan.valuePrecision.size() ||
          precPlan.valuePrecision[idx] != Precision::Half) {
        return false;
      }
      return std::visit(
          Overloaded{
              [&](const ConstFloat&) { return true; },
              [&](const ConstFloat4&) { return true; },
              [&](const UnaryOp& u) {
                return u.op == UnaryKind::Neg || u.op == UnaryKind::Abs ||
                       u.op == UnaryKind::Saturate;
              },
              [&](const BinaryOp& bin) {
                return bin.op == BinaryKind::Add || bin.op == BinaryKind::Sub ||
                       bin.op == BinaryKind::Mul || bin.op == BinaryKind::Min ||
                       bin.op == BinaryKind::Max || bin.op == BinaryKind::Dp2 ||
                       bin.op == BinaryKind::Dp3 || bin.op == BinaryKind::Dp4;
              },
              [&](const TernaryOp& t) {
                return t.op == TernaryKind::Mad || t.op == TernaryKind::Lrp;
              },
              [&](const WriteMaskMerge&) { return true; },
              [&](const SampleTex& st) {
                if (st.sampler.id >= mod.samplers.size()) return false;
                const auto& sd = mod.samplers[st.sampler.id];
                return !fusedTileSlotForSampler(sd.index).has_value() &&
                       st.kind != SampleKind::Fetch4 && isHalfSampler(sd);
              },
              [&](const auto&) { return false; },
          },
          inst.payload);
    };
    for (u32 i = 0; i < mod.instructions.size(); ++i) {
      if (isHalfEligibleOp(mod.instructions[i])) {
        isHalfVal[i] = true;
      }
    }
    // Propagate half through Swizzle / ExtractLane when source is already half.
    for (int pass = 0; pass < 3; ++pass) {
      for (u32 i = 0; i < mod.instructions.size(); ++i) {
        const auto& inst = mod.instructions[i];
        if (inst.dead || isHalfVal[i] || inst.type.scalar != ScalarType::Float32) continue;
        if (precPlan.valuePrecision[i] != Precision::Half) continue;
        if (const auto* swz = std::get_if<Swizzle>(&inst.payload)) {
          if (mod.instructions[swz->src.id].type.scalar == ScalarType::Float16 ||
              isHalfVal[swz->src.id]) {
            isHalfVal[i] = true;
          }
        } else if (const auto* ex = std::get_if<ExtractLane>(&inst.payload)) {
          if (mod.instructions[ex->src.id].type.scalar == ScalarType::Float16 ||
              isHalfVal[ex->src.id]) {
            isHalfVal[i] = true;
          }
        }
      }
    }
    // Scrub any value feeding a CFG Phi so Phi incoming types always match `llvmTypeForIr(phi.type)`.
    for (const auto& inst : mod.instructions) {
      if (inst.dead) continue;
      if (const auto* phi = std::get_if<Phi>(&inst.payload)) {
        for (const auto& [predBb, inVal] : phi->incoming) {
          (void)predBb;
          if (inVal.valid() && inVal.id < isHalfVal.size()) {
            isHalfVal[inVal.id] = false;
          }
        }
      }
    }
    // Re-validate Swizzle / ExtractLane if their source was scrubbed above.
    for (int pass = 0; pass < 3; ++pass) {
      for (u32 i = 0; i < mod.instructions.size(); ++i) {
        if (!isHalfVal[i]) continue;
        const auto& inst = mod.instructions[i];
        if (const auto* swz = std::get_if<Swizzle>(&inst.payload)) {
          if (mod.instructions[swz->src.id].type.scalar != ScalarType::Float16 &&
              !isHalfVal[swz->src.id]) {
            isHalfVal[i] = false;
          }
        } else if (const auto* ex = std::get_if<ExtractLane>(&inst.payload)) {
          if (mod.instructions[ex->src.id].type.scalar != ScalarType::Float16 &&
              !isHalfVal[ex->src.id]) {
            isHalfVal[i] = false;
          }
        }
      }
    }
  }
  auto isValHalf = [&](u32 id) -> bool {
    return mod.instructions[id].type.scalar == ScalarType::Float16 || isHalfVal[id];
  };
  auto actualLlvmTypeForInst = [&](u32 id) -> u32 {
    const auto& inst = mod.instructions[id];
    if (isHalfVal[id]) {
      return b.getVectorTy(b.f16Ty, inst.type.lanes);
    }
    return llvmTypeForIr(inst.type);
  };
  auto actualFloatSuffixForInst = [&](u32 id) -> std::string {
    const auto& inst = mod.instructions[id];
    const char* sc = isValHalf(id) ? "f16" : "f32";
    return (inst.type.lanes > 1u) ? (".v" + std::to_string(inst.type.lanes) + sc)
                                  : (std::string(".") + sc);
  };

  // Pre-scan IR instructions so every required intrinsic declaration is added
  // to `b.functions` BEFORE constants and metadata value IDs are finalized!
  for (u32 instIdx = 0; instIdx < mod.instructions.size(); ++instIdx) {
    const auto& inst = mod.instructions[instIdx];
    if (inst.dead) continue;
    const bool instHalf = isValHalf(instIdx);
    const u32 irTy = actualLlvmTypeForInst(instIdx);
    const std::string suffix = actualFloatSuffixForInst(instIdx);
    std::visit(
        Overloaded{
            [&](const UnaryOp& u) {
              switch (u.op) {
                case UnaryKind::Abs:
                  getOrDeclareIntrinsic("air.fabs" + suffix, irTy, {irTy});
                  break;
                case UnaryKind::Rsq:
                  getOrDeclareIntrinsic("air.fast_rsqrt" + suffix, irTy, {irTy});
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
                  getOrDeclareIntrinsic("air.fast_rint" + suffix, irTy, {irTy});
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
                  const std::string srcSuffix = srcLanes == 1u ? ".f32" : ".v4f32";
                  getOrDeclareIntrinsic("air.fast_rint" + srcSuffix, srcF32Ty, {srcF32Ty});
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
                  if (const auto* rhsInst = mod.getInst(bin.rhs)) {
                    if (const auto* cf = std::get_if<ConstFloat>(&rhsInst->payload)) {
                      rhsIsHalf = (cf->value == 0.5f);
                    } else if (const auto* cf4 = std::get_if<ConstFloat4>(&rhsInst->payload)) {
                      rhsIsHalf = (cf4->value[0] == 0.5f && cf4->value[1] == 0.5f &&
                                   cf4->value[2] == 0.5f && cf4->value[3] == 0.5f);
                    }
                  }
                  if (rhsIsHalf) {
                    getOrDeclareIntrinsic("air.fabs" + suffix, irTy, {irTy});
                    getOrDeclareIntrinsic("air.fast_sqrt" + suffix, irTy, {irTy});
                  } else {
                    getOrDeclareIntrinsic("air.fast_log2" + suffix, irTy, {irTy});
                    getOrDeclareIntrinsic("air.fast_exp2" + suffix, irTy, {irTy});
                  }
                  break;
                }
                case BinaryKind::Dp2: {
                  const u32 scTy = instHalf ? b.f16Ty : b.f32Ty;
                  const u32 v2Ty = b.getVectorTy(scTy, 2u);
                  getOrDeclareIntrinsic(instHalf ? "air.dot.v2f16" : "air.dot.v2f32", scTy,
                                        {v2Ty, v2Ty});
                  break;
                }
                case BinaryKind::Dp3: {
                  const u32 scTy = instHalf ? b.f16Ty : b.f32Ty;
                  const u32 v3Ty = b.getVectorTy(scTy, 3u);
                  getOrDeclareIntrinsic(instHalf ? "air.dot.v3f16" : "air.dot.v3f32", scTy,
                                        {v3Ty, v3Ty});
                  break;
                }
                case BinaryKind::Dp4: {
                  const u32 scTy = instHalf ? b.f16Ty : b.f32Ty;
                  const u32 v4Ty = instHalf ? f16x4Ty : f32x4Ty;
                  getOrDeclareIntrinsic(instHalf ? "air.dot.v4f16" : "air.dot.v4f32", scTy,
                                        {v4Ty, v4Ty});
                  break;
                }
                default:
                  break;
              }
            },
            [&](const TernaryOp& t) {
              if (t.op == TernaryKind::Mad || t.op == TernaryKind::Lrp) {
                getOrDeclareIntrinsic("air.fma" + suffix, irTy, {irTy, irTy, irTy});
              } else if (t.op == TernaryKind::Dp2Add) {
                const u32 v2Ty = b.getVectorTy(b.f32Ty, 2u);
                getOrDeclareIntrinsic("air.dot.v2f32", b.f32Ty, {v2Ty, v2Ty});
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
                getOrDeclareIntrinsic(
                    "air.sample_compare_depth_2d.f32", depthSampleResultTy,
                    {tPtr, samplerPtrTy, b.i32Ty, f32x2Ty, b.f32Ty, b.i1Ty, i32x2Ty, b.i1Ty,
                     b.f32Ty, b.f32Ty, b.i32Ty});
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
  const u32 cZeroF32 = b.getOrAddConstFloat(0.0f);
  const u32 cOneF32 = b.getOrAddConstFloat(1.0f);
  const u32 cNegOneF32 = b.getOrAddConstFloat(-1.0f);
  const u32 cInv255F32 = b.getOrAddConstFloat(1.0f / 255.0f);
  const u32 cInv32767F32 = b.getOrAddConstFloat(1.0f / 32767.0f);
  const u32 cInv65535F32 = b.getOrAddConstFloat(1.0f / 65535.0f);
  const u32 cInv511F32 = b.getOrAddConstFloat(1.0f / 511.0f);
  const u32 cFsTri0F32x4 =
      b.getOrAddConstFloatVec(std::array<float, 4>{-1.0f, -1.0f, 0.0f, 1.0f});
  const u32 cFsTri1F32x4 =
      b.getOrAddConstFloatVec(std::array<float, 4>{3.0f, -1.0f, 0.0f, 1.0f});
  const u32 cFsTri2F32x4 =
      b.getOrAddConstFloatVec(std::array<float, 4>{-1.0f, 3.0f, 0.0f, 1.0f});
  (void)cNegOneF32;
  (void)cInv255F32;
  (void)cInv32767F32;
  (void)cInv65535F32;
  (void)cInv511F32;
  (void)cFsTri0F32x4;
  (void)cFsTri1F32x4;
  (void)cFsTri2F32x4;
  const u32 cFetch4OfsF32x2 =
      b.getOrAddConstFloatVec(std::array<float, 2>{0.498046875f, 0.498046875f});
  const u32 cLog2EF32 = b.getOrAddConstFloat(1.4426950408889634f);
  const u32 cLog2EF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{
      1.4426950408889634f, 1.4426950408889634f, 1.4426950408889634f, 1.4426950408889634f});
  const u32 cNegZeroF32 = b.getOrAddConstFloat(-0.0f);
  const u32 cNegZeroF16 = b.getOrAddConstHalf(-0.0f);
  const u32 cZeroF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f});
  const u32 cOneF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{1.0f, 1.0f, 1.0f, 1.0f});
  const u32 cNegOneF32x4 =
      b.getOrAddConstFloatVec(std::array<float, 4>{-1.0f, -1.0f, -1.0f, -1.0f});
  const u32 cHalfF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{0.5f, 0.5f, 0.5f, 0.5f});
  const u32 cNegZeroF32x4 =
      b.getOrAddConstFloatVec(std::array<float, 4>{-0.0f, -0.0f, -0.0f, -0.0f});
  const u32 cNegZeroF16x4 =
      b.getOrAddConstHalfVec(std::array<float, 4>{-0.0f, -0.0f, -0.0f, -0.0f});
  const u32 cPosInitF32x4 = b.getOrAddConstFloatVec(std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f});
  const u32 cUndefF32x2 = b.getOrAddConstUndef(f32x2Ty);
  const u32 cUndefF32x4 = b.getOrAddConstUndef(f32x4Ty);
  const u32 cUndefF16x4 = b.getOrAddConstUndef(f16x4Ty);
  const u32 cUndefOutStruct = b.getOrAddConstUndef(outStructTy);
  const u32 cZeroI32 = b.getOrAddConstInt(b.i32Ty, 0);
  const u32 cOneI32 = b.getOrAddConstInt(b.i32Ty, 1);
  const u32 cTwoI32 = b.getOrAddConstInt(b.i32Ty, 2);
  const u32 cThreeI32 = b.getOrAddConstInt(b.i32Ty, 3);
  const u32 cFourI32 = b.getOrAddConstInt(b.i32Ty, 4);
  const u32 cSixI32 = b.getOrAddConstInt(b.i32Ty, 6);
  const u32 cEightI32 = b.getOrAddConstInt(b.i32Ty, 8);
  const u32 cTenI32 = b.getOrAddConstInt(b.i32Ty, 10);
  const u32 cTwelveI32 = b.getOrAddConstInt(b.i32Ty, 12);
  const u32 cTwentyI32 = b.getOrAddConstInt(b.i32Ty, 20);
  const u32 cTwentyTwoI32 = b.getOrAddConstInt(b.i32Ty, 22);
  const u32 cMask10I32 = b.getOrAddConstInt(b.i32Ty, 0x3ff);
  (void)cFourI32;
  (void)cSixI32;
  (void)cEightI32;
  (void)cTenI32;
  (void)cTwelveI32;
  (void)cTwentyI32;
  (void)cTwentyTwoI32;
  (void)cMask10I32;
  u32 cDefaultStrideI32 = cZeroI32;
  std::array<u32, 16> cStreamStrideI32{};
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
  const u32 cZeroI32x2 = b.getOrAddConstIntVec(std::array<i32, 2>{0, 0});
  const u32 cZeroI32x3 = b.getOrAddConstIntVec(std::array<i32, 3>{0, 0, 0});
  const u32 cFetch4ZxywI32x4 = b.getOrAddConstIntVec(std::array<i32, 4>{2, 0, 1, 3});
  const u32 cFiveI32 = b.getOrAddConstInt(b.i32Ty, 5);
  const u32 cSevenI32 = b.getOrAddConstInt(b.i32Ty, 7);
  const u32 cThirtyOneI32 = b.getOrAddConstInt(b.i32Ty, 31);
  const u32 cThirtyTwoI32 = b.getOrAddConstInt(b.i32Ty, 32);
  const u32 cMaxConstIdxI32 = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(maxConstIdx));
  std::array<u32, uniform::kVsDirectBankCount> cBankIdxI32{};
  for (u32 bi = 0u; bi < bankCount; ++bi) {
    cBankIdxI32[bi] = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(bi));
  }
  (void)cSevenI32;
  (void)cThirtyTwoI32;
  std::vector<std::pair<u32, u32>> defFloatDynConsts;
  if (hasDynamicBankLoad && !mod.hasRuntimeConstWrites && !mod.defFloats.empty()) {
    for (const auto& [k, v] : mod.defFloats) {
      defFloatDynConsts.push_back(
          {b.getOrAddConstInt(b.i32Ty, static_cast<i64>(k)), b.getOrAddConstFloatVec(v)});
    }
  }
  const u32 cTrueI1 = b.getOrAddConstInt(b.i1Ty, 1);
  const u32 cFalseI1 = b.getOrAddConstInt(b.i1Ty, 0);
  std::vector<u32> scratchMaxIdxConstIdx(mod.scratches.size(), kInvalidId);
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

  auto laneConstI32 = [&](u32 idx) -> u32 {
    return b.getOrAddConstInt(b.i32Ty, static_cast<i64>(idx));
  };

  // Pre-intern all IR scalar/vector constants and shuffle masks so constants
  // block is complete before FUNCTION_BLOCK emission.
  std::vector<u32> irConstToConstIdx(mod.instructions.size(), kInvalidId);
  std::vector<u32> swizzleMaskConstIdx(mod.instructions.size(), kInvalidId);
  std::vector<u32> loadConstIdxConstIdx(mod.instructions.size(), kInvalidId);
  std::vector<u32> writeMaskShuffleConstIdx(mod.instructions.size(), kInvalidId);
  std::map<u32, u32> crsShuffleCache;

  for (u32 i = 0; i < mod.instructions.size(); ++i) {
    const auto& inst = mod.instructions[i];
    if (inst.dead) continue;
    std::visit(
        Overloaded{
            [&](const ConstFloat& x) {
              irConstToConstIdx[i] =
                  isHalfVal[i] ? b.getOrAddConstHalf(x.value) : b.getOrAddConstFloat(x.value);
            },
            [&](const ConstFloat4& x) {
              irConstToConstIdx[i] = isHalfVal[i] ? b.getOrAddConstHalfVec(x.value)
                                                  : b.getOrAddConstFloatVec(x.value);
            },
            [&](const ConstInt& x) { irConstToConstIdx[i] = b.getOrAddConstInt(b.i32Ty, x.value); },
            [&](const ConstUInt& x) {
              irConstToConstIdx[i] = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(x.value));
            },
            [&](const ConstBool& x) { irConstToConstIdx[i] = x.value ? cTrueI1 : cFalseI1; },
            [&](const LoadConstFloat& x) {
              if (!x.relAddr.has_value() && !mod.hasRuntimeConstWrites) {
                if (auto it = mod.defFloats.find(x.index); it != mod.defFloats.end()) {
                  irConstToConstIdx[i] = b.getOrAddConstFloatVec(it->second);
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
                default:
                  f4Idx = 0u;
                  break;
              }
              loadConstIdxConstIdx[i] = b.getOrAddConstInt(b.i32Ty, static_cast<i64>(f4Idx));
            },
            [&](const Swizzle& x) {
              std::vector<i32> lanes;
              for (u8 c = 0; c < x.outLanes; ++c)
                lanes.push_back(static_cast<i32>(x.lanes[c]));
              swizzleMaskConstIdx[i] = b.getOrAddConstIntVec(lanes);
            },
            [&](const WriteMaskMerge& x) {
              std::array<i32, 4> mask{};
              for (u8 c = 0; c < 4u; ++c) {
                mask[c] =
                    ((x.mask & (1u << c)) != 0u) ? static_cast<i32>(4u + c) : static_cast<i32>(c);
              }
              writeMaskShuffleConstIdx[i] = b.getOrAddConstIntVec(mask);
            },
            [&](const BinaryOp& bin) {
              if (bin.op == BinaryKind::Crs) {
                // Pre-create shuffle masks for cross product: (1,2,0) and (2,0,1).
                crsShuffleCache[0] = b.getOrAddConstIntVec(std::array<i32, 3>{1, 2, 0});
                crsShuffleCache[1] = b.getOrAddConstIntVec(std::array<i32, 3>{2, 0, 1});
              } else if (bin.op == BinaryKind::Dp2) {
                crsShuffleCache[2] = b.getOrAddConstIntVec(std::array<i32, 2>{0, 1});
              } else if (bin.op == BinaryKind::Dp3) {
                crsShuffleCache[3] = b.getOrAddConstIntVec(std::array<i32, 3>{0, 1, 2});
              }
            },
            [&](const TernaryOp& t) {
              if (t.op == TernaryKind::Dp2Add) {
                crsShuffleCache[2] = b.getOrAddConstIntVec(std::array<i32, 2>{0, 1});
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
              if (tt == core::TextureType::TwoD || tt == core::TextureType::Array2D) {
                crsShuffleCache[2] = b.getOrAddConstIntVec(std::array<i32, 2>{0, 1});
              } else {
                crsShuffleCache[3] = b.getOrAddConstIntVec(std::array<i32, 3>{0, 1, 2});
              }
            },
            [&](const auto&) {},
        },
        inst.payload);
  }
  const u32 cZeroHalfF32 = b.getOrAddConstFloat(0.5f);
  const u32 cVPosOffsetF32x4 =
      b.getOrAddConstFloatVec(std::array<float, 4>{0.5f, 0.5f, 0.0f, 0.0f});
  std::vector<u32> instUndefConstIdx(mod.instructions.size(), kInvalidId);
  for (u32 i = 0; i < mod.instructions.size(); ++i) {
    const auto& inst = mod.instructions[i];
    if (inst.dead) continue;
    if (const auto* swz = std::get_if<Swizzle>(&inst.payload)) {
      instUndefConstIdx[i] = b.getOrAddConstUndef(
          isHalfVal[i] ? actualLlvmTypeForInst(swz->src.id)
                       : llvmTypeForIr(mod.instructions[swz->src.id].type));
    } else if (std::holds_alternative<ConstructVec>(inst.payload)) {
      instUndefConstIdx[i] = b.getOrAddConstUndef(llvmTypeForIr(inst.type));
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
      } else {
        const bool isScalar = (inputResolutions[i].kind == PsInputBindingKind::LocnScalarF32) ||
                              (inputResolutions[i].kind == PsInputBindingKind::StageInDirect &&
                               in.type.lanes == 1u);
        const u32 locn = inputResolutions[i].locn;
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
        const u32 slot = isVs ? uniform::vsDirectBankMetalSlot(bi) : (bankBaseSlot + bi);
        const u32 maxBytes = isVs ? static_cast<u32>(uniform::vsDirectBankMaxBytes(bi)) : 512u;
        addBufferInMd(bankParamIndices[bi], slot, maxBytes, "float4", bankName.c_str());
      }
    }
    if (usesProgVsFixup) {
      addBufferInMd(progVsFixupPtrParamIndex, 3u, 128u, "ProgVsFixupConsts", "ffpVs");
    }
    if (usesFfpPsConsts) {
      const u32 ffpPsSlot = (usesConsts && !useRuntimeSlots && !isVs) ? 6u : 3u;
      addBufferInMd(ffpPsPtrParamIndex, ffpPsSlot, 384u, "FfpPsConsts", "ffpPs");
    }
    if (usesSamplerLodBias) {
      addBufferInMd(lodBiasPtrParamIndex, 4u, 32u, "SamplerLodBias", "samplerLodBias");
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
  const u32 numFunctions = static_cast<u32>(b.functions.size());
  const u32 numConstants = static_cast<u32>(b.constants.size());
  const u32 paramBaseValId = numFunctions + numConstants;
  u32 nextInstValId = paramBaseValId + static_cast<u32>(paramTypes.size());

  // Map from IrModule ValueId -> absolute LLVM value ID.
  std::vector<u32> irValToLlvmVal(mod.instructions.size(), kInvalidId);
  // Pre-assign Phi result LLVM value IDs? No — Phis appear at top of each block,
  // and backedges don't exist because only structured IF/ELSE is lowered!
  // Still, what if a Phi is emitted before its incoming? In DAG CFG, predecessors
  // are always earlier blocks, EXCEPT in `blocks` order? Let's emit blocks in RPO
  // or check block ordering: `lowerRange` creates `condBlock < thenEntry < elseEntry < mergeBlock`,
  // so block indices are ALREADY topological!

  std::vector<u32> rpoOrder;
  std::vector<u32> bbToEmitIdx(mod.blocks.size(), kInvalidId);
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

  std::vector<std::vector<LlvmInstrRecord>> fnBlocks(rpoOrder.size());
  struct DeferredPhiRef {
    u32 emitBb = 0u;
    size_t recIdx = 0u;
    u32 irInstIdx = 0u;
  };
  std::vector<DeferredPhiRef> deferredPhis;

  auto emitInstr = [&](u32 bbIdx, u32 code, bool producesVal, std::vector<u64> rawOps,
                       std::vector<bool> relFlags) -> u32 {
    LlvmInstrRecord rec;
    rec.code = code;
    rec.producesValue = producesVal;
    rec.rawOps = std::move(rawOps);
    rec.isRelValOp = std::move(relFlags);
    u32 valId = kInvalidId;
    if (producesVal) {
      valId = nextInstValId++;
      rec.resultValueId = valId;
    }
    fnBlocks[bbIdx].push_back(std::move(rec));
    return valId;
  };

  auto emitCall = [&](u32 bbIdx, u32 fnIdx, bool producesVal,
                      std::initializer_list<u32> argAbsVals) -> u32 {
    std::vector<u64> ops;
    std::vector<bool> rel;
    ops.push_back(0u);  // paramattr = 0
    rel.push_back(false);
    ops.push_back(1u << 15);  // ccinfo = C (0) + ExplicitType (1<<15)
    rel.push_back(false);
    ops.push_back(b.functions[fnIdx].fnTypeId);
    rel.push_back(false);
    ops.push_back(fnIdx);  // function value ID is `fnIdx`
    rel.push_back(true);
    for (u32 a : argAbsVals) {
      ops.push_back(a);
      rel.push_back(true);
    }
    return emitInstr(bbIdx, kFuncInstCall, producesVal, std::move(ops), std::move(rel));
  };

  auto emitBinop = [&](u32 bbIdx, u32 binopCode, u32 lhsAbs, u32 rhsAbs,
                       bool fpFastMath = false) -> u32 {
    if (fpFastMath && opts.fastMath) {
      // LLVM Bitcode v2 fast-math flags (UnsafeAlgebra|NoNaNs|NoInfs|NoSignedZeros|AllowRecip).
      return emitInstr(bbIdx, kFuncInstBinop, true, {lhsAbs, rhsAbs, binopCode, 0x1fu},
                       {true, true, false, false});
    }
    return emitInstr(bbIdx, kFuncInstBinop, true, {lhsAbs, rhsAbs, binopCode}, {true, true, false});
  };

  auto emitFneg = [&](u32 bbIdx, u32 srcAbs, u8 lanes, bool isHalf = false) -> u32 {
    const u32 zeroAbs = b.constValueId(
        isHalf ? (lanes == 1u ? cNegZeroF16 : cNegZeroF16x4)
               : (lanes == 1u ? cNegZeroF32 : cNegZeroF32x4));
    return emitBinop(bbIdx, kBinopSub, zeroAbs, srcAbs, true);
  };

  auto emitSelect = [&](u32 bbIdx, u32 condAbs, u32 trueAbs, u32 falseAbs) -> u32 {
    return emitInstr(bbIdx, kFuncInstVSelect, true, {trueAbs, falseAbs, condAbs},
                     {true, true, true});
  };

  auto emitFcmp = [&](u32 bbIdx, u32 pred, u32 lhsAbs, u32 rhsAbs) -> u32 {
    return emitInstr(bbIdx, kFuncInstCmp2, true, {lhsAbs, rhsAbs, pred}, {true, true, false});
  };
  auto emitIcmp = [&](u32 bbIdx, u32 pred, u32 lhsAbs, u32 rhsAbs) -> u32 {
    return emitInstr(bbIdx, kFuncInstCmp2, true, {lhsAbs, rhsAbs, pred}, {true, true, false});
  };

  auto emitSplatFloat = [&](u32 bbIdx, u32 scalarAbs, u8 lanes, bool isHalf = false) -> u32 {
    if (lanes == 1u) return scalarAbs;
    u32 vec = b.constValueId(isHalf ? cUndefF16x4 : cUndefF32x4);
    for (u8 c = 0; c < lanes; ++c) {
      vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                      {vec, scalarAbs, b.constValueId(laneConstI32(c))}, {true, true, true});
    }
    return vec;
  };

  auto getValAsF32 = [&](u32 bbIdx, u32 id) -> u32 {
    const u32 v = irValToLlvmVal[id];
    if (!mod.instructions[id].type.isFloat() || !isValHalf(id)) return v;
    const u32 dstTy = b.getVectorTy(b.f32Ty, mod.instructions[id].type.lanes);
    return emitInstr(bbIdx, kFuncInstCast, true, {v, dstTy, kCastFpExt}, {true, false, false});
  };
  auto getValAsF16 = [&](u32 bbIdx, u32 id) -> u32 {
    const u32 v = irValToLlvmVal[id];
    if (!mod.instructions[id].type.isFloat() || isValHalf(id)) return v;
    const u32 dstTy = b.getVectorTy(b.f16Ty, mod.instructions[id].type.lanes);
    return emitInstr(bbIdx, kFuncInstCast, true, {v, dstTy, kCastFpTrunc}, {true, false, false});
  };

  auto clampIntRange = [&](u32 bbIdx, u32 valAbs, u32 minAbs, u32 maxAbs) -> u32 {
    const u32 ltMin =
        emitInstr(bbIdx, kFuncInstCmp2, true, {valAbs, minAbs, kIcmpSlt}, {true, true, false});
    const u32 lowClamped = emitSelect(bbIdx, ltMin, minAbs, valAbs);
    const u32 gtMax =
        emitInstr(bbIdx, kFuncInstCmp2, true, {lowClamped, maxAbs, kIcmpSgt}, {true, true, false});
    return emitSelect(bbIdx, gtMax, maxAbs, lowClamped);
  };

  std::vector<u32> scratchAllocaVals(mod.scratches.size(), kInvalidId);
  if (!mod.scratches.empty()) {
    for (size_t s = 0; s < mod.scratches.size(); ++s) {
      const u32 allocaVal = emitInstr(0u, kFuncInstAlloca, true,
                                      {scratchArrayTys[s], b.i32Ty, b.constValueId(cOneI32), 69u},
                                      {false, false, false, false});
      scratchAllocaVals[s] = allocaVal;
      for (u32 j = 0; j < mod.scratches[s].count; ++j) {
        const u32 gep = emitInstr(0u, kFuncInstGep, true,
                                  {1u, scratchArrayTys[s], allocaVal, b.constValueId(cZeroI32),
                                   b.constValueId(laneConstI32(j))},
                                  {false, false, true, true, true});
        (void)emitInstr(0u, kFuncInstStore, false, {gep, b.constValueId(cZeroF32x4), 5u, 0u},
                        {true, true, false, false});
      }
    }
  }

  std::array<u32, 16> rawStreamBaseVals{};
  rawStreamBaseVals.fill(kInvalidId);
  if (isRawBufferPull && !fnBlocks.empty()) {
    const auto& abi = *mod.abiContract;
    const u32 dvPtr = paramBaseValId + drawVolatilePtrParamIndex;
    const u32 dv0Gep = emitInstr(0u, kFuncInstGep, true,
                                 {1u, f32x4Ty, dvPtr, b.constValueId(cZeroI32)},
                                 {false, false, true, true});
    const u32 dv0 = emitInstr(0u, kFuncInstLoad, true, {dv0Gep, f32x4Ty, 5u, 0u},
                              {true, false, false, false});
    auto extractDvI32 = [&](u32 vec, u32 lane) -> u32 {
      const u32 f = emitInstr(0u, kFuncInstExtractElt, true,
                              {vec, b.constValueId(laneConstI32(lane))}, {true, true});
      return emitInstr(0u, kFuncInstCast, true, {f, b.i32Ty, kCastBitcast}, {true, false, false});
    };
    const u32 vBaseIdx = extractDvI32(dv0, 0u);
    const u32 vStreamOff = extractDvI32(dv0, 1u);
    const u32 vStreamStride = extractDvI32(dv0, 2u);
    const u32 hasDynStride = emitIcmp(0u, kIcmpNe, vStreamStride, b.constValueId(cZeroI32));
    const u32 stride0 = emitSelect(0u, hasDynStride, vStreamStride, b.constValueId(cDefaultStrideI32));
    const u32 vidVal = paramBaseValId + vertexIdParamIndex;
    const u32 vIdxSum = emitBinop(0u, kBinopAdd, vidVal, vBaseIdx);
    const u32 vIdxNeg = emitIcmp(0u, kIcmpSlt, vIdxSum, b.constValueId(cZeroI32));
    const u32 vertexIndex = emitSelect(0u, vIdxNeg, b.constValueId(cZeroI32), vIdxSum);
    const u32 vMulStride0 = emitBinop(0u, kBinopMul, vertexIndex, stride0);
    rawStreamBaseVals[0] = emitBinop(0u, kBinopAdd, vStreamOff, vMulStride0);

    std::array<u32, 4> divVecs{};
    divVecs.fill(kInvalidId);
    for (u32 s = 1u; s < 16u; ++s) {
      if ((abi.vertexStreamMask & (1u << s)) == 0u) continue;
      const u32 vecSlot = s >> 2u;
      if (divVecs[vecSlot] == kInvalidId) {
        const u32 gep = emitInstr(0u, kFuncInstGep, true,
                                  {1u, f32x4Ty, dvPtr, b.constValueId(laneConstI32(1u + vecSlot))},
                                  {false, false, true, true});
        divVecs[vecSlot] = emitInstr(0u, kFuncInstLoad, true, {gep, f32x4Ty, 5u, 0u},
                                     {true, false, false, false});
      }
      const u32 divS = extractDvI32(divVecs[vecSlot], s & 3u);
      const u32 hasDiv = emitIcmp(0u, kIcmpNe, divS, b.constValueId(cZeroI32));
      const u32 safeDiv = emitSelect(0u, hasDiv, divS, b.constValueId(cOneI32));
      const u32 iidVal = paramBaseValId + instanceIdParamIndex;
      const u32 instElem = emitBinop(0u, kBinopUDiv, iidVal, safeDiv);
      const u32 elemS = emitSelect(0u, hasDiv, instElem, vertexIndex);
      rawStreamBaseVals[s] = emitBinop(0u, kBinopMul, elemS, b.constValueId(cStreamStrideI32[s]));
    }
  }

  std::vector<u32> fetch4OfsVal(mod.samplers.size(), kInvalidId);
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
      if (st->kind == SampleKind::Fetch4 && st->sampler.id < mod.samplers.size() &&
          texParamIndices[st->sampler.id] != kInvalidId &&
          fetch4OfsVal[st->sampler.id] == kInvalidId) {
        const auto& sd = mod.samplers[st->sampler.id];
        if (sd.textureType == core::TextureType::TwoD) {
          const bool isDepth = isDepthSampler(sd);
          const u32 texArg = paramBaseValId + texParamIndices[st->sampler.id];
          const std::string suffix = isDepth ? "depth_2d" : "texture_2d";
          const u32 wInt = emitCall(0u, intrinsicFnIndices["air.get_width_" + suffix], true,
                                    {texArg, b.constValueId(cZeroI32)});
          const u32 hInt = emitCall(0u, intrinsicFnIndices["air.get_height_" + suffix], true,
                                    {texArg, b.constValueId(cZeroI32)});
          const u32 wFlt = emitInstr(0u, kFuncInstCast, true, {wInt, b.f32Ty, kCastUiToFp},
                                     {true, false, false});
          const u32 hFlt = emitInstr(0u, kFuncInstCast, true, {hInt, b.f32Ty, kCastUiToFp},
                                     {true, false, false});
          u32 szVec = b.constValueId(cUndefF32x2);
          szVec = emitInstr(0u, kFuncInstInsertElt, true, {szVec, wFlt, b.constValueId(cZeroI32)},
                            {true, true, true});
          szVec = emitInstr(0u, kFuncInstInsertElt, true, {szVec, hFlt, b.constValueId(cOneI32)},
                            {true, true, true});
          fetch4OfsVal[st->sampler.id] =
              emitBinop(0u, kBinopFDiv, b.constValueId(cFetch4OfsF32x2), szVec, true);
        }
      }
    }
  }

  for (u32 bbIdx = 0; bbIdx < static_cast<u32>(rpoOrder.size()); ++bbIdx) {
    const auto& bb = mod.blocks[rpoOrder[bbIdx]];
    u32 outAggVal = b.constValueId(cUndefOutStruct);

    for (u32 instIdx : bb.instIndices) {
      const auto& inst = mod.instructions[instIdx];
      if (inst.dead) continue;
      const bool instHalf = isValHalf(instIdx);
      const u32 irTy = actualLlvmTypeForInst(instIdx);
      const std::string suffix = actualFloatSuffixForInst(instIdx);

      std::visit(
          Overloaded{
              [&](const ConstFloat&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstFloat4&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstInt&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstUInt&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstBool&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const LoadInput& x) {
                if (isRawBufferPull) {
                  if (mod.inputs[x.input.id].registerIndex == 0u &&
                      vertexIdParamIndex != kInvalidId) {
                    const u32 vidVal = paramBaseValId + vertexIdParamIndex;
                    const u32 q = emitBinop(bbIdx, kBinopUDiv, vidVal, b.constValueId(cThreeI32));
                    const u32 q3 = emitBinop(bbIdx, kBinopMul, q, b.constValueId(cThreeI32));
                    const u32 rem = emitBinop(bbIdx, kBinopSub, vidVal, q3);
                    const u32 is0 = emitIcmp(bbIdx, kIcmpEq, rem, b.constValueId(cZeroI32));
                    const u32 is1 = emitIcmp(bbIdx, kIcmpEq, rem, b.constValueId(cOneI32));
                    const u32 v12 = emitSelect(bbIdx, is1, b.constValueId(cFsTri1F32x4),
                                               b.constValueId(cFsTri2F32x4));
                    irValToLlvmVal[instIdx] =
                        emitSelect(bbIdx, is0, b.constValueId(cFsTri0F32x4), v12);
                  } else {
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                  }
                  return;
                }
                if (!isVs) {
                  const auto& res = inputResolutions[x.input.id];
                  if (res.kind == PsInputBindingKind::ConstZero) {
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                    return;
                  }
                  if (res.kind == PsInputBindingKind::ConstOne) {
                    irValToLlvmVal[instIdx] = b.constValueId(cOneF32x4);
                    return;
                  }
                  if (res.kind == PsInputBindingKind::ConstTexDefault) {
                    irValToLlvmVal[instIdx] = b.constValueId(cPosInitF32x4);
                    return;
                  }
                  if (inputParamIndices[x.input.id] == kInvalidId) {
                  irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                  return;
                }
                const u32 pVal = paramBaseValId + inputParamIndices[x.input.id];
                  if (res.kind == PsInputBindingKind::VPos) {
                    // VPos in D3D9 is integer center: float4(pos.xy - 0.5, pos.zw).
                    const u32 halfC = b.constValueId(cVPosOffsetF32x4);
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopSub, pVal, halfC);
                  } else if (res.kind == PsInputBindingKind::VFace) {
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, pVal, b.constValueId(cOneF32x4),
                                                         b.constValueId(cNegOneF32x4));
                  } else if (res.kind == PsInputBindingKind::LocnScalarF32 &&
                             mod.inputs[x.input.id].type.lanes == 4u) {
                    irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, pVal, 4u);
                  } else {
                    irValToLlvmVal[instIdx] = pVal;
                  }
                  return;
                }
                if (inputParamIndices[x.input.id] == kInvalidId) {
                  irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                  return;
                }
                const u32 pVal = paramBaseValId + inputParamIndices[x.input.id];
                const auto d3dType = stageInD3dTypeForInput(mod.inputs[x.input.id]);
                if (d3dType && *d3dType == 5u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x4Ty, kCastUiToFp},
                                {true, false, false});
                } else if (d3dType && *d3dType == 7u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x4Ty, kCastSiToFp},
                                {true, false, false});
                } else if (d3dType && *d3dType == 13u) {
                  // UDEC3: unpack 10/10/10 unsigned integer components with w = 1.0.
                  const u32 xInt = emitBinop(bbIdx, kBinopAnd, pVal, b.constValueId(cMask10I32));
                  const u32 ySh = emitBinop(bbIdx, kBinopLshr, pVal, b.constValueId(cTenI32));
                  const u32 yInt = emitBinop(bbIdx, kBinopAnd, ySh, b.constValueId(cMask10I32));
                  const u32 zSh = emitBinop(bbIdx, kBinopLshr, pVal, b.constValueId(cTwentyI32));
                  const u32 zInt = emitBinop(bbIdx, kBinopAnd, zSh, b.constValueId(cMask10I32));
                  const u32 xf = emitInstr(bbIdx, kFuncInstCast, true, {xInt, b.f32Ty, kCastUiToFp},
                                           {true, false, false});
                  const u32 yf = emitInstr(bbIdx, kFuncInstCast, true, {yInt, b.f32Ty, kCastUiToFp},
                                           {true, false, false});
                  const u32 zf = emitInstr(bbIdx, kFuncInstCast, true, {zInt, b.f32Ty, kCastUiToFp},
                                           {true, false, false});
                  u32 vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                      {b.constValueId(cPosInitF32x4), xf, b.constValueId(cZeroI32)},
                                      {true, true, true});
                  vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {vec, yf, b.constValueId(cOneI32)}, {true, true, true});
                  irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                                      {vec, zf, b.constValueId(cTwoI32)},
                                                      {true, true, true});
                } else if (d3dType && *d3dType == 16u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x4Ty, kCastFpExt},
                                {true, false, false});
                } else if (d3dType && (*d3dType == 6u || *d3dType == 15u)) {
                  const u32 castOp = (*d3dType == 6u) ? kCastSiToFp : kCastFpExt;
                  const u32 f2 = emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x2Ty, castOp},
                                           {true, false, false});
                  const u32 e0 = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                           {f2, b.constValueId(cZeroI32)}, {true, true});
                  const u32 e1 = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                           {f2, b.constValueId(cOneI32)}, {true, true});
                  u32 vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                      {b.constValueId(cPosInitF32x4), e0, b.constValueId(cZeroI32)},
                                      {true, true, true});
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstInsertElt, true, {vec, e1, b.constValueId(cOneI32)},
                                {true, true, true});
                } else if (d3dType && *d3dType == 14u) {
                  // DEC3N: override .w = 1.0f.
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstInsertElt, true,
                                {pVal, b.constValueId(cOneF32), b.constValueId(cThreeI32)},
                                {true, true, true});
                } else {
                  irValToLlvmVal[instIdx] = pVal;
                }
              },
              [&](const LoadVertexStream& lvs) {
                const u32 streamPtr = paramBaseValId + rawStreamParamIndices[lvs.stream];
                const u32 elemBase =
                    emitBinop(bbIdx, kBinopAdd, rawStreamBaseVals[lvs.stream],
                              b.constValueId(loadConstIdxConstIdx[instIdx]));
                auto loadTypedAt = [&](u32 byteDeltaConstIdx, u32 elemTy, u32 elemPtrTy) -> u32 {
                  const u32 off =
                      (byteDeltaConstIdx == cZeroI32)
                          ? elemBase
                          : emitBinop(bbIdx, kBinopAdd, elemBase, b.constValueId(byteDeltaConstIdx));
                  const u32 bytePtr = emitInstr(bbIdx, kFuncInstGep, true,
                                                {1u, b.i8Ty, streamPtr, off},
                                                {false, false, true, true});
                  const u32 typedPtr =
                      (elemPtrTy == i8DevPtrTy)
                          ? bytePtr
                          : emitInstr(bbIdx, kFuncInstCast, true,
                                      {bytePtr, elemPtrTy, kCastBitcast}, {true, false, false});
                  return emitInstr(bbIdx, kFuncInstLoad, true, {typedPtr, elemTy, 1u /* align 1 */, 0u},
                                   {true, false, false, false});
                };
                auto loadF32At = [&](u32 deltaConst) -> u32 {
                  return loadTypedAt(deltaConst, b.f32Ty, f32DevPtrTy);
                };
                auto loadU8FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.i8Ty, i8DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastUiToFp},
                                   {true, false, false});
                };
                auto loadI16FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.i16Ty, i16DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastSiToFp},
                                   {true, false, false});
                };
                auto loadU16FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.i16Ty, i16DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastUiToFp},
                                   {true, false, false});
                };
                auto loadF16FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.f16Ty, f16DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastFpExt},
                                   {true, false, false});
                };
                auto clampSnorm = [&](u32 val) -> u32 {
                  const u32 hi = emitCall(bbIdx, intrinsicFnIndices["air.fast_fmin.f32"], true,
                                          {val, b.constValueId(cOneF32)});
                  return emitCall(bbIdx, intrinsicFnIndices["air.fast_fmax.f32"], true,
                                  {hi, b.constValueId(cNegOneF32)});
                };
                auto pack4 = [&](u32 x, u32 y, u32 z, u32 w) -> u32 {
                  u32 v = b.constValueId(cUndefF32x4);
                  v = emitInstr(bbIdx, kFuncInstInsertElt, true, {v, x, b.constValueId(cZeroI32)},
                                {true, true, true});
                  v = emitInstr(bbIdx, kFuncInstInsertElt, true, {v, y, b.constValueId(cOneI32)},
                                {true, true, true});
                  v = emitInstr(bbIdx, kFuncInstInsertElt, true, {v, z, b.constValueId(cTwoI32)},
                                {true, true, true});
                  return emitInstr(bbIdx, kFuncInstInsertElt, true,
                                   {v, w, b.constValueId(cThreeI32)}, {true, true, true});
                };
                const u32 z0 = b.constValueId(cZeroF32);
                const u32 o1 = b.constValueId(cOneF32);
                switch (lvs.d3dType) {
                  case 0u:  // FLOAT1
                    irValToLlvmVal[instIdx] = pack4(loadF32At(cZeroI32), z0, z0, o1);
                    break;
                  case 1u:  // FLOAT2
                    irValToLlvmVal[instIdx] =
                        pack4(loadF32At(cZeroI32), loadF32At(cFourI32), z0, o1);
                    break;
                  case 2u:  // FLOAT3
                    irValToLlvmVal[instIdx] = pack4(loadF32At(cZeroI32), loadF32At(cFourI32),
                                                    loadF32At(cEightI32), o1);
                    break;
                  case 3u:  // FLOAT4
                    irValToLlvmVal[instIdx] =
                        pack4(loadF32At(cZeroI32), loadF32At(cFourI32), loadF32At(cEightI32),
                              loadF32At(cTwelveI32));
                    break;
                  case 4u: {  // D3DCOLOR (BGRA unorm)
                    const u32 r = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cTwoI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 g = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cOneI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 bl = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cZeroI32),
                                             b.constValueId(cInv255F32), true);
                    const u32 a = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cThreeI32),
                                            b.constValueId(cInv255F32), true);
                    irValToLlvmVal[instIdx] = pack4(r, g, bl, a);
                    break;
                  }
                  case 5u:  // UBYTE4
                    irValToLlvmVal[instIdx] =
                        pack4(loadU8FloatAt(cZeroI32), loadU8FloatAt(cOneI32),
                              loadU8FloatAt(cTwoI32), loadU8FloatAt(cThreeI32));
                    break;
                  case 6u:  // SHORT2
                    irValToLlvmVal[instIdx] =
                        pack4(loadI16FloatAt(cZeroI32), loadI16FloatAt(cTwoI32), z0, o1);
                    break;
                  case 7u:  // SHORT4
                    irValToLlvmVal[instIdx] =
                        pack4(loadI16FloatAt(cZeroI32), loadI16FloatAt(cTwoI32),
                              loadI16FloatAt(cFourI32), loadI16FloatAt(cSixI32));
                    break;
                  case 8u: {  // UBYTE4N
                    const u32 x = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cZeroI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 y = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cOneI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 z = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cTwoI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 w = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cThreeI32),
                                            b.constValueId(cInv255F32), true);
                    irValToLlvmVal[instIdx] = pack4(x, y, z, w);
                    break;
                  }
                  case 9u: {  // SHORT2N
                    const u32 x = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cZeroI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 y = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cTwoI32),
                                                       b.constValueId(cInv32767F32), true));
                    irValToLlvmVal[instIdx] = pack4(x, y, z0, o1);
                    break;
                  }
                  case 10u: {  // SHORT4N
                    const u32 x = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cZeroI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 y = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cTwoI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 z = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cFourI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 w = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cSixI32),
                                                       b.constValueId(cInv32767F32), true));
                    irValToLlvmVal[instIdx] = pack4(x, y, z, w);
                    break;
                  }
                  case 11u: {  // USHORT2N
                    const u32 x = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cZeroI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 y = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cTwoI32),
                                            b.constValueId(cInv65535F32), true);
                    irValToLlvmVal[instIdx] = pack4(x, y, z0, o1);
                    break;
                  }
                  case 12u: {  // USHORT4N
                    const u32 x = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cZeroI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 y = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cTwoI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 z = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cFourI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 w = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cSixI32),
                                            b.constValueId(cInv65535F32), true);
                    irValToLlvmVal[instIdx] = pack4(x, y, z, w);
                    break;
                  }
                  case 13u: {  // UDEC3
                    const u32 raw = loadTypedAt(cZeroI32, b.i32Ty, i32DevPtrTy);
                    const u32 xi = emitBinop(bbIdx, kBinopAnd, raw, b.constValueId(cMask10I32));
                    const u32 ySh = emitBinop(bbIdx, kBinopLshr, raw, b.constValueId(cTenI32));
                    const u32 yi = emitBinop(bbIdx, kBinopAnd, ySh, b.constValueId(cMask10I32));
                    const u32 zSh = emitBinop(bbIdx, kBinopLshr, raw, b.constValueId(cTwentyI32));
                    const u32 zi = emitBinop(bbIdx, kBinopAnd, zSh, b.constValueId(cMask10I32));
                    const u32 x = emitInstr(bbIdx, kFuncInstCast, true, {xi, b.f32Ty, kCastUiToFp},
                                            {true, false, false});
                    const u32 y = emitInstr(bbIdx, kFuncInstCast, true, {yi, b.f32Ty, kCastUiToFp},
                                            {true, false, false});
                    const u32 z = emitInstr(bbIdx, kFuncInstCast, true, {zi, b.f32Ty, kCastUiToFp},
                                            {true, false, false});
                    irValToLlvmVal[instIdx] = pack4(x, y, z, o1);
                    break;
                  }
                  case 14u: {  // DEC3N (signed 10/10/10 normalized)
                    const u32 raw = loadTypedAt(cZeroI32, b.i32Ty, i32DevPtrTy);
                    auto decodeSnorm10 = [&](u32 shlConst) -> u32 {
                      const u32 shifted = emitBinop(bbIdx, kBinopShl, raw, b.constValueId(shlConst));
                      const u32 sext =
                          emitBinop(bbIdx, kBinopAshr, shifted, b.constValueId(cTwentyTwoI32));
                      const u32 flt = emitInstr(bbIdx, kFuncInstCast, true,
                                                {sext, b.f32Ty, kCastSiToFp}, {true, false, false});
                      return clampSnorm(
                          emitBinop(bbIdx, kBinopMul, flt, b.constValueId(cInv511F32), true));
                    };
                    irValToLlvmVal[instIdx] =
                        pack4(decodeSnorm10(cTwentyTwoI32), decodeSnorm10(cTwelveI32),
                              decodeSnorm10(cTwoI32), o1);
                    break;
                  }
                  case 15u:  // FLOAT16_2
                    irValToLlvmVal[instIdx] =
                        pack4(loadF16FloatAt(cZeroI32), loadF16FloatAt(cTwoI32), z0, o1);
                    break;
                  case 16u:  // FLOAT16_4
                    irValToLlvmVal[instIdx] =
                        pack4(loadF16FloatAt(cZeroI32), loadF16FloatAt(cTwoI32),
                              loadF16FloatAt(cFourI32), loadF16FloatAt(cSixI32));
                    break;
                  default:
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                    break;
                }
              },
              [&](const LoadConstFloat& x) {
                if (!x.relAddr.has_value() && !mod.hasRuntimeConstWrites &&
                    irConstToConstIdx[instIdx] != kInvalidId) {
                  irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
                  return;
                }
                if (useDirectBanks) {
                  if (!x.relAddr.has_value()) {
                    const u32 c = std::min(x.index, maxConstIdx);
                    const u32 bi = isVs ? uniform::vsDirectBankForReg(c) : (c >> 5u);
                    const u32 ptrParam = paramBaseValId + bankParamIndices[bi];
                    const u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                    const u32 gepVal =
                        emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                                  {false, false, true, true});
                    irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstLoad, true,
                                                        {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                                                        {true, false, false, false});
                  } else {
                    u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                    idxAbs = emitBinop(bbIdx, kBinopAdd, idxAbs, irValToLlvmVal[x.relAddr->id]);
                    idxAbs = clampIntRange(bbIdx, idxAbs, b.constValueId(cZeroI32),
                                           b.constValueId(cMaxConstIdxI32));
                    const u32 coarseBank =
                        emitBinop(bbIdx, kBinopLshr, idxAbs, b.constValueId(cFiveI32));
                    const u32 coarseLocal =
                        emitBinop(bbIdx, kBinopAnd, idxAbs, b.constValueId(cThirtyOneI32));
                    u32 bankIdx = coarseBank;
                    u32 useLocal = coarseLocal;
                    if (isVs) {
                      const u32 isSub =
                          emitIcmp(bbIdx, kIcmpUlt, idxAbs, b.constValueId(cThirtyTwoI32));
                      const u32 subBank =
                          emitBinop(bbIdx, kBinopLshr, idxAbs, b.constValueId(cThreeI32));
                      const u32 highBank =
                          emitBinop(bbIdx, kBinopAdd, coarseBank, b.constValueId(cThreeI32));
                      bankIdx = emitSelect(bbIdx, isSub, subBank, highBank);
                      const u32 subLocal =
                          emitBinop(bbIdx, kBinopAnd, idxAbs, b.constValueId(cSevenI32));
                      useLocal = emitSelect(bbIdx, isSub, subLocal, coarseLocal);
                    }
                    u32 selectedPtr = paramBaseValId + bankParamIndices[0];
                    for (u32 bi = 1u; bi < bankCount; ++bi) {
                      const u32 eq =
                          emitIcmp(bbIdx, kIcmpEq, bankIdx, b.constValueId(cBankIdxI32[bi]));
                      selectedPtr =
                          emitSelect(bbIdx, eq, paramBaseValId + bankParamIndices[bi], selectedPtr);
                    }
                    const u32 gepVal =
                        emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, selectedPtr, useLocal},
                                  {false, false, true, true});
                    u32 acc = emitInstr(bbIdx, kFuncInstLoad, true,
                                        {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                                        {true, false, false, false});
                    for (const auto& [kConst, vConst] : defFloatDynConsts) {
                      const u32 eq = emitIcmp(bbIdx, kIcmpEq, idxAbs, b.constValueId(kConst));
                      acc = emitSelect(bbIdx, eq, b.constValueId(vConst), acc);
                    }
                    irValToLlvmVal[instIdx] = acc;
                  }
                  return;
                }
                const u32 ptrParam = paramBaseValId + constPtrParamIndex;
                u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                if (x.relAddr.has_value()) {
                  idxAbs = emitBinop(bbIdx, kBinopAdd, idxAbs, irValToLlvmVal[x.relAddr->id]);
                  idxAbs = clampIntRange(bbIdx, idxAbs, b.constValueId(cZeroI32),
                                         b.constValueId(cMaxConstIdxI32));
                }
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                              {false, false, true, true});
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                              {true, false, false, false});
              },
              [&](const LoadRuntimeUniform& lru) {
                u32 ptrParamIdx = ffpPsPtrParamIndex;
                switch (lru.source) {
                  case RuntimeUniformSource::ProgVsFixupConsts:
                    ptrParamIdx = progVsFixupPtrParamIndex;
                    break;
                  case RuntimeUniformSource::FfpPsConsts:
                    ptrParamIdx = ffpPsPtrParamIndex;
                    break;
                  case RuntimeUniformSource::SamplerLodBias:
                    ptrParamIdx = lodBiasPtrParamIndex;
                    break;
                  case RuntimeUniformSource::DrawVolatile:
                    ptrParamIdx = drawVolatilePtrParamIndex;
                    break;
                  case RuntimeUniformSource::FsVolatile:
                    ptrParamIdx = fsVolatilePtrParamIndex;
                    break;
                  default:
                    break;
                }
                const u32 ptrParam = paramBaseValId + ptrParamIdx;
                const u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                              {false, false, true, true});
                const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                             {true, false, false, false});
                auto extractF32 = [&](u32 lane) -> u32 {
                  return emitInstr(bbIdx, kFuncInstExtractElt, true,
                                   {loaded, b.constValueId(laneConstI32(lane))}, {true, true});
                };
                auto extractU32 = [&](u32 lane) -> u32 {
                  const u32 f = extractF32(lane);
                  return emitInstr(bbIdx, kFuncInstCast, true, {f, b.i32Ty, kCastBitcast},
                                   {true, false, false});
                };
                switch (lru.field) {
                  case RuntimeUniformField::RawFloat4:
                  case RuntimeUniformField::FfpPsBumpEnvMat:
                  case RuntimeUniformField::ProgVsClipPlanes:
                  case RuntimeUniformField::FfpPsFogColor:
                    irValToLlvmVal[instIdx] = loaded;
                    break;
                  case RuntimeUniformField::FfpPsBumpEnvLum: {
                    const u32 baseLane = (lru.index & 1u) * 2u;
                    const u32 e0 = extractF32(baseLane);
                    const u32 e1 = extractF32(baseLane + 1u);
                    u32 vec = b.constValueId(cZeroF32x4);
                    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                    {vec, e0, b.constValueId(cZeroI32)}, {true, true, true});
                    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                    {vec, e1, b.constValueId(cOneI32)}, {true, true, true});
                    irValToLlvmVal[instIdx] = vec;
                    break;
                  }
                  case RuntimeUniformField::ProgVsHalfPixelFixup: {
                    u32 vec2 = b.constValueId(cUndefF32x2);
                    vec2 = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                     {vec2, extractF32(0u), b.constValueId(cZeroI32)},
                                     {true, true, true});
                    vec2 = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                     {vec2, extractF32(1u), b.constValueId(cOneI32)},
                                     {true, true, true});
                    irValToLlvmVal[instIdx] = vec2;
                    break;
                  }
                  case RuntimeUniformField::ProgVsClipPlaneMask:
                  case RuntimeUniformField::FfpPsFogMode:
                    irValToLlvmVal[instIdx] = extractU32(2u);
                    break;
                  case RuntimeUniformField::ProgVsPointSize:
                  case RuntimeUniformField::FfpPsFogDensity:
                  case RuntimeUniformField::FfpPsFogEnd:
                    irValToLlvmVal[instIdx] =
                        extractF32(lru.field == RuntimeUniformField::FfpPsFogEnd ? 2u : 3u);
                    break;
                  case RuntimeUniformField::ProgVsPointSizeMin:
                    irValToLlvmVal[instIdx] = extractF32(0u);
                    break;
                  case RuntimeUniformField::FfpPsFogStart:
                  case RuntimeUniformField::FsVolatileAlphaRef:
                    irValToLlvmVal[instIdx] = extractF32(1u);
                    break;
                  case RuntimeUniformField::ProgVsPointSizeMax:
                    irValToLlvmVal[instIdx] = extractF32(1u);
                    break;
                  case RuntimeUniformField::FfpPsFogSource:
                  case RuntimeUniformField::DrawVolatileVsBoolMask:
                  case RuntimeUniformField::FsVolatilePsBoolMask:
                    irValToLlvmVal[instIdx] = extractU32(3u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexBaseIndex:
                  case RuntimeUniformField::FsVolatileAlphaTest:
                    irValToLlvmVal[instIdx] = extractU32(0u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexStreamOffset:
                    irValToLlvmVal[instIdx] = extractU32(1u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexStreamStride:
                  case RuntimeUniformField::FsVolatileSampleMask:
                    irValToLlvmVal[instIdx] = extractU32(2u);
                    break;
                  case RuntimeUniformField::DrawVolatileStreamInstanceDivisor:
                  case RuntimeUniformField::SamplerLodBiasValue:
                    irValToLlvmVal[instIdx] =
                        (lru.field == RuntimeUniformField::SamplerLodBiasValue)
                            ? extractF32(lru.index & 3u)
                            : extractU32(lru.index & 3u);
                    break;
                }
              },
              [&](const LoadConstInt&) {
                const u32 ptrParam = paramBaseValId + constPtrParamIndex;
                const u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                              {false, false, true, true});
                const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                             {true, false, false, false});
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstCast, true, {loaded, i32x4Ty, kCastBitcast},
                              {true, false, false});
              },
              [&](const LoadConstBool&) {
                const u32 ptrParam =
                    paramBaseValId + (isVs ? drawVolatilePtrParamIndex : fsVolatilePtrParamIndex);
                const u32 gepVal = emitInstr(bbIdx, kFuncInstGep, true,
                                             {1u, f32x4Ty, ptrParam, b.constValueId(cZeroI32)},
                                             {false, false, true, true});
                const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                             {true, false, false, false});
                const u32 f = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                        {loaded, b.constValueId(cThreeI32)}, {true, true});
                const u32 maskU = emitInstr(bbIdx, kFuncInstCast, true, {f, b.i32Ty, kCastBitcast},
                                            {true, false, false});
                const u32 shifted = emitBinop(bbIdx, kBinopLshr, maskU,
                                              b.constValueId(loadConstIdxConstIdx[instIdx]));
                const u32 bit = emitBinop(bbIdx, kBinopAnd, shifted, b.constValueId(cOneI32));
                irValToLlvmVal[instIdx] = emitIcmp(bbIdx, kIcmpNe, bit, b.constValueId(cZeroI32));
              },
              [&](const LoadScratch& x) {
                const u32 clampedIdx =
                    clampIntRange(bbIdx, irValToLlvmVal[x.index.id], b.constValueId(cZeroI32),
                                  b.constValueId(scratchMaxIdxConstIdx[x.scratch.id]));
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true,
                              {1u, scratchArrayTys[x.scratch.id], scratchAllocaVals[x.scratch.id],
                               b.constValueId(cZeroI32), clampedIdx},
                              {false, false, true, true, true});
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                              {true, false, false, false});
              },
              [&](const StoreScratch& x) {
                if (x.writeMask == 0u) return;
                const u32 clampedIdx =
                    clampIntRange(bbIdx, irValToLlvmVal[x.index.id], b.constValueId(cZeroI32),
                                  b.constValueId(scratchMaxIdxConstIdx[x.scratch.id]));
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true,
                              {1u, scratchArrayTys[x.scratch.id], scratchAllocaVals[x.scratch.id],
                               b.constValueId(cZeroI32), clampedIdx},
                              {false, false, true, true, true});
                u32 storeVal = getValAsF32(bbIdx, x.value.id);
                if (x.writeMask != 0xfu) {
                  const u32 cur = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                            {true, false, false, false});
                  storeVal =
                      emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                {cur, storeVal, b.constValueId(writeMaskShuffleConstIdx[instIdx])},
                                {true, true, true});
                }
                (void)emitInstr(bbIdx, kFuncInstStore, false, {gepVal, storeVal, 5u, 0u},
                                {true, true, false, false});
              },
              [&](const UnaryOp& u) {
                const bool useHalf = instHalf &&
                                     (u.op == UnaryKind::Neg || u.op == UnaryKind::Abs ||
                                      u.op == UnaryKind::Saturate);
                const u32 s = useHalf
                                  ? getValAsF16(bbIdx, u.src.id)
                                  : ((u.op == UnaryKind::CastF16ToF32)
                                         ? getValAsF16(bbIdx, u.src.id)
                                         : (mod.instructions[u.src.id].type.isFloat()
                                                ? getValAsF32(bbIdx, u.src.id)
                                                : irValToLlvmVal[u.src.id]));
                switch (u.op) {
                  case UnaryKind::Neg:
                    irValToLlvmVal[instIdx] = emitFneg(bbIdx, s, inst.type.lanes, useHalf);
                    break;
                  case UnaryKind::Abs:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fabs" + suffix], true, {s});
                    break;
                  case UnaryKind::Rcp: {
                    const u32 one = b.constValueId(inst.type.lanes == 1u ? cOneF32 : cOneF32x4);
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopFDiv, one, s, true);
                    break;
                  }
                  case UnaryKind::Rsq:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_rsqrt" + suffix], true, {s});
                    break;
                  case UnaryKind::Exp2:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_exp2" + suffix], true, {s});
                    break;
                  case UnaryKind::Exp: {
                    const u32 l2e = b.constValueId(inst.type.lanes == 1u ? cLog2EF32 : cLog2EF32x4);
                    const u32 scaled = emitBinop(bbIdx, kBinopMul, s, l2e, true);
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, intrinsicFnIndices["air.fast_exp2" + suffix], true, {scaled});
                    break;
                  }
                  case UnaryKind::Log2:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_log2" + suffix], true, {s});
                    break;
                  case UnaryKind::Frc:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_fract" + suffix], true, {s});
                    break;
                  case UnaryKind::Sin:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_sin" + suffix], true, {s});
                    break;
                  case UnaryKind::Cos:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_cos" + suffix], true, {s});
                    break;
                  case UnaryKind::Floor:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_floor" + suffix], true, {s});
                    break;
                  case UnaryKind::Round:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_rint" + suffix], true, {s});
                    break;
                  case UnaryKind::Saturate:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.saturate" + suffix], true, {s});
                    break;
                  case UnaryKind::Ddx:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.dfdx" + suffix], true, {s});
                    break;
                  case UnaryKind::Ddy:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.dfdy" + suffix], true, {s});
                    break;
                  case UnaryKind::Sgn: {
                    const u32 zero = b.constValueId(inst.type.lanes == 1u ? cZeroF32 : cZeroF32x4);
                    const u32 one = b.constValueId(inst.type.lanes == 1u ? cOneF32 : cOneF32x4);
                    const u32 negOne = emitFneg(bbIdx, one, inst.type.lanes);
                    const u32 gt0 = emitFcmp(bbIdx, kFcmpOgt, s, zero);
                    const u32 lt0 = emitFcmp(bbIdx, kFcmpOlt, s, zero);
                    const u32 negPart = emitSelect(bbIdx, lt0, negOne, zero);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, gt0, one, negPart);
                    break;
                  }
                  case UnaryKind::CastF32ToF16:
                    irValToLlvmVal[instIdx] = emitInstr(
                        bbIdx, kFuncInstCast, true, {s, irTy, kCastFpTrunc}, {true, false, false});
                    break;
                  case UnaryKind::CastF16ToF32:
                    irValToLlvmVal[instIdx] = emitInstr(
                        bbIdx, kFuncInstCast, true, {s, irTy, kCastFpExt}, {true, false, false});
                    break;
                  case UnaryKind::FloatToInt: {
                    const u32 srcLanes = mod.instructions[u.src.id].type.lanes;
                    const std::string srcSuffix = srcLanes == 1u ? ".f32" : ".v4f32";
                    const u32 rounded =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_rint" + srcSuffix], true, {s});
                    irValToLlvmVal[instIdx] =
                        emitInstr(bbIdx, kFuncInstCast, true, {rounded, irTy, kCastFpToSi},
                                  {true, false, false});
                    break;
                  }
                  case UnaryKind::IntToFloat: {
                    const u32 castOp =
                        (mod.instructions[u.src.id].type.scalar == ScalarType::UInt32)
                            ? kCastUiToFp
                            : kCastSiToFp;
                    irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstCast, true,
                                                        {s, irTy, castOp}, {true, false, false});
                    break;
                  }
                  case UnaryKind::Not: {
                    const u32 tr = b.constValueId(cTrueI1);
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopXor, s, tr);
                    break;
                  }
                }
              },
              [&](const BinaryOp& bin) {
                const bool useHalf =
                    instHalf &&
                    (bin.op == BinaryKind::Add || bin.op == BinaryKind::Sub ||
                     bin.op == BinaryKind::Mul || bin.op == BinaryKind::Min ||
                     bin.op == BinaryKind::Max || bin.op == BinaryKind::Dp2 ||
                     bin.op == BinaryKind::Dp3 || bin.op == BinaryKind::Dp4);
                const u32 a = useHalf ? getValAsF16(bbIdx, bin.lhs.id)
                                      : (mod.instructions[bin.lhs.id].type.isFloat()
                                             ? getValAsF32(bbIdx, bin.lhs.id)
                                             : irValToLlvmVal[bin.lhs.id]);
                const u32 rhs = useHalf ? getValAsF16(bbIdx, bin.rhs.id)
                                        : (mod.instructions[bin.rhs.id].type.isFloat()
                                               ? getValAsF32(bbIdx, bin.rhs.id)
                                               : irValToLlvmVal[bin.rhs.id]);
                switch (bin.op) {
                  case BinaryKind::Add:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopAdd, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Sub:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopSub, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Mul:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopMul, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Div:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopFDiv, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Min:
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, intrinsicFnIndices["air.fast_fmin" + suffix], true, {a, rhs});
                    break;
                  case BinaryKind::Max:
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, intrinsicFnIndices["air.fast_fmax" + suffix], true, {a, rhs});
                    break;
                  case BinaryKind::Pow: {
                    bool rhsIsHalf = false;
                    if (const auto* rhsInst = mod.getInst(bin.rhs)) {
                      if (const auto* cf = std::get_if<ConstFloat>(&rhsInst->payload)) {
                        rhsIsHalf = (cf->value == 0.5f);
                      } else if (const auto* cf4 = std::get_if<ConstFloat4>(&rhsInst->payload)) {
                        rhsIsHalf = (cf4->value[0] == 0.5f && cf4->value[1] == 0.5f &&
                                     cf4->value[2] == 0.5f && cf4->value[3] == 0.5f);
                      }
                    }
                    if (rhsIsHalf) {
                      const u32 absA =
                          emitCall(bbIdx, intrinsicFnIndices["air.fabs" + suffix], true, {a});
                      irValToLlvmVal[instIdx] = emitCall(
                          bbIdx, intrinsicFnIndices["air.fast_sqrt" + suffix], true, {absA});
                    } else {
                      const u32 lg =
                          emitCall(bbIdx, intrinsicFnIndices["air.fast_log2" + suffix], true, {a});
                      const u32 prod = emitBinop(bbIdx, kBinopMul, rhs, lg, true);
                      irValToLlvmVal[instIdx] = emitCall(
                          bbIdx, intrinsicFnIndices["air.fast_exp2" + suffix], true, {prod});
                    }
                    break;
                  }
                  case BinaryKind::Slt: {
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOlt, a, rhs);
                    const u32 one = b.constValueId(cOneF32x4);
                    const u32 zero = b.constValueId(cZeroF32x4);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, one, zero);
                    break;
                  }
                  case BinaryKind::Sge: {
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOge, a, rhs);
                    const u32 one = b.constValueId(cOneF32x4);
                    const u32 zero = b.constValueId(cZeroF32x4);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, one, zero);
                    break;
                  }
                  case BinaryKind::Eq:
                  case BinaryKind::Ne:
                  case BinaryKind::Gt:
                  case BinaryKind::Ge:
                  case BinaryKind::Lt:
                  case BinaryKind::Le: {
                    const bool isFloat = mod.instructions[bin.lhs.id].type.isFloat();
                    if (isFloat) {
                      u32 fp = kFcmpOeq;
                      switch (bin.op) {
                        case BinaryKind::Eq:
                          fp = kFcmpOeq;
                          break;
                        case BinaryKind::Ne:
                          fp = kFcmpOne;
                          break;
                        case BinaryKind::Gt:
                          fp = kFcmpOgt;
                          break;
                        case BinaryKind::Ge:
                          fp = kFcmpOge;
                          break;
                        case BinaryKind::Lt:
                          fp = kFcmpOlt;
                          break;
                        case BinaryKind::Le:
                          fp = kFcmpOle;
                          break;
                        default:
                          break;
                      }
                      irValToLlvmVal[instIdx] = emitFcmp(bbIdx, fp, a, rhs);
                    } else {
                      const bool isUnsigned =
                          (mod.instructions[bin.lhs.id].type.scalar == ScalarType::UInt32);
                      u32 ip = kIcmpEq;
                      switch (bin.op) {
                        case BinaryKind::Eq:
                          ip = kIcmpEq;
                          break;
                        case BinaryKind::Ne:
                          ip = kIcmpNe;
                          break;
                        case BinaryKind::Gt:
                          ip = isUnsigned ? kIcmpUgt : kIcmpSgt;
                          break;
                        case BinaryKind::Ge:
                          ip = isUnsigned ? kIcmpUge : kIcmpSge;
                          break;
                        case BinaryKind::Lt:
                          ip = isUnsigned ? kIcmpUlt : kIcmpSlt;
                          break;
                        case BinaryKind::Le:
                          ip = isUnsigned ? kIcmpUle : kIcmpSle;
                          break;
                        default:
                          break;
                      }
                      irValToLlvmVal[instIdx] = emitIcmp(bbIdx, ip, a, rhs);
                    }
                    break;
                  }
                  case BinaryKind::And:
                  case BinaryKind::BitAnd:
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopAnd, a, rhs);
                    break;
                  case BinaryKind::Or:
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopOr, a, rhs);
                    break;
                  case BinaryKind::Shr:
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopLshr, a, rhs);
                    break;
                  case BinaryKind::Dp2:
                  case BinaryKind::Dp3:
                  case BinaryKind::Dp4: {
                    const u32 wantLanes =
                        (bin.op == BinaryKind::Dp2) ? 2u : (bin.op == BinaryKind::Dp3 ? 3u : 4u);
                    const u32 argLanes = mod.instructions[bin.lhs.id].type.lanes;
                    u32 lhsVec = a;
                    u32 rhsVec = rhs;
                    if (argLanes != wantLanes && wantLanes < 4u) {
                      const u32 maskVal = b.constValueId(crsShuffleCache[wantLanes]);
                      lhsVec = emitInstr(bbIdx, kFuncInstShuffleVec, true, {a, a, maskVal},
                                         {true, true, true});
                      rhsVec = emitInstr(bbIdx, kFuncInstShuffleVec, true, {rhs, rhs, maskVal},
                                         {true, true, true});
                    }
                    const std::string dSuf =
                        ".v" + std::to_string(wantLanes) + (useHalf ? "f16" : "f32");
                    irValToLlvmVal[instIdx] = emitCall(bbIdx, intrinsicFnIndices["air.dot" + dSuf],
                                                       true, {lhsVec, rhsVec});
                    break;
                  }
                  case BinaryKind::Crs: {
                    // cross(a.xyz, b.xyz) = a.yzx * b.zxy - a.zxy * b.yzx, padded with 0.0f.
                    const u32 mYzx = b.constValueId(crsShuffleCache[0]);
                    const u32 mZxy = b.constValueId(crsShuffleCache[1]);
                    const u32 aYzx = emitInstr(bbIdx, kFuncInstShuffleVec, true, {a, a, mYzx},
                                               {true, true, true});
                    const u32 aZxy = emitInstr(bbIdx, kFuncInstShuffleVec, true, {a, a, mZxy},
                                               {true, true, true});
                    const u32 bYzx = emitInstr(bbIdx, kFuncInstShuffleVec, true, {rhs, rhs, mYzx},
                                               {true, true, true});
                    const u32 bZxy = emitInstr(bbIdx, kFuncInstShuffleVec, true, {rhs, rhs, mZxy},
                                               {true, true, true});
                    const u32 p1 = emitBinop(bbIdx, kBinopMul, aYzx, bZxy, true);
                    const u32 p2 = emitBinop(bbIdx, kBinopMul, aZxy, bYzx, true);
                    const u32 sub3 = emitBinop(bbIdx, kBinopSub, p1, p2, true);
                    u32 res = b.constValueId(cUndefF32x4);
                    for (u32 c = 0; c < 3u; ++c) {
                      const u32 el =
                          emitInstr(bbIdx, kFuncInstExtractElt, true,
                                    {sub3, b.constValueId(laneConstI32(c))}, {true, true});
                      res =
                          emitInstr(bbIdx, kFuncInstInsertElt, true,
                                    {res, el, b.constValueId(laneConstI32(c))}, {true, true, true});
                    }
                    res =
                        emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {res, b.constValueId(cZeroF32), b.constValueId(laneConstI32(3u))},
                                  {true, true, true});
                    irValToLlvmVal[instIdx] = res;
                    break;
                  }
                }
              },
              [&](const TernaryOp& t) {
                const bool useHalf =
                    instHalf && (t.op == TernaryKind::Mad || t.op == TernaryKind::Lrp);
                auto fetchOp = [&](u32 id) -> u32 {
                  if (useHalf) return getValAsF16(bbIdx, id);
                  return mod.instructions[id].type.isFloat() ? getValAsF32(bbIdx, id)
                                                             : irValToLlvmVal[id];
                };
                const u32 av = fetchOp(t.a.id);
                const u32 bv = fetchOp(t.b.id);
                const u32 cv = fetchOp(t.c.id);
                switch (t.op) {
                  case TernaryKind::Mad:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fma" + suffix], true, {av, bv, cv});
                    break;
                  case TernaryKind::Lrp: {
                    const u32 diff = emitBinop(bbIdx, kBinopSub, bv, cv, true);
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, intrinsicFnIndices["air.fma" + suffix], true, {diff, av, cv});
                    break;
                  }
                  case TernaryKind::Cmp: {
                    const u32 zero = b.constValueId(cZeroF32x4);
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOge, av, zero);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, bv, cv);
                    break;
                  }
                  case TernaryKind::Cnd: {
                    const u32 half = b.constValueId(cHalfF32x4);
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOgt, av, half);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, bv, cv);
                    break;
                  }
                  case TernaryKind::Dp2Add: {
                    const u32 m2 = b.constValueId(crsShuffleCache[2]);
                    const u32 a2 = emitInstr(bbIdx, kFuncInstShuffleVec, true, {av, av, m2},
                                             {true, true, true});
                    const u32 b2 = emitInstr(bbIdx, kFuncInstShuffleVec, true, {bv, bv, m2},
                                             {true, true, true});
                    const u32 dp =
                        emitCall(bbIdx, intrinsicFnIndices["air.dot.v2f32"], true, {a2, b2});
                    const u32 c0 = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                             {cv, b.constValueId(cZeroI32)}, {true, true});
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopAdd, dp, c0, true);
                    break;
                  }
                  case TernaryKind::Select:
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, av, bv, cv);
                    break;
                }
              },
              [&](const Swizzle& swz) {
                const u32 s = instHalf ? getValAsF16(bbIdx, swz.src.id)
                                       : (mod.instructions[swz.src.id].type.isFloat()
                                              ? getValAsF32(bbIdx, swz.src.id)
                                              : irValToLlvmVal[swz.src.id]);
                const u32 srcLanes = mod.instructions[swz.src.id].type.lanes;
                if (srcLanes == 1u) {
                  irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, s, swz.outLanes, instHalf);
                } else if (swz.outLanes == 1u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstExtractElt, true,
                                {s, b.constValueId(laneConstI32(swz.lanes[0]))}, {true, true});
                } else {
                  const u32 undefSrc = b.constValueId(instUndefConstIdx[instIdx]);
                  const u32 maskVal = b.constValueId(swizzleMaskConstIdx[instIdx]);
                  irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                                      {s, undefSrc, maskVal}, {true, true, true});
                }
              },
              [&](const ExtractLane& ex) {
                const u32 s = instHalf ? getValAsF16(bbIdx, ex.src.id)
                                       : (mod.instructions[ex.src.id].type.isFloat()
                                              ? getValAsF32(bbIdx, ex.src.id)
                                              : irValToLlvmVal[ex.src.id]);
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstExtractElt, true,
                              {s, b.constValueId(laneConstI32(ex.lane))}, {true, true});
              },
              [&](const ConstructVec& cv) {
                u32 vec = b.constValueId(instUndefConstIdx[instIdx]);
                for (u8 c = 0; c < cv.count; ++c) {
                  const u32 el = mod.instructions[cv.elems[c].id].type.isFloat()
                                     ? getValAsF32(bbIdx, cv.elems[c].id)
                                     : irValToLlvmVal[cv.elems[c].id];
                  vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {vec, el, b.constValueId(laneConstI32(c))}, {true, true, true});
                }
                irValToLlvmVal[instIdx] = vec;
              },
              [&](const WriteMaskMerge& wm) {
                const u32 bv = instHalf ? getValAsF16(bbIdx, wm.base.id)
                                        : (mod.instructions[wm.base.id].type.isFloat()
                                               ? getValAsF32(bbIdx, wm.base.id)
                                               : irValToLlvmVal[wm.base.id]);
                const u32 vv = instHalf ? getValAsF16(bbIdx, wm.value.id)
                                        : (mod.instructions[wm.value.id].type.isFloat()
                                               ? getValAsF32(bbIdx, wm.value.id)
                                               : irValToLlvmVal[wm.value.id]);
                const u32 maskVal = b.constValueId(writeMaskShuffleConstIdx[instIdx]);
                irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                                    {bv, vv, maskVal}, {true, true, true});
              },
              [&](const SampleTex& st) {
                const auto& sd = mod.samplers[st.sampler.id];
                if (const auto tileSlot = fusedTileSlotForSampler(sd.index); tileSlot.has_value()) {
                  const u32 tileVal = paramBaseValId + tileColorParamIndices[*tileSlot];
                  if (inst.type.scalar == ScalarType::Float16) {
                    irValToLlvmVal[instIdx] =
                        emitInstr(bbIdx, kFuncInstCast, true, {tileVal, f16x4Ty, kCastFpTrunc},
                                  {true, false, false});
                  } else {
                    irValToLlvmVal[instIdx] = tileVal;
                  }
                  return;
                }
                const auto tt = sd.textureType;
                const bool isDepth = isDepthSampler(sd);
                const bool isHalf = isHalfSampler(sd);
                const u32 texArg = paramBaseValId + texParamIndices[st.sampler.id];
                const u32 smpArg = paramBaseValId + smpParamIndices[st.sampler.id];
                u32 coord = getValAsF32(bbIdx, st.coord.id);
                if ((st.projected || st.kind == SampleKind::Project) &&
                    tt != core::TextureType::Cube) {
                  const u32 w = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                          {coord, b.constValueId(cThreeI32)}, {true, true});
                  const u32 wVec =
                      emitSplatFloat(bbIdx, w, mod.instructions[st.coord.id].type.lanes);
                  coord = emitBinop(bbIdx, kBinopFDiv, coord, wVec, true);
                }
                const u32 needLanes =
                    (tt == core::TextureType::TwoD || tt == core::TextureType::Array2D) ? 2u : 3u;
                const u32 coordLanes = mod.instructions[st.coord.id].type.lanes;
                const u32 sliceMask = b.constValueId(crsShuffleCache[needLanes]);
                auto sliceVec = [&](u32 v, u32 vLanes) -> u32 {
                  if (vLanes == needLanes) return v;
                  return emitInstr(bbIdx, kFuncInstShuffleVec, true, {v, v, sliceMask},
                                   {true, true, true});
                };
                u32 coordVec = sliceVec(coord, coordLanes);
                if (st.flip2D &&
                    (tt == core::TextureType::TwoD || tt == core::TextureType::Array2D)) {
                  const u32 oldY = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                             {coordVec, b.constValueId(cOneI32)}, {true, true});
                  const u32 flippedY =
                      emitBinop(bbIdx, kBinopSub, b.constValueId(cOneF32), oldY, true);
                  coordVec =
                      emitInstr(bbIdx, kFuncInstInsertElt, true,
                                {coordVec, flippedY, b.constValueId(cOneI32)}, {true, true, true});
                }
                if (st.kind == SampleKind::Fetch4 && tt == core::TextureType::TwoD) {
                  const u32 ofs = fetch4OfsVal[st.sampler.id];
                  const u32 gatherCoord = emitBinop(bbIdx, kBinopAdd, coordVec, ofs, true);
                  u32 callAgg = kInvalidId;
                  if (isDepth) {
                    const u32 fnIdx = intrinsicFnIndices["air.gather_depth_2d.v4f32"];
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, b.constValueId(cOneI32), gatherCoord,
                                        b.constValueId(cTrueI1), b.constValueId(cZeroI32x2),
                                        b.constValueId(cZeroI32)});
                  } else {
                    const u32 fnIdx = intrinsicFnIndices["air.gather_texture_2d.v4f32"];
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, gatherCoord, b.constValueId(cTrueI1),
                                        b.constValueId(cZeroI32x2), b.constValueId(cZeroI32),
                                        b.constValueId(cZeroI32)});
                  }
                  const u32 gathered =
                      emitInstr(bbIdx, kFuncInstExtractVal, true, {callAgg, 0u}, {true, false});
                  irValToLlvmVal[instIdx] = emitInstr(
                      bbIdx, kFuncInstShuffleVec, true,
                      {gathered, gathered, b.constValueId(cFetch4ZxywI32x4)}, {true, true, true});
                  return;
                }
                if (isShadowCompareSampler(sd)) {
                  const u32 rawRef =
                      (coordLanes >= 3u)
                          ? emitInstr(bbIdx, kFuncInstExtractElt, true,
                                      {coord, b.constValueId(cTwoI32)}, {true, true})
                          : b.constValueId(cZeroF32);
                  const u32 ref =
                      emitCall(bbIdx, intrinsicFnIndices["air.saturate.f32"], true, {rawRef});
                  u32 args1 = b.constValueId(cZeroF32);
                  if (st.kind == SampleKind::Lod && st.biasOrLod.has_value()) {
                    const u32 rawArg = getValAsF32(bbIdx, st.biasOrLod->id);
                    args1 = (mod.instructions[st.biasOrLod->id].type.lanes > 1u)
                                ? emitInstr(bbIdx, kFuncInstExtractElt, true,
                                            {rawArg, b.constValueId(cZeroI32)}, {true, true})
                                : rawArg;
                  }
                  const u32 isLod =
                      b.constValueId((st.kind == SampleKind::Lod) ? cTrueI1 : cFalseI1);
                  const u32 fnIdx = intrinsicFnIndices["air.sample_compare_depth_2d.f32"];
                  const u32 callAgg =
                      emitCall(bbIdx, fnIdx, true,
                               {texArg, smpArg, b.constValueId(cOneI32), coordVec, ref,
                                b.constValueId(cTrueI1), b.constValueId(cZeroI32x2), isLod, args1,
                                b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  const u32 rawTexel =
                      emitInstr(bbIdx, kFuncInstExtractVal, true, {callAgg, 0u}, {true, false});
                  irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, rawTexel, 4u);
                  return;
                }
                const std::string fnBase = std::string("air.sample_") + airTexSuffix(tt, isDepth);
                const std::string retSuffix = isDepth ? ".f32" : (isHalf ? ".v4f16" : ".v4f32");
                u32 callAgg = kInvalidId;
                if (st.kind == SampleKind::Grad) {
                  const u32 ddx = sliceVec(getValAsF32(bbIdx, st.ddx->id),
                                           mod.instructions[st.ddx->id].type.lanes);
                  const u32 ddy = sliceVec(getValAsF32(bbIdx, st.ddy->id),
                                           mod.instructions[st.ddy->id].type.lanes);
                  const u32 fnIdx = intrinsicFnIndices[fnBase + "_grad" + retSuffix];
                  if (tt == core::TextureType::Cube) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, coordVec, ddx, ddy,
                                        b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  } else if (isDepth) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, b.constValueId(cOneI32), coordVec, ddx, ddy,
                                        b.constValueId(cZeroF32), b.constValueId(cTrueI1),
                                        b.constValueId(cZeroI32x2), b.constValueId(cZeroI32)});
                  } else {
                    const u32 zeroOff =
                        b.constValueId(tt == core::TextureType::Volume ? cZeroI32x3 : cZeroI32x2);
                    callAgg =
                        emitCall(bbIdx, fnIdx, true,
                                 {texArg, smpArg, coordVec, ddx, ddy, b.constValueId(cZeroF32),
                                  b.constValueId(cTrueI1), zeroOff, b.constValueId(cZeroI32)});
                  }
                } else {
                  u32 args1 = b.constValueId(cZeroF32);
                  if (st.biasOrLod.has_value()) {
                    const u32 rawArg = getValAsF32(bbIdx, st.biasOrLod->id);
                    args1 = (mod.instructions[st.biasOrLod->id].type.lanes > 1u)
                                ? emitInstr(bbIdx, kFuncInstExtractElt, true,
                                            {rawArg, b.constValueId(cZeroI32)}, {true, true})
                                : rawArg;
                  }
                  const u32 isLod =
                      b.constValueId((st.kind == SampleKind::Lod) ? cTrueI1 : cFalseI1);
                  const u32 fnIdx = intrinsicFnIndices[fnBase + retSuffix];
                  if (tt == core::TextureType::Cube) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, coordVec, isLod, args1,
                                        b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  } else if (isDepth) {
                    callAgg =
                        emitCall(bbIdx, fnIdx, true,
                                 {texArg, smpArg, b.constValueId(cOneI32), coordVec,
                                  b.constValueId(cTrueI1), b.constValueId(cZeroI32x2), isLod, args1,
                                  b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  } else {
                    const u32 zeroOff =
                        b.constValueId(tt == core::TextureType::Volume ? cZeroI32x3 : cZeroI32x2);
                    callAgg =
                        emitCall(bbIdx, fnIdx, true,
                                 {texArg, smpArg, coordVec, b.constValueId(cTrueI1), zeroOff, isLod,
                                  args1, b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  }
                }
                const u32 rawTexel =
                    emitInstr(bbIdx, kFuncInstExtractVal, true, {callAgg, 0u}, {true, false});
                if (isDepth) {
                  irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, rawTexel, 4u);
                } else if (isHalf && !instHalf) {
                  irValToLlvmVal[instIdx] = emitInstr(
                      bbIdx, kFuncInstCast, true, {rawTexel, f32x4Ty, kCastFpExt},
                      {true, false, false});
                } else {
                  irValToLlvmVal[instIdx] = rawTexel;
                }
              },
              [&](const Discard& d) {
                if (!d.condition.has_value()) {
                  (void)emitCall(bbIdx, intrinsicFnIndices["air.discard_fragment"], false, {});
                }
              },
              [&](const StoreOutput& so) {
                const auto outScalar = mod.outputs[so.output.id].type.scalar;
                const u32 valAbs =
                    (outScalar == ScalarType::Float16)
                        ? getValAsF16(bbIdx, so.value.id)
                        : (outScalar == ScalarType::Float32 ? getValAsF32(bbIdx, so.value.id)
                                                            : irValToLlvmVal[so.value.id]);
                const u32 fieldIdx = outFieldIndex[so.output.id];
                outAggVal = emitInstr(bbIdx, kFuncInstInsertVal, true,
                                      {outAggVal, valAbs, fieldIdx}, {true, true, false});
              },
              [&](const Phi&) {
                LlvmInstrRecord rec;
                rec.isPhi = true;
                rec.producesValue = true;
                rec.resultValueId = nextInstValId++;
                rec.phiTypeId = irTy;
                irValToLlvmVal[instIdx] = rec.resultValueId;
                deferredPhis.push_back({bbIdx, fnBlocks[bbIdx].size(), instIdx});
                fnBlocks[bbIdx].push_back(std::move(rec));
              },
              [&](const auto&) {},
          },
          inst.payload);
    }

    // Emit block terminator.
    std::visit(
        Overloaded{
            [&](const Return&) {
              if (extraVsPosField != kInvalidId) {
                outAggVal = emitInstr(bbIdx, kFuncInstInsertVal, true,
                                      {outAggVal, b.constValueId(cPosInitF32x4), extraVsPosField},
                                      {true, true, false});
              }
              if (extraFsColorField != kInvalidId) {
                outAggVal = emitInstr(bbIdx, kFuncInstInsertVal, true,
                                      {outAggVal, b.constValueId(cZeroF32x4), extraFsColorField},
                                      {true, true, false});
              }
              (void)emitInstr(bbIdx, kFuncInstRet, false, {outAggVal}, {true});
            },
            [&](const Branch& br) {
              (void)emitInstr(bbIdx, kFuncInstBr, false, {bbToEmitIdx[br.target.id]}, {false});
            },
            [&](const CondBranch& cbr) {
              (void)emitInstr(bbIdx, kFuncInstBr, false,
                              {bbToEmitIdx[cbr.thenBlock.id], bbToEmitIdx[cbr.elseBlock.id],
                               irValToLlvmVal[cbr.cond.id]},
                              {false, false, true});
            },
        },
        bb.terminator);
  }

  // Two-pass loop/forward Phi edge resolution using final LLVM value IDs & emitted BB indices.
  for (const auto& dp : deferredPhis) {
    const auto* phi = std::get_if<Phi>(&mod.instructions[dp.irInstIdx].payload);
    auto& rec = fnBlocks[dp.emitBb][dp.recIdx];
    for (const auto& [predBb, inVal] : phi->incoming) {
      const u32 predEmit = (predBb.id < bbToEmitIdx.size()) ? bbToEmitIdx[predBb.id] : kInvalidId;
      const u32 valLlvm =
          (inVal.id < irValToLlvmVal.size()) ? irValToLlvmVal[inVal.id] : kInvalidId;
      if (predEmit == kInvalidId || valLlvm == kInvalidId) {
        return std::unexpected(std::string("unresolved Phi incoming edge during AIR emission"));
      }
      rec.phiEdges.push_back({valLlvm, predEmit});
    }
  }

  if (b.constants.size() != numConstants) {
    return std::unexpected(
        std::string("internal error: constant pool grew after LLVM value ID assignment"));
  }
  std::vector<u8> rawBc = b.emitBitcode(fnBlocks, static_cast<u32>(paramTypes.size()));
  // LLVM's WriteBitcodeToFile wraps Mach-O triple bitcode (`air64-apple-macosx*`)
  // in the standard 20-byte Darwin bitcode wrapper header (magic 0x0b17c0de).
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
  fnDesc.name = entryName;
  fnDesc.stage = isVs ? MetallibStage::Vertex : MetallibStage::Fragment;
  fnDesc.airMajor = 2u;
  fnDesc.airMinor = 6u;
  fnDesc.metalMajor = 3u;
  fnDesc.metalMinor = 1u;
  fnDesc.vertexAttributes = std::move(mtlbAttrs);

  std::vector<MetallibFunctionDesc> descs{fnDesc};
  output.metallibBytes = buildMetallibContainer(bitcode, descs);
  output.hash = fnv1a64(output.metallibBytes);
  return output;
}

}  // namespace dxmt9::air
