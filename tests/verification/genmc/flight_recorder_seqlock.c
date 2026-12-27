// GenMC C11/RC11 harness for dxmt9::flight::record / dump seqlock
// (src/dxmt9/perf/dxmt9_flight_recorder.cpp).
//
// Models a wrapped slot initially holding event 1 (seq=2, arg0=10, arg1=10)
// being overwritten by event 2 (odd seq=5, arg0=20, arg1=20, even seq=4).
// Safe mode: writer issues atomic_thread_fence(release) after odd seq store,
// and reader issues atomic_thread_fence(acquire) before second seq load,
// preventing RC11 torn reads on relaxed payload atomics.
// Mutant mode (-DMUTANT_BUG): reproduces the pre-fix store(odd, release) /
// load(s2, acquire) without fences, permitting torn observation (10, 20) or (20, 10).

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

static atomic_uint g_seq = 2;
static atomic_uint g_arg0 = 10;
static atomic_uint g_arg1 = 10;

static void* writer_thread(void* arg) {
  (void)arg;
#ifdef MUTANT_BUG
  atomic_store_explicit(&g_seq, 5u, memory_order_release);
#else
  atomic_store_explicit(&g_seq, 5u, memory_order_relaxed);
  atomic_thread_fence(memory_order_release);
#endif
  atomic_store_explicit(&g_arg0, 20u, memory_order_relaxed);
  atomic_store_explicit(&g_arg1, 20u, memory_order_relaxed);
  atomic_store_explicit(&g_seq, 4u, memory_order_release);
  return NULL;
}

static void* reader_thread(void* arg) {
  (void)arg;
  unsigned s1 = atomic_load_explicit(&g_seq, memory_order_acquire);
  if (s1 != 2u) {
    return NULL;
  }
  unsigned a0 = atomic_load_explicit(&g_arg0, memory_order_relaxed);
  unsigned a1 = atomic_load_explicit(&g_arg1, memory_order_relaxed);
#ifdef MUTANT_BUG
  unsigned s2 = atomic_load_explicit(&g_seq, memory_order_acquire);
#else
  atomic_thread_fence(memory_order_acquire);
  unsigned s2 = atomic_load_explicit(&g_seq, memory_order_relaxed);
#endif
  if (s2 == s1) {
    GENMC_CHECK(a0 == 10u && a1 == 10u);
  }
  return NULL;
}

int main(void) {
  pthread_t t1, t2;
  pthread_create(&t1, NULL, writer_thread, NULL);
  pthread_create(&t2, NULL, reader_thread, NULL);
  pthread_join(t1, NULL);
  pthread_join(t2, NULL);
  return 0;
}
