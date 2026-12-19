// GenMC C11/RC11 harness for SharedCommandRing SPSC slot publication and reuse
// (src/d3d9/provider/device_c_direct_wire_ingress.cpp).

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

static int g_slot_payload[2] = {0, 0};
static atomic_uint g_producer_seq = 0;
static atomic_uint g_consumer_seq = 0;

#ifdef MUTANT_BUG
#define PUBLISH_MO memory_order_relaxed
#else
#define PUBLISH_MO memory_order_release
#endif

static void* producer_thread(void* arg) {
  (void)arg;
  // Write slot 0, publish seq 1.
  g_slot_payload[0] = 111;
  atomic_store_explicit(&g_producer_seq, 1u, PUBLISH_MO);
  // Write slot 1, publish seq 2.
  g_slot_payload[1] = 222;
  atomic_store_explicit(&g_producer_seq, 2u, PUBLISH_MO);
  return NULL;
}

static void* consumer_thread(void* arg) {
  (void)arg;
  unsigned prod = atomic_load_explicit(&g_producer_seq, memory_order_acquire);
  if (prod >= 1u) {
    GENMC_CHECK(g_slot_payload[0] == 111);
    atomic_store_explicit(&g_consumer_seq, 1u, memory_order_release);
  }
  if (prod >= 2u) {
    GENMC_CHECK(g_slot_payload[1] == 222);
    atomic_store_explicit(&g_consumer_seq, 2u, memory_order_release);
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
