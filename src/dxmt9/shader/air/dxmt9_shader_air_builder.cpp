// @formal-binding: domain=shader lean=Dxmt9AirValidator.BitcodeVerify
#include "shader/air/dxmt9_shader_air_internal.hpp"

#include "shader/air/dxmt9_air_bitcode_writer.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace dxmt9::air::detail {

using ::dxmt9::util::Overloaded;

u64 fnv1a64(std::span<const u8> bytes, u64 seed) {
  u64 h = seed;
  for (u8 b : bytes) {
    h ^= static_cast<u64>(b);
    h *= 1099511628211ull;
  }
  return h;
}

AirLlvmBuilder::AirLlvmBuilder() {
  voidTy = internType({kTypeVoid, {}});
  i1Ty = internType({kTypeInteger, {1u}});
  i8Ty = internType({kTypeInteger, {8u}});
  i16Ty = internType({kTypeInteger, {16u}});
  i32Ty = internType({kTypeInteger, {32u}});
  f16Ty = internType({kTypeHalf, {}});
  f32Ty = internType({kTypeFloat, {}});
  metadataTy = internType({kTypeMetadata, {}});
}

u32 AirLlvmBuilder::internType(const LlvmTypeDesc& desc) {
  for (u32 i = 0; i < types.size(); ++i) {
    if (types[i] == desc) {
      return i;
    }
  }
  const u32 id = static_cast<u32>(types.size());
  types.push_back(desc);
  return id;
}

u32 AirLlvmBuilder::getVectorTy(u32 elemTy, u32 lanes) {
  return (lanes <= 1u) ? elemTy : internType({kTypeVector, {lanes, elemTy}});
}

u32 AirLlvmBuilder::getPointerTy(u32 pointeeTy, u64 addrSpace) {
  return internType({kTypePointer, {pointeeTy, addrSpace}});
}

u32 AirLlvmBuilder::getArrayTy(u32 elemTy, u64 count) {
  return internType({kTypeArray, {count, elemTy}});
}

