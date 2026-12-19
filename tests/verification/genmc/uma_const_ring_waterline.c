// GenMC C11/RC11 harness for UmaConstRing monotonic cursor & GPU completion waterline
// (src/d3d9/wire/d3d9_uma_const_ring.hpp).

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

static int g_ring_slice_0 = 0;
static atomic_uint_fast64_t g_write_cursor = 0;
static atomic_uint_fast64_t g_gpu_completed = 0;

#ifdef MUTANT_BUG
#define COMPLETE_MO memory_order_relaxed
#else
#define COMPLETE_MO memory_order_release
#endif

static void* cpu_producer_thread(void* arg) {
  (void)arg;
  // First allocation at offset 0 (size 256, ring capacity 256).
  g_ring_slice_0 = 77;
  atomic_store_explicit(&g_write_cursor, 256ull, memory_order_release);
  // Wait for GPU completion before reusing slice 0 (non-blocking check for bounded MC).
  if (atomic_load_explicit(&g_gpu_completed, memory_order_acquire) >= 256ull) {
    g_ring_slice_0 = 88;
  }
  return NULL;
}

static void* gpu_consumer_thread(void* arg) {
  (void)arg;
  if (atomic_load_explicit(&g_write_cursor, memory_order_acquire) >= 256ull) {
    int observed = g_ring_slice_0;
    GENMC_CHECK(observed == 77);
    atomic_store_explicit(&g_gpu_completed, 256ull, COMPLETE_MO);
  }
  return NULL;
}

int main(void) {
  pthread_t t1, t2;
  pthread_create(&t1, NULL, cpu_producer_thread, NULL);
  pthread_create(&t2, NULL, gpu_consumer_thread, NULL);
  pthread_join(t1, NULL);
  pthread_join(t2, NULL);
  return 0;
}
