import Dxmt9CrossValidator.TileEquivProof

/-!
# Negative & Positive `by decide` Controls (`Dxmt9CrossValidator.NegativeControls`)

Verifies every cross-domain soundness guard rejects tampered inputs and accepts
a valid fused-subpass bundle.
-/

namespace Dxmt9CrossValidator

open Dxmt9AirValidator
open Dxmt9MslValidator
open Dxmt9D3dbcValidator
open Dxmt9TbdrValidator

private def mkBasePsIr (hasDiscard writesDepth : Bool) (fusedSlot : Option Nat) : IrModule :=
  let outTy : ValueType := if writesDepth then ⟨.float32, 1⟩ else ⟨.float32, 4⟩
  let baseInsts : Array IrInst :=
    #[{ result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 },
      { result := 1, ty := ⟨.float32, 4⟩, dead := false,
        payload := .sampleTex 0 .plain 0 none none none false false }]
  let discInst : Array IrInst :=
    if hasDiscard then
      #[{ result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .discard none }]
    else #[]
  let storeInst : IrInst :=
    { result := if hasDiscard then 3 else 2, ty := ⟨.void, 0⟩, dead := false,
      payload := .storeOutput 0 (if writesDepth then 0 else 1) }
  let insts := baseInsts ++ discInst ++ #[storeInst]
  { isVs := false, major := 2, minor := 0,
    inputs := #[],
    outputs := #[{ id := 0, ty := outTy, outFieldIdx := 0 }],
    samplers := #[{ index := 0, texType := .twoD, isDepth := false, isShadow := false,
                    isHalf := false, fusedTileSlot := fusedSlot }],
    scratchCounts := #[], defFloats := [],
    blocks := #[{ id := 0, insts := List.range insts.size, term := .ret }],
    insts,
    extraVsPosField := none, extraFsColorField := none, outFieldCount := 1,
    maxConstIdx := 0, hasRuntimeConstWrites := false, useDirectBanks := false,
    useCompactInt := false, isRawBufferPull := false,
    vertexDefaultStride := 0, vertexStreamStrides := #[] }