u32 AirLlvmBuilder::getOpaqueStructTy(const std::string& name) {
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

u32 AirLlvmBuilder::getStructTy(std::span<const u32> fields, bool packed) {
  std::vector<u64> ops;
  ops.push_back(packed ? 1u : 0u);
  for (u32 f : fields)
    ops.push_back(f);
  return internType({kTypeStructAnon, std::move(ops)});
}

u32 AirLlvmBuilder::getFunctionTy(u32 retTy, std::span<const u32> params) {
  std::vector<u64> ops;
  ops.push_back(0u);
  ops.push_back(retTy);
  for (u32 p : params)
    ops.push_back(p);
  return internType({kTypeFunction, std::move(ops)});
}

u32 AirLlvmBuilder::addSection(std::string name) {
  for (size_t i = 0; i < sections.size(); ++i) {
    if (sections[i] == name) return static_cast<u32>(i + 1u);
  }
  sections.push_back(std::move(name));
  return static_cast<u32>(sections.size());
}

u32 AirLlvmBuilder::addGlobalVar(LlvmGlobalVar gv) {
  const u32 idx = static_cast<u32>(globals.size());
  globals.push_back(std::move(gv));
  return idx;
}

u32 AirLlvmBuilder::addFunction(std::string name, u32 fnTypeId, bool isProto, u32 paramAttrIdx) {
  const u32 idx = static_cast<u32>(functions.size());
  functions.push_back(LlvmFunctionDecl{std::move(name), fnTypeId, isProto, paramAttrIdx, idx});
  return idx;
}

u32 AirLlvmBuilder::getOrAddConstNull(u32 typeId) {
  const std::string key = "null:" + std::to_string(typeId);
  if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
  const u32 id = static_cast<u32>(constants.size());
  constants.push_back({typeId, LlvmConstNull{}});
  return constCache_[key] = id;
}

u32 AirLlvmBuilder::getOrAddConstUndef(u32 typeId) {
  const std::string key = "undef:" + std::to_string(typeId);
  if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
  const u32 id = static_cast<u32>(constants.size());
  constants.push_back({typeId, LlvmConstUndef{}});
  return constCache_[key] = id;
}

u32 AirLlvmBuilder::getOrAddConstInt(u32 typeId, i64 val) {
  const std::string key = "int:" + std::to_string(typeId) + ":" + std::to_string(val);
  if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
  const u32 id = static_cast<u32>(constants.size());
  constants.push_back({typeId, LlvmConstInt{val}});
  return constCache_[key] = id;
}

u32 AirLlvmBuilder::getOrAddConstFloat(float val) {
  const u32 bits = std::bit_cast<u32>(val);
  const std::string key = "f32:" + std::to_string(bits);
  if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
  const u32 id = static_cast<u32>(constants.size());
  constants.push_back({f32Ty, LlvmConstFloat{bits}});
  return constCache_[key] = id;
}

u32 AirLlvmBuilder::getOrAddConstFloatVec(std::span<const float> elems) {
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

u32 AirLlvmBuilder::getOrAddConstHalf(u16 halfBits) {
  const std::string key = "f16:" + std::to_string(halfBits);
  if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
  const u32 id = static_cast<u32>(constants.size());
  constants.push_back({f16Ty, LlvmConstFloat{static_cast<u32>(halfBits)}});
  return constCache_[key] = id;
}

u32 AirLlvmBuilder::getOrAddConstHalfVec(std::span<const u16> elems) {
  const u32 vecTy = getVectorTy(f16Ty, static_cast<u32>(elems.size()));
  std::vector<u32> elemConstIds;
  std::string key = "hv:" + std::to_string(vecTy);
  for (u16 h : elems) {
    const u32 cid = getOrAddConstHalf(h);
    elemConstIds.push_back(cid);
    key += ":" + std::to_string(cid);
  }
  if (auto it = constCache_.find(key); it != constCache_.end()) return it->second;
  const u32 id = static_cast<u32>(constants.size());
  constants.push_back({vecTy, LlvmConstAggregate{std::move(elemConstIds)}});
  return constCache_[key] = id;
}

u32 AirLlvmBuilder::getOrAddConstIntVec(std::span<const i32> elems) {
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

u32 AirLlvmBuilder::mdString(std::string s) {
  if (auto it = mdStrCache_.find(s); it != mdStrCache_.end()) return it->second;
  const u32 id = static_cast<u32>(metadata.size());
  metadata.push_back({LlvmMdString{s}});
  return mdStrCache_[std::move(s)] = id;
}

u32 AirLlvmBuilder::mdBool(bool v) {
  const u32 cid = getOrAddConstInt(i1Ty, v ? 1 : 0);
  const u32 id = static_cast<u32>(metadata.size());
  metadata.push_back({LlvmMdValue{i1Ty, cid}});
  return id;
}

u32 AirLlvmBuilder::mdInt32(u32 v) {
  const u32 cid = getOrAddConstInt(i32Ty, static_cast<i64>(v));
  const u32 id = static_cast<u32>(metadata.size());
  metadata.push_back({LlvmMdValue{i32Ty, cid}});
  return id;
}

u32 AirLlvmBuilder::mdGlobal(u32 gvIndex) {
  const u32 gvPtrTy = getPointerTy(globals[gvIndex].valueTypeId, globals[gvIndex].addrSpace);
  const u32 id = static_cast<u32>(metadata.size());
  metadata.push_back({LlvmMdValue{gvPtrTy, 0x40000000u | gvIndex}});
  return id;
}

u32 AirLlvmBuilder::mdFunction(u32 fnIndex) {
  const u32 fnPtrTy = getPointerTy(functions[fnIndex].fnTypeId, 0ull);
  const u32 id = static_cast<u32>(metadata.size());
  metadata.push_back({LlvmMdValue{fnPtrTy, 0x80000000u | fnIndex}});
  return id;
}

u32 AirLlvmBuilder::mdTuple(std::vector<u32> elementMdIds) {
  std::vector<u32> encoded;
  encoded.reserve(elementMdIds.size());
  for (u32 id : elementMdIds)
    encoded.push_back(id + 1u);
  const u32 id = static_cast<u32>(metadata.size());
  metadata.push_back({LlvmMdNode{std::move(encoded)}});
  return id;
}

std::vector<u8> AirLlvmBuilder::emitBitcode(
    std::span<const std::vector<LlvmInstrRecord>> functionBodies, u32 entryNumParams) {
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

  // Build string table for v2 module global & function names.
  std::string strtab;
  std::vector<std::pair<u64, u64>> gvStrSlices(globals.size());
  for (size_t i = 0; i < globals.size(); ++i) {
    const u64 off = strtab.size();
    const u64 len = globals[i].name.size();
    strtab += globals[i].name;
    gvStrSlices[i] = {off, len};
  }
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

  // Section names (`MODULE_CODE_SECTIONNAME`).
  for (const auto& sec : sections) {
    w.emitUnabbrevStringRecord(kModuleSectionName, sec);
  }

  // Global variables (`MODULE_CODE_GLOBALVAR`), preceding functions in value table.
  for (size_t i = 0; i < globals.size(); ++i) {
    const auto& gv = globals[i];
    const u64 flags =
        (gv.addrSpace << 2u) | 2ull /* explicitType */ | (gv.isConstant ? 1ull : 0ull);
    const u64 initValId = static_cast<u64>(constValueId(gv.initConstIdx)) + 1ull;
    const u64 ops[] = {
        gvStrSlices[i].first,
        gvStrSlices[i].second,
        gv.valueTypeId,
        flags,
        initValId,
        3u,  // InternalLinkage
        gv.alignEnc,
        gv.sectionIdx,
        0u,  // visibility = Default
        0u,  // thread_local = NotThreadLocal
        1u,  // unnamed_addr = Global
        gv.externallyInitialized ? 1u : 0u,
        0u,  // dllstorageclass
        0u,  // comdat
        0u,  // attributes
        1u,  // preemption_specifier = dso_local
    };
    w.emitUnabbrevRecord(kModuleGlobalVar, ops);
  }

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
                     const u64 enc = (ci.val >= 0)
                                         ? (static_cast<u64>(ci.val) << 1u)
                                         : (((0ull - static_cast<u64>(ci.val)) << 1u) | 1ull);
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
  u32 nextValId =
      static_cast<u32>(globals.size() + functions.size() + constants.size()) + entryNumParams;
  for (const auto& bbInsts : functionBodies) {
    for (const auto& inst : bbInsts) {
      if (inst.isPhi) {
        // Format: [typeId, (val_rel_signed, bbIdx)...]
        std::vector<u64> phiOps;
        phiOps.push_back(inst.phiTypeId);
        for (const auto& [absVal, bbIdx] : inst.phiEdges) {
          const i64 rel = static_cast<i64>(nextValId) - static_cast<i64>(absVal);
          const u64 zz =
              (rel >= 0) ? (static_cast<u64>(rel) << 1u) : ((static_cast<u64>(-rel) << 1u) | 1ull);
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
    std::visit(
        Overloaded{
            [&](const LlvmMdString& ms) { w.emitUnabbrevStringRecord(kMdStringOld, ms.str); },
            [&](const LlvmMdValue& mv) {
              u32 absVal = 0u;
              if ((mv.valId & 0x80000000u) != 0u) {
                absVal = functionValueId(mv.valId & 0x3fffffffu);
              } else if ((mv.valId & 0x40000000u) != 0u) {
                absVal = globalValueId(mv.valId & 0x3fffffffu);
              } else {
                absVal = constValueId(mv.valId);
              }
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

}  // namespace dxmt9::air::detail
