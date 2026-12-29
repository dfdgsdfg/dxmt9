import Dxmt9AirValidator.AirLang
import Dxmt9AirValidator.BitcodeDecode

/-!
# Certified Direct AIR — Binary `.metallib` ↔ `AirModule` Round-Trip Verifier

Independently decodes the emitted `.metallib` binary via `BitcodeDecode` and verifies
MTLB container metadata (`OFFT`/`VERS`/`VATT`/`VATY`/`CNST`/privateMeta), LLVM types,
globals, entry signature, return struct, AIR named metadata (`!air.version`,
`!air.language_version`, `!air.compile_options`, `!air.function_constants`,
`!air.vertex`/`!air.fragment` `outMds`/`inMds`), constants, and instructions
against the validated `AirModule`. Closes the `AirBuilder -> LLVM 3.2 Bitcode`
serialization TCB gap (`1.4`).
-/

namespace Dxmt9AirValidator

-- ============================================================================
-- 1. Strict LLVM Type Predicates (Zero Panics, Zero Wildcard Collapses)
-- ============================================================================

private def isVoidTy (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 2 && td.ops.isEmpty
  | none => false

private def isI1Ty (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 7 && td.ops == [1]
  | none => false

private def isI8Ty (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 7 && td.ops == [8]
  | none => false

private def isI16Ty (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 7 && td.ops == [16]
  | none => false

private def isI32Ty (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 7 && td.ops == [32]
  | none => false

private def isF16Ty (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 10 && td.ops.isEmpty
  | none => false

private def isF32Ty (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 3 && td.ops.isEmpty
  | none => false

private def isVecOf (types : Array DecodedBcType) (elemPred : Nat → Bool)
    (lanes tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td =>
    td.code == 12 &&
    match td.ops with
    | [l, e] => l == lanes && lanes ≥ 2 && lanes ≤ 4 && elemPred e
    | _ => false
  | none => false

private def isScalarOrVecOf (types : Array DecodedBcType) (elemPred : Nat → Bool)
    (lanes tyId : Nat) : Bool :=
  if lanes ≤ 1 then elemPred tyId else isVecOf types elemPred lanes tyId

private def isF32x4Ty (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  isVecOf types (isF32Ty types) 4 tyId

private def isPtrOf (types : Array DecodedBcType) (pointeePred : Nat → Bool)
    (addrSpace tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td =>
    td.code == 8 &&
    match td.ops with
    | [pTy, as] => as == addrSpace && pointeePred pTy
    | _ => false
  | none => false

private def isOpaqueStruct (types : Array DecodedBcType) (expectedName : String)
    (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 6 && td.structName == some expectedName
  | none => false

private def isArrayOfF32x4 (types : Array DecodedBcType) (arrTyId : Nat) : Option Nat :=
  match types[arrTyId]? with
  | some td =>
    if td.code == 11 then
      match td.ops with
      | [cnt, elemTy] => if cnt > 0 && isF32x4Ty types elemTy then some cnt else none
      | _ => none
    else none
  | none => none

private def isValidScalarValTy (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  isI1Ty types tyId || isI8Ty types tyId || isI16Ty types tyId ||
  isI32Ty types tyId || isF16Ty types tyId || isF32Ty types tyId

private def isValidScalarOrVecTy (types : Array DecodedBcType) (lanes tyId : Nat) : Bool :=
  isScalarOrVecOf types (isValidScalarValTy types) lanes tyId

private def isValidNonVoidValTy (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td =>
    if td.code == 2 || td.code == 16 then false
    else if isValidScalarValTy types tyId then true
    else if td.code == 12 then
      match td.ops with
      | [l, e] => l ≥ 2 && l ≤ 4 && isValidScalarValTy types e
      | _ => false
    else if td.code == 8 then
      match td.ops with
      | [pTy, as] => (as == 0 || as == 1 || as == 2) &&
        (isValidScalarValTy types pTy || isF32x4Ty types pTy ||
         (isArrayOfF32x4 types pTy).isSome)
      | _ => false
    else if td.code == 18 then
      match td.ops with
      | _packed :: fs => !fs.isEmpty
      | [] => false
    else false
  | none => false

private def isValidOutputFieldTy (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  isF32x4Ty types tyId || isVecOf types (isF16Ty types) 4 tyId ||
  isF32Ty types tyId || isF16Ty types tyId || isI32Ty types tyId

private def irOutputTypeMatchesBc (types : Array DecodedBcType) (ty : ValueType)
    (tyId : Nat) : Bool :=
  match ty.scalar with
  | .float32 => isScalarOrVecOf types (isF32Ty types) ty.lanes tyId
  | .float16 => isScalarOrVecOf types (isF16Ty types) ty.lanes tyId
  | .int32 | .uint32 => isScalarOrVecOf types (isI32Ty types) ty.lanes tyId
  | .bool => isScalarOrVecOf types (isI1Ty types) ty.lanes tyId
  | .void => false

private def bcDecodeCastType? (types : Array DecodedBcType) (cop tyId : Nat) : Option (Nat × Nat) :=
  match types[tyId]? with
  | none => none
  | some td =>
    if td.code == 8 then
      if cop != 11 then none
      else match td.ops with
        | [pTy, as] =>
          let ok := (as == 1 && (isF32Ty types pTy || isI32Ty types pTy ||
                                 isI16Ty types pTy || isF16Ty types pTy || isI8Ty types pTy)) ||
                    (as == 2 && isF32Ty types pTy)
          if ok then some (0, 1) else none
        | _ => none
    else
      let (lanes, elemTy) :=
        if td.code == 12 then
          match td.ops with
          | [l, e] => (l, e)
          | _ => (0, tyId)
        else (1, tyId)
      if lanes < 1 || lanes > 4 then none
      else if isI1Ty types elemTy then some (1, lanes)
      else if isI32Ty types elemTy then some (2, lanes)
      else if isF16Ty types elemTy then some (4, lanes)
      else if isF32Ty types elemTy then some (5, lanes)
      else none

private def bcDecodeLoadType? (types : Array DecodedBcType) (tyId align : Nat) :
    Option (Bool × Nat) :=
  if isF32Ty types tyId && (align == 1 || align == 3) then some (true, 0)
  else if isI32Ty types tyId && (align == 1 || align == 3) then some (true, 1)
  else if isF16Ty types tyId && align == 1 then some (true, 2)
  else if isI8Ty types tyId && align == 1 then some (true, 3)
  else if isI16Ty types tyId && align == 1 then some (true, 4)
  else if isF32x4Ty types tyId && align == 5 then some (false, 0)
  else none

-- ============================================================================
-- 2. Stage / Slot / Type Tables Matching `dxmt9_shader_air_emitter.cpp`
-- ============================================================================

private def vsDirectBankMetalSlot (bank : Nat) : Nat :=
  if bank == 0 then 21
  else if bank == 1 then 2
  else if bank == 2 then 4
  else if bank == 3 then 29
  else if bank == 4 then 22
  else if bank == 5 then 23
  else if bank == 6 then 24
  else if bank == 7 then 25
  else if bank == 8 then 26
  else if bank == 9 then 27
  else if bank == 10 then 28
  else 21

private def psDirectBankMetalSlot (bank : Nat) : Nat := 6 + bank

private def expectedTexStructName (texType : TexType) (isDepth : Bool) : String :=
  if isDepth then "struct._depth_2d_t"
  else match texType with
    | .cube => "struct._texture_cube_t"
    | .volume => "struct._texture_3d_t"
    | .twoD | .array2D => "struct._texture_2d_t"

private def expectedTexArgTypeName (texType : TexType) (isDepth isHalf : Bool) : String :=
  if isDepth then "depth2d<float, access::sample>"
  else match texType with
    | .cube => if isHalf then "texturecube<half, access::sample>" else "texturecube<float, access::sample>"
    | .volume => if isHalf then "texture3d<half, access::sample>" else "texture3d<float, access::sample>"
    | .twoD | .array2D => if isHalf then "texture2d<half, access::sample>" else "texture2d<float, access::sample>"

private def expectedStageInArgTypeName (d3dType : Option Nat) : String :=
  match d3dType with
  | some 5 => "uint4"
  | some 6 => "int2"
  | some 7 => "int4"
  | some 13 => "uint"
  | some 15 => "half2"
  | some 16 => "half4"
  | _ => "float4"

private def expectedStageInMtlDataType (d3dType : Option Nat) : Nat :=
  match d3dType with
  | some 5 => 36
  | some 6 => 30
  | some 7 => 32
  | some 13 => 33
  | some 15 => 17
  | some 16 => 19
  | _ => 6

-- ============================================================================
-- 3. Globals, Entry Signature, Return Struct & Constants Verification
-- ============================================================================

private def bcConstTypeId? : Option DecodedBcConst → Option Nat
  | some (.cNull t) | some (.cUndef t) | some (.cInt t _)
  | some (.cFloat t _) | some (.cAgg t _) => some t
  | none => none

private def lookupBcConst (bc : DecodedBcModule) (absValId : Nat) : Option DecodedBcConst :=
  let cBase := bc.globals.size + bc.functions.size
  if absValId < cBase then none else bc.constants[absValId - cBase]?

private def verifyBcGlobalsList (bc : DecodedBcModule) (air : AirModule) :
    Nat → Except String Unit
  | 0 => .ok ()
  | k + 1 =>
    let i := bc.globals.size - (k + 1)
    match bc.globals[i]?, air.globals[i]? with
    | some g, some (some fcId) =>
      let expName := match fcId with
        | .alphaTestEnable => "dxmt9_fc_alpha_test.MTL_FC_INIT_1_j"
        | .fogEnable => "dxmt9_fc_fog.MTL_FC_INIT_2_j"
      let secOk := g.sectionIdx > 0 && bc.sections[g.sectionIdx - 1]? == some "air.fc_initializer"
      let initOk := match lookupBcConst bc g.initValId with
        | some (.cUndef t) => isI32Ty bc.types t
        | _ => false
      if g.name != expName then
        .error s!"bitcode global[{i}] name mismatch ('{g.name}' != '{expName}')"
      else if !isI32Ty bc.types g.valueTypeId then
        .error s!"bitcode global[{i}] type is not i32"
      else if g.flags != 11 || g.alignEnc != 3 || g.linkage != 3 ||
              g.unnamedAddr != 1 || !g.externallyInitialized || g.preemption != 1 then
        .error s!"bitcode global[{i}] flags/linkage/align mismatch"
      else if !secOk then
        .error s!"bitcode global[{i}] section is not air.fc_initializer"
      else if !initOk then
        .error s!"bitcode global[{i}] initializer is not undef i32"
      else
        verifyBcGlobalsList bc air k
    | _, _ => .error s!"bitcode global[{i}] missing or unexpected"

private def verifyBcGlobals (bc : DecodedBcModule) (air : AirModule) : Except String Unit :=
  if bc.globals.size != air.numGlobals || air.globals.size != air.numGlobals then
    .error s!"bitcode globals count mismatch ({bc.globals.size} vs {air.numGlobals})"
  else
    verifyBcGlobalsList bc air bc.globals.size

private def paramTypeMatchesRole (types : Array DecodedBcType) (isVs : Bool)
    (tyId : Nat) (role : AirParamRole) : Bool :=
  match role with
  | .input _ kindTag lanes d3dType =>
    if isVs then
      match d3dType with
      | some 5 | some 7 => isVecOf types (isI32Ty types) 4 tyId
      | some 6 => isVecOf types (isI32Ty types) 2 tyId
      | some 13 => isI32Ty types tyId
      | some 15 => isVecOf types (isF16Ty types) 2 tyId
      | some 16 => isVecOf types (isF16Ty types) 4 tyId
      | _ => isScalarOrVecOf types (isF32Ty types) lanes tyId
    else
      match kindTag with
      | 1 => isF32x4Ty types tyId
      | 2 => isI1Ty types tyId
      | 3 => isVecOf types (isF32Ty types) 2 tyId
      | 4 => isF32x4Ty types tyId
      | 5 => isF32Ty types tyId
      | 0 => isScalarOrVecOf types (fun e => isF32Ty types e || isF16Ty types e ||
                                              isI32Ty types e || isI1Ty types e) lanes tyId
      | _ => false
  | .tileColor _ => isF32x4Ty types tyId
  | .rawStream _ => isPtrOf types (isI8Ty types) 1 tyId
  | .vertexId | .instanceId => isI32Ty types tyId
  | .constBuf | .constBank _ | .runtimeUniform _ => isPtrOf types (isF32x4Ty types) 2 tyId
  | .texture _ isDepth _ _ texType =>
    isPtrOf types (isOpaqueStruct types (expectedTexStructName texType isDepth)) 1 tyId
  | .sampler _ =>
    isPtrOf types (isOpaqueStruct types "struct._sampler_t") 2 tyId

private def verifyParamTypesList (types : Array DecodedBcType) (isVs : Bool) :
    List (Nat × AirParamRole) → Nat → Except String Unit
  | [], _ => .ok ()
  | (tyId, role) :: rest, idx =>
    if paramTypeMatchesRole types isVs tyId role then
      verifyParamTypesList types isVs rest (idx + 1)
    else
      .error s!"bitcode entry param[{idx}] type mismatch for role"

private def verifyExpIrOutputs (types : Array DecodedBcType) (outFieldTys : List Nat)
    (expIr : IrModule) : Except String Unit :=
  let rec go : List IrOutputInfo → Except String Unit
    | [] =>
      let posOk := match expIr.extraVsPosField with
        | none => true
        | some idx => match outFieldTys[idx]? with
          | some ft => isF32x4Ty types ft
          | none => false
      let colOk := match expIr.extraFsColorField with
        | none => true
        | some idx => match outFieldTys[idx]? with
          | some ft => isF32x4Ty types ft
          | none => false
      if !posOk then .error "bitcode extraVsPosField type is not f32x4"
      else if !colOk then .error "bitcode extraFsColorField type is not f32x4"
      else .ok ()
    | o :: rest =>
      match outFieldTys[o.outFieldIdx]? with
      | some ft =>
        if irOutputTypeMatchesBc types o.ty ft then go rest
        else .error s!"bitcode output field[{o.outFieldIdx}] type mismatch"
      | none => .error s!"bitcode output field[{o.outFieldIdx}] OOB"
  go expIr.outputs.toList

private def checkConstEq (types : Array DecodedBcType) (bcConsts : Array DecodedBcConst)
    (outStructTyId cBase : Nat) (bcC : DecodedBcConst) (airC : AirConst) : Bool :=
  match bcC, airC with
  | .cNull tyId, .cNull => isValidNonVoidValTy types tyId
  | .cUndef tyId, .cUndef lanes =>
    if lanes == 0 then tyId == outStructTyId
    else isValidScalarOrVecTy types lanes tyId
  | .cInt tyId z, .cInt w isBool =>
    (-2147483648 : Int) ≤ z && z ≤ 4294967295 && intToU32 z == w &&
    (if isBool then isI1Ty types tyId else isI32Ty types tyId)
  | .cFloat tyId bits, .cF32 airBits => isF32Ty types tyId && bits == airBits
  | .cFloat tyId bits, .cF16 airBits => isF16Ty types tyId && bits == airBits.toUInt32
  | .cAgg tyId absIds, .cAgg airElemIds =>
    match types[tyId]? with
    | some td =>
      td.code == 12 &&
      match td.ops with
      | [n, elemTy] =>
        n == absIds.length && absIds.length == airElemIds.length &&
        (isF32Ty types elemTy || isF16Ty types elemTy || isI32Ty types elemTy) &&
        (absIds.zip airElemIds).all fun (absId, cIdx) =>
          absId == cBase + cIdx && bcConstTypeId? bcConsts[cIdx]? == some elemTy
      | _ => false
    | none => false
  | _, _ => false

private def verifyBcConstantsFrom (types : Array DecodedBcType)
    (outStructTyId cBase : Nat) (bcConsts : Array DecodedBcConst) (airConsts : Array AirConst) :
    Nat → Nat → Except String Unit
  | 0, _ => .ok ()
  | fuel + 1, i =>
    match bcConsts[i]?, airConsts[i]? with
    | some bcC, some airC =>
      if checkConstEq types bcConsts outStructTyId cBase bcC airC then
        verifyBcConstantsFrom types outStructTyId cBase bcConsts airConsts fuel (i + 1)
      else
        .error s!"bitcode constant[{i}] mismatch"
    | _, _ => .error s!"bitcode constant[{i}] OOB"

def verifyBcConstants (types : Array DecodedBcType) (outStructTyId cBase : Nat)
    (bcConsts : Array DecodedBcConst) (airConsts : Array AirConst) : Except String Unit :=
  if bcConsts.size != airConsts.size then
    .error s!"bitcode constants count mismatch ({bcConsts.size} != {airConsts.size})"
  else
    verifyBcConstantsFrom types outStructTyId cBase bcConsts airConsts bcConsts.size 0

-- ============================================================================
-- 4. Full AIR Named Metadata & MTLB VATT/VATY/CNST Verification
-- ============================================================================

private def resolveMdNode (bc : DecodedBcModule) (mdId : Nat) : Option (List Nat) :=
  match bc.metadata[mdId]? with
  | some (.node ops) => some ops
  | _ => none

private def resolveMdElemStr (bc : DecodedBcModule) (mdPlus1 : Nat) : Option String :=
  if mdPlus1 == 0 then none
  else match bc.metadata[mdPlus1 - 1]? with
    | some (.str s) => some s
    | _ => none

private def resolveMdElemI32 (bc : DecodedBcModule) (mdPlus1 : Nat) : Option Nat :=
  if mdPlus1 == 0 then none
  else match bc.metadata[mdPlus1 - 1]? with
    | some (.val ty absV) =>
      if !isI32Ty bc.types ty then none
      else match lookupBcConst bc absV with
        | some (.cInt cty z) =>
          if isI32Ty bc.types cty && z ≥ 0 then some z.toNat else none
        | _ => none
    | _ => none

private def resolveMdElemBool (bc : DecodedBcModule) (mdPlus1 : Nat) : Option Bool :=
  if mdPlus1 == 0 then none
  else match bc.metadata[mdPlus1 - 1]? with
    | some (.val ty absV) =>
      if !isI1Ty bc.types ty then none
      else match lookupBcConst bc absV with
        | some (.cInt cty z) =>
          if isI1Ty bc.types cty then
            if z == 0 then some false else if z == 1 then some true else none
          else none
        | _ => none
    | _ => none

private def resolveMdElemNode (bc : DecodedBcModule) (mdPlus1 : Nat) : Option (List Nat) :=
  if mdPlus1 == 0 then none
  else resolveMdNode bc (mdPlus1 - 1)

private def resolveMdElemGlobal (bc : DecodedBcModule) (mdPlus1 : Nat) : Option Nat :=
  if mdPlus1 == 0 then none
  else match bc.metadata[mdPlus1 - 1]? with
    | some (.val ty absV) =>
      if absV < bc.globals.size then
        match bc.globals[absV]? with
        | some g =>
          if isPtrOf bc.types (fun p => p == g.valueTypeId) 2 ty then some absV else none
        | none => none
      else none
    | _ => none

private def checkOutMdElem (bc : DecodedBcModule) (isVs : Bool)
    (mdPlus1 fieldTy : Nat) : Bool :=
  match resolveMdElemNode bc mdPlus1 with
  | none => false
  | some ops =>
    if isVs then
      match ops with
      | [s0, s1, s2, s3, s4, s5] =>
        match resolveMdElemStr bc s0, resolveMdElemStr bc s1, resolveMdElemStr bc s2,
              resolveMdElemStr bc s3, resolveMdElemStr bc s4, resolveMdElemStr bc s5 with
        | some "air.position", some "air.invariant", some "air.arg_type_name",
          some "float4", some "air.arg_name", some _ => isF32x4Ty bc.types fieldTy
        | some "air.vertex_output", some locStr, some "air.arg_type_name",
          some tn, some "air.arg_name", some _ =>
          locStr.startsWith "user(locn" && locStr.endsWith ")" &&
          ((tn == "float" && isF32Ty bc.types fieldTy) ||
           (tn == "float4" && isF32x4Ty bc.types fieldTy))
        | _, _, _, _, _, _ => false
      | [s0, s1, s2, s3, s4] =>
        match resolveMdElemStr bc s0, resolveMdElemStr bc s1, resolveMdElemStr bc s2,
              resolveMdElemStr bc s3, resolveMdElemStr bc s4 with
        | some "air.position", some "air.arg_type_name", some "float4",
          some "air.arg_name", some _ => isF32x4Ty bc.types fieldTy
        | some "air.point_size", some "air.arg_type_name", some "float",
          some "air.arg_name", some _ => isF32Ty bc.types fieldTy
        | some "air.clip_distance", some "air.arg_type_name", some "float",
          some "air.arg_name", some _ => isF32Ty bc.types fieldTy
        | _, _, _, _, _ => false
      | _ => false
    else
      match ops with
      | [s0, r1, r2, s3, s4, s5, s6] =>
        match resolveMdElemStr bc s0, resolveMdElemStr bc s3, resolveMdElemStr bc s4,
              resolveMdElemStr bc s5, resolveMdElemStr bc s6 with
        | some "air.render_target", some "air.arg_type_name", some tn,
          some "air.arg_name", some _ =>
          match resolveMdElemI32 bc r1, resolveMdElemI32 bc r2 with
          | some rt, some 0 =>
            rt < 4 &&
            ((tn == "float4" && isF32x4Ty bc.types fieldTy) ||
             (tn == "half4" && isVecOf bc.types (isF16Ty bc.types) 4 fieldTy))
          | _, _ => false
        | some "air.depth", some "air.arg_type_name", some "float",
          some "air.arg_name", some _ =>
          resolveMdElemStr bc r1 == some "air.depth_qualifier" &&
          resolveMdElemStr bc r2 == some "air.any" &&
          isF32Ty bc.types fieldTy
        | _, _, _, _, _ => false
      | [s0, s1, s2, s3, s4] =>
        resolveMdElemStr bc s0 == some "air.sample_mask" &&
        resolveMdElemStr bc s1 == some "air.arg_type_name" &&
        resolveMdElemStr bc s2 == some "uint" &&
        resolveMdElemStr bc s3 == some "air.arg_name" &&
        (resolveMdElemStr bc s4).isSome &&
        isI32Ty bc.types fieldTy
      | _ => false

private def checkInMdElem (bc : DecodedBcModule) (isVs : Bool) (pIdx mdPlus1 : Nat)
    (role : AirParamRole) : Except String (Option DecodedMetallibAttr) :=
  match resolveMdElemNode bc mdPlus1 with
  | none => .error s!"air inMds[{pIdx}] is not a metadata node"
  | some ops =>
    match ops with
    | pIdMd :: rest =>
      if resolveMdElemI32 bc pIdMd != some pIdx then
        .error s!"air inMds[{pIdx}] param index mismatch"
      else
        match role with
        | .input iid kindTag lanes d3dType =>
          if isVs then
            match rest with
            | [k1, k2, locMd, oneMd, tnK, tnV, nmK, nmV] =>
              let expTn := expectedStageInArgTypeName d3dType
              let expNm := s!"in{iid}"
              match resolveMdElemI32 bc locMd with
              | some loc =>
                if resolveMdElemStr bc k1 == some "air.vertex_input" &&
                   resolveMdElemStr bc k2 == some "air.location_index" &&
                   resolveMdElemI32 bc oneMd == some 1 &&
                   resolveMdElemStr bc tnK == some "air.arg_type_name" &&
                   resolveMdElemStr bc tnV == some expTn &&
                   resolveMdElemStr bc nmK == some "air.arg_name" &&
                   resolveMdElemStr bc nmV == some expNm then
                  .ok (some { name := expNm, location := loc, active := true,
                              typeCode := expectedStageInMtlDataType d3dType })
                else
                  .error s!"air VS inMds[{pIdx}] vertex_input metadata mismatch"
              | none => .error s!"air VS inMds[{pIdx}] missing location_index"
            | _ => .error s!"air VS inMds[{pIdx}] malformed tuple"
          else
            match kindTag with
            | 1 =>
              match rest with
              | [k1, k2, k3, tnK, tnV, nmK, _nmV] =>
                if resolveMdElemStr bc k1 == some "air.position" &&
                   resolveMdElemStr bc k2 == some "air.center" &&
                   resolveMdElemStr bc k3 == some "air.no_perspective" &&
                   resolveMdElemStr bc tnK == some "air.arg_type_name" &&
                   resolveMdElemStr bc tnV == some "float4" &&
                   resolveMdElemStr bc nmK == some "air.arg_name" then
                  .ok none
                else .error s!"air PS inMds[{pIdx}] vpos metadata mismatch"
              | _ => .error s!"air PS inMds[{pIdx}] vpos tuple malformed"
            | 2 =>
              match rest with
              | [k1, tnK, tnV, nmK, _nmV] =>
                if resolveMdElemStr bc k1 == some "air.front_facing" &&
                   resolveMdElemStr bc tnK == some "air.arg_type_name" &&
                   resolveMdElemStr bc tnV == some "bool" &&
                   resolveMdElemStr bc nmK == some "air.arg_name" then
                  .ok none
                else .error s!"air PS inMds[{pIdx}] front_facing metadata mismatch"
              | _ => .error s!"air PS inMds[{pIdx}] front_facing tuple malformed"
            | 3 =>
              match rest with
              | [k1, tnK, tnV, nmK, _nmV] =>
                if resolveMdElemStr bc k1 == some "air.point_coord" &&
                   resolveMdElemStr bc tnK == some "air.arg_type_name" &&
                   resolveMdElemStr bc tnV == some "float2" &&
                   resolveMdElemStr bc nmK == some "air.arg_name" then
                  .ok none
                else .error s!"air PS inMds[{pIdx}] point_coord metadata mismatch"
              | _ => .error s!"air PS inMds[{pIdx}] point_coord tuple malformed"
            | 0 | 4 | 5 =>
              let expTn := if kindTag == 5 || (kindTag == 0 && lanes == 1) then "float" else "float4"
              match rest with
              | [k1, locMd, fltMd, tnK, tnV, nmK, _nmV] =>
                let locOk := match resolveMdElemStr bc locMd with
                  | some s => s.startsWith "user(locn" && s.endsWith ")"
                  | none => false
                if resolveMdElemStr bc k1 == some "air.fragment_input" && locOk &&
                   resolveMdElemStr bc fltMd == some "air.flat" &&
                   resolveMdElemStr bc tnK == some "air.arg_type_name" &&
                   resolveMdElemStr bc tnV == some expTn &&
                   resolveMdElemStr bc nmK == some "air.arg_name" then
                  .ok none
                else .error s!"air PS inMds[{pIdx}] flat fragment_input mismatch"
              | [k1, locMd, cenMd, pspMd, tnK, tnV, nmK, _nmV] =>
                let locOk := match resolveMdElemStr bc locMd with
                  | some s => s.startsWith "user(locn" && s.endsWith ")"
                  | none => false
                let cenOk := resolveMdElemStr bc cenMd == some "air.center" ||
                             resolveMdElemStr bc cenMd == some "air.centroid"
                if resolveMdElemStr bc k1 == some "air.fragment_input" && locOk && cenOk &&
                   resolveMdElemStr bc pspMd == some "air.perspective" &&
                   resolveMdElemStr bc tnK == some "air.arg_type_name" &&
                   resolveMdElemStr bc tnV == some expTn &&
                   resolveMdElemStr bc nmK == some "air.arg_name" then
                  .ok none
                else .error s!"air PS inMds[{pIdx}] perspective fragment_input mismatch"
              | _ => .error s!"air PS inMds[{pIdx}] fragment_input tuple malformed"
            | _ => .error s!"air PS inMds[{pIdx}] invalid kindTag {kindTag}"
        | .tileColor slot =>
          match rest with
          | [k1, slotMd, tnK, tnV, nmK, _nmV] =>
            if resolveMdElemStr bc k1 == some "air.render_target" &&
               resolveMdElemI32 bc slotMd == some slot &&
               resolveMdElemStr bc tnK == some "air.arg_type_name" &&
               resolveMdElemStr bc tnV == some "float4" &&
               resolveMdElemStr bc nmK == some "air.arg_name" then
              .ok none
            else .error s!"air inMds[{pIdx}] tileColor({slot}) metadata mismatch"
          | _ => .error s!"air inMds[{pIdx}] tileColor tuple malformed"
        | .rawStream s =>
          let expSlot := if s == 0 then 1 else 5 + s
          match rest with
          | [k1, k2, slotMd, oneMd, rdMd, asK, asV, szK, szV, alK, alV, tnK, tnV, nmK, _nmV] =>
            if resolveMdElemStr bc k1 == some "air.buffer" &&
               resolveMdElemStr bc k2 == some "air.location_index" &&
               resolveMdElemI32 bc slotMd == some expSlot &&
               resolveMdElemI32 bc oneMd == some 1 &&
               resolveMdElemStr bc rdMd == some "air.read" &&
               resolveMdElemStr bc asK == some "air.address_space" &&
               resolveMdElemI32 bc asV == some 1 &&
               resolveMdElemStr bc szK == some "air.arg_type_size" &&
               resolveMdElemI32 bc szV == some 1 &&
               resolveMdElemStr bc alK == some "air.arg_type_align_size" &&
               resolveMdElemI32 bc alV == some 1 &&
               resolveMdElemStr bc tnK == some "air.arg_type_name" &&
               resolveMdElemStr bc tnV == some "uchar" &&
               resolveMdElemStr bc nmK == some "air.arg_name" then
              .ok none
            else .error s!"air inMds[{pIdx}] rawStream({s}) metadata mismatch"
          | _ => .error s!"air inMds[{pIdx}] rawStream tuple malformed"
        | .vertexId =>
          match rest with
          | [k1, tnK, tnV, nmK, _nmV] =>
            if resolveMdElemStr bc k1 == some "air.vertex_id" &&
               resolveMdElemStr bc tnK == some "air.arg_type_name" &&
               resolveMdElemStr bc tnV == some "uint" &&
               resolveMdElemStr bc nmK == some "air.arg_name" then .ok none
            else .error s!"air inMds[{pIdx}] vertex_id mismatch"
          | _ => .error s!"air inMds[{pIdx}] vertex_id malformed"
        | .instanceId =>
          match rest with
          | [k1, tnK, tnV, nmK, _nmV] =>
            if resolveMdElemStr bc k1 == some "air.instance_id" &&
               resolveMdElemStr bc tnK == some "air.arg_type_name" &&
               resolveMdElemStr bc tnV == some "uint" &&
               resolveMdElemStr bc nmK == some "air.arg_name" then .ok none
            else .error s!"air inMds[{pIdx}] instance_id mismatch"
          | _ => .error s!"air inMds[{pIdx}] instance_id malformed"
        | .constBuf =>
          match rest with
          | [k1, k2, slotMd, oneMd, rdMd, asK, asV, szK, _szV, alK, _alV, tnK, tnV, nmK, _nmV] =>
            let slotOk := match resolveMdElemI32 bc slotMd with
              | some sl => if isVs then sl == 0 else sl == 0 || sl == 3
              | none => false
            let tnOk := resolveMdElemStr bc tnV == some "float4" ||
                        resolveMdElemStr bc tnV == some "int4"
            if resolveMdElemStr bc k1 == some "air.buffer" &&
               resolveMdElemStr bc k2 == some "air.location_index" && slotOk &&
               resolveMdElemI32 bc oneMd == some 1 &&
               resolveMdElemStr bc rdMd == some "air.read" &&
               resolveMdElemStr bc asK == some "air.address_space" &&
               resolveMdElemI32 bc asV == some 2 &&
               resolveMdElemStr bc szK == some "air.arg_type_size" &&
               resolveMdElemStr bc alK == some "air.arg_type_align_size" &&
               resolveMdElemStr bc tnK == some "air.arg_type_name" && tnOk &&
               resolveMdElemStr bc nmK == some "air.arg_name" then
              .ok none
            else .error s!"air inMds[{pIdx}] constBuf metadata mismatch"
          | _ => .error s!"air inMds[{pIdx}] constBuf malformed"
        | .constBank bi =>
          let expSlot := if isVs then vsDirectBankMetalSlot bi else psDirectBankMetalSlot bi
          match rest with
          | [k1, k2, slotMd, oneMd, rdMd, asK, asV, szK, _szV, alK, _alV, tnK, tnV, nmK, _nmV] =>
            if resolveMdElemStr bc k1 == some "air.buffer" &&
               resolveMdElemStr bc k2 == some "air.location_index" &&
               resolveMdElemI32 bc slotMd == some expSlot &&
               resolveMdElemI32 bc oneMd == some 1 &&
               resolveMdElemStr bc rdMd == some "air.read" &&
               resolveMdElemStr bc asK == some "air.address_space" &&
               resolveMdElemI32 bc asV == some 2 &&
               resolveMdElemStr bc szK == some "air.arg_type_size" &&
               resolveMdElemStr bc alK == some "air.arg_type_align_size" &&
               resolveMdElemStr bc tnK == some "air.arg_type_name" &&
               resolveMdElemStr bc tnV == some "float4" &&
               resolveMdElemStr bc nmK == some "air.arg_name" then
              .ok none
            else .error s!"air inMds[{pIdx}] constBank({bi}) slot/type mismatch"
          | _ => .error s!"air inMds[{pIdx}] constBank malformed"
        | .runtimeUniform src =>
          let slotOk (sl : Nat) : Bool :=
            match src with
            | .progVsFixupConsts | .ffpVsConsts => sl == 3
            | .ffpPsConsts => sl == 3 || sl == 6
            | .samplerLodBias => sl == 4
            | .drawVolatile | .fsVolatile => sl == 5
            | .vsConsts | .psConsts => sl == 0
          match rest with
          | [k1, k2, slotMd, oneMd, rdMd, asK, asV, szK, _szV, alK, _alV, tnK, _tnV, nmK, _nmV] =>
            let sOk := match resolveMdElemI32 bc slotMd with
              | some sl => slotOk sl
              | none => false
            if resolveMdElemStr bc k1 == some "air.buffer" &&
               resolveMdElemStr bc k2 == some "air.location_index" && sOk &&
               resolveMdElemI32 bc oneMd == some 1 &&
               resolveMdElemStr bc rdMd == some "air.read" &&
               resolveMdElemStr bc asK == some "air.address_space" &&
               resolveMdElemI32 bc asV == some 2 &&
               resolveMdElemStr bc szK == some "air.arg_type_size" &&
               resolveMdElemStr bc alK == some "air.arg_type_align_size" &&
               resolveMdElemStr bc tnK == some "air.arg_type_name" &&
               resolveMdElemStr bc nmK == some "air.arg_name" then
              .ok none
            else .error s!"air inMds[{pIdx}] runtimeUniform metadata mismatch"
          | _ => .error s!"air inMds[{pIdx}] runtimeUniform malformed"
        | .texture idx isDepth _ isHalf texType =>
          let expTn := expectedTexArgTypeName texType isDepth isHalf
          match rest with
          | [k1, k2, slotMd, oneMd, smpMd, tnK, tnV, nmK, _nmV] =>
            if resolveMdElemStr bc k1 == some "air.texture" &&
               resolveMdElemStr bc k2 == some "air.location_index" &&
               resolveMdElemI32 bc slotMd == some idx &&
               resolveMdElemI32 bc oneMd == some 1 &&
               resolveMdElemStr bc smpMd == some "air.sample" &&
               resolveMdElemStr bc tnK == some "air.arg_type_name" &&
               resolveMdElemStr bc tnV == some expTn &&
               resolveMdElemStr bc nmK == some "air.arg_name" then
              .ok none
            else .error s!"air inMds[{pIdx}] texture({idx}) metadata mismatch"
          | _ => .error s!"air inMds[{pIdx}] texture malformed"
        | .sampler idx =>
          match rest with
          | [k1, k2, slotMd, oneMd, tnK, tnV, nmK, _nmV] =>
            if resolveMdElemStr bc k1 == some "air.sampler" &&
               resolveMdElemStr bc k2 == some "air.location_index" &&
               resolveMdElemI32 bc slotMd == some idx &&
               resolveMdElemI32 bc oneMd == some 1 &&
               resolveMdElemStr bc tnK == some "air.arg_type_name" &&
               resolveMdElemStr bc tnV == some "sampler" &&
               resolveMdElemStr bc nmK == some "air.arg_name" then
              .ok none
            else .error s!"air inMds[{pIdx}] sampler({idx}) metadata mismatch"
          | _ => .error s!"air inMds[{pIdx}] sampler malformed"
    | [] => .error s!"air inMds[{pIdx}] empty metadata tuple"

private def checkInMdsList (bc : DecodedBcModule) (isVs : Bool) :
    List (Nat × AirParamRole) → Nat → List DecodedMetallibAttr →
    Except String (List DecodedMetallibAttr)
  | [], _, acc => .ok acc
  | (mdId, role) :: rest, idx, acc => do
    match ← checkInMdElem bc isVs idx mdId role with
    | some attr => checkInMdsList bc isVs rest (idx + 1) (acc ++ [attr])
    | none => checkInMdsList bc isVs rest (idx + 1) acc

private def checkFunctionConstantsMd (bc : DecodedBcModule) (mfn : DecodedMetallibFn)
    (air : AirModule) : Except String Unit :=
  if air.globals.isEmpty then
    if (bc.namedMetadata.find? (fun p => p.1 == "air.function_constants")).isSome then
      .error "unexpected '!air.function_constants' with zero globals"
    else if !mfn.funcConsts.isEmpty then
      .error "unexpected MTLB CNST entries with zero globals"
    else .ok ()
  else
    match bc.namedMetadata.find? (fun p => p.1 == "air.function_constants") with
    | none => .error "missing '!air.function_constants' metadata"
    | some (_, fcMdIds) =>
      if fcMdIds.length != air.globals.size then
        .error "bitcode '!air.function_constants' entry count mismatch"
      else if mfn.funcConsts.length != air.globals.size then
        .error "MTLB CNST entry count mismatch"
      else
        let rec go : List (Nat × DecodedMetallibFuncConst) → Nat → Except String Unit
          | [], _ => .ok ()
          | (mdId, cnst) :: rest, g =>
            match air.globals[g]?, resolveMdNode bc mdId with
            | some (some fcId), some [gvMd, tyMd, nmMd, idxMd, actMd] =>
              let (expNm, expIdx) := match fcId with
                | .alphaTestEnable => ("dxmt9_fc_alpha_test", 1)
                | .fogEnable => ("dxmt9_fc_fog", 2)
              if resolveMdElemGlobal bc gvMd != some g ||
                 resolveMdElemStr bc tyMd != some "uint" ||
                 resolveMdElemStr bc nmMd != some expNm ||
                 resolveMdElemI32 bc idxMd != some expIdx ||
                 resolveMdElemBool bc actMd != some true then
                .error s!"'!air.function_constants'[{g}] mismatch"
              else if cnst.name != expNm || cnst.dataType != 0x21 ||
                      cnst.index != expIdx || cnst.active != 1 then
                .error s!"MTLB CNST[{g}] mismatch"
              else
                go rest (g + 1)
            | _, _ => .error s!"'!air.function_constants'[{g}] malformed"
        go (fcMdIds.zip mfn.funcConsts) 0

private def checkOutMdsExtra (bc : DecodedBcModule) (outMds : List Nat)
    (expIrOpt : Option IrModule) : Except String Unit :=
  match expIrOpt with
  | none => .ok ()
  | some expIr =>
    let posOk := match expIr.extraVsPosField with
      | none => true
      | some idx => match outMds[idx]? with
        | some mdPlus1 => match resolveMdElemNode bc mdPlus1 with
          | some (s0 :: _) => resolveMdElemStr bc s0 == some "air.position"
          | _ => false
        | none => false
    let colOk := match expIr.extraFsColorField with
      | none => true
      | some idx => match outMds[idx]? with
        | some mdPlus1 => match resolveMdElemNode bc mdPlus1 with
          | some (s0 :: r1 :: _) =>
            resolveMdElemStr bc s0 == some "air.render_target" &&
            resolveMdElemI32 bc r1 == some 0
          | _ => false
        | none => false
    if !posOk then .error "air outMds extraVsPosField is not air.position"
    else if !colOk then .error "air outMds extraFsColorField is not air.render_target 0"
    else .ok ()

def checkAirMetadata (bc : DecodedBcModule) (mfn : DecodedMetallibFn) (air : AirModule)
    (modeOpt : Option MathMode) (expIrOpt : Option IrModule)
    (entryIdx entryFnTypeId : Nat) (outFieldTys : List Nat) : Except String Unit := do
  -- !air.version = !{!{2, 6, 0}}
  match bc.namedMetadata.find? (fun p => p.1 == "air.version") with
  | some (_, [vid]) =>
    match resolveMdNode bc vid with
    | some [a, b, c] =>
      if resolveMdElemI32 bc a != some 2 || resolveMdElemI32 bc b != some 6 ||
         resolveMdElemI32 bc c != some 0 then
        throw "'!air.version' mismatch (expected 2.6.0)"
    | _ => throw "'!air.version' malformed"
  | _ => throw "missing '!air.version'"
  -- !air.language_version = !{!{"Metal", 3, 1, 0}}
  match bc.namedMetadata.find? (fun p => p.1 == "air.language_version") with
  | some (_, [lid]) =>
    match resolveMdNode bc lid with
    | some [s, a, b, c] =>
      if resolveMdElemStr bc s != some "Metal" || resolveMdElemI32 bc a != some 3 ||
         resolveMdElemI32 bc b != some 1 || resolveMdElemI32 bc c != some 0 then
        throw "'!air.language_version' mismatch (expected Metal 3.1.0)"
    | _ => throw "'!air.language_version' malformed"
  | _ => throw "missing '!air.language_version'"
  -- !air.compile_options = !{!{fast_math_*}, !{denorms_disable}}
  match bc.namedMetadata.find? (fun p => p.1 == "air.compile_options") with
  | some (_, [fmId, dnId]) =>
    match resolveMdNode bc fmId, resolveMdNode bc dnId with
    | some [fmS], some [dnS] =>
      if resolveMdElemStr bc dnS != some "air.compile.denorms_disable" then
        throw "'!air.compile_options' missing denorms_disable"
      match resolveMdElemStr bc fmS, modeOpt with
      | some "air.compile.fast_math_enable", some .fastMath => pure ()
      | some "air.compile.fast_math_disable", some .strict => pure ()
      | some "air.compile.fast_math_enable", none => pure ()
      | some "air.compile.fast_math_disable", none => pure ()
      | _, _ => throw "'!air.compile_options' fast_math flag mismatches MathMode"
    | _, _ => throw "'!air.compile_options' tuple malformed"
  | _ => throw "missing '!air.compile_options'"
  -- !air.function_constants & MTLB CNST
  checkFunctionConstantsMd bc mfn air
  -- !air.vertex / !air.fragment
  let mdName := if air.isVs then "air.vertex" else "air.fragment"
  let entryValId := bc.globals.size + entryIdx
  match bc.namedMetadata.find? (fun p => p.1 == mdName) with
  | none => throw s!"bitcode missing named metadata '!{mdName}'"
  | some (_, [fnMdId]) =>
    match bc.metadata[fnMdId]? with
    | some (.node [entryFnMdPlus1, outMdsPlus1, inMdsPlus1]) =>
      if entryFnMdPlus1 == 0 then throw s!"'!{mdName}' has null entry function md ref"
      match bc.metadata[entryFnMdPlus1 - 1]? with
      | some (.val fnPtrTy valId) =>
        if valId != entryValId then
          throw s!"'!{mdName}' references value {valId}, expected entry function {entryValId}"
        if !isPtrOf bc.types (fun p => p == entryFnTypeId) 0 fnPtrTy then
          throw s!"'!{mdName}' entry function MD_VALUE has wrong pointer type"
      | _ => throw s!"'!{mdName}' entry ref is not MD_VALUE"
      match resolveMdElemNode bc outMdsPlus1, resolveMdElemNode bc inMdsPlus1 with
      | some outMds, some inMds =>
        if outMds.length != air.outFieldCount || outMds.length != outFieldTys.length then
          throw s!"'!{mdName}' outMds count mismatch ({outMds.length} vs {air.outFieldCount})"
        if !(outMds.zip outFieldTys).all (fun (m, ft) => checkOutMdElem bc air.isVs m ft) then
          throw s!"'!{mdName}' outMds element metadata/type mismatch"
        checkOutMdsExtra bc outMds expIrOpt
        if inMds.length != air.params.size then
          throw s!"'!{mdName}' inMds count mismatch ({inMds.length} vs {air.params.size})"
        let expectedAttrs ← checkInMdsList bc air.isVs (inMds.zip air.params.toList) 0 []
        if air.isVs then
          if mfn.vertexAttrs != expectedAttrs then
            throw "MTLB VATT/VATY mismatch against '!air.vertex' inputs"
        else if !mfn.vertexAttrs.isEmpty then
          throw "unexpected MTLB VATT/VATY on fragment shader"
      | _, _ => throw s!"'!{mdName}' missing outMds or inMds node"
    | _ => throw s!"'!{mdName}' node malformed (expected 3 elements: fn, outMds, inMds)"
  | some _ => throw s!"'!{mdName}' unexpected entry count"

-- ============================================================================
-- 5. Instruction-by-Instruction Verification
-- ============================================================================

private def checkInstEq (bc : DecodedBcModule) (numGlobals : Nat) (nextScratch : Nat)
    (bi : DecodedBcInst) (ai : AirInst) : Except String Nat := do
  match bi, ai.op with
  | .phi rId phiTy edges, .phi airEdges =>
    if !isValidNonVoidValTy bc.types phiTy then
      throw s!"bitcode PHI type {phiTy} invalid at %{rId}"
    else if ai.result != some rId then throw s!"bitcode PHI result mismatch ({ai.result} != some {rId})"
    else if edges != airEdges then throw s!"bitcode PHI edges mismatch at %{rId}"
    else return nextScratch
  | .standard prod rId 2 ops, .binop opCode lhs rhs fmf =>
    if !prod || ai.result != rId then throw "bitcode BINOP result mismatch"
    let (l, r, op, fm) :=
      match ops with
      | [a, b, c] => (a, b, c, 0)
      | [a, b, c, d] => (a, b, c, d)
      | _ => (0, 0, 999, 0)
    if l != lhs || r != rhs || op != opCode || fm != fmf then
      throw s!"bitcode BINOP mismatch at {rId}"
    return nextScratch
  | .standard prod rId 3 [s, dstTy, cop], .cast aSrc aCop aSc aLn =>
    if !prod || ai.result != rId then throw "bitcode CAST result mismatch"
    match bcDecodeCastType? bc.types cop dstTy with
    | none => throw s!"bitcode CAST invalid dstTy {dstTy} at {rId}"
    | some (sc, ln) =>
      if s != aSrc || cop != aCop || sc != aSc || ln != aLn then
        throw s!"bitcode CAST mismatch at {rId}"
      return nextScratch
  | .standard prod rId 6 [v, i], .extractElt aV aI =>
    if !prod || ai.result != rId || v != aV || i != aI then
      throw s!"bitcode EXTRACTELT mismatch at {rId}"
    return nextScratch
  | .standard prod rId 7 [v, e, i], .insertElt aV aE aI =>
    if !prod || ai.result != rId || v != aV || e != aE || i != aI then
      throw s!"bitcode INSERTELT mismatch at {rId}"
    return nextScratch
  | .standard prod rId 8 [v1, v2, m], .shuffleVec a1 a2 aM =>
    if !prod || ai.result != rId || v1 != a1 || v2 != a2 || m != aM then
      throw s!"bitcode SHUFFLEVEC mismatch at {rId}"
    return nextScratch
  | .standard prod rId 10 [a], .ret aAgg =>
    if prod || ai.result.isSome || rId.isSome || a != aAgg then
      throw "bitcode RET mismatch"
    return nextScratch
  | .standard prod rId 11 [tBb], .br aT =>
    if prod || ai.result.isSome || rId.isSome || tBb != aT then
      throw "bitcode BR mismatch"
    return nextScratch
  | .standard prod rId 11 [tBb, eBb, c], .condBr aC aT aE =>
    if prod || ai.result.isSome || rId.isSome || c != aC || tBb != aT || eBb != aE then
      throw "bitcode CBR mismatch"
    return nextScratch
  | .standard prod rId 19 [arrTy, i32Ty, constOne, align], .alloca sid cnt =>
    if !prod || ai.result != rId then throw "bitcode ALLOCA result mismatch"
    let bcCnt ← match isArrayOfF32x4 bc.types arrTy with
      | some c => pure c
      | none => throw s!"bitcode ALLOCA type {arrTy} is not [N x <4 x float>]"
    if !isI32Ty bc.types i32Ty then throw "bitcode ALLOCA count type is not i32"
    let oneOk := match lookupBcConst bc constOne with
      | some (.cInt t 1) => isI32Ty bc.types t
      | _ => false
    if !oneOk then throw "bitcode ALLOCA count operand is not i32 1"
    if align != 69 then throw s!"bitcode ALLOCA unexpected align {align}"
    if sid != nextScratch || bcCnt != cnt then
      throw s!"bitcode ALLOCA mismatch at {rId} (sid {nextScratch} vs {sid}, cnt {bcCnt} vs {cnt})"
    return nextScratch + 1
  | .standard prod rId 20 [p, ty, align, vol], .load aP aIsSc aTag =>
    if !prod || ai.result != rId then throw "bitcode LOAD result mismatch"
    if vol != 0 then throw "bitcode LOAD unexpected volatile flag"
    match bcDecodeLoadType? bc.types ty align with
    | none => throw s!"bitcode LOAD invalid type/align ({ty}, {align}) at {rId}"
    | some (isSc, tag) =>
      if p != aP || isSc != aIsSc || tag != aTag then
        throw s!"bitcode LOAD mismatch at {rId}"
      return nextScratch
  | .standard prod rId 26 [a, fi], .extractVal aAgg aFi =>
    if !prod || ai.result != rId || a != aAgg || fi != aFi then
      throw s!"bitcode EXTRACTVAL mismatch at {rId}"
    return nextScratch
  | .standard prod rId 27 [a, e, fi], .insertVal aAgg aE aFi =>
    if !prod || ai.result != rId || a != aAgg || e != aE || fi != aFi then
      throw s!"bitcode INSERTVAL mismatch at {rId}"
    return nextScratch
  | .standard prod rId 28 [l, r, pred], .cmp2 aL aR aPred =>
    if !prod || ai.result != rId || l != aL || r != aR || pred != aPred then
      throw s!"bitcode CMP2 mismatch at {rId}"
    return nextScratch
  | .standard prod rId 29 [t, f, c], .vselect aT aF aC =>
    if !prod || ai.result != rId || t != aT || f != aF || c != aC then
      throw s!"bitcode VSELECT mismatch at {rId}"
    return nextScratch
  | .standard prod rId 34 (c0 :: c1 :: fnTy :: fnVal :: args), .call aName aArgs aProd =>
    if c0 != 0 || c1 != 32768 then
      throw s!"bitcode CALL unexpected flags ({c0}, {c1}) for '{aName}'"
    if prod != aProd || ai.result != rId then
      throw s!"bitcode CALL producesValue/result mismatch for '{aName}'"
    if fnVal < numGlobals then throw s!"bitcode CALL target {fnVal} < numGlobals {numGlobals}"
    let fnIdx := fnVal - numGlobals
    match bc.functions[fnIdx]? with
    | none => throw s!"bitcode CALL fnIdx {fnIdx} OOB"
    | some fn =>
      if fn.name != aName then
        throw s!"bitcode CALL callee mismatch: decoded '{fn.name}' != traced '{aName}'"
      if fnTy != fn.fnTypeId then
        throw s!"bitcode CALL fnTypeId mismatch for '{aName}'"
      match bc.types[fnTy]? with
      | some ftd =>
        if ftd.code != 21 then throw s!"bitcode CALL fnType is not kTypeFunction"
        match ftd.ops with
        | 0 :: retTy :: paramTys =>
          if isVoidTy bc.types retTy != !aProd then
            throw s!"bitcode CALL return void mismatch for '{aName}'"
          if paramTys.length != args.length then
            throw s!"bitcode CALL arity mismatch for '{aName}'"
        | _ => throw s!"bitcode CALL malformed function type for '{aName}'"
      | none => throw s!"bitcode CALL fnTypeId OOB for '{aName}'"
      if args != aArgs then
        throw s!"bitcode CALL args mismatch for '{aName}'"
      return nextScratch
  | .standard prod rId 43 [ib, ty, b, i0], .gep aB aI aIsByte aIsAlloca =>
    let tyOk := if aIsByte then isI8Ty bc.types ty
                else isF32x4Ty bc.types ty || isF32Ty bc.types ty
    if !prod || ai.result != rId || ib != 1 || aIsAlloca || b != aB || i0 != aI || !tyOk then
      throw s!"bitcode GEP4 mismatch at {rId}"
    return nextScratch
  | .standard prod rId 43 [ib, ty, b, i0, i1], .gep aB aI aIsByte aIsAlloca =>
    let idx0Zero := match lookupBcConst bc i0 with
      | some (.cInt t 0) => isI32Ty bc.types t
      | _ => false
    if !prod || ai.result != rId || ib != 1 || !aIsAlloca || aIsByte ||
       !(isArrayOfF32x4 bc.types ty).isSome || !idx0Zero || b != aB || i1 != aI then
      throw s!"bitcode GEP5 mismatch at {rId}"
    return nextScratch
  | .standard prod rId 44 [_p, _v, align, vol], .store _ _ =>
    if align != 5 || vol != 0 then throw s!"bitcode STORE unexpected align/vol ({align}, {vol})"
    else
      match bi, ai.op with
      | .standard _ _ 44 [p, v, _, _], .store aP aV =>
        if prod || ai.result.isSome || rId.isSome || p != aP || v != aV then
          throw "bitcode STORE mismatch"
        return nextScratch
      | _, _ => throw "bitcode STORE internal mismatch"
  | _, _ => throw "bitcode instruction opcode/shape mismatch against AirModule"

private def verifyBlockInsts (bc : DecodedBcModule) (numGlobals : Nat) (nextScratch : Nat) :
    List (DecodedBcInst × AirInst) → Except String Nat
  | [] => .ok nextScratch
  | (bi, ai) :: rest =>
    match checkInstEq bc numGlobals nextScratch bi ai with
    | .error e => .error e
    | .ok ns' => verifyBlockInsts bc numGlobals ns' rest

private def verifyBcBlocksFrom (bc : DecodedBcModule) (air : AirModule)
    (nextScratch : Nat) : Nat → Nat → Except String Unit
  | 0, _ => .ok ()
  | fuel + 1, b =>
    match bc.blocks[b]?, air.blocks[b]? with
    | some bcInsts, some airInsts =>
      if bcInsts.length != airInsts.length then
        .error s!"bitcode block[{b}] inst count mismatch ({bcInsts.length} != {airInsts.length})"
      else
        match verifyBlockInsts bc bc.globals.size nextScratch (bcInsts.zip airInsts) with
        | .error e => .error e
        | .ok ns' => verifyBcBlocksFrom bc air ns' fuel (b + 1)
    | _, _ => .error s!"bitcode block[{b}] OOB"

def verifyBcBlocks (bc : DecodedBcModule) (air : AirModule) : Except String Unit :=
  if bc.blocks.size != air.blocks.size then
    .error s!"bitcode block count mismatch ({bc.blocks.size} != {air.blocks.size})"
  else
    verifyBcBlocksFrom bc air 0 bc.blocks.size 0

-- ============================================================================
-- 6. Top-Level Entry Points
-- ============================================================================

def verifyDecodedBitcodeMatchesAirEx (mtlb : DecodedMetallib) (bc : DecodedBcModule)
    (modeOpt : Option MathMode) (expIrOpt : Option IrModule) (air : AirModule) :
    Except String Unit :=
  match verifyBcGlobals bc air with
  | .error e => .error e
  | .ok () =>
    if bc.functions.size != air.numFunctions then
      .error s!"bitcode functions count mismatch ({bc.functions.size} != {air.numFunctions})"
    else
      match mtlb.functions with
      | [mfn] =>
        let nonProtoIdxs := (List.range bc.functions.size).filter fun i =>
          match bc.functions[i]? with
          | some f => !f.isProto
          | none => false
        match nonProtoIdxs with
        | [entryIdx] =>
          match bc.functions[entryIdx]? with
          | none => .error "bitcode entry index OOB"
          | some entryFn =>
            let expectedStage := if air.isVs then 0 else 1
            if mfn.name != entryFn.name || mfn.stage != expectedStage then
              .error s!"MTLB single entry '{mfn.name}' (stage={mfn.stage}) mismatches '{entryFn.name}' (stage={expectedStage})"
            else if entryFn.callingConv != 0 || entryFn.linkage != 0 || entryFn.paramAttrIdx != 0 then
              .error "bitcode entry function cc/linkage/paramAttrIdx mismatch"
            else
              match bc.types[entryFn.fnTypeId]? with
              | none => .error "entry fn typeId OOB"
              | some td =>
                if td.code != 21 then .error "invalid entry fn type in bitcode"
                else match td.ops with
                  | 0 :: retTyId :: paramTyIds =>
                    if paramTyIds.length != air.params.size then
                      .error s!"bitcode entry param count mismatch ({paramTyIds.length} != {air.params.size})"
                    else match verifyParamTypesList bc.types air.isVs
                        (paramTyIds.zip air.params.toList) 0 with
                      | .error e => .error e
                      | .ok () =>
                        match bc.types[retTyId]? with
                        | none => .error "entry return struct typeId OOB"
                        | some rtd =>
                          if rtd.code != 18 then .error "entry return type is not anonymous struct"
                          else match rtd.ops with
                            | 1 :: outFieldTys =>
                              if outFieldTys.length != air.outFieldCount then
                                .error s!"bitcode return struct field count mismatch ({outFieldTys.length} != {air.outFieldCount})"
                              else if !outFieldTys.all (isValidOutputFieldTy bc.types) then
                                .error "bitcode return struct contains invalid field type"
                              else
                                match (match expIrOpt with
                                       | none => Except.ok ()
                                       | some expIr => verifyExpIrOutputs bc.types outFieldTys expIr) with
                                | .error e => .error e
                                | .ok () =>
                                  match checkAirMetadata bc mfn air modeOpt expIrOpt
                                      entryIdx entryFn.fnTypeId outFieldTys with
                                  | .error e => .error e
                                  | .ok () =>
                                    match verifyBcConstants bc.types retTyId
                                        (bc.globals.size + bc.functions.size)
                                        bc.constants air.constants with
                                    | .error e => .error e
                                    | .ok () => verifyBcBlocks bc air
                            | _ => .error "entry return struct must be packed (ops[0] == 1)"
                  | _ => .error "entry fn type must be non-vararg kTypeFunction"
        | _ => .error s!"bitcode must contain exactly 1 non-proto function, got {nonProtoIdxs.length}"
      | _ => .error s!"MTLB must contain exactly 1 function entry, got {mtlb.functions.length}"

def verifyDecodedBitcodeMatchesAir (mtlb : DecodedMetallib) (bc : DecodedBcModule)
    (air : AirModule) : Except String Unit :=
  verifyDecodedBitcodeMatchesAirEx mtlb bc none none air

def verifyMetallibMatchesAir (mtlbBytes : ByteArray) (air : AirModule) : Except String Unit :=
  match parseMetallibContainer mtlbBytes with
  | .error e => .error e
  | .ok mtlb =>
    match decodeLlvmBitcode mtlb.rawBitcode with
    | .error e => .error e
    | .ok bc => verifyDecodedBitcodeMatchesAir mtlb bc air

def verifyMetallibMatchesTrace (mtlbBytes : ByteArray) (mode : MathMode)
    (expIr : IrModule) (air : AirModule) : Except String Unit :=
  match parseMetallibContainer mtlbBytes with
  | .error e => .error e
  | .ok mtlb =>
    match decodeLlvmBitcode mtlb.rawBitcode with
    | .error e => .error e
    | .ok bc => verifyDecodedBitcodeMatchesAirEx mtlb bc (some mode) (some expIr) air

-- ============================================================================
-- 7. Core-Only Soundness Theorems (Full Constant, Block & Metadata Guarantees)
-- ============================================================================

private theorem ite_err_eq_ok {c : Bool} {msg : String} {rest : Except String Unit}
    (h : (if c = true then .error msg else rest) = .ok ()) :
    c = false ∧ rest = .ok () := by
  cases c with
  | true => simp at h
  | false => exact ⟨rfl, h⟩

private theorem match_except_ok {e1 : Except String Unit} {rest : Except String Unit}
    (h : (match e1 with | Except.error e => Except.error e | Except.ok () => rest) = Except.ok ()) :
    e1 = Except.ok () ∧ rest = Except.ok () := by
  cases e1 with
  | error _ => simp at h
  | ok u => cases u; exact ⟨rfl, h⟩

theorem verifyBcConstantsFrom_sound (types : Array DecodedBcType)
    (outStructTyId cBase : Nat) (bcConsts : Array DecodedBcConst) (airConsts : Array AirConst)
    (fuel start : Nat)
    (hOk : verifyBcConstantsFrom types outStructTyId cBase bcConsts airConsts fuel start = .ok ()) :
    ∀ i, start ≤ i → i < start + fuel →
      ∃ bcC airC, bcConsts[i]? = some bcC ∧ airConsts[i]? = some airC ∧
        checkConstEq types bcConsts outStructTyId cBase bcC airC = true := by
  induction fuel generalizing start with
  | zero =>
    intro i hGe hILt
    omega
  | succ fuel ih =>
    unfold verifyBcConstantsFrom at hOk
    cases hBc : bcConsts[start]? with
    | none => simp [hBc] at hOk
    | some bcC =>
      cases hAir : airConsts[start]? with
      | none => simp [hBc, hAir] at hOk
      | some airC =>
        simp only [hBc, hAir] at hOk
        split at hOk
        · rename_i hEq
          intro i hGe hILt
          by_cases hi : i = start
          · subst hi; exact ⟨bcC, airC, hBc, hAir, hEq⟩
          · exact ih (start + 1) hOk i (by omega) (by omega)
        · simp at hOk

theorem verifyMetallibMatchesAirEx_sound (mtlbBytes : ByteArray)
    (modeOpt : Option MathMode) (expIrOpt : Option IrModule) (air : AirModule)
    (hOk : (match parseMetallibContainer mtlbBytes with
            | Except.error e => Except.error e
            | Except.ok mtlb =>
              match decodeLlvmBitcode mtlb.rawBitcode with
              | Except.error e => Except.error e
              | Except.ok bc => verifyDecodedBitcodeMatchesAirEx mtlb bc modeOpt expIrOpt air) =
           Except.ok ()) :
    ∃ mtlb bc mfn entryIdx entryFn retTyId outFieldTys,
      parseMetallibContainer mtlbBytes = .ok mtlb ∧
      decodeLlvmBitcode mtlb.rawBitcode = .ok bc ∧
      mtlb.functions = [mfn] ∧
      bc.globals.size = air.numGlobals ∧
      bc.functions.size = air.numFunctions ∧
      bc.functions[entryIdx]? = some entryFn ∧
      mfn.name = entryFn.name ∧
      bc.constants.size = air.constants.size ∧
      (∀ i, i < bc.constants.size →
        ∃ bcC airC, bc.constants[i]? = some bcC ∧ air.constants[i]? = some airC ∧
          checkConstEq bc.types bc.constants retTyId
            (bc.globals.size + bc.functions.size) bcC airC = true) ∧
      bc.blocks.size = air.blocks.size ∧
      verifyBcBlocks bc air = .ok () ∧
      checkAirMetadata bc mfn air modeOpt expIrOpt entryIdx entryFn.fnTypeId outFieldTys = .ok () := by
  cases hm : parseMetallibContainer mtlbBytes with
  | error e => simp [hm] at hOk
  | ok mtlb =>
    simp only [hm] at hOk
    cases hbc : decodeLlvmBitcode mtlb.rawBitcode with
    | error e => simp [hbc] at hOk
    | ok bc =>
      simp only [hbc] at hOk
      unfold verifyDecodedBitcodeMatchesAirEx at hOk
      obtain ⟨hGv, hOk⟩ := match_except_ok hOk
      have hG : bc.globals.size = air.numGlobals := by
        unfold verifyBcGlobals at hGv
        split at hGv
        · cases hGv
        · rename_i hNe
          simp only [Bool.or_eq_true, bne_iff_ne] at hNe
          exact Classical.byContradiction fun h => hNe (Or.inl h)
      obtain ⟨hFnB, hOk⟩ := ite_err_eq_ok hOk
      have hF : bc.functions.size = air.numFunctions := by
        simpa [bne_eq_false_iff_eq] using hFnB
      cases hMfns : mtlb.functions with
      | nil => simp [hMfns] at hOk
      | cons mfn restM =>
        cases restM with
        | cons _ _ => simp [hMfns] at hOk
        | nil =>
          simp only [hMfns] at hOk
          cases hNp : (List.range bc.functions.size).filter (fun i =>
              match bc.functions[i]? with | some f => !f.isProto | none => false) with
          | nil => simp [hNp] at hOk
          | cons entryIdx restNp =>
            cases restNp with
            | cons _ _ => simp [hNp] at hOk
            | nil =>
              simp only [hNp] at hOk
              cases hEnt : bc.functions[entryIdx]? with
              | none => simp [hEnt] at hOk
              | some entryFn =>
                simp only [hEnt] at hOk
                obtain ⟨hNmSt, hOk⟩ := ite_err_eq_ok hOk
                have hNm : mfn.name = entryFn.name := by
                  simp only [Bool.or_eq_false_iff, bne_eq_false_iff_eq] at hNmSt
                  exact hNmSt.1
                obtain ⟨_, hOk⟩ := ite_err_eq_ok hOk
                cases hTy : bc.types[entryFn.fnTypeId]? with
                | none => simp [hTy] at hOk
                | some td =>
                  simp only [hTy] at hOk
                  obtain ⟨_, hOk⟩ := ite_err_eq_ok hOk
                  cases hOps : td.ops with
                  | nil => simp [hOps] at hOk
                  | cons va rest1 =>
                    cases va with
                    | succ _ => simp [hOps] at hOk
                    | zero =>
                      cases rest1 with
                      | nil => simp [hOps] at hOk
                      | cons retTyId paramTyIds =>
                        simp only [hOps] at hOk
                        obtain ⟨_, hOk⟩ := ite_err_eq_ok hOk
                        obtain ⟨_, hOk⟩ := match_except_ok hOk
                        cases hRtd : bc.types[retTyId]? with
                        | none => simp [hRtd] at hOk
                        | some rtd =>
                          simp only [hRtd] at hOk
                          obtain ⟨_, hOk⟩ := ite_err_eq_ok hOk
                          cases hRops : rtd.ops with
                          | nil => simp [hRops] at hOk
                          | cons pk outFieldTys =>
                            cases pk with
                            | zero => simp [hRops] at hOk
                            | succ pk' =>
                              cases pk' with
                              | succ _ => simp [hRops] at hOk
                              | zero =>
                                simp only [hRops] at hOk
                                obtain ⟨_, hOk⟩ := ite_err_eq_ok hOk
                                obtain ⟨_, hOk⟩ := ite_err_eq_ok hOk
                                obtain ⟨_, hOk⟩ := match_except_ok hOk
                                obtain ⟨hMeta, hOk⟩ := match_except_ok hOk
                                obtain ⟨hVc, hVb⟩ := match_except_ok hOk
                                have hCSize : bc.constants.size = air.constants.size := by
                                  unfold verifyBcConstants at hVc
                                  split at hVc
                                  · cases hVc
                                  · rename_i hNe; simpa [bne_eq_false_iff_eq] using hNe
                                have hCAll :
                                    ∀ i, i < bc.constants.size →
                                      ∃ bcC airC, bc.constants[i]? = some bcC ∧
                                        air.constants[i]? = some airC ∧
                                        checkConstEq bc.types bc.constants retTyId
                                          (bc.globals.size + bc.functions.size) bcC airC = true := by
                                  unfold verifyBcConstants at hVc
                                  split at hVc
                                  · cases hVc
                                  · exact fun i hi =>
                                      verifyBcConstantsFrom_sound bc.types retTyId
                                        (bc.globals.size + bc.functions.size)
                                        bc.constants air.constants bc.constants.size 0 hVc i
                                        (Nat.zero_le _) (by omega)
                                have hBSize : bc.blocks.size = air.blocks.size := by
                                  unfold verifyBcBlocks at hVb
                                  split at hVb
                                  · cases hVb
                                  · rename_i hNe; simpa [bne_eq_false_iff_eq] using hNe
                                exact ⟨mtlb, bc, mfn, entryIdx, entryFn, retTyId, outFieldTys,
                                       rfl, hbc, hMfns, hG, hF, hEnt, hNm, hCSize, hCAll,
                                       hBSize, hVb, hMeta⟩

theorem verifyMetallibMatchesAir_rejects_bad_magic (air : AirModule) :
    (verifyMetallibMatchesAir (ByteArray.mk (Array.replicate 100 0)) air).isOk = false := by
  unfold verifyMetallibMatchesAir
  have hBad : (parseMetallibContainer (ByteArray.mk (Array.replicate 100 0))).isOk = false := by
    decide
  cases hp : parseMetallibContainer (ByteArray.mk (Array.replicate 100 0)) with
  | error _ => rfl
  | ok _ => rw [hp] at hBad; cases hBad

theorem verifyMetallibMatchesAir_ok_implies_counts (mtlbBytes : ByteArray) (air : AirModule)
    (hOk : verifyMetallibMatchesAir mtlbBytes air = .ok ()) :
    ∃ mtlb bc,
      parseMetallibContainer mtlbBytes = .ok mtlb ∧
      decodeLlvmBitcode mtlb.rawBitcode = .ok bc ∧
      bc.globals.size = air.numGlobals ∧
      bc.functions.size = air.numFunctions ∧
      bc.constants.size = air.constants.size ∧
      bc.blocks.size = air.blocks.size := by
  obtain ⟨mtlb, bc, _, _, _, _, _, hm, hbc, _, hG, hF, _, _, hC, _, hB, _, _⟩ :=
    verifyMetallibMatchesAirEx_sound mtlbBytes none none air hOk
  exact ⟨mtlb, bc, hm, hbc, hG, hF, hC, hB⟩

theorem verifyMetallibMatchesTrace_sound (mtlbBytes : ByteArray) (mode : MathMode)
    (expIr : IrModule) (air : AirModule)
    (hOk : verifyMetallibMatchesTrace mtlbBytes mode expIr air = .ok ()) :
    ∃ mtlb bc mfn entryIdx entryFn outFieldTys,
      parseMetallibContainer mtlbBytes = .ok mtlb ∧
      decodeLlvmBitcode mtlb.rawBitcode = .ok bc ∧
      mtlb.functions = [mfn] ∧
      bc.globals.size = air.numGlobals ∧
      bc.functions.size = air.numFunctions ∧
      bc.functions[entryIdx]? = some entryFn ∧
      mfn.name = entryFn.name ∧
      bc.constants.size = air.constants.size ∧
      bc.blocks.size = air.blocks.size ∧
      verifyBcBlocks bc air = .ok () ∧
      checkAirMetadata bc mfn air (some mode) (some expIr)
        entryIdx entryFn.fnTypeId outFieldTys = .ok () := by
  obtain ⟨mtlb, bc, mfn, entryIdx, entryFn, _retTyId, outFieldTys,
          hm, hbc, hmf, hG, hF, hEnt, hNm, hC, _, hB, hVb, hMeta⟩ :=
    verifyMetallibMatchesAirEx_sound mtlbBytes (some mode) (some expIr) air hOk
  exact ⟨mtlb, bc, mfn, entryIdx, entryFn, outFieldTys,
         hm, hbc, hmf, hG, hF, hEnt, hNm, hC, hB, hVb, hMeta⟩

end Dxmt9AirValidator
