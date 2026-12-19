// GenMC C11/RC11 harness for DenseHandleTable::insert / erase / findLockFree
// (src/d3d9/provider/device_c_dense_table.hpp:77-79, 106-109, 128-139).
//
// Verifies two safety properties under concurrent erase + slot reuse:
//   1. findLockFree(oldHandle) NEVER returns the reused new object (ptr == 2).
//   2. findLockFree(oldHandle) NEVER returns NULL (ptr == 0) while tag still matches oldHandle.
// Mutant mode (-DMUTANT_BUG): reproduces pre-fix STLR+STR relaxed reordering.

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

// (generation << 1) | occupiedBit. Initially gen=1, occupied=1 (tag=3), ptr=1.
static atomic_uint_fast64_t g_tag = (1ull << 1) | 1ull;
static atomic_uintptr_t g_ptr = 1u;

static void* writer_thread(void* arg) {
  (void)arg;
#ifdef MUTANT_BUG
  // Pre-fix: release store on tag followed by relaxed store on ptr (reorders on ARM64).
  atomic_store_explicit(&g_tag, 2ull << 1, memory_order_release);
  atomic_store_explicit(&g_ptr, 0u, memory_order_relaxed);
  // Reuse slot with generation 2 and new object ptr=2.
  atomic_store_explicit(&g_ptr, 2u, memory_order_relaxed);
  atomic_store_explicit(&g_tag, (2ull << 1) | 1ull, memory_order_release);
#else
  // Fixed: seq_cst fence prevents ptr=0 reordering ahead of deadTag; release on ptr
  // synchronizes-with findLockFree's acquire load on ptr.
  atomic_store_explicit(&g_tag, 2ull << 1, memory_order_release);
  atomic_thread_fence(memory_order_seq_cst);
  atomic_store_explicit(&g_ptr, 0u, memory_order_release);
  // Reuse slot with generation 2 and new object ptr=2.
  atomic_store_explicit(&g_ptr, 2u, memory_order_release);
  atomic_store_explicit(&g_tag, (2ull << 1) | 1ull, memory_order_release);
#endif
  return NULL;
}

static void* reader_thread(void* arg) {
  (void)arg;
  const uint64_t expected_tag = (1ull << 1) | 1ull;
  if (atomic_load_explicit(&g_tag, memory_order_acquire) != expected_tag) {
    return NULL;
  }
#ifdef MUTANT_BUG
  uintptr_t res = atomic_load_explicit(&g_ptr, memory_order_relaxed);
  atomic_thread_fence(memory_order_acquire);
  if (atomic_load_explicit(&g_tag, memory_order_relaxed) != expected_tag) {
    return NULL;
  }
#else
  uintptr_t res = atomic_load_explicit(&g_ptr, memory_order_acquire);
  if (atomic_load_explicit(&g_tag, memory_order_acquire) != expected_tag) {
    return NULL;
  }
#endif
  // If both tag checks matched gen=1, result MUST be the gen=1 object (1),
  // NEVER nullptr (0) and NEVER the reused gen=2 object (2).
  GENMC_CHECK(res == 1u);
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
