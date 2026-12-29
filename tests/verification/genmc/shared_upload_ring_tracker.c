// GenMC C11/RC11 harness for SharedUploadRingConsumerTracker
// (src/d3d9/wire/d3d9_shared_upload_ring.hpp:100-175).
//
// Safe mode: GPU thread loads `pending_non_deferred` BEFORE `max_noted_deferred`
// under seq_cst, matching Encode thread publishing `max_noted_deferred` BEFORE
// `pending_non_deferred`. Thus `published_cursor` can never overtake in-flight
// deferred cursor 20 to 30.
// Mutant mode (-DMUTANT_BUG): reverses GPU load order (`noted` before `pending`),
// allowing GPU to observe stale noted=10 with pending=30 and publish 30 > 20.

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

static atomic_uint g_max_noted_deferred = 10;
static atomic_uint g_max_completed_deferred = 0;
static atomic_uint g_pending_non_deferred = 0;
static atomic_uint g_published_cursor = 0;

static void fetch_max_seq_cst(atomic_uint* dst, unsigned val) {
  unsigned prev = atomic_load_explicit(dst, memory_order_seq_cst);
  while (val > prev && !atomic_compare_exchange_weak_explicit(dst, &prev, val, memory_order_seq_cst,
                                                              memory_order_seq_cst)) {
  }
}

static void publish_max(unsigned target) {
  unsigned prev = atomic_load_explicit(&g_published_cursor, memory_order_acquire);
  while (target > prev &&
         !atomic_compare_exchange_weak_explicit(&g_published_cursor, &prev, target,
                                                memory_order_acq_rel, memory_order_acquire)) {
  }
}

static void* encode_thread(void* arg) {
  (void)arg;
  // noteDeferredUpload(20)
  fetch_max_seq_cst(&g_max_noted_deferred, 20u);
  // completeNonDeferredUpload(30)
  fetch_max_seq_cst(&g_pending_non_deferred, 30u);
  unsigned noted = atomic_load_explicit(&g_max_noted_deferred, memory_order_seq_cst);
  unsigned done = atomic_load_explicit(&g_max_completed_deferred, memory_order_seq_cst);
  if (done >= noted) {
    publish_max(30u);
  }
  return NULL;
}

static void* gpu_thread(void* arg) {
  (void)arg;
  // completeDeferredUpload(10)
  fetch_max_seq_cst(&g_max_completed_deferred, 10u);
#ifdef MUTANT_BUG
  unsigned noted = atomic_load_explicit(&g_max_noted_deferred, memory_order_seq_cst);
  unsigned pending = atomic_load_explicit(&g_pending_non_deferred, memory_order_seq_cst);
#else
  unsigned pending = atomic_load_explicit(&g_pending_non_deferred, memory_order_seq_cst);
  unsigned noted = atomic_load_explicit(&g_max_noted_deferred, memory_order_seq_cst);
#endif
  unsigned done = atomic_load_explicit(&g_max_completed_deferred, memory_order_seq_cst);
  unsigned target = 10u;
  if (done >= noted && pending > target) {
    target = pending;
  }
  publish_max(target);
  return NULL;
}

int main(void) {
  pthread_t t1, t2;
  pthread_create(&t1, NULL, encode_thread, NULL);
  pthread_create(&t2, NULL, gpu_thread, NULL);
  pthread_join(t1, NULL);
  pthread_join(t2, NULL);
  unsigned published = atomic_load_explicit(&g_published_cursor, memory_order_acquire);
  GENMC_CHECK(published <= 20u);
  return 0;
}
