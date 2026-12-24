import Dxmt9D3dbcValidator.LowerValidator

/-!
# Certified D3DBC Front-End — Named Negative Controls (`F-SHADER-5.4`)

14 core-only refutation theorems proving `Dxmt9D3dbcValidator` rejects
malformed bytecodes, illegal register kinds, recursive calls, decode drift,
modifier/mask/saturation bugs, SM 1.x `TEXKILL`/D3D9 `LIT`/`strictMul` flaws,
missing loop dirty-register `Phi`s, wrong output saturation, and missing loop
iteration clamps.
-/

namespace Dxmt9D3dbcValidator

open Dxmt9AirValidator
open Dxmt9Semantics.D3dbc
open Dxmt9Semantics.ShaderControlFlow

private def mkEmptyIr (isVs : Bool) (major minor : Nat) (insts : Array IrInst)
    (blocks : Array IrBlock) (scratches : Array Nat := #[]) : IrModule :=
  { isVs := isVs, major := major, minor := minor,
    inputs := #[], outputs := #[], samplers := #[],
    scratchCounts := scratches, defFloats := [],
    blocks := blocks, insts := insts,
    extraVsPosField := none, extraFsColorField := none,
    outFieldCount := 0, maxConstIdx := 255, hasRuntimeConstWrites := false,
    useDirectBanks := false, useCompactInt := false, isRawBufferPull := false,
    vertexDefaultStride := 0, vertexStreamStrides := #[] }

private def emptyDecls : LowerDecls :=
  { defInts := [], defBools := [], scratchKinds := [],
    inputMeta := [], outputMeta := [], samplerMeta := [] }

-- 1. Rejects vs_1_0 version token.
theorem nc_bad_version_vs10 :
    decodeD3dbcWords #[0xfffe0100, 0x0000ffff] = .error "UnsupportedVersion" := rfl

-- 2. Rejects SM3 TEMPFLOAT16 register kind (type 16).
theorem nc_tempfloat16_rejected :
    decodeD3dbcWords #[0xffff0300, 0x02000001, 0x800f0000, 0x80e41000, 0x0000ffff] =
      .error "TempFloat16Unsupported" := rfl

-- 3. Rejects SM3 LABEL register kind used as a data operand (type 18).
theorem nc_label_reg_rejected :
    decodeD3dbcWords #[0xffff0300, 0x02000001, 0x800f0000, 0xa0e41000, 0x0000ffff] =
      .error "LabelUnsupported" := rfl

-- 4. Rejects recursive subroutine CALL cycles.
theorem nc_recursive_call_rejected :
    let prog : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[
        { opcode := kD3DSIO_CALL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0], relAddrTokens := #[0] },
        { opcode := kD3DSIO_RET, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] },
        { opcode := kD3DSIO_LABEL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0], relAddrTokens := #[0] },
        { opcode := kD3DSIO_CALL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0], relAddrTokens := #[0] },
        { opcode := kD3DSIO_RET, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] }
      ]
    }
    inlineD3dbcSubroutines prog = .error "InvalidOpcode" := rfl

-- 5. Rejects C++ decoded ShaderIR drift from raw words.
theorem nc_cpp_decode_drift_rejected :
    let raw := #[0xffff0200, 0x0000ffff]
    let badCpp : DecodedD3dbc := {
      isVs := true, major := 2, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    (match validateD3dbcDecode raw badCpp with | .error _ => true | .ok _ => false) = true := rfl

-- 6. Rejects wrong source modifier (neg vs identity) via top-level validator.
theorem nc_wrong_src_mod_rejected :
    let raw := #[0xffff0200, 0x02000001, 0x800f0000, 0x81e40001, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 2, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[{
        opcode := 1, controls := 0, predicated := false, coissue := false,
        predicateToken := 0, operands := #[0x800f0000, 0x81e40001], relAddrTokens := #[0, 0]
      }]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 }
    ]
    let ir := mkEmptyIr false 2 0 insts #[{ id := 0, insts := [0], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [{ pc := 0, instBegin := 0, instEnd := 1,
                           dstReg := some (0, 0), writtenVal := some 0,
                           legacyTexm := none, padCount := 0 }]]
    }
    validateD3dbcToIr tr = false := rfl

