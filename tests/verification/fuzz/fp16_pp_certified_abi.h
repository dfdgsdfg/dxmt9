// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_FP16_PP_CERTIFIED_ABI_H
#define DXMT9_EPHYRA_FP16_PP_CERTIFIED_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9Fp16PpCommand {
  uint32_t mode;  // 0=random SSA IR, 1=splitHeavyCondBlocks joinBb, 2=D3DBC e2e, 3=cast churn
  uint32_t op_count;
  uint32_t flags;
  uint32_t aux;
  uint64_t seed;
} Dxmt9Fp16PpCommand;

typedef struct Dxmt9Fp16PpResult {
  uint64_t cases_checked;
  uint64_t modules_narrowed;
  uint64_t strict_mode_checks;
  uint64_t pp_lean_certified;
  uint64_t pp_negative_rejected;
  uint64_t msl_lean_certified;
  uint64_t air_lean_certified;
  uint64_t abi_lean_certified;
  uint64_t vm_evals;
  uint64_t vm_subnormal_hazard_checks;
  uint64_t split_cond_narrowed;
  uint64_t d3dbc_pp_lowered;
  uint64_t total_narrowed_insts;
  uint64_t total_inserted_casts;
  uint64_t total_narrowed_alu_ops;
  uint64_t max_inserted_casts;
  uint64_t max_cast_to_alu_x100;
  uint64_t casts_exceeded_alu_count;
  uint64_t worst_cost_seed;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9Fp16PpResult;

Dxmt9Fp16PpResult dxmt9_ephyra_fp16_pp_certified(const Dxmt9Fp16PpCommand* commands, size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9Fp16PpCommand commands[] = {
      {0u, 14u, 0x0u, 0u, 101ull},   // Mode 0: DAG
      {0u, 14u, 0x1u, 1u, 202ull},   // Mode 0: if-else + halfSampleSafe + halfColorOut
      {0u, 12u, 0x3u, 2u, 303ull},   // Mode 0: nested if-else + hazard + barrier
      {0u, 10u, 0x2u, 3u, 404ull},   // Mode 0: counted loop + Phi
      {1u, 150u, 0x3u, 0u, 505ull},  // Mode 1: splitHeavyCondBlocks joinBb Phi + _pp
      {2u, 16u, 0x1u, 0u, 606ull},   // Mode 2: PS 2.0 D3DBC _pp end-to-end
      {2u, 18u, 0x7u, 1u, 707ull},   // Mode 2: PS 3.0 D3DBC _pp + IF/ELSE + hazard
      {3u, 16u, 0xfu, 0u, 808ull},   // Mode 3: adversarial cast churn & cost boundary
  };
  const Dxmt9Fp16PpResult res =
      dxmt9_ephyra_fp16_pp_certified(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.modules_narrowed >= 1u && res.strict_mode_checks >= 4u &&
          res.pp_lean_certified >= 4u && res.pp_negative_rejected >= 1u &&
          res.msl_lean_certified >= 4u && res.air_lean_certified >= 1u &&
          res.abi_lean_certified >= 1u && res.vm_evals >= 4u &&
          res.vm_subnormal_hazard_checks >= 1u && res.split_cond_narrowed >= 1u &&
          res.d3dbc_pp_lowered >= 1u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_FP16_PP_CERTIFIED_ABI_H
