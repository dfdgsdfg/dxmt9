// GenMC C11/RC11 harness for DirectEncodeQueue::setSharedCommandIngestCallback
// <-> pollSharedCommandIngest Dekker barrier
// (src/dxmt9/metal/dxmt9_direct_encode_queue.cpp:228-243, 353-378).
//
// Safe mode: both Writer and Reader use seq_cst on ingestEnabled_ & ingestActiveCount_,
// establishing happens-before before Writer mutates non-atomic ingestFn / ingestCtx.
// Mutant mode (-DMUTANT_BUG): reproduces the pre-fix acq_rel/acquire mix that permits
// a C11/RC11 data race on non-atomic ingestFn.

#include "genmc_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

static atomic_bool g_ingest_enabled = true;
static atomic_uint g_ingest_active = 0;
static int g_ingest_fn_token = 42;  // Non-atomic callback pointer/state

#ifdef MUTANT_BUG
#define WRITER_ACTIVE_LOAD_MO memory_order_acquire
#define READER_ACTIVE_ADD_MO memory_order_acq_rel
#define READER_ENABLED_LOAD_MO memory_order_acquire
#else
#define WRITER_ACTIVE_LOAD_MO memory_order_seq_cst
#define READER_ACTIVE_ADD_MO memory_order_seq_cst
#define READER_ENABLED_LOAD_MO memory_order_seq_cst
#endif

static void* writer_thread(void* arg) {
  (void)arg;
  atomic_store_explicit(&g_ingest_enabled, false, memory_order_seq_cst);
  if (atomic_load_explicit(&g_ingest_active, WRITER_ACTIVE_LOAD_MO) == 0u) {
    // Models drain loop exit when ingestActiveCount_ == 0, followed by non-atomic write.
    g_ingest_fn_token = 0;
  }
  return NULL;
}

static void* reader_thread(void* arg) {
  (void)arg;
  atomic_fetch_add_explicit(&g_ingest_active, 1u, READER_ACTIVE_ADD_MO);
  if (atomic_load_explicit(&g_ingest_enabled, READER_ENABLED_LOAD_MO)) {
    // Models invoking non-atomic ingestFn_(ingestCtx_).
    int observed = g_ingest_fn_token;
    GENMC_CHECK(observed == 42);
  }
  atomic_fetch_sub_explicit(&g_ingest_active, 1u, memory_order_release);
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
