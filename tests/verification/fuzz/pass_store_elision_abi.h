// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_PASS_STORE_ELISION_ABI_H
#define DXMT9_EPHYRA_PASS_STORE_ELISION_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9ElisionCommand {
  uint32_t op;
  uint32_t ds;
  uint32_t aspects;
  uint32_t rect_count;
  uint32_t scissor_en;
  uint32_t full_clip;
  uint32_t value;
  uint32_t aux;
} Dxmt9ElisionCommand;

typedef struct Dxmt9ElisionResult {
  uint64_t steps;
  uint64_t chunks;
  uint64_t passes;
  uint64_t draws;
  uint64_t eager_depth_discards;
  uint64_t eager_stencil_discards;
  uint64_t partial_kept;
  uint64_t boundary_kept;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9ElisionResult;

typedef struct Dxmt9PassRulesCommand {
  uint32_t op;
  uint32_t a;
  uint32_t b;
  uint32_t c;
  uint32_t d;
  uint32_t value;
} Dxmt9PassRulesCommand;

typedef struct Dxmt9PassRulesResult {
  uint64_t chunks;
  uint64_t passes;
  uint64_t encoded_draws;
  uint64_t stripped_color_attachments;
  uint64_t reopen_after_color_strip;
  uint64_t unwritten_stencil_elided;
  uint64_t stencil_written_then_preserved;
  uint64_t dead_draws_skipped;
  uint64_t occlusion_draws_preserved;
  uint64_t dead_clears_culled;
  uint64_t live_clears_preserved;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_chunk;
} Dxmt9PassRulesResult;

Dxmt9ElisionResult dxmt9_ephyra_pass_store_elision(const Dxmt9ElisionCommand* commands,
                                                   size_t count);
Dxmt9PassRulesResult dxmt9_ephyra_pass_elision_rules(const Dxmt9PassRulesCommand* commands,
                                                     size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9ElisionCommand commands[] = {
      {0u, 1u, 0u, 0u, 0u, 1u, 0u, 1u},     // Bind RT1, DS1
      {1u, 1u, 0u, 0u, 0u, 1u, 0x11u, 0u},  // Draw1 (opens pass -> lookahead sees full Clear!)
      {3u, 0u, 0u, 0u, 0u, 0u, 0u, 0u},     // ConstUpload (safe inside lookahead)
      {2u, 1u, 6u, 0u, 0u, 1u, 0x22u, 0u},  // Full Clear Depth+Stencil DS1
      {1u, 1u, 0u, 0u, 0u, 1u, 0x33u, 0u},  // Draw2 before chunk end -> must NOT discard!
      {7u, 0u, 0u, 0u, 0u, 0u, 0u, 0u},     // CommitChunk
  };
  const Dxmt9ElisionResult res =
      dxmt9_ephyra_pass_store_elision(commands, sizeof(commands) / sizeof(commands[0]));
  const Dxmt9PassRulesCommand rules[] = {
      {0u, 0u, 0u, 0u, 0u, 0u},     // Bind RT0, no RT1, DS0
      {1u, 0u, 0u, 3u, 0u, 0u},     // cwe0=0, zEn=1, zWr=1, stEn=0
      {3u, 0u, 0u, 0u, 0u, 0x11u},  // Draw (depth-only -> Rule H strips RT0!)
      {1u, 0u, 0u, 0u, 0u, 0u},     // cwe0=0, zEn=0, zWr=0, stEn=0 -> dead draw
      {3u, 0u, 0u, 0u, 0u, 0x22u},  // Dead draw skipped (Gate 3)
      {5u, 0u, 2u, 0u, 0u, 0u},     // Query0 BEGIN
      {3u, 0u, 0u, 0u, 0u, 0x33u},  // No-write draw during occlusion -> NOT skipped!
      {5u, 0u, 1u, 0u, 0u, 0u},     // Query0 END
      {8u, 0u, 0u, 0u, 0u, 0u},     // Commit chunk
  };
  const Dxmt9PassRulesResult r2 =
      dxmt9_ephyra_pass_elision_rules(rules, sizeof(rules) / sizeof(rules[0]));
  return (res.error == 0u && res.eager_depth_discards == 1u && res.eager_stencil_discards == 1u &&
          res.boundary_kept >= 1u && res.warm_heap_allocs == 0u && r2.error == 0u &&
          r2.stripped_color_attachments >= 1u && r2.dead_draws_skipped == 1u &&
          r2.occlusion_draws_preserved == 1u && r2.warm_heap_allocs == 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_PASS_STORE_ELISION_ABI_H
