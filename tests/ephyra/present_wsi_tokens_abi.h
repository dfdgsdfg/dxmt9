// SPDX-License-Identifier: MIT
#ifndef DXMT9_EPHYRA_PRESENT_WSI_TOKENS_ABI_H
#define DXMT9_EPHYRA_PRESENT_WSI_TOKENS_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9PresentWsiCommand {
  uint32_t op;
  uint32_t slot;
  uint32_t latency;
  uint32_t backbuffers;
  uint32_t flags;
} Dxmt9PresentWsiCommand;

typedef struct Dxmt9PresentWsiResult {
  uint64_t steps;
  uint64_t policy_checks;
  uint64_t token_stashes;
  uint64_t token_takes;
  uint64_t token_fulfills;
  uint64_t presenter_ops;
  uint64_t aba_null_hits;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9PresentWsiResult;

Dxmt9PresentWsiResult dxmt9_ephyra_present_wsi_tokens(const Dxmt9PresentWsiCommand* commands,
                                                      size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9PresentWsiCommand commands[] = {
      {0u, 0u, 3u, 2u, 0u},  // Check immediate vs synced latency + boundary policy
      {1u, 0u, 2u, 0u, 4u},  // Advance DeferredPresentCompletion ordinal gate
      {2u, 0u, 0u, 0u, 0u},  // Stash single-use drawable token in slot 0
      {3u, 0u, 0u, 0u, 0u},  // Take + single-use fulfill token
      {4u, 0u, 0u, 0u, 1u},  // Register presenter at slot 0
      {4u, 0u, 0u, 0u, 2u},  // Replace presenter -> stale PresentId resolves null!
      {5u, 0u, 0u, 0u, 0u},  // Probe stale PresentId ABA safety
  };
  const Dxmt9PresentWsiResult res =
      dxmt9_ephyra_present_wsi_tokens(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.policy_checks >= 2u && res.token_takes == 1u &&
          res.aba_null_hits >= 1u && res.warm_heap_allocs == 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_PRESENT_WSI_TOKENS_ABI_H
