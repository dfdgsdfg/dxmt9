/* SPDX-License-Identifier: MIT */
#ifndef DXMT9_EPHYRA_SMOKE_MAIN
#pragma once
#endif
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Fixed structured commands, never process pointers. Sparse uses section kind,
 * slot and selector; value supplies raw scalar/float bits. Constant uses bank,
 * start and count. Clear uses aspect bits, partial/scissor mode and value.
 * Ops: 0 reset, 1 sparse, 2 constant, 3 clear, 4 flush, 5 open,
 * 6 close, 7 draw. Flags bit 0 selects fullSnapshot on sparse.
 * Open records canonical owners for RTs/DS; draw slot is a surface/view ID
 * whose canonical owner is slot/4 (four views per texture, including owner 0).
 * Flush slot is PendingClearFlushReason; attachments are always preserved. */
typedef struct Dxmt9DirectCommand {
  uint32_t op, kind, slot, selector, value, count, flags;
} Dxmt9DirectCommand;
typedef struct Dxmt9DirectResult {
  uint64_t steps, draws, hazards, warm_heap_allocs;
  uint32_t error, failed_step;
} Dxmt9DirectResult;
/* Session is opaque and thread-confined. Allocation outside step is cold.
 * Error: 1 command, 2 effective state, 3 dirty/reopen, 4 clear, 5 RAW,
 * 6 warm allocation, 7 dirty-range monotonicity. */
void* dxmt9_ephyra_direct_state_create(void);
Dxmt9DirectResult dxmt9_ephyra_direct_state_step(void*, Dxmt9DirectCommand);
void dxmt9_ephyra_direct_state_destroy(void*);
Dxmt9DirectResult dxmt9_ephyra_direct_state(const Dxmt9DirectCommand*, size_t);
#ifdef __cplusplus
}
#endif
#ifdef DXMT9_EPHYRA_SMOKE_MAIN
#include <stdio.h>
int main(void) {
  const Dxmt9DirectCommand commands[] = {{1, 7, 0, 0, 4, 1, 0},          {1, 8, 0, 0, 8, 1, 0},
                                         {3, 2, 0, 0, 0x3f000000, 1, 0}, {3, 4, 0, 0, 7, 1, 0},
                                         {5, 0, 0, 0, 0, 0, 0},          {7, 0, 5, 0, 0, 0, 0},
                                         {6, 0, 0, 0, 0, 0, 0},          {5, 0, 0, 0, 0, 0, 0},
                                         {7, 0, 99, 0, 0, 0, 0},         {4, 8, 0, 0, 0, 0, 0}};
  Dxmt9DirectResult r = dxmt9_ephyra_direct_state(commands, sizeof(commands) / sizeof(commands[0]));
  printf(
      "Direct state C smoke: error=%u steps=%llu draws=%llu hazards=%llu warm_heap_allocs=%llu\n",
      r.error, (unsigned long long)r.steps, (unsigned long long)r.draws,
      (unsigned long long)r.hazards, (unsigned long long)r.warm_heap_allocs);
  return r.error != 0 || r.draws != 2 || r.hazards != 1;
}
#endif
