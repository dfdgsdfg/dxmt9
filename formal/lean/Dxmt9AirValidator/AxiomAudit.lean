import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.AirLang
import Dxmt9AirValidator.Narrowing
import Dxmt9AirValidator.ExpandDiscard
import Dxmt9AirValidator.SymAst
import Dxmt9AirValidator.SymExec
import Dxmt9AirValidator.SymExecSound
import Dxmt9AirValidator.ValidatorCore
import Dxmt9AirValidator.ValidatorLemmas
import Dxmt9AirValidator.Validator
import Dxmt9AirValidator.BitcodeDecode
import Dxmt9AirValidator.BitcodeVerify
import Dxmt9AirValidator.NegativeControls

/-!
# Certified AIR Validator — Core-Only Axiom Audit

Verifies every headline theorem across all 12 proof modules depends solely on
Lean 4 core axioms (`propext`, `Classical.choice`, `Quot.sound`).
-/

-- Oracle (6)
#print axioms Dxmt9AirValidator.lawfulOracle_inhabited
#print axioms Dxmt9AirValidator.vsDirectBankForReg_lt_11
#print axioms Dxmt9AirValidator.psDirectBank_bitvec_roundtrip
#print axioms Dxmt9AirValidator.vsDirectBank_bitvec_roundtrip
#print axioms Dxmt9AirValidator.xor_true_eq_not
#print axioms Dxmt9AirValidator.constBoolMask_bit_extract

-- IrLang (3)
#print axioms Dxmt9AirValidator.evalIrFrom_fuel_mono
#print axioms Dxmt9AirValidator.evalIr_fuel_mono
#print axioms Dxmt9AirValidator.evalIr_deterministic

-- AirLang (3)
#print axioms Dxmt9AirValidator.evalAirFrom_fuel_mono
#print axioms Dxmt9AirValidator.evalAir_fuel_mono
#print axioms Dxmt9AirValidator.evalAir_deterministic

-- Narrowing (13)
#print axioms Dxmt9AirValidator.compactLaneIndex_lt_count
#print axioms Dxmt9AirValidator.compactLaneIndex_strict_mono
#print axioms Dxmt9AirValidator.packLanes_length
#print axioms Dxmt9AirValidator.packLanes_get_compact
#print axioms Dxmt9AirValidator.narrow_lane_unary_sound
#print axioms Dxmt9AirValidator.narrow_lane_binary_sound
#print axioms Dxmt9AirValidator.narrow_getValForMask_sound
#print axioms Dxmt9AirValidator.narrow_lane_ternary_sound
#print axioms Dxmt9AirValidator.narrow_extractLane_sound
#print axioms Dxmt9AirValidator.narrow_swizzle_sound
#print axioms Dxmt9AirValidator.narrow_constructVec_sound
#print axioms Dxmt9AirValidator.narrow_writeMaskMerge_sound
#print axioms Dxmt9AirValidator.buggy_narrow_wrong_compact_index_refuted

-- ExpandDiscard (6)
#print axioms Dxmt9AirValidator.evalIrBlock_split_cond_discard
#print axioms Dxmt9AirValidator.expandOneCondDiscard_decreases_flag
#print axioms Dxmt9AirValidator.expandOneCondDiscard_block_layout
#print axioms Dxmt9AirValidator.remapPhiPredInInst_sound
#print axioms Dxmt9AirValidator.checkExpandDiscards_sound
#print axioms Dxmt9AirValidator.buggy_expandDiscard_missing_phi_remap_refuted

-- SymAst (5)
#print axioms Dxmt9AirValidator.evalSymS_mkFsub
#print axioms Dxmt9AirValidator.evalSymS_mkBoolXor
#print axioms Dxmt9AirValidator.evalSymS_mkFma
#print axioms Dxmt9AirValidator.evalSymS_mkRsq
#print axioms Dxmt9AirValidator.evalSymS_mkFmul
#print axioms Dxmt9AirValidator.certLowerKind_sound
#print axioms Dxmt9AirValidator.evalSymS_mkFdiv
#print axioms Dxmt9AirValidator.evalSymS_mkFpToSi
#print axioms Dxmt9AirValidator.evalSymS_mkRsqVlk
#print axioms Dxmt9AirValidator.evalSymS_mkFminVlk
#print axioms Dxmt9AirValidator.evalSymS_mkLog2Vlk
#print axioms Dxmt9AirValidator.evalSymS_mkExp2Vlk
#print axioms Dxmt9AirValidator.evalSymS_mkSelectPowVlk

-- SymExec (3)
#print axioms Dxmt9AirValidator.evalScratchHistory_fst
#print axioms Dxmt9AirValidator.evalSymS_mono_hist
#print axioms Dxmt9AirValidator.evalSymS_symRawStreamBase

