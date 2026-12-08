// SPDX-License-Identifier: MIT
#ifndef DXMT9_EPHYRA_QUEUE_MIPMAP_TRACING_ABI_H
#define DXMT9_EPHYRA_QUEUE_MIPMAP_TRACING_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9QueueMipmapTracingCommand {
  uint32_t op;
  uint32_t slot;
  uint32_t size;
  uint32_t flags;
} Dxmt9QueueMipmapTracingCommand;

typedef struct Dxmt9QueueMipmapTracingResult {
  uint64_t steps;
  uint64_t chunks_enqueued;
  uint64_t mutations_enqueued;
  uint64_t items_encoded;
  uint64_t completions_retired;
  uint64_t rejected_enqueues;
  uint64_t mipmap_transitions;
  uint64_t tracing_transitions;
  uint64_t leaked_owners;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9QueueMipmapTracingResult;

Dxmt9QueueMipmapTracingResult dxmt9_ephyra_queue_mipmap_tracing(
    const Dxmt9QueueMipmapTracingCommand* commands, size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9QueueMipmapTracingCommand commands[] = {
      {0u, 0u, 128u, 1u},  // Enqueue WireChunk with present + DirectWireOwner
      {1u, 0u, 64u, 0u},   // Enqueue ManagedMutationTask
      {2u, 0u, 0u, 0u},    // Dequeue + execute/decode + encode (chunk 1)
      {2u, 0u, 0u, 0u},    // Dequeue + execute mutation + encode (item 2)
      {3u, 0u, 0u, 0u},    // Record pending completion + advance waterline
      {6u, 3u, 0u, 1u},    // Autogen mipmap dirty + generate + fail retryable
      {7u, 1u, 0u, 0u},    // Tracing session + GPU slot + ticket + retirement
      {4u, 0u, 0u, 1u},    // Enter failStop + reject further enqueue
  };
  const Dxmt9QueueMipmapTracingResult res =
      dxmt9_ephyra_queue_mipmap_tracing(commands,
                                        sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.chunks_enqueued == 1u &&
          res.mutations_enqueued == 1u && res.items_encoded == 2u &&
          res.completions_retired == 1u && res.mipmap_transitions >= 1u &&
          res.tracing_transitions >= 1u && res.leaked_owners == 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_QUEUE_MIPMAP_TRACING_ABI_H