private def mkDummyAir (params : Array AirParamRole) : AirModule :=
  { isVs := false, numGlobals := 0, numFunctions := 1, globals := #[], constants := #[],
    params, outFieldCount := 1, blocks := #[] }

private def mkDummyMslAbi (params : Array MslParamBinding) (writesDepth : Bool := false) :
    MslAbiDecl :=
  { isVs := false, colorOutputCount := 1, halfColorOutputMask := 0, writesDepth,
    multisampleMaskActive := false, hasPointCoord := false, hasVFace := false,
    useFunctionConstants := false, usesDirectBanks := false, usesCompactInt := false,
    params, outFields := #[{ idx := 0, ty := ⟨.float32, 4⟩ }], predeclared := [] }

private def mkBaseTbdrCtx : TbdrDrawCrossContext :=
  { colorWriteMask := 1, fullOverColorMask := 0, fullOverDepth := false,
    physColorCount := 2,
    logToPhys := [1, 255, 255, 255, 0, 255, 255, 255],
    tileReadPhys := [0],
    boundSampledTexMask := 1, extSampledMask := 0, hasDepthOrStencil := false }

private def emptyAirWitness : TranslationWitness :=
  { irToEmitBb := #[], valMap := #[], narrowMask := #[],
    scratchAllocaIds := #[], rawStreamBaseIds := #[], fetch4OfsIds := #[] }

private def errMsgEq (r : Except String Unit) (expected : String) : Bool :=
  match r with
  | .error msg => msg == expected
  | .ok () => false

private theorem errMsgEq_to_error {r : Except String Unit} {expected : String}
    (h : errMsgEq r expected = true) : r = .error expected := by
  cases r with
  | ok _ => cases h
  | error msg => simpa [errMsgEq] using h

private theorem mk_cross_err_control (b : CrossBundle) (m : IrModule) (expected : String)
    (hp : primaryIrOf b = some m)
    (h : errMsgEq (validateCrossChecks b m) expected = true) :
    validateCrossBundle b = false ∧ errMsgEq (validateCrossChecks b m) expected = true := by
  refine ⟨?_, h⟩
  unfold validateCrossBundle validateCrossBundleWithReason
  rw [hp]
  dsimp only
  rw [errMsgEq_to_error h]
  cases checkRequiredSections b <;> cases checkSubValidators b <;> rfl

private def mkCrossAirBundle (m : IrModule) (u : ShaderUsageClaim)
    (tc : TbdrDrawCrossContext := mkBaseTbdrCtx) : CrossBundle :=
  { usageClaim := u
    tbdrCtx := tc
    airTrace := some { mode := .strict, preIr := m, expIr := m,
                       air := mkDummyAir #[.texture 0 false false false .twoD],
                       witness := emptyAirWitness } }

-- 1. Discard hidden from usageClaim (exercising validateCrossBundle and validateCrossChecks)
theorem nc_cross_rejects_hidden_discard :
    let m := mkBasePsIr true false none
    let b := mkCrossAirBundle m { isVs := false, samplerMask := 1, psUsesDiscard := false }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossChecks b m)
      "cross: discard-capable IR violates usageClaim/fullOver/fragmentless guard" = true := by
  dsimp only; exact mk_cross_err_control _ _ _ rfl (by decide)

-- 2. Discard combined with fullOver color overwrite
theorem nc_cross_rejects_discard_with_fullover :
    let m := mkBasePsIr true false none
    let b := mkCrossAirBundle m { isVs := false, samplerMask := 1, psUsesDiscard := true }
      { mkBaseTbdrCtx with fullOverColorMask := 1 }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossChecks b m)
      "cross: discard-capable IR violates usageClaim/fullOver/fragmentless guard" = true := by
  dsimp only; exact mk_cross_err_control _ _ _ rfl (by decide)

-- 3. oDepth writer hidden from usageClaim
theorem nc_cross_rejects_hidden_depth_write :
    let m := mkBasePsIr false true none
    let b := mkCrossAirBundle m { isVs := false, samplerMask := 1, psWritesDepth := false }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossChecks b m)
      "cross: depth-writing IR violates usageClaim/fragmentless guard" = true := by
  dsimp only; exact mk_cross_err_control _ _ _ rfl (by decide)

-- 4. fragmentlessDepthOnly on depth-writing PS
theorem nc_cross_rejects_fragmentless_on_depth_write :
    let m := mkBasePsIr false true none
    let b := mkCrossAirBundle m
      { isVs := false, samplerMask := 1, psWritesDepth := true, fragmentlessDepthOnly := true }
      { mkBaseTbdrCtx with colorWriteMask := 0, hasDepthOrStencil := true }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossChecks b m)
      "cross: depth-writing IR violates usageClaim/fragmentless guard" = true := by
  dsimp only; exact mk_cross_err_control _ _ _ rfl (by decide)

-- 5. Live external sampler omitted from usageClaim.samplerMask
theorem nc_cross_rejects_dropped_live_sampler :
    let m := mkBasePsIr false false none
    let b := mkCrossAirBundle m { isVs := false, samplerMask := 0 }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossChecks b m)
      "cross: usageClaim.samplerMask omits live external IR sampler" = true := by
  dsimp only; exact mk_cross_err_control _ _ _ rfl (by decide)