-- 7. Rejects wrong writeMask (DepthOut with 0xf instead of forced scalar 0x1) via top-level validator.
theorem nc_wrong_writemask_rejected :
    let raw := #[0xffff0200, 0x02000001, 0x900f0800, 0x80e40000, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 2, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[{
        opcode := 1, controls := 0, predicated := false, coissue := false,
        predicateToken := 0, operands := #[0x900f0800, 0x80e40000], relAddrTokens := #[0, 0]
      }]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 }
    ]
    let ir := mkEmptyIr false 2 0 insts #[{ id := 0, insts := [0], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [{ pc := 0, instBegin := 0, instEnd := 1,
                           dstReg := some (9, 0), writtenVal := none,
                           legacyTexm := none, padCount := 0 }]]
    }
    (d3dbcResolveEffectiveWriteMask 0xf 9 0 == 0xf) = false ∧
    validateD3dbcToIr tr = false := ⟨rfl, rfl⟩

-- 8. Rejects missing `_sat` on destination via top-level validator.
theorem nc_missing_sat_rejected :
    let raw := #[0xffff0200, 0x02000001, 0x801f0000, 0x80e40001, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 2, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[{
        opcode := 1, controls := 0, predicated := false, coissue := false,
        predicateToken := 0, operands := #[0x801f0000, 0x80e40001], relAddrTokens := #[0, 0]
      }]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 }
    ]
    let ir := mkEmptyIr false 2 0 insts #[{ id := 0, insts := [0], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [{ pc := 0, instBegin := 0, instEnd := 1,
                           dstReg := some (0, 0), writtenVal := some 0,
                           legacyTexm := none, padCount := 0 }]]
    }
    validateD3dbcToIr tr = false := rfl

-- 9. Rejects SM 1.x TEXKILL testing `.w` lane via top-level validator.
theorem nc_sm1_texkill_w_rejected :
    let raw := #[0xffff0101, 0x00000041, 0x800f0000, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 1, minor := 1, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[{
        opcode := 65, controls := 0, predicated := false, coissue := false,
        predicateToken := 0, operands := #[0x800f0000], relAddrTokens := #[0]
      }]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 },
      { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 0 3 },
      { result := 2, ty := ⟨.bool, 1⟩, dead := false, payload := .binaryOp .lt 1 0 },
      { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 2) }
    ]
    let ir := mkEmptyIr false 1 1 insts #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [{ pc := 0, instBegin := 0, instEnd := 4,
                           dstReg := none, writtenVal := none,
                           legacyTexm := none, padCount := 0 }]]
    }
    ((effectiveTexkillMask 1 0xf) == 0xf) = false ∧
    validateD3dbcToIr tr = false := ⟨rfl, rfl⟩

-- 10. Rejects LIT missing `src.y > 0` specular guard.
theorem nc_lit_missing_sy_guard_rejected :
    semD3d9LitSpecularActive Dxmt9Semantics.RatQ.one Dxmt9Semantics.RatQ.zero = false := rfl

-- 11. Rejects missing strict zero-times-NaN/Inf mul select guard via top-level validator.
theorem nc_missing_strict_mul_guard_rejected :
    let raw := #[0xffff0200, 0x03000005, 0x800f0000, 0x80e40001, 0x80e40002, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 2, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[{
        opcode := 5, controls := 0, predicated := false, coissue := false,
        predicateToken := 0, operands := #[0x800f0000, 0x80e40001, 0x80e40002],
        relAddrTokens := #[0, 0, 0]
      }]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 },
      { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .mul 0 0 }
    ]
    let ir := mkEmptyIr false 2 0 insts #[{ id := 0, insts := [0, 1], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := true, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [{ pc := 0, instBegin := 0, instEnd := 2,
                           dstReg := some (0, 0), writtenVal := some 1,
                           legacyTexm := none, padCount := 0 }]]
    }
    validateD3dbcToIr tr = false := rfl

