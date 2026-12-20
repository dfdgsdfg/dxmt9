/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef DXMT9_EPHYRA_SMOKE_MAIN
#pragma once
#endif
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Structured, bounded V2 program. Opcodes are the 21 active wire opcodes.
 * APPLY_STATE selector: 0 attachments, 1 texture alias, 2 shader, 3 scissor.
 * Draw flags: bit 0 TriangleFan, bit 1 full snapshot. Clear flags: aspects
 * in bits 0..2, partial rectangle in bit 3. value supplies raw payload bits.
 * Attachment selector/value indices canonicalize adjacent views to one owner.
 * Chunks share persistent state. fault_step is a backend call ordinal, or
 * UINT32_MAX for no fault; a fault ends the sequence (no retry/fallback).
 * At most 256 chunks and 1024 records per chunk; preparation is cold. */
typedef struct Dxmt9EncoderCommand {
  uint32_t opcode, selector, value, flags;
} Dxmt9EncoderCommand;
typedef struct Dxmt9EncoderChunk {
  uint32_t first, count, policy, cap, clipped, fault_step;
} Dxmt9EncoderChunk;
typedef struct Dxmt9EncoderResult {
  uint64_t chunks, records, draws, opened_passes, fused_clears, flushed_clears;
  uint64_t raw_splits, committed_sub_cbs, warm_heap_allocs, fault_checks;
  uint32_t error, failed_chunk, failed_observation, backend_steps;
} Dxmt9EncoderResult;
/* Errors: 1 input, 2 serial observable, 3 attachment contents, 4 bindings,
 * 5 RAW splits, 6 allocation, 7 completion/drain, 8 deterministic budget,
 * 9 exception. No C++ exception crosses the ABI. */
Dxmt9EncoderResult dxmt9_ephyra_direct_encoder(const Dxmt9EncoderCommand*, size_t,
                                               const Dxmt9EncoderChunk*, size_t);
/* Replay one bounded, canonical V2 cost-search input with fresh state.
 * policy 0 = Off, 1 = PerRenderPass. See tests/verification/hunt/hunt_ephyra.py. */
Dxmt9EncoderResult dxmt9_ephyra_wire_cost(const uint8_t*, size_t, uint32_t policy);
#ifdef __cplusplus
}
#endif
#ifdef DXMT9_EPHYRA_SMOKE_MAIN
#include <stdio.h>
int main(void) {
  const Dxmt9EncoderCommand commands[] = {{28, 0, 0, 0}, {20, 0, 42, 7}, {1, 0, 0, 0},
                                          {28, 1, 1, 0}, {3, 0, 13, 1},  {26, 0, 0, 0},
                                          {21, 0, 0, 0}};
  const Dxmt9EncoderChunk chunk = {0, 7, 2, 1, 0, UINT32_MAX};
  Dxmt9EncoderResult r = dxmt9_ephyra_direct_encoder(commands, 7, &chunk, 1);
  printf("Direct encoder C smoke: error=%u records=%llu allocations=%llu\n", r.error,
         (unsigned long long)r.records, (unsigned long long)r.warm_heap_allocs);
  return r.error != 0 || r.draws != 2 || r.warm_heap_allocs != 0;
}
#endif