-- 5b. Unlinked ABI postIr vs MSL ir rejected by validateCrossBundle and validateCrossChecks
theorem nc_cross_rejects_unlinked_abi_msl :
    let m1 := mkBasePsIr false false none
    let m2 := mkBasePsIr true false none
    let b : CrossBundle := {
      usageClaim := { isVs := false, samplerMask := 1, psUsesDiscard := true }
      tbdrCtx := mkBaseTbdrCtx
      abiTrace := some { mode := .strict,
                         cfg := (default : AbiInputConfig),
                         abi := (default : AbiContractSummary),
                         preIr := m1, midIr := m1, postIr := m1,
                         abiWitness := (default : AbiWitness),
                         optWitness := (default : OptWitness) }
      mslTrace := some { mode := .strict, ir := m2,
                         prog := { abi := mkDummyMslAbi #[], body := [] } }
    }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossChecks b m1) "cross: abiTrace.postIr mismatches mslTrace.ir" = true := by
  decide

-- 5c. loweringTrace present with drawOpId = none rejected
theorem nc_cross_rejects_lowering_without_draw_op_id :
    let m := mkBasePsIr false false none
    let b : CrossBundle := {
      mkCrossAirBundle m { isVs := false, samplerMask := 1 } with
      drawOpId := none
      loweringTrace := some {}
    }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossChecks b m) "cross: lowering trace cross-binding mismatch" = true := by
  dsimp only; exact mk_cross_err_control _ _ _ rfl (by decide)

-- 5d. Non-1:1 psCoordTrace (scaleU = 2) rejected
theorem nc_cross_rejects_non_identity_ps_coord :
    let m := mkBasePsIr false false (some 4)
    let b : CrossBundle := {
      usageClaim := { isVs := false, samplerMask := 1, fusedTilePairs := [(0, 4)] }
      tbdrCtx := mkBaseTbdrCtx
      airTrace := some { mode := .strict, preIr := m, expIr := m,
                         air := mkDummyAir #[.tileColor 4], witness := emptyAirWitness }
      psCoordTrace := some {
        isPixelShader := true, major := 2, insts := [],
        claimed := [{ kind := .texcoordXY, tcIndex := 0,
                      scaleU := { kind := .literal, val := { num := 2, den := 1 } },
                      biasU := { kind := .literal, val := { num := 0, den := 1 } },
                      scaleV := { kind := .literal, val := { num := 1, den := 1 } },
                      biasV := { kind := .literal, val := { num := 0, den := 1 } } }] }
    }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossChecks b m)
      "cross: psCoordTrace lacks valid 1:1 proof for fused tile sampler" = true := by
  dsimp only; exact mk_cross_err_control _ _ _ rfl (by decide)

-- 5f. psCoordTrace opcode list mismatching d3dbcTrace rejected
theorem nc_cross_rejects_ps_coord_d3dbc_mismatch :
    let m := mkBasePsIr false false none
    let prog : DecodedD3dbc :=
      { isVs := false, major := 2, minor := 0, usesTexture := false, samplerTexTypes := #[],
        insts := #[{ opcode := 1, controls := 0, predicated := false, coissue := false,
                     predicateToken := 0, operands := #[], relAddrTokens := #[] }] }
    let emptyDecls : LowerDecls :=
      { defInts := [], defBools := [], scratchKinds := [],
        inputMeta := [], outputMeta := [], samplerMeta := [] }
    let b : CrossBundle := {
      mkCrossAirBundle m { isVs := false, samplerMask := 1 } with
      d3dbcTrace := some { strictFloat := false, rawWords := #[], cppDecoded := prog,
                           decls := emptyDecls, ir := m, body := [] }
      psCoordTrace := some { isPixelShader := true, major := 2,
                             insts := [{ opcode := 2 }], claimed := [] }
    }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossChecks b m)
      "cross: psCoordTrace instructions mismatch d3dbcTrace" = true := by
  decide