-- 12. Rejects LOOP missing header Phi for a dirty register mutated inside body via top-level validator.
theorem nc_loop_missing_dirty_phi_rejected :
    let raw := #[0xffff0300,
                 0x0200001b, 0xf0e40800, 0xf0e40000,
                 0x02000001, 0x800f0000, 0x80e40001,
                 0x0000001d,
                 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[
        { opcode := 27, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0xf0e40800, 0xf0e40000], relAddrTokens := #[0, 0] },
        { opcode := 1, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0x800f0000, 0x80e40001], relAddrTokens := #[0, 0] },
        { opcode := 29, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] }
      ]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.int32, 1⟩, dead := false, payload := .constInt 0 },
      { result := 1, ty := ⟨.int32, 1⟩, dead := false, payload := .constInt 255 },
      { result := 2, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool false },
      { result := 3, ty := ⟨.int32, 1⟩, dead := false, payload := .ternaryOp .select 2 1 0 },
      { result := 4, ty := ⟨.int32, 1⟩, dead := false, payload := .phi [(0, 0)] }
    ]
    let ir := mkEmptyIr false 3 0 insts #[{ id := 0, insts := [0, 1, 2, 3, 4], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.loopNode 0 0 0 0 4 none 3 0 true none [] [] []]
    }
    (prescanLoopDirtyRegs dec emptyDecls 1).contains (0, 0) = true ∧
    validateD3dbcToIr tr = false := by
  dsimp only
  refine ⟨by decide, ?_⟩
  have hDec : decodeD3dbcWords #[0xffff0300,
                 0x0200001b, 0xf0e40800, 0xf0e40000,
                 0x02000001, 0x800f0000, 0x80e40001,
                 0x0000001d,
                 0x0000ffff] = .ok {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[
        { opcode := 27, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0xf0e40800, 0xf0e40000], relAddrTokens := #[0, 0] },
        { opcode := 1, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0x800f0000, 0x80e40001], relAddrTokens := #[0, 0] },
        { opcode := 29, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] }
      ]
    } := by rfl
  simp only [validateD3dbcToIr, validateD3dbcToIrWithReason, validateD3dbcDecode,
    hDec, bind, Except.bind, ne_eq]
  rfl

-- 13. Rejects wrong output saturation policy via top-level validator (SM 1.x PS missing sat).
theorem nc_wrong_output_sat_rejected :
    let raw := #[0xffff0101, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 1, minor := 1, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 },
      { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 }
    ]
    let ir : IrModule := {
      mkEmptyIr false 1 1 insts #[{ id := 0, insts := [0, 1], term := .ret }] with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]
    }
    let decls : LowerDecls := {
      emptyDecls with
      outputMeta := [{ outId := 0, regIdx := 0, semanticOrd := 1, usage := 10,
                       usageIdx := 0, locationIdx := 0, originKindOrd := 8, lanes := 4 }]
    }
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := decls, ir := ir,
      body := [.retNode 0 0 true 0]
    }
    Dxmt9Semantics.ShaderAluParity.shouldSaturateShaderOutput true 3 .color = false ∧
    Dxmt9Semantics.ShaderAluParity.shouldSaturateShaderOutput false 1 .color = true ∧
    validateD3dbcToIr tr = false := ⟨rfl, rfl, rfl⟩

-- 14. Rejects loop iteration count clamp constant != 255 via top-level validator.
theorem nc_wrong_loop_clamp_rejected :
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.int32, 1⟩, dead := false, payload := .constInt 256 },
      { result := 1, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool false },
      { result := 2, ty := ⟨.int32, 1⟩, dead := false, payload := .ternaryOp .select 1 0 0 }
    ]
    let ir := mkEmptyIr false 3 0 insts #[{ id := 0, insts := [0, 1, 2], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false,
      rawWords := #[0xffff0300, 0x0000ffff],
      cppDecoded := { isVs := false, major := 3, minor := 0, usesTexture := false,
                      samplerTexTypes := Array.replicate 16 0, insts := #[] },
      decls := emptyDecls, ir := ir,
      body := [.loopNode 0 0 0 0 0 none 2 0 false none [] [] []]
    }
    validateD3dbcToIr tr = false := rfl

-- 15. F15: Rejects IF condBr with swapped then/else branch targets.
theorem nc_if_swapped_branch_targets_rejected :
    let raw := #[0xffff0300, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true }
    ]
    let blocks : Array IrBlock := #[
      { id := 0, insts := [0], term := .condBr 0 2 1 },
      { id := 1, insts := [], term := .br 3 },
      { id := 2, insts := [], term := .br 3 },
      { id := 3, insts := [], term := .ret }
    ]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := mkEmptyIr false 3 0 insts blocks,
      body := [
        .ifNode 0 0 0 0 (some 3) (some 1) (some 2) false false false
          [.block 1 []] [.block 2 []] []
      ]
    }
    validateD3dbcToIr tr = false := rfl

-- 16. F15: Rejects intra-block use-before-def in IR block inst order.
theorem nc_intra_block_use_before_def_rejected :
    let raw := #[0xffff0300, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0 },
      { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .neg 0 }
    ]
    let ir := mkEmptyIr false 3 0 insts #[{ id := 0, insts := [1, 0], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [], .retNode 0 0 false 0]
    }
    validateD3dbcToIr tr = false := rfl

