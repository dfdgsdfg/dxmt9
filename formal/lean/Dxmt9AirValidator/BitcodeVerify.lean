import Dxmt9AirValidator.AirLang
import Dxmt9AirValidator.BitcodeDecode

/-!
# Certified Direct AIR — Binary `.metallib` ↔ `AirModule` Round-Trip Verifier

Independently decodes the emitted `.metallib` binary via `BitcodeDecode` and verifies
instruction-for-instruction, constant-for-constant, block-for-block, and metadata
correspondence against the validated `AirModule`. Closes the `AirBuilder -> LLVM 3.2
Bitcode` serialization TCB gap (`1.4`).
-/

namespace Dxmt9AirValidator

private def bcTypeLanes (types : Array DecodedBcType) (tyId : Nat) : Nat :=
  match types[tyId]? with
  | some td =>
    if td.code == 12 then td.ops.headD 1
    else if td.code == 18 then 0
    else 1
  | none => 1

private def bcIsBoolType (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 7 && td.ops == [1]
  | none => false

private def bcIsI8Type (types : Array DecodedBcType) (tyId : Nat) : Bool :=
  match types[tyId]? with
  | some td => td.code == 7 && td.ops == [8]
  | none => false

private def bcDecodeCastType (types : Array DecodedBcType) (tyId : Nat) : Nat × Nat :=
  match types[tyId]? with
  | none => (0, 1)
  | some td =>
    let (lanes, elemTy) :=
      if td.code == 12 then
        match td.ops with
        | l :: e :: _ => (l, e)
        | _ => (1, tyId)
      else (1, tyId)
    let scalar :=
      match types[elemTy]? with
      | some etd =>
        if etd.code == 7 then
          if etd.ops == [1] then 1 else 2 -- i1 -> 1, i8/i16/i32 -> 2
        else if etd.code == 10 then 4 -- half
        else if etd.code == 3 then 5  -- float
        else 0                        -- pointer / other
      | none => 0
    (scalar, lanes)

private def bcDecodeLoadType (types : Array DecodedBcType) (tyId : Nat) : Bool × Nat :=
  match types[tyId]? with
  | some td =>
    if td.code == 3 then (true, 0) -- f32
    else if td.code == 7 then
      if td.ops == [32] then (true, 1)
      else if td.ops == [8] then (true, 3)
      else if td.ops == [16] then (true, 4)
      else (false, 0)
    else if td.code == 10 then (true, 2) -- f16
    else (false, 0)
  | none => (false, 0)

private def bcAllocaCount (types : Array DecodedBcType) (arrTyId : Nat) : Except String Nat :=
  match types[arrTyId]? with
  | some td =>
    if td.code == 11 then
      match td.ops with
      | cnt :: _ => .ok cnt
      | [] => .error s!"malformed array type {arrTyId} in ALLOCA"
    else .error s!"ALLOCA type {arrTyId} is not array type (code={td.code})"
  | none => .error s!"ALLOCA typeId {arrTyId} OOB"

private def checkConstEq (types : Array DecodedBcType) (cBase : Nat)
    (bcC : DecodedBcConst) (airC : AirConst) : Bool :=
  match bcC, airC with
  | .cNull _, .cNull => true
  | .cUndef tyId, .cUndef lanes => bcTypeLanes types tyId == lanes
  | .cInt tyId z, .cInt w isBool => intToU32 z == w && bcIsBoolType types tyId == isBool
  | .cFloat _ bits, .cF32 airBits => bits == airBits
  | .cAgg _ absIds, .cAgg airElemIds =>
    absIds.length == airElemIds.length &&
    (absIds.zip airElemIds).all fun (absId, cIdx) => absId == cBase + cIdx
  | _, _ => false

private def checkEntryMetadata (bc : DecodedBcModule) (isVs : Bool) (entryValId : Nat) :
    Except String Unit := do
  let mdName := if isVs then "air.vertex" else "air.fragment"
  match bc.namedMetadata.find? (fun p => p.1 == mdName) with
  | none => throw s!"bitcode missing named metadata '!{mdName}'"
  | some (_, [fnMdId]) =>
    match bc.metadata[fnMdId]? with
    | some (.node (entryFnMdPlus1 :: _)) =>
      if entryFnMdPlus1 == 0 then throw s!"'!{mdName}' has null entry function md ref"
      else match bc.metadata[entryFnMdPlus1 - 1]? with
        | some (.val _ valId) =>
          if valId != entryValId then
            throw s!"'!{mdName}' references value {valId}, expected entry function {entryValId}"
          else .ok ()
        | _ => throw s!"'!{mdName}' entry ref is not MD_VALUE"
    | _ => throw s!"'!{mdName}' node malformed"
  | some _ => throw s!"'!{mdName}' unexpected entry count"

private def checkInstEq (bc : DecodedBcModule) (numGlobals : Nat) (nextScratch : Nat)
    (bi : DecodedBcInst) (ai : AirInst) : Except String Nat := do
  match bi, ai.op with
  | .phi rId _ edges, .phi airEdges =>
    if ai.result != some rId then throw s!"bitcode PHI result mismatch ({ai.result} != some {rId})"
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
    let (sc, ln) := bcDecodeCastType bc.types dstTy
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
  | .standard prod rId 19 (arrTy :: _), .alloca sid cnt =>
    if !prod || ai.result != rId then throw "bitcode ALLOCA result mismatch"
    let bcCnt ← bcAllocaCount bc.types arrTy
    if sid != nextScratch || bcCnt != cnt then
      throw s!"bitcode ALLOCA mismatch at {rId} (sid {nextScratch} vs {sid}, cnt {bcCnt} vs {cnt})"
    return nextScratch + 1
  | .standard prod rId 20 (p :: ty :: _), .load aP aIsSc aTag =>
    if !prod || ai.result != rId then throw "bitcode LOAD result mismatch"
    let (isSc, tag) := bcDecodeLoadType bc.types ty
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
  | .standard prod rId 34 (_ :: _ :: _ :: fnVal :: args), .call aName aArgs aProd =>
    if prod != aProd || ai.result != rId then
      throw s!"bitcode CALL producesValue/result mismatch for '{aName}'"
    if fnVal < numGlobals then throw s!"bitcode CALL target {fnVal} < numGlobals {numGlobals}"
    let fnIdx := fnVal - numGlobals
    match bc.functions[fnIdx]? with
    | none => throw s!"bitcode CALL fnIdx {fnIdx} OOB"
    | some fn =>
      if fn.name != aName then
        throw s!"bitcode CALL callee mismatch: decoded '{fn.name}' != traced '{aName}'"
      if args != aArgs then
        throw s!"bitcode CALL args mismatch for '{aName}'"
      return nextScratch
  | .standard prod rId 43 [_, ty, b, i0], .gep aB aI aIsByte aIsAlloca =>
    let isByte := bcIsI8Type bc.types ty
    if !prod || ai.result != rId || aIsAlloca || b != aB || i0 != aI || isByte != aIsByte then
      throw s!"bitcode GEP4 mismatch at {rId}"
    return nextScratch
  | .standard prod rId 43 [_, _, b, _, i1], .gep aB aI aIsByte aIsAlloca =>
    if !prod || ai.result != rId || !aIsAlloca || aIsByte || b != aB || i1 != aI then
      throw s!"bitcode GEP5 mismatch at {rId}"
    return nextScratch
  | .standard prod rId 44 (p :: v :: _), .store aP aV =>
    if prod || ai.result.isSome || rId.isSome || p != aP || v != aV then
      throw "bitcode STORE mismatch"
    return nextScratch
  | _, _ => throw "bitcode instruction opcode/shape mismatch against AirModule"

private def verifyBcConstants (types : Array DecodedBcType) (cBase : Nat)
    (bcConsts : Array DecodedBcConst) (airConsts : Array AirConst) : Except String Unit := do
  for i in List.range bcConsts.size do
    if !checkConstEq types cBase bcConsts[i]! airConsts[i]! then
      throw s!"bitcode constant[{i}] mismatch"

private def verifyBcBlocks (bc : DecodedBcModule) (air : AirModule) : Except String Unit := do
  let mut nextScratch := 0
  for b in List.range bc.blocks.size do
    let bcInsts := bc.blocks[b]!
    let airInsts := air.blocks[b]!
    if bcInsts.length != airInsts.length then
      throw s!"bitcode block[{b}] inst count mismatch ({bcInsts.length} != {airInsts.length})"
    for (bi, ai) in bcInsts.zip airInsts do
      nextScratch ← checkInstEq bc bc.globals.size nextScratch bi ai

def verifyDecodedBitcodeMatchesAir (mtlb : DecodedMetallib) (bc : DecodedBcModule)
    (air : AirModule) : Except String Unit :=
  if bc.globals.size != air.numGlobals then
    .error s!"bitcode globals count mismatch ({bc.globals.size} != {air.numGlobals})"
  else if bc.functions.size != air.numFunctions then
    .error s!"bitcode functions count mismatch ({bc.functions.size} != {air.numFunctions})"
  else
    match (List.range bc.functions.size).find? (fun i => !(bc.functions[i]!).isProto) with
    | none => .error "bitcode missing entry function definition"
    | some entryIdx =>
      let entryFn := bc.functions[entryIdx]!
      let expectedStage := if air.isVs then 0 else 1
      if !mtlb.functions.any (fun f => f.name == entryFn.name && f.stage == expectedStage) then
        .error s!"MTLB function list missing entry '{entryFn.name}' with stage={expectedStage}"
      else
        match bc.types[entryFn.fnTypeId]? with
        | none => .error "entry fn typeId OOB"
        | some td =>
          if td.code != 21 || td.ops.length < 2 then
            .error "invalid entry fn type in bitcode"
          else
            let bcParams := td.ops.length - 2
            if bcParams != air.params.size then
              .error s!"bitcode entry param count mismatch ({bcParams} != {air.params.size})"
            else
              match checkEntryMetadata bc air.isVs (bc.globals.size + entryIdx) with
              | .error e => .error e
              | .ok () =>
                if bc.constants.size != air.constants.size then
                  .error s!"bitcode constants count mismatch ({bc.constants.size} != {air.constants.size})"
                else
                  match verifyBcConstants bc.types (bc.globals.size + bc.functions.size)
                      bc.constants air.constants with
                  | .error e => .error e
                  | .ok () =>
                    if bc.blocks.size != air.blocks.size then
                      .error s!"bitcode block count mismatch ({bc.blocks.size} != {air.blocks.size})"
                    else
                      verifyBcBlocks bc air

def verifyMetallibMatchesAir (mtlbBytes : ByteArray) (air : AirModule) : Except String Unit :=
  match parseMetallibContainer mtlbBytes with
  | .error e => .error e
  | .ok mtlb =>
    match decodeLlvmBitcode mtlb.rawBitcode with
    | .error e => .error e
    | .ok bc => verifyDecodedBitcodeMatchesAir mtlb bc air

-- ============================================================================
-- Core-Only Soundness Theorems
-- ============================================================================

private theorem ite_err_eq_ok {c : Bool} {msg : String} {rest : Except String Unit}
    (h : (if c = true then .error msg else rest) = .ok ()) :
    c = false ∧ rest = .ok () := by
  cases c with
  | true => simp at h
  | false => exact ⟨rfl, h⟩

theorem verifyMetallibMatchesAir_rejects_bad_magic (air : AirModule) :
    (verifyMetallibMatchesAir (ByteArray.mk (Array.replicate 100 0)) air).isOk = false := by
  unfold verifyMetallibMatchesAir
  have hSz : (Array.replicate 100 (0 : UInt8)).size = 100 := by simp
  have hMagic : readAscii (ByteArray.mk (Array.replicate 100 0)) 0 4 =
      .ok "\x00\x00\x00\x00" := by
    unfold readAscii
    simp only [hSz, show 0 + 4 ≤ 100 by omega, ↓reduceIte, List.range_succ, List.range_zero,
      List.nil_append, List.singleton_append]
    have hg : ∀ i, i < 100 → (Array.replicate 100 (0 : UInt8)).getD i 0 = 0 := by
      intro i hi
      simp [Array.getD, hi]
    simp
  have hm : parseMetallibContainer (ByteArray.mk (Array.replicate 100 0)) =
      .error "MTLB bad magic '\x00\x00\x00\x00'" := by
    unfold parseMetallibContainer
    simp only [hSz, show ¬(100 < 88) by omega, ↓reduceIte, hMagic]
    rfl
  rw [hm]
  rfl

theorem verifyMetallibMatchesAir_ok_implies_counts (mtlbBytes : ByteArray) (air : AirModule)
    (hOk : verifyMetallibMatchesAir mtlbBytes air = .ok ()) :
    ∃ mtlb bc,
      parseMetallibContainer mtlbBytes = .ok mtlb ∧
      decodeLlvmBitcode mtlb.rawBitcode = .ok bc ∧
      bc.globals.size = air.numGlobals ∧
      bc.functions.size = air.numFunctions ∧
      bc.constants.size = air.constants.size ∧
      bc.blocks.size = air.blocks.size := by
  unfold verifyMetallibMatchesAir at hOk
  cases hm : parseMetallibContainer mtlbBytes with
  | error e => simp [hm] at hOk
  | ok mtlb =>
    simp only [hm] at hOk
    cases hbc : decodeLlvmBitcode mtlb.rawBitcode with
    | error e => simp [hbc] at hOk
    | ok bc =>
      simp only [hbc] at hOk
      refine ⟨mtlb, bc, rfl, hbc, ?_⟩
      unfold verifyDecodedBitcodeMatchesAir at hOk
      obtain ⟨hG, hOk⟩ := ite_err_eq_ok hOk
      obtain ⟨hF, hOk⟩ := ite_err_eq_ok hOk
      cases hEnt : (List.range bc.functions.size).find? (fun i => !(bc.functions[i]!).isProto) with
      | none => simp [hEnt] at hOk
      | some entryIdx =>
        simp only [hEnt] at hOk
        obtain ⟨_, hOk⟩ := ite_err_eq_ok hOk
        cases hTy : bc.types[(bc.functions[entryIdx]!).fnTypeId]? with
        | none => simp [hTy] at hOk
        | some td =>
          simp only [hTy] at hOk
          obtain ⟨_, hOk⟩ := ite_err_eq_ok hOk
          obtain ⟨_, hOk⟩ := ite_err_eq_ok hOk
          cases hMd : checkEntryMetadata bc air.isVs (bc.globals.size + entryIdx) with
          | error e => simp [hMd] at hOk
          | ok u =>
            cases u
            simp only [hMd] at hOk
            obtain ⟨hC, hOk⟩ := ite_err_eq_ok hOk
            cases hVc : verifyBcConstants bc.types (bc.globals.size + bc.functions.size)
                bc.constants air.constants with
            | error e => simp [hVc] at hOk
            | ok u2 =>
              cases u2
              simp only [hVc] at hOk
              obtain ⟨hB, _⟩ := ite_err_eq_ok hOk
              simp only [bne_eq_false_iff_eq] at hG hF hC hB
              exact ⟨hG, hF, hC, hB⟩

end Dxmt9AirValidator