-- SymExecSound (4)
#print axioms Dxmt9AirValidator.symExecIrInst_sound
#print axioms Dxmt9AirValidator.symExecIrBlock_sound
#print axioms Dxmt9AirValidator.symExecAirInst_sound
#print axioms Dxmt9AirValidator.symExecAirBlock_sound

-- Validator (6)
#print axioms Dxmt9AirValidator.evalIrBlock_discarded_shift
#print axioms Dxmt9AirValidator.evalAirBlock_discarded_shift
#print axioms Dxmt9AirValidator.validateIrToAir_ok_iff
#print axioms Dxmt9AirValidator.validateExpIrToAir_sound
#print axioms Dxmt9AirValidator.validateIrToAir_sound
#print axioms Dxmt9AirValidator.validateIrToAir_obs_unique

-- NegativeControls (7)
#print axioms Dxmt9AirValidator.neg_fcmp_one_for_ne
#print axioms Dxmt9AirValidator.neg_wrong_narrow_lane
#print axioms Dxmt9AirValidator.neg_flipped_vselect
#print axioms Dxmt9AirValidator.neg_missing_discard
#print axioms Dxmt9AirValidator.neg_missing_rcp_zero_guard
#print axioms Dxmt9AirValidator.neg_swapped_output_field
#print axioms Dxmt9AirValidator.neg_broken_phi_pred
#print axioms Dxmt9AirValidator.pos_narrowed_phi_check_ok
#print axioms Dxmt9AirValidator.neg_narrowed_phi_mismatched_incoming_mask
#print axioms Dxmt9AirValidator.neg_narrowed_phi_empty_mask
#print axioms Dxmt9AirValidator.pos_and_neg_pow_neg_half_sym
#print axioms Dxmt9AirValidator.pos_and_neg_pow_neg_three_halves_sym

-- BitcodeDecode & BitcodeVerify
#print axioms Dxmt9AirValidator.zigzag_roundtrip
#print axioms Dxmt9AirValidator.relValId_roundtrip
#print axioms Dxmt9AirValidator.verifyBcConstantsFrom_sound
#print axioms Dxmt9AirValidator.verifyMetallibMatchesAirEx_sound
#print axioms Dxmt9AirValidator.verifyMetallibMatchesAir_rejects_bad_magic
#print axioms Dxmt9AirValidator.verifyMetallibMatchesAir_ok_implies_counts
#print axioms Dxmt9AirValidator.verifyMetallibMatchesTrace_sound
#print axioms Dxmt9AirValidator.pos_bc_minimal_matches
#print axioms Dxmt9AirValidator.pos_sha256_empty_fips
#print axioms Dxmt9AirValidator.pos_sha256_abc_fips
#print axioms Dxmt9AirValidator.neg_mtlb_truncated_87_bytes
#print axioms Dxmt9AirValidator.neg_bc_bad_magic
#print axioms Dxmt9AirValidator.neg_bc_swapped_callee_name
#print axioms Dxmt9AirValidator.neg_bc_off_by_one_operand
#print axioms Dxmt9AirValidator.neg_bc_bad_phi_edge
#print axioms Dxmt9AirValidator.neg_bc_bad_call_explicit_flag
#print axioms Dxmt9AirValidator.neg_bc_corrupt_in_mds
#print axioms Dxmt9AirValidator.neg_bc_bad_fast_math_compile_option
#print axioms Dxmt9AirValidator.neg_bc_bad_vatt_inactive
#print axioms Dxmt9AirValidator.neg_bc_bad_alloca_align
#print axioms Dxmt9AirValidator.neg_bc_bad_gep5_nonzero_idx0
#print axioms Dxmt9AirValidator.neg_air_rejects_pre_abi_sample_fields
#print axioms Dxmt9AirValidator.pos_guarded_rcp_with_arcp_accepted
#print axioms Dxmt9AirValidator.neg_guarded_rcp_with_ninf_rejected
#print axioms Dxmt9AirValidator.neg_guarded_rcp_arcp_strict_rejected
#print axioms Dxmt9AirValidator.neg_unguarded_rcp_arcp_rejected
#print axioms Dxmt9AirValidator.pos_fxc_trunc_mova_direct_fptosi_accepted
#print axioms Dxmt9AirValidator.neg_non_trunc_mova_direct_fptosi_rejected
#print axioms Dxmt9AirValidator.pos_f16_alu_block_accepted
#print axioms Dxmt9AirValidator.neg_f16_const_mismatch_rejected
#print axioms Dxmt9AirValidator.neg_f16_alu_missing_fptrunc_rejected
