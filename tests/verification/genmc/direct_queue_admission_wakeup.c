// GenMC C11/RC11 harness for DirectEncodeQueue admission rollback/dequeue <-> waitAdmission
// Dekker lost-wakeup barrier (src/dxmt9/metal/dxmt9_direct_encode_queue.cpp:203-214, 494-498, 573, 738).
//
// Safe mode: queuedBytes_.fetch_sub uses seq_cst, pairing with waiter's seq_cst fetch_add/load
// so it is impossible for Waiter to sleep (seeing old queuedBytes=100) while Releaser skips
// notify_all (seeing admissionWaiters=0).
// Mutant mode (-DMUTANT_BUG): reproduces the pre-fix acq_rel fetch_sub lost-wakeup bug.

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

static atomic_uint g_queued_bytes = 100;
static atomic_uint g_admission_waiters = 0;
static atomic_bool g_waiter_slept = false;
static atomic_bool g_releaser_notified = false;

#ifdef MUTANT_BUG
#define RELEASE_SUB_MO memory_order_acq_rel
#else
#define RELEASE_SUB_MO memory_order_seq_cst
#endif

static void* releaser_thread(void* arg) {
  (void)arg;
  atomic_fetch_sub_explicit(&g_queued_bytes, 100u, RELEASE_SUB_MO);
  if (atomic_load_explicit(&g_admission_waiters, memory_order_seq_cst) != 0u) {
    atomic_store_explicit(&g_releaser_notified, true, memory_order_release);
  }
  return NULL;
}

static void* waiter_thread(void* arg) {
  (void)arg;
  atomic_fetch_add_explicit(&g_admission_waiters, 1u, memory_order_seq_cst);
  if (atomic_load_explicit(&g_queued_bytes, memory_order_seq_cst) >= 100u) {
    atomic_store_explicit(&g_waiter_slept, true, memory_order_release);
  }
  return NULL;
}

int main(void) {
  pthread_t t1, t2;
  pthread_create(&t1, NULL, releaser_thread, NULL);
  pthread_create(&t2, NULL, waiter_thread, NULL);
  pthread_join(t1, NULL);
  pthread_join(t2, NULL);
  // Lost wakeup occurs iff waiter decided to sleep AND releaser skipped notify.
  bool slept = atomic_load_explicit(&g_waiter_slept, memory_order_acquire);
  bool notified = atomic_load_explicit(&g_releaser_notified, memory_order_acquire);
  GENMC_CHECK(!(slept && !notified));
  return 0;
}
