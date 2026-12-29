import Dxmt9MslValidator.OptOracle
import Dxmt9MslValidator.OptValidator
import Dxmt9MslValidator.AbiContract
import Dxmt9MslValidator.AbiValidator
import Dxmt9MslValidator.MslAbi
import Dxmt9MslValidator.MslLang
import Dxmt9MslValidator.MslValidator
import Dxmt9MslValidator.NegativeControls
import Dxmt9MslValidator.PpNarrowValidator
import Dxmt9MslValidator.SplitCondBlock

/-!
# Certified MSL & SSA Front-End Validator — Kernel Axiom Audit (`F-SHADER-4`)

Verifies every headline theorem depends only on standard Lean 4 kernel axioms
(`propext`, `Quot.sound`, `Classical.choice`). Zero `sorryAx`, zero
`Lean.ofReduceBool`, zero `Lean.trustCompiler`.
-/

open Dxmt9MslValidator

-- OptOracle (13)
#print axioms lawfulMslOracle_inhabited
#print axioms lawfulConstFoldOracle_inhabited
#print axioms lawfulOptOracle_inhabited
#print axioms evalSymS_normOptUnary_fneg_neg
#print axioms evalSymS_normOptUnary_abs_nonNeg
#print axioms evalSymS_normOptUnary_rcp_rsq_nonNeg
#print axioms evalSymS_normOptUnary_sin_range
#print axioms evalSymS_normOptUnary_cos_range
#print axioms evalSymS_expandPowNonNeg
#print axioms evalSymS_normOptBinary_pow_const
#print axioms evalSymS_div_pow2_eq_mul_recip
#print axioms evalSymS_floatToInt_round_idemp
#print axioms evalSymS_floatToInt_floor_idemp

-- OptValidator (3)
#print axioms validateIrOpt_ok_iff
#print axioms validateIrOpt_checks_hold
#print axioms validateIrOpt_postIr_deterministic

-- AbiContract & AbiValidator (4)
#print axioms abiContract_halfSample_disjoint_sound
#print axioms abiContract_resource_coverage_sound
#print axioms validateAbiTransform_checks_hold
#print axioms validateRuntimeAbi_checks_hold

-- MslAbi (7)
#print axioms vsBufferSlots_pairwise_disjoint
#print axioms psBufferSlots_pairwise_disjoint
#print axioms mslVsDirectBank_roundtrip
#print axioms mslPsDirectBank_roundtrip
#print axioms mslVsDirectBank_lt_11
#print axioms listNodupB_iff
#print axioms validateMslBindings_sound

-- MslLang (5)
#print axioms evalMslStmt_fuel_mono
#print axioms evalMslLoop_fuel_mono
#print axioms evalMslStmts_fuel_mono
#print axioms evalMslProgram_fuel_mono
#print axioms evalMslProgram_deterministic

-- MslValidator (12)
#print axioms isAlreadyRounded_lane_fixed
#print axioms validateIrToMsl_ok_iff
#print axioms checkMslExpr_sound_rcpFast
#print axioms checkMslExpr_sound_powHalf
#print axioms checkMslExpr_sound_powNegHalf
#print axioms checkMslExpr_sound_powNegThreeHalves
#print axioms checkMslExpr_sound_powNoZeroGuard
#print axioms checkMslExpr_sound_floatToIntRaw
#print axioms applyPhiCopies_get_preserved
#print axioms checkMslExpr_vals_agree
#print axioms validateIrToMsl_bindings_sound
#print axioms validateIrToMsl_sound
#print axioms validateIrToMsl_obs_unique

-- NegativeControls (15)
#print axioms buggy_msl_missing_edge_phi_copy_rejected
#print axioms buggy_msl_unhoisted_nested_var_rejected
#print axioms buggy_msl_wrong_break_exit_rejected
#print axioms buggy_msl_callret_in_loop_missing_retflag_rejected
#print axioms buggy_msl_sincos_operand_mismatch_rejected
#print axioms buggy_msl_unguarded_fast_rcp_rejected
#print axioms buggy_msl_buffer_slot_collision_rejected
#print axioms buggy_msl_floatToInt_raw_unrounded_rejected
#print axioms buggy_opt_unguarded_pow3_negative_base_rejected
#print axioms buggy_opt_unguarded_rcp_rsq_rejected
#print axioms buggy_opt_wrong_dead_branch_fold_rejected
#print axioms buggy_opt_dropped_live_lane_rejected
#print axioms buggy_abi_half_depth_overlap_rejected
#print axioms buggy_abi_fog_before_alpha_test_rejected
#print axioms buggy_opt_corrupted_const_fold_rejected
#print axioms buggy_opt_div_non_pow2_rejected
#print axioms buggy_opt_div_subnormal_recip_pow2_rejected
#print axioms pos_opt_div_neg_pow2_accepted
#print axioms pos_msl_pow_neg_half_accepted
#print axioms pos_and_neg_msl_pow_neg_three_halves
#print axioms buggy_abi_mutated_binary_op_rejected
#print axioms buggy_abi_swapped_operand_rejected
#print axioms buggy_abi_killed_non_allowlisted_op_rejected
#print axioms pos_abi_reordered_vs_position_accepted
#print axioms buggy_abi_reordered_vs_position_dropped_rejected
#print axioms pos_abi_reordered_ps_depth_first_accepted
#print axioms buggy_abi_synthesized_store_in_non_ret_block_rejected
#print axioms buggy_abi_intra_block_use_before_def_rejected
#print axioms buggy_opt_post_use_before_def_rejected
#print axioms buggy_opt_post_self_cycle_rejected
#print axioms buggy_abi_unauth_synth_discard_rejected
#print axioms buggy_abi_decl_maxconst_mismatch_rejected
#print axioms buggy_abi_missing_float_r_one_fill_rejected
#print axioms buggy_abi_swapped_r_rg_one_fill_rejected
#print axioms buggy_abi_vs_sample_kill_without_one_fill_rejected
#print axioms pos_abi_vs_sample_float_r_one_fill_accepted

-- SplitCondBlock (6)
#print axioms splitOneCondBlock_refines_evalIr
#print axioms checkSplitCondSteps_sound
#print axioms pos_split_cond_block_accepted
#print axioms buggy_split_non_unique_pred_rejected
#print axioms buggy_split_discard_in_then_rejected
#print axioms pos_split_else_phi_remapped

-- PpNarrowValidator (10)
#print axioms validatePpNarrow_sound
#print axioms pos_pp_narrow_hinted_add_accepted
#print axioms buggy_pp_uv_coord_narrowed_rejected
#print axioms buggy_pp_rsq_input_narrowed_rejected
#print axioms buggy_pp_unhinted_alu_narrowed_rejected
#print axioms buggy_pp_non_exact_f16_const_rejected
#print axioms buggy_pp_depth_output_narrowed_rejected
#print axioms buggy_pp_strict_mode_narrowing_rejected
#print axioms buggy_pp_exp2_arg_chain_narrowed_rejected
#print axioms buggy_pp_rcp_unbounded_consumer_narrowed_rejected
