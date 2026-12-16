/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Tests for the shared managed thread-pool paradigm.

  Copyright (c) 2021  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "test_common.h"
#include "../blosc/context.h"

#define CHUNKSIZE  (64 * 1024)   /* 64 KiB – large enough for multi-block */
#define TYPESIZE   8
#define BLOCKSIZE  (16 * 1024)

/* Global vars */
int tests_run = 0;


/* Helper: compress then decompress a small buffer and verify round-trip */
static char *roundtrip(int16_t nthreads, uint8_t *filters, uint8_t *filters_meta,
                       int32_t typesize, int clevel)
{
  static int64_t data[CHUNKSIZE / TYPESIZE];
  static int64_t dest[CHUNKSIZE / TYPESIZE];
  static uint8_t cdata[CHUNKSIZE * 2];
  const int32_t isize = (int32_t)sizeof(data);

  for (int i = 0; i < (int)(sizeof(data) / sizeof(data[0])); i++) {
    data[i] = i;
  }

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.nthreads  = nthreads;
  cparams.blocksize = BLOCKSIZE;
  cparams.typesize  = typesize;
  cparams.clevel    = clevel;
  memcpy(cparams.filters,      filters,      BLOSC2_MAX_FILTERS);
  memcpy(cparams.filters_meta, filters_meta, BLOSC2_MAX_FILTERS);

  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.nthreads = nthreads;

  blosc2_context *cctx = blosc2_create_cctx(cparams);
  mu_assert("create_cctx failed", cctx != NULL);

  int cbytes = blosc2_compress_ctx(cctx, data, isize, cdata, (int32_t)sizeof(cdata));
  mu_assert("compress_ctx failed", cbytes > 0);
  blosc2_free_ctx(cctx);

  blosc2_context *dctx = blosc2_create_dctx(dparams);
  mu_assert("create_dctx failed", dctx != NULL);

  int dbytes = blosc2_decompress_ctx(dctx, cdata, cbytes, dest, isize);
  mu_assert("decompress_ctx failed", dbytes == isize);
  blosc2_free_ctx(dctx);

  mu_assert("data mismatch", memcmp(data, dest, isize) == 0);
  return EXIT_SUCCESS;
}

/* Build a default filter/meta pair with a given filter slot */
static void make_filters(uint8_t *filters, uint8_t *filters_meta, uint8_t filter)
{
  memset(filters,      BLOSC_NOFILTER, BLOSC2_MAX_FILTERS);
  memset(filters_meta, 0,              BLOSC2_MAX_FILTERS);
  filters[BLOSC2_MAX_FILTERS - 1] = filter;
}


