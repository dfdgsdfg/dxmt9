// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_SSA_OPT_DIFF_ABI_H
#define DXMT9_EPHYRA_SSA_OPT_DIFF_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9SsaOptDiffCommand {
  uint32_t topology;   // 0=dag, 1=if_else, 2=nested_if, 3=counted_loop
  uint32_t op_count;   // 4..32
  uint32_t pass_mask;  // bit0=constfold, bit1=alg, bit2=cse, bit3=deadbr, bit4=dce (0 => all)
  uint32_t flags;      // bit0=include_special_floats, bit1=check_idempotent, bit2=const_branch
  uint64_t seed;
} Dxmt9SsaOptDiffCommand;

typedef struct Dxmt9SsaOptDiffResult {
  uint64_t modules_checked;
  uint64_t dag_modules;
  uint64_t branch_modules;
  uint64_t nested_branch_modules;
  uint64_t loop_modules;
  uint64_t total_evals;
  uint64_t special_float_evals;
  uint64_t total_folded;
  uint64_t total_algebra;
  uint64_t total_cse;
  uint64_t total_dead_branches;
  uint64_t total_dce;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9SsaOptDiffResult;

Dxmt9SsaOptDiffResult dxmt9_ephyra_ssa_opt_diff(const Dxmt9SsaOptDiffCommand* commands,
                                                size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9SsaOptDiffCommand commands[] = {
      {0u, 14u, 0x1fu, 0x3u, 101ull}, {1u, 12u, 0x1fu, 0x3u, 202ull},
      {1u, 10u, 0x1fu, 0x7u, 303ull}, {2u, 12u, 0x1fu, 0x3u, 404ull},
      {3u, 10u, 0x1fu, 0x3u, 505ull},
  };
  const Dxmt9SsaOptDiffResult res =
      dxmt9_ephyra_ssa_opt_diff(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.modules_checked == 5u && res.dag_modules == 1u &&
          res.branch_modules == 2u && res.nested_branch_modules == 1u && res.loop_modules == 1u &&
          res.total_evals >= 20u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_SSA_OPT_DIFF_ABI_H