-- 17. F15: Rejects loop preheader branching to exitBlk instead of header.
theorem nc_loop_bad_preheader_target_rejected :
    let raw := #[0xffff0300, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.int32, 1⟩, dead := false, payload := .constInt 0 },
      { result := 1, ty := ⟨.int32, 1⟩, dead := false, payload := .constInt 255 },
      { result := 2, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true }
    ]
    let blocks : Array IrBlock := #[
      { id := 0, insts := [0, 1], term := .br 2 },
      { id := 1, insts := [2], term := .condBr 2 2 2 },
      { id := 2, insts := [], term := .ret }
    ]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := mkEmptyIr false 3 0 insts blocks,
      body := [.loopNode 0 0 1 2 0 none 1 0 false none [] [] []]
    }
    validateD3dbcToIr tr = false := rfl

-- 18. F15: Rejects retNode whose block terminator is not `.ret`.
theorem nc_ret_node_non_ret_term_rejected :
    let raw := #[0xffff0300, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let ir := mkEmptyIr false 3 0 #[] #[{ id := 0, insts := [], term := .br 0 }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.retNode 0 0 false 0]
    }
    validateD3dbcToIr tr = false := rfl

-- 19. F25: Rejects unplaced live instruction in lowered IR.
theorem nc_f25_unplaced_live_inst_rejected :
    let raw := #[0xffff0300, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0 }
    ]
    let ir := mkEmptyIr false 3 0 insts #[{ id := 0, insts := [], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [], .retNode 0 0 false 0]
    }
    validateD3dbcToIr tr = false := rfl

-- 20. F25: Rejects uncovered live side-effect (extra DISCARD) in lowered IR.
theorem nc_f25_extra_live_discard_rejected :
    let raw := #[0xffff0300, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true },
      { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 0) }
    ]
    let ir := mkEmptyIr false 3 0 insts #[{ id := 0, insts := [0, 1], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [], .retNode 0 0 false 0]
    }
    validateD3dbcToIr tr = false := rfl

-- 21. F25: Rejects cross-block non-dominating operand definition.
theorem nc_f25_non_dominating_def_rejected :
    let raw := #[0xffff0300, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .neg 1 },
      { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0 }
    ]
    let blocks : Array IrBlock := #[
      { id := 0, insts := [0], term := .br 1 },
      { id := 1, insts := [1], term := .ret }
    ]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := mkEmptyIr false 3 0 insts blocks,
      body := [.block 0 [], .block 1 [], .retNode 0 1 false 0]
    }
    validateD3dbcToIr tr = false := rfl

-- 22. F25: Rejects wrong SampleTex result type (vec1 instead of f32x4).
theorem nc_f25_sample_wrong_type_rejected :
    let raw := #[0xffff0300, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 },
      { result := 1, ty := ⟨.float32, 1⟩, dead := false,
        payload := .sampleTex 0 .plain 0 none none none false false }
    ]
    let ir := mkEmptyIr false 3 0 insts #[{ id := 0, insts := [0, 1], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [], .retNode 0 0 false 0]
    }
    validateD3dbcToIr tr = false := rfl

-- 23. F25: Rejects float BinaryOp returning int32.
theorem nc_f25_bin_wrong_scalar_rejected :
    let raw := #[0xffff0300, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0, insts := #[]
    }
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 },
      { result := 1, ty := ⟨.int32, 4⟩, dead := false, payload := .binaryOp .add 0 0 }
    ]
    let ir := mkEmptyIr false 3 0 insts #[{ id := 0, insts := [0, 1], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [], .retNode 0 0 false 0]
    }
    validateD3dbcToIr tr = false := rfl

-- 24. F25: Rejects uncovered D3D9 executable instruction (mov).
theorem nc_f25_uncovered_d3dbc_inst_rejected :
    let raw := #[0xffff0300, 0x03000001, 0x800f0000, 0x80e40000, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[{ opcode := 1, controls := 0, predicated := false, coissue := false,
                   predicateToken := 0, operands := #[0x800f0000, 0x80e40000],
                   relAddrTokens := #[0, 0] }]
    }
    let ir := mkEmptyIr false 3 0 #[] #[{ id := 0, insts := [], term := .ret }]
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := emptyDecls, ir := ir,
      body := [.block 0 [], .retNode 1 0 false 0]
    }
    validateD3dbcToIr tr = false := rfl

end Dxmt9D3dbcValidator