/* ------------------------------------------------------------------ */
/* nthreads=1 never allocates a pool                                 */
/* ------------------------------------------------------------------ */
static char *test_nthreads1_no_pool(void)
{
  uint8_t f[BLOSC2_MAX_FILTERS], fm[BLOSC2_MAX_FILTERS];
  make_filters(f, fm, BLOSC_SHUFFLE);

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.nthreads = 1;
  cparams.blocksize = BLOCKSIZE;
  cparams.typesize = TYPESIZE;
  memcpy(cparams.filters,      f,  BLOSC2_MAX_FILTERS);
  memcpy(cparams.filters_meta, fm, BLOSC2_MAX_FILTERS);

  static int64_t data[CHUNKSIZE / TYPESIZE];
  static uint8_t cbuf[CHUNKSIZE * 2];
  for (int i = 0; i < (int)(sizeof(data)/sizeof(data[0])); i++) data[i] = i;

  blosc2_context *cctx = blosc2_create_cctx(cparams);
  mu_assert("create_cctx failed", cctx != NULL);
  int r = blosc2_compress_ctx(cctx, data, (int32_t)sizeof(data), cbuf, (int32_t)sizeof(cbuf));
  mu_assert("compress failed", r > 0);
  mu_assert("nthreads=1 should have no pool", cctx->thread_pool == NULL);
  blosc2_free_ctx(cctx);

  return EXIT_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* single-block jobs stay serial even when nthreads > 1              */
/* ------------------------------------------------------------------ */
static char *test_single_block_multithread_request_no_pool(void)
{
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.nthreads = 4;
  cparams.blocksize = CHUNKSIZE;
  cparams.typesize = TYPESIZE;

  static int64_t data[CHUNKSIZE / TYPESIZE];
  static uint8_t cbuf[CHUNKSIZE * 2];
  for (int i = 0; i < (int)(sizeof(data)/sizeof(data[0])); i++) data[i] = i;

  blosc2_context *cctx = blosc2_create_cctx(cparams);
  mu_assert("create_cctx failed", cctx != NULL);
  int r = blosc2_compress_ctx(cctx, data, (int32_t)sizeof(data), cbuf, (int32_t)sizeof(cbuf));
  mu_assert("compress failed", r > 0);
  mu_assert("single-block job should not acquire a pool", cctx->thread_pool == NULL);
  mu_assert("single-block job should remain serial", cctx->thread_backend == BLOSC_BACKEND_SERIAL);
  blosc2_free_ctx(cctx);

  return EXIT_SUCCESS;
}


/* ------------------------------------------------------------------ */
/* configured threads may exceed available blocks                    */
/* ------------------------------------------------------------------ */
static char *test_more_threads_than_blocks(void)
{
#define FEW_BLOCKS 3
#define MANY_THREADS 16
  static int64_t data[(FEW_BLOCKS * BLOCKSIZE) / TYPESIZE];
  static int64_t dest[(FEW_BLOCKS * BLOCKSIZE) / TYPESIZE];
  static uint8_t cbuf[FEW_BLOCKS * BLOCKSIZE * 2];
  const int32_t isize = (int32_t)sizeof(data);

  for (int i = 0; i < (int)(sizeof(data) / sizeof(data[0])); i++) data[i] = i;

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.nthreads = MANY_THREADS;
  cparams.blocksize = BLOCKSIZE;
  cparams.typesize = TYPESIZE;

  blosc2_context *cctx = blosc2_create_cctx(cparams);
  mu_assert("create_cctx failed", cctx != NULL);
  int cbytes = blosc2_compress_ctx(cctx, data, isize, cbuf, (int32_t)sizeof(cbuf));
  mu_assert("compress failed", cbytes > 0);
  mu_assert("expected exactly three blocks", cctx->nblocks == FEW_BLOCKS);
  mu_assert("configured thread count should remain 16", cctx->nthreads == MANY_THREADS);
  mu_assert("16-thread pool should exist", cctx->thread_pool != NULL);
  blosc2_free_ctx(cctx);

  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.nthreads = MANY_THREADS;
  blosc2_context *dctx = blosc2_create_dctx(dparams);
  mu_assert("create_dctx failed", dctx != NULL);
  int dbytes = blosc2_decompress_ctx(dctx, cbuf, cbytes, dest, isize);
  mu_assert("decompress failed", dbytes == isize);
  blosc2_free_ctx(dctx);

  mu_assert("data mismatch", memcmp(data, dest, isize) == 0);

#undef MANY_THREADS
#undef FEW_BLOCKS
  return EXIT_SUCCESS;
}


/* ------------------------------------------------------------------ */
/* contexts with the same nthreads share one pool                    */
/* ------------------------------------------------------------------ */
static char *test_same_nthreads_share_pool(void)
{
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.nthreads = 4;
  cp.blocksize = BLOCKSIZE;

  static int64_t data[CHUNKSIZE / TYPESIZE];
  static uint8_t cbuf1[CHUNKSIZE * 2], cbuf2[CHUNKSIZE * 2];
  for (int i = 0; i < (int)(sizeof(data)/sizeof(data[0])); i++) data[i] = i;

  blosc2_context *ctx1 = blosc2_create_cctx(cp);
  blosc2_context *ctx2 = blosc2_create_cctx(cp);
  mu_assert("create_cctx1 failed", ctx1 != NULL);
  mu_assert("create_cctx2 failed", ctx2 != NULL);

  int cb1 = blosc2_compress_ctx(ctx1, data, (int32_t)sizeof(data), cbuf1, (int32_t)sizeof(cbuf1));
  int cb2 = blosc2_compress_ctx(ctx2, data, (int32_t)sizeof(data), cbuf2, (int32_t)sizeof(cbuf2));
  mu_assert("compress1 failed", cb1 > 0);
  mu_assert("compress2 failed", cb2 > 0);

  mu_assert("ctx1 should have a pool", ctx1->thread_pool != NULL);
  mu_assert("ctx2 should have a pool", ctx2->thread_pool != NULL);
  mu_assert("contexts should share the same pool",
            ctx1->thread_pool == ctx2->thread_pool);

  blosc2_free_ctx(ctx1);
  blosc2_free_ctx(ctx2);

  return EXIT_SUCCESS;
}


/* ------------------------------------------------------------------ */
/* different nthreads → different pools                              */
/* ------------------------------------------------------------------ */
static char *test_different_nthreads_different_pools(void)
{
  static int64_t data[CHUNKSIZE / TYPESIZE];
  static uint8_t cb2[CHUNKSIZE * 2], cb4[CHUNKSIZE * 2];
  for (int i = 0; i < (int)(sizeof(data)/sizeof(data[0])); i++) data[i] = i;

  blosc2_cparams cp2 = BLOSC2_CPARAMS_DEFAULTS; cp2.nthreads = 2; cp2.blocksize = BLOCKSIZE;
  blosc2_cparams cp4 = BLOSC2_CPARAMS_DEFAULTS; cp4.nthreads = 4; cp4.blocksize = BLOCKSIZE;

  blosc2_context *ctx2 = blosc2_create_cctx(cp2);
  blosc2_context *ctx4 = blosc2_create_cctx(cp4);

  int r2 = blosc2_compress_ctx(ctx2, data, (int32_t)sizeof(data), cb2, (int32_t)sizeof(cb2));
  int r4 = blosc2_compress_ctx(ctx4, data, (int32_t)sizeof(data), cb4, (int32_t)sizeof(cb4));
  mu_assert("compress(2) failed", r2 > 0);
  mu_assert("compress(4) failed", r4 > 0);

  mu_assert("2-thread ctx should have a pool", ctx2->thread_pool != NULL);
  mu_assert("4-thread ctx should have a pool", ctx4->thread_pool != NULL);
  mu_assert("different nthreads must use different pools",
            ctx2->thread_pool != ctx4->thread_pool);

  blosc2_free_ctx(ctx2);
  blosc2_free_ctx(ctx4);

  return EXIT_SUCCESS;
}


/* ------------------------------------------------------------------ */
/* dynamic nthreads change triggers pool rebind                      */
/* ------------------------------------------------------------------ */
static char *test_dynamic_nthreads_rebind(void)
{
  static int64_t data[CHUNKSIZE / TYPESIZE];
  static uint8_t cbuf[CHUNKSIZE * 2];
  for (int i = 0; i < (int)(sizeof(data)/sizeof(data[0])); i++) data[i] = i;

  /* Create a 2-thread context to anchor the 2-thread pool */
  blosc2_cparams cp2 = BLOSC2_CPARAMS_DEFAULTS;
  cp2.nthreads = 2;
  cp2.blocksize = BLOCKSIZE;
  blosc2_context *anchor = blosc2_create_cctx(cp2);
  int r = blosc2_compress_ctx(anchor, data, (int32_t)sizeof(data), cbuf, (int32_t)sizeof(cbuf));
  mu_assert("anchor compress failed", r > 0);
  struct blosc_shared_pool *pool2 = anchor->thread_pool;
  mu_assert("2-thread pool should exist", pool2 != NULL);

  /* Create a 4-thread context and verify it uses a different pool */
  blosc2_cparams cp4 = BLOSC2_CPARAMS_DEFAULTS;
  cp4.nthreads = 4;
  cp4.blocksize = BLOCKSIZE;
  blosc2_context *ctx = blosc2_create_cctx(cp4);
  r = blosc2_compress_ctx(ctx, data, (int32_t)sizeof(data), cbuf, (int32_t)sizeof(cbuf));
  mu_assert("initial 4-thread compress failed", r > 0);
  mu_assert("4-thread pool should differ from 2-thread pool",
            ctx->thread_pool != pool2);

  /* Rebind the 4-thread context to 2 threads */
  ctx->new_nthreads = 2;
  r = blosc2_compress_ctx(ctx, data, (int32_t)sizeof(data), cbuf, (int32_t)sizeof(cbuf));
  mu_assert("post-rebind compress failed", r > 0);

  /* After rebind, ctx should share the anchor's 2-thread pool */
  mu_assert("ctx should join the existing 2-thread pool",
            ctx->thread_pool == pool2);

  blosc2_free_ctx(ctx);
  blosc2_free_ctx(anchor);

  return EXIT_SUCCESS;
}


/* ------------------------------------------------------------------ */
/* round-trip with shuffle filter, multi-threaded                    */
/* ------------------------------------------------------------------ */
static char *test_roundtrip_shuffle_multithreaded(void)
{
  uint8_t f[BLOSC2_MAX_FILTERS], fm[BLOSC2_MAX_FILTERS];
  make_filters(f, fm, BLOSC_SHUFFLE);
  return roundtrip(4, f, fm, TYPESIZE, 5);
}


/* ------------------------------------------------------------------ */
/* round-trip with delta filter, multi-threaded                      */
/* ------------------------------------------------------------------ */
static char *test_roundtrip_delta_multithreaded(void)
{
  uint8_t f[BLOSC2_MAX_FILTERS], fm[BLOSC2_MAX_FILTERS];
  make_filters(f, fm, BLOSC_DELTA);
  return roundtrip(4, f, fm, TYPESIZE, 5);
}


/* ------------------------------------------------------------------ */
/* round-trip with bitshuffle filter, multi-threaded                 */
/* ------------------------------------------------------------------ */
static char *test_roundtrip_bitshuffle_multithreaded(void)
{
  uint8_t f[BLOSC2_MAX_FILTERS], fm[BLOSC2_MAX_FILTERS];
  make_filters(f, fm, BLOSC_BITSHUFFLE);
  return roundtrip(4, f, fm, TYPESIZE, 5);
}


/* ------------------------------------------------------------------ */
/* pool ref-count drops to 0 on last free (no crash)                 */
/* ------------------------------------------------------------------ */
static char *test_pool_refcount_and_destroy(void)
{
  static int64_t data[CHUNKSIZE / TYPESIZE];
  static uint8_t cbuf[CHUNKSIZE * 2];
  for (int i = 0; i < (int)(sizeof(data)/sizeof(data[0])); i++) data[i] = i;

  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.nthreads = 3;
  cp.blocksize = BLOCKSIZE;

  blosc2_context *ctx = blosc2_create_cctx(cp);
  int r = blosc2_compress_ctx(ctx, data, (int32_t)sizeof(data), cbuf, (int32_t)sizeof(cbuf));
  mu_assert("compress failed", r > 0);
  mu_assert("pool not acquired", ctx->thread_pool != NULL);

  blosc2_free_ctx(ctx);
  /* After free, the pool is kept for reuse; test passes if no crash */

  return EXIT_SUCCESS;
}


/* ------------------------------------------------------------------ */
/* compression + decompression with delta, nthreads=1                */
/* ------------------------------------------------------------------ */
static char *test_roundtrip_delta_serial(void)
{
  uint8_t f[BLOSC2_MAX_FILTERS], fm[BLOSC2_MAX_FILTERS];
  make_filters(f, fm, BLOSC_DELTA);
  return roundtrip(1, f, fm, TYPESIZE, 5);
}


/* ------------------------------------------------------------------ */
/* many contexts share one pool                                      */
/* ------------------------------------------------------------------ */
static char *test_many_contexts_share_pool(void)
{
#define N_CTX 8
  static int64_t data[CHUNKSIZE / TYPESIZE];
  static uint8_t cbuf[N_CTX][CHUNKSIZE * 2];
  for (int i = 0; i < (int)(sizeof(data)/sizeof(data[0])); i++) data[i] = i;

  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.nthreads = 4;
  cp.blocksize = BLOCKSIZE;

  blosc2_context *ctxs[N_CTX];
  for (int i = 0; i < N_CTX; i++) {
    ctxs[i] = blosc2_create_cctx(cp);
    mu_assert("create_cctx failed", ctxs[i] != NULL);
    int r = blosc2_compress_ctx(ctxs[i], data, (int32_t)sizeof(data),
                                cbuf[i], (int32_t)sizeof(cbuf[i]));
    mu_assert("compress failed", r > 0);
  }

  /* All should share the same pool */
  struct blosc_shared_pool *pool = ctxs[0]->thread_pool;
  mu_assert("pool NULL", pool != NULL);
  for (int i = 1; i < N_CTX; i++) {
    mu_assert("all contexts should share pool",
              ctxs[i]->thread_pool == pool);
  }

  /* Free all contexts */
  for (int i = 0; i < N_CTX; i++) {
    blosc2_free_ctx(ctxs[i]);
  }
  /* All freed; the pool is kept for reuse (no crash) */

  return EXIT_SUCCESS;
#undef N_CTX
}


#ifndef _WIN32
/* ------------------------------------------------------------------ */
/* contexts made for one call reuse the threads of an unused pool    */
/* ------------------------------------------------------------------ */
#define REUSE_NTHREADS 5

/* The filters below count the threads that run them for the first time */
static __thread bool this_thread_seen = false;
static int32_t nthreads_seen = 0;
/* Blocks are claimed dynamically and the caller runs one share of them: when
   set, the caller pauses in its filters so that a pool thread claims a block */
static __thread bool slow_caller = false;

static void see_thread(void)
{
  if (slow_caller) {
    struct timespec pause = {0, 20 * 1000 * 1000};
    nanosleep(&pause, NULL);
  }
  if (!this_thread_seen) {
    this_thread_seen = true;
    __atomic_fetch_add(&nthreads_seen, 1, __ATOMIC_RELAXED);
  }
}

static int32_t get_nthreads_seen(void)
{
  return __atomic_load_n(&nthreads_seen, __ATOMIC_RELAXED);
}

static int counting_prefilter(blosc2_prefilter_params *params)
{
  see_thread();
  memcpy(params->output, params->input, params->output_size);
  return 0;
}

static int counting_postfilter(blosc2_postfilter_params *params)
{
  see_thread();
  memcpy(params->output, params->input, params->size);
  return 0;
}

static int64_t one_call_data[CHUNKSIZE / TYPESIZE];

/* A round trip of one_call_data with contexts that live for one call each, as in
   python-blosc2's compress2() and decompress2() (roundtrip() has static buffers) */
static bool one_call_roundtrip(int16_t nthreads, int64_t *dest, uint8_t *cbuf)
{
  blosc2_prefilter_params preparams = {0};
  blosc2_postfilter_params postparams = {0};
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.nthreads = nthreads;
  cp.blocksize = BLOCKSIZE;
  cp.typesize = TYPESIZE;
  cp.prefilter = counting_prefilter;
  cp.preparams = &preparams;
  blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
  dp.nthreads = nthreads;
  dp.postfilter = counting_postfilter;
  dp.postparams = &postparams;

  blosc2_context *cctx = blosc2_create_cctx(cp);
  if (cctx == NULL) return false;
  int cbytes = blosc2_compress_ctx(cctx, one_call_data, CHUNKSIZE, cbuf, CHUNKSIZE * 2);
  blosc2_free_ctx(cctx);
  blosc2_context *dctx = blosc2_create_dctx(dp);
  if (dctx == NULL) return false;
  int dbytes = blosc2_decompress_ctx(dctx, cbuf, cbytes, dest, CHUNKSIZE);
  blosc2_free_ctx(dctx);
  return cbytes > 0 && dbytes == CHUNKSIZE && memcmp(one_call_data, dest, CHUNKSIZE) == 0;
}

static char *test_one_call_contexts_reuse_threads(void)
{
  static int64_t dest[CHUNKSIZE / TYPESIZE];
  static uint8_t cbuf[CHUNKSIZE * 2];
  for (int i = 0; i < CHUNKSIZE / TYPESIZE; i++) one_call_data[i] = i;
  this_thread_seen = true;  /* count the pool threads only */

  int32_t before = get_nthreads_seen();
  for (int i = 0; i < 10; i++) {
    mu_assert("round trip failed", one_call_roundtrip(REUSE_NTHREADS, dest, cbuf));
  }
  mu_assert("contexts with the same nthreads should reuse the threads of the pool",
            get_nthreads_seen() - before <= REUSE_NTHREADS);

  /* blosc2_free_resources() destroys the pools that no context uses */
  blosc2_free_resources();
  before = get_nthreads_seen();
  slow_caller = true;
  bool ok = one_call_roundtrip(REUSE_NTHREADS, dest, cbuf);
  slow_caller = false;
  mu_assert("round trip failed", ok);
  mu_assert("blosc2_free_resources() should destroy the unused pools", get_nthreads_seen() > before);

  return EXIT_SUCCESS;
}


/* ------------------------------------------------------------------ */
/* threads making one-call contexts with more thread counts than     */
/* unused pools are kept: pools are destroyed while others are used  */
/* ------------------------------------------------------------------ */
#define CHURN_THREADS 4
#define CHURN_NTHREADS_VALUES 8  /* more than the unused pools kept */

static int64_t churn_dest[CHURN_THREADS][CHUNKSIZE / TYPESIZE];
static uint8_t churn_cbuf[CHURN_THREADS][CHUNKSIZE * 2];
static bool churn_ok[CHURN_THREADS];

static void *churn_worker(void *arg)
{
  int id = (int)(intptr_t)arg;
  bool ok = true;
  for (int i = 0; ok && i < 5 * CHURN_NTHREADS_VALUES; i++) {
    int16_t nthreads = (int16_t)(2 + (id + i) % CHURN_NTHREADS_VALUES);
    ok = one_call_roundtrip(nthreads, churn_dest[id], churn_cbuf[id]);
  }
  churn_ok[id] = ok;
  return NULL;
}

static char *test_one_call_contexts_concurrent_pool_churn(void)
{
  blosc2_pthread_t threads[CHURN_THREADS];
  for (int i = 0; i < CHUNKSIZE / TYPESIZE; i++) one_call_data[i] = i;
  for (int t = 0; t < CHURN_THREADS; t++) {
    mu_assert("pthread_create failed",
              blosc2_pthread_create(&threads[t], NULL, churn_worker, (void *)(intptr_t)t) == 0);
  }
  for (int t = 0; t < CHURN_THREADS; t++) {
    blosc2_pthread_join(threads[t], NULL);
  }
  for (int t = 0; t < CHURN_THREADS; t++) {
    mu_assert("round trip failed in a churn thread", churn_ok[t]);
  }
  blosc2_free_resources();

  return EXIT_SUCCESS;
}
#endif  /* !_WIN32 */


static char *all_tests(void)
{
  printf("Blosc version info: %s (%s)\n",
         BLOSC2_VERSION_STRING, BLOSC2_VERSION_DATE);

  mu_run_test(test_nthreads1_no_pool);
#ifndef _WIN32
  mu_run_test(test_single_block_multithread_request_no_pool);
  mu_run_test(test_more_threads_than_blocks);
  mu_run_test(test_same_nthreads_share_pool);
  mu_run_test(test_different_nthreads_different_pools);
  mu_run_test(test_dynamic_nthreads_rebind);
#endif
  mu_run_test(test_roundtrip_shuffle_multithreaded);
  mu_run_test(test_roundtrip_delta_multithreaded);
  mu_run_test(test_roundtrip_bitshuffle_multithreaded);
#ifndef _WIN32
  mu_run_test(test_pool_refcount_and_destroy);
#endif
  mu_run_test(test_roundtrip_delta_serial);
#ifndef _WIN32
  mu_run_test(test_many_contexts_share_pool);
  mu_run_test(test_one_call_contexts_reuse_threads);
  mu_run_test(test_one_call_contexts_concurrent_pool_churn);
#endif

  return EXIT_SUCCESS;
}


int main(int argc, char **argv)
{
  char *result;

  if (argc > 0) {
    printf("STARTING TESTS for %s", argv[0]);
  }

  install_blosc_callback_test();
  blosc2_init();

  result = all_tests();
  if (result != EXIT_SUCCESS) {
    printf(" (%s)\n", result);
  }
  else {
    printf(" ALL TESTS PASSED");
  }
  printf("\tTests run: %d\n", tests_run);

  blosc2_destroy();

  return result != EXIT_SUCCESS;
}
