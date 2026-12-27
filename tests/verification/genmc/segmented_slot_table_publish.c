// GenMC C11/RC11 harness for SegmentedImmutableSlotTable::append / lookup
// (src/dxmt9/resources/dxmt9_segmented_slot_table.hpp).
//
// Safe mode: release stores on block pointer, slot published flag, and
// published size pair with reader's acquire loads so non-atomic slot payload
// is never read with a data race or stale value.
// Mutant mode (-DMUTANT_BUG): weakens publication stores to relaxed.

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

static int g_slot_value = 0;
static atomic_bool g_block_published = false;
static atomic_bool g_slot_published = false;
static atomic_uint g_published_size = 0;

#ifdef MUTANT_BUG
#define PUBLISH_MO memory_order_relaxed
#else
#define PUBLISH_MO memory_order_release
#endif

static void* writer_thread(void* arg) {
  (void)arg;
  atomic_store_explicit(&g_block_published, true, PUBLISH_MO);
  g_slot_value = 99;
  atomic_store_explicit(&g_slot_published, true, PUBLISH_MO);
  atomic_store_explicit(&g_published_size, 1u, PUBLISH_MO);
  return NULL;
}

static void* reader_thread(void* arg) {
  (void)arg;
  if (atomic_load_explicit(&g_published_size, memory_order_acquire) < 1u) {
    return NULL;
  }
  if (!atomic_load_explicit(&g_block_published, memory_order_acquire)) {
    return NULL;
  }
  if (!atomic_load_explicit(&g_slot_published, memory_order_acquire)) {
    return NULL;
  }
  int v = g_slot_value;
  GENMC_CHECK(v == 99);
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
