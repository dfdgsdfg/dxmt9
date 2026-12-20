// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_PE_RECORDER_STATEBLOCK_ABI_H
#define DXMT9_EPHYRA_PE_RECORDER_STATEBLOCK_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9PeStateBlockCommand {
  uint32_t op;
  uint32_t bank;
  uint32_t start;
  uint32_t count;
  uint32_t value;
  uint32_t flags;
} Dxmt9PeStateBlockCommand;

typedef struct Dxmt9PeStateBlockResult {
  uint64_t steps;
  uint64_t commit_transitions;
  uint64_t stateblock_transitions;
  uint64_t const_writes;
  uint64_t const_flushes;
  uint64_t leaked_refs;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9PeStateBlockResult;

Dxmt9PeStateBlockResult dxmt9_ephyra_pe_recorder_stateblock(
    const Dxmt9PeStateBlockCommand* commands, size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9PeStateBlockCommand commands[] = {
      {0u, 0u, 2u, 4u, 0x3f800000u, 0u},  // Write VS float const [2..6)
      {1u, 0u, 0u, 0u, 0u, 0u},           // Flush & verify const shadow
      {2u, 0u, 0u, 0u, 0u, 0u},           // StateBlock Begin
      {3u, 0u, 1u, 0u, 100u, 0u},         // Record/stage texture ref
      {4u, 0u, 0u, 0u, 1u, 0u},           // End published cleanly
      {5u, 0u, 0u, 0u, 1u, 0u},           // Apply prepare+commit
      {6u, 0u, 0u, 0u, 0u, 0u},           // Commit lifecycle: Seal->Accepted->Capture->Drain->Reset
  };
  const Dxmt9PeStateBlockResult res =
      dxmt9_ephyra_pe_recorder_stateblock(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.leaked_refs == 0u && res.const_flushes >= 1u &&
          res.warm_heap_allocs == 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_PE_RECORDER_STATEBLOCK_ABI_H
