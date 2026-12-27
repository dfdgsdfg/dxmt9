// GenMC C11/RC11 harness for dxmt9::tracing::BatchTransport::append / publish / drain
// (src/dxmt9/tracing/batch_transport.hpp).
//
// Models 1 block cycling Free -> ProducerOwned -> Published -> ConsumerOwned -> Free
// followed by producer re-acquiring the recycled block and overwriting non-atomic
// payload/count fields.
// Safe mode: consumer recycles block with memory_order_release pairing with
// producer's CAS acquire.
// Mutant mode (-DMUTANT_BUG): weakens consumer recycle store to relaxed,
// creating a C11/RC11 data race between consumer read and producer overwrite.

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

enum {
  STATE_FREE = 0,
  STATE_PRODUCER_OWNED = 1,
  STATE_PUBLISHED = 2,
  STATE_CONSUMER_OWNED = 3,
};

static atomic_uint g_state = STATE_FREE;
static int g_record_payload = 0;
static unsigned g_count = 0;

#ifdef MUTANT_BUG
#define RECYCLE_MO memory_order_relaxed
#else
#define RECYCLE_MO memory_order_release
#endif

static void* producer_thread(void* arg) {
  (void)arg;
  unsigned expected = STATE_FREE;
  if (atomic_compare_exchange_strong_explicit(&g_state, &expected, STATE_PRODUCER_OWNED,
                                              memory_order_acquire, memory_order_relaxed)) {
    g_record_payload = 111;
    g_count = 1u;
    atomic_store_explicit(&g_state, STATE_PUBLISHED, memory_order_release);
  }
  expected = STATE_FREE;
  if (atomic_compare_exchange_strong_explicit(&g_state, &expected, STATE_PRODUCER_OWNED,
                                              memory_order_acquire, memory_order_relaxed)) {
    g_record_payload = 222;
    g_count = 2u;
    atomic_store_explicit(&g_state, STATE_PUBLISHED, memory_order_release);
  }
  return NULL;
}

static void* consumer_thread(void* arg) {
  (void)arg;
  unsigned expected = STATE_PUBLISHED;
  if (atomic_compare_exchange_strong_explicit(&g_state, &expected, STATE_CONSUMER_OWNED,
                                              memory_order_acquire, memory_order_relaxed)) {
    int payload = g_record_payload;
    unsigned count = g_count;
    GENMC_CHECK(payload == 111 && count == 1u);
    atomic_store_explicit(&g_state, STATE_FREE, RECYCLE_MO);
  }
  return NULL;
}

int main(void) {
  pthread_t t1, t2;
  pthread_create(&t1, NULL, producer_thread, NULL);
  pthread_create(&t2, NULL, consumer_thread, NULL);
  pthread_join(t1, NULL);
  pthread_join(t2, NULL);
  return 0;
}
