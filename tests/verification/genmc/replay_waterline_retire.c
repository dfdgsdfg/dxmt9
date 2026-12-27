// GenMC C11/RC11 harness for ReplayWaterlineTracker::endToken / advanceContiguousLockFree
// (src/dxmt9/resources/dxmt9_replay_waterline.hpp).
//
// Models two threads retiring tokens 1 and 2 out of order into a 2-slot atomic ring
// and CAS-advancing `completed_waterline` without losing a contiguous advance.
// Safe mode: seq_cst Dekker ordering on `retired_slots` and `completed_waterline`.
// Mutant mode (-DMUTANT_BUG): weakens store/load ordering to relaxed/acq_rel,
// allowing both threads to miss each other's retirement and stall at waterline 1.

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

static int g_payload_1 = 0;
static atomic_uint g_completed_waterline = 0;
static atomic_uint g_retired_slots[2] = {0, 0};

#ifdef MUTANT_BUG
#define SLOT_STORE_MO memory_order_release
#define SLOT_LOAD_MO memory_order_relaxed
#define WATERLINE_LOAD_MO memory_order_relaxed
#else
#define SLOT_STORE_MO memory_order_seq_cst
#define SLOT_LOAD_MO memory_order_seq_cst
#define WATERLINE_LOAD_MO memory_order_seq_cst
#endif

static void advance_contiguous(void) {
  for (unsigned iter = 0u; iter < 2u; ++iter) {
    unsigned cur = atomic_load_explicit(&g_completed_waterline, WATERLINE_LOAD_MO);
    unsigned next = cur;
    while (next < 2u &&
           atomic_load_explicit(&g_retired_slots[(next + 1u) & 1u], SLOT_LOAD_MO) == next + 1u) {
      ++next;
    }
    if (next > cur) {
      atomic_compare_exchange_strong_explicit(&g_completed_waterline, &cur, next,
                                              memory_order_seq_cst, memory_order_seq_cst);
    } else {
      break;
    }
  }
}

static void* retire_token_1(void* arg) {
  (void)arg;
  g_payload_1 = 42;
  atomic_store_explicit(&g_retired_slots[1], 1u, SLOT_STORE_MO);
  advance_contiguous();
  return NULL;
}

static void* retire_token_2(void* arg) {
  (void)arg;
  atomic_store_explicit(&g_retired_slots[0], 2u, SLOT_STORE_MO);
  advance_contiguous();
  return NULL;
}

int main(void) {
  pthread_t t1, t2;
  pthread_create(&t1, NULL, retire_token_1, NULL);
  pthread_create(&t2, NULL, retire_token_2, NULL);
  pthread_join(t1, NULL);
  pthread_join(t2, NULL);
  unsigned completed = atomic_load_explicit(&g_completed_waterline, memory_order_acquire);
  GENMC_CHECK(completed == 2u);
  GENMC_CHECK(g_payload_1 == 42);
  return 0;
}
