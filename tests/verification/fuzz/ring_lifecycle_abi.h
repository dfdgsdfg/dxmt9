// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_RING_LIFECYCLE_ABI_H
#define DXMT9_EPHYRA_RING_LIFECYCLE_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9RingLifecycleCommand {
  uint32_t op;
  uint32_t a;
  uint32_t b;
  uint32_t c;
  uint32_t d;
  uint32_t reserved;
} Dxmt9RingLifecycleCommand;

typedef struct Dxmt9RingLifecycleResult {
  uint64_t steps;
  // B-1: DirectDynamicBufferRing PE<->Provider + Low4GBBlockPool
  uint64_t direct_slab_switches;
  uint64_t direct_slab_aborts;
  uint64_t low4gb_pool_hits;
  uint64_t low4gb_pool_evictions;
  // B-2: SharedCommandRing + DirectWireSlab + DeferredIngest + UploadCommit
  uint64_t ingress_publishes;
  uint64_t ingress_deferred_retries;
  uint64_t ingress_reset_drains;
  uint64_t ingress_upload_catchups;
  // B-3: UmaConstRing Cross-CB Retention + ConstBankSliceCache + Static Promotion
  uint64_t const_cache_hits;
  uint64_t const_cache_cross_cb_reuses;
  uint64_t const_static_promotions;
  uint64_t const_wrap_epochs;
  // B-4: AsyncLatestFrameRingState + Metal4AllocatorRingPolicy
  uint64_t present_frames_presented;
  uint64_t present_stale_drops;
  uint64_t present_gen_bumps;
  uint64_t alloc_ring_reclaims;
  uint64_t alloc_ring_grows;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9RingLifecycleResult;

Dxmt9RingLifecycleResult dxmt9_ephyra_ring_lifecycle(const Dxmt9RingLifecycleCommand* commands,
                                                     size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9RingLifecycleCommand commands[] = {
      // B-1: DirectDynamicBufferRing + Low4GBBlockPool
      {0u, 1024u, 0u, 0u, 0u, 0u},     // DIRECT_DISCARD_COMMIT
      {1u, 0u, 0u, 0u, 0u, 0u},        // DIRECT_DISCARD_ABORT
      {2u, 4u, 0u, 0u, 0u, 0u},        // DIRECT_COMPLETE_GPU
      {0u, 1024u, 0u, 0u, 0u, 0u},     // DIRECT_DISCARD_COMMIT
      {3u, 65536u, 0u, 0u, 0u, 0u},    // LOW4GB_ACQUIRE_RELEASE_POOL
      {3u, 65536u, 1u, 0u, 0u, 0u},    // LOW4GB_ACQUIRE_HIT
      {3u, 8388608u, 2u, 0u, 0u, 0u},  // LOW4GB_PRESSURE_EVICT
      // B-2: SharedCommandRing + DirectWireSlab + DeferredIngest + UploadTracker
      {10u, 4096u, 1u, 0u, 0u, 0u},  // INGRESS_PUBLISH (deferred upload)
      {10u, 4096u, 0u, 0u, 0u, 0u},  // INGRESS_PUBLISH (non-deferred upload)
      {11u, 1u, 0u, 0u, 0u, 0u},     // INGRESS_ADOPT_SATURATED (deferred retry)
      {12u, 0u, 0u, 0u, 0u, 0u},     // INGRESS_RETRY_DRAIN
      {13u, 0u, 0u, 0u, 0u, 0u},     // INGRESS_COMPLETE_GPU_UPLOADS
      {14u, 0u, 0u, 0u, 0u, 0u},     // INGRESS_RESET_OR_FAILSTOP
      // B-3: UmaConstRing Cross-CB + ConstBankSliceCache + Static Promotion
      {20u, 0u, 1u, 0u, 0u, 0u},  // CONST_WRITE_AND_CACHE
      {21u, 0u, 0u, 0u, 0u, 0u},  // CONST_NEXT_CB
      {20u, 0u, 1u, 0u, 0u, 0u},  // CONST_CACHE_HIT_CROSS_CB
      {22u, 0u, 0u, 0u, 0u, 0u},  // CONST_FORCE_PROMOTE_AND_WRAP
      {23u, 0u, 0u, 0u, 0u, 0u},  // CONST_COMPLETE_CB
      // B-4: AsyncLatestFrameRingState + Metal4AllocatorRingPolicy
      {30u, 0u, 0u, 0u, 0u, 0u},  // PRESENT_ACQUIRE_SUBMIT
      {31u, 0u, 1u, 0u, 0u, 0u},  // PRESENT_COMPLETE
      {32u, 0u, 0u, 0u, 0u, 0u},  // PRESENT_CLAIM_AND_FINISH
      {30u, 0u, 0u, 0u, 0u, 0u},  // PRESENT_ACQUIRE_SUBMIT
      {33u, 0u, 0u, 0u, 0u, 0u},  // PRESENT_BUMP_GEN
      {31u, 0u, 1u, 0u, 0u, 0u},  // PRESENT_COMPLETE (stale gen drop)
      {34u, 0u, 0u, 0u, 0u, 0u},  // ALLOC_ACQUIRE_SUBMIT (grows when full)
      {34u, 0u, 0u, 0u, 0u, 0u},
      {34u, 0u, 0u, 0u, 0u, 0u},
      {34u, 0u, 0u, 0u, 0u, 0u},
      {34u, 0u, 0u, 0u, 0u, 0u},   // triggers grow 4 -> 5
      {35u, 10u, 0u, 0u, 0u, 0u},  // ALLOC_COMPLETE_GPU
      {34u, 0u, 0u, 0u, 0u, 0u},   // triggers reclaim
  };
  const Dxmt9RingLifecycleResult res =
      dxmt9_ephyra_ring_lifecycle(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.direct_slab_switches >= 1u && res.direct_slab_aborts >= 1u &&
          res.low4gb_pool_hits >= 1u && res.ingress_publishes >= 2u &&
          res.ingress_deferred_retries >= 1u && res.ingress_reset_drains >= 1u &&
          res.const_cache_hits >= 1u && res.const_cache_cross_cb_reuses >= 1u &&
          res.present_frames_presented >= 1u && res.present_stale_drops >= 1u &&
          res.present_gen_bumps >= 1u && res.alloc_ring_reclaims >= 1u &&
          res.alloc_ring_grows >= 1u && res.warm_heap_allocs == 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_RING_LIFECYCLE_ABI_H