-- 5e. SM 1.x PS writing only r0.rgb (missing .a) must NOT claim full color mask
theorem nc_cross_sm1_partial_r0_write :
    let prog : DecodedD3dbc :=
      { isVs := false, major := 1, minor := 4, usesTexture := false, samplerTexTypes := #[],
        insts := #[{ opcode := 1, controls := 0, predicated := false, coissue := false,
                     predicateToken := 0, operands := #[0x00070000, 0x80e40000],
                     relAddrTokens := #[0, 0] }] }
    d3dbcPsUncondFullColorMask prog = 0 := by decide

-- 6. AIR tileColor missing or texture alias present
theorem nc_cross_rejects_air_tile_mismatch :
    checkAirTileBindings (mkDummyAir #[.texture 0 false false false .twoD]) [(0, 4)] = false := by
  decide

-- 7. MSL tile binding slot mismatch
theorem nc_cross_rejects_msl_tile_mismatch :
    checkMslTileBindings (mkDummyMslAbi #[.tile 0 5]) [(0, 4)] = false := by decide

-- 8. MSL tile binding aliases color output slot
theorem nc_cross_rejects_msl_tile_output_alias :
    checkMslTileBindings (mkDummyMslAbi #[.tile 0 0]) [(0, 0)] = false := by decide

-- 9. TBDR unmapped tile logical slot
theorem nc_cross_rejects_tbdr_unmapped_tile_slot :
    checkTbdrTileBindings mkBaseTbdrCtx [(0, 5)] = false := by decide

-- 10. TBDR tile logical slot aliases active output slot
theorem nc_cross_rejects_tbdr_alias_output_slot :
    checkTbdrTileBindings mkBaseTbdrCtx [(0, 0)] = false := by decide

-- 11. D3DBC predicated `oC0` write rejected from unconditional full color mask
theorem nc_cross_d3dbc_predicated_write_not_uncond :
    let prog : DecodedD3dbc :=
      { isVs := false, major := 2, minor := 0, usesTexture := false, samplerTexTypes := #[],
        insts := #[{ opcode := 1, controls := 0, predicated := true, coissue := false,
                     predicateToken := 0xb0000000,
                     operands := #[0x800f0800, 0x80e40000], relAddrTokens := #[0, 0] }] }
    d3dbcPsUncondFullColorMask prog = 0 := by decide

-- 12. D3DBC subroutine / post-RET `oC0` write rejected from unconditional full color mask
theorem nc_cross_d3dbc_post_ret_write_not_uncond :
    let prog : DecodedD3dbc :=
      { isVs := false, major := 2, minor := 0, usesTexture := false, samplerTexTypes := #[],
        insts := #[{ opcode := 28, controls := 0, predicated := false, coissue := false,
                     predicateToken := 0, operands := #[], relAddrTokens := #[] },
                   { opcode := 30, controls := 0, predicated := false, coissue := false,
                     predicateToken := 0, operands := #[0], relAddrTokens := #[0] },
                   { opcode := 1, controls := 0, predicated := false, coissue := false,
                     predicateToken := 0, operands := #[0x800f0800, 0x80e40000],
                     relAddrTokens := #[0, 0] }] }
    d3dbcPsUncondFullColorMask prog = 0 := by decide

-- 13. Valid fused-tile replacement and AIR/MSL/TBDR bindings accepted
theorem pc_cross_valid_fused_bindings :
    let sIr := mkBasePsIr false false none
    let fIr := mkBasePsIr false false (some 4)
    irFusedReplacementValid sIr fIr [(0, 4)] = true ∧
    checkAirTileBindings (mkDummyAir #[.tileColor 4]) [(0, 4)] = true ∧
    checkMslTileBindings (mkDummyMslAbi #[.tile 0 4]) [(0, 4)] = true ∧
    checkTbdrTileBindings mkBaseTbdrCtx [(0, 4)] = true := by decide

-- 14. Missing section listed in requiredSections fails closed (`F4`)
theorem nc_cross_rejects_missing_required_section :
    let m := mkBasePsIr false false none
    let b : CrossBundle := {
      mkCrossAirBundle m { isVs := false, samplerMask := 1 } with
      requiredSections := ["AIR_TRACE", "D3DBC"]
    }
    validateCrossBundle b = false ∧
    errMsgEq (validateCrossBundleWithReason b)
      "cross: missing required section 'D3DBC'" = true := by
  decide

-- 15. Heaven-style vs_3_0 ColMajorMat4 (mul + 3*mad) and RowMajorMat4 / partial-TC controls
private def mkColMat4Vs (defReg : Option Nat := none) (dropW : Bool := false)
    (writeZwBeforeXy : Bool := false) : DecodedD3dbc :=
  let defInst : Array D3dbcInst := match defReg with
    | some r => #[{ opcode := 81, controls := 0, predicated := false, coissue := false,
                    predicateToken := 0, operands := #[0xa00f0000 ||| r.toUInt32, 0, 0, 0, 0],
                    relAddrTokens := #[0, 0, 0, 0, 0] }]
    | none => #[]
  let wInst : Array D3dbcInst :=
    if dropW then
      #[{ opcode := 1, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0xe00f0000, 0x80e40000], relAddrTokens := #[0, 0] }]
    else
      #[{ opcode := 4, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0xe00f0000, 0xa0e40003, 0x90ff0000, 0x80e40000],
          relAddrTokens := #[0, 0, 0, 0] }]
  let zwInst : Array D3dbcInst :=
    if writeZwBeforeXy then
      #[{ opcode := 4, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0xe00c0001, 0x90e40001, 0xa0e40004, 0xa0e40004],
          relAddrTokens := #[0, 0, 0, 0] }]
    else #[]
  let decls : Array D3dbcInst := #[
    { opcode := 31, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0x80000000, 0x900f0000], relAddrTokens := #[0, 0] },
    { opcode := 31, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0x80000005, 0x900f0001], relAddrTokens := #[0, 0] },
    { opcode := 31, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0x80000000, 0xe00f0000], relAddrTokens := #[0, 0] },
    { opcode := 31, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0x80000005, 0xe00f0001], relAddrTokens := #[0, 0] }
  ]
  let body : Array D3dbcInst := #[
    { opcode := 5, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0x800f0000, 0xa0e40001, 0x90550000], relAddrTokens := #[0, 0, 0] },
    { opcode := 4, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0x800f0000, 0xa0e40000, 0x90000000, 0x80e40000], relAddrTokens := #[0, 0, 0, 0] },
    { opcode := 4, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0x800f0000, 0xa0e40002, 0x90aa0000, 0x80e40000], relAddrTokens := #[0, 0, 0, 0] }
  ]
  let movTc : D3dbcInst :=
    { opcode := 1, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0xe0030001, 0x90e40001], relAddrTokens := #[0, 0] }
  { isVs := true, major := 3, minor := 0, usesTexture := false, samplerTexTypes := #[],
    insts := decls ++ defInst ++ body ++ wInst ++ zwInst ++ #[movTc] }

theorem pc_cross_col_mat4_vs_recognized :
    d3dbcVsPosTransformFacts (mkColMat4Vs none false false) =
      ({ kind := 2, constRegs := [0, 1, 2, 3] }, [0, -1, -1, -1, -1, -1, -1, -1]) := by decide

theorem nc_cross_col_mat4_def_override_rejected :
    (d3dbcVsPosTransformFacts (mkColMat4Vs (some 3) false false)).1.kind = 0 := by decide

theorem nc_cross_col_mat4_missing_axis_rejected :
    (d3dbcVsPosTransformFacts (mkColMat4Vs none true false)).1.kind = 0 := by decide

theorem pc_cross_col_mat4_zw_before_xy_keeps_tc0 :
    d3dbcVsPosTransformFacts (mkColMat4Vs none false true) =
      ({ kind := 2, constRegs := [0, 1, 2, 3] }, [0, -1, -1, -1, -1, -1, -1, -1]) := by decide

theorem nc_cross_col_mat4_const_reg_mismatch_rejected :
    let m := { mkBasePsIr false false none with isVs := true, samplers := #[] }
    let prog := mkColMat4Vs none false false
    let emptyDecls : LowerDecls :=
      { defInts := [], defBools := [], scratchKinds := [],
        inputMeta := [], outputMeta := [], samplerMeta := [] }
    let b : CrossBundle := {
      usageClaim := {
        isVs := true, samplerMask := 0,
        vsPosTransformKind := 2, vsPosConstRegs := [4, 5, 6, 7] }
      tbdrCtx := mkBaseTbdrCtx
      airTrace := some { mode := .strict, preIr := m, expIr := m,
                         air := { mkDummyAir #[] with isVs := true },
                         witness := emptyAirWitness }
      d3dbcTrace := some { strictFloat := false, rawWords := #[], cppDecoded := prog,
                           decls := emptyDecls, ir := m, body := [] }
    }
    errMsgEq (validateCrossChecks b m) "cross: D3DBC usage facts mismatch usageClaim" = true := by
  decide

-- 16. FXC float4(v0.xyz, 1.0) MAD idiom (DirectNdcW1 = 4, RowMajorMat4W1 = 5)
private def mkPosW1Vs (defXBits : UInt32 := 0x3f800000) (useDp4 : Bool := false)
    (mixV0AndR0 : Bool := false) (badSwizzle : Bool := false) : DecodedD3dbc :=
  let decls : Array D3dbcInst := #[
    { opcode := 31, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0x80000000, 0x900f0000], relAddrTokens := #[0, 0] },
    { opcode := 31, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0x80000000, 0xe00f0000], relAddrTokens := #[0, 0] }
  ]
  let defC4 : D3dbcInst :=
    { opcode := 81, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[0xa00f0004, defXBits, 0x00000000, 0x00000000, 0x00000000],
      relAddrTokens := #[0, 0, 0, 0, 0] }
  let cMulTok : UInt32 := if badSwizzle then 0xa0410004 else 0xa0400004
  let madInst (dst : UInt32) : D3dbcInst :=
    { opcode := 4, controls := 0, predicated := false, coissue := false, predicateToken := 0,
      operands := #[dst, 0x90240000, cMulTok, 0xa0150004], relAddrTokens := #[0, 0, 0, 0] }
  let body : Array D3dbcInst :=
    if !useDp4 then #[madInst 0xe00f0000]
    else
      let wSrc := if mixV0AndR0 then (0x90e40000 : UInt32) else (0x80e40000 : UInt32)
      #[
        madInst 0x800f0000,
        { opcode := 9, controls := 0, predicated := false, coissue := false, predicateToken := 0,
          operands := #[0xe0010000, 0x80e40000, 0xa0e40000], relAddrTokens := #[0, 0, 0] },
        { opcode := 9, controls := 0, predicated := false, coissue := false, predicateToken := 0,
          operands := #[0xe0020000, 0x80e40000, 0xa0e40001], relAddrTokens := #[0, 0, 0] },
        { opcode := 9, controls := 0, predicated := false, coissue := false, predicateToken := 0,
          operands := #[0xe0040000, 0x80e40000, 0xa0e40002], relAddrTokens := #[0, 0, 0] },
        { opcode := 9, controls := 0, predicated := false, coissue := false, predicateToken := 0,
          operands := #[0xe0080000, wSrc, 0xa0e40003], relAddrTokens := #[0, 0, 0] }
      ]
  { isVs := true, major := 3, minor := 0, usesTexture := false, samplerTexTypes := #[],
    insts := #[defC4] ++ decls ++ body }

theorem pc_cross_direct_ndc_w1_recognized :
    (d3dbcVsPosTransformFacts (mkPosW1Vs 0x3f800000 false false false)).1 =
      { kind := 4, constRegs := [0, 0, 0, 0] } := by decide

theorem pc_cross_row_mat4_w1_recognized :
    (d3dbcVsPosTransformFacts (mkPosW1Vs 0x3f800000 true false false)).1 =
      { kind := 5, constRegs := [0, 1, 2, 3] } := by decide

theorem nc_cross_direct_ndc_w1_bad_def_rejected :
    (d3dbcVsPosTransformFacts (mkPosW1Vs 0x3f000000 false false false)).1.kind = 0 := by decide

theorem nc_cross_direct_ndc_w1_bad_swizzle_rejected :
    (d3dbcVsPosTransformFacts (mkPosW1Vs 0x3f800000 false false true)).1.kind = 0 := by decide

theorem nc_cross_row_mat4_w1_mixed_v0_r0_rejected :
    (d3dbcVsPosTransformFacts (mkPosW1Vs 0x3f800000 true true false)).1.kind = 0 := by decide

end Dxmt9CrossValidator